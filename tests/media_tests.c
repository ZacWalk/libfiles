// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The media scan: streams, duration, tags and properties of audio and video containers built byte by byte -
// RIFF WAVE, MPEG audio behind an ID3v2 tag, FLAC's STREAMINFO, an ISO base media movie header - a file cut short, and
// the result packed into a buffer too small for it and from an allocator with each allocation refused in turn; and the
// scan's front: container detection, the pixel format names, the text rules, star scales and dates every scanner
// shares, and how a scan is finished.

#include "lf_test_support.h"

#include "media_internal.h"

#include "libfiles/identify.h"
#include "libfiles/media.h"

#include <string.h>

/* Scans bytes with a pack from the test's allocator; the caller frees *out. */
static dd_status scan_media(dd_test* t, dd_view_u8 bytes, const lf_media_scan_result** out)
{
	lft_file f;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	dd_status status;

	lft_file_init(&f, bytes);
	lft_scratch_init(&scratch, t);
	status = lf_scan_media(&f.reader, NULL, &scratch, &pack, out, NULL);
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	return status;
}

static const lf_media_stream* first_stream(const lf_media_scan_result* m)
{
	const lf_media_stream_list streams = lf_media_scan_streams(m);
	return streams.len != 0 ? &streams.p[0] : NULL;
}

static void wav_stream(dd_test* t)
{
	lft_buf file;
	const lf_media_scan_result* m = NULL;

	lft_buf_init(&file, t->alloc);
	lft_wav(&file, 48000, 2, 16, 48000 * 4 * 2);
	if (lft_buf_ok(t, &file) && DD_EXPECT_OK(t, scan_media(t, lft_buf_view(&file), &m)))
	{
		const lf_media_stream* s = first_stream(m);
		DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_WAV, m->format);
		DD_EXPECT_EQ_U64(t, 1, m->success);
		DD_EXPECT_NEAR(t, 2.0, m->duration, 0.001);
		DD_EXPECT_EQ_U64(t, 1, lf_media_scan_streams(m).len);
		if (DD_EXPECT(t, s != NULL))
		{
			DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, s->kind);
			DD_EXPECT_EQ_U64(t, 48000, s->audio.sample_rate);
			DD_EXPECT_EQ_U64(t, 2, s->audio.channels);
			DD_EXPECT_EQ_U64(t, 16, s->audio.bits_per_sample);
			DD_EXPECT_STR(t, "pcm", lft_block_text(&m->block, s->codec));
		}
		dd_block_free(&m->block, t->alloc);
	}
	lft_buf_free(&file);
}

static void build_mp3(lft_buf* file)
{
	const size_t tag = lft_id3_begin(file);
	lft_id3_text(file, "TIT2", "Song");
	lft_id3_text(file, "TPE1", "Band");
	lft_id3_end(file, tag);
	lft_mp3_frames(file, 20);
}

static void mp3_with_id3(dd_test* t)
{
	lft_buf file;
	const lf_media_scan_result* m = NULL;

	lft_buf_init(&file, t->alloc);
	build_mp3(&file);
	if (lft_buf_ok(t, &file) && DD_EXPECT_OK(t, scan_media(t, lft_buf_view(&file), &m)))
	{
		const lf_media_stream* s = first_stream(m);
		const lf_media_tag_list tags = lf_media_scan_tags(m);
		size_t i;
		bool title_tag = false;

		DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_AUDIO, m->format);
		DD_EXPECT_EQ_U64(t, 1, m->success);
		DD_EXPECT_NEAR(t, 20.0 * 1152.0 / 44100.0, m->duration, 0.01);
		if (DD_EXPECT(t, s != NULL))
		{
			DD_EXPECT_STR(t, "mp3", lft_block_text(&m->block, s->codec));
			DD_EXPECT_EQ_U64(t, 44100, s->audio.sample_rate);
			DD_EXPECT_EQ_U64(t, 2, s->audio.channels);
		}
		DD_EXPECT_STR(t, "Song", lft_block_text(&m->block, m->properties.title));
		DD_EXPECT_STR(t, "Band", lft_block_text(&m->block, m->properties.artist));
		for (i = 0; i < tags.len; ++i)
		{
			if (dd_string_eq(lft_block_text(&m->block, tags.p[i].key), dd_string_cstr("TIT2")))
			{
				title_tag = dd_string_eq(lft_block_text(&m->block, tags.p[i].value), dd_string_cstr("Song"));
			}
		}
		DD_EXPECT(t, title_tag);
		dd_block_free(&m->block, t->alloc);
	}
	lft_buf_free(&file);
}

