// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Tests for writing RIFF (WAV, AVI), MPEG audio (ID3v2) and FLV files. Each checks the bytes a reader of the
// format looks at - FFmpeg's places in particular - and that the media never moves where the format's offsets would
// break.

#include "lf_test_support.h"

#include "lf_base.h"
#include "libfiles/identify.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <stdint.h>
#include <string.h>

static const size_t npos = SIZE_MAX;

static dd_view_u8 media(void)
{
	return lft_fill(64, 0xAB);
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

/* A serialized packet with its Rating set. */
static dd_view_u8 packet_rated(dd_test* t, int32_t rating)
{
	const lf_xmp_meta* meta = rated(t, rating);
	const dd_string text = meta != NULL ? lft_serialized(meta, NULL) : dd_string_make(NULL, 0);
	return lft_bytes(text.p, text.len);
}

static lf_metadata_update packet_update(const lf_xmp_meta* packet)
{
	lf_metadata_update u;
	memset(&u, 0, sizeof u);
	u.xmp = packet;
	return u;
}

static lf_metadata_update no_update(void)
{
	return packet_update(NULL);
}

static int32_t rating_of(dd_test* t, dd_view_u8 file)
{
	const lf_packet_result* packet = lft_read_packet(t, file);
	dd_string text;
	lf_xmp_meta* meta;
	int32_t rating = -99;

	if (packet == NULL || packet->readable == 0)
	{
		return -101;
	}
	text = lft_block_text(&packet->block, packet->packet);
	if (text.len == 0)
	{
		return -100;
	}
	meta = lft_xmp_parsed(t, text);
	if (meta != NULL)
	{
		(void)lf_xmp_get_property_int(meta, LF_XMP_NS_XMP, dd_string_cstr("Rating"), &rating, NULL);
	}
	return rating;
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

/* Where needle is in file at or after from; npos when it is not. */
static size_t find_bytes(dd_view_u8 file, dd_view_u8 needle, size_t from)
{
	size_t i;
	if (needle.len == 0 || from > file.len || file.len - from < needle.len)
	{
		return npos;
	}
	for (i = from; i <= file.len - needle.len; ++i)
	{
		if (memcmp(file.p + i, needle.p, needle.len) == 0)
		{
			return i;
		}
	}
	return npos;
}

static size_t find_text(dd_view_u8 file, const char* text, size_t from)
{
	return find_bytes(file, lft_text(text), from);
}

static bool holds_media_at(dd_view_u8 file, size_t at)
{
	const dd_view_u8 m = media();
	return at <= file.len && file.len - at >= m.len && memcmp(file.p + at, m.p, m.len) == 0;
}

/* The bytes [at, at + len) of a file; empty past its end. */
static dd_view_u8 bytes_at(dd_view_u8 b, size_t at, size_t len)
{
	return at <= b.len && len <= b.len - at ? dd_view_u8_make(b.p + at, len) : dd_view_u8_make(NULL, 0);
}

static uint32_t fourcc(const char* s)
{
	return lf_load_be32((const uint8_t*)s);
}

/* The text with its terminating NUL. */
static dd_view_u8 ztext(const char* s)
{
	return lft_cat(2, lft_str(s), lft_zeros(1));
}

/* ---- RIFF
   ---------------------------------------------------------------------------------------------------------- */

static dd_view_u8 riff_chunk(const char* id, dd_view_u8 payload)
{
	return lft_riff_chunk_of(id, payload);
}

static dd_view_u8 riff_list(const char* type, const dd_view_u8* children, size_t n)
{
	return riff_chunk("LIST", lft_cat(2, lft_lit(type, 4), lft_join(children, n)));
}

static dd_view_u8 riff_form(const char* type, const dd_view_u8* children, size_t n)
{
	return riff_chunk("RIFF", lft_cat(2, lft_lit(type, 4), lft_join(children, n)));
}

static dd_view_u8 make_wav(const dd_view_u8* extra, size_t extra_count, bool info)
{
	dd_view_u8 children[8];
	size_t n = 0;
	size_t i;

	children[n++] = riff_chunk("fmt ", lft_fill(16, 1));
	if (info)
	{
		const dd_view_u8 isft = riff_chunk("ISFT", ztext("Lavf"));
		children[n++] = riff_list("INFO", &isft, 1);
	}
	children[n++] = riff_chunk("data", media());
	for (i = 0; i < extra_count && n < sizeof children / sizeof children[0]; ++i)
	{
		children[n++] = extra[i];
	}
	return riff_form("WAVE", children, n);
}

typedef struct riff_chunk_at
{
	uint32_t name; /* the id, or a list's type */
	size_t at;
} riff_chunk_at;

typedef struct info_field
{
	uint32_t key;
	dd_view_u8 value;
} info_field;

/* The file as a reader walks it. */
typedef struct riff_view
{
	bool whole;               /* every form reads within the size it declares */
	bool exact;               /* and the file ends where they do */
	riff_chunk_at chunks[32]; /* at the top of every form */
	size_t chunk_count;
	info_field info[16]; /* the INFO a reader takes */
	size_t info_count;
	size_t movi;
} riff_view;

static void set_info(riff_view* v, uint32_t key, dd_view_u8 value)
{
	size_t i = 0;
	while (i < v->info_count && v->info[i].key != key)
	{
		++i;
	}
	if (i < sizeof v->info / sizeof v->info[0])
	{
		v->info[i].key = key;
		v->info[i].value = value;
		v->info_count += i == v->info_count ? 1u : 0u;
	}
}

static void read_info(riff_view* v, dd_view_u8 file, size_t at, size_t size)
{
	size_t i = at + 12;
	while (i + 8 <= at + 8 + size)
	{
		const uint32_t key = lf_load_be32(file.p + i);
		const size_t n = lf_load_le32(file.p + i + 4);
		dd_view_u8 value = bytes_at(file, i + 8, n);
		while (value.len != 0 && value.p[value.len - 1] == 0)
		{
			--value.len;
		}
		set_info(v, key, value);
		i += 8 + n + (n & 1);
	}
}

/* The file as a reader walks it, each form within the size it declares. */
static riff_view walk_riff(dd_view_u8 file, bool info_before_movi_only)
{
	riff_view v;
	size_t pos = 0;

	memset(&v, 0, sizeof v);
	while (file.len - pos >= 12 && memcmp(file.p + pos, "RIFF", 4) == 0)
	{
		const size_t form_end = pos + 8 + lf_load_le32(file.p + pos + 4);
		size_t at = pos + 12;

		if (form_end > file.len)
		{
			return v;
		}
		while (at <= form_end && form_end - at >= 8)
		{
			const uint32_t id = lf_load_be32(file.p + at);
			const size_t size = lf_load_le32(file.p + at + 4);
			uint32_t type;

			if (size > form_end - at - 8)
			{
				return v;
			}
			type = size >= 4 ? lf_load_be32(file.p + at + 8) : 0;
			if (id == fourcc("LIST") && type == fourcc("movi"))
			{
				v.movi = at;
			}
			if (id == fourcc("LIST") && type == fourcc("INFO") && (!info_before_movi_only || v.movi == 0))
			{
				read_info(&v, file, at, size);
			}
			if (v.chunk_count < sizeof v.chunks / sizeof v.chunks[0])
			{
				v.chunks[v.chunk_count].name = id == fourcc("LIST") ? type : id;
				v.chunks[v.chunk_count].at = at;
				++v.chunk_count;
			}
			at += 8 + size + (size & 1);
		}
		pos = form_end + (form_end & 1);
	}
	v.whole = true;
	v.exact = pos >= file.len - (file.len < 1 ? file.len : 1);
	return v;
}

static dd_string field(const riff_view* v, const char* key)
{
	size_t i;
	for (i = 0; i < v->info_count; ++i)
	{
		if (v->info[i].key == fourcc(key))
		{
			return dd_string_of_bytes(v->info[i].value);
		}
	}
	return dd_string_make(NULL, 0);
}

static bool has_field(const riff_view* v, const char* key)
{
	size_t i;
	for (i = 0; i < v->info_count; ++i)
	{
		if (v->info[i].key == fourcc(key))
		{
			return true;
		}
	}
	return false;
}

static size_t count_chunks(const riff_view* v, const char* name)
{
	size_t n = 0;
	size_t i;
	for (i = 0; i < v->chunk_count; ++i)
	{
		n += v->chunks[i].name == fourcc(name) ? 1u : 0u;
	}
	return n;
}

/* Where the first chunk of name starts; npos when there is none. */
static size_t first_chunk(const riff_view* v, const char* name)
{
	size_t i;
	for (i = 0; i < v->chunk_count; ++i)
	{
		if (v->chunks[i].name == fourcc(name))
		{
			return v->chunks[i].at;
		}
	}
	return npos;
}

static dd_view_u8 make_avi(bool info_with_junk, const dd_view_u8* before_movi, size_t before_count,
                           const dd_view_u8* hdrl_extra, size_t extra_count)
{
	dd_view_u8 hdrl[4];
	dd_view_u8 children[8];
	dd_view_u8 frame;
	size_t h = 0;
	size_t n = 0;
	size_t i;

	hdrl[h++] = riff_chunk("avih", lft_fill(56, 2));
	for (i = 0; i < extra_count && h < sizeof hdrl / sizeof hdrl[0]; ++i)
	{
		hdrl[h++] = hdrl_extra[i];
	}
	children[n++] = riff_list("hdrl", hdrl, h);
	if (info_with_junk)
	{
		const dd_view_u8 isft = riff_chunk("ISFT", ztext("Lavf"));
		children[n++] = riff_list("INFO", &isft, 1);
		children[n++] = riff_chunk("JUNK", lft_fill(400, 0xEE));
	}
	for (i = 0; i < before_count && n < sizeof children / sizeof children[0] - 2; ++i)
	{
		children[n++] = before_movi[i];
	}
	frame = riff_chunk("00dc", media());
	children[n++] = riff_list("movi", &frame, 1);
	children[n++] = riff_chunk("idx1", lft_fill(16, 3));
	return riff_form("AVI ", children, n);
}

/* ---- ID3
   ----------------------------------------------------------------------------------------------------------- */

static dd_view_u8 id3_frame(uint32_t version, const char* id, dd_view_u8 body)
{
	return lft_id3_frame(version, id, body, 0, false);
}

/* A text frame's body: ISO-8859-1, then the text. */
static dd_view_u8 latin1(const char* text)
{
	return lft_cat(2, lft_zeros(1), lft_str(text));
}

static dd_view_u8 mpeg_audio(void)
{
	lft_buf b = lft_builder();
	size_t i;
	for (i = 0; i < 4; ++i)
	{
		lft_put_be32(&b, 0xFFFB9064u);
		lft_put(&b, media());
	}
	return lft_buf_view(&b);
}

static dd_view_u8 make_mp3(uint32_t version, const dd_view_u8* frames, size_t count, size_t padding, uint32_t flags)
{
	return lft_cat(2, lft_id3_tag(version, frames, count, padding, flags), mpeg_audio());
}

typedef struct id3_frame_view
{
	uint32_t id;
	dd_view_u8 body;
} id3_frame_view;

typedef struct id3_frame_list
{
	uint32_t version;
	size_t total; /* the tag's size, its header with it */
	id3_frame_view frames[16];
	size_t count;
} id3_frame_list;

static size_t syncsafe_at(dd_view_u8 b, size_t at)
{
	return b.len >= 4 && at <= b.len - 4
	           ? (size_t)b.p[at] << 21 | (size_t)b.p[at + 1] << 14 | (size_t)b.p[at + 2] << 7 | (size_t)b.p[at + 3]
	           : 0;
}

static id3_frame_list id3_frames(dd_view_u8 file)
{
	id3_frame_list out;
	size_t pos = 10;

	memset(&out, 0, sizeof out);
	if (file.len < 10)
	{
		return out;
	}
	out.version = file.p[3];
	out.total = 10 + syncsafe_at(file, 6);
	while (pos + 10 <= out.total && pos + 10 <= file.len && file.p[pos] != 0)
	{
		const size_t size = out.version == 4 ? syncsafe_at(file, pos + 4) : lf_load_be32(file.p + pos + 4);
		if (out.count < sizeof out.frames / sizeof out.frames[0])
		{
			out.frames[out.count].id = lf_load_be32(file.p + pos);
			out.frames[out.count].body = bytes_at(file, pos + 10, size);
			++out.count;
		}
		pos += 10 + size;
	}
	return out;
}

static const id3_frame_view* frame_of(const id3_frame_list* list, const char* id)
{
	size_t i;
	for (i = 0; i < list->count; ++i)
	{
		if (list->frames[i].id == fourcc(id))
		{
			return &list->frames[i];
		}
	}
	return NULL;
}

/* ---- FLV
   ----------------------------------------------------------------------------------------------------------- */

static dd_view_u8 amf_name(const char* s)
{
	return lft_cat(2, lft_be16((uint32_t)strlen(s)), lft_str(s));
}

static dd_view_u8 amf_number(double v)
{
	uint64_t bits;
	memcpy(&bits, &v, sizeof bits);
	return lft_cat(2, lft_zeros(1), lft_be64(bits));
}

static double amf_number_at(dd_view_u8 file, size_t at)
{
	uint64_t bits = 0;
	double v;
	if (file.len >= 8 && at <= file.len - 8)
	{
		bits = (uint64_t)lf_load_be32(file.p + at) << 32 | lf_load_be32(file.p + at + 4);
	}
	memcpy(&v, &bits, sizeof v);
	return v;
}

static dd_view_u8 flv_tag(uint32_t type, uint32_t timestamp, dd_view_u8 data)
{
	return lft_cat(6, lft_u8s(1, (int)type), lft_be24((uint32_t)data.len), lft_be24(timestamp), lft_zeros(4), data,
	               lft_be32((uint32_t)(11 + data.len)));
}

/* onMetaData with the positions of the two video tags, and the file's size. */
static dd_view_u8 flv_meta(double p1, double p2, double size)
{
	lft_buf m = lft_builder();

	lft_put_u8(&m, 2);
	lft_put(&m, amf_name("onMetaData"));
	lft_put_u8(&m, 8);
	lft_put_be32(&m, 3);
	lft_put(&m, amf_name("duration"));
	lft_put(&m, amf_number(0.08));
	lft_put(&m, amf_name("filesize"));
	lft_put(&m, amf_number(size));
	lft_put(&m, amf_name("keyframes"));
	lft_put_u8(&m, 3);
	lft_put(&m, amf_name("times"));
	lft_put_u8(&m, 10);
	lft_put_be32(&m, 2);
	lft_put(&m, amf_number(0));
	lft_put(&m, amf_number(0.04));
	lft_put(&m, amf_name("filepositions"));
	lft_put_u8(&m, 10);
	lft_put_be32(&m, 2);
	lft_put(&m, amf_number(p1));
	lft_put(&m, amf_number(p2));
	lft_put_be16(&m, 0);
	lft_put_u8(&m, 9);
	lft_put_be16(&m, 0);
	lft_put_u8(&m, 9);
	return flv_tag(18, 0, lft_buf_view(&m));
}

/* An FLV of two video tags, and when with_meta an onMetaData before them that holds their positions and the file's
   size. */
static dd_view_u8 make_flv(bool with_meta)
{
	const dd_view_u8 header = lft_cat(4, lft_str("FLV"), lft_u8s(2, 1, 1), lft_be32(9), lft_be32(0));
	const dd_view_u8 first_video = flv_tag(9, 0, media());
	const dd_view_u8 second_video = flv_tag(9, 40, media());
	size_t first;
	size_t second;
	size_t total;

	if (!with_meta)
	{
		return lft_cat(3, header, first_video, second_video);
	}
	/* Sized first, then filled, since the positions it holds depend on its own size. */
	first = header.len + flv_meta(0, 0, 0).len;
	second = first + first_video.len;
	total = second + second_video.len;
	return lft_cat(4, header, flv_meta((double)first, (double)second, (double)total), first_video, second_video);
}

typedef struct flv_tag_at
{
	uint32_t type;
	size_t at;
} flv_tag_at;

typedef struct flv_view
{
	bool whole;
	flv_tag_at tags[16];
	size_t count;
} flv_view;

/* The tags as a player walks them, each size field checked against the tag before it. */
static flv_view walk_flv(dd_view_u8 file)
{
	flv_view v;
	size_t pos;

	memset(&v, 0, sizeof v);
	if (file.len < 9)
	{
		return v;
	}
	pos = lf_load_be32(file.p + 5);
	if (pos > file.len || file.len - pos < 4 || lf_load_be32(file.p + pos) != 0)
	{
		return v;
	}
	pos += 4;
	while (pos + 15 <= file.len)
	{
		const size_t size = (size_t)file.p[pos + 1] << 16 | (size_t)file.p[pos + 2] << 8 | (size_t)file.p[pos + 3];
		if (pos + 11 + size + 4 > file.len || lf_load_be32(file.p + pos + 11 + size) != 11 + size)
		{
			return v;
		}
		if (v.count < sizeof v.tags / sizeof v.tags[0])
		{
			v.tags[v.count].type = file.p[pos];
			v.tags[v.count].at = pos;
			++v.count;
		}
		pos += 11 + size + 4;
	}
	v.whole = pos == file.len;
	return v;
}

/* ---- RIFF
   ---------------------------------------------------------------------------------------------------------- */

static void riff_and_mpeg_audio_and_flv_are_told_apart(dd_test* t)
{
	dd_view_u8 rmid_data;

	lft_begin(t);
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_RIFF, (uint32_t)lf_detect_file_format(make_wav(NULL, 0, false)));
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_RIFF, (uint32_t)lf_detect_file_format(make_avi(false, NULL, 0, NULL, 0)));
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_MP3, (uint32_t)lf_detect_file_format(make_mp3(3, NULL, 0, 10, 0)));
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_MP3, (uint32_t)lf_detect_file_format(mpeg_audio()));
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_FLV, (uint32_t)lf_detect_file_format(make_flv(true)));
	rmid_data = riff_chunk("data", media());
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_UNKNOWN, (uint32_t)lf_detect_file_format(riff_form("RMID", &rmid_data, 1)));
	lft_end(t);
}

