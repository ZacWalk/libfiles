// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The decode framework: dispatch to each format's decoder, the decoder that keeps codec state between images,
// the sink's memory checked against the frame, the failures every decoder reports the same way, the frame a decode will
// write read without decoding, a decode into the caller's slice, and the mapping of a picture whose ICC profile is not
// sRGB's into sRGB, which every format's picture takes alike once it is written.

#include "libfiles/decode.h"

#include "decode_internal.h"
#include "draft_internal.h"
#include "libfiles/icc.h"
#include "libfiles/scan.h"
#include "pixels_internal.h"
#include "scan_internal.h"

#include <string.h>

uint32_t lf_scale_denominator_for(uint32_t source_width, uint32_t source_height, uint32_t target_width,
                                  uint32_t target_height)
{
	static const uint32_t denominators[3] = {8, 4, 2};
	size_t i;

	if (target_width == 0 && target_height == 0)
	{
		return 1;
	}
	for (i = 0; i < 3; ++i)
	{
		const uint32_t d = denominators[i];
		if (source_width / d >= target_width && source_height / d >= target_height)
		{
			return d;
		}
	}
	return 1;
}

/* n * num / den, rounded to the nearest, half up, as df::mul_div rounds. */
static int64_t mul_div(int64_t n, int64_t num, int64_t den)
{
	return (n * num + den / 2) / den;
}

lf_image_size lf_scaled_size_for(uint32_t source_width, uint32_t source_height, uint32_t target_width,
                                 uint32_t target_height)
{
	const int64_t denominator = 100000;
	lf_image_size source;
	int64_t scale_w;
	int64_t scale_h;
	int64_t scale;
	int64_t width;
	int64_t height;

	source.width = source_width;
	source.height = source_height;
	if (source_width == 0 || source_height == 0 || target_width == 0 || target_height == 0)
	{
		return source;
	}

	scale_w = mul_div(target_width, denominator, source_width);
	scale_h = mul_div(target_height, denominator, source_height);
	scale = scale_w < scale_h ? scale_w : scale_h;
	width = mul_div(source_width, scale, denominator);
	height = mul_div(source_height, scale, denominator);
	if (width < 1)
	{
		width = 1;
	}
	if (height < 1)
	{
		height = 1;
	}

	if (width < (int64_t)source_width || height < (int64_t)source_height)
	{
		lf_image_size fitted;
		fitted.width = (uint32_t)width;
		fitted.height = (uint32_t)height;
		return fitted;
	}
	return source;
}

/* ---- What every decoder reports the same way
   ----------------------------------------------------------------------- */

dd_status lf_decode_fail(lf_decode_context* context, dd_status status, const char* text)
{
	context->out->error_text = dd_string_cstr(text);
	return status;
}

void lf_decode_warn(lf_decode_context* context, dd_string text)
{
	context->out->warnings += 1;
	if (context->sink->warning != NULL)
	{
		context->sink->warning(context->sink->ctx, text);
	}
}

bool lf_decode_accept(lf_decode_context* context, const lf_frame_info* frame)
{
	context->out->frame = *frame;
	context->out->frame.exif = dd_view_u8_make(NULL, 0);
	if (context->sink->accept == NULL || context->sink->accept(context->sink->ctx, frame))
	{
		return true;
	}
	context->out->refused = true;
	return false;
}

dd_status lf_decode_allocate(lf_decode_context* context, const lf_frame_info* frame, lf_frame_memory* out)
{
	dd_image_slice slice;

	context->out->frame = *frame;
	context->out->frame.exif = dd_view_u8_make(NULL, 0);
	slice = context->sink->allocate(context->sink->ctx, frame);
	if (slice.pixels == NULL)
	{
		context->out->refused = true;
		return DD_REFUSED;
	}
	if (slice.format != frame->format)
	{
		return lf_decode_fail(context, DD_INVALID_ARGUMENT, "the sink's memory is not in the format of the frame");
	}
	if (!lf_image_slice_fits(&slice, frame->format, frame->width, frame->height))
	{
		return lf_decode_fail(context, DD_TOO_SMALL, "the sink's memory cannot hold the frame");
	}

	context->out->memory = slice;
	out->slice = slice;
	out->pixels = slice.pixels;
	out->stride = (size_t)slice.stride;
	out->chroma = NULL;
	out->chroma_stride = 0;
	if (frame->format == DD_PIXEL_NV12)
	{
		/* The chroma follows the slice's own luma, which may be taller than the frame. */
		out->chroma = slice.chroma != NULL ? slice.chroma : slice.pixels + (size_t)slice.height * (size_t)slice.stride;
		out->chroma_stride = slice.chroma != NULL ? (size_t)slice.chroma_stride : (size_t)slice.stride;
	}
	return DD_OK;
}

