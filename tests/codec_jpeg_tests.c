// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: libjpeg-turbo, as libfiles builds it, works as its own API promises: at 8 bits through its SIMD paths, and
// at 12 and 16 bits through the separately compiled libraries - encoded and decoded through jpeg_reference.h, which
// calls it directly. Built only with libjpeg-turbo.

#include "jpeg_reference.h"
#include "lf_test_support.h"

#include <string.h>

static uint32_t colour_sample(const void* ctx, int32_t x, int32_t y, int32_t c)
{
	(void)ctx;
	return c == 0 ? (uint32_t)(x * 4) : c == 1 ? (uint32_t)(y * 5) : 128u;
}

/* Every sample below 2^precision, so a lossless file holds it as it is. */
static uint32_t lossless_sample(const void* ctx, int32_t x, int32_t y, int32_t c)
{
	const uint32_t top = *(const uint32_t*)ctx;
	return (uint32_t)(x * 977 + y * 131 + c * 4099) % (top + 1);
}

static uint32_t smooth_sample(const void* ctx, int32_t x, int32_t y, int32_t c)
{
	(void)ctx;
	(void)c;
	return (uint32_t)(1000 + x * 20 + y * 10);
}

/* A spec of width by height at the precision: lossless when predictor is not zero, else baseline or extended DCT at
   quality 90, with no Adobe marker. */
static lfj_spec codec_spec(int32_t precision, int32_t width, int32_t height, int32_t components, int32_t predictor,
                           lfj_sample_fn* sample, const void* ctx)
{
	lfj_spec s = lfj_spec_default();

	s.precision = precision;
	s.width = width;
	s.height = height;
	s.components = components;
	s.predictor = predictor;
	s.quality = 90;
	s.adobe = false;
	s.sample = sample;
	s.sample_ctx = ctx;
	return s;
}

static uint32_t difference(uint32_t a, uint32_t b)
{
	return a > b ? a - b : b - a;
}

static void libjpeg_turbo_round_trips_8_bit_colour_close_to_its_input(dd_test* t)
{
	const lfj_spec s = codec_spec(8, 64, 48, 3, 0, colour_sample, NULL);
	lft_buf file;
	lfj_reference ref;
	uint32_t worst = 0;
	size_t i;

	lft_begin(t);
	file = lft_builder();
	DD_EXPECT(t, lfj_encode(&s, &file));
	DD_EXPECT(t, file.len > 100);
	if (DD_EXPECT(t, lfj_decode_reference(lft_buf_view(&file), LFJ_SPACE_DEFAULT, 1, true, false, t->alloc, &ref)))
	{
		DD_EXPECT_EQ_I64(t, 8, ref.precision);
		DD_EXPECT_EQ_U64(t, (uint64_t)64 * 48 * 3, ref.sample_count);
		for (i = 0; i < ref.sample_count; ++i)
		{
			const size_t pixel = i / 3;
			const uint32_t expected = colour_sample(NULL, (int32_t)(pixel % 64), (int32_t)(pixel / 64),
			                                        (int32_t)(i % 3));
			const uint32_t d = difference(ref.samples[i], expected);
			worst = d > worst ? d : worst;
		}
		DD_EXPECT(t, worst <= 8);
		lfj_reference_free(&ref);
	}
	lft_end(t);
}

static void libjpeg_turbo_12_and_16_bit_libraries_round_trip_lossless_jpeg_exactly(dd_test* t)
{
	static const int32_t precisions[2] = {12, 16};
	lfj_spec smooth;
	lft_buf file;
	lfj_reference ref;
	size_t k;
	size_t i;

	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		const uint32_t top = (1u << (uint32_t)precisions[k]) - 1u;
		const lfj_spec s = codec_spec(precisions[k], 33, 17, 3, 1, lossless_sample, &top);

		file = lft_builder();
		DD_EXPECT(t, lfj_encode(&s, &file));
		if (DD_EXPECT(t, lfj_decode_reference(lft_buf_view(&file), LFJ_SPACE_DEFAULT, 1, true, false, t->alloc, &ref)))
		{
			bool exact = true;
			DD_EXPECT_EQ_I64(t, precisions[k], ref.precision);
			DD_EXPECT_EQ_U64(t, (uint64_t)33 * 17 * 3, ref.sample_count);
			for (i = 0; i < ref.sample_count; ++i)
			{
				const size_t pixel = i / 3;
				exact = exact && ref.samples[i] == lossless_sample(&top, (int32_t)(pixel % 33), (int32_t)(pixel / 33),
				                                                   (int32_t)(i % 3));
			}
			DD_EXPECT(t, exact);
			lfj_reference_free(&ref);
		}
	}

	/* 12-bit DCT, which the 12-bit library's IDCT decodes close to its input. */
	smooth = codec_spec(12, 32, 32, 1, 0, smooth_sample, NULL);
	file = lft_builder();
	DD_EXPECT(t, lfj_encode(&smooth, &file));
	if (DD_EXPECT(t, lfj_decode_reference(lft_buf_view(&file), LFJ_SPACE_DEFAULT, 1, true, false, t->alloc, &ref)))
	{
		uint32_t worst = 0;
		DD_EXPECT_EQ_I64(t, 12, ref.precision);
		for (i = 0; i < ref.sample_count; ++i)
		{
			const uint32_t d = difference(ref.samples[i], smooth_sample(NULL, (int32_t)(i % 32), (int32_t)(i / 32), 0));
			worst = d > worst ? d : worst;
		}
		DD_EXPECT(t, worst <= 16);
		lfj_reference_free(&ref);
	}
	lft_end(t);
}

static const dd_test_case codec_jpeg_cases[] = {
	{"libjpeg_turbo_round_trips_8_bit_colour_close_to_its_input",
     libjpeg_turbo_round_trips_8_bit_colour_close_to_its_input},
	{"libjpeg_turbo_12_and_16_bit_libraries_round_trip_lossless_jpeg_exactly",
     libjpeg_turbo_12_and_16_bit_libraries_round_trip_lossless_jpeg_exactly},
};

const dd_test_suite lf_codec_jpeg_suite = {"codec_jpeg", codec_jpeg_cases,
                                           sizeof codec_jpeg_cases / sizeof codec_jpeg_cases[0]};
