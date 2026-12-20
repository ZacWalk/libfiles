// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Tests for writing ASF files. Every update here is applied as a live file would take it, in place, unless it
// must rewrite the file; the media bytes are checked to survive, and the fields are read back with a parser of the
// tests' own.

#include "lf_test_support.h"

#include "lf_base.h"
#include "libfiles/identify.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <stdint.h>
#include <string.h>

static const uint8_t header_id[16] = {0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
                                      0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};
static const uint8_t data_id[16] = {0x36, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
                                    0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};
static const uint8_t file_properties_id[16] = {0xA1, 0xDC, 0xAB, 0x8C, 0x47, 0xA9, 0xCF, 0x11,
                                               0x8E, 0xE4, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};
static const uint8_t content_description_id[16] = {0x33, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
                                                   0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};
static const uint8_t extended_content_id[16] = {0x40, 0xA4, 0xD0, 0xD2, 0x07, 0xE3, 0xD2, 0x11,
                                                0x97, 0xF0, 0x00, 0xA0, 0xC9, 0x5E, 0xA8, 0x50};
static const uint8_t header_extension_id[16] = {0xB5, 0x03, 0xBF, 0x5F, 0x2E, 0xA9, 0xCF, 0x11,
                                                0x8E, 0xE3, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};
static const uint8_t padding_id[16] = {0x74, 0xD4, 0x06, 0x18, 0xDF, 0xCA, 0x09, 0x45,
                                       0xA4, 0xBA, 0x9A, 0xAB, 0xCB, 0x96, 0xAA, 0xE8};
static const uint8_t xmp_id[16] = {0xCB, 0xCF, 0x7A, 0xBE, 0xA9, 0x97, 0xE8, 0x42,
                                   0x9C, 0x71, 0x99, 0x94, 0x91, 0xE3, 0xAF, 0xAC};
static const uint8_t simple_index_id[16] = {0x90, 0x08, 0x00, 0x33, 0xB1, 0xE5, 0xCF, 0x11,
                                            0x89, 0xF4, 0x00, 0xA0, 0xC9, 0x03, 0x49, 0xCB};
static const uint8_t extension_reserved[16] = {0x11, 0xD2, 0xD3, 0xAB, 0xBA, 0xA9, 0xCF, 0x11,
                                               0x8E, 0xE6, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};

/* What a test file holds beyond its header, data and index. */
enum
{
	CONTENT_DESCRIPTION = 1,
	BROADCAST = 2
};

static dd_view_u8 media(void)
{
	return lft_fill(64, 0xAB);
}

/* Little-endian numbers in a file, zero past its end. */
static uint64_t le64_at(dd_view_u8 b, size_t at)
{
	return b.len >= 8 && at <= b.len - 8 ? (uint64_t)lf_load_le32(b.p + at) | (uint64_t)lf_load_le32(b.p + at + 4) << 32
	                                     : 0;
}

static uint32_t le32_at(dd_view_u8 b, size_t at)
{
	return b.len >= 4 && at <= b.len - 4 ? lf_load_le32(b.p + at) : 0;
}

static size_t le16_at(dd_view_u8 b, size_t at)
{
	return b.len >= 2 && at <= b.len - 2 ? lf_load_le16(b.p + at) : 0;
}

/* The bytes [at, at + len) of a file; empty past its end. */
static dd_view_u8 bytes_at(dd_view_u8 b, size_t at, size_t len)
{
	return at <= b.len && len <= b.len - at ? dd_view_u8_make(b.p + at, len) : dd_view_u8_make(NULL, 0);
}

static dd_view_u8 object(const uint8_t* id, dd_view_u8 payload)
{
	return lft_cat(3, lft_bytes(id, 16), lft_le64(24 + (uint64_t)payload.len), payload);
}

static bool is(dd_view_u8 file, size_t at, const uint8_t* id)
{
	return file.len >= at + 16 && memcmp(file.p + at, id, 16) == 0;
}

static dd_view_u8 utf16z(const char* text)
{
	return lft_cat(2, lft_utf16le(text), lft_zeros(2));
}

