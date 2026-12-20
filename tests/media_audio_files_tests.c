// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Tests of the MPEG audio, FLAC and Ogg media scans, over files built frame by frame, block by block and page
// by page: what each scan reads of its streams and tags, the durations each container's rules give, what a scan costs
// in reads, and files cut short and damaged.

#include "lf_test_support.h"

#include "media_internal.h"

#include "libfiles/media.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static dd_string str(const char* s)
{
	return dd_string_cstr(s);
}

static const lf_media_scan_result* scan(dd_test* t, dd_view_u8 file)
{
	return lft_media(t, file, LF_SCAN_INTENT_INDEX);
}

static const lf_media_scan_result* inspect(dd_test* t, dd_view_u8 file)
{
	return lft_media(t, file, LF_SCAN_INTENT_INSPECT);
}

static dd_string text_of(const lf_media_scan_result* s, dd_ref r)
{
	return lft_media_text(s, r);
}

/* A scan's result, and what it cost to read: the reads issued and the bytes the reader returned. */
typedef struct reading
{
	const lf_media_scan_result* result;
	uint64_t reads;
	uint64_t bytes;
} reading;

static const lf_media_scan_result no_result = {0};

static reading read_counted(dd_test* t, dd_view_u8 file)
{
	lft_counting_file source;
	dd_pack pack = lft_pack();
	const lf_media_scan_result* out = NULL;
	reading r;

	lft_counting_file_init(&source, file);
	r.result = DD_EXPECT_OK(t, lf_scan_media(&source.reader, NULL, lft_scratch(), &pack, &out, NULL)) ? out
	                                                                                                  : &no_result;
	r.reads = source.reads;
	r.bytes = source.returned;
	return r;
}

static bool close_to(double a, double b)
{
	return lft_near(a, b);
}

static bool has_tag(const lf_media_scan_result* s, dd_string value)
{
	const lf_media_tag_list tags = lf_media_scan_tags(s);
	size_t i;
	for (i = 0; i < tags.len; ++i)
	{
		if (dd_string_eq(text_of(s, tags.p[i].value), value))
		{
			return true;
		}
	}
	return false;
}

/* The value of a structure row of the key; "(none)" when there is none. */
static dd_string row(const lf_media_scan_result* s, const char* key)
{
	const lf_structure_row_list rows = lf_media_scan_structure(s);
	size_t i;
	for (i = 0; i < rows.len; ++i)
	{
		if (dd_string_eq(text_of(s, rows.p[i].key), str(key)))
		{
			return text_of(s, rows.p[i].value);
		}
	}
	return str("(none)");
}

static dd_view_u8 filler(size_t size, uint32_t value)
{
	return lft_fill(size, value);
}

/* What a result holds to, whole or damaged: an error and nothing else, or streams whose durations are numbers no longer
   than the file's. */
static void check_consistent(dd_test* t, const lf_media_scan_result* s)
{
	const lf_media_stream_list streams = lf_media_scan_streams(s);
	const lf_embedded_image_list pictures = lf_media_scan_pictures(s);
	size_t i;

	if (s->success == 0)
	{
		DD_EXPECT(t, text_of(s, s->error.text).len != 0);
		DD_EXPECT_EQ_U64(t, 0, streams.len);
		return;
	}
	DD_EXPECT_EQ_U64(t, 0, text_of(s, s->error.text).len);
	DD_EXPECT(t, isfinite(s->duration) && s->duration >= 0);
	for (i = 0; i < streams.len; ++i)
	{
		DD_EXPECT(t, isfinite(streams.p[i].duration) && streams.p[i].duration >= 0 &&
		                 streams.p[i].duration <= s->duration + 1e-9);
	}
	for (i = 0; i < pictures.len; ++i)
	{
		DD_EXPECT(t, pictures.p[i].location.size == 0 || pictures.p[i].data.len == 0);
	}
}

static void check_length(dd_test* t, dd_view_u8 file, size_t n)
{
	const dd_arena_mark mark = dd_arena_save(lft_arena());
	check_consistent(t, scan(t, lft_cut(file, n)));
	dd_arena_restore(lft_arena(), mark);
}

/* The file cut short at every length near its ends and near each boundary given. */
static void check_cut_short(dd_test* t, dd_view_u8 file, const size_t* boundaries, size_t count)
{
	size_t n;
	size_t i;

	for (n = 0; n < 64 && n < file.len; ++n)
	{
		check_length(t, file, n);
	}
	for (n = file.len > 64 ? file.len - 64 : 0; n <= file.len; ++n)
	{
		check_length(t, file, n);
	}
	for (i = 0; i < count; ++i)
	{
		const size_t b = boundaries[i];
		for (n = b > 16 ? b - 16 : 0; n <= b + 16 && n <= file.len; ++n)
		{
			check_length(t, file, n);
		}
	}
}

/* Each byte in [from, to) set in turn to values that break sizes, flags and signatures. */
static void check_corrupted(dd_test* t, dd_view_u8 file, size_t from, size_t to)
{
	static const uint32_t values[] = {0x00, 0x01, 0x7F, 0x80, 0xFF};
	size_t i;
	size_t v;

	for (i = from; i < to && i < file.len; ++i)
	{
		for (v = 0; v < sizeof values / sizeof values[0]; ++v)
		{
			const dd_arena_mark mark = dd_arena_save(lft_arena());
			check_consistent(t, scan(t, lft_with_byte(file, i, values[v])));
			dd_arena_restore(lft_arena(), mark);
		}
	}
}

static uint32_t crc8(dd_view_u8 data)
{
	uint32_t crc = 0;
	size_t i;
	int k;
	for (i = 0; i < data.len; ++i)
	{
		crc ^= data.p[i];
		for (k = 0; k < 8; ++k)
		{
			crc = ((crc & 0x80) != 0 ? crc << 1 ^ 0x07 : crc << 1) & 0xFF;
		}
	}
	return crc;
}

/* ---- MPEG audio
   ------------------------------------------------------------------------------------------------------- */

/* A frame header without a CRC. version: 3 for MPEG-1, 2 for MPEG-2, 0 for MPEG-2.5; mode 3 is mono. */
static uint32_t mpa_header_of(uint32_t version, uint32_t layer, uint32_t bit_rate_index, uint32_t rate_index,
                              uint32_t mode)
{
	return 0xFFE00000u | version << 19 | (4 - layer) << 17 | 1u << 16 | bit_rate_index << 12 | rate_index << 10 |
	       mode << 6;
}

static uint32_t mpa_header(uint32_t version, uint32_t layer, uint32_t bit_rate_index, uint32_t rate_index)
{
	return mpa_header_of(version, layer, bit_rate_index, rate_index, 1);
}

/* MPEG-1 Layer III at 128 kbit/s and 48 kHz, joint stereo: 384 bytes and 1152 samples a frame. MPEG-2 Layer III at 64
   kbit/s and 24 kHz, mono: 192 bytes and 576 samples a frame. MPEG-1 Layer II at 192 kbit/s and 48 kHz: 576 bytes and
   1152 samples. */
enum
{
	MP3_FRAME = 384,
	LSF_FRAME = 192,
	MP2_FRAME = 576
};

static uint32_t mp3_header(void)
{
	return mpa_header(3, 3, 9, 1);
}

static uint32_t lsf_header(void)
{
	return mpa_header_of(2, 3, 8, 1, 3);
}

static uint32_t mp2_header(void)
{
	return mpa_header(3, 2, 10, 1);
}

static dd_view_u8 frames(uint32_t header, size_t size, size_t count)
{
	lft_buf b = lft_builder();
	size_t i;
	for (i = 0; i < count; ++i)
	{
		lft_put_be32(&b, header);
		lft_put_zeros(&b, size - 4);
	}
	return lft_buf_view(&b);
}

static dd_view_u8 mp3_frames(size_t count)
{
	return frames(mp3_header(), MP3_FRAME, count);
}

/* The first frame of a stream its encoder counted: an Xing or Info header with every field after the side information,
   and a LAME tag with the encoder delay and padding. */
static dd_view_u8 xing_frame_of(uint32_t header, size_t size, size_t side_info, const char* kind, uint32_t count,
                                uint32_t length, const char* encoder, uint32_t delay, uint32_t padding)
{
	lft_buf b = lft_builder();
	uint32_t i;

	lft_put_be32(&b, header);
	lft_put_zeros(&b, side_info);
	lft_put_text(&b, kind);
	lft_put_be32(&b, 0x0F);
	lft_put_be32(&b, count);
	lft_put_be32(&b, length);
	for (i = 0; i < 100; ++i)
	{
		lft_put_u8(&b, i * 255 / 100);
	}
	lft_put_be32(&b, 70);
	lft_put_text(&b, encoder);
	lft_put_zeros(&b, 9 - strlen(encoder));
	lft_put(&b, lft_cat(5, lft_u8s(2, 0x24, 0x6E), lft_be32(0), lft_be16(0), lft_be16(0), lft_u8s(2, 0, 0)));
	lft_put_u8(&b, delay >> 4 & 0xFF);
	lft_put_u8(&b, ((delay & 15) << 4 | padding >> 8) & 0xFF);
	lft_put_u8(&b, padding & 0xFF);
	if (b.len < size)
	{
		lft_put_zeros(&b, size - b.len);
	}
	return lft_buf_view(&b);
}

static dd_view_u8 xing_frame(uint32_t header, size_t size, size_t side_info, const char* kind, uint32_t count,
                             uint32_t length)
{
	return xing_frame_of(header, size, side_info, kind, count, length, "LAME3.100", 576, 1000);
}

static dd_view_u8 vbri_frame(uint32_t header, size_t size, uint32_t count, uint32_t length)
{
	const dd_view_u8 head = lft_cat(8, lft_be32(header), lft_zeros(32), lft_str("VBRI"), lft_be16(1), lft_be16(0x0240),
	                                lft_be16(75), lft_be32(length), lft_be32(count));
	return lft_cat(2, head, lft_zeros(size > head.len ? size - head.len : 0));
}

static dd_view_u8 padded_text(const char* text, size_t size)
{
	const size_t n = strlen(text);
	return lft_cat(2, lft_bytes(text, n < size ? n : size), lft_zeros(n < size ? size - n : 0));
}

static dd_view_u8 id3v1_tag(const char* title, const char* artist)
{
	return lft_cat(7, lft_str("TAG"), padded_text(title, 30), padded_text(artist, 30), lft_zeros(30), lft_str("1999"),
	               lft_zeros(30), lft_u8s(1, 17));
}

/* An APE tag of key and value pairs, the keys at even places and the values after them. */
static dd_view_u8 ape_tag(const char* const* items, size_t pairs)
{
	lft_buf body = lft_builder();
	uint32_t size;
	size_t i;

	for (i = 0; i < pairs; ++i)
	{
		lft_put_le32(&body, (uint32_t)strlen(items[2 * i + 1]));
		lft_put_le32(&body, 0);
		lft_put(&body, lft_cat(2, lft_str(items[2 * i]), lft_zeros(1)));
		lft_put_text(&body, items[2 * i + 1]);
	}
	size = (uint32_t)body.len + 32;
	return lft_cat(4,
	               lft_cat(6, lft_str("APETAGEX"), lft_le32(2000), lft_le32(size), lft_le32((uint32_t)pairs),
	                       lft_le32(0xA0000000u), lft_zeros(8)),
	               lft_buf_view(&body),
	               lft_cat(5, lft_str("APETAGEX"), lft_le32(2000), lft_le32(size), lft_le32((uint32_t)pairs),
	                       lft_le32(0x80000000u)),
	               lft_zeros(8));
}