static void a_wav_gains_its_packet_and_info_at_the_end_of_its_form(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	lf_metadata_update again;
	written result;
	written twice;
	riff_view v;

	lft_begin(t);
	original = make_wav(NULL, 0, false);
	u = packet_update(rated(t, 3));
	u.legacy.has_title = true;
	u.legacy.title = dd_string_cstr("Song");
	u.legacy.has_artist = true;
	u.legacy.artist = dd_string_cstr("Zo\xC3\xAB");

	result = update(t, original, &u);
	DD_EXPECT(t, lf_write_plan_patchable(&result.plan));
	DD_EXPECT(t, !lf_write_plan_in_place(&result.plan));

	v = walk_riff(result.file, false);
	DD_EXPECT(t, v.whole && v.exact);
	DD_EXPECT(t, holds_media_at(result.file, find_text(original, "data", 0) + 8));
	DD_EXPECT_EQ_U64(t, 1, count_chunks(&v, "_PMX"));
	DD_EXPECT_STR(t, "Song", field(&v, "INAM"));
	DD_EXPECT_STR(t, "Zo\xC3\xAB", field(&v, "IART"));
	DD_EXPECT_EQ_I64(t, 3, rating_of(t, result.file));

	/* The second packet fits the first. */
	again = packet_update(rated(t, 5));
	twice = update(t, result.file, &again);
	DD_EXPECT(t, lf_write_plan_in_place(&twice.plan));
	DD_EXPECT_EQ_I64(t, 5, rating_of(t, twice.file));
	lft_end(t);
}

