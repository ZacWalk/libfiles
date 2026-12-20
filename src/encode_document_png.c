// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: A native document as a PNG, with libpng: indexed storage stays indexed with its palette and transparency,
// and the document's ICC profile, EXIF, XMP, IPTC, Photoshop resources and text chunks are carried. A fenced adapter to
// libpng: libpng allocates through the caller's allocator, its fatal errors leave it by the longjmp its error handling
// is built on, and the file is made in the job's arena. Built with LIBFILES_PNG; png_none.c stands in without it.

#include "encode_document_internal.h"

#include "codec_memory_internal.h"
#include "write_internal.h"

#include <png.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

/* The state a native PNG encode keeps. It lives in the arena, which libpng's callbacks reach through their error, io
   and memory pointers, so what a longjmp out of libpng leaves behind is read from memory the longjmp did not change. */
typedef struct png_doc
{
	lf_doc_job* job;
	dd_allocator alloc; /* what libpng allocates through */
	lf_byte_list out;
	dd_status status; /* why the encode stopped, when it did */
	char error[256];
} png_doc;

/* Stops the encode from inside libpng: its longjmp returns to the setjmp in png_doc_with. */
_Noreturn static void png_doc_stop(png_doc* e, png_structp png, dd_status status, const char* text)
{
	e->status = status;
	(void)snprintf(e->error, sizeof e->error, "%s", text);
	png_longjmp(png, 1);
}

static void PNGCBAPI png_doc_error(png_structp png, png_const_charp message)
{
	png_doc_stop((png_doc*)png_get_error_ptr(png), png, DD_MALFORMED, message != NULL ? message : "PNG encoder failed");
}

static void PNGCBAPI png_doc_warning(png_structp png, png_const_charp message)
{
	const png_doc* e = (const png_doc*)png_get_error_ptr(png);
	if (message != NULL)
	{
		lf_doc_warn(e->job, message);
	}
}

static png_voidp PNGCBAPI png_doc_take(png_structp png, png_alloc_size_t size)
{
	const png_doc* e = (const png_doc*)png_get_mem_ptr(png);
	return lf_codec_alloc(&e->alloc, (size_t)size);
}

static void PNGCBAPI png_doc_give_back(png_structp png, png_voidp p)
{
	const png_doc* e = (const png_doc*)png_get_mem_ptr(png);
	lf_codec_free(&e->alloc, p);
}

static void PNGCBAPI png_doc_write(png_structp png, png_bytep data, png_size_t length)
{
	png_doc* e = (png_doc*)png_get_io_ptr(png);
	if (!lf_byte_list_append(e->job->arena, &e->out, lf_view_u8_make(data, length)))
	{
		png_doc_stop(e, png, lf_arena_status(e->job->arena), "out of memory");
	}
}

/* A copy of bytes in the arena, with extra zero bytes after them, for libpng's calls that take writable pointers to
   what they only copy. */
static uint8_t* png_doc_copy(png_doc* e, png_structp png, dd_view_u8 bytes, size_t extra)
{
	size_t size;
	dd_slice_u8 copy;

	if (!dd_add_size(bytes.len, extra, &size))
	{
		png_doc_stop(e, png, DD_TOO_LARGE, "the metadata is too large for a PNG");
	}
	copy = dd_arena_bytes(e->job->arena, size != 0 ? size : 1);
	if (copy.p == NULL)
	{
		png_doc_stop(e, png, lf_arena_status(e->job->arena), "out of memory");
	}
	if (bytes.len != 0)
	{
		memcpy(copy.p, bytes.p, bytes.len);
	}
	return copy.p;
}

/* A text a png_text holds: a NUL-terminated copy in the arena. */
static png_charp png_doc_text(png_doc* e, png_structp png, dd_string text)
{
	return (png_charp)png_doc_copy(e, png, dd_string_bytes(text), 1);
}

/* A chunk's length is 32 bits; a longer one is refused rather than truncated. */
static png_uint_32 png_doc_length(png_doc* e, png_structp png, size_t length)
{
	uint32_t value;
	if (!dd_size_to_u32(length, &value))
	{
		png_doc_stop(e, png, DD_UNSUPPORTED, "the metadata is too large for a PNG");
	}
	return value;
}

