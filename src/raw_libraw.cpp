// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The LibRaw adapter, the one file that calls LibRaw's C++ API and the DNG SDK. It opens a raw file through
// LibRaw over the caller's dd_file_reader, unpacks its thumbnail, and develops its raw data into a sink. A fenced C++
// adapter: every entry point catches every exception and returns a status, so nothing throws into the C code that calls
// it (raw_internal.h). LibRaw's processor, the DNG SDK's host, the datastream's window and the development's tone table
// are made in the run's arena; LibRaw and the DNG SDK allocate their own working memory, given back before a run
// returns.

#include "raw_internal.h"

#include "lf_file.h"
#include "libfiles/pixels.h"

#include "libraw/libraw.h"

#include "dng_host.h"
#include "dng_tag_values.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>
#include <string_view>
#include <utility>

// LibRaw hands a DNG 1.7 JPEG XL image (TIFF compression 52546) to the SDK only while qDNGSupportJXL is
// visible and the SDK is 1.7 or newer - see valid_for_dngsdk in LibRaw's dngsdk_glue.cpp. In SDK 1.7 the
// macro survives only as a deprecated flag's sentinel, so an SDK upgrade could remove it and silently
// turn every JPEG XL DNG into a failure to open, with no other symptom.
#ifndef qDNGSupportJXL
#error "qDNGSupportJXL is not visible - LibRaw will reject JPEG XL DNG files"
#endif
static_assert(dngVersion_Current >= dngVersion_1_7_0_0, "the DNG SDK predates JPEG XL DNG support");

namespace
{
	// LibRaw 0.22 keeps gamma_curve() and libraw_internal_data in a protected section. This re-exposes
	// them, so that development can replicate dcraw_make_mem_image's auto-brightness while reading
	// imgdata.image directly, without a second full-frame copy.
	class libraw_ex final : public LibRaw
	{
	public:
		using LibRaw::gamma_curve;
		using LibRaw::libraw_internal_data;
	};

	// The name as UTF-8, NUL-terminated, in the arena: null when it is empty or the arena refuses.
	const char* narrow_name(dd_arena* const arena, const dd_string name)
	{
		if (name.len == 0)
		{
			return nullptr;
		}
		const dd_string copy = dd_arena_string(arena, name);
		return copy.p != nullptr ? reinterpret_cast<const char*>(copy.p) : nullptr;
	}

#ifdef LIBRAW_WIN32_UNICODEPATHS
	// The name as UTF-16, NUL-terminated, in the arena: null when it is empty, not UTF-8, or the arena refuses. A
	// UTF-16 name never has more units than the UTF-8 one has bytes.
	const wchar_t* wide_name(dd_arena* const arena, const dd_string name)
	{
		size_t units = 0;
		if (name.len == 0 || !dd_add_size(name.len, 1, &units))
		{
			return nullptr;
		}
		auto* const out = static_cast<wchar_t*>(dd_arena_array(arena, units, sizeof(wchar_t), alignof(wchar_t)));
		if (out == nullptr)
		{
			return nullptr;
		}

		size_t n = 0;
		size_t i = 0;
		while (i < name.len)
		{
			const std::uint8_t lead = name.p[i];
			std::uint32_t c = lead;
			size_t extra = 0;

			if (lead >= 0x80)
			{
				if ((lead & 0xE0) == 0xC0)
				{
					c = lead & 0x1Fu, extra = 1;
				}
				else if ((lead & 0xF0) == 0xE0)
				{
					c = lead & 0x0Fu, extra = 2;
				}
				else if ((lead & 0xF8) == 0xF0)
				{
					c = lead & 0x07u, extra = 3;
				}
				else
				{
					return nullptr;
				}
			}
			if (extra > name.len - i - 1)
			{
				return nullptr;
			}
			for (size_t k = 1; k <= extra; ++k)
			{
				const std::uint8_t next = name.p[i + k];
				if ((next & 0xC0) != 0x80)
				{
					return nullptr;
				}
				c = c << 6 | (next & 0x3Fu);
			}
			i += extra + 1;
			if (c >= 0x10000)
			{
				c -= 0x10000;
				out[n++] = static_cast<wchar_t>(0xD800 + (c >> 10));
				out[n++] = static_cast<wchar_t>(0xDC00 + (c & 0x3FF));
			}
			else
			{
				out[n++] = static_cast<wchar_t>(c);
			}
		}
		out[n] = 0;
		return out;
	}
#endif

