// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing photo metadata: the TIFF directory editor, which patches a value where it fits and appends what does
// not without moving anything; IPTC written as UTF-8 and walked as the reader walks it; and JPEG, TIFF, WebP and PSD
// files updated through a plan, read back through the scanner, with their multi-picture indexes and gain map signals
// kept true, patches that read whole however they are interrupted, and every edit a photo keeps outside its packet held
// to the round trip. Needs no codec.

#include "gain_map_internal.h"
#include "legacy.h"
#include "lf_base.h"
#include "lf_file.h"
#include "lf_test_support.h"

#include "libfiles/encode.h"
#include "libfiles/exif.h"
#include "libfiles/iptc.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <string.h>

static const dd_string hdrgm_ns = DD_STR("http://ns.adobe.com/hdr-gain-map/1.0/");
static const dd_string container_ns = DD_STR("http://ns.google.com/photos/1.0/container/");
static const dd_string item_ns = DD_STR("http://ns.google.com/photos/1.0/container/item/");
static const char iso_identifier[] = "urn:iso:std:iso:ts:21496:-1";

enum
{
	TAG_DESCRIPTION = 0x010E,
	TAG_ORIENTATION = 0x0112,
	TAG_RATING = 0x4746,
	TAG_RATING_PERCENT = 0x4749,
	TAG_COPYRIGHT = 0x8298,
	TAG_EXIF_POINTER = 0x8769,
	TAG_GPS_POINTER = 0x8825,
	TAG_DATE_ORIGINAL = 0x9003,
	TAG_USER_COMMENT = 0x9286,
	TAG_XP_TITLE = 0x9C9B,
	TAG_XP_COMMENT = 0x9C9C,
	TAG_XP_KEYWORDS = 0x9C9E,
	TAG_XP_SUBJECT = 0x9C9F,
	TAG_GPS_LATITUDE_REF = 0x0001,
	TAG_GPS_LATITUDE = 0x0002,
	TAG_GPS_LONGITUDE_REF = 0x0003,
	TAG_GPS_LONGITUDE = 0x0004
};

/* ---- TIFF streams, read as plainly as a test can
   ------------------------------------------------------------------ */

static uint32_t le16_at(dd_view_u8 b, uint64_t at)
{
	return at + 2 <= b.len ? lf_load_le16(b.p + at) : 0;
}

static uint32_t le32_at(dd_view_u8 b, uint64_t at)
{
	return at + 4 <= b.len ? lf_load_le32(b.p + at) : 0;
}

/* A little-endian stream's value for a tag, from IFD0 or from the directory a pointer tag names; false where it has
   none. */
static bool tiff_value(dd_view_u8 t, uint32_t tag, uint32_t via, dd_view_u8* out)
{
	uint64_t ifd = le32_at(t, 4);
	uint32_t count;
	uint32_t i;

	if (via != 0)
	{
		dd_view_u8 pointer;

		if (!tiff_value(t, via, 0, &pointer))
		{
			return false;
		}
		ifd = le32_at(pointer, 0);
	}
	count = le16_at(t, ifd);
	for (i = 0; i < count; ++i)
	{
		const uint64_t e = ifd + 2 + 12 * (uint64_t)i;
		uint32_t type;
		uint64_t unit;
		uint64_t size;
		uint64_t at;

		if (le16_at(t, e) != tag)
		{
			continue;
		}
		type = le16_at(t, e + 2);
		unit = type == 3 ? 2u : type == 4 ? 4u : type == 5 ? 8u : 1u;
		size = unit * le32_at(t, e + 4);
		at = size <= 4 ? e + 8 : le32_at(t, e + 8);
		if (at + size > t.len)
		{
			return false;
		}
		*out = dd_view_u8_make(t.p + at, (size_t)size);
		return true;
	}
	return false;
}

static bool tiff_has(dd_view_u8 t, uint32_t tag, uint32_t via)
{
	dd_view_u8 v;

	return tiff_value(t, tag, via, &v);
}

/* The value's bytes; empty where there is none. */
static dd_view_u8 tiff_bytes(dd_view_u8 t, uint32_t tag, uint32_t via)
{
	dd_view_u8 v = dd_view_u8_make(NULL, 0);

	(void)tiff_value(t, tag, via, &v);
	return v;
}

/* The value as text, its terminating NUL taken off; "(absent)" where there is none. */
static dd_string tiff_ascii(dd_view_u8 t, uint32_t tag, uint32_t via)
{
	dd_view_u8 v;

	if (!tiff_value(t, tag, via, &v))
	{
		return dd_string_cstr("(absent)");
	}
	if (v.len != 0 && v.p[v.len - 1] == 0)
	{
		v.len -= 1;
	}
	return dd_string_of_bytes(v);
}

/* The value as a reader that stops at a NUL takes it. */
static dd_string tiff_c_string(dd_view_u8 t, uint32_t tag, uint32_t via)
{
	dd_view_u8 v;
	size_t n = 0;

	if (!tiff_value(t, tag, via, &v))
	{
		return dd_string_cstr("(absent)");
	}
	while (n < v.len && v.p[n] != 0)
	{
		n += 1;
	}
	return dd_string_make(v.p, n);
}

/* A little-endian number at a place in the value; UINT32_MAX where the value is absent. */
static uint32_t tiff_le16(dd_view_u8 t, uint32_t tag, uint32_t via)
{
	dd_view_u8 v;

	return tiff_value(t, tag, via, &v) && v.len >= 2 ? lf_load_le16(v.p) : UINT32_MAX;
}

static uint32_t tiff_le32_at(dd_view_u8 t, uint32_t tag, uint32_t via, size_t at)
{
	dd_view_u8 v;

	return tiff_value(t, tag, via, &v) && at + 4 <= v.len ? lf_load_le32(v.p + at) : UINT32_MAX;
}

/* ---- Files to update
   ---------------------------------------------------------------------------------------------- */

/* A little-endian TIFF stream: IFD0 with an orientation, a rating, a long description and a pointer to an Exif
   directory holding DateTimeOriginal, then IFD1. */
static dd_view_u8 make_tiff_stream(void)
{
	const uint32_t description_at = 8 + 2 + 4 * 12 + 4;
	const uint32_t exif_at = description_at + 24;
	const uint32_t date_at = exif_at + 2 + 12 + 4;
	lft_buf t = lft_builder();

	lft_put_text(&t, "II");
	lft_put_le16(&t, 42);
	lft_put_le32(&t, 8);
	lft_put_le16(&t, 4);
	lft_put(&t, lft_cat(4, lft_le16(TAG_DESCRIPTION), lft_le16(2), lft_le32(24), lft_le32(description_at)));
	lft_put(&t, lft_cat(5, lft_le16(TAG_ORIENTATION), lft_le16(3), lft_le32(1), lft_le16(6), lft_le16(0)));
	lft_put(&t, lft_cat(5, lft_le16(TAG_RATING), lft_le16(3), lft_le32(1), lft_le16(1), lft_le16(0)));
	lft_put(&t, lft_cat(4, lft_le16(TAG_EXIF_POINTER), lft_le16(4), lft_le32(1), lft_le32(exif_at)));
	lft_put_le32(&t, 0);
	lft_put(&t, lft_lit("a description of 23 ch\0\0", 24));
	lft_put_le16(&t, 1);
	lft_put(&t, lft_cat(4, lft_le16(TAG_DATE_ORIGINAL), lft_le16(2), lft_le32(20), lft_le32(date_at)));
	lft_put_le32(&t, 0);
	lft_put(&t, lft_lit("2001:02:03 04:05:06\0", 20));
	lft_put_zeros(&t, 4);
	return lft_buf_view(&t);
}

/* A TIFF file: IFD0 with the image's size, its strip and a 24-byte description out of line, then the strip at 86. */
static dd_view_u8 make_tiff_file(void)
{
	const uint32_t description_at = 8 + 2 + 4 * 12 + 4;
	const uint32_t strip_at = description_at + 24;
	lft_buf t = lft_builder();

	lft_put_text(&t, "II");
	lft_put_le16(&t, 42);
	lft_put_le32(&t, 8);
	lft_put_le16(&t, 4);
	lft_put(&t, lft_cat(5, lft_le16(0x0100), lft_le16(3), lft_le32(1), lft_le16(64), lft_le16(0)));
	lft_put(&t, lft_cat(5, lft_le16(0x0101), lft_le16(3), lft_le32(1), lft_le16(32), lft_le16(0)));
	lft_put(&t, lft_cat(4, lft_le16(TAG_DESCRIPTION), lft_le16(2), lft_le32(24), lft_le32(description_at)));
	lft_put(&t, lft_cat(4, lft_le16(0x0111), lft_le16(4), lft_le32(1), lft_le32(strip_at)));
	lft_put_le32(&t, 0);
	lft_put(&t, lft_lit("a description of 23 ch\0\0", 24));
	lft_put(&t, lft_fill(100, 0x55));
	return lft_buf_view(&t);
}

static void put_segment(lft_buf* b, uint32_t marker, dd_view_u8 payload)
{
	lft_put_u8(b, 0xFF);
	lft_put_u8(b, marker);
	lft_put_be16(b, (uint32_t)(payload.len + 2));
	lft_put(b, payload);
}

