// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Tests of the tags media files share - ID3, APE and Vorbis comments - the tag mapping, and dates and places.

#include "lf_test_support.h"

#include "id3_internal.h"
#include "lf_base.h"
#include "lf_file.h"
#include "media_internal.h"

#include "libfiles/media.h"
#include "libfiles/scan.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const size_t npos = SIZE_MAX;

static size_t find_bytes(dd_view_u8 haystack, dd_view_u8 needle)
{
	size_t i;
	if (needle.len == 0 || haystack.len < needle.len)
	{
		return npos;
	}
	for (i = 0; i <= haystack.len - needle.len; ++i)
	{
		if (memcmp(haystack.p + i, needle.p, needle.len) == 0)
		{
			return i;
		}
	}
	return npos;
}

/* The text with its terminating NUL. */
static dd_view_u8 ztext(const char* s)
{
	return lft_cat(2, lft_str(s), lft_zeros(1));
}

static dd_string str(const char* s)
{
	return dd_string_cstr(s);
}

/* ---- ID3v2
   ------------------------------------------------------------------------------------------------------------ */

static dd_view_u8 syncsafe(uint32_t v)
{
	return lft_u8s(4, (int)(v >> 21 & 0x7F), (int)(v >> 14 & 0x7F), (int)(v >> 7 & 0x7F), (int)(v & 0x7F));
}

/* A frame: its header as the version writes it, then its body. iTunes wrote ID3v2.4 sizes plainly. */
static dd_view_u8 frame_with(uint32_t version, const char* id, dd_view_u8 body, uint32_t flags, bool plain_size)
{
	return lft_id3_frame(version, id, body, flags, plain_size);
}

static dd_view_u8 frame(uint32_t version, const char* id, dd_view_u8 body)
{
	return lft_id3_frame(version, id, body, 0, false);
}

/* A text frame's body: the encoding, then the text as given. */
static dd_view_u8 text_in(uint32_t encoding, dd_view_u8 value)
{
	return lft_cat(2, lft_u8s(1, (int)encoding), value);
}

static dd_view_u8 text(const char* value)
{
	return text_in(0, lft_str(value));
}

/* ASCII as UTF-16, little-endian after its byte order mark, or big-endian with or without one. */
static dd_view_u8 utf16_of(const char* value, bool big_endian, bool mark)
{
	lft_buf b = lft_builder();
	size_t i;

	if (mark)
	{
		lft_put_u8(&b, big_endian ? 0xFEu : 0xFFu);
		lft_put_u8(&b, big_endian ? 0xFFu : 0xFEu);
	}
	for (i = 0; value[i] != 0; ++i)
	{
		const uint32_t c = (uint8_t)value[i];
		lft_put_u8(&b, big_endian ? 0 : c);
		lft_put_u8(&b, big_endian ? c : 0);
	}
	return lft_buf_view(&b);
}

static dd_view_u8 utf16(const char* value)
{
	return utf16_of(value, false, true);
}

static dd_view_u8 picture_body(uint32_t version, const char* format, uint32_t type, const char* description,
                               dd_view_u8 image)
{
	return lft_cat(6, lft_zeros(1), lft_str(format), version != 2 ? lft_zeros(1) : lft_zeros(0), lft_u8s(1, (int)type),
	               ztext(description), image);
}

/* Bytes standing for an image, with the 0xFF pairs unsynchronisation changes. */
static dd_view_u8 image_of(size_t size, uint32_t seed)
{
	const dd_slice_u8 b = lft_dup(lft_zeros(size));
	size_t i;
	for (i = 0; i < b.len; ++i)
	{
		b.p[i] = (uint8_t)(i % 7 == 0 ? 0xFF : i * seed);
	}
	if (b.len >= 4)
	{
		b.p[0] = 0xFF;
		b.p[1] = 0xD8;
		b.p[2] = 0xFF;
		b.p[3] = 0xE0;
	}
	return lft_view(b);
}

static dd_view_u8 image(size_t size)
{
	return image_of(size, 37);
}

/* A tag of frames, joined, and padding; its header's flags as given, with a footer for 0x10, after an extended
   header. */
static dd_view_u8 id3_tag_of(uint32_t version, dd_view_u8 frames, size_t padding, uint32_t flags, dd_view_u8 extended)
{
	const dd_view_u8 body = lft_cat(3, extended, frames, lft_zeros(padding));
	const uint32_t size = (uint32_t)body.len;
	return lft_cat(5, lft_str("ID3"), lft_u8s(3, (int)version, 0, (int)flags), syncsafe(size), body,
	               (flags & 0x10) != 0
	                   ? lft_cat(3, lft_str("3DI"), lft_u8s(3, (int)version, 0, (int)flags), syncsafe(size))
	                   : lft_zeros(0));
}

static dd_view_u8 id3_tag(uint32_t version, dd_view_u8 frames, size_t padding)
{
	return id3_tag_of(version, frames, padding, 0, lft_zeros(0));
}

/* Unsynchronisation: a zero after each 0xFF that a zero or a byte of a sync pattern follows, and after a last 0xFF. */
static dd_view_u8 unsynchronise(dd_view_u8 in)
{
	lft_buf out = lft_builder();
	size_t i;
	for (i = 0; i < in.len; ++i)
	{
		lft_put_u8(&out, in.p[i]);
		if (in.p[i] == 0xFF && (i + 1 == in.len || in.p[i + 1] == 0 || in.p[i + 1] >= 0xE0))
		{
			lft_put_u8(&out, 0);
		}
	}
	return lft_buf_view(&out);
}

/* An ID3v2.2 or 2.3 tag unsynchronised whole after its header. */
static dd_view_u8 unsynchronised_tag(uint32_t version, dd_view_u8 frames, size_t padding, dd_view_u8 extended)
{
	const dd_view_u8 body = unsynchronise(lft_cat(3, extended, frames, lft_zeros(padding)));
	return lft_cat(4, lft_str("ID3"), lft_u8s(3, (int)version, 0, extended.len == 0 ? 0x80 : 0xC0),
	               syncsafe((uint32_t)body.len), body);
}

/* A zlib stream of stored blocks, as a compressed frame holds one. */
static dd_view_u8 zlib_stored(dd_view_u8 data)
{
	lft_buf b = lft_builder();
	uint32_t a = 1;
	uint32_t c = 0;
	size_t at = 0;
	size_t i;

	lft_put_u8(&b, 0x78);
	lft_put_u8(&b, 0x01);
	do
	{
		const size_t n = data.len - at < 65535 ? data.len - at : 65535;
		lft_put_u8(&b, at + n == data.len ? 1u : 0u);
		lft_put_le16(&b, (uint32_t)n);
		lft_put_le16(&b, (uint32_t)(~n & 0xFFFFu));
		lft_put(&b, n != 0 ? dd_view_u8_make(data.p + at, n) : lft_zeros(0));
		at += n;
	} while (at < data.len);

	for (i = 0; i < data.len; ++i)
	{
		a = (a + data.p[i]) % 65521u;
		c = (c + a) % 65521u;
	}
	lft_put_be32(&b, c << 16 | a);
	return lft_buf_view(&b);
}

/* What a tag reader makes of a file: the draft its tags and pictures are read into, in the test's arena, and the bytes
   the tag took. */
typedef struct reading
{
	lf_media_draft draft;
	uint64_t size;
} reading;

static reading spare_reading;

static reading* new_reading(void)
{
	reading* r = (reading*)dd_arena_alloc(lft_arena(), sizeof(reading), _Alignof(reading));
	if (r == NULL)
	{
		r = &spare_reading;
		memset(r, 0, sizeof *r);
	}
	return r;
}

/* A tag read from a reader at offset, through a window of block bytes, with a whole scan's budget to inflate within. */
static reading* read_id3_from(const dd_file_reader* source, uint64_t offset, size_t block)
{
	reading* r = new_reading();
	lf_file f;
	lf_media_budget budget;

	budget.left = lf_scan_limits_default().media_inflated_bytes;
	lf_file_init_reader(&f, source, lft_arena(), block);
	r->size = lf_read_id3v2(&f, offset, &budget, lft_arena(), &r->draft);
	return r;
}

static reading* read_id3_at(dd_view_u8 file, uint64_t offset)
{
	return read_id3_from(lft_reader(file), offset, LF_FILE_BLOCK_SIZE);
}

static reading* read_id3(dd_view_u8 file)
{
	return read_id3_at(file, 0);
}

/* The same, read through a window of the given block size. */
static reading* read_id3_streamed(dd_view_u8 file, size_t block)
{
	return read_id3_from(lft_reader(file), 0, block);
}

/* A file opened for reading through a window of LF_FILE_BLOCK_SIZE bytes, its window in the test's arena. */
static lf_file open_file(const dd_file_reader* source)
{
	lf_file f;
	lf_file_init_reader(&f, source, lft_arena(), LF_FILE_BLOCK_SIZE);
	return f;
}

static dd_string value_of(const reading* r, const char* key)
{
	size_t i;
	for (i = 0; i < r->draft.tag_count; ++i)
	{
		if (dd_string_eq(r->draft.tags[i].key, str(key)))
		{
			return r->draft.tags[i].value;
		}
	}
	return str("(none)");
}

static dd_string keys_of(const reading* r)
{
	lft_buf b = lft_builder();
	size_t i;
	for (i = 0; i < r->draft.tag_count; ++i)
	{
		if (b.len != 0)
		{
			lft_put_u8(&b, ' ');
		}
		lft_put(&b, dd_string_bytes(r->draft.tags[i].key));
	}
	return dd_string_of_bytes(lft_buf_view(&b));
}

static bool same_date(const lf_date* d, int32_t year, int32_t month, int32_t day)
{
	return d->year == year && d->month == month && d->day == day;
}

static bool same_time(const lf_date* d, int32_t hour, int32_t minute, int32_t second)
{
	return d->has_time != 0 && d->hour == hour && d->minute == minute && d->second == second;
}

/* Whether text reads as this moment, in this zone. */
static bool moment_of(dd_string text, int32_t y, int32_t m, int32_t d, int32_t hh, int32_t mm, int32_t ss,
                      uint32_t zone, int32_t offset)
{
	lf_date date;
	memset(&date, 0, sizeof date);
	lf_parse_media_date(text, &date);
	return same_date(&date, y, m, d) && same_time(&date, hh, mm, ss) && date.zone == zone &&
	       date.offset_minutes == offset;
}

static bool moment(const char* text, int32_t y, int32_t m, int32_t d, int32_t hh, int32_t mm, int32_t ss)
{
	return moment_of(str(text), y, m, d, hh, mm, ss, LF_TIME_ZONE_UNSTATED, 0);
}

static bool moment_in(const char* text, int32_t y, int32_t m, int32_t d, int32_t hh, int32_t mm, int32_t ss,
                      uint32_t zone, int32_t offset)
{
	return moment_of(str(text), y, m, d, hh, mm, ss, zone, offset);
}

static dd_view_u8 xmp_of(const reading* r)
{
	return r->draft.xmp;
}

/* Whether a rating is set, to this value. */
static bool rating_is(const lf_properties_draft* p, int32_t value)
{
	return p->has_rating && p->rating == value;
}

/* The ends of each frame of a tag that begins its frames at 10, as the frames lie. */
static size_t whole_frames(const dd_view_u8* frames, size_t count, size_t n)
{
	size_t end = 10;
	size_t whole = 0;
	size_t i;
	for (i = 0; i < count; ++i)
	{
		end += frames[i].len;
		whole += end <= n ? 1u : 0u;
	}
	return whole;
}

/* ---- ID3v2 tests
   ------------------------------------------------------------------------------------------------------ */

static void media_tags_read_an_id3v2_3_tag_s_frames_as_tags_properties_a_rating_a_picture_and_a_packet(dd_test* t)
{
	dd_view_u8 cover;
	dd_view_u8 tag;
	dd_view_u8 file;
	reading* out;
	reading* streamed;
	const lf_properties_draft* p;

	lft_begin(t);
	cover = image(300);
	tag = id3_tag(
		3,
		lft_cat(22, frame(3, "TIT2", text("Colorblind")), frame(3, "TPE1", text_in(1, utf16("Counting Crows"))),
	            frame(3, "TALB", text_in(1, utf16_of("This Desert Life", true, true))),
	            frame(3, "TPE2", text_in(2, utf16_of("Band", true, false))), frame(3, "TCON", text("(17)Rock")),
	            frame(3, "TRCK", text("7/12")), frame(3, "TPOS", text("1/2")), frame(3, "TYER", text("1999")),
	            frame(3, "TDAT", text("0405")), frame(3, "TIME", text("1011")),
	            frame(3, "TXXX",
	                  text_in(0, lft_lit("Rip date\0"
	                                     "2001-02-03",
	                                     19))),
	            frame(3, "TXXX",
	                  text_in(0, lft_lit("originalyear\0"
	                                     "1969",
	                                     17))),
	            frame(3, "COMM", lft_cat(4, lft_zeros(1), lft_str("eng"), lft_zeros(1), lft_str("Comments"))),
	            frame(3, "COMM",
	                  lft_cat(5, lft_zeros(1), lft_str("eng"), lft_str("iTunNORM"), lft_zeros(1), lft_str(" 0000"))),
	            frame(3, "POPM", lft_cat(3, ztext("someone@example.com"), lft_u8s(1, 64), lft_be32(3))),
	            frame(3, "POPM", lft_cat(3, ztext("Windows Media Player 9 Series"), lft_u8s(1, 196), lft_be32(0))),
	            frame(3, "PRIV", lft_cat(2, ztext("WM/Provider"), ztext("AMG"))),
	            frame(3, "PRIV", lft_cat(3, ztext("XMP"), lft_str("<x:xmpmeta/>"), lft_zeros(2))),
	            frame(3, "PRIV", lft_cat(2, ztext("XMP"), lft_str("<second/>"))),
	            frame(3, "APIC", picture_body(3, "image/jpeg", 3, "Cover", cover)), frame(3, "MCDI", lft_fill(29, 1)),
	            frame(3, "WOAR", lft_str("http://example.com/artist"))),
		100);
	file = lft_cat(2, tag, lft_fill(64, 0xEE));
	out = read_id3(file);

	DD_EXPECT_EQ_U64(t, tag.len, out->size);
	DD_EXPECT_STR(
		t,
		"TIT2 TPE1 TALB TPE2 TCON TRCK TPOS TYER TDAT TIME TXXX:Rip date TXXX:originalyear COMM COMM:iTunNORM "
		"POPM:someone@example.com POPM:Windows Media Player 9 Series PRIV:WM/Provider PRIV:XMP PRIV:XMP APIC MCDI "
		"WOAR",
		keys_of(out));
	DD_EXPECT_STR(t, "Counting Crows", value_of(out, "TPE1"));
	DD_EXPECT_STR(t, "(17)Rock", value_of(out, "TCON"));
	DD_EXPECT_STR(t, "2001-02-03", value_of(out, "TXXX:Rip date"));
	DD_EXPECT_STR(t, "0000", value_of(out, "COMM:iTunNORM"));
	DD_EXPECT_STR(t, "196", value_of(out, "POPM:Windows Media Player 9 Series"));
	DD_EXPECT_STR(t, "4 bytes", value_of(out, "PRIV:WM/Provider"));
	DD_EXPECT_STR(t, "image/jpeg, front cover, 300 bytes", value_of(out, "APIC"));
	DD_EXPECT_STR(t, "29 bytes", value_of(out, "MCDI"));
	DD_EXPECT_STR(t, "http://example.com/artist", value_of(out, "WOAR"));
	DD_EXPECT(t, out->draft.tag_count > 12 && dd_string_eq(out->draft.tags[12].language, str("eng")));

	p = &out->draft.properties;
	DD_EXPECT_STR(t, "Colorblind", p->title);
	DD_EXPECT_STR(t, "Counting Crows", p->artist);
	DD_EXPECT_STR(t, "This Desert Life", p->album);
	DD_EXPECT_STR(t, "Band", p->album_artist);
	DD_EXPECT_STR(t, "Rock", p->genre);
	DD_EXPECT_EQ_I64(t, 7, p->track);
	DD_EXPECT_EQ_I64(t, 12, p->track_count);
	DD_EXPECT_EQ_I64(t, 1, p->disc);
	DD_EXPECT_EQ_I64(t, 2, p->disc_count);
	DD_EXPECT_EQ_I64(t, 1999, p->year);
	DD_EXPECT(t, same_date(&p->created, 1999, 5, 4) && same_time(&p->created, 10, 11, 0));
	DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_UNSTATED, p->created.zone);
	DD_EXPECT(t, same_date(&p->original_release, 1969, 0, 0));
	DD_EXPECT(t, p->comment_count == 1 && dd_string_eq(p->comments[0].text, str("Comments")) &&
	                 dd_string_eq(p->comments[0].language, str("eng")));
	DD_EXPECT(t, rating_is(p, 4));

	/* Located where the image lies in the file, not read. */
	DD_EXPECT_EQ_U64(t, 1, out->draft.picture_count);
	if (out->draft.picture_count != 0)
	{
		const lf_media_picture_draft* picture = &out->draft.pictures[0];
		DD_EXPECT_EQ_U64(t, find_bytes(file, cover), picture->location.offset);
		DD_EXPECT_EQ_U64(t, 300, picture->location.size);
		DD_EXPECT_EQ_U64(t, 0, picture->data.len);
		DD_EXPECT_STR(t, "image/jpeg", picture->mime_type);
		DD_EXPECT_EQ_I64(t, 3, picture->type);
		DD_EXPECT_STR(t, "Cover", picture->description);
	}

	/* The first packet, its terminators dropped, as read_mp3_packet takes it. */
	DD_EXPECT_STR(t, "<x:xmpmeta/>", dd_string_of_bytes(xmp_of(out)));

	/* The same through a stream read in small windows. */
	streamed = read_id3_streamed(file, 64);
	DD_EXPECT(t, dd_string_eq(keys_of(streamed), keys_of(out)));
	DD_EXPECT(t, streamed->draft.picture_count == 1 && out->draft.picture_count != 0 &&
	                 streamed->draft.pictures[0].location.offset == out->draft.pictures[0].location.offset &&
	                 streamed->draft.pictures[0].location.size == out->draft.pictures[0].location.size);
	lft_end(t);
}

