// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The fenced file webp_reference.h describes: libwebp's encoder, mux, animation encoder and decoders called as
// its examples call them. Whatever libwebp returns it allocated itself: each is copied into the caller's buffer and
// given back to libwebp with its own free function.

#include "webp_reference.h"

#include <string.h>

#include <webp/decode.h>
#include <webp/encode.h>
#include <webp/mux.h>

static int32_t at_least_one(int32_t v)
{
	return v > 1 ? v : 1;
}

void lfw_make_bgra(int32_t width, int32_t height, bool alpha, lft_buf* out)
{
	const size_t n = (size_t)width * (size_t)height * 4;
	uint32_t seed = 99;
	size_t i;

	for (i = 0; i < n; ++i)
	{
		const int32_t pixel = (int32_t)(i / 4);
		const int32_t x = pixel % width;
		const int32_t y = pixel / width;
		int32_t noise;
		uint32_t v;

		seed = seed * 1664525u + 1013904223u;
		noise = (int32_t)(seed >> 28);
		switch (i % 4)
		{
		case 0: v = (uint32_t)(x * 255 / at_least_one(width - 1)); break;
		case 1: v = (uint32_t)(y * 255 / at_least_one(height - 1)); break;
		case 2: v = (uint32_t)(96 + noise); break;
		default: v = alpha ? (uint32_t)(1 + (x * 37 + y * 11) % 255) : 0xFFu; break;
		}
		lft_put_u8(out, v);
	}
}

/* What libwebp returned, copied out and given back to it. */
static bool copy_out(uint8_t* data, size_t size, lft_buf* out)
{
	const bool ok = data != NULL && size != 0;

	if (ok)
	{
		lft_put(out, dd_view_u8_make(data, size));
	}
	WebPFree(data);
	return ok && !out->failed;
}

/* The picture lfw_make_bgra makes, encoded lossy at quality, or lossless. */
static bool encode_picture(int32_t width, int32_t height, bool alpha, bool lossless, float quality, lft_buf* out)
{
	lft_buf bgra;
	uint8_t* encoded = NULL;
	size_t size = 0;
	bool ok = false;

	lft_buf_init(&bgra, out->alloc);
	lfw_make_bgra(width, height, alpha, &bgra);
	if (!bgra.failed)
	{
		size = lossless ? WebPEncodeLosslessBGRA(bgra.p, width, height, width * 4, &encoded)
		                : WebPEncodeBGRA(bgra.p, width, height, width * 4, quality, &encoded);
		ok = copy_out(encoded, size, out);
	}
	lft_buf_free(&bgra);
	return ok;
}

bool lfw_encode(int32_t width, int32_t height, bool alpha, bool lossless, lft_buf* out)
{
	return encode_picture(width, height, alpha, lossless, 85.0f, out);
}

bool lfw_encode_quality(int32_t width, int32_t height, float quality, lft_buf* out)
{
	return encode_picture(width, height, false, false, quality, out);
}

bool lfw_with_exif(dd_view_u8 file, dd_view_u8 exif, lft_buf* out)
{
	WebPData image;
	WebPData chunk;
	WebPData assembled;
	WebPMux* mux;
	bool ok = false;

	image.bytes = file.p;
	image.size = file.len;
	mux = WebPMuxCreate(&image, 1);
	if (mux == NULL)
	{
		return false;
	}
	chunk.bytes = exif.p;
	chunk.size = exif.len;
	WebPDataInit(&assembled);
	if (WebPMuxSetChunk(mux, "EXIF", &chunk, 1) == WEBP_MUX_OK && WebPMuxAssemble(mux, &assembled) == WEBP_MUX_OK)
	{
		lft_put(out, dd_view_u8_make(assembled.bytes, assembled.size));
		ok = !out->failed;
	}
	WebPDataClear(&assembled);
	WebPMuxDelete(mux);
	return ok;
}

/* Frame number frame: 16 by 16 of one grey, lossless, at frame * 100 ms. */
static bool add_frame(WebPAnimEncoder* encoder, int32_t frame)
{
	WebPPicture picture;
	WebPConfig config;
	size_t i;
	bool ok;

	if (WebPPictureInit(&picture) == 0 || WebPConfigInit(&config) == 0)
	{
		return false;
	}
	picture.width = 16;
	picture.height = 16;
	picture.use_argb = 1;
	if (WebPPictureAlloc(&picture) == 0)
	{
		return false;
	}
	for (i = 0; i < 16 * 16; ++i)
	{
		picture.argb[i] = 0xFF000000u | (uint32_t)frame * 0x404040u;
	}
	config.lossless = 1;
	ok = WebPAnimEncoderAdd(encoder, &picture, frame * 100, &config) != 0;
	WebPPictureFree(&picture);
	return ok;
}

