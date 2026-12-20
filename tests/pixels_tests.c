// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The pixel memory a decode writes into and an encode reads: the layout a frame takes, which slices can hold a
// frame and which views hold a picture, and the view a decode's slice is seen as - NV12's chroma after the slice's own
// luma. No codec is needed.

#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/pixels.h"

#include <string.h>

static lf_frame_info frame_of(dd_pixel_format format, uint32_t width, uint32_t height)
{
	lf_frame_info frame;
	memset(&frame, 0, sizeof frame);
	frame.format = format;
	frame.width = width;
	frame.height = height;
	frame.scale_denominator = 1;
	frame.orientation = DD_ORIENTATION_TOP_LEFT;
	return frame;
}

static void layout_sizes(dd_test* t)
{
	size_t stride = 0;
	size_t size = 0;
	lf_frame_info frame = frame_of(DD_PIXEL_BGRA8, 3, 2);

	DD_EXPECT(t, lf_frame_layout(&frame, &stride, &size));
	DD_EXPECT_EQ_U64(t, 12, stride);
	DD_EXPECT_EQ_U64(t, 24, size);

	frame = frame_of(DD_PIXEL_RGBX16, 5, 1);
	DD_EXPECT(t, lf_frame_layout(&frame, &stride, &size));
	DD_EXPECT_EQ_U64(t, 40, stride);
	DD_EXPECT_EQ_U64(t, 40, size);

	/* NV12: the row rounded to an even number of samples, and half as many chroma rows after the luma, rounded up. */
	frame = frame_of(DD_PIXEL_NV12, 5, 3);
	DD_EXPECT(t, lf_frame_layout(&frame, &stride, &size));
	DD_EXPECT_EQ_U64(t, 6, stride);
	DD_EXPECT_EQ_U64(t, 6 * (3 + 2), size);

	frame = frame_of(DD_PIXEL_GRAY8, 7, 1);
	DD_EXPECT(t, lf_frame_layout(&frame, &stride, &size));
	DD_EXPECT_EQ_U64(t, 7, stride);
}

static void layout_refuses_empty_and_huge(dd_test* t)
{
	size_t stride = 99;
	size_t size = 99;
	lf_frame_info frame = frame_of(DD_PIXEL_BGRX8, 0, 4);

	DD_EXPECT(t, !lf_frame_layout(&frame, &stride, &size));
	DD_EXPECT_EQ_U64(t, 99, stride);
	frame = frame_of(DD_PIXEL_BGRX8, 4, 0);
	DD_EXPECT(t, !lf_frame_layout(&frame, &stride, &size));
	frame = frame_of(DD_PIXEL_BGRX8, 0x80000000u, 1);
	DD_EXPECT(t, !lf_frame_layout(&frame, &stride, &size));
	/* P010 is for video: libfiles neither reads nor writes it. */
	frame = frame_of(DD_PIXEL_P010, 4, 4);
	DD_EXPECT(t, !lf_frame_layout(&frame, &stride, &size));
	DD_EXPECT_EQ_U64(t, 99, size);
}

static dd_image_slice slice_over(uint8_t* pixels, dd_pixel_format format, int32_t width, int32_t height,
                                 ptrdiff_t stride)
{
	dd_image_slice s;
	memset(&s, 0, sizeof s);
	s.pixels = pixels;
	s.format = format;
	s.width = width;
	s.height = height;
	s.stride = stride;
	return s;
}

