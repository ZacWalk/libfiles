// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Tests of the ASF and FLV media scans. Each file is built object by object and tag by tag, so every field a
// test reads back is one it put there. Each is also cut short at every byte near its ends and its boundaries, and has
// its bytes damaged, to show a scan either refuses it or reads it whole.

#include "lf_test_support.h"

#include "lf_file.h"
#include "media_internal.h"

#include "libfiles/media.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static dd_string str(const char* s)
{
	return dd_string_cstr(s);
}

static dd_view_u8 nothing(void)
{
	return lft_zeros(0);
}

static const lf_media_scan_result no_result = {0};

static const lf_media_scan_result* scan_of(dd_test* t, dd_view_u8 file, lf_scan_intent intent)
{
	return lft_media(t, file, intent);
}

static const lf_media_scan_result* scan(dd_test* t, dd_view_u8 file)
{
	return scan_of(t, file, LF_SCAN_INTENT_INDEX);
}

/* A scan through a reader, by default and with the scratch given. */
static const lf_media_scan_result* scan_reader(dd_test* t, const dd_file_reader* source, dd_arena* scratch)
{
	dd_pack pack = lft_pack();
	const lf_media_scan_result* out = NULL;
	return DD_EXPECT_OK(t, lf_scan_media(source, NULL, scratch, &pack, &out, NULL)) && out != NULL ? out : &no_result;
}

/* The packet read_packet reads from a file. */
static dd_string packet_of(dd_test* t, dd_view_u8 file)
{
	return dd_string_of_bytes(lft_packet_bytes(t, file));
}

static dd_string text_at(const lf_media_scan_result* s, dd_ref r)
{
	return lft_media_text(s, r);
}

/* The first container tag with the key, its value; empty when there is none. */
static dd_string tag_value(const lf_media_scan_result* s, const char* key)
{
	const lf_media_tag_list tags = lf_media_scan_tags(s);
	size_t i;
	for (i = 0; i < tags.len; ++i)
	{
		if (dd_string_eq(text_at(s, tags.p[i].key), str(key)))
		{
			return text_at(s, tags.p[i].value);
		}
	}
	return str("");
}

/* How many container tags have the key. */
static size_t tag_count(const lf_media_scan_result* s, const char* key)
{
	const lf_media_tag_list tags = lf_media_scan_tags(s);
	size_t n = 0;
	size_t i;
	for (i = 0; i < tags.len; ++i)
	{
		n += dd_string_eq(text_at(s, tags.p[i].key), str(key)) ? 1u : 0u;
	}
	return n;
}

/* The tags of a list, each key and value in order, against the pairs expected: keys at even places, values after
   them. */
static void check_tags(dd_test* t, const lf_media_scan_result* s, lf_media_tag_list actual, const char* const* expected,
                       size_t pairs)
{
	size_t i;
	DD_EXPECT_EQ_U64(t, pairs, actual.len);
	for (i = 0; i < actual.len && i < pairs; ++i)
	{
		DD_EXPECT_STR(t, expected[2 * i], text_at(s, actual.p[i].key));
		DD_EXPECT_STR(t, expected[2 * i + 1], text_at(s, actual.p[i].value));
	}
}

/* The first structure row with the key, or null. */
static const lf_structure_row* find_row(const lf_media_scan_result* s, const char* key)
{
	const lf_structure_row_list rows = lf_media_scan_structure(s);
	size_t i;
	for (i = 0; i < rows.len; ++i)
	{
		if (dd_string_eq(text_at(s, rows.p[i].key), str(key)))
		{
			return &rows.p[i];
		}
	}
	return NULL;
}

/* The value of the first structure row with the key; empty when there is none. */
static dd_string row_value(const lf_media_scan_result* s, const char* key)
{
	const lf_structure_row* row = find_row(s, key);
	return row != NULL ? text_at(s, row->value) : str("");
}

/* Whether the row list's keys are, in order, those expected. */
static bool row_keys_are(const lf_media_scan_result* s, const char* const* expected, size_t count)
{
	const lf_structure_row_list rows = lf_media_scan_structure(s);
	size_t i;
	if (rows.len != count)
	{
		return false;
	}
	for (i = 0; i < count; ++i)
	{
		if (!dd_string_eq(text_at(s, rows.p[i].key), str(expected[i])))
		{
			return false;
		}
	}
	return true;
}

/* Whether text holds part. */
static bool holds_text(dd_string text, const char* part)
{
	return lft_contains(dd_string_bytes(text), lft_text(part));
}

/* The text of a video stream's pixel format, as libfiles names it, written into name. */
static dd_string pixel_format_of(const lf_video_format* video, uint8_t* name, size_t size)
{
	return dd_string_make(name, lf_video_format_pixel_format(video, dd_slice_u8_make(name, size)));
}

static bool near(double a, double b)
{
	return lft_near(a, b);
}

/* A scan of a damaged file fails with a reason and nothing else, or reads as a file: what it found lies inside the
   file, and its packet is the one read_packet finds there. */
static void check_consistent(dd_test* t, dd_view_u8 file, const lf_media_scan_result* s)
{
	const lf_media_stream_list streams = lf_media_scan_streams(s);
	const lf_media_tag_list tags = lf_media_scan_tags(s);
	const lf_embedded_image_list pictures = lf_media_scan_pictures(s);
	size_t i;
	size_t j;

	if (s->success == 0)
	{
		DD_EXPECT(t, text_at(s, s->error.text).len != 0);
		DD_EXPECT(t, streams.len == 0 && tags.len == 0 && pictures.len == 0 && s->xmp.len == 0);
		return;
	}
	DD_EXPECT_EQ_U64(t, 0, text_at(s, s->error.text).len);
	DD_EXPECT(t, isfinite(s->duration) && s->duration >= 0);
	for (i = 0; i < streams.len; ++i)
	{
		const lf_media_stream* st = &streams.p[i];
		const lf_media_tag_list stream_tags = lf_block_media_tags(&s->block, st->tags);
		DD_EXPECT(t, st->video.width <= 65535 && st->video.height <= 65535);
		DD_EXPECT(t, isfinite(st->video.frame_rate) && st->video.frame_rate >= 0);
		for (j = 0; j < stream_tags.len; ++j)
		{
			DD_EXPECT(t, text_at(s, stream_tags.p[j].key).len != 0 && text_at(s, stream_tags.p[j].value).len != 0);
		}
	}
	for (i = 0; i < tags.len; ++i)
	{
		DD_EXPECT(t, text_at(s, tags.p[i].key).len != 0 && text_at(s, tags.p[i].value).len != 0);
	}
	for (i = 0; i < pictures.len; ++i)
	{
		const lf_byte_range at = pictures.p[i].location;
		DD_EXPECT(t, at.size > 0 && at.offset <= file.len && at.size <= file.len - at.offset);
	}
	DD_EXPECT(t, dd_string_eq(text_at(s, s->xmp), packet_of(t, file)));
}

static void check_cut(dd_test* t, dd_view_u8 file, size_t n)
{
	const dd_arena_mark mark = dd_arena_save(lft_arena());
	const dd_view_u8 cut = lft_cut(file, n);
	check_consistent(t, cut, scan(t, cut));
	dd_arena_restore(lft_arena(), mark);
}

/* The file cut at every length near its ends, and near each boundary given. */
static void check_cuts(dd_test* t, dd_view_u8 file, const size_t* boundaries, size_t count)
{
	size_t n;
	size_t i;

	for (n = 0; n < file.len && n < 160; ++n)
	{
		check_cut(t, file, n);
	}
	for (n = file.len > 160 ? file.len - 160 : 0; n < file.len; ++n)
	{
		check_cut(t, file, n);
	}
	for (i = 0; i < count; ++i)
	{
		const size_t b = boundaries[i];
		for (n = b > 3 ? b - 3 : 0; n <= b + 3 && n < file.len; ++n)
		{
			check_cut(t, file, n);
		}
	}
}

/* Every byte of [begin, end) set to 0 and to 0xFF, and every four from it to 0xFF: each length, count and offset there
   made zero, large or past anything the file holds. */
static void check_damage(dd_test* t, dd_view_u8 file, size_t begin, size_t end)
{
	static const uint32_t values[] = {0x00, 0xFF};
	size_t i;
	size_t v;
	size_t j;

	for (i = begin; i < end && i < file.len; ++i)
	{
		for (v = 0; v < 2; ++v)
		{
			const dd_arena_mark mark = dd_arena_save(lft_arena());
			const dd_view_u8 damaged = lft_with_byte(file, i, values[v]);
			check_consistent(t, damaged, scan_of(t, damaged, LF_SCAN_INTENT_INSPECT));
			dd_arena_restore(lft_arena(), mark);
		}
		{
			const dd_arena_mark mark = dd_arena_save(lft_arena());
			const dd_slice_u8 damaged = lft_dup(file);
			if (damaged.p != NULL)
			{
				for (j = i; j < i + 4 && j < damaged.len; ++j)
				{
					damaged.p[j] = 0xFF;
				}
				check_consistent(t, lft_view(damaged), scan(t, lft_view(damaged)));
			}
			dd_arena_restore(lft_arena(), mark);
		}
	}
}

/* A NAL unit: its header, then its payload with emulation prevention. */
static dd_view_u8 nal_unit(dd_view_u8 header, dd_view_u8 payload)
{
	lft_buf out = lft_builder();
	uint32_t zeros = 0;
	size_t i;

	lft_put(&out, header);
	for (i = 0; i < payload.len; ++i)
	{
		const uint8_t c = payload.p[i];
		if (zeros >= 2 && c <= 3)
		{
			lft_put_u8(&out, 3);
			zeros = 0;
		}
		lft_put_u8(&out, c);
		zeros = c == 0 ? zeros + 1 : 0;
	}
	return lft_buf_view(&out);
}

/* ---- ASF
   ---------------------------------------------------------------------------------------------------------- */