static void media_tags_read_id3v2_4_s_encodings_several_values_footer_and_extended_header(dd_test* t)
{
	dd_view_u8 long_comment;
	dd_view_u8 extended;
	dd_view_u8 tag;
	reading* out;
	const lf_properties_draft* p;

	lft_begin(t);
	long_comment = lft_fill(300, 'c');
	/* An extended header of six bytes, its size syncsafe and counting itself. */
	extended = lft_cat(2, syncsafe(6), lft_u8s(2, 1, 0));
	tag = id3_tag_of(4,
	                 lft_cat(11, frame(4, "TIT2", text_in(3, lft_str("Zo\xC3\xAB"))),
	                         frame(4, "TPE1", text_in(3, lft_lit("A\0B\0", 4))),
	                         frame(4, "TPE2",
	                               text_in(1, lft_cat(5, utf16("X"), lft_zeros(2), utf16_of("Y", true, true),
	                                                  lft_zeros(2), utf16_of("Z", true, false)))),
	                         frame(4, "TCON", text_in(0, lft_lit("17\0Pop\0RX\0(13)", 14))),
	                         frame(4, "TDRC", text("2011-03-13T15:13:49")), frame(4, "TDOR", text("1969-07-01")),
	                         frame(4, "TDRL", text("2012")),
	                         frame(4, "COMM", lft_cat(4, lft_zeros(1), lft_str("XXX"), lft_zeros(1), long_comment)),
	                         frame(4, "TXXX",
	                               text_in(3, lft_lit("CATALOGNUMBER\0"
	                                                  "ABC\0"
	                                                  "DEF",
	                                                  21))),
	                         frame(4, "WXXX",
	                               lft_cat(4, lft_u8s(1, 1), utf16("Home"), lft_zeros(2),
	                                       lft_str("http://example.com/"))),
	                         frame(4, "TSSE", text("LAME 3.100"))),
	                 20, 0x50, extended);
	out = read_id3(lft_cat(2, tag, lft_fill(16, 0xEE)));

	DD_EXPECT_EQ_U64(t, tag.len, out->size);
	DD_EXPECT_STR(t, "TIT2 TPE1 TPE2 TCON TDRC TDOR TDRL COMM TXXX:CATALOGNUMBER WXXX:Home TSSE", keys_of(out));
	DD_EXPECT_STR(t, "A; B", value_of(out, "TPE1"));
	DD_EXPECT_STR(t, "X; Y; Z", value_of(out, "TPE2"));
	DD_EXPECT_STR(t, "ABC; DEF", value_of(out, "TXXX:CATALOGNUMBER"));
	DD_EXPECT_STR(t, "http://example.com/", value_of(out, "WXXX:Home"));
	DD_EXPECT(t, dd_string_eq(dd_string_of_bytes(long_comment), value_of(out, "COMM")));

	p = &out->draft.properties;
	DD_EXPECT_STR(t, "Zo\xC3\xAB", p->title);
	DD_EXPECT_STR(t, "A; B", p->artist);
	DD_EXPECT_STR(t, "Rock; Pop; Remix", p->genre);
	DD_EXPECT_STR(t, "LAME 3.100", p->encoder);
	DD_EXPECT(t, same_date(&p->created, 2011, 3, 13) && same_time(&p->created, 15, 13, 49));
	DD_EXPECT_EQ_I64(t, 2011, p->year);
	DD_EXPECT(t, same_date(&p->original_release, 1969, 7, 1));
	DD_EXPECT(t, p->comment_count == 1 && p->comments[0].language.len == 0);
	DD_EXPECT(t, !p->has_rating);
	lft_end(t);
}

static void media_tags_read_id3v2_2_s_three_letter_frames_and_pic(dd_test* t)
{
	dd_view_u8 cover;
	dd_view_u8 tag;
	dd_view_u8 file;
	reading* out;
	const lf_properties_draft* p;

	lft_begin(t);
	cover = image_of(64, 11);
	tag = id3_tag(2,
	              lft_cat(11, frame(2, "TT2", text("Song")), frame(2, "TP1", text("Artist")),
	                      frame(2, "TAL", text("Album")), frame(2, "TCO", text("(13)")), frame(2, "TYE", text("1987")),
	                      frame(2, "TDA", text("3112")),
	                      frame(2, "TXX",
	                            text_in(0, lft_lit("Rip date\0"
	                                               "x",
	                                               10))),
	                      frame(2, "COM", lft_cat(4, lft_zeros(1), lft_str("eng"), lft_zeros(1), lft_str("Hello"))),
	                      frame(2, "POP", lft_cat(2, ztext("Windows Media Player 9 Series"), lft_u8s(1, 255))),
	                      frame(2, "PRV", lft_cat(2, ztext("XMP"), lft_str("<x/>"))),
	                      frame(2, "PIC", picture_body(2, "PNG", 4, "Back", cover))),
	              10);
	file = lft_cat(2, lft_fill(50, 0xAA), tag);
	out = read_id3_at(file, 50);

	DD_EXPECT_EQ_U64(t, tag.len, out->size);
	DD_EXPECT_STR(t, "TT2 TP1 TAL TCO TYE TDA TXX:Rip date COM POP:Windows Media Player 9 Series PRV:XMP PIC",
	              keys_of(out));
	DD_EXPECT_STR(t, "image/png, back cover, 64 bytes", value_of(out, "PIC"));

	p = &out->draft.properties;
	DD_EXPECT_STR(t, "Song", p->title);
	DD_EXPECT_STR(t, "Artist", p->artist);
	DD_EXPECT_STR(t, "Album", p->album);
	DD_EXPECT_STR(t, "Pop", p->genre);
	DD_EXPECT(t, same_date(&p->created, 1987, 12, 31) && p->created.has_time == 0);
	DD_EXPECT(t, p->comment_count == 1 && dd_string_eq(p->comments[0].text, str("Hello")));
	DD_EXPECT(t, rating_is(p, 5));
	DD_EXPECT_STR(t, "<x/>", dd_string_of_bytes(xmp_of(out)));
	DD_EXPECT_EQ_U64(t, 1, out->draft.picture_count);
	if (out->draft.picture_count != 0)
	{
		DD_EXPECT_STR(t, "image/png", out->draft.pictures[0].mime_type);
		DD_EXPECT_EQ_I64(t, 4, out->draft.pictures[0].type);
		DD_EXPECT_EQ_U64(t, find_bytes(file, cover), out->draft.pictures[0].location.offset);
		DD_EXPECT_EQ_U64(t, 64, out->draft.pictures[0].location.size);
	}
	lft_end(t);
}

static void media_tags_undo_a_whole_id3v2_2_or_2_3_tag_s_unsynchronisation_copying_its_picture(dd_test* t)
{
	static const size_t blocks[] = {4096, 100000};
	dd_view_u8 cover;
	dd_slice_u8 last;
	dd_view_u8 frames;
	dd_view_u8 extended;
	dd_view_u8 tag;
	dd_view_u8 file;
	dd_view_u8 small;
	reading* out;
	reading* v22;
	size_t i;

	lft_begin(t);
	/* Large enough to span several of the blocks the tag is resynchronised in. */
	cover = image(150000);
	last = lft_dup(image_of(40, 5));
	if (last.len != 0)
	{
		last.p[last.len - 1] = 0xFF;
	}
	frames = lft_cat(4, frame(3, "TIT2", text_in(0, lft_u8s(3, 0xFF, 0xFF, 'x'))),
	                 frame(3, "APIC", picture_body(3, "image/jpeg", 3, "Cover", cover)),
	                 frame(3, "TALB", text("After the picture")),
	                 /* The tag's last byte is an 0xFF, which takes a zero after it. */
	                 frame(3, "PRIV", lft_cat(3, lft_str("X"), lft_zeros(1), lft_view(last))));

	/* ID3v2.3's extended header is unsynchronised with the frames; its size does not count itself. */
	extended = lft_cat(3, lft_be32(6), lft_be16(0), lft_be32(0xFFE0FF00u));
	tag = unsynchronised_tag(3, frames, 0, extended);
	file = lft_cat(2, tag, lft_fill(8, 0xEE));
	DD_EXPECT(t, tag.len > 10 + extended.len + frames.len);

	out = read_id3(file);
	DD_EXPECT_EQ_U64(t, tag.len, out->size);
	DD_EXPECT_STR(t, "TIT2 APIC TALB PRIV:X", keys_of(out));
	DD_EXPECT_STR(t, "\xC3\xBF\xC3\xBFx", out->draft.properties.title);
	DD_EXPECT_STR(t, "After the picture", out->draft.properties.album);
	DD_EXPECT_STR(t, "image/jpeg, front cover, 150000 bytes", value_of(out, "APIC"));
	DD_EXPECT_STR(t, "40 bytes", value_of(out, "PRIV:X"));

	/* Its bytes as stored are not the image's, so the picture is copied. */
	DD_EXPECT_EQ_U64(t, 1, out->draft.picture_count);
	DD_EXPECT(t, out->draft.picture_count != 0 && lf_byte_range_empty(out->draft.pictures[0].location) &&
	                 lft_same(out->draft.pictures[0].data, cover));

	for (i = 0; i < sizeof blocks / sizeof blocks[0]; ++i)
	{
		const reading* streamed = read_id3_streamed(file, blocks[i]);
		DD_EXPECT(t, dd_string_eq(keys_of(streamed), keys_of(out)));
		DD_EXPECT(t, streamed->draft.picture_count == 1 && lft_same(streamed->draft.pictures[0].data, cover));
	}

	small = image_of(90, 13);
	v22 = read_id3(unsynchronised_tag(2,
	                                  lft_cat(2, frame(2, "TT2", text_in(0, lft_u8s(3, 'a', 0xFF, 0xFE))),
	                                          frame(2, "PIC", picture_body(2, "JPG", 0, "", small))),
	                                  0, lft_zeros(0)));
	DD_EXPECT_STR(t, "a\xC3\xBF\xC3\xBE", v22->draft.properties.title);
	DD_EXPECT(t, v22->draft.picture_count == 1 && lft_same(v22->draft.pictures[0].data, small) &&
	                 dd_string_eq(v22->draft.pictures[0].mime_type, str("image/jpeg")) &&
	                 v22->draft.pictures[0].type == 0);
	lft_end(t);
}

static void media_tags_undo_id3v2_4_s_frame_unsynchronisation_data_lengths_groups_and_compression(dd_test* t)
{
	dd_view_u8 cover;
	dd_view_u8 located;
	dd_view_u8 title;
	dd_view_u8 album;
	dd_view_u8 artist;
	dd_view_u8 picture;
	dd_view_u8 plain;
	dd_view_u8 file;
	dd_view_u8 old_title;
	dd_view_u8 both;
	reading* out;
	reading* whole;
	reading* v23;

	lft_begin(t);
	cover = image(5000);
	located = image_of(700, 3);
	title = text_in(1, utf16("Unsynchronised"));
	album = text("Compressed album");
	artist = text("Grouped!");
	picture = picture_body(4, "image/png", 3, "", cover);
	plain = picture_body(4, "image/gif", 4, "Plain", located);

	file = id3_tag(
		4,
		lft_cat(7, frame_with(4, "TIT2", unsynchronise(lft_cat(2, syncsafe((uint32_t)title.len), title)), 0x03, false),
	            frame_with(4, "TALB", lft_cat(2, syncsafe((uint32_t)album.len), zlib_stored(album)), 0x09, false),
	            frame_with(4, "TPE1", lft_cat(3, lft_u8s(1, 7), syncsafe((uint32_t)artist.len), artist), 0x41, false),
	            /* Encrypted: skipped, as there is no key to read it with. */
	            frame_with(4, "TCOM", lft_cat(2, lft_u8s(1, 0x80), lft_fill(12, 0x55)), 0x04, false),
	            frame_with(4, "APIC", lft_cat(2, syncsafe((uint32_t)picture.len), zlib_stored(picture)), 0x09, false),
	            frame_with(4, "APIC", unsynchronise(picture), 0x02, false),
	            frame_with(4, "APIC", lft_cat(2, syncsafe((uint32_t)plain.len), plain), 0x01, false)),
		10);
	out = read_id3(file);
	DD_EXPECT_STR(t, "TIT2 TALB TPE1 APIC APIC APIC", keys_of(out));
	DD_EXPECT_STR(t, "Unsynchronised", out->draft.properties.title);
	DD_EXPECT_STR(t, "Compressed album", out->draft.properties.album);
	DD_EXPECT_STR(t, "Grouped!", out->draft.properties.artist);
	DD_EXPECT_EQ_U64(t, 0, out->draft.properties.composer.len);

	DD_EXPECT_EQ_U64(t, 3, out->draft.picture_count);
	if (out->draft.picture_count == 3)
	{
		const lf_media_picture_draft* pictures = out->draft.pictures;
		DD_EXPECT(t, lft_same(pictures[0].data, cover) && lf_byte_range_empty(pictures[0].location) &&
		                 dd_string_eq(pictures[0].mime_type, str("image/png")));
		DD_EXPECT(t, lft_same(pictures[1].data, cover) && lf_byte_range_empty(pictures[1].location));
		DD_EXPECT(t, pictures[2].data.len == 0 && dd_string_eq(pictures[2].description, str("Plain")) &&
		                 pictures[2].type == 4);
		DD_EXPECT_EQ_U64(t, find_bytes(file, located), pictures[2].location.offset);
		DD_EXPECT_EQ_U64(t, 700, pictures[2].location.size);
	}

	/* The tag's own flag unsynchronises every frame. */
	whole = read_id3(id3_tag_of(4, frame(4, "TIT2", unsynchronise(text_in(1, utf16("Whole")))), 0, 0x80, lft_zeros(0)));
	DD_EXPECT_STR(t, "Whole", whole->draft.properties.title);

	/* ID3v2.3 orders a frame's additions as its flags do: decompressed size, encryption method, group. */
	old_title = text("Old compressed");
	both = text("Both");
	v23 = read_id3(
		id3_tag(3,
	            lft_cat(5,
	                    frame_with(3, "TIT2", lft_cat(2, lft_be32((uint32_t)old_title.len), zlib_stored(old_title)),
	                               0x0080, false),
	                    frame_with(3, "TPE1", lft_cat(2, lft_u8s(1, 9), text("Grouped")), 0x0020, false),
	                    frame_with(3, "TALB", lft_cat(2, lft_u8s(1, 1), lft_fill(10, 0x33)), 0x0040, false),
	                    frame_with(3, "TCOM",
	                               lft_cat(3, lft_be32((uint32_t)both.len), lft_u8s(1, 9), zlib_stored(both)), 0x00A0,
	                               false),
	                    /* Damaged compressed data is described, not read. */
	                    frame_with(3, "TPE2", lft_cat(2, lft_be32(10), lft_u8s(3, 0x78, 0x01, 0x05)), 0x0080, false)),
	            0));
	DD_EXPECT_STR(t, "TIT2 TPE1 TCOM TPE2", keys_of(v23));
	DD_EXPECT_STR(t, "Old compressed", v23->draft.properties.title);
	DD_EXPECT_STR(t, "Grouped", v23->draft.properties.artist);
	DD_EXPECT_STR(t, "Both", v23->draft.properties.composer);
	DD_EXPECT(t, v23->draft.properties.album.len == 0 && v23->draft.properties.album_artist.len == 0);
	DD_EXPECT_STR(t, "7 bytes", value_of(v23, "TPE2"));
	lft_end(t);
}

static void media_tags_read_the_id3v2_4_tags_itunes_wrote_with_plain_sizes(dd_test* t)
{
	reading* out;
	reading* kept;
	dd_view_u8 damaged;

	lft_begin(t);
	/* 295 is 00 00 01 27: no byte has its high bit, so read as syncsafe it is 167 and the walk goes astray. */
	out = read_id3(
		id3_tag(4,
	            lft_cat(4, frame_with(4, "TIT2", text("Before"), 0, true),
	                    frame_with(4, "COMM",
	                               lft_cat(4, lft_zeros(1), lft_str("eng"), lft_zeros(1), lft_fill(290, 'n')), 0, true),
	                    frame_with(4, "TALB", text_in(0, lft_fill(199, 'a')), 0, true),
	                    frame_with(4, "TPE1", text("After"), 0, true)),
	            30));
	DD_EXPECT_STR(t, "TIT2 COMM TALB TPE1", keys_of(out));
	DD_EXPECT_STR(t, "Before", out->draft.properties.title);
	DD_EXPECT_STR(t, "After", out->draft.properties.artist);
	DD_EXPECT(t, out->draft.properties.comment_count == 1 && out->draft.properties.comments[0].text.len == 290);

	/* A standard tag damaged partway is not taken for one: it keeps what came before the damage. */
	damaged = lft_cat(3, frame(4, "TIT2", text("Kept")),
	                  frame(4, "COMM", lft_cat(4, lft_zeros(1), lft_str("eng"), lft_zeros(1), lft_fill(290, 'n'))),
	                  lft_str("not a frame at all"));
	kept = read_id3(id3_tag(4, damaged, 30));
	DD_EXPECT_STR(t, "TIT2 COMM", keys_of(kept));
	lft_end(t);
}