/* A JPEG of 30 by 20 pixels, with its application segments, then a frame, a scan and sixteen bytes of data. */
static dd_view_u8 jpeg_around(dd_view_u8 applications)
{
	lft_buf j = lft_builder();

	lft_put(&j, lft_u8s(2, 0xFF, 0xD8));
	put_segment(&j, 0xE0, lft_cat(2, lft_lit("JFIF\0", 5), lft_zeros(9)));
	lft_put(&j, applications);
	put_segment(&j, 0xC0, lft_u8s(9, 8, 0, 20, 0, 30, 1, 1, 0x11, 0));
	put_segment(&j, 0xDA, lft_u8s(6, 1, 0, 0, 0, 0, 0));
	lft_put_zeros(&j, 16);
	lft_put(&j, lft_u8s(2, 0xFF, 0xD9));
	return lft_buf_view(&j);
}

/* The JPEG with the TIFF stream as its EXIF. */
static dd_view_u8 jpeg_with(dd_view_u8 tiff)
{
	lft_buf exif = lft_builder();

	put_segment(&exif, 0xE1, lft_cat(2, lft_lit("Exif\0\0", 6), tiff));
	return jpeg_around(lft_buf_view(&exif));
}

static dd_view_u8 make_jpeg(bool with_exif)
{
	return with_exif ? jpeg_with(make_tiff_stream()) : jpeg_around(dd_view_u8_make(NULL, 0));
}

/* A PSD of 4 by 4 pixels with its image resources. */
static dd_view_u8 psd_with(dd_view_u8 resources)
{
	lft_buf p = lft_builder();

	lft_put_text(&p, "8BPS");
	lft_put_be16(&p, 1);
	lft_put_zeros(&p, 6);
	lft_put_be16(&p, 3);
	lft_put_be32(&p, 4);
	lft_put_be32(&p, 4);
	lft_put_be16(&p, 8);
	lft_put_be16(&p, 3);
	lft_put_be32(&p, 0);
	lft_put_be32(&p, (uint32_t)resources.len);
	lft_put(&p, resources);
	lft_put_be32(&p, 0);
	lft_put_be16(&p, 0);
	lft_put_zeros(&p, 48);
	return lft_buf_view(&p);
}

/* A PSD whose resources hold one thing, a 2-byte resource 0x03ED. */
static dd_view_u8 make_psd(void)
{
	return psd_with(lft_cat(5, lft_str("8BIM"), lft_be16(0x03ED), lft_u8s(2, 0, 0), lft_be32(2), lft_str("rs")));
}

/* ---- Updates
   ------------------------------------------------------------------------------------------------------ */

/* An update that writes the packet and sets no legacy field: the caller sets the fields it means. */
static lf_metadata_update packet_update(const lf_xmp_meta* packet)
{
	lf_metadata_update u;

	memset(&u, 0, sizeof u);
	u.xmp = packet;
	return u;
}

/* A packet holding a rating alone. */
static lf_xmp_meta* rated(dd_test* t, int32_t stars)
{
	lf_xmp_meta* meta = lft_xmp(t);

	if (meta != NULL)
	{
		(void)lf_xmp_set_property_int(meta, LF_XMP_NS_XMP, (dd_string)DD_STR("Rating"), stars, 0);
	}
	return meta;
}

/* The plan of an update to a file, its replacements in the test's arena. */
static lf_write_plan plan_of(dd_test* t, dd_view_u8 file, const lf_metadata_update* u)
{
	lf_write_plan plan;

	memset(&plan, 0, sizeof plan);
	/* A refusal is the plan's: lf_write_plan_ok reads it. */
	(void)lf_plan_update(lft_reader(file), u, t->alloc, lft_scratch(), lft_arena(), &plan, NULL);
	return plan;
}

/* The file as an update leaves it, written in one pass; empty where the plan was refused. */
static dd_view_u8 update(dd_test* t, dd_view_u8 file, const lf_metadata_update* u, lf_write_plan* plan_out)
{
	const lf_write_plan plan = plan_of(t, file, u);
	dd_memory_file out;
	dd_file_writer writer;

	dd_memory_file_growable(&out, lft_arena());
	writer = dd_memory_file_writer(&out);
	if (lf_write_plan_ok(&plan))
	{
		DD_EXPECT_OK(t, lf_write_updated(lft_reader(file), &plan, t->alloc, lft_scratch(), &writer, NULL));
	}
	if (plan_out != NULL)
	{
		*plan_out = plan;
	}
	return dd_memory_file_bytes(&out);
}

static void set_text(bool* has, dd_string* field, const char* text)
{
	*has = true;
	*field = dd_string_cstr(text);
}

static void set_number(bool* has, int32_t* field, int32_t value)
{
	*has = true;
	*field = value;
}

/* ---- Reading back
   ------------------------------------------------------------------------------------------------- */

static const lf_scan_parts* scan_bytes(dd_test* t, dd_view_u8 file)
{
	return lft_scan_pack(t, file, NULL);
}

static bool scanned_whole(const lf_scan_parts* s)
{
	return s != NULL && (s->record.flags & LF_SCAN_SUCCESS) != 0;
}

static dd_view_u8 part_of(const lf_scan_parts* s, lf_part part)
{
	return s != NULL ? lf_scan_parts_bytes(s, part) : dd_view_u8_make(NULL, 0);
}

/* The EXIF stream, and the packet, a file's scan holds. */
static dd_view_u8 exif_of(dd_test* t, dd_view_u8 file)
{
	return part_of(scan_bytes(t, file), LF_PART_EXIF);
}

static dd_view_u8 packet_of(dd_test* t, dd_view_u8 file)
{
	return part_of(scan_bytes(t, file), LF_PART_XMP);
}

/* The EXIF a stream reads as, packed in the test's arena; null, the test failed, where it cannot be read. */
static const lf_exif_metadata* read_exif(dd_test* t, dd_view_u8 tiff)
{
	dd_pack pack = lft_pack();
	const lf_exif_metadata* out = NULL;

	return DD_EXPECT_OK(t, lf_read_exif(tiff, lft_scratch(), &pack, &out, NULL)) ? out : NULL;
}

/* A text field of the EXIF a stream reads as. */
static dd_string exif_text(dd_test* t, dd_view_u8 tiff, dd_ref (*field)(const lf_exif_data* d))
{
	const lf_exif_metadata* exif = read_exif(t, tiff);

	return exif != NULL ? lft_block_text(&exif->block, field(&exif->data)) : dd_string_make(NULL, 0);
}

static dd_ref comment_of(const lf_exif_data* d)
{
	return d->comment;
}

static dd_ref title_of(const lf_exif_data* d)
{
	return d->title;
}

static dd_ref windows_subject_of(const lf_exif_data* d)
{
	return d->windows_subject;
}

/* A record 2 dataset's value; "(absent)" where the block has none. */
static dd_string iptc_value(dd_view_u8 iptc, uint32_t number)
{
	lf_iptc_dataset_list datasets;
	size_t i;

	memset(&datasets, 0, sizeof datasets);
	(void)lf_parse_iptc(iptc, lft_arena(), &datasets);
	for (i = 0; i < datasets.len; ++i)
	{
		if (datasets.p[i].record == 2 && datasets.p[i].number == number)
		{
			return dd_string_of_bytes(datasets.p[i].data);
		}
	}
	return dd_string_cstr("(absent)");
}

/* A Windows XP tag's value: the text as UTF-16LE with its terminator. */
static dd_view_u8 xp(const char* text)
{
	return lft_cat(2, lft_utf16le(text), lft_zeros(2));
}

/* The JPEG with the gain map attached after it, as the library signals it. */
static dd_view_u8 attach_gain_map(dd_test* t, dd_view_u8 primary, dd_view_u8 gain_map)
{
	dd_memory_file out;
	dd_file_writer writer;

	dd_memory_file_growable(&out, lft_arena());
	writer = dd_memory_file_writer(&out);
	DD_EXPECT_OK(t, lf_attach_jpeg_gain_map(primary, gain_map, t->alloc, lft_scratch(), &writer, NULL));
	return dd_memory_file_bytes(&out);
}

static const char* cstr_of(dd_string s)
{
	lft_buf b = lft_builder();

	lft_put(&b, dd_string_bytes(s));
	lft_put_u8(&b, 0);
	return b.p != NULL ? (const char*)b.p : "";
}

/* What an Ultra HDR primary's XMP says of a gain map of length bytes, as a segment's payload and as a packet. */
static dd_view_u8 primary_app1(size_t length)
{
	return lft_xmp_app1(cstr_of(lft_ultra_hdr_primary_description(length)));
}

static lf_xmp_meta* primary_packet(dd_test* t, size_t length)
{
	return lft_xmp_parsed(t, dd_string_of_bytes(lft_xmp_packet_of(cstr_of(lft_ultra_hdr_primary_description(length)))));
}

/* The JPEG of one segment, with the builders' fill. */
static dd_view_u8 jpeg_of_one(uint32_t marker, dd_view_u8 payload, uint32_t fill)
{
	lft_segment s;

	s.marker = marker;
	s.payload = payload;
	return lft_jpeg_of(&s, 1, fill);
}

/* The length of the gain map a Container directory gives, with the packet's own prefixes. */
static dd_string gain_map_length(lf_xmp_meta* meta)
{
	dd_string value = dd_string_make(NULL, 0);
	dd_string container;
	dd_string item;

	if (meta == NULL)
	{
		return value;
	}
	container = lf_xmp_register_namespace(meta, container_ns, (dd_string)DD_STR("Container"));
	item = lf_xmp_register_namespace(meta, item_ns, (dd_string)DD_STR("Item"));
	(void)lf_xmp_get_property(meta, container_ns,
	                          lft_concat(5, (dd_string)DD_STR("Directory[2]/"), container, (dd_string)DD_STR("Item/"),
	                                     item, (dd_string)DD_STR("Length")),
	                          &value, NULL);
	return value;
}

