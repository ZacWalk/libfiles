// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: A native document as a TIFF, with libtiff: a page a frame, palette, grey and RGB storage kept, alpha as an
// unassociated extra sample, PackBits rows, and the document's XMP, ICC profile, Photoshop resources, comment and EXIF
// - whose descriptive fields are imported into the page's own directories. A fenced adapter to libtiff, whose failures
// are its error returns and its error handler's message; libtiff allocates its writer itself, and it goes back to it.
// The file is made in the job's arena through libtiff's client procedures. Built with LIBFILES_TIFF; tiff_none.c stands
// in without it.

#include "encode_document_internal.h"

#include "legacy.h"
#include "lf_file.h"
#include "pixels_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <tiffio.h>

/* The file libtiff writes, in the job's arena, and what its handlers said. */
typedef struct tiff_output
{
	lf_doc_job* job;
	uint8_t* bytes;
	size_t len;
	size_t cap;
	uint64_t position;
	bool failed;
	const char* error; /* the first error libtiff reported, in the arena */
} tiff_output;

/* The libtiff objects an encode holds, given back to libtiff whatever the encode came to. */
typedef struct tiff_writer
{
	TIFFOpenOptions* options;
	TIFF* handle;
} tiff_writer;

static void tiff_writer_release(tiff_writer* w)
{
	if (w->handle != NULL)
	{
		TIFFClose(w->handle);
		w->handle = NULL;
	}
	if (w->options != NULL)
	{
		TIFFOpenOptionsFree(w->options);
		w->options = NULL;
	}
}

/* A libtiff message as "module: text": the output's error, or a warning once the error is set. */
static void tiff_message(tiff_output* output, const char* module, const char* format, va_list args, bool is_error)
{
	char text[512];
	char message[1024];
	const char* copy;

	(void)vsnprintf(text, sizeof text, format, args);
	(void)snprintf(message, sizeof message, "%s: %s", module != NULL ? module : "TIFF", text);
	if (is_error && output->error == NULL)
	{
		copy = lf_doc_join(output->job->arena, "", dd_string_cstr(message));
		output->error = copy;
	}
	else
	{
		lf_doc_warn(output->job, message);
	}
}

static int tiff_error_handler(TIFF* tif, void* user, const char* module, const char* format, va_list args)
{
	(void)tif;
	tiff_message((tiff_output*)user, module, format, args, true);
	return 1;
}

static int tiff_warning_handler(TIFF* tif, void* user, const char* module, const char* format, va_list args)
{
	(void)tif;
	tiff_message((tiff_output*)user, module, format, args, false);
	return 1;
}

/* What a libtiff failure comes to: the arena's refusal, or libtiff's own message, or fallback. */
static lf_doc_result tiff_failed(const tiff_output* output, const char* fallback)
{
	if (output->job->arena->failed)
	{
		return lf_doc_out_of_memory(output->job);
	}
	return lf_doc_fail(DD_MALFORMED, output->error != NULL ? output->error : fallback);
}

/* Grows the output to end bytes, zero-filled past its old end. The capacity doubles, so a strip-by-strip write stays
   linear. */
static bool tiff_grow(tiff_output* output, size_t end)
{
	size_t next = output->cap;
	uint8_t* grown;

	if (end > output->cap)
	{
		if (next == 0)
		{
			next = 4096;
		}
		while (next < end)
		{
			if (!dd_mul_size(next, 2, &next))
			{
				next = end;
				break;
			}
		}
		grown = (uint8_t*)dd_arena_grow(output->job->arena, output->bytes, output->cap, next, 1);
		if (grown == NULL)
		{
			return false;
		}
		output->bytes = grown;
		output->cap = next;
	}
	memset(output->bytes + output->len, 0, end - output->len);
	output->len = end;
	return true;
}

static tsize_t tiff_write_proc(thandle_t handle, tdata_t data, tsize_t size)
{
	tiff_output* output = (tiff_output*)handle;
	uint64_t end;

	if (size < 0 || (uint64_t)size > SIZE_MAX - output->position)
	{
		output->failed = true;
		return 0;
	}
	end = output->position + (uint64_t)size;
	if (end > output->len && !tiff_grow(output, (size_t)end))
	{
		output->failed = true;
		return 0;
	}
	if (size > 0)
	{
		memcpy(output->bytes + output->position, data, (size_t)size);
	}
	output->position = end;
	return size;
}