static dd_view_u8 lyrics3_tag(const char* lyrics)
{
	char digits[24];
	lft_buf b = lft_builder();

	lft_put_text(&b, "LYRICSBEGIN");
	lft_put_text(&b, "LYR");
	(void)snprintf(digits, sizeof digits, "%05" PRIu64, (uint64_t)strlen(lyrics));
	lft_put_text(&b, digits);
	lft_put_text(&b, lyrics);
	(void)snprintf(digits, sizeof digits, "%06" PRIu64, (uint64_t)b.len);
	lft_put_text(&b, digits);
	lft_put_text(&b, "LYRICS200");
	return lft_buf_view(&b);
}

static dd_view_u8 syncsafe(size_t v)
{
	return lft_u8s(4, (int)(v >> 21 & 0x7F), (int)(v >> 14 & 0x7F), (int)(v >> 7 & 0x7F), (int)(v & 0x7F));
}

static dd_view_u8 text_frame(uint32_t version, const char* id, const char* text)
{
	return lft_id3_text_frame(version, id, text);
}

/* Text in an ID3 frame's encoding: 0 Latin-1, 1 UTF-16 with its byte order mark, 3 UTF-8; and the terminator that ends
   a description in it. */
static dd_view_u8 id3_text(uint32_t encoding, const char* ascii)
{
	lft_buf b;
	size_t i;

	if (encoding != 1)
	{
		return lft_str(ascii);
	}
	b = lft_builder();
	lft_put_u8(&b, 0xFF);
	lft_put_u8(&b, 0xFE);
	for (i = 0; ascii[i] != 0; ++i)
	{
		lft_put_u8(&b, (uint8_t)ascii[i]);
		lft_put_u8(&b, 0);
	}
	return lft_buf_view(&b);
}

static dd_view_u8 id3_terminator(uint32_t encoding)
{
	return lft_zeros(encoding == 1 ? 2 : 1);
}

/* A comment: COMM, or COM in ID3v2.2 - its encoding, language and description, then its text. */
static dd_view_u8 comment_frame_in(uint32_t version, const char* language, const char* description, const char* text,
                                   uint32_t encoding)
{
	return lft_id3_frame(version, version == 2 ? "COM" : "COMM",
	                     lft_cat(5, lft_u8s(1, (int)encoding), lft_str(language), id3_text(encoding, description),
	                             id3_terminator(encoding), id3_text(encoding, text)),
	                     0, false);
}

static dd_view_u8 comment_frame(uint32_t version, const char* language, const char* description, const char* text)
{
	return comment_frame_in(version, language, description, text, 0);
}

/* A user-defined text frame: TXXX, or TXX in ID3v2.2. */
static dd_view_u8 user_text_frame(uint32_t version, const char* description, const char* text)
{
	return lft_id3_frame(version, version == 2 ? "TXX" : "TXXX",
	                     lft_cat(4, lft_zeros(1), lft_str(description), lft_zeros(1), lft_str(text)), 0, false);
}

static dd_view_u8 xmp_frame(uint32_t version, const char* packet)
{
	return lft_id3_frame(version, "PRIV", lft_cat(3, lft_str("XMP"), lft_zeros(1), lft_str(packet)), 0, false);
}

static dd_view_u8 id3v2_tag_of(uint32_t version, dd_view_u8 frame_list, size_t padding, bool footer)
{
	const dd_view_u8 body = lft_cat(2, frame_list, lft_zeros(padding));
	return lft_cat(5, lft_str("ID3"), lft_u8s(3, (int)version, 0, footer ? 0x10 : 0), syncsafe(body.len), body,
	               footer ? lft_cat(3, lft_str("3DI"), lft_u8s(3, (int)version, 0, 0x10), syncsafe(body.len))
	                      : lft_zeros(0));
}

static dd_view_u8 id3v2_tag(uint32_t version, dd_view_u8 frame_list)
{
	return id3v2_tag_of(version, frame_list, 0, false);
}

static const lf_media_stream no_stream = {0};

/* The one stream a scan lists, or a blank stream when it lists none. */
static const lf_media_stream* only_stream(dd_test* t, const lf_media_scan_result* s)
{
	const lf_media_stream_list streams = lf_media_scan_streams(s);
	DD_EXPECT_EQ_U64(t, 1, streams.len);
	return streams.len == 0 ? &no_stream : &streams.p[0];
}

/* ---- FLAC
   ------------------------------------------------------------------------------------------------------------- */

static dd_view_u8 streaminfo_of(uint32_t rate, uint32_t channels, uint32_t bits, uint64_t total, uint32_t min_block,
                                uint32_t max_block)
{
	const uint64_t packed = (uint64_t)rate << 44 | (uint64_t)(channels - 1) << 41 | (uint64_t)(bits - 1) << 36 | total;
	return lft_cat(7, lft_be16(min_block), lft_be16(max_block), lft_be24(0), lft_be24(0),
	               lft_be32((uint32_t)(packed >> 32)), lft_be32((uint32_t)packed), lft_zeros(16));
}

static dd_view_u8 streaminfo(uint32_t rate, uint32_t channels, uint32_t bits, uint64_t total)
{
	return streaminfo_of(rate, channels, bits, total, 4096, 4096);
}

static dd_view_u8 vorbis_comment(const char* const* fields, size_t count)
{
	return lft_vorbis_comment_block(fields, count, NULL);
}

static dd_view_u8 one_comment(const char* field)
{
	return vorbis_comment(&field, 1);
}

/* A PICTURE block's body: a front cover, its fields, then the image - whose size it may misstate. */
static dd_view_u8 picture_claiming(const char* mime, dd_string description, dd_view_u8 image, size_t claimed)
{
	return lft_cat(8, lft_be32(3), lft_be32((uint32_t)strlen(mime)), lft_str(mime), lft_be32((uint32_t)description.len),
	               dd_string_bytes(description), lft_cat(4, lft_be32(64), lft_be32(64), lft_be32(24), lft_be32(0)),
	               lft_be32((uint32_t)claimed), image);
}

static dd_view_u8 picture(const char* mime, const char* description, dd_view_u8 image)
{
	return picture_claiming(mime, str(description), image, image.len);
}

/* The coded number of a frame header: UTF-8's form, extended to 36 bits in seven bytes. */
static void coded_number(lft_buf* b, uint64_t v)
{
	uint32_t extra;
	int i;

	if (v < 0x80)
	{
		lft_put_u8(b, (uint32_t)v);
		return;
	}
	extra = v < 0x800 ? 1 : v < 0x10000 ? 2 : v < 0x200000 ? 3 : v < 0x4000000 ? 4 : v < 0x80000000u ? 5 : 6;
	lft_put_u8(b, (0xFF00u >> (extra + 1) & 0xFF) | (uint32_t)(v >> 6 * extra));
	for (i = (int)extra - 1; i >= 0; --i)
	{
		lft_put_u8(b, 0x80 | (uint32_t)(v >> 6 * i & 0x3F));
	}
}

/* A FLAC frame: its header, with a block size coded in 16 bits, the rate and depth from STREAMINFO and two independent
   channels, then audio that never looks like a header. */
static dd_view_u8 flac_frame_of(bool variable, uint64_t number, uint32_t block_size, size_t audio, uint32_t rate_code)
{
	lft_buf b = lft_builder();
	lft_put_u8(&b, 0xFF);
	lft_put_u8(&b, variable ? 0xF9 : 0xF8);
	lft_put_u8(&b, 0x70 | rate_code);
	lft_put_u8(&b, 0x10);
	coded_number(&b, number);
	lft_put_be16(&b, block_size - 1);
	lft_put_u8(&b, crc8(lft_buf_view(&b)));
	lft_put(&b, filler(audio, 0x11));
	return lft_buf_view(&b);
}

static dd_view_u8 flac_frame(bool variable, uint64_t number, uint32_t block_size)
{
	return flac_frame_of(variable, number, block_size, 200, 0);
}

/* ---- Ogg
   -------------------------------------------------------------------------------------------------------------- */

static uint32_t ogg_crc(dd_view_u8 page)
{
	uint32_t crc = 0;
	size_t i;
	int k;
	for (i = 0; i < page.len; ++i)
	{
		crc ^= (uint32_t)page.p[i] << 24;
		for (k = 0; k < 8; ++k)
		{
			crc = (crc & 0x80000000u) != 0 ? crc << 1 ^ 0x04C11DB7u : crc << 1;
		}
	}
	return crc;
}

static const uint64_t no_granule = UINT64_MAX;

static dd_view_u8 ogg_page(uint32_t flags, uint64_t granule, uint32_t serial, uint32_t sequence, dd_view_u8 lacing,
                           dd_view_u8 body)
{
	const dd_slice_u8 page = lft_dup(lft_cat(9, lft_str("OggS"), lft_u8s(2, 0, (int)flags), lft_le64(granule),
	                                         lft_le32(serial), lft_le32(sequence), lft_le32(0),
	                                         lft_u8s(1, (int)lacing.len), lacing, body));
	if (page.len >= 26)
	{
		lft_poke_le32(page, 22, ogg_crc(lft_view(page)));
	}
	return lft_view(page);
}

/* A packet as a muxer lays one out, with the granule position of the sample it ends at. */
typedef struct ogg_packet_spec
{
	dd_view_u8 data;
	uint64_t granule;
} ogg_packet_spec;

/* Lays one stream's packets out on pages as a muxer does: at most max_segments segments a page, a packet that does not
   fit continuing on the next, each page's granule position that of the last packet that ends on it. Each call begins a
   new page; the stream's first page begins it, and `last` ends it. */
typedef struct ogg_writer
{
	uint32_t serial;
	uint32_t sequence;
	bool begun;
} ogg_writer;

static ogg_writer ogg_stream(uint32_t serial)
{
	ogg_writer w;
	w.serial = serial;
	w.sequence = 0;
	w.begun = false;
	return w;
}

/* A page being filled. */
typedef struct ogg_filling
{
	lft_buf out;
	lft_buf lacing;
	lft_buf body;
	bool continued;
	uint64_t granule;
} ogg_filling;

static void ogg_flush(ogg_writer* w, ogg_filling* f, bool final_page, bool last)
{
	const uint32_t flags = (f->continued ? 1u : 0u) | (w->begun ? 0u : 2u) | (final_page && last ? 4u : 0u);
	lft_put(&f->out,
	        ogg_page(flags, f->granule, w->serial, w->sequence++, lft_buf_view(&f->lacing), lft_buf_view(&f->body)));
	w->begun = true;
	f->lacing.len = 0;
	f->body.len = 0;
	f->granule = no_granule;
}

static dd_view_u8 ogg_pages_of(ogg_writer* w, const ogg_packet_spec* packets, size_t count, bool last,
                               size_t max_segments)
{
	ogg_filling f;
	size_t k;

	f.out = lft_builder();
	f.lacing = lft_builder();
	f.body = lft_builder();
	f.continued = false;
	f.granule = no_granule;
	for (k = 0; k < count; ++k)
	{
		const dd_view_u8 data = packets[k].data;
		size_t at = 0;
		for (;;)
		{
			size_t n;
			if (f.lacing.len == max_segments)
			{
				ogg_flush(w, &f, false, last);
				f.continued = at != 0;
			}
			n = data.len - at < 255 ? data.len - at : 255;
			lft_put_u8(&f.lacing, (uint32_t)n);
			lft_put(&f.body, n != 0 ? dd_view_u8_make(data.p + at, n) : lft_zeros(0));
			at += n;
			if (n < 255)
			{
				f.granule = packets[k].granule;
				break;
			}
		}
	}
	if (f.lacing.len != 0)
	{
		ogg_flush(w, &f, true, last);
	}
	return lft_buf_view(&f.out);
}