static void a_wav_info_list_keeps_the_fields_an_edit_does_not_set(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	lf_metadata_update clear;
	written result;
	riff_view v;
	riff_view cleared;

	lft_begin(t);
	original = make_wav(NULL, 0, true);
	u = no_update();
	u.legacy.has_title = true;
	u.legacy.title = dd_string_cstr("Song");
	u.legacy.has_year = true;
	u.legacy.year = 1999;

	result = update(t, original, &u);
	v = walk_riff(result.file, false);
	DD_EXPECT(t, v.whole);
	DD_EXPECT_STR(t, "Lavf", field(&v, "ISFT"));
	DD_EXPECT_STR(t, "Song", field(&v, "INAM"));
	DD_EXPECT_STR(t, "1999", field(&v, "ICRD"));
	DD_EXPECT_EQ_U64(t, 1, count_chunks(&v, "INFO"));

	clear = no_update();
	clear.legacy.has_title = true;
	clear.legacy.title = dd_string_cstr("");
	cleared = walk_riff(update(t, result.file, &clear).file, false);
	DD_EXPECT(t, cleared.whole);
	DD_EXPECT(t, !has_field(&cleared, "INAM"));
	DD_EXPECT_STR(t, "Lavf", field(&cleared, "ISFT"));
	lft_end(t);
}