static tsize_t tiff_read_proc(thandle_t handle, tdata_t data, tsize_t size)
{
	tiff_output* output = (tiff_output*)handle;
	size_t count;

	if (size <= 0 || output->position >= output->len)
	{
		return 0;
	}
	count = (size_t)size < output->len - (size_t)output->position ? (size_t)size
	                                                              : output->len - (size_t)output->position;
	memcpy(data, output->bytes + output->position, count);
	output->position += count;
	return (tsize_t)count;
}

static toff_t tiff_seek_proc(thandle_t handle, toff_t offset, int whence)
{
	tiff_output* output = (tiff_output*)handle;
	int64_t signed_offset = 0;
	uint64_t base;
	uint64_t next;

	memcpy(&signed_offset, &offset, sizeof offset);
	base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? output->position : (uint64_t)output->len;
	if (signed_offset < 0 && (uint64_t)(-signed_offset) > base)
	{
		return (toff_t)-1;
	}
	next = signed_offset < 0 ? base - (uint64_t)(-signed_offset) : base + (uint64_t)signed_offset;
	output->position = next;
	return (toff_t)next;
}

static toff_t tiff_size_proc(thandle_t handle)
{
	return (toff_t)((const tiff_output*)handle)->len;
}

static int tiff_close_proc(thandle_t handle)
{
	(void)handle;
	return 0;
}

static int tiff_map_proc(thandle_t handle, void** base, toff_t* size)
{
	(void)handle;
	(void)base;
	(void)size;
	return 0;
}

static void tiff_unmap_proc(thandle_t handle, void* base, toff_t size)
{
	(void)handle;
	(void)base;
	(void)size;
}

/* Opens a writer over output: libtiff's single allocations kept within the working budget. False when libtiff's open
   options cannot be made; a handle that cannot be opened is left null. */
static bool tiff_open(tiff_output* output, tiff_writer* w)
{
	const uint64_t limit = (uint64_t)(SIZE_MAX >> 1);
	const uint64_t budget = output->job->options->maximum_working_bytes;
	const uint64_t cap = budget < limit ? budget : limit;

	w->options = TIFFOpenOptionsAlloc();
	w->handle = NULL;
	if (w->options == NULL)
	{
		return false;
	}
	TIFFOpenOptionsSetErrorHandlerExtR(w->options, tiff_error_handler, output);
	TIFFOpenOptionsSetWarningHandlerExtR(w->options, tiff_warning_handler, output);
	TIFFOpenOptionsSetMaxSingleMemAlloc(w->options, (tmsize_t)cap);
	w->handle = TIFFClientOpenExt("libfiles", "w", (thandle_t)output, tiff_read_proc, tiff_write_proc, tiff_seek_proc,
	                              tiff_close_proc, tiff_size_proc, tiff_map_proc, tiff_unmap_proc, w->options);
	return true;
}

static float tiff_inch(uint32_t ppm)
{
	return (float)(((uint64_t)ppm * 100 + 3937 / 2) / 3937);
}

/* The resolution fields: in inches for legacy compatibility, else in centimetres when there is one. */
static bool tiff_resolution(TIFF* file, const lf_document_encode_options* options, uint32_t x, uint32_t y)
{
	if (options->legacy_compatibility)
	{
		return TIFFSetField(file, TIFFTAG_RESOLUTIONUNIT, RESUNIT_INCH) != 0 &&
		       TIFFSetField(file, TIFFTAG_XRESOLUTION, (double)tiff_inch(x)) != 0 &&
		       TIFFSetField(file, TIFFTAG_YRESOLUTION, (double)tiff_inch(y)) != 0;
	}
	if (x == 0 || y == 0)
	{
		return true;
	}
	return TIFFSetField(file, TIFFTAG_RESOLUTIONUNIT, RESUNIT_CENTIMETER) != 0 &&
	       TIFFSetField(file, TIFFTAG_XRESOLUTION, (double)((float)x / 100.0f)) != 0 &&
	       TIFFSetField(file, TIFFTAG_YRESOLUTION, (double)((float)y / 100.0f)) != 0;
}