/* An XMP packet with its Rating set; null, with the test failed, when it cannot be made. */
static lf_xmp_meta* rated(dd_test* t, int32_t rating)
{
	lf_xmp_meta* meta = lft_xmp(t);
	if (meta != NULL)
	{
		(void)lf_xmp_set_property_int(meta, LF_XMP_NS_XMP, dd_string_cstr("Rating"), rating, 0);
	}
	return meta;
}

/* A packet rated, and a source 5000 characters long that it cannot keep in the space a smaller one had. */
static lf_xmp_meta* rated_and_long(dd_test* t, int32_t rating)
{
	lf_xmp_meta* meta = rated(t, rating);
	if (meta != NULL)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_DC, dd_string_cstr("source"), dd_string_of_bytes(lft_fill(5000, 'x')),
		                          0);
	}
	return meta;
}

static dd_view_u8 xmp_object(dd_test* t, int32_t rating)
{
	const lf_xmp_meta* meta = rated(t, rating);
	const dd_string packet = meta != NULL ? lft_serialized(meta, NULL) : dd_string_make(NULL, 0);
	return object(xmp_id, lft_bytes(packet.p, packet.len));
}

/* A file with the parts asked for; extension_padding is the size of a padding object inside the header extension, as
   encoders leave one, or zero; and a packet for each of the ratings, after the index. */
static dd_view_u8 make_asf(dd_test* t, uint32_t parts, uint32_t extension_padding, const int32_t* ratings, size_t count)
{
	const dd_view_u8 properties = lft_cat(9, lft_zeros(16), lft_le64(0), lft_le64(0), lft_le64(1), lft_zeros(24),
	                                      lft_le32((parts & BROADCAST) != 0 ? 1u : 2u), lft_le32(64), lft_le32(64),
	                                      lft_le32(1000));
	const dd_view_u8 extension_data = extension_padding != 0 ? object(padding_id, lft_zeros(extension_padding - 24))
	                                                         : dd_view_u8_make(NULL, 0);
	const dd_view_u8 extension = lft_cat(4, lft_bytes(extension_reserved, 16), lft_le16(6),
	                                     lft_le32((uint32_t)extension_data.len), extension_data);
	lft_buf children = lft_builder();
	uint32_t child_count = 2;
	lft_buf file = lft_builder();
	dd_slice_u8 out;
	size_t i;

	lft_put(&children, object(file_properties_id, properties));
	lft_put(&children, object(header_extension_id, extension));
	if ((parts & CONTENT_DESCRIPTION) != 0)
	{
		const dd_view_u8 title = utf16z("Old title");
		const dd_view_u8 rating = utf16z("PG");
		lft_put(&children,
		        object(content_description_id, lft_cat(7, lft_le16((uint32_t)title.len), lft_le16(0), lft_le16(0),
		                                               lft_le16(0), lft_le16((uint32_t)rating.len), title, rating)));
		++child_count;
	}

	lft_put(&file, object(header_id, lft_cat(3, lft_le32(child_count), lft_u8s(2, 1, 2), lft_buf_view(&children))));
	lft_put(&file, object(data_id, lft_cat(4, lft_zeros(16), lft_le64(1), lft_u8s(2, 1, 1), media())));
	lft_put(&file, object(simple_index_id, lft_fill(32, 0x22)));
	for (i = 0; i < count; ++i)
	{
		lft_put(&file, xmp_object(t, ratings[i]));
	}

	out = lft_dup(lft_buf_view(&file));
	lft_poke_le32(out, 30 + 40, (uint32_t)out.len);
	lft_poke_le32(out, 30 + 44, (uint32_t)((uint64_t)out.len >> 32));
	return lft_view(out);
}

/* The plan a file's update makes, its replacements in the test's arena. */
static lf_write_plan plan_of(dd_view_u8 file, const lf_metadata_update* u)
{
	lf_write_plan plan;
	memset(&plan, 0, sizeof plan);
	(void)lf_plan_update(lft_reader(file), u, lft_alloc(), lft_scratch(), lft_arena(), &plan, NULL);
	return plan;
}

