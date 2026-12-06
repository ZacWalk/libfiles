// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Pixels in memory - how they lie, memory a decoder writes, and a view of pixels a caller holds, which the
// encoders and the colour conversions read.
//
// libfiles::image_view, libmug::image_view and libdesktop::core::surface_view share the same leading member names and
// enum numbering (format and orientation), so conversion between them is member-wise only - copying each member and
// casting format and orientation - never reinterpret_cast or binary layout punning: orientation differs in width
// (std::uint16_t here vs std::uint8_t enum in libmug and libdesktop), and surface_view adds trailing planar colour
// fields.

#pragma once

#include <cstddef>
#include <cstdint>

namespace libfiles
{
	// How an image lies in memory. Numbered as libmug numbers its pixel formats, so one converts to the other with a
	// cast.
	enum class pixel_format : std::uint8_t
	{
		// Four bytes a pixel: blue, green, red, then a byte that carries no colour and that a reader ignores -
		// Direct3D's B8G8R8X8 and a Windows 32-bit DIB.
		bgrx8 = 0,
		// Planar 4:2:0 YCbCr, BT.601: height rows of width luma samples, then height / 2 rows of width / 2
		// interleaved Cb, Cr pairs. Full range as JFIF defines it, unless limited_range says otherwise. Direct3D's
		// NV12. As decode() writes it, width and height are even and the chroma rows follow the luma rows at the
		// same stride.
		nv12 = 1,
		// Four bytes a pixel: blue, green, red and alpha, the alpha straight rather than premultiplied -
		// Direct3D's B8G8R8A8 as a straight-alpha texture holds it.
		bgra8 = 2,
		// Eight bytes a pixel: red, green, blue and a fourth channel, sixteen bits each in the machine's byte
		// order - Direct3D's R16G16B16A16. The fourth is 65535 in rgbx16 and straight alpha in rgba16.
		rgbx16 = 3,
		rgba16 = 4,
		// One byte a pixel of luma: what jpeg_encoder writes as a grayscale JPEG and encode_png as a grayscale PNG.
		gray8 = 5,
	};

	// The bytes one pixel takes; for nv12, one luma sample's.
	constexpr int bytes_per_pixel(const pixel_format format) noexcept
	{
		switch (format)
		{
		case pixel_format::nv12:
		case pixel_format::gray8: return 1;
		case pixel_format::rgbx16:
		case pixel_format::rgba16: return 8;
		default: return 4;
		}
	}

	// Memory for a decoded image, which a decoder writes: rows of pixels, stride bytes apart. For nv12, the chroma
	// rows follow the luma rows at the same stride.
	struct pixel_buffer
	{
		std::uint8_t* pixels = nullptr;
		std::size_t stride = 0;
	};

	// Pixels a caller holds, read and never written: height rows of width pixels, stride bytes apart, as stored -
	// not turned by their orientation. What the encoders and the colour conversions read, and what decode() writes
	// seen whole. A view borrows: libfiles reads its pixels during a call and keeps nothing of them after it returns.
	//
	// Convert between libfiles::image_view, libmug::image_view and libdesktop::core::surface_view member-wise only
	// (copying each field and casting format and orientation). Never reinterpret_cast or pun binary layout across
	// them: orientation is std::uint16_t here and a std::uint8_t enum in libmug and libdesktop, and surface_view
	// carries additional trailing fields.
	struct image_view
	{
		const std::uint8_t* pixels = nullptr;
		// Bytes from one row to the next: at least a row's pixels.
		std::ptrdiff_t stride = 0;
		int width = 0;
		int height = 0;
		pixel_format format = pixel_format::bgrx8;
		// nv12 (and gray8 in libmug): samples coded at video limited range (16 to 235 for luma, BT.601 for nv12)
		// rather than full range (0 to 255). libfiles' own gray8 encoders write stored bytes as full range.
		bool limited_range = false;
		// How the stored pixels are shown, 1 to 8 as EXIF numbers it - what decode() reads as frame_info's
		// orientation, and what an encoder writes as the file's, as encode.h says of each.
		std::uint16_t orientation = 1;
		// nv12: the chroma plane, its rows chroma_stride bytes apart. Null where it follows the luma plane, as
		// decode() writes it: at pixels + stride * height, its rows stride bytes apart.
		const std::uint8_t* chroma = nullptr;
		std::ptrdiff_t chroma_stride = 0;

		// Pixels to read: a known format, a size above zero, a stride that holds a row, and for nv12 a chroma plane.
		bool valid() const noexcept;
	};
}