/* Whether no tag is found in bytes: no size taken and no tags. */
static bool refused(dd_view_u8 b)
{
	const reading* out = read_id3(b);
	return out->size == 0 && out->draft.tag_count == 0;
}

static void media_tags_find_no_id3v2_tag_where_none_can_be_read(dd_test* t)
{
	static const uint32_t versions[] = {0, 1, 5, 0xFF};
	static const uint32_t lengths[] = {0, 1000};
	dd_view_u8 good;
	dd_view_u8 compressed;
	reading* out;
	size_t i;

	lft_begin(t);
	good = id3_tag(3, frame(3, "TIT2", text("Title")), 10);
	out = read_id3(good);
	DD_EXPECT_STR(t, "Title", out->draft.properties.title);
	DD_EXPECT_EQ_U64(t, good.len, out->size);

	DD_EXPECT(t, refused(lft_with_byte(good, 2, '2')));
	for (i = 0; i < sizeof versions / sizeof versions[0]; ++i)
	{
		DD_EXPECT(t, refused(lft_with_byte(good, 3, versions[i])));
	}
	DD_EXPECT(t, refused(lft_with_byte(good, 4, 0xFF)));
	DD_EXPECT(t, refused(lft_with_byte(good, 9, (good.len > 9 ? good.p[9] : 0u) | 0x80u)));
	DD_EXPECT(t, refused(lft_cut(good, 9)));

	DD_EXPECT_EQ_U64(t, 0, read_id3_at(good, good.len)->size);
	DD_EXPECT_EQ_U64(t, 0, read_id3_at(good, good.len + 100)->size);
	DD_EXPECT_EQ_U64(t, 0, read_id3_at(good, UINT64_MAX)->size);

	/* ID3v2.2's compression was never defined: the tag's size is known, its frames are not. */
	compressed = id3_tag_of(2, frame(2, "TT2", text("Title")), 0, 0x40, lft_zeros(0));
	out = read_id3(compressed);
	DD_EXPECT_EQ_U64(t, 0, out->draft.tag_count);
	DD_EXPECT_EQ_U64(t, compressed.len, out->size);
	/* Nor are a tag's frames after an extended header whose size is damaged. */
	for (i = 0; i < sizeof lengths / sizeof lengths[0]; ++i)
	{
		const dd_view_u8 extended = id3_tag_of(3, frame(3, "TIT2", text("Title")), 0, 0x40,
		                                       lft_cat(3, lft_be32(lengths[i]), lft_be16(0), lft_be32(0)));
		out = read_id3(extended);
		DD_EXPECT_EQ_U64(t, 0, out->draft.tag_count);
		DD_EXPECT_EQ_U64(t, extended.len, out->size);
	}
	lft_end(t);
}

static void media_tags_keep_what_an_id3v2_tag_held_before_it_was_cut_short_or_damaged(dd_test* t)
{
	static const uint32_t damages[] = {0x7F, 0xFF};
	dd_view_u8 cover;
	dd_view_u8 unsynchronised;
	size_t previous = 0;
	uint32_t version;
	size_t n;

	lft_begin(t);
	cover = image(200);
	for (version = 2; version <= 4; ++version)
	{
		const bool v2 = version == 2;
		dd_view_u8 frames[4];
		dd_view_u8 tag;
		size_t at = 10;
		size_t i;

		frames[0] = frame(version, v2 ? "TT2" : "TIT2", text("Title"));
		frames[1] = frame(version, v2 ? "TP1" : "TPE1", text_in(1, utf16("Artist")));
		frames[2] = frame(version, v2 ? "PIC" : "APIC", picture_body(version, v2 ? "JPG" : "image/jpeg", 3, "", cover));
		frames[3] = frame(version, v2 ? "TAL" : "TALB", text("Album"));
		tag = id3_tag(version, lft_join(frames, 4), 16);

		for (n = 0; n <= tag.len; ++n)
		{
			const dd_arena_mark mark = dd_arena_save(lft_arena());
			const reading* out = read_id3(lft_cut(tag, n));
			bool inside = true;
			size_t k;

			DD_EXPECT_EQ_U64(t, whole_frames(frames, 4, n), out->draft.tag_count);
			for (k = 0; k < out->draft.picture_count; ++k)
			{
				inside = inside && out->draft.pictures[k].location.offset + out->draft.pictures[k].location.size <= n;
			}
			DD_EXPECT(t, inside);
			dd_arena_restore(lft_arena(), mark);
		}

		/* A frame whose size claims more than the tag holds ends the frames before it. */
		for (i = 0; i < 4; ++i)
		{
			size_t d;
			for (d = 0; d < sizeof damages / sizeof damages[0]; ++d)
			{
				const dd_arena_mark mark = dd_arena_save(lft_arena());
				const dd_slice_u8 damaged = lft_dup(tag);
				size_t b;
				for (b = v2 ? 3u : 4u; b < (v2 ? 6u : 8u); ++b)
				{
					lft_poke(damaged, at + b, damages[d]);
				}
				DD_EXPECT_EQ_U64(t, i, read_id3(lft_view(damaged))->draft.tag_count);
				dd_arena_restore(lft_arena(), mark);
			}
			at += frames[i].len;
		}
	}

	/* Cut short, an unsynchronised tag keeps the frames before the cut too. */
	unsynchronised = unsynchronised_tag(3,
	                                    lft_cat(3, frame(3, "TIT2", text("Title")),
	                                            frame(3, "APIC", picture_body(3, "image/jpeg", 3, "", cover)),
	                                            frame(3, "TALB", text("Album"))),
	                                    0, lft_zeros(0));
	for (n = 0; n <= unsynchronised.len; ++n)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const reading* out = read_id3(lft_cut(unsynchronised, n));
		bool copied = true;
		size_t k;

		DD_EXPECT(t, out->draft.tag_count >= previous);
		previous = out->draft.tag_count;
		for (k = 0; k < out->draft.picture_count; ++k)
		{
			copied = copied && lft_same(out->draft.pictures[k].data, cover);
		}
		DD_EXPECT(t, copied);
		dd_arena_restore(lft_arena(), mark);
	}
	DD_EXPECT_EQ_U64(t, 3, previous);
	lft_end(t);
}

/* Whether a text begins with another. */
static bool begins_with(dd_string text, dd_string prefix)
{
	return text.len >= prefix.len && (prefix.len == 0 || memcmp(text.p, prefix.p, prefix.len) == 0);
}

static void media_tags_keep_what_an_id3v2_tag_held_before_its_file_failed_to_read(dd_test* t)
{
	dd_view_u8 cover;
	dd_view_u8 frames;
	int unsynchronised;

	lft_begin(t);
	cover = image(3000);
	frames = lft_cat(4, frame(3, "TIT2", text("Title")), frame(3, "APIC", picture_body(3, "image/jpeg", 3, "", cover)),
	                 frame(3, "TALB", text("Album")), frame(3, "TPE1", text("Artist")));

	for (unsynchronised = 0; unsynchronised <= 1; ++unsynchronised)
	{
		const dd_view_u8 file = lft_cat(2,
		                                unsynchronised != 0 ? unsynchronised_tag(3, frames, 0, lft_zeros(0))
		                                                    : id3_tag(3, frames, 20),
		                                lft_fill(100, 0xEE));
		const dd_string all = keys_of(read_id3(file));
		uint64_t limit;

		DD_EXPECT_STR(t, "TIT2 APIC TALB TPE1", all);
		for (limit = 0; limit <= file.len; limit += 97)
		{
			const dd_arena_mark mark = dd_arena_save(lft_arena());
			lft_failing_file s;
			lft_failing_file_init(&s, file, limit);
			DD_EXPECT(t, begins_with(all, keys_of(read_id3_from(&s.reader, 0, 256))));
			dd_arena_restore(lft_arena(), mark);
		}
	}
	lft_end(t);
}

/* ---- ID3v1, APE and Vorbis comments
   ----------------------------------------------------------------------------------- */

static dd_view_u8 fixed(const char* text, size_t size)
{
	const size_t n = strlen(text);
	return lft_cat(2, lft_bytes(text, n < size ? n : size), lft_zeros(n < size ? size - n : 0));
}

/* An ID3v1 tag; a track makes it ID3v1.1. */
static dd_view_u8 id3v1(const char* title, const char* artist, const char* album, const char* year, const char* comment,
                        int32_t track, uint32_t genre)
{
	return lft_cat(7, lft_str("TAG"), fixed(title, 30), fixed(artist, 30), fixed(album, 30), fixed(year, 4),
	               track < 0 ? fixed(comment, 30) : lft_cat(2, fixed(comment, 28), lft_u8s(2, 0, (int)track)),
	               lft_u8s(1, (int)genre));
}

static dd_view_u8 ape_item_flagged(const char* key, dd_view_u8 value, uint32_t flags)
{
	return lft_cat(4, lft_le32((uint32_t)value.len), lft_le32(flags), ztext(key), value);
}

static dd_view_u8 ape_item(const char* key, dd_view_u8 value)
{
	return ape_item_flagged(key, value, 0);
}

/* An APE tag of count items, joined: APEv2 with or without its header, or APEv1, which has none. */
static dd_view_u8 ape_tag_of(dd_view_u8 items, uint32_t count, uint32_t version, bool header)
{
	const uint32_t size = (uint32_t)items.len + 32;
	return lft_cat(4,
	               header ? lft_cat(6, lft_str("APETAGEX"), lft_le32(version), lft_le32(size), lft_le32(count),
	                                lft_le32(0xA0000000u), lft_zeros(8))
	                      : lft_zeros(0),
	               items,
	               lft_cat(5, lft_str("APETAGEX"), lft_le32(version), lft_le32(size), lft_le32(count),
	                       lft_le32(header ? 0x80000000u : 0u)),
	               lft_zeros(8));
}

static dd_view_u8 ape_tag(dd_view_u8 items, uint32_t count)
{
	return ape_tag_of(items, count, 2000, true);
}

static dd_string base64(dd_view_u8 data)
{
	static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	lft_buf out = lft_builder();
	size_t i;

	for (i = 0; i < data.len; i += 3)
	{
		const size_t n = data.len - i < 3 ? data.len - i : 3;
		uint32_t v = (uint32_t)data.p[i] << 16;
		if (n > 1)
		{
			v |= (uint32_t)data.p[i + 1] << 8;
		}
		if (n > 2)
		{
			v |= data.p[i + 2];
		}
		lft_put_u8(&out, (uint8_t)alphabet[v >> 18 & 63]);
		lft_put_u8(&out, (uint8_t)alphabet[v >> 12 & 63]);
		lft_put_u8(&out, n > 1 ? (uint8_t)alphabet[v >> 6 & 63] : '=');
		lft_put_u8(&out, n > 2 ? (uint8_t)alphabet[v & 63] : '=');
	}
	return dd_string_of_bytes(lft_buf_view(&out));
}

static dd_view_u8 flac_picture(uint32_t type, const char* mime, const char* description, dd_view_u8 image_bytes)
{
	return lft_cat(11, lft_be32(type), lft_be32((uint32_t)strlen(mime)), lft_str(mime),
	               lft_be32((uint32_t)strlen(description)), lft_str(description), lft_be32(640), lft_be32(480),
	               lft_be32(24), lft_be32(0), lft_be32((uint32_t)image_bytes.len), image_bytes);
}

static dd_view_u8 vorbis_block(const char* vendor, const dd_string* fields, size_t n)
{
	lft_buf b = lft_builder();
	size_t i;

	lft_put_le32(&b, (uint32_t)strlen(vendor));
	lft_put_text(&b, vendor);
	lft_put_le32(&b, (uint32_t)n);
	for (i = 0; i < n; ++i)
	{
		lft_put_le32(&b, (uint32_t)fields[i].len);
		lft_put(&b, dd_string_bytes(fields[i]));
	}
	return lft_buf_view(&b);
}

/* A field of a name and a value made of bytes, as a picture's base64 is. */
static dd_string field_of(const char* name, dd_string value)
{
	return lft_concat(2, str(name), value);
}

static bool read_vorbis(dd_view_u8 block, reading* out)
{
	return lf_read_vorbis_comments(block, lft_arena(), &out->draft);
}

/* An ID3v1 or APE tag read from a file at an offset or end, into a fresh draft. */
static bool read_id3v1_into(dd_view_u8 file, uint64_t offset, reading* out)
{
	lf_file f = open_file(lft_reader(file));
	return lf_read_id3v1(&f, offset, lft_arena(), &out->draft);
}

static uint64_t read_ape_into(dd_view_u8 file, uint64_t end, reading* out)
{
	lf_file f = open_file(lft_reader(file));
	return lf_read_ape_tag(&f, end, lft_arena(), &out->draft);
}

static void media_tags_read_id3v1_and_id3v1_1_taking_only_what_the_file_s_other_tags_lack(dd_test* t)
{
	dd_view_u8 tag;
	dd_view_u8 file;
	dd_view_u8 v10;
	reading* out;
	reading* plain;
	reading* tagged;
	reading* none;
	lf_media_text_draft* kept;
	lf_file fn;

	lft_begin(t);
	tag = id3v1("Caf\xE9 song   ", "Artist", "Album", "1999", "A comment", 7, 17);
	file = lft_cat(2, lft_fill(72, 0xEE), tag);
	out = new_reading();
	DD_EXPECT(t, read_id3v1_into(file, 72, out));

	DD_EXPECT_STR(t, "ID3v1:title ID3v1:artist ID3v1:album ID3v1:year ID3v1:comment ID3v1:track ID3v1:genre",
	              keys_of(out));
	DD_EXPECT_STR(t, "Caf\xC3\xA9 song", value_of(out, "ID3v1:title"));
	DD_EXPECT_STR(t, "Rock", value_of(out, "ID3v1:genre"));
	DD_EXPECT_STR(t, "Caf\xC3\xA9 song", out->draft.properties.title);
	DD_EXPECT_STR(t, "Rock", out->draft.properties.genre);
	DD_EXPECT_EQ_I64(t, 7, out->draft.properties.track);
	DD_EXPECT_EQ_I64(t, 1999, out->draft.properties.year);
	DD_EXPECT(t, !lf_date_valid(&out->draft.properties.created));
	DD_EXPECT(t, out->draft.properties.comment_count == 1 &&
	                 dd_string_eq(out->draft.properties.comments[0].text, str("A comment")));

	/* ID3v1.0's comment takes all thirty bytes, and 255 names no genre. */
	v10 = id3v1("T", "", "", "", "cccccccccccccccccccccccccccccc", -1, 255);
	plain = new_reading();
	DD_EXPECT(t, read_id3v1_into(v10, 0, plain));
	DD_EXPECT_STR(t, "ID3v1:title ID3v1:comment", keys_of(plain));
	DD_EXPECT_STR(t, "cccccccccccccccccccccccccccccc", value_of(plain, "ID3v1:comment"));
	DD_EXPECT_EQ_I64(t, 0, plain->draft.properties.track);

	/* What another tag already set stands. */
	tagged = new_reading();
	tagged->draft.properties.title = str("From ID3v2");
	tagged->draft.properties.year = 2001;
	lf_parse_media_date(str("2001-02-03"), &tagged->draft.properties.created);
	kept = (lf_media_text_draft*)lf_draft_push(lft_arena(), (void**)&tagged->draft.properties.comments,
	                                           &tagged->draft.properties.comment_count,
	                                           &tagged->draft.properties.comment_cap, sizeof(lf_media_text_draft),
	                                           _Alignof(lf_media_text_draft));
	if (DD_EXPECT(t, kept != NULL))
	{
		kept->text = str("Kept");
		kept->language = str("");
	}
	tagged->draft.properties.track = 2;
	DD_EXPECT(t, read_id3v1_into(file, 72, tagged));
	DD_EXPECT_STR(t, "From ID3v2", tagged->draft.properties.title);
	DD_EXPECT_STR(t, "Artist", tagged->draft.properties.artist);
	DD_EXPECT_EQ_I64(t, 2001, tagged->draft.properties.year);
	DD_EXPECT(t, same_date(&tagged->draft.properties.created, 2001, 2, 3));
	DD_EXPECT(t, tagged->draft.properties.comment_count == 1 &&
	                 dd_string_eq(tagged->draft.properties.comments[0].text, str("Kept")));
	DD_EXPECT_EQ_I64(t, 2, tagged->draft.properties.track);

	none = new_reading();
	fn = open_file(lft_reader(file));
	DD_EXPECT(t, !lf_read_id3v1(&fn, 0, lft_arena(), &none->draft));
	DD_EXPECT(t, !lf_read_id3v1(&fn, 73, lft_arena(), &none->draft));
	DD_EXPECT(t, !lf_read_id3v1(&fn, UINT64_MAX, lft_arena(), &none->draft));
	DD_EXPECT_EQ_U64(t, 0, none->draft.tag_count);
	lft_end(t);
}