/* The multi-picture index a JPEG's header holds: its entries in the test's arena, and where it lies. */
typedef struct mpf_found
{
	uint64_t index_at;
	lf_mpf_index index;
	bool found;
} mpf_found;

static mpf_found mpf_entries(dd_view_u8 jpeg)
{
	mpf_found out;
	size_t at;

	memset(&out, 0, sizeof out);
	for (at = 0; at + 8 <= jpeg.len; ++at)
	{
		size_t length;

		if (jpeg.p[at] != 0xFF || jpeg.p[at + 1] != 0xE2 || memcmp(jpeg.p + at + 4, "MPF\0", 4) != 0)
		{
			continue;
		}
		length = (size_t)jpeg.p[at + 2] << 8 | jpeg.p[at + 3];
		if (length < 6 || at + 8 + length - 6 > jpeg.len)
		{
			continue;
		}
		out.index_at = at + 8;
		if (lf_read_mpf_index(dd_view_u8_make(jpeg.p + at + 8, length - 6), lft_arena(), &out.index))
		{
			out.found = true;
			return out;
		}
	}
	return out;
}

/* How often the bytes occur in the file. */
static uint64_t count_of(dd_view_u8 file, dd_view_u8 needle)
{
	uint64_t n = 0;
	size_t at;

	for (at = 0; needle.len != 0 && at + needle.len <= file.len; ++at)
	{
		if (memcmp(file.p + at, needle.p, needle.len) == 0)
		{
			n += 1;
		}
	}
	return n;
}

/* The bytes the plan's replacements write. */
static uint64_t replaced_bytes(const lf_write_plan* plan)
{
	uint64_t written = 0;
	size_t i;

	for (i = 0; i < plan->replacements.len; ++i)
	{
		written += plan->replacements.p[i].data.len;
	}
	return written;
}

/* ---- The TIFF directory editor
   ------------------------------------------------------------------------------------ */

/* A stream opened for editing, in the test's arena. */
typedef struct stream_edit
{
	dd_view_u8 stream;
	lf_file source;
	lf_tiff_editor editor;
} stream_edit;

static bool stream_edit_open(dd_test* t, stream_edit* e, dd_view_u8 stream)
{
	memset(e, 0, sizeof *e);
	e->stream = stream;
	lf_file_init_memory(&e->source, stream);
	return DD_EXPECT(t, lf_tiff_editor_open(&e->editor, &e->source, lft_arena()));
}

/* The stream as the edits leave it; in_place, when given, says whether every change kept its length. */
static dd_view_u8 stream_edit_apply(stream_edit* e, bool* in_place)
{
	const lf_replacement_list changes = lf_tiff_editor_changes(&e->editor, e->stream.len, lft_arena());
	size_t i;

	if (in_place != NULL)
	{
		*in_place = true;
		for (i = 0; i < changes.len; ++i)
		{
			*in_place = *in_place && changes.p[i].length == changes.p[i].data.len;
		}
	}
	return lf_apply_changes(e->stream, changes, lft_arena());
}

static void set_ascii(stream_edit* e, lf_tiff_directory d, uint16_t tag, const char* text)
{
	lf_tiff_editor_set_ascii(&e->editor, d, tag, dd_string_cstr(text));
}

static void md5_matches_the_rfc_1321_test_suite(dd_test* t)
{
	static const char* const inputs[4] =
		{"", "abc", "abcdefghijklmnopqrstuvwxyz",
	     "12345678901234567890123456789012345678901234567890123456789012345678901234567890"};
	static const char* const digests[4] = {"d41d8cd98f00b204e9800998ecf8427e", "900150983cd24fb0d6963f7d28e17f72",
	                                       "c3fcd3d76192e4007dfb496cca67e13b", "57edf4a22be3c955ac49da2e2107b67a"};
	static const char hex[] = "0123456789abcdef";
	size_t k;

	for (k = 0; k < 4; ++k)
	{
		uint8_t digest[16];
		uint8_t text[32];
		size_t i;

		lf_md5(dd_string_bytes(dd_string_cstr(inputs[k])), digest);
		for (i = 0; i < 16; ++i)
		{
			text[2 * i] = (uint8_t)hex[digest[i] >> 4];
			text[2 * i + 1] = (uint8_t)hex[digest[i] & 15u];
		}
		DD_EXPECT_STR(t, digests[k], dd_string_make(text, sizeof text));
	}
}

static void tiff_value_that_fits_is_patched_where_it_lies(dd_test* t)
{
	stream_edit e;
	dd_view_u8 stream;
	dd_view_u8 result;
	bool in_place = false;

	lft_begin(t);
	stream = make_tiff_stream();
	if (stream_edit_open(t, &e, stream))
	{
		lf_tiff_editor_set_short(&e.editor, LF_TIFF_DIRECTORY_IFD0, TAG_RATING, 4);
		set_ascii(&e, LF_TIFF_DIRECTORY_IFD0, TAG_DESCRIPTION, "shorter");
		set_ascii(&e, LF_TIFF_DIRECTORY_EXIF, TAG_DATE_ORIGINAL, "2020:01:01 00:00:00");
		result = stream_edit_apply(&e, &in_place);
		DD_EXPECT(t, in_place);
		DD_EXPECT_EQ_U64(t, stream.len, result.len);
		DD_EXPECT_EQ_U64(t, 4, tiff_le16(result, TAG_RATING, 0));
		DD_EXPECT_STR(t, "shorter", tiff_ascii(result, TAG_DESCRIPTION, 0));
		DD_EXPECT_STR(t, "2020:01:01 00:00:00", tiff_ascii(result, TAG_DATE_ORIGINAL, TAG_EXIF_POINTER));
		DD_EXPECT_EQ_U64(t, 6, tiff_le16(result, TAG_ORIENTATION, 0));
	}
	lft_end(t);
}

/* A damaged entry can say its value lies over the header or a directory. A value that fitted was written there,
   destroying the header the file is read by, with nothing else in the edit to object. */
static void tiff_value_said_to_lie_over_the_header_is_appended_rather_than_written_there(dd_test* t)
{
	stream_edit e;
	dd_slice_u8 stream;
	dd_view_u8 result;
	bool in_place = true;

	lft_begin(t);
	stream = lft_dup(make_tiff_stream());
	/* ImageDescription's value said to be at 0. */
	lft_poke_le32(stream, 18, 0);
	if (stream_edit_open(t, &e, lft_view(stream)))
	{
		set_ascii(&e, LF_TIFF_DIRECTORY_IFD0, TAG_DESCRIPTION, "a description of 23 chr");
		result = stream_edit_apply(&e, &in_place);
		DD_EXPECT(t, !in_place);
		if (DD_EXPECT(t, result.len >= 8 && memcmp(result.p, stream.p, 8) == 0))
		{
			DD_EXPECT_STR(t, "a description of 23 chr", tiff_ascii(result, TAG_DESCRIPTION, 0));
			DD_EXPECT_EQ_U64(t, 6, tiff_le16(result, TAG_ORIENTATION, 0));
		}
	}
	lft_end(t);
}

static void tiff_value_that_does_not_fit_is_appended_and_nothing_moves(dd_test* t)
{
	static const char longer[] = "a description far longer than the twenty-four bytes it had";
	stream_edit e;
	dd_view_u8 stream;
	dd_view_u8 result;
	bool in_place = true;

	lft_begin(t);
	stream = make_tiff_stream();
	if (stream_edit_open(t, &e, stream))
	{
		set_ascii(&e, LF_TIFF_DIRECTORY_IFD0, TAG_DESCRIPTION, longer);
		result = stream_edit_apply(&e, &in_place);
		DD_EXPECT(t, !in_place);
		if (DD_EXPECT(t, result.len > stream.len))
		{
			/* IFD0 did not move, and nothing after its entries did. */
			DD_EXPECT(t, memcmp(result.p + 4, stream.p + 4, 4) == 0);
			DD_EXPECT(t, memcmp(result.p + 64, stream.p + 64, stream.len - 64) == 0);
		}
		DD_EXPECT_STR(t, longer, tiff_ascii(result, TAG_DESCRIPTION, 0));
	}
	lft_end(t);
}

static void tiff_directory_that_gains_an_entry_is_appended_and_repointed(dd_test* t)
{
	static const lf_rational position[3] = {{40, 1}, {42, 1}, {51, 1}};
	stream_edit e;
	dd_view_u8 stream;
	dd_view_u8 result;

	lft_begin(t);
	stream = make_tiff_stream();
	if (stream_edit_open(t, &e, stream))
	{
		set_ascii(&e, LF_TIFF_DIRECTORY_IFD0, TAG_COPYRIGHT, "(c) someone");
		lf_tiff_editor_set_rationals(&e.editor, LF_TIFF_DIRECTORY_GPS, TAG_GPS_LATITUDE, position, 3);
		set_ascii(&e, LF_TIFF_DIRECTORY_GPS, TAG_GPS_LATITUDE_REF, "N");
		lf_tiff_editor_remove(&e.editor, LF_TIFF_DIRECTORY_IFD0, TAG_RATING);
		result = stream_edit_apply(&e, NULL);

		/* IFD0 now lies in what was appended; what the stream held stays where it was. */
		DD_EXPECT(t, le32_at(result, 4) >= stream.len);
		DD_EXPECT(t, result.len >= stream.len && memcmp(result.p + 8, stream.p + 8, stream.len - 8) == 0);
		DD_EXPECT_STR(t, "(c) someone", tiff_ascii(result, TAG_COPYRIGHT, 0));
		DD_EXPECT(t, !tiff_has(result, TAG_RATING, 0));
		DD_EXPECT_STR(t, "N", tiff_ascii(result, TAG_GPS_LATITUDE_REF, TAG_GPS_POINTER));
		DD_EXPECT_EQ_U64(t, 51, tiff_le32_at(result, TAG_GPS_LATITUDE, TAG_GPS_POINTER, 16));
		DD_EXPECT_STR(t, "2001:02:03 04:05:06", tiff_ascii(result, TAG_DATE_ORIGINAL, TAG_EXIF_POINTER));
		DD_EXPECT_EQ_U64(t, 6, tiff_le16(result, TAG_ORIENTATION, 0));
	}
	lft_end(t);
}