typedef struct written
{
	dd_view_u8 file;
	lf_write_plan plan;
} written;

/* Applied as to a live file when the plan allows it, otherwise rewritten in one pass. */
static written update(dd_test* t, dd_view_u8 file, const lf_metadata_update* u)
{
	written out;
	lft_mfile result;

	out.plan = plan_of(file, u);
	if (lf_write_plan_patchable(&out.plan))
	{
		lft_mfile_init(&result, file);
		DD_EXPECT_OK(t, lf_write_in_place(&result.reader, &result.writer, &out.plan, NULL));
	}
	else
	{
		lft_mfile_init(&result, dd_view_u8_make(NULL, 0));
		if (lf_write_plan_ok(&out.plan))
		{
			DD_EXPECT_OK(t, lf_write_updated(lft_reader(file), &out.plan, lft_alloc(), lft_scratch(), &result.writer,
			                                 NULL));
		}
	}
	out.file = lft_mfile_bytes(&result);
	return out;
}

static const char* object_name(dd_view_u8 file, size_t pos)
{
	return is(file, pos, header_id)         ? "header"
	       : is(file, pos, data_id)         ? "data"
	       : is(file, pos, xmp_id)          ? "xmp"
	       : is(file, pos, padding_id)      ? "padding"
	       : is(file, pos, simple_index_id) ? "index"
	                                        : "?";
}

/* The top-level objects, as FFmpeg walks them, their names comma-separated; empty when one runs past the end. */
static dd_string top_level(dd_view_u8 file)
{
	lft_buf names = lft_builder();
	size_t pos = 0;

	while (file.len - pos >= 24)
	{
		const uint64_t size = le64_at(file, pos + 16);
		if (size < 24 || size > file.len - pos)
		{
			return dd_string_make(NULL, 0);
		}
		if (names.len != 0)
		{
			lft_put_text(&names, ",");
		}
		lft_put_text(&names, object_name(file, pos));
		pos += (size_t)size;
	}
	return dd_string_of_bytes(lft_buf_view(&names));
}

/* How many top-level objects are packets; none when one runs past the end. */
static size_t packet_objects(dd_view_u8 file)
{
	size_t pos = 0;
	size_t n = 0;

	while (file.len - pos >= 24)
	{
		const uint64_t size = le64_at(file, pos + 16);
		if (size < 24 || size > file.len - pos)
		{
			return 0;
		}
		n += is(file, pos, xmp_id) ? 1u : 0u;
		pos += (size_t)size;
	}
	return n;
}

/* The Rating a packet's text holds; otherwise when it holds none. */
static int32_t packet_rating(dd_test* t, dd_string text, int32_t otherwise)
{
	lf_xmp_meta* meta = lft_xmp_parsed(t, text);
	int32_t rating = otherwise;
	if (meta != NULL)
	{
		(void)lf_xmp_get_property_int(meta, LF_XMP_NS_XMP, dd_string_cstr("Rating"), &rating, NULL);
	}
	return rating;
}

/* The rating in the first packet after the data, the one readers take. */
static int32_t ffmpeg_rating(dd_test* t, dd_view_u8 file)
{
	size_t pos = 0;
	bool after_data = false;

	while (file.len - pos >= 24)
	{
		const uint64_t size = le64_at(file, pos + 16);
		if (size < 24 || size > file.len - pos)
		{
			return -99;
		}
		if (after_data && is(file, pos, xmp_id))
		{
			return packet_rating(t, dd_string_of_bytes(bytes_at(file, pos + 24, (size_t)size - 24)), -98);
		}
		after_data = after_data || is(file, pos, data_id);
		pos += (size_t)size;
	}
	return -100;
}

static int32_t rating_of(dd_test* t, dd_view_u8 file)
{
	const lf_packet_result* packet = lft_read_packet(t, file);
	dd_string text;

	if (packet == NULL || packet->readable == 0)
	{
		return -101;
	}
	text = lft_block_text(&packet->block, packet->packet);
	return text.len == 0 ? -100 : packet_rating(t, text, -99);
}

