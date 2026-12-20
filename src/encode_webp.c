// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding a WebP with libwebp - lossless, or lossy from packed pixels or straight from NV12 planes - its ICC
// profile, EXIF and XMP muxed in, and reading how one was compressed, so that it can be written again as it was. A
// fenced adapter to libwebp, which allocates its own working memory and has no hook to take the caller's; the bitstream
// it writes goes into scratch, and the muxed file to the caller's writer.

#include "libfiles/encode.h"

#include "encode_internal.h"
#include "pixels_internal.h"
#include "write_internal.h"

#include <extras/extras.h>
#include <webp/encode.h>
#include <webp/mux.h>

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The first failure an encode meets is the one it answers; the rest are not reported. */
typedef struct webp_failure
{
	dd_status status; /* DD_OK until a failure */
	char text[256];
} webp_failure;

static void webp_fail(webp_failure* f, dd_status status, const char* text)
{
	if (f->status != DD_OK)
	{
		return;
	}
	f->status = status;
	(void)snprintf(f->text, sizeof f->text, "%s", text);
}

/* VP8 encodes YCbCr 4:2:0, so libwebp converts any ARGB picture it is given back to planes before it starts. An NV12
   image already is those planes, and handing them over directly skips both that conversion and the one a JPEG decode
   did to produce packed pixels in the first place.

   The one thing that does not carry over is range. libwebp's YUV is limited-range BT.601 and VP8 signals no range at
   all, so every decoder applies the limited-range inverse - a full-range source handed over untouched comes back with
   crushed blacks and blown highlights. */
static bool import_nv12(WebPPicture* picture, const dd_image_view* image)
{
	const bool full_range = !image->limited_range;
	const lf_plane chroma_plane = lf_chroma_of(image);
	const uint32_t width = (uint32_t)image->width;
	const uint32_t height = (uint32_t)image->height;
	uint8_t luma_map[256];
	uint8_t chroma_map[256];
	uint32_t i;
	uint32_t x;
	uint32_t y;

	picture->use_argb = 0;
	picture->colorspace = WEBP_YUV420;
	if (WebPPictureAlloc(picture) == 0 || picture->y_stride <= 0 || picture->uv_stride <= 0)
	{
		return false;
	}

	/* 219 of 256 luma codes and 224 chroma codes, offset to 16. Rounded in floating point because integer division
	   truncates toward zero, which biases the whole lower half of the chroma range by a code. Built once rather than
	   per sample - a thumbnail is far more pixels than entries. */
	for (i = 0; i < 256; ++i)
	{
		if (full_range)
		{
			const int32_t luma = 16 + (int32_t)lround((double)i * 219.0 / 255.0);
			const int32_t chroma = 128 + (int32_t)lround(((double)i - 128.0) * 224.0 / 255.0);
			luma_map[i] = (uint8_t)(luma < 16 ? 16 : luma > 235 ? 235 : luma);
			chroma_map[i] = (uint8_t)(chroma < 16 ? 16 : chroma > 240 ? 240 : chroma);
		}
		else
		{
			luma_map[i] = (uint8_t)i;
			chroma_map[i] = (uint8_t)i;
		}
	}

	for (y = 0; y < height; ++y)
	{
		const uint8_t* src = lf_row_of(image, y);
		uint8_t* dst = picture->y + (size_t)picture->y_stride * y;

		for (x = 0; x < width; ++x)
		{
			dst[x] = luma_map[src[x]];
		}
	}

	/* NV12 interleaves U and V; libwebp wants them apart, so the de-interleave rides along with the range map rather
	   than costing a pass of its own. */
	for (y = 0; y < height / 2; ++y)
	{
		const uint8_t* src = chroma_plane.pixels + chroma_plane.stride * y;
		uint8_t* dst_u = picture->u + (size_t)picture->uv_stride * y;
		uint8_t* dst_v = picture->v + (size_t)picture->uv_stride * y;

		for (x = 0; x < width / 2; ++x)
		{
			dst_u[x] = chroma_map[src[x * 2]];
			dst_v[x] = chroma_map[src[x * 2 + 1]];
		}
	}
	return true;
}

