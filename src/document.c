// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Native image dispatch and portable pixel-storage sizes; the framework's calls every reader makes; a document
// kept whole in the caller's arena; and any document's rows as BGRA.

#include "libfiles/document.h"

#include "document_internal.h"
#include "libfiles/scan.h"
#include "scan_internal.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

enum
{
	doc_int32_limit = 0x7fffffff
};

bool lf_document_storage_from_u32(uint32_t value, lf_document_storage* out)
{
	if (value >= (uint32_t)LF_DOCUMENT_STORAGE_COUNT)
	{
		return false;
	}
	*out = (lf_document_storage)value;
	return true;
}

uint32_t lf_storage_bits(lf_document_storage format)
{
	switch (format)
	{
	case LF_DOCUMENT_STORAGE_INDEXED1: return 1;
	case LF_DOCUMENT_STORAGE_INDEXED2: return 2;
	case LF_DOCUMENT_STORAGE_INDEXED4: return 4;
	case LF_DOCUMENT_STORAGE_INDEXED8:
	case LF_DOCUMENT_STORAGE_INDEXED8_ALPHA:
	case LF_DOCUMENT_STORAGE_GRAY8: return 8;
	case LF_DOCUMENT_STORAGE_BGR555:
	case LF_DOCUMENT_STORAGE_BGR565: return 16;
	case LF_DOCUMENT_STORAGE_BGR24: return 24;
	case LF_DOCUMENT_STORAGE_BGRX32:
	case LF_DOCUMENT_STORAGE_BGRA32: return 32;
	}
	return 32;
}

size_t lf_palette_entries(lf_document_storage format)
{
	switch (format)
	{
	case LF_DOCUMENT_STORAGE_INDEXED1: return 2;
	case LF_DOCUMENT_STORAGE_INDEXED2: return 4;
	case LF_DOCUMENT_STORAGE_INDEXED4: return 16;
	case LF_DOCUMENT_STORAGE_INDEXED8:
	case LF_DOCUMENT_STORAGE_INDEXED8_ALPHA: return 256;
	case LF_DOCUMENT_STORAGE_GRAY8:
	case LF_DOCUMENT_STORAGE_BGR555:
	case LF_DOCUMENT_STORAGE_BGR565:
	case LF_DOCUMENT_STORAGE_BGR24:
	case LF_DOCUMENT_STORAGE_BGRX32:
	case LF_DOCUMENT_STORAGE_BGRA32: return 0;
	}
	return 0;
}

size_t lf_document_row_bytes(uint32_t width, lf_document_storage format)
{
	const uint64_t size = ((uint64_t)width * lf_storage_bits(format) + 31) / 32 * 4;
	if (size > (uint64_t)SIZE_MAX)
	{
		return 0;
	}
	return (size_t)size;
}

/* ---- The framework's calls, which a reader makes and returns the status of --------------------------------------- */

dd_status lf_document_fail(lf_document_decode* d, dd_status status, const char* text)
{
	d->result->error_text = dd_string_cstr(text);
	return status;
}

dd_status lf_document_check_cancel(lf_document_decode* d)
{
	if (d->output->cancelled != NULL && d->output->cancelled(d->output->ctx))
	{
		d->result->cancelled = true;
		return DD_CANCELLED;
	}
	return DD_OK;
}

dd_status lf_document_working_bytes(lf_document_decode* d, uint64_t bytes)
{
	if (bytes > d->options->maximum_working_bytes || bytes > (uint64_t)SIZE_MAX)
	{
		d->result->resource_limit = true;
		return lf_document_fail(d, DD_LIMIT, "the image exceeds the decoder's working-memory limit");
	}
	return DD_OK;
}

dd_status lf_document_out_of_memory(lf_document_decode* d)
{
	d->result->resource_limit = true;
	return lf_document_fail(d, DD_LIMIT, "not enough memory to decode the image");
}

dd_status lf_document_begin(lf_document_decode* d, const lf_document_frame* value)
{
	const dd_status status = lf_document_check_cancel(d);
	if (status != DD_OK)
	{
		return status;
	}
	if (value->width == 0 || value->height == 0 || value->width > (uint32_t)doc_int32_limit ||
	    value->height > (uint32_t)doc_int32_limit)
	{
		return lf_document_fail(d, DD_MALFORMED, "invalid image dimensions");
	}
	d->frame = *value;
	if (!d->output->begin_frame(d->output->ctx, &d->frame))
	{
		d->result->refused = true;
		return DD_REFUSED;
	}
	return DD_OK;
}