static bool media_kept(dd_view_u8 file)
{
	return lft_contains(file, media());
}

/* What the header holds, read the way a player reads it. */
typedef struct header_view
{
	uint64_t header_size;
	uint32_t count;
	uint64_t file_size;
	uint64_t created;
	dd_view_u8 description_fields[10];
	size_t description_count;
	dd_view_u8 categories[8];
	size_t category_count;
	bool has_shared_rating;
	uint32_t shared_rating;
	uint64_t padding;
} header_view;

static void read_extended_content(header_view* v, dd_view_u8 file, size_t pos)
{
	const size_t n = le16_at(file, pos + 24);
	size_t at = pos + 26;
	size_t i;

	for (i = 0; i < n; ++i)
	{
		const size_t name_length = le16_at(file, at);
		const dd_view_u8 name = bytes_at(file, at + 2, name_length);
		const size_t value_at = at + 2 + name_length + 4;
		const size_t value_length = le16_at(file, value_at - 2);
		const dd_view_u8 value = bytes_at(file, value_at, value_length);

		if (lft_same(name, utf16z("WM/Category")))
		{
			if (v->category_count < sizeof v->categories / sizeof v->categories[0])
			{
				v->categories[v->category_count] = value;
			}
			++v->category_count;
		}
		if (lft_same(name, utf16z("WM/SharedUserRating")))
		{
			v->has_shared_rating = true;
			v->shared_rating = value.len >= 4 ? lf_load_le32(value.p) : 0;
		}
		at = value_at + value_length;
	}
}

static header_view read_header(dd_view_u8 file)
{
	header_view v;
	size_t pos = 30;

	memset(&v, 0, sizeof v);
	v.header_size = le64_at(file, 16);
	v.count = le32_at(file, 24);

	while (pos + 24 <= v.header_size && pos + 24 <= file.len)
	{
		const size_t size = (size_t)le64_at(file, pos + 16);
		if (size < 24)
		{
			break;
		}

		if (is(file, pos, file_properties_id))
		{
			v.file_size = le64_at(file, pos + 40);
			v.created = le64_at(file, pos + 48);
		}
		else if (is(file, pos, content_description_id))
		{
			size_t at = pos + 34;
			size_t i;
			for (i = 0; i < 5; ++i)
			{
				const size_t length = le16_at(file, pos + 24 + 2 * i);
				if (v.description_count < sizeof v.description_fields / sizeof v.description_fields[0])
				{
					v.description_fields[v.description_count++] = bytes_at(file, at, length);
				}
				at += length;
			}
		}
		else if (is(file, pos, extended_content_id))
		{
			read_extended_content(&v, file, pos);
		}
		else if (is(file, pos, header_extension_id))
		{
			size_t at = pos + 46;
			while (at + 24 <= pos + size)
			{
				const uint64_t object_size = le64_at(file, at + 16);
				if (is(file, at, padding_id))
				{
					v.padding += object_size;
				}
				if (object_size == 0)
				{
					break;
				}
				at += (size_t)object_size;
			}
		}
		else if (is(file, pos, padding_id))
		{
			v.padding += size;
		}
		pos += size;
	}
	return v;
}

static lf_metadata_update with_packet(const lf_xmp_meta* packet)
{
	lf_metadata_update u;
	memset(&u, 0, sizeof u);
	u.xmp = packet;
	return u;
}

static lf_metadata_update everything(const lf_xmp_meta* meta)
{
	lf_metadata_update u = with_packet(meta);
	u.legacy.has_title = true;
	u.legacy.title = dd_string_cstr("New title");
	u.legacy.has_creators = true;
	u.legacy.creators = lft_strings(2, "Ann", "Bob");
	u.legacy.has_copyright = true;
	u.legacy.copyright = dd_string_cstr("(c) someone");
	/* The description stays in the packet; the comment is the Content Description's Description. */
	u.legacy.has_description = true;
	u.legacy.description = dd_string_cstr("A description");
	u.legacy.has_comment = true;
	u.legacy.comment = dd_string_cstr("A comment");
	u.legacy.has_keywords = true;
	u.legacy.keywords = lft_strings(2, "beach", "Z\xC3\xBCrich");
	u.legacy.has_rating = true;
	u.legacy.rating = 4;
	u.legacy.has_date_digitized = true;
	u.legacy.date_digitized = dd_string_cstr("1601-01-02T00:00:01Z");
	return u;
}