/* Carries the EXIF into a written TIFF: its descriptive fields are imported into the file's own directories. */
static bool tiff_carry_exif(lf_doc_job* j, dd_view_u8* output, dd_view_u8 exif, const char** why)
{
	const size_t skip = lf_is_exif_signature(exif) ? sizeof lf_encode_exif_signature : 0;
	lf_file source;
	lf_file destination;
	lf_tiff_editor editor;
	lf_replacement_list changes;
	dd_view_u8 applied;

	if (exif.len == 0 || (j->options->legacy_compatibility && !j->options->reset_orientation_metadata))
	{
		return true;
	}
	lf_file_init_memory(&source, lf_view_u8_from(exif, skip));
	lf_file_init_memory(&destination, *output);
	if (!lf_tiff_editor_open(&editor, &destination, j->arena))
	{
		*why = "the encoded TIFF directory cannot be read";
		return false;
	}
	if (!lf_tiff_editor_import_metadata(&editor, &source, false))
	{
		*why = editor.refusal != NULL
		           ? lf_doc_join(j->arena, "TIFF EXIF metadata could not be carried: ", dd_string_cstr(editor.refusal))
		           : "out of memory";
		return false;
	}
	changes = lf_tiff_editor_changes(&editor, output->len, j->arena);
	if (editor.refusal != NULL)
	{
		*why = lf_doc_join(j->arena, "TIFF EXIF metadata could not be carried: ", dd_string_cstr(editor.refusal));
		return false;
	}
	applied = lf_apply_changes(*output, changes, j->arena);
	if (j->arena->failed)
	{
		*why = "out of memory";
		return false;
	}
	*output = applied;
	return true;
}

/* The page's blocks: XMP, ICC profile, Photoshop resources and comment. libtiff copies each. */
static bool tiff_put_metadata(lf_doc_job* j, TIFF* file, const lf_embedded_metadata* meta, dd_view_u8 photoshop,
                              dd_view_u8 comment)
{
	if (meta->xmp.len != 0)
	{
		(void)TIFFSetField(file, TIFFTAG_XMLPACKET, (uint32_t)meta->xmp.len, meta->xmp.p);
	}
	if (meta->icc.len != 0)
	{
		(void)TIFFSetField(file, TIFFTAG_ICCPROFILE, (uint32_t)meta->icc.len, meta->icc.p);
	}
	if (comment.len != 0)
	{
		const dd_string text = dd_arena_string(j->arena, dd_string_of_bytes(comment));
		if (text.p == NULL)
		{
			return false;
		}
		(void)TIFFSetField(file, TIFFTAG_IMAGEDESCRIPTION, (const char*)text.p);
	}
	if (photoshop.len != 0)
	{
		(void)TIFFSetField(file, TIFFTAG_PHOTOSHOP, (uint32_t)photoshop.len, photoshop.p);
	}
	return true;
}

/* The written file: libtiff's output with the EXIF carried into it, or why it is not made. */
static lf_doc_result tiff_finish(lf_doc_job* j, const tiff_output* output, dd_view_u8 exif)
{
	const char* why = NULL;
	dd_view_u8 bytes;

	if (output->failed || output->error != NULL || j->arena->failed)
	{
		return tiff_failed(output, "could not write TIFF output");
	}
	bytes = dd_view_u8_make(output->bytes, output->len);
	if (!tiff_carry_exif(j, &bytes, exif, &why))
	{
		return j->arena->failed ? lf_doc_out_of_memory(j) : lf_doc_fail(DD_MALFORMED, why);
	}
	return lf_doc_made(bytes);
}

