// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The PNG scanner: one walk over the chunks. IHDR gives the dimensions and pixel format;
// iCCP, eXIf and the "XML:com.adobe.xmp" text chunk give the metadata, and a cICP naming PQ or HLG that the
// picture is HDR. Metadata may follow the image data, so the walk continues to IEND - over chunk headers
// only, never the image data itself. Asked to inspect, it also lists the header's fields, the colour chunks -
// cICP, cLLI and mDCV - and each chunk type with its count and bytes.
//
// The rules are those of the reader this replaced, which was two: libpng's header read, up to the
// first IDAT, and a walk of every chunk for metadata. What makes a file unreadable is what made
// libpng 1.6.59 fail - a bad signature or IHDR, an unknown critical chunk, a misplaced IEND, or a
// palette image without a valid PLTE. The colour profile and cICP are libpng's. The XMP and Exif are the
// walk's: the last valid chunk of each, with a damaged one ending the search. Where the walk ended before
// finding one, the chunk libpng accepted before the first IDAT stands in.

#include "scan_internal.h"
#include "document_internal.h"
#include "hdr_internal.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <optional>

namespace libfiles::detail
{
	namespace
	{
		constexpr std::uint8_t png_signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
		constexpr std::string_view png_xmp_key = "XML:com.adobe.xmp";

		// What a metadata chunk, and what it inflates to, may hold before the walk refuses it.
		constexpr std::size_t max_metadata_chunk = 16u * 1024u * 1024u;
		constexpr std::size_t max_decompressed_text = 16u * 1024u * 1024u;

		// libpng's limits: an image edge, and its allocation limit, which bounds profiles, eXIf, text
		// chunks and inflated text.
		constexpr std::uint32_t max_png_dimension = 1000000u;
		constexpr std::size_t png_chunk_max = 8000000u;
		constexpr std::uint32_t max_png_uint31 = 0x7fffffffu;

		// The smallest zlib stream: header, an empty stored block, and the Adler-32.
		constexpr std::size_t lz77_min = 2u + 5u + 4u;

		constexpr std::uint32_t chunk_type(const char (&name)[5])
		{
			return static_cast<std::uint32_t>(static_cast<std::uint8_t>(name[0])) << 24 |
			       static_cast<std::uint32_t>(static_cast<std::uint8_t>(name[1])) << 16 |
			       static_cast<std::uint32_t>(static_cast<std::uint8_t>(name[2])) << 8 |
			       static_cast<std::uint8_t>(name[3]);
		}

		constexpr auto IHDR = chunk_type("IHDR");
		constexpr auto PLTE = chunk_type("PLTE");
		constexpr auto IDAT = chunk_type("IDAT");
		constexpr auto IEND = chunk_type("IEND");
		constexpr auto iCCP = chunk_type("iCCP");
		constexpr auto cICP = chunk_type("cICP");
		constexpr auto eXIf = chunk_type("eXIf");
		constexpr auto tEXt = chunk_type("tEXt");
		constexpr auto zTXt = chunk_type("zTXt");
		constexpr auto iTXt = chunk_type("iTXt");
		// An animated PNG's control chunk, which comes before the image data.
		constexpr auto acTL = chunk_type("acTL");
		// The colour chunks an HDR picture's description adds beside cICP, with the spellings of the drafts before the
		// third edition, and the chunk that says a picture is sRGB's.
		constexpr auto cLLI = chunk_type("cLLI");
		constexpr auto cLLi = chunk_type("cLLi");
		constexpr auto mDCV = chunk_type("mDCV");
		constexpr auto mDCv = chunk_type("mDCv");
		constexpr auto sRGB = chunk_type("sRGB");

		// The chunk types a listing names, the rest counted together.
		constexpr std::size_t max_listed_chunk_types = 64;

		std::string colour_type_text(const std::uint8_t color_type)
		{
			switch (color_type)
			{
			case 0: return "grey";
			case 2: return "RGB";
			case 3: return "palette";
			case 4: return "grey and alpha";
			case 6: return "RGB and alpha";
			default: return std::format("{}", color_type);
			}
		}

		bool is_critical(const std::uint32_t type)
		{
			return (type & 0x20000000u) == 0;
		}

