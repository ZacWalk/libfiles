// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Decoding a WebP with libwebp into memory the caller provides: B8G8R8A8 where the image has alpha and
// B8G8R8X8 where it has none; reduced by libwebp's scaler while it decodes, to the size lf_scaled_size_for gives; or,
// for an opaque lossy image the caller takes as NV12, its own limited-range YCbCr, an odd edge cropped. An animation
// gives its first frame as its canvas shows it, unreduced. The orientation is read through libwebp's mux. A fenced
// adapter: libwebp allocates its own working memory, and has no hook to take the caller's; it writes the pixels
// straight into the caller's memory.

#include "decode_internal.h"

#include "libfiles/scan.h"
#include "pixels_internal.h"

#include <webp/decode.h>
#include <webp/demux.h>
#include <webp/mux.h>

#include <string.h>

static const uint8_t exif_signature[6] = {'E', 'x', 'i', 'f', 0, 0};

/* The file's first EXIF chunk, as libwebp's mux finds it - only in a file the mux can read whole - less a JPEG
   "Exif\0\0" signature if one leads it. It lies in the file's memory. */
static dd_view_u8 webp_exif_chunk(dd_view_u8 file)
{
	WebPData data;
	WebPMux* mux;
	dd_view_u8 exif = dd_view_u8_make(NULL, 0);
	uint32_t flags = 0;

	data.bytes = file.p;
	data.size = file.len;
	mux = WebPMuxCreate(&data, 0);
	if (mux == NULL)
	{
		return exif;
	}

	(void)WebPMuxGetFeatures(mux, &flags);
	if ((flags & (uint32_t)EXIF_FLAG) != 0)
	{
		WebPData chunk;

		memset(&chunk, 0, sizeof chunk);
		if (WebPMuxGetChunk(mux, "EXIF", &chunk) == WEBP_MUX_OK)
		{
			exif = dd_view_u8_make(chunk.bytes, chunk.size);
			if (exif.len >= sizeof exif_signature && memcmp(exif.p, exif_signature, sizeof exif_signature) == 0)
			{
				exif = lf_view_u8_from(exif, sizeof exif_signature);
			}
		}
	}

	WebPMuxDelete(mux);
	return exif;
}

static dd_status webp_fail(lf_decode_context* context, VP8StatusCode status)
{
	context->out->truncated = status == VP8_STATUS_NOT_ENOUGH_DATA;
	if (status == VP8_STATUS_OUT_OF_MEMORY)
	{
		return lf_decode_fail(context, DD_NO_MEMORY, "libwebp ran out of memory");
	}
	if (status == VP8_STATUS_INVALID_PARAM)
	{
		return lf_decode_fail(context, DD_INVALID_ARGUMENT, "libwebp was given an invalid parameter");
	}
	if (status == VP8_STATUS_BITSTREAM_ERROR)
	{
		return lf_decode_fail(context, DD_MALFORMED, "the WebP bitstream is malformed");
	}
	if (status == VP8_STATUS_UNSUPPORTED_FEATURE)
	{
		return lf_decode_fail(context, DD_UNSUPPORTED,
		                      "the WebP uses a feature libwebp's still decoder does not read, an animation say");
	}
	if (status == VP8_STATUS_NOT_ENOUGH_DATA)
	{
		return lf_decode_fail(context, DD_TRUNCATED, "the file is cut short");
	}
	return lf_decode_fail(context, DD_MALFORMED, "libwebp could not decode the image");
}