static void media_tags_read_apev2_and_apev1_tags_from_their_footers_locating_cover_art(dd_test* t)
{
	dd_view_u8 front;
	dd_view_u8 back;
	dd_view_u8 tag;
	dd_view_u8 file;
	dd_view_u8 bare;
	dd_view_u8 old;
	dd_view_u8 binary;
	reading* out;
	reading* b;
	reading* o;
	reading* bin;
	reading* none;
	const lf_properties_draft* p;
	lf_file fn;

	lft_begin(t);
	front = image(500);
	back = image_of(64, 5);
	tag = ape_tag(lft_cat(13, ape_item("Title", lft_str("Song")), ape_item("Artist", lft_lit("One\0Two", 7)),
	                      ape_item("Album Artist", lft_str("Band")), ape_item("Year", lft_str("2004-05-03")),
	                      ape_item("Track", lft_str("3/10")), ape_item("DISC", lft_str("1/2")),
	                      ape_item("genre", lft_str("Jazz")), ape_item("Comment", lft_str("Nice")),
	                      ape_item("Rating", lft_str("4")),
	                      ape_item_flagged("Cover Art (Front)", lft_cat(2, ztext("cover.jpg"), front), 2),
	                      ape_item_flagged("Cover Art (Back)", lft_cat(2, ztext("back"), back), 2),
	                      ape_item_flagged("Data", lft_fill(10, 1), 2),
	                      ape_item_flagged("Related", lft_str("http://example.com/"), 4)),
	              13);
	file = lft_cat(3, lft_fill(100, 0xEE), tag, id3v1("Title", "", "", "", "", -1, 255));
	out = new_reading();
	DD_EXPECT_EQ_U64(t, tag.len, read_ape_into(file, file.len - 128, out));

	DD_EXPECT_STR(
		t,
		"Title Artist Album Artist Year Track DISC genre Comment Rating Cover Art (Front) Cover Art (Back) Data "
		"Related",
		keys_of(out));
	DD_EXPECT_STR(t, "One; Two", value_of(out, "Artist"));
	DD_EXPECT_STR(t, "image/jpeg, front cover, 500 bytes", value_of(out, "Cover Art (Front)"));
	DD_EXPECT_STR(t, "10 bytes", value_of(out, "Data"));
	DD_EXPECT_STR(t, "http://example.com/", value_of(out, "Related"));

	p = &out->draft.properties;
	DD_EXPECT_STR(t, "Song", p->title);
	DD_EXPECT_STR(t, "One; Two", p->artist);
	DD_EXPECT_STR(t, "Band", p->album_artist);
	DD_EXPECT_STR(t, "Jazz", p->genre);
	DD_EXPECT(t, same_date(&p->created, 2004, 5, 3));
	DD_EXPECT_EQ_I64(t, 2004, p->year);
	DD_EXPECT(t, p->track == 3 && p->track_count == 10 && p->disc == 1 && p->disc_count == 2);
	DD_EXPECT(t, p->comment_count == 1 && dd_string_eq(p->comments[0].text, str("Nice")));
	DD_EXPECT(t, rating_is(p, 4));

	DD_EXPECT_EQ_U64(t, 2, out->draft.picture_count);
	if (out->draft.picture_count == 2)
	{
		const lf_media_picture_draft* pictures = out->draft.pictures;
		DD_EXPECT_EQ_U64(t, find_bytes(file, front), pictures[0].location.offset);
		DD_EXPECT_EQ_U64(t, 500, pictures[0].location.size);
		DD_EXPECT(t, dd_string_eq(pictures[0].mime_type, str("image/jpeg")) && pictures[0].type == 3 &&
		                 dd_string_eq(pictures[0].description, str("cover.jpg")));
		DD_EXPECT_EQ_U64(t, find_bytes(file, back), pictures[1].location.offset);
		DD_EXPECT(t, pictures[1].mime_type.len == 0 && pictures[1].type == 4);
	}

	/* Without its header the tag is the footer's size; APEv1 has none, and Latin-1 text. */
	bare = ape_tag_of(ape_item("Title", lft_str("Bare")), 1, 2000, false);
	b = new_reading();
	DD_EXPECT_EQ_U64(t, bare.len, read_ape_into(bare, bare.len, b));
	DD_EXPECT_STR(t, "Bare", b->draft.properties.title);

	old = ape_tag_of(ape_item_flagged("Title", lft_str("Caf\xE9"), 2), 1, 1000, false);
	o = new_reading();
	DD_EXPECT_EQ_U64(t, old.len, read_ape_into(old, old.len, o));
	DD_EXPECT_STR(t, "Caf\xC3\xA9", o->draft.properties.title);
	DD_EXPECT_EQ_U64(t, 0, o->draft.picture_count);

	/* A binary item is described, and the description is no property's value. */
	binary = ape_tag(ape_item_flagged("Title", lft_str("Binary"), 2), 1);
	bin = new_reading();
	(void)read_ape_into(binary, binary.len, bin);
	DD_EXPECT_STR(t, "6 bytes", value_of(bin, "Title"));
	DD_EXPECT_EQ_U64(t, 0, bin->draft.properties.title.len);

	none = new_reading();
	fn = open_file(lft_reader(file));
	DD_EXPECT_EQ_U64(t, 0, lf_read_ape_tag(&fn, file.len, lft_arena(), &none->draft));
	DD_EXPECT_EQ_U64(t, 0, lf_read_ape_tag(&fn, 10, lft_arena(), &none->draft));
	DD_EXPECT_EQ_U64(t, 0, lf_read_ape_tag(&fn, file.len + 1, lft_arena(), &none->draft));
	DD_EXPECT_EQ_U64(t, 0, none->draft.tag_count);
	lft_end(t);
}

static void media_tags_keep_what_an_ape_tag_held_before_its_damage(dd_test* t)
{
	static const size_t items_at = 32;
	dd_view_u8 items[4];
	dd_view_u8 tag;
	dd_view_u8 unended;
	dd_slice_u8 counted;
	reading* c;
	reading* u;
	size_t size_at;
	size_t at = items_at;
	size_t n;
	size_t i;
	int d;

	lft_begin(t);
	items[0] = ape_item("Title", lft_str("Song"));
	items[1] = ape_item("Artist", lft_str("Artist"));
	items[2] = ape_item_flagged("Cover Art (Front)", lft_cat(2, ztext("a.png"), image(300)), 2);
	items[3] = ape_item("Album", lft_str("Album"));
	tag = ape_tag(lft_join(items, 4), 4);

	/* Only the tag that ends where it is looked for is found. */
	for (n = 0; n <= tag.len; ++n)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		reading* out = new_reading();
		DD_EXPECT_EQ_U64(t, n == tag.len ? tag.len : 0, read_ape_into(lft_cut(tag, n), n, out));
		dd_arena_restore(lft_arena(), mark);
	}

	/* A footer whose size is wrong reads no further than its bytes allow. */
	size_at = tag.len - 32 + 12;
	for (d = -40; d <= 40; ++d)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const dd_slice_u8 damaged = lft_dup(tag);
		reading* out = new_reading();
		lft_poke_le32(damaged, size_at, (uint32_t)((int)(tag.len - 32) + d));
		(void)read_ape_into(lft_view(damaged), damaged.len, out);
		if (d == 0)
		{
			DD_EXPECT_EQ_U64(t, 4, out->draft.tag_count);
		}
		DD_EXPECT(t, out->draft.tag_count <= 4);
		dd_arena_restore(lft_arena(), mark);
	}

	/* An item whose size runs past the tag ends the items before it. */
	for (i = 0; i < 4; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		reading* out = new_reading();
		DD_EXPECT_EQ_U64(t, tag.len, read_ape_into(lft_with_byte(tag, at + 3, 0x7F), tag.len, out));
		DD_EXPECT_EQ_U64(t, i, out->draft.tag_count);
		dd_arena_restore(lft_arena(), mark);
		at += items[i].len;
	}

	/* A count past the items stops at the footer; a key without its NUL stops the items. */
	counted = lft_dup(tag);
	lft_poke(counted, tag.len - 32 + 16, 200);
	c = new_reading();
	(void)read_ape_into(lft_view(counted), counted.len, c);
	DD_EXPECT_EQ_U64(t, 4, c->draft.tag_count);

	unended = ape_tag(lft_cat(2, ape_item("Title", lft_str("Song")),
	                          lft_cat(4, lft_le32(1), lft_le32(0), lft_fill(300, 'K'),
	                                  lft_cat(2, lft_zeros(1), lft_str("x")))),
	                  2);
	u = new_reading();
	(void)read_ape_into(unended, unended.len, u);
	DD_EXPECT_STR(t, "Title", keys_of(u));
	lft_end(t);
}

static void media_tags_read_vorbis_comments_their_pictures_and_their_vendor(dd_test* t)
{
	dd_view_u8 front;
	dd_view_u8 legacy;
	dd_string fields[20];
	reading* out;
	reading* named;
	reading* earlier;
	const lf_properties_draft* p;
	const dd_string encoder_field = DD_STR("ENCODER=Lavf61");

	lft_begin(t);
	front = image(400);
	legacy = image_of(120, 9);
	fields[0] = str("TITLE=Song");
	fields[1] = str("ARTIST=One");
	fields[2] = str("artist=Two");
	fields[3] = str("ALBUMARTIST=Band");
	fields[4] = str("DATE=2004-05-03");
	fields[5] = str("TRACKNUMBER=3");
	fields[6] = str("TRACKTOTAL=12");
	fields[7] = str("DISCNUMBER=1/2");
	fields[8] = str("COMMENT=First");
	fields[9] = str("DESCRIPTION=Second");
	fields[10] = str("ORGANIZATION=Label");
	fields[11] = str("RATING=80");
	fields[12] = str("ORIGINALYEAR=1969");
	fields[13] = str("GENRE=");
	fields[14] = str("NOEQUALS");
	fields[15] = str("=no name");
	fields[16] = field_of("METADATA_BLOCK_PICTURE=", base64(flac_picture(3, "image/jpeg", "Front", front)));

	fields[17] = field_of("COVERART=", base64(legacy));
	fields[18] = str("COVERARTMIME=image/png");
	fields[19] = str("METADATA_BLOCK_PICTURE=not base64!");
	out = new_reading();
	DD_EXPECT(t, read_vorbis(vorbis_block("Xiph.Org libVorbis I 20200704", fields, 20), out));
	DD_EXPECT_STR(
		t,
		"vendor TITLE ARTIST ALBUMARTIST DATE TRACKNUMBER TRACKTOTAL DISCNUMBER COMMENT DESCRIPTION ORGANIZATION "
		"RATING ORIGINALYEAR METADATA_BLOCK_PICTURE COVERART COVERARTMIME METADATA_BLOCK_PICTURE",
		keys_of(out));
	DD_EXPECT_STR(t, "Xiph.Org libVorbis I 20200704", value_of(out, "vendor"));
	DD_EXPECT_STR(t, "One; Two", value_of(out, "ARTIST"));
	DD_EXPECT_STR(t, "image/jpeg, front cover, 400 bytes", value_of(out, "METADATA_BLOCK_PICTURE"));
	DD_EXPECT_STR(t, "front cover, 120 bytes", value_of(out, "COVERART"));

	p = &out->draft.properties;
	DD_EXPECT_STR(t, "Song", p->title);
	DD_EXPECT_STR(t, "One; Two", p->artist);
	DD_EXPECT_STR(t, "Band", p->album_artist);
	DD_EXPECT(t, same_date(&p->created, 2004, 5, 3));
	DD_EXPECT(t, p->track == 3 && p->track_count == 12 && p->disc == 1 && p->disc_count == 2);
	DD_EXPECT(t, p->comment_count == 2 && dd_string_eq(p->comments[0].text, str("First")) &&
	                 dd_string_eq(p->comments[1].text, str("Second")));
	DD_EXPECT_STR(t, "Label", p->publisher);
	DD_EXPECT(t, rating_is(p, 4));
	DD_EXPECT(t, same_date(&p->original_release, 1969, 0, 0));
	DD_EXPECT_EQ_U64(t, 0, p->genre.len);
	DD_EXPECT_STR(t, "Xiph.Org libVorbis I 20200704", p->encoder);

	DD_EXPECT_EQ_U64(t, 2, out->draft.picture_count);
	if (out->draft.picture_count == 2)
	{
		const lf_media_picture_draft* pictures = out->draft.pictures;
		DD_EXPECT(t, lft_same(pictures[0].data, front) && lf_byte_range_empty(pictures[0].location));
		DD_EXPECT(t, dd_string_eq(pictures[0].mime_type, str("image/jpeg")) && pictures[0].type == 3 &&
		                 dd_string_eq(pictures[0].description, str("Front")));
		DD_EXPECT(t, lft_same(pictures[1].data, legacy) && dd_string_eq(pictures[1].mime_type, str("image/png")));
	}

	/* An encoder field is the encoder; so is what another tag already named. */
	named = new_reading();
	DD_EXPECT(t, read_vorbis(vorbis_block("libFLAC 1.4.3", &encoder_field, 1), named));
	DD_EXPECT_STR(t, "Lavf61", named->draft.properties.encoder);

	earlier = new_reading();
	earlier->draft.properties.encoder = str("From ID3v2");
	DD_EXPECT(t, read_vorbis(vorbis_block("libFLAC 1.4.3", NULL, 0), earlier));
	DD_EXPECT_STR(t, "From ID3v2", earlier->draft.properties.encoder);
	lft_end(t);
}

/* The keywords a draft holds, joined with '|'. */
static dd_string keywords_of(const lf_properties_draft* p)
{
	lft_buf b = lft_builder();
	size_t i;
	for (i = 0; i < p->keyword_count; ++i)
	{
		if (b.len != 0)
		{
			lft_put_u8(&b, '|');
		}
		lft_put(&b, dd_string_bytes(p->keywords[i]));
	}
	return dd_string_of_bytes(lft_buf_view(&b));
}

/* A tag's key and value, as apply_all takes them. */
typedef struct tag_pair
{
	const char* key;
	const char* value;
} tag_pair;

static lf_properties_draft spare_properties;

static lf_properties_draft* new_properties(void)
{
	lf_properties_draft* p = (lf_properties_draft*)dd_arena_alloc(lft_arena(), sizeof(lf_properties_draft),
	                                                              _Alignof(lf_properties_draft));
	if (p == NULL)
	{
		p = &spare_properties;
		memset(p, 0, sizeof *p);
	}
	return p;
}

/* The properties tags apply to, their text in the test's arena. */
static lf_properties_draft* apply_in(lf_tag_family family, const tag_pair* tags, size_t n, const char* language)
{
	lf_properties_draft* p = new_properties();
	size_t i;
	for (i = 0; i < n; ++i)
	{
		lf_apply_tag(p, lft_arena(), family, str(tags[i].key), str(tags[i].value), str(language));
	}
	return p;
}

static lf_properties_draft* apply_all(lf_tag_family family, const tag_pair* tags, size_t n)
{
	return apply_in(family, tags, n, "");
}

static lf_properties_draft* apply_one(lf_tag_family family, const char* key, dd_string value)
{
	lf_properties_draft* p = new_properties();
	lf_apply_tag(p, lft_arena(), family, str(key), value, str(""));
	return p;
}

static size_t tags_keyed(const reading* r, const char* key)
{
	size_t n = 0;
	size_t i;
	for (i = 0; i < r->draft.tag_count; ++i)
	{
		n += dd_string_eq(r->draft.tags[i].key, str(key)) ? 1u : 0u;
	}
	return n;
}

