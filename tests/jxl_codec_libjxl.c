// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The JPEG XL codecs libfiles builds for its consumers work as their own APIs promise: Brotli compressing and
// decompressing, libjxl encoding and decoding through its thread runner - losslessly to the same bytes, and lossy
// through Highway's SIMD to nearly the same - its colour profile read back by skcms, and skcms converting sRGB to
// linear light. A fenced file: it calls Brotli, libjxl and skcms directly, whose errors come back as values. Built only
// with libjxl.

#include "lf_test_support.h"

#include <math.h>
#include <string.h>

#include <brotli/decode.h>
#include <brotli/encode.h>
#include <jxl/cms.h>
#include <jxl/decode.h>
#include <jxl/encode.h>
#include <jxl/resizable_parallel_runner.h>
#include <skcms.h>

enum
{
	LFX_CODEC_BLOCK = 4096
};

/* A gradient under noise, with alpha that varies, appended to out. */
static void make_rgba(uint32_t width, uint32_t height, lft_buf* out)
{
	uint32_t seed = 2026;
	uint32_t x;
	uint32_t y;

	for (y = 0; y < height; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			seed = seed * 1664525u + 1013904223u;
			lft_put_u8(out, (x * 255 / width) & 0xFF);
			lft_put_u8(out, (y * 255 / height) & 0xFF);
			lft_put_u8(out, (128 + (seed >> 28)) & 0xFF);
			lft_put_u8(out, (255 - (x + y) % 64) & 0xFF);
		}
	}
}

static bool encode_with(JxlEncoder* encoder, dd_view_u8 rgba, uint32_t width, uint32_t height, bool lossless,
                        lft_buf* out)
{
	JxlBasicInfo info;
	JxlColorEncoding colour;
	JxlEncoderFrameSettings* settings;
	JxlPixelFormat format;
	JxlEncoderStatus status;
	uint8_t block[LFX_CODEC_BLOCK];

	JxlEncoderInitBasicInfo(&info);
	info.xsize = width;
	info.ysize = height;
	info.bits_per_sample = 8;
	info.num_color_channels = 3;
	info.num_extra_channels = 1;
	info.alpha_bits = 8;
	info.uses_original_profile = lossless ? JXL_TRUE : JXL_FALSE;
	JxlColorEncodingSetToSRGB(&colour, JXL_FALSE);
	settings = JxlEncoderFrameSettingsCreate(encoder, NULL);
	memset(&format, 0, sizeof format);
	format.num_channels = 4;
	format.data_type = JXL_TYPE_UINT8;
	format.endianness = JXL_NATIVE_ENDIAN;
	if (settings == NULL || JxlEncoderSetBasicInfo(encoder, &info) != JXL_ENC_SUCCESS ||
	    JxlEncoderSetColorEncoding(encoder, &colour) != JXL_ENC_SUCCESS ||
	    (lossless ? JxlEncoderSetFrameLossless(settings, JXL_TRUE) : JxlEncoderSetFrameDistance(settings, 1.0f)) !=
	        JXL_ENC_SUCCESS ||
	    JxlEncoderAddImageFrame(settings, &format, rgba.p, rgba.len) != JXL_ENC_SUCCESS)
	{
		return false;
	}
	JxlEncoderCloseInput(encoder);
	do
	{
		uint8_t* next = block;
		size_t available = sizeof block;
		status = JxlEncoderProcessOutput(encoder, &next, &available);
		lft_put(out, dd_view_u8_make(block, (size_t)(next - block)));
	} while (status == JXL_ENC_NEED_MORE_OUTPUT);
	return status == JXL_ENC_SUCCESS && !out->failed;
}

static dd_view_u8 encode_jxl(dd_test* t, dd_view_u8 rgba, uint32_t width, uint32_t height, bool lossless)
{
	JxlEncoder* encoder = JxlEncoderCreate(NULL);
	lft_buf out = lft_builder();

	if (DD_EXPECT(t, encoder != NULL))
	{
		DD_EXPECT(t, encode_with(encoder, rgba, width, height, lossless, &out));
		JxlEncoderDestroy(encoder);
	}
	return lft_buf_view(&out);
}

/* What libjxl decodes a file to: its size, its pixels as RGBA, and its colour profile. */
typedef struct decoded_jxl
{
	bool success;
	uint32_t width;
	uint32_t height;
	lft_buf rgba;
	lft_buf icc;
} decoded_jxl;

/* Room for n bytes at the end of a buffer, zeroed; null when it cannot grow. */
static uint8_t* room(lft_buf* b, size_t n)
{
	const size_t at = b->len;

	lft_put_zeros(b, n);
	return b->failed ? NULL : b->p + at;
}

