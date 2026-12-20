// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: A JPEG's descriptive segments carried into a re-encoding of it, byte for byte but for what the
// re-encoding invalidates; and a JPEG's header read no further than its first scan. Needs no codec: both are read as
// segments.

#include "libfiles/encode.h"

#include "draft_internal.h"
#include "encode_internal.h"
#include "gain_map_internal.h"
#include "lf_file.h"
#include "libfiles/exif.h"
#include "libfiles/scan.h"
#include "write_internal.h"

#include <stdio.h>
#include <string.h>

// Metadata segments hold at most 64 KiB each; a header larger than this is not a photo's.
enum
{
	JPEG_CARRY_MAX_HEADER_BYTES = 32 * 1024 * 1024
};

enum
{
	JPEG_CARRY_SOI = 0xD8,
	JPEG_CARRY_EOI = 0xD9,
	JPEG_CARRY_SOS = 0xDA,
	JPEG_CARRY_APP0 = 0xE0,
	JPEG_CARRY_APP1 = 0xE1,
	JPEG_CARRY_APP2 = 0xE2,
	JPEG_CARRY_APP14 = 0xEE,
	JPEG_CARRY_APP15 = 0xEF,
	JPEG_CARRY_COMMENT = 0xFE,
};

static const char jpeg_jfif_identifier[] = "JFIF\0";
static const char jpeg_exif_identifier[] = "Exif\0\0";
static const char jpeg_xmp_identifier[] = "http://ns.adobe.com/xap/1.0/\0";
static const char jpeg_icc_identifier[] = "ICC_PROFILE\0";

enum
{
	JPEG_JFIF_IDENTIFIER_LEN = 5,
	JPEG_EXIF_IDENTIFIER_LEN = 6,
	JPEG_XMP_IDENTIFIER_LEN = sizeof jpeg_xmp_identifier - 1,
	JPEG_ICC_IDENTIFIER_LEN = sizeof jpeg_icc_identifier - 1
};

// One segment of a JPEG's header: its marker and the payload after its length.
typedef struct jpeg_segment
{
	uint8_t marker;
	dd_view_u8 payload;
} jpeg_segment;

typedef struct jpeg_segments
{
	jpeg_segment* items;
	size_t count;
	size_t cap;
} jpeg_segments;

// A segment the re-encoding keeps, with the payload it keeps.
typedef struct jpeg_kept
{
	uint8_t marker;
	dd_slice_u8 payload;
} jpeg_kept;

typedef struct jpeg_kept_list
{
	jpeg_kept* items;
	size_t count;
	size_t cap;
} jpeg_kept_list;

static bool jpeg_is_app(uint8_t marker)
{
	return marker >= JPEG_CARRY_APP0 && marker <= JPEG_CARRY_APP15;
}

// Standalone markers have no length, and never belong before the first scan.
static bool jpeg_is_standalone(uint8_t marker)
{
	return marker == 0x00 || marker == 0x01 || (marker >= 0xD0 && marker <= JPEG_CARRY_SOI);
}

static bool jpeg_starts_with(dd_view_u8 payload, const void* prefix, size_t prefix_len)
{
	return payload.len >= prefix_len && memcmp(payload.p, prefix, prefix_len) == 0;
}