static void flac_stream_info(dd_test* t)
{
	lft_buf file;
	const lf_media_scan_result* m = NULL;
	const uint64_t packed = ((uint64_t)48000 << 44) | ((uint64_t)1 << 41) | ((uint64_t)15 << 36) | (uint64_t)96000;

	lft_buf_init(&file, t->alloc);
	lft_put_text(&file, "fLaC");
	lft_put_u8(&file, 0x80);
	lft_put_be24(&file, 34);
	lft_put_be16(&file, 4096);
	lft_put_be16(&file, 4096);
	lft_put_be24(&file, 0);
	lft_put_be24(&file, 0);
	lft_put_be64(&file, packed);
	lft_put_zeros(&file, 16);
	lft_put_zeros(&file, 64);
	if (lft_buf_ok(t, &file) && DD_EXPECT_OK(t, scan_media(t, lft_buf_view(&file), &m)))
	{
		const lf_media_stream* s = first_stream(m);
		DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_FLAC, m->format);
		DD_EXPECT_NEAR(t, 2.0, m->duration, 0.001);
		if (DD_EXPECT(t, s != NULL))
		{
			DD_EXPECT_STR(t, "flac", lft_block_text(&m->block, s->codec));
			DD_EXPECT_EQ_U64(t, 48000, s->audio.sample_rate);
			DD_EXPECT_EQ_U64(t, 2, s->audio.channels);
			DD_EXPECT_EQ_U64(t, 16, s->audio.bits_per_sample);
		}
		dd_block_free(&m->block, t->alloc);
	}
	lft_buf_free(&file);
}

static void mp4_movie_header(dd_test* t)
{
	static const uint32_t matrix[9] = {0x00010000u, 0, 0, 0, 0x00010000u, 0, 0, 0, 0x40000000u};
	lft_buf file;
	const lf_media_scan_result* m = NULL;
	size_t box;
	size_t moov;
	size_t i;

	lft_buf_init(&file, t->alloc);
	box = lft_box_begin(&file, "ftyp");
	lft_put_text(&file, "isom");
	lft_put_be32(&file, 0x200);
	lft_put_text(&file, "isommp41");
	lft_box_end(&file, box);
	moov = lft_box_begin(&file, "moov");
	box = lft_full_box_begin(&file, "mvhd", 0, 0);
	lft_put_be32(&file, 0);
	lft_put_be32(&file, 0);
	lft_put_be32(&file, 1000);
	lft_put_be32(&file, 3000);
	lft_put_be32(&file, 0x00010000u);
	lft_put_be16(&file, 0x0100);
	lft_put_zeros(&file, 10);
	for (i = 0; i < 9; ++i)
	{
		lft_put_be32(&file, matrix[i]);
	}
	lft_put_zeros(&file, 24);
	lft_put_be32(&file, 1);
	lft_box_end(&file, box);
	lft_box_end(&file, moov);
	if (lft_buf_ok(t, &file) && DD_EXPECT_OK(t, scan_media(t, lft_buf_view(&file), &m)))
	{
		DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MP4, m->format);
		DD_EXPECT_NEAR(t, 3.0, m->duration, 0.001);
		DD_EXPECT_STR(t, "isom", lft_block_text(&m->block, m->brand));
		DD_EXPECT_EQ_U64(t, 0, lf_media_scan_streams(m).len);
		dd_block_free(&m->block, t->alloc);
	}
	lft_buf_free(&file);
}