static size_t png_doc_add_unknown(png_doc* e, png_structp png, png_unknown_chunk* chunks, size_t count,
                                  const uint8_t name[4], dd_view_u8 bytes)
{
	if (bytes.len == 0)
	{
		return count;
	}
	memcpy(chunks[count].name, name, 4);
	chunks[count].name[4] = 0;
	chunks[count].data = png_doc_copy(e, png, bytes, 0);
	chunks[count].size = bytes.len;
	chunks[count].location = PNG_HAVE_IHDR;
	return count + 1;
}

/* A retained PNG text chunk checked as libpng would write it: its four-byte name, a keyword of 1 to 79 bytes, and for
   an iTXt, its uncompressed header, language and translated keyword. */
static const char* png_doc_text_chunk_fault(dd_view_u8 bytes)
{
	size_t key_end;

	if (bytes.len < 6 || (memcmp(bytes.p, "tEXt", 4) != 0 && memcmp(bytes.p, "iTXt", 4) != 0))
	{
		return "invalid retained PNG text chunk";
	}
	key_end = lf_doc_find_nul(bytes, 4);
	if (key_end == bytes.len || key_end == 4 || key_end > 83)
	{
		return "invalid retained PNG text keyword";
	}
	if (memcmp(bytes.p, "iTXt", 4) == 0)
	{
		const size_t header = key_end + 1;
		size_t language_end;

		if (bytes.len - header < 4 || bytes.p[header] != 0 || bytes.p[header + 1] != 0)
		{
			return "invalid retained PNG international text header";
		}
		language_end = lf_doc_find_nul(bytes, header + 2);
		if (language_end == bytes.len || lf_doc_find_nul(bytes, language_end + 1) == bytes.len)
		{
			return "invalid retained PNG international text language";
		}
	}
	return NULL;
}

/* The palette and its transparency, for indexed storage. */
static void png_doc_palette(png_doc* e, png_structp png, png_infop info, const lf_decoded_frame* frame)
{
	const size_t entries = lf_palette_entries(frame->storage);
	png_color* palette = (png_color*)dd_arena_array(e->job->arena, entries, sizeof(png_color), _Alignof(png_color));
	bool has_alpha = frame->storage == LF_DOCUMENT_STORAGE_INDEXED8_ALPHA || frame->has_transparent;
	size_t i;

	if (palette == NULL)
	{
		png_doc_stop(e, png, lf_arena_status(e->job->arena), "out of memory");
	}
	for (i = 0; i < entries; ++i)
	{
		const uint32_t value = frame->palette.p[i];
		palette[i].red = (png_byte)(value >> 16);
		palette[i].green = (png_byte)(value >> 8);
		palette[i].blue = (png_byte)value;
		has_alpha = has_alpha || (uint8_t)(value >> 24) != 255;
	}
	png_set_PLTE(png, info, palette, (int)entries);
	if (has_alpha)
	{
		const dd_slice_u8 alpha = dd_arena_bytes(e->job->arena, entries);
		if (alpha.p == NULL)
		{
			png_doc_stop(e, png, lf_arena_status(e->job->arena), "out of memory");
		}
		for (i = 0; i < entries; ++i)
		{
			alpha.p[i] = (uint8_t)(frame->palette.p[i] >> 24);
		}
		if (frame->has_transparent && frame->transparent < entries)
		{
			alpha.p[frame->transparent] = 0;
		}
		png_set_tRNS(png, info, alpha.p, (int)entries, NULL);
	}
}