dd_status lf_document_row(lf_document_decode* d, uint32_t y, dd_view_u8 bytes)
{
	const dd_status status = lf_document_check_cancel(d);
	if (status != DD_OK)
	{
		return status;
	}
	if (y >= d->frame.height || bytes.len < lf_document_row_bytes(d->frame.width, d->frame.storage))
	{
		return lf_document_fail(d, DD_MALFORMED, "a decoded row does not fit its image");
	}
	d->output->row(d->output->ctx, y, bytes);
	return DD_OK;
}

dd_status lf_document_end(lf_document_decode* d)
{
	if (d->output->end_frame != NULL)
	{
		d->output->end_frame(d->output->ctx, &d->frame);
	}
	++d->result->info.frames;
	return DD_OK;
}

void lf_document_warn(lf_document_decode* d, dd_string text)
{
	d->result->warnings += 1;
	if (d->output->warning != NULL)
	{
		d->output->warning(d->output->ctx, text);
	}
}

void lf_document_progress(lf_document_decode* d, uint32_t current, uint32_t total)
{
	if (d->output->progress != NULL)
	{
		d->output->progress(d->output->ctx, current, total);
	}
}

lf_document_storage lf_storage_from_bits(uint32_t bits)
{
	switch (bits)
	{
	case 1: return LF_DOCUMENT_STORAGE_INDEXED1;
	case 2: return LF_DOCUMENT_STORAGE_INDEXED2;
	case 4: return LF_DOCUMENT_STORAGE_INDEXED4;
	case 8: return LF_DOCUMENT_STORAGE_INDEXED8;
	case 15: return LF_DOCUMENT_STORAGE_BGR555;
	case 16: return LF_DOCUMENT_STORAGE_BGR555;
	case 24: return LF_DOCUMENT_STORAGE_BGR24;
	default: return LF_DOCUMENT_STORAGE_BGRX32;
	}
}

static uint8_t lab_byte(double value)
{
	const double v = value + 0.5;
	if (!(v > 0.0))
	{
		return 0;
	}
	if (v >= 255.0)
	{
		return 255;
	}
	return (uint8_t)v;
}

void lf_native_lab_to_bgr(int32_t lightness, int32_t a, int32_t b, dd_slice_u8 output)
{
	double fy = pow(((double)lightness + 16.0) / 116.0, 3.0);
	double y;
	double fx;
	double fz;
	double x;
	double z;

	LF_CHECK(output.len >= 3);
	if (fy < 0.008856)
	{
		fy = (double)lightness / 903.3;
	}
	y = fy;
	fy = fy > 0.008856 ? pow(fy, 1.0 / 3.0) : 7.787 * fy + 16.0 / 116.0;
	fx = (double)a / 500.0 + fy;
	x = fx > 0.206893 ? pow(fx, 3.0) : (fx - 16.0 / 116.0) / 7.787;
	fz = fy - (double)b / 200.0;
	z = fz > 0.206893 ? pow(fz, 3.0) : (fz - 16.0 / 116.0) / 7.787;
	x *= 0.950456 * 255;
	y *= 255;
	z *= 1.088754 * 255;
	output.p[0] = lab_byte(0.055648 * x - 0.204043 * y + 1.057311 * z);
	output.p[1] = lab_byte(-0.969256 * x + 1.875992 * y + 0.041556 * z);
	output.p[2] = lab_byte(3.240479 * x - 1.537150 * y - 0.498535 * z);
}

/* ---- The whole-document keeper ----------------------------------------------------------------------------------- */

static uint64_t keeper_remaining(const lf_document_keeper* keeper)
{
	return keeper->retained_bytes >= keeper->maximum_retained_bytes
	           ? 0
	           : keeper->maximum_retained_bytes - keeper->retained_bytes;
}

/* The frame's rows and palette, copied into the keeper's arena; false, with nothing kept, past its budget or what its
   arena gives. */
