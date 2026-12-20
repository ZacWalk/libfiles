// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: libheif as the HEIF tests' reference, behind a C interface of the tests' own: images libheif writes through
// its uncompressed codec, whose every pixel is known - alpha, premultiplied or not, an item's own orientation, an EXIF
// block, a thumbnail item - and libheif's own decode of a file's primary image. heif_reference_libheif.c is the fenced
// file that calls libheif, whose errors come back as values.

#ifndef LF_HEIF_REFERENCE_H
#define LF_HEIF_REFERENCE_H

#include "dd.h"
#include "lf_test_support.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* An image to write: its size, whether it has alpha and libheif is told it is premultiplied, the orientation its item
   is given (1 to 8 as EXIF numbers them), an EXIF block, and a thumbnail item of 4 pixels across. */
typedef struct lfh_spec
{
	int32_t width;
	int32_t height;
	bool alpha;
	bool premultiplied;
	uint32_t orientation;
	dd_view_u8 exif;
	bool thumbnail;
} lfh_spec;

/* 7 by 5, opaque, upright, nothing else. */
lfh_spec lfh_spec_default(void);
/* The pixel at x, y of a written image, as RGBA. */
void lfh_source_pixel(int32_t x, int32_t y, bool alpha, uint8_t out[4]);
/* The image as libheif writes it through its uncompressed codec, appended to out. */
bool lfh_write(const lfh_spec* s, lft_buf* out);
/* What libheif's own decode of the primary image is, as tightly packed BGRA, appended to out; nothing where it cannot
   decode it. */
void lfh_decode_bgra(dd_view_u8 file, lft_buf* out);

/* What libheif reads of a picture written with a gain map as libavif writes one: its top-level images, whether it is
   compatible with the tmap brand, and its altr entity groups - how many, the entities of the first, whether its second
   is the primary image and whether its first is a tone map item. */
typedef struct lfh_layout
{
	int32_t top_level_images;
	bool tmap_brand;
	int32_t altr_groups;
	uint32_t altr_entities;
	bool second_is_primary;
	bool first_is_tone_map;
} lfh_layout;

bool lfh_layout_of(dd_view_u8 file, lfh_layout* out);
/* Whether the file is compatible with the brand, as libheif reads its ftyp. */
bool lfh_has_brand(dd_view_u8 file, const char* brand);
/* A picture with Apple's HDR gain map as an iPhone writes one - an auxiliary image of the type Apple names, its
   headroom in its own XMP - coded as lossless AV1, which libheif decodes as it would the HEVC Apple codes: 32 by 16 of
   grey 0x60, its map 16 by 8 of map_value. Appended to out. */
bool lfh_apple_style(uint32_t map_value, const char* headroom, lft_buf* out);

#endif