/* libwebp writes the two chroma planes apart; NV12 interleaves them in its chroma plane. */
static VP8StatusCode webp_decode_nv12(lf_decode_context* context, dd_view_u8 file, const lf_frame_memory* pixels,
                                      uint32_t even_width, uint32_t even_height)
{
	const size_t chroma_width = even_width / 2;
	const size_t chroma_height = even_height / 2;
	const size_t chroma_size = chroma_width * chroma_height;
	dd_slice_u8 chroma = dd_arena_bytes(context->scratch, chroma_size * 2);
	uint8_t* u;
	uint8_t* v;
	WebPDecoderConfig config;
	size_t y;
	VP8StatusCode status;

	if (chroma.p == NULL || pixels->stride > (size_t)INT32_MAX)
	{
		return VP8_STATUS_OUT_OF_MEMORY;
	}
	u = chroma.p;
	v = u + chroma_size;
	if (WebPInitDecoderConfig(&config) == 0)
	{
		return VP8_STATUS_INVALID_PARAM;
	}

	/* A crop origin has to be even for 4:2:0 chroma to stay aligned, which zero is. */
	config.options.use_cropping = 1;
	config.options.crop_width = (int)even_width;
	config.options.crop_height = (int)even_height;

	config.output.colorspace = MODE_YUV;
	config.output.is_external_memory = 1;
	config.output.u.YUVA.y = pixels->pixels;
	config.output.u.YUVA.y_stride = (int)pixels->stride;
	config.output.u.YUVA.y_size = pixels->stride * even_height;
	config.output.u.YUVA.u = u;
	config.output.u.YUVA.u_stride = (int)chroma_width;
	config.output.u.YUVA.u_size = chroma_size;
	config.output.u.YUVA.v = v;
	config.output.u.YUVA.v_stride = (int)chroma_width;
	config.output.u.YUVA.v_size = chroma_size;

	status = WebPDecode(file.p, file.len, &config);
	WebPFreeDecBuffer(&config.output);
	if (status != VP8_STATUS_OK)
	{
		return status;
	}

	for (y = 0; y < chroma_height; ++y)
	{
		uint8_t* dst = lf_frame_chroma_row(pixels, (uint32_t)y);
		const uint8_t* src_u = u + y * chroma_width;
		const uint8_t* src_v = v + y * chroma_width;
		size_t x;

		for (x = 0; x < chroma_width; ++x)
		{
			dst[x * 2] = src_u[x];
			dst[x * 2 + 1] = src_v[x];
		}
	}
	return VP8_STATUS_OK;
}

/* BGRA, opaque images writing 255 in the fourth byte, reduced by libwebp's scaler when the frame is smaller than the
   source. */
static VP8StatusCode webp_decode_bgra(dd_view_u8 file, const lf_frame_memory* pixels, const lf_frame_info* frame)
{
	WebPDecoderConfig config;
	VP8StatusCode status;

	if (WebPInitDecoderConfig(&config) == 0 || pixels->stride > (size_t)INT32_MAX)
	{
		return VP8_STATUS_INVALID_PARAM;
	}
	if (frame->width != frame->source_width || frame->height != frame->source_height)
	{
		config.options.use_scaling = 1;
		config.options.scaled_width = (int)frame->width;
		config.options.scaled_height = (int)frame->height;
	}

	config.output.colorspace = MODE_BGRA;
	config.output.is_external_memory = 1;
	config.output.u.RGBA.rgba = pixels->pixels;
	config.output.u.RGBA.stride = (int)pixels->stride;
	config.output.u.RGBA.size = pixels->stride * frame->height;

	status = WebPDecode(file.p, file.len, &config);
	WebPFreeDecBuffer(&config.output);
	return status;
}

/* An animation's first frame as its canvas shows once that frame is drawn, which libwebp's animation decoder
   composites, copied to the caller's rows at the canvas's size: the animation decoder does not scale. A canvas the
   frame leaves uncovered is transparent; an opaque image writes 255 there all the same, as the fourth byte says
   nothing. */
static VP8StatusCode webp_decode_first_frame(dd_view_u8 file, const lf_frame_memory* pixels, const lf_frame_info* frame)
{
	WebPAnimDecoderOptions options;
	WebPData data;
	WebPAnimDecoder* decoder;
	WebPAnimInfo info;
	uint8_t* canvas = NULL;
	int timestamp = 0;
	size_t row_bytes;
	uint32_t y;

	if (WebPAnimDecoderOptionsInit(&options) == 0)
	{
		return VP8_STATUS_INVALID_PARAM;
	}
	options.color_mode = MODE_BGRA;
	options.use_threads = 0;

	data.bytes = file.p;
	data.size = file.len;
	decoder = WebPAnimDecoderNew(&data, &options);

	/* The demuxer reads only a whole file, so one cut short is told by the size its header gives. */
	if (decoder == NULL)
	{
		const uint64_t declared = file.len >= 8 ? ((uint64_t)file.p[4] | (uint64_t)file.p[5] << 8 |
		                                           (uint64_t)file.p[6] << 16 | (uint64_t)file.p[7] << 24) +
		                                              8u
		                                        : 0u;
		return declared > (uint64_t)file.len ? VP8_STATUS_NOT_ENOUGH_DATA : VP8_STATUS_BITSTREAM_ERROR;
	}

	if (WebPAnimDecoderGetInfo(decoder, &info) == 0 || info.canvas_width != frame->width ||
	    info.canvas_height != frame->height || WebPAnimDecoderGetNext(decoder, &canvas, &timestamp) == 0)
	{
		WebPAnimDecoderDelete(decoder);
		return VP8_STATUS_BITSTREAM_ERROR;
	}

	row_bytes = (size_t)frame->width * 4u;
	for (y = 0; y < frame->height; ++y)
	{
		uint8_t* row = lf_frame_row(pixels, y);
		size_t x;

		memcpy(row, canvas + (size_t)y * row_bytes, row_bytes);
		if (frame->format == DD_PIXEL_BGRX8)
		{
			for (x = 3; x < row_bytes; x += 4)
			{
				row[x] = 0xFF;
			}
		}
	}

	WebPAnimDecoderDelete(decoder);
	return VP8_STATUS_OK;
}

