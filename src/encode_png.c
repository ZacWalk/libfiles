// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding a PNG with libpng, its ICC profile - or an HDR picture's cICP, cLLI and mDCV chunks in its place -
// XMP and EXIF included. Built into libfiles_png, which libfiles links and an application may link alone. A fenced
// adapter to libpng: libpng allocates through the caller's allocator, its fatal errors leave it by the longjmp its
// error handling is built on, and the file is made in scratch and written whole once it is all made.

#include "libfiles/encode.h"

#include "codec_memory_internal.h"
#include "encode_internal.h"
#include "hdr_internal.h"
#include "pixels_internal.h"

#include <png.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

/* The encode's state. It lives in the scratch arena, which libpng's callbacks reach through their error, io and memory
   pointers, so what a longjmp out of libpng leaves behind is read from memory the longjmp did not change. */
typedef struct png_encode
{
	dd_arena* arena;
	dd_allocator alloc; /* what libpng allocates through */
	uint8_t* data;      /* the file so far */
	size_t len;
	size_t cap;
	lf_notes notes;   /* libpng's warnings, in order */
	dd_status status; /* why the encode stopped, when it did */
	char error[256];  /* the message it stopped with */
} png_encode;

/* Stops the encode from inside libpng: its longjmp returns to the setjmp guarding the encode, which answers the
   status. */
_Noreturn static void png_stop(png_encode* e, png_structp png, dd_status status, const char* text)
{
	e->status = status;
	(void)snprintf(e->error, sizeof e->error, "%s", text);
	png_longjmp(png, 1);
}

static void PNGCBAPI png_error_handler(png_structp png, png_const_charp msg)
{
	png_stop((png_encode*)png_get_error_ptr(png), png, DD_MALFORMED, msg);
}

/* libpng's warnings go to the notes rather than its default handler's stderr. */
static void PNGCBAPI png_warning_handler(png_structp png, png_const_charp msg)
{
	png_encode* e = (png_encode*)png_get_error_ptr(png);
	lf_notes_add(&e->notes, dd_string_cstr(msg));
}

static png_voidp PNGCBAPI png_take(png_structp png, png_alloc_size_t size)
{
	const png_encode* e = (const png_encode*)png_get_mem_ptr(png);
	return lf_codec_alloc(&e->alloc, (size_t)size);
}

static void PNGCBAPI png_give_back(png_structp png, png_voidp p)
{
	const png_encode* e = (const png_encode*)png_get_mem_ptr(png);
	lf_codec_free(&e->alloc, p);
}

/* Appends bytes to the file, grown in the arena the way a byte list grows. False when the arena refuses. */
static bool png_append(png_encode* e, const uint8_t* bytes, size_t count)
{
	size_t need;
	size_t next;
	uint8_t* grown;

	if (!dd_add_size(e->len, count, &need))
	{
		return false;
	}
	if (need > e->cap)
	{
		next = e->cap != 0 ? e->cap : 4096;
		while (next < need)
		{
			if (!dd_mul_size(next, 2, &next))
			{
				return false;
			}
		}
		grown = (uint8_t*)dd_arena_grow(e->arena, e->data, e->cap, next, 1);
		if (grown == NULL)
		{
			return false;
		}
		e->data = grown;
		e->cap = next;
	}
	if (count != 0)
	{
		memcpy(e->data + e->len, bytes, count);
	}
	e->len = need;
	return true;
}

static void PNGCBAPI png_write_callback(png_structp png, png_bytep data, png_size_t length)
{
	png_encode* e = (png_encode*)png_get_io_ptr(png);
	if (!png_append(e, data, length))
	{
		png_stop(e, png, e->arena->alloc != NULL ? DD_NO_MEMORY : DD_LIMIT, "out of memory");
	}
}

/* A chunk's length is 32 bits; a longer one is refused rather than truncated. */
static png_uint_32 png_length(png_encode* e, png_structp png, size_t length)
{
	uint32_t value;
	if (!dd_size_to_u32(length, &value))
	{
		png_stop(e, png, DD_TOO_LARGE, "the metadata is too large for a PNG");
	}
	return value;
}