static void cut_short(dd_test* t)
{
	lft_buf file;
	const lf_media_scan_result* m = NULL;

	lft_buf_init(&file, t->alloc);
	lft_wav(&file, 8000, 1, 8, 8000);
	if (lft_buf_ok(t, &file) && DD_EXPECT_OK(t, scan_media(t, dd_view_u8_make(file.p, 30), &m)))
	{
		/* What the signature says stands; what is missing is the result's error, not the call's. */
		DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_WAV, m->format);
		DD_EXPECT(t, m->error.status != (uint32_t)DD_OK);
		dd_block_free(&m->block, t->alloc);
	}
	lft_buf_free(&file);
}

static void pack_too_small(dd_test* t)
{
	lft_buf file;
	lft_file f;
	dd_arena scratch;
	uint64_t small[8];
	dd_pack pack;
	const lf_media_scan_result* m = NULL;

	lft_buf_init(&file, t->alloc);
	build_mp3(&file);
	if (lft_buf_ok(t, &file))
	{
		lft_file_init(&f, lft_buf_view(&file));
		lft_scratch_init(&scratch, t);
		pack = dd_pack_into(dd_slice_u8_make((uint8_t*)small, sizeof small));
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_scan_media(&f.reader, NULL, &scratch, &pack, &m, NULL));
		DD_EXPECT(t, m == NULL);
		DD_EXPECT(t, pack.needed > sizeof small);
		dd_arena_free(&scratch);
	}
	lft_buf_free(&file);
}

static dd_status scan_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const lft_buf* file = (const lft_buf*)ctx;
	lft_file f;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(alloc);
	const lf_media_scan_result* m = NULL;
	dd_status status;

	(void)t;
	lft_file_init(&f, lft_buf_view(file));
	dd_arena_init_growable(&scratch, alloc, 4096);
	status = lf_scan_media(&f.reader, NULL, &scratch, &pack, &m, NULL);
	dd_arena_free(&scratch);
	if (status == DD_OK)
	{
		dd_block_free(&m->block, alloc);
	}
	return status;
}

static void refuse_each(dd_test* t)
{
	lft_buf file;

	lft_buf_init(&file, t->alloc);
	build_mp3(&file);
	if (lft_buf_ok(t, &file))
	{
		dd_test_refuse_each(t, scan_with, &file);
	}
	lft_buf_free(&file);
}

/* ---- Container detection, the pixel format names, the text rules, star scales and dates every scanner shares, and
   how a scan is finished.
   ------------------------------------------------------------------------ */

static lf_media_format detect(dd_view_u8 head)
{
	return lf_detect_media_format(head);
}

/* The bytes, padded with zeros to 64. */
static dd_view_u8 padded(dd_view_u8 b)
{
	return b.len < 64 ? lft_cat(2, b, lft_zeros(64 - b.len)) : b;
}

static dd_view_u8 transport_stream(size_t packet, size_t prefix, size_t count)
{
	const dd_slice_u8 b = lft_dup(lft_fill(packet * count, 0xFF));
	size_t i;
	for (i = 0; i < count; ++i)
	{
		lft_poke(b, i * packet + prefix, 0x47);
	}
	return lft_view(b);
}

static dd_string pixel_text(const lf_video_format* v)
{
	uint8_t text[LF_PICTURE_NAME_MAX];
	const size_t n = lf_video_format_pixel_format(v, dd_slice_u8_make(text, sizeof text));
	return dd_string_of_bytes(lft_bytes(text, n <= sizeof text ? n : 0));
}

static dd_string fourcc_text_of(uint32_t value)
{
	uint8_t text[32];
	const size_t n = lf_media_fourcc_text(value, dd_slice_u8_make(text, sizeof text));
	return dd_string_of_bytes(lft_bytes(text, n <= sizeof text ? n : 0));
}

static dd_string box_text_of(uint32_t value)
{
	uint8_t text[32];
	const size_t n = lf_media_box_type_text(value, dd_slice_u8_make(text, sizeof text));
	return dd_string_of_bytes(lft_bytes(text, n <= sizeof text ? n : 0));
}

