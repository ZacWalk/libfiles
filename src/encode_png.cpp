// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding a PNG with libpng, its ICC profile - or an HDR picture's cICP, cLLI and mDCV chunks in its
// place - XMP and EXIF included. Moved from Diffractor's files_png.cpp.

#include "libfiles/encode.h"
#include "encode_internal.h"
#include "hdr_internal.h"
#include "pixels_internal.h"

#include <png.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace libfiles
{
	using namespace encode_detail;

	namespace
	{
		[[noreturn]] void PNGCBAPI png_error_handler(png_structp, const png_const_charp msg)
		{
			throw encode_error(msg);
		}

		// libpng's warnings go to the notes for a log rather than its default handler's stderr.
		void PNGCBAPI png_warning_handler(const png_structp png_ptr, const png_const_charp msg)
		{
			static_cast<std::vector<std::string>*>(png_get_error_ptr(png_ptr))->emplace_back(msg);
		}

		constexpr auto png_xmp_key = "XML:com.adobe.xmp";

		// png_destroy_write_struct only frees the info struct when it is passed in. Destroying the png
		// struct alone leaks the info struct and everything it owns - the iTXt (XMP), the iCCP profile and
		// eXIf - on every image. This owns both so that cannot drift apart, and so the pair survives the
		// C++ exceptions the error handler throws through libpng's C frames.
		class png_writer
		{
			png_structp _png = nullptr;
			png_infop _info = nullptr;

		public:
			explicit png_writer(std::vector<std::string>& notes)
			{
				_png = png_create_write_struct(PNG_LIBPNG_VER_STRING, &notes, png_error_handler, png_warning_handler);

				if (_png)
				{
					_info = png_create_info_struct(_png);
				}

				if (!_png || !_info)
				{
					png_destroy_write_struct(&_png, &_info);
					throw encode_error("could not create png writer");
				}
			}

			~png_writer() { png_destroy_write_struct(&_png, &_info); }

			png_writer(const png_writer&) = delete;
			png_writer& operator=(const png_writer&) = delete;

			png_structp get() const { return _png; }
			png_infop info() const { return _info; }
		};

		void PNGCBAPI png_write_callback(const png_structp png_ptr, const png_bytep data, const png_size_t length)
		{
			auto* p = static_cast<std::vector<std::uint8_t>*>(png_get_io_ptr(png_ptr));
			p->insert(p->end(), data, data + length);
		}
	}

	result<encoded> encode_png(const image_view& image, const embedded_metadata& metadata)
	{
		const auto wide = image.format == pixel_format::rgbx16 || image.format == pixel_format::rgba16;
		const auto gray = image.format == pixel_format::gray8;
		const auto is_rgb = image.format == pixel_format::bgrx8 || image.format == pixel_format::rgbx16;

		if (!wide && !gray && !is_rgb && image.format != pixel_format::bgra8)
			return {error::unsupported, "a PNG is written from bgrx8, bgra8, rgbx16, rgba16 or gray8 pixels"};
		if (!image.valid()) return {error::invalid_argument, "the view holds no picture to encode"};

		encoded out;

		try
		{
			const png_writer png(out.notes);
			auto* const info_ptr = png.info();

			png_set_write_fn(png.get(), &out.data, png_write_callback, nullptr);

			png_set_IHDR(png.get(), info_ptr, static_cast<png_uint_32>(image.width),
			             static_cast<png_uint_32>(image.height), wide ? 16 : 8,
			             gray     ? PNG_COLOR_TYPE_GRAY
			             : is_rgb ? PNG_COLOR_TYPE_RGB
			                      : PNG_COLOR_TYPE_RGBA,
			             PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);

			if (metadata.hdr)
			{
				// The description says what the pixels are, so no profile goes beside it: cICP takes precedence over
				// iCCP for a reader that knows both, and one that knows only iCCP would read the signal as the profile
				// said.
				const auto& hdr = *metadata.hdr;
				png_set_cICP(png.get(), info_ptr, hdr.colour_primaries,
				             static_cast<png_byte>(detail::code_point_of(hdr.transfer)), 0, 1);
				if (hdr.max_cll > 0.0 || hdr.max_fall > 0.0)
					png_set_cLLI(png.get(), info_ptr, hdr.max_cll, hdr.max_fall);

				if (hdr.mastering)
				{
					const auto& p = hdr.mastering->primaries;
					png_set_mDCV(png.get(), info_ptr, p.white_x, p.white_y, p.red_x, p.red_y, p.green_x, p.green_y,
					             p.blue_x, p.blue_y, hdr.mastering->max_luminance, hdr.mastering->min_luminance);
				}
			}
			else if (!metadata.icc.empty())
			{
				png_set_iCCP(png.get(), info_ptr, "icc", PNG_COMPRESSION_TYPE_BASE, metadata.icc.data(),
				             static_cast<png_uint_32>(metadata.icc.size()));
			}
			if (metadata.pixels_per_meter_x > 0 && metadata.pixels_per_meter_y > 0)
				png_set_pHYs(png.get(), info_ptr, metadata.pixels_per_meter_x, metadata.pixels_per_meter_y,
				             PNG_RESOLUTION_METER);

			if (!metadata.xmp.empty())
			{
				png_text text_metadata = {};
				std::vector<std::uint8_t> xmp_text(metadata.xmp.begin(), metadata.xmp.end());
				xmp_text.push_back(0);

				text_metadata.compression = PNG_ITXT_COMPRESSION_NONE;
				text_metadata.key = const_cast<png_charp>(png_xmp_key);
				text_metadata.text = reinterpret_cast<png_charp>(xmp_text.data());
				png_set_text(png.get(), info_ptr, &text_metadata, 1);
			}

			const auto orientation = image.orientation;

			if (!metadata.exif.empty())
			{
				const auto exif_skip = is_exif_signature(metadata.exif) ? exif_signature.size() : 0u;
				png_set_eXIf_1(png.get(), info_ptr, static_cast<png_uint_32>(metadata.exif.size() - exif_skip),
				               const_cast<png_bytep>(metadata.exif.data()) + exif_skip);
			}
			else if (orientation != 1)
			{
				auto exif = orientation_exif(orientation);
				const auto exif_skip = is_exif_signature(exif) ? exif_signature.size() : 0u;
				png_set_eXIf_1(png.get(), info_ptr, static_cast<png_uint_32>(exif.size() - exif_skip),
				               exif.data() + exif_skip);
			}

			std::vector<std::uint8_t*> rows(static_cast<std::size_t>(image.height));

			for (auto y = 0; y < image.height; ++y)
			{
				rows[static_cast<std::size_t>(y)] = const_cast<std::uint8_t*>(detail::row_of(image, y));
			}

			png_set_compression_level(png.get(), 6);
			png_set_rows(png.get(), info_ptr, rows.data());

			// Sixteen-bit samples are red first and in the machine's order, which PNG stores big-endian; bytes are
			// blue first, and a grey byte is written as it is.
			auto transforms = wide ? PNG_TRANSFORM_SWAP_ENDIAN : gray ? PNG_TRANSFORM_IDENTITY : PNG_TRANSFORM_BGR;
			if (is_rgb) transforms |= PNG_TRANSFORM_STRIP_FILLER_AFTER;
			png_write_png(png.get(), info_ptr, transforms, nullptr);
		}
		catch (const encode_error& e)
		{
			return {e.kind(), e.what()};
		}

		return out;
	}
}