	// LibRaw reading through the caller's file: a read goes through a block-aligned window of it, in the run's arena,
	// so LibRaw's many small reads cost the file a read for each block they touch. The file's name, when given, is how
	// LibRaw finds the companion file a few formats keep beside it. A read the file fails ends the file where the read
	// began, so LibRaw's own decoders stop there as they stop in a file cut short; the DNG SDK, to which LibRaw hands
	// some files, does not ask what a read got, so the scan or load that read fails is failed afterwards. Nothing is
	// thrown through LibRaw.
	class file_datastream final : public LibRaw_abstract_datastream
	{
	public:
		file_datastream(const dd_file_reader* source, dd_arena* const arena, const dd_string name) :
			_name(narrow_name(arena, name))
#ifdef LIBRAW_WIN32_UNICODEPATHS
			,
			_wide_name(wide_name(arena, name))
#endif
		{
			lf_file_init_reader(&_file, source, arena, 0);
			_size = _file.size;
			_end = _size;
		}

		int valid() override { return 1; }

		int read(void* const data, const size_t size, const size_t count) override
		{
			if (size == 0 || count == 0 || _pos >= _end)
			{
				return 0;
			}

			const auto wanted = count > std::numeric_limits<size_t>::max() / size ? std::numeric_limits<size_t>::max()
			                                                                      : size * count;
			const auto n = static_cast<size_t>(std::min<std::uint64_t>(wanted, _end - _pos));
			if (!copy(data, n))
			{
				return 0;
			}
			return static_cast<int>(n / size);
		}

		int seek(const INT64 offset, const int whence) override
		{
			INT64 base = 0;

			switch (whence)
			{
			case SEEK_SET: break;
			case SEEK_CUR: base = static_cast<INT64>(_pos); break;
			case SEEK_END: base = static_cast<INT64>(_size); break;
			default: return -1;
			}

			// As fseek: before the start is refused, and past the end is where reads find nothing.
			if (offset < -base || offset > std::numeric_limits<INT64>::max() - base)
			{
				return -1;
			}
			_pos = static_cast<std::uint64_t>(base + offset);
			return 0;
		}

		INT64 tell() override { return static_cast<INT64>(_pos); }
		INT64 size() override { return static_cast<INT64>(_size); }
		int eof() override { return _pos >= _end ? 1 : 0; }

		int get_char() override
		{
			std::uint8_t c = 0;
			return read(&c, 1, 1) == 1 ? c : -1;
		}

		// As fgets: up to size - 1 characters, the line's end among them.
		char* gets(char* const text, const int size) override
		{
			if (size <= 0 || _pos >= _end)
			{
				return nullptr;
			}

			auto n = 0;

			while (n < size - 1)
			{
				const auto c = get_char();
				if (c < 0)
				{
					break;
				}
				text[n++] = static_cast<char>(c);
				if (c == '\n')
				{
					break;
				}
			}

			if (n == 0)
			{
				return nullptr;
			}
			text[n] = 0;
			return text;
		}