static bool keeper_take(lf_document_keeper* keeper, const lf_document_frame* frame, dd_slice_u8* pixels,
                        uint32_t** palette)
{
	const size_t stride = lf_document_row_bytes(frame->width, frame->storage);
	const uint64_t remaining = keeper_remaining(keeper);
	const uint64_t palette_bytes = (uint64_t)frame->palette.len * sizeof(uint32_t);
	uint64_t bytes;

	if (frame->height != 0 && stride > SIZE_MAX / frame->height)
	{
		return false;
	}
	bytes = (uint64_t)stride * frame->height;
	if (bytes > remaining || (keeper->count_palette_in_retained_bytes && palette_bytes > remaining - bytes))
	{
		return false;
	}
	*pixels = dd_arena_bytes(keeper->arena, (size_t)bytes);
	if (pixels->p == NULL && bytes != 0)
	{
		return false;
	}
	*palette = NULL;
	if (frame->palette.len != 0)
	{
		*palette = (uint32_t*)dd_arena_array(keeper->arena, frame->palette.len, sizeof(uint32_t), _Alignof(uint32_t));
		if (*palette == NULL)
		{
			return false;
		}
		memcpy(*palette, frame->palette.p, frame->palette.len * sizeof(uint32_t));
	}
	if (keeper->count_palette_in_retained_bytes)
	{
		keeper->retained_bytes += palette_bytes;
	}
	keeper->retained_bytes += bytes;
	return true;
}

static bool keeper_begin_frame(void* ctx, const lf_document_frame* frame)
{
	lf_document_keeper* keeper = (lf_document_keeper*)ctx;
	dd_slice_u8 pixels = dd_slice_u8_make(NULL, 0);
	uint32_t* palette = NULL;
	lf_decoded_frame* kept;

	if (!keeper_take(keeper, frame, &pixels, &palette))
	{
		keeper->failed = true;
		return false;
	}
	kept = (lf_decoded_frame*)lf_draft_push(keeper->arena, (void**)&keeper->frame_buf, &keeper->document.frames.len,
	                                        &keeper->frame_cap, sizeof(lf_decoded_frame), _Alignof(lf_decoded_frame));
	if (kept == NULL)
	{
		keeper->failed = true;
		return false;
	}
	kept->left = frame->left;
	kept->top = frame->top;
	kept->width = frame->width;
	kept->height = frame->height;
	kept->storage = frame->storage;
	kept->stride = lf_document_row_bytes(frame->width, frame->storage);
	kept->pixels = dd_slice_u8_view(pixels);
	kept->palette.p = palette;
	kept->palette.len = palette != NULL ? frame->palette.len : 0;
	kept->has_transparent = frame->has_transparent;
	kept->transparent = frame->transparent;
	kept->has_background = frame->has_background;
	kept->background = frame->background;
	kept->has_delay_ms = frame->has_delay_ms;
	kept->delay_ms = frame->delay_ms;
	kept->has_disposal = frame->has_disposal;
	kept->disposal = frame->disposal;
	keeper->document.frames.p = keeper->frame_buf;
	keeper->writing = pixels;
	return true;
}

static void keeper_row(void* ctx, uint32_t y, dd_view_u8 bytes)
{
	lf_document_keeper* keeper = (lf_document_keeper*)ctx;
	const lf_decoded_frame* frame;
	size_t count;

	if (keeper->document.frames.len == 0)
	{
		return;
	}
	frame = &keeper->frame_buf[keeper->document.frames.len - 1];
	count = bytes.len < frame->stride ? bytes.len : frame->stride;
	if (y >= frame->height || count == 0 || (size_t)y * frame->stride + count > keeper->writing.len)
	{
		return;
	}
	memcpy(keeper->writing.p + (size_t)y * frame->stride, bytes.p, count);
}

static void keeper_metadata(void* ctx, lf_document_metadata kind, dd_view_u8 bytes)
{
	lf_document_keeper* keeper = (lf_document_keeper*)ctx;
	lf_decoded_metadata* slot;
	dd_slice_u8 copy = dd_slice_u8_make(NULL, 0);

	if (bytes.len > keeper_remaining(keeper))
	{
		keeper->failed = true;
		return;
	}
	if (bytes.len != 0)
	{
		copy = dd_arena_bytes(keeper->arena, bytes.len);
		if (copy.p == NULL)
		{
			keeper->failed = true;
			return;
		}
		memcpy(copy.p, bytes.p, bytes.len);
	}
	slot = (lf_decoded_metadata*)lf_draft_push(keeper->arena, (void**)&keeper->metadata_buf,
	                                           &keeper->document.metadata.len, &keeper->metadata_cap,
	                                           sizeof(lf_decoded_metadata), _Alignof(lf_decoded_metadata));
	if (slot == NULL)
	{
		keeper->failed = true;
		return;
	}
	keeper->retained_bytes += bytes.len;
	slot->kind = kind;
	slot->bytes = dd_slice_u8_view(copy);
	keeper->document.metadata.p = keeper->metadata_buf;
}