bool lf_decode_cancelled(lf_decode_context* context)
{
	if (context->sink->cancelled == NULL || !context->sink->cancelled(context->sink->ctx))
	{
		return false;
	}
	context->out->cancelled = true;
	return true;
}

/* ---- One frame
   ------------------------------------------------------------------------------------------------------ */

/* The colour profile the file's own scan finds, in arena. Empty when the file has none, or its scan does not finish. */
static dd_view_u8 scanned_profile(const dd_file_reader* file, dd_arena* arena)
{
	lf_file f;
	lf_scan_draft draft;

	memset(&draft, 0, sizeof draft);
	lf_file_init_reader(&f, file, arena, 0);
	if (lf_scan_draft_file(&f, NULL, arena, &draft) != DD_OK)
	{
		return dd_view_u8_make(NULL, 0);
	}
	return draft.icc;
}

/* A failed read of the file: the decode is reported as cut short, and nothing it wrote is kept. */
static dd_status read_failed(lf_decode_draft* draft, const lf_file* file)
{
	memset(&draft->frame, 0, sizeof draft->frame);
	draft->refused = false;
	draft->cancelled = false;
	draft->truncated = true;
	draft->error_text = dd_string_cstr("the file is cut short");
	return file->failed;
}

static dd_status run_decoder(lf_decode_context* context, lf_image_format format)
{
	switch (format)
	{
	case LF_IMAGE_FORMAT_PSD: return lf_decode_psd(context);
	case LF_IMAGE_FORMAT_JPEG: return lf_decode_jpeg(context);
	case LF_IMAGE_FORMAT_PNG: return lf_decode_png(context);
	case LF_IMAGE_FORMAT_WEBP: return lf_decode_webp(context);
	case LF_IMAGE_FORMAT_HEIF: return lf_decode_heif(context);
	case LF_IMAGE_FORMAT_JXL: return lf_decode_jxl(context);
	case LF_IMAGE_FORMAT_UNKNOWN:
	case LF_IMAGE_FORMAT_GIF:
	case LF_IMAGE_FORMAT_BMP:
	case LF_IMAGE_FORMAT_TIFF:
	case LF_IMAGE_FORMAT_PCX:
	case LF_IMAGE_FORMAT_WPG: break;
	}
	return lf_decode_fail(context, DD_UNSUPPORTED, "this kind of image is not decoded by libfiles");
}

static dd_status decode_frame(lf_decoder* decoder, const dd_file_reader* file, const lf_decode_options* options,
                              const dd_allocator* alloc, dd_arena* arena, const lf_image_sink* sink,
                              lf_decode_draft* draft)
{
	lf_file f;
	uint8_t head[16];
	size_t head_len;
	lf_image_format format;
	lf_decode_options effective;
	dd_view_u8 profile = dd_view_u8_make(NULL, 0);
	lf_decode_context context;
	dd_status status;

	lf_file_init_reader(&f, file, arena, 0);
	head_len = f.size < sizeof head ? (size_t)f.size : sizeof head;
	memset(head, 0, sizeof head);
	lf_file_read(&f, 0, lf_slice_u8_make(head, head_len));
	if (!lf_file_ok(&f))
	{
		return read_failed(draft, &f);
	}

	format = options->source_format != LF_IMAGE_FORMAT_UNKNOWN
	             ? options->source_format
	             : lf_detect_image_format(lf_view_u8_make(head, head_len));

	/* The profile the format's own scan finds, where it needs mapping and the picture is a colour one: a gain map is
	   not. NV12 is not mapped, so the decoder writes RGB instead. */
	effective = *options;
	if (options->map_to_srgb && !options->heif_gain_map)
	{
		const dd_view_u8 found = scanned_profile(file, arena);
		if (arena->failed)
		{
			draft->error_text = dd_string_cstr("out of memory");
			return lf_arena_status(arena);
		}
		if (lf_icc_maps_to_srgb(found, arena))
		{
			profile = found;
			effective.allow_nv12 = false;
		}
	}

	context.file = &f;
	context.sink = sink;
	context.options = &effective;
	context.alloc = alloc;
	context.scratch = arena;
	context.decoder = decoder;
	context.out = draft;
	status = run_decoder(&context, format);

	if (!lf_file_ok(&f))
	{
		return read_failed(draft, &f);
	}

	/* A refusal or a cancellation says nothing of why: only a failure names itself. */
	if (status != DD_OK && status != DD_REFUSED && status != DD_CANCELLED && draft->error_text.len == 0)
	{
		draft->error_text = dd_string_cstr("the image could not be decoded");
	}

	/* An HDR picture is described by its own colour, which its mapping or its signal already answers. */
	if (status == DD_OK && profile.len != 0 && !draft->frame.tone_mapped && !draft->frame.has_hdr &&
	    draft->memory.pixels != NULL)
	{
		const dd_image_view view = lf_frame_info_view(&draft->frame, draft->memory);
		const dd_status mapped = lf_map_icc_to_srgb(&view, profile, arena, draft->memory, NULL);

		draft->frame.profile_mapped = mapped == DD_OK;
		if (mapped == DD_NO_MEMORY || mapped == DD_LIMIT)
		{
			draft->error_text = dd_string_cstr("out of memory");
			status = mapped;
		}
	}
	return status;
}