static void media_tags_join_a_vorbis_field_name_that_repeats_into_one_tag_but_not_its_pictures(dd_test* t)
{
	static const tag_pair several[] = {{"TDRC", "2004; 2005"}, {"TRCK", "3/12; 4"}, {"TPOS", " ; 2"}};
	static const tag_pair ratings[] = {{"Rating", "5; 1"}};
	/* clang-format off */
	static const tag_pair places[] = {{"\xC2\xA9" "xyz", "+10.0+020.0/; +11.0+021.0/"}};
	/* clang-format on */
	const dd_string second_field = DD_STR("ARTIST=D");
	dd_view_u8 front;
	dd_view_u8 back;
	dd_string fields[23];
	reading* out;
	const lf_properties_draft* p;
	const lf_properties_draft* joined;

	lft_begin(t);
	front = image(64);
	back = image_of(48, 5);
	fields[0] = str("ARTIST=A");
	fields[1] = str("TITLE=Song");
	fields[2] = str("artist=B");
	fields[3] = str("Artist=");
	fields[4] = str("ARTIST=C");
	fields[5] = str("GENRE=");
	fields[6] = str("KEYWORDS=one,two");
	fields[7] = str("COMMENT=First");
	fields[8] = str("keywords=Two; three");
	fields[9] = str("COMMENT=Second");
	fields[10] = str("DATE=2004-05-03");
	fields[11] = str("DATE=2011");
	fields[12] = str("TRACKNUMBER=3");
	fields[13] = str("TRACKNUMBER=4/9");
	fields[14] = str("RATING=4");
	fields[15] = str("RATING=1");
	fields[16] = field_of("METADATA_BLOCK_PICTURE=", base64(flac_picture(3, "image/jpeg", "", front)));
	fields[17] = field_of("COVERART=", base64(front));
	fields[18] = str("COVERARTMIME=image/jpeg");
	fields[19] = str("genre=Rock");
	fields[20] = field_of("METADATA_BLOCK_PICTURE=", base64(flac_picture(4, "image/png", "", back)));
	fields[21] = field_of("COVERART=", base64(back));
	fields[22] = str("COVERARTMIME=image/png");

	out = new_reading();
	DD_EXPECT(t, read_vorbis(vorbis_block("vendor", fields, 23), out));

	/* One tag a name, where it first appears, its values in file order; each picture its own. */
	DD_EXPECT_STR(t,
	              "vendor ARTIST TITLE GENRE KEYWORDS COMMENT DATE TRACKNUMBER RATING METADATA_BLOCK_PICTURE COVERART "
	              "COVERARTMIME METADATA_BLOCK_PICTURE COVERART",
	              keys_of(out));
	DD_EXPECT_STR(t, "A; B; C", value_of(out, "ARTIST"));
	DD_EXPECT_STR(t, "Rock", value_of(out, "GENRE"));
	DD_EXPECT_STR(t, "one,two; Two; three", value_of(out, "KEYWORDS"));
	DD_EXPECT_STR(t, "First; Second", value_of(out, "COMMENT"));
	DD_EXPECT_STR(t, "2004-05-03; 2011", value_of(out, "DATE"));
	DD_EXPECT_STR(t, "image/jpeg; image/png", value_of(out, "COVERARTMIME"));

	p = &out->draft.properties;
	DD_EXPECT_STR(t, "A; B; C", p->artist);
	DD_EXPECT_STR(t, "Rock", p->genre);
	DD_EXPECT_STR(t, "one|two|three", keywords_of(p));
	DD_EXPECT(t, p->comment_count == 1 && dd_string_eq(p->comments[0].text, str("First; Second")));

	/* A property that holds one value takes the first. */
	DD_EXPECT(t, same_date(&p->created, 2004, 5, 3) && p->year == 2004);
	DD_EXPECT(t, p->track == 3 && p->track_count == 0);
	DD_EXPECT(t, rating_is(p, 4));

	DD_EXPECT_EQ_U64(t, 4, out->draft.picture_count);
	if (out->draft.picture_count == 4)
	{
		const lf_media_picture_draft* pictures = out->draft.pictures;
		DD_EXPECT(t, lft_same(pictures[0].data, front) && dd_string_eq(pictures[0].mime_type, str("image/jpeg")));
		DD_EXPECT(t, lft_same(pictures[1].data, front) && dd_string_eq(pictures[1].mime_type, str("image/jpeg")));
		DD_EXPECT(t, lft_same(pictures[2].data, back) && dd_string_eq(pictures[2].mime_type, str("image/png")) &&
		                 pictures[2].type == 4);
		DD_EXPECT(t, lft_same(pictures[3].data, back) && dd_string_eq(pictures[3].mime_type, str("image/png")));
	}

	/* Each block is joined on its own: a second stream's comments are tags of their own. */
	DD_EXPECT(t, read_vorbis(vorbis_block("vendor", &second_field, 1), out));
	DD_EXPECT_EQ_U64(t, 2, tags_keyed(out, "ARTIST"));
	DD_EXPECT_STR(t, "D", out->draft.properties.artist);

	/* Other containers' values joined from several take the same rule. */
	joined = apply_all(LF_TAG_FAMILY_ID3V2, several, 3);
	DD_EXPECT(t, same_date(&joined->created, 2004, 0, 0) && joined->track == 3 && joined->track_count == 12 &&
	                 joined->disc == 0);
	DD_EXPECT(t, rating_is(apply_all(LF_TAG_FAMILY_APE, ratings, 1), 5));
	DD_EXPECT(t, apply_all(LF_TAG_FAMILY_QUICKTIME, places, 1)->has_location);
	lft_end(t);
}

/* A COVERART the arena cannot list takes no COVERARTMIME given before it: the type would land past the pictures there
   are. */
static void media_tags_give_no_type_to_a_vorbis_cover_the_arena_refused(dd_test* t)
{
	enum
	{
		full = 4096
	};
	static uint8_t memory[32768];
	dd_string fields[2];
	dd_arena small;
	lf_media_draft draft;
	lf_media_picture_draft* pictures;

	lft_begin(t);
	fields[0] = str("COVERARTMIME=image/png");
	fields[1] = field_of("COVERART=", base64(image(64)));

	/* A list of pictures already at its capacity, and an arena too small to grow it, with one entry past its end. */
	pictures = (lf_media_picture_draft*)dd_arena_array(lft_arena(), full + 1, sizeof *pictures,
	                                                   _Alignof(lf_media_picture_draft));
	DD_EXPECT(t, pictures != NULL);
	if (pictures == NULL)
	{
		lft_end(t);
		return;
	}
	memset(&draft, 0, sizeof draft);
	draft.pictures = pictures;
	draft.picture_count = full;
	draft.picture_cap = full;
	dd_arena_init(&small, dd_slice_u8_make(memory, sizeof memory));

	DD_EXPECT(t, lf_read_vorbis_comments(vorbis_block("vendor", fields, 2), &small, &draft));
	DD_EXPECT_EQ_U64(t, full, draft.picture_count);
	DD_EXPECT_EQ_U64(t, 0, pictures[full].mime_type.len);
	lft_end(t);
}

static void media_tags_keep_what_a_vorbis_comment_block_held_before_its_damage(dd_test* t)
{
	dd_string fields[4];
	dd_view_u8 block;
	reading* v;
	reading* f;
	size_t ends[4];
	size_t end = 4 + 6 + 4;
	size_t n;
	size_t i;

	lft_begin(t);
	fields[0] = str("TITLE=Song");
	fields[1] = str("ARTIST=Artist");
	fields[2] = field_of("METADATA_BLOCK_PICTURE=", base64(flac_picture(3, "image/png", "", image(50))));
	fields[3] = str("ALBUM=Album");
	block = vorbis_block("vendor", fields, 4);
	for (i = 0; i < 4; ++i)
	{
		end += 4 + fields[i].len;
		ends[i] = end;
	}

	for (n = 0; n <= block.len; ++n)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		reading* out = new_reading();
		const bool parsed = read_vorbis(lft_cut(block, n), out);
		size_t whole = 0;

		for (i = 0; i < 4; ++i)
		{
			whole += ends[i] <= n ? 1u : 0u;
		}
		DD_EXPECT(t, parsed == (n >= 14));
		DD_EXPECT_EQ_U64(t, parsed ? 1 + whole : 0, out->draft.tag_count);
		dd_arena_restore(lft_arena(), mark);
	}

	/* A vendor or field longer than the block ends it. */
	v = new_reading();
	DD_EXPECT(t, !read_vorbis(lft_with_byte(block, 3, 0x10), v));

	f = new_reading();
	DD_EXPECT(t, read_vorbis(lft_with_byte(block, 14 + 3, 0x10), f));
	DD_EXPECT_STR(t, "vendor", keys_of(f));
	lft_end(t);
}

static bool read_picture(dd_view_u8 block, uint64_t offset, lf_media_picture_draft* out)
{
	memset(out, 0, sizeof *out);
	return lf_read_flac_picture(block, offset, lft_arena(), out);
}

static void media_tags_read_flac_pictures_located_in_the_file_or_copied(dd_test* t)
{
	dd_view_u8 picture;
	dd_view_u8 block;
	size_t fields;
	lf_media_picture_draft copied;
	lf_media_picture_draft located;
	lf_media_picture_draft refused_picture;
	size_t n;

	lft_begin(t);
	picture = image(256);
	block = flac_picture(4, "image/png", "Back", picture);
	fields = block.len - picture.len;
	DD_EXPECT(t, read_picture(block, 0, &copied));
	DD_EXPECT(t, lft_same(copied.data, picture) && lf_byte_range_empty(copied.location));
	DD_EXPECT(t, dd_string_eq(copied.mime_type, str("image/png")) && copied.type == 4 &&
	                 dd_string_eq(copied.description, str("Back")));

	DD_EXPECT(t, read_picture(block, 1000, &located));
	DD_EXPECT_EQ_U64(t, 0, located.data.len);
	DD_EXPECT_EQ_U64(t, 1000 + fields, located.location.offset);
	DD_EXPECT_EQ_U64(t, 256, located.location.size);

	/* Located, the block need hold only the fields before the image. */
	for (n = 0; n <= block.len; ++n)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		lf_media_picture_draft a;
		lf_media_picture_draft b;
		DD_EXPECT(t, read_picture(lft_cut(block, n), 0, &a) == (n == block.len));
		DD_EXPECT(t, read_picture(lft_cut(block, n), 1000, &b) == (n >= fields));
		dd_arena_restore(lft_arena(), mark);
	}

	DD_EXPECT(t, !read_picture(flac_picture(3, "-->", "", lft_str("http://example.com/a.jpg")), 0, &refused_picture));
	DD_EXPECT(t, !read_picture(flac_picture(3, "image/png", "", lft_zeros(0)), 0, &refused_picture));
	DD_EXPECT(t, !read_picture(lft_with_byte(block, 4, 0x7F), 1000, &refused_picture));
	DD_EXPECT(t, !read_picture(lft_with_byte(block, fields - 4, 0x7F), 0, &refused_picture));
	lft_end(t);
}

/* ---- The tag mapping
   -------------------------------------------------------------------------------------------------- */

static bool has_comment(const lf_properties_draft* p, const char* text)
{
	return p->comment_count == 1 && dd_string_eq(p->comments[0].text, str(text));
}

static void media_tags_map_itunes_and_quicktime_names(dd_test* t)
{
	/* clang-format off */
	static const tag_pair itunes_tags[] = {
		{"\xC2\xA9" "nam", "Title"}, {"\xC2\xA9" "ART", "Artist"}, {"aART", "Album Artist"}, {"\xC2\xA9" "alb",
		                                                                                      "Album"},
		{"\xC2\xA9" "cmt", "Comment"}, {"\xC2\xA9" "day", "2007-11-09T08:00:00Z"}, {"\xC2\xA9" "gen", "Pop"}, {"trkn",
		                                                                                                       "7/12"},
		{"disk", "1/2"}, {"\xC2\xA9" "wrt", "Composer"}, {"\xC2\xA9" "too", "Lavf54.63.100"}, {"cprt", "(c) 2007"},
		{"desc", "Description"}, {"ldes", "Synopsis"}, {"tvsh", "Show"}, {"tvsn", "2"}, {"tves", "5"},
		{"keyw", "gadget, test; Gadget"}, {"\xC2\xA9" "pub", "Publisher"}, {"rtng", "1"},
	};
	static const tag_pair gnre_18[] = {{"gnre", "18"}};
	static const tag_pair gnre_0[] = {{"gnre", "0"}};
	static const tag_pair gnre_500[] = {{"gnre", "500"}};
	static const tag_pair encoders[] = {{"\xC2\xA9" "enc", "First"}, {"\xC2\xA9" "too", "Second"}};
	static const tag_pair exact[] = {{"\xC2\xA9" "NAM", "x"}, {"AART", "x"}};
	static const tag_pair generic[] = {{"Title", "Generic"}};
	static const tag_pair quicktime_tags[] = {
		{"\xC2\xA9" "xyz", "+51.5142-000.0985+012.000/"}, {"\xC2\xA9" "mak", "Apple"}, {"\xC2\xA9" "mod", "iPhone 4"},
		{"titl", "3GPP title"}, {"auth", "Author"}, {"albm", "3GPP album"}, {"dscp", "3GPP description"}, {"yrrc",
		                                                                                                   "2005"},
		{"perf", "Performer"}, {"gnre", "Speech"}, {"\xC2\xA9" "swr", "QuickTime 7"}, {"\xC2\xA9" "key", "apple"},
		{"com.apple.quicktime.displayname", "Not the title"},
	};
	/* clang-format on */
	static const tag_pair key_tags[] = {
		{"com.apple.quicktime.make", "Apple"},
		{"com.apple.quicktime.model", "iPhone 12"},
		{"com.apple.quicktime.software", "16.1"},
		{"com.apple.quicktime.creationdate", "2011-03-13T15:13:49+0100"},
		{"com.apple.quicktime.location.ISO6709", "+51.5142-000.0985/"},
		{"com.apple.quicktime.displayname", "Display name"},
		{"com.apple.quicktime.artist", "Artist"},
		{"com.apple.quicktime.author", "Author"},
		{"com.apple.quicktime.album", "Album"},
		{"com.apple.quicktime.comment", "Comment"},
		{"com.apple.quicktime.description", "Description"},
		{"com.apple.quicktime.keywords", "one,two"},
		{"com.apple.quicktime.copyright", "Copyright"},
		{"com.apple.quicktime.genre", "Genre"},
		{"com.apple.quicktime.year", "2010"},
	};
	static const tag_pair titled[] = {{"com.apple.quicktime.title", "Title"},
	                                  {"com.apple.quicktime.displayname", "Name"}};
	const lf_properties_draft* itunes;
	const lf_properties_draft* quicktime;
	const lf_properties_draft* keys;

	lft_begin(t);
	itunes = apply_all(LF_TAG_FAMILY_ITUNES, itunes_tags, sizeof itunes_tags / sizeof itunes_tags[0]);
	DD_EXPECT_STR(t, "Title", itunes->title);
	DD_EXPECT_STR(t, "Artist", itunes->artist);
	DD_EXPECT_STR(t, "Album Artist", itunes->album_artist);
	DD_EXPECT_STR(t, "Album", itunes->album);
	DD_EXPECT(t, has_comment(itunes, "Comment"));
	DD_EXPECT(t, same_date(&itunes->created, 2007, 11, 9) && same_time(&itunes->created, 8, 0, 0));
	DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_UTC, itunes->created.zone);
	DD_EXPECT_EQ_I64(t, 2007, itunes->year);
	DD_EXPECT_STR(t, "Pop", itunes->genre);
	DD_EXPECT(t, itunes->track == 7 && itunes->track_count == 12 && itunes->disc == 1 && itunes->disc_count == 2);
	DD_EXPECT_STR(t, "Composer", itunes->composer);
	DD_EXPECT_STR(t, "Lavf54.63.100", itunes->encoder);
	DD_EXPECT_STR(t, "(c) 2007", itunes->copyright);
	DD_EXPECT_STR(t, "Description", itunes->description);
	DD_EXPECT_STR(t, "Synopsis", itunes->synopsis);
	DD_EXPECT_STR(t, "Show", itunes->show);
	DD_EXPECT(t, itunes->season == 2 && itunes->episode == 5);
	DD_EXPECT_STR(t, "gadget|test", keywords_of(itunes));
	DD_EXPECT_STR(t, "Publisher", itunes->publisher);
	/* rtng is iTunes' content advisory. */
	DD_EXPECT(t, !itunes->has_rating);

	/* gnre is an ID3v1 genre's number plus one. */
	DD_EXPECT_STR(t, "Rock", apply_all(LF_TAG_FAMILY_ITUNES, gnre_18, 1)->genre);
	DD_EXPECT_EQ_U64(t, 0, apply_all(LF_TAG_FAMILY_ITUNES, gnre_0, 1)->genre.len);
	DD_EXPECT_EQ_U64(t, 0, apply_all(LF_TAG_FAMILY_ITUNES, gnre_500, 1)->genre.len);
	DD_EXPECT_STR(t, "Second", apply_all(LF_TAG_FAMILY_ITUNES, encoders, 2)->encoder);

	/* Atom names are exact; FFmpeg's own names are not. */
	DD_EXPECT_EQ_U64(t, 0, apply_all(LF_TAG_FAMILY_ITUNES, exact, 2)->title.len);
	DD_EXPECT_STR(t, "Generic", apply_all(LF_TAG_FAMILY_ITUNES, generic, 1)->title);

	quicktime = apply_all(LF_TAG_FAMILY_QUICKTIME, quicktime_tags, sizeof quicktime_tags / sizeof quicktime_tags[0]);
	DD_EXPECT(t, quicktime->has_location && lft_near(quicktime->location.latitude, 51.5142) &&
	                 lft_near(quicktime->location.longitude, -0.0985));
	DD_EXPECT(t, quicktime->has_altitude && lft_near(quicktime->altitude, 12.0));
	DD_EXPECT_STR(t, "Apple", quicktime->camera_make);
	DD_EXPECT_STR(t, "iPhone 4", quicktime->camera_model);
	DD_EXPECT_STR(t, "3GPP title", quicktime->title);
	DD_EXPECT_STR(t, "Author", quicktime->artist);
	DD_EXPECT_STR(t, "3GPP album", quicktime->album);
	DD_EXPECT_STR(t, "3GPP description", quicktime->description);
	DD_EXPECT(t, same_date(&quicktime->created, 2005, 0, 0) && quicktime->year == 2005);
	DD_EXPECT_STR(t, "Performer", quicktime->performer);
	DD_EXPECT_STR(t, "Speech", quicktime->genre);
	DD_EXPECT_STR(t, "QuickTime 7", quicktime->encoder);
	DD_EXPECT_STR(t, "apple", keywords_of(quicktime));

	keys = apply_all(LF_TAG_FAMILY_QUICKTIME, key_tags, sizeof key_tags / sizeof key_tags[0]);
	DD_EXPECT_STR(t, "Apple", keys->camera_make);
	DD_EXPECT_STR(t, "iPhone 12", keys->camera_model);
	DD_EXPECT_STR(t, "16.1", keys->encoder);
	DD_EXPECT(t, same_date(&keys->created, 2011, 3, 13) && same_time(&keys->created, 15, 13, 49));
	DD_EXPECT(t, keys->created.zone == LF_TIME_ZONE_OFFSET && keys->created.offset_minutes == 60);
	DD_EXPECT(t, keys->has_location && !keys->has_altitude);
	DD_EXPECT_STR(t, "Display name", keys->title);
	DD_EXPECT_STR(t, "Author", keys->artist);
	DD_EXPECT_STR(t, "Album", keys->album);
	DD_EXPECT(t, has_comment(keys, "Comment"));
	DD_EXPECT_STR(t, "Description", keys->description);
	DD_EXPECT_STR(t, "one|two", keywords_of(keys));
	DD_EXPECT_STR(t, "Copyright", keys->copyright);
	DD_EXPECT_STR(t, "Genre", keys->genre);
	DD_EXPECT_EQ_I64(t, 2010, keys->year);

	/* The display name stands in only for a missing title. */
	DD_EXPECT_STR(t, "Title", apply_all(LF_TAG_FAMILY_QUICKTIME, titled, 2)->title);
	lft_end(t);
}