static void decode_with(JxlDecoder* decoder, void* runner, dd_view_u8 file, decoded_jxl* out)
{
	JxlPixelFormat format;
	bool finished = false;

	memset(&format, 0, sizeof format);
	format.num_channels = 4;
	format.data_type = JXL_TYPE_UINT8;
	format.endianness = JXL_NATIVE_ENDIAN;
	if (JxlDecoderSetParallelRunner(decoder, JxlResizableParallelRunner, runner) != JXL_DEC_SUCCESS ||
	    JxlDecoderSubscribeEvents(decoder, JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FULL_IMAGE) !=
	        JXL_DEC_SUCCESS ||
	    JxlDecoderSetInput(decoder, file.p, file.len) != JXL_DEC_SUCCESS)
	{
		return;
	}
	JxlDecoderCloseInput(decoder);

	while (!finished)
	{
		const JxlDecoderStatus status = JxlDecoderProcessInput(decoder);

		if (status == JXL_DEC_BASIC_INFO)
		{
			JxlBasicInfo info;
			if (JxlDecoderGetBasicInfo(decoder, &info) == JXL_DEC_SUCCESS)
			{
				out->width = info.xsize;
				out->height = info.ysize;
				JxlResizableParallelRunnerSetThreads(runner,
				                                     JxlResizableParallelRunnerSuggestThreads(info.xsize, info.ysize));
			}
		}
		else if (status == JXL_DEC_COLOR_ENCODING)
		{
			size_t size = 0;
			if (JxlDecoderGetICCProfileSize(decoder, JXL_COLOR_PROFILE_TARGET_DATA, &size) == JXL_DEC_SUCCESS)
			{
				uint8_t* icc = room(&out->icc, size);
				if (icc != NULL)
				{
					(void)JxlDecoderGetColorAsICCProfile(decoder, JXL_COLOR_PROFILE_TARGET_DATA, icc, size);
				}
			}
		}
		else if (status == JXL_DEC_NEED_IMAGE_OUT_BUFFER)
		{
			size_t size = 0;
			uint8_t* pixels = NULL;
			if (JxlDecoderImageOutBufferSize(decoder, &format, &size) == JXL_DEC_SUCCESS)
			{
				pixels = room(&out->rgba, size);
			}
			if (pixels == NULL || JxlDecoderSetImageOutBuffer(decoder, &format, pixels, size) != JXL_DEC_SUCCESS)
			{
				out->success = false;
				finished = true;
			}
		}
		else if (status == JXL_DEC_FULL_IMAGE)
		{
			out->success = true;
		}
		else if (status == JXL_DEC_SUCCESS)
		{
			finished = true;
		}
		else
		{
			out->success = false;
			finished = true;
		}
	}
}

static decoded_jxl decode_jxl(dd_view_u8 file)
{
	decoded_jxl result;
	JxlDecoder* decoder = JxlDecoderCreate(NULL);
	void* runner = JxlResizableParallelRunnerCreate(NULL);

	memset(&result, 0, sizeof result);
	result.rgba = lft_builder();
	result.icc = lft_builder();
	if (decoder != NULL && runner != NULL)
	{
		decode_with(decoder, runner, file, &result);
	}
	if (runner != NULL)
	{
		JxlResizableParallelRunnerDestroy(runner);
	}
	if (decoder != NULL)
	{
		JxlDecoderDestroy(decoder);
	}
	return result;
}

static void brotli_compresses_and_decompresses(dd_test* t)
{
	lft_buf text;
	dd_slice_u8 encoded;
	dd_slice_u8 decoded;
	dd_slice_u8 cut;
	size_t encoded_size;
	size_t decoded_size;
	size_t cut_size;
	uint32_t i;

	lft_begin(t);
	text = lft_builder();
	for (i = 0; i < 400; ++i)
	{
		lft_put_text(&text, "libfiles builds Brotli for libjxl and its consumers, line ");
		lft_put_u8(&text, '0' + i % 7);
		lft_put_u8(&text, '\n');
	}

	encoded_size = BrotliEncoderMaxCompressedSize(text.len);
	encoded = lft_dup(lft_zeros(encoded_size));
	DD_EXPECT(t, BrotliEncoderCompress(BROTLI_DEFAULT_QUALITY, BROTLI_DEFAULT_WINDOW, BROTLI_MODE_TEXT, text.len,
	                                   text.p, &encoded_size, encoded.p) == BROTLI_TRUE);
	DD_EXPECT(t, encoded_size < text.len / 20);

	decoded = lft_dup(lft_zeros(text.len));
	decoded_size = decoded.len;
	DD_EXPECT(t, BrotliDecoderDecompress(encoded_size, encoded.p, &decoded_size, decoded.p) ==
	                 BROTLI_DECODER_RESULT_SUCCESS);
	DD_EXPECT_EQ_U64(t, text.len, decoded_size);
	DD_EXPECT_BYTES(t, lft_buf_view(&text), lft_view(decoded));

	/* Cut short, it says so rather than inventing the rest. */
	cut = lft_dup(lft_zeros(text.len));
	cut_size = cut.len;
	DD_EXPECT(t,
	          BrotliDecoderDecompress(encoded_size / 2, encoded.p, &cut_size, cut.p) != BROTLI_DECODER_RESULT_SUCCESS);
	lft_end(t);
}