static uint32_t hex_digit(char c)
{
	return (uint32_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
}

/* A GUID from its registry form, as ASF stores it: its first three fields little-endian. */
static dd_view_u8 guid(const char* text)
{
	static const size_t order[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
	uint8_t v[16];
	uint8_t out[16];
	size_t count = 0;
	size_t i;

	memset(v, 0, sizeof v);
	for (i = 0; text[i] != 0 && text[i + 1] != 0 && count < 16;)
	{
		if (text[i] == '-')
		{
			++i;
		}
		else
		{
			v[count++] = (uint8_t)(hex_digit(text[i]) << 4 | hex_digit(text[i + 1]));
			i += 2;
		}
	}
	for (i = 0; i < 16; ++i)
	{
		out[i] = v[order[i]];
	}
	return lft_bytes(out, sizeof out);
}

typedef enum asf_id
{
	ASF_HEADER,
	ASF_DATA,
	ASF_SIMPLE_INDEX,
	ASF_XMP,
	ASF_FILE_PROPERTIES,
	ASF_STREAM_PROPERTIES,
	ASF_HEADER_EXTENSION,
	ASF_CONTENT_DESCRIPTION,
	ASF_EXTENDED_CONTENT,
	ASF_STREAM_BITRATE,
	ASF_PADDING,
	ASF_EXTENDED_STREAM_PROPERTIES,
	ASF_LANGUAGE_LIST,
	ASF_METADATA,
	ASF_METADATA_LIBRARY,
	ASF_AUDIO_MEDIA,
	ASF_VIDEO_MEDIA,
	ASF_COMMAND_MEDIA,
	ASF_JFIF_MEDIA,
	ASF_NO_ERROR_CORRECTION,
	ASF_EXTENSION_RESERVED,
	ASF_ID_COUNT
} asf_id;

static dd_view_u8 id_of(asf_id which)
{
	static const char* const ids[ASF_ID_COUNT] =
		{"75B22630-668E-11CF-A6D9-00AA0062CE6C", "75B22636-668E-11CF-A6D9-00AA0062CE6C",
	     "33000890-E5B1-11CF-89F4-00A0C90349CB", "BE7ACFCB-97A9-42E8-9C71-999491E3AFAC",
	     "8CABDCA1-A947-11CF-8EE4-00C00C205365", "B7DC0791-A9B7-11CF-8EE6-00C00C205365",
	     "5FBF03B5-A92E-11CF-8EE3-00C00C205365", "75B22633-668E-11CF-A6D9-00AA0062CE6C",
	     "D2D0A440-E307-11D2-97F0-00A0C95EA850", "7BF875CE-468D-11D1-8D82-006097C9A2B2",
	     "1806D474-CADF-4509-A4BA-9AABCB96AAE8", "14E6A5CB-C672-4332-8399-A96952065B5A",
	     "7C4346A9-EFE0-4BFC-B229-393EDE415C85", "C5F8CBEA-5BAF-4877-8467-AA8C44FA4CCA",
	     "44231C94-9498-49D1-A141-1D134E457054", "F8699E40-5B4D-11CF-A8FD-00805F5C442B",
	     "BC19EFC0-5B4D-11CF-A8FD-00805F5C442B", "59DACFC0-59E6-11D0-A3AC-00A0C90348F6",
	     "B61BE100-5B4E-11CF-A8FD-00805F5C442B", "20FB5700-5B55-11CF-A8FD-00805F5C442B",
	     "ABD3D211-A9BA-11CF-8EE6-00C00C205365"};
	return guid(ids[which]);
}

enum
{
	UNICODE_TYPE = 0,
	BYTES_TYPE = 1,
	BOOL_TYPE = 2,
	DWORD_TYPE = 3,
	QWORD_TYPE = 4,
	WORD_TYPE = 5,
	GUID_TYPE = 6
};

static uint64_t load_le64(dd_view_u8 b, size_t at)
{
	uint64_t v = 0;
	int i;
	for (i = 7; i >= 0 && at + 8 <= b.len; --i)
	{
		v = v << 8 | b.p[at + (size_t)i];
	}
	return v;
}

static dd_view_u8 asf_object(dd_view_u8 id, dd_view_u8 payload)
{
	return lft_cat(3, id, lft_le64(24 + (uint64_t)payload.len), payload);
}

static dd_view_u8 utf16z(const char* text)
{
	return lft_cat(2, lft_utf16le(text), lft_zeros(2));
}

/* 100 ns intervals since 1601, for a time in UTC given in seconds since 1970. */
static uint64_t filetime(int64_t unix_seconds)
{
	return (uint64_t)(unix_seconds + INT64_C(11644473600)) * 10000000u;
}

typedef struct properties_spec
{
	uint64_t created;
	/* 100 ns, and milliseconds. */
	uint64_t play;
	uint64_t preroll;
	uint32_t flags;
	uint32_t max_bitrate;
} properties_spec;

/* Properties of a seekable file that plays for play hundreds of nanoseconds. */
static properties_spec playing(uint64_t play)
{
	properties_spec p;
	memset(&p, 0, sizeof p);
	p.play = play;
	p.flags = 2;
	return p;
}

static dd_view_u8 file_properties(properties_spec p)
{
	return asf_object(id_of(ASF_FILE_PROPERTIES),
	                  lft_cat(11, lft_zeros(16), lft_le64(0), lft_le64(p.created), lft_le64(1), lft_le64(p.play),
	                          lft_le64(p.play), lft_le64(p.preroll), lft_le32(p.flags), lft_le32(3200), lft_le32(3200),
	                          lft_le32(p.max_bitrate)));
}

static dd_view_u8 stream_properties_of(asf_id type, uint32_t number, dd_view_u8 specific, uint32_t flags)
{
	return asf_object(id_of(ASF_STREAM_PROPERTIES), lft_cat(8, id_of(type), id_of(ASF_NO_ERROR_CORRECTION), lft_le64(0),
	                                                        lft_le32((uint32_t)specific.len), lft_le32(0),
	                                                        lft_le16(number | flags), lft_le32(0), specific));
}

static dd_view_u8 stream_properties(asf_id type, uint32_t number, dd_view_u8 specific)
{
	return stream_properties_of(type, number, specific, 0);
}

static dd_view_u8 wave_format_of(uint32_t tag, uint32_t channels, uint32_t rate, uint32_t bytes_per_second,
                                 uint32_t bits, dd_view_u8 extra)
{
	return lft_cat(8, lft_le16(tag), lft_le16(channels), lft_le32(rate), lft_le32(bytes_per_second),
	               lft_le16(channels * 2), lft_le16(bits), lft_le16((uint32_t)extra.len), extra);
}

/* WMA 2 at 44.1 kHz in stereo, as most of these files hold it. */
static dd_view_u8 wma2(void)
{
	return wave_format_of(0x0161, 2, 44100, 16000, 16, nothing());
}

/* The encoded size, a reserved byte, and the format data: a BITMAPINFOHEADER and what follows it. */
static dd_view_u8 video_format_of(uint32_t width, uint32_t height, const char* fourcc, dd_view_u8 extra)
{
	const dd_view_u8 bih = lft_cat(12, lft_le32((uint32_t)(40 + extra.len)), lft_le32(width), lft_le32(height),
	                               lft_le16(1), lft_le16(24), lft_lit(fourcc, 4), lft_le32(width * height * 3),
	                               lft_le32(0), lft_le32(0), lft_le32(0), lft_le32(0), extra);
	return lft_cat(5, lft_le32(width), lft_le32(height), lft_u8s(1, 2), lft_le16((uint32_t)bih.len), bih);
}

static dd_view_u8 video_format(uint32_t width, uint32_t height, const char* fourcc)
{
	return video_format_of(width, height, fourcc, nothing());
}

/* The title, author, copyright, description and rating; an empty one has no text at all. */
static dd_view_u8 content_description(const char* const fields[5])
{
	lft_buf lengths = lft_builder();
	lft_buf texts = lft_builder();
	size_t i;

	for (i = 0; i < 5; ++i)
	{
		const dd_view_u8 text = fields[i][0] == 0 ? nothing() : utf16z(fields[i]);
		lft_put_le16(&lengths, (uint32_t)text.len);
		lft_put(&texts, text);
	}
	return asf_object(id_of(ASF_CONTENT_DESCRIPTION), lft_cat(2, lft_buf_view(&lengths), lft_buf_view(&texts)));
}

static dd_view_u8 descriptor(const char* name, uint32_t type, dd_view_u8 value)
{
	const dd_view_u8 n = utf16z(name);
	return lft_cat(5, lft_le16((uint32_t)n.len), n, lft_le16(type), lft_le16((uint32_t)value.len), value);
}

static dd_view_u8 extended_content(const dd_view_u8* descriptors, size_t count)
{
	return asf_object(id_of(ASF_EXTENDED_CONTENT), lft_cat(2, lft_le16((uint32_t)count), lft_join(descriptors, count)));
}

static dd_view_u8 record_in(uint32_t stream, const char* name, uint32_t type, dd_view_u8 value, uint32_t language)
{
	const dd_view_u8 n = utf16z(name);
	return lft_cat(7, lft_le16(language), lft_le16(stream), lft_le16((uint32_t)n.len), lft_le16(type),
	               lft_le32((uint32_t)value.len), n, value);
}

static dd_view_u8 record(uint32_t stream, const char* name, uint32_t type, dd_view_u8 value)
{
	return record_in(stream, name, type, value, 0);
}

static dd_view_u8 metadata_object(asf_id id, const dd_view_u8* records, size_t count)
{
	return asf_object(id_of(id), lft_cat(2, lft_le16((uint32_t)count), lft_join(records, count)));
}

static dd_view_u8 header_extension(const dd_view_u8* children, size_t count)
{
	const dd_view_u8 data = lft_join(children, count);
	return asf_object(id_of(ASF_HEADER_EXTENSION),
	                  lft_cat(4, id_of(ASF_EXTENSION_RESERVED), lft_le16(6), lft_le32((uint32_t)data.len), data));
}

typedef struct extended_spec
{
	uint32_t number;
	uint32_t language;
	/* 100 ns. */
	uint64_t frame_time;
	uint32_t data_bitrate;
	const char* const* names;
	size_t name_count;
	uint32_t extension_systems;
	dd_view_u8 embedded;
} extended_spec;

static extended_spec extended_for(uint32_t number)
{
	extended_spec e;
	memset(&e, 0, sizeof e);
	e.number = number;
	return e;
}

static dd_view_u8 extended_stream_properties(const extended_spec* e)
{
	lft_buf b = lft_builder();
	size_t i;

	lft_put(&b, lft_cat(12, lft_le64(0), lft_le64(0), lft_le32(e->data_bitrate), lft_le32(5000), lft_le32(0),
	                    lft_le32(e->data_bitrate), lft_le32(5000), lft_le32(0), lft_le32(0), lft_le32(2),
	                    lft_le16(e->number), lft_le16(e->language)));
	lft_put(&b, lft_cat(3, lft_le64(e->frame_time), lft_le16((uint32_t)e->name_count), lft_le16(e->extension_systems)));
	for (i = 0; i < e->name_count; ++i)
	{
		const dd_view_u8 text = utf16z(e->names[i]);
		lft_put(&b, lft_cat(3, lft_le16(0), lft_le16((uint32_t)text.len), text));
	}
	for (i = 0; i < e->extension_systems; ++i)
	{
		lft_put(&b, lft_cat(4, guid("399595EC-8667-4E2D-8FDB-98814CE76C1E"), lft_le16(0xFFFF), lft_le32(4),
		                    lft_le32(0x12345678)));
	}
	lft_put(&b, e->embedded);
	return asf_object(id_of(ASF_EXTENDED_STREAM_PROPERTIES), lft_buf_view(&b));
}

static dd_view_u8 language_list(const char* const* languages, size_t count)
{
	lft_buf b = lft_builder();
	size_t i;

	lft_put_le16(&b, (uint32_t)count);
	for (i = 0; i < count; ++i)
	{
		const dd_view_u8 text = utf16z(languages[i]);
		lft_put_u8(&b, (uint32_t)text.len);
		lft_put(&b, text);
	}
	return asf_object(id_of(ASF_LANGUAGE_LIST), lft_buf_view(&b));
}

/* A Stream Bitrate Properties object of streams numbered from 1, at the rates given. */
static dd_view_u8 stream_bitrates(const uint32_t* rates, size_t count)
{
	lft_buf b = lft_builder();
	size_t i;

	lft_put_le16(&b, (uint32_t)count);
	for (i = 0; i < count; ++i)
	{
		lft_put_le16(&b, (uint32_t)(i + 1));
		lft_put_le32(&b, rates[i]);
	}
	return asf_object(id_of(ASF_STREAM_BITRATE), lft_buf_view(&b));
}

static dd_view_u8 wm_picture(uint32_t type, const char* mime, const char* description, dd_view_u8 image)
{
	return lft_cat(5, lft_u8s(1, (int)type), lft_le32((uint32_t)image.len), utf16z(mime), utf16z(description), image);
}

static dd_view_u8 xmp_object(dd_string packet)
{
	return asf_object(id_of(ASF_XMP), dd_string_bytes(packet));
}

static dd_view_u8 simple_index(void)
{
	return asf_object(id_of(ASF_SIMPLE_INDEX), lft_fill(32, 0x22));
}

/* A file of the header's children, its data object holding media, and the objects after it. */
static dd_view_u8 asf_file_of(const dd_view_u8* children, size_t count, dd_view_u8 media, const dd_view_u8* after,
                              size_t after_count)
{
	return lft_cat(3,
	               asf_object(id_of(ASF_HEADER),
	                          lft_cat(3, lft_le32((uint32_t)count), lft_u8s(2, 1, 2), lft_join(children, count))),
	               asf_object(id_of(ASF_DATA), lft_cat(4, lft_zeros(16), lft_le64(1), lft_u8s(2, 1, 1), media)),
	               lft_join(after, after_count));
}

static dd_view_u8 asf_file(const dd_view_u8* children, size_t count)
{
	return asf_file_of(children, count, lft_fill(64, 0xAB), NULL, 0);
}

/* Whether the range of the file holds the bytes expected. */
static bool holds(dd_view_u8 file, lf_byte_range at, dd_view_u8 expected)
{
	return at.size == expected.len && at.offset <= file.len && at.size <= file.len - at.offset &&
	       memcmp(file.p + (size_t)at.offset, expected.p, expected.len) == 0;
}

static bool is_guid(dd_view_u8 file, size_t at, asf_id id)
{
	const dd_view_u8 g = id_of(id);
	return file.len >= at + 16 && g.len == 16 && memcmp(file.p + at, g.p, 16) == 0;
}

typedef struct boundary_list
{
	size_t at[256];
	size_t count;
} boundary_list;

static void boundary_add(boundary_list* list, size_t at)
{
	if (list->count < sizeof list->at / sizeof list->at[0])
	{
		list->at[list->count++] = at;
	}
}

/* The objects between pos and end at the depth given - 0 the file's, 1 the header's, 2 its extension's - and what they
   hold. */
static void asf_walk(dd_view_u8 file, size_t pos, size_t end, int depth, boundary_list* out)
{
	while (end - pos >= 24)
	{
		const uint64_t size = load_le64(file, pos + 16);
		if (size < 24 || size > end - pos)
		{
			return;
		}
		boundary_add(out, pos);
		boundary_add(out, pos + (size_t)size);
		if (depth == 0 && is_guid(file, pos, ASF_HEADER))
		{
			asf_walk(file, pos + 30, pos + (size_t)size, 1, out);
		}
		if (depth == 1 && is_guid(file, pos, ASF_HEADER_EXTENSION))
		{
			asf_walk(file, pos + 46, pos + (size_t)size, 2, out);
		}
		pos += (size_t)size;
	}
}

/* Where each object of an ASF file starts and ends: the top-level objects, the header's, and its extension's. */
static boundary_list asf_boundaries(dd_view_u8 file)
{
	boundary_list out;
	out.count = 0;
	asf_walk(file, 0, file.len, 0, &out);
	return out;
}

/* A WMA: one WMA 9 stream, its tags in the Content Description and the Extended Content Description. */
static dd_view_u8 wma_file(const dd_view_u8* descriptors, size_t count)
{
	static const char* const fields[5] = {"Song", "Artist", "(c) 2011", "A description", "PG"};
	/* 2011-03-13T15:13:49Z; ten and a half seconds after a preroll of 1.5. */
	properties_spec p = playing(120000000);
	dd_view_u8 children[5];

	p.created = filetime(1300029229);
	p.preroll = 1500;
	p.max_bitrate = 128000;
	children[0] = file_properties(p);
	children[1] = header_extension(NULL, 0);
	children[2] = stream_properties(ASF_AUDIO_MEDIA, 1, wave_format_of(0x0161, 2, 44100, 16000, 16, lft_zeros(10)));
	children[3] = content_description(fields);
	children[4] = extended_content(descriptors, count);
	return asf_file(children, 5);
}

/* ---- ASF tests
   -------------------------------------------------------------------------------------------------------- */

static void media_asf_reads_an_audio_file_s_stream_duration_date_and_tags(dd_test* t)
{
	static const char* const expected[] = {"Title",
	                                       "Song",
	                                       "Author",
	                                       "Artist",
	                                       "Copyright",
	                                       "(c) 2011",
	                                       "Description",
	                                       "A description",
	                                       "Rating",
	                                       "PG",
	                                       "WM/AlbumTitle",
	                                       "The Album",
	                                       "WM/TrackNumber",
	                                       "5",
	                                       "WM/Category",
	                                       "Live",
	                                       "WM/SharedUserRating",
	                                       "75",
	                                       "WM/EncodingSettings",
	                                       "Lavf62.12.102"};
	dd_view_u8 descriptors[5];
	dd_view_u8 file;
	const lf_media_scan_result* s;
	lf_media_stream_list streams;
	const lf_date* created;
	const lf_properties_data* p;

	lft_begin(t);
	descriptors[0] = descriptor("WM/AlbumTitle", UNICODE_TYPE, utf16z("The Album"));
	descriptors[1] = descriptor("WM/TrackNumber", DWORD_TYPE, lft_le32(5));
	descriptors[2] = descriptor("WM/Category", UNICODE_TYPE, utf16z("Live"));
	descriptors[3] = descriptor("WM/SharedUserRating", DWORD_TYPE, lft_le32(75));
	descriptors[4] = descriptor("WM/EncodingSettings", UNICODE_TYPE, utf16z("Lavf62.12.102"));
	file = wma_file(descriptors, 5);

	s = scan(t, file);
	streams = lf_media_scan_streams(s);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_ASF, s->format);
	DD_EXPECT_STR(t, "ASF", text_at(s, s->brand));
	DD_EXPECT(t, near(s->duration, 10.5));
	DD_EXPECT_EQ_U64(t, (uint64_t)((double)file.len * 8 / 10.5), s->bit_rate);

	DD_EXPECT_EQ_U64(t, 1, streams.len);
	if (streams.len != 0)
	{
		const lf_media_stream* a = &streams.p[0];
		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, a->kind);
		DD_EXPECT_EQ_U64(t, 1, a->id);
		DD_EXPECT(t, near(a->duration, 10.5));
		/* The WAVEFORMATEX's bytes a second, as FFmpeg takes them. */
		DD_EXPECT_EQ_U64(t, 128000, a->bit_rate);
		DD_EXPECT_STR(t, "wmav2", text_at(s, a->codec));
		DD_EXPECT_STR(t, "0x0161", text_at(s, a->codec_tag));
		DD_EXPECT_EQ_U64(t, 44100, a->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, a->audio.channels);
		/* A lossy codec's samples have no depth. */
		DD_EXPECT_EQ_U64(t, 0, a->audio.bits_per_sample);
	}
	DD_EXPECT(t, s->complete != 0);

	check_tags(t, s, lf_media_scan_tags(s), expected, 10);

	/* The File Properties' creation date, in UTC. */
	created = &s->properties.created;
	DD_EXPECT_EQ_I64(t, 2011, created->year);
	DD_EXPECT_EQ_I64(t, 3, created->month);
	DD_EXPECT_EQ_I64(t, 13, created->day);
	DD_EXPECT(t, created->has_time != 0);
	DD_EXPECT_EQ_I64(t, 15, created->hour);
	DD_EXPECT_EQ_I64(t, 13, created->minute);
	DD_EXPECT_EQ_I64(t, 49, created->second);
	DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_UTC, created->zone);

	/* What the tags map to, as FFmpeg names them. */
	p = &s->properties;
	DD_EXPECT_STR(t, "Song", text_at(s, p->title));
	DD_EXPECT_STR(t, "Artist", text_at(s, p->artist));
	DD_EXPECT_STR(t, "(c) 2011", text_at(s, p->copyright));
	DD_EXPECT_STR(t, "The Album", text_at(s, p->album));
	DD_EXPECT_EQ_I64(t, 5, p->track);
	DD_EXPECT_STR(t, "Lavf62.12.102", text_at(s, p->encoder));
	DD_EXPECT(t, lft_texts_are(t, &s->block, p->keywords, 1, "Live"));
	DD_EXPECT(t, p->has_rating != 0 && p->rating == 4);
	DD_EXPECT_EQ_U64(t, 0, s->xmp.len);
	DD_EXPECT_EQ_U64(t, 0, lf_media_scan_pictures(s).len);
	lft_end(t);
}