/* The blocks and texts the document carries. */
static void png_doc_metadata(png_doc* e, png_structp png, png_infop info, const lf_decoded_document* document,
                             const lf_embedded_metadata* meta)
{
	static const uint8_t iptc_name[4] = {'i', 'P', 'T', 'C'};
	static const uint8_t photoshop_name[4] = {'i', 'P', 'S', 'H'};
	const dd_view_u8 comment = lf_doc_metadata_block(document, LF_DOCUMENT_METADATA_COMMENT);
	const dd_view_u8 author = lf_doc_metadata_block(document, LF_DOCUMENT_METADATA_AUTHOR);
	png_unknown_chunk* unknown;
	png_text text[3];
	size_t capacity;
	size_t count = 0;
	size_t i;
	size_t text_count = 0;

	if (meta->icc.len != 0)
	{
		png_set_iCCP(png, info, "icc", PNG_COMPRESSION_TYPE_BASE, meta->icc.p, png_doc_length(e, png, meta->icc.len));
	}
	if (meta->exif.len != 0)
	{
		const size_t skip = lf_is_exif_signature(meta->exif) ? sizeof lf_encode_exif_signature : 0;
		const dd_view_u8 tiff = lf_view_u8_from(meta->exif, skip);
		png_set_eXIf_1(png, info, png_doc_length(e, png, tiff.len), png_doc_copy(e, png, tiff, 0));
	}

	if (!dd_add_size(document->metadata.len, 2, &capacity))
	{
		png_doc_stop(e, png, DD_TOO_LARGE, "the document holds too many metadata blocks");
	}
	unknown = (png_unknown_chunk*)dd_arena_array(e->job->arena, capacity, sizeof(png_unknown_chunk),
	                                             _Alignof(png_unknown_chunk));
	if (unknown == NULL)
	{
		png_doc_stop(e, png, lf_arena_status(e->job->arena), "out of memory");
	}
	count = png_doc_add_unknown(e, png, unknown, count, iptc_name, meta->iptc);
	count = png_doc_add_unknown(e, png, unknown, count, photoshop_name, meta->photoshop);
	for (i = 0; i < document->metadata.len; ++i)
	{
		const lf_decoded_metadata* block = &document->metadata.p[i];
		const char* fault;

		if (block->kind != LF_DOCUMENT_METADATA_PNG_TEXT)
		{
			continue;
		}
		fault = png_doc_text_chunk_fault(block->bytes);
		if (fault != NULL)
		{
			png_doc_stop(e, png, DD_INVALID_ARGUMENT, fault);
		}
		count = png_doc_add_unknown(e, png, unknown, count, block->bytes.p, lf_view_u8_from(block->bytes, 4));
	}
	if (count != 0)
	{
		png_set_unknown_chunks(png, info, unknown, (int)count);
	}

	/* libpng copies an iTXt's language and key with memcpy, undefined from NULL even for zero bytes: both are "". */
	memset(text, 0, sizeof text);
	if (meta->xmp.len != 0)
	{
		text[text_count].compression = PNG_ITXT_COMPRESSION_NONE;
		text[text_count].key = png_doc_text(e, png, (dd_string)DD_STR("XML:com.adobe.xmp"));
		text[text_count].lang = png_doc_text(e, png, dd_string_make(NULL, 0));
		text[text_count].lang_key = png_doc_text(e, png, dd_string_make(NULL, 0));
		text[text_count].text = png_doc_text(e, png, dd_string_of_bytes(meta->xmp));
		text[text_count].text_length = meta->xmp.len;
		text[text_count].itxt_length = meta->xmp.len;
		++text_count;
	}
	if (comment.len != 0)
	{
		text[text_count].compression = PNG_TEXT_COMPRESSION_NONE;
		text[text_count].key = png_doc_text(e, png, (dd_string)DD_STR("Comment"));
		text[text_count].lang = png_doc_text(e, png, dd_string_make(NULL, 0));
		text[text_count].lang_key = png_doc_text(e, png, dd_string_make(NULL, 0));
		text[text_count].text = png_doc_text(e, png, dd_string_of_bytes(comment));
		text[text_count].text_length = comment.len;
		++text_count;
	}
	if (author.len != 0)
	{
		text[text_count].compression = PNG_TEXT_COMPRESSION_NONE;
		text[text_count].key = png_doc_text(e, png, (dd_string)DD_STR("Author"));
		text[text_count].lang = png_doc_text(e, png, dd_string_make(NULL, 0));
		text[text_count].lang_key = png_doc_text(e, png, dd_string_make(NULL, 0));
		text[text_count].text = png_doc_text(e, png, dd_string_of_bytes(author));
		text[text_count].text_length = author.len;
		++text_count;
	}
	if (text_count != 0)
	{
		png_set_text(png, info, text, (int)text_count);
	}
}