/* The genre a TCON frame names. */
static dd_string genre_of(const char* value)
{
	const tag_pair tag = {"TCON", value};
	return apply_all(LF_TAG_FAMILY_ID3V2, &tag, 1)->genre;
}

static void media_tags_map_id3v2_frames_resolving_genres(dd_test* t)
{
	static const tag_pair tco[] = {{"TCO", "(0)"}};
	static const tag_pair frames[] = {
		{"TIT2", "Title"},
		{"TPE1", "Artist"},
		{"TPE2", "Album Artist"},
		{"TALB", "Album"},
		{"TCOM", "Composer"},
		{"TPE3", "Performer"},
		{"TPUB", "Publisher"},
		{"TCOP", "Copyright"},
		{"TENC", "Encoded by"},
		{"TSSE", "LAME"},
		{"TRCK", "5"},
		{"TPOS", "2/3"},
		{"TDEN", "2012-01-01"},
		{"TDRC", "2006-06-20"},
		{"TDRL", "2007"},
		{"TDOR", "1969"},
		{"TXXX:Rip date", "2010-01-01"},
		{"TXXX:originalyear", "1970"},
		{"COMM:iTunNORM", " 0000"},
		{"tit2", "lower"},
	};
	static const tag_pair tden[] = {{"TDEN", "2012-01-01"}};
	static const tag_pair tdrl_tden[] = {{"TDRL", "2007"}, {"TDEN", "2012-01-01"}};
	static const tag_pair year_parts[] = {{"TYER", "1999"}, {"TDAT", "0405"}, {"TIME", "1011"}};
	static const tag_pair popm[] = {{"POPM:Windows Media Player 9 Series", "255"}};
	const lf_properties_draft* p;
	const lf_properties_draft* year;
	lf_properties_draft* comments;

	lft_begin(t);
	DD_EXPECT_STR(t, "Rock", genre_of("(17)"));
	DD_EXPECT_STR(t, "Rock", genre_of("17"));
	DD_EXPECT_STR(t, "Rock", genre_of("(17)Rock"));
	DD_EXPECT_STR(t, "Remix", genre_of("(RX)"));
	DD_EXPECT_STR(t, "Cover", genre_of("CR"));
	DD_EXPECT_STR(t, "Eurodisco", genre_of("(4)Eurodisco"));
	DD_EXPECT_STR(t, "Rock; Pop", genre_of("(17)(13)"));
	DD_EXPECT_STR(t, "(Weird)", genre_of("((Weird)"));
	DD_EXPECT_STR(t, "Rock; Pop", genre_of("Rock; 17; 13"));
	DD_EXPECT_STR(t, "Synthwave", genre_of("Synthwave"));
	DD_EXPECT_STR(t, "80s", genre_of("80s"));
	DD_EXPECT_STR(t, "(999)", genre_of("(999)"));
	DD_EXPECT_STR(t, "Psybient", genre_of("(191)"));
	DD_EXPECT_STR(t, "Blues", apply_all(LF_TAG_FAMILY_ID3V2, tco, 1)->genre);

	p = apply_all(LF_TAG_FAMILY_ID3V2, frames, sizeof frames / sizeof frames[0]);
	DD_EXPECT_STR(t, "Title", p->title);
	DD_EXPECT_STR(t, "Artist", p->artist);
	DD_EXPECT_STR(t, "Album Artist", p->album_artist);
	DD_EXPECT_STR(t, "Album", p->album);
	DD_EXPECT_STR(t, "Composer", p->composer);
	DD_EXPECT_STR(t, "Performer", p->performer);
	DD_EXPECT_STR(t, "Publisher", p->publisher);
	DD_EXPECT_STR(t, "Copyright", p->copyright);
	DD_EXPECT_STR(t, "LAME", p->encoder);
	DD_EXPECT(t, p->track == 5 && p->track_count == 0 && p->disc == 2 && p->disc_count == 3);
	/* TDRC is the recording's date; TDEN and TDRL stand in only when there is none. */
	DD_EXPECT(t, same_date(&p->created, 2006, 6, 20) && p->year == 2006);
	DD_EXPECT(t, same_date(&p->original_release, 1970, 0, 0));
	DD_EXPECT_EQ_U64(t, 0, p->comment_count);

	DD_EXPECT(t, same_date(&apply_all(LF_TAG_FAMILY_ID3V2, tden, 1)->created, 2012, 1, 1));
	DD_EXPECT(t, same_date(&apply_all(LF_TAG_FAMILY_ID3V2, tdrl_tden, 2)->created, 2007, 0, 0));

	/* The year alone is a year; with TDAT, and TIME, lf_read_id3v2 makes it a date. */
	year = apply_all(LF_TAG_FAMILY_ID3V2, year_parts, 3);
	DD_EXPECT(t, year->year == 1999 && !lf_date_valid(&year->created));

	comments = new_properties();
	lf_apply_tag(comments, lft_arena(), LF_TAG_FAMILY_ID3V2, str("COMM"), str("English"), str("ENG"));
	lf_apply_tag(comments, lft_arena(), LF_TAG_FAMILY_ID3V2, str("COMM"), str("Unknown"), str("XXX"));
	lf_apply_tag(comments, lft_arena(), LF_TAG_FAMILY_ID3V2, str("COM"), str("Undefined"), str("und"));
	lf_apply_tag(comments, lft_arena(), LF_TAG_FAMILY_ID3V2, str("COMM"), str("English"), str("eng"));
	DD_EXPECT_EQ_U64(t, 3, comments->comment_count);
	if (comments->comment_count == 3)
	{
		DD_EXPECT(t, dd_string_eq(comments->comments[0].language, str("eng")) &&
		                 comments->comments[1].language.len == 0 && comments->comments[2].language.len == 0);
	}

	/* A POPM frame's rating is chosen by lf_read_id3v2, among them all. */
	DD_EXPECT(t, !apply_all(LF_TAG_FAMILY_ID3V2, popm, 1)->has_rating);
	lft_end(t);
}

static void media_tags_map_riff_info_aiff_and_flv_names(dd_test* t)
{
	static const tag_pair riff_tags[] = {
		{"INAM", "Title"},    {"IART", "Artist"},    {"IPRD", "Album"}, {"ICMT", "Comment"},  {"ICRD", "2011-03-13"},
		{"IGNR", "Genre"},    {"ICOP", "Copyright"}, {"ISFT", "Lavf"},  {"IENG", "Engineer"}, {"ISBJ", "Subject"},
		{"IKEY", "one; two"}, {"ITRK", "4"},         {"inam", "lower"},
	};
	static const tag_pair extra_tags[] = {{"COMM", "Comment"}, {"TITL", "Title"}, {"IPRT", "9"}};
	static const tag_pair idit[] = {{"IDIT", "Sun Mar 13 15:13:49 2011\n"}};
	static const tag_pair aiff_tags[] = {{"NAME", "Title"},
	                                     {"AUTH", "Author"},
	                                     {"(c) ", "Copyright"},
	                                     {"ANNO", "Note"}};
	static const tag_pair flv_tags[] = {
		{"Title", "Title"},     {"author", "Author"},
		{"comment", "Comment"}, {"description", "Description"},
		{"keywords", "a,b"},    {"creationdate", "Sun Mar 13 15:13:49 2011\n"},
		{"encoder", "Lavf"},    {"metadatacreator", "Yet Another Metadata Injector"},
		{"album", "Album"},
	};
	const lf_properties_draft* riff;
	const lf_properties_draft* extra;
	const lf_properties_draft* aiff;
	const lf_properties_draft* flv;

	lft_begin(t);
	riff = apply_all(LF_TAG_FAMILY_RIFF_INFO, riff_tags, sizeof riff_tags / sizeof riff_tags[0]);
	DD_EXPECT_STR(t, "Title", riff->title);
	DD_EXPECT_STR(t, "Artist", riff->artist);
	DD_EXPECT_STR(t, "Album", riff->album);
	DD_EXPECT(t, has_comment(riff, "Comment"));
	DD_EXPECT(t, same_date(&riff->created, 2011, 3, 13) && riff->year == 2011);
	DD_EXPECT_STR(t, "Genre", riff->genre);
	DD_EXPECT_STR(t, "Copyright", riff->copyright);
	DD_EXPECT_STR(t, "Lavf", riff->encoder);
	DD_EXPECT_EQ_U64(t, 0, riff->composer.len);
	DD_EXPECT_STR(t, "Subject", riff->description);
	DD_EXPECT_STR(t, "one|two", keywords_of(riff));
	DD_EXPECT_EQ_I64(t, 4, riff->track);

	/* FFmpeg takes COMM and TITL as the comment and title, and IPRT as the track. */
	extra = apply_all(LF_TAG_FAMILY_RIFF_INFO, extra_tags, 3);
	DD_EXPECT(t, dd_string_eq(extra->title, str("Title")) && extra->comment_count == 1 && extra->track == 9);
	DD_EXPECT(t, same_date(&apply_all(LF_TAG_FAMILY_RIFF_INFO, idit, 1)->created, 2011, 3, 13));

	aiff = apply_all(LF_TAG_FAMILY_AIFF, aiff_tags, 4);
	DD_EXPECT_STR(t, "Title", aiff->title);
	DD_EXPECT_STR(t, "Author", aiff->artist);
	DD_EXPECT_STR(t, "Copyright", aiff->copyright);
	DD_EXPECT(t, has_comment(aiff, "Note"));

	flv = apply_all(LF_TAG_FAMILY_FLV, flv_tags, sizeof flv_tags / sizeof flv_tags[0]);
	DD_EXPECT_STR(t, "Title", flv->title);
	DD_EXPECT_STR(t, "Author", flv->artist);
	DD_EXPECT_EQ_U64(t, 1, flv->comment_count);
	DD_EXPECT_STR(t, "Description", flv->description);
	DD_EXPECT_STR(t, "a|b", keywords_of(flv));
	DD_EXPECT(t, same_date(&flv->created, 2011, 3, 13) && same_time(&flv->created, 15, 13, 49));
	DD_EXPECT_STR(t, "Yet Another Metadata Injector", flv->encoder);
	DD_EXPECT_STR(t, "Album", flv->album);
	lft_end(t);
}

static void media_tags_map_asf_names(dd_test* t)
{
	static const tag_pair asf_tags[] = {
		{"Title", "Title"},
		{"Author", "Author"},
		{"Copyright", "Copyright"},
		{"Description", "Description"},
		{"Rating", "4"},
		{"WM/AlbumTitle", "Album"},
		{"wm/albumartist", "Album Artist"},
		{"WM/Composer", "Composer"},
		{"WM/Genre", "Genre"},
		{"WM/Year", "2011"},
		{"WM/Track", "4"},
		{"WM/PartOfSet", "1/2"},
		{"WM/Publisher", "Publisher"},
		{"WM/EncodedBy", "Encoded by"},
		{"WM/ToolName", "Tool"},
		{"WM/Conductor", "Conductor"},
		{"WM/OriginalReleaseYear", "1969"},
		{"WM/Category", "New York, NY; London"},
		{"WM/Category", "london"},
		{"WM/SharedUserRating", "75"},
		{"WM/Lyrics", "La la"},
		{"WM/Mood", "Happy"},
	};
	static const tag_pair number_then_track[] = {{"WM/TrackNumber", "7"}, {"WM/Track", "3"}};
	static const tag_pair track_then_number[] = {{"WM/Track", "3"}, {"WM/TrackNumber", "7"}};
	static const tag_pair track_zero[] = {{"WM/Track", "0"}};
	static const tag_pair percent_99[] = {{"WM/SharedUserRating", "99"}};
	static const tag_pair percent_1[] = {{"WM/SharedUserRating", "1"}};
	static const tag_pair percent_0[] = {{"WM/SharedUserRating", "0"}};
	const lf_properties_draft* asf;

	lft_begin(t);
	asf = apply_all(LF_TAG_FAMILY_ASF, asf_tags, sizeof asf_tags / sizeof asf_tags[0]);
	DD_EXPECT_STR(t, "Title", asf->title);
	DD_EXPECT_STR(t, "Author", asf->artist);
	DD_EXPECT_STR(t, "Copyright", asf->copyright);
	DD_EXPECT(t, has_comment(asf, "Description"));
	DD_EXPECT_EQ_U64(t, 0, asf->description.len);
	DD_EXPECT_STR(t, "Album", asf->album);
	DD_EXPECT_STR(t, "Album Artist", asf->album_artist);
	DD_EXPECT_STR(t, "Composer", asf->composer);
	DD_EXPECT_STR(t, "Genre", asf->genre);
	DD_EXPECT_EQ_I64(t, 2011, asf->year);
	DD_EXPECT_EQ_I64(t, 5, asf->track);
	DD_EXPECT(t, asf->disc == 1 && asf->disc_count == 2);
	DD_EXPECT_STR(t, "Publisher", asf->publisher);
	DD_EXPECT_STR(t, "Tool", asf->encoder);
	DD_EXPECT_STR(t, "Conductor", asf->performer);
	DD_EXPECT(t, same_date(&asf->original_release, 1969, 0, 0));
	DD_EXPECT_STR(t, "New York, NY|London", keywords_of(asf));
	DD_EXPECT(t, rating_is(asf, 4));

	/* WM/Track counts from zero, and gives way to WM/TrackNumber either way round. */
	DD_EXPECT_EQ_I64(t, 7, apply_all(LF_TAG_FAMILY_ASF, number_then_track, 2)->track);
	DD_EXPECT_EQ_I64(t, 7, apply_all(LF_TAG_FAMILY_ASF, track_then_number, 2)->track);
	DD_EXPECT_EQ_I64(t, 1, apply_all(LF_TAG_FAMILY_ASF, track_zero, 1)->track);

	/* Windows' percent: 0 means unrated. */
	DD_EXPECT(t, rating_is(apply_all(LF_TAG_FAMILY_ASF, percent_99, 1), 5));
	DD_EXPECT(t, rating_is(apply_all(LF_TAG_FAMILY_ASF, percent_1, 1), 1));
	DD_EXPECT(t, !apply_all(LF_TAG_FAMILY_ASF, percent_0, 1)->has_rating);
	lft_end(t);
}

/* The stars a Matroska RATING gives; -100 when it gives none. */
static int32_t stars_of(const char* value)
{
	const tag_pair tag = {"RATING", value};
	const lf_properties_draft* p = apply_all(LF_TAG_FAMILY_MATROSKA, &tag, 1);
	return p->has_rating ? p->rating : -100;
}

static void media_tags_map_matroska_vorbis_and_ape_names(dd_test* t)
{
	/* What Diffractor's should_scan_matroska expects of tagged.mkv. */
	static const tag_pair mkv_tags[] = {
		{"ENCODER", "diffractor-test"}, {"TITLE", "Matroska Test Title"},     {"ARTIST", "Matroska Test Artist"},
		{"GENRE", "TestGenre"},         {"COMMENT", "matroska test comment"}, {"RATING", "4"},
		{"KEYWORDS", "alpha,beta"},
	};
	static const tag_pair more_tags[] = {
		{"lead_performer", "Lead"},
		{"SUMMARY", "Summary"},
		{"SYNOPSIS", "Synopsis"},
		{"LABEL", "Label"},
		{"COMPOSER", "Composer"},
		{"DATE_RELEASED", "2001"},
		{"DATE_RECORDED", "1999-05-04"},
		{"DATE_RELEASED", "2002"},
		{"ORIGINAL_DATE", "1969"},
		{"PART_NUMBER", "3"},
		{"TOTAL_PARTS", "9"},
		{"ALBUM", "Album"},
		{"ALBUM_ARTIST", "Band"},
		{"COPYRIGHT", "Copyright"},
	};
	static const tag_pair vorbis_tags[] = {
		{"Album Artist", "Band"},   {"TOTALTRACKS", "11"},     {"TRACKNUMBER", "4"},           {"TOTALDISCS", "2"},
		{"DISCNUMBER", "1"},        {"ENCODED-BY", "Encoder"}, {"ORIGINALDATE", "1969-07-01"}, {"YEAR", "1999"},
		{"Performer", "Performer"}, {"label", "Label"},        {"copyright", "Copyright"},
	};
	static const tag_pair ape_tags[] = {
		{"TITLE", "Title"},         {"albumartist", "Band"}, {"Conductor", "Conductor"},
		{"Publisher", "Publisher"}, {"Year", "1999"},        {"encoder", "Generic encoder"},
	};
	const lf_properties_draft* mkv;
	const lf_properties_draft* more;
	const lf_properties_draft* vorbis;
	const lf_properties_draft* ape;

	lft_begin(t);
	mkv = apply_in(LF_TAG_FAMILY_MATROSKA, mkv_tags, sizeof mkv_tags / sizeof mkv_tags[0], "und");
	DD_EXPECT_STR(t, "Matroska Test Title", mkv->title);
	DD_EXPECT_STR(t, "Matroska Test Artist", mkv->artist);
	DD_EXPECT_STR(t, "TestGenre", mkv->genre);
	DD_EXPECT(t, has_comment(mkv, "matroska test comment") && mkv->comments[0].language.len == 0);
	DD_EXPECT(t, rating_is(mkv, 4));
	DD_EXPECT_STR(t, "alpha|beta", keywords_of(mkv));
	DD_EXPECT_STR(t, "diffractor-test", mkv->encoder);

	more = apply_all(LF_TAG_FAMILY_MATROSKA, more_tags, sizeof more_tags / sizeof more_tags[0]);
	DD_EXPECT_STR(t, "Lead", more->performer);
	DD_EXPECT_STR(t, "Summary", more->description);
	DD_EXPECT_STR(t, "Synopsis", more->synopsis);
	DD_EXPECT_STR(t, "Label", more->publisher);
	DD_EXPECT_STR(t, "Composer", more->composer);
	DD_EXPECT(t, same_date(&more->created, 1999, 5, 4) && more->year == 1999);
	DD_EXPECT(t, same_date(&more->original_release, 1969, 0, 0));
	DD_EXPECT(t, more->track == 3 && more->track_count == 9);
	DD_EXPECT_STR(t, "Album", more->album);
	DD_EXPECT_STR(t, "Band", more->album_artist);
	DD_EXPECT_STR(t, "Copyright", more->copyright);

	/* Stars from 0 to 5, a fraction rounded; above 5, a percent. */
	DD_EXPECT_EQ_I64(t, 4, stars_of("3.6"));
	DD_EXPECT_EQ_I64(t, 4, stars_of("80"));
	DD_EXPECT_EQ_I64(t, 5, stars_of("100"));
	DD_EXPECT_EQ_I64(t, 5, stars_of("5"));
	DD_EXPECT_EQ_I64(t, -100, stars_of("0"));
	DD_EXPECT_EQ_I64(t, -100, stars_of("0.2"));
	DD_EXPECT_EQ_I64(t, -100, stars_of("-1"));
	DD_EXPECT_EQ_I64(t, -100, stars_of("four"));

	vorbis = apply_all(LF_TAG_FAMILY_VORBIS, vorbis_tags, sizeof vorbis_tags / sizeof vorbis_tags[0]);
	DD_EXPECT_STR(t, "Band", vorbis->album_artist);
	DD_EXPECT(t, vorbis->track == 4 && vorbis->track_count == 11 && vorbis->disc == 1 && vorbis->disc_count == 2);
	DD_EXPECT_STR(t, "Encoder", vorbis->encoder);
	DD_EXPECT(t, same_date(&vorbis->original_release, 1969, 7, 1));
	DD_EXPECT(t, vorbis->year == 1999 && !lf_date_valid(&vorbis->created));
	DD_EXPECT_STR(t, "Performer", vorbis->performer);
	DD_EXPECT_STR(t, "Label", vorbis->publisher);
	DD_EXPECT_STR(t, "Copyright", vorbis->copyright);

	ape = apply_all(LF_TAG_FAMILY_APE, ape_tags, sizeof ape_tags / sizeof ape_tags[0]);
	DD_EXPECT_STR(t, "Title", ape->title);
	DD_EXPECT_STR(t, "Band", ape->album_artist);
	DD_EXPECT_STR(t, "Conductor", ape->performer);
	DD_EXPECT_STR(t, "Publisher", ape->publisher);
	DD_EXPECT(t, same_date(&ape->created, 1999, 0, 0) && ape->year == 1999);
	DD_EXPECT_STR(t, "Generic encoder", ape->encoder);
	lft_end(t);
}