lf_doc_result lf_doc_tiff_encode_image(lf_doc_job* j, const dd_image_view* view, const lf_document_info* info,
                                       const lf_embedded_metadata* metadata)
{
	const uint32_t width = (uint32_t)view->width;
	const uint32_t height = (uint32_t)view->height;
	const uint16_t samples = view->format == DD_PIXEL_BGRA8 ? 4 : 3;
	const uint32_t x_resolution = info->has_resolution != 0 ? info->pixels_per_meter_x : j->options->pixels_per_meter_x;
	const uint32_t y_resolution = info->has_resolution != 0 ? info->pixels_per_meter_y : j->options->pixels_per_meter_y;
	lf_embedded_metadata normalized = *metadata;
	const char* why = NULL;
	tiff_output output;
	tiff_writer writer;
	TIFF* file;
	dd_slice_u8 row;
	uint64_t row_bytes;
	uint32_t y;
	uint32_t x;

	if (view->format != DD_PIXEL_BGRX8 && view->format != DD_PIXEL_BGRA8)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "TIFF row encoding accepts BGRX8 or BGRA8");
	}
	if (!lf_doc_normalize_metadata(j, &normalized, j->options->reset_orientation_metadata, width, height, &why))
	{
		return lf_doc_fail(DD_MALFORMED, why);
	}
	row_bytes = (uint64_t)width * samples;
	if (!lf_doc_working_allowed(j, row_bytes))
	{
		return lf_doc_fail(DD_LIMIT, "TIFF row exceeds the encoder working-memory limit");
	}
	row = dd_arena_bytes(j->arena, (size_t)row_bytes);
	if (row.p == NULL)
	{
		return lf_doc_out_of_memory(j);
	}

	memset(&output, 0, sizeof output);
	output.job = j;
	if (!tiff_open(&output, &writer))
	{
		return lf_doc_fail(DD_NO_MEMORY, "not enough memory for TIFF output");
	}
	if (writer.handle == NULL)
	{
		tiff_writer_release(&writer);
		return tiff_failed(&output, "could not create TIFF writer");
	}
	file = writer.handle;
	if (TIFFSetField(file, TIFFTAG_IMAGEWIDTH, width) == 0 || TIFFSetField(file, TIFFTAG_IMAGELENGTH, height) == 0 ||
	    TIFFSetField(file, TIFFTAG_SAMPLESPERPIXEL, samples) == 0 ||
	    TIFFSetField(file, TIFFTAG_BITSPERSAMPLE, 8) == 0 ||
	    TIFFSetField(file, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB) == 0 ||
	    TIFFSetField(file, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) == 0 ||
	    TIFFSetField(file, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT) == 0 ||
	    TIFFSetField(file, TIFFTAG_COMPRESSION, COMPRESSION_PACKBITS) == 0)
	{
		tiff_writer_release(&writer);
		return tiff_failed(&output, "could not set TIFF page fields");
	}
	if (!tiff_resolution(file, j->options, x_resolution, y_resolution))
	{
		tiff_writer_release(&writer);
		return tiff_failed(&output, "could not set TIFF resolution");
	}
	if (samples == 4)
	{
		const uint16_t extra = EXTRASAMPLE_UNASSALPHA;
		if (TIFFSetField(file, TIFFTAG_EXTRASAMPLES, 1, &extra) == 0)
		{
			tiff_writer_release(&writer);
			return tiff_failed(&output, "could not set TIFF alpha");
		}
	}
	if (!tiff_put_metadata(j, file, &normalized, lf_doc_tiff_photoshop(j->arena, &normalized),
	                       dd_view_u8_make(NULL, 0)))
	{
		tiff_writer_release(&writer);
		return lf_doc_out_of_memory(j);
	}

	for (y = 0; y < height; ++y)
	{
		const uint8_t* source = lf_row_of(view, y);

		if (j->stopped)
		{
			tiff_writer_release(&writer);
			return lf_doc_cancelled();
		}
		for (x = 0; x < width; ++x)
		{
			row.p[x * samples] = source[x * 4 + 2];
			row.p[x * samples + 1] = source[x * 4 + 1];
			row.p[x * samples + 2] = source[x * 4];
			if (samples == 4)
			{
				row.p[x * samples + 3] = source[x * 4 + 3];
			}
		}
		if (TIFFWriteScanline(file, row.p, y, 0) != 1)
		{
			tiff_writer_release(&writer);
			return tiff_failed(&output, "could not write TIFF pixels");
		}
		lf_doc_progress(j, y + 1, height);
	}
	if (TIFFWriteDirectory(file) != 1)
	{
		tiff_writer_release(&writer);
		return tiff_failed(&output, "could not write TIFF directory");
	}
	tiff_writer_release(&writer);
	if (j->stopped)
	{
		return lf_doc_cancelled();
	}
	return tiff_finish(j, &output, normalized.exif);
}