/* A copy of bytes in the arena, for libpng's calls that take writable pointers to what they only copy. */
static uint8_t* png_copy(png_encode* e, png_structp png, dd_view_u8 bytes, size_t extra)
{
	size_t size;
	uint8_t* copy;

	if (!dd_add_size(bytes.len, extra, &size))
	{
		png_stop(e, png, DD_TOO_LARGE, "the metadata is too large for a PNG");
	}
	copy = (uint8_t*)dd_arena_alloc(e->arena, size != 0 ? size : 1, 1);
	if (copy == NULL)
	{
		png_stop(e, png, e->arena->alloc != NULL ? DD_NO_MEMORY : DD_LIMIT, "out of memory");
	}
	if (bytes.len != 0)
	{
		memcpy(copy, bytes.p, bytes.len);
	}
	return copy;
}

/* The chunks the metadata asks for: the colour description, the density, the XMP and the EXIF. */
static void png_write_metadata(png_encode* e, png_structp png, png_infop info, const lf_embedded_metadata* metadata,
                               dd_orientation orientation)
{
	if (metadata->has_hdr)
	{
		/* The description says what the pixels are, so no profile goes beside it: cICP takes precedence over iCCP for a
		   reader that knows both, and one that knows only iCCP would read the signal as the profile said. */
		const lf_hdr_description* hdr = &metadata->hdr;
		lf_hdr_transfer transfer = LF_HDR_TRANSFER_PQ;

		if (hdr->transfer == (uint32_t)LF_HDR_TRANSFER_HLG)
		{
			transfer = LF_HDR_TRANSFER_HLG;
		}
		png_set_cICP(png, info, (png_byte)hdr->colour_primaries, (png_byte)lf_code_point_of(transfer), 0, 1);
		if (hdr->max_cll > 0.0 || hdr->max_fall > 0.0)
		{
			png_set_cLLI(png, info, hdr->max_cll, hdr->max_fall);
		}
		if (hdr->has_mastering != 0)
		{
			const lf_chromaticities* p = &hdr->mastering.primaries;
			png_set_mDCV(png, info, p->white_x, p->white_y, p->red_x, p->red_y, p->green_x, p->green_y, p->blue_x,
			             p->blue_y, hdr->mastering.max_luminance, hdr->mastering.min_luminance);
		}
	}
	else if (metadata->icc.len != 0)
	{
		png_set_iCCP(png, info, "icc", PNG_COMPRESSION_TYPE_BASE, metadata->icc.p,
		             png_length(e, png, metadata->icc.len));
	}
	if (metadata->pixels_per_meter_x > 0 && metadata->pixels_per_meter_y > 0)
	{
		png_set_pHYs(png, info, metadata->pixels_per_meter_x, metadata->pixels_per_meter_y, PNG_RESOLUTION_METER);
	}

	if (metadata->xmp.len != 0)
	{
		/* A copy that keeps a terminator, which the text chunk needs; libpng copies it into the info struct. libpng's
		   png_set_text copies an iTXt's language and key with memcpy, which is undefined from NULL even for zero
		   bytes. */
		char empty[1] = {0};
		char key[] = "XML:com.adobe.xmp";
		png_text text_metadata;
		uint8_t* xmp = png_copy(e, png, metadata->xmp, 1);

		xmp[metadata->xmp.len] = 0;
		memset(&text_metadata, 0, sizeof text_metadata);
		text_metadata.lang = empty;
		text_metadata.lang_key = empty;
		text_metadata.compression = PNG_ITXT_COMPRESSION_NONE;
		text_metadata.key = key;
		text_metadata.text = (png_charp)xmp;
		png_set_text(png, info, &text_metadata, 1);
	}

	if (metadata->exif.len != 0)
	{
		const size_t skip = lf_is_exif_signature(metadata->exif) ? sizeof lf_encode_exif_signature : 0;
		const dd_view_u8 tiff = lf_view_u8_from(metadata->exif, skip);
		png_set_eXIf_1(png, info, png_length(e, png, tiff.len), png_copy(e, png, tiff, 0));
	}
	else if (orientation != DD_ORIENTATION_TOP_LEFT)
	{
		const dd_view_u8 exif = lf_encode_orientation_exif(e->arena, lf_orientation_number(orientation));
		if (exif.p == NULL)
		{
			png_stop(e, png, e->arena->alloc != NULL ? DD_NO_MEMORY : DD_LIMIT, "out of memory");
		}
		png_set_eXIf_1(png, info, png_length(e, png, exif.len), png_copy(e, png, exif, 0));
	}
}