		bool is_valid_type(const std::uint32_t type)
		{
			for (auto shift = 0; shift < 32; shift += 8)
			{
				const auto c = static_cast<std::uint8_t>(type >> shift);
				if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return false;
			}

			return true;
		}

		bool crc_matches(reader& r, const std::uint64_t type_pos, const std::uint32_t length)
		{
			const auto checked = r.view(type_pos, static_cast<std::size_t>(length) + 8u);
			const auto expected = load_be32(checked.data() + 4u + length);
			return crc32(0, checked.first(4u + length)) == expected;
		}

		bool is_tiff_header(const std::span<const std::uint8_t> data)
		{
			if (data.size() < 4) return false;
			const auto header = load_be32(data.data());
			return header == 0x49492A00 || header == 0x4D4D002A;
		}

		// The walk takes an eXIf with or without the JPEG "Exif\0\0" signature some writers put first.
		std::span<const std::uint8_t> walk_exif_payload(std::span<const std::uint8_t> data)
		{
			if (starts_with(data, {"Exif\0\0", 6})) data = data.subspan(6);
			return is_tiff_header(data) ? data : std::span<const std::uint8_t>{};
		}

		std::span<const std::uint8_t> after(const std::span<const std::uint8_t> data,
		                                    const std::span<const std::uint8_t>::iterator at)
		{
			return data.subspan(static_cast<std::size_t>(at - data.begin()));
		}

		bool has_xmp_key(const std::span<const std::uint8_t> data, std::span<const std::uint8_t>::iterator& key_end)
		{
			key_end = std::ranges::find(data, std::uint8_t{0});
			return key_end != data.end() &&
			       std::string_view(reinterpret_cast<const char*>(data.data()),
			                        static_cast<std::size_t>(key_end - data.begin())) == png_xmp_key;
		}

		// The walk's reading of an XMP text chunk. A packet that fails to inflate reads as empty, and
		// replaces any earlier one. Nothing is returned for a chunk that is not XMP or is malformed.
		std::optional<std::vector<std::uint8_t>> walk_text_chunk(const std::uint32_t type,
		                                                         const std::span<const std::uint8_t> data)
		{
			std::span<const std::uint8_t>::iterator key_end;
			if (!has_xmp_key(data, key_end)) return {};

			const auto rest = after(data, key_end);
			std::vector<std::uint8_t> text;

			if (type == tEXt)
			{
				return std::vector<std::uint8_t>(rest.begin() + 1, rest.end());
			}

			if (type == zTXt)
			{
				if (rest.size() < 2 || rest[1] != 0) return {};
				if (!zlib_inflate(rest.subspan(2), text, max_decompressed_text)) text.clear();
				return text;
			}

			if (rest.size() < 3) return {};

			const auto compressed = rest[1] != 0;
			if (rest[2] != 0) return {};

			const auto language_end = std::find(rest.begin() + 3, rest.end(), std::uint8_t{0});
			if (language_end == rest.end()) return {};

			const auto translated_end = std::find(language_end + 1, rest.end(), std::uint8_t{0});
			if (translated_end == rest.end()) return {};

			const auto body = after(rest, translated_end + 1);

			if (compressed && !zlib_inflate(body, text, max_decompressed_text)) text.clear();
			if (!compressed) text.assign(body.begin(), body.end());
			return text;
		}

		// libpng's reading of the same chunk, before the first IDAT. It keeps only what it could read
		// whole: a compressed packet that fails to inflate is no packet at all.
		std::optional<std::vector<std::uint8_t>> libpng_text_chunk(const std::uint32_t type,
		                                                           const std::span<const std::uint8_t> data)
		{
			std::span<const std::uint8_t>::iterator key_end;
			if (!has_xmp_key(data, key_end)) return {};

			const auto rest = after(data, key_end);
			std::vector<std::uint8_t> text;

			if (type == tEXt)
			{
				return std::vector<std::uint8_t>(rest.begin() + 1, rest.end());
			}

			if (type == zTXt)
			{
				if (rest.size() < 3 || rest[1] != 0) return {};
				if (!zlib_inflate(rest.subspan(2), text, png_chunk_max)) return {};
				return text;
			}

			// iTXt: compression flag 0, or 1 with method 0, then the language and translated keyword.
			if (rest.size() < 5) return {};

			const auto flag = rest[1];
			if (flag != 0 && (flag != 1 || rest[2] != 0)) return {};

			const auto language_end = std::find(rest.begin() + 3, rest.end(), std::uint8_t{0});
			if (language_end == rest.end()) return {};

			const auto translated_end = std::find(language_end + 1, rest.end(), std::uint8_t{0});
			if (translated_end == rest.end()) return {};

			const auto body = after(rest, translated_end + 1);

			if (flag == 0) return std::vector<std::uint8_t>(body.begin(), body.end());
			if (body.empty() || !zlib_inflate(body, text, png_chunk_max)) return {};
			return text;
		}