/* How a page stores its frame: palette or grey rows as they are, or rows converted to RGB, with alpha where the frame
   has any. */
typedef struct tiff_page
{
	bool palette_storage;
	bool packed_storage;
	bool indexed;
	bool gray;
	uint16_t samples;
	uint16_t bits;
	uint16_t photometric;
} tiff_page;

static tiff_page tiff_page_of(const lf_decoded_frame* frame)
{
	tiff_page page;
	bool palette_alpha = frame->storage == LF_DOCUMENT_STORAGE_INDEXED8_ALPHA || frame->has_transparent;
	bool alpha;
	size_t i;

	page.palette_storage = lf_palette_entries(frame->storage) != 0;
	page.packed_storage = frame->storage == LF_DOCUMENT_STORAGE_BGR555 || frame->storage == LF_DOCUMENT_STORAGE_BGR565;
	if (page.palette_storage)
	{
		for (i = 0; i < frame->palette.len; ++i)
		{
			palette_alpha = palette_alpha || (uint8_t)(frame->palette.p[i] >> 24) != 255;
		}
	}
	page.indexed = page.palette_storage && !palette_alpha;
	page.gray = frame->storage == LF_DOCUMENT_STORAGE_GRAY8;
	alpha = frame->storage == LF_DOCUMENT_STORAGE_BGRA32 || palette_alpha;
	page.samples = page.indexed || page.gray ? 1 : alpha ? 4 : 3;
	page.bits = page.indexed ? (uint16_t)lf_storage_bits(frame->storage) : 8;
	page.photometric = page.indexed ? PHOTOMETRIC_PALETTE : page.gray ? PHOTOMETRIC_MINISBLACK : PHOTOMETRIC_RGB;
	return page;
}

/* Row y of the frame as the page stores it, into line. False for a palette index past the palette. */
static bool tiff_page_row(const lf_decoded_frame* frame, const tiff_page* page, uint32_t y, dd_slice_u8 line)
{
	const uint8_t* source = frame->pixels.p + (size_t)y * frame->stride;
	uint32_t x;

	if (page->indexed || page->gray)
	{
		memcpy(line.p, source, line.len);
		return true;
	}
	for (x = 0; x < frame->width; ++x)
	{
		uint8_t blue = 0;
		uint8_t green = 0;
		uint8_t red = 0;
		uint8_t opacity = 255;

		if (page->packed_storage)
		{
			const uint16_t value = (uint16_t)(source[x * 2] | (uint16_t)source[x * 2 + 1] << 8);
			blue = (uint8_t)((value & 0x001fu) << 3);
			green = (uint8_t)(frame->storage == LF_DOCUMENT_STORAGE_BGR565 ? (value & 0x07e0u) >> 3
			                                                               : (value & 0x03e0u) >> 2);
			red = (uint8_t)(frame->storage == LF_DOCUMENT_STORAGE_BGR565 ? (value & 0xf800u) >> 8
			                                                             : (value & 0x7c00u) >> 7);
		}
		else if (page->palette_storage)
		{
			const uint32_t index = lf_doc_index_at(frame, source, x);
			uint32_t color;

			if (index >= frame->palette.len)
			{
				return false;
			}
			color = frame->palette.p[index];
			blue = (uint8_t)color;
			green = (uint8_t)(color >> 8);
			red = (uint8_t)(color >> 16);
			opacity = (uint8_t)(color >> 24);
			if (frame->has_transparent && index == frame->transparent)
			{
				opacity = 0;
			}
		}
		else
		{
			const uint32_t source_stride = frame->storage == LF_DOCUMENT_STORAGE_BGR24 ? 3u : 4u;
			blue = source[x * source_stride];
			green = source[x * source_stride + 1];
			red = source[x * source_stride + 2];
			if (page->samples == 4)
			{
				opacity = source[x * source_stride + 3];
			}
		}
		line.p[x * page->samples] = red;
		line.p[x * page->samples + 1] = green;
		line.p[x * page->samples + 2] = blue;
		if (page->samples == 4)
		{
			line.p[x * page->samples + 3] = opacity;
		}
	}
	return true;
}