/* The size a target asks a still to be written at: lf_scaled_size_for's, or rounded down into the target's bounds where
   the options ask for that. */
static lf_image_size webp_target_size(const lf_decode_options* options, uint32_t width, uint32_t height)
{
	lf_image_size scaled = lf_scaled_size_for(width, height, options->target_width, options->target_height);

	if (options->round_webp_size_down && options->target_width != 0 && options->target_height != 0)
	{
		double scale = 1.0;
		const double width_scale = (double)options->target_width / (double)width;
		const double height_scale = (double)options->target_height / (double)height;
		uint32_t w;
		uint32_t h;

		if (width_scale < scale)
		{
			scale = width_scale;
		}
		if (height_scale < scale)
		{
			scale = height_scale;
		}
		w = (uint32_t)((double)width * scale);
		h = (uint32_t)((double)height * scale);
		scaled.width = w > 1u ? w : 1u;
		scaled.height = h > 1u ? h : 1u;
	}
	return scaled;
}

dd_status lf_decode_webp(lf_decode_context* context)
{
	dd_view_u8 file = lf_file_resident(context->file);
	WebPBitstreamFeatures features;
	VP8StatusCode status;
	uint32_t width;
	uint32_t height;
	lf_image_size scaled;
	bool is_scaled;
	bool nv12;
	lf_frame_info frame;
	dd_view_u8 exif;
	lf_exif_summary summary;
	lf_frame_memory pixels;
	VP8StatusCode decoded;
	dd_status allocated;

	if (file.len == 0 && context->file->size != 0)
	{
		const uint64_t size = context->file->size;
		dd_slice_u8 copy;

		if (size > (uint64_t)SIZE_MAX)
		{
			return lf_decode_fail(context, DD_TOO_LARGE, "the WebP is too large to hold");
		}
		copy = dd_arena_bytes(context->scratch, (size_t)size);
		if (copy.p == NULL)
		{
			return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
		}
		lf_file_read(context->file, 0, copy);
		if (!lf_file_ok(context->file))
		{
			return context->file->failed;
		}
		file = lf_slice_u8_view(copy);
	}

	status = WebPGetFeatures(file.p, file.len, &features);
	if (status != VP8_STATUS_OK)
	{
		return webp_fail(context, status);
	}

	width = (uint32_t)features.width;
	height = (uint32_t)features.height;
	if (features.has_animation)
	{
		scaled.width = width;
		scaled.height = height;
	}
	else
	{
		scaled = webp_target_size(context->options, width, height);
	}
	is_scaled = scaled.width != width || scaled.height != height;

	/* A reduced decode takes the packed path: NV12 exists to hand a renderer its native planes. */
	nv12 = context->options->allow_nv12 && features.format == 1 && !features.has_alpha && !features.has_animation &&
	       width >= 2 && height >= 2 && !is_scaled;

	memset(&frame, 0, sizeof frame);
	frame.scale_denominator = 1;
	frame.source_width = width;
	frame.source_height = height;
	frame.width = nv12 ? width & ~1u : scaled.width;
	frame.height = nv12 ? height & ~1u : scaled.height;
	frame.format = nv12 ? DD_PIXEL_NV12 : features.has_alpha ? DD_PIXEL_BGRA8 : DD_PIXEL_BGRX8;
	frame.limited_range = nv12;

	exif = webp_exif_chunk(file);
	summary = lf_summarize_exif(exif);
	frame.orientation = summary.has_orientation ? lf_orientation_or_upright(summary.orientation)
	                                            : DD_ORIENTATION_TOP_LEFT;
	frame.exif = exif;

	allocated = lf_decode_allocate(context, &frame, &pixels);
	if (allocated != DD_OK)
	{
		return allocated;
	}

	if (nv12)
	{
		decoded = webp_decode_nv12(context, file, &pixels, frame.width, frame.height);
	}
	else if (features.has_animation)
	{
		decoded = webp_decode_first_frame(file, &pixels, &frame);
	}
	else
	{
		decoded = webp_decode_bgra(file, &pixels, &frame);
	}

	if (decoded != VP8_STATUS_OK)
	{
		return webp_fail(context, decoded);
	}
	return DD_OK;
}
