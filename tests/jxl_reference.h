// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: libjxl's encoder as the JPEG XL tests' writer, behind a C interface of the tests' own: images it writes
// losslessly, whose every pixel is known - opaque, straight and premultiplied alpha, grey, turned by their codestream,
// animated, and in a container with an Exif box - and one-row 16-bit images in sRGB or PQ. jxl_reference_libjxl.c is
// the fenced file that calls libjxl, whose errors come back as values.

#ifndef LF_JXL_REFERENCE_H
#define LF_JXL_REFERENCE_H

#include "dd.h"
#include "lf_test_support.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* An image to write: its size, alpha - premultiplied or straight - grey, the orientation its codestream states, its
   frames, and an Exif box, which makes the file a container. */
typedef struct lfx_spec
{
	uint32_t width;
	uint32_t height;
	bool alpha;
	bool premultiplied;
	bool grey;
	uint32_t orientation;
	uint32_t frames;
	dd_view_u8 exif;
} lfx_spec;

/* 7 by 5, opaque RGB, upright, one frame, a bare codestream. */
lfx_spec lfx_spec_default(void);
/* The straight colour and alpha of pixel x, y of a frame, as RGBA. */
void lfx_source_pixel(uint32_t x, uint32_t y, uint32_t frame, bool alpha, uint8_t out[4]);
/* The image libjxl writes losslessly, the colour premultiplied where asked, appended to out. */
bool lfx_write(const lfx_spec* s, lft_buf* out);
/* A one-row RGB image of count / 3 pixels of 16-bit samples, written losslessly in sRGB or, pq set, in BT.2100's
   primaries with PQ's transfer, so a decoder gives the samples back as they are in that encoding. */
bool lfx_write16(const uint16_t* rgb, size_t count, bool pq, lft_buf* out);
/* The colour profile libjxl describes a JPEG XL's original colour with, appended to out; false where it cannot. */
bool lfx_icc_of(dd_view_u8 jxl, lft_buf* out);

#endif