static void libjxl_lossless_encodes_and_decodes_to_the_same_pixels(dd_test* t)
{
	lft_buf rgba;
	dd_view_u8 file;
	decoded_jxl decoded;

	lft_begin(t);
	rgba = lft_builder();
	make_rgba(67, 41, &rgba);
	file = encode_jxl(t, lft_buf_view(&rgba), 67, 41, true);
	DD_EXPECT(t, file.len > 12 && file.p[0] == 0xFF && file.p[1] == 0x0A);

	decoded = decode_jxl(file);
	DD_EXPECT(t, decoded.success);
	DD_EXPECT_EQ_U64(t, 67, decoded.width);
	DD_EXPECT_EQ_U64(t, 41, decoded.height);
	DD_EXPECT_BYTES(t, lft_buf_view(&rgba), lft_buf_view(&decoded.rgba));

	/* Cut short, it does not decode. */
	DD_EXPECT(t, !decode_jxl(lft_cut(file, file.len / 2)).success);
	lft_end(t);
}

static void libjxl_lossy_encodes_and_decodes_to_nearly_the_same_pixels(dd_test* t)
{
	lft_buf rgba;
	dd_view_u8 file;
	decoded_jxl decoded;
	double total = 0.0;
	uint32_t worst = 0;
	size_t i;

	lft_begin(t);
	rgba = lft_builder();
	make_rgba(256, 192, &rgba);
	file = encode_jxl(t, lft_buf_view(&rgba), 256, 192, false);
	DD_EXPECT(t, file.len > 12 && file.len < rgba.len / 4);

	decoded = decode_jxl(file);
	DD_EXPECT(t, decoded.success);
	DD_EXPECT_EQ_U64(t, rgba.len, decoded.rgba.len);
	for (i = 0; i < rgba.len && i < decoded.rgba.len; ++i)
	{
		const uint32_t a = rgba.p[i];
		const uint32_t b = decoded.rgba.p[i];
		const uint32_t difference = a > b ? a - b : b - a;
		total += (double)difference;
		worst = difference > worst ? difference : worst;
	}
	DD_EXPECT(t, rgba.len != 0 && total / (double)rgba.len < 3.0);
	DD_EXPECT(t, worst < 64);
	lft_end(t);
}

static double srgb_to_linear(double encoded)
{
	return pow((encoded / 255.0 + 0.055) / 1.055, 2.4);
}

static void skcms_reads_libjxls_colour_profile_and_converts_srgb_to_linear_light(dd_test* t)
{
	static const uint8_t source[8] = {128, 64, 255, 255, 0, 0, 0, 255};
	lft_buf rgba;
	decoded_jxl decoded;
	skcms_ICCProfile profile;
	skcms_ICCProfile linear;
	skcms_TransferFunction identity;
	float converted[8];

	DD_EXPECT(t, JxlGetDefaultCms() != NULL);
	lft_begin(t);
	rgba = lft_builder();
	make_rgba(8, 8, &rgba);
	decoded = decode_jxl(encode_jxl(t, lft_buf_view(&rgba), 8, 8, true));
	DD_EXPECT(t, decoded.success);
	if (DD_EXPECT(t, decoded.icc.len != 0))
	{
		DD_EXPECT(t, skcms_Parse(decoded.icc.p, decoded.icc.len, &profile));
		DD_EXPECT(t, skcms_ApproximatelyEqualProfiles(&profile, skcms_sRGB_profile()));
	}

	linear = *skcms_sRGB_profile();
	memset(&identity, 0, sizeof identity);
	identity.g = 1.0f;
	identity.a = 1.0f;
	skcms_SetTransferFunction(&linear, &identity);
	memset(converted, 0, sizeof converted);
	DD_EXPECT(t, skcms_Transform(source, skcms_PixelFormat_RGBA_8888, skcms_AlphaFormat_Unpremul, skcms_sRGB_profile(),
	                             converted, skcms_PixelFormat_RGBA_ffff, skcms_AlphaFormat_Unpremul, &linear, 2));
	DD_EXPECT_NEAR(t, srgb_to_linear(128), (double)converted[0], 0.002);
	DD_EXPECT_NEAR(t, srgb_to_linear(64), (double)converted[1], 0.002);
	DD_EXPECT_NEAR(t, 1.0, (double)converted[2], 0.002);
	DD_EXPECT_NEAR(t, 1.0, (double)converted[3], 0.002);
	DD_EXPECT_NEAR(t, 0.0, (double)converted[4], 0.002);
	lft_end(t);
}

static const dd_test_case jxl_codec_cases[] = {
	{"brotli_compresses_and_decompresses", brotli_compresses_and_decompresses},
	{"libjxl_lossless_encodes_and_decodes_to_the_same_pixels", libjxl_lossless_encodes_and_decodes_to_the_same_pixels},
	{"libjxl_lossy_encodes_and_decodes_to_nearly_the_same_pixels",
     libjxl_lossy_encodes_and_decodes_to_nearly_the_same_pixels},
	{"skcms_reads_libjxls_colour_profile_and_converts_srgb_to_linear_light",
     skcms_reads_libjxls_colour_profile_and_converts_srgb_to_linear_light},
};

const dd_test_suite lf_jxl_codec_suite = {"jxl_codec", jxl_codec_cases,
                                          sizeof jxl_codec_cases / sizeof jxl_codec_cases[0]};