static void media_asf_reads_a_value_of_every_descriptor_type(dd_test* t)
{
	static const char* const expected[] = {"Text",
	                                       "Z\xC3\xBCrich",
	                                       "Bytes",
	                                       "12 bytes",
	                                       "One byte",
	                                       "1 byte",
	                                       "WM/AlbumTitle",
	                                       "3 bytes",
	                                       "Flag",
	                                       "1",
	                                       "Double word",
	                                       "4000000000",
	                                       "Quad word",
	                                       "1099511627781",
	                                       "Word",
	                                       "65535",
	                                       "WM/MediaClassPrimaryID",
	                                       "{D1607DBC-E323-4BE2-86A1-48A42A28441E}",
	                                       "IsProtected",
	                                       "0",
	                                       "Library text",
	                                       "from the library"};
	dd_view_u8 descriptors[11];
	dd_view_u8 records[3];
	dd_view_u8 library;
	dd_view_u8 children[4];
	const lf_media_scan_result* s;

	lft_begin(t);
	descriptors[0] = descriptor("Text", UNICODE_TYPE, utf16z(" Z\xC3\xBCrich "));
	descriptors[1] = descriptor("Bytes", BYTES_TYPE, lft_fill(12, 0x5A));
	descriptors[2] = descriptor("One byte", BYTES_TYPE, lft_fill(1, 0x5A));
	/* Described bytes give no property their value. */
	descriptors[3] = descriptor("WM/AlbumTitle", BYTES_TYPE, lft_fill(3, 0x41));
	descriptors[4] = descriptor("Flag", BOOL_TYPE, lft_le32(1));
	descriptors[5] = descriptor("Double word", DWORD_TYPE, lft_le32(4000000000u));
	descriptors[6] = descriptor("Quad word", QWORD_TYPE, lft_le64(UINT64_C(0x0000010000000005)));
	descriptors[7] = descriptor("Word", WORD_TYPE, lft_le16(65535));
	descriptors[8] = descriptor("Empty text", UNICODE_TYPE, utf16z(""));
	descriptors[9] = descriptor("No bytes", BYTES_TYPE, nothing());
	descriptors[10] = descriptor("Undefined type", 9, lft_fill(4, 1));
	records[0] = record(0, "WM/MediaClassPrimaryID", GUID_TYPE, guid("D1607DBC-E323-4BE2-86A1-48A42A28441E"));
	/* A Metadata Library BOOL is 16 bits. */
	records[1] = record(0, "IsProtected", BOOL_TYPE, lft_le16(0));
	records[2] = record(0, "Library text", UNICODE_TYPE, utf16z("from the library"));
	library = metadata_object(ASF_METADATA_LIBRARY, records, 3);

	children[0] = file_properties(playing(20000000));
	children[1] = stream_properties(ASF_AUDIO_MEDIA, 1, wma2());
	children[2] = extended_content(descriptors, 11);
	children[3] = header_extension(&library, 1);
	s = scan(t, asf_file(children, 4));
	DD_EXPECT(t, s->success != 0);

	/* The header extension comes after the descriptors, so its records do too; text is trimmed. */
	check_tags(t, s, lf_media_scan_tags(s), expected, 11);
	DD_EXPECT_EQ_U64(t, 0, text_at(s, s->properties.album).len);
	lft_end(t);
}

static void media_asf_reads_a_video_file_s_streams_frame_rate_names_languages_and_bit_rates(dd_test* t)
{
	static const char* const languages[] = {"en-us", "fr-fr"};
	static const char* const video_names[] = {"Main video"};
	static const char* const audio_names[] = {"Commentaire", "Second name"};
	static const char* const video_tags[] = {"AspectRatioX", "16", "AspectRatioY", "12", "DeviceConformanceTemplate",
	                                         "MP@ML"};
	static const uint32_t rates[] = {1200000, 130000};
	uint8_t name[LF_PICTURE_NAME_MAX];
	properties_spec p;
	extended_spec video_spec;
	extended_spec audio_spec;
	dd_view_u8 records[4];
	dd_view_u8 extension[4];
	dd_view_u8 children[5];
	const lf_media_scan_result* s;
	lf_media_stream_list streams;

	lft_begin(t);
	p = playing(61000000);
	p.created = filetime(1300029229);
	p.preroll = 3100;
	p.max_bitrate = 1400000;

	/* 333667 hundreds of nanoseconds a frame: 29.97 frames a second. */
	video_spec = extended_for(1);
	video_spec.frame_time = 333667;
	video_spec.data_bitrate = 1000000;
	video_spec.names = video_names;
	video_spec.name_count = 1;
	audio_spec = extended_for(2);
	audio_spec.language = 1;
	audio_spec.data_bitrate = 192000;
	audio_spec.names = audio_names;
	audio_spec.name_count = 2;
	audio_spec.extension_systems = 2;

	records[0] = record(1, "AspectRatioX", DWORD_TYPE, lft_le32(16));
	records[1] = record(1, "AspectRatioY", DWORD_TYPE, lft_le32(12));
	records[2] = record(1, "DeviceConformanceTemplate", UNICODE_TYPE, utf16z("MP@ML"));
	records[3] = record(9, "Of no stream", UNICODE_TYPE, utf16z("dropped"));
	extension[0] = language_list(languages, 2);
	extension[1] = extended_stream_properties(&video_spec);
	extension[2] = extended_stream_properties(&audio_spec);
	extension[3] = metadata_object(ASF_METADATA, records, 4);

	children[0] = file_properties(p);
	children[1] = header_extension(extension, 4);
	children[2] = stream_properties(ASF_VIDEO_MEDIA, 1,
	                                video_format_of(640, 480, "WMV3", lft_u8s(4, 0x4E, 0xF9, 0x2A, 0x01)));
	children[3] = stream_properties(ASF_AUDIO_MEDIA, 2, wave_format_of(0x0161, 2, 48000, 24000, 16, lft_zeros(10)));
	children[4] = stream_bitrates(rates, 2);

	s = scan(t, asf_file(children, 5));
	streams = lf_media_scan_streams(s);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, near(s->duration, 3.0));
	DD_EXPECT_EQ_U64(t, 0, lf_media_scan_tags(s).len);
	DD_EXPECT_EQ_U64(t, 2, streams.len);
	if (streams.len == 2)
	{
		const lf_media_stream* v = &streams.p[0];
		const lf_media_stream* a = &streams.p[1];

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_VIDEO, v->kind);
		DD_EXPECT_EQ_U64(t, 1, v->id);
		DD_EXPECT_EQ_U64(t, 640, v->video.width);
		DD_EXPECT_EQ_U64(t, 480, v->video.height);
		DD_EXPECT_NEAR(t, 29.97, v->video.frame_rate, 0.001);
		DD_EXPECT_STR(t, "Main video", text_at(s, v->title));
		DD_EXPECT_STR(t, "en-us", text_at(s, v->language));
		/* The Stream Bitrate Properties, ahead of the extended stream properties' leaky bucket. */
		DD_EXPECT_EQ_U64(t, 1200000, v->bit_rate);
		DD_EXPECT_EQ_U64(t, 4, v->video.pixel_aspect_width);
		DD_EXPECT_EQ_U64(t, 3, v->video.pixel_aspect_height);
		check_tags(t, s, lf_block_media_tags(&s->block, v->tags), video_tags, 3);
		DD_EXPECT(t, near(v->duration, 3.0));
		DD_EXPECT_STR(t, "wmv3", text_at(s, v->codec));
		DD_EXPECT_STR(t, "WMV3", text_at(s, v->codec_tag));
		/* WMV 9 is 4:2:0 at 8 bits whatever the stream. */
		DD_EXPECT_STR(t, "yuv420", pixel_format_of(&v->video, name, sizeof name));

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, a->kind);
		DD_EXPECT_EQ_U64(t, 2, a->id);
		DD_EXPECT_STR(t, "Commentaire", text_at(s, a->title));
		DD_EXPECT_STR(t, "fr-fr", text_at(s, a->language));
		DD_EXPECT_EQ_U64(t, 192000, a->bit_rate);
		DD_EXPECT_EQ_U64(t, 0, lf_block_media_tags(&s->block, a->tags).len);
		DD_EXPECT_EQ_U64(t, 48000, a->audio.sample_rate);
		DD_EXPECT(t, s->complete != 0);
	}
	lft_end(t);
}

static void media_asf_collects_wm_category_from_the_extended_content_description_and_the_metadata_library(dd_test* t)
{
	static const char* const expected[] = {"WM/Category", "AsfTagA",     "WM/Category",
	                                       "AsfTagB",     "WM/Category", "AsfTagC"};
	dd_view_u8 descriptors[2];
	dd_view_u8 record_c;
	dd_view_u8 library;
	dd_view_u8 children[4];
	const lf_media_scan_result* s;

	lft_begin(t);
	/* As Windows writes them: one descriptor a keyword, some in each object. */
	descriptors[0] = descriptor("WM/Category", UNICODE_TYPE, utf16z("AsfTagA"));
	descriptors[1] = descriptor("WM/Category", UNICODE_TYPE, utf16z("AsfTagB"));
	record_c = record(0, "WM/Category", UNICODE_TYPE, utf16z("AsfTagC"));
	library = metadata_object(ASF_METADATA_LIBRARY, &record_c, 1);
	children[0] = file_properties(playing(20000000));
	children[1] = stream_properties(ASF_AUDIO_MEDIA, 1, wma2());
	children[2] = extended_content(descriptors, 2);
	children[3] = header_extension(&library, 1);

	s = scan(t, asf_file(children, 4));
	DD_EXPECT(t, s->success != 0);
	check_tags(t, s, lf_media_scan_tags(s), expected, 3);
	DD_EXPECT(t, lft_texts_are(t, &s->block, s->properties.keywords, 3, "AsfTagA", "AsfTagB", "AsfTagC"));
	lft_end(t);
}

static void media_asf_locates_wm_picture_rather_than_reading_it(dd_test* t)
{
	static const char* const expected[] = {"WM/Picture", "image/png, back cover, 150000 bytes",
	                                       "WM/Picture", "image/jpeg, front cover, 3000 bytes",
	                                       "WM/Picture", "39 bytes",
	                                       "WM/Picture", "image/gif, other, 5 bytes"};
	lft_buf front_bytes;
	dd_slice_u8 back_bytes;
	dd_view_u8 front;
	dd_view_u8 back;
	dd_view_u8 back_record;
	dd_view_u8 library;
	dd_view_u8 descriptors[3];
	dd_view_u8 children[4];
	dd_view_u8 file;
	const lf_media_scan_result* s;
	lf_embedded_image_list pictures;
	lft_counting_file stream;
	const lf_media_scan_result* streamed;
	uint32_t i;

	lft_begin(t);
	front_bytes = lft_builder();
	for (i = 0; i < 3000; ++i)
	{
		lft_put_u8(&front_bytes, i * 7);
	}
	front = lft_buf_view(&front_bytes);
	back_bytes = lft_dup(lft_fill(150000, 0x42));
	lft_poke(back_bytes, 0, 0x89);
	back = lft_view(back_bytes);

	back_record = record(0, "WM/Picture", BYTES_TYPE, wm_picture(4, "image/png", "", back));
	library = metadata_object(ASF_METADATA_LIBRARY, &back_record, 1);
	descriptors[0] = descriptor("WM/Picture", BYTES_TYPE, wm_picture(3, "image/jpeg", "Front", front));
	/* An image larger than the value holds is no picture, and an unknown type is "Other". */
	descriptors[1] = descriptor("WM/Picture", BYTES_TYPE,
	                            lft_cat(5, lft_u8s(1, 3), lft_le32(5000), utf16z("image/jpeg"), utf16z(""),
	                                    lft_fill(10, 1)));
	descriptors[2] = descriptor("WM/Picture", BYTES_TYPE, wm_picture(99, "image/gif", "Odd", lft_fill(5, 7)));
	children[0] = file_properties(playing(20000000));
	children[1] = header_extension(&library, 1);
	children[2] = stream_properties(ASF_AUDIO_MEDIA, 1, wma2());
	children[3] = extended_content(descriptors, 3);
	file = asf_file(children, 4);

	s = scan(t, file);
	pictures = lf_media_scan_pictures(s);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 3, pictures.len);
	if (pictures.len == 3)
	{
		DD_EXPECT_EQ_I64(t, 4, pictures.p[0].type);
		DD_EXPECT_STR(t, "image/png", text_at(s, pictures.p[0].mime_type));
		DD_EXPECT_STR(t, "", text_at(s, pictures.p[0].description));
		DD_EXPECT(t, holds(file, pictures.p[0].location, back));
		DD_EXPECT_EQ_U64(t, 0, pictures.p[0].data.len);

		DD_EXPECT_EQ_I64(t, 3, pictures.p[1].type);
		DD_EXPECT_STR(t, "image/jpeg", text_at(s, pictures.p[1].mime_type));
		DD_EXPECT_STR(t, "Front", text_at(s, pictures.p[1].description));
		DD_EXPECT(t, holds(file, pictures.p[1].location, front));

		DD_EXPECT_EQ_I64(t, 0, pictures.p[2].type);
		DD_EXPECT_STR(t, "image/gif", text_at(s, pictures.p[2].mime_type));
		DD_EXPECT(t, holds(file, pictures.p[2].location, lft_fill(5, 7)));

		/* Each is a tag too, described: a picture by its type and size, bytes that are none by their count. */
		check_tags(t, s, lf_media_scan_tags(s), expected, 4);

		/* Over a counting reader, the large image is stepped over, not read. */
		lft_counting_file_init(&stream, file);
		streamed = scan_reader(t, &stream.reader, lft_scratch());
		DD_EXPECT_EQ_U64(t, 3, lf_media_scan_pictures(streamed).len);
		DD_EXPECT(t, stream.returned < 3 * LF_FILE_BLOCK_SIZE);
		DD_EXPECT(t, stream.reads <= 4);
	}
	lft_end(t);
}

