// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Views and slices of pixels: whether one names pixels a reader can read or a decoder can write, and the view
// and the size of what a decode writes.

#include "libfiles/pixels.h"

#include "libfiles/decode.h"
#include "pixels_internal.h"

#include <stddef.h>
#include <stdint.h>

bool lf_pixel_format_known(dd_pixel_format format)
{
	switch (format)
	{
	case DD_PIXEL_BGRX8:
	case DD_PIXEL_NV12:
	case DD_PIXEL_BGRA8:
	case DD_PIXEL_RGBX16:
	case DD_PIXEL_RGBA16:
	case DD_PIXEL_GRAY8: return true;
	case DD_PIXEL_P010: return false;
	}
	return false;
}

/* Whether a plane of rows rows, each of row_bytes, stride apart, is one a reader can walk: a stride that holds a
   row. */
static bool rows_fit(ptrdiff_t stride, size_t row_bytes)
{
	return stride > 0 && (size_t)stride >= row_bytes;
}

bool lf_image_view_valid(const dd_image_view* view)
{
	size_t row;
	if (view->pixels == NULL || view->width <= 0 || view->height <= 0 || !lf_pixel_format_known(view->format))
	{
		return false;
	}
	row = (size_t)view->width * dd_pixel_bytes(view->format);
	if (!rows_fit(view->stride, row))
	{
		return false;
	}
	if (view->format == DD_PIXEL_NV12)
	{
		/* The chroma plane is the one the view names, or the one that follows its luma: a row of pairs either way. */
		const size_t pairs = ((size_t)view->width + 1) / 2 * 2;
		const ptrdiff_t chroma_stride = view->chroma != NULL ? view->chroma_stride : view->stride;
		return rows_fit(chroma_stride, pairs);
	}
	return true;
}

bool lf_image_slice_fits(const dd_image_slice* slice, dd_pixel_format format, uint32_t width, uint32_t height)
{
	size_t row;
	if (slice->pixels == NULL || slice->format != format || !lf_pixel_format_known(format) || width == 0 ||
	    height == 0 || slice->width < 0 || slice->height < 0 || (uint32_t)slice->width < width ||
	    (uint32_t)slice->height < height)
	{
		return false;
	}
	row = (size_t)width * dd_pixel_bytes(format);
	if (!rows_fit(slice->stride, row))
	{
		return false;
	}
	if (format == DD_PIXEL_NV12)
	{
		const size_t pairs = ((size_t)width + 1) / 2 * 2;
		const ptrdiff_t chroma_stride = slice->chroma != NULL ? slice->chroma_stride : slice->stride;
		return rows_fit(chroma_stride, pairs);
	}
	return true;
}

dd_image_view lf_frame_info_view(const lf_frame_info* frame, dd_image_slice slice)
{
	dd_image_view v = dd_image_slice_view(slice);
	v.width = (int32_t)frame->width;
	v.height = (int32_t)frame->height;
	v.format = frame->format;
	v.limited_range = frame->limited_range;
	v.orientation = frame->orientation;
	/* The chroma follows the slice's own luma, which may be taller than the frame. */
	if (frame->format == DD_PIXEL_NV12 && slice.chroma == NULL && slice.pixels != NULL && slice.height > 0 &&
	    slice.stride > 0)
	{
		v.chroma = slice.pixels + (size_t)slice.height * (size_t)slice.stride;
		v.chroma_stride = slice.stride;
	}
	return v;
}

bool lf_frame_layout(const lf_frame_info* frame, size_t* stride, size_t* size)
{
	if (frame->width > (uint32_t)INT32_MAX || frame->height > (uint32_t)INT32_MAX ||
	    !lf_pixel_format_known(frame->format))
	{
		return false;
	}
	return dd_image_layout(frame->format, (int32_t)frame->width, (int32_t)frame->height, stride, size);
}