/* The page's fields: its layout, its resolution, the legacy page numbering, its alpha and its palette. */
static bool tiff_put_page_fields(lf_doc_job* j, TIFF* file, const lf_decoded_document* document, size_t index,
                                 const tiff_page* page, const char** fault)
{
	const lf_decoded_frame* frame = &document->frames.p[index];
	const uint16_t pages = (uint16_t)document->frames.len;

	*fault = "could not set TIFF page fields";
	if (TIFFSetField(file, TIFFTAG_IMAGEWIDTH, frame->width) == 0 ||
	    TIFFSetField(file, TIFFTAG_IMAGELENGTH, frame->height) == 0 ||
	    TIFFSetField(file, TIFFTAG_SAMPLESPERPIXEL, page->samples) == 0 ||
	    TIFFSetField(file, TIFFTAG_BITSPERSAMPLE, page->bits) == 0 ||
	    TIFFSetField(file, TIFFTAG_PHOTOMETRIC, page->photometric) == 0 ||
	    TIFFSetField(file, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) == 0 ||
	    TIFFSetField(file, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT) == 0 ||
	    TIFFSetField(file, TIFFTAG_COMPRESSION, COMPRESSION_PACKBITS) == 0 ||
	    !tiff_resolution(file, j->options, lf_doc_resolution_x(document, j->options),
	                     lf_doc_resolution_y(document, j->options)))
	{
		return false;
	}
	if (j->options->legacy_compatibility)
	{
		uint64_t original_bytes = ((uint64_t)frame->width * lf_storage_bits(frame->storage)) / 8;
		uint64_t rows_per_strip;
		uint8_t page_name[24];
		lf_string_buf name = lf_string_buf_make(lf_slice_u8_make(page_name, sizeof page_name - 1));

		if (original_bytes < 1)
		{
			original_bytes = 1;
		}
		rows_per_strip = (1024u * 8u) / original_bytes;
		if (rows_per_strip < 1)
		{
			rows_per_strip = 1;
		}
		if (TIFFSetField(file, TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(file, (uint32_t)rows_per_strip)) == 0 ||
		    TIFFSetField(file, TIFFTAG_SUBFILETYPE, FILETYPE_PAGE) == 0)
		{
			*fault = "could not set historical TIFF page fields";
			return false;
		}
		/* The legacy page names and numbers: one-based, from the second. */
		lf_string_buf_add(&name, (dd_string)DD_STR("Page "));
		lf_string_buf_add_u64(&name, (uint64_t)index + 2);
		page_name[lf_string_buf_text(&name).len] = 0;
		if (TIFFSetField(file, TIFFTAG_PAGENUMBER, (uint16_t)(index + 2), pages) == 0 ||
		    TIFFSetField(file, TIFFTAG_PAGENAME, (const char*)page_name) == 0)
		{
			*fault = "could not set historical TIFF page numbering";
			return false;
		}
	}
	if (page->samples == 4)
	{
		const uint16_t extra = EXTRASAMPLE_UNASSALPHA;
		if (TIFFSetField(file, TIFFTAG_EXTRASAMPLES, 1, &extra) == 0)
		{
			*fault = "could not set TIFF alpha";
			return false;
		}
	}
	if (!j->options->legacy_compatibility && document->frames.len > 1)
	{
		(void)TIFFSetField(file, TIFFTAG_SUBFILETYPE, FILETYPE_PAGE);
		(void)TIFFSetField(file, TIFFTAG_PAGENUMBER, (uint16_t)index, pages);
	}
	if (page->indexed)
	{
		const size_t entries = lf_palette_entries(frame->storage);
		uint16_t* red = (uint16_t*)dd_arena_array(j->arena, entries, sizeof(uint16_t), _Alignof(uint16_t));
		uint16_t* green = (uint16_t*)dd_arena_array(j->arena, entries, sizeof(uint16_t), _Alignof(uint16_t));
		uint16_t* blue = (uint16_t*)dd_arena_array(j->arena, entries, sizeof(uint16_t), _Alignof(uint16_t));
		size_t i;

		if (red == NULL || green == NULL || blue == NULL)
		{
			*fault = "out of memory";
			return false;
		}
		for (i = 0; i < entries; ++i)
		{
			red[i] = (uint16_t)((((frame->palette.p[i] >> 16) & 255) * 65535u + 127) / 255);
			green[i] = (uint16_t)((((frame->palette.p[i] >> 8) & 255) * 65535u + 127) / 255);
			blue[i] = (uint16_t)(((frame->palette.p[i] & 255) * 65535u + 127) / 255);
		}
		if (TIFFSetField(file, TIFFTAG_COLORMAP, red, green, blue) == 0)
		{
			*fault = "could not set TIFF palette";
			return false;
		}
	}
	return true;
}