/* ---- The decoder's block
   ------------------------------------------------------------------------------------------ */

/* Where libjpeg's state begins in a decoder's block: past the struct, at 8. */
static size_t decoder_head(void)
{
	return (sizeof(struct lf_decoder) + 7u) & ~(size_t)7u;
}

size_t lf_decoder_size(void)
{
	return decoder_head() + lf_jpeg_state_size();
}

dd_status lf_decoder_init(dd_slice_u8 block, lf_decoder** out)
{
	const size_t size = lf_decoder_size();
	lf_decoder* decoder;

	if (block.p == NULL || block.len < size || ((uintptr_t)block.p & 7u) != 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(block.p, 0, size);
	decoder = (lf_decoder*)(void*)block.p;
	decoder->size = size;
	decoder->jpeg = lf_jpeg_state_size() != 0 ? (lf_jpeg_state*)(void*)(block.p + decoder_head()) : NULL;
	decoder->jpeg_ready = false;
	*out = decoder;
	return DD_OK;
}

dd_status lf_decoder_create(const dd_allocator* alloc, lf_decoder** out)
{
	const size_t size = lf_decoder_size();
	uint8_t* p = (uint8_t*)dd_alloc(alloc, size);
	dd_status status;

	if (p == NULL)
	{
		return DD_NO_MEMORY;
	}
	status = lf_decoder_init(dd_slice_u8_make(p, size), out);
	if (status != DD_OK)
	{
		dd_free(alloc, p, size);
	}
	return status;
}

void lf_decoder_close(lf_decoder* decoder)
{
	if (decoder == NULL)
	{
		return;
	}
	if (decoder->jpeg_ready)
	{
		lf_jpeg_state_close(decoder->jpeg);
		decoder->jpeg_ready = false;
	}
}

void lf_decoder_destroy(lf_decoder* decoder, const dd_allocator* alloc)
{
	if (decoder == NULL)
	{
		return;
	}
	lf_decoder_close(decoder);
	dd_free(alloc, decoder, decoder->size);
}

/* ---- The public calls
   --------------------------------------------------------------------------------------------- */

dd_status lf_decoder_decode(lf_decoder* decoder, const dd_file_reader* file, const lf_decode_options* options,
                            const dd_allocator* alloc, dd_arena* scratch, const lf_image_sink* sink,
                            lf_decode_outcome* out, dd_error* error)
{
	lf_decode_options defaults;
	lf_scratch s;
	lf_decode_draft draft;
	dd_status status;

	memset(out, 0, sizeof *out);
	if (decoder == NULL || file == NULL || alloc == NULL || sink == NULL || sink->allocate == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT,
		               "the decoder, the file, an allocator and a sink that allocates are all required");
	}
	if (options == NULL)
	{
		defaults = lf_decode_options_default();
		options = &defaults;
	}

	lf_scratch_begin(&s, scratch, alloc);
	memset(&draft, 0, sizeof draft);
	status = decode_frame(decoder, file, options, alloc, s.arena, sink, &draft);
	if (s.arena->failed)
	{
		status = lf_arena_status(s.arena);
		draft.error_text = dd_string_cstr("out of memory");
	}

	out->frame = draft.frame;
	out->frame.exif = dd_view_u8_make(NULL, 0);
	out->warnings = draft.warnings;
	out->truncated = draft.truncated;
	if (status != DD_OK)
	{
		/* The words may lie in scratch, which is given back below. */
		(void)dd_fail(error, status, draft.error_text);
	}
	lf_scratch_end(&s);
	return status;
}