		// LibRaw asks for "%d" or "%f" alone, as its own file stream assumes: a number after any spaces, read
		// as an istream reads one, up to the first character that is not its own.
		int scanf_one(const char* const format, void* const value) override
		{
			auto c = get_char();
			while (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v')
			{
				c = get_char();
			}
			if (c < 0)
			{
				return -1;
			}

			const auto start = _pos - 1;
			char token[32] = {static_cast<char>(c)};
			auto length = 1 + read(token + 1, 1, sizeof(token) - 2);
			token[length] = 0;

			const auto* first = token;
			if (*first == '+')
			{
				++first;
			}
			const auto* const last = token + length;

			std::from_chars_result parsed{};

			if (std::string_view(format) == "%d")
			{
				parsed = std::from_chars(first, last, *static_cast<int*>(value));
			}
			else
			{
				parsed = std::from_chars(first, last, *static_cast<float*>(value));
			}

			if (parsed.ec != std::errc{})
			{
				_pos = start;
				return -1;
			}

			_pos = start + static_cast<std::uint64_t>(parsed.ptr - token);
			return 1;
		}

		const char* fname() override { return _name; }
#ifdef LIBRAW_WIN32_UNICODEPATHS
		const wchar_t* wfname() override { return _wide_name; }
#endif

		// A read the file failed: what LibRaw made of the file is not the file's.
		bool failed() const { return _failed; }

	private:
		bool copy(void* const data, const size_t n)
		{
			lf_file_read(&_file, _pos, dd_slice_u8{static_cast<std::uint8_t*>(data), n});
			if (!lf_file_ok(&_file))
			{
				_failed = true;
				_end = std::min(_end, _pos);
				return false;
			}

			_pos += n;
			return true;
		}

		lf_file _file{};
		// What the file says it holds, which LibRaw is told; and where reading ends, there or where a read failed.
		std::uint64_t _size = 0;
		std::uint64_t _end = 0;
		std::uint64_t _pos = 0;
		bool _failed = false;
		const char* _name = nullptr;
#ifdef LIBRAW_WIN32_UNICODEPATHS
		const wchar_t* _wide_name = nullptr;
#endif
	};

	// An object made in an arena's memory, and destroyed - not freed - when it goes out of scope: the arena gives the
	// memory back when it is restored.
	template <typename T> class placed
	{
	public:
		explicit placed(dd_arena* const arena)
		{
			void* const memory = dd_arena_alloc(arena, sizeof(T), alignof(T));
			if (memory != nullptr)
			{
				_object = new (memory) T();
			}
		}
		~placed()
		{
			if (_object != nullptr)
			{
				_object->~T();
			}
		}
		placed(const placed&) = delete;
		placed& operator=(const placed&) = delete;

		T* get() const { return _object; }

	private:
		T* _object = nullptr;
	};

	// The largest embedded JPEG LibRaw listed, as its index in the list: false when it listed none.
	bool find_largest_jpeg_thumb(const libraw_thumbnail_list_t& list, std::size_t& best)
	{
		bool found = false;
		std::uint32_t best_area = 0;

		const auto listed = list.thumbcount > 0 ? static_cast<std::size_t>(list.thumbcount) : std::size_t{0};
		const auto count = std::min(listed, std::size(list.thumblist));

		for (std::size_t i = 0; i < count; ++i)
		{
			const auto& item = list.thumblist[i];

			if (item.tformat == LIBRAW_INTERNAL_THUMBNAIL_JPEG && item.tlength > 0)
			{
				const auto area = static_cast<std::uint32_t>(item.twidth) * static_cast<std::uint32_t>(item.theight);

				if (!found || area > best_area)
				{
					found = true;
					best = i;
					best_area = area;
				}
			}
		}

		return found;
	}

	// Unpacks the embedded thumbnail, preferring a format a decoder reads. The default, largest, may be one it does not
	// - a Canon CR3's H.265 preview, a CISZ-wrapped HEVC stream LibRaw flags but does not decode - and then the largest
	// embedded JPEG stands in. False only when no thumbnail unpacks.
	bool unpack_decodable_thumb(LibRaw& processor)
	{
		if (processor.unpack_thumb() != LIBRAW_SUCCESS)
		{
			return false;
		}

		const auto format = processor.imgdata.thumbnail.tformat;

		if (format != LIBRAW_THUMBNAIL_JPEG && format != LIBRAW_THUMBNAIL_BITMAP)
		{
			std::size_t jpeg_index = 0;

			// unpack_thumb_ex overwrites the thumbnail's descriptor before it decodes, so on failure tlength describes
			// the JPEG entry while thumb still holds the old buffer: report that rather than leave the caller to read
			// the mismatched pair. The index is within LibRaw's list, which an int counts.
			return find_largest_jpeg_thumb(processor.imgdata.thumbs_list, jpeg_index) &&
			       processor.unpack_thumb_ex(static_cast<int>(jpeg_index)) == LIBRAW_SUCCESS;
		}

		return true;
	}

	void frame_init(lf_frame_info* frame)
	{
		std::memset(frame, 0, sizeof *frame);
		frame->scale_denominator = 1;
		frame->orientation = DD_ORIENTATION_TOP_LEFT;
	}

