// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Views of pixels: whether one names pixels a reader can read, and the view of what a decode wrote.

#include "libfiles/decode.h"
#include "pixels_internal.h"

namespace libfiles
{
	bool image_view::valid() const noexcept
	{
		if (!pixels || width <= 0 || height <= 0) return false;

		switch (format)
		{
		case pixel_format::bgrx8:
		case pixel_format::bgra8:
		case pixel_format::rgbx16:
		case pixel_format::rgba16:
		case pixel_format::gray8: return stride >= static_cast<std::ptrdiff_t>(detail::row_bytes(*this));
		case pixel_format::nv12:
		{
			const auto chroma_plane = detail::chroma_of(*this);
			return stride >= width && chroma_plane.pixels && chroma_plane.stride >= (width + 1) / 2 * 2;
		}
		}

		return false;
	}

	image_view frame_info::view(const pixel_buffer& memory) const noexcept
	{
		image_view v;
		v.pixels = memory.pixels;
		v.stride = static_cast<std::ptrdiff_t>(memory.stride);
		v.width = static_cast<int>(width);
		v.height = static_cast<int>(height);
		v.format = format;
		v.limited_range = limited_range;
		v.orientation = orientation;
		return v;
	}
}