static void media_asf_keeps_a_hidden_stream_declared_in_its_extended_stream_properties(dd_test* t)
{
	static const char* const languages[] = {"UND", "de-de"};
	static const char* const names[] = {"Low rate"};
	extended_spec hidden;
	extended_spec audio;
	dd_view_u8 extension[3];
	dd_view_u8 children[5];
	const lf_media_scan_result* s;
	lf_media_stream_list streams;
	const lf_structure_row* hidden_row;

	lft_begin(t);
	hidden = extended_for(3);
	hidden.frame_time = 400000;
	hidden.names = names;
	hidden.name_count = 1;
	hidden.extension_systems = 1;
	hidden.embedded = stream_properties(ASF_VIDEO_MEDIA, 3, video_format(320, 240, "WMV2"));
	audio = extended_for(1);
	audio.language = 1;
	extension[0] = language_list(languages, 2);
	extension[1] = extended_stream_properties(&hidden);
	extension[2] = extended_stream_properties(&audio);

	children[0] = file_properties(playing(20000000));
	children[1] = stream_properties(ASF_AUDIO_MEDIA, 1, wma2());
	children[2] = header_extension(extension, 3);
	children[3] = stream_properties(ASF_COMMAND_MEDIA, 4, nothing());
	children[4] = stream_properties(ASF_JFIF_MEDIA, 5, lft_cat(3, lft_le32(640), lft_le32(480), lft_le32(0)));

	s = scan_of(t, asf_file(children, 5), LF_SCAN_INTENT_INSPECT);
	streams = lf_media_scan_streams(s);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 4, streams.len);
	if (streams.len == 4)
	{
		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, streams.p[0].kind);
		DD_EXPECT_STR(t, "de-de", text_at(s, streams.p[0].language));
		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_VIDEO, streams.p[1].kind);
		DD_EXPECT_EQ_U64(t, 3, streams.p[1].id);
		DD_EXPECT_EQ_U64(t, 320, streams.p[1].video.width);
		DD_EXPECT_EQ_U64(t, 240, streams.p[1].video.height);
		DD_EXPECT(t, near(streams.p[1].video.frame_rate, 25.0));
		DD_EXPECT_STR(t, "Low rate", text_at(s, streams.p[1].title));
		DD_EXPECT_STR(t, "wmv2", text_at(s, streams.p[1].codec));
		/* "und" names no language. */
		DD_EXPECT_STR(t, "", text_at(s, streams.p[1].language));

		/* Script commands and slides are data. */
		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_DATA, streams.p[2].kind);
		DD_EXPECT_EQ_U64(t, 4, streams.p[2].id);
		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_DATA, streams.p[3].kind);
		DD_EXPECT_STR(t, "mjpeg", text_at(s, streams.p[3].codec));

		hidden_row = find_row(s, "Stream 3");
		DD_EXPECT(t, hidden_row != NULL && holds_text(text_at(s, hidden_row->value), "hidden"));
	}
	lft_end(t);
}

static void media_asf_takes_a_stream_s_language_from_its_wm_language_record_when_the_language_list_gives_none(
	dd_test* t)
{
	static const char* const languages[] = {"en-us"};
	static const char* const first_tags[] = {"WM/Language", "de-de"};
	extended_spec first;
	dd_view_u8 records[3];
	dd_view_u8 library_record;
	dd_view_u8 extension[4];
	dd_view_u8 children[5];
	const lf_media_scan_result* s;
	lf_media_stream_list streams;

	lft_begin(t);
	/* As FFmpeg reads them: a stream's own records, then the Language List over them. */
	first = extended_for(1);
	records[0] = record(1, "WM/Language", UNICODE_TYPE, utf16z("de-de"));
	records[1] = record(2, "WM/Language", UNICODE_TYPE, utf16z("fr-fr"));
	records[2] = record(3, "WM/Language", UNICODE_TYPE, utf16z("und"));
	/* The last record wins, and FFmpeg matches the name whatever its case. */
	library_record = record(2, "wm/language", UNICODE_TYPE, utf16z("es-es"));
	extension[0] = language_list(languages, 1);
	extension[1] = extended_stream_properties(&first);
	extension[2] = metadata_object(ASF_METADATA, records, 3);
	extension[3] = metadata_object(ASF_METADATA_LIBRARY, &library_record, 1);

	children[0] = file_properties(playing(20000000));
	children[1] = stream_properties(ASF_AUDIO_MEDIA, 1, wma2());
	children[2] = stream_properties(ASF_AUDIO_MEDIA, 2, wma2());
	children[3] = stream_properties(ASF_AUDIO_MEDIA, 3, wma2());
	children[4] = header_extension(extension, 4);

	s = scan(t, asf_file(children, 5));
	streams = lf_media_scan_streams(s);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 3, streams.len);
	if (streams.len == 3)
	{
		DD_EXPECT_STR(t, "en-us", text_at(s, streams.p[0].language));
		DD_EXPECT_STR(t, "es-es", text_at(s, streams.p[1].language));
		/* "und" names no language. */
		DD_EXPECT_STR(t, "", text_at(s, streams.p[2].language));
		/* The records are still the streams' tags. */
		check_tags(t, s, lf_block_media_tags(&s->block, streams.p[0].tags), first_tags, 1);
	}
	lft_end(t);
}

/* A file and one stream: the children most of these files begin with. */
static void plain_children(dd_view_u8 children[2])
{
	children[0] = file_properties(playing(20000000));
	children[1] = stream_properties(ASF_AUDIO_MEDIA, 1, wma2());
}

static void media_asf_takes_its_packet_from_the_first_xmp_object_after_the_data(dd_test* t)
{
	dd_view_u8 children[2];
	dd_view_u8 after[3];
	dd_string first;
	dd_string second;
	dd_view_u8 file;
	dd_view_u8 plain;
	size_t header_size;
	const lf_media_scan_result* s;
	const lf_media_scan_result* early;
	const lf_media_scan_result* partial;

	lft_begin(t);
	plain_children(children);
	first = str("<x:xmpmeta xmlns:x='adobe:ns:meta/'>first</x:xmpmeta>");
	second = str("<x:xmpmeta xmlns:x='adobe:ns:meta/'>second</x:xmpmeta>");
	after[0] = simple_index();
	after[1] = xmp_object(first);
	after[2] = xmp_object(second);
	file = asf_file_of(children, 2, lft_fill(64, 0xAB), after, 3);

	s = scan(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, dd_string_eq(first, text_at(s, s->xmp)));
	DD_EXPECT(t, dd_string_eq(packet_of(t, file), text_at(s, s->xmp)));

	/* One before the data is not the packet, as the writer reads it. */
	plain = asf_file(children, 2);
	header_size = (size_t)load_le64(plain, 16);
	early = scan(t, lft_cat(3, lft_cut(plain, header_size), xmp_object(first), lft_from(plain, header_size)));
	DD_EXPECT(t, early->success != 0);
	DD_EXPECT_EQ_U64(t, 0, early->xmp.len);

	/* A file cut short in its data still scans, and has no packet, as read_packet reads it. */
	partial = scan(t, lft_cut(file, header_size + 40));
	DD_EXPECT(t, partial->success != 0);
	DD_EXPECT_EQ_U64(t, 0, partial->xmp.len);
	DD_EXPECT_EQ_U64(t, 1, lf_media_scan_streams(partial).len);
	lft_end(t);
}

/* An arena of size bytes that does not grow, its block taken from the test's arena. */
static dd_arena fixed_arena(size_t size)
{
	dd_arena a;
	uint8_t* block = (uint8_t*)dd_arena_alloc_uninit(lft_arena(), size, 16);
	dd_arena_init(&a, dd_slice_u8_make(block, block != NULL ? size : 0));
	return a;
}

static void media_asf_scans_without_its_packet_when_reading_it_runs_out_of_memory(dd_test* t)
{
	dd_view_u8 children[2];
	dd_view_u8 after[2];
	dd_view_u8 packet;
	dd_view_u8 file;
	const lf_media_scan_result* whole;
	const lf_media_scan_result* s;
	dd_arena arena;

	lft_begin(t);
	packet = lft_cat(3, lft_str("<x:xmpmeta xmlns:x='adobe:ns:meta/'>"), lft_fill(96000, 'p'), lft_str("</x:xmpmeta>"));
	plain_children(children);
	after[0] = simple_index();
	after[1] = xmp_object(dd_string_of_bytes(packet));
	file = asf_file_of(children, 2, lft_fill(64, 0xAB), after, 2);

	whole = scan(t, file);
	DD_EXPECT(t, whole->success != 0);
	DD_EXPECT_BYTES(t, packet, dd_block_bytes(&whole->block, whole->xmp));

	/* The window takes 64 KB of the arena and the packet's copy needs 96 KB more, which is refused. The packet is
	   dropped and the scan succeeds without it. */
	arena = fixed_arena(64 * 1024 + 64 * 1024);
	s = scan_reader(t, lft_reader(file), &arena);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 0, s->xmp.len);
	DD_EXPECT_EQ_U64(t, 1, lf_media_scan_streams(s).len);
	lft_end(t);
}

static void media_asf_takes_no_duration_or_date_from_a_broadcast_file(dd_test* t)
{
	properties_spec p;
	dd_view_u8 children[2];
	const lf_media_scan_result* s;
	const lf_media_scan_result* undated;
	lf_media_stream_list streams;

	lft_begin(t);
	p = playing(120000000);
	p.created = filetime(1300029229);
	p.preroll = 1500;
	p.flags = 1;
	children[0] = file_properties(p);
	children[1] = stream_properties(ASF_AUDIO_MEDIA, 1, wma2());
	s = scan(t, asf_file(children, 2));
	streams = lf_media_scan_streams(s);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_NEAR(t, 0.0, s->duration, 0.0);
	DD_EXPECT(t, !lf_date_valid(&s->properties.created));
	DD_EXPECT(t, s->complete == 0);
	DD_EXPECT(t, streams.len == 1 && streams.p[0].duration == 0.0);

	/* A FILETIME of zero is no date. */
	p = playing(20000000);
	children[0] = file_properties(p);
	undated = scan(t, asf_file(children, 2));
	DD_EXPECT(t, !lf_date_valid(&undated->properties.created));
	DD_EXPECT(t, near(undated->duration, 2.0));
	lft_end(t);
}

static void media_asf_reports_its_structure(dd_test* t)
{
	// clang-format off
	static const char* const expected[] = {
		"Summary (7)", "File size", "Play duration", "Preroll", "Flags", "Data packets", "Packet size",
		"Maximum bit rate",
		"Objects (4)", "Header", "Data", "Simple Index", "XMP",
		"Header (5)", "File Properties", "Header Extension", "Language List", "Padding", "Stream Properties",
		"Streams (1)", "Stream 1",
	};
	// clang-format on
	static const char* const languages[] = {"en-us"};
	properties_spec p;
	dd_view_u8 extension[2];
	dd_view_u8 children[3];
	dd_view_u8 after[2];
	dd_view_u8 file;
	const lf_media_scan_result* s;
	const lf_structure_row* language_row;
	char data[64];

	lft_begin(t);
	p = playing(51000000);
	p.created = filetime(0);
	p.preroll = 3100;
	p.max_bitrate = 1000;
	extension[0] = language_list(languages, 1);
	extension[1] = asf_object(id_of(ASF_PADDING), lft_zeros(10));
	children[0] = file_properties(p);
	children[1] = header_extension(extension, 2);
	children[2] = stream_properties_of(ASF_VIDEO_MEDIA, 1, video_format(160, 120, "MP42"), 0x8000);
	after[0] = simple_index();
	after[1] = xmp_object(str("<x/>"));
	file = asf_file_of(children, 3, lft_zeros(100), after, 2);

	s = scan_of(t, file, LF_SCAN_INTENT_INSPECT);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, row_keys_are(s, expected, sizeof expected / sizeof expected[0]));

	DD_EXPECT_STR(t, "5.100 s", row_value(s, "Play duration"));
	DD_EXPECT_STR(t, "3100 ms", row_value(s, "Preroll"));
	DD_EXPECT_STR(t, "seekable", row_value(s, "Flags"));
	language_row = find_row(s, "Language List");
	DD_EXPECT(t, language_row != NULL && language_row->depth == 2);
	DD_EXPECT(t, find_row(s, "Stream 1") != NULL && holds_text(row_value(s, "Stream 1"), "encrypted"));
	(void)snprintf(data, sizeof data, "offset %" PRIu64 ", 150 bytes", (uint64_t)load_le64(file, 16));
	DD_EXPECT_STR(t, data, row_value(s, "Data"));

	/* Indexing reports none of it. */
	DD_EXPECT_EQ_U64(t, 0, lf_media_scan_structure(scan(t, file)).len);
	lft_end(t);
}

static void media_asf_refuses_a_header_it_cannot_read(dd_test* t)
{
	dd_view_u8 file;
	dd_slice_u8 tiny;
	dd_view_u8 alone;
	const lf_media_scan_result* short_header;
	const lf_media_scan_result* empty;

	lft_begin(t);
	file = wma_file(NULL, 0);

	/* The header object cut short, or its size not that of a header. */
	short_header = scan(t, lft_cut(file, 200));
	DD_EXPECT(t, short_header->success == 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_ASF, short_header->format);
	DD_EXPECT(t, text_at(short_header, short_header->error.text).len != 0);

	tiny = lft_dup(file);
	lft_poke_le32(tiny, 16, 29);
	lft_poke_le32(tiny, 20, 0);
	DD_EXPECT(t, scan(t, lft_view(tiny))->success == 0);

	/* A header without a stream describes nothing to play. */
	alone = file_properties(playing(20000000));
	empty = scan(t, asf_file(&alone, 1));
	DD_EXPECT(t, empty->success == 0);
	DD_EXPECT(t, text_at(empty, empty->error.text).len != 0);
	lft_end(t);
}

static void media_asf_survives_files_cut_short(dd_test* t)
{
	static const char* const languages[] = {"en-us", "fr-fr"};
	static const char* const names[] = {"Video"};
	static const char* const fields[5] = {"Title", "Author", "", "", ""};
	static const uint32_t rates[] = {1200000, 128000};
	lft_buf cover;
	properties_spec p;
	extended_spec video;
	dd_view_u8 aspect;
	dd_view_u8 library[2];
	dd_view_u8 extension[4];
	dd_view_u8 descriptors[2];
	dd_view_u8 children[7];
	dd_view_u8 after[2];
	dd_view_u8 file;
	const lf_media_scan_result* whole;
	boundary_list boundaries;
	size_t header_size;
	size_t n;
	uint32_t i;

	lft_begin(t);
	cover = lft_builder();
	for (i = 0; i < 200; ++i)
	{
		lft_put_u8(&cover, i);
	}
	p = playing(61000000);
	p.created = filetime(1300029229);
	p.preroll = 3100;
	video = extended_for(1);
	video.frame_time = 333667;
	video.data_bitrate = 1000000;
	video.names = names;
	video.name_count = 1;
	video.extension_systems = 1;
	video.embedded = stream_properties(ASF_VIDEO_MEDIA, 3, video_format(320, 240, "WMV2"));
	aspect = record(1, "AspectRatioX", DWORD_TYPE, lft_le32(4));
	library[0] = record(0, "WM/Category", UNICODE_TYPE, utf16z("C"));
	library[1] = record(0, "WM/Picture", BYTES_TYPE, wm_picture(3, "image/jpeg", "", lft_buf_view(&cover)));
	extension[0] = language_list(languages, 2);
	extension[1] = extended_stream_properties(&video);
	extension[2] = metadata_object(ASF_METADATA, &aspect, 1);
	extension[3] = metadata_object(ASF_METADATA_LIBRARY, library, 2);
	descriptors[0] = descriptor("WM/Category", UNICODE_TYPE, utf16z("A"));
	descriptors[1] = descriptor("WM/Year", UNICODE_TYPE, utf16z("2011"));
	children[0] = file_properties(p);
	children[1] = header_extension(extension, 4);
	children[2] = stream_properties(ASF_VIDEO_MEDIA, 1, video_format_of(640, 480, "WMV3", lft_fill(4, 1)));
	children[3] = stream_properties(ASF_AUDIO_MEDIA, 2, wave_format_of(0x0161, 2, 44100, 16000, 16, lft_zeros(10)));
	children[4] = content_description(fields);
	children[5] = extended_content(descriptors, 2);
	children[6] = stream_bitrates(rates, 2);
	after[0] = simple_index();
	after[1] = xmp_object(str("<x:xmpmeta xmlns:x='adobe:ns:meta/'/>"));
	file = asf_file_of(children, 7, lft_fill(300, 0x11), after, 2);

	whole = scan(t, file);
	DD_EXPECT(t, whole->success != 0);
	DD_EXPECT_EQ_U64(t, 3, lf_media_scan_streams(whole).len);
	DD_EXPECT_EQ_U64(t, 1, lf_media_scan_pictures(whole).len);
	check_consistent(t, file, whole);

	boundaries = asf_boundaries(file);
	check_cuts(t, file, boundaries.at, boundaries.count);

	/* Cut anywhere after its header, a file reads as it did, but for its packet. */
	header_size = (size_t)load_le64(file, 16);
	for (n = header_size; n < file.len; n += 37)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const lf_media_scan_result* s = scan(t, lft_cut(file, n));
		DD_EXPECT(t, s->success != 0);
		DD_EXPECT_EQ_U64(t, 3, lf_media_scan_streams(s).len);
		DD_EXPECT_EQ_U64(t, lf_media_scan_tags(whole).len, lf_media_scan_tags(s).len);
		DD_EXPECT_EQ_U64(t, 1, lf_media_scan_pictures(s).len);
		DD_EXPECT(t, near(s->duration, whole->duration));
		dd_arena_restore(lft_arena(), mark);
	}
	lft_end(t);
}

