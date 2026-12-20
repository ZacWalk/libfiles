// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: LibRaw and the DNG SDK as the raw tests' reference, behind a C interface: a file opened, unpacked and
// developed by LibRaw through the SDK - at half size, or as LibRaw's own developer makes it with the camera's white
// balance - its embedded thumbnail as LibRaw unpacks it, and the SDK's XMP read and written through libfiles' XMP data
// model, its backend. raw_reference_libraw.cpp is the fenced C++ file that calls them: nothing it calls throws past it,
// and what it hands back lives in memory from the caller's allocator.

#ifndef LF_RAW_REFERENCE_H
#define LF_RAW_REFERENCE_H

#include "dd.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* How far LibRaw took a file at half size, and the image it made. */
typedef struct lfr_developed
{
	bool opened;
	bool dng;
	bool unpacked;
	bool processed;
	int32_t width;
	int32_t height;
	int32_t colors;
} lfr_developed;

/* The file opened, unpacked and developed at half size by LibRaw, with a DNG host so that it can hand a DNG to the
   SDK. */
lfr_developed lfr_develop_half(dd_view_u8 file);

/* What LibRaw's own developer makes of a file: 8-bit RGB with the camera's white balance, clipped channels blended
   towards white, and LibRaw's flip; rgb, from alloc, is freed with lfr_image_free. */
typedef struct lfr_image
{
	const dd_allocator* alloc;
	int32_t width;
	int32_t height;
	int32_t colors;
	int32_t flip;
	uint8_t* rgb;
	size_t size;
} lfr_image;

bool lfr_develop_reference(dd_view_u8 file, const dd_allocator* alloc, lfr_image* out);
/* The file's thumbnail as LibRaw unpacks it, when it is a bitmap: its RGB in out, width and height, colors 3. */
bool lfr_bitmap_thumbnail(dd_view_u8 file, const dd_allocator* alloc, lfr_image* out);
void lfr_image_free(lfr_image* image);

/* The DNG SDK's XMP: the packet parsed, its tiff:Make read into make - terminated, cut to make_cap - tiff:Model set to
   model, and the packet serialized again into out, from alloc, freed with dd_free of *out_size bytes. */
bool lfr_dng_xmp_round_trip(dd_view_u8 packet, const char* model, const dd_allocator* alloc, char* make,
                            size_t make_cap, uint8_t** out, size_t* out_size);

/* Whether this build is optimised: unoptimised, libjxl takes minutes over a large JPEG XL compressed DNG. */
bool lfr_optimised(void);

#ifdef __cplusplus
}
#endif

#endif