static dd_view_u8 ogg_pages(ogg_writer* w, const ogg_packet_spec* packets, size_t count, bool last)
{
	return ogg_pages_of(w, packets, count, last, 255);
}

static dd_view_u8 ogg_one(ogg_writer* w, dd_view_u8 data, uint64_t granule, bool last)
{
	ogg_packet_spec p;
	p.data = data;
	p.granule = granule;
	return ogg_pages(w, &p, 1, last);
}

static dd_view_u8 ogg_two(ogg_writer* w, dd_view_u8 a, uint64_t a_granule, dd_view_u8 b, uint64_t b_granule, bool last)
{
	ogg_packet_spec p[2];
	p[0].data = a;
	p[0].granule = a_granule;
	p[1].data = b;
	p[1].granule = b_granule;
	return ogg_pages(w, p, 2, last);
}

/* count copies of a packet, each ending at granule. */
static dd_view_u8 ogg_repeated(ogg_writer* w, dd_view_u8 data, size_t count, uint64_t granule, bool last)
{
	ogg_packet_spec p[64];
	size_t i;
	for (i = 0; i < count && i < 64; ++i)
	{
		p[i].data = data;
		p[i].granule = granule;
	}
	return ogg_pages(w, p, count < 64 ? count : 64, last);
}

static dd_view_u8 vorbis_id(uint32_t channels, uint32_t rate)
{
	return lft_cat(8, lft_lit("\x01vorbis", 7), lft_le32(0), lft_u8s(1, (int)channels), lft_le32(rate), lft_le32(0),
	               lft_le32(128000), lft_le32(0), lft_u8s(2, 0xB8, 1));
}

static dd_view_u8 vorbis_comment_packet(const char* const* fields, size_t count)
{
	return lft_cat(3, lft_lit("\x03vorbis", 7), vorbis_comment(fields, count), lft_u8s(1, 1));
}

static dd_view_u8 vorbis_setup(void)
{
	return lft_cat(2, lft_lit("\x05vorbis", 7), filler(300, 0x42));
}

static dd_view_u8 opus_head(uint32_t channels, uint32_t pre_skip)
{
	return lft_cat(6, lft_str("OpusHead"), lft_u8s(2, 1, (int)channels), lft_le16(pre_skip), lft_le32(44100),
	               lft_le16(0), lft_u8s(1, 0));
}

static dd_view_u8 opus_tags(const char* const* fields, size_t count)
{
	return lft_cat(2, lft_str("OpusTags"), vorbis_comment(fields, count));
}

/* A packet of one 20 ms CELT frame: 960 samples. */
static dd_view_u8 opus_packet(void)
{
	return lft_cat(2, lft_u8s(1, 31 << 3), filler(60, 0x55));
}

static dd_view_u8 theora_id(uint32_t width, uint32_t height, uint32_t frn, uint32_t frd, uint32_t shift)
{
	/* Quality 32, the keyframe shift, 4:2:0, and the reserved bits. */
	const uint32_t bits = 32u << 10 | shift << 5;
	return lft_cat(14, lft_lit("\x80theora", 7), lft_u8s(3, 3, 2, 1), lft_be16((width + 15) / 16),
	               lft_be16((height + 15) / 16), lft_be24(width), lft_be24(height), lft_u8s(2, 0, 0), lft_be32(frn),
	               lft_be32(frd), lft_be24(1), lft_be24(1), lft_u8s(1, 0), lft_be24(500000),
	               lft_u8s(2, (int)(bits >> 8), (int)(bits & 0xFF)));
}

static dd_view_u8 speex_header(uint32_t rate, uint32_t channels)
{
	return lft_cat(14, lft_str("Speex   "), lft_str("1.2.1"), lft_zeros(15), lft_le32(1), lft_le32(80), lft_le32(rate),
	               lft_le32(1), lft_le32(4), lft_le32(channels), lft_le32(24600), lft_le32(320), lft_le32(0),
	               lft_le32(1), lft_cat(2, lft_le32(0), lft_zeros(8)));
}

/* A Vorbis stream: its three headers, then pages of data whose granule positions run to `samples`. */
static dd_view_u8 vorbis_stream_of(ogg_writer* w, uint32_t rate, uint64_t samples, const char* const* fields,
                                   size_t count, size_t pages)
{
	const dd_view_u8 data = filler(120, 0x02);
	lft_buf out = lft_builder();
	size_t p;

	lft_put(&out, ogg_one(w, vorbis_id(2, rate), 0, false));
	lft_put(&out, ogg_two(w, vorbis_comment_packet(fields, count), 0, vorbis_setup(), 0, false));
	for (p = 1; p <= pages; ++p)
	{
		lft_put(&out, ogg_repeated(w, data, 10, samples * p / pages, p == pages));
	}
	return lft_buf_view(&out);
}

static dd_view_u8 vorbis_stream(ogg_writer* w, uint32_t rate, uint64_t samples, const char* const* fields, size_t count)
{
	return vorbis_stream_of(w, rate, samples, fields, count, 3);
}

/* Ogg FLAC's first packet: its mapping header, then fLaC and STREAMINFO. */
static dd_view_u8 ogg_flac_head(uint32_t headers)
{
	return lft_cat(6, lft_u8s(1, 0x7F), lft_str("FLAC"), lft_u8s(2, 1, 0), lft_be16(headers), lft_str("fLaC"),
	               lft_flac_block(0, streaminfo(44100, 2, 16, 0), false));
}

/* Two seconds of FLAC in Ogg, 24 bits at 44.1 kHz, with its Vorbis comment. */
static dd_view_u8 ogg_flac_file(void)
{
	ogg_writer w = ogg_stream(5);
	lft_buf file = lft_builder();
	uint64_t p;

	lft_put(&file, ogg_one(&w,
	                       lft_cat(6, lft_u8s(1, 0x7F), lft_str("FLAC"), lft_u8s(2, 1, 0), lft_be16(1), lft_str("fLaC"),
	                               lft_flac_block(0, streaminfo(44100, 2, 24, 0), false)),
	                       0, false));
	lft_put(&file, ogg_one(&w, lft_flac_block(4, one_comment("TITLE=Ogg FLAC"), true), 0, false));
	for (p = 1; p <= 2; ++p)
	{
		lft_put(&file, ogg_one(&w, flac_frame_of(false, p - 1, 4096, 500, 0), p * 44100, p == 2));
	}
	return lft_buf_view(&file);
}

/* Theora at 320 x 240 and 25 frames a second - 75 frames, a keyframe every 25, a page a second - beside 3.5 seconds of
   Vorbis at 48 kHz. */
static dd_view_u8 theora_vorbis_file(void)
{
	static const char* const film[] = {"TITLE=Film"};
	ogg_writer video = ogg_stream(0xAAAA);
	ogg_writer audio = ogg_stream(0xBBBB);
	lft_buf file = lft_builder();
	uint32_t second;

	lft_put(&file, ogg_one(&video, theora_id(320, 240, 25, 1, 6), 0, false));
	lft_put(&file, ogg_one(&audio, vorbis_id(2, 48000), 0, false));
	lft_put(&file, ogg_two(&video, lft_cat(2, lft_lit("\x81theora", 7), vorbis_comment(film, 1)), 0,
	                       lft_cat(2, lft_lit("\x82theora", 7), filler(100, 0x55)), 0, false));
	lft_put(&file, ogg_two(&audio, vorbis_comment_packet(NULL, 0), 0, vorbis_setup(), 0, false));

	for (second = 0; second < 3; ++second)
	{
		ogg_packet_spec packets[25];
		uint32_t frame;
		for (frame = 1; frame <= 25; ++frame)
		{
			const uint32_t keyframe = second * 25 + 1;
			const uint32_t number = second * 25 + frame;
			packets[frame - 1].data = lft_cat(2, lft_u8s(1, frame == 1 ? 0x40 : 0x00), filler(40, 0x55));
			packets[frame - 1].granule = (uint64_t)keyframe << 6 | (number - keyframe);
		}
		lft_put(&file, ogg_pages(&video, packets, 25, second == 2));
		lft_put(&file, ogg_one(&audio, filler(200, 0x02), (uint64_t)(second + 1) * 48000, false));
	}
	lft_put(&file, ogg_one(&audio, filler(200, 0x02), 168000, true));
	return lft_buf_view(&file);
}

/* ---- MPEG audio tests
   ------------------------------------------------------------------------------------------------- */

static void media_mp3_times_a_constant_bit_rate_stream_by_its_first_frame_s_bit_rate(dd_test* t)
{
	const lf_media_scan_result* s;
	const lf_media_stream* a;

	lft_begin(t);
	/* 3 seconds at 128 kbit/s. */
	s = scan(t, lft_cat(3, id3v2_tag_of(3, text_frame(3, "TIT2", "Title"), 100, false), mp3_frames(125),
	                    id3v1_tag("Old title", "Old artist")));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_AUDIO, s->format);
	DD_EXPECT_STR(t, "MPEG-1 Layer 3", text_of(s, s->brand));

	a = only_stream(t, s);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, a->kind);
	DD_EXPECT_EQ_U64(t, 0, a->id);
	DD_EXPECT_STR(t, "mp3", text_of(s, a->codec));
	DD_EXPECT_EQ_U64(t, 0, text_of(s, a->codec_tag).len);
	DD_EXPECT_EQ_U64(t, 48000, a->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, a->audio.channels);
	DD_EXPECT_EQ_U64(t, 0, a->audio.bits_per_sample);
	DD_EXPECT_STR(t, "MPEG-1 Layer 3", text_of(s, a->audio.profile));
	DD_EXPECT_EQ_U64(t, 128000, a->bit_rate);
	DD_EXPECT(t, close_to(a->duration, 3.0));
	DD_EXPECT(t, close_to(s->duration, 3.0));
	DD_EXPECT(t, s->complete != 0);

	/* The ID3v2 tag's title stands, and ID3v1 gives what it lacks. */
	DD_EXPECT_STR(t, "Title", text_of(s, s->properties.title));
	DD_EXPECT_STR(t, "Old artist", text_of(s, s->properties.artist));
	lft_end(t);
}

static dd_view_u8 xing_stream(const char* encoder)
{
	return lft_cat(2, xing_frame_of(mp3_header(), MP3_FRAME, 32, "Xing", 101, 38000, encoder, 576, 1000),
	               mp3_frames(100));
}

static void media_mp3_counts_an_xing_header_s_frames_less_the_lame_tag_s_delay_and_padding(dd_test* t)
{
	const double total = 101.0 * 1152;
	const lf_media_scan_result* lame;
	const lf_media_stream* a;

	lft_begin(t);
	lame = scan(t, xing_stream("LAME3.100"));
	a = only_stream(t, lame);
	DD_EXPECT(t, close_to(a->duration, (total - 576 - 1000) / 48000));
	DD_EXPECT(t, close_to(lame->duration, a->duration));
	/* The header's bytes over its frames' samples. */
	DD_EXPECT_EQ_U64(t, (UINT64_C(38000) * 8 * 48000 + 116352 / 2) / 116352, a->bit_rate);
	DD_EXPECT(t, lame->complete != 0);

	/* FFmpeg takes the delay and padding from the encoders it knows to write them. */
	DD_EXPECT(t, close_to(only_stream(t, scan(t, xing_stream("Lavf62.1.")))->duration, (total - 576 - 1000) / 48000));
	DD_EXPECT(t, close_to(only_stream(t, scan(t, xing_stream("Lavc62.1.")))->duration, (total - 576 - 1000) / 48000));
	DD_EXPECT(t, close_to(only_stream(t, scan(t, xing_stream("GOGO1.0  ")))->duration, total / 48000));
	lft_end(t);
}