/* The pages, through the writer held. */
static lf_doc_result tiff_put_document(lf_doc_job* j, tiff_output* output, TIFF* file,
                                       const lf_decoded_document* document, const lf_embedded_metadata* meta)
{
	const dd_view_u8 comment = lf_doc_metadata_block(document, LF_DOCUMENT_METADATA_COMMENT);
	const dd_view_u8 photoshop = lf_doc_tiff_photoshop(j->arena, meta);
	uint64_t total = 0;
	uint64_t done = 0;
	size_t index;

	for (index = 0; index < document->frames.len; ++index)
	{
		total += document->frames.p[index].height;
	}
	for (index = 0; index < document->frames.len; ++index)
	{
		const lf_decoded_frame* frame = &document->frames.p[index];
		const tiff_page page = tiff_page_of(frame);
		const char* fault = NULL;
		uint64_t line_bytes;
		dd_slice_u8 line;
		uint32_t y;

		if (!tiff_put_page_fields(j, file, document, index, &page, &fault))
		{
			return tiff_failed(output, fault);
		}
		if (!tiff_put_metadata(j, file, meta, photoshop, comment))
		{
			return lf_doc_out_of_memory(j);
		}

		line_bytes = page.indexed || page.gray ? lf_document_row_bytes(frame->width, frame->storage)
		                                       : (uint64_t)frame->width * page.samples;
		if (!lf_doc_working_allowed(j, line_bytes))
		{
			return lf_doc_fail(DD_LIMIT, "TIFF row exceeds the encoder working-memory limit");
		}
		line = dd_arena_bytes(j->arena, (size_t)line_bytes);
		if (line.p == NULL)
		{
			return lf_doc_out_of_memory(j);
		}

		for (y = 0; y < frame->height; ++y)
		{
			if (j->stopped)
			{
				return lf_doc_cancelled();
			}
			if (!tiff_page_row(frame, &page, y, line))
			{
				return lf_doc_fail(DD_INVALID_ARGUMENT, "native frame palette index is out of range");
			}
			if (TIFFWriteScanline(file, line.p, y, 0) != 1)
			{
				return tiff_failed(output, "could not write TIFF pixels");
			}
			lf_doc_progress(j, ++done, total);
		}
		if (TIFFWriteDirectory(file) != 1)
		{
			return tiff_failed(output, "could not write TIFF directory");
		}
	}
	return lf_doc_made(dd_view_u8_make(NULL, 0));
}

lf_doc_result lf_doc_tiff_encode(lf_doc_job* j, const lf_decoded_document* document)
{
	const char* why = NULL;
	tiff_output output;
	tiff_writer writer;
	lf_embedded_metadata meta;
	lf_doc_result r;

	if (!lf_doc_valid_document(document, LF_IMAGE_FORMAT_TIFF, &why))
	{
		return lf_doc_fail(DD_INVALID_ARGUMENT, why);
	}
	meta = lf_doc_embedded(document);
	if (!lf_doc_normalize_metadata(j, &meta, j->options->reset_orientation_metadata, document->frames.p[0].width,
	                               document->frames.p[0].height, &why))
	{
		return lf_doc_fail(DD_MALFORMED, why);
	}

	memset(&output, 0, sizeof output);
	output.job = j;
	if (!tiff_open(&output, &writer))
	{
		return lf_doc_fail(DD_NO_MEMORY, "not enough memory for native output");
	}
	if (writer.handle == NULL)
	{
		tiff_writer_release(&writer);
		return tiff_failed(&output, "could not create TIFF writer");
	}
	r = tiff_put_document(j, &output, writer.handle, document, &meta);
	tiff_writer_release(&writer);
	if (r.status != DD_OK)
	{
		return r;
	}
	return tiff_finish(j, &output, meta.exif);
}