static lf_date utc_date(int64_t seconds)
{
	lf_date d;
	memset(&d, 0, sizeof d);
	lf_utc_date_from_seconds(seconds, &d);
	return d;
}

/* A draft a test builds its streams in, in the test's arena; a spare when the arena refuses, the test failed. */
static lf_media_draft spare_draft;

static lf_media_draft* new_draft(void)
{
	lf_media_draft* d = (lf_media_draft*)dd_arena_alloc(lft_arena(), sizeof(lf_media_draft), _Alignof(lf_media_draft));
	if (d == NULL)
	{
		d = &spare_draft;
		memset(d, 0, sizeof *d);
	}
	return d;
}

static lf_media_stream_draft spare_stream;

static lf_media_stream_draft* add_stream(lf_media_draft* d, uint32_t kind, const char* codec, double duration)
{
	lf_media_stream_draft* s = lf_media_stream_push(lft_arena(), d);
	if (s == NULL)
	{
		s = &spare_stream;
	}
	s->kind = kind;
	s->codec = dd_string_cstr(codec);
	s->duration = duration;
	return s;
}

static const lf_media_scan_result no_media = {0};

static const lf_media_scan_result* scan_media_of(dd_test* t, dd_view_u8 file)
{
	const lf_media_scan_result* m = lft_scan_media(t, file, NULL);
	return m != NULL ? m : &no_media;
}