static void slice_fits(dd_test* t)
{
	uint8_t memory[256];
	dd_image_slice s = slice_over(memory, DD_PIXEL_BGRA8, 4, 4, 16);

	DD_EXPECT(t, lf_image_slice_fits(&s, DD_PIXEL_BGRA8, 4, 4));
	DD_EXPECT(t, lf_image_slice_fits(&s, DD_PIXEL_BGRA8, 3, 2));
	/* Too narrow, too short, the wrong format, a stride that cannot hold a row, no memory, no picture. */
	DD_EXPECT(t, !lf_image_slice_fits(&s, DD_PIXEL_BGRA8, 5, 4));
	DD_EXPECT(t, !lf_image_slice_fits(&s, DD_PIXEL_BGRA8, 4, 5));
	DD_EXPECT(t, !lf_image_slice_fits(&s, DD_PIXEL_BGRX8, 4, 4));
	s.stride = 15;
	DD_EXPECT(t, !lf_image_slice_fits(&s, DD_PIXEL_BGRA8, 4, 4));
	s.stride = 16;
	s.pixels = NULL;
	DD_EXPECT(t, !lf_image_slice_fits(&s, DD_PIXEL_BGRA8, 4, 4));
	s.pixels = memory;
	DD_EXPECT(t, !lf_image_slice_fits(&s, DD_PIXEL_BGRA8, 0, 4));

	/* Rows run top-down: a negative stride is not one a decoder writes. */
	s = slice_over(memory + 48, DD_PIXEL_BGRA8, 4, 4, -16);
	DD_EXPECT(t, !lf_image_slice_fits(&s, DD_PIXEL_BGRA8, 4, 4));
}

static void nv12_view_follows_slice_luma(dd_test* t)
{
	uint8_t memory[64];
	const lf_frame_info frame = frame_of(DD_PIXEL_NV12, 4, 2);
	/* A slice taller than the frame: the decode put the chroma after the slice's own luma rows. */
	const dd_image_slice s = slice_over(memory, DD_PIXEL_NV12, 4, 4, 4);
	const dd_image_view v = lf_frame_info_view(&frame, s);

	DD_EXPECT(t, lf_image_slice_fits(&s, DD_PIXEL_NV12, 4, 2));
	DD_EXPECT(t, v.chroma == memory + 16);
	DD_EXPECT_EQ_I64(t, 4, v.chroma_stride);
	DD_EXPECT_EQ_I64(t, 4, v.width);
	DD_EXPECT_EQ_I64(t, 2, v.height);
	DD_EXPECT(t, lf_image_view_valid(&v));
}

static void view_valid(dd_test* t)
{
	uint8_t memory[64];
	dd_image_view v;

	memset(&v, 0, sizeof v);
	DD_EXPECT(t, !lf_image_view_valid(&v));
	v.pixels = memory;
	v.format = DD_PIXEL_GRAY8;
	v.width = 8;
	v.height = 8;
	v.stride = 8;
	DD_EXPECT(t, lf_image_view_valid(&v));
	v.stride = 7;
	DD_EXPECT(t, !lf_image_view_valid(&v));
	v.stride = 8;
	v.format = DD_PIXEL_P010;
	DD_EXPECT(t, !lf_image_view_valid(&v));
	DD_EXPECT(t, !lf_pixel_format_known(DD_PIXEL_P010));
	DD_EXPECT(t, lf_pixel_format_known(DD_PIXEL_NV12));
}

static void scaling_rules(dd_test* t)
{
	const lf_image_size within = lf_scaled_size_for(4000, 3000, 400, 400);
	const lf_image_size whole = lf_scaled_size_for(640, 480, 0, 0);

	DD_EXPECT_EQ_U64(t, 8, lf_scale_denominator_for(4000, 3000, 400, 300));
	DD_EXPECT_EQ_U64(t, 4, lf_scale_denominator_for(4000, 3000, 900, 700));
	DD_EXPECT_EQ_U64(t, 1, lf_scale_denominator_for(100, 100, 100, 100));
	DD_EXPECT_EQ_U64(t, 1, lf_scale_denominator_for(100, 100, 0, 0));
	DD_EXPECT_EQ_U64(t, 400, within.width);
	DD_EXPECT_EQ_U64(t, 300, within.height);
	DD_EXPECT_EQ_U64(t, 640, whole.width);
	DD_EXPECT_EQ_U64(t, 480, whole.height);
}

static const dd_test_case pixels_cases[] = {
	{"layout_sizes", layout_sizes}, {"layout_refuses_empty_and_huge", layout_refuses_empty_and_huge},
	{"slice_fits", slice_fits},     {"nv12_view_follows_slice_luma", nv12_view_follows_slice_luma},
	{"view_valid", view_valid},     {"scaling_rules", scaling_rules},
};

const dd_test_suite lf_pixels_suite = {"pixels", pixels_cases, sizeof pixels_cases / sizeof pixels_cases[0]};