/* The duration of a counted stream behind a tag. */
static double gapless_duration(dd_test* t, dd_view_u8 tag, const char* encoder)
{
	const dd_arena_mark mark = dd_arena_save(lft_arena());
	const double duration = only_stream(t, scan(t, lft_cat(3, tag,
	                                                       xing_frame_of(mp3_header(), MP3_FRAME, 32, "Xing", 101,
	                                                                     101 * 384, encoder, 576, 1000),
	                                                       mp3_frames(100))))
	                            ->duration;
	dd_arena_restore(lft_arena(), mark);
	return duration;
}

static double itunes_duration(dd_test* t, dd_view_u8 tag)
{
	return gapless_duration(t, tag, "iTunes v7");
}

static void media_mp3_takes_itunes_gapless_figures_where_no_lame_tag_gives_a_delay_and_padding(dd_test* t)
{
	/* 101 frames of 1152 samples: 2112 of delay, 464 of padding and 113776 that play. */
	static const char figures[] = " 00000000 00000840 000001D0 000000000001BC70 00000000 00000000";
	static const char wrong[] = " 00000000 00000840 000001D0 000000000001BC71";
	const double played = 113776.0 / 48000;
	const double counted = 116352.0 / 48000;

	lft_begin(t);
	/* In a comment, in each version of ID3v2, whatever its language and encoding. */
	DD_EXPECT(t, close_to(itunes_duration(t, id3v2_tag(3, comment_frame(3, "eng", "iTunSMPB", figures))), played));
	DD_EXPECT(t,
	          close_to(itunes_duration(t, id3v2_tag(3, comment_frame_in(3, "fra", "iTunSMPB", figures, 1))), played));
	DD_EXPECT(t,
	          close_to(itunes_duration(t, id3v2_tag(4, comment_frame_in(4, "und", "iTunSMPB", figures, 3))), played));
	DD_EXPECT(t, close_to(itunes_duration(t, id3v2_tag(2, comment_frame(2, "xxx", "iTunSMPB", figures))), played));

	/* In a user-defined text frame, as files remuxed by older FFmpeg keep them; the name in any case. */
	DD_EXPECT(t, close_to(itunes_duration(t, id3v2_tag(3, user_text_frame(3, "iTunSMPB", figures))), played));
	DD_EXPECT(t, close_to(itunes_duration(t, id3v2_tag(4, user_text_frame(4, "itunsmpb", figures))), played));
	DD_EXPECT(t, close_to(itunes_duration(t, id3v2_tag(2, comment_frame(2, "eng", "ITUNSMPB", figures))), played));

	/* A comment is looked for first, wherever each lies. */
	DD_EXPECT(t, close_to(itunes_duration(t, id3v2_tag(3, lft_cat(2, user_text_frame(3, "iTunSMPB", wrong),
	                                                              comment_frame(3, "eng", "iTunSMPB", figures)))),
	                      played));
	DD_EXPECT(t, close_to(itunes_duration(t, id3v2_tag(3, lft_cat(2, user_text_frame(3, "iTunSMPB", figures),
	                                                              comment_frame(3, "eng", "iTunSMPB", wrong)))),
	                      counted));

	/* Other names are not iTunes' figures. */
	DD_EXPECT(t, close_to(itunes_duration(t, id3v2_tag(3, lft_cat(3, comment_frame(3, "eng", "iTunNORM", figures),
	                                                              user_text_frame(3, "iTunSMPB2", figures),
	                                                              text_frame(3, "TIT2", figures)))),
	                      counted));

	/* A LAME tag's delay and padding come first. */
	DD_EXPECT(t, close_to(gapless_duration(t, id3v2_tag(3, comment_frame(3, "eng", "iTunSMPB", figures)), "LAME3.100"),
	                      (116352.0 - 1576) / 48000));

	/* Figures that do not add up to the frame count, or that run past sixteen digits, are not taken. */
	DD_EXPECT(t, close_to(itunes_duration(t, id3v2_tag(3, comment_frame(3, "eng", "iTunSMPB", wrong))), counted));
	DD_EXPECT(t,
	          close_to(itunes_duration(t,
	                                   id3v2_tag(3, comment_frame(3, "eng", "iTunSMPB",
	                                                              " 00000000 00000840 000001D0 00000000000001BC700"))),
	                   counted));
	lft_end(t);
}

static void media_mp3_counts_an_info_header_s_frames_at_the_frames_own_bit_rate(dd_test* t)
{
	const lf_media_stream* a;

	lft_begin(t);
	a = only_stream(t, scan(t, lft_cat(2, xing_frame(mp3_header(), MP3_FRAME, 32, "Info", 101, 101 * 384),
	                                   mp3_frames(100))));
	DD_EXPECT(t, close_to(a->duration, (101.0 * 1152 - 1576) / 48000));
	DD_EXPECT_EQ_U64(t, 128000, a->bit_rate);
	lft_end(t);
}

static void media_mp3_counts_a_vbri_header_s_frames(dd_test* t)
{
	const lf_media_stream* a;

	lft_begin(t);
	a = only_stream(t, scan(t, lft_cat(2, vbri_frame(mp3_header(), MP3_FRAME, 101, 101 * 384), mp3_frames(100))));
	DD_EXPECT(t, close_to(a->duration, 101.0 * 1152 / 48000));
	DD_EXPECT_EQ_U64(t, 128000, a->bit_rate);
	lft_end(t);
}

static void media_mp3_finds_the_xing_header_of_an_mpeg_2_mono_stream_after_its_shorter_side_information(dd_test* t)
{
	const lf_media_scan_result* s;
	const lf_media_stream* a;

	lft_begin(t);
	s = scan(t, lft_cat(2, xing_frame_of(lsf_header(), LSF_FRAME, 9, "Xing", 51, 51 * 192, "LAME3.100", 576, 0),
	                    frames(lsf_header(), LSF_FRAME, 50)));
	DD_EXPECT_STR(t, "MPEG-2 Layer 3", text_of(s, s->brand));
	a = only_stream(t, s);
	DD_EXPECT_EQ_U64(t, 24000, a->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 1, a->audio.channels);
	DD_EXPECT(t, close_to(a->duration, (51.0 * 576 - 576) / 24000));

	/* Where an MPEG-1 stereo frame would hold it, it is not looked for. */
	DD_EXPECT(t,
	          close_to(only_stream(t, scan(t, lft_cat(2, xing_frame(lsf_header(), LSF_FRAME, 32, "Xing", 1000, 192000),
	                                                  frames(lsf_header(), LSF_FRAME, 50))))
	                       ->duration,
	                   51.0 * 192 * 8 / 64000));
	lft_end(t);
}

static void media_mp3_reads_layers_i_and_ii_whose_first_frames_hold_no_xing_header(dd_test* t)
{
	const lf_media_scan_result* s;
	const lf_media_scan_result* mp1;
	const lf_media_stream* a;

	lft_begin(t);
	s = scan(t, lft_cat(2, xing_frame(mp2_header(), MP2_FRAME, 32, "Xing", 1000, 576000),
	                    frames(mp2_header(), MP2_FRAME, 99)));
	DD_EXPECT_STR(t, "MPEG-1 Layer 2", text_of(s, s->brand));
	a = only_stream(t, s);
	DD_EXPECT_STR(t, "mp2", text_of(s, a->codec));
	DD_EXPECT_EQ_U64(t, 192000, a->bit_rate);
	DD_EXPECT(t, close_to(a->duration, 100.0 * 576 * 8 / 192000));

	/* Layer I at 384 kbit/s and 48 kHz: 384 bytes and 384 samples a frame. */
	mp1 = scan(t, frames(mpa_header(3, 1, 12, 1), 384, 125));
	DD_EXPECT_STR(t, "MPEG-1 Layer 1", text_of(mp1, mp1->brand));
	DD_EXPECT_STR(t, "mp1", text_of(mp1, only_stream(t, mp1)->codec));
	DD_EXPECT(t, close_to(only_stream(t, mp1)->duration, 1.0));
	lft_end(t);
}

static bool begins_with(dd_string text, const char* prefix)
{
	const size_t n = strlen(prefix);
	return text.len >= n && (n == 0 || memcmp(text.p, prefix, n) == 0);
}

static void media_mp3_skips_junk_before_the_first_frame_as_far_as_ffmpeg_looks(dd_test* t)
{
	const lf_media_scan_result* s;
	const lf_media_scan_result* refused;
	lf_structure_row_list rows;
	bool junk = false;
	size_t i;

	lft_begin(t);
	/* A sync word whose frame is followed by no other is junk too. */
	s = inspect(t, lft_cat(5, id3v2_tag(4, text_frame(4, "TIT2", "Junk")), lft_zeros(300), lft_be32(mp3_header()),
	                       lft_zeros(700), mp3_frames(125)));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, close_to(only_stream(t, s)->duration, 3.0));
	rows = lf_media_scan_structure(s);
	for (i = 0; i < rows.len; ++i)
	{
		junk = junk || (dd_string_eq(text_of(s, rows.p[i].key), str("Junk")) &&
		                begins_with(text_of(s, rows.p[i].value), "1004 bytes"));
	}
	DD_EXPECT(t, junk);

	refused = scan(t, lft_cat(3, id3v2_tag(3, lft_zeros(0)), lft_zeros(64 * 1024 + 1), mp3_frames(10)));
	DD_EXPECT(t, refused->success == 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_AUDIO, refused->format);
	DD_EXPECT(t, text_of(refused, refused->error.text).len != 0);
	lft_end(t);
}

static void media_mp3_does_not_count_the_tags_at_the_end_as_audio(dd_test* t)
{
	static const char* const items[] = {"Title", "APE title", "Artist", "APE artist"};
	const lf_media_scan_result* s;
	const lf_media_scan_result* a;

	lft_begin(t);
	s = scan(t, lft_cat(4, mp3_frames(125), ape_tag(items, 2), lyrics3_tag("[00:01]Words"),
	                    id3v1_tag("V1 title", "V1 artist")));
	DD_EXPECT(t, close_to(only_stream(t, s)->duration, 3.0));
	DD_EXPECT_STR(t, "APE title", text_of(s, s->properties.title));
	DD_EXPECT_STR(t, "APE artist", text_of(s, s->properties.artist));

	/* An ID3v2.4 tag appended after the audio is found from its footer. */
	a = scan(t, lft_cat(3, mp3_frames(125), id3v2_tag_of(4, text_frame(4, "TIT2", "Appended"), 20, true),
	                    id3v1_tag("V1 title", "")));
	DD_EXPECT(t, close_to(only_stream(t, a)->duration, 3.0));
	DD_EXPECT_STR(t, "Appended", text_of(a, a->properties.title));

	/* Lyrics3 version 1 runs from its start to "LYRICSEND". */
	DD_EXPECT(t, close_to(only_stream(t, scan(t, lft_cat(3, mp3_frames(125), lft_str("LYRICSBEGINla la laLYRICSEND"),
	                                                     id3v1_tag("V1", ""))))
	                          ->duration,
	                      3.0));
	lft_end(t);
}

static void media_mp3_does_not_trust_the_frame_count_of_streams_joined_together(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	/* The header counts ten frames; a hundred follow it. */
	s = scan(t, lft_cat(2, xing_frame(mp3_header(), MP3_FRAME, 32, "Xing", 10, 3840), mp3_frames(100)));
	DD_EXPECT(t, close_to(only_stream(t, s)->duration, 100.0 * 384 * 8 / 128000));
	DD_EXPECT_EQ_U64(t, 128000, only_stream(t, s)->bit_rate);
	lft_end(t);
}

