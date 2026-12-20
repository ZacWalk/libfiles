// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: A JPEG's gain map - the picture an Ultra HDR, Adobe, Apple or ISO 21496-1 JPEG holds after its
// primary, saying how much brighter than the primary each part of the scene is shown on an HDR display -
// found through the primary's multi-picture index and attached to a primary; the XMP that says one follows
// kept true to what the file holds; and a gain map's own metadata - ISO 21496-1's APP2, Adobe's hdrgm XMP -
// read, and written into a JPEG made a gain map.

#include "draft_internal.h"
#include "encode_internal.h"
#include "gain_map_internal.h"
#include "hdr_internal.h"
#include "photo_internal.h"
#include "write_internal.h"
#include "xmp_internal.h"

#include "libfiles/encode.h"
#include "libfiles/hdr.h"
#include "libfiles/xmp.h"

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
	LF_JPEG_SOI = 0xD8,
	LF_JPEG_EOI = 0xD9,
	LF_JPEG_SOS = 0xDA,
	LF_JPEG_APP0 = 0xE0,
	LF_JPEG_APP1 = 0xE1,
	LF_JPEG_APP2 = 0xE2,
	LF_JPEG_COMMENT = 0xFE
};

/* An APP1 XMP packet's identifier, with its NUL, and an ISO 21496-1 APP2's, which is 28 bytes with its NUL. */
enum
{
	LF_JPEG_XMP_IDENTIFIER_BYTES = 29
};
static const char LF_JPEG_XMP_IDENTIFIER[LF_JPEG_XMP_IDENTIFIER_BYTES] = "http://ns.adobe.com/xap/1.0/";

static const dd_string LF_JPEG_HDRGM_NS = DD_STR("http://ns.adobe.com/hdr-gain-map/1.0/");
static const dd_string LF_JPEG_CONTAINER_NS = DD_STR("http://ns.google.com/photos/1.0/container/");
static const dd_string LF_JPEG_ITEM_NS = DD_STR("http://ns.google.com/photos/1.0/container/item/");
static const dd_string LF_JPEG_APPLE_GAIN_MAP_TYPE = DD_STR("urn:com:apple:photo:2020:aux:hdrgainmap");

enum
{
	LF_JPEG_MP_ENTRY_TAG = 0xB002,
	LF_JPEG_MP_ENTRY_BYTES = 16,
	/* The MP entry attribute Ultra HDR gives its primary: a baseline MP primary picture. */
	LF_JPEG_MP_PRIMARY = 0x030000,
	/* The MPF payload: its identifier, then the index: the 86 bytes make_mpf_payload writes. */
	LF_JPEG_MPF_PAYLOAD_BYTES = 86,
	/* An APP2 segment of the MPF payload: its marker and length, and the payload. */
	LF_JPEG_MPF_SEGMENT_BYTES = 4 + LF_JPEG_MPF_PAYLOAD_BYTES,
	/* A segment's length field counts itself, and holds at most 65535. */
	LF_JPEG_MAX_SEGMENT_PAYLOAD = 65533
};

/* One marker segment of a JPEG's header: its marker, where the marker begins, and its payload. */
typedef struct jpeg_segment
{
	uint8_t marker;
	size_t start;
	dd_view_u8 payload;
} jpeg_segment;

/* Calls, with ctx, for each segment of a header in order; false stops the walk. */
typedef bool (*jpeg_segment_visitor)(void* ctx, const jpeg_segment* segment);

static bool begins(dd_view_u8 payload, const char* prefix, size_t n)
{
	return payload.len >= n && memcmp(payload.p, prefix, n) == 0;
}