static void a_wav_s_display_title_follows_the_edit(dd_test* t)
{
	dd_view_u8 disp;
	dd_view_u8 original;
	lf_metadata_update u;
	written result;
	size_t disp_at;

	lft_begin(t);
	disp = riff_chunk("DISP", lft_cat(2, lft_le32(1), ztext("Old")));
	original = make_wav(&disp, 1, false);
	u = no_update();
	u.legacy.has_title = true;
	u.legacy.title = dd_string_cstr("A longer title");
	result = update(t, original, &u);

	DD_EXPECT(t, walk_riff(result.file, false).whole);
	DD_EXPECT(t, find_text(result.file, "A longer title", 0) != npos);
	disp_at = find_text(result.file, "DISP", find_text(original, "data", 0));
	DD_EXPECT(t, disp_at != npos);
	DD_EXPECT(t, disp_at != npos && find_text(result.file, "A longer title", disp_at) == disp_at + 12);
	lft_end(t);
}

static void an_avi_keeps_its_info_before_movi_and_its_packet_after(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	written result;
	riff_view v;
	size_t movi;
	size_t pmx;

	lft_begin(t);
	original = make_avi(true, NULL, 0, NULL, 0);
	movi = find_text(original, "movi", 0) - 8;
	u = packet_update(rated(t, 4));
	u.legacy.has_title = true;
	u.legacy.title = dd_string_cstr("A title long enough to grow the list");
	u.legacy.has_genre = true;
	u.legacy.genre = dd_string_cstr("Documentary");

	result = update(t, original, &u);
	DD_EXPECT(t, lf_write_plan_patchable(&result.plan));

	v = walk_riff(result.file, true);
	DD_EXPECT(t, v.whole && v.exact);
	DD_EXPECT_EQ_U64(t, movi, v.movi);
	DD_EXPECT(t, holds_media_at(result.file, find_text(original, "00dc", 0) + 8));
	DD_EXPECT_STR(t, "A title long enough to grow the list", field(&v, "INAM"));
	DD_EXPECT_STR(t, "Documentary", field(&v, "IGNR"));
	DD_EXPECT_STR(t, "Lavf", field(&v, "ISFT"));

	/* Readers take the first _PMX after movi. */
	pmx = first_chunk(&v, "_PMX");
	DD_EXPECT(t, pmx != npos && pmx > movi);
	DD_EXPECT_EQ_I64(t, 4, rating_of(t, result.file));
	lft_end(t);
}