static bool keeper_cancelled(void* ctx)
{
	const lf_document_keeper* keeper = (const lf_document_keeper*)ctx;
	return !dd_progress_report(keeper->progress, keeper->progress_done, keeper->progress_total);
}

static void keeper_progress(void* ctx, uint32_t current, uint32_t total)
{
	lf_document_keeper* keeper = (lf_document_keeper*)ctx;
	keeper->progress_done = current;
	keeper->progress_total = total;
}

void lf_document_keeper_init(lf_document_keeper* keeper, dd_arena* arena, uint64_t maximum_retained_bytes,
                             bool count_palette_in_retained_bytes)
{
	memset(keeper, 0, sizeof *keeper);
	keeper->sink.ctx = keeper;
	keeper->sink.begin_frame = keeper_begin_frame;
	keeper->sink.row = keeper_row;
	keeper->sink.metadata = keeper_metadata;
	keeper->sink.cancelled = keeper_cancelled;
	keeper->sink.progress = keeper_progress;
	keeper->arena = arena;
	keeper->maximum_retained_bytes = maximum_retained_bytes;
	keeper->count_palette_in_retained_bytes = count_palette_in_retained_bytes;
}

/* The keeper a sink belongs to, if it is one of this file's keepers. */
static lf_document_keeper* keeper_of_sink(const lf_document_sink* sink)
{
	return sink->begin_frame == keeper_begin_frame ? (lf_document_keeper*)sink->ctx : NULL;
}

/* ---- Pixels as BGRA ---------------------------------------------------------------------------------------------- */

static uint32_t read_le32(const uint8_t* p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* The value of pixel x of a row in its storage: a palette index, or BGRA. */
static uint32_t bgra_value(const uint8_t* in, size_t x, lf_document_storage storage)
{
	switch (storage)
	{
	case LF_DOCUMENT_STORAGE_INDEXED1: return ((uint32_t)in[x >> 3] >> (7 - (x & 7))) & 1u;
	case LF_DOCUMENT_STORAGE_INDEXED2: return ((uint32_t)in[x >> 2] >> (6 - 2 * (x & 3))) & 3u;
	case LF_DOCUMENT_STORAGE_INDEXED4:
		return (x & 1) != 0 ? ((uint32_t)in[x >> 1] & 0x0fu) : ((uint32_t)in[x >> 1] >> 4u);
	case LF_DOCUMENT_STORAGE_INDEXED8:
	case LF_DOCUMENT_STORAGE_INDEXED8_ALPHA: return in[x];
	case LF_DOCUMENT_STORAGE_GRAY8: return (uint32_t)in[x] * 0x010101u;
	case LF_DOCUMENT_STORAGE_BGR555:
	{
		const uint32_t v = (uint32_t)in[2 * x] | (uint32_t)in[2 * x + 1] << 8;
		return (v & 0x001fu) << 3 | (v & 0x03e0u) << 6 | (v & 0x7c00u) << 9;
	}
	case LF_DOCUMENT_STORAGE_BGR565:
	{
		const uint32_t v = (uint32_t)in[2 * x] | (uint32_t)in[2 * x + 1] << 8;
		return (v & 0x001fu) << 3 | (v & 0x07e0u) << 5 | (v & 0xf800u) << 8;
	}
	case LF_DOCUMENT_STORAGE_BGR24:
		return (uint32_t)in[3 * x] | (uint32_t)in[3 * x + 1] << 8 | (uint32_t)in[3 * x + 2] << 16;
	case LF_DOCUMENT_STORAGE_BGRX32:
	case LF_DOCUMENT_STORAGE_BGRA32: return read_le32(in + 4 * x);
	}
	return 0;
}

dd_status lf_copy_bgra(const lf_pixel_rows* source, dd_slice_u32 destination, size_t stride, bool bottom_up,
                       dd_error* error)
{
	const size_t width = source->width;
	const size_t height = source->height;
	const bool indexed = lf_palette_entries(source->storage) != 0;
	const uintptr_t in_at = (uintptr_t)source->pixels.p;
	const uintptr_t out_at = (uintptr_t)destination.p;
	size_t y;

	if ((uint32_t)source->storage >= (uint32_t)LF_DOCUMENT_STORAGE_COUNT || width == 0 || height == 0 ||
	    source->stride == 0 || source->stride % 4 != 0 ||
	    source->stride < lf_document_row_bytes(source->width, source->storage) ||
	    source->stride > source->pixels.len / height)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "Invalid source pixel storage.");
	}
	if (stride < width || stride > SIZE_MAX / height || destination.len < stride * height)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "Invalid destination pixel storage.");
	}
	if (in_at < out_at + destination.len * sizeof(uint32_t) && out_at < in_at + source->pixels.len)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "Source and destination pixel storage overlap.");
	}

	for (y = 0; y < height; ++y)
	{
		const uint8_t* in = source->pixels.p + (source->bottom_up ? height - 1 - y : y) * source->stride;
		uint32_t* out = destination.p + (bottom_up ? height - 1 - y : y) * stride;
		size_t x;

		for (x = 0; x < width; ++x)
		{
			uint32_t value = bgra_value(in, x, source->storage);

			if (indexed)
			{
				const uint32_t index = value;
				if (value >= source->palette.len)
				{
					return lf_fail(error, DD_MALFORMED, "Image palette index is out of range.");
				}
				value = source->palette.p[index];
				if (source->has_transparent && index == source->transparent)
				{
					value &= 0x00ffffffu;
				}
			}
			else if (source->storage != LF_DOCUMENT_STORAGE_BGRA32)
			{
				value |= 0xff000000u;
			}
			out[x] = value;
		}
	}
	return DD_OK;
}