// SOI and every segment before the first scan; scan is where the scan starts, or the end of data when it holds only a
// header. False when the data is not a well-formed header, or the arena refuses.
static bool jpeg_split_header(dd_arena* arena, dd_view_u8 data, jpeg_segments* segments, size_t* scan)
{
	size_t position = 2;

	if (data.len < 2 || data.p[0] != 0xFF || data.p[1] != JPEG_CARRY_SOI)
	{
		return false;
	}

	while (position < data.len)
	{
		size_t marker;
		uint8_t code;
		size_t length;
		jpeg_segment* slot;

		if (data.p[position] != 0xFF)
		{
			return false;
		}
		marker = position + 1;
		while (marker < data.len && data.p[marker] == 0xFF)
		{
			++marker;
		}
		if (marker >= data.len)
		{
			return false;
		}

		code = data.p[marker];

		if (code == JPEG_CARRY_SOS || code == JPEG_CARRY_EOI)
		{
			*scan = position;
			return true;
		}

		if (jpeg_is_standalone(code) || data.len - marker < 3)
		{
			return false;
		}
		length = (size_t)data.p[marker + 1] << 8 | data.p[marker + 2];
		if (length < 2 || length > data.len - marker - 1)
		{
			return false;
		}

		slot = (jpeg_segment*)lf_draft_push(arena, (void**)&segments->items, &segments->count, &segments->cap,
		                                    sizeof(jpeg_segment), _Alignof(jpeg_segment));
		if (slot == NULL)
		{
			return false;
		}
		slot->marker = code;
		slot->payload = lf_view_u8_sub(data, marker + 3, length - 2);
		position = marker + 1 + length;
	}

	*scan = position;
	return true;
}

// EXIF for upright pixels of the new size, corrected where its numbers stand: the orientation 1, the pixel dimensions
// the new ones, and the thumbnail's directory, whose picture shows the old pixels, unlinked. False when the structure
// cannot be followed far enough to be sure the orientation it states is 1.
static bool jpeg_correct_exif(dd_slice_u8 payload, uint32_t width, uint32_t height)
{
	const dd_slice_u8 tiff = lf_slice_u8_sub(payload, JPEG_EXIF_IDENTIFIER_LEN, payload.len - JPEG_EXIF_IDENTIFIER_LEN);
	lf_exif_number numbers[3];
	lf_exif_number_list list;
	lf_exif_summary summary;

	numbers[0].directory = LF_EXIF_DIRECTORY_PRIMARY;
	numbers[0].tag = 0x0112; // Orientation
	numbers[0].value = 1;
	numbers[1].directory = LF_EXIF_DIRECTORY_EXIF;
	numbers[1].tag = 0xa002; // PixelXDimension
	numbers[1].value = width;
	numbers[2].directory = LF_EXIF_DIRECTORY_EXIF;
	numbers[2].tag = 0xa003; // PixelYDimension
	numbers[2].value = height;
	list.p = numbers;
	list.len = 3;

	(void)lf_set_exif_numbers(tiff, list);
	if (!lf_unlink_exif_thumbnail(tiff))
	{
		return false;
	}
	summary = lf_summarize_exif(lf_slice_u8_view(tiff));
	return !summary.has_orientation || summary.orientation == 1;
}