	// Develops the raw data into the sink: unpack, dcraw_process, and dcraw_make_mem_image's auto-brightness replicated
	// over imgdata.image as it is written - with the highlights past its white rolled off rather than clipped, and
	// sixteen bits a channel when asked.
	void develop(libraw_ex& processor, dd_arena* const arena, const lf_image_sink& sink, const bool allow_16bit,
	             lf_raw_develop& result)
	{
		const auto& image_data = processor.imgdata;

		// Every other decoder asks before it allocates. LibRaw builds the whole frame inside unpack and dcraw_process,
		// so the question is put here, after the header is read and before a pixel is committed.
		lf_frame_info declared;
		frame_init(&declared);
		declared.source_width = static_cast<std::uint32_t>(image_data.sizes.width);
		declared.source_height = static_cast<std::uint32_t>(image_data.sizes.height);
		declared.width = declared.source_width;
		declared.height = declared.source_height;
		declared.format = allow_16bit ? DD_PIXEL_RGBX16 : DD_PIXEL_BGRX8;
		declared.orientation = lf_raw_orientation_of_flip(image_data.sizes.flip);
		result.frame = declared;

		if (sink.accept != nullptr && !sink.accept(sink.ctx, &declared))
		{
			result.status = DD_REFUSED;
			return;
		}

		if (processor.unpack() != LIBRAW_SUCCESS || processor.dcraw_process() != LIBRAW_SUCCESS)
		{
			result.status = DD_MALFORMED;
			result.error = "LibRaw could not develop the raw data";
			return;
		}

		const auto& internal = processor.libraw_internal_data;
		const auto& S = image_data.sizes;
		const auto& IO = internal.internal_output_params;
		const auto& P1 = image_data.idata;
		const auto& O = image_data.params;
		const auto colors = P1.colors;

		if (colors != 1 && colors < 3)
		{
			result.status = DD_UNSUPPORTED;
			result.error = "the raw data has a number of colours that is not developed";
			return;
		}

		// After dcraw_process, imgdata.image holds exactly sizes.height rows of sizes.width pixels; a null, empty or
		// shrunk image - half_size, aber or threshold set - would read out of bounds.
		if (!image_data.image || S.width <= 0 || S.height <= 0 || S.iwidth != S.width || S.iheight != S.height)
		{
			result.status = DD_MALFORMED;
			result.error = "LibRaw developed no image";
			return;
		}

		// dcraw_make_mem_image's auto-brightness (LibRaw's src/postprocessing/mem_image.cpp), which reaches into
		// libraw_internal_data: kept in step with it on a LibRaw upgrade. Its white is the level its top percent of
		// pixels reach, which it clips; here what lies past it is rolled off into white.
		std::int32_t white = 0;
		auto brightest = 0.0;

		if (internal.output_data.histogram)
		{
			// One histogram of 0x2000 bins, each eight levels wide, for each colour: 1, or 3 or more, as checked above.
			const auto colour_count = static_cast<std::size_t>(colors);
			std::int32_t t_white = 0x2000;
			// The 99th percentile white level.
			const auto pixel_count = static_cast<std::uint64_t>(S.width) * static_cast<std::uint64_t>(S.height);
			auto perc = lf_raw_output_integer(static_cast<float>(pixel_count) * O.auto_bright_thr);

			if (IO.fuji_width)
			{
				perc /= 2;
			}

			if (!(O.highlight & ~2 || O.no_auto_bright))
			{
				t_white = 0;
				for (std::size_t c = 0; c < colour_count; c++)
				{
					std::int32_t val = 0x2000;
					std::int64_t total = 0;

					while (--val > 32)
					{
						total += internal.output_data.histogram[c][val];
						if (total > perc)
						{
							break;
						}
					}

					if (t_white < val)
					{
						t_white = val;
					}
				}
			}

			white = lf_raw_output_integer(static_cast<float>((t_white << 3) / O.bright));
			processor.gamma_curve(O.gamm[0], O.gamm[1], 2, white);

			// The highest level any colour reaches, in the histogram's bins of eight.
			std::int32_t top = 0;
			for (std::size_t c = 0; c < colour_count; c++)
			{
				for (std::int32_t val = 0x1FFF; val > top; --val)
				{
					if (internal.output_data.histogram[c][val] != 0)
					{
						top = val;
						break;
					}
				}
			}

			brightest = white > 0 ? ((top + 1) << 3) / static_cast<double>(white) : 0.0;
		}

		// The light shown at each linear level: LibRaw's own curve up to the shoulder, and wherever nothing passes its
		// white; above the shoulder, the curve read at the level rolled off to.
		const auto& color_curve = image_data.color.curve;
		auto* const tone = static_cast<std::uint16_t*>(
			dd_arena_array(arena, 0x10000, sizeof(std::uint16_t), alignof(std::uint16_t)));
		if (tone == nullptr)
		{
			result.status = lf_arena_status(arena);
			result.error = "out of memory";
			return;
		}

		for (std::int32_t level = 0; level < 0x10000; ++level)
		{
			auto at = level;

			if (white > 0 && brightest > 1.0 && level > white * 4 / 5)
			{
				// The roll-off stays at or below white, so the level an int32_t holds.
				const auto shown = lf_raw_highlight_rolloff(level / static_cast<double>(white), brightest);
				at = std::min(white - 1, static_cast<std::int32_t>(std::lround(shown * white)));
			}

			tone[level] = color_curve[at];
		}

		lf_frame_info frame = declared;
		frame.width = static_cast<std::uint32_t>(S.width);
		frame.height = static_cast<std::uint32_t>(S.height);
		frame.orientation = lf_raw_orientation_of_flip(S.flip);

		const dd_image_slice pixels = sink.allocate(sink.ctx, &frame);
		result.frame = frame;

		if (pixels.pixels == nullptr)
		{
			result.status = DD_REFUSED;
			return;
		}
		if (!lf_image_slice_fits(&pixels, frame.format, frame.width, frame.height))
		{
			result.status = DD_TOO_SMALL;
			result.error = "the sink's memory cannot hold the image";
			return;
		}

		std::size_t i = 0;

		for (std::uint32_t y = 0; y < frame.height; y++)
		{
			auto* row = pixels.pixels + pixels.stride * static_cast<std::ptrdiff_t>(y);

			if (sink.cancelled != nullptr && sink.cancelled(sink.ctx))
			{
				result.status = DD_CANCELLED;
				return;
			}

			if (allow_16bit)
			{
				auto* wide = reinterpret_cast<std::uint16_t*>(row);

				for (std::uint32_t x = 0; x < frame.width; x++, wide += 4)
				{
					const auto* const id = image_data.image[i++];
					wide[0] = tone[id[0]];
					wide[1] = colors == 1 ? tone[id[0]] : tone[id[1]];
					wide[2] = colors == 1 ? tone[id[0]] : tone[id[2]];
					wide[3] = 0xFFFF;
				}

				continue;
			}

			for (std::uint32_t x = 0; x < frame.width; x++, row += 4)
			{
				const auto* const id = image_data.image[i++];
				std::uint32_t value;

				if (colors == 1)
				{
					const auto grey = static_cast<std::uint32_t>(tone[id[0]] >> 8);
					value = grey | grey << 8 | grey << 16;
				}
				else
				{
					value = (tone[id[2]] >> 8) | (0xFF00u & tone[id[1]]) |
					        (0xFF0000u & (static_cast<std::uint32_t>(tone[id[0]]) << 8));
				}

				row[0] = static_cast<std::uint8_t>(value);
				row[1] = static_cast<std::uint8_t>(value >> 8);
				row[2] = static_cast<std::uint8_t>(value >> 16);
				row[3] = static_cast<std::uint8_t>(value >> 24);
			}
		}

		result.status = DD_OK;
	}