/* Where libwebp's bitstream is written: bytes grown in scratch. */
typedef struct webp_output
{
	dd_arena* arena;
	lf_byte_list bytes;
} webp_output;

static int webp_write(const uint8_t* data, size_t data_size, const WebPPicture* picture)
{
	webp_output* output = (webp_output*)picture->custom_ptr;
	return lf_byte_list_append(output->arena, &output->bytes, dd_view_u8_make(data, data_size)) ? 1 : 0;
}

/* The mux's chunk writer: the chunks of one encode, and whether every one so far went in. */
typedef struct webp_chunks
{
	WebPMux* mux;
	bool metadata_ok;
	webp_failure* failure;
	dd_string refuse;
} webp_chunks;

static void webp_set_chunk(webp_chunks* c, const char fourcc[4], dd_view_u8 bytes)
{
	WebPData chunk_data;
	WebPMuxError err;
	char text[128];

	if (c->refuse.len == 4 && memcmp(c->refuse.p, fourcc, 4) == 0)
	{
		(void)snprintf(text, sizeof text, "webp %.4s chunk insertion failed by test hook", fourcc);
		webp_fail(c->failure, DD_MALFORMED, text);
		c->metadata_ok = false;
		return;
	}
	chunk_data.bytes = bytes.p;
	chunk_data.size = bytes.len;
	err = WebPMuxSetChunk(c->mux, fourcc, &chunk_data, 0);
	if (err != WEBP_MUX_OK)
	{
		(void)snprintf(text, sizeof text, "webp %.4s chunk insertion failed with error %" PRId32, fourcc, (int32_t)err);
		webp_fail(c->failure, DD_MALFORMED, text);
		c->metadata_ok = false;
	}
}

/* libwebp's settings for the options. */
static void webp_configure(WebPConfig* config, const lf_webp_options* options)
{
	if (options->lossless)
	{
		if (options->method >= 0)
		{
			config->lossless = 1;
			config->quality = (float)options->quality;
			config->method = (int)options->method;
		}
		else
		{
			(void)WebPConfigLosslessPreset(config, 7);
		}
		config->thread_level = 1;
	}
	else
	{
		/* A thumbnail is a rebuildable cache entry written for every indexed item, so it takes a much cheaper search
		   than a file the user asked to save. */
		config->thread_level = options->fast ? 0 : 1;
		config->lossless = 0;
		config->quality = (float)options->quality;
		config->method = options->method >= 0 ? (int)options->method : options->fast ? 2 : 6;
		config->use_sharp_yuv = options->fast ? 0 : 1;
		/* https://groups.google.com/a/webmproject.org/forum/#!topic/webp-discuss/7dV1qXrdQ2Y */
		config->alpha_quality = options->lossy_alpha ? (int)options->quality : 100;
	}
	config->exact = options->exact ? 1 : 0;
}

/* The metadata's chunks, into the mux beside the image. */
static void webp_set_metadata(webp_chunks* chunks, const lf_embedded_metadata* metadata, dd_orientation orientation,
                              dd_arena* arena)
{
	if (metadata->icc.len != 0)
	{
		webp_set_chunk(chunks, "ICCP", metadata->icc);
	}
	if (metadata->exif.len != 0)
	{
		const size_t skip = lf_is_exif_signature(metadata->exif) ? sizeof lf_encode_exif_signature : 0;
		webp_set_chunk(chunks, "EXIF", lf_view_u8_from(metadata->exif, skip));
	}
	else if (orientation != DD_ORIENTATION_TOP_LEFT)
	{
		const dd_view_u8 rotate_exif = lf_encode_orientation_exif(arena, lf_orientation_number(orientation));
		if (rotate_exif.p == NULL)
		{
			webp_fail(chunks->failure, lf_arena_status(arena), "out of memory");
		}
		else
		{
			webp_set_chunk(chunks, "EXIF", rotate_exif);
		}
	}
	if (metadata->xmp.len != 0)
	{
		webp_set_chunk(chunks, "XMP ", metadata->xmp);
	}
}