// The first place in text, from `from`, where name occurs, or SIZE_MAX.
static size_t jpeg_find(const char* text, size_t len, const char* name, size_t name_len, size_t from)
{
	size_t i;

	if (from > len || name_len > len - from)
	{
		return SIZE_MAX;
	}
	for (i = from; i + name_len <= len; ++i)
	{
		if (memcmp(text + i, name, name_len) == 0)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

// The first position past the XML white space from at.
static size_t jpeg_skip_space(const char* text, size_t len, size_t at)
{
	while (at < len && (text[at] == ' ' || text[at] == '\t' || text[at] == '\r' || text[at] == '\n'))
	{
		++at;
	}
	return at;
}

// XMP repeats the orientation as text: tiff:Orientation="6", or <tiff:Orientation>6<.
static void jpeg_correct_xmp(dd_slice_u8 payload)
{
	static const char name[] = "tiff:Orientation";
	const size_t name_len = sizeof name - 1;
	char* text = (char*)payload.p;
	const size_t len = payload.len;
	size_t at;

	for (at = jpeg_find(text, len, name, name_len, 0); at != SIZE_MAX;
	     at = jpeg_find(text, len, name, name_len, at + name_len))
	{
		size_t value = jpeg_skip_space(text, len, at + name_len);
		char close = '<';

		if (value < len && text[value] == '=')
		{
			value = jpeg_skip_space(text, len, value + 1);
			if (value >= len || (text[value] != '"' && text[value] != '\''))
			{
				continue;
			}
			close = text[value++];
		}
		else if (value < len && text[value] == '>')
		{
			++value;
		}
		else
		{
			continue;
		}

		if (value + 1 < len && text[value] >= '1' && text[value] <= '8' && text[value + 1] == close)
		{
			payload.p[value] = '1';
		}
	}
}

// ICC_PROFILE chunks carry a sequence number and a count before the profile's bytes; the first starts with the
// profile's header, whose colour space is at offset 16.
static bool jpeg_rgb_profile(const jpeg_segments* segments)
{
	const size_t chunk_header = JPEG_ICC_IDENTIFIER_LEN + 2;
	size_t i;

	for (i = 0; i < segments->count; ++i)
	{
		const jpeg_segment* s = &segments->items[i];
		if (s->marker == JPEG_CARRY_APP2 &&
		    jpeg_starts_with(s->payload, jpeg_icc_identifier, JPEG_ICC_IDENTIFIER_LEN) &&
		    s->payload.len >= chunk_header + 20 && s->payload.p[JPEG_ICC_IDENTIFIER_LEN] == 1)
		{
			return memcmp(s->payload.p + chunk_header + 16, "RGB ", 4) == 0;
		}
	}

	return false;
}

// Appends one segment to the result: its marker, its length and its payload.
static bool jpeg_emit(dd_arena* arena, lf_byte_list* result, uint8_t marker, dd_view_u8 payload)
{
	const size_t length = payload.len + 2;
	const uint8_t head[4] = {0xFF, marker, (uint8_t)(length >> 8), (uint8_t)(length & 0xFF)};

	return lf_byte_list_append(arena, result, lf_view_u8_make(head, sizeof head)) &&
	       lf_byte_list_append(arena, result, payload);
}

// The carried JPEG, in arena: false when the inputs are not well-formed JPEGs, or the arena refuses (which the caller
// checks).
static bool jpeg_carry(dd_arena* arena, dd_view_u8 source, dd_view_u8 encoded, uint32_t width, uint32_t height,
                       dd_view_u8* out)
{
	static const uint8_t soi[2] = {0xFF, JPEG_CARRY_SOI};
	jpeg_segments source_segments;
	jpeg_segments encoded_segments;
	jpeg_kept_list kept;
	lf_byte_list result;
	size_t source_scan = 0;
	size_t encoded_scan = 0;
	bool keep_profile;
	bool jfif = false;
	bool exif = false;
	size_t i;

	memset(&source_segments, 0, sizeof source_segments);
	memset(&encoded_segments, 0, sizeof encoded_segments);
	memset(&kept, 0, sizeof kept);
	memset(&result, 0, sizeof result);
	out->p = NULL;
	out->len = 0;

	if (width <= 0 || height <= 0 || !jpeg_split_header(arena, source, &source_segments, &source_scan) ||
	    !jpeg_split_header(arena, encoded, &encoded_segments, &encoded_scan) || encoded_scan >= encoded.len)
	{
		return false;
	}

	keep_profile = jpeg_rgb_profile(&source_segments);

	for (i = 0; i < source_segments.count; ++i)
	{
		const jpeg_segment* s = &source_segments.items[i];
		dd_slice_u8 payload = dd_arena_bytes(arena, s->payload.len);
		bool keep = true;
		jpeg_kept* slot;

		if (payload.p == NULL && s->payload.len != 0)
		{
			return false;
		}
		if (s->payload.len != 0)
		{
			memcpy(payload.p, s->payload.p, s->payload.len);
		}

		switch (s->marker)
		{
		case JPEG_CARRY_APP0:
			// JFIF keeps its density but not its thumbnail; JFXX holds only thumbnails.
			if (jfif || !jpeg_starts_with(s->payload, jpeg_jfif_identifier, JPEG_JFIF_IDENTIFIER_LEN) ||
			    payload.len < 14)
			{
				keep = false;
				break;
			}
			payload.len = 14;
			payload.p[12] = payload.p[13] = 0;
			jfif = true;
			break;
		case JPEG_CARRY_APP1:
			if (jpeg_starts_with(s->payload, jpeg_exif_identifier, JPEG_EXIF_IDENTIFIER_LEN))
			{
				if (exif || !jpeg_correct_exif(payload, width, height))
				{
					keep = false;
					break;
				}
				exif = true;
			}
			else if (jpeg_starts_with(s->payload, jpeg_xmp_identifier, JPEG_XMP_IDENTIFIER_LEN))
			{
				// The re-encoding holds no gain map, so its XMP must not say one follows. Where that cannot be written
				// for want of memory, the packet keeps what it said.
				const dd_slice_u8 signalled = lf_optional_signalled_xmp(s->payload, NULL, arena);
				if (signalled.len != 0)
				{
					payload = signalled;
				}

				jpeg_correct_xmp(payload);
			}
			break;
		case JPEG_CARRY_APP2:
			if (jpeg_starts_with(s->payload, jpeg_icc_identifier, JPEG_ICC_IDENTIFIER_LEN)
			        ? !keep_profile
			        : jpeg_starts_with(s->payload, LF_MPF_IDENTIFIER, LF_MPF_IDENTIFIER_BYTES) ||
			              lf_is_iso_version_segment(s->payload))
			{
				keep = false;
			}
			break;
		case JPEG_CARRY_APP14:
			// Adobe's segment describes the old encoding's colour transform.
			keep = false;
			break;
		default:
			if (!jpeg_is_app(s->marker) && s->marker != JPEG_CARRY_COMMENT)
			{
				keep = false;
			}
			break;
		}

		if (!keep)
		{
			continue;
		}
		slot = (jpeg_kept*)lf_draft_push(arena, (void**)&kept.items, &kept.count, &kept.cap, sizeof(jpeg_kept),
		                                 _Alignof(jpeg_kept));
		if (slot == NULL)
		{
			return false;
		}
		slot->marker = s->marker;
		slot->payload = payload;
	}

	if (!lf_byte_list_append(arena, &result, lf_view_u8_make(soi, sizeof soi)))
	{
		return false;
	}

	// A file with neither JFIF nor EXIF keeps the encoder's JFIF identification.
	if (!jfif && !exif)
	{
		for (i = 0; i < encoded_segments.count; ++i)
		{
			const jpeg_segment* s = &encoded_segments.items[i];
			if (s->marker == JPEG_CARRY_APP0 &&
			    jpeg_starts_with(s->payload, jpeg_jfif_identifier, JPEG_JFIF_IDENTIFIER_LEN))
			{
				if (!jpeg_emit(arena, &result, JPEG_CARRY_APP0, s->payload))
				{
					return false;
				}
				break;
			}
		}
	}

	for (i = 0; i < kept.count; ++i)
	{
		const jpeg_kept* k = &kept.items[i];
		if (!jpeg_emit(arena, &result, k->marker, lf_slice_u8_view(k->payload)))
		{
			return false;
		}
	}

	for (i = 0; i < encoded_segments.count; ++i)
	{
		const jpeg_segment* s = &encoded_segments.items[i];
		if (!jpeg_is_app(s->marker) && s->marker != JPEG_CARRY_COMMENT &&
		    !jpeg_emit(arena, &result, s->marker, s->payload))
		{
			return false;
		}
	}

	if (!lf_byte_list_append(arena, &result, lf_view_u8_sub(encoded, encoded_scan, encoded.len - encoded_scan)))
	{
		return false;
	}
	*out = lf_byte_list_view(&result);
	return true;
}

dd_status lf_carry_jpeg_metadata(dd_view_u8 source, dd_view_u8 encoded, uint32_t width, uint32_t height,
                                 const dd_allocator* alloc, dd_arena* scratch, const dd_file_writer* out,
                                 dd_error* error)
{
	lf_scratch s;
	dd_view_u8 carried = dd_view_u8_make(NULL, 0);
	bool made;
	dd_status status;

	if (out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a writer is required");
	}
	lf_scratch_begin(&s, scratch, alloc);
	made = jpeg_carry(s.arena, source, encoded, width, height, &carried);
	if (s.arena->failed)
	{
		status = lf_fail(error, lf_arena_status(s.arena), "out of memory");
	}
	else if (!made || carried.len == 0)
	{
		status = lf_fail(error, DD_MALFORMED, "the source or the re-encoding is not a well-formed JPEG");
	}
	else
	{
		status = lf_encode_write(out, carried, error);
	}
	lf_scratch_end(&s);
	return status;
}

// The SOI and the marker segments before a JPEG's first scan, read from the file into the arena: DD_MALFORMED for a
// file that is not a JPEG or whose header is malformed, DD_TOO_LARGE for one larger than a photo's, and the read's
// failure for one that cannot be read.
static dd_status jpeg_read_header_bytes(const dd_file_reader* input, dd_arena* arena, dd_view_u8* out)
{
	static const uint8_t soi[2] = {0xFF, JPEG_CARRY_SOI};
	lf_file f;
	lf_byte_list header;
	uint64_t at = 2;

	memset(&header, 0, sizeof header);
	*out = dd_view_u8_make(NULL, 0);
	lf_file_init_reader(&f, input, arena, 0);
	if (f.size < 2 || lf_file_u8(&f, 0) != 0xFF || lf_file_u8(&f, 1) != JPEG_CARRY_SOI)
	{
		return lf_file_ok(&f) ? DD_MALFORMED : f.failed;
	}
	if (!lf_byte_list_append(arena, &header, lf_view_u8_make(soi, sizeof soi)))
	{
		return lf_arena_status(arena);
	}

	for (;;)
	{
		uint8_t marker = 0;
		size_t length;
		dd_view_u8 payload;

		if (!lf_file_contains(&f, at, 1) || lf_file_u8(&f, at) != 0xFF)
		{
			return lf_file_ok(&f) ? DD_MALFORMED : f.failed;
		}
		++at;
		do
		{
			if (!lf_file_contains(&f, at, 1))
			{
				return DD_MALFORMED;
			}
			marker = lf_file_u8(&f, at++);
		} while (marker == 0xFF);

		if (marker == JPEG_CARRY_SOS || marker == JPEG_CARRY_EOI)
		{
			*out = lf_byte_list_view(&header);
			return lf_file_ok(&f) ? DD_OK : f.failed;
		}
		if (jpeg_is_standalone(marker) || !lf_file_contains(&f, at, 2))
		{
			return DD_MALFORMED;
		}
		length = lf_file_be16(&f, at);
		if (length < 2 || !lf_file_contains(&f, at + 2, length - 2))
		{
			return lf_file_ok(&f) ? DD_MALFORMED : f.failed;
		}
		if (header.len + 2 + length > (size_t)JPEG_CARRY_MAX_HEADER_BYTES)
		{
			return DD_TOO_LARGE;
		}
		{
			const uint8_t head[4] = {0xFF, marker, (uint8_t)(length >> 8), (uint8_t)(length & 0xFF)};
			if (!lf_byte_list_append(arena, &header, lf_view_u8_make(head, sizeof head)))
			{
				return lf_arena_status(arena);
			}
		}
		payload = lf_file_view(&f, at + 2, length - 2);
		if (!lf_file_ok(&f))
		{
			return f.failed;
		}
		if (!lf_byte_list_append(arena, &header, payload))
		{
			return lf_arena_status(arena);
		}
		at += length;
	}
}

dd_status lf_read_jpeg_header(const dd_file_reader* input, const dd_allocator* alloc, dd_arena* scratch,
                              const dd_file_writer* out, dd_error* error)
{
	lf_scratch s;
	dd_view_u8 header = dd_view_u8_make(NULL, 0);
	dd_status status;

	if (input == NULL || out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a reader and a writer are required");
	}
	lf_scratch_begin(&s, scratch, alloc);
	status = jpeg_read_header_bytes(input, s.arena, &header);
	if (status == DD_OK)
	{
		status = lf_encode_write(out, header, error);
	}
	else
	{
		(void)lf_fail(error, status,
		              status == DD_TOO_LARGE   ? "the JPEG's header is larger than a photo's"
		              : status == DD_MALFORMED ? "the file is not a JPEG whose header can be read"
		                                       : "the JPEG's header could not be read");
	}
	lf_scratch_end(&s);
	return status;
}