	// The entries of the file's own EXIF directory a capture time is read from, taken as LibRaw's parse passes each
	// entry to its EXIF handler: the first of each tag, cut to fit. LibRaw passes the EXIF directory's entries with
	// their bare tags and every other directory's with the directory's number above the tag, so the dates of a
	// preview's directory or a maker note never stand in for the file's.
	class exif_dates_capture
	{
	public:
		void take(const std::uint32_t tag, const std::uint32_t type, const std::uint32_t count,
		          LibRaw_abstract_datastream& stream)
		{
			text* slot = nullptr;
			switch (tag)
			{
			case exif_date_time_original: slot = &_original; break;
			case exif_sub_sec_time_original: slot = &_original_sub_second; break;
			case exif_offset_time_original: slot = &_original_offset; break;
			case exif_date_time_digitized: slot = &_digitized; break;
			case exif_sub_sec_time_digitized: slot = &_digitized_sub_second; break;
			case exif_offset_time_digitized: slot = &_digitized_offset; break;
			default: return;
			}

			// Text is ASCII as EXIF writes it, or the bytes some writers use instead; nothing else holds a date.
			if (slot->taken || (type != tiff_byte && type != tiff_ascii && type != tiff_undefined))
			{
				return;
			}
			slot->taken = true;

			const auto wanted = std::min<size_t>(count, sizeof slot->bytes);
			const auto got = stream.read(slot->bytes, 1, wanted);
			auto len = got > 0 ? static_cast<size_t>(got) : 0;
			for (size_t i = 0; i < len; ++i)
			{
				if (slot->bytes[i] == 0)
				{
					len = i;
				}
			}
			while (len > 0 && slot->bytes[len - 1] == ' ')
			{
				--len;
			}
			slot->len = len;
		}