		std::uint32_t icc_field(const std::vector<std::uint8_t>& profile, const std::size_t offset)
		{
			return load_be32(profile.data() + offset);
		}

		// The colour profile in an iCCP chunk, as libpng 1.6.59 accepts one: the declared number of
		// bytes inflates, the header is a well-formed ICC header whose colour space suits the image,
		// and every tag lies inside the profile. libpng examines nothing past the profile - not the
		// rest of the stream, nor the chunk's CRC. input_ended, when given, is set when the profile was
		// refused only because data ran out before the profile did.
		std::vector<std::uint8_t> read_icc_profile(const std::span<const std::uint8_t> data,
		                                           const std::uint8_t color_type, document_decode* document,
		                                           bool* const input_ended = nullptr)
		{
			// The keyword is read from the first 81 bytes, and at least a minimal zlib stream must follow those.
			const auto read_length = std::min<std::size_t>(81u, data.size());
			if (data.size() - read_length < lz77_min) return {};

			std::size_t key_len = 0;
			while (key_len < 80 && key_len < read_length && data[key_len] != 0) ++key_len;

			if (key_len < 1 || key_len > 79) return {};
			if (key_len + 1 >= read_length || data[key_len + 1] != 0) return {};

			const auto stream = data.subspan(key_len + 2);
			constexpr std::size_t header_size = 132;

			std::vector<std::uint8_t> profile;
			if (document) document->working_bytes(header_size);
			if (!zlib_inflate_prefix(stream, profile, header_size, input_ended)) return {};

			const auto profile_length = icc_field(profile, 0);

			if (profile_length < header_size || profile_length > png_chunk_max) return {};
			if (document) document->working_bytes(profile_length);
			if (profile[8] > 3 && (profile_length & 3u) != 0) return {}; // version 4 profiles are padded

			const auto tag_count = icc_field(profile, 128);
			if (tag_count > 357913930u || profile_length < header_size + 12u * tag_count) return {};

			if (icc_field(profile, 64) >= 0xffff) return {};     // rendering intent
			if (icc_field(profile, 36) != 0x61637370) return {}; // 'acsp'

			const auto color_space = icc_field(profile, 16);
			const auto has_color = (color_type & 2) != 0;

			if (has_color && color_space != 0x52474220) return {};  // 'RGB '
			if (!has_color && color_space != 0x47524159) return {}; // 'GRAY'

			const auto device_class = icc_field(profile, 12);
			if (device_class == 0x61627374 || device_class == 0x6c696e6b) return {}; // 'abst', 'link'

			const auto pcs = icc_field(profile, 20);
			if (pcs != 0x58595a20 && pcs != 0x4c616220) return {}; // 'XYZ ', 'Lab '

			if (!zlib_inflate_prefix(stream, profile, profile_length, input_ended)) return {};

			for (std::uint32_t i = 0; i < tag_count; ++i)
			{
				const auto entry = header_size + 12u * i;
				const auto tag_offset = icc_field(profile, entry + 4);
				const auto tag_length = icc_field(profile, entry + 8);

				if (tag_offset > profile_length || tag_length > profile_length - tag_offset) return {};
			}

			return profile;
		}

		bool is_valid_ihdr(const std::uint8_t* p)
		{
			const auto width = load_be32(p);
			const auto height = load_be32(p + 4);
			const auto bit_depth = p[8];
			const auto color_type = p[9];

			if (width == 0 || height == 0) return false;
			if (width > max_png_uint31 || height > max_png_uint31) return false;
			if (width > max_png_dimension || height > max_png_dimension) return false;
			if (bit_depth != 1 && bit_depth != 2 && bit_depth != 4 && bit_depth != 8 && bit_depth != 16) return false;
			if (color_type == 1 || color_type == 5 || color_type > 6) return false;
			if (color_type == 3 && bit_depth > 8) return false;
			if ((color_type == 2 || color_type == 4 || color_type == 6) && bit_depth < 8) return false;
			if (p[10] != 0 || p[11] != 0 || p[12] > 1) return false; // compression, filter, interlace

			return true;
		}