static void media_asf_survives_damaged_sizes_and_counts(dd_test* t)
{
	static const char* const languages[] = {"en-us"};
	static const char* const names[] = {"V"};
	static const char* const fields[5] = {"T", "A", "C", "D", "R"};
	static const uint32_t rates[] = {1200000};
	properties_spec p;
	extended_spec video;
	dd_view_u8 library[2];
	dd_view_u8 extension[3];
	dd_view_u8 descriptors[2];
	dd_view_u8 children[7];
	dd_view_u8 after[2];
	dd_view_u8 file;

	lft_begin(t);
	p = playing(61000000);
	p.created = filetime(1300029229);
	p.preroll = 3100;
	video = extended_for(1);
	video.frame_time = 333667;
	video.names = names;
	video.name_count = 1;
	video.extension_systems = 1;
	video.embedded = stream_properties(ASF_VIDEO_MEDIA, 3, video_format(32, 24, "WMV2"));
	library[0] = record(2, "Lang", UNICODE_TYPE, utf16z("x"));
	library[1] = record(0, "WM/Picture", BYTES_TYPE, wm_picture(3, "image/png", "d", lft_fill(16, 9)));
	extension[0] = language_list(languages, 1);
	extension[1] = extended_stream_properties(&video);
	extension[2] = metadata_object(ASF_METADATA_LIBRARY, library, 2);
	descriptors[0] = descriptor("WM/Category", UNICODE_TYPE, utf16z("A"));
	descriptors[1] = descriptor("N", DWORD_TYPE, lft_le32(7));
	children[0] = file_properties(p);
	children[1] = header_extension(extension, 3);
	children[2] = stream_properties(ASF_VIDEO_MEDIA, 1, video_format_of(64, 48, "WMV3", lft_fill(4, 1)));
	children[3] = stream_properties(ASF_AUDIO_MEDIA, 2, wave_format_of(0x0161, 2, 44100, 16000, 16, lft_zeros(4)));
	children[4] = content_description(fields);
	children[5] = extended_content(descriptors, 2);
	children[6] = stream_bitrates(rates, 1);
	after[0] = simple_index();
	after[1] = xmp_object(str("<x/>"));
	file = asf_file_of(children, 7, lft_fill(40, 0x11), after, 2);

	DD_EXPECT(t, scan(t, file)->success != 0);
	check_damage(t, file, 0, (size_t)load_le64(file, 16) + 80);
	lft_end(t);
}

static void media_asf_reads_a_large_file_in_a_few_blocks(dd_test* t)
{
	dd_view_u8 category;
	dd_view_u8 children[4];
	dd_view_u8 after[2];
	lft_counting_file stream;
	const lf_media_scan_result* s;

	lft_begin(t);
	category = descriptor("WM/Category", UNICODE_TYPE, utf16z("A"));
	children[0] = file_properties(playing(600000000));
	children[1] = stream_properties(ASF_VIDEO_MEDIA, 1, video_format(640, 480, "WVC1"));
	children[2] = stream_properties(ASF_AUDIO_MEDIA, 2, wma2());
	children[3] = extended_content(&category, 1);
	after[0] = simple_index();
	after[1] = xmp_object(str("<x/>"));

	lft_counting_file_init(&stream, asf_file_of(children, 4, lft_fill(4 * 1024 * 1024, 0x5A), after, 2));
	s = scan_reader(t, &stream.reader, lft_scratch());
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "<x/>", text_at(s, s->xmp));
	DD_EXPECT_EQ_U64(t, 2, lf_media_scan_streams(s).len);

	/* The header's block, and the block at the end that holds the index and the packet. */
	DD_EXPECT_EQ_U64(t, 2, stream.reads);
	DD_EXPECT(t, stream.returned <= 2 * LF_FILE_BLOCK_SIZE);
	lft_end(t);
}

/* The file the update gives, rewritten in one pass; empty, with the test failed, when it cannot be. */
static dd_view_u8 rewritten(dd_test* t, dd_view_u8 original, const lf_metadata_update* u)
{
	lf_write_plan plan;
	lft_mfile written;

	memset(&plan, 0, sizeof plan);
	(void)lf_plan_update(lft_reader(original), u, lft_alloc(), lft_scratch(), lft_arena(), &plan, NULL);
	DD_EXPECT(t, lf_write_plan_ok(&plan));
	lft_mfile_init(&written, nothing());
	DD_EXPECT_OK(t, lf_write_updated(lft_reader(original), &plan, lft_alloc(), lft_scratch(), &written.writer, NULL));
	return lft_mfile_bytes(&written);
}

static void media_asf_reads_the_categories_rating_title_and_date_its_writer_wrote(dd_test* t)
{
	properties_spec p;
	dd_view_u8 children[3];
	dd_view_u8 original;
	lf_xmp_meta* meta;
	lf_metadata_update u;
	dd_view_u8 edited;
	const lf_media_scan_result* s;

	lft_begin(t);
	p = playing(20000000);
	p.created = filetime(0);
	children[0] = file_properties(p);
	children[1] = header_extension(NULL, 0);
	children[2] = stream_properties(ASF_VIDEO_MEDIA, 1, video_format(160, 120, "WMV2"));
	original = asf_file(children, 3);

	meta = lft_xmp(t);
	if (meta != NULL)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_XMP, str("Rating"), str("4"), 0);
	}
	memset(&u, 0, sizeof u);
	u.xmp = meta;
	u.legacy.has_title = true;
	u.legacy.title = str("A title");
	u.legacy.has_keywords = true;
	u.legacy.keywords = lft_strings(3, "AsfTagA", "AsfTagB", "AsfTagC");
	u.legacy.has_rating = true;
	u.legacy.rating = 4;
	u.legacy.has_date_digitized = true;
	u.legacy.date_digitized = str("2011-03-13T15:13:49Z");
	edited = rewritten(t, original, &u);

	s = scan(t, edited);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "A title", tag_value(s, "Title"));
	DD_EXPECT_EQ_U64(t, 3, tag_count(s, "WM/Category"));
	DD_EXPECT_STR(t, "75", tag_value(s, "WM/SharedUserRating"));
	DD_EXPECT(t, lft_texts_are(t, &s->block, s->properties.keywords, 3, "AsfTagA", "AsfTagB", "AsfTagC"));
	DD_EXPECT(t, s->properties.has_rating != 0 && s->properties.rating == 4);
	DD_EXPECT_EQ_I64(t, 2011, s->properties.created.year);
	DD_EXPECT_EQ_I64(t, 15, s->properties.created.hour);
	DD_EXPECT(t, s->xmp.len != 0);
	DD_EXPECT(t, dd_string_eq(packet_of(t, edited), text_at(s, s->xmp)));
	lft_end(t);
}

/* ---- FLV
   ---------------------------------------------------------------------------------------------------------- */

static dd_view_u8 flv_header(uint32_t flags)
{
	return lft_cat(4, lft_str("FLV"), lft_u8s(2, 1, (int)flags), lft_be32(9), lft_be32(0));
}

static dd_view_u8 flv_tag(uint32_t type, uint32_t timestamp, dd_view_u8 data)
{
	const uint32_t size = (uint32_t)data.len;
	return lft_cat(3,
	               lft_u8s(11, (int)type, (int)(size >> 16 & 0xFF), (int)(size >> 8 & 0xFF), (int)(size & 0xFF),
	                       (int)(timestamp >> 16 & 0xFF), (int)(timestamp >> 8 & 0xFF), (int)(timestamp & 0xFF),
	                       (int)(timestamp >> 24 & 0xFF), 0, 0, 0),
	               data, lft_be32(11 + size));
}

static dd_view_u8 amf_name(dd_string s)
{
	return lft_cat(2, lft_be16((uint32_t)s.len), dd_string_bytes(s));
}

static dd_view_u8 amf_text(dd_string s)
{
	return lft_cat(2, lft_u8s(1, 2), amf_name(s));
}

static dd_view_u8 amf_string(const char* s)
{
	return amf_text(str(s));
}

static dd_view_u8 amf_long_string(const char* s)
{
	return lft_cat(3, lft_u8s(1, 12), lft_be32((uint32_t)strlen(s)), lft_str(s));
}

static uint64_t double_bits(double v)
{
	uint64_t bits;
	memcpy(&bits, &v, sizeof bits);
	return bits;
}

static dd_view_u8 amf_number(double v)
{
	return lft_cat(2, lft_u8s(1, 0), lft_be64(double_bits(v)));
}

static dd_view_u8 amf_boolean(bool v)
{
	return lft_u8s(2, 1, v ? 1 : 0);
}

static dd_view_u8 amf_date(double milliseconds, uint32_t zone)
{
	return lft_cat(3, lft_u8s(1, 11), lft_be64(double_bits(milliseconds)), lft_be16(zone));
}

/* A named value of an AMF object or ECMA array. */
typedef struct amf_property
{
	const char* name;
	dd_view_u8 value;
} amf_property;

static amf_property amf_of(const char* name, dd_view_u8 value)
{
	amf_property p;
	p.name = name;
	p.value = value;
	return p;
}

static dd_view_u8 amf_members(const amf_property* properties, size_t count)
{
	lft_buf b = lft_builder();
	size_t i;
	for (i = 0; i < count; ++i)
	{
		lft_put(&b, amf_name(str(properties[i].name)));
		lft_put(&b, properties[i].value);
	}
	lft_put_be16(&b, 0);
	lft_put_u8(&b, 9);
	return lft_buf_view(&b);
}

static dd_view_u8 amf_ecma_array(const amf_property* properties, size_t count)
{
	return lft_cat(3, lft_u8s(1, 8), lft_be32((uint32_t)count), amf_members(properties, count));
}

static dd_view_u8 amf_object(const amf_property* properties, size_t count)
{
	return lft_cat(2, lft_u8s(1, 3), amf_members(properties, count));
}

static dd_view_u8 amf_strict_array(const dd_view_u8* values, size_t count)
{
	return lft_cat(3, lft_u8s(1, 10), lft_be32((uint32_t)count), lft_join(values, count));
}

static dd_view_u8 script_tag_at(const char* name, dd_view_u8 value, uint32_t timestamp)
{
	return flv_tag(18, timestamp, lft_cat(2, amf_string(name), value));
}

static dd_view_u8 script_tag(const char* name, dd_view_u8 value)
{
	return script_tag_at(name, value, 0);
}

/* High profile, 1920 x 1088 cropped to 1080, 4:2:0 at 8 bits. */
static dd_view_u8 h264_sps(void)
{
	lft_msb s = lft_msb_begin();
	lft_msb_put(&s, 100, 8);
	lft_msb_put(&s, 0, 8);
	lft_msb_put(&s, 40, 8);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 1);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 0);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 2);
	lft_msb_ue(&s, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_ue(&s, 119);
	lft_msb_ue(&s, 67);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 4);
	lft_msb_put(&s, 0, 1);
	lft_msb_trailing(&s);
	return nal_unit(lft_u8s(1, 0x67), lft_msb_view(&s));
}

static dd_view_u8 avc_config(void)
{
	const dd_view_u8 sps = h264_sps();
	const dd_view_u8 pps = lft_u8s(4, 0x68, 0xEE, 0x3C, 0x80);
	return lft_cat(6,
	               lft_u8s(6, 1, sps.len > 3 ? sps.p[1] : 0, sps.len > 3 ? sps.p[2] : 0, sps.len > 3 ? sps.p[3] : 0,
	                       0xFF, 0xE1),
	               lft_be16((uint32_t)sps.len), sps, lft_u8s(1, 1), lft_be16((uint32_t)pps.len), pps);
}

/* Main 10's profile, tier and level: progressive frames at level 3.1. */
static void hevc_profile_tier_level(lft_msb* s)
{
	lft_msb_put(s, 0, 2);
	lft_msb_put(s, 0, 1);
	lft_msb_put(s, 2, 5);
	lft_msb_put(s, 0x20000000, 32);
	lft_msb_put(s, 1, 1);
	lft_msb_put(s, 0, 1);
	lft_msb_put(s, 0, 1);
	lft_msb_put(s, 1, 1);
	lft_msb_put(s, 0, 43);
	lft_msb_put(s, 0, 1);
	lft_msb_put(s, 93, 8);
}

/* Main 10, 1280 x 720, 4:2:0: the record's own fields, then its VPS, SPS and PPS. */
static dd_view_u8 hevc_config(void)
{
	lft_msb v = lft_msb_begin();
	lft_msb s = lft_msb_begin();
	lft_msb p = lft_msb_begin();
	dd_view_u8 units[3];
	lft_buf b = lft_builder();
	uint32_t type;

	lft_msb_put(&v, 0, 4);
	lft_msb_put(&v, 1, 1);
	lft_msb_put(&v, 1, 1);
	lft_msb_put(&v, 0, 6);
	lft_msb_put(&v, 0, 3);
	lft_msb_put(&v, 1, 1);
	lft_msb_put(&v, 0xFFFF, 16);
	hevc_profile_tier_level(&v);
	lft_msb_put(&v, 1, 1);
	lft_msb_ue(&v, 4);
	lft_msb_ue(&v, 2);
	lft_msb_ue(&v, 0);
	lft_msb_put(&v, 0, 6);
	lft_msb_ue(&v, 0);
	lft_msb_put(&v, 0, 1);
	lft_msb_put(&v, 0, 1);
	lft_msb_trailing(&v);

	lft_msb_put(&s, 0, 4);
	lft_msb_put(&s, 0, 3);
	lft_msb_put(&s, 1, 1);
	hevc_profile_tier_level(&s);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 1);
	lft_msb_ue(&s, 1280);
	lft_msb_ue(&s, 720);
	lft_msb_put(&s, 0, 1);
	lft_msb_ue(&s, 2);
	lft_msb_ue(&s, 2);
	lft_msb_ue(&s, 4);
	lft_msb_put(&s, 1, 1);
	lft_msb_ue(&s, 4);
	lft_msb_ue(&s, 2);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 3);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 3);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 0);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_ue(&s, 0);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_trailing(&s);

	lft_msb_ue(&p, 0);
	lft_msb_ue(&p, 0);
	lft_msb_put(&p, 0, 1);
	lft_msb_put(&p, 0, 1);
	lft_msb_put(&p, 0, 3);
	lft_msb_put(&p, 0, 1);
	lft_msb_put(&p, 0, 1);
	lft_msb_ue(&p, 0);
	lft_msb_ue(&p, 0);
	lft_msb_ue(&p, 0);
	lft_msb_put(&p, 0, 1);
	lft_msb_put(&p, 0, 1);
	lft_msb_put(&p, 0, 1);
	lft_msb_ue(&p, 0);
	lft_msb_ue(&p, 0);
	lft_msb_put(&p, 0, 10);
	lft_msb_ue(&p, 0);
	lft_msb_put(&p, 0, 1);
	lft_msb_put(&p, 0, 1);
	lft_msb_trailing(&p);

	units[0] = nal_unit(lft_u8s(2, 0x40, 0x01), lft_msb_view(&v));
	units[1] = nal_unit(lft_u8s(2, 0x42, 0x01), lft_msb_view(&s));
	units[2] = nal_unit(lft_u8s(2, 0x44, 0x01), lft_msb_view(&p));

	lft_put(&b, lft_cat(6, lft_u8s(2, 1, 0x02), lft_be32(0x20000000), lft_u8s(1, 0x90), lft_zeros(5), lft_u8s(1, 93),
	                    lft_cat(4, lft_be16(0xF000), lft_u8s(4, 0xFC, 0xFD, 0xFA, 0xFA), lft_be16(0),
	                            lft_u8s(2, 0x0F, 3))));
	for (type = 32; type <= 34; ++type)
	{
		const dd_view_u8 unit = units[type - 32];
		lft_put(&b, lft_cat(4, lft_u8s(1, (int)(0x80 | type)), lft_be16(1), lft_be16((uint32_t)unit.len), unit));
	}
	return lft_buf_view(&b);
}

