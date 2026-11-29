// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the format scanners share and do not export: byte-order loads, the structure-row
// helpers, each format's scanner, and the zlib inflate and CRC-32 that PNG needs.

#pragma once

#include "libfiles/scan.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace libfiles::detail
{
	file_type identify_reader(reader& r);

	// Thrown by a scanner for a file it cannot read as its format.
	class format_error : public std::runtime_error
	{
	public:
		using std::runtime_error::runtime_error;
	};

	// The largest image edge a scan reports as read. The decoders that consume a scan bound their
	// allocations by it, so a header field past it is treated as a fault rather than a size.
	inline constexpr std::int64_t max_image_dimension = 65535;

	// A structure row keeps at most this much of a payload: as much as a hex listing would show.
	inline constexpr std::size_t max_structure_bytes = 4096;

	inline std::uint16_t load_be16(const std::uint8_t* const p)
	{
		return static_cast<std::uint16_t>(p[0] << 8 | p[1]);
	}

	inline std::uint16_t load_le16(const std::uint8_t* const p)
	{
		return static_cast<std::uint16_t>(p[1] << 8 | p[0]);
	}

	inline std::uint32_t load_be32(const std::uint8_t* const p)
	{
		return static_cast<std::uint32_t>(p[0]) << 24 | static_cast<std::uint32_t>(p[1]) << 16 |
		       static_cast<std::uint32_t>(p[2]) << 8 | p[3];
	}

	inline std::uint32_t load_le32(const std::uint8_t* const p)
	{
		return static_cast<std::uint32_t>(p[3]) << 24 | static_cast<std::uint32_t>(p[2]) << 16 |
		       static_cast<std::uint32_t>(p[1]) << 8 | p[0];
	}

	inline bool starts_with(const std::span<const std::uint8_t> bytes, const std::string_view prefix)
	{
		return bytes.size() >= prefix.size() &&
		       std::equal(prefix.begin(), prefix.end(), bytes.begin(),
		                  [](const char a, const std::uint8_t b) { return static_cast<std::uint8_t>(a) == b; });
	}

	// The structure report's rows. A leaf row sits at depth 1 under the section before it.
	structure_row& add_row(std::vector<structure_row>& rows, std::string key, std::string value);
	void add_structure_row(std::vector<structure_row>& rows, std::string_view key, std::string value,
	                       std::string_view shape = {}, std::string detail = {});
	// As above, keeping up to max_structure_bytes of the payload for a hex listing.
	void add_structure_bytes(std::vector<structure_row>& rows, std::string_view key, std::string value,
	                         std::string_view shape, std::span<const std::uint8_t> payload);
	void add_structure_section(std::vector<structure_row>& rows, std::string_view key, std::string_view id,
	                           bool open_by_default = false);
	// Drops the sections a file had nothing to put in, and counts the rows of the rest.
	void finish_structure_sections(std::vector<structure_row>& rows);

	scan_result scan_jpeg(reader& r, scan_intent intent, const scan_limits& limits);
	struct document_decode;
	scan_result scan_png(reader& r, document_decode* document = nullptr, scan_intent intent = scan_intent::index);
	scan_result scan_webp(reader& r, scan_intent intent);
	scan_result scan_gif(reader& r);
	scan_result scan_psd(reader& r);
	scan_result scan_bmp(reader& r);
	scan_result scan_tiff(reader& r);
	scan_result scan_heif(reader& r, scan_intent intent);
	scan_result scan_jxl(reader& r, scan_intent intent, const scan_limits& limits);

	// The XMP packet of a HEIF or JPEG XL file, found as scan() finds it but read alone. A file whose
	// structure cannot be read throws format_error or read_error; false means the packet is there but
	// cannot be read - a JPEG XL packet in a Brotli-compressed box with no decompressor to read it, or one
	// larger than a scan keeps.
	bool heif_packet(reader& r, std::vector<std::uint8_t>& packet);
	bool jxl_packet(reader& r, std::vector<std::uint8_t>& packet, const brotli_decompressor* brotli = nullptr);

	// The decoder built by libfiles when LIBFILES_JXL is enabled. A null result means this build has
	// no built-in decoder; callers that accept an injected decompressor keep passing its address instead.
	const brotli_decompressor* default_brotli_decompressor() noexcept;

	// What one JPEG XL scan lets the caller's Brotli decompressor produce, across all of its
	// compressed boxes: twice the 16 MiB a scan keeps of one metadata block.
	inline constexpr std::size_t max_jxl_decompressed = 32u * 1024u * 1024u;

	// The signature box that begins a JPEG XL container, and so every JPEG XL file but a bare codestream.
	inline constexpr std::uint8_t jxl_container_signature[12] = {0,   0,   0,    0x0C, 'J',  'X',
	                                                             'L', ' ', 0x0D, 0x0A, 0x87, 0x0A};

	// A box of a JPEG XL container, where the read passed it.
	struct jxl_box_place
	{
		std::uint64_t offset = 0;
		// The whole box, its header included; a box of size zero runs to the end of the file.
		std::uint64_t size = 0;
		std::uint32_t header = 8;
		// A 'brob' box, which holds the box Brotli-compressed.
		bool compressed = false;
	};

	// Where a JPEG XL file keeps what its writer changes, read as the scan reads the file.
	struct jxl_layout
	{
		// The read reached the end of the file without a fault, and the codestream's headers read.
		bool whole = false;
		bool container = false;
		// The box the packet is read from - the last XMP box - and the packet, which is none when the box
		// is compressed and no decompressor was given.
		std::optional<jxl_box_place> xmp_box;
		std::optional<std::vector<std::uint8_t>> xmp;
		// The box the EXIF is read from - the last that could be read - and what it holds: the offset to
		// the TIFF header, then the block.
		std::optional<jxl_box_place> exif_box;
		std::vector<std::uint8_t> exif;
		// The last Exif box was left unread - compressed, with no decompressor to read it - so a reader
		// that has one reads another block than exif_box holds.
		bool exif_unread = false;
		// The first XMP and Exif boxes, which libjxl takes to give back the JPEG a 'jbrd' box describes,
		// and whether the file has such a box.
		std::optional<std::uint64_t> first_xmp_box;
		std::optional<std::uint64_t> first_exif_box;
		bool jpeg_reconstruction = false;
		// Where the codestream's first box begins.
		std::uint64_t codestream_box = 0;
		// The part of the codestream its header lies in: where its bytes start and how many it holds, and whether
		// libjxl reads it first - the 'jxlc' box, the first 'jxlp', or a bare codestream.
		std::uint64_t codestream_data = 0;
		std::uint64_t codestream_part = 0;
		bool codestream_first = false;
		// A 'jxli' box, whose offsets count the codestream's bytes.
		bool frame_index = false;
	};

	// The file read as scan_jxl reads it, with the caller's decompressor for its compressed boxes, if any.
	// A null pointer is the built-in bounded decoder when LIBFILES_JXL is enabled.
	jxl_layout read_jxl_layout(reader& r, const brotli_decompressor* brotli);

	// A JPEG XL codestream's first bytes rewritten: its first `replaced` bytes give way to `bytes`.
	struct jxl_header_edit
	{
		std::size_t replaced = 0;
		std::vector<std::uint8_t> bytes;
	};

	// The codestream's header with its orientation, 1 to 8, as libjxl reads it: rewritten where the header holds one,
	// else written in, with what makes the bits added a whole number of bytes - an explicit default tone mapping, or
	// a bit depth of 8 in its longest form - so every byte after the header keeps its alignment. Nothing replaced
	// for 1 in a header that holds none, which is its default. Nothing when the header cannot be read from these
	// bytes.
	std::optional<jxl_header_edit> jxl_orientation_edit(std::span<const std::uint8_t> codestream,
	                                                    std::uint32_t orientation);

	// The most codestream parts a JPEG XL file's read holds at once - parts not yet read, and parts
	// held until their turn - which stays small however many 'jxlp' boxes the file has. For tests.
	std::size_t jxl_parts_held(reader& r);

	// Removes what HEIF and JPEG XL put before an Exif block's TIFF header, as Diffractor did: the
	// four-byte offset to that header, then a JPEG "Exif\0\0" signature if one follows it.
	void strip_exif_offset(std::vector<std::uint8_t>& exif);

	// The canvas a WebP's header declares, read as scan_webp reads it. False when it cannot be read.
	bool webp_canvas(reader& r, std::uint32_t& width, std::uint32_t& height, bool& has_alpha);

	// Inflates a zlib stream (RFC 1950): the whole stream, its Adler-32 checked, into at most
	// max_output bytes. False for anything malformed, truncated or larger, with out undefined.
	bool zlib_inflate(std::span<const std::uint8_t> in, std::vector<std::uint8_t>& out, std::size_t max_output);

	// Inflates only the first `length` bytes of a zlib stream, as libpng reads a colour profile: what
	// follows them, the Adler-32 included, is never examined. False if the stream fails or ends first;
	// input_ended, when given, tells whether it failed only by running out of input.
	bool zlib_inflate_prefix(std::span<const std::uint8_t> in, std::vector<std::uint8_t>& out, std::size_t length,
	                         bool* input_ended = nullptr);

	// The CRC-32 of ISO 3309, as PNG and zip use it. Pass 0 to start.
	std::uint32_t crc32(std::uint32_t crc, std::span<const std::uint8_t> data) noexcept;
}