bool lfw_animation(lft_buf* out)
{
	WebPAnimEncoderOptions options;
	WebPAnimEncoder* encoder;
	WebPData assembled;
	int32_t frame;
	bool ok = true;

	if (WebPAnimEncoderOptionsInit(&options) == 0)
	{
		return false;
	}
	encoder = WebPAnimEncoderNew(16, 16, &options);
	if (encoder == NULL)
	{
		return false;
	}
	for (frame = 0; frame < 3 && ok; ++frame)
	{
		ok = add_frame(encoder, frame);
	}
	ok = ok && WebPAnimEncoderAdd(encoder, NULL, 300, NULL) != 0;
	WebPDataInit(&assembled);
	ok = ok && WebPAnimEncoderAssemble(encoder, &assembled) != 0;
	if (ok)
	{
		lft_put(out, dd_view_u8_make(assembled.bytes, assembled.size));
		ok = !out->failed;
	}
	WebPDataClear(&assembled);
	WebPAnimEncoderDelete(encoder);
	return ok;
}

bool lfw_features_of(dd_view_u8 data, lfw_features* out)
{
	WebPBitstreamFeatures features;

	memset(&features, 0, sizeof features);
	if (WebPGetFeatures(data.p, data.len, &features) != VP8_STATUS_OK)
	{
		return false;
	}
	out->width = features.width;
	out->height = features.height;
	out->has_alpha = features.has_alpha != 0;
	out->has_animation = features.has_animation != 0;
	return true;
}

bool lfw_decode_bgra(dd_view_u8 file, lft_buf* out, int32_t* width, int32_t* height)
{
	int w = 0;
	int h = 0;
	uint8_t* p = WebPDecodeBGRA(file.p, file.len, &w, &h);

	*width = w;
	*height = h;
	return copy_out(p, (size_t)w * (size_t)h * 4, out);
}

bool lfw_decode_nv12(dd_view_u8 file, int32_t width, int32_t height, lft_buf* out)
{
	int w = 0;
	int h = 0;
	int y_stride = 0;
	int uv_stride = 0;
	uint8_t* u = NULL;
	uint8_t* v = NULL;
	uint8_t* y = WebPDecodeYUV(file.p, file.len, &w, &h, &u, &v, &y_stride, &uv_stride);
	int32_t row;
	int32_t x;
	bool ok;

	ok = y != NULL && w >= width && h >= height;
	if (ok)
	{
		for (row = 0; row < height; ++row)
		{
			lft_put(out, dd_view_u8_make(y + (size_t)row * (size_t)y_stride, (size_t)width));
		}
		for (row = 0; row < height / 2; ++row)
		{
			for (x = 0; x < width / 2; ++x)
			{
				lft_put_u8(out, u[(size_t)row * (size_t)uv_stride + (size_t)x]);
				lft_put_u8(out, v[(size_t)row * (size_t)uv_stride + (size_t)x]);
			}
		}
	}
	/* The chroma planes lie in the luma's buffer: one free gives back all three. */
	WebPFree(y);
	return ok && !out->failed;
}

bool lfw_decode_scaled_bgra(dd_view_u8 file, int32_t width, int32_t height, lft_buf* out)
{
	WebPDecoderConfig config;
	int32_t row;
	bool ok;

	if (WebPInitDecoderConfig(&config) == 0)
	{
		return false;
	}
	config.options.use_scaling = 1;
	config.options.scaled_width = width;
	config.options.scaled_height = height;
	config.output.colorspace = MODE_BGRA;
	ok = WebPDecode(file.p, file.len, &config) == VP8_STATUS_OK;
	if (ok)
	{
		for (row = 0; row < height; ++row)
		{
			lft_put(out, dd_view_u8_make(config.output.u.RGBA.rgba + (size_t)row * (size_t)config.output.u.RGBA.stride,
			                             (size_t)width * 4));
		}
	}
	WebPFreeDecBuffer(&config.output);
	return ok && !out->failed;
}