		void document_text(document_decode& document, const std::uint32_t type,
		                   const std::span<const std::uint8_t> data)
		{
			const auto key_end = std::ranges::find(data, 0);
			const auto key_size = static_cast<std::size_t>(key_end - data.begin());
			if (key_end == data.end() || key_size == 0 || key_size > 79)
			{
				document.result.warnings.emplace_back("a PNG text keyword is invalid");
				return;
			}
			const std::string_view key(reinterpret_cast<const char*>(data.data()), key_size);
			if (key == png_xmp_key) return;
			auto body = data.subspan(key_size + 1);
			std::vector<std::uint8_t> inflated;
			std::size_t prefix_size = key_size + 1;
			bool compressed = type == zTXt;
			if (type == zTXt)
			{
				if (body.empty() || body[0] != 0)
				{
					document.result.warnings.emplace_back("a PNG text compression method is invalid");
					return;
				}
				body = body.subspan(1);
			}
			else if (type == iTXt)
			{
				if (body.size() < 4 || body[0] > 1 || body[1] != 0)
				{
					document.result.warnings.emplace_back("a PNG international text header is invalid");
					return;
				}
				compressed = body[0] == 1;
				const auto language_end = std::find(body.begin() + 2, body.end(), 0);
				const auto translated_end = language_end == body.end() ? body.end()
				                                                       : std::find(language_end + 1, body.end(), 0);
				if (translated_end == body.end())
				{
					document.result.warnings.emplace_back("a PNG international text language is truncated");
					return;
				}
				body = after(body, translated_end + 1);
				prefix_size = static_cast<std::size_t>(body.data() - data.data());
			}
			if (compressed)
			{
				const auto limit = static_cast<std::size_t>(
					std::min<std::uint64_t>(max_decompressed_text, document.options.maximum_working_bytes));
				if (!zlib_inflate(body, inflated, limit))
				{
					document.result.warnings.emplace_back("a PNG text value could not be inflated within its limit");
					return;
				}
				body = inflated;
			}
			document.working_bytes(body.size());
			if (type != iTXt && (key == "Author" || key == "Comment"))
			{
				document.output.metadata(key == "Author" ? document_metadata::author : document_metadata::comment,
				                         body);
				return;
			}
			document.working_bytes(4ull + prefix_size + body.size());
			std::vector<std::uint8_t> block;
			const char* name = type == iTXt ? "iTXt" : "tEXt";
			block.insert(block.end(), name, name + 4);
			block.insert(block.end(), data.begin(), data.begin() + prefix_size);
			if (type == iTXt) block[4 + key_size + 1] = 0;
			block.insert(block.end(), body.begin(), body.end());
			document.output.metadata(document_metadata::png_text, block);
		}
	}

	struct png_chunk_tally
	{
		std::uint32_t type = 0;
		std::uint64_t count = 0;
		std::uint64_t bytes = 0;
	};

	struct png_scan_state
	{
		scan_result& result;
		document_decode* document = nullptr;
		bool inspect = false;
		bool seen_ihdr = false;
		bool seen_plte = false;
		bool seen_idat = false;
		bool have_cicp = false;
		bool have_profile = false;
		bool has_srgb = false;
		bool searching = true;
		std::uint8_t color_type = 0;
		std::uint8_t interlace = 0;
		std::optional<std::array<std::uint8_t, 4>> cicp_values;
		std::optional<std::array<std::uint32_t, 2>> light_level;
		std::optional<std::array<std::uint32_t, 2>> mastering;
		std::optional<std::uint32_t> frames;
		std::vector<png_chunk_tally> chunks;
		png_chunk_tally other_chunks;
		std::optional<std::vector<std::uint8_t>> walk_exif;
		std::optional<std::vector<std::uint8_t>> walk_xmp;
		std::optional<std::vector<std::uint8_t>> libpng_exif;
		std::optional<std::vector<std::uint8_t>> libpng_xmp;
	};