		lf_raw_exif_dates dates() const
		{
			return lf_raw_exif_dates{_original.string(),  _original_sub_second.string(),  _original_offset.string(),
			                         _digitized.string(), _digitized_sub_second.string(), _digitized_offset.string()};
		}

	private:
		enum : std::uint32_t
		{
			exif_date_time_original = 0x9003,
			exif_date_time_digitized = 0x9004,
			exif_offset_time_original = 0x9011,
			exif_offset_time_digitized = 0x9012,
			exif_sub_sec_time_original = 0x9291,
			exif_sub_sec_time_digitized = 0x9292,
			tiff_byte = 1,
			tiff_ascii = 2,
			tiff_undefined = 7
		};

		struct text
		{
			std::uint8_t bytes[32] = {};
			size_t len = 0;
			bool taken = false;

			dd_string string() const { return dd_string_make(bytes, len); }
		};

		text _original;
		text _original_sub_second;
		text _original_offset;
		text _digitized;
		text _digitized_sub_second;
		text _digitized_offset;
	};

	// LibRaw's EXIF handler, spelled as LibRaw declares it, with each number taken at once into a fixed width: LibRaw
	// calls it for each entry of each directory it parses, with the stream at the entry's value.
	void take_exif_entry(void* const context, const int tag, const int type, const int count, const unsigned int,
	                     void* const stream, const INT64)
	{
		if (tag < 0 || type < 0 || count < 0 || stream == nullptr)
		{
			return;
		}
		static_cast<exif_dates_capture*>(context)->take(static_cast<std::uint32_t>(tag),
		                                                static_cast<std::uint32_t>(type),
		                                                static_cast<std::uint32_t>(count),
		                                                *static_cast<LibRaw_abstract_datastream*>(stream));
	}
}

// What a session is: LibRaw's processor with the file open in it, for a load the processor that develops it, the
// arena the run works in, and the EXIF dates LibRaw's parse passed on.
struct lf_raw_session
{
	LibRaw* processor = nullptr;
	libraw_ex* developer = nullptr;
	dd_arena* arena = nullptr;
	bool out_of_memory = false;
	exif_dates_capture exif_dates;
};

namespace
{
	// Opens the file on the processor given, reading it through the datastream, and runs the body while LibRaw has it
	// open. The caller keeps the datastream, and destroys the processor - which recycles it - before the datastream
	// goes; the run records what LibRaw made of the file. The EXIF handler sees the session's capture only while the
	// file is open.
	dd_status run_open(LibRaw& processor, libraw_ex* developer, dd_arena* arena, file_datastream& stream,
	                   lf_raw_body body, void* ctx, lf_raw_run* run)
	{
		lf_raw_session session;
		session.processor = &processor;
		session.developer = developer;
		session.arena = arena;
		dd_status status = DD_OK;

		processor.set_exifparser_handler(take_exif_entry, &session.exif_dates);
		if (processor.open_datastream(&stream) == LIBRAW_SUCCESS)
		{
			run->opened = true;
			status = body(&session, ctx);
			if (session.out_of_memory)
			{
				status = DD_NO_MEMORY;
			}
		}
		processor.set_exifparser_handler(nullptr, nullptr);

		run->read_failed = stream.failed();
		return status;
	}
}

dd_status lf_raw_run_scan(const dd_file_reader* file, const dd_string name, dd_arena* const arena,
                          const lf_raw_body body, void* const ctx, lf_raw_run* const run)
{
	*run = lf_raw_run{false, false};

	try
	{
		// Declared before the processor, so the processor is destroyed - and recycled - while the datastream exists.
		file_datastream stream(file, arena, name);
		const placed<LibRaw> processor(arena);
		if (processor.get() == nullptr)
		{
			return lf_arena_status(arena);
		}
		return run_open(*processor.get(), nullptr, arena, stream, body, ctx, run);
	}
	catch (const std::bad_alloc&)
	{
		return DD_NO_MEMORY;
	}
	catch (...)
	{
		return DD_MALFORMED;
	}
}

dd_status lf_raw_run_load(const dd_file_reader* file, const dd_string name, dd_arena* const arena,
                          const lf_raw_body body, void* const ctx, lf_raw_run* const run)
{
	*run = lf_raw_run{false, false};

	try
	{
		// The datastream and the host outlive the processor: ~LibRaw runs recycle(), which releases the dng_negative
		// and dng_image it allocated through this host.
		file_datastream stream(file, arena, name);
		const placed<dng_host> host(arena);
		const placed<libraw_ex> developer(arena);
		if (host.get() == nullptr || developer.get() == nullptr)
		{
			return lf_arena_status(arena);
		}

		// Installing the host is what activates the SDK - LibRaw already defaults rawparams.use_dngsdk to
		// LIBRAW_DNG_DEFAULT (float, linear, deflate and 8-bit DNG), and unpack() also routes DNG over 2 GB, lossy DNG
		// and JPEG XL DNG through it. Everything else, ordinary lossless-JPEG Bayer DNG among it, stays on LibRaw's
		// faster decoder.
		developer.get()->set_dng_host(host.get());

		// The camera's white balance, without which the image has a strong colour cast: LibRaw defaults to none.
		developer.get()->imgdata.params.use_camera_wb = 1;
		// Clipped channels blended towards white rather than clipped apart, which turns a blown sky magenta. The
		// auto-brightness LibRaw's developer applies stays: mode 2 alone keeps it.
		developer.get()->imgdata.params.highlight = 2;

		return run_open(*developer.get(), developer.get(), arena, stream, body, ctx, run);
	}
	catch (const std::bad_alloc&)
	{
		return DD_NO_MEMORY;
	}
	catch (...)
	{
		return DD_MALFORMED;
	}
}

const libraw_data_t* lf_raw_session_data(lf_raw_session* const session)
{
	return &session->processor->imgdata;
}

lf_raw_exif_dates lf_raw_session_exif_dates(lf_raw_session* const session)
{
	return session->exif_dates.dates();
}

bool lf_raw_session_adjust_sizes(lf_raw_session* const session)
{
	try
	{
		return session->processor->adjust_sizes_info_only() == LIBRAW_SUCCESS;
	}
	catch (const std::bad_alloc&)
	{
		session->out_of_memory = true;
		return false;
	}
	catch (...)
	{
		return false;
	}
}

bool lf_raw_session_unpack_thumb(lf_raw_session* const session)
{
	try
	{
		return unpack_decodable_thumb(*session->processor);
	}
	catch (const std::bad_alloc&)
	{
		session->out_of_memory = true;
		return false;
	}
	catch (...)
	{
		return false;
	}
}

void lf_raw_session_develop(lf_raw_session* const session, const lf_image_sink* const sink, const bool allow_16bit,
                            lf_raw_develop* const out)
{
	std::memset(out, 0, sizeof *out);
	frame_init(&out->frame);
	out->status = DD_MALFORMED;

	try
	{
		develop(*session->developer, session->arena, *sink, allow_16bit, *out);
	}
	catch (const std::bad_alloc&)
	{
		out->status = DD_NO_MEMORY;
		out->error = "LibRaw could not get the memory it asked for";
	}
	catch (...)
	{
		out->status = DD_MALFORMED;
		out->error = "LibRaw could not develop the raw data";
	}
}

const char* lf_raw_camera_maker(const uint32_t maker_index)
{
	return LibRaw::cameramakeridx2maker(static_cast<unsigned>(maker_index));
}
