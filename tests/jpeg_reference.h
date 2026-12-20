// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: libjpeg-turbo as the JPEG tests' reference, behind a C interface of the tests' own: pictures encoded as a
// spec says - sampling, progression, precision, lossless prediction, gray and CMYK, an Adobe marker, APP1 blocks and a
// profile - and libjpeg-turbo's own decode of a file, its rows or its raw planes, for libfiles' decoder to be held to.
// jpeg_reference_libjpeg.c is the fenced file that calls libjpeg.

#ifndef LF_JPEG_REFERENCE_H
#define LF_JPEG_REFERENCE_H

#include "dd.h"
#include "lf_test_support.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The sample a picture holds at x, y in component c, for a spec that gives its own. */
typedef uint32_t lfj_sample_fn(const void* ctx, int32_t x, int32_t y, int32_t c);

/* A picture to encode: its size, its components - 1 gray, 3 RGB, 4 CMYK - the luma's sampling factors (chroma is 1 by
   1), whether the scans are progressive, whether an Adobe marker is written, its precision - 8, 12 or 16 bits - and,
   for lossless, a predictor, else the quality of its DCT; its samples, lfj_sample_at's unless sample is given; then
   APP1 blocks written in order, and a profile in one APP2. */
typedef struct lfj_spec
{
	int32_t width;
	int32_t height;
	int32_t components;
	int32_t h_samp;
	int32_t v_samp;
	bool progressive;
	bool adobe;
	int32_t precision;
	int32_t predictor;
	int32_t quality;
	/* Three components that are YCbCr already, written as they are rather than converted from RGB. */
	bool ycbcr;
	lfj_sample_fn* sample;
	const void* sample_ctx;
	const dd_view_u8* app1;
	size_t app1_count;
	dd_view_u8 icc;
} lfj_spec;

/* 37 by 23 RGB at 8 bits, 4:2:0, baseline at quality 85, with an Adobe marker. */
lfj_spec lfj_spec_default(void);
/* The sample the picture holds at x, y in component c: smooth gradients with an edge, so chroma subsampling and the
   scaled transforms do work, scaled to the precision. */
uint32_t lfj_sample_at(const lfj_spec* s, int32_t x, int32_t y, int32_t c);
/* The picture encoded by libjpeg-turbo, appended to out. False when libjpeg fails or out cannot grow. */
bool lfj_encode(const lfj_spec* s, lft_buf* out);

/* The colour space a reference decode writes: libjpeg's default for the file - RGB or gray - or the one named. */
typedef enum lfj_space
{
	LFJ_SPACE_DEFAULT = 0,
	LFJ_SPACE_BGRX = 1,
	LFJ_SPACE_YCBCR = 2,
	LFJ_SPACE_GRAY = 3,
	LFJ_SPACE_CMYK = 4
} lfj_space;

/* libjpeg-turbo's own decode of a file: its rows, as samples of 16 bits whatever the precision, or with raw its YCbCr
   planes - every row each raw read returned, which may scale chroma up through the transform rather than leave it
   subsampled - with the chroma planes' size as libjpeg lays them out and the luma rows each read returns. Its memory
   comes from alloc; freed with lfj_reference_free. */
typedef struct lfj_reference
{
	const dd_allocator* alloc;
	uint32_t width;
	uint32_t height;
	uint32_t components;
	int32_t precision;
	bool adobe;
	uint16_t* samples;
	size_t sample_count;
	void* row;
	size_t row_size;
	uint8_t* planes[3];
	size_t plane_size[3];
	size_t plane_rows[3];
	size_t plane_stride[3];
	uint32_t chroma_width;
	uint32_t chroma_height;
	uint32_t rows_per_read;
} lfj_reference;

/* Decodes file as libjpeg-turbo does, reduced by 1/scale, with fancy upsampling or not, and as raw planes when raw is
   set (space must then be LFJ_SPACE_YCBCR). False when libjpeg fails or alloc refuses, with nothing held. */
bool lfj_decode_reference(dd_view_u8 file, lfj_space space, uint32_t scale, bool fancy, bool raw,
                          const dd_allocator* alloc, lfj_reference* out);
void lfj_reference_free(lfj_reference* r);
/* Sample i of row y. */
uint32_t lfj_reference_at(const lfj_reference* r, size_t y, size_t i);
/* Row y of raw plane c. */
const uint8_t* lfj_reference_plane_row(const lfj_reference* r, size_t c, size_t y);

#endif