/* Adds a tag to a draft the way a reader does: its key, value and language, the language empty when none. */
static void add_tag_to(reading* out, lf_tag_family family, const char* key, const char* value, const char* language)
{
	lf_add_tag(&out->draft, lft_arena(), family, str(key), str(value), str(language));
}

static void media_tags_share_the_common_rules_trimmed_values_later_values_comments_and_keywords(dd_test* t)
{
	static const tag_pair keyword_tags[] = {{"KEYWORDS", " one ,two;; Three,"}, {"KEYWORDS", "TWO, four"}};
	static const tag_pair kept_tags[] = {{"DATE", "2004"},
	                                     {"DATE", "soon"},
	                                     {"TRACKNUMBER", "3"},
	                                     {"TRACKNUMBER", "three"}};
	/* clang-format off */
	static const tag_pair places[] = {{"\xC2\xA9" "xyz", "+10.0+020.0+5.0/"}, {"\xC2\xA9" "xyz", "+11.0+021.0/"}};
	/* clang-format on */
	reading* out;
	const lf_properties_draft* kept;
	const lf_properties_draft* place;

	lft_begin(t);
	out = new_reading();
	add_tag_to(out, LF_TAG_FAMILY_VORBIS, "TITLE", "  Song \r\n", "");
	add_tag_to(out, LF_TAG_FAMILY_VORBIS, "ARTIST", " \t ", "");
	add_tag_to(out, LF_TAG_FAMILY_MATROSKA, "COMMENT", "Hello", "eng");
	add_tag_to(out, LF_TAG_FAMILY_MATROSKA, "COMMENT", "Hello", "eng");
	add_tag_to(out, LF_TAG_FAMILY_MATROSKA, "COMMENT", "Hello", "fre");
	add_tag_to(out, LF_TAG_FAMILY_MATROSKA, "TITLE", "Later", "und");

	DD_EXPECT_STR(t, "TITLE COMMENT COMMENT COMMENT TITLE", keys_of(out));
	DD_EXPECT_STR(t, "Song", value_of(out, "TITLE"));
	DD_EXPECT(t, out->draft.tag_count > 1 && dd_string_eq(out->draft.tags[1].language, str("eng")));
	/* "und" names no language, so none is reported. */
	DD_EXPECT(t, out->draft.tag_count == 5 && out->draft.tags[4].language.len == 0);
	DD_EXPECT_STR(t, "Later", out->draft.properties.title);
	DD_EXPECT_EQ_U64(t, 0, out->draft.properties.artist.len);
	DD_EXPECT_EQ_U64(t, 2, out->draft.properties.comment_count);

	DD_EXPECT_STR(t, "one|two|Three|four", keywords_of(apply_all(LF_TAG_FAMILY_MATROSKA, keyword_tags, 2)));

	/* A value that is not one keeps the one before it. */
	kept = apply_all(LF_TAG_FAMILY_VORBIS, kept_tags, 4);
	DD_EXPECT(t, same_date(&kept->created, 2004, 0, 0) && kept->track == 3);

	/* A later place replaces an earlier one with its altitude. */
	place = apply_all(LF_TAG_FAMILY_QUICKTIME, places, 2);
	DD_EXPECT(t, place->has_location && lft_near(place->location.latitude, 11.0) && !place->has_altitude);
	lft_end(t);
}

static void media_tags_file_the_fixtures_mp4_and_quicktime_tags_as_diffractor_filed_ffmpeg_s(dd_test* t)
{
	/* clang-format off */
	static const tag_pair indy_tags[] = {
		{"\xC2\xA9" "nam", "Raiders of the Lost Ark"}, {"\xC2\xA9" "ART", "Harrison Ford"},
		{"\xC2\xA9" "wrt", "Lawrence Kasdan|George Lucas|Philip Kaufman"}, {"\xC2\xA9" "day", "1981-06-12"},
		{"\xC2\xA9" "too", "Lavf61.3.104"}, {"\xC2\xA9" "cmt", "Re-Encoded"}, {"\xC2\xA9" "gen", "Action &Adventure"},
		{"desc", "Indiana Jones"}, {"ldes", "When Dr. Indiana Jones"}, {"tves", "1"}, {"tvsn", "1"}, {"stik",
		                                                                                              "9"}, {"hdvd",
		                                                                                                     "49"},
	};
	static const tag_pair show[] = {{"tvsh", "Show"}};
	static const tag_pair love_tags[] = {
		{"\xC2\xA9" "nam", "This Year's Love"}, {"aART", "David Gray"}, {"\xC2\xA9" "day", "2007-11-09T08:00:00Z"},
		{"cprt", "\xE2\x84\x97 2007 Iht Records Ltd"}, {"trkn", "7"}, {"pgap", "0"},
	};
	/* clang-format on */
	reading* st_pauls;
	const lf_properties_draft* p;
	const lf_properties_draft* indy;
	const lf_properties_draft* love;

	lft_begin(t);
	/* StPauls.MOV: udta atoms, some with a language, and the keys of its 'mdta' handler. */
	st_pauls = new_reading();
	/* clang-format off */
	add_tag_to(st_pauls, LF_TAG_FAMILY_QUICKTIME, "\xC2\xA9" "mod", "iPhone 3GS", "eng");
	add_tag_to(st_pauls, LF_TAG_FAMILY_QUICKTIME, "\xC2\xA9" "swr", "4.3", "eng");
	add_tag_to(st_pauls, LF_TAG_FAMILY_QUICKTIME, "\xC2\xA9" "day", "2011-03-13T15:13:49+0000", "eng");
	add_tag_to(st_pauls, LF_TAG_FAMILY_QUICKTIME, "\xC2\xA9" "xyz", "+51.5142-000.0985+027.885/", "eng");
	add_tag_to(st_pauls, LF_TAG_FAMILY_QUICKTIME, "\xC2\xA9" "mak", "Apple", "eng");
	/* clang-format on */
	add_tag_to(st_pauls, LF_TAG_FAMILY_QUICKTIME, "com.apple.quicktime.make", "Apple", "");
	add_tag_to(st_pauls, LF_TAG_FAMILY_QUICKTIME, "com.apple.quicktime.creationdate", "2011-03-13T15:13:49+0000", "");
	add_tag_to(st_pauls, LF_TAG_FAMILY_QUICKTIME, "com.apple.quicktime.location.ISO6709", "+51.5142-000.0985+027.885/",
	           "");
	add_tag_to(st_pauls, LF_TAG_FAMILY_QUICKTIME, "com.apple.quicktime.software", "4.3", "");
	add_tag_to(st_pauls, LF_TAG_FAMILY_QUICKTIME, "com.apple.quicktime.model", "iPhone 3GS", "");

	p = &st_pauls->draft.properties;
	DD_EXPECT_STR(t, "Apple", p->camera_make);
	DD_EXPECT_STR(t, "iPhone 3GS", p->camera_model);
	DD_EXPECT_STR(t, "4.3", p->encoder);
	DD_EXPECT(t, same_date(&p->created, 2011, 3, 13) && same_time(&p->created, 15, 13, 49));
	DD_EXPECT(t, p->created.zone == LF_TIME_ZONE_OFFSET && p->created.offset_minutes == 0);
	DD_EXPECT_EQ_I64(t, 2011, p->year);
	DD_EXPECT(t,
	          p->has_location && lft_near(p->location.latitude, 51.5142) && lft_near(p->location.longitude, -0.0985));
	DD_EXPECT(t, p->has_altitude && lft_near(p->altitude, 27.885));

	/* indy.mp4 and This Year's Love.m4a: iTunes atoms. */
	indy = apply_all(LF_TAG_FAMILY_ITUNES, indy_tags, sizeof indy_tags / sizeof indy_tags[0]);
	DD_EXPECT_STR(t, "Raiders of the Lost Ark", indy->title);
	DD_EXPECT_STR(t, "Harrison Ford", indy->artist);
	DD_EXPECT_STR(t, "Lawrence Kasdan|George Lucas|Philip Kaufman", indy->composer);
	DD_EXPECT(t, same_date(&indy->created, 1981, 6, 12) && indy->year == 1981);
	DD_EXPECT_STR(t, "Lavf61.3.104", indy->encoder);
	DD_EXPECT(t, has_comment(indy, "Re-Encoded"));
	DD_EXPECT_STR(t, "Action &Adventure", indy->genre);
	DD_EXPECT_STR(t, "Indiana Jones", indy->description);
	DD_EXPECT_STR(t, "When Dr. Indiana Jones", indy->synopsis);
	DD_EXPECT(t, indy->episode == 1 && indy->season == 1);
	/* stik 9: the file says it is a film, whatever its junk tvsn and tves say. */
	DD_EXPECT_EQ_I64(t, 9, indy->media_kind);
	DD_EXPECT(t, !apply_all(LF_TAG_FAMILY_ITUNES, show, 1)->has_media_kind);

	love = apply_all(LF_TAG_FAMILY_ITUNES, love_tags, sizeof love_tags / sizeof love_tags[0]);
	DD_EXPECT(t, same_date(&love->created, 2007, 11, 9) && same_time(&love->created, 8, 0, 0) &&
	                 love->created.zone == LF_TIME_ZONE_UTC);
	DD_EXPECT_STR(t, "\xE2\x84\x97 2007 Iht Records Ltd", love->copyright);
	DD_EXPECT(t, love->track == 7 && love->track_count == 0);
	lft_end(t);
}

static bool ends_with(dd_string text, const char* suffix)
{
	const size_t n = strlen(suffix);
	return text.len >= n && memcmp(text.p + text.len - n, suffix, n) == 0;
}

static void media_tags_bound_what_a_crafted_tag_makes_them_hold_or_compare(dd_test* t)
{
	lft_buf frames;
	lft_buf words;
	lft_buf genres;
	dd_view_u8 one;
	dd_string genre;
	lf_properties_draft* comments;
	int i;

	lft_begin(t);
	/* More frames than a tag is read for. */
	frames = lft_builder();
	one = frame(3, "TXXX", text_in(0, lft_lit("k\0v", 3)));
	for (i = 0; i < 70000; ++i)
	{
		lft_put(&frames, one);
	}
	DD_EXPECT_EQ_U64(t, 65536, read_id3(id3_tag(3, lft_buf_view(&frames), 0))->draft.tag_count);

	/* More keywords and genres than are kept, each compared with those before it. */
	words = lft_builder();
	for (i = 0; i < 10000; ++i)
	{
		char word[16];
		(void)snprintf(word, sizeof word, "%d,", i);
		lft_put_text(&words, word);
	}
	DD_EXPECT_EQ_U64(t, 4096,
	                 apply_one(LF_TAG_FAMILY_MATROSKA, "KEYWORDS", dd_string_of_bytes(lft_buf_view(&words)))
	                     ->keyword_count);

	genres = lft_builder();
	for (i = 0; i < 100000; ++i)
	{
		char number[16];
		(void)snprintf(number, sizeof number, "%d;", i % 192);
		lft_put_text(&genres, number);
	}
	genre = apply_one(LF_TAG_FAMILY_ID3V2, "TCON", dd_string_of_bytes(lft_buf_view(&genres)))->genre;
	DD_EXPECT(t, begins_with(genre, str("Blues; Classic Rock; ")) && ends_with(genre, "; Psybient"));

	comments = new_properties();
	for (i = 0; i < 5000; ++i)
	{
		char number[16];
		const int n = snprintf(number, sizeof number, "%d", i);
		lf_apply_tag(comments, lft_arena(), LF_TAG_FAMILY_VORBIS, str("COMMENT"),
		             dd_string_of_bytes(lft_bytes(number, n > 0 ? (size_t)n : 0)), str(""));
	}
	DD_EXPECT_EQ_U64(t, 4096, comments->comment_count);
	lft_end(t);
}

static lf_date parsed_date(dd_string text)
{
	lf_date date;
	memset(&date, 0, sizeof date);
	lf_parse_media_date(text, &date);
	return date;
}

/* Whether text reads as a day alone. */
static bool day(const char* text, int32_t y, int32_t m, int32_t d)
{
	const lf_date date = parsed_date(str(text));
	return same_date(&date, y, m, d) && date.has_time == 0;
}