static void media_mp3_reads_a_stream_of_one_frame(dd_test* t)
{
	dd_view_u8 one;

	lft_begin(t);
	one = mp3_frames(1);
	DD_EXPECT(t, close_to(only_stream(t, scan(t, one))->duration, 0.024));
	DD_EXPECT(t, close_to(only_stream(t, scan(t, lft_cat(2, one, id3v1_tag("One", ""))))->duration, 0.024));

	/* A frame whose length leads nowhere is not one. */
	DD_EXPECT(t, scan(t, lft_cat(2, one, lft_zeros(100)))->success == 0);
	lft_end(t);
}

static void media_mp3_keeps_the_xmp_packet_read_packet_finds(dd_test* t)
{
	static const char first_packet[] = "<x:xmpmeta>first</x:xmpmeta>";
	dd_view_u8 file;
	const lf_media_scan_result* s;

	lft_begin(t);
	file = lft_cat(4, id3v2_tag(3, lft_cat(2, text_frame(3, "TIT2", "Title"), xmp_frame(3, first_packet))),
	               id3v2_tag(3, xmp_frame(3, "<x:xmpmeta>second</x:xmpmeta>")), mp3_frames(50),
	               id3v2_tag_of(4, xmp_frame(4, "<x:xmpmeta>appended</x:xmpmeta>"), 0, true));
	s = scan(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, first_packet, text_of(s, s->xmp));
	DD_EXPECT(t, close_to(only_stream(t, s)->duration, 50 * 0.024));
	DD_EXPECT_BYTES(t, lft_packet_bytes(t, file), dd_block_bytes(&s->block, s->xmp));

	/* A packet in a tag after the first is not the file's. */
	DD_EXPECT_EQ_U64(t, 0,
	                 scan(t, lft_cat(3, id3v2_tag(3, text_frame(3, "TIT2", "Title")),
	                                 id3v2_tag(3, xmp_frame(3, "<x:xmpmeta>second</x:xmpmeta>")), mp3_frames(50)))
	                     ->xmp.len);
	lft_end(t);
}

static void media_mp3_lists_its_structure(dd_test* t)
{
	dd_view_u8 tag;
	dd_view_u8 file;
	const lf_media_scan_result* s;
	char expected[64];

	lft_begin(t);
	tag = id3v2_tag(3, text_frame(3, "TIT2", "Title"));
	file = lft_cat(4, tag, xing_frame(mp3_header(), MP3_FRAME, 32, "Xing", 101, 38784), mp3_frames(100),
	               id3v1_tag("Title", ""));
	s = inspect(t, file);

	(void)snprintf(expected, sizeof expected, "offset 0, %" PRIu64 " bytes", (uint64_t)tag.len);
	DD_EXPECT_STR(t, expected, row(s, "ID3v2.3 tag"));
	DD_EXPECT_STR(t, "101 frames, 38784 bytes", row(s, "Xing header"));
	DD_EXPECT_STR(t, "LAME3.100, encoder delay 576, padding 1000", row(s, "LAME tag"));
	(void)snprintf(expected, sizeof expected, "offset %" PRIu64 ", 128 bytes", (uint64_t)(file.len - 128));
	DD_EXPECT_STR(t, expected, row(s, "ID3v1 tag"));
	DD_EXPECT_EQ_U64(t, 0, lf_media_scan_structure(scan(t, file)).len);
	lft_end(t);
}

static void media_mp3_cut_short_or_damaged_is_read_or_refused_and_what_is_read_holds_together(dd_test* t)
{
	static const char* const items[] = {"Title", "APE"};
	lft_buf f;
	size_t marks[5];
	size_t audio;
	size_t tags;
	const lf_media_scan_result* s;

	lft_begin(t);
	f = lft_builder();
	lft_put(&f, id3v2_tag_of(3, text_frame(3, "TIT2", "Title"), 20, false));
	audio = f.len;
	lft_put(&f, xing_frame(mp3_header(), MP3_FRAME, 32, "Xing", 21, 21 * 384));
	lft_put(&f, mp3_frames(20));
	tags = f.len;
	lft_put(&f, ape_tag(items, 1));
	marks[3] = f.len;
	lft_put(&f, lyrics3_tag("words"));
	marks[4] = f.len;
	lft_put(&f, id3v1_tag("V1", ""));
	marks[0] = audio;
	marks[1] = audio + MP3_FRAME;
	marks[2] = tags;

	check_cut_short(t, lft_buf_view(&f), marks, 5);
	check_corrupted(t, lft_buf_view(&f), 0, audio + 200);
	check_corrupted(t, lft_buf_view(&f), tags - 4, f.len);

	s = scan(t, lft_buf_view(&f));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, close_to(only_stream(t, s)->duration, (21.0 * 1152 - 1576) / 48000));
	lft_end(t);
}

static void media_mp3_reads_the_ends_of_a_large_file_and_nothing_between(dd_test* t)
{
	reading r;

	lft_begin(t);
	/* 120 seconds at 128 kbit/s: almost two megabytes. */
	r = read_counted(t, lft_cat(3, id3v2_tag_of(3, text_frame(3, "TIT2", "Title"), 1000, false), mp3_frames(5000),
	                            id3v1_tag("Title", "Artist")));
	DD_EXPECT(t, r.result->success != 0);
	DD_EXPECT(t, close_to(only_stream(t, r.result)->duration, 120.0));
	DD_EXPECT_EQ_U64(t, 2, r.reads);
	lft_end(t);
}

/* ---- FLAC tests
   ------------------------------------------------------------------------------------------------------- */

static void media_flac_reads_streaminfo_the_vorbis_comment_and_a_picture_it_locates(dd_test* t)
{
	static const char* const fields[] = {"TITLE=Flac title", "ARTIST=Flac artist"};
	lft_buf f;
	size_t picture_block;
	dd_view_u8 image;
	const lf_media_scan_result* s;
	const lf_media_stream* a;
	lf_embedded_image_list pictures;

	lft_begin(t);
	f = lft_builder();
	lft_put_text(&f, "fLaC");
	lft_put(&f, lft_flac_block(0, streaminfo(44100, 2, 16, 441000), false));
	lft_put(&f, lft_flac_block(4, vorbis_comment(fields, 2), false));
	picture_block = f.len;
	image = filler(1000, 0x89);
	lft_put(&f, lft_flac_block(6, picture("image/png", "Cover", image), false));
	lft_put(&f, lft_flac_block(1, filler(100, 0), true));
	lft_put(&f, flac_frame(false, 0, 4096));

	s = scan(t, lft_buf_view(&f));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_FLAC, s->format);
	DD_EXPECT_STR(t, "FLAC", text_of(s, s->brand));

	a = only_stream(t, s);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, a->kind);
	DD_EXPECT_EQ_U64(t, 0, a->id);
	DD_EXPECT_STR(t, "flac", text_of(s, a->codec));
	DD_EXPECT_EQ_U64(t, 44100, a->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, a->audio.channels);
	DD_EXPECT_EQ_U64(t, 16, a->audio.bits_per_sample);
	DD_EXPECT_EQ_U64(t, 0, a->bit_rate);
	DD_EXPECT(t, close_to(a->duration, 10.0));
	DD_EXPECT(t, s->complete != 0);

	DD_EXPECT_STR(t, "Flac title", text_of(s, s->properties.title));
	DD_EXPECT_STR(t, "Flac artist", text_of(s, s->properties.artist));
	DD_EXPECT_EQ_U64(t, 0, s->xmp.len);

	pictures = lf_media_scan_pictures(s);
	DD_EXPECT_EQ_U64(t, 1, pictures.len);
	if (pictures.len != 0)
	{
		const lf_embedded_image* p = &pictures.p[0];
		DD_EXPECT_STR(t, "image/png", text_of(s, p->mime_type));
		DD_EXPECT_STR(t, "Cover", text_of(s, p->description));
		DD_EXPECT_EQ_I64(t, 3, p->type);
		DD_EXPECT_EQ_U64(t, 0, p->data.len);
		DD_EXPECT_EQ_U64(t, picture_block + 4 + 4 + 4 + 9 + 4 + 5 + 16 + 4, p->location.offset);
		DD_EXPECT_EQ_U64(t, image.len, p->location.size);
	}
	lft_end(t);
}

/* A picture block between STREAMINFO and a Vorbis comment; the image starts after the block's fields. */
static dd_view_u8 picture_file(dd_view_u8 body)
{
	static const char* const after[] = {"TITLE=After the picture"};
	return lft_cat(5, lft_str("fLaC"), lft_flac_block(0, streaminfo(44100, 2, 16, 441000), false),
	               lft_flac_block(6, body, false), lft_flac_block(4, vorbis_comment(after, 1), true),
	               flac_frame(false, 0, 4096));
}

static void media_flac_locates_a_large_picture_from_the_head_of_its_block(dd_test* t)
{
	const uint64_t block = 4 + 38 + 4;
	dd_arena_mark mark;

	lft_begin(t);

	/* Four megabytes of cover cost the head of its block and the block after it: three reads, not the image. */
	mark = dd_arena_save(lft_arena());
	{
		const dd_view_u8 image = filler(4 * 1024 * 1024, 0xD8);
		const reading large = read_counted(t, picture_file(picture("image/jpeg", "Front", image)));
		const lf_embedded_image_list pictures = lf_media_scan_pictures(large.result);

		DD_EXPECT(t, large.result->success != 0);
		DD_EXPECT_STR(t, "After the picture", text_of(large.result, large.result->properties.title));
		DD_EXPECT_EQ_U64(t, 3, large.reads);
		DD_EXPECT(t, large.bytes < 256 * 1024);
		DD_EXPECT_EQ_U64(t, 1, pictures.len);
		if (pictures.len != 0)
		{
			const lf_embedded_image* p = &pictures.p[0];
			DD_EXPECT_EQ_U64(t, block + 4 + 4 + 10 + 4 + 5 + 16 + 4, p->location.offset);
			DD_EXPECT_EQ_U64(t, image.len, p->location.size);
			DD_EXPECT_EQ_U64(t, 0, p->data.len);
			DD_EXPECT_STR(t, "image/jpeg", text_of(large.result, p->mime_type));
			DD_EXPECT_STR(t, "Front", text_of(large.result, p->description));
		}
	}
	dd_arena_restore(lft_arena(), mark);

	/* Fields that run past the head - a description longer than it - are read from the whole block. */
	mark = dd_arena_save(lft_arena());
	{
		const dd_string description = dd_string_of_bytes(lft_fill(70000, 'd'));
		const reading long_fields = read_counted(t, picture_file(picture_claiming("image/png", description,
		                                                                          filler(1000, 0x89), 1000)));
		const lf_embedded_image_list long_pictures = lf_media_scan_pictures(long_fields.result);

		DD_EXPECT_EQ_U64(t, 1, long_pictures.len);
		if (long_pictures.len != 0)
		{
			DD_EXPECT_EQ_U64(t, block + 4 + 4 + 9 + 4 + 70000 + 16 + 4, long_pictures.p[0].location.offset);
		}
	}
	dd_arena_restore(lft_arena(), mark);

	/* Fields the head holds are not read again when they are not a picture: a URL, in a large block. */
	mark = dd_arena_save(lft_arena());
	{
		const reading link = read_counted(t, picture_file(picture("-->", "", filler(1024 * 1024, 'u'))));
		DD_EXPECT(t, link.result->success != 0);
		DD_EXPECT_EQ_U64(t, 0, lf_media_scan_pictures(link.result).len);
		DD_EXPECT(t, link.bytes < 256 * 1024);
	}
	dd_arena_restore(lft_arena(), mark);

	/* A picture that would run past its block is not one. */
	{
		const reading damaged = read_counted(t, picture_file(
													picture_claiming("image/png", str(""), filler(1000, 0x89), 5000)));
		DD_EXPECT(t, damaged.result->success != 0);
		DD_EXPECT_EQ_U64(t, 0, lf_media_scan_pictures(damaged.result).len);
		DD_EXPECT_STR(t, "After the picture", text_of(damaged.result, damaged.result->properties.title));
	}
	lft_end(t);
}