/* Main profile, 1280 x 720, 4:2:0 at 8 bits, BT.709: the av1C fields, then the sequence header OBU. */
static dd_view_u8 av1_config(void)
{
	static const uint32_t fields[][2] = {{0, 3}, {0, 1},  {0, 1},  {0, 1},     {0, 1},    {0, 5}, {0, 12}, {8, 5},
	                                     {0, 1}, {10, 4}, {10, 4}, {1279, 11}, {719, 11}, {0, 1}, {0, 1},  {0, 1},
	                                     {0, 1}, {0, 1},  {0, 1},  {0, 1},     {0, 1},    {1, 1}, {0, 1},  {0, 1},
	                                     {1, 1}, {1, 1},  {6, 3},  {0, 1},     {1, 1},    {1, 1}, {0, 1},  {0, 1},
	                                     {1, 1}, {1, 8},  {1, 8},  {1, 8},     {0, 1},    {0, 2}, {0, 1},  {0, 1}};
	lft_msb s = lft_msb_begin();
	size_t i;

	for (i = 0; i < sizeof fields / sizeof fields[0]; ++i)
	{
		lft_msb_put(&s, fields[i][0], fields[i][1]);
	}
	lft_msb_trailing(&s);
	return lft_cat(2, lft_u8s(6, 0x81, 0x08, 0x0C, 0x00, 0x0A, (int)s.b.len), lft_msb_view(&s));
}

/* An AudioSpecificConfig: AAC LC at 48 kHz, one channel. */
static dd_view_u8 aac_config(void)
{
	return lft_u8s(2, 0x11, 0x88);
}

static dd_view_u8 avc_sequence_header(void)
{
	return flv_tag(9, 0, lft_cat(2, lft_u8s(5, 0x17, 0, 0, 0, 0), avc_config()));
}

static dd_view_u8 avc_frame(uint32_t timestamp)
{
	return flv_tag(9, timestamp, lft_cat(3, lft_u8s(5, 0x27, 1, 0, 0, 0), lft_be32(4), lft_fill(4, 0x41)));
}

static dd_view_u8 aac_sequence_header(void)
{
	return flv_tag(8, 0, lft_cat(2, lft_u8s(2, 0xAF, 0), aac_config()));
}

static dd_view_u8 aac_frame(uint32_t timestamp)
{
	return flv_tag(8, timestamp, lft_cat(2, lft_u8s(2, 0xAF, 1), lft_fill(20, 0x21)));
}

/* An enhanced RTMP video tag: a key frame of the packet type given, its FourCC, and its body. */
static dd_view_u8 enhanced_video(uint32_t packet_type, const char* fourcc, dd_view_u8 body, uint32_t timestamp)
{
	return flv_tag(9, timestamp, lft_cat(3, lft_u8s(1, (int)(0x80 | 0x10 | packet_type)), lft_lit(fourcc, 4), body));
}

/* A Sorenson Spark picture header, its size a standard one or stated in 8 or 16 bits a side. */
static dd_view_u8 sorenson_frame_of(uint32_t size_code, uint32_t width, uint32_t height)
{
	lft_msb s = lft_msb_begin();
	lft_msb_put(&s, 1, 17);
	lft_msb_put(&s, 0, 5);
	lft_msb_put(&s, 0, 8);
	lft_msb_put(&s, size_code, 3);
	if (size_code == 0)
	{
		lft_msb_put(&s, width, 8);
		lft_msb_put(&s, height, 8);
	}
	if (size_code == 1)
	{
		lft_msb_put(&s, width, 16);
		lft_msb_put(&s, height, 16);
	}
	lft_msb_put(&s, 0, 16);
	return lft_cat(2, lft_u8s(1, 0x12), lft_msb_view(&s));
}

static dd_view_u8 sorenson_frame(uint32_t size_code)
{
	return sorenson_frame_of(size_code, 0, 0);
}

/* A VP6 key frame's first bytes: 40 x 23 macroblocks. */
static dd_view_u8 vp6_frame(void)
{
	return lft_u8s(8, 0x28, 0x36, 23, 40, 23, 40, 0, 0);
}

typedef struct flv_parts
{
	bool metadata;
	bool duration;
	bool xmp;
	uint32_t frames;
} flv_parts;

static flv_parts flv_default(void)
{
	flv_parts p;
	p.metadata = true;
	p.duration = true;
	p.xmp = false;
	p.frames = 10;
	return p;
}

static const char flv_packet[] = "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF/></x:xmpmeta>";

/* AVC and AAC with onMetaData, as encoders write them: the sequence headers at time zero, then frames 40 ms apart. */
static dd_view_u8 avc_aac_file(flv_parts p)
{
	lft_buf b = lft_builder();
	uint32_t i;

	lft_put(&b, flv_header(5));
	if (p.metadata)
	{
		amf_property meta[12];
		size_t n = 0;
		if (p.duration)
		{
			meta[n++] = amf_of("duration", amf_number(12.5));
		}
		meta[n++] = amf_of("width", amf_number(1920));
		meta[n++] = amf_of("height", amf_number(1088));
		meta[n++] = amf_of("framerate", amf_number(29.97));
		meta[n++] = amf_of("videocodecid", amf_number(7));
		meta[n++] = amf_of("videodatarate", amf_number(2500));
		meta[n++] = amf_of("audiocodecid", amf_number(10));
		meta[n++] = amf_of("audiodatarate", amf_number(128));
		meta[n++] = amf_of("audiosamplerate", amf_number(44100));
		meta[n++] = amf_of("stereo", amf_boolean(true));
		meta[n++] = amf_of("encoder", amf_string("Lavf62.12.102"));
		meta[n++] = amf_of("filesize", amf_number(123456));
		lft_put(&b, script_tag("onMetaData", amf_ecma_array(meta, n)));
	}
	if (p.xmp)
	{
		const amf_property live = amf_of("liveXML", amf_string(flv_packet));
		lft_put(&b, script_tag("onXMPData", amf_ecma_array(&live, 1)));
	}
	lft_put(&b, avc_sequence_header());
	lft_put(&b, aac_sequence_header());
	for (i = 0; i < p.frames; ++i)
	{
		lft_put(&b, avc_frame(40 * i));
		lft_put(&b, aac_frame(40 * i + 20));
	}
	return lft_buf_view(&b);
}

/* Where each tag of an FLV starts and ends, and its back pointer. */
static boundary_list flv_boundaries(dd_view_u8 file)
{
	boundary_list out;
	size_t pos = 13;

	out.count = 0;
	boundary_add(&out, 9);
	boundary_add(&out, 13);
	while (file.len - pos >= 15)
	{
		const size_t size = (size_t)file.p[pos + 1] << 16 | (size_t)file.p[pos + 2] << 8 | file.p[pos + 3];
		if (file.len - pos < 15 + size)
		{
			break;
		}
		pos += 15 + size;
		boundary_add(&out, pos - 4);
		boundary_add(&out, pos);
	}
	return out;
}

/* The first stream of the kind, or null when the scan found none. */
static const lf_media_stream* stream_of(const lf_media_scan_result* s, uint32_t kind)
{
	const lf_media_stream_list streams = lf_media_scan_streams(s);
	size_t i;
	for (i = 0; i < streams.len; ++i)
	{
		if (streams.p[i].kind == kind)
		{
			return &streams.p[i];
		}
	}
	return NULL;
}

/* ---- FLV tests
   -------------------------------------------------------------------------------------------------------- */

static void media_flv_reads_avc_and_aac_with_onmetadata(dd_test* t)
{
	static const char* const expected[] = {"duration",        "12.5",
	                                       "width",           "1920",
	                                       "height",          "1088",
	                                       "framerate",       "29.97",
	                                       "videocodecid",    "7",
	                                       "videodatarate",   "2500",
	                                       "audiocodecid",    "10",
	                                       "audiodatarate",   "128",
	                                       "audiosamplerate", "44100",
	                                       "stereo",          "true",
	                                       "encoder",         "Lavf62.12.102",
	                                       "filesize",        "123456"};
	uint8_t name[LF_PICTURE_NAME_MAX];
	const lf_media_scan_result* s;
	const lf_media_stream* v;
	const lf_media_stream* a;

	lft_begin(t);
	s = scan(t, avc_aac_file(flv_default()));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_FLV, s->format);
	DD_EXPECT_STR(t, "FLV", text_at(s, s->brand));
	DD_EXPECT(t, near(s->duration, 12.5));
	DD_EXPECT_EQ_U64(t, 2, lf_media_scan_streams(s).len);

	/* Both have FFmpeg's id: the track, which a file without enhanced RTMP's tracks has as 0. */
	v = stream_of(s, LF_MEDIA_STREAM_KIND_VIDEO);
	DD_EXPECT(t, v != NULL);
	if (v != NULL)
	{
		DD_EXPECT_EQ_U64(t, 0, v->id);
		DD_EXPECT_STR(t, "h264", text_at(s, v->codec));
		DD_EXPECT_STR(t, "7", text_at(s, v->codec_tag));
		/* onMetaData's frame rate is the container's; its rate is in kilobits of 1024, as FFmpeg reads it. */
		DD_EXPECT(t, near(v->video.frame_rate, 29.97));
		DD_EXPECT_EQ_U64(t, 2500u * 1024, v->bit_rate);
		/* The sequence parameter set's size, cropped, before onMetaData's. */
		DD_EXPECT_EQ_U64(t, 1920, v->video.width);
		DD_EXPECT_EQ_U64(t, 1080, v->video.height);
		DD_EXPECT_STR(t, "High", text_at(s, v->video.profile));
		DD_EXPECT_STR(t, "yuv420", pixel_format_of(&v->video, name, sizeof name));
	}

	a = stream_of(s, LF_MEDIA_STREAM_KIND_AUDIO);
	DD_EXPECT(t, a != NULL);
	if (a != NULL)
	{
		DD_EXPECT_EQ_U64(t, 0, a->id);
		DD_EXPECT_STR(t, "aac", text_at(s, a->codec));
		DD_EXPECT_STR(t, "10", text_at(s, a->codec_tag));
		DD_EXPECT_EQ_U64(t, 128u * 1024, a->bit_rate);
		/* The AudioSpecificConfig's, not the flags' 44.1 kHz stereo that AAC always states. */
		DD_EXPECT_EQ_U64(t, 48000, a->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 1, a->audio.channels);
		DD_EXPECT_STR(t, "LC", text_at(s, a->audio.profile));
	}
	DD_EXPECT(t, s->complete != 0);

	check_tags(t, s, lf_media_scan_tags(s), expected, 12);
	DD_EXPECT_STR(t, "Lavf62.12.102", text_at(s, s->properties.encoder));
	DD_EXPECT_EQ_U64(t, 0, s->xmp.len);
	lft_end(t);
}

static void media_flv_reads_onmetadata_values_of_every_amf_type(dd_test* t)
{
	static const char* const expected[] = {"integer",      "42",
	                                       "fraction",     "-0.25",
	                                       "large",        "1e+21",
	                                       "flag",         "false",
	                                       "title",        "A title",
	                                       "comment",      "A long string",
	                                       "latin",        "caf\xC3\xA9",
	                                       "creationdate", "Mon Mar 14 10:00:00 2011",
	                                       "lastmodified", "2011-03-13T15:13:49Z",
	                                       "after",        "still read"};
	dd_view_u8 times[2];
	dd_view_u8 positions[2];
	amf_property keyframes[2];
	amf_property language;
	dd_view_u8 track_info;
	dd_view_u8 tag_values[2];
	amf_property meta[15];
	const lf_media_scan_result* s;

	lft_begin(t);
	times[0] = amf_number(0);
	times[1] = amf_number(2);
	positions[0] = amf_number(13);
	positions[1] = amf_number(9000);
	keyframes[0] = amf_of("times", amf_strict_array(times, 2));
	keyframes[1] = amf_of("filepositions", amf_strict_array(positions, 2));
	language = amf_of("language", amf_string("eng"));
	track_info = amf_object(&language, 1);
	tag_values[0] = amf_string("one");
	tag_values[1] = amf_string("two");

	meta[0] = amf_of("integer", amf_number(42));
	meta[1] = amf_of("fraction", amf_number(-0.25));
	meta[2] = amf_of("large", amf_number(1e21));
	meta[3] = amf_of("flag", amf_boolean(false));
	meta[4] = amf_of("title", amf_string(" A title "));
	meta[5] = amf_of("comment", amf_long_string("A long string"));
	meta[6] = amf_of("latin", amf_string("caf\xE9"));
	meta[7] = amf_of("creationdate", amf_string("Mon Mar 14 10:00:00 2011"));
	meta[8] = amf_of("lastmodified", amf_date(1300029229000.0 + 500, 60));
	meta[9] = amf_of("nothing", lft_u8s(1, 5));
	meta[10] = amf_of("undefined", lft_u8s(1, 6));
	meta[11] = amf_of("keyframes", amf_object(keyframes, 2));
	meta[12] = amf_of("trackinfo", amf_strict_array(&track_info, 1));
	meta[13] = amf_of("tags", amf_strict_array(tag_values, 2));
	meta[14] = amf_of("after", amf_string("still read"));

	s = scan(t, lft_cat(4, flv_header(1), script_tag("onMetaData", amf_ecma_array(meta, 15)),
	                    flv_tag(9, 0, sorenson_frame(6)), flv_tag(9, 40, sorenson_frame(6))));
	DD_EXPECT(t, s->success != 0);

	/* Only onMetaData's own values are tags: what nests in its objects and arrays describes the media. */
	check_tags(t, s, lf_media_scan_tags(s), expected, 10);
	DD_EXPECT_STR(t, "A title", text_at(s, s->properties.title));
	lft_end(t);
}