static void media_tags_read_dates_in_the_forms_tags_write_them(dd_test* t)
{
	static const char* const invalid[] = {
		"",
		"   ",
		"0000",
		"99",
		"20111",
		"2011-",
		"2011-13-01",
		"2011-00-05",
		"2011-04-31",
		"2001-02-29",
		"1900-02-29",
		"2011-03-13T",
		"2011-03-13T24:00",
		"2011-03-13T15:60",
		"2011-03-13T15:13:60",
		"2011-03-13T15:13:49+15:00",
		"2011-03-13T15:13:49+01:60",
		"2011-03-13T15:13:49+1",
		"2011-03-13Z",
		"2011 15:13",
		"2011-03-13 garbage",
		"2011-03-13T15:13:49+01:00 extra",
		"2011-03-1315:13",
		"Sun Foo 13 15:13:49 2011",
		"Sun Mar 32 15:13:49 2011",
		"Sun Mar 13 25:13:49 2011",
		"Sun Mar 13 15:13:49",
		"Sun Mar 13 15:13:49 PST 2011",
		"Sun Mar 13 15:13 49 2011",
		"Sun Mar 13 15:13:49 11",
		"Feb 29 00:00:00 2001",
		"soon",
	};
	size_t i;

	lft_begin(t);
	DD_EXPECT(t, day("2011", 2011, 0, 0));
	DD_EXPECT(t, day("2011-03", 2011, 3, 0));
	DD_EXPECT(t, day("2011-03-13", 2011, 3, 13));
	DD_EXPECT(t, day(" 2011-3-5 ", 2011, 3, 5));
	DD_EXPECT(t, day("1999-00-00", 1999, 0, 0));
	DD_EXPECT(t, day("1999-05-00", 1999, 5, 0));
	DD_EXPECT(t, day("2011:03:13", 2011, 3, 13));
	DD_EXPECT(t, day("2011/03/13", 2011, 3, 13));
	DD_EXPECT(t, day("20110313", 2011, 3, 13));
	DD_EXPECT(t, day("2000-02-29", 2000, 2, 29));
	DD_EXPECT(t, moment("2011-03-13T15", 2011, 3, 13, 15, 0, 0));
	DD_EXPECT(t, moment("2011-03-13T15:13", 2011, 3, 13, 15, 13, 0));
	DD_EXPECT(t, moment("2011-03-13T15:13:49", 2011, 3, 13, 15, 13, 49));
	DD_EXPECT(t, moment("2011-03-13 15:13:49", 2011, 3, 13, 15, 13, 49));
	DD_EXPECT(t, moment("2011-03-13  15:13:49", 2011, 3, 13, 15, 13, 49));
	DD_EXPECT(t, moment("2011:03:13 15:13:49", 2011, 3, 13, 15, 13, 49));
	DD_EXPECT(t, moment("2011-03-13t15:13:49.123456", 2011, 3, 13, 15, 13, 49));
	DD_EXPECT(t, moment_in("2010-03-20T21:29:11.000000Z", 2010, 3, 20, 21, 29, 11, LF_TIME_ZONE_UTC, 0));
	DD_EXPECT(t, moment_in("2011-03-13T15:13:49z", 2011, 3, 13, 15, 13, 49, LF_TIME_ZONE_UTC, 0));
	DD_EXPECT(t, moment_in("2011-03-13 15:13:49 UTC", 2011, 3, 13, 15, 13, 49, LF_TIME_ZONE_UTC, 0));
	DD_EXPECT(t, moment_in("2011-03-13T15:13:49+01:00", 2011, 3, 13, 15, 13, 49, LF_TIME_ZONE_OFFSET, 60));
	DD_EXPECT(t, moment_in("2011-03-13T15:13:49+0130", 2011, 3, 13, 15, 13, 49, LF_TIME_ZONE_OFFSET, 90));
	DD_EXPECT(t, moment_in("2011-03-13T15:13:49-05", 2011, 3, 13, 15, 13, 49, LF_TIME_ZONE_OFFSET, -300));
	DD_EXPECT(t, moment_in("2011-03-13T15:13:49-03:30", 2011, 3, 13, 15, 13, 49, LF_TIME_ZONE_OFFSET, -210));
	DD_EXPECT(t, moment_in("2011-03-13 15:13:49 +0000", 2011, 3, 13, 15, 13, 49, LF_TIME_ZONE_OFFSET, 0));
	DD_EXPECT(t, moment("20110313T151349", 2011, 3, 13, 15, 13, 49));
	DD_EXPECT(t, moment("20110313T1513", 2011, 3, 13, 15, 13, 0));
	DD_EXPECT(t, moment("20110313151349", 2011, 3, 13, 15, 13, 49));
	DD_EXPECT(t, moment("201103131513", 2011, 3, 13, 15, 13, 0));
	DD_EXPECT(t, moment_in("20110313T151349Z", 2011, 3, 13, 15, 13, 49, LF_TIME_ZONE_UTC, 0));
	DD_EXPECT(t, moment("Sun Mar 13 15:13:49 2011", 2011, 3, 13, 15, 13, 49));
	DD_EXPECT(t, moment("SUN MAR 13 15:13:49 2011\n", 2011, 3, 13, 15, 13, 49));
	DD_EXPECT(t, moment_of(dd_string_of_bytes(lft_lit("Sun Mar 13 15:13:49 2011\n\0", 26)), 2011, 3, 13, 15, 13, 49,
	                       LF_TIME_ZONE_UNSTATED, 0));
	DD_EXPECT(t, moment("Mar 13 15:13:49 2011", 2011, 3, 13, 15, 13, 49));
	DD_EXPECT(t, moment("Sunday March  3 05:13:49 2011", 2011, 3, 3, 5, 13, 49));
	DD_EXPECT(t, moment_in("Sun Mar 13 15:13:49 GMT 2011", 2011, 3, 13, 15, 13, 49, LF_TIME_ZONE_UTC, 0));

	for (i = 0; i < sizeof invalid / sizeof invalid[0]; ++i)
	{
		const lf_date date = parsed_date(str(invalid[i]));
		if (lf_date_valid(&date))
		{
			(void)dd_test_failed_at(t, __FILE__, __LINE__, invalid[i]);
		}
		DD_EXPECT(t, !lf_date_valid(&date) && date.year == 0);
	}
	lft_end(t);
}

/* Whether text reads as a place, at this latitude and longitude. */
static bool place(const char* text, double latitude, double longitude)
{
	lf_gps_position p;
	double altitude = 0;
	memset(&p, 0, sizeof p);
	return lf_parse_iso6709(str(text), &p, &altitude) && lft_near(p.latitude, latitude) &&
	       lft_near(p.longitude, longitude);
}

static void media_tags_read_iso_6709_places(dd_test* t)
{
	static const char* const invalid[] = {
		"",
		"+00.0000+000.0000/",
		"+00-000/",
		"+91.0000+000.0000/",
		"-90.5+000.0/",
		"+45.0000+181.0000/",
		"+5160.0+00000.0/",
		"+513060.0-0000554.6/",
		"51.5142-000.0985/",
		"+51.5142/",
		"+515-000/",
		"+51.5142-0000.0985/",
		"+51.5142-000.0985garbage",
		"+51.5142-000.0985+abc/",
		"+51.5142-000.0985 /",
		"London",
	};
	lf_gps_position gps;
	double altitude = NAN;
	size_t i;

	DD_EXPECT(t, place("+51.5142-000.0985/", 51.5142, -0.0985));
	DD_EXPECT(t, place("+51.5142-000.0985", 51.5142, -0.0985));
	DD_EXPECT(t, place("-33.8688+151.2093/", -33.8688, 151.2093));
	DD_EXPECT(t, place("+5130.852-00005.910/", 51.5142, -0.0985));
	DD_EXPECT(t, place("+513051.12-0000554.6/", 51.5142, -0.0985));
	DD_EXPECT(t, place("+40.20361-075.00417CRSWGS_84/", 40.20361, -75.00417));
	DD_EXPECT(t, place("+9-9/", 9, -9));
	DD_EXPECT(t, place("+90.0000+180.0000/", 90, 180));

	memset(&gps, 0, sizeof gps);
	DD_EXPECT(t, place("+51.5142-000.0985/", 51.5142, -0.0985));
	DD_EXPECT(t, lf_parse_iso6709(str("+51.5142-000.0985/"), &gps, &altitude) && isnan(altitude));
	DD_EXPECT(t, lf_parse_iso6709(str("+51.5142-000.0985+012.000/"), &gps, &altitude) && lft_near(altitude, 12.0));
	DD_EXPECT(t, lf_parse_iso6709(str("+51.5142-000.0985-5.5"), &gps, &altitude) && lft_near(altitude, -5.5));
	DD_EXPECT(t, lf_parse_iso6709(str("+40.20361-075.00417+350.517CRSWGS_84/"), &gps, &altitude) &&
	                 lft_near(altitude, 350.517));
	/* The place a 3GPP 'loci' box names follows the slash, as FFmpeg writes it. */
	DD_EXPECT(t, place("+51.5142-000.0985+027.885/London", 51.5142, -0.0985));
	DD_EXPECT(t,
	          lf_parse_iso6709(str("+51.5142-000.0985+027.885/London"), &gps, &altitude) && lft_near(altitude, 27.885));

	for (i = 0; i < sizeof invalid / sizeof invalid[0]; ++i)
	{
		double untouched = NAN;
		lf_gps_position p;
		memset(&p, 0, sizeof p);
		if (lf_parse_iso6709(str(invalid[i]), &p, &untouched))
		{
			(void)dd_test_failed_at(t, __FILE__, __LINE__, invalid[i]);
		}
		DD_EXPECT(t, isnan(untouched));
	}
}

static bool frame_is(const lf_id3_frame* f, const char* id)
{
	return f->id_length == strlen(id) && memcmp(f->id, id, f->id_length) == 0;
}

static void media_tags_walk_id3v2_frames_by_the_one_parser_the_mp3_writer_shares(dd_test* t)
{
	dd_view_u8 tag;
	lf_id3_header header;
	lf_id3_header other;
	lf_id3_header h3;
	lf_id3_header h4;
	lf_id3_frame_walker walker;
	lf_id3_frame frame_out;
	lf_id3_frame first;
	lf_id3_frame second;
	lf_file f;
	dd_view_u8 stray;
	dd_view_u8 overrun;
	dd_view_u8 high;
	dd_view_u8 plain;
	dd_view_u8 v3;
	dd_view_u8 v4;
	uint64_t begin = 0;
	bool parsed;
	bool got;

	lft_begin(t);
	memset(&header, 0, sizeof header);
	memset(&other, 0, sizeof other);
	tag = id3_tag_of(4,
	                 lft_cat(2, frame(4, "TIT2", text("Title")),
	                         frame_with(4, "COMM", lft_fill(200, 'c'), 0x0001, false)),
	                 5, 0x10, lft_zeros(0));
	parsed = lf_id3_parse_header(tag, &header);
	DD_EXPECT(t, parsed && header.version == 4 && lf_id3_known_version(&header) && header.size_syncsafe &&
	                 lf_id3_has_footer(&header));
	DD_EXPECT(t, parsed && lf_id3_end(&header) == tag.len - 10 && lf_id3_total(&header) == tag.len);
	DD_EXPECT(t, !lf_id3_parse_header(lft_lit("ID2\x03\0\0\0\0\0\0", 10), &other));
	DD_EXPECT(t, !lf_id3_parse_header(lft_lit("ID3\x03\0\0\0\0\0", 9), &other));

	if (parsed)
	{
		f = open_file(lft_reader(tag));
		memset(&first, 0, sizeof first);
		memset(&second, 0, sizeof second);
		lf_id3_walker_init(&walker, &f, header.version, 10, lf_id3_end(&header), LF_ID3_SIZES_STANDARD);
		got = lf_id3_walker_next(&walker, &first);
		DD_EXPECT(t, got && frame_is(&first, "TIT2") && first.offset == 10 && first.size == 6 &&
		                 lf_id3_frame_body(&first) == 20);
		got = lf_id3_walker_next(&walker, &second);
		DD_EXPECT(t, got && frame_is(&second, "COMM") && second.size == 200 && second.flags == 0x0001);
		DD_EXPECT(t, !lf_id3_walker_next(&walker, &frame_out) && !walker.overran && !walker.stray);
	}

	/* Bytes that are not a frame end the walk as stray; a size past the end, as overrun. */
	stray = lft_cat(2, frame(3, "TIT2", text("Title")), lft_str("tit2 not a frame"));
	f = open_file(lft_reader(stray));
	lf_id3_walker_init(&walker, &f, 3, 0, stray.len, LF_ID3_SIZES_STANDARD);
	got = lf_id3_walker_next(&walker, &frame_out);
	DD_EXPECT(t, got && !lf_id3_walker_next(&walker, &frame_out) && walker.stray && !walker.overran);

	overrun = frame(3, "TIT2", text("Title"));
	f = open_file(lft_reader(overrun));
	lf_id3_walker_init(&walker, &f, 3, 0, overrun.len - 1, LF_ID3_SIZES_STANDARD);
	DD_EXPECT(t, !lf_id3_walker_next(&walker, &frame_out) && walker.overran);

	/* An ID3v2.4 size with a high bit set can only be a plain number; a whole tag of them is iTunes'. */
	high = frame_with(4, "TIT2", text_in(0, lft_fill(199, 't')), 0, true);
	f = open_file(lft_reader(high));
	lf_id3_walker_init(&walker, &f, 4, 0, high.len, LF_ID3_SIZES_STANDARD);
	got = lf_id3_walker_next(&walker, &frame_out);
	DD_EXPECT(t, got && frame_out.size == 200);

	plain = frame_with(4, "TIT2", text_in(0, lft_fill(299, 't')), 0, true);
	f = open_file(lft_reader(plain));
	lf_id3_walker_init(&walker, &f, 4, 0, plain.len, LF_ID3_SIZES_STANDARD);
	got = lf_id3_walker_next(&walker, &frame_out);
	DD_EXPECT(t, got && frame_out.size == 172);
	lf_id3_walker_init(&walker, &f, 4, 0, plain.len, LF_ID3_SIZES_PLAIN);
	got = lf_id3_walker_next(&walker, &frame_out);
	DD_EXPECT(t, got && frame_out.size == 300);

	/* The extended header: ID3v2.3 counts its size without the size itself, ID3v2.4 with it. */
	v3 = id3_tag_of(3, frame(3, "TIT2", text("Title")), 0, 0x40, lft_cat(3, lft_be32(6), lft_be16(0), lft_be32(0)));
	memset(&h3, 0, sizeof h3);
	DD_EXPECT(t, lf_id3_parse_header(v3, &h3));
	f = open_file(lft_reader(v3));
	got = lf_id3_frames_begin(&f, &h3, 10, lf_id3_end(&h3), &begin);
	DD_EXPECT(t, got && begin == 20);

	v4 = id3_tag_of(4, frame(4, "TIT2", text("Title")), 0, 0x40, lft_cat(2, syncsafe(6), lft_u8s(2, 1, 0)));
	memset(&h4, 0, sizeof h4);
	DD_EXPECT(t, lf_id3_parse_header(v4, &h4));
	f = open_file(lft_reader(v4));
	got = lf_id3_frames_begin(&f, &h4, 10, lf_id3_end(&h4), &begin);
	DD_EXPECT(t, got && begin == 16);
	DD_EXPECT(t, !lf_id3_frames_begin(&f, &h4, 10, 13, &begin));
	lft_end(t);
}

static const dd_test_case media_tags_cases[] = {
	{"media_tags_read_an_id3v2_3_tag_s_frames_as_tags_properties_a_rating_a_picture_and_a_packet",
     media_tags_read_an_id3v2_3_tag_s_frames_as_tags_properties_a_rating_a_picture_and_a_packet},
	{"media_tags_read_id3v2_4_s_encodings_several_values_footer_and_extended_header",
     media_tags_read_id3v2_4_s_encodings_several_values_footer_and_extended_header},
	{"media_tags_read_id3v2_2_s_three_letter_frames_and_pic", media_tags_read_id3v2_2_s_three_letter_frames_and_pic},
	{"media_tags_undo_a_whole_id3v2_2_or_2_3_tag_s_unsynchronisation_copying_its_picture",
     media_tags_undo_a_whole_id3v2_2_or_2_3_tag_s_unsynchronisation_copying_its_picture},
	{"media_tags_undo_id3v2_4_s_frame_unsynchronisation_data_lengths_groups_and_compression",
     media_tags_undo_id3v2_4_s_frame_unsynchronisation_data_lengths_groups_and_compression},
	{"media_tags_read_the_id3v2_4_tags_itunes_wrote_with_plain_sizes",
     media_tags_read_the_id3v2_4_tags_itunes_wrote_with_plain_sizes},
	{"media_tags_find_no_id3v2_tag_where_none_can_be_read", media_tags_find_no_id3v2_tag_where_none_can_be_read},
	{"media_tags_keep_what_an_id3v2_tag_held_before_it_was_cut_short_or_damaged",
     media_tags_keep_what_an_id3v2_tag_held_before_it_was_cut_short_or_damaged},
	{"media_tags_keep_what_an_id3v2_tag_held_before_its_file_failed_to_read",
     media_tags_keep_what_an_id3v2_tag_held_before_its_file_failed_to_read},
	{"media_tags_read_id3v1_and_id3v1_1_taking_only_what_the_file_s_other_tags_lack",
     media_tags_read_id3v1_and_id3v1_1_taking_only_what_the_file_s_other_tags_lack},
	{"media_tags_read_apev2_and_apev1_tags_from_their_footers_locating_cover_art",
     media_tags_read_apev2_and_apev1_tags_from_their_footers_locating_cover_art},
	{"media_tags_keep_what_an_ape_tag_held_before_its_damage", media_tags_keep_what_an_ape_tag_held_before_its_damage},
	{"media_tags_read_vorbis_comments_their_pictures_and_their_vendor",
     media_tags_read_vorbis_comments_their_pictures_and_their_vendor},
	{"media_tags_join_a_vorbis_field_name_that_repeats_into_one_tag_but_not_its_pictures",
     media_tags_join_a_vorbis_field_name_that_repeats_into_one_tag_but_not_its_pictures},
	{"media_tags_give_no_type_to_a_vorbis_cover_the_arena_refused",
     media_tags_give_no_type_to_a_vorbis_cover_the_arena_refused},
	{"media_tags_keep_what_a_vorbis_comment_block_held_before_its_damage",
     media_tags_keep_what_a_vorbis_comment_block_held_before_its_damage},
	{"media_tags_read_flac_pictures_located_in_the_file_or_copied",
     media_tags_read_flac_pictures_located_in_the_file_or_copied},
	{"media_tags_map_itunes_and_quicktime_names", media_tags_map_itunes_and_quicktime_names},
	{"media_tags_map_id3v2_frames_resolving_genres", media_tags_map_id3v2_frames_resolving_genres},
	{"media_tags_map_riff_info_aiff_and_flv_names", media_tags_map_riff_info_aiff_and_flv_names},
	{"media_tags_map_asf_names", media_tags_map_asf_names},
	{"media_tags_map_matroska_vorbis_and_ape_names", media_tags_map_matroska_vorbis_and_ape_names},
	{"media_tags_share_the_common_rules_trimmed_values_later_values_comments_and_keywords",
     media_tags_share_the_common_rules_trimmed_values_later_values_comments_and_keywords},
	{"media_tags_file_the_fixtures_mp4_and_quicktime_tags_as_diffractor_filed_ffmpeg_s",
     media_tags_file_the_fixtures_mp4_and_quicktime_tags_as_diffractor_filed_ffmpeg_s},
	{"media_tags_bound_what_a_crafted_tag_makes_them_hold_or_compare",
     media_tags_bound_what_a_crafted_tag_makes_them_hold_or_compare},
	{"media_tags_read_dates_in_the_forms_tags_write_them", media_tags_read_dates_in_the_forms_tags_write_them},
	{"media_tags_read_iso_6709_places", media_tags_read_iso_6709_places},
	{"media_tags_walk_id3v2_frames_by_the_one_parser_the_mp3_writer_shares",
     media_tags_walk_id3v2_frames_by_the_one_parser_the_mp3_writer_shares},
};

const dd_test_suite lf_media_tags_suite = {"media_tags", media_tags_cases,
                                           sizeof media_tags_cases / sizeof media_tags_cases[0]};
