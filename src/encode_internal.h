// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the JPEG, PNG, WebP and JPEG XL encoders share: the signatures metadata blocks begin
// with, the EXIF block written when an image has no EXIF but an orientation, and how an encode is abandoned
// inside libfiles before its public call answers why.

#pragma once

#include "libfiles/result.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace libfiles::encode_detail
{
	using namespace std::string_view_literals;

	// How an encoder's own code and its codec's error handlers - libjpeg's and libpng's fatal errors, which leave
	// the codec by an exception - abandon an encode. Never past libfiles: the public call that catches it answers
	// its kind and its text in a result.
	class encode_error : public std::runtime_error
	{
	public:
		explicit encode_error(const std::string& what, const libfiles::error kind = libfiles::error::codec_failed) :
			std::runtime_error(what), _kind(kind)
		{
		}

		libfiles::error kind() const noexcept { return _kind; }

	private:
		libfiles::error _kind;
	};

	// Notes one after another, for the message of an encode that failed: the last says why.
	inline std::string joined(const std::vector<std::string>& notes)
	{
		std::string text;
		for (const auto& note : notes)
		{
			if (!text.empty()) text += "; ";
			text += note;
		}
		return text;
	}

	inline constexpr auto xmp_signature = "http://ns.adobe.com/xap/1.0/\0"sv;
	inline constexpr auto icc_signature = "ICC_PROFILE\0"sv;
	inline constexpr std::array<std::uint8_t, 6> exif_signature = {0x45, 0x78, 0x69, 0x66, 0x00, 0x00};
	inline constexpr auto photoshop_signature = "Photoshop 3.0\0"sv;

	inline bool is_exif_signature(const std::span<const std::uint8_t> block)
	{
		return block.size() >= exif_signature.size() &&
		       std::memcmp(exif_signature.data(), block.data(), exif_signature.size()) == 0;
	}

	// One IFD holding the orientation and nothing after it, without the "Exif\0\0" signature.
	inline std::vector<std::uint8_t> orientation_exif(const std::uint16_t orientation)
	{
		return {
			// clang-format off
			0x49, 0x49,
			0x2A, 0x00,
			0x08, 0x00, 0x00, 0x00, // ifd0 offset
			0x01, 0x00, // ifd0 entrycount
			0x12, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, static_cast<std::uint8_t>(orientation), 0x00, 0x00, 0x00,
			// orientation
			0x00, 0x00, 0x00, 0x00, // no next ifd
			// clang-format on
		};
	}

	// Runs a cleanup when it goes out of scope, whichever way.
	template <typename F> class on_exit
	{
		F _f;

	public:
		explicit on_exit(F f) : _f(std::move(f)) {}

		~on_exit() { _f(); }

		on_exit(const on_exit&) = delete;
		on_exit& operator=(const on_exit&) = delete;
	};
}