static void media_flv_reads_mp3_audio_and_the_duration_from_the_last_tag_when_onmetadata_has_none(dd_test* t)
{
	amf_property encoder;
	amf_property zero;
	lft_buf b;
	dd_view_u8 frame;
	dd_view_u8 late;
	dd_slice_u8 broken;
	const lf_media_scan_result* s;
	lf_media_stream_list streams;
	uint32_t i;

	lft_begin(t);
	/* MPEG-1 Layer III at 48 kHz, which FLV's flags cannot say: they say 44 kHz. */
	frame = lft_u8s(4, 0xFF, 0xFB, 0x94, 0x64);
	encoder = amf_of("encoder", amf_string("x"));
	zero = amf_of("duration", amf_number(0));

	b = lft_builder();
	lft_put(&b, flv_header(4));
	lft_put(&b, script_tag("onMetaData", amf_ecma_array(&encoder, 1)));
	for (i = 0; i < 40; ++i)
	{
		lft_put(&b, flv_tag(8, i * 24 + (i == 39 ? 1u : 0u), lft_cat(3, lft_u8s(1, 0x2F), frame, lft_zeros(100))));
	}
	/* onMetaData written again at the end, at time zero, is stepped back over. */
	lft_put(&b, script_tag("onMetaData", amf_ecma_array(&zero, 1)));

	s = scan(t, lft_buf_view(&b));
	streams = lf_media_scan_streams(s);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, near(s->duration, 0.937));
	DD_EXPECT_EQ_U64(t, 1, streams.len);
	if (streams.len != 0)
	{
		const lf_media_stream* a = &streams.p[0];
		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, a->kind);
		DD_EXPECT_STR(t, "mp3", text_at(s, a->codec));
		DD_EXPECT_STR(t, "2", text_at(s, a->codec_tag));
		DD_EXPECT_EQ_U64(t, 2, a->audio.channels);
		DD_EXPECT_EQ_U64(t, 48000, a->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 0, a->audio.bits_per_sample);
	}
	DD_EXPECT(t, s->complete != 0);

	/* A timestamp past 24 bits takes its extension byte. */
	late = lft_cat(3, flv_header(4), flv_tag(8, 0, lft_cat(2, lft_u8s(1, 0x2F), frame)),
	               flv_tag(8, 0x01000010, lft_cat(2, lft_u8s(1, 0x2F), frame)));
	DD_EXPECT(t, near(scan(t, late)->duration, 16777.232));

	/* No duration anywhere: a last tag at time zero, or a size field at the end that does not match. */
	DD_EXPECT_NEAR(t, 0.0,
	               scan(t, lft_cat(2, flv_header(4), flv_tag(8, 0, lft_cat(2, lft_u8s(1, 0x2F), frame))))->duration,
	               0.0);
	broken = lft_dup(late);
	if (broken.p != NULL && broken.len != 0)
	{
		broken.p[broken.len - 1] = (uint8_t)(broken.p[broken.len - 1] ^ 1u);
	}
	DD_EXPECT_NEAR(t, 0.0, scan(t, lft_view(broken))->duration, 0.0);
	lft_end(t);
}

typedef struct flash_audio
{
	uint32_t flags;
	const char* codec;
	uint32_t rate;
	uint32_t channels;
	uint32_t bits;
} flash_audio;

static void media_flv_reads_pcm_and_flash_s_other_audio_formats_from_their_flags(dd_test* t)
{
	// clang-format off
	static const flash_audio cases[] = {
		{0x36, "pcm", 11025, 1, 16},     /* little-endian, 11 kHz, 16 bits, mono */
		{0x01, "pcm", 5512, 2, 8},       /* in the writer's byte order, 5.5 kHz, 8 bits, stereo */
		{0x1E, "adpcm_swf", 44100, 1, 0},
		{0x5E, "nellymoser", 8000, 1, 0},
		{0x4F, "nellymoser", 16000, 1, 0},
		{0x6B, "nellymoser", 22050, 2, 0},
		{0x7E, "alaw", 8000, 1, 0},
		{0x8F, "mulaw", 8000, 2, 0},
		{0xB2, "speex", 16000, 1, 0},
		{0xF2, "", 5512, 1, 0},
	};
	// clang-format on
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const dd_view_u8 frame = lft_cat(2, lft_u8s(1, (int)cases[i].flags), lft_zeros(32));
		const lf_media_scan_result* s = scan(t,
		                                     lft_cat(3, flv_header(4), flv_tag(8, 0, frame), flv_tag(8, 1000, frame)));
		const lf_media_stream_list streams = lf_media_scan_streams(s);
		char tag[16];

		DD_EXPECT(t, s->success != 0);
		DD_EXPECT_EQ_U64(t, 1, streams.len);
		if (streams.len != 0)
		{
			const lf_audio_format* a = &streams.p[0].audio;
			(void)snprintf(tag, sizeof tag, "%" PRIu32, (uint32_t)(cases[i].flags >> 4));
			DD_EXPECT_STR(t, cases[i].codec, text_at(s, streams.p[0].codec));
			DD_EXPECT_STR(t, tag, text_at(s, streams.p[0].codec_tag));
			DD_EXPECT_EQ_U64(t, cases[i].rate, a->sample_rate);
			DD_EXPECT_EQ_U64(t, cases[i].channels, a->channels);
			DD_EXPECT_EQ_U64(t, cases[i].bits, a->bits_per_sample);
			DD_EXPECT(t, near(s->duration, 1.0));
			DD_EXPECT(t, (s->complete != 0) == (cases[i].codec[0] != 0));
		}
		dd_arena_restore(lft_arena(), mark);
	}
	lft_end(t);
}

/* A file of onMetaData, the sequence start given, and an HEVC frame after it. */
static const lf_media_scan_result* enhanced_with(dd_test* t, dd_view_u8 sequence_start)
{
	amf_property meta[3];
	meta[0] = amf_of("duration", amf_number(2));
	meta[1] = amf_of("width", amf_number(640));
	meta[2] = amf_of("height", amf_number(360));
	return scan(t, lft_cat(4, flv_header(1), script_tag("onMetaData", amf_ecma_array(meta, 3)), sequence_start,
	                       enhanced_video(1, "hvc1", lft_zeros(8), 40)));
}

static void media_flv_reads_enhanced_rtmp_s_hevc_av1_and_vp9(dd_test* t)
{
	uint8_t name[LF_PICTURE_NAME_MAX];
	const lf_media_scan_result* hevc;
	const lf_media_scan_result* av1;
	const lf_media_scan_result* vp9;
	const lf_media_scan_result* tracked;
	lf_media_stream_list hevc_streams;
	lf_media_stream_list av1_streams;
	lf_media_stream_list vp9_streams;
	lf_media_stream_list tracked_streams;

	lft_begin(t);
	hevc = enhanced_with(t, enhanced_video(0, "hvc1", hevc_config(), 0));
	hevc_streams = lf_media_scan_streams(hevc);
	DD_EXPECT(t, hevc->success != 0 && hevc_streams.len == 1);
	if (hevc_streams.len != 0)
	{
		const lf_media_stream* v = &hevc_streams.p[0];
		DD_EXPECT_STR(t, "hevc", text_at(hevc, v->codec));
		DD_EXPECT_STR(t, "hvc1", text_at(hevc, v->codec_tag));
		DD_EXPECT_EQ_U64(t, 0, v->id);
		DD_EXPECT_EQ_U64(t, 1280, v->video.width);
		DD_EXPECT_EQ_U64(t, 720, v->video.height);
		DD_EXPECT_STR(t, "yuv420 10bit", pixel_format_of(&v->video, name, sizeof name));
		DD_EXPECT_STR(t, "Main 10", text_at(hevc, v->video.profile));
	}

	av1 = enhanced_with(t, enhanced_video(0, "av01", av1_config(), 0));
	av1_streams = lf_media_scan_streams(av1);
	DD_EXPECT(t, av1->success != 0 && av1_streams.len == 1);
	if (av1_streams.len != 0)
	{
		const lf_media_stream* v = &av1_streams.p[0];
		DD_EXPECT_STR(t, "av1", text_at(av1, v->codec));
		DD_EXPECT_STR(t, "av01", text_at(av1, v->codec_tag));
		DD_EXPECT_EQ_U64(t, 1280, v->video.width);
		DD_EXPECT_EQ_U64(t, 720, v->video.height);
		DD_EXPECT_EQ_U64(t, 1, v->video.color_primaries);
		DD_EXPECT_STR(t, "yuv420", pixel_format_of(&v->video, name, sizeof name));
	}

	/* The vpcC box's payload, its version and flags first; the size is onMetaData's. */
	vp9 = enhanced_with(t, enhanced_video(0, "vp09", lft_u8s(12, 1, 0, 0, 0, 2, 31, 0xA2, 9, 16, 9, 0, 0), 0));
	vp9_streams = lf_media_scan_streams(vp9);
	DD_EXPECT(t, vp9->success != 0 && vp9_streams.len == 1);
	if (vp9_streams.len != 0)
	{
		const lf_media_stream* v = &vp9_streams.p[0];
		DD_EXPECT_STR(t, "vp9", text_at(vp9, v->codec));
		DD_EXPECT_EQ_U64(t, 640, v->video.width);
		DD_EXPECT_EQ_U64(t, 360, v->video.height);
		DD_EXPECT_STR(t, "yuv420 10bit", pixel_format_of(&v->video, name, sizeof name));
		DD_EXPECT_STR(t, "PQ", lf_video_format_hdr_transfer(&v->video));
	}

	/* AVC through enhanced RTMP, in a multitrack tag naming track 2, with ModEx data before it. */
	tracked = scan(t, lft_cat(2, flv_header(1),
	                          flv_tag(9, 0,
	                                  lft_cat(4, lft_u8s(7, 0x80 | 0x10 | 7, 2, 0, 0, 0, 0x06, 0x00), lft_str("avc1"),
	                                          lft_u8s(1, 2), avc_config()))));
	tracked_streams = lf_media_scan_streams(tracked);
	DD_EXPECT(t, tracked->success != 0 && tracked_streams.len == 1);
	if (tracked_streams.len != 0)
	{
		DD_EXPECT_STR(t, "h264", text_at(tracked, tracked_streams.p[0].codec));
		DD_EXPECT_EQ_U64(t, 2, tracked_streams.p[0].id);
		DD_EXPECT_EQ_U64(t, 1080, tracked_streams.p[0].video.height);
	}
	lft_end(t);
}

static void media_flv_reads_enhanced_rtmp_s_audio(dd_test* t)
{
	dd_view_u8 opus_head;
	const lf_media_scan_result* opus;
	const lf_media_scan_result* aac;
	lf_media_stream_list opus_streams;
	lf_media_stream_list aac_streams;

	lft_begin(t);
	opus_head = lft_cat(6, lft_str("OpusHead"), lft_u8s(2, 1, 2), lft_le16(312), lft_le32(44100), lft_le16(0),
	                    lft_u8s(1, 0));
	opus = scan(t, lft_cat(3, flv_header(4), flv_tag(8, 0, lft_cat(3, lft_u8s(1, 0x90), lft_str("Opus"), opus_head)),
	                       flv_tag(8, 20, lft_cat(3, lft_u8s(1, 0x91), lft_str("Opus"), lft_zeros(10)))));
	opus_streams = lf_media_scan_streams(opus);
	DD_EXPECT(t, opus->success != 0 && opus_streams.len == 1);
	if (opus_streams.len != 0)
	{
		DD_EXPECT_STR(t, "opus", text_at(opus, opus_streams.p[0].codec));
		DD_EXPECT_STR(t, "Opus", text_at(opus, opus_streams.p[0].codec_tag));
		DD_EXPECT_EQ_U64(t, 48000, opus_streams.p[0].audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, opus_streams.p[0].audio.channels);
	}

	/* AAC in a multitrack tag naming track 1. */
	aac = scan(t, lft_cat(2, flv_header(4),
	                      flv_tag(8, 0,
	                              lft_cat(4, lft_u8s(2, 0x95, 0x00), lft_str("mp4a"), lft_u8s(1, 1), aac_config()))));
	aac_streams = lf_media_scan_streams(aac);
	DD_EXPECT(t, aac->success != 0 && aac_streams.len == 1);
	if (aac_streams.len != 0)
	{
		DD_EXPECT_STR(t, "aac", text_at(aac, aac_streams.p[0].codec));
		DD_EXPECT_EQ_U64(t, 1, aac_streams.p[0].id);
		DD_EXPECT_EQ_U64(t, 48000, aac_streams.p[0].audio.sample_rate);
	}
	lft_end(t);
}

typedef struct flash_video
{
	dd_view_u8 data;
	const char* codec;
	uint32_t width;
	uint32_t height;
	bool alpha;
} flash_video;

static flash_video flash_video_of(dd_view_u8 data, const char* codec, uint32_t width, uint32_t height, bool alpha)
{
	flash_video c;
	c.data = data;
	c.codec = codec;
	c.width = width;
	c.height = height;
	c.alpha = alpha;
	return c;
}

static void media_flv_reads_the_picture_size_of_flash_s_own_video_codecs(dd_test* t)
{
	flash_video cases[7];
	const lf_media_scan_result* command;
	lf_media_stream_list command_streams;
	size_t i;

	lft_begin(t);
	cases[0] = flash_video_of(sorenson_frame(6), "flv1", 160, 120, false);
	cases[1] = flash_video_of(sorenson_frame_of(0, 200, 150), "flv1", 200, 150, false);
	cases[2] = flash_video_of(sorenson_frame_of(1, 1000, 600), "flv1", 1000, 600, false);
	cases[3] = flash_video_of(lft_cat(2, lft_u8s(5, 0x13, 0x33, 0x20, 0x32, 0x58), lft_zeros(8)), "flashsv", 800, 600,
	                          false);
	cases[4] = flash_video_of(lft_cat(2, lft_u8s(5, 0x16, 0x33, 0x20, 0x32, 0x58), lft_zeros(8)), "flashsv2", 800, 600,
	                          false);
	/* The adjustment byte takes 8 rows off the bottom of 23 macroblocks. */
	cases[5] = flash_video_of(lft_cat(2, lft_u8s(2, 0x14, 0x08), vp6_frame()), "vp6f", 640, 360, false);
	cases[6] = flash_video_of(lft_cat(2, lft_u8s(5, 0x15, 0x08, 0, 0, 16), vp6_frame()), "vp6a", 640, 360, true);

	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const lf_media_scan_result* s = scan(t, lft_cat(3, flv_header(1), flv_tag(9, 0, cases[i].data),
		                                                flv_tag(9, 500, cases[i].data)));
		const lf_media_stream_list streams = lf_media_scan_streams(s);

		DD_EXPECT(t, s->success != 0);
		DD_EXPECT_EQ_U64(t, 1, streams.len);
		if (streams.len != 0)
		{
			const lf_media_stream* v = &streams.p[0];
			DD_EXPECT_STR(t, cases[i].codec, text_at(s, v->codec));
			DD_EXPECT_EQ_U64(t, cases[i].width, v->video.width);
			DD_EXPECT_EQ_U64(t, cases[i].height, v->video.height);
			DD_EXPECT(t, (v->video.alpha != 0) == cases[i].alpha);
			DD_EXPECT(t, near(s->duration, 0.5));
			DD_EXPECT(t, s->complete != 0);
		}
		dd_arena_restore(lft_arena(), mark);
	}

	/* A command frame holds no picture, and is not the stream's first tag. */
	command = scan(t, lft_cat(3, flv_header(1), flv_tag(9, 0, lft_u8s(2, 0x52, 0)), flv_tag(9, 40, sorenson_frame(5))));
	command_streams = lf_media_scan_streams(command);
	DD_EXPECT(t, command_streams.len == 1 && command_streams.p[0].video.width == 320);
	lft_end(t);
}