	void handle_pre_idat_chunk(reader& r, png_scan_state& st, const std::uint64_t pos, const std::uint64_t data_pos,
	                           const std::uint32_t length, const std::uint32_t type, const bool chunk_fits)
	{
		if (length > max_png_uint31) throw format_error("png chunk length out of range");
		if (!is_valid_type(type)) throw format_error("invalid png chunk type");
		if (!st.seen_ihdr && type != IHDR) throw format_error("png is missing IHDR");

		// Every chunk before the image data is read whole, its CRC included.
		if (type != IDAT && !chunk_fits) throw format_error("png chunk runs past the end of the file");

		const auto palette = st.color_type == 3;
		auto& result = st.result;

		if (type == IHDR)
		{
			if (st.seen_ihdr || length != 13u || !crc_matches(r, pos + 4, length))
				throw format_error("invalid png IHDR");

			const auto* const ihdr = r.view(data_pos, 13).data();
			if (!is_valid_ihdr(ihdr)) throw format_error("invalid png IHDR");

			st.seen_ihdr = true;
			result.width = load_be32(ihdr);
			result.height = load_be32(ihdr + 4);
			st.color_type = ihdr[9];
			st.interlace = ihdr[12];

			result.picture.chroma = (st.color_type & 2) != 0 ? chroma_format::rgb : chroma_format::gray;
			result.picture.bit_depth = ihdr[8];
			result.picture.alpha = (st.color_type & 4) != 0;
			result.picture.palette = st.color_type == 3;

			switch (st.color_type)
			{
			case 0: result.pixel_format = "gray"; break;
			case 3: result.pixel_format = "palette"; break;
			case 2: result.pixel_format = "rgb"; break;
			case 6: result.pixel_format = "rgba"; break;
			default: break;
			}
			return;
		}

		if (type == PLTE)
		{
			if (st.seen_plte || length > 768u || length % 3u != 0)
			{
				if (palette) throw format_error("invalid png PLTE");
			}
			else if ((st.color_type & 2) != 0)
			{
				if (palette && !crc_matches(r, pos + 4, length)) throw format_error("damaged png PLTE");
				st.seen_plte = true;
			}
			return;
		}

		if (type == IDAT)
		{
			if (palette && !st.seen_plte) throw format_error("png palette image has no PLTE");
			st.seen_idat = true;
			result.success = true;
			return;
		}

		if (type == IEND) throw format_error("png has no image data");
		if (is_critical(type)) throw format_error("unknown critical png chunk");

		if (type == cICP)
		{
			if (!st.have_cicp && !st.seen_plte && length == 4u && crc_matches(r, pos + 4, length))
			{
				const auto* const cicp = r.view(data_pos, 4).data();
				if (cicp[2] == 0)
				{
					st.have_cicp = true;
					result.hdr = hdr_transfer_of(cicp[1]).has_value();
					result.colour_primaries = cicp[0];
					result.colour_transfer = cicp[1];
					st.cicp_values = std::array{cicp[0], cicp[1], cicp[2], cicp[3]};
				}
			}
		}
		else if (st.inspect && (type == cLLI || type == cLLi || type == mDCV || type == mDCv || type == sRGB))
		{
			if (length <= 24u && crc_matches(r, pos + 4, length))
			{
				const auto* const data = r.view(data_pos, length).data();
				if ((type == cLLI || type == cLLi) && length == 8u)
					st.light_level = std::array{load_be32(data), load_be32(data + 4)};
				else if ((type == mDCV || type == mDCv) && length == 24u)
					st.mastering = std::array{load_be32(data + 20), load_be32(data + 16)};
				else if (type == sRGB) st.has_srgb = true;
			}
		}
		else if (type == iCCP)
		{
			if (!st.have_profile && !st.seen_plte && length >= 3u + lz77_min)
			{
				if (st.document) st.document->working_bytes(length);
				const auto window = std::min<std::size_t>(length, max_metadata_chunk);
				auto input_ended = false;
				auto profile = read_icc_profile(r.view(data_pos, window), st.color_type, st.document, &input_ended);
				if (profile.empty() && input_ended && window < length)
					profile = read_icc_profile(r.view(data_pos, length), st.color_type, st.document);
				if (!profile.empty())
				{
					result.metadata.icc = std::move(profile);
					st.have_profile = true;
				}
			}
		}
		else if (type == eXIf)
		{
			if (!st.libpng_exif && length >= 4u && length <= png_chunk_max && crc_matches(r, pos + 4, length))
			{
				const auto data = r.view(data_pos, length);
				if (is_tiff_header(data)) st.libpng_exif.emplace(data.begin(), data.end());
			}
		}
		else if (type == acTL)
		{
			result.animated = true;
			if (st.inspect && length >= 8u && crc_matches(r, pos + 4, length)) st.frames = r.be32(data_pos);
		}
		else if (type == tEXt || type == zTXt || type == iTXt)
		{
			const auto buffer = static_cast<std::size_t>(length) + (type == zTXt ? 0u : 1u);
			if (buffer <= png_chunk_max && crc_matches(r, pos + 4, length))
			{
				auto text = libpng_text_chunk(type, r.view(data_pos, length));
				if (text) st.libpng_xmp = std::move(text);
			}
		}
	}