/* ---- A document read whole, or its metadata alone ---------------------------------------------------------------- */

static dd_status document_retain(lf_document_decode* d, lf_document_metadata kind, dd_view_u8 bytes)
{
	dd_status status;

	if (bytes.len == 0)
	{
		return DD_OK;
	}
	status = lf_document_working_bytes(d, bytes.len);
	if (status != DD_OK)
	{
		return status;
	}
	if (d->output->metadata != NULL)
	{
		d->output->metadata(d->output->ctx, kind, bytes);
	}
	return DD_OK;
}

/* The metadata alone, read by the scanner: the header's size and the blocks it finds, and no pixels. */
static dd_status document_metadata_only(lf_document_decode* d, lf_image_format format)
{
	lf_scan_draft draft;
	lf_file file;
	dd_status status;

	memset(&draft, 0, sizeof draft);
	lf_file_init_reader(&file, d->input->source, d->scratch, 0);
	status = lf_scan_draft_file(&file, NULL, d->scratch, &draft);
	if (status == DD_LIMIT || status == DD_NO_MEMORY || d->scratch->failed)
	{
		d->result->resource_limit = true;
		return lf_document_fail(d, DD_LIMIT, "not enough memory to decode the image");
	}
	if (status != DD_OK || !draft.success || draft.format != (uint32_t)format)
	{
		return lf_document_fail(d, DD_UNSUPPORTED, "this format has no readable metadata-only header");
	}

	d->result->info.width = draft.width;
	d->result->info.height = draft.height;
	status = document_retain(d, LF_DOCUMENT_METADATA_EXIF, draft.exif);
	if (status == DD_OK)
	{
		status = document_retain(d, LF_DOCUMENT_METADATA_XMP, draft.xmp);
	}
	if (status == DD_OK)
	{
		status = document_retain(d, LF_DOCUMENT_METADATA_IPTC, draft.iptc);
	}
	if (status == DD_OK)
	{
		status = document_retain(d, LF_DOCUMENT_METADATA_ICC, draft.icc);
	}
	if (status == DD_OK)
	{
		status = document_retain(d, LF_DOCUMENT_METADATA_PHOTOSHOP, draft.photoshop);
	}
	if (status == DD_OK && d->output->metadata_complete != NULL)
	{
		d->output->metadata_complete(d->output->ctx);
	}
	return status;
}

static dd_status document_dispatch(lf_document_decode* d, lf_image_format format)
{
	switch (format)
	{
	case LF_IMAGE_FORMAT_PCX: return lf_document_pcx(d);
	case LF_IMAGE_FORMAT_BMP: return lf_document_bmp(d);
	case LF_IMAGE_FORMAT_WPG: return lf_document_wpg(d);
	case LF_IMAGE_FORMAT_PSD: return lf_document_psd(d);
	case LF_IMAGE_FORMAT_JPEG: return lf_document_jpeg(d);
	case LF_IMAGE_FORMAT_PNG: return lf_document_png(d);
	case LF_IMAGE_FORMAT_GIF: return lf_document_gif(d);
	case LF_IMAGE_FORMAT_TIFF: return lf_document_tiff(d);
	case LF_IMAGE_FORMAT_UNKNOWN:
	case LF_IMAGE_FORMAT_WEBP:
	case LF_IMAGE_FORMAT_HEIF:
	case LF_IMAGE_FORMAT_JXL: break;
	}
	return lf_document_fail(d, DD_UNSUPPORTED, "this kind of native image is not decoded by libfiles");
}

