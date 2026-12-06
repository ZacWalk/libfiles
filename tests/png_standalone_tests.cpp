// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Verifies that the lightweight libfiles::png target links and encodes PNGs on its own without the full
// libfiles::libfiles library.

#include "libfiles/encode.h"
#include "libfiles/pixels.h"
#include "libfiles/result.h"

#include <cstdint>
#include <cstdio>
#include <vector>

int main()
{
	// 2x2 BGRA8 pixels.
	const std::vector<std::uint8_t> pixels = {
		0x10, 0x20, 0x30, 0xFF, 0x40, 0x50, 0x60, 0x80, 0x70, 0x80, 0x90, 0xFF, 0xA0, 0xB0, 0xC0, 0x00,
	};

	libfiles::image_view view;
	view.pixels = pixels.data();
	view.stride = 8;
	view.width = 2;
	view.height = 2;
	view.format = libfiles::pixel_format::bgra8;
	view.orientation = 6;

	if (!view.valid())
	{
		std::fprintf(stderr, "expected valid image_view\n");
		return 1;
	}

	const auto png = libfiles::encode_png(view, {});
	if (!png || png->data.size() < 8 || png->data[0] != 0x89 || png->data[1] != 'P' || png->data[2] != 'N' ||
	    png->data[3] != 'G')
	{
		std::fprintf(stderr, "encode_png failed: %.*s\n", static_cast<int>(png.message().size()), png.message().data());
		return 1;
	}

	// HDR metadata exercises cICP code point mapping without requiring hdr.cpp.
	const std::vector<std::uint16_t> wide(2 * 2 * 4, 0x4000u);
	libfiles::image_view hdr_view;
	hdr_view.pixels = reinterpret_cast<const std::uint8_t*>(wide.data());
	hdr_view.stride = 16;
	hdr_view.width = 2;
	hdr_view.height = 2;
	hdr_view.format = libfiles::pixel_format::rgba16;

	libfiles::embedded_metadata metadata;
	metadata.hdr = libfiles::hdr_description{};
	const auto hdr_png = libfiles::encode_png(hdr_view, metadata);
	if (!hdr_png || hdr_png->data.size() < 8)
	{
		std::fprintf(stderr, "HDR encode_png failed\n");
		return 1;
	}

	// Invalid input exercises result::message(), and describe() verifies result.cpp linkage.
	const auto invalid = libfiles::encode_png(libfiles::image_view{}, {});
	if (invalid || invalid.error() != libfiles::error::invalid_argument || invalid.message().empty() ||
	    !libfiles::describe(libfiles::error::codec_failed))
	{
		std::fprintf(stderr, "expected invalid_argument error for empty view\n");
		return 1;
	}

	return 0;
}