static void media_detection_tells_the_containers_apart(dd_test* t)
{
	lft_begin(t);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_WAV,
	                 (uint32_t)detect(padded(lft_cat(3, lft_str("RIFF"), lft_le32(100), lft_str("WAVE")))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_WAV,
	                 (uint32_t)detect(padded(lft_cat(3, lft_str("RF64"), lft_le32(0xFFFFFFFFu), lft_str("WAVE")))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_WAV,
	                 (uint32_t)detect(padded(lft_cat(3, lft_str("BW64"), lft_le32(0xFFFFFFFFu), lft_str("WAVE")))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_AVI,
	                 (uint32_t)detect(padded(lft_cat(3, lft_str("RIFF"), lft_le32(100), lft_str("AVI ")))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_AIFF,
	                 (uint32_t)detect(padded(lft_cat(3, lft_str("FORM"), lft_be32(100), lft_str("AIFF")))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_AIFF,
	                 (uint32_t)detect(padded(lft_cat(3, lft_str("FORM"), lft_be32(100), lft_str("AIFC")))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MATROSKA, (uint32_t)detect(padded(lft_u8s(4, 0x1A, 0x45, 0xDF, 0xA3))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_FLAC, (uint32_t)detect(padded(lft_str("fLaC"))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_OGG, (uint32_t)detect(padded(lft_str("OggS"))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_FLV,
	                 (uint32_t)detect(padded(lft_cat(3, lft_str("FLV"), lft_u8s(2, 1, 5), lft_be32(9)))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MP4, (uint32_t)detect(padded(lft_cat(2, lft_be32(24), lft_str("ftypisom")))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MP4, (uint32_t)detect(padded(lft_cat(2, lft_be32(20), lft_str("ftypqt  ")))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MP4, (uint32_t)detect(padded(lft_cat(2, lft_be32(8), lft_str("wide")))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_PS, (uint32_t)detect(padded(lft_u8s(4, 0, 0, 1, 0xBA))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_AUDIO,
	                 (uint32_t)detect(padded(lft_cat(3, lft_str("ID3"), lft_u8s(3, 3, 0, 0), lft_be32(0)))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_AUDIO, (uint32_t)detect(padded(lft_u8s(4, 0xFF, 0xFB, 0x90, 0x64))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_ASF,
	                 (uint32_t)detect(padded(lft_u8s(16, 0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11, 0xA6, 0xD9,
	                                                 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C))));
	lft_end(t);
}

static void media_detection_knows_a_transport_stream_by_its_sync_bytes(dd_test* t)
{
	lft_begin(t);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_TS, (uint32_t)detect(transport_stream(188, 0, 4)));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_TS, (uint32_t)detect(transport_stream(192, 4, 4)));

	/* Two packets are not enough to tell. */
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_UNKNOWN, (uint32_t)detect(transport_stream(188, 0, 2)));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_UNKNOWN, (uint32_t)detect(lft_with_byte(transport_stream(188, 0, 4), 376, 0)));
	lft_end(t);
}

static void media_detection_leaves_photos_and_other_files_alone(dd_test* t)
{
	lft_begin(t);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_UNKNOWN,
	                 (uint32_t)detect(padded(lft_cat(3, lft_be32(24), lft_str("ftypheic"), lft_str("mif1heic")))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_UNKNOWN,
	                 (uint32_t)detect(padded(lft_cat(2, lft_be32(24), lft_str("ftypcrx ")))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_UNKNOWN,
	                 (uint32_t)detect(padded(lft_cat(3, lft_str("RIFF"), lft_le32(100), lft_str("WEBP")))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_UNKNOWN, (uint32_t)detect(padded(lft_u8s(4, 0xFF, 0xD8, 0xFF, 0xE0))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_UNKNOWN, (uint32_t)detect(padded(lft_cat(2, lft_str("PK"), lft_u8s(2, 3, 4)))));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_UNKNOWN, (uint32_t)detect(lft_u8s(2, 0x1A, 0x45)));
	lft_end(t);
}

static void media_pixel_formats_name_the_chroma_and_a_depth_past_8_bits(dd_test* t)
{
	lf_video_format v;

	lft_begin(t);
	memset(&v, 0, sizeof v);
	DD_EXPECT_STR(t, "", pixel_text(&v));

	v.chroma = (uint32_t)LF_CHROMA_FORMAT_YUV420;
	DD_EXPECT_STR(t, "yuv420", pixel_text(&v));
	v.bit_depth = 8;
	DD_EXPECT_STR(t, "yuv420", pixel_text(&v));
	v.bit_depth = 10;
	DD_EXPECT_STR(t, "yuv420 10bit", pixel_text(&v));

	v.chroma = (uint32_t)LF_CHROMA_FORMAT_YUV422;
	v.bit_depth = 12;
	DD_EXPECT_STR(t, "yuv422 12bit", pixel_text(&v));

	v.chroma = (uint32_t)LF_CHROMA_FORMAT_YUV444;
	v.alpha = 1;
	v.bit_depth = 0;
	DD_EXPECT_STR(t, "yuva444", pixel_text(&v));

	v.chroma = (uint32_t)LF_CHROMA_FORMAT_RGB;
	DD_EXPECT_STR(t, "rgba", pixel_text(&v));
	v.alpha = 0;
	DD_EXPECT_STR(t, "rgb", pixel_text(&v));

	v.chroma = (uint32_t)LF_CHROMA_FORMAT_GRAY;
	DD_EXPECT_STR(t, "gray", pixel_text(&v));
	v.chroma = (uint32_t)LF_CHROMA_FORMAT_YUV411;
	DD_EXPECT_STR(t, "yuv411", pixel_text(&v));
	lft_end(t);
}

static void media_hdr_transfer_names_pq_and_hlg(dd_test* t)
{
	lf_video_format v;

	memset(&v, 0, sizeof v);
	DD_EXPECT_EQ_U64(t, 0, lf_video_format_hdr_transfer(&v).len);
	v.transfer = 16;
	DD_EXPECT_STR(t, "PQ", lf_video_format_hdr_transfer(&v));
	v.transfer = 18;
	DD_EXPECT_STR(t, "HLG", lf_video_format_hdr_transfer(&v));
	v.transfer = 1;
	DD_EXPECT_EQ_U64(t, 0, lf_video_format_hdr_transfer(&v).len);
}

static void media_text_decodes_as_tags_store_it(dd_test* t)
{
	dd_arena* a;

	lft_begin(t);
	a = lft_arena();
	DD_EXPECT_STR(t, "caf\xC3\xA9", lf_text_from_windows_1252(a, lft_lit("caf\xE9\0rest", 9)));
	DD_EXPECT_STR(t, "\xE2\x82\xAC", lf_text_from_windows_1252(a, lft_lit("\x80", 1)));
	DD_EXPECT_STR(t, "caf\xC3\xA9", lf_text_from_utf8(a, lft_lit("caf\xC3\xA9", 5)));
	DD_EXPECT_STR(t,
	              "a\xEF\xBF\xBD"
	              "b",
	              lf_text_from_utf8(a, lft_lit("a\xFF"
	                                           "b",
	                                           3)));
	DD_EXPECT_STR(t, "hi", lf_text_from_utf16(a, lft_lit("\xFF\xFEh\0i\0\0\0x\0", 10), true));
	DD_EXPECT_STR(t, "hi", lf_text_from_utf16(a, lft_lit("\0h\0i", 4), true));
	DD_EXPECT_STR(t, "hi", lf_text_from_utf16(a, lft_lit("h\0i\0", 4), false));
	DD_EXPECT_STR(t, "\xF0\x9F\x98\x80", lf_text_from_utf16(a, lft_lit("\x3D\xD8\x00\xDE", 4), false));
	DD_EXPECT_STR(t, "\xEF\xBF\xBDx", lf_text_from_utf16(a, lft_lit("\x3D\xD8x\0", 4), false));
	DD_EXPECT_STR(t, "caf\xC3\xA9", lf_text_from_unknown(a, lft_lit("caf\xC3\xA9", 5)));
	DD_EXPECT_STR(t, "caf\xC3\xA9", lf_text_from_unknown(a, lft_lit("caf\xE9", 4)));
	DD_EXPECT_STR(t, "name", lf_text_trim(dd_string_of_bytes(lft_lit(" \tname\r\n\0", 9))));
	DD_EXPECT_EQ_U64(t, 0, lf_text_trim(dd_string_cstr("  ")).len);
	lft_end(t);
}

static void media_fourcc_names_are_printable_or_hex(dd_test* t)
{
	lft_begin(t);
	DD_EXPECT_STR(t, "XVID", fourcc_text_of(lf_load_le32(lft_text("XVID").p)));
	DD_EXPECT_STR(t, "0x00000001", fourcc_text_of(0x00000001));
	DD_EXPECT_STR(t, "avc1", box_text_of(lf_load_be32(lft_text("avc1").p)));
	DD_EXPECT_STR(t, "\xC2\xA9nam", box_text_of(lf_load_be32(lft_text("\xA9nam").p)));
	DD_EXPECT_STR(t, "0x00000000", box_text_of(0x00000000));
	lft_end(t);
}

static void media_star_scales_invert_the_ones_libfiles_writes(dd_test* t)
{
	int32_t stars;

	for (stars = 0; stars <= 5; ++stars)
	{
		DD_EXPECT_EQ_I64(t, stars, lf_stars_from_percent(lf_percent_from_stars(stars)));
		DD_EXPECT_EQ_I64(t, stars, lf_stars_from_popm(lf_popm_from_stars(stars)));
	}

	/* Windows writes these, and reads its percent by the ranges propkey.h states for each number of stars. */
	DD_EXPECT_EQ_I64(t, 1, lf_percent_from_stars(1));
	DD_EXPECT_EQ_I64(t, 75, lf_percent_from_stars(4));
	DD_EXPECT_EQ_I64(t, 99, lf_percent_from_stars(9));
	DD_EXPECT_EQ_I64(t, 0, lf_percent_from_stars(-1));
	DD_EXPECT_EQ_I64(t, 128, lf_popm_from_stars(3));
	DD_EXPECT_EQ_I64(t, 0, lf_popm_from_stars(-1));
	DD_EXPECT_EQ_I64(t, 1, lf_stars_from_percent(12));
	DD_EXPECT_EQ_I64(t, 2, lf_stars_from_percent(13));
	DD_EXPECT_EQ_I64(t, 2, lf_stars_from_percent(37));
	DD_EXPECT_EQ_I64(t, 3, lf_stars_from_percent(38));
	DD_EXPECT_EQ_I64(t, 3, lf_stars_from_percent(62));
	DD_EXPECT_EQ_I64(t, 4, lf_stars_from_percent(63));
	DD_EXPECT_EQ_I64(t, 4, lf_stars_from_percent(87));
	DD_EXPECT_EQ_I64(t, 5, lf_stars_from_percent(88));
	DD_EXPECT_EQ_I64(t, 5, lf_stars_from_percent(100));
	DD_EXPECT_EQ_I64(t, 0, lf_stars_from_percent(-3));
	DD_EXPECT_EQ_I64(t, 1, lf_stars_from_popm(51));
	DD_EXPECT_EQ_I64(t, 2, lf_stars_from_popm(52));
	DD_EXPECT_EQ_I64(t, 0, lf_stars_from_popm(-1));
}

static void media_dates_count_seconds_from_1970_in_utc(dd_test* t)
{
	const lf_date epoch = utc_date(0);
	const lf_date d = utc_date(1300029229);
	const lf_date qt = utc_date(-INT64_C(2082844800));
	const lf_date leap = utc_date(951782400);
	const lf_date far = utc_date(-INT64_C(62200000000));

	DD_EXPECT_EQ_I64(t, 1970, epoch.year);
	DD_EXPECT_EQ_I64(t, 1, epoch.month);
	DD_EXPECT_EQ_I64(t, 1, epoch.day);
	DD_EXPECT(t, epoch.has_time != 0);
	DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_UTC, epoch.zone);

	/* 2011-03-13T15:13:49Z */
	DD_EXPECT_EQ_I64(t, 2011, d.year);
	DD_EXPECT_EQ_I64(t, 3, d.month);
	DD_EXPECT_EQ_I64(t, 13, d.day);
	DD_EXPECT_EQ_I64(t, 15, d.hour);
	DD_EXPECT_EQ_I64(t, 13, d.minute);
	DD_EXPECT_EQ_I64(t, 49, d.second);

	/* 1904-01-01, QuickTime's epoch, and a leap day. */
	DD_EXPECT_EQ_I64(t, 1904, qt.year);
	DD_EXPECT_EQ_I64(t, 1, qt.month);
	DD_EXPECT_EQ_I64(t, 1, qt.day);
	DD_EXPECT_EQ_I64(t, 2, leap.month);
	DD_EXPECT_EQ_I64(t, 29, leap.day);

	DD_EXPECT(t, !lf_date_valid(&far));
}

static void media_scans_are_finished_with_duration_bit_rate_and_completeness(dd_test* t)
{
	lf_media_draft* r;
	lf_media_draft* stated;
	lf_media_draft* partial;
	lf_media_draft* timeless;
	lf_media_draft* data_only;
	lf_media_stream_draft* s;

	lft_begin(t);
	r = new_draft();
	s = add_stream(r, LF_MEDIA_STREAM_KIND_VIDEO, "h264", 9.5);
	s->video.width = 640;
	s->video.height = 480;
	s->video.rotation = -90;
	s = add_stream(r, LF_MEDIA_STREAM_KIND_AUDIO, "aac", 10.0);
	s->audio.sample_rate = 48000;
	s->audio.channels = 2;
	(void)add_stream(r, LF_MEDIA_STREAM_KIND_DATA, "", 60.0);

	lf_finish_media_scan(r, 1000000);
	DD_EXPECT_NEAR(t, 10.0, r->duration, 1e-9);
	DD_EXPECT_EQ_U64(t, 800000, r->bit_rate);
	DD_EXPECT(t, r->complete);
	DD_EXPECT(t, r->stream_count != 0 && r->streams[0].video.rotation == 270);

	/* The container's own duration stands. */
	stated = new_draft();
	stated->duration = 12.0;
	s = add_stream(stated, LF_MEDIA_STREAM_KIND_VIDEO, "h264", 9.5);
	s->video.width = 640;
	s->video.height = 480;
	s->video.rotation = -90;
	lf_finish_media_scan(stated, 1200000);
	DD_EXPECT_NEAR(t, 12.0, stated->duration, 1e-9);
	DD_EXPECT_EQ_U64(t, 800000, stated->bit_rate);

	/* An audio stream without a rate leaves the scan incomplete, and so does a missing duration. */
	partial = new_draft();
	s = add_stream(partial, LF_MEDIA_STREAM_KIND_AUDIO, "aac", 10.0);
	s->audio.sample_rate = 0;
	s->audio.channels = 2;
	lf_finish_media_scan(partial, 1000);
	DD_EXPECT(t, !partial->complete);

	timeless = new_draft();
	s = add_stream(timeless, LF_MEDIA_STREAM_KIND_VIDEO, "h264", 0);
	s->video.width = 640;
	s->video.height = 480;
	s->video.rotation = -90;
	lf_finish_media_scan(timeless, 1000);
	DD_EXPECT(t, !timeless->complete);
	DD_EXPECT_EQ_U64(t, 0, timeless->bit_rate);

	/* Nothing to play is not complete either. */
	data_only = new_draft();
	data_only->duration = 5;
	(void)add_stream(data_only, LF_MEDIA_STREAM_KIND_DATA, "", 60.0);
	lf_finish_media_scan(data_only, 1000);
	DD_EXPECT(t, !data_only->complete);
	lft_end(t);
}

static void media_scans_refuse_what_they_cannot_read(dd_test* t)
{
	const lf_media_scan_result* s;
	const lf_media_scan_result* p;

	lft_begin(t);
	s = scan_media_of(t, lft_lit("RIFF\0\0\0\0WAVE", 12));
	DD_EXPECT(t, s->success == 0);
	DD_EXPECT(t, lft_block_text(&s->block, s->error.text).len != 0);

	p = scan_media_of(t, padded(lft_u8s(4, 0xFF, 0xD8, 0xFF, 0xE0)));
	DD_EXPECT(t, p->success == 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_UNKNOWN, p->format);
	DD_EXPECT(t, lft_block_text(&p->block, p->error.text).len != 0);
	lft_end(t);
}

static const dd_test_case media_cases[] = {
	{"wav_stream", wav_stream},
	{"mp3_with_id3", mp3_with_id3},
	{"flac_stream_info", flac_stream_info},
	{"mp4_movie_header", mp4_movie_header},
	{"cut_short", cut_short},
	{"pack_too_small", pack_too_small},
	{"refuse_each", refuse_each},
	{"media_detection_tells_the_containers_apart", media_detection_tells_the_containers_apart},
	{"media_detection_knows_a_transport_stream_by_its_sync_bytes",
     media_detection_knows_a_transport_stream_by_its_sync_bytes},
	{"media_detection_leaves_photos_and_other_files_alone", media_detection_leaves_photos_and_other_files_alone},
	{"media_pixel_formats_name_the_chroma_and_a_depth_past_8_bits",
     media_pixel_formats_name_the_chroma_and_a_depth_past_8_bits},
	{"media_hdr_transfer_names_pq_and_hlg", media_hdr_transfer_names_pq_and_hlg},
	{"media_text_decodes_as_tags_store_it", media_text_decodes_as_tags_store_it},
	{"media_fourcc_names_are_printable_or_hex", media_fourcc_names_are_printable_or_hex},
	{"media_star_scales_invert_the_ones_libfiles_writes", media_star_scales_invert_the_ones_libfiles_writes},
	{"media_dates_count_seconds_from_1970_in_utc", media_dates_count_seconds_from_1970_in_utc},
	{"media_scans_are_finished_with_duration_bit_rate_and_completeness",
     media_scans_are_finished_with_duration_bit_rate_and_completeness},
	{"media_scans_refuse_what_they_cannot_read", media_scans_refuse_what_they_cannot_read},
};

const dd_test_suite lf_media_suite = {"media", media_cases, sizeof media_cases / sizeof media_cases[0]};