/* The encoded bitstream muxed with the metadata, the file copied into scratch. */
static dd_view_u8 webp_mux(WebPMux* mux, dd_view_u8 bitstream, const lf_embedded_metadata* metadata,
                           dd_orientation orientation, const lf_webp_options* options, dd_arena* arena,
                           webp_failure* failure)
{
	WebPData image_data;
	WebPMuxError err;
	webp_chunks chunks;
	WebPData output_data;
	dd_view_u8 encoded = dd_view_u8_make(NULL, 0);
	char text[128];

	image_data.bytes = bitstream.p;
	image_data.size = bitstream.len;
	err = WebPMuxSetImage(mux, &image_data, 0);
	if (err != WEBP_MUX_OK)
	{
		(void)snprintf(text, sizeof text, "webp image insertion failed with error %" PRId32, (int32_t)err);
		webp_fail(failure, DD_MALFORMED, text);
		return encoded;
	}

	chunks.mux = mux;
	chunks.metadata_ok = true;
	chunks.failure = failure;
	chunks.refuse = options->refuse_chunk;
	webp_set_metadata(&chunks, metadata, orientation, arena);
	if (!chunks.metadata_ok)
	{
		return encoded;
	}

	WebPDataInit(&output_data);
	err = WebPMuxAssemble(mux, &output_data);
	if (err != WEBP_MUX_OK)
	{
		(void)snprintf(text, sizeof text, "webp assembly failed with error %" PRId32, (int32_t)err);
		webp_fail(failure, DD_MALFORMED, text);
		return encoded;
	}
	{
		const dd_slice_u8 copy = dd_arena_bytes(arena, output_data.size);
		if (copy.p == NULL && output_data.size != 0)
		{
			webp_fail(failure, lf_arena_status(arena), "out of memory");
		}
		else
		{
			if (output_data.size != 0)
			{
				memcpy(copy.p, output_data.bytes, output_data.size);
			}
			encoded = dd_slice_u8_view(copy);
		}
	}
	WebPDataClear(&output_data);
	return encoded;
}

/* The picture encoded with the options, its bitstream in output. */
static void webp_encode_picture(WebPPicture* picture, const lf_webp_options* options, webp_output* output,
                                webp_failure* failure)
{
	WebPConfig config;
	char text[128];

	if (WebPConfigInit(&config) == 0)
	{
		webp_fail(failure, DD_UNSUPPORTED, "libwebp's encoder is not the version libfiles was built with");
		return;
	}
	webp_configure(&config, options);
	if (WebPValidateConfig(&config) == 0)
	{
		webp_fail(failure, DD_INVALID_ARGUMENT, "libwebp rejected the encoder configuration");
		return;
	}
	picture->writer = webp_write;
	picture->custom_ptr = output;
	if (WebPEncode(&config, picture) == 0)
	{
		(void)snprintf(text, sizeof text, "webp encode failed with error %" PRId32, (int32_t)picture->error_code);
		webp_fail(failure,
		          picture->error_code == VP8_ENC_ERROR_OUT_OF_MEMORY || picture->error_code == VP8_ENC_ERROR_BAD_WRITE
		              ? lf_arena_status(output->arena)
		              : DD_MALFORMED,
		          text);
	}
}