static void an_asf_is_told_apart_by_its_header_object(dd_test* t)
{
	lft_begin(t);
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_ASF, (uint32_t)lf_detect_file_format(make_asf(t, 0, 0, NULL, 0)));
	DD_EXPECT(t, lf_can_update(LF_FILE_FORMAT_ASF));
	lft_end(t);
}

static void an_asf_gains_its_packet_in_an_object_appended_after_everything(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	written result;

	lft_begin(t);
	original = make_asf(t, 0, 0, NULL, 0);
	u = with_packet(rated(t, 4));
	result = update(t, original, &u);

	DD_EXPECT(t, lf_write_plan_patchable(&result.plan));
	DD_EXPECT(t, !lf_write_plan_in_place(&result.plan));
	DD_EXPECT_EQ_I64(t, 4, rating_of(t, result.file));
	DD_EXPECT_EQ_I64(t, 4, ffmpeg_rating(t, result.file));
	DD_EXPECT_STR(t, "header,data,index,xmp", top_level(result.file));
	DD_EXPECT_EQ_U64(t, result.file.len, read_header(result.file).file_size);
	DD_EXPECT(t, media_kept(result.file));
	lft_end(t);
}

static void an_asf_packet_that_fits_is_patched_where_it_lies(dd_test* t)
{
	lf_metadata_update u;
	lf_metadata_update v;
	written once;
	written twice;

	lft_begin(t);
	u = with_packet(rated(t, 2));
	once = update(t, make_asf(t, 0, 0, NULL, 0), &u);
	v = with_packet(rated(t, 5));
	twice = update(t, once.file, &v);

	DD_EXPECT(t, lf_write_plan_in_place(&twice.plan));
	DD_EXPECT_EQ_U64(t, once.file.len, twice.file.len);
	DD_EXPECT_EQ_I64(t, 5, rating_of(t, twice.file));
	lft_end(t);
}

static void an_asf_packet_that_outgrows_its_object_moves_to_the_end(dd_test* t)
{
	static const int32_t one[] = {1};
	dd_view_u8 original;
	lf_metadata_update u;
	written result;

	lft_begin(t);
	original = make_asf(t, 0, 0, one, 1);
	u = with_packet(rated_and_long(t, 2));
	result = update(t, original, &u);

	DD_EXPECT(t, lf_write_plan_patchable(&result.plan));
	DD_EXPECT_STR(t, "header,data,index,padding,xmp", top_level(result.file));
	DD_EXPECT_EQ_I64(t, 2, rating_of(t, result.file));
	DD_EXPECT_EQ_I64(t, 2, ffmpeg_rating(t, result.file));
	DD_EXPECT_EQ_U64(t, result.file.len, read_header(result.file).file_size);
	lft_end(t);
}