/* A resource limit the decode met. A reader that met one has said what it was in its own words, and keeps them; the
   framework's text covers a limit no reader named. */
static dd_status document_resource_limit(lf_document_draft* draft)
{
	if (!draft->resource_limit || draft->error_text.len == 0)
	{
		draft->error_text = dd_string_cstr("not enough memory to decode the image");
	}
	draft->resource_limit = true;
	return DD_LIMIT;
}

/* A read that failed: the document is reported as truncated whatever the failure, and says what the failure was.
   Nothing it wrote is taken back. A window a read could not take is a resource limit rather than a truncation. */
static dd_status document_read_failed(lf_document_draft* draft, const lf_file* file)
{
	const dd_status failure = file->failed;

	if (failure == DD_LIMIT || failure == DD_NO_MEMORY)
	{
		return document_resource_limit(draft);
	}
	draft->truncated = true;
	draft->error_text = dd_string_cstr(file->failure_text != NULL ? file->failure_text
	                                   : failure == DD_TRUNCATED  ? "read past the end of the file"
	                                   : failure == DD_TOO_LARGE  ? "read too large to hold"
	                                                              : "the file could not be read");
	return failure == DD_IO ? DD_IO : DD_TRUNCATED;
}

/* The decode's frames and metadata, as the sink is told of them, with its outcome in the draft. */
static dd_status document_run(const dd_file_reader* input, lf_image_format format, const lf_document_sink* output,
                              const lf_document_options* options, const dd_allocator* alloc, dd_arena* arena,
                              lf_document_draft* draft)
{
	lf_file file;
	lf_document_decode d;
	dd_status status;

	lf_file_init_reader(&file, input, arena, 0);
	memset(&d, 0, sizeof d);
	d.input = &file;
	d.output = output;
	d.options = options;
	d.alloc = alloc;
	d.scratch = arena;
	d.result = draft;

	status = lf_document_check_cancel(&d);
	if (status == DD_OK && !options->pixels && format != LF_IMAGE_FORMAT_JPEG && format != LF_IMAGE_FORMAT_PNG &&
	    format != LF_IMAGE_FORMAT_TIFF)
	{
		status = document_metadata_only(&d, format);
	}
	else if (status == DD_OK)
	{
		status = document_dispatch(&d, format);
	}

	if (!lf_file_ok(&file) && !draft->cancelled && !draft->refused)
	{
		status = document_read_failed(draft, &file);
	}
	else if (status == DD_LIMIT)
	{
		status = document_resource_limit(draft);
	}
	if (arena->failed)
	{
		status = document_resource_limit(draft);
		/* A growable scratch's allocator refused, rather than a budget: the memory ran out, not the limit. */
		if (arena->alloc != NULL)
		{
			status = DD_NO_MEMORY;
		}
	}
	return status;
}

dd_status lf_decode_document(const dd_file_reader* input, lf_image_format format, const lf_document_options* options,
                             const dd_allocator* alloc, dd_arena* scratch, const lf_document_sink* sink,
                             lf_document_outcome* out, dd_error* error)
{
	lf_document_options defaults;
	lf_document_draft draft;
	lf_scratch s;
	lf_document_keeper* keeper;
	dd_status status;

	memset(out, 0, sizeof *out);
	if (input == NULL || alloc == NULL || sink == NULL || sink->begin_frame == NULL || sink->row == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT,
		               "the file, an allocator, and a sink that begins frames and takes rows are required");
	}
	if (options == NULL)
	{
		defaults = lf_document_options_default();
		options = &defaults;
	}

	lf_scratch_begin(&s, scratch, alloc);
	memset(&draft, 0, sizeof draft);
	status = document_run(input, format, sink, options, alloc, s.arena, &draft);
	keeper = keeper_of_sink(sink);
	if (keeper != NULL)
	{
		keeper->document.info = draft.info;
		/* A keeper refuses a frame or a block once its budget or its arena is spent, which the decode reports as a
		   resource limit, not as a refusal by the sink. */
		if (keeper->failed)
		{
			draft.refused = false;
			status = document_resource_limit(&draft);
		}
	}

	out->info = draft.info;
	out->warnings = draft.warnings;
	if (status != DD_OK)
	{
		/* The words may lie in scratch, which is given back below. */
		(void)dd_fail(error, status, draft.error_text);
	}
	lf_scratch_end(&s);
	return status;
}