/* Ten frames without a sample count in STREAMINFO, the last of 1000 samples; rate_code 0 takes STREAMINFO's rate. */
static dd_view_u8 uncounted_flac(bool variable, uint32_t rate_code)
{
	lft_buf f = lft_builder();
	uint64_t i;

	lft_put_text(&f, "fLaC");
	lft_put(&f, lft_flac_block(0, streaminfo_of(44100, 2, 16, 0, variable ? 1000 : 4096, 4096), true));
	for (i = 0; i < 9; ++i)
	{
		lft_put(&f, flac_frame_of(variable, variable ? i * 4096 : i, 4096, 300, rate_code));
	}
	lft_put(&f, flac_frame_of(variable, variable ? 9 * 4096 : 9, 1000, 300, rate_code));
	return lft_buf_view(&f);
}

static void media_flac_without_a_sample_count_finds_where_the_last_frame_ends(dd_test* t)
{
	const double played = (9.0 * 4096 + 1000) / 44100;
	const lf_media_scan_result* fixed;
	const lf_media_scan_result* other;

	lft_begin(t);
	fixed = scan(t, uncounted_flac(false, 0));
	DD_EXPECT(t, close_to(only_stream(t, fixed)->duration, played));
	DD_EXPECT(t, fixed->complete != 0);

	/* A header that names its rate must name STREAMINFO's: 44.1 kHz is code 9. */
	DD_EXPECT(t, close_to(only_stream(t, scan(t, uncounted_flac(true, 9)))->duration, played));

	/* Frames that do not agree with STREAMINFO are not this stream's: the duration stays unknown. */
	other = scan(t, uncounted_flac(false, 10));
	DD_EXPECT(t, other->success != 0);
	DD_EXPECT_NEAR(t, 0.0, only_stream(t, other)->duration, 0.0);
	DD_EXPECT(t, other->complete == 0);

	/* An ID3v1 tag after the frames is passed over. */
	DD_EXPECT(t,
	          close_to(only_stream(t, scan(t, lft_cat(2, uncounted_flac(false, 0), id3v1_tag("Title", ""))))->duration,
	                   played));
	lft_end(t);
}

static void media_flac_after_an_id3v2_tag(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	s = scan(t, lft_cat(4, id3v2_tag(3, text_frame(3, "TIT2", "ID3 title")), lft_str("fLaC"),
	                    lft_flac_block(0, streaminfo(48000, 1, 24, 96000), true), flac_frame(false, 0, 4096)));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_FLAC, s->format);
	DD_EXPECT(t, close_to(only_stream(t, s)->duration, 2.0));
	DD_EXPECT_EQ_U64(t, 24, only_stream(t, s)->audio.bits_per_sample);
	DD_EXPECT_STR(t, "ID3 title", text_of(s, s->properties.title));
	lft_end(t);
}

static void media_flac_refuses_a_stream_that_does_not_begin_with_streaminfo(dd_test* t)
{
	static const char* const x[] = {"TITLE=x"};
	dd_view_u8 info;
	dd_view_u8 whole;
	const lf_media_scan_result* s;

	lft_begin(t);
	DD_EXPECT(t, scan(t, lft_cat(3, lft_str("fLaC"), lft_flac_block(4, vorbis_comment(x, 1), false),
	                             lft_flac_block(0, streaminfo(44100, 2, 16, 44100), true)))
	                     ->success == 0);

	info = streaminfo(44100, 2, 16, 44100);
	DD_EXPECT(t,
	          scan(t, lft_cat(3, lft_str("fLaC"), lft_flac_block(0, lft_cut(info, info.len - 1), true), lft_zeros(100)))
	                  ->success == 0);

	whole = lft_cat(2, lft_str("fLaC"), lft_flac_block(0, streaminfo(44100, 2, 16, 44100), true));
	s = scan(t, lft_cut(whole, whole.len - 1));
	DD_EXPECT(t, s->success == 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_FLAC, s->format);
	lft_end(t);
}

static void media_flac_lists_its_metadata_blocks(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	s = inspect(t, lft_cat(5, lft_str("fLaC"), lft_flac_block(0, streaminfo(44100, 2, 16, 441000), false),
	                       lft_flac_block(3, filler(18, 0), false), lft_flac_block(1, filler(10, 0), true),
	                       flac_frame(false, 0, 4096)));
	DD_EXPECT_STR(t, "offset 4, 34 bytes", row(s, "STREAMINFO"));
	DD_EXPECT_STR(t, "offset 42, 18 bytes", row(s, "SEEKTABLE"));
	DD_EXPECT_STR(t, "offset 64, 10 bytes, last", row(s, "PADDING"));
	DD_EXPECT_STR(t, "441000, from STREAMINFO", row(s, "Samples"));
	lft_end(t);
}

static void media_flac_cut_short_or_damaged_is_read_or_refused_and_what_is_read_holds_together(dd_test* t)
{
	static const char* const fields[] = {"TITLE=Title", "ARTIST=Artist"};
	lft_buf f;
	size_t marks[4];
	uint64_t i;

	lft_begin(t);
	f = lft_builder();
	lft_put_text(&f, "fLaC");
	lft_put(&f, lft_flac_block(0, streaminfo(44100, 2, 16, 0), false));
	marks[0] = f.len;
	lft_put(&f, lft_flac_block(4, vorbis_comment(fields, 2), false));
	marks[1] = f.len;
	lft_put(&f, lft_flac_block(6, picture("image/jpeg", "", filler(50, 0xD8)), false));
	marks[2] = f.len;
	lft_put(&f, lft_flac_block(1, filler(20, 0), true));
	marks[3] = f.len;
	for (i = 0; i < 4; ++i)
	{
		lft_put(&f, flac_frame_of(false, i, i == 3 ? 100 : 4096, 100, 0));
	}

	check_cut_short(t, lft_buf_view(&f), marks, 4);
	check_corrupted(t, lft_buf_view(&f), 0, marks[3] + 20);
	check_corrupted(t, lft_buf_view(&f), f.len - 120, f.len);
	lft_end(t);
}

static void media_flac_reads_a_large_file_s_metadata_and_its_last_frame_and_nothing_between(dd_test* t)
{
	static const char* const title[] = {"TITLE=Title"};
	lft_buf f;
	reading r;
	uint64_t i;

	lft_begin(t);
	f = lft_builder();
	lft_put_text(&f, "fLaC");
	lft_put(&f, lft_flac_block(0, streaminfo(44100, 2, 16, 0), false));
	lft_put(&f, lft_flac_block(1, filler(256 * 1024, 0), false));
	lft_put(&f, lft_flac_block(4, vorbis_comment(title, 1), true));
	for (i = 0; i < 200; ++i)
	{
		lft_put(&f, flac_frame_of(false, i, 4096, 8000, 0));
	}

	r = read_counted(t, lft_buf_view(&f));
	DD_EXPECT(t, close_to(only_stream(t, r.result)->duration, 200.0 * 4096 / 44100));
	DD_EXPECT_EQ_U64(t, 3, r.reads);
	lft_end(t);
}

/* ---- Ogg tests
   -------------------------------------------------------------------------------------------------------- */

static void media_ogg_reads_a_vorbis_stream_its_headers_comments_and_last_granule_position(dd_test* t)
{
	static const char* const fields[] = {"TITLE=Ogg title", "ARTIST=Ogg artist"};
	ogg_writer w = ogg_stream(0x12345678);
	const lf_media_scan_result* s;
	const lf_media_stream* a;

	lft_begin(t);
	s = scan(t, vorbis_stream(&w, 44100, 132300, fields, 2));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_OGG, s->format);
	DD_EXPECT_STR(t, "Ogg", text_of(s, s->brand));

	a = only_stream(t, s);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, a->kind);
	/* FFmpeg numbers Ogg streams in the order they begin, whatever their serial numbers. */
	DD_EXPECT_EQ_U64(t, 0, a->id);
	DD_EXPECT_STR(t, "vorbis", text_of(s, a->codec));
	DD_EXPECT_EQ_U64(t, 44100, a->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, a->audio.channels);
	DD_EXPECT_EQ_U64(t, 0, a->audio.bits_per_sample);
	DD_EXPECT_EQ_U64(t, 128000, a->bit_rate);
	DD_EXPECT(t, close_to(a->duration, 3.0));
	DD_EXPECT(t, close_to(s->duration, 3.0));
	DD_EXPECT(t, s->complete != 0);
	DD_EXPECT_STR(t, "Ogg title", text_of(s, s->properties.title));
	DD_EXPECT_STR(t, "Ogg artist", text_of(s, s->properties.artist));
	lft_end(t);
}

/* As libopus lays a stream out: granule positions count the samples decoded, the pre-skip among them, so three seconds
   and a pre-skip of 312 end at 144312, on a page of their own. */
static dd_view_u8 opus_file(uint64_t start)
{
	static const char* const title[] = {"TITLE=Opus title"};
	ogg_writer w = ogg_stream(77);
	lft_buf file = lft_builder();
	uint64_t p;

	lft_put(&file, ogg_one(&w, opus_head(2, 312), 0, false));
	lft_put(&file, ogg_one(&w, opus_tags(title, 1), 0, false));
	for (p = 1; p <= 3; ++p)
	{
		lft_put(&file, ogg_repeated(&w, opus_packet(), 50, start + p * 48000, false));
	}
	lft_put(&file, ogg_one(&w, opus_packet(), start + 144312, true));
	return lft_buf_view(&file);
}

static void media_ogg_times_opus_at_48_khz_without_its_pre_skip_from_where_its_first_page_starts_it(dd_test* t)
{
	const lf_media_scan_result* s;
	const lf_media_stream* a;

	lft_begin(t);
	s = scan(t, opus_file(0));
	a = only_stream(t, s);
	DD_EXPECT_STR(t, "opus", text_of(s, a->codec));
	DD_EXPECT_EQ_U64(t, 48000, a->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, a->audio.channels);
	DD_EXPECT(t, close_to(a->duration, 3.0));
	DD_EXPECT_STR(t, "Opus title", text_of(s, s->properties.title));

	/* A stream whose first page begins a second in is timed from there. */
	DD_EXPECT(t, close_to(only_stream(t, scan(t, opus_file(48000)))->duration, 3.0));
	lft_end(t);
}

static void media_ogg_reads_flac_in_ogg(dd_test* t)
{
	const lf_media_scan_result* s;
	const lf_media_stream* a;

	lft_begin(t);
	s = scan(t, ogg_flac_file());
	a = only_stream(t, s);
	DD_EXPECT_STR(t, "flac", text_of(s, a->codec));
	DD_EXPECT_EQ_U64(t, 44100, a->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 24, a->audio.bits_per_sample);
	DD_EXPECT(t, close_to(a->duration, 2.0));
	DD_EXPECT_STR(t, "Ogg FLAC", text_of(s, s->properties.title));
	lft_end(t);
}