static void an_asf_header_takes_an_edit_s_fields_into_its_padding(dd_test* t)
{
	lf_xmp_meta* meta;
	dd_view_u8 original;
	lf_metadata_update u;
	lf_metadata_update v;
	written result;
	written again;
	header_view header;
	header_view again_header;

	lft_begin(t);
	original = make_asf(t, CONTENT_DESCRIPTION, 2048, NULL, 0);
	meta = rated(t, 4);
	u = everything(meta);
	result = update(t, original, &u);

	DD_EXPECT(t, lf_write_plan_patchable(&result.plan));
	header = read_header(result.file);
	DD_EXPECT_EQ_U64(t, read_header(original).header_size, header.header_size);
	DD_EXPECT(t, header.padding > 0 && header.padding < 2048);

	DD_EXPECT_EQ_U64(t, 5, header.description_count);
	if (header.description_count == 5)
	{
		DD_EXPECT_BYTES(t, utf16z("New title"), header.description_fields[0]);
		DD_EXPECT_BYTES(t, utf16z("Ann; Bob"), header.description_fields[1]);
		DD_EXPECT_BYTES(t, utf16z("(c) someone"), header.description_fields[2]);
		DD_EXPECT_BYTES(t, utf16z("A comment"), header.description_fields[3]);
		DD_EXPECT_BYTES(t, utf16z("PG"), header.description_fields[4]);
	}

	DD_EXPECT_EQ_U64(t, 2, header.category_count);
	if (header.category_count == 2)
	{
		DD_EXPECT_BYTES(t, utf16z("beach"), header.categories[0]);
		DD_EXPECT_BYTES(t, utf16z("Z\xC3\xBCrich"), header.categories[1]);
	}
	DD_EXPECT(t, header.has_shared_rating && header.shared_rating == 75);
	DD_EXPECT_EQ_U64(t, UINT64_C(86401) * 10000000, header.created);
	DD_EXPECT_EQ_U64(t, result.file.len, header.file_size);
	DD_EXPECT(t, media_kept(result.file));

	/* A second edit's rating, the same size, changes only its value. */
	v = with_packet(meta);
	v.legacy.has_rating = true;
	v.legacy.rating = 5;
	again = update(t, result.file, &v);
	DD_EXPECT(t, lf_write_plan_in_place(&again.plan));
	again_header = read_header(again.file);
	DD_EXPECT(t, again_header.has_shared_rating && again_header.shared_rating == 99);
	DD_EXPECT_EQ_U64(t, 2, again_header.category_count);
	lft_end(t);
}

static void an_asf_header_without_room_is_rewritten_in_one_pass_with_room_for_the_next_edit(dd_test* t)
{
	static const int32_t one[] = {1};
	lf_xmp_meta* meta;
	dd_view_u8 original;
	lf_metadata_update u;
	lf_metadata_update v;
	written result;
	written again;
	header_view header;
	header_view fields;

	lft_begin(t);
	original = make_asf(t, CONTENT_DESCRIPTION, 0, one, 1);
	meta = rated(t, 3);
	u = everything(meta);
	result = update(t, original, &u);

	DD_EXPECT(t, lf_write_plan_ok(&result.plan));
	DD_EXPECT(t, !lf_write_plan_patchable(&result.plan));
	DD_EXPECT(t, media_kept(result.file));
	DD_EXPECT_STR(t, "header,data,index,xmp", top_level(result.file));
	DD_EXPECT_EQ_I64(t, 3, rating_of(t, result.file));

	header = read_header(result.file);
	DD_EXPECT(t, header.header_size > read_header(original).header_size);
	DD_EXPECT(t, header.padding >= 2048);
	DD_EXPECT_EQ_U64(t, result.file.len, header.file_size);

	v = with_packet(meta);
	v.legacy.has_title = true;
	v.legacy.title = dd_string_cstr("Another title");
	v.legacy.has_keywords = true;
	v.legacy.keywords = lft_strings(3, "one", "two", "three");
	again = update(t, result.file, &v);
	DD_EXPECT(t, lf_write_plan_in_place(&again.plan));
	fields = read_header(again.file);
	DD_EXPECT(t, fields.description_count != 0 && lft_same(fields.description_fields[0], utf16z("Another title")));
	lft_end(t);
}