static void tiff_shorter_binary_value_is_appended_rather_than_left_to_read_as_the_old_length(dd_test* t)
{
	stream_edit e;
	dd_view_u8 stream;
	dd_view_u8 result;
	bool in_place = true;

	lft_begin(t);
	stream = make_tiff_stream();
	/* The 24 bytes of the description, as an undefined value of 20: the old entry would read 24. */
	if (stream_edit_open(t, &e, stream))
	{
		lf_tiff_editor_set(&e.editor, LF_TIFF_DIRECTORY_IFD0, TAG_DESCRIPTION, LF_TIFF_TYPE_UNDEFINED, 20,
		                   lft_fill(20, 'u'));
		result = stream_edit_apply(&e, &in_place);
		DD_EXPECT(t, !in_place);
		if (DD_EXPECT(t, result.len > stream.len))
		{
			DD_EXPECT(t, memcmp(result.p + 62, stream.p + 62, 24) == 0);
		}
		DD_EXPECT_EQ_U64(t, 20, tiff_bytes(result, TAG_DESCRIPTION, 0).len);
	}
	lft_end(t);
}

/* ---- IPTC
   ----------------------------------------------------------------------------------------------------------- */

/* A record 2 dataset as IIM writes it: 0x1C, record, number, a size of two bytes, the data. */
static dd_view_u8 dataset(uint32_t number, dd_view_u8 data)
{
	return lft_cat(3, lft_u8s(3, 0x1C, 2, (int)number), lft_be16((uint32_t)data.len), data);
}

static void iptc_is_written_as_utf8_and_existing_8_bit_text_keeps_its_meaning(dd_test* t)
{
	lf_legacy_edits e;
	lf_photo_legacy out;
	lf_photo_legacy refused;
	lf_iptc_dataset_list datasets;
	dd_view_u8 old;
	uint64_t keywords = 0;
	size_t i;

	lft_begin(t);
	old = lft_cat(4, dataset(0, lft_u8s(2, 0, 4)), dataset(80, lft_lit("Ren\xe9", 4)),
	              dataset(110, lft_lit("O\x92"
	                                   "Brien",
	                                   7)),
	              dataset(25, lft_str("old")));
	memset(&e, 0, sizeof e);
	e.has_keywords = true;
	e.keywords = lft_strings(2, "Z\xc3\xbcrich", "two");
	set_text(&e.has_description, &e.description, "line one\nline two");
	set_text(&e.has_city, &e.city, "Oslo");

	memset(&out, 0, sizeof out);
	lf_apply_photo_legacy(&e, old, true, lft_arena(), &out);
	if (DD_EXPECT(t, out.has_iptc))
	{
		memset(&datasets, 0, sizeof datasets);
		(void)lf_parse_iptc(out.iptc, lft_arena(), &datasets);
		/* The character set is said first, as UTF-8; the old text keeps its meaning in it. */
		DD_EXPECT(t, datasets.len != 0 && datasets.p[0].record == 1 && datasets.p[0].number == 90);
		DD_EXPECT_STR(t, "Ren\xc3\xa9", iptc_value(out.iptc, 80));
		DD_EXPECT_STR(t,
		              "O\xe2\x80\x99"
		              "Brien",
		              iptc_value(out.iptc, 110));
		DD_EXPECT_STR(t, "line one\rline two", iptc_value(out.iptc, 120));
		DD_EXPECT_STR(t, "Oslo", iptc_value(out.iptc, 90));
		for (i = 0; i < datasets.len; ++i)
		{
			if (datasets.p[i].record == 2 && datasets.p[i].number == 25)
			{
				keywords += 1;
			}
		}
		DD_EXPECT_EQ_U64(t, 2, keywords);
		DD_EXPECT(t, !lft_contains(out.iptc, lft_str("old")));
	}

	memset(&refused, 0, sizeof refused);
	lf_apply_photo_legacy(&e, old, false, lft_arena(), &refused);
	DD_EXPECT(t, !refused.has_iptc);
	lft_end(t);
}

static void iptc_writer_walks_a_block_as_the_reader_does_keeping_its_empty_datasets(dd_test* t)
{
	lf_iptc_dataset_list datasets;
	lf_iptc_dataset_list kept;
	const lf_iptc_listing* rows = NULL;
	const lf_iptc_listing* big_rows = NULL;
	dd_pack pack;
	dd_view_u8 block;
	dd_view_u8 big;

	lft_begin(t);
	pack = lft_pack();
	/* An empty title; IIM 4.1's extended size - the top bit set, the low bits counting the octets that hold the size -
	   of "Hello"; one that says no octets hold its size, so neither walk goes past it; and what follows. */
	block = lft_cat(4, lft_u8s(5, 0x1C, 2, 5, 0, 0),
	                lft_cat(3, lft_u8s(5, 0x1C, 2, 120, 0x80, 0x02), lft_be16(5), lft_str("Hello")),
	                lft_cat(2, lft_u8s(5, 0x1C, 2, 90, 0x80, 0x00), lft_str("x")), dataset(25, lft_str("lost")));
	memset(&datasets, 0, sizeof datasets);
	(void)lf_parse_iptc(block, lft_arena(), &datasets);
	if (DD_EXPECT_EQ_U64(t, 2, datasets.len))
	{
		DD_EXPECT(t, datasets.p[0].number == 5 && datasets.p[0].data.len == 0);
		DD_EXPECT(t, datasets.p[1].number == 120 && lft_same(datasets.p[1].data, lft_str("Hello")));
	}

	/* The reader passes over the empty title. */
	if (DD_EXPECT_OK(t, lf_list_iptc(block, lft_scratch(), &pack, &rows, NULL)))
	{
		const lf_iptc_listing_entry_list entries = lf_iptc_listing_entries(rows);

		if (DD_EXPECT_EQ_U64(t, 1, entries.len))
		{
			DD_EXPECT_EQ_U64(t, 120, entries.p[0].dataset);
			DD_EXPECT_STR(t, "Hello", lft_block_text(&rows->block, entries.p[0].value));
		}
	}

	/* A dataset longer than the IIM allows ends the reader's walk; the writer keeps it, and what follows it, for the
	   round trip. */
	big = lft_cat(4, lft_u8s(5, 0x1C, 2, 120, 0x80, 0x04), lft_be32(256001), lft_fill(256001, 'a'),
	              dataset(5, lft_str("Title")));
	if (DD_EXPECT_OK(t, lf_list_iptc(big, lft_scratch(), &pack, &big_rows, NULL)))
	{
		DD_EXPECT_EQ_U64(t, 0, lf_iptc_listing_entries(big_rows).len);
	}
	memset(&kept, 0, sizeof kept);
	(void)lf_parse_iptc(big, lft_arena(), &kept);
	DD_EXPECT_EQ_U64(t, 2, kept.len);
	lft_end(t);
}

/* An APP13 of Photoshop resources holding these IPTC blocks: one empty, then each keyword's. */
static dd_view_u8 iptc_resources_app13(void)
{
	static const char* const words[2] = {"kept", "stale"};
	lft_buf resources = lft_builder();
	lft_buf app13 = lft_builder();
	size_t i;

	lft_put(&resources, lft_cat(4, lft_str("8BIM"), lft_be16(0x0404), lft_u8s(2, 0, 0), lft_be32(0)));
	for (i = 0; i < 2; ++i)
	{
		const dd_view_u8 iim = dataset(25, lft_str(words[i]));

		lft_put(&resources,
		        lft_cat(5, lft_str("8BIM"), lft_be16(0x0404), lft_u8s(2, 0, 0), lft_be32((uint32_t)iim.len), iim));
		if ((iim.len & 1u) != 0)
		{
			lft_put_u8(&resources, 0);
		}
	}
	put_segment(&app13, 0xED, lft_cat(2, lft_lit("Photoshop 3.0\0", 14), lft_buf_view(&resources)));
	return lft_buf_view(&app13);
}

static void iptc_edit_starts_from_and_changes_the_resource_a_scan_reads_the_first_that_holds_anything(dd_test* t)
{
	lf_metadata_update u;
	dd_view_u8 original;
	const lf_scan_parts* scanned;

	lft_begin(t);
	original = jpeg_around(iptc_resources_app13());
	DD_EXPECT_STR(t, "kept", iptc_value(part_of(scan_bytes(t, original), LF_PART_IPTC), 25));

	memset(&u, 0, sizeof u);
	set_text(&u.legacy.has_title, &u.legacy.title, "Cherries");
	scanned = scan_bytes(t, update(t, original, &u, NULL));
	DD_EXPECT(t, scanned_whole(scanned));
	DD_EXPECT_STR(t, "Cherries", iptc_value(part_of(scanned, LF_PART_IPTC), 5));
	DD_EXPECT_STR(t, "kept", iptc_value(part_of(scanned, LF_PART_IPTC), 25));
	lft_end(t);
}