	void handle_chunk_metadata(reader& r, png_scan_state& st, const std::uint64_t pos, const std::uint64_t data_pos,
	                           const std::uint32_t length, const std::uint32_t type)
	{
		if (st.document && (type == tEXt || type == zTXt || type == iTXt || type == chunk_type("iPTC") ||
		                    type == chunk_type("iPSH") || type == chunk_type("pHYs")))
		{
			st.document->working_bytes(length);
			if (length <= max_metadata_chunk && crc_matches(r, pos + 4, length))
			{
				const auto data = r.view(data_pos, length);
				if (type == tEXt || type == zTXt || type == iTXt) document_text(*st.document, type, data);
				else if (type == chunk_type("pHYs"))
				{
					if (length == 9 && data[8] == 1)
					{
						st.document->result.info.has_resolution = true;
						st.document->result.info.pixels_per_meter_x = load_be32(data.data());
						st.document->result.info.pixels_per_meter_y = load_be32(data.data() + 4);
					}
				}
				else
				{
					st.document->output.metadata(
						type == chunk_type("iPTC") ? document_metadata::iptc : document_metadata::photoshop, data);
				}
			}
		}

		if (st.searching && (type == eXIf || type == tEXt || type == zTXt || type == iTXt))
		{
			if (length > max_metadata_chunk || !crc_matches(r, pos + 4, length))
			{
				st.searching = false;
			}
			else if (type == eXIf)
			{
				const auto exif = walk_exif_payload(r.view(data_pos, length));
				if (!exif.empty()) st.walk_exif.emplace(exif.begin(), exif.end());
			}
			else
			{
				auto text = walk_text_chunk(type, r.view(data_pos, length));
				if (text) st.walk_xmp = std::move(text);
			}
		}
	}

	void populate_png_structure(const png_scan_state& st, const std::uint64_t file_size)
	{
		auto& result = st.result;
		auto& rows = result.structure;
		add_structure_section(rows, "Summary", "png.summary", true);
		add_structure_row(rows, "File size", std::format("{} bytes", file_size));
		add_structure_row(rows, "Dimensions", std::format("{} x {}", result.width, result.height));
		add_structure_row(rows, "Colour type", colour_type_text(st.color_type));
		add_structure_row(rows, "Bit depth",
		                  std::format("{} bits {}", result.picture.bit_depth,
		                              st.color_type == 3 ? "an index" : "a sample"));
		add_structure_row(rows, "Interlace", st.interlace == 1 ? "Adam7" : "none");
		add_structure_row(rows, "Colour profile",
		                  !result.metadata.icc.empty() ? "ICC"
		                  : st.have_cicp               ? "cICP (coded primaries and transfer)"
		                  : st.has_srgb                ? "sRGB"
		                                               : "none");

		if (st.cicp_values)
		{
			const auto& c = *st.cicp_values;
			add_structure_row(rows, "Colour",
			                  std::format("{}, {}, {} range", colour_primaries_text(c[0]), transfer_text(c[1]),
			                              c[3] ? "full" : "limited"));
		}
		if (st.light_level)
		{
			add_structure_row(rows, "Content light level",
			                  light_level_text((*st.light_level)[0] / 10000.0, (*st.light_level)[1] / 10000.0));
		}
		if (st.mastering)
		{
			add_structure_row(rows, "Mastering display",
			                  std::format("{} to {}", nits_text((*st.mastering)[0] / 10000.0),
			                              nits_text((*st.mastering)[1] / 10000.0)));
		}
		if (st.frames) add_structure_row(rows, "Animation", std::format("{} frames", *st.frames));

		add_structure_section(rows, "Chunks", "png.chunks");
		const auto add_tally = [&rows](const std::string& name, const png_chunk_tally& tally)
		{
			auto& row = add_row(rows, name,
			                    tally.count == 1 ? std::format("{} bytes", tally.bytes)
			                                     : std::format("{} chunks, {} bytes", tally.count, tally.bytes));
			row.depth = 1;
			row.id = std::format("png.chunk.{}", name);
		};

		for (const auto& tally : st.chunks)
		{
			const char name[] = {static_cast<char>(tally.type >> 24), static_cast<char>(tally.type >> 16),
			                     static_cast<char>(tally.type >> 8), static_cast<char>(tally.type)};
			add_tally(std::string(name, 4), tally);
		}
		if (st.other_chunks.count != 0) add_tally("others", st.other_chunks);
		finish_structure_sections(rows);
	}