/* Whether text holds needle. */
static bool contains(dd_string text, dd_string needle)
{
	size_t i;

	if (needle.len > text.len)
	{
		return false;
	}
	for (i = 0; i + needle.len <= text.len; ++i)
	{
		if (memcmp(text.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

static dd_string text_of(dd_view_u8 payload)
{
	return dd_string_make(payload.p, payload.len);
}

static bool is_app(uint8_t marker)
{
	return marker >= 0xE0 && marker <= 0xEF;
}

/* The segments before a JPEG's first scan, visited in order; false when data is not a JPEG's header, or the header is
   malformed, with the segments read before the fault visited. scan is where the first scan's marker lies, or the end of
   data when the header is all there is. A visitor that returns false stops the walk, which then answers true. */
static bool walk_header(dd_view_u8 data, jpeg_segment_visitor visit, void* ctx, size_t* scan)
{
	size_t at = 2;

	*scan = data.len;
	if (data.len < 2 || data.p[0] != 0xFF || data.p[1] != LF_JPEG_SOI)
	{
		return false;
	}

	while (at < data.len)
	{
		size_t marker;
		uint8_t code;
		size_t length;
		jpeg_segment segment;

		if (data.p[at] != 0xFF)
		{
			return false;
		}
		marker = at + 1;
		while (marker < data.len && data.p[marker] == 0xFF)
		{
			++marker;
		}
		if (marker >= data.len)
		{
			return true;
		}

		code = data.p[marker];

		if (code == LF_JPEG_SOS || code == LF_JPEG_EOI)
		{
			*scan = at;
			return true;
		}

		if (code == 0x00 || code == 0x01 || (code >= 0xD0 && code <= LF_JPEG_SOI) || data.len - marker < 3)
		{
			return false;
		}
		length = (size_t)data.p[marker + 1] << 8 | data.p[marker + 2];
		if (length < 2 || length > data.len - marker - 1)
		{
			return false;
		}

		segment.marker = code;
		segment.start = at;
		segment.payload = lf_view_u8_sub(data, marker + 3, length - 2);
		if (!visit(ctx, &segment))
		{
			return true;
		}
		at = marker + 1 + length;
	}

	return true;
}

static bool no_visit(void* ctx, const jpeg_segment* segment)
{
	(void)ctx;
	(void)segment;
	return true;
}

static uint16_t get16(dd_view_u8 b, size_t at, bool little_endian)
{
	return little_endian ? (uint16_t)((uint32_t)b.p[at] | (uint32_t)b.p[at + 1] << 8u)
	                     : (uint16_t)((uint32_t)b.p[at] << 8u | (uint32_t)b.p[at + 1]);
}

static uint32_t get32(dd_view_u8 b, size_t at, bool little_endian)
{
	uint32_t v = 0;
	size_t i;
	for (i = 0; i < 4; ++i)
	{
		v |= (uint32_t)b.p[at + i] << (little_endian ? 8 * i : 24 - 8 * i);
	}
	return v;
}

static void put32_at(dd_slice_u8 b, size_t at, uint32_t v, bool little_endian)
{
	size_t i;
	LF_CHECK(at <= b.len && b.len - at >= 4);
	for (i = 0; i < 4; ++i)
	{
		b.p[at + i] = (uint8_t)(v >> (little_endian ? 8 * i : 24 - 8 * i));
	}
}

/* Appends a segment: its marker, its length counting the length field, and its payload. */
static void put_segment(dd_arena* arena, lf_byte_list* out, uint8_t marker, dd_view_u8 payload)
{
	lf_byte_list_put_u8(arena, out, 0xFF);
	lf_byte_list_put_u8(arena, out, marker);
	lf_byte_list_put_be16(arena, out, (uint16_t)(payload.len + 2));
	lf_byte_list_put(arena, out, payload);
}

/* Writes the entry's size and offset where it lies in the index, which holds the index's bytes. */
void lf_write_mpf_entry(dd_slice_u8 index, const lf_mpf_index* mpf, const lf_mpf_entry* entry)
{
	put32_at(index, entry->at + 4, entry->size, mpf->little_endian);
	put32_at(index, entry->at + 8, entry->offset, mpf->little_endian);
}

/* Where the entries of a multi-picture index lie, and how many there are: false when the index is malformed or has
   none. */
static bool mpf_entries(dd_view_u8 index, bool* little_endian, size_t* at, size_t* count)
{
	size_t ifd;
	size_t tags;
	size_t i;

	if (index.len < 8)
	{
		return false;
	}

	if (index.p[0] == 'I' && index.p[1] == 'I' && index.p[2] == 0x2A && index.p[3] == 0)
	{
		*little_endian = true;
	}
	else if (index.p[0] == 'M' && index.p[1] == 'M' && index.p[2] == 0 && index.p[3] == 0x2A)
	{
		*little_endian = false;
	}
	else
	{
		return false;
	}

	ifd = get32(index, 4, *little_endian);
	if (ifd > index.len - 2)
	{
		return false;
	}
	tags = get16(index, ifd, *little_endian);
	if ((index.len - ifd - 2) / 12 < tags)
	{
		return false;
	}

	for (i = 0; i < tags; ++i)
	{
		const size_t tag = ifd + 2 + i * 12;
		size_t bytes;
		size_t start;

		if (get16(index, tag, *little_endian) != LF_JPEG_MP_ENTRY_TAG)
		{
			continue;
		}

		bytes = get32(index, tag + 4, *little_endian);
		start = get32(index, tag + 8, *little_endian);
		if (bytes == 0 || bytes % LF_JPEG_MP_ENTRY_BYTES != 0 || start > index.len || index.len - start < bytes)
		{
			return false;
		}
		*at = start;
		*count = bytes / LF_JPEG_MP_ENTRY_BYTES;
		return true;
	}
	return false;
}

/* The entry at at in the index, which mpf_entries found to hold it. */
static lf_mpf_entry mpf_entry(dd_view_u8 index, bool little_endian, size_t at)
{
	lf_mpf_entry entry;
	entry.attribute = get32(index, at, little_endian);
	entry.size = get32(index, at + 4, little_endian);
	entry.offset = get32(index, at + 8, little_endian);
	entry.at = at;
	return entry;
}

bool lf_read_mpf_index(dd_view_u8 index, dd_arena* arena, lf_mpf_index* out)
{
	bool little_endian = false;
	size_t at = 0;
	size_t count = 0;
	size_t e;
	lf_mpf_entry* entries;

	if (!mpf_entries(index, &little_endian, &at, &count))
	{
		return false;
	}
	entries = (lf_mpf_entry*)dd_arena_array(arena, count, sizeof *entries, _Alignof(lf_mpf_entry));
	if (entries == NULL)
	{
		return false;
	}
	for (e = 0; e < count; ++e)
	{
		entries[e] = mpf_entry(index, little_endian, at + e * LF_JPEG_MP_ENTRY_BYTES);
	}
	out->little_endian = little_endian;
	out->entries = entries;
	out->count = count;
	return true;
}

dd_view_u8 lf_make_mpf_payload(uint64_t primary_size, uint64_t gain_map_size, uint64_t index_at, dd_arena* arena)
{
	dd_slice_u8 storage = dd_arena_bytes(arena, LF_JPEG_MPF_PAYLOAD_BYTES);
	dd_writer w;
	dd_view_u8 empty = {NULL, 0};

	if (storage.p == NULL)
	{
		return empty;
	}

	w = dd_writer_make(storage);
	dd_write_bytes(&w, lf_view_u8_make((const uint8_t*)LF_MPF_IDENTIFIER, LF_MPF_IDENTIFIER_BYTES));

	/* As Ultra HDR writes it: a big-endian index whose one directory holds the version, the number of pictures and
	   their entries, which follow the directory. */
	dd_write_bytes(&w, lf_view_u8_make((const uint8_t*)"MM\0\x2A", 4));
	dd_write_u32be(&w, 8);
	dd_write_u16be(&w, 3);
	dd_write_u16be(&w, 0xB000);
	dd_write_u16be(&w, 7);
	dd_write_u32be(&w, 4);
	dd_write_bytes(&w, lf_view_u8_make((const uint8_t*)"0100", 4));
	dd_write_u16be(&w, 0xB001);
	dd_write_u16be(&w, 4);
	dd_write_u32be(&w, 1);
	dd_write_u32be(&w, 2);
	dd_write_u16be(&w, LF_JPEG_MP_ENTRY_TAG);
	dd_write_u16be(&w, 7);
	dd_write_u32be(&w, 2 * LF_JPEG_MP_ENTRY_BYTES);
	dd_write_u32be(&w, 8 + 2 + 3 * 12 + 4);
	dd_write_u32be(&w, 0);

	dd_write_u32be(&w, LF_JPEG_MP_PRIMARY);
	dd_write_u32be(&w, (uint32_t)primary_size);
	dd_write_u32be(&w, 0);
	dd_write_u32be(&w, 0);
	dd_write_u32be(&w, 0);
	dd_write_u32be(&w, (uint32_t)gain_map_size);
	dd_write_u32be(&w, (uint32_t)(primary_size - index_at));
	dd_write_u32be(&w, 0);
	LF_CHECK(!w.failed && w.pos == LF_JPEG_MPF_PAYLOAD_BYTES);
	return lf_slice_u8_view(storage);
}

/* The schemes a header's segments say a gain map follows by. */
static bool visit_schemes(void* ctx, const jpeg_segment* s)
{
	lf_gain_map_schemes* schemes = (lf_gain_map_schemes*)ctx;

	if (s->marker == LF_JPEG_APP1 && begins(s->payload, LF_JPEG_XMP_IDENTIFIER, LF_JPEG_XMP_IDENTIFIER_BYTES))
	{
		const dd_string text = text_of(s->payload);
		schemes->adobe = schemes->adobe || contains(text, LF_JPEG_HDRGM_NS);
		schemes->apple = schemes->apple || contains(text, LF_JPEG_APPLE_GAIN_MAP_TYPE);
	}
	else if (s->marker == LF_JPEG_APP2 &&
	         begins(s->payload, LF_ISO_GAIN_MAP_IDENTIFIER, LF_ISO_GAIN_MAP_IDENTIFIER_BYTES) &&
	         !lf_is_iso_version_segment(s->payload))
	{
		schemes->iso = true;
	}
	return true;
}

lf_gain_map_schemes lf_read_gain_map_schemes(dd_view_u8 header)
{
	lf_gain_map_schemes schemes;
	size_t scan = 0;

	memset(&schemes, 0, sizeof schemes);
	/* What the segments before a fault say still counts, so the walk's result is not checked. */
	(void)walk_header(header, visit_schemes, &schemes, &scan);
	return schemes;
}

bool lf_is_iso_version_segment(dd_view_u8 payload)
{
	return payload.len == LF_ISO_GAIN_MAP_IDENTIFIER_BYTES + LF_ISO_VERSION_BYTES &&
	       memcmp(payload.p, LF_ISO_GAIN_MAP_IDENTIFIER, LF_ISO_GAIN_MAP_IDENTIFIER_BYTES) == 0;
}

size_t lf_jpeg_end(dd_view_u8 data)
{
	size_t at = 2;
	bool in_scan = false;

	if (data.len < 4 || data.p[0] != 0xFF || data.p[1] != LF_JPEG_SOI)
	{
		return 0;
	}

	while (at < data.len)
	{
		if (data.p[at] != 0xFF)
		{
			const uint8_t* next;

			/* Only entropy-coded data runs between markers. */
			if (!in_scan)
			{
				return 0;
			}
			next = (const uint8_t*)memchr(data.p + at, 0xFF, data.len - at);
			if (next == NULL)
			{
				return 0;
			}
			at = (size_t)(next - data.p);
			continue;
		}

		if (data.len - at < 2)
		{
			return 0;
		}
		{
			const uint8_t code = data.p[at + 1];

			if (code == 0xFF)
			{
				++at;
			}
			else if (code == LF_JPEG_EOI)
			{
				return at + 2;
			}
			else if (code == 0x00 || code == 0x01 || (code >= 0xD0 && code <= 0xD7))
			{
				/* A stuffed byte or a restart within a scan. */
				at += 2;
			}
			else
			{
				size_t length;

				if (code == LF_JPEG_SOI || data.len - at < 4)
				{
					return 0;
				}
				length = (size_t)data.p[at + 2] << 8 | data.p[at + 3];
				if (length < 2 || length > data.len - at - 2)
				{
					return 0;
				}
				at += 2 + length;
				in_scan = code == LF_JPEG_SOS;
			}
		}
	}

	return 0;
}

bool lf_may_signal_gain_map(dd_string packet)
{
	return contains(packet, (dd_string)DD_STR("hdr-gain-map")) ||
	       contains(packet, (dd_string)DD_STR("photos/1.0/container"));
}

bool lf_signals_adobe_gain_map(dd_string packet)
{
	return contains(packet, LF_JPEG_HDRGM_NS);
}

/* The decimal digits of v, into buf: the length written. */
static size_t format_u64(uint64_t v, uint8_t* buf, size_t cap)
{
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, cap));
	lf_string_buf_add_u64(&b, v);
	return b.len;
}

/* text, and its NUL where it fits, into out: its length. */
static size_t put_text(char* out, size_t cap, const char* text)
{
	const size_t n = strlen(text);
	if (n < cap)
	{
		memcpy(out, text, n + 1);
	}
	return n;
}

/* A double as the shortest decimal that reads back as the same value, in fixed or scientific notation whichever is
   shorter, fixed on a tie, into out, which holds at least 32. The length written. */
static size_t format_double(double v, char* out, size_t cap)
{
	char tmp[64];
	char digits[32];
	size_t n = 0;
	int32_t exp10 = 0;
	int32_t precision;
	const bool negative = signbit(v) != 0;
	const double a = fabs(v);
	size_t len = 0;
	size_t i;
	const char* p;

	if (isnan(v))
	{
		return put_text(out, cap, "nan");
	}
	if (isinf(v))
	{
		return put_text(out, cap, negative ? "-inf" : "inf");
	}
	if (a == 0.0)
	{
		return put_text(out, cap, negative ? "-0" : "0");
	}

	for (precision = 1; precision <= 17; ++precision)
	{
		(void)snprintf(tmp, sizeof tmp, "%.*e", (int)(precision - 1), a);
		if (strtod(tmp, NULL) == a)
		{
			break;
		}
	}

	/* tmp is d[.ddd]e[+-]dd: its digits, then its exponent. */
	for (p = tmp; *p != 'e' && *p != 0; ++p)
	{
		if (*p >= '0' && *p <= '9')
		{
			digits[n++] = *p;
		}
	}
	if (*p == 'e')
	{
		bool below = false;

		++p;
		if (*p == '-' || *p == '+')
		{
			below = *p == '-';
			++p;
		}
		for (; *p >= '0' && *p <= '9'; ++p)
		{
			exp10 = exp10 * 10 + (int32_t)(*p - '0');
		}
		if (below)
		{
			exp10 = -exp10;
		}
	}
	while (n > 1 && digits[n - 1] == '0')
	{
		--n;
	}

	{
		/* The fixed notation's length, and the scientific's. */
		const int32_t int_digits = exp10 >= 0 ? exp10 + 1 : 1;
		const size_t frac_digits = exp10 >= 0 ? (n > (size_t)int_digits ? n - (size_t)int_digits : 0)
		                                      : (size_t)(-exp10 - 1) + n;
		const size_t fixed_len = (negative ? 1u : 0u) + (size_t)int_digits + (frac_digits != 0 ? 1u + frac_digits : 0u);
		const uint32_t exp_abs = (uint32_t)(exp10 < 0 ? -exp10 : exp10);
		const size_t exp_digits = exp_abs >= 100 ? 3u : 2u;
		const size_t sci_len = (negative ? 1u : 0u) + 1u + (n > 1 ? n : 0u) + 2u + exp_digits;

		if (fixed_len <= sci_len)
		{
			if (negative)
			{
				out[len++] = '-';
			}
			if (exp10 >= 0)
			{
				for (i = 0; i < (size_t)int_digits; ++i)
				{
					out[len++] = i < n ? digits[i] : '0';
				}
				if (n > (size_t)int_digits)
				{
					out[len++] = '.';
					for (i = (size_t)int_digits; i < n; ++i)
					{
						out[len++] = digits[i];
					}
				}
			}
			else
			{
				out[len++] = '0';
				out[len++] = '.';
				for (i = 0; i < (size_t)(-exp10 - 1); ++i)
				{
					out[len++] = '0';
				}
				for (i = 0; i < n; ++i)
				{
					out[len++] = digits[i];
				}
			}
		}
		else
		{
			if (negative)
			{
				out[len++] = '-';
			}
			out[len++] = digits[0];
			if (n > 1)
			{
				out[len++] = '.';
				for (i = 1; i < n; ++i)
				{
					out[len++] = digits[i];
				}
			}
			out[len++] = 'e';
			out[len++] = exp10 < 0 ? '-' : '+';
			if (exp_abs >= 100)
			{
				out[len++] = (char)('0' + exp_abs / 100);
			}
			out[len++] = (char)('0' + exp_abs / 10 % 10);
			out[len++] = (char)('0' + exp_abs % 10);
		}
	}

	if (len < cap)
	{
		out[len] = 0;
	}
	return len;
}

/* The gain map's own XMP tells it apart from the photo's: the signalling a primary's XMP holds, changed to say what
   follows it. The XMP toolkit throws where these calls answer false, so a false from one that makes a change is the
   throw. */

/* The text of a directory field, the namespace prefixes from their registration:
   "Directory[i]/Container:Item/Item:name". */
static dd_string directory_field(dd_slice_u8 storage, int32_t i, dd_string container, dd_string item, const char* name)
{
	lf_string_buf b = lf_string_buf_make(storage);
	lf_string_buf_add(&b, (dd_string)DD_STR("Directory["));
	lf_string_buf_add_u64(&b, (uint64_t)i);
	lf_string_buf_add(&b, (dd_string)DD_STR("]/"));
	lf_string_buf_add(&b, container);
	lf_string_buf_add(&b, (dd_string)DD_STR("Item/"));
	lf_string_buf_add(&b, item);
	lf_string_buf_add(&b, dd_string_cstr(name));
	return lf_string_buf_text(&b);
}

/* The Semantic of directory entry i: empty when it has none. The text borrows from the packet. */
static dd_string directory_semantic(lf_xmp_meta* primary, int32_t i, dd_string container, dd_string item)
{
	uint8_t path[256];
	dd_string value = dd_string_make(NULL, 0);
	const dd_string field = directory_field(lf_slice_u8_make(path, sizeof path), i, container, item, "Semantic");

	(void)lf_toolkit_get_property(primary, LF_JPEG_CONTAINER_NS, field, &value, NULL);
	return value;
}

/* Whether directory entry i is a gain map: its Semantic says GainMap. */
static bool is_gain_map_entry(lf_xmp_meta* primary, int32_t i, dd_string container, dd_string item)
{
	return dd_string_eq(directory_semantic(primary, i, container, item), (dd_string)DD_STR("GainMap"));
}

bool lf_signal_gain_map(lf_xmp_meta* primary, const lf_gain_map_signal* gain_map)
{
	const dd_string container = lf_xmp_register_namespace(primary, LF_JPEG_CONTAINER_NS,
	                                                      (dd_string)DD_STR("Container"));
	const dd_string item = lf_xmp_register_namespace(primary, LF_JPEG_ITEM_NS, (dd_string)DD_STR("Item"));
	const dd_string hdrgm = LF_JPEG_HDRGM_NS;
	const dd_string container_ns = LF_JPEG_CONTAINER_NS;
	int32_t count;
	int32_t i;
	int32_t gain_maps = 0;
	int32_t others = 0;
	bool changed = false;

	(void)lf_xmp_register_namespace(primary, hdrgm, (dd_string)DD_STR("hdrgm"));

	if (lf_toolkit_exists(primary, hdrgm, (dd_string)DD_STR("GainMapMax")))
	{
		return false;
	}

	count = lf_toolkit_count_array_items(primary, container_ns, (dd_string)DD_STR("Directory"));

	for (i = 1; i <= count; ++i)
	{
		const dd_string semantic = directory_semantic(primary, i, container, item);
		if (dd_string_eq(semantic, (dd_string)DD_STR("GainMap")))
		{
			++gain_maps;
		}
		else if (!dd_string_eq(semantic, (dd_string)DD_STR("Primary")))
		{
			++others;
		}
	}

	if (gain_map != NULL)
	{
		uint8_t length_text[32];
		const size_t length_len = format_u64(gain_map->length, length_text, sizeof length_text);
		const dd_string length = lf_string_make(length_text, length_len);

		for (i = 1; i <= count; ++i)
		{
			uint8_t path[256];
			dd_string old = dd_string_make(NULL, 0);
			bool found;
			dd_string field;

			if (!is_gain_map_entry(primary, i, container, item))
			{
				continue;
			}

			field = directory_field(lf_slice_u8_make(path, sizeof path), i, container, item, "Length");
			found = lf_toolkit_get_property(primary, container_ns, field, &old, NULL);
			if (found && dd_string_eq(old, length))
			{
				continue;
			}

			if (!lf_toolkit_set_property(primary, container_ns, field, length, 0))
			{
				return false;
			}
			changed = true;
		}

		if (gain_map->adobe && !lf_toolkit_exists(primary, hdrgm, (dd_string)DD_STR("Version")))
		{
			if (!lf_toolkit_set_property(primary, hdrgm, (dd_string)DD_STR("Version"), (dd_string)DD_STR("1.0"), 0))
			{
				return false;
			}
			changed = true;
		}

		return changed;
	}

	if (lf_toolkit_exists(primary, hdrgm, (dd_string)DD_STR("Version")))
	{
		if (!lf_toolkit_delete_property(primary, hdrgm, (dd_string)DD_STR("Version")))
		{
			return false;
		}
		changed = true;
	}

	if (gain_maps != 0)
	{
		if (others == 0)
		{
			if (!lf_toolkit_delete_property(primary, container_ns, (dd_string)DD_STR("Directory")))
			{
				return false;
			}
		}
		else
		{
			/* Last first, so each deletion leaves the entries before it where they are. */
			for (i = count; i >= 1; --i)
			{
				uint8_t path[256];
				lf_string_buf b;

				if (!is_gain_map_entry(primary, i, container, item))
				{
					continue;
				}

				b = lf_string_buf_make(lf_slice_u8_make(path, sizeof path));
				lf_string_buf_add(&b, (dd_string)DD_STR("Directory["));
				lf_string_buf_add_u64(&b, (uint64_t)i);
				lf_string_buf_add(&b, (dd_string)DD_STR("]"));
				if (!lf_toolkit_delete_property(primary, container_ns, lf_string_buf_text(&b)))
				{
					return false;
				}
			}
		}

		changed = true;
	}

	return changed;
}

/* The packet as an APP1 segment holds it: as the data model serializes it when that fits, else compact with no padding.
   Empty when even that will not fit, or the packet cannot be serialized. */
static dd_string fit_packet(const lf_xmp_meta* meta, dd_arena* arena)
{
	lf_xmp_serialize_options plain;
	lf_xmp_serialize_options tight;
	dd_string packet = dd_string_make(NULL, 0);
	dd_error error;

	memset(&plain, 0, sizeof plain);
	if (!lf_toolkit_serialize(meta, &plain, arena, &packet, &error))
	{
		return dd_string_make(NULL, 0);
	}
	if (packet.len + LF_JPEG_XMP_IDENTIFIER_BYTES <= LF_JPEG_MAX_SEGMENT_PAYLOAD)
	{
		return packet;
	}

	memset(&tight, 0, sizeof tight);
	tight.use_compact_format = true;
	tight.omit_all_formatting = true;
	tight.read_only_packet = true;
	if (!lf_toolkit_serialize(meta, &tight, arena, &packet, &error))
	{
		return dd_string_make(NULL, 0);
	}
	return packet.len + LF_JPEG_XMP_IDENTIFIER_BYTES <= LF_JPEG_MAX_SEGMENT_PAYLOAD ? packet : dd_string_make(NULL, 0);
}

static dd_slice_u8 signalled_xmp(dd_view_u8 payload, const lf_gain_map_signal* gain_map, dd_arena* arena)
{
	dd_slice_u8 none = {NULL, 0};
	dd_string packet = dd_string_make(NULL, 0);
	const dd_allocator packet_memory = lf_arena_allocator(arena);
	lf_xmp_meta* meta = NULL;
	dd_string fitted;
	dd_slice_u8 result;

	if (payload.len != 0 && !begins(payload, LF_JPEG_XMP_IDENTIFIER, LF_JPEG_XMP_IDENTIFIER_BYTES))
	{
		return none;
	}
	if (payload.len != 0)
	{
		packet = text_of(lf_view_u8_from(payload, LF_JPEG_XMP_IDENTIFIER_BYTES));
	}
	if (!lf_may_signal_gain_map(packet) && !(gain_map != NULL && gain_map->adobe))
	{
		return none;
	}

	if (lf_xmp_meta_create(&packet_memory, &meta) != DD_OK)
	{
		return none;
	}
	if (!lf_toolkit_parse(meta, packet) || !lf_signal_gain_map(meta, gain_map))
	{
		lf_xmp_meta_destroy(meta, &packet_memory);
		return none;
	}

	fitted = fit_packet(meta, arena);
	lf_xmp_meta_destroy(meta, &packet_memory);
	if (fitted.len == 0)
	{
		return none;
	}

	result = dd_arena_bytes(arena, LF_JPEG_XMP_IDENTIFIER_BYTES + fitted.len);
	if (result.p == NULL)
	{
		return none;
	}
	memcpy(result.p, LF_JPEG_XMP_IDENTIFIER, LF_JPEG_XMP_IDENTIFIER_BYTES);
	if (fitted.len != 0)
	{
		memcpy(result.p + LF_JPEG_XMP_IDENTIFIER_BYTES, fitted.p, fitted.len);
	}
	return result;
}

/* The optional signal, given up where arena cannot take it. The attempt's own arena use is given back with the failure:
   without that, a failed attempt's partial results would stay in use, and the picture could not be written in the
   space left. A failure the arena had before the attempt is left for the caller to report. */
dd_slice_u8 lf_optional_signalled_xmp(dd_view_u8 payload, const lf_gain_map_signal* gain_map, dd_arena* arena)
{
	const bool failed_before = arena->failed;
	const dd_arena_mark mark = dd_arena_save(arena);
	dd_slice_u8 signalled = signalled_xmp(payload, gain_map, arena);

	if (!failed_before && arena->failed)
	{
		dd_arena_restore(arena, mark);
		signalled.p = NULL;
		signalled.len = 0;
	}
	return signalled;
}

/* The MPF segment a JPEG's first multi-picture index is. */
typedef struct mpf_capture
{
	bool found;
	dd_view_u8 payload;
} mpf_capture;

static bool visit_first_mpf(void* ctx, const jpeg_segment* s)
{
	mpf_capture* capture = (mpf_capture*)ctx;

	if (s->marker != LF_JPEG_APP2 || !begins(s->payload, LF_MPF_IDENTIFIER, LF_MPF_IDENTIFIER_BYTES))
	{
		return true;
	}
	capture->found = true;
	capture->payload = s->payload;
	return false;
}

dd_view_u8 lf_find_jpeg_gain_map(dd_view_u8 jpeg)
{
	dd_view_u8 none = {NULL, 0};
	mpf_capture capture;
	dd_view_u8 index;
	bool little_endian = false;
	size_t at = 0;
	size_t count = 0;
	size_t scan = 0;
	size_t index_at;
	size_t e;

	if (!walk_header(jpeg, no_visit, NULL, &scan))
	{
		return none;
	}

	memset(&capture, 0, sizeof capture);
	(void)walk_header(jpeg, visit_first_mpf, &capture, &scan);
	if (!capture.found)
	{
		return none;
	}

	index_at = (size_t)(capture.payload.p - jpeg.p) + LF_MPF_IDENTIFIER_BYTES;
	index = lf_view_u8_from(capture.payload, LF_MPF_IDENTIFIER_BYTES);
	if (!mpf_entries(index, &little_endian, &at, &count))
	{
		return none;
	}

	for (e = 1; e < count; ++e)
	{
		const uint32_t offset = mpf_entry(index, little_endian, at + e * LF_JPEG_MP_ENTRY_BYTES).offset;
		dd_view_u8 rest;
		size_t end;
		dd_view_u8 picture;

		if (offset == 0 || offset >= jpeg.len - index_at)
		{
			continue;
		}

		rest = lf_view_u8_from(jpeg, index_at + offset);
		end = lf_jpeg_end(rest);
		if (end == 0)
		{
			continue;
		}

		picture = lf_view_u8_sub(rest, 0, end);
		if (lf_gain_map_schemes_any(lf_read_gain_map_schemes(picture)))
		{
			return picture;
		}
	}
	return none;
}

/* The state of attaching: the primary's output, split where the primary's own tail begins, and what the gain map
   says. */
typedef struct attach_pass
{
	dd_arena* arena;
	lf_byte_list* head;
	lf_byte_list* tail;
	bool past_applications;
	bool has_xmp;
	bool has_signal;
	lf_gain_map_signal signal;
} attach_pass;

static bool visit_attach(void* ctx, const jpeg_segment* s)
{
	attach_pass* p = (attach_pass*)ctx;
	lf_byte_list* to;

	/* The signalling goes after the primary's application segments and comments, before its tables. Every segment is
	   copied, wherever it lies, but for the signalling it replaces. */
	p->past_applications = p->past_applications || (!is_app(s->marker) && s->marker != LF_JPEG_COMMENT);
	to = p->past_applications ? p->tail : p->head;

	if (s->marker == LF_JPEG_APP2 &&
	    (begins(s->payload, LF_MPF_IDENTIFIER, LF_MPF_IDENTIFIER_BYTES) || lf_is_iso_version_segment(s->payload)))
	{
		return true;
	}

	if (s->marker == LF_JPEG_APP1 && !p->has_xmp &&
	    begins(s->payload, LF_JPEG_XMP_IDENTIFIER, LF_JPEG_XMP_IDENTIFIER_BYTES))
	{
		dd_slice_u8 updated;

		p->has_xmp = true;
		updated = lf_optional_signalled_xmp(s->payload, p->has_signal ? &p->signal : NULL, p->arena);
		if (updated.len != 0)
		{
			put_segment(p->arena, to, s->marker, lf_slice_u8_view(updated));
			return true;
		}
	}

	put_segment(p->arena, to, s->marker, s->payload);
	return true;
}

/* The first ISO 21496-1 version segment of a gain map that has one, past its identifier. */
typedef struct iso_versions_capture
{
	bool found;
	dd_view_u8 versions;
} iso_versions_capture;

static bool visit_iso_versions(void* ctx, const jpeg_segment* s)
{
	iso_versions_capture* capture = (iso_versions_capture*)ctx;

	if (s->marker == LF_JPEG_APP2 && begins(s->payload, LF_ISO_GAIN_MAP_IDENTIFIER, LF_ISO_GAIN_MAP_IDENTIFIER_BYTES) &&
	    s->payload.len >= LF_ISO_GAIN_MAP_IDENTIFIER_BYTES + LF_ISO_VERSION_BYTES)
	{
		capture->found = true;
		capture->versions = lf_view_u8_sub(s->payload, LF_ISO_GAIN_MAP_IDENTIFIER_BYTES, LF_ISO_VERSION_BYTES);
		return false;
	}
	return true;
}

dd_status lf_attach_jpeg_gain_map(dd_view_u8 primary, dd_view_u8 gain_map, const dd_allocator* alloc, dd_arena* scratch,
                                  const dd_file_writer* out, dd_error* error)
{
	lf_scratch s;
	attach_pass pass;
	lf_byte_list head = {NULL, 0, 0};
	lf_byte_list tail = {NULL, 0, 0};
	lf_byte_list result = {NULL, 0, 0};
	dd_view_u8 picture = {NULL, 0};
	iso_versions_capture versions;
	dd_view_u8 iso_versions = {NULL, 0};
	size_t end;
	size_t scan = 0;
	dd_status status;

	if (out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a writer is required");
	}
	end = lf_jpeg_end(primary);
	if (end == 0 || !walk_header(primary, no_visit, NULL, &scan) || scan >= end)
	{
		return lf_fail(error, DD_MALFORMED, "the primary is not a well-formed JPEG");
	}

	if (gain_map.len != 0)
	{
		const size_t gain_map_end = lf_jpeg_end(gain_map);
		if (gain_map_end == 0)
		{
			return lf_fail(error, DD_MALFORMED, "the gain map is not a well-formed JPEG");
		}
		picture = lf_view_u8_sub(gain_map, 0, gain_map_end);
	}

	lf_scratch_begin(&s, scratch, alloc);
	memset(&pass, 0, sizeof pass);
	pass.arena = s.arena;
	pass.head = &head;
	pass.tail = &tail;

	if (picture.len != 0)
	{
		const lf_gain_map_schemes schemes = lf_read_gain_map_schemes(picture);
		size_t gain_map_scan = 0;

		pass.has_signal = true;
		pass.signal.length = picture.len;
		pass.signal.adobe = schemes.adobe;

		memset(&versions, 0, sizeof versions);
		(void)walk_header(picture, visit_iso_versions, &versions, &gain_map_scan);
		if (versions.found)
		{
			iso_versions = versions.versions;
		}
	}

	/* The output starts with the SOI; the signalling goes after the primary's application segments and comments, before
	   its tables. */
	lf_byte_list_put_u8(s.arena, &head, 0xFF);
	lf_byte_list_put_u8(s.arena, &head, LF_JPEG_SOI);
	(void)walk_header(primary, visit_attach, &pass, &scan);
	lf_byte_list_put(s.arena, &tail, lf_view_u8_sub(primary, scan, end - scan));

	if (!pass.has_xmp && pass.has_signal && pass.signal.adobe)
	{
		/* Optional, as the primary's own packet is: where it cannot be written for want of memory, none is added. */
		const dd_slice_u8 created = lf_optional_signalled_xmp(lf_view_u8_make(NULL, 0), &pass.signal, s.arena);
		if (created.len != 0)
		{
			put_segment(s.arena, &head, LF_JPEG_APP1, lf_slice_u8_view(created));
		}
	}

	if (pass.has_signal && iso_versions.len != 0)
	{
		dd_slice_u8 joined = dd_arena_bytes(s.arena, LF_ISO_GAIN_MAP_IDENTIFIER_BYTES + iso_versions.len);
		if (joined.p != NULL)
		{
			memcpy(joined.p, LF_ISO_GAIN_MAP_IDENTIFIER, LF_ISO_GAIN_MAP_IDENTIFIER_BYTES);
			memcpy(joined.p + LF_ISO_GAIN_MAP_IDENTIFIER_BYTES, iso_versions.p, iso_versions.len);
			put_segment(s.arena, &head, LF_JPEG_APP2, lf_slice_u8_view(joined));
		}
	}

	/* The output is the head, then - where there is a gain map - the MPF segment that indexes the primary and the
	   picture, then the tail and the picture. */
	lf_byte_list_put(s.arena, &result, lf_byte_list_view(&head));
	if (pass.has_signal)
	{
		const uint64_t primary_size = (uint64_t)result.len + LF_JPEG_MPF_SEGMENT_BYTES + tail.len;
		const uint64_t index_at = (uint64_t)result.len + 4 + LF_MPF_IDENTIFIER_BYTES;

		if (primary_size > UINT32_MAX || picture.len > UINT32_MAX)
		{
			lf_scratch_end(&s);
			return lf_fail(error, DD_TOO_LARGE, "the primary and its gain map are too large for a JPEG's index");
		}
		put_segment(s.arena, &result, LF_JPEG_APP2, lf_make_mpf_payload(primary_size, picture.len, index_at, s.arena));
	}
	lf_byte_list_put(s.arena, &result, lf_byte_list_view(&tail));
	lf_byte_list_put(s.arena, &result, picture);

	if (s.arena->failed)
	{
		status = lf_fail(error, lf_arena_status(s.arena), "out of memory");
	}
	else
	{
		status = lf_encode_write(out, lf_byte_list_view(&result), error);
	}
	lf_scratch_end(&s);
	return status;
}

/* A real of Adobe's hdrgm text, with leading spaces and pluses skipped, as the reader has always skipped them; finite
   only. */
static bool parse_double(dd_string text, double* out)
{
	while (text.len != 0 && (text.p[0] == ' ' || text.p[0] == '+'))
	{
		text = lf_string_sub(text, 1, text.len - 1);
	}
	return lf_photo_parse_real(text, out) && isfinite(*out);
}

/* One of Adobe's hdrgm values, for each channel: one value said for all three, or a sequence of three. The fallback
   stands where the value is absent, when there is one. */
static bool hdrgm_values(lf_xmp_meta* meta, const char* name, bool has_fallback, double fallback, double out[3])
{
	const dd_string schema = LF_JPEG_HDRGM_NS;
	const dd_string path = dd_string_cstr(name);
	dd_string text = dd_string_make(NULL, 0);
	lf_xmp_option options = 0;
	int32_t i;

	if (!lf_xmp_get_property(meta, schema, path, &text, &options))
	{
		if (!has_fallback)
		{
			return false;
		}
		out[0] = fallback;
		out[1] = fallback;
		out[2] = fallback;
		return true;
	}

	if (!lf_xmp_is_array(options))
	{
		double v = 0;
		if (!parse_double(text, &v))
		{
			return false;
		}
		out[0] = v;
		out[1] = v;
		out[2] = v;
		return true;
	}

	if (lf_xmp_count_array_items(meta, schema, path) != 3)
	{
		return false;
	}
	for (i = 0; i < 3; ++i)
	{
		if (!lf_xmp_get_array_item(meta, schema, path, i + 1, &text, NULL))
		{
			return false;
		}
		if (!parse_double(text, &out[i]))
		{
			return false;
		}
	}
	return true;
}

/* Adobe's hdrgm values as a gain map's own XMP states them, which Ultra HDR writes too: log2 gains, each value's gamma,
   the offsets, and the renditions' headrooms as HDR capacities. False where the base rendition is HDR, or scratch
   cannot hold the packet: the packet is parsed in scratch, whose space is given back but whose refusal is kept, for the
   caller - a scan, mid-way - to report. */
static bool read_hdrgm(dd_string packet, dd_arena* scratch, lf_gain_map_metadata* out)
{
	const dd_string hdrgm = LF_JPEG_HDRGM_NS;
	const dd_allocator packet_memory = lf_arena_allocator(scratch);
	dd_arena_mark mark;
	lf_xmp_meta* meta = NULL;
	dd_string base_is_hdr = dd_string_make(NULL, 0);
	double gain_min[3];
	double gain_max[3];
	double gamma[3];
	double offset_sdr[3];
	double offset_hdr[3];
	double capacity_min[3];
	double capacity_max[3];
	lf_gain_map_metadata m;
	bool ok;
	int32_t c;

	/* A scratch that has refused already is left as it is, for its owner to see. */
	if (scratch->failed)
	{
		return false;
	}
	mark = dd_arena_save(scratch);
	if (lf_xmp_meta_create(&packet_memory, &meta) != DD_OK)
	{
		lf_arena_restore_keeping(scratch, mark);
		return false;
	}
	(void)lf_xmp_register_namespace(meta, hdrgm, (dd_string)DD_STR("hdrgm"));
	(void)lf_xmp_meta_parse(meta, packet);

	if (lf_xmp_get_property(meta, hdrgm, (dd_string)DD_STR("BaseRenditionIsHDR"), &base_is_hdr, NULL) &&
	    (dd_string_eq(base_is_hdr, (dd_string)DD_STR("True")) || dd_string_eq(base_is_hdr, (dd_string)DD_STR("true"))))
	{
		lf_xmp_meta_destroy(meta, &packet_memory);
		lf_arena_restore_keeping(scratch, mark);
		return false;
	}

	ok = hdrgm_values(meta, "GainMapMin", true, 0.0, gain_min) &&
	     hdrgm_values(meta, "GainMapMax", false, 0.0, gain_max) && hdrgm_values(meta, "Gamma", true, 1.0, gamma) &&
	     hdrgm_values(meta, "OffsetSDR", true, 1.0 / 64, offset_sdr) &&
	     hdrgm_values(meta, "OffsetHDR", true, 1.0 / 64, offset_hdr) &&
	     hdrgm_values(meta, "HDRCapacityMin", true, 0.0, capacity_min) &&
	     hdrgm_values(meta, "HDRCapacityMax", false, 0.0, capacity_max);
	lf_xmp_meta_destroy(meta, &packet_memory);
	lf_arena_restore_keeping(scratch, mark);
	if (!ok)
	{
		return false;
	}

	for (c = 0; c < 3; ++c)
	{
		if (!(gamma[c] > 0.0))
		{
			return false;
		}
	}

	m = lf_gain_map_metadata_default();
	for (c = 0; c < 3; ++c)
	{
		m.gain_min[c] = gain_min[c];
		m.gain_max[c] = gain_max[c];
		m.gamma[c] = gamma[c];
		m.base_offset[c] = offset_sdr[c];
		m.alternate_offset[c] = offset_hdr[c];
	}
	m.base_headroom = lf_max_d(capacity_min[0], 0.0);
	m.alternate_headroom = lf_max_d(capacity_max[0], 0.0);
	*out = m;
	return true;
}

static void set_hdrgm_number(lf_xmp_meta* meta, const char* name, double v)
{
	char text[64];
	const size_t n = format_double(v, text, sizeof text);
	(void)lf_xmp_set_property(meta, LF_JPEG_HDRGM_NS, dd_string_cstr(name), lf_string_make((const uint8_t*)text, n), 0);
}

/* One value for all three channels where they agree, else a sequence of three. */
static void put_hdrgm_channels(lf_xmp_meta* meta, const char* name, const double v[3])
{
	int32_t c;

	if (v[0] == v[1] && v[1] == v[2])
	{
		set_hdrgm_number(meta, name, v[0]);
		return;
	}

	for (c = 0; c < 3; ++c)
	{
		char text[64];
		const size_t n = format_double(v[c], text, sizeof text);
		(void)lf_xmp_append_array_item(meta, LF_JPEG_HDRGM_NS, dd_string_cstr(name), LF_XMP_ARRAY_IS_ORDERED,
		                               lf_string_make((const uint8_t*)text, n), 0);
	}
}

/* A gain map's own XMP in Adobe's scheme, as Ultra HDR writes it, in arena, where the packet is made too; empty when it
   cannot be written. */
static dd_string write_hdrgm(const lf_gain_map_metadata* m, dd_arena* arena)
{
	const dd_string hdrgm = LF_JPEG_HDRGM_NS;
	const dd_allocator packet_memory = lf_arena_allocator(arena);
	lf_xmp_meta* meta = NULL;
	lf_xmp_serialize_options compact;
	dd_error error;
	dd_string result = dd_string_make(NULL, 0);

	if (lf_xmp_meta_create(&packet_memory, &meta) != DD_OK)
	{
		return result;
	}
	(void)lf_xmp_register_namespace(meta, hdrgm, (dd_string)DD_STR("hdrgm"));

	(void)lf_xmp_set_property(meta, hdrgm, (dd_string)DD_STR("Version"), (dd_string)DD_STR("1.0"), 0);
	put_hdrgm_channels(meta, "GainMapMin", m->gain_min);
	put_hdrgm_channels(meta, "GainMapMax", m->gain_max);
	put_hdrgm_channels(meta, "Gamma", m->gamma);
	put_hdrgm_channels(meta, "OffsetSDR", m->base_offset);
	put_hdrgm_channels(meta, "OffsetHDR", m->alternate_offset);
	set_hdrgm_number(meta, "HDRCapacityMin", m->base_headroom);
	set_hdrgm_number(meta, "HDRCapacityMax", m->alternate_headroom);
	(void)lf_xmp_set_property(meta, hdrgm, (dd_string)DD_STR("BaseRenditionIsHDR"), (dd_string)DD_STR("False"), 0);

	memset(&compact, 0, sizeof compact);
	compact.use_compact_format = true;
	compact.omit_all_formatting = true;
	compact.read_only_packet = true;
	if (!lf_toolkit_serialize(meta, &compact, arena, &result, &error))
	{
		result = dd_string_make(NULL, 0);
	}

	lf_xmp_meta_destroy(meta, &packet_memory);
	return result;
}

/* The first ISO 21496-1 segment of a gain map that reads, and the first of Adobe's hdrgm packets that does. */
typedef struct iso_metadata_capture
{
	bool found;
	lf_gain_map_metadata metadata;
} iso_metadata_capture;

static bool visit_iso_metadata(void* ctx, const jpeg_segment* s)
{
	iso_metadata_capture* capture = (iso_metadata_capture*)ctx;

	if (s->marker == LF_JPEG_APP2 && begins(s->payload, LF_ISO_GAIN_MAP_IDENTIFIER, LF_ISO_GAIN_MAP_IDENTIFIER_BYTES) &&
	    !lf_is_iso_version_segment(s->payload))
	{
		if (lf_read_gain_map_metadata(lf_view_u8_from(s->payload, LF_ISO_GAIN_MAP_IDENTIFIER_BYTES),
		                              &capture->metadata))
		{
			capture->found = true;
			return false;
		}
	}
	return true;
}

typedef struct hdrgm_metadata_capture
{
	dd_arena* scratch;
	bool found;
	lf_gain_map_metadata metadata;
} hdrgm_metadata_capture;

static bool visit_hdrgm_metadata(void* ctx, const jpeg_segment* s)
{
	hdrgm_metadata_capture* capture = (hdrgm_metadata_capture*)ctx;
	dd_string packet;

	if (s->marker != LF_JPEG_APP1 || !begins(s->payload, LF_JPEG_XMP_IDENTIFIER, LF_JPEG_XMP_IDENTIFIER_BYTES))
	{
		return true;
	}

	packet = text_of(lf_view_u8_from(s->payload, LF_JPEG_XMP_IDENTIFIER_BYTES));
	if (!contains(packet, LF_JPEG_HDRGM_NS))
	{
		return true;
	}

	if (read_hdrgm(packet, capture->scratch, &capture->metadata))
	{
		capture->found = true;
		return false;
	}
	return true;
}

bool lf_read_jpeg_gain_map_metadata(dd_view_u8 gain_map, dd_arena* scratch, lf_gain_map_metadata* out)
{
	iso_metadata_capture iso;
	hdrgm_metadata_capture xmp;
	size_t scan = 0;

	memset(&iso, 0, sizeof iso);
	memset(&xmp, 0, sizeof xmp);
	xmp.scratch = scratch;

	(void)walk_header(gain_map, visit_iso_metadata, &iso, &scan);
	if (iso.found)
	{
		*out = iso.metadata;
		return true;
	}

	(void)walk_header(gain_map, visit_hdrgm_metadata, &xmp, &scan);
	if (xmp.found)
	{
		*out = xmp.metadata;
		return true;
	}
	return false;
}

/* The state of marking: the output, the segments it adds and the header it has written. */
typedef struct mark_pass
{
	dd_arena* arena;
	lf_byte_list* out;
	dd_view_u8 xmp;
	dd_view_u8 iso_segment;
	bool marked;
} mark_pass;

static bool visit_mark(void* ctx, const jpeg_segment* s)
{
	mark_pass* p = (mark_pass*)ctx;
	const bool jfif = s->marker == LF_JPEG_APP0 && begins(s->payload, "JFIF", 5);

	/* After the SOI and a JFIF APP0, as Ultra HDR lays a gain map out; whatever said how to apply it before goes. */
	if (!p->marked && !jfif)
	{
		put_segment(p->arena, p->out, LF_JPEG_APP1, p->xmp);
		put_segment(p->arena, p->out, LF_JPEG_APP2, p->iso_segment);
		p->marked = true;
	}

	if ((s->marker == LF_JPEG_APP1 && begins(s->payload, LF_JPEG_XMP_IDENTIFIER, LF_JPEG_XMP_IDENTIFIER_BYTES)) ||
	    (s->marker == LF_JPEG_APP2 && begins(s->payload, LF_ISO_GAIN_MAP_IDENTIFIER, LF_ISO_GAIN_MAP_IDENTIFIER_BYTES)))
	{
		return true;
	}

	put_segment(p->arena, p->out, s->marker, s->payload);
	return true;
}

/* A segment's payload, its identifier then the bytes: in arena; empty when the arena refuses. */
static dd_view_u8 identified(dd_arena* arena, const char* identifier, size_t identifier_bytes, dd_view_u8 body)
{
	dd_view_u8 none = {NULL, 0};
	dd_slice_u8 joined = dd_arena_bytes(arena, identifier_bytes + body.len);

	if (joined.p == NULL)
	{
		return none;
	}
	memcpy(joined.p, identifier, identifier_bytes);
	if (body.len != 0)
	{
		memcpy(joined.p + identifier_bytes, body.p, body.len);
	}
	return lf_slice_u8_view(joined);
}

dd_status lf_mark_jpeg_gain_map(dd_view_u8 gain_map, const lf_gain_map_metadata* metadata, const dd_allocator* alloc,
                                dd_arena* scratch, const dd_file_writer* out, dd_error* error)
{
	lf_scratch s;
	lf_byte_list result = {NULL, 0, 0};
	uint8_t iso[LF_GAIN_MAP_METADATA_MAX];
	size_t iso_len = 0;
	dd_string packet;
	dd_view_u8 xmp;
	dd_view_u8 iso_segment;
	mark_pass pass;
	size_t end;
	size_t scan = 0;
	dd_status status;

	if (out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a writer is required");
	}
	end = lf_jpeg_end(gain_map);
	if (end == 0 || !walk_header(gain_map, no_visit, NULL, &scan) || scan >= end)
	{
		return lf_fail(error, DD_MALFORMED, "the gain map is not a well-formed JPEG");
	}
	if (metadata == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the gain map's metadata is required");
	}

	status = lf_write_gain_map_metadata(metadata, lf_slice_u8_make(iso, sizeof iso), &iso_len, error);
	if (status != DD_OK)
	{
		return status;
	}

	lf_scratch_begin(&s, scratch, alloc);
	iso_segment = identified(s.arena, LF_ISO_GAIN_MAP_IDENTIFIER, LF_ISO_GAIN_MAP_IDENTIFIER_BYTES,
	                         lf_view_u8_make(iso, iso_len));
	packet = write_hdrgm(metadata, s.arena);
	if (s.arena->failed)
	{
		status = lf_fail(error, lf_arena_status(s.arena), "out of memory");
		lf_scratch_end(&s);
		return status;
	}
	if (packet.len == 0)
	{
		lf_scratch_end(&s);
		return lf_fail(error, DD_INVALID_ARGUMENT, "the gain map's metadata cannot be written as Adobe's hdrgm");
	}
	if (packet.len + LF_JPEG_XMP_IDENTIFIER_BYTES > LF_JPEG_MAX_SEGMENT_PAYLOAD)
	{
		lf_scratch_end(&s);
		return lf_fail(error, DD_TOO_LARGE, "the gain map's metadata is too large for a JPEG segment");
	}
	xmp = identified(s.arena, LF_JPEG_XMP_IDENTIFIER, LF_JPEG_XMP_IDENTIFIER_BYTES, dd_string_bytes(packet));

	lf_byte_list_put_u8(s.arena, &result, 0xFF);
	lf_byte_list_put_u8(s.arena, &result, LF_JPEG_SOI);

	memset(&pass, 0, sizeof pass);
	pass.arena = s.arena;
	pass.out = &result;
	pass.xmp = xmp;
	pass.iso_segment = iso_segment;
	(void)walk_header(gain_map, visit_mark, &pass, &scan);
	if (!pass.marked)
	{
		put_segment(s.arena, &result, LF_JPEG_APP1, xmp);
		put_segment(s.arena, &result, LF_JPEG_APP2, iso_segment);
	}
	lf_byte_list_put(s.arena, &result, lf_view_u8_sub(gain_map, scan, end - scan));

	if (s.arena->failed)
	{
		status = lf_fail(error, lf_arena_status(s.arena), "out of memory");
	}
	else
	{
		status = lf_encode_write(out, lf_byte_list_view(&result), error);
	}
	lf_scratch_end(&s);
	return status;
}