static void media_flv_trusts_the_tags_it_sees_over_the_header_s_flags(dd_test* t)
{
	const lf_media_scan_result* v;
	const lf_media_scan_result* b;
	const lf_media_scan_result* empty;
	lf_media_stream_list v_streams;
	lf_media_stream_list b_streams;

	lft_begin(t);
	/* The header says audio and video; only video follows. */
	v = scan(t, lft_cat(3, flv_header(5), flv_tag(9, 0, sorenson_frame(6)), flv_tag(9, 40, sorenson_frame(6))));
	v_streams = lf_media_scan_streams(v);
	DD_EXPECT(t, v->success != 0);
	DD_EXPECT(t, v_streams.len == 1 && v_streams.p[0].kind == LF_MEDIA_STREAM_KIND_VIDEO);

	/* The header says video only; audio comes first. */
	b = scan(t, lft_cat(3, flv_header(1), flv_tag(8, 0, lft_cat(2, lft_u8s(1, 0x36), lft_zeros(8))),
	                    flv_tag(9, 0, sorenson_frame(6))));
	b_streams = lf_media_scan_streams(b);
	DD_EXPECT(t, b->success != 0);
	DD_EXPECT(t, b_streams.len == 2 && b_streams.p[0].kind == LF_MEDIA_STREAM_KIND_AUDIO &&
	                 b_streams.p[1].kind == LF_MEDIA_STREAM_KIND_VIDEO);

	/* No tags at all is a file with nothing to play. */
	empty = scan(t, lft_cat(2, flv_header(5), lft_zeros(4)));
	DD_EXPECT(t, empty->success != 0);
	DD_EXPECT_EQ_U64(t, 0, lf_media_scan_streams(empty).len);
	DD_EXPECT(t, empty->complete == 0);
	lft_end(t);
}

static void media_flv_takes_its_packet_from_onxmpdata(dd_test* t)
{
	flv_parts parts;
	dd_view_u8 file;
	amf_property live;
	dd_view_u8 late;
	const lf_media_scan_result* s;
	const lf_media_scan_result* l;

	lft_begin(t);
	parts = flv_default();
	parts.xmp = true;
	file = avc_aac_file(parts);
	s = scan(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, flv_packet, text_at(s, s->xmp));
	DD_EXPECT(t, dd_string_eq(packet_of(t, file), text_at(s, s->xmp)));
	/* Its packet is not a tag. */
	DD_EXPECT_EQ_U64(t, 0, tag_value(s, "liveXML").len);

	/* One past time zero is not where the writer looks, and so not the packet. */
	live = amf_of("liveXML", amf_string(flv_packet));
	late = lft_cat(3, flv_header(1), flv_tag(9, 0, sorenson_frame(6)),
	               script_tag_at("onXMPData", amf_ecma_array(&live, 1), 40));
	l = scan(t, late);
	DD_EXPECT(t, l->success != 0);
	DD_EXPECT_EQ_U64(t, 0, l->xmp.len);
	DD_EXPECT_EQ_U64(t, 0, packet_of(t, late).len);
	lft_end(t);
}

static void media_flv_scans_without_its_packet_when_reading_it_runs_out_of_memory(dd_test* t)
{
	dd_view_u8 packet;
	amf_property live;
	dd_view_u8 file;
	const lf_media_scan_result* whole;
	const lf_media_scan_result* s;
	dd_arena arena;

	lft_begin(t);
	packet = lft_cat(3, lft_str("<x:xmpmeta xmlns:x='adobe:ns:meta/'>"), lft_fill(60000, 'p'), lft_str("</x:xmpmeta>"));
	live = amf_of("liveXML", amf_text(dd_string_of_bytes(packet)));
	file = lft_cat(3, flv_header(1), script_tag("onXMPData", amf_ecma_array(&live, 1)),
	               flv_tag(9, 0, sorenson_frame(6)));

	whole = scan(t, file);
	DD_EXPECT(t, whole->success != 0);
	DD_EXPECT_BYTES(t, packet, dd_block_bytes(&whole->block, whole->xmp));

	/* The window takes 64 KB of the arena and the packet's copy needs 60 KB more, which is refused. The packet is
	   dropped and the scan succeeds without it. */
	arena = fixed_arena(64 * 1024 + 32 * 1024);
	s = scan_reader(t, lft_reader(file), &arena);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 0, s->xmp.len);
	DD_EXPECT_EQ_U64(t, 1, lf_media_scan_streams(s).len);
	lft_end(t);
}

static void media_flv_reports_its_structure(dd_test* t)
{
	static const char* const expected[] = {"Header (3)",  "Version",  "Streams declared",
	                                       "Header size", "Tags (4)", "onMetaData",
	                                       "onXMPData",   "Video",    "Audio"};
	flv_parts parts;
	const lf_media_scan_result* s;

	lft_begin(t);
	parts = flv_default();
	parts.xmp = true;
	s = scan_of(t, avc_aac_file(parts), LF_SCAN_INTENT_INSPECT);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, row_keys_are(s, expected, sizeof expected / sizeof expected[0]));
	DD_EXPECT_STR(t, "audio, video", row_value(s, "Streams declared"));
	DD_EXPECT_EQ_U64(t, 0, lf_media_scan_structure(scan(t, avc_aac_file(flv_default()))).len);
	lft_end(t);
}

static void media_flv_survives_files_cut_short(dd_test* t)
{
	flv_parts parts;
	dd_view_u8 file;
	boundary_list boundaries;

	lft_begin(t);
	parts = flv_default();
	parts.xmp = true;
	file = avc_aac_file(parts);
	DD_EXPECT(t, scan(t, file)->success != 0);
	boundaries = flv_boundaries(file);
	check_cuts(t, file, boundaries.at, boundaries.count);
	lft_end(t);
}

static void media_flv_survives_damaged_sizes_and_counts(dd_test* t)
{
	flv_parts parts;
	dd_view_u8 file;
	dd_view_u8 timeless;

	lft_begin(t);
	parts = flv_default();
	parts.xmp = true;
	parts.frames = 2;
	file = avc_aac_file(parts);
	check_damage(t, file, 0, file.len);

	/* Without onMetaData's duration the scan reads the end of the file too. */
	parts = flv_default();
	parts.duration = false;
	parts.frames = 2;
	timeless = avc_aac_file(parts);
	check_damage(t, timeless, timeless.len - 40, timeless.len);
	lft_end(t);
}

static void media_flv_reads_a_large_file_in_a_few_blocks(dd_test* t)
{
	flv_parts parts;
	lft_counting_file stream;
	lft_counting_file one;
	lft_buf video_only;
	const lf_media_scan_result* s;
	const lf_media_scan_result* v;
	uint32_t i;

	lft_begin(t);
	/* Both streams are known from the first tags: the rest is not read. */
	parts = flv_default();
	parts.frames = 20000;
	lft_counting_file_init(&stream, avc_aac_file(parts));
	s = scan_reader(t, &stream.reader, lft_scratch());
	DD_EXPECT(t, s->success != 0 && lf_media_scan_streams(s).len == 2);
	DD_EXPECT_EQ_U64(t, 1, stream.reads);

	/* A file with one stream is read as far as the bound, and then at its end for the duration. */
	video_only = lft_builder();
	lft_put(&video_only, flv_header(1));
	for (i = 0; i < 20000; ++i)
	{
		lft_put(&video_only, flv_tag(9, i * 40, sorenson_frame(6)));
	}
	lft_counting_file_init(&one, lft_buf_view(&video_only));
	v = scan_reader(t, &one.reader, lft_scratch());
	DD_EXPECT(t, v->success != 0 && lf_media_scan_streams(v).len == 1);
	DD_EXPECT(t, near(v->duration, 19999 * 0.04));
	DD_EXPECT(t, one.reads <= 6);
	DD_EXPECT(t, one.returned < video_only.len / 2);
	lft_end(t);
}

static void media_flv_reads_the_packet_its_writer_wrote(dd_test* t)
{
	dd_view_u8 original;
	lf_xmp_meta* meta;
	lf_metadata_update u;
	dd_view_u8 written;
	const lf_media_scan_result* s;

	lft_begin(t);
	original = avc_aac_file(flv_default());
	meta = lft_xmp(t);
	if (meta != NULL)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_XMP, str("Rating"), str("2"), 0);
	}
	memset(&u, 0, sizeof u);
	u.xmp = meta;
	written = rewritten(t, original, &u);

	s = scan(t, written);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, s->xmp.len != 0);
	DD_EXPECT(t, dd_string_eq(packet_of(t, written), text_at(s, s->xmp)));
	DD_EXPECT_EQ_U64(t, 2, lf_media_scan_streams(s).len);
	DD_EXPECT(t, near(s->duration, 12.5));
	DD_EXPECT_EQ_U64(t, lf_media_scan_tags(scan(t, original)).len, lf_media_scan_tags(s).len);
	lft_end(t);
}

/* ---- What the ASF writer keeps outside the packet
   -------------------------------------------------------------------- */

static void asf_reads_back_the_edits_it_keeps_outside_the_packet(dd_test* t)
{
	lft_begin(t);
	/* The Content Description keeps the title, the artist as its author, the copyright and the comment as its
	   description, where Windows, FFmpeg and the taggers that write WMA read them; Windows' descriptors the keywords
	   and rating; the File Properties the creation date. The description stays in the packet. */
	lft_check_round_trip(t, "asf", wma_file(NULL, 0),
	                     LFT_FIELD_ARTIST | LFT_FIELD_COMMENT | LFT_FIELD_COPYRIGHT | LFT_FIELD_KEYWORDS |
	                         LFT_FIELD_RATING | LFT_FIELD_RECORDED | LFT_FIELD_TITLE);
	lft_end(t);
}

static void asf_writes_the_creators_as_its_author_when_an_edit_names_no_artist_and_only_a_comment_as_its_description(
	dd_test* t)
{
	lf_xmp_meta* meta;
	lf_metadata_update u;
	dd_view_u8 written;
	const lf_media_scan_result* s;

	lft_begin(t);
	meta = lft_xmp(t);
	if (meta != NULL)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_XMP, str("Rating"), str("2"), 0);
	}
	memset(&u, 0, sizeof u);
	u.xmp = meta;
	u.legacy.has_creators = true;
	u.legacy.creators = lft_strings(3, "First", "", "Second");
	u.legacy.has_description = true;
	u.legacy.description = str("A new description");
	written = rewritten(t, wma_file(NULL, 0), &u);

	s = scan(t, written);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "First; Second", tag_value(s, "Author"));
	DD_EXPECT_STR(t, "First; Second", text_at(s, s->properties.artist));
	/* What the file held as its comment is not the description's to replace. */
	DD_EXPECT_STR(t, "A description", tag_value(s, "Description"));
	DD_EXPECT_STR(t, "Song", tag_value(s, "Title"));
	lft_end(t);
}

static const dd_test_case media_asf_flv_cases[] = {
	{"media_asf_reads_an_audio_file_s_stream_duration_date_and_tags",
     media_asf_reads_an_audio_file_s_stream_duration_date_and_tags},
	{"media_asf_reads_a_value_of_every_descriptor_type", media_asf_reads_a_value_of_every_descriptor_type},
	{"media_asf_reads_a_video_file_s_streams_frame_rate_names_languages_and_bit_rates",
     media_asf_reads_a_video_file_s_streams_frame_rate_names_languages_and_bit_rates},
	{"media_asf_collects_wm_category_from_the_extended_content_description_and_the_metadata_library",
     media_asf_collects_wm_category_from_the_extended_content_description_and_the_metadata_library},
	{"media_asf_locates_wm_picture_rather_than_reading_it", media_asf_locates_wm_picture_rather_than_reading_it},
	{"media_asf_keeps_a_hidden_stream_declared_in_its_extended_stream_properties",
     media_asf_keeps_a_hidden_stream_declared_in_its_extended_stream_properties},
	{"media_asf_takes_a_stream_s_language_from_its_wm_language_record_when_the_language_list_gives_none",
     media_asf_takes_a_stream_s_language_from_its_wm_language_record_when_the_language_list_gives_none},
	{"media_asf_takes_its_packet_from_the_first_xmp_object_after_the_data",
     media_asf_takes_its_packet_from_the_first_xmp_object_after_the_data},
	{"media_asf_scans_without_its_packet_when_reading_it_runs_out_of_memory",
     media_asf_scans_without_its_packet_when_reading_it_runs_out_of_memory},
	{"media_asf_takes_no_duration_or_date_from_a_broadcast_file",
     media_asf_takes_no_duration_or_date_from_a_broadcast_file},
	{"media_asf_reports_its_structure", media_asf_reports_its_structure},
	{"media_asf_refuses_a_header_it_cannot_read", media_asf_refuses_a_header_it_cannot_read},
	{"media_asf_survives_files_cut_short", media_asf_survives_files_cut_short},
	{"media_asf_survives_damaged_sizes_and_counts", media_asf_survives_damaged_sizes_and_counts},
	{"media_asf_reads_a_large_file_in_a_few_blocks", media_asf_reads_a_large_file_in_a_few_blocks},
	{"media_asf_reads_the_categories_rating_title_and_date_its_writer_wrote",
     media_asf_reads_the_categories_rating_title_and_date_its_writer_wrote},
	{"media_flv_reads_avc_and_aac_with_onmetadata", media_flv_reads_avc_and_aac_with_onmetadata},
	{"media_flv_reads_onmetadata_values_of_every_amf_type", media_flv_reads_onmetadata_values_of_every_amf_type},
	{"media_flv_reads_mp3_audio_and_the_duration_from_the_last_tag_when_onmetadata_has_none",
     media_flv_reads_mp3_audio_and_the_duration_from_the_last_tag_when_onmetadata_has_none},
	{"media_flv_reads_pcm_and_flash_s_other_audio_formats_from_their_flags",
     media_flv_reads_pcm_and_flash_s_other_audio_formats_from_their_flags},
	{"media_flv_reads_enhanced_rtmp_s_hevc_av1_and_vp9", media_flv_reads_enhanced_rtmp_s_hevc_av1_and_vp9},
	{"media_flv_reads_enhanced_rtmp_s_audio", media_flv_reads_enhanced_rtmp_s_audio},
	{"media_flv_reads_the_picture_size_of_flash_s_own_video_codecs",
     media_flv_reads_the_picture_size_of_flash_s_own_video_codecs},
	{"media_flv_trusts_the_tags_it_sees_over_the_header_s_flags",
     media_flv_trusts_the_tags_it_sees_over_the_header_s_flags},
	{"media_flv_takes_its_packet_from_onxmpdata", media_flv_takes_its_packet_from_onxmpdata},
	{"media_flv_scans_without_its_packet_when_reading_it_runs_out_of_memory",
     media_flv_scans_without_its_packet_when_reading_it_runs_out_of_memory},
	{"media_flv_reports_its_structure", media_flv_reports_its_structure},
	{"media_flv_survives_files_cut_short", media_flv_survives_files_cut_short},
	{"media_flv_survives_damaged_sizes_and_counts", media_flv_survives_damaged_sizes_and_counts},
	{"media_flv_reads_a_large_file_in_a_few_blocks", media_flv_reads_a_large_file_in_a_few_blocks},
	{"media_flv_reads_the_packet_its_writer_wrote", media_flv_reads_the_packet_its_writer_wrote},
	{"asf_reads_back_the_edits_it_keeps_outside_the_packet", asf_reads_back_the_edits_it_keeps_outside_the_packet},
	{"asf_writes_the_creators_as_its_author_when_an_edit_names_no_artist_and_only_a_comment_as_its_description",
     asf_writes_the_creators_as_its_author_when_an_edit_names_no_artist_and_only_a_comment_as_its_description},
};

const dd_test_suite lf_media_asf_flv_suite = {"media_asf_flv", media_asf_flv_cases,
                                              sizeof media_asf_flv_cases / sizeof media_asf_flv_cases[0]};