static void an_avi_packet_before_movi_moves_after_it(dd_test* t)
{
	dd_view_u8 stale;
	dd_view_u8 original;
	lf_metadata_update u;
	written result;
	riff_view v;
	size_t pmx;

	lft_begin(t);
	stale = riff_chunk("_PMX", packet_rated(t, 1));
	original = make_avi(false, &stale, 1, NULL, 0);
	DD_EXPECT_EQ_I64(t, 1, rating_of(t, original));

	u = packet_update(rated(t, 2));
	result = update(t, original, &u);
	v = walk_riff(result.file, true);

	DD_EXPECT(t, v.whole);
	DD_EXPECT_EQ_U64(t, 1, count_chunks(&v, "_PMX"));
	pmx = first_chunk(&v, "_PMX");
	DD_EXPECT(t, pmx != npos && pmx > v.movi);
	DD_EXPECT_EQ_I64(t, 2, rating_of(t, result.file));
	lft_end(t);
}

static void an_avi_that_continues_in_further_forms_takes_only_what_fits(dd_test* t)
{
	dd_view_u8 frame;
	dd_view_u8 movi;
	dd_view_u8 avix;
	dd_view_u8 file;
	dd_view_u8 chunk;
	dd_slice_u8 first_form;
	lf_metadata_update u;
	lf_write_plan refused;
	written result;

	lft_begin(t);
	frame = riff_chunk("00dc", media());
	movi = riff_list("movi", &frame, 1);
	avix = riff_form("AVIX", &movi, 1);
	file = lft_cat(2, make_avi(false, NULL, 0, NULL, 0), avix);

	u = packet_update(rated(t, 2));
	refused = plan_of(file, &u);
	DD_EXPECT(t, !lf_write_plan_ok(&refused));

	/* A packet already after movi in the first form is patched. */
	chunk = riff_chunk("_PMX", packet_rated(t, 1));
	first_form = lft_dup(lft_cat(2, make_avi(false, NULL, 0, NULL, 0), chunk));
	if (first_form.len >= 8)
	{
		lft_poke_le32(first_form, 4, lf_load_le32(first_form.p + 4) + (uint32_t)chunk.len);
	}
	result = update(t, lft_cat(2, lft_view(first_form), avix), &u);
	DD_EXPECT(t, lf_write_plan_in_place(&result.plan));
	DD_EXPECT_EQ_I64(t, 2, rating_of(t, result.file));
	lft_end(t);
}

static void an_avi_s_idit_takes_the_original_date(dd_test* t)
{
	dd_view_u8 idit;
	dd_view_u8 original;
	lf_metadata_update u;
	written result;

	lft_begin(t);
	idit = riff_chunk("IDIT", ztext("Mon Jan 01 00:00:00 2001\n"));
	original = make_avi(false, NULL, 0, &idit, 1);
	u = no_update();
	u.legacy.has_date_original = true;
	u.legacy.date_original = dd_string_cstr("2008-12-06T13:58:13");

	result = update(t, original, &u);
	DD_EXPECT(t, lf_write_plan_in_place(&result.plan));
	DD_EXPECT(t, find_text(result.file, "Sat Dec 06 13:58:13 2008\n", 0) != npos);
	lft_end(t);
}

static void an_interrupted_riff_update_leaves_a_file_that_reads_whole(dd_test* t)
{
	static const dd_string long_title = DD_STR("A title long enough to grow the list");
	dd_view_u8 original;
	lf_metadata_update u;
	lf_write_plan plan;
	lft_recording* live;
	lft_views states = {NULL, 0};
	size_t movi;
	size_t i;

	lft_begin(t);
	original = make_avi(true, NULL, 0, NULL, 0);
	movi = find_text(original, "movi", 0) - 8;
	u = packet_update(rated(t, 4));
	u.legacy.has_title = true;
	u.legacy.title = long_title;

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
		const riff_view v = walk_riff(states.p[i], true);
		const int32_t rating = rating_of(t, states.p[i]);
		const dd_string title = field(&v, "INAM");

		DD_EXPECT(t, v.whole);
		DD_EXPECT_EQ_U64(t, movi, v.movi);
		DD_EXPECT(t, rating == -100 || rating == 4);
		DD_EXPECT(t, title.len == 0 || dd_string_eq(title, long_title));
		dd_arena_restore(lft_arena(), mark);
	}
	if (states.len != 0)
	{
		DD_EXPECT_EQ_I64(t, 4, rating_of(t, states.p[states.len - 1]));
	}
	lft_end(t);
}

/* ---- MPEG audio
   ---------------------------------------------------------------------------------------------------- */

static void an_mp3_without_a_tag_gains_one_with_room_for_the_next_edit(dd_test* t)
{
	dd_view_u8 audio;
	lf_metadata_update u;
	lf_metadata_update again;
	written result;
	written twice;
	id3_frame_list frames;
	const id3_frame_view* title;

	lft_begin(t);
	audio = mpeg_audio();
	u = packet_update(rated(t, 3));
	u.legacy.has_title = true;
	u.legacy.title = dd_string_cstr("Song");

	result = update(t, audio, &u);
	DD_EXPECT(t, lf_write_plan_ok(&result.plan));
	DD_EXPECT(t, !lf_write_plan_patchable(&result.plan));

	frames = id3_frames(result.file);
	DD_EXPECT_EQ_U64(t, 3, frames.version);
	DD_EXPECT(t, frames.total >= 10 + 2048);
	DD_EXPECT(t, lft_same(lft_cut(lft_from(result.file, frames.total), audio.len), audio));
	title = frame_of(&frames, "TIT2");
	DD_EXPECT(t, title != NULL && lft_same(title->body, latin1("Song")));
	DD_EXPECT_EQ_I64(t, 3, rating_of(t, result.file));

	again = packet_update(rated(t, 5));
	again.legacy.has_title = true;
	again.legacy.title = dd_string_cstr("Another song");
	twice = update(t, result.file, &again);
	DD_EXPECT(t, lf_write_plan_in_place(&twice.plan));
	DD_EXPECT_EQ_U64(t, result.file.len, twice.file.len);
	DD_EXPECT_EQ_I64(t, 5, rating_of(t, twice.file));
	lft_end(t);
}

