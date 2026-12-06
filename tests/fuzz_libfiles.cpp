// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: libFuzzer harness exercising libfiles' untrusted-input parsers and decoders over an in-memory stream:
// identification, still and media scans, bounded image decoding, and EXIF, IPTC, XMP and ICC parsers.

#include "libfiles/decode.h"
#include "libfiles/exif.h"
#include "libfiles/exif_listing.h"
#include "libfiles/icc.h"
#include "libfiles/identify.h"
#include "libfiles/iptc.h"
#include "libfiles/media.h"
#include "libfiles/properties.h"
#include "libfiles/reader.h"
#include "libfiles/scan.h"
#include "libfiles/stream.h"
#include "libfiles/xmp.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

#ifdef LIBFILES_FUZZER_STANDALONE
#include <fstream>
#include <iterator>
#endif

namespace
{
	// Positional in-memory stream borrowing the fuzzer's buffer without copying.
	class fuzz_stream final : public libfiles::stream
	{
	public:
		explicit fuzz_stream(const std::span<const std::uint8_t> bytes) noexcept : _bytes(bytes) {}

		std::uint64_t size() override { return _bytes.size(); }

		std::size_t read(const std::uint64_t offset, void* const data, const std::size_t size) override
		{
			if (offset >= _bytes.size() || size == 0) return 0;
			const auto available = _bytes.size() - static_cast<std::size_t>(offset);
			const auto count = std::min(available, size);
			std::memcpy(data, _bytes.data() + offset, count);
			return count;
		}

	private:
		std::span<const std::uint8_t> _bytes;
	};

	// Decode sink with strict dimension and memory caps so malformed headers cannot OOM the fuzzer.
	class bounded_sink final : public libfiles::image_sink
	{
	public:
		static constexpr std::uint32_t max_dimension = 2048;
		static constexpr std::uint64_t max_bytes = 2ull * 1024 * 1024;

		bool accept(const libfiles::frame_info& frame) override
		{
			std::size_t stride = 0;
			std::size_t total = 0;
			return fits(frame, stride, total);
		}

		libfiles::pixel_buffer allocate(const libfiles::frame_info& frame) override
		{
			std::size_t stride = 0;
			std::size_t total = 0;
			if (!fits(frame, stride, total)) return {};
			_pixels.assign(total, 0);
			return {_pixels.data(), stride};
		}

	private:
		static bool fits(const libfiles::frame_info& frame, std::size_t& stride, std::size_t& total) noexcept
		{
			if (frame.width == 0 || frame.height == 0 || frame.width > max_dimension || frame.height > max_dimension)
				return false;
			if (frame.working_bytes > max_bytes) return false;

			const auto bpp = static_cast<std::uint64_t>(libfiles::bytes_per_pixel(frame.format));
			const auto row = static_cast<std::uint64_t>(frame.width) * bpp;
			auto bytes = row * frame.height;
			if (frame.format == libfiles::pixel_format::nv12)
			{
				const auto chroma_rows = (static_cast<std::uint64_t>(frame.height) + 1) / 2;
				bytes += row * chroma_rows;
			}
			if (bytes == 0 || bytes > max_bytes) return false;

			stride = static_cast<std::size_t>(row);
			total = static_cast<std::size_t>(bytes);
			return true;
		}

		std::vector<std::uint8_t> _pixels;
	};
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* const data, const std::size_t size)
{
	if (!data && size != 0) return 0;

	const std::span<const std::uint8_t> bytes(data, size);
	const std::string_view text = data ? std::string_view(reinterpret_cast<const char*>(data), size)
	                                   : std::string_view{};

	(void)libfiles::identify(bytes);

	fuzz_stream stream(bytes);

	{
		libfiles::reader r(stream);
		const auto scanned = libfiles::scan(r, libfiles::scan_intent::inspect);
		(void)libfiles::thumbnails(scanned);
		(void)libfiles::read_properties(scanned);
	}

	{
		libfiles::reader r(stream);
		const auto media = libfiles::scan_media(r, libfiles::scan_intent::inspect);
		(void)libfiles::read_properties(media);
	}

	{
		libfiles::reader r(stream);
		libfiles::decoder decoder;
		bounded_sink sink;
		libfiles::decode_options options;
		options.target_width = 256;
		options.target_height = 256;
		options.allow_nv12 = true;
		options.allow_16bit = true;
		options.map_to_srgb = true;
		(void)decoder.decode(r, sink, options);
	}

	(void)libfiles::read_exif(bytes);
	(void)libfiles::list_exif(bytes);

	(void)libfiles::read_iptc(bytes);
	(void)libfiles::list_iptc(bytes);

	{
		libfiles::xmp::meta meta;
		(void)meta.parse(text);
	}

	(void)libfiles::summarize_icc(bytes);
	(void)libfiles::list_icc(bytes);
	(void)libfiles::icc_srgb_mapping(bytes);

	return 0;
}

#ifdef LIBFILES_FUZZER_STANDALONE
int main(const int argc, char** argv)
{
	if (argc <= 1)
	{
		const std::uint8_t sample[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
		(void)LLVMFuzzerTestOneInput(nullptr, 0);
		(void)LLVMFuzzerTestOneInput(sample, sizeof(sample));
		return 0;
	}

	for (int i = 1; i < argc; ++i)
	{
		std::ifstream in(argv[i], std::ios::binary);
		if (!in) return 1;
		const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
		(void)LLVMFuzzerTestOneInput(bytes.data(), bytes.size());
	}
	return 0;
}
#endif