dd_status lf_encode_webp(const dd_image_view* image, const lf_embedded_metadata* metadata,
                         const lf_webp_options* options_in, const dd_allocator* alloc, dd_arena* scratch,
                         const dd_file_writer* out, const lf_note_sink* notes, dd_error* error)
{
	const lf_webp_options defaults = lf_webp_options_default();
	const lf_webp_options* options = options_in != NULL ? options_in : &defaults;
	const bool use_alpha = image->format == DD_PIXEL_BGRA8;
	lf_embedded_metadata none;
	bool planar;
	bool ok;
	WebPMux* mux;
	WebPPicture picture;
	webp_failure failure;
	webp_output output;
	lf_scratch s;
	dd_view_u8 encoded = dd_view_u8_make(NULL, 0);
	dd_status status;

	(void)notes;
	if (metadata == NULL)
	{
		memset(&none, 0, sizeof none);
		metadata = &none;
	}

	/* A WebP says nothing of PQ or HLG, so a signal written as it is would show as SDR, washed out. */
	if (metadata->has_hdr)
	{
		return lf_fail(error, DD_UNSUPPORTED, "a WebP cannot hold an HDR picture's signal: map it to SDR first");
	}

	/* Lossless is an ARGB codec; there is no planar form of it. And one chroma pair per 2x2 luma block: an odd side
	   would leave libwebp's last chroma column unwritten. */
	planar = image->format == DD_PIXEL_NV12 && !options->lossless && ((image->width | image->height) & 1) == 0;
	if (!planar && image->format != DD_PIXEL_BGRX8 && image->format != DD_PIXEL_BGRA8)
	{
		return lf_fail(error, DD_UNSUPPORTED,
		               "a WebP is written from bgrx8 or bgra8 pixels, or lossily from nv12 of even width and height");
	}
	if (!lf_image_view_valid(image) || image->stride > (ptrdiff_t)INT32_MAX || alloc == NULL || out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the view holds no picture to encode, or nothing takes it");
	}

	mux = WebPMuxNew();
	if (mux == NULL)
	{
		return lf_fail(error, DD_NO_MEMORY, "libwebp could not make a mux");
	}

	lf_scratch_begin(&s, scratch, alloc);
	failure.status = DD_OK;
	failure.text[0] = '\0';
	output.arena = s.arena;
	output.bytes.p = NULL;
	output.bytes.len = 0;
	output.bytes.cap = 0;

	if (WebPPictureInit(&picture) == 0)
	{
		webp_fail(&failure, DD_UNSUPPORTED, "libwebp's encoder is not the version libfiles was built with");
	}
	else
	{
		picture.width = (int)image->width;
		picture.height = (int)image->height;
		if (planar)
		{
			ok = import_nv12(&picture, image);
		}
		else
		{
			picture.use_argb = 1;
			ok = use_alpha ? WebPPictureImportBGRA(&picture, image->pixels, (int)image->stride) != 0
			               : WebPPictureImportBGRX(&picture, image->pixels, (int)image->stride) != 0;
		}
		if (!ok)
		{
			webp_fail(&failure, DD_NO_MEMORY, "libwebp could not take the picture");
		}
		else
		{
			webp_encode_picture(&picture, options, &output, &failure);
		}
		if (failure.status == DD_OK)
		{
			encoded = webp_mux(mux, lf_byte_list_view(&output.bytes), metadata, lf_orientation_of(image), options,
			                   s.arena, &failure);
		}
		WebPPictureFree(&picture);
	}
	WebPMuxDelete(mux);

	if (failure.status == DD_OK && s.arena->failed)
	{
		webp_fail(&failure, lf_arena_status(s.arena), "out of memory");
	}
	status = failure.status != DD_OK ? lf_fail(error, failure.status, failure.text)
	                                 : lf_encode_write(out, encoded, error);
	lf_scratch_end(&s);
	return status;
}

bool lf_read_webp_compression(dd_view_u8 webp, lf_webp_compression* out)
{
	/* 101 says lossless, and a negative answer an animation or a header that cannot be read. */
	const int estimate = VP8EstimateQuality(webp.p, webp.len);

	if (estimate < 0 || estimate > 101)
	{
		return false;
	}
	if (estimate == 101)
	{
		out->lossless = true;
		out->quality = 100;
	}
	else
	{
		out->lossless = false;
		out->quality = (int32_t)estimate;
	}
	return true;
}