/* The rating Windows Media Player keeps: a POPM frame whose owner is its own. */
static const id3_frame_view* windows_popm(const id3_frame_list* frames)
{
	const dd_view_u8 owner = lft_text("Windows Media Player 9 Series");
	size_t i;
	for (i = 0; i < frames->count; ++i)
	{
		if (frames->frames[i].id == fourcc("POPM") && lft_same(lft_cut(frames->frames[i].body, owner.len), owner))
		{
			return &frames->frames[i];
		}
	}
	return NULL;
}

static void an_mp3_tag_with_room_is_patched_keeping_the_frames_an_edit_does_not_own(dd_test* t)
{
	dd_view_u8 frames_in[5];
	dd_view_u8 original;
	lf_metadata_update u;
	written result;
	id3_frame_list frames;
	const id3_frame_view* wmp;
	const id3_frame_view* title;
	const id3_frame_view* tpe2;
	const id3_frame_view* tdrc;

	lft_begin(t);
	frames_in[0] = id3_frame(4, "PRIV", lft_cat(2, ztext("WM/Provider"), lft_str("AMG")));
	frames_in[1] = id3_frame(4, "POPM", lft_cat(3, ztext("someone@example.com"), lft_u8s(1, 10), lft_be32(0)));
	frames_in[2] = id3_frame(4, "COMM", lft_cat(4, lft_zeros(1), lft_str("eng"), ztext("iTunNORM"), lft_str(" 0000")));
	frames_in[3] = id3_frame(4, "COMM", lft_cat(4, lft_zeros(1), lft_str("eng"), lft_zeros(1), lft_str("Old comment")));
	frames_in[4] = id3_frame(4, "TIT2", latin1("Old"));
	original = make_mp3(4, frames_in, 5, 3000, 0);

	u = packet_update(rated(t, 4));
	u.legacy.has_rating = true;
	u.legacy.rating = 4;
	u.legacy.has_title = true;
	u.legacy.title = dd_string_cstr("Zo\xC3\xAB");
	u.legacy.has_comment = true;
	u.legacy.comment = dd_string_cstr("New comment");
	u.legacy.has_album_artist = true;
	u.legacy.album_artist = dd_string_cstr("Band");
	u.legacy.has_date_digitized = true;
	u.legacy.date_digitized = dd_string_cstr("1999-05-04T10:11:12");

	result = update(t, original, &u);
	DD_EXPECT(t, lf_write_plan_in_place(&result.plan));
	DD_EXPECT_EQ_U64(t, original.len, result.file.len);

	frames = id3_frames(result.file);
	DD_EXPECT_EQ_U64(t, 4, frames.version);
	DD_EXPECT(t, find_bytes(result.file, frames_in[0], 0) != npos);
	DD_EXPECT(t, find_bytes(result.file, frames_in[1], 0) != npos);
	DD_EXPECT(t, find_bytes(result.file, frames_in[2], 0) != npos);
	DD_EXPECT(t, find_text(result.file, "Old comment", 0) == npos);

	wmp = windows_popm(&frames);
	DD_EXPECT(t, wmp != NULL && wmp->body.len == 30 + 5 && wmp->body.p[30] == 196);

	title = frame_of(&frames, "TIT2");
	DD_EXPECT(t, title != NULL && title->body.len >= 3 && title->body.p[0] == 1 && title->body.p[1] == 0xFF &&
	                 title->body.p[2] == 0xFE);
	tpe2 = frame_of(&frames, "TPE2");
	DD_EXPECT(t, tpe2 != NULL && lft_same(tpe2->body, latin1("Band")));
	tdrc = frame_of(&frames, "TDRC");
	DD_EXPECT(t, tdrc != NULL && find_text(tdrc->body, "1999-05-04T10:11:12", 0) == 1);
	DD_EXPECT(t, frame_of(&frames, "TYER") == NULL);
	DD_EXPECT_EQ_I64(t, 4, rating_of(t, result.file));
	lft_end(t);
}

static void an_mp3_tag_s_dates_follow_its_version_and_no_stars_removes_the_rating(dd_test* t)
{
	dd_view_u8 frames_in[2];
	dd_view_u8 original;
	lf_metadata_update u;
	written result;
	id3_frame_list frames;
	const id3_frame_view* f;

	lft_begin(t);
	frames_in[0] = id3_frame(3, "POPM",
	                         lft_cat(3, ztext("Windows Media Player 9 Series"), lft_u8s(1, 255), lft_be32(0)));
	frames_in[1] = id3_frame(3, "TDRC", latin1("2001"));
	original = make_mp3(3, frames_in, 2, 500, 0);

	u = no_update();
	u.legacy.has_date_digitized = true;
	u.legacy.date_digitized = dd_string_cstr("1999-05-04T10:11:12");
	u.legacy.has_rating = true;
	u.legacy.rating = 0;

	result = update(t, original, &u);
	frames = id3_frames(result.file);

	f = frame_of(&frames, "TYER");
	DD_EXPECT(t, f != NULL && lft_same(f->body, latin1("1999")));
	f = frame_of(&frames, "TDAT");
	DD_EXPECT(t, f != NULL && lft_same(f->body, latin1("0405")));
	f = frame_of(&frames, "TIME");
	DD_EXPECT(t, f != NULL && lft_same(f->body, latin1("1011")));
	DD_EXPECT(t, frame_of(&frames, "TDRC") == NULL);
	DD_EXPECT(t, frame_of(&frames, "POPM") == NULL);
	lft_end(t);
}