static void an_interrupted_asf_update_leaves_a_file_that_reads_whole(dd_test* t)
{
	static const int32_t one[] = {1};
	dd_view_u8 original;
	lf_metadata_update u;
	lf_write_plan plan;
	lft_recording* live;
	lft_views states = {NULL, 0};
	size_t i;

	lft_begin(t);
	original = make_asf(t, CONTENT_DESCRIPTION, 2048, one, 1);
	u = everything(rated_and_long(t, 2));
	plan = plan_of(original, &u);
	DD_EXPECT(t, lf_write_plan_patchable(&plan));

	live = (lft_recording*)dd_arena_alloc(lft_arena(), sizeof(lft_recording), _Alignof(lft_recording));
	if (DD_EXPECT(t, live != NULL))
	{
		lft_recording_init(live, original);
		DD_EXPECT_OK(t, lf_write_in_place(&live->reader, &live->writer, &plan, NULL));
		states = lft_interrupted_states(original, live->writes, live->write_count);
	}
	DD_EXPECT(t, states.len > 4);

	for (i = 0; i < states.len; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const dd_view_u8 state = states.p[i];
		const int32_t rating = rating_of(t, state);

		DD_EXPECT(t, top_level(state).len != 0);
		DD_EXPECT(t, media_kept(state));
		DD_EXPECT(t, rating == 1 || rating == 2);
		DD_EXPECT_EQ_I64(t, rating, ffmpeg_rating(t, state));
		dd_arena_restore(lft_arena(), mark);
	}
	if (states.len != 0)
	{
		DD_EXPECT_EQ_I64(t, 2, rating_of(t, states.p[states.len - 1]));
	}
	lft_end(t);
}

static void an_asf_update_turns_packets_after_the_first_into_padding(dd_test* t)
{
	static const int32_t two_packets[] = {1, 3};
	dd_view_u8 original;
	lf_metadata_update u;
	written result;

	lft_begin(t);
	original = make_asf(t, 0, 0, two_packets, 2);
	DD_EXPECT_EQ_I64(t, 1, rating_of(t, original));

	u = with_packet(rated(t, 2));
	result = update(t, original, &u);
	DD_EXPECT_EQ_U64(t, 1, packet_objects(result.file));
	DD_EXPECT_EQ_I64(t, 2, rating_of(t, result.file));
	DD_EXPECT_EQ_I64(t, 2, ffmpeg_rating(t, result.file));
	lft_end(t);
}

static void a_broadcast_asf_keeps_the_date_and_size_it_does_not_know(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	written result;
	header_view header;

	lft_begin(t);
	original = make_asf(t, BROADCAST, 2048, NULL, 0);
	u = everything(rated(t, 4));
	result = update(t, original, &u);

	header = read_header(result.file);
	DD_EXPECT_EQ_U64(t, 0, header.created);
	DD_EXPECT_EQ_U64(t, read_header(original).file_size, header.file_size);
	DD_EXPECT(t, header.has_shared_rating && header.shared_rating == 75);
	lft_end(t);
}

static const dd_test_case asf_write_cases[] = {
	{"an_asf_is_told_apart_by_its_header_object", an_asf_is_told_apart_by_its_header_object},
	{"an_asf_gains_its_packet_in_an_object_appended_after_everything",
     an_asf_gains_its_packet_in_an_object_appended_after_everything},
	{"an_asf_packet_that_fits_is_patched_where_it_lies", an_asf_packet_that_fits_is_patched_where_it_lies},
	{"an_asf_packet_that_outgrows_its_object_moves_to_the_end",
     an_asf_packet_that_outgrows_its_object_moves_to_the_end},
	{"an_asf_header_takes_an_edit_s_fields_into_its_padding", an_asf_header_takes_an_edit_s_fields_into_its_padding},
	{"an_asf_header_without_room_is_rewritten_in_one_pass_with_room_for_the_next_edit",
     an_asf_header_without_room_is_rewritten_in_one_pass_with_room_for_the_next_edit},
	{"an_interrupted_asf_update_leaves_a_file_that_reads_whole",
     an_interrupted_asf_update_leaves_a_file_that_reads_whole},
	{"an_asf_update_turns_packets_after_the_first_into_padding",
     an_asf_update_turns_packets_after_the_first_into_padding},
	{"a_broadcast_asf_keeps_the_date_and_size_it_does_not_know",
     a_broadcast_asf_keeps_the_date_and_size_it_does_not_know},
};

const dd_test_suite lf_asf_write_suite = {"asf_write", asf_write_cases,
                                          sizeof asf_write_cases / sizeof asf_write_cases[0]};