/* ---- JPEG updates
   ----------------------------------------------------------------------------------------------------- */

static void jpeg_update_reconciles_exif_and_iptc_and_adds_what_it_lacks(dd_test* t)
{
	lf_metadata_update u;
	int k;

	lft_begin(t);
	u = packet_update(rated(t, 3));
	set_text(&u.legacy.has_description, &u.legacy.description, "A lake at dawn");
	set_number(&u.legacy.has_rating, &u.legacy.rating, 3);
	set_number(&u.legacy.has_rating_percent, &u.legacy.rating_percent, 50);
	u.legacy.has_keywords = true;
	u.legacy.keywords = lft_strings(2, "lake", "dawn");
	set_text(&u.legacy.has_gps_latitude, &u.legacy.gps_latitude, "40,42.012345N");
	set_text(&u.legacy.has_gps_longitude, &u.legacy.gps_longitude, "74,0,22W");
	set_text(&u.legacy.has_city, &u.legacy.city, "Big Apple");
	set_text(&u.legacy.has_date_original, &u.legacy.date_original, "2021-06-07T08:09:10");

	for (k = 0; k < 2; ++k)
	{
		const bool with_exif = k == 0;
		const dd_view_u8 original = make_jpeg(with_exif);
		lf_write_plan plan;
		dd_view_u8 result;
		const lf_scan_parts* scanned;
		dd_view_u8 iptc;
		dd_view_u8 exif;

		result = update(t, original, &u, &plan);
		DD_EXPECT(t, lf_write_plan_ok(&plan));
		scanned = scan_bytes(t, result);
		if (!DD_EXPECT(t, scanned_whole(scanned)))
		{
			continue;
		}
		DD_EXPECT_EQ_U64(t, 30, scanned->record.width);
		DD_EXPECT(t, part_of(scanned, LF_PART_XMP).len != 0);
		iptc = part_of(scanned, LF_PART_IPTC);
		DD_EXPECT_STR(t, "Big Apple", iptc_value(iptc, 90));
		DD_EXPECT_STR(t, "A lake at dawn", iptc_value(iptc, 120));
		DD_EXPECT_STR(t, "20210607", iptc_value(iptc, 55));

		exif = part_of(scanned, LF_PART_EXIF);
		DD_EXPECT_STR(t, "A lake at dawn", tiff_ascii(exif, TAG_DESCRIPTION, 0));
		DD_EXPECT_EQ_U64(t, 3, tiff_le16(exif, TAG_RATING, 0));
		DD_EXPECT_EQ_U64(t, 50, tiff_le16(exif, TAG_RATING_PERCENT, 0));
		DD_EXPECT_STR(t, "2021:06:07 08:09:10", tiff_ascii(exif, TAG_DATE_ORIGINAL, TAG_EXIF_POINTER));
		DD_EXPECT_EQ_U64(t, 42012345, tiff_le32_at(exif, TAG_GPS_LATITUDE, TAG_GPS_POINTER, 8));
		DD_EXPECT_EQ_U64(t, 1000000, tiff_le32_at(exif, TAG_GPS_LATITUDE, TAG_GPS_POINTER, 12));
		DD_EXPECT_STR(t, "W", tiff_ascii(exif, TAG_GPS_LONGITUDE_REF, TAG_GPS_POINTER));
		DD_EXPECT_EQ_U64(t, 22, tiff_le32_at(exif, TAG_GPS_LONGITUDE, TAG_GPS_POINTER, 16));
		DD_EXPECT(t, tiff_has(exif, TAG_XP_KEYWORDS, 0));

		/* The orientation and the frame are untouched. */
		DD_EXPECT(t, (scanned->record.flags & LF_SCAN_HAS_ORIENTATION) != 0);
		DD_EXPECT_EQ_U64(t, with_exif ? 6u : 1u, scanned->record.orientation);
		DD_EXPECT_BYTES(t, lft_from(original, original.len - 18), lft_from(result, result.len - 18));
	}
	lft_end(t);
}

static void photos_title_description_and_comment_go_to_windows_tags_and_to_the_user_comment_a_block_holds(dd_test* t)
{
	static const char zoe[] = "Seen in 2022 by Zo\xc3\xab";
	lf_metadata_update u;
	lf_metadata_update d;
	lf_metadata_update c;
	lf_metadata_update cleared;
	lf_xmp_meta* meta;
	stream_edit camera_stream;
	dd_view_u8 titled;
	dd_view_u8 camera = dd_view_u8_make(NULL, 0);
	dd_view_u8 exif;

	lft_begin(t);
	meta = lft_xmp(t);
	u = packet_update(meta);
	set_text(&u.legacy.has_title, &u.legacy.title, "Interstellar");
	set_text(&u.legacy.has_comment, &u.legacy.comment, zoe);
	titled = update(t, make_jpeg(true), &u, NULL);
	exif = exif_of(t, titled);
	DD_EXPECT_BYTES(t, xp("Interstellar"), tiff_bytes(exif, TAG_XP_TITLE, 0));
	DD_EXPECT_BYTES(t, xp(zoe), tiff_bytes(exif, TAG_XP_COMMENT, 0));
	DD_EXPECT_STR(t, zoe, exif_text(t, exif, comment_of));
	/* A block without a UserComment gains none. */
	DD_EXPECT(t, !tiff_has(exif, TAG_USER_COMMENT, TAG_EXIF_POINTER));

	/* The description is Windows' subject, which Explorer shows before ImageDescription. */
	d = packet_update(meta);
	set_text(&d.legacy.has_description, &d.legacy.description, "Une affiche du film");
	exif = exif_of(t, update(t, titled, &d, NULL));
	DD_EXPECT_BYTES(t, xp("Une affiche du film"), tiff_bytes(exif, TAG_XP_SUBJECT, 0));
	DD_EXPECT_STR(t, "Une affiche du film", exif_text(t, exif, windows_subject_of));
	DD_EXPECT_STR(t, "Une affiche du film", tiff_c_string(exif, TAG_DESCRIPTION, 0));
	set_text(&d.legacy.has_description, &d.legacy.description, "");
	exif = exif_of(t, update(t, titled, &d, NULL));
	DD_EXPECT(t, !tiff_has(exif, TAG_XP_SUBJECT, 0));
	DD_EXPECT(t, !tiff_has(exif, TAG_DESCRIPTION, 0));

	/* A camera's UserComment, which a reader takes before XPComment, takes the comment too. */
	if (stream_edit_open(t, &camera_stream, make_tiff_stream()))
	{
		lf_tiff_editor_set(&camera_stream.editor, LF_TIFF_DIRECTORY_EXIF, TAG_USER_COMMENT, LF_TIFF_TYPE_UNDEFINED, 14,
		                   lft_lit("ASCII\0\0\0camera", 14));
		camera = jpeg_with(stream_edit_apply(&camera_stream, NULL));
	}
	c = packet_update(meta);
	set_text(&c.legacy.has_comment, &c.legacy.comment, zoe);
	exif = exif_of(t, update(t, camera, &c, NULL));
	DD_EXPECT_STR(t, zoe, exif_text(t, exif, comment_of));
	DD_EXPECT_BYTES(t, xp(zoe), tiff_bytes(exif, TAG_XP_COMMENT, 0));

	/* An empty text takes each out, and nothing else in the block changes. */
	cleared = packet_update(meta);
	set_text(&cleared.legacy.has_title, &cleared.legacy.title, "");
	set_text(&cleared.legacy.has_comment, &cleared.legacy.comment, "");
	exif = exif_of(t, update(t, update(t, camera, &u, NULL), &cleared, NULL));
	DD_EXPECT(t, !tiff_has(exif, TAG_XP_TITLE, 0));
	DD_EXPECT(t, !tiff_has(exif, TAG_XP_COMMENT, 0));
	DD_EXPECT(t, !tiff_has(exif, TAG_USER_COMMENT, TAG_EXIF_POINTER));
	DD_EXPECT_EQ_U64(t, 0, exif_text(t, exif, title_of).len);
	DD_EXPECT_EQ_U64(t, 0, exif_text(t, exif, comment_of).len);
	DD_EXPECT_STR(t, "a description of 23 ch", tiff_c_string(exif, TAG_DESCRIPTION, 0));
	DD_EXPECT_STR(t, "2001:02:03 04:05:06", tiff_c_string(exif, TAG_DATE_ORIGINAL, TAG_EXIF_POINTER));
	lft_end(t);
}

static void title_or_comment_alone_leaves_an_exif_that_cannot_be_edited_as_it_is_for_the_packet_to_hold(dd_test* t)
{
	lf_metadata_update u;
	lf_metadata_update d;
	lf_write_plan titled;
	lf_write_plan described;
	lf_xmp_meta* meta;
	dd_view_u8 unreadable;
	dd_view_u8 file;
	dd_view_u8 written;

	lft_begin(t);
	unreadable = lft_str("NOT TIFF");
	file = jpeg_with(unreadable);
	meta = lft_xmp(t);
	u = packet_update(meta);
	set_text(&u.legacy.has_title, &u.legacy.title, "Interstellar");
	set_text(&u.legacy.has_comment, &u.legacy.comment, "Seen in 2022");
	written = update(t, file, &u, &titled);
	DD_EXPECT(t, lf_write_plan_ok(&titled));
	DD_EXPECT(t, lft_contains(written, unreadable));

	/* A field EXIF itself keeps still refuses an EXIF it cannot be written to. */
	d = packet_update(meta);
	set_text(&d.legacy.has_description, &d.legacy.description, "A poster of the film");
	(void)update(t, file, &d, &described);
	DD_EXPECT(t, !lf_write_plan_ok(&described));
	lft_end(t);
}