/* FLAC in Ogg with a picture after its Vorbis comment, the two headers on one page. */
static dd_view_u8 pictured_ogg_flac(dd_view_u8 image, size_t claimed)
{
	static const char* const title[] = {"TITLE=Pictured"};
	ogg_writer w = ogg_stream(8);
	lft_buf file = lft_builder();

	lft_put(&file, ogg_one(&w, ogg_flac_head(2), 0, false));
	lft_put(&file,
	        ogg_two(&w, lft_flac_block(4, vorbis_comment(title, 1), false), 0,
	                lft_flac_block(6, picture_claiming("image/png", str("Cover"), image, claimed), true), 0, false));
	lft_put(&file, ogg_one(&w, flac_frame_of(false, 0, 4096, 500, 0), 44100, true));
	return lft_buf_view(&file);
}

/* Where needle first lies in haystack; SIZE_MAX when it does not. */
static size_t find_bytes(dd_view_u8 haystack, dd_view_u8 needle)
{
	size_t i;
	for (i = 0; needle.len != 0 && i + needle.len <= haystack.len; ++i)
	{
		if (memcmp(haystack.p + i, needle.p, needle.len) == 0)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static void media_ogg_locates_a_flac_picture_that_lies_whole_on_its_page(dd_test* t)
{
	dd_view_u8 image;
	dd_view_u8 file;
	dd_view_u8 large;
	const lf_media_scan_result* s;
	const lf_media_scan_result* split;
	lf_embedded_image_list pictures;
	lf_embedded_image_list split_pictures;

	lft_begin(t);
	image = filler(500, 0xA5);
	file = pictured_ogg_flac(image, image.len);
	s = scan(t, file);
	DD_EXPECT_STR(t, "Pictured", text_of(s, s->properties.title));
	pictures = lf_media_scan_pictures(s);
	DD_EXPECT_EQ_U64(t, 1, pictures.len);
	if (pictures.len != 0)
	{
		DD_EXPECT_EQ_U64(t, find_bytes(file, image), pictures.p[0].location.offset);
		DD_EXPECT_EQ_U64(t, image.len, pictures.p[0].location.size);
		DD_EXPECT_EQ_U64(t, 0, pictures.p[0].data.len);
		DD_EXPECT_STR(t, "Cover", text_of(s, pictures.p[0].description));
	}

	/* One that would run past its packet is not a picture. */
	DD_EXPECT_EQ_U64(t, 0, lf_media_scan_pictures(scan(t, pictured_ogg_flac(image, 5000))).len);

	/* One whose packet runs across pages is not one run of bytes in the file: its image is copied. */
	large = filler(100000, 0xA5);
	split = scan(t, pictured_ogg_flac(large, large.len));
	split_pictures = lf_media_scan_pictures(split);
	DD_EXPECT_EQ_U64(t, 1, split_pictures.len);
	if (split_pictures.len != 0)
	{
		DD_EXPECT_EQ_U64(t, 0, split_pictures.p[0].location.size);
		DD_EXPECT_BYTES(t, large, dd_block_bytes(&split->block, split_pictures.p[0].data));
	}
	lft_end(t);
}

static void media_ogg_reads_theora_and_vorbis_together_timed_by_the_longer(dd_test* t)
{
	const lf_media_scan_result* s;
	lf_media_stream_list streams;

	lft_begin(t);
	s = scan(t, theora_vorbis_file());
	DD_EXPECT(t, s->success != 0);
	streams = lf_media_scan_streams(s);
	DD_EXPECT_EQ_U64(t, 2, streams.len);
	if (streams.len == 2)
	{
		const lf_media_stream* v = &streams.p[0];
		const lf_media_stream* a = &streams.p[1];

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_VIDEO, v->kind);
		DD_EXPECT_EQ_U64(t, 0, v->id);
		DD_EXPECT_STR(t, "theora", text_of(s, v->codec));
		DD_EXPECT_EQ_U64(t, 320, v->video.width);
		DD_EXPECT_EQ_U64(t, 240, v->video.height);
		DD_EXPECT(t, close_to(v->video.frame_rate, 25.0));
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, v->video.chroma);
		DD_EXPECT_EQ_U64(t, 8, v->video.bit_depth);
		DD_EXPECT(t, close_to(v->duration, 3.0));

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, a->kind);
		DD_EXPECT_EQ_U64(t, 1, a->id);
		DD_EXPECT_STR(t, "vorbis", text_of(s, a->codec));
		DD_EXPECT(t, close_to(a->duration, 3.5));
	}
	DD_EXPECT(t, close_to(s->duration, 3.5));
	DD_EXPECT(t, s->complete != 0);
	DD_EXPECT_STR(t, "Film", text_of(s, s->properties.title));
	lft_end(t);
}

static void media_ogg_counts_a_skeleton_stream_but_does_not_list_it(dd_test* t)
{
	/* The Vorbis stream's first page: its header, one lacing value and the 30 bytes of its identification header. */
	const size_t audio_headers = 27 + 1 + 30;
	ogg_writer skeleton = ogg_stream(1);
	ogg_writer w = ogg_stream(2);
	dd_view_u8 audio;
	lft_buf file;
	const lf_media_scan_result* s;
	const lf_media_stream* a;

	lft_begin(t);
	/* The Skeleton's first page, then the Vorbis stream's; the Skeleton ends after the headers. */
	file = lft_builder();
	lft_put(&file,
	        ogg_one(&skeleton, lft_cat(4, lft_lit("fishead\0", 8), lft_le16(3), lft_le16(0), lft_zeros(52)), 0, false));
	audio = vorbis_stream(&w, 44100, 44100, NULL, 0);
	lft_put(&file, lft_cut(audio, audio_headers));
	lft_put(&file, ogg_one(&skeleton, lft_zeros(0), 0, true));
	lft_put(&file, lft_from(audio, audio_headers));

	s = scan(t, lft_buf_view(&file));
	a = only_stream(t, s);
	DD_EXPECT_STR(t, "vorbis", text_of(s, a->codec));
	DD_EXPECT_EQ_U64(t, 1, a->id);
	DD_EXPECT(t, close_to(a->duration, 1.0));
	lft_end(t);
}

static void media_ogg_puts_together_a_comment_packet_that_spans_pages(dd_test* t)
{
	ogg_writer w = ogg_stream(9);
	dd_view_u8 field;
	const char* fields[2];
	const lf_media_scan_result* s;

	lft_begin(t);
	/* DESCRIPTION= and a hundred thousand characters, ended for the comment builder. */
	field = lft_cat(3, lft_str("DESCRIPTION="), lft_fill(100000, 'd'), lft_zeros(1));
	fields[0] = "TITLE=Long";
	fields[1] = field.p != NULL ? (const char*)field.p : "";
	s = scan(t, vorbis_stream(&w, 44100, 88200, fields, 2));
	DD_EXPECT_STR(t, "Long", text_of(s, s->properties.title));
	DD_EXPECT(t, has_tag(s, dd_string_of_bytes(lft_cut(lft_from(field, 12), 100000))));
	DD_EXPECT(t, close_to(only_stream(t, s)->duration, 2.0));
	lft_end(t);
}

static void media_ogg_passes_over_a_page_whose_crc_does_not_match(dd_test* t)
{
	static const char* const title[] = {"TITLE=Lost"};
	/* The comment page, the second. */
	const size_t second_page = 27 + 1 + 30;
	ogg_writer w = ogg_stream(3);
	dd_view_u8 file;
	const lf_media_scan_result* s;

	lft_begin(t);
	file = vorbis_stream(&w, 44100, 132300, title, 1);

	/* Damaged, its stream keeps its format and its duration, not its tags. */
	s = scan(t, lft_with_byte(file, second_page + 40, file.p[second_page + 40] ^ 0xFFu));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 0, text_of(s, s->properties.title).len);
	DD_EXPECT(t, close_to(only_stream(t, s)->duration, 3.0));

	/* The last page damaged: the page before it says how far the stream got. */
	DD_EXPECT(t, close_to(only_stream(t, scan(t, lft_with_byte(file, file.len - 10, file.p[file.len - 10] ^ 0xFFu)))
	                          ->duration,
	                      2.0));
	lft_end(t);
}

static void media_ogg_cut_short_keeps_what_its_whole_pages_say(dd_test* t)
{
	static const char* const title[] = {"TITLE=Cut"};
	ogg_writer w = ogg_stream(4);
	ogg_writer h = ogg_stream(4);
	dd_view_u8 file;
	const lf_media_scan_result* cut;
	const lf_media_scan_result* bare;

	lft_begin(t);
	file = vorbis_stream(&w, 44100, 132300, title, 1);

	/* Cut inside the last page: the page before it ends at two seconds. */
	cut = scan(t, lft_cut(file, file.len - 50));
	DD_EXPECT(t, cut->success != 0);
	DD_EXPECT(t, close_to(only_stream(t, cut)->duration, 2.0));

	/* Cut after the headers: the stream is described, but not for how long it plays. */
	bare = scan(t, vorbis_stream_of(&h, 44100, 0, title, 1, 0));
	DD_EXPECT(t, bare->success != 0);
	DD_EXPECT_NEAR(t, 0.0, only_stream(t, bare)->duration, 0.0);
	DD_EXPECT(t, bare->complete == 0);
	DD_EXPECT_STR(t, "Cut", text_of(bare, bare->properties.title));
	lft_end(t);
}

static void media_ogg_describes_the_first_link_of_a_chained_file(dd_test* t)
{
	static const char* const first_title[] = {"TITLE=First"};
	static const char* const second_title[] = {"TITLE=Second"};
	ogg_writer first = ogg_stream(10);
	ogg_writer second = ogg_stream(11);
	ogg_writer once = ogg_stream(12);
	ogg_writer again = ogg_stream(12);
	dd_view_u8 file;
	dd_view_u8 twice;
	const lf_media_scan_result* s;
	const lf_media_stream* a;
	lf_structure_row_list rows;
	bool chained = false;
	size_t i;

	lft_begin(t);
	file = vorbis_stream(&first, 44100, 88200, first_title, 1);
	file = lft_cat(2, file, vorbis_stream(&second, 22050, 66150, second_title, 1));

	s = inspect(t, file);
	DD_EXPECT(t, s->success != 0);
	a = only_stream(t, s);
	DD_EXPECT_EQ_U64(t, 44100, a->audio.sample_rate);
	DD_EXPECT_STR(t, "First", text_of(s, s->properties.title));
	/* How long the links play together is not in their last pages. */
	DD_EXPECT_NEAR(t, 0.0, a->duration, 0.0);
	DD_EXPECT(t, s->complete == 0);
	rows = lf_media_scan_structure(s);
	for (i = 0; i < rows.len; ++i)
	{
		chained = chained || dd_string_eq(text_of(s, rows.p[i].key), str("Chained"));
	}
	DD_EXPECT(t, chained);

	/* Links joined end to end may reuse a serial number: the later link's first page gives it away. */
	twice = vorbis_stream(&once, 44100, 88200, NULL, 0);
	twice = lft_cat(2, twice, vorbis_stream(&again, 44100, 88200, NULL, 0));
	DD_EXPECT_NEAR(t, 0.0, only_stream(t, scan(t, twice))->duration, 0.0);
	lft_end(t);
}

/* Every page searched every stream begun so far, so a file of nothing but beginning pages cost the square of their
   number. As FFmpeg does by default, the scan reads the first thousand streams. */