dd_status lf_decode(const dd_file_reader* file, const lf_decode_options* options, const dd_allocator* alloc,
                    dd_arena* scratch, const lf_image_sink* sink, lf_decode_outcome* out, dd_error* error)
{
	lf_scratch s;
	lf_decoder* decoder = NULL;
	uint8_t* block;
	dd_status status;

	memset(out, 0, sizeof *out);
	if (alloc == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "an allocator is required");
	}

	/* The decoder of its own lives in the scratch the decode works in, under the decode's own mark. */
	lf_scratch_begin(&s, scratch, alloc);
	block = (uint8_t*)dd_arena_alloc(s.arena, lf_decoder_size(), 8);
	if (block == NULL)
	{
		status = lf_arena_status(s.arena);
		lf_scratch_end(&s);
		return lf_fail(error, status, "out of memory");
	}
	status = lf_decoder_init(dd_slice_u8_make(block, lf_decoder_size()), &decoder);
	if (status == DD_OK)
	{
		status = lf_decoder_decode(decoder, file, options, alloc, s.arena, sink, out, error);
		lf_decoder_close(decoder);
	}
	lf_scratch_end(&s);
	return status;
}

/* A sink that records the frame it is told of and refuses it: what a decode would write, read without decoding. */
typedef struct probe_sink
{
	lf_frame_info frame;
	bool told;
} probe_sink;

static bool probe_accept(void* ctx, const lf_frame_info* frame)
{
	probe_sink* probe = (probe_sink*)ctx;
	probe->frame = *frame;
	probe->told = true;
	return false;
}

static dd_image_slice probe_allocate(void* ctx, const lf_frame_info* frame)
{
	probe_sink* probe = (probe_sink*)ctx;
	dd_image_slice none;

	memset(&none, 0, sizeof none);
	probe->frame = *frame;
	probe->told = true;
	return none;
}

dd_status lf_decode_info(const dd_file_reader* file, const lf_decode_options* options, const dd_allocator* alloc,
                         dd_arena* scratch, lf_frame_info* out, dd_error* error)
{
	probe_sink probe;
	lf_image_sink sink;
	lf_decode_outcome outcome;
	dd_error inner;
	dd_status status;

	memset(&probe, 0, sizeof probe);
	memset(&sink, 0, sizeof sink);
	sink.ctx = &probe;
	sink.accept = probe_accept;
	sink.allocate = probe_allocate;
	inner.status = DD_OK;
	inner.text[0] = '\0';

	status = lf_decode(file, options, alloc, scratch, &sink, &outcome, &inner);
	if (status == DD_REFUSED && probe.told)
	{
		*out = probe.frame;
		out->exif = dd_view_u8_make(NULL, 0);
		return DD_OK;
	}
	if (status == DD_OK || status == DD_REFUSED)
	{
		return lf_fail(error, DD_MALFORMED, "the image says nothing of the frame it holds");
	}
	if (error != NULL)
	{
		*error = inner;
	}
	return status;
}

/* A sink over the caller's slice. */
static dd_image_slice into_allocate(void* ctx, const lf_frame_info* frame)
{
	(void)frame;
	return *(const dd_image_slice*)ctx;
}

dd_status lf_decode_into(const dd_file_reader* file, const lf_decode_options* options, const dd_allocator* alloc,
                         dd_arena* scratch, dd_image_slice target, lf_decode_outcome* out, dd_error* error)
{
	lf_image_sink sink;

	if (target.pixels == NULL)
	{
		memset(out, 0, sizeof *out);
		return lf_fail(error, DD_INVALID_ARGUMENT, "the slice holds no memory to decode into");
	}
	memset(&sink, 0, sizeof sink);
	sink.ctx = &target;
	sink.allocate = into_allocate;
	return lf_decode(file, options, alloc, scratch, &sink, out, error);
}