	scan_result scan_png(reader& r, document_decode* document, const scan_intent intent)
	{
		scan_result result;

		if (r.size() < sizeof(png_signature) ||
		    std::memcmp(r.view(0, sizeof(png_signature)).data(), png_signature, sizeof(png_signature)) != 0)
		{
			throw format_error("invalid png header");
		}

		const auto file_size = r.size();
		std::uint64_t pos = sizeof(png_signature);
		png_scan_state st{result, document, intent == scan_intent::inspect};

		for (;;)
		{
			if (document) document->check_cancel();
			if (file_size - pos < (st.seen_idat ? 12u : 8u))
			{
				if (!st.seen_idat) throw format_error("png ends before its image data");
				break;
			}

			const auto length = r.be32(pos);
			const auto type = r.be32(pos + 4);
			const auto data_pos = pos + 8u;
			const auto chunk_fits = length <= file_size - data_pos && file_size - data_pos - length >= 4u;
			if (document && (type == iCCP || type == eXIf || type == tEXt || type == zTXt || type == iTXt))
				document->working_bytes(length);

			if (st.inspect && is_valid_type(type))
			{
				const auto found = std::ranges::find(st.chunks, type, &png_chunk_tally::type);
				auto& tally = found != st.chunks.end()                      ? *found
				              : st.chunks.size() < max_listed_chunk_types   ? st.chunks.emplace_back(png_chunk_tally{type})
				                                                            : st.other_chunks;
				++tally.count;
				tally.bytes += length;
			}

			if (!st.seen_idat) handle_pre_idat_chunk(r, st, pos, data_pos, length, type, chunk_fits);
			if (file_size - pos < 12u || !chunk_fits) break;

			handle_chunk_metadata(r, st, pos, data_pos, length, type);
			pos = data_pos + length + 4u;
			if (type == IEND || (st.seen_idat && !st.searching && !document && !st.inspect)) break;
		}

		if (st.walk_exif) result.metadata.exif = std::move(*st.walk_exif);
		else if (st.libpng_exif) result.metadata.exif = std::move(*st.libpng_exif);

		if (st.walk_xmp) result.metadata.xmp = std::move(*st.walk_xmp);
		else if (st.libpng_xmp) result.metadata.xmp = std::move(*st.libpng_xmp);

		if (st.inspect) populate_png_structure(st, file_size);

		if (document)
		{
			const auto retain = [&](const document_metadata kind, const std::vector<std::uint8_t>& bytes)
			{
				if (!bytes.empty())
				{
					document->working_bytes(bytes.size());
					document->output.metadata(kind, bytes);
				}
			};
			retain(document_metadata::exif, result.metadata.exif);
			retain(document_metadata::xmp, result.metadata.xmp);
			const auto& profile = result.metadata.icc;
			retain(profile.size() >= 20 && std::memcmp(profile.data() + 16, "RGB ", 4) == 0
			           ? document_metadata::icc
			           : document_metadata::source_icc,
			       profile);
			document->output.metadata_complete();
		}
		return result;
	}
}