static void an_mp3_tag_with_unsynchronisation_is_refused(dd_test* t)
{
	dd_view_u8 frame;
	dd_view_u8 original;
	lf_metadata_update u;
	lf_write_plan refused;

	lft_begin(t);
	frame = id3_frame(3, "TIT2", latin1("Old"));
	original = make_mp3(3, &frame, 1, 100, 0x80);
	u = packet_update(rated(t, 1));
	refused = plan_of(original, &u);
	DD_EXPECT(t, !lf_write_plan_ok(&refused));
	lft_end(t);
}

/* ---- FLV
   ----------------------------------------------------------------------------------------------------------- */

static void an_flv_gains_its_packet_after_onmetadata_and_its_index_moves_with_the_media(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	lf_metadata_update again;
	written result;
	written twice;
	flv_view v;
	size_t size_at;

	lft_begin(t);
	original = make_flv(true);
	u = packet_update(rated(t, 4));
	result = update(t, original, &u);

	DD_EXPECT(t, lf_write_plan_ok(&result.plan));
	DD_EXPECT(t, !lf_write_plan_patchable(&result.plan));

	v = walk_flv(result.file);
	DD_EXPECT(t, v.whole);
	DD_EXPECT_EQ_U64(t, 4, v.count);
	if (v.count == 4)
	{
		const size_t positions = find_text(result.file, "filepositions", 0) + 13 + 5;
		DD_EXPECT_EQ_U64(t, 18, v.tags[0].type);
		DD_EXPECT_EQ_U64(t, 18, v.tags[1].type);
		DD_EXPECT_EQ_U64(t, v.tags[1].at + 14, find_text(result.file, "onXMPData", 0));
		DD_EXPECT_NEAR(t, (double)v.tags[2].at, amf_number_at(result.file, positions + 1), 0.5);
		DD_EXPECT_NEAR(t, (double)v.tags[3].at, amf_number_at(result.file, positions + 10), 0.5);
	}

	size_at = find_text(result.file, "filesize", 0) + 8 + 1;
	DD_EXPECT_NEAR(t, (double)result.file.len, amf_number_at(result.file, size_at), 0.5);
	DD_EXPECT_EQ_I64(t, 4, rating_of(t, result.file));

	again = packet_update(rated(t, 2));
	twice = update(t, result.file, &again);
	DD_EXPECT(t, lf_write_plan_in_place(&twice.plan));
	DD_EXPECT_EQ_I64(t, 2, rating_of(t, twice.file));
	lft_end(t);
}

static void an_flv_without_onmetadata_takes_its_packet_as_its_first_tag(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	written result;
	flv_view v;

	lft_begin(t);
	original = make_flv(false);
	u = packet_update(rated(t, 3));
	result = update(t, original, &u);

	v = walk_flv(result.file);
	DD_EXPECT(t, v.whole);
	DD_EXPECT(t, v.count == 3 && v.tags[0].type == 18);
	DD_EXPECT_EQ_I64(t, 3, rating_of(t, result.file));
	lft_end(t);
}

/* Whether a state of an interrupted patch reads whole, by the format's own walk. */
typedef bool (*state_check)(dd_view_u8 state, dd_view_u8 original);

/* A tag with room takes the edit in its padding; the audio after it never moves. */
static bool mp3_whole(dd_view_u8 state, dd_view_u8 original)
{
	const id3_frame_list frames = id3_frames(state);
	const dd_view_u8 audio = mpeg_audio();
	return frames.version == 4 && frames.total == original.len - audio.len &&
	       lft_same(lft_cut(lft_from(state, frames.total), audio.len), audio);
}

/* onMetaData whose walk stops at a value it cannot read, after one filepositions and before another. */
static dd_view_u8 unwalkable_meta(double p1, double p2)
{
	lft_buf m = lft_builder();

	lft_put_u8(&m, 2);
	lft_put(&m, amf_name("onMetaData"));
	lft_put_u8(&m, 8);
	lft_put_be32(&m, 3);
	lft_put(&m, amf_name("filepositions"));
	lft_put_u8(&m, 10);
	lft_put_be32(&m, 1);
	lft_put(&m, amf_number(p1));
	lft_put(&m, amf_name("bogus"));
	lft_put_u8(&m, 0x0F);
	lft_put(&m, amf_name("filepositions"));
	lft_put_u8(&m, 10);
	lft_put_be32(&m, 1);
	lft_put(&m, amf_number(p2));
	lft_put_be16(&m, 0);
	lft_put_u8(&m, 9);
	return flv_tag(18, 0, lft_buf_view(&m));
}

static dd_view_u8 make_flv_with_unwalkable_onmetadata(void)
{
	const dd_view_u8 header = lft_cat(4, lft_str("FLV"), lft_u8s(2, 1, 1), lft_be32(9), lft_be32(0));
	const dd_view_u8 first_video = flv_tag(9, 0, media());
	const dd_view_u8 second_video = flv_tag(9, 40, media());
	const size_t first = header.len + unwalkable_meta(0, 0).len;
	const size_t second = first + first_video.len;

	return lft_cat(4, header, unwalkable_meta((double)first, (double)second), first_video, second_video);
}

/* An update whose walk of onMetaData stops early is refused as malformed, and leaves the file as it was: no index is
   written with positions the walk did not reach. */
static void an_flv_whose_onmetadata_cannot_be_walked_whole_is_refused_and_kept(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	lf_write_plan plan;
	lft_mfile live;
	dd_view_u8 bytes;

	lft_begin(t);
	original = make_flv_with_unwalkable_onmetadata();
	u = packet_update(rated(t, 4));
	plan = plan_of(original, &u);
	DD_EXPECT_STATUS(t, DD_MALFORMED, plan.error.status);
	DD_EXPECT(t, plan.replacements.len == 0);
	DD_EXPECT(t, !lf_write_plan_ok(&plan));

	lft_mfile_init(&live, original);
	DD_EXPECT(t, lf_write_in_place(&live.reader, &live.writer, &plan, NULL) != DD_OK);
	bytes = lft_mfile_bytes(&live);
	DD_EXPECT(t, bytes.len == original.len && memcmp(bytes.p, original.p, original.len) == 0);
	lft_end(t);
}

