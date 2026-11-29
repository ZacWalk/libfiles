// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the readers of an image_view share: the rows and planes it names, and the orientation an encoder
// writes for it.

#pragma once

#include "libfiles/pixels.h"

#include <cstddef>
#include <cstdint>

namespace libfiles::detail
{
	// The view's orientation, 1 to 8: any other value reads as 1, upright.
	constexpr std::uint16_t orientation_of(const image_view& image) noexcept
	{
		return image.orientation >= 1 && image.orientation <= 8 ? image.orientation : 1;
	}

	// Row y of the view's pixels - its luma, for nv12.
	inline const std::uint8_t* row_of(const image_view& image, const int y) noexcept
	{
		return image.pixels + static_cast<std::ptrdiff_t>(y) * image.stride;
	}

	struct plane
	{
		const std::uint8_t* pixels = nullptr;
		std::ptrdiff_t stride = 0;
	};

	// An nv12 view's chroma plane: the one it names, or the one that follows its luma.
	inline plane chroma_of(const image_view& image) noexcept
	{
		if (image.chroma) return {image.chroma, image.chroma_stride};
		if (!image.pixels) return {};
		return {image.pixels + static_cast<std::ptrdiff_t>(image.height) * image.stride, image.stride};
	}

	// The bytes of one row of pixels - of luma, for nv12 - as a size, for a view that is valid().
	inline std::size_t row_bytes(const image_view& image) noexcept
	{
		return static_cast<std::size_t>(image.width) * static_cast<std::size_t>(bytes_per_pixel(image.format));
	}
}