/* The encode with its writer made: libpng's errors return to the setjmp here, with the status in e. */
static dd_status png_doc_with(png_doc* e, png_structp png, png_infop info, const lf_decoded_document* document,
                              const lf_decoded_frame* frame, const lf_embedded_metadata* meta)
{
	lf_doc_job* j = e->job;
	const bool indexed = lf_palette_entries(frame->storage) != 0;
	const bool is_gray = frame->storage == LF_DOCUMENT_STORAGE_GRAY8;
	const bool bgrx = frame->storage == LF_DOCUMENT_STORAGE_BGRX32;
	const bool bgra = frame->storage == LF_DOCUMENT_STORAGE_BGRA32;
	const int depth = indexed || is_gray ? (int)lf_storage_bits(frame->storage) : 8;
	const int color = indexed   ? PNG_COLOR_TYPE_PALETTE
	                  : is_gray ? PNG_COLOR_TYPE_GRAY
	                            : (bgra ? PNG_COLOR_TYPE_RGB_ALPHA : PNG_COLOR_TYPE_RGB);
	uint32_t row;

	if (setjmp(png_jmpbuf(png)) != 0)
	{
		return e->status;
	}

	png_set_write_fn(png, e, png_doc_write, NULL);
	png_set_IHDR(png, info, frame->width, frame->height, depth, color, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
	             PNG_FILTER_TYPE_DEFAULT);
	if (indexed)
	{
		png_doc_palette(e, png, info, frame);
	}
	{
		const uint32_t x = lf_doc_resolution_x(document, j->options);
		const uint32_t y = lf_doc_resolution_y(document, j->options);
		if (x > 0 && y > 0)
		{
			png_set_pHYs(png, info, x, y, PNG_RESOLUTION_METER);
		}
	}
	png_doc_metadata(e, png, info, document, meta);

	/* As png_write_png writes: the header and chunks first, then the transformations - colour is stored blue first, and
	   BGRX's filler byte is dropped - then each row, read where it lies through libpng's const row entry point. */
	png_write_info(png, info);
	if (!indexed && !is_gray)
	{
		png_set_bgr(png);
	}
	if (bgrx)
	{
		png_set_filler(png, 0, PNG_FILLER_AFTER);
	}
	for (row = 0; row < frame->height; ++row)
	{
		if (j->stopped)
		{
			return DD_CANCELLED;
		}
		png_write_row(png, frame->pixels.p + (size_t)row * frame->stride);
		lf_doc_progress(j, row + 1, frame->height);
	}
	png_write_end(png, info);
	return DD_OK;
}

lf_doc_result lf_doc_png_encode(lf_doc_job* j, const lf_decoded_document* document)
{
	const char* why = NULL;
	const lf_decoded_frame* frame;
	lf_embedded_metadata meta;
	png_doc* e;
	png_structp png;
	png_infop info = NULL;
	dd_status status;

	if (!lf_doc_valid_document(document, LF_IMAGE_FORMAT_PNG, &why))
	{
		return lf_doc_fail(DD_INVALID_ARGUMENT, why);
	}
	if (document->frames.len != 1)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "PNG has one image frame");
	}
	frame = &document->frames.p[0];
	if (lf_palette_entries(frame->storage) == 0 && frame->storage != LF_DOCUMENT_STORAGE_GRAY8 &&
	    frame->storage != LF_DOCUMENT_STORAGE_BGR24 && frame->storage != LF_DOCUMENT_STORAGE_BGRX32 &&
	    frame->storage != LF_DOCUMENT_STORAGE_BGRA32)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "PNG does not represent this native storage without conversion");
	}

	meta = lf_doc_embedded(document);
	if (!lf_doc_normalize_metadata(j, &meta, j->options->reset_orientation_metadata, frame->width, frame->height, &why))
	{
		return lf_doc_fail(DD_MALFORMED, why);
	}

	e = (png_doc*)dd_arena_alloc(j->arena, sizeof *e, _Alignof(png_doc));
	if (e == NULL)
	{
		return lf_doc_out_of_memory(j);
	}
	e->job = j;
	e->alloc = *j->alloc;
	e->status = DD_OK;
	png = png_create_write_struct_2(PNG_LIBPNG_VER_STRING, e, png_doc_error, png_doc_warning, e, png_doc_take,
	                                png_doc_give_back);
	if (png != NULL)
	{
		info = png_create_info_struct(png);
	}
	if (png == NULL || info == NULL)
	{
		png_destroy_write_struct(&png, &info);
		return lf_doc_fail(DD_NO_MEMORY, "could not create PNG writer");
	}

	status = png_doc_with(e, png, info, document, frame, &meta);
	png_destroy_write_struct(&png, &info);
	if (status == DD_CANCELLED || j->stopped)
	{
		return lf_doc_cancelled();
	}
	if (status != DD_OK)
	{
		return lf_doc_fail(status, lf_doc_join(j->arena, "", dd_string_cstr(e->error)));
	}
	return lf_doc_made(lf_byte_list_view(&e->out));
}