/* The encode with its writer made: libpng's errors return to the setjmp here. */
static dd_status png_encode_with(png_encode* e, png_structp png, png_infop info, const dd_image_view* image,
                                 const lf_embedded_metadata* metadata)
{
	const bool wide = image->format == DD_PIXEL_RGBX16 || image->format == DD_PIXEL_RGBA16;
	const bool gray = image->format == DD_PIXEL_GRAY8;
	const bool is_rgb = image->format == DD_PIXEL_BGRX8 || image->format == DD_PIXEL_RGBX16;
	uint32_t y;

	if (setjmp(png_jmpbuf(png)) != 0)
	{
		return e->status;
	}

	png_set_write_fn(png, e, png_write_callback, NULL);
	png_set_IHDR(png, info, (png_uint_32)image->width, (png_uint_32)image->height, wide ? 16 : 8,
	             gray     ? PNG_COLOR_TYPE_GRAY
	             : is_rgb ? PNG_COLOR_TYPE_RGB
	                      : PNG_COLOR_TYPE_RGBA,
	             PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
	png_write_metadata(e, png, info, metadata, lf_orientation_of(image));
	png_set_compression_level(png, 6);

	/* As png_write_png writes: the header and chunks first, then the transformations. Sixteen-bit samples are red first
	   and in the machine's order, which PNG stores big-endian; bytes are blue first, and a grey byte is written as it
	   is. Each row is read where it lies, through libpng's const row entry point. */
	png_write_info(png, info);
	if (is_rgb)
	{
		png_set_filler(png, 0, PNG_FILLER_AFTER);
	}
	if (wide)
	{
		png_set_swap(png);
	}
	else if (!gray)
	{
		png_set_bgr(png);
	}
	for (y = 0; y < (uint32_t)image->height; ++y)
	{
		png_write_row(png, lf_row_of(image, y));
	}
	png_write_end(png, info);
	return DD_OK;
}

dd_status lf_encode_png(const dd_image_view* image, const lf_embedded_metadata* metadata, const dd_allocator* alloc,
                        dd_arena* scratch, const dd_file_writer* out, const lf_note_sink* notes, dd_error* error)
{
	const bool known = image->format == DD_PIXEL_RGBX16 || image->format == DD_PIXEL_RGBA16 ||
	                   image->format == DD_PIXEL_GRAY8 || image->format == DD_PIXEL_BGRX8 ||
	                   image->format == DD_PIXEL_BGRA8;
	lf_embedded_metadata none;
	lf_scratch s;
	png_encode* e;
	png_structp png;
	png_infop info = NULL;
	dd_status status;

	if (!known)
	{
		return lf_fail(error, DD_UNSUPPORTED, "a PNG is written from bgrx8, bgra8, rgbx16, rgba16 or gray8 pixels");
	}
	if (!lf_image_view_valid(image) || alloc == NULL || out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the view holds no picture to encode, or nothing takes it");
	}
	if (metadata == NULL)
	{
		memset(&none, 0, sizeof none);
		metadata = &none;
	}

	lf_scratch_begin(&s, scratch, alloc);
	e = (png_encode*)dd_arena_alloc(s.arena, sizeof *e, _Alignof(png_encode));
	if (e == NULL)
	{
		status = s.arena->alloc != NULL ? DD_NO_MEMORY : DD_LIMIT;
		lf_scratch_end(&s);
		return lf_fail(error, status, "out of memory");
	}
	e->arena = s.arena;
	e->alloc = *alloc;
	lf_notes_init(&e->notes, s.arena, notes);

	png = png_create_write_struct_2(PNG_LIBPNG_VER_STRING, e, png_error_handler, png_warning_handler, e, png_take,
	                                png_give_back);
	if (png != NULL)
	{
		info = png_create_info_struct(png);
	}
	if (png == NULL || info == NULL)
	{
		png_destroy_write_struct(&png, &info);
		lf_scratch_end(&s);
		return lf_fail(error, DD_NO_MEMORY, "could not create a PNG writer");
	}

	status = png_encode_with(e, png, info, image, metadata);
	png_destroy_write_struct(&png, &info);
	if (status == DD_OK && s.arena->failed)
	{
		/* A warning the arena refused is a lost note: the encode is refused, not delivered short. */
		status = s.arena->alloc != NULL ? DD_NO_MEMORY : DD_LIMIT;
		(void)snprintf(e->error, sizeof e->error, "%s", "out of memory");
	}
	if (status != DD_OK)
	{
		status = lf_fail(error, status, e->error);
	}
	else
	{
		status = lf_encode_write(out, dd_view_u8_make(e->data, e->len), error);
	}
	lf_scratch_end(&s);
	return status;
}