static void empty_gps_text_takes_the_coordinate_out_of_exif(dd_test* t)
{
	static const uint32_t gps_tags[4] = {TAG_GPS_LATITUDE_REF, TAG_GPS_LATITUDE, TAG_GPS_LONGITUDE_REF,
	                                     TAG_GPS_LONGITUDE};
	lf_metadata_update placed;
	lf_metadata_update taken_out;
	lf_xmp_meta* meta;
	dd_view_u8 located;
	const lf_scan_parts* scanned;
	dd_view_u8 exif;
	size_t i;

	lft_begin(t);
	meta = lft_xmp(t);
	placed = packet_update(meta);
	set_text(&placed.legacy.has_gps_latitude, &placed.legacy.gps_latitude, "40,42,51N");
	set_text(&placed.legacy.has_gps_longitude, &placed.legacy.gps_longitude, "74,0,22W");
	located = update(t, make_jpeg(true), &placed, NULL);
	DD_EXPECT(t, tiff_has(exif_of(t, located), TAG_GPS_LATITUDE, TAG_GPS_POINTER));

	taken_out = packet_update(meta);
	set_text(&taken_out.legacy.has_gps_latitude, &taken_out.legacy.gps_latitude, "");
	set_text(&taken_out.legacy.has_gps_longitude, &taken_out.legacy.gps_longitude, "");
	scanned = scan_bytes(t, update(t, located, &taken_out, NULL));
	DD_EXPECT(t, scanned_whole(scanned));
	exif = part_of(scanned, LF_PART_EXIF);
	for (i = 0; i < 4; ++i)
	{
		DD_EXPECT(t, !tiff_has(exif, gps_tags[i], TAG_GPS_POINTER));
	}

	/* Nothing else in the block changes. */
	DD_EXPECT_STR(t, "a description of 23 ch", tiff_c_string(exif, TAG_DESCRIPTION, 0));
	DD_EXPECT_STR(t, "2001:02:03 04:05:06", tiff_c_string(exif, TAG_DATE_ORIGINAL, TAG_EXIF_POINTER));
	lft_end(t);
}

static void jpeg_packet_that_fits_is_a_patch(dd_test* t)
{
	lf_metadata_update first;
	lf_metadata_update second;
	lf_write_plan plan;
	dd_view_u8 once;

	lft_begin(t);
	first = packet_update(rated(t, 1));
	once = update(t, make_jpeg(true), &first, NULL);
	second = packet_update(rated(t, 5));
	plan = plan_of(t, once, &second);
	DD_EXPECT(t, lf_write_plan_ok(&plan));
	DD_EXPECT(t, lf_write_plan_in_place(&plan));
	lft_end(t);
}

static void jpeg_update_keeps_its_multi_picture_index_and_the_gain_map_length_its_packet_gives_true_to_the_file(
	dd_test* t)
{
	lf_metadata_update u;
	lf_xmp_meta* meta;
	dd_view_u8 gain_map;
	dd_view_u8 files[2];
	lft_segment layout[2];
	dd_view_u8 first;
	size_t k;

	lft_begin(t);
	gain_map = jpeg_of_one(0xE1, lft_xmp_app1(lft_gain_map_description), 0x22);

	/* The packet an edit writes after a re-encode is the source's, which gives the gain map's length in the old file;
	   and this one grows past the room the packet had, before the index, as a new EXIF does. */
	meta = primary_packet(t, 999);
	if (meta != NULL)
	{
		(void)lf_xmp_set_localized_text(meta, LF_XMP_NS_DC, (dd_string)DD_STR("description"), (dd_string)DD_STR(""),
		                                (dd_string)DD_STR("x-default"), dd_string_of_bytes(lft_fill(6000, 'd')));
	}
	u = packet_update(meta);
	u.legacy.has_description = true;
	u.legacy.description = dd_string_of_bytes(lft_fill(3000, 'e'));

	files[0] = attach_gain_map(t, jpeg_of_one(0xE1, primary_app1(gain_map.len), 0x11), gain_map);

	/* And an index before the packet, whose offsets then move as the packet grows. */
	layout[0].marker = 0xE2;
	layout[0].payload = lf_make_mpf_payload(0, gain_map.len, 10, lft_arena());
	layout[1].marker = 0xE1;
	layout[1].payload = primary_app1(gain_map.len);
	first = lft_jpeg_of(layout, 2, 0x11);
	layout[0].payload = lf_make_mpf_payload(first.len, gain_map.len, 10, lft_arena());
	files[1] = lft_cat(2, lft_jpeg_of(layout, 2, 0x11), gain_map);
	DD_EXPECT_BYTES(t, gain_map, lf_find_jpeg_gain_map(files[1]));

	for (k = 0; k < 2; ++k)
	{
		const dd_view_u8 file = files[k];
		lf_write_plan plan;
		lf_write_plan again;
		lf_metadata_update rewrite;
		lf_xmp_meta* written;
		dd_view_u8 result;
		mpf_found mpf;

		result = update(t, file, &u, &plan);
		DD_EXPECT(t, lf_write_plan_ok(&plan));
		if (!DD_EXPECT(t, result.len > file.len))
		{
			continue;
		}
		DD_EXPECT_BYTES(t, gain_map, lf_find_jpeg_gain_map(result));

		mpf = mpf_entries(result);
		if (DD_EXPECT(t, mpf.found) && DD_EXPECT_EQ_U64(t, 2, mpf.index.count))
		{
			DD_EXPECT_EQ_U64(t, result.len - gain_map.len, mpf.index.entries[0].size);
			DD_EXPECT_EQ_U64(t, result.len - gain_map.len, mpf.index_at + mpf.index.entries[1].offset);
		}

		written = lft_xmp_parsed(t, dd_string_of_bytes(packet_of(t, result)));
		DD_EXPECT(t, written != NULL && lf_xmp_exists(written, hdrgm_ns, (dd_string)DD_STR("Version")));
		DD_EXPECT_BYTES(t, dd_string_bytes(lft_u64_text(gain_map.len)), dd_string_bytes(gain_map_length(written)));

		/* Written again as it now is, nothing moves. */
		rewrite = packet_update(written);
		again = plan_of(t, result, &rewrite);
		DD_EXPECT(t, lf_write_plan_in_place(&again));
	}
	lft_end(t);
}

static void jpeg_update_stops_saying_a_gain_map_follows_when_nothing_does(dd_test* t)
{
	lft_segment segments[2];
	lf_metadata_update u;
	lf_xmp_meta* meta;
	lf_xmp_meta* written;
	lf_xmp_meta* kept_meta;
	dd_view_u8 gain_map;
	dd_view_u8 attached;
	dd_view_u8 turned;
	dd_view_u8 result;
	dd_view_u8 kept;
	dd_view_u8 mpf;
	dd_view_u8 iso;

	lft_begin(t);
	mpf = lft_lit("MPF\0", 4);
	iso = lft_lit(iso_identifier, sizeof iso_identifier - 1);
	segments[0].marker = 0xE1;
	segments[0].payload = lft_xmp_app1(lft_gain_map_description);
	segments[1].marker = 0xE2;
	segments[1].payload = lft_iso_gain_map_app2(lft_u8s(6, 0, 0, 0, 0, 5, 5));
	gain_map = lft_jpeg_of(segments, 2, 0x22);
	attached = attach_gain_map(t, jpeg_of_one(0xE1, primary_app1(gain_map.len), 0x11), gain_map);

	/* A lossless turn keeps the primary's segments and leaves the gain map behind. */
	turned = lft_cut(attached, attached.len - gain_map.len);
	DD_EXPECT_EQ_U64(t, 0, lf_find_jpeg_gain_map(turned).len);

	meta = primary_packet(t, gain_map.len);
	if (meta != NULL)
	{
		(void)lf_xmp_set_property_int(meta, LF_XMP_NS_XMP, (dd_string)DD_STR("Rating"), 4, 0);
	}
	u = packet_update(meta);
	result = update(t, turned, &u, NULL);
	written = lft_xmp_parsed(t, dd_string_of_bytes(packet_of(t, result)));
	DD_EXPECT(t, written != NULL && !lf_xmp_exists(written, hdrgm_ns, (dd_string)DD_STR("Version")));
	DD_EXPECT(t, written != NULL && !lf_xmp_exists(written, container_ns, (dd_string)DD_STR("Directory")));
	DD_EXPECT(t, written != NULL && lf_xmp_exists(written, LF_XMP_NS_XMP, (dd_string)DD_STR("Rating")));
	DD_EXPECT_EQ_U64(t, 0, count_of(result, mpf));
	DD_EXPECT_EQ_U64(t, 0, count_of(result, iso));
	DD_EXPECT(t, result.len >= 20 && lft_same(lft_from(result, result.len - 20), lft_from(turned, turned.len - 20)));

	/* Something after the primary the index does not locate might yet be one, so what says one follows stays. */
	kept = update(t, lft_cat(2, turned, lft_u8s(4, 1, 2, 3, 4)), &u, NULL);
	kept_meta = lft_xmp_parsed(t, dd_string_of_bytes(packet_of(t, kept)));
	DD_EXPECT(t, kept_meta != NULL && lf_xmp_exists(kept_meta, hdrgm_ns, (dd_string)DD_STR("Version")));
	DD_EXPECT_EQ_U64(t, 1, count_of(kept, mpf));
	DD_EXPECT_EQ_U64(t, 1, count_of(kept, iso));
	lft_end(t);
}

