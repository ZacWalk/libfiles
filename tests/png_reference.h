// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: libpng as the PNG tests' writer, behind a C interface of the tests' own: a PNG of the rows given, as libpng
// writes one - its colour type and bit depth, interlacing, a palette and its tRNS, a transparent colour, gamma or sRGB,
// and an iCCP profile. The chunks libpng will not place are spliced in by the tests. png_reference_libpng.c is the
// fenced file that calls libpng.

#ifndef LF_PNG_REFERENCE_H
#define LF_PNG_REFERENCE_H

#include "dd.h"
#include "lf_test_support.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* PNG's colour types, as IHDR numbers them. */
typedef enum lfpng_colour_type
{
	LFPNG_GRAY = 0,
	LFPNG_RGB = 2,
	LFPNG_PALETTE = 3,
	LFPNG_GRAY_ALPHA = 4,
	LFPNG_RGB_ALPHA = 6
} lfpng_colour_type;

typedef struct lfpng_colour
{
	uint8_t red;
	uint8_t green;
	uint8_t blue;
} lfpng_colour;

/* A PNG to write. palette and palette_alpha may be empty; transparent names the one colour - a gray level or an RGB -
   tRNS makes transparent; gamma is written when above 0, unless srgb writes sRGB's chunks instead; icc, when not
   empty, is written as iCCP. */
typedef struct lfpng_spec
{
	uint32_t width;
	uint32_t height;
	int32_t bit_depth;
	lfpng_colour_type colour_type;
	bool interlaced;
	const lfpng_colour* palette;
	size_t palette_count;
	const uint8_t* palette_alpha;
	size_t palette_alpha_count;
	bool has_transparent;
	uint16_t transparent_gray;
	uint16_t transparent_red;
	uint16_t transparent_green;
	uint16_t transparent_blue;
	double gamma;
	bool srgb;
	dd_view_u8 icc;
} lfpng_spec;

/* 3 by 2 RGB at 8 bits, not interlaced, nothing else. */
lfpng_spec lfpng_spec_default(void);
/* The PNG of the rows - height of them, each as the format stores it - appended to out. False when libpng fails or out
   cannot grow. */
bool lfpng_write(const lfpng_spec* s, const dd_view_u8* rows, size_t row_count, lft_buf* out);

#endif