static void media_ogg_reads_at_most_a_thousand_logical_streams(dd_test* t)
{
	lft_buf file;
	dd_view_u8 id;
	const lf_media_scan_result* s;
	lf_media_stream_list streams;
	uint32_t serial;

	lft_begin(t);
	id = lft_cat(2, lft_lit("\x01video", 6), lft_zeros(50));
	file = lft_builder();
	for (serial = 1; serial <= 1500; ++serial)
	{
		ogg_writer w = ogg_stream(serial);
		lft_put(&file, ogg_one(&w, id, 0, false));
	}

	s = scan(t, lft_buf_view(&file));
	streams = lf_media_scan_streams(s);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, streams.len != 0);
	DD_EXPECT(t, streams.len <= 1000);
	lft_end(t);
}

static void media_ogg_reads_speex_and_a_stream_it_does_not_know_as_data(dd_test* t)
{
	static const char* const title[] = {"TITLE=Speech"};
	ogg_writer speex = ogg_stream(20);
	ogg_writer other = ogg_stream(21);
	lft_buf file;
	const lf_media_scan_result* s;
	lf_media_stream_list streams;

	lft_begin(t);
	file = lft_builder();
	lft_put(&file, ogg_one(&speex, speex_header(16000, 1), 0, false));
	lft_put(&file, ogg_one(&other, lft_cat(2, lft_lit("\x01video", 6), lft_zeros(50)), 0, false));
	lft_put(&file, ogg_one(&speex, vorbis_comment(title, 1), 0, false));
	lft_put(&file, ogg_two(&speex, filler(40, 0x10), 16000, filler(40, 0x10), 32000, true));
	lft_put(&file, ogg_one(&other, filler(40, 0x10), 100, true));

	s = scan(t, lft_buf_view(&file));
	streams = lf_media_scan_streams(s);
	DD_EXPECT_EQ_U64(t, 2, streams.len);
	if (streams.len == 2)
	{
		DD_EXPECT_STR(t, "speex", text_of(s, streams.p[0].codec));
		DD_EXPECT_EQ_U64(t, 16000, streams.p[0].audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 1, streams.p[0].audio.channels);
		DD_EXPECT(t, close_to(streams.p[0].duration, 2.0));
		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_DATA, streams.p[1].kind);
		DD_EXPECT_EQ_U64(t, 0, text_of(s, streams.p[1].codec).len);
		DD_EXPECT_EQ_U64(t, 1, streams.p[1].id);
	}
	DD_EXPECT_STR(t, "Speech", text_of(s, s->properties.title));
	lft_end(t);
}

static void media_ogg_refuses_a_file_whose_first_pages_begin_no_stream(dd_test* t)
{
	ogg_writer w = ogg_stream(6);
	const lf_media_scan_result* s;

	lft_begin(t);
	w.begun = true;
	s = scan(t, ogg_one(&w, filler(100, 0x55), 1000, true));
	DD_EXPECT(t, s->success == 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_OGG, s->format);
	lft_end(t);
}

static void media_ogg_cut_short_or_damaged_is_read_or_refused_and_what_is_read_holds_together(dd_test* t)
{
	static const char* const fields[] = {"TITLE=T", "ARTIST=A"};
	static const size_t both_marks[] = {42 + 28, 2 * 28 + 42 + 30, 600};
	static const size_t flac_marks[] = {79, 160};
	ogg_writer opus = ogg_stream(30);
	lft_buf file;
	size_t marks[2];
	uint64_t p;
	dd_view_u8 both;
	dd_view_u8 flac;

	lft_begin(t);
	file = lft_builder();
	lft_put(&file, ogg_one(&opus, opus_head(2, 312), 0, false));
	marks[0] = file.len;
	lft_put(&file, ogg_one(&opus, opus_tags(fields, 2), 0, false));
	marks[1] = file.len;
	for (p = 1; p <= 2; ++p)
	{
		lft_put(&file, ogg_repeated(&opus, opus_packet(), 5, p * 4800 + 312, p == 2));
	}

	check_cut_short(t, lft_buf_view(&file), marks, 2);
	check_corrupted(t, lft_buf_view(&file), 0, marks[1] + 40);
	check_corrupted(t, lft_buf_view(&file), file.len - 60, file.len);

	/* Two streams, and FLAC in Ogg, near their ends and their headers. */
	both = theora_vorbis_file();
	check_cut_short(t, both, both_marks, 3);
	check_corrupted(t, both, 0, 160);

	flac = ogg_flac_file();
	check_cut_short(t, flac, flac_marks, 2);
	check_corrupted(t, flac, 0, 140);
	lft_end(t);
}

static void media_ogg_reads_a_large_file_s_first_and_last_pages_and_nothing_between(dd_test* t)
{
	static const char* const title[] = {"TITLE=Long"};
	ogg_writer w = ogg_stream(40);
	dd_view_u8 file;
	reading r;

	lft_begin(t);
	file = vorbis_stream_of(&w, 44100, 44100 * 60, title, 1, 1000);
	DD_EXPECT(t, file.len > 1000000);

	r = read_counted(t, file);
	DD_EXPECT(t, close_to(only_stream(t, r.result)->duration, 60.0));
	DD_EXPECT_EQ_U64(t, 2, r.reads);
	lft_end(t);
}

static const dd_test_case media_audio_files_cases[] = {
	{"media_mp3_times_a_constant_bit_rate_stream_by_its_first_frame_s_bit_rate",
     media_mp3_times_a_constant_bit_rate_stream_by_its_first_frame_s_bit_rate},
	{"media_mp3_counts_an_xing_header_s_frames_less_the_lame_tag_s_delay_and_padding",
     media_mp3_counts_an_xing_header_s_frames_less_the_lame_tag_s_delay_and_padding},
	{"media_mp3_takes_itunes_gapless_figures_where_no_lame_tag_gives_a_delay_and_padding",
     media_mp3_takes_itunes_gapless_figures_where_no_lame_tag_gives_a_delay_and_padding},
	{"media_mp3_counts_an_info_header_s_frames_at_the_frames_own_bit_rate",
     media_mp3_counts_an_info_header_s_frames_at_the_frames_own_bit_rate},
	{"media_mp3_counts_a_vbri_header_s_frames", media_mp3_counts_a_vbri_header_s_frames},
	{"media_mp3_finds_the_xing_header_of_an_mpeg_2_mono_stream_after_its_shorter_side_information",
     media_mp3_finds_the_xing_header_of_an_mpeg_2_mono_stream_after_its_shorter_side_information},
	{"media_mp3_reads_layers_i_and_ii_whose_first_frames_hold_no_xing_header",
     media_mp3_reads_layers_i_and_ii_whose_first_frames_hold_no_xing_header},
	{"media_mp3_skips_junk_before_the_first_frame_as_far_as_ffmpeg_looks",
     media_mp3_skips_junk_before_the_first_frame_as_far_as_ffmpeg_looks},
	{"media_mp3_does_not_count_the_tags_at_the_end_as_audio", media_mp3_does_not_count_the_tags_at_the_end_as_audio},
	{"media_mp3_does_not_trust_the_frame_count_of_streams_joined_together",
     media_mp3_does_not_trust_the_frame_count_of_streams_joined_together},
	{"media_mp3_reads_a_stream_of_one_frame", media_mp3_reads_a_stream_of_one_frame},
	{"media_mp3_keeps_the_xmp_packet_read_packet_finds", media_mp3_keeps_the_xmp_packet_read_packet_finds},
	{"media_mp3_lists_its_structure", media_mp3_lists_its_structure},
	{"media_mp3_cut_short_or_damaged_is_read_or_refused_and_what_is_read_holds_together",
     media_mp3_cut_short_or_damaged_is_read_or_refused_and_what_is_read_holds_together},
	{"media_mp3_reads_the_ends_of_a_large_file_and_nothing_between",
     media_mp3_reads_the_ends_of_a_large_file_and_nothing_between},
	{"media_flac_reads_streaminfo_the_vorbis_comment_and_a_picture_it_locates",
     media_flac_reads_streaminfo_the_vorbis_comment_and_a_picture_it_locates},
	{"media_flac_locates_a_large_picture_from_the_head_of_its_block",
     media_flac_locates_a_large_picture_from_the_head_of_its_block},
	{"media_flac_without_a_sample_count_finds_where_the_last_frame_ends",
     media_flac_without_a_sample_count_finds_where_the_last_frame_ends},
	{"media_flac_after_an_id3v2_tag", media_flac_after_an_id3v2_tag},
	{"media_flac_refuses_a_stream_that_does_not_begin_with_streaminfo",
     media_flac_refuses_a_stream_that_does_not_begin_with_streaminfo},
	{"media_flac_lists_its_metadata_blocks", media_flac_lists_its_metadata_blocks},
	{"media_flac_cut_short_or_damaged_is_read_or_refused_and_what_is_read_holds_together",
     media_flac_cut_short_or_damaged_is_read_or_refused_and_what_is_read_holds_together},
	{"media_flac_reads_a_large_file_s_metadata_and_its_last_frame_and_nothing_between",
     media_flac_reads_a_large_file_s_metadata_and_its_last_frame_and_nothing_between},
	{"media_ogg_reads_a_vorbis_stream_its_headers_comments_and_last_granule_position",
     media_ogg_reads_a_vorbis_stream_its_headers_comments_and_last_granule_position},
	{"media_ogg_times_opus_at_48_khz_without_its_pre_skip_from_where_its_first_page_starts_it",
     media_ogg_times_opus_at_48_khz_without_its_pre_skip_from_where_its_first_page_starts_it},
	{"media_ogg_reads_flac_in_ogg", media_ogg_reads_flac_in_ogg},
	{"media_ogg_locates_a_flac_picture_that_lies_whole_on_its_page",
     media_ogg_locates_a_flac_picture_that_lies_whole_on_its_page},
	{"media_ogg_reads_theora_and_vorbis_together_timed_by_the_longer",
     media_ogg_reads_theora_and_vorbis_together_timed_by_the_longer},
	{"media_ogg_counts_a_skeleton_stream_but_does_not_list_it",
     media_ogg_counts_a_skeleton_stream_but_does_not_list_it},
	{"media_ogg_puts_together_a_comment_packet_that_spans_pages",
     media_ogg_puts_together_a_comment_packet_that_spans_pages},
	{"media_ogg_passes_over_a_page_whose_crc_does_not_match", media_ogg_passes_over_a_page_whose_crc_does_not_match},
	{"media_ogg_cut_short_keeps_what_its_whole_pages_say", media_ogg_cut_short_keeps_what_its_whole_pages_say},
	{"media_ogg_describes_the_first_link_of_a_chained_file", media_ogg_describes_the_first_link_of_a_chained_file},
	{"media_ogg_reads_at_most_a_thousand_logical_streams", media_ogg_reads_at_most_a_thousand_logical_streams},
	{"media_ogg_reads_speex_and_a_stream_it_does_not_know_as_data",
     media_ogg_reads_speex_and_a_stream_it_does_not_know_as_data},
	{"media_ogg_refuses_a_file_whose_first_pages_begin_no_stream",
     media_ogg_refuses_a_file_whose_first_pages_begin_no_stream},
	{"media_ogg_cut_short_or_damaged_is_read_or_refused_and_what_is_read_holds_together",
     media_ogg_cut_short_or_damaged_is_read_or_refused_and_what_is_read_holds_together},
	{"media_ogg_reads_a_large_file_s_first_and_last_pages_and_nothing_between",
     media_ogg_reads_a_large_file_s_first_and_last_pages_and_nothing_between},
};

const dd_test_suite lf_media_audio_files_suite = {"media_audio_files", media_audio_files_cases,
                                                  sizeof media_audio_files_cases / sizeof media_audio_files_cases[0]};