static void jpeg_rating_edit_brings_the_percent_the_block_holds_with_it(dd_test* t)
{
	lft_buf tiff;
	lf_metadata_update u;
	lf_write_plan plan;
	const lf_scan_parts* scanned;
	const lf_exif_metadata* read;
	dd_view_u8 exif;

	lft_begin(t);
	/* Rating and RatingPercent both at one star; a reader takes the later, the percent. */
	tiff = lft_builder();
	lft_put_text(&tiff, "II");
	lft_put_le16(&tiff, 42);
	lft_put_le32(&tiff, 8);
	lft_put_le16(&tiff, 2);
	lft_put(&tiff, lft_cat(5, lft_le16(TAG_RATING), lft_le16(3), lft_le32(1), lft_le16(1), lft_le16(0)));
	lft_put(&tiff, lft_cat(5, lft_le16(TAG_RATING_PERCENT), lft_le16(3), lft_le32(1), lft_le16(1), lft_le16(0)));
	lft_put_le32(&tiff, 0);

	memset(&u, 0, sizeof u);
	set_number(&u.legacy.has_rating, &u.legacy.rating, 5);
	scanned = scan_bytes(t, update(t, jpeg_with(lft_buf_view(&tiff)), &u, &plan));
	DD_EXPECT(t, scanned_whole(scanned));
	DD_EXPECT(t, lf_write_plan_in_place(&plan));
	exif = part_of(scanned, LF_PART_EXIF);
	read = read_exif(t, exif);
	DD_EXPECT(t, read != NULL && read->data.has_rating != 0 && read->data.rating == 5);
	DD_EXPECT_EQ_U64(t, 99, tiff_le16(exif, TAG_RATING_PERCENT, 0));
	lft_end(t);
}

static void interrupted_jpeg_patch_reads_whole_each_field_old_or_new(dd_test* t)
{
	lf_metadata_update first;
	lf_metadata_update u;
	lf_write_plan plan;
	dd_view_u8 original;
	dd_view_u8 rewritten;
	dd_view_u8 old_packet;
	dd_view_u8 new_packet;
	lft_views states;
	size_t i;

	lft_begin(t);
	first = packet_update(rated(t, 1));
	original = update(t, make_jpeg(true), &first, NULL);
	u = packet_update(rated(t, 5));
	set_number(&u.legacy.has_rating, &u.legacy.rating, 5);
	set_number(&u.legacy.has_orientation, &u.legacy.orientation, 3);

	rewritten = update(t, original, &u, &plan);
	states = lft_patch_states(t, original, &plan);
	DD_EXPECT(t, states.len > 4);
	DD_EXPECT(t, states.len != 0 && lft_same(states.p[states.len - 1], rewritten));

	/* A rating in a packet that keeps its length is a byte of it, and two entries. */
	DD_EXPECT(t, replaced_bytes(&plan) < 32);

	old_packet = packet_of(t, original);
	new_packet = packet_of(t, rewritten);
	DD_EXPECT(t, !lft_same(old_packet, new_packet));
	for (i = 0; i < states.len; ++i)
	{
		const lf_scan_parts* scanned = scan_bytes(t, states.p[i]);
		dd_view_u8 packet;
		uint32_t rating;

		if (!DD_EXPECT(t, scanned_whole(scanned)))
		{
			continue;
		}
		packet = part_of(scanned, LF_PART_XMP);
		DD_EXPECT(t, lft_same(packet, old_packet) || lft_same(packet, new_packet));
		rating = tiff_le16(part_of(scanned, LF_PART_EXIF), TAG_RATING, 0);
		DD_EXPECT(t, rating == 1 || rating == 5);
		DD_EXPECT(t, (scanned->record.flags & LF_SCAN_HAS_ORIENTATION) != 0 &&
		                 (scanned->record.orientation == 6 || scanned->record.orientation == 3));
	}
	lft_end(t);
}

/* ---- TIFF, WebP and PSD files
   ------------------------------------------------------------------------------------- */

static void tiff_file_is_updated_by_appending(dd_test* t)
{
	lft_buf file;
	lf_metadata_update u;
	dd_view_u8 original;
	dd_view_u8 result;
	const lf_scan_parts* scanned;

	lft_begin(t);
	file = lft_builder();
	lft_put_text(&file, "II");
	lft_put_le16(&file, 42);
	lft_put_le32(&file, 8);
	lft_put_le16(&file, 3);
	lft_put(&file, lft_cat(5, lft_le16(0x0100), lft_le16(3), lft_le32(1), lft_le16(64), lft_le16(0)));
	lft_put(&file, lft_cat(5, lft_le16(0x0101), lft_le16(3), lft_le32(1), lft_le16(32), lft_le16(0)));
	lft_put(&file, lft_cat(4, lft_le16(0x0111), lft_le16(4), lft_le32(1), lft_le32(50)));
	lft_put_le32(&file, 0);
	lft_put_zeros(&file, 50 - file.len);
	lft_put(&file, lft_fill(100, 0x55));
	original = lft_buf_view(&file);

	u = packet_update(rated(t, 2));
	set_text(&u.legacy.has_gps_latitude, &u.legacy.gps_latitude, "10,30,0S");
	set_text(&u.legacy.has_gps_longitude, &u.legacy.gps_longitude, "20,0,36W");
	result = update(t, original, &u, NULL);
	scanned = scan_bytes(t, result);
	if (DD_EXPECT(t, scanned_whole(scanned)))
	{
		DD_EXPECT(t, part_of(scanned, LF_PART_XMP).len != 0);
		DD_EXPECT(t, (scanned->record.flags & LF_SCAN_HAS_LOCATION) != 0);
		DD_EXPECT(t, scanned->record.location.latitude == -10.5);
		DD_EXPECT(t, scanned->record.location.longitude < -20.0);
	}
	DD_EXPECT(t, original.len > 8 && result.len >= original.len &&
	                 memcmp(result.p + 8, original.p + 8, original.len - 8) == 0);
	lft_end(t);
}

static void tiff_interrupted_update_reads_whole_each_value_old_or_new(dd_test* t)
{
	static const int32_t ratings[2] = {2, 4};
	static const char* const descriptions[2] = {"shorter", "short"};
	dd_view_u8 original;
	dd_view_u8 file;
	size_t k;

	lft_begin(t);
	/* First the packet and the IPTC the file lacks are appended with a new IFD0 while the description shrinks where it
	   lies; then it shrinks again under the same entries. Either way an interruption between the value and what names
	   it leaves the old entry over the new text. */
	original = make_tiff_file();
	file = original;
	for (k = 0; k < 2; ++k)
	{
		lf_metadata_update u = packet_update(rated(t, ratings[k]));
		lf_write_plan plan;
		dd_view_u8 rewritten;
		dd_view_u8 old_packet;
		dd_view_u8 new_packet;
		dd_string old_description;
		lft_views states;
		size_t i;

		set_text(&u.legacy.has_description, &u.legacy.description, descriptions[k]);
		rewritten = update(t, file, &u, &plan);
		states = lft_patch_states(t, file, &plan);
		DD_EXPECT(t, states.len > 4);
		DD_EXPECT(t, states.len != 0 && lft_same(states.p[states.len - 1], rewritten));

		old_packet = packet_of(t, file);
		old_description = tiff_c_string(file, TAG_DESCRIPTION, 0);
		new_packet = packet_of(t, rewritten);
		for (i = 0; i < states.len; ++i)
		{
			const lf_scan_parts* scanned = scan_bytes(t, states.p[i]);
			dd_view_u8 packet;
			dd_string text;

			if (!DD_EXPECT(t, scanned_whole(scanned)))
			{
				continue;
			}
			DD_EXPECT_EQ_U64(t, 64, scanned->record.width);
			packet = part_of(scanned, LF_PART_XMP);
			DD_EXPECT(t, lft_same(packet, old_packet) || lft_same(packet, new_packet));
			text = tiff_c_string(states.p[i], TAG_DESCRIPTION, 0);
			DD_EXPECT(t, dd_string_eq(text, old_description) || dd_string_eq(text, dd_string_cstr(descriptions[k])));
		}

		DD_EXPECT_STR(t, descriptions[k], tiff_c_string(rewritten, TAG_DESCRIPTION, 0));
		DD_EXPECT(t, rewritten.len >= 186 && memcmp(rewritten.p + 86, original.p + 86, 100) == 0);
		file = rewritten;
	}
	lft_end(t);
}

