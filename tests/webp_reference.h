// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: libwebp as the WebP tests' reference, behind a C interface of the tests' own: pictures encoded by its
// encoder, an EXIF chunk added by its mux, an animation made by its animation encoder, and what its own decoders make
// of a file - the features of a header, BGRA from the simple decoder, its YUV planes, and its scaler's output.
// webp_reference_libwebp.c is the fenced file that calls libwebp; what libwebp returns is copied out and given back
// with WebPFree.

#ifndef LF_WEBP_REFERENCE_H
#define LF_WEBP_REFERENCE_H

#include "dd.h"
#include "lf_test_support.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* width x height BGRA of a gradient with noise, and alpha that varies when asked - never 0, under which libwebp's
   lossless encoder may rewrite the colour, as it is not asked to keep it exact - appended to out. */
void lfw_make_bgra(int32_t width, int32_t height, bool alpha, lft_buf* out);
/* That picture encoded: lossless, or lossy at quality 85; and lossy at the quality given, opaque. */
bool lfw_encode(int32_t width, int32_t height, bool alpha, bool lossless, lft_buf* out);
bool lfw_encode_quality(int32_t width, int32_t height, float quality, lft_buf* out);
/* The file with an EXIF chunk set by libwebp's mux. */
bool lfw_with_exif(dd_view_u8 file, dd_view_u8 exif, lft_buf* out);
/* Three lossless frames of 16 by 16, each one grey - black, then 0x40 and 0x80 in every channel - 100 ms apart. */
bool lfw_animation(lft_buf* out);

/* What WebPGetFeatures reads of a header: false where it cannot. */
typedef struct lfw_features
{
	int32_t width;
	int32_t height;
	bool has_alpha;
	bool has_animation;
} lfw_features;

bool lfw_features_of(dd_view_u8 data, lfw_features* out);
/* What libwebp's simple decoder makes of the file, as tightly packed BGRA. */
bool lfw_decode_bgra(dd_view_u8 file, lft_buf* out, int32_t* width, int32_t* height);
/* libwebp's own YUV planes, cropped to width by height - even - and the chroma interleaved, as NV12 lays them out. */
bool lfw_decode_nv12(dd_view_u8 file, int32_t width, int32_t height, lft_buf* out);
/* libwebp's scaler asked directly for width by height, as tightly packed BGRA. */
bool lfw_decode_scaled_bgra(dd_view_u8 file, int32_t width, int32_t height, lft_buf* out);

#endif