static bool flv_whole(dd_view_u8 state, dd_view_u8 original)
{
	(void)original;
	return walk_flv(state).whole;
}

static void replay(dd_test* t, dd_view_u8 file, const lf_metadata_update* u, int32_t old_rating, int32_t new_rating,
                   state_check whole)
{
	const lf_write_plan plan = plan_of(file, u);
	const lft_views states = lft_patch_states(t, file, &plan);
	const written updated = update(t, file, u);
	size_t i;

	DD_EXPECT(t, states.len >= 2);
	DD_EXPECT(t, states.len != 0 && lft_same(states.p[states.len - 1], updated.file));
	for (i = 0; i < states.len; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const int32_t rating = rating_of(t, states.p[i]);
		DD_EXPECT(t, whole(states.p[i], file));
		DD_EXPECT(t, rating == old_rating || rating == new_rating);
		dd_arena_restore(lft_arena(), mark);
	}
}

static void interrupted_mp3_and_flv_patches_read_whole(dd_test* t)
{
	dd_view_u8 tit2;
	dd_view_u8 mp3;
	dd_view_u8 flv;
	lf_metadata_update u;
	lf_metadata_update first;
	lf_metadata_update again;

	lft_begin(t);
	tit2 = id3_frame(4, "TIT2", latin1("Old"));
	mp3 = make_mp3(4, &tit2, 1, 3000, 0);
	u = packet_update(rated(t, 4));
	u.legacy.has_title = true;
	u.legacy.title = dd_string_cstr("A title that takes some of the padding");
	replay(t, mp3, &u, -100, 4, mp3_whole);

	first = packet_update(rated(t, 4));
	flv = update(t, make_flv(true), &first).file;
	again = packet_update(rated(t, 2));
	replay(t, flv, &again, 4, 2, flv_whole);
	lft_end(t);
}

static void wav_and_flv_files_read_back_the_edits_they_keep_outside_the_packet(dd_test* t)
{
	/* RIFF INFO keeps the title, artist, comment, copyright and genre, and the creation date, which is when a WAV was
	   recorded. FLV keeps nothing outside the packet. */
	lft_begin(t);
	lft_check_round_trip(t, "wav", make_wav(NULL, 0, false),
	                     (uint32_t)(LFT_FIELD_ARTIST | LFT_FIELD_COMMENT | LFT_FIELD_COPYRIGHT | LFT_FIELD_GENRE |
	                                LFT_FIELD_RECORDED | LFT_FIELD_TITLE | LFT_FIELD_YEAR));
	lft_check_round_trip(t, "flv", make_flv(true), 0);
	lft_end(t);
}

static const dd_test_case av_write_cases[] = {
	{"riff_and_mpeg_audio_and_flv_are_told_apart", riff_and_mpeg_audio_and_flv_are_told_apart},
	{"a_wav_gains_its_packet_and_info_at_the_end_of_its_form", a_wav_gains_its_packet_and_info_at_the_end_of_its_form},
	{"a_wav_info_list_keeps_the_fields_an_edit_does_not_set", a_wav_info_list_keeps_the_fields_an_edit_does_not_set},
	{"a_wav_s_display_title_follows_the_edit", a_wav_s_display_title_follows_the_edit},
	{"an_avi_keeps_its_info_before_movi_and_its_packet_after", an_avi_keeps_its_info_before_movi_and_its_packet_after},
	{"an_avi_packet_before_movi_moves_after_it", an_avi_packet_before_movi_moves_after_it},
	{"an_avi_that_continues_in_further_forms_takes_only_what_fits",
     an_avi_that_continues_in_further_forms_takes_only_what_fits},
	{"an_avi_s_idit_takes_the_original_date", an_avi_s_idit_takes_the_original_date},
	{"an_interrupted_riff_update_leaves_a_file_that_reads_whole",
     an_interrupted_riff_update_leaves_a_file_that_reads_whole},
	{"an_mp3_without_a_tag_gains_one_with_room_for_the_next_edit",
     an_mp3_without_a_tag_gains_one_with_room_for_the_next_edit},
	{"an_mp3_tag_with_room_is_patched_keeping_the_frames_an_edit_does_not_own",
     an_mp3_tag_with_room_is_patched_keeping_the_frames_an_edit_does_not_own},
	{"an_mp3_tag_s_dates_follow_its_version_and_no_stars_removes_the_rating",
     an_mp3_tag_s_dates_follow_its_version_and_no_stars_removes_the_rating},
	{"an_mp3_tag_with_unsynchronisation_is_refused", an_mp3_tag_with_unsynchronisation_is_refused},
	{"an_flv_gains_its_packet_after_onmetadata_and_its_index_moves_with_the_media",
     an_flv_gains_its_packet_after_onmetadata_and_its_index_moves_with_the_media},
	{"an_flv_without_onmetadata_takes_its_packet_as_its_first_tag",
     an_flv_without_onmetadata_takes_its_packet_as_its_first_tag},
	{"interrupted_mp3_and_flv_patches_read_whole", interrupted_mp3_and_flv_patches_read_whole},
	{"wav_and_flv_files_read_back_the_edits_they_keep_outside_the_packet",
     wav_and_flv_files_read_back_the_edits_they_keep_outside_the_packet},
	{"an_flv_whose_onmetadata_cannot_be_walked_whole_is_refused_and_kept",
     an_flv_whose_onmetadata_cannot_be_walked_whole_is_refused_and_kept},
};

const dd_test_suite lf_av_write_suite = {"av_write", av_write_cases, sizeof av_write_cases / sizeof av_write_cases[0]};