static void webps_exif_takes_the_edit_keeping_its_signature(dd_test* t)
{
	static const char described[] = "A webp described at length, past its old slot";
	lf_metadata_update u;
	dd_view_u8 original;
	dd_view_u8 bare;
	dd_view_u8 result;
	const lf_scan_parts* scanned;

	lft_begin(t);
	original = lft_finish_riff(
		lft_cat(3, lft_riff_chunk_of("VP8X", lft_vp8x(0x08, 300, 200)),
	            lft_riff_chunk_of("VP8 ", lft_vp8_frame(300, 200)),
	            lft_riff_chunk_of("EXIF", lft_cat(2, lft_lit("Exif\0\0", 6), make_tiff_stream()))));
	u = packet_update(lft_xmp(t));
	set_text(&u.legacy.has_description, &u.legacy.description, described);
	set_text(&u.legacy.has_title, &u.legacy.title, "IPTC only");

	result = update(t, original, &u, NULL);
	scanned = scan_bytes(t, result);
	if (DD_EXPECT(t, scanned_whole(scanned)))
	{
		DD_EXPECT_STR(t, described, tiff_ascii(part_of(scanned, LF_PART_EXIF), TAG_DESCRIPTION, 0));
		DD_EXPECT_EQ_U64(t, 0, part_of(scanned, LF_PART_IPTC).len);
	}
	DD_EXPECT(t, lft_contains(result, lft_str("EXIF")));
	DD_EXPECT(t, lft_contains(result, lft_lit("Exif\0\0II", 8)));
	DD_EXPECT_EQ_U64(t, result.len, (uint64_t)le32_at(result, 4) + 8);

	/* A WebP without EXIF does not gain one. */
	bare = lft_finish_riff(lft_riff_chunk_of("VP8 ", lft_vp8_frame(300, 200)));
	DD_EXPECT_EQ_U64(t, 0, part_of(scan_bytes(t, update(t, bare, &u, NULL)), LF_PART_EXIF).len);
	lft_end(t);
}

static void psd_update_rebuilds_its_resources_or_patches_a_packet_that_fits(dd_test* t)
{
	lf_metadata_update u;
	lf_metadata_update again;
	lf_write_plan again_plan;
	dd_view_u8 original;
	dd_view_u8 result;
	const lf_scan_parts* scanned;

	lft_begin(t);
	original = make_psd();
	u = packet_update(rated(t, 4));
	set_text(&u.legacy.has_title, &u.legacy.title, "Cherries");
	set_text(&u.legacy.has_copyright, &u.legacy.copyright, "(c) me");
	result = update(t, original, &u, NULL);
	scanned = scan_bytes(t, result);
	if (DD_EXPECT(t, scanned_whole(scanned)))
	{
		DD_EXPECT_EQ_U64(t, 4, scanned->record.width);
		DD_EXPECT(t, part_of(scanned, LF_PART_XMP).len != 0);
		DD_EXPECT_STR(t, "Cherries", iptc_value(part_of(scanned, LF_PART_IPTC), 5));
		DD_EXPECT_STR(t, "(c) me", tiff_ascii(part_of(scanned, LF_PART_EXIF), TAG_COPYRIGHT, 0));
	}
	DD_EXPECT(t,
	          result.len >= 54 && lft_same(lft_from(result, result.len - 54), lft_from(original, original.len - 54)));

	again = packet_update(rated(t, 1));
	again_plan = plan_of(t, result, &again);
	DD_EXPECT(t, lf_write_plan_in_place(&again_plan));
	lft_end(t);
}

static void psd_interrupted_packet_patch_reads_whole(dd_test* t)
{
	lf_metadata_update first;
	lf_metadata_update again;
	lf_write_plan plan;
	dd_view_u8 original;
	dd_view_u8 rewritten;
	dd_view_u8 old_packet;
	dd_view_u8 new_packet;
	lft_views states;
	size_t i;

	lft_begin(t);
	first = packet_update(rated(t, 4));
	original = update(t, make_psd(), &first, NULL);
	again = packet_update(rated(t, 1));
	rewritten = update(t, original, &again, &plan);
	states = lft_patch_states(t, original, &plan);
	DD_EXPECT(t, states.len >= 2);
	DD_EXPECT(t, states.len != 0 && lft_same(states.p[states.len - 1], rewritten));

	old_packet = packet_of(t, original);
	new_packet = packet_of(t, rewritten);
	for (i = 0; i < states.len; ++i)
	{
		const lf_scan_parts* scanned = scan_bytes(t, states.p[i]);

		if (DD_EXPECT(t, scanned_whole(scanned)))
		{
			const dd_view_u8 packet = part_of(scanned, LF_PART_XMP);
			DD_EXPECT(t, lft_same(packet, old_packet) || lft_same(packet, new_packet));
		}
	}
	lft_end(t);
}

/* ---- The round trip
   ------------------------------------------------------------------------------------------------- */

static void every_photo_format_reads_back_the_edits_it_keeps_outside_its_packet(dd_test* t)
{
	/* EXIF and IPTC between them keep every property of a photo: its title in both, its comment in Windows' XPComment,
	   its place in IPTC alone. */
	const uint32_t exif_and_iptc = LFT_FIELD_CITY | LFT_FIELD_COMMENT | LFT_FIELD_COPYRIGHT | LFT_FIELD_COUNTRY |
	                               LFT_FIELD_CREATORS | LFT_FIELD_CREDIT | LFT_FIELD_DESCRIPTION | LFT_FIELD_DIGITIZED |
	                               LFT_FIELD_KEYWORDS | LFT_FIELD_LOCATION | LFT_FIELD_ORIENTATION | LFT_FIELD_RATING |
	                               LFT_FIELD_SOURCE | LFT_FIELD_STATE | LFT_FIELD_TAKEN | LFT_FIELD_TITLE |
	                               LFT_FIELD_YEAR;

	lft_begin(t);
	lft_check_round_trip(t, "jpeg", make_jpeg(false), exif_and_iptc);
	lft_check_round_trip(t, "jpeg with exif", make_jpeg(true), exif_and_iptc);
	lft_check_round_trip(t, "tiff", make_tiff_file(), exif_and_iptc);
	lft_check_round_trip(t, "psd", psd_with(dd_view_u8_make(NULL, 0)), exif_and_iptc);
	lft_end(t);
}

static const dd_test_case photo_write_cases[] = {
	{"md5_matches_the_rfc_1321_test_suite", md5_matches_the_rfc_1321_test_suite},
	{"tiff_value_that_fits_is_patched_where_it_lies", tiff_value_that_fits_is_patched_where_it_lies},
	{"tiff_value_said_to_lie_over_the_header_is_appended_rather_than_written_there",
     tiff_value_said_to_lie_over_the_header_is_appended_rather_than_written_there},
	{"tiff_value_that_does_not_fit_is_appended_and_nothing_moves",
     tiff_value_that_does_not_fit_is_appended_and_nothing_moves},
	{"tiff_directory_that_gains_an_entry_is_appended_and_repointed",
     tiff_directory_that_gains_an_entry_is_appended_and_repointed},
	{"iptc_is_written_as_utf8_and_existing_8_bit_text_keeps_its_meaning",
     iptc_is_written_as_utf8_and_existing_8_bit_text_keeps_its_meaning},
	{"iptc_writer_walks_a_block_as_the_reader_does_keeping_its_empty_datasets",
     iptc_writer_walks_a_block_as_the_reader_does_keeping_its_empty_datasets},
	{"jpeg_update_reconciles_exif_and_iptc_and_adds_what_it_lacks",
     jpeg_update_reconciles_exif_and_iptc_and_adds_what_it_lacks},
	{"photos_title_description_and_comment_go_to_windows_tags_and_to_the_user_comment_a_block_holds",
     photos_title_description_and_comment_go_to_windows_tags_and_to_the_user_comment_a_block_holds},
	{"title_or_comment_alone_leaves_an_exif_that_cannot_be_edited_as_it_is_for_the_packet_to_hold",
     title_or_comment_alone_leaves_an_exif_that_cannot_be_edited_as_it_is_for_the_packet_to_hold},
	{"empty_gps_text_takes_the_coordinate_out_of_exif", empty_gps_text_takes_the_coordinate_out_of_exif},
	{"jpeg_packet_that_fits_is_a_patch", jpeg_packet_that_fits_is_a_patch},
	{"jpeg_update_keeps_its_multi_picture_index_and_the_gain_map_length_its_packet_gives_true_to_the_file",
     jpeg_update_keeps_its_multi_picture_index_and_the_gain_map_length_its_packet_gives_true_to_the_file},
	{"jpeg_update_stops_saying_a_gain_map_follows_when_nothing_does",
     jpeg_update_stops_saying_a_gain_map_follows_when_nothing_does},
	{"tiff_file_is_updated_by_appending", tiff_file_is_updated_by_appending},
	{"webps_exif_takes_the_edit_keeping_its_signature", webps_exif_takes_the_edit_keeping_its_signature},
	{"psd_update_rebuilds_its_resources_or_patches_a_packet_that_fits",
     psd_update_rebuilds_its_resources_or_patches_a_packet_that_fits},
	{"iptc_edit_starts_from_and_changes_the_resource_a_scan_reads_the_first_that_holds_anything",
     iptc_edit_starts_from_and_changes_the_resource_a_scan_reads_the_first_that_holds_anything},
	{"interrupted_jpeg_patch_reads_whole_each_field_old_or_new",
     interrupted_jpeg_patch_reads_whole_each_field_old_or_new},
	{"jpeg_rating_edit_brings_the_percent_the_block_holds_with_it",
     jpeg_rating_edit_brings_the_percent_the_block_holds_with_it},
	{"tiff_interrupted_update_reads_whole_each_value_old_or_new",
     tiff_interrupted_update_reads_whole_each_value_old_or_new},
	{"tiff_shorter_binary_value_is_appended_rather_than_left_to_read_as_the_old_length",
     tiff_shorter_binary_value_is_appended_rather_than_left_to_read_as_the_old_length},
	{"psd_interrupted_packet_patch_reads_whole", psd_interrupted_packet_patch_reads_whole},
	{"every_photo_format_reads_back_the_edits_it_keeps_outside_its_packet",
     every_photo_format_reads_back_the_edits_it_keeps_outside_its_packet},
};

const dd_test_suite lf_photo_write_suite = {"photo_write", photo_write_cases,
                                            sizeof photo_write_cases / sizeof photo_write_cases[0]};
