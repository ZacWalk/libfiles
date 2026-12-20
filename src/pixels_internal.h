// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the readers of a dd_image_view share: the rows and planes it names, and the orientation an encoder
// writes for it; and the EXIF orientation numbers files hold, as dd_orientation.

#ifndef LF_PIXELS_INTERNAL_H
#define LF_PIXELS_INTERNAL_H

#include "lf_base.h"
#include "libfiles/pixels.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* An EXIF orientation number as a dd_orientation: TOP_LEFT for 0 and for any number no orientation has, as a file that
   states none is shown. */
static inline dd_orientation lf_orientation_or_upright(uint32_t value)
{
	const dd_orientation o = dd_orientation_from_u32(value);
	return o == DD_ORIENTATION_NONE ? DD_ORIENTATION_TOP_LEFT : o;
}

/* An orientation's EXIF number, 1 to 8: 1 for none. */
static inline uint16_t lf_orientation_number(dd_orientation orientation)
{
	return (uint16_t)lf_orientation_or_upright((uint32_t)orientation);
}

/* The view's orientation, as an encoder writes it: upright where it states none. */
static inline dd_orientation lf_orientation_of(const dd_image_view* image)
{
	return lf_orientation_or_upright((uint32_t)image->orientation);
}

/* Row y of the view's pixels - its luma, for NV12 - for a view lf_image_view_valid passed and y below its height. */
static inline const uint8_t* lf_row_of(const dd_image_view* image, uint32_t y)
{
	return image->pixels + (size_t)y * (size_t)image->stride;
}

/* An NV12 view's chroma plane: the one it names, or the one that follows its luma. */
typedef struct lf_plane
{
	const uint8_t* pixels;
	size_t stride;
} lf_plane;

static inline lf_plane lf_chroma_of(const dd_image_view* image)
{
	lf_plane plane;
	plane.pixels = NULL;
	plane.stride = 0;
	if (image->chroma != NULL)
	{
		plane.pixels = image->chroma;
		plane.stride = (size_t)image->chroma_stride;
	}
	else if (image->pixels != NULL)
	{
		plane.pixels = image->pixels + (size_t)image->height * (size_t)image->stride;
		plane.stride = (size_t)image->stride;
	}
	return plane;
}

/* The bytes of one row of pixels - of luma, for NV12 - for a view that is valid. */
static inline size_t lf_row_bytes(const dd_image_view* image)
{
	return (size_t)image->width * dd_pixel_bytes(image->format);
}

#ifdef __cplusplus
}
#endif

#endif
