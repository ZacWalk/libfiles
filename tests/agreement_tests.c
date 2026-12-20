// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The read side's calls agree: a scan's record says what the properties, the media scan and identification say
// of the same file, and the packed scan holds the record the plain scan gives.

#include "lf_test_support.h"

#include "media_internal.h"

#include "libfiles/decode.h"
#include "libfiles/document.h"
#include "libfiles/exif.h"
#include "libfiles/identify.h"
#include "libfiles/media.h"
#include "libfiles/properties.h"
#include "libfiles/scan.h"
#include "libfiles/version.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <stdio.h>
#include <string.h>

static void build_jpeg(dd_test* t, lft_buf* file)
{
	const lft_tiff_entry ifd0[] = {lft_tag_ascii(0x010F, "Fujifilm"), lft_tag_ascii(0x0110, "X100V"),
	                               lft_tag_short(0x0112, 8)};
	const lft_tiff_entries primary = {ifd0, sizeof ifd0 / sizeof ifd0[0]};
	const lft_tiff_entries none = {NULL, 0};
	lft_buf tiff;
	lft_buf xmp;

	lft_buf_init(&tiff, t->alloc);
	lft_buf_init(&xmp, t->alloc);
	lft_tiff(&tiff, primary, none, none);
	lft_xmp_packet(&xmp,
	               "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" "
	               "xmp:Rating=\"-1\"",
	               "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">Quay</rdf:li></rdf:Alt></dc:title>");
	lft_jpeg_begin(file);
	lft_jpeg_exif(file, lft_buf_view(&tiff));
	lft_jpeg_xmp(file, lft_buf_view(&xmp));
	lft_jpeg_end(file, 300, 200);
	if (tiff.failed || xmp.failed)
	{
		file->failed = true;
	}
	lft_buf_free(&tiff);
	lft_buf_free(&xmp);
}

static void build_mp3(lft_buf* file)
{
	const size_t tag = lft_id3_begin(file);
	lft_id3_text(file, "TIT2", "Tide");
	lft_id3_text(file, "TALB", "Coast");
	lft_id3_end(file, tag);
	lft_mp3_frames(file, 40);
}

static bool scan_of(dd_test* t, dd_view_u8 bytes, lf_scan_record* record)
{
	lft_file f;
	dd_arena scratch;
	bool ok;

	lft_file_init(&f, bytes);
	lft_scratch_init(&scratch, t);
	ok = DD_EXPECT_OK(t, lf_scan(&f.reader, NULL, &scratch, record, NULL));
	dd_arena_free(&scratch);
	return ok;
}

static void scan_and_properties(dd_test* t)
{
	lft_buf file;
	lf_scan_record r;
	lft_file f;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_properties_result* p = NULL;

	lft_buf_init(&file, t->alloc);
	build_jpeg(t, &file);
	if (lft_buf_ok(t, &file) && scan_of(t, lft_buf_view(&file), &r))
	{
		lft_file_init(&f, lft_buf_view(&file));
		lft_scratch_init(&scratch, t);
		if (DD_EXPECT_OK(t, lf_read_properties(&f.reader, NULL, &scratch, &pack, &p, NULL)))
		{
			DD_EXPECT_EQ_I64(t, p->values.rating, r.rating);
			DD_EXPECT_EQ_I64(t, -1, r.rating);
			DD_EXPECT(t, lf_scan_has(&r, LF_SCAN_HAS_RATING));
			DD_EXPECT_EQ_U64(t, p->values.orientation, r.orientation);
			DD_EXPECT(t, dd_string_eq(lft_block_text(&p->block, p->values.camera_make),
			                          lf_short_text_string(&r.camera_make)));
			DD_EXPECT(t, dd_string_eq(lft_block_text(&p->block, p->values.title), lf_short_text_string(&r.title)));
			DD_EXPECT_STR(t, "Quay", lf_short_text_string(&r.title));
			dd_block_free(&p->block, t->alloc);
		}
		dd_arena_free(&scratch);
	}
	lft_buf_free(&file);
}

static void scan_and_media(dd_test* t)
{
	lft_buf file;
	lf_scan_record r;
	lft_file f;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_media_scan_result* m = NULL;

	lft_buf_init(&file, t->alloc);
	build_mp3(&file);
	if (lft_buf_ok(t, &file) && scan_of(t, lft_buf_view(&file), &r))
	{
		lft_file_init(&f, lft_buf_view(&file));
		lft_scratch_init(&scratch, t);
		if (DD_EXPECT_OK(t, lf_scan_media(&f.reader, NULL, &scratch, &pack, &m, NULL)))
		{
			const lf_media_stream_list streams = lf_media_scan_streams(m);
			DD_EXPECT_EQ_U64(t, m->format, r.media_format);
			DD_EXPECT_NEAR(t, m->duration, r.duration, 1e-9);
			DD_EXPECT_EQ_U64(t, m->bit_rate, r.bit_rate);
			DD_EXPECT_EQ_U64(t, streams.len, r.streams);
			if (DD_EXPECT(t, streams.len == 1))
			{
				DD_EXPECT_EQ_U64(t, streams.p[0].audio.sample_rate, r.sample_rate);
				DD_EXPECT_EQ_U64(t, streams.p[0].audio.channels, r.channels);
				DD_EXPECT(t, dd_string_eq(lft_block_text(&m->block, streams.p[0].codec),
				                          lf_short_text_string(&r.audio_codec)));
			}
			DD_EXPECT_STR(t, "Tide", lf_short_text_string(&r.title));
			DD_EXPECT_STR(t, "Coast", lf_short_text_string(&r.album));
			dd_block_free(&m->block, t->alloc);
		}
		dd_arena_free(&scratch);
	}
	lft_buf_free(&file);
}

static void scan_and_identify(dd_test* t)
{
	lft_buf jpeg;
	lft_buf mp3;
	lft_buf wav;
	lf_scan_record r;
	lft_file f;

	lft_buf_init(&jpeg, t->alloc);
	lft_buf_init(&mp3, t->alloc);
	lft_buf_init(&wav, t->alloc);
	build_jpeg(t, &jpeg);
	build_mp3(&mp3);
	lft_wav(&wav, 22050, 1, 16, 4410);
	if (lft_buf_ok(t, &jpeg) && lft_buf_ok(t, &mp3) && lft_buf_ok(t, &wav))
	{
		const lft_buf* files[3] = {&jpeg, &mp3, &wav};
		size_t i;
		for (i = 0; i < 3; ++i)
		{
			lft_file_init(&f, lft_buf_view(files[i]));
			if (scan_of(t, lft_buf_view(files[i]), &r))
			{
				DD_EXPECT_EQ_U64(t, lf_identify_file(&f.reader), r.type);
			}
		}
	}
	lft_buf_free(&jpeg);
	lft_buf_free(&mp3);
	lft_buf_free(&wav);
}

static void scan_and_pack(dd_test* t)
{
	lft_buf file;
	lf_scan_record r;
	lft_file f;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_scan_parts* parts = NULL;

	lft_buf_init(&file, t->alloc);
	build_mp3(&file);
	if (lft_buf_ok(t, &file) && scan_of(t, lft_buf_view(&file), &r))
	{
		lft_file_init(&f, lft_buf_view(&file));
		lft_scratch_init(&scratch, t);
		if (DD_EXPECT_OK(t, lf_scan_pack(&f.reader, NULL, &scratch, &pack, &parts, NULL)))
		{
			DD_EXPECT(t, memcmp(&r, &parts->record, sizeof r) == 0);
			dd_block_free(&parts->block, t->alloc);
		}
		dd_arena_free(&scratch);
	}
	lft_buf_free(&file);
}

/* ---- identify() names what the media scan, lf_read_packet and lf_plan_update dispatch on, and the format table says
   what each operation does with a format; the packet a scan reports is the one lf_read_packet reads and an update
   replaces; an edit keeps what it does not own; and a picture's format, turn and thumbnails read the one way whichever
   format or reader they come from.
   ------------------------------------------------------------------------------------- */

static const lf_media_scan_result no_media = {0};
static const lf_packet_result no_packet = {0};

/* The media scan of a file, packed into the test's arena; an empty one, with the test failed, when the call fails. */
static const lf_media_scan_result* scan_av(dd_test* t, dd_view_u8 file)
{
	const lf_media_scan_result* m = lft_scan_media(t, file, NULL);
	return m != NULL ? m : &no_media;
}

static const lf_media_scan_result* scan_av_within(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits)
{
	lf_scan_options options = lft_options(LF_SCAN_INTENT_INDEX);
	const lf_media_scan_result* m;

	options.limits = *limits;
	m = lft_scan_media(t, file, &options);
	return m != NULL ? m : &no_media;
}

static const lf_packet_result* packet_of(dd_test* t, dd_view_u8 file)
{
	const lf_packet_result* p = lft_read_packet(t, file);
	return p != NULL ? p : &no_packet;
}

/* The packet lf_read_packet finds in a file. */
static dd_view_u8 packet_bytes(dd_test* t, dd_view_u8 file)
{
	const lf_packet_result* p = packet_of(t, file);
	return dd_block_bytes(&p->block, p->packet);
}

static lf_file_type identified(dd_view_u8 file)
{
	return lf_identify_file(lft_reader(file));
}

static dd_string media_text(const lf_media_scan_result* m, dd_ref ref)
{
	return lft_block_text(&m->block, ref);
}

static dd_view_u8 media_xmp(const lf_media_scan_result* m)
{
	return dd_block_bytes(&m->block, m->xmp);
}

static lf_metadata_update with_xmp(const lf_xmp_meta* meta)
{
	lf_metadata_update u;
	memset(&u, 0, sizeof u);
	u.xmp = meta;
	return u;
}

/* An edit of the title alone, outside the packet. */
static lf_metadata_update new_title(void)
{
	lf_metadata_update u = with_xmp(NULL);
	u.legacy.has_title = true;
	u.legacy.title = dd_string_cstr("New title");
	return u;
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

/* Patched where the file lies when the plan allows it, otherwise rewritten in one pass. */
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

/* Sets dc:title in the packet's default language. */
static void set_title(dd_test* t, lf_xmp_meta* meta, const char* title)
{
	DD_EXPECT(t,
	          meta != NULL && lf_xmp_set_localized_text(meta, LF_XMP_NS_DC, dd_string_cstr("title"), dd_string_cstr(""),
	                                                    dd_string_cstr("x-default"), dd_string_cstr(title)));
}

/* A packet holding dc:title, serialized. */
static dd_view_u8 packet_titled(dd_test* t, const char* title)
{
	lf_xmp_meta* meta = lft_xmp(t);
	dd_string text = dd_string_make(NULL, 0);

	set_title(t, meta, title);
	if (meta != NULL)
	{
		text = lft_serialized(meta, NULL);
	}
	return dd_string_bytes(text);
}

/* The packet parsed; empty, with the test failed, where it cannot be made. */
static lf_xmp_meta* packet_parsed(dd_test* t, dd_view_u8 packet)
{
	lf_xmp_meta* meta = lft_xmp(t);
	DD_EXPECT(t, meta != NULL && lf_xmp_meta_parse(meta, dd_string_of_bytes(packet)));
	return meta;
}

static dd_string title_in(dd_test* t, dd_view_u8 packet)
{
	lf_xmp_meta* meta = lft_xmp_parsed(t, dd_string_of_bytes(packet));
	dd_string title = dd_string_make(NULL, 0);
	if (meta != NULL)
	{
		(void)lf_xmp_get_localized_text(meta, LF_XMP_NS_DC, dd_string_cstr("title"), dd_string_cstr(""),
		                                dd_string_cstr("x-default"), NULL, &title, NULL);
	}
	return title;
}

static size_t tags_named(const lf_media_scan_result* m, const char* key)
{
	const lf_media_tag_list tags = lf_media_scan_tags(m);
	size_t n = 0;
	size_t i;
	for (i = 0; i < tags.len; ++i)
	{
		n += dd_string_eq(media_text(m, tags.p[i].key), dd_string_cstr(key)) ? 1u : 0u;
	}
	return n;
}

static dd_view_u8 padded(dd_view_u8 head, size_t size)
{
	return head.len < size ? lft_cat(2, head, lft_zeros(size - head.len)) : head;
}

static dd_view_u8 syncsafe_bytes(size_t v)
{
	return lft_u8s(4, (int)(v >> 21 & 0x7F), (int)(v >> 14 & 0x7F), (int)(v >> 7 & 0x7F), (int)(v & 0x7F));
}

static dd_view_u8 streaminfo_block(bool last)
{
	return lft_flac_block(0, lft_flac_streaminfo(44100, 2, 16, 441000), last);
}

/* A FLAC stream behind an ID3v2.3 tag of frames, its own title in its Vorbis comment. */
static dd_view_u8 flac_after_id3(const dd_view_u8* frames, size_t count)
{
	static const char* const title[] = {"TITLE=Vorbis title"};
	return lft_cat(4, lft_id3_tag(3, frames, count, 0, 0), lft_str("fLaC"), streaminfo_block(false),
	               lft_flac_block(4, lft_vorbis_comment_block(title, 1, NULL), true));
}

static void check_head(dd_test* t, dd_view_u8 head, lf_file_type expected)
{
	DD_EXPECT_EQ_U64(t, (uint32_t)expected, (uint32_t)lf_identify(head));
	DD_EXPECT_EQ_U64(t, (uint32_t)expected, (uint32_t)identified(padded(head, LF_IDENTIFY_BYTES)));
}

static void identify_names_every_format_by_its_signature(dd_test* t)
{
	dd_slice_u8 ts;
	dd_slice_u8 mid_packet;
	dd_slice_u8 pcx;
	size_t i;

	lft_begin(t);
	check_head(t, lft_cat(2, lft_u8s(4, 0xFF, 0xD8, 0xFF, 0xE0), lft_zeros(12)), LF_FILE_TYPE_JPEG);
	check_head(t, lft_cat(3, lft_u8s(1, 0x89), lft_str("PNG\r\n\x1A\n"), lft_zeros(8)), LF_FILE_TYPE_PNG);
	check_head(t, lft_cat(2, lft_str("GIF89a"), lft_zeros(10)), LF_FILE_TYPE_GIF);
	check_head(t, lft_cat(4, lft_str("RIFF"), lft_le32(100), lft_str("WEBP"), lft_str("VP8 ")), LF_FILE_TYPE_WEBP);
	check_head(t, lft_cat(2, lft_str("8BPS"), lft_zeros(12)), LF_FILE_TYPE_PSD);
	check_head(t, lft_cat(3, lft_str("II"), lft_u8s(2, 42, 0), lft_zeros(12)), LF_FILE_TYPE_TIFF);
	check_head(t, lft_cat(4, lft_be32(24), lft_str("ftypheic"), lft_be32(0), lft_str("mif1heic")), LF_FILE_TYPE_HEIF);
	check_head(t, lft_cat(2, lft_u8s(2, 0xFF, 0x0A), lft_zeros(14)), LF_FILE_TYPE_JXL);
	check_head(t, lft_cat(4, lft_be32(24), lft_str("ftypisom"), lft_be32(0), lft_str("isommp41")), LF_FILE_TYPE_MP4);
	check_head(t, lft_cat(2, lft_u8s(4, 0x1A, 0x45, 0xDF, 0xA3), lft_zeros(12)), LF_FILE_TYPE_MATROSKA);
	check_head(t, lft_cat(3, lft_str("RIFF"), lft_le32(100), lft_str("AVI LIST")), LF_FILE_TYPE_AVI);
	check_head(t, lft_cat(3, lft_str("RIFF"), lft_le32(100), lft_str("WAVEfmt ")), LF_FILE_TYPE_WAV);
	check_head(t, lft_cat(3, lft_str("FORM"), lft_be32(100), lft_str("AIFFCOMM")), LF_FILE_TYPE_AIFF);
	check_head(t,
	           lft_u8s(16, 0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11, 0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE,
	                   0x6C),
	           LF_FILE_TYPE_ASF);
	check_head(t, lft_cat(2, lft_be32(LFT_MP3_FRAME_HEADER), lft_zeros(12)), LF_FILE_TYPE_MPEG_AUDIO);
	check_head(t, lft_cat(2, lft_str("fLaC"), lft_zeros(12)), LF_FILE_TYPE_FLAC);
	check_head(t, lft_cat(2, lft_str("OggS"), lft_zeros(12)), LF_FILE_TYPE_OGG);
	check_head(t, lft_cat(4, lft_str("FLV"), lft_u8s(2, 1, 5), lft_be32(9), lft_zeros(7)), LF_FILE_TYPE_FLV);
	check_head(t, lft_cat(2, lft_u8s(4, 0, 0, 1, 0xBA), lft_zeros(12)), LF_FILE_TYPE_MPEG_PS);
	check_head(t, lft_cat(2, lft_str("BM"), lft_zeros(14)), LF_FILE_TYPE_BMP);
	check_head(t, lft_cat(4, lft_u8s(1, 0xFF), lft_str("WPC"), lft_le32(16), lft_u8s(8, 1, 0x16, 1, 0, 0, 0, 0, 0)),
	           LF_FILE_TYPE_WPG);

	/* A transport stream is known only by sync bytes 188 bytes apart - or 192, or 204 - from wherever in its first
	   packet a capture begins. */
	ts = lft_dup(padded(lft_zeros(0), LF_IDENTIFY_BYTES));
	lft_poke(ts, 0, 0x47);
	lft_poke(ts, 188, 0x47);
	lft_poke(ts, 376, 0x47);
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_MPEG_TS, (uint32_t)lf_identify(lft_view(ts)));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, (uint32_t)lf_identify(lft_cut(lft_view(ts), 16)));
	mid_packet = lft_dup(padded(lft_zeros(0), LF_IDENTIFY_BYTES));
	for (i = 0; i < 3; ++i)
	{
		lft_poke(mid_packet, 150 + i * 204, 0x47);
	}
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, (uint32_t)lf_identify(lft_view(mid_packet)));
	lft_poke(mid_packet, 150 + 3 * 204, 0x47);
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_MPEG_TS, (uint32_t)lf_identify(lft_view(mid_packet)));

	/* PCX's header names its layout at byte 65, so sixteen bytes cannot tell one. */
	pcx = lft_dup(padded(lft_u8s(4, 0x0A, 5, 1, 8), 128));
	lft_poke(pcx, 65, 1);
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_PCX, (uint32_t)lf_identify(lft_view(pcx)));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, (uint32_t)lf_identify(lft_cut(lft_view(pcx), 16)));
	lft_poke(pcx, 2, 0);
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, (uint32_t)lf_identify(lft_view(pcx)));

	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, (uint32_t)lf_identify(dd_view_u8_make(NULL, 0)));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, (uint32_t)lf_identify(lft_text("not a file we know")));
	lft_end(t);
}

static void identify_puts_unmistakable_signatures_before_weak_ones(dd_test* t)
{
	dd_view_u8 quicktime;
	dd_slice_u8 gif;
	dd_view_u8 title;
	dd_view_u8 flac;

	lft_begin(t);
	/* "BM" begins a QuickTime file whose first box is about 1.1 GB of media. */
	quicktime = padded(lft_cat(3, lft_str("BM"), lft_be16(0x0010), lft_str("mdat")), LF_IDENTIFY_BYTES);
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_BMP, (uint32_t)lf_detect_image_format(quicktime));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_MP4, (uint32_t)lf_identify(quicktime));

	/* A GIF's 'G' is a transport stream's sync byte, which other bytes of a GIF can repeat. */
	gif = lft_dup(padded(lft_str("GIF89a"), LF_IDENTIFY_BYTES));
	lft_poke(gif, 188, 0x47);
	lft_poke(gif, 376, 0x47);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_TS, (uint32_t)lf_detect_media_format(lft_view(gif)));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_GIF, (uint32_t)lf_identify(lft_view(gif)));

	/* An ID3v2 tag reads as MPEG audio from its bytes; the reader looks past it. */
	title = lft_id3_text_frame(3, "TIT2", "Title");
	flac = flac_after_id3(&title, 1);
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_MPEG_AUDIO, (uint32_t)lf_identify(lft_cut(flac, 16)));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_FLAC, (uint32_t)identified(flac));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_MPEG_AUDIO,
	                 (uint32_t)identified(lft_cat(2, lft_id3_tag(3, &title, 1, 0, 0), lft_mpeg_frames(4))));
	lft_end(t);
}

static void identify_agrees_with_each_area_s_detect_function(dd_test* t)
{
	dd_view_u8 heads[16];
	size_t n = 0;
	size_t k;

	lft_begin(t);
	heads[n++] = padded(lft_u8s(3, 0xFF, 0xD8, 0xFF), LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_cat(3, lft_str("RIFF"), lft_le32(100), lft_str("WEBP")), LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_cat(3, lft_str("RIFF"), lft_le32(100), lft_str("WAVE")), LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_cat(3, lft_str("RIFF"), lft_le32(100), lft_str("AVI ")), LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_cat(4, lft_be32(24), lft_str("ftypheic"), lft_be32(0), lft_str("mif1heic")),
	                    LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_cat(4, lft_be32(24), lft_str("ftypqt  "), lft_be32(0), lft_str("qt  ")), LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_cat(4, lft_be32(24), lft_str("ftypcrx "), lft_be32(0), lft_str("crx isom")),
	                    LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_id3_tag(4, NULL, 0, 0, 0), LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_be32(LFT_MP3_FRAME_HEADER), LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_cat(3, lft_str("FLV"), lft_u8s(2, 1, 5), lft_be32(9)), LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_str("BM"), LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_cat(2, lft_str("II"), lft_u8s(2, 42, 0)), LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_str("OggS"), LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_u8s(2, 0xFF, 0x0A), LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_jxl_signature(), LF_IDENTIFY_BYTES);
	heads[n++] = padded(lft_zeros(0), LF_IDENTIFY_BYTES);

	for (k = 0; k < n; ++k)
	{
		const dd_view_u8 h = heads[k];
		const lf_file_type_info* i = lf_file_type_info_of(lf_identify(h));
		const lf_image_format image = lf_detect_image_format(h);
		const lf_media_format media = lf_detect_media_format(h);

		if (image != LF_IMAGE_FORMAT_UNKNOWN && image != LF_IMAGE_FORMAT_BMP)
		{
			DD_EXPECT_EQ_U64(t, (uint32_t)image, (uint32_t)i->image);
		}
		if (i->family == LF_FILE_FAMILY_MEDIA)
		{
			DD_EXPECT_EQ_U64(t, (uint32_t)media, (uint32_t)i->media);
		}
		DD_EXPECT_EQ_U64(t, (uint32_t)lf_detect_file_format(lft_cut(h, 16)), (uint32_t)i->update_format);
	}
	lft_end(t);
}

static bool has_upper_case(dd_string s)
{
	size_t i;
	for (i = 0; i < s.len; ++i)
	{
		if (s.p[i] >= 'A' && s.p[i] <= 'Z')
		{
			return true;
		}
	}
	return false;
}

static bool has_char(dd_string s, uint8_t c)
{
	size_t i;
	for (i = 0; i < s.len; ++i)
	{
		if (s.p[i] == c)
		{
			return true;
		}
	}
	return false;
}

static void the_format_table_describes_every_type_once(dd_test* t)
{
	const lf_file_type_info_list types = lf_file_types();
	dd_string extensions[128];
	size_t extension_count = 0;
	size_t n;

	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_MPEG_PS, types.len);
	for (n = 0; n < types.len; ++n)
	{
		const lf_file_type_info* i = &types.p[n];
		const bool can_update = lf_file_type_info_can(i, LF_CAPABILITY_UPDATE);
		size_t k;

		DD_EXPECT_EQ_U64(t, n + 1, (uint32_t)i->type);
		DD_EXPECT(t, lf_file_type_info_of(i->type) == i);
		DD_EXPECT(t, i->name.len != 0);
		DD_EXPECT(t, has_char(i->mime_type, '/'));
		DD_EXPECT(t, i->extensions.len != 0);
		DD_EXPECT(t, i->family != LF_FILE_FAMILY_UNKNOWN);

		for (k = 0; k < i->extensions.len; ++k)
		{
			const dd_string e = i->extensions.p[k];
			size_t seen;
			bool repeated = false;

			DD_EXPECT(t, e.len > 1 && e.p[0] == '.');
			DD_EXPECT(t, !has_upper_case(e));
			for (seen = 0; seen < extension_count; ++seen)
			{
				repeated = repeated || dd_string_eq(extensions[seen], e);
			}
			DD_EXPECT(t, !repeated);
			if (extension_count < sizeof extensions / sizeof extensions[0])
			{
				extensions[extension_count++] = e;
			}
			DD_EXPECT_EQ_U64(t, (uint32_t)i->type, (uint32_t)lf_file_type_from_extension(e));
		}

		/* Each area's own query says what the table says. */
		DD_EXPECT(t, can_update == (i->update_format != LF_FILE_FORMAT_UNKNOWN));
		DD_EXPECT(t, can_update == lf_can_update(i->update_format));
		if (can_update)
		{
			DD_EXPECT(t, lf_file_type_info_can(i, LF_CAPABILITY_READ_PACKET));
		}

		if (i->family == LF_FILE_FAMILY_IMAGE)
		{
			DD_EXPECT(t, i->image != LF_IMAGE_FORMAT_UNKNOWN && i->media == LF_MEDIA_FORMAT_UNKNOWN);
			DD_EXPECT(t, lf_file_type_info_can(i, LF_CAPABILITY_SCAN) == lf_can_scan(i->image));
			DD_EXPECT(t, lf_file_type_info_can(i, LF_CAPABILITY_DECODE) == lf_can_decode(i->image));
			DD_EXPECT(t, lf_file_type_info_can(i, LF_CAPABILITY_DECODE_DOCUMENT) == lf_can_decode_document(i->image));
			DD_EXPECT(t, !lf_file_type_info_can(i, LF_CAPABILITY_SCAN_MEDIA));
		}
		else
		{
			DD_EXPECT(t, i->media != LF_MEDIA_FORMAT_UNKNOWN && i->image == LF_IMAGE_FORMAT_UNKNOWN);
			DD_EXPECT(t, lf_file_type_info_can(i, LF_CAPABILITY_SCAN_MEDIA));
			DD_EXPECT(t,
			          !lf_file_type_info_can(i, LF_CAPABILITY_SCAN) && !lf_file_type_info_can(i, LF_CAPABILITY_DECODE));
		}
	}

	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, (uint32_t)lf_file_type_info_of(LF_FILE_TYPE_UNKNOWN)->type);
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, (uint32_t)lf_file_type_info_of((lf_file_type)200)->type);
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_JPEG, (uint32_t)lf_file_type_from_extension(dd_string_cstr(".JPG")));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_MPEG_AUDIO, (uint32_t)lf_file_type_from_extension(dd_string_cstr("Mp3")));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_HEIF, (uint32_t)lf_file_type_from_extension(dd_string_cstr(".avif")));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, (uint32_t)lf_file_type_from_extension(dd_string_cstr(".exe")));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, (uint32_t)lf_file_type_from_extension(dd_string_cstr("")));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, (uint32_t)lf_file_type_from_extension(dd_string_cstr(".")));
}

static void supports_says_what_the_format_table_says_and_holds_what_version_h_says_the_build_holds(dd_test* t)
{
	const lf_file_type_info_list types = lf_file_types();
	size_t n;

	for (n = 0; n < types.len; ++n)
	{
		const lf_file_type_info* i = &types.p[n];
		DD_EXPECT_EQ_U64(t, (uint32_t)i->capabilities, (uint32_t)lf_supports_file_type(i->type));
		if (i->image != LF_IMAGE_FORMAT_UNKNOWN)
		{
			DD_EXPECT_EQ_U64(t, (uint32_t)i->capabilities, (uint32_t)lf_supports_image_format(i->image));
		}
	}

	DD_EXPECT_EQ_U64(t, LF_CAPABILITY_NONE, (uint32_t)lf_supports_image_format(LF_IMAGE_FORMAT_UNKNOWN));
	DD_EXPECT(t, !lf_supports_file_type_capability(LF_FILE_TYPE_PNG, LF_CAPABILITY_NONE));

	DD_EXPECT(t, lf_supports_image_format_capability(LF_IMAGE_FORMAT_HEIF, LF_CAPABILITY_DECODE) == (LF_HAS_HEIF == 1));
	DD_EXPECT(t, lf_supports_file_type_capability(LF_FILE_TYPE_BMP, LF_CAPABILITY_DECODE_DOCUMENT));

	DD_EXPECT(t, lf_supports_encode_format(LF_ENCODE_FORMAT_JPEG) == (LF_HAS_JPEG == 1));
	DD_EXPECT(t, lf_supports_encode_format(LF_ENCODE_FORMAT_PNG) == (LF_HAS_PNG == 1));
	DD_EXPECT(t, lf_supports_encode_format(LF_ENCODE_FORMAT_WEBP) == (LF_HAS_WEBP == 1));
	DD_EXPECT(t, lf_supports_encode_format(LF_ENCODE_FORMAT_AVIF) == (LF_HAS_AVIF_ENCODE != 0));
	DD_EXPECT(t, !lf_supports_encode_format(LF_ENCODE_FORMAT_HEIC));
	DD_EXPECT(t, lf_supports_encode_format(LF_ENCODE_FORMAT_JXL) == (LF_HAS_JXL == 1));
	DD_EXPECT(t, lf_supports_encode_format(LF_ENCODE_FORMAT_GIF) == (LF_HAS_GIF == 1));
	DD_EXPECT(t, lf_supports_encode_format(LF_ENCODE_FORMAT_TIFF) == (LF_HAS_TIFF == 1));
	DD_EXPECT(t, lf_supports_encode_format(LF_ENCODE_FORMAT_BMP));
}

static void an_id3_tagged_flac_is_flac_to_every_operation(dd_test* t)
{
	dd_view_u8 packet;
	dd_view_u8 frames[2];
	dd_view_u8 file;
	dd_view_u8 plain;
	const lf_media_scan_result* scanned;
	const lf_packet_result* read;
	const lf_packet_result* none;
	lf_metadata_update edit;
	lf_write_plan plan;

	lft_begin(t);
	packet = packet_titled(t, "Packet title");
	frames[0] = lft_id3_text_frame(3, "TIT2", "ID3 title");
	frames[1] = lft_id3_private_frame(3, "XMP", packet, 0);
	file = flac_after_id3(frames, 2);

	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_FLAC, (uint32_t)identified(file));

	scanned = scan_av(t, file);
	DD_EXPECT_EQ_U64(t, 1, scanned->success);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_FLAC, scanned->format);
	DD_EXPECT_STR(t, "Vorbis title", media_text(scanned, scanned->properties.title));
	DD_EXPECT_BYTES(t, packet, media_xmp(scanned));

	/* The packet reads where the scan finds it; FLAC is not one libfiles updates, so nothing is written to a tag a FLAC
	   player would not read. */
	read = packet_of(t, file);
	DD_EXPECT_EQ_U64(t, 1, read->readable);
	DD_EXPECT_BYTES(t, packet, dd_block_bytes(&read->block, read->packet));

	edit = new_title();
	plan = plan_of(file, &edit);
	DD_EXPECT(t, !lf_write_plan_ok(&plan));
	DD_EXPECT_STR(t, "this file format cannot be updated", dd_string_cstr(plan.error.text));

	/* A FLAC without a tag has a packet that is known to be absent. */
	plain = lft_cat(2, lft_str("fLaC"), streaminfo_block(true));
	none = packet_of(t, plain);
	DD_EXPECT(t, none->readable == 1 && none->packet.len == 0);
	DD_EXPECT_EQ_U64(t, 0, scan_av(t, plain)->xmp.len);
	lft_end(t);
}

/* An AIFF chunk holding a packet, as Adobe's APPL chunk signed "XMP " does. */
static dd_view_u8 aiff_xmp(dd_view_u8 packet)
{
	return lft_aiff_chunk("APPL", lft_cat(2, lft_str("XMP "), packet));
}

static void read_packet_reads_an_aiff_s_packet_where_its_scan_finds_it(dd_test* t)
{
	dd_view_u8 last;
	dd_view_u8 tag_frame;
	dd_view_u8 chunks[4];
	dd_view_u8 file;
	dd_view_u8 bare;
	const lf_media_scan_result* scanned;
	const lf_packet_result* read;
	const lf_packet_result* none;
	lf_metadata_update nothing;
	lf_write_plan plan;

	lft_begin(t);
	last = packet_titled(t, "Last");
	tag_frame = lft_id3_private_frame(3, "XMP", packet_titled(t, "In the ID3 chunk"), 0);
	chunks[0] = lft_aiff_comm(2, 44100, 16, 44100.0);
	chunks[1] = aiff_xmp(packet_titled(t, "First"));
	chunks[2] = aiff_xmp(last);
	chunks[3] = lft_aiff_chunk("ID3 ", lft_id3_tag(3, &tag_frame, 1, 0, 0));
	file = lft_aiff_form("AIFF", chunks, 4);

	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_AIFF, (uint32_t)identified(file));

	scanned = scan_av(t, file);
	DD_EXPECT_EQ_U64(t, 1, scanned->success);
	DD_EXPECT_BYTES(t, last, media_xmp(scanned));

	read = packet_of(t, file);
	DD_EXPECT_EQ_U64(t, 1, read->readable);
	DD_EXPECT_BYTES(t, last, dd_block_bytes(&read->block, read->packet));

	nothing = with_xmp(NULL);
	plan = plan_of(file, &nothing);
	DD_EXPECT(t, !lf_write_plan_ok(&plan));

	/* Without a packet chunk the packet is known to be absent; the scan finds none either. */
	bare = lft_aiff_form("AIFF", chunks, 1);
	none = packet_of(t, bare);
	DD_EXPECT(t, none->readable == 1 && none->packet.len == 0);
	DD_EXPECT_EQ_U64(t, 0, scan_av(t, bare)->xmp.len);
	lft_end(t);
}

/* An MP3 whose ID3v2.4 tag has iTunes' plain sizes: a user text frame of 300 bytes, whose size as a plain number, 00 00
   01 2C, reads as 172 when syncsafe, which ends the walk in the middle of its text; an album; and a packet. */
typedef struct itunes_mp3
{
	dd_view_u8 notes;
	dd_view_u8 album;
	dd_view_u8 xmp;
	dd_view_u8 file;
} itunes_mp3;

static itunes_mp3 make_itunes_mp3(dd_view_u8 packet)
{
	itunes_mp3 m;
	dd_view_u8 frames[3];

	m.notes = lft_id3_frame(4, "TXXX", lft_cat(4, lft_zeros(1), lft_str("Notes"), lft_zeros(1), lft_fill(292, 'x')), 0,
	                        true);
	m.album = lft_id3_frame(4, "TALB", lft_cat(2, lft_zeros(1), lft_str("Album")), 0, true);
	m.xmp = lft_id3_frame(4, "PRIV", lft_cat(3, lft_str("XMP"), lft_zeros(1), packet), 0, true);
	frames[0] = m.notes;
	frames[1] = m.album;
	frames[2] = m.xmp;
	m.file = lft_cat(2, lft_id3_tag(4, frames, 3, 64, 0), lft_mpeg_frames(8));
	return m;
}

static void an_edit_to_an_mp3_whose_id3v2_4_tag_has_itunes_plain_sizes_keeps_every_frame(dd_test* t)
{
	dd_view_u8 packet;
	itunes_mp3 m;
	const lf_media_scan_result* before;
	const lf_media_scan_result* after;
	lf_metadata_update edit;
	written out;

	lft_begin(t);
	packet = packet_titled(t, "Packet title");
	m = make_itunes_mp3(packet);

	before = scan_av(t, m.file);
	DD_EXPECT_EQ_U64(t, 1, before->success);
	DD_EXPECT_STR(t, "Album", media_text(before, before->properties.album));
	DD_EXPECT_BYTES(t, packet, media_xmp(before));
	DD_EXPECT_BYTES(t, packet, packet_bytes(t, m.file));

	edit = new_title();
	out = update(t, m.file, &edit);
	DD_EXPECT(t, lf_write_plan_ok(&out.plan));

	/* Every frame the edit does not own is kept byte for byte. */
	DD_EXPECT(t, lft_contains(out.file, m.notes));
	DD_EXPECT(t, lft_contains(out.file, m.album));
	DD_EXPECT(t, lft_contains(out.file, m.xmp));

	after = scan_av(t, out.file);
	DD_EXPECT_EQ_U64(t, 1, after->success);
	DD_EXPECT_STR(t, "New title", media_text(after, after->properties.title));
	DD_EXPECT_STR(t, "Album", media_text(after, after->properties.album));
	DD_EXPECT_BYTES(t, packet, media_xmp(after));
	DD_EXPECT_EQ_U64(t, 1, tags_named(after, "TXXX:Notes"));
	DD_EXPECT_BYTES(t, packet, packet_bytes(t, out.file));
	lft_end(t);
}

static void an_xmp_edit_to_an_mp3_whose_id3v2_4_tag_has_itunes_plain_sizes_keeps_them_plain_and_every_frame(dd_test* t)
{
	dd_view_u8 packet;
	itunes_mp3 m;
	lf_xmp_meta* meta;
	lf_metadata_update u;
	written out;
	written again;
	const lf_media_scan_result* after;
	const lf_media_scan_result* again_scan;

	lft_begin(t);
	packet = packet_titled(t, "Packet title");
	m = make_itunes_mp3(packet);

	/* The packet frame the edit writes is far over 127 bytes, where a syncsafe size and a plain one differ: written
	   syncsafe among plain frames, neither reading of the tag walks it whole, and the frames past the first a walk
	   misreads were lost - for good at the next edit. */
	meta = packet_parsed(t, packet);
	set_title(t, meta, "New title");
	u = with_xmp(meta);
	out = update(t, m.file, &u);
	DD_EXPECT(t, lf_write_plan_ok(&out.plan));
	DD_EXPECT(t, lft_contains(out.file, m.notes));
	DD_EXPECT(t, lft_contains(out.file, m.album));

	after = scan_av(t, out.file);
	DD_EXPECT_EQ_U64(t, 1, after->success);
	DD_EXPECT_STR(t, "Album", media_text(after, after->properties.album));
	DD_EXPECT_EQ_U64(t, 1, tags_named(after, "TXXX:Notes"));
	DD_EXPECT_STR(t, "New title", title_in(t, media_xmp(after)));
	DD_EXPECT_STR(t, "New title", title_in(t, packet_bytes(t, out.file)));

	/* The edit after it finds every frame too. */
	set_title(t, meta, "Again");
	again = update(t, out.file, &u);
	DD_EXPECT(t, lf_write_plan_ok(&again.plan));
	DD_EXPECT(t, lft_contains(again.file, m.notes));
	DD_EXPECT(t, lft_contains(again.file, m.album));
	again_scan = scan_av(t, again.file);
	DD_EXPECT_STR(t, "Album", media_text(again_scan, again_scan->properties.album));
	DD_EXPECT_STR(t, "Again", title_in(t, packet_bytes(t, again.file)));
	lft_end(t);
}

static void an_unsynchronised_id3_tag_s_packet_reads_the_same_in_the_scan_and_read_packet(dd_test* t)
{
	/* 0xFF in the packet's text is stored with a zero after it. */
	static const char packet[] = "<x:xmpmeta>\xFF\xFE</x:xmpmeta>";
	dd_view_u8 body;
	dd_view_u8 file;
	const lf_media_scan_result* scanned;
	const lf_packet_result* read;
	lf_metadata_update edit;
	lf_write_plan plan;

	lft_begin(t);
	body = lft_unsynchronised(
		lft_cat(2, lft_id3_text_frame(3, "TIT2", "Title"), lft_id3_private_frame(3, "XMP", lft_text(packet), 0)));
	file = lft_cat(5, lft_str("ID3"), lft_u8s(3, 3, 0, 0x80), syncsafe_bytes(body.len), body, lft_mpeg_frames(8));

	scanned = scan_av(t, file);
	DD_EXPECT_EQ_U64(t, 1, scanned->success);
	DD_EXPECT_STR(t, "Title", media_text(scanned, scanned->properties.title));
	DD_EXPECT_BYTES(t, lft_text(packet), media_xmp(scanned));

	read = packet_of(t, file);
	DD_EXPECT_EQ_U64(t, 1, read->readable);
	DD_EXPECT_BYTES(t, lft_text(packet), dd_block_bytes(&read->block, read->packet));

	/* The writer still takes no unsynchronised tag. */
	edit = new_title();
	plan = plan_of(file, &edit);
	DD_EXPECT(t, !lf_write_plan_ok(&plan));
	DD_EXPECT_STR(t, "an ID3 tag with unsynchronisation cannot be updated", dd_string_cstr(plan.error.text));
	lft_end(t);
}

static void a_damaged_id3_tag_has_no_packet_in_the_scan_or_read_packet(dd_test* t)
{
	dd_view_u8 frames[2];
	dd_view_u8 damaged;
	dd_view_u8 complete;
	dd_view_u8 cut;
	const lf_media_scan_result* scanned;
	lf_metadata_update nothing;
	lf_write_plan plan;

	lft_begin(t);
	/* After the packet, a frame that claims more than the tag holds. */
	frames[0] = lft_id3_private_frame(3, "XMP", packet_titled(t, "Packet title"), 0);
	frames[1] = lft_cat(5, lft_str("TALB"), lft_be32(4000), lft_be16(0), lft_zeros(1), lft_str("Album"));
	damaged = lft_cat(2, lft_id3_tag(3, frames, 2, 0, 0), lft_mpeg_frames(8));

	scanned = scan_av(t, damaged);
	DD_EXPECT_EQ_U64(t, 1, scanned->success);
	DD_EXPECT_EQ_U64(t, 0, scanned->xmp.len);
	DD_EXPECT_EQ_U64(t, 0, packet_of(t, damaged)->readable);

	nothing = with_xmp(NULL);
	plan = plan_of(damaged, &nothing);
	DD_EXPECT(t, !lf_write_plan_ok(&plan));

	/* A tag that runs past the end of the file. */
	complete = lft_id3_tag(3, frames, 1, 32, 0);
	cut = lft_cut(complete, complete.len - 8);
	DD_EXPECT_EQ_U64(t, 0, scan_av(t, cut)->xmp.len);
	DD_EXPECT_EQ_U64(t, 0, packet_of(t, cut)->readable);
	lft_end(t);
}

static void an_id3v2_4_packet_frame_with_a_data_length_indicator_is_read_and_replaced(dd_test* t)
{
	dd_view_u8 packet;
	dd_view_u8 data;
	dd_view_u8 frames[2];
	dd_view_u8 file;
	lf_xmp_meta* meta;
	lf_metadata_update u;
	written out;
	const lf_media_scan_result* after;

	lft_begin(t);
	packet = packet_titled(t, "Old title");
	data = lft_cat(3, lft_str("XMP"), lft_zeros(1), packet);
	frames[0] = lft_id3_text_frame(4, "TIT2", "Title");
	frames[1] = lft_id3_frame(4, "PRIV", lft_cat(2, syncsafe_bytes(data.len), data), 0x0001, false);
	file = lft_cat(2, lft_id3_tag(4, frames, 2, 256, 0), lft_mpeg_frames(8));

	DD_EXPECT_BYTES(t, packet, media_xmp(scan_av(t, file)));
	DD_EXPECT_BYTES(t, packet, packet_bytes(t, file));

	/* The edit replaces that frame rather than adding a second packet behind it. */
	meta = packet_parsed(t, packet);
	set_title(t, meta, "New title");
	u = with_xmp(meta);
	out = update(t, file, &u);
	DD_EXPECT(t, lf_write_plan_ok(&out.plan));

	after = scan_av(t, out.file);
	DD_EXPECT_STR(t, "New title", title_in(t, media_xmp(after)));
	DD_EXPECT_STR(t, "New title", title_in(t, packet_bytes(t, out.file)));
	DD_EXPECT_EQ_U64(t, 1, tags_named(after, "PRIV:XMP"));
	lft_end(t);
}

/* An EXIF block of one SHORT entry. */
static dd_view_u8 exif_with(uint32_t tag, uint32_t value)
{
	return lft_cat(10, lft_str("II"), lft_le16(42), lft_le32(8), lft_le16(1), lft_le16(tag), lft_le16(3), lft_le32(1),
	               lft_le16(value), lft_le16(0), lft_le32(0));
}

/* The rating an EXIF block reads into *rating; false when it has none. */
static bool exif_rating(dd_test* t, dd_view_u8 tiff, int32_t* rating)
{
	dd_pack pack = lft_pack();
	const lf_exif_metadata* out = NULL;
	bool has = false;

	*rating = 0;
	if (DD_EXPECT_OK(t, lf_read_exif(tiff, lft_scratch(), &pack, &out, NULL)) && out->data.has_rating != 0)
	{
		*rating = out->data.rating;
		has = true;
	}
	return has;
}

static void a_rating_reads_the_same_whichever_container_holds_it(dd_test* t)
{
	uint32_t percent;
	int32_t rating;

	lft_begin(t);
	/* EXIF's RatingPercent, and its Rating holding a percent, read as a FLAC's RATING comment does. */
	for (percent = 6; percent <= 100; ++percent)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const int32_t stars = lf_stars_from_percent((int32_t)percent);
		char value[16];
		const char* fields[1];
		int32_t from_percent;
		int32_t from_rating;
		const lf_media_scan_result* scanned;

		DD_EXPECT(t, exif_rating(t, exif_with(0x4749, percent), &from_percent) && from_percent == stars);
		DD_EXPECT(t, exif_rating(t, exif_with(0x4746, percent), &from_rating) && from_rating == stars);

		(void)snprintf(value, sizeof value, "RATING=%" PRIu64, (uint64_t)percent);
		fields[0] = value;
		scanned = scan_av(t, lft_cat(3, lft_str("fLaC"), streaminfo_block(false),
		                             lft_flac_block(4, lft_vorbis_comment_block(fields, 1, NULL), true)));
		DD_EXPECT(t, scanned->properties.has_rating == 1 && scanned->properties.rating == stars);
		dd_arena_restore(lft_arena(), mark);
	}

	DD_EXPECT(t, exif_rating(t, exif_with(0x4749, 0), &rating) && rating == 0);
	DD_EXPECT(t, exif_rating(t, exif_with(0x4746, 0xFFFF), &rating) && rating == -1);
	lft_end(t);
}

static void an_mp4_s_packet_is_found_however_many_boxes_come_before_its_user_data(dd_test* t)
{
	dd_view_u8 packet;
	lft_buf movie;
	dd_view_u8 free_box;
	dd_view_u8 file;
	const lf_packet_result* read;
	size_t i;

	lft_begin(t);
	packet = packet_titled(t, "Packet title");
	movie = lft_builder();
	lft_put(&movie, lft_iso_full_box("mvhd", 0, 0,
	                                 lft_cat(14, lft_be32(0), lft_be32(0), lft_be32(1000), lft_be32(5000),
	                                         lft_be32(0x00010000), lft_be16(0x0100), lft_zeros(10),
	                                         lft_be32(0x00010000), lft_zeros(12), lft_be32(0x00010000), lft_zeros(12),
	                                         lft_be32(0x40000000), lft_zeros(24), lft_be32(1))));
	free_box = lft_iso_box("free", dd_view_u8_make(NULL, 0));
	for (i = 0; i < 4100; ++i)
	{
		lft_put(&movie, free_box);
	}
	lft_put(&movie, lft_iso_box("udta", lft_iso_box("XMP_", packet)));

	file = lft_cat(3, lft_iso_box("ftyp", lft_cat(3, lft_str("qt  "), lft_be32(0), lft_str("qt  "))),
	               lft_iso_box("moov", lft_buf_view(&movie)), lft_iso_box("mdat", lft_zeros(16)));

	read = packet_of(t, file);
	DD_EXPECT_EQ_U64(t, 1, read->readable);
	DD_EXPECT_BYTES(t, packet, dd_block_bytes(&read->block, read->packet));
	DD_EXPECT_BYTES(t, packet, media_xmp(scan_av(t, file)));
	lft_end(t);
}

static bool starts_with(dd_string s, const char* prefix)
{
	const size_t n = strlen(prefix);
	return s.len >= n && (n == 0 || memcmp(s.p, prefix, n) == 0);
}

static void a_media_scan_inflates_compressed_tags_within_its_budget(dd_test* t)
{
	dd_view_u8 frames[10];
	dd_view_u8 file;
	lf_scan_limits limits;
	const lf_media_scan_result* scanned;
	const lf_media_scan_result* all;
	lf_media_tag_list tags;
	size_t read_notes = 0;
	size_t described = 0;
	size_t all_notes = 0;
	size_t i;

	lft_begin(t);
	/* Ten compressed text frames of 100 bytes each, read with room for three. */
	for (i = 0; i < 10; ++i)
	{
		char note[16];
		(void)snprintf(note, sizeof note, "Note %" PRIu64, (uint64_t)i);
		frames[i] = lft_id3_compressed_frame("TXXX",
		                                     lft_cat(4, lft_zeros(1), lft_str(note), lft_zeros(1), lft_fill(91, 'a')));
	}
	file = lft_cat(2, lft_id3_tag(3, frames, 10, 0, 0), lft_mpeg_frames(8));

	limits = lf_scan_limits_default();
	limits.media_inflated_bytes = 320;
	scanned = scan_av_within(t, file, &limits);
	DD_EXPECT_EQ_U64(t, 1, scanned->success);

	tags = lf_media_scan_tags(scanned);
	for (i = 0; i < tags.len; ++i)
	{
		const dd_string key = media_text(scanned, tags.p[i].key);
		if (starts_with(key, "TXXX:Note"))
		{
			++read_notes;
		}
		else if (dd_string_eq(key, dd_string_cstr("TXXX")))
		{
			++described;
		}
	}
	DD_EXPECT_EQ_U64(t, 3, read_notes);
	DD_EXPECT_EQ_U64(t, 7, described);

	/* The default budget reads them all. */
	all = scan_av(t, file);
	tags = lf_media_scan_tags(all);
	for (i = 0; i < tags.len; ++i)
	{
		all_notes += starts_with(media_text(all, tags.p[i].key), "TXXX:Note") ? 1u : 0u;
	}
	DD_EXPECT_EQ_U64(t, 10, all_notes);
	lft_end(t);
}

static void an_ogg_scan_bounds_what_it_checks_of_capture_patterns_that_are_no_pages(dd_test* t)
{
	/* Each "OggS" claims a page of every segment it could hold, so checking each in turn would cost a page's CRC for
	   every seven bytes of the file. */
	static const uint8_t pattern[7] = {'O', 'g', 'g', 'S', 0, 0xFF, 0xFF};
	lft_buf f;
	const lf_media_scan_result* scanned;
	size_t i;

	lft_begin(t);
	f = lft_builder();
	for (i = 0; i < 300000; ++i)
	{
		lft_put(&f, dd_view_u8_make(pattern, sizeof pattern));
	}
	scanned = scan_av(t, lft_buf_view(&f));
	DD_EXPECT_EQ_U64(t, 0, scanned->success);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_OGG, scanned->format);
	lft_end(t);
}

/* A 64 x 48 JPEG: a frame header of the given marker and precision, a component for each sampling given - the luma's
   first - JFIF's marker when there are three, and a scan of zeros. */
static dd_view_u8 jpeg_still(uint32_t sof, uint32_t precision, const uint32_t* sampling, size_t count)
{
	lft_buf j = lft_builder();
	uint32_t c;

	lft_put_u8(&j, 0xFF);
	lft_put_u8(&j, 0xD8);
	if (count == 3)
	{
		lft_put_u8(&j, 0xFF);
		lft_put_u8(&j, 0xE0);
		lft_put_be16(&j, 16);
		lft_put(&j, lft_lit("JFIF\0", 5));
		lft_put(&j, lft_u8s(3, 1, 1, 0));
		lft_put_be16(&j, 1);
		lft_put_be16(&j, 1);
		lft_put(&j, lft_u8s(2, 0, 0));
	}

	lft_put_u8(&j, 0xFF);
	lft_put_u8(&j, sof);
	lft_put_be16(&j, 8 + 3 * (uint32_t)count);
	lft_put_u8(&j, precision);
	lft_put_be16(&j, 48);
	lft_put_be16(&j, 64);
	lft_put_u8(&j, (uint32_t)count);
	for (c = 0; c < count; ++c)
	{
		lft_put_u8(&j, c + 1);
		lft_put_u8(&j, sampling[c]);
		lft_put_u8(&j, 0);
	}

	lft_put_u8(&j, 0xFF);
	lft_put_u8(&j, 0xDA);
	lft_put_be16(&j, 6 + 2 * (uint32_t)count);
	lft_put_u8(&j, (uint32_t)count);
	for (c = 0; c < count; ++c)
	{
		lft_put_u8(&j, c + 1);
		lft_put_u8(&j, 0);
	}
	lft_put(&j, lft_u8s(3, 0, 63, 0));
	lft_put_zeros(&j, 16);
	lft_put_u8(&j, 0xFF);
	lft_put_u8(&j, 0xD9);
	return lft_buf_view(&j);
}

static dd_view_u8 png_still(uint32_t depth, uint32_t color_type, uint32_t palette_entries)
{
	const dd_view_u8 ihdr = lft_cat(3, lft_be32(64), lft_be32(48), lft_u8s(5, (int)depth, (int)color_type, 0, 0, 0));
	const dd_view_u8 plte = palette_entries != 0
	                            ? lft_png_chunk_of("PLTE", lft_zeros(3 * (size_t)palette_entries), false)
	                            : lft_zeros(0);
	return lft_cat(5, lft_png_signature(), lft_png_chunk_of("IHDR", ihdr, false), plte,
	               lft_png_chunk_of("IDAT", lft_zeros(8), false), lft_png_chunk_of("IEND", lft_zeros(0), false));
}

/* A Photoshop document's header, its colour data - an indexed image's table - and no resources. */
static dd_view_u8 psd_still(uint32_t channels, uint32_t depth, uint32_t mode)
{
	const uint32_t colours = mode == 2 ? 768u : 0u;
	lft_buf p = lft_builder();

	lft_put_text(&p, "8BPS");
	lft_put_be16(&p, 1);
	lft_put_zeros(&p, 6);
	lft_put_be16(&p, channels);
	lft_put_be32(&p, 48);
	lft_put_be32(&p, 64);
	lft_put_be16(&p, depth);
	lft_put_be16(&p, mode);
	lft_put_be32(&p, colours);
	lft_put_zeros(&p, colours);
	lft_put_be32(&p, 0);
	lft_put_zeros(&p, 16);
	return lft_buf_view(&p);
}

/* An entry of a test TIFF: SHORT (3) or LONG (4) values. */
typedef struct tiff_field
{
	uint32_t tag;
	uint32_t type;
	uint32_t values[4];
	size_t count;
} tiff_field;

static tiff_field field_of(uint32_t tag, uint32_t value)
{
	tiff_field f;
	memset(&f, 0, sizeof f);
	f.tag = tag;
	f.type = 3;
	f.values[0] = value;
	f.count = 1;
	return f;
}

static const uint8_t jpeg_marks[4] = {0xFF, 0xD8, 0xFF, 0xD9};

/* A little-endian TIFF of a 64 x 48 picture: IFD0 with these entries besides its size, the values too long for an entry
   after it, and when asked an IFD1 whose thumbnail is a four-byte JPEG. */
static dd_view_u8 tiff_still(const tiff_field* given, size_t given_count, bool thumbnail)
{
	tiff_field entries[12];
	size_t count = 0;
	size_t i;
	uint32_t outside;
	lft_buf values = lft_builder();
	lft_buf out = lft_builder();

	for (i = 0; i < given_count && count < 10; ++i)
	{
		entries[count++] = given[i];
	}
	entries[count++] = field_of(0x0100, 64);
	entries[count++] = field_of(0x0101, 48);
	for (i = 1; i < count; ++i)
	{
		const tiff_field e = entries[i];
		size_t j = i;
		while (j > 0 && entries[j - 1].tag > e.tag)
		{
			entries[j] = entries[j - 1];
			--j;
		}
		entries[j] = e;
	}

	outside = 8u + 2u + 12u * (uint32_t)count + 4u;
	lft_put_text(&out, "II");
	lft_put_le16(&out, 42);
	lft_put_le32(&out, 8);
	lft_put_le16(&out, (uint32_t)count);
	for (i = 0; i < count; ++i)
	{
		const tiff_field* e = &entries[i];
		lft_buf field = lft_builder();
		size_t v;

		for (v = 0; v < e->count; ++v)
		{
			if (e->type == 3)
			{
				lft_put_le16(&field, e->values[v]);
			}
			else
			{
				lft_put_le32(&field, e->values[v]);
			}
		}
		lft_put_le16(&out, e->tag);
		lft_put_le16(&out, e->type);
		lft_put_le32(&out, (uint32_t)e->count);
		if (field.len <= 4)
		{
			lft_put(&out, lft_buf_view(&field));
			lft_put_zeros(&out, 4 - field.len);
		}
		else
		{
			lft_put_le32(&out, outside);
			outside += (uint32_t)field.len;
			lft_put(&values, lft_buf_view(&field));
		}
	}

	lft_put_le32(&out, thumbnail ? outside : 0u);
	lft_put(&out, lft_buf_view(&values));
	if (thumbnail)
	{
		lft_put_le16(&out, 2);
		lft_put_le16(&out, 0x0201);
		lft_put_le16(&out, 4);
		lft_put_le32(&out, 1);
		lft_put_le32(&out, outside + 30u);
		lft_put_le16(&out, 0x0202);
		lft_put_le16(&out, 4);
		lft_put_le32(&out, 1);
		lft_put_le32(&out, 4);
		lft_put_le32(&out, 0);
		lft_put(&out, dd_view_u8_make(jpeg_marks, sizeof jpeg_marks));
	}
	lft_put_zeros(&out, 16);
	return lft_buf_view(&out);
}

/* A picture format, as the scans and the video readers state it. */
static lf_picture_format pic(lf_chroma_format chroma, uint32_t depth, bool alpha, bool palette)
{
	lf_picture_format p;
	p.chroma = (uint32_t)chroma;
	p.bit_depth = depth;
	p.alpha = alpha ? 1u : 0u;
	p.palette = palette ? 1u : 0u;
	return p;
}

static bool same_picture(lf_picture_format a, lf_picture_format b)
{
	return a.chroma == b.chroma && a.bit_depth == b.bit_depth && a.alpha == b.alpha && a.palette == b.palette;
}

/* The name a picture format has, as lf_picture_format_name writes it. */
static dd_string picture_name(lf_picture_format format)
{
	uint8_t out[LF_PICTURE_NAME_MAX];
	const size_t n = lf_picture_format_name(&format, dd_slice_u8_make(out, sizeof out));
	return dd_string_of_bytes(lft_bytes(out, n <= sizeof out ? n : 0));
}

/* The pixel format a video states, as lf_video_format_pixel_format writes it. */
static dd_string video_pixel_format(const lf_video_format* video)
{
	uint8_t out[LF_PICTURE_NAME_MAX];
	const size_t n = lf_video_format_pixel_format(video, dd_slice_u8_make(out, sizeof out));
	return dd_string_of_bytes(lft_bytes(out, n <= sizeof out ? n : 0));
}

/* The video a codec header describes: its draft, with the fields a video format keeps. */
static lf_video_format as_video(const lf_video_header* h)
{
	lf_video_draft draft;
	lf_video_format v;

	memset(&draft, 0, sizeof draft);
	memset(&v, 0, sizeof v);
	lf_apply_video_header(h, &draft);
	v.frame_rate = draft.frame_rate;
	v.width = draft.width;
	v.height = draft.height;
	v.pixel_aspect_width = draft.pixel_aspect_width;
	v.pixel_aspect_height = draft.pixel_aspect_height;
	v.rotation = draft.rotation;
	v.mirrored = draft.mirrored ? 1u : 0u;
	v.chroma = draft.chroma;
	v.bit_depth = draft.bit_depth;
	v.alpha = draft.alpha ? 1u : 0u;
	v.interlaced = draft.interlaced ? 1u : 0u;
	v.full_range = draft.full_range ? 1u : 0u;
	v.color_primaries = draft.color_primaries;
	v.transfer = draft.transfer;
	v.matrix = draft.matrix;
	return v;
}

/* What a still's scan says of its picture, copied out of the record. */
typedef struct still_facts
{
	lf_picture_format picture;
	uint32_t width;
	uint32_t height;
	bool success;
	dd_string pixel_format;
} still_facts;

static still_facts scan_still(dd_test* t, dd_view_u8 file)
{
	const lf_scan_record r = lft_scan(t, file, NULL);
	const dd_string name = lf_short_text_string(&r.pixel_format);
	still_facts f;

	f.picture = r.picture;
	f.width = r.width;
	f.height = r.height;
	f.success = lf_scan_has(&r, LF_SCAN_SUCCESS);
	f.pixel_format = dd_string_of_bytes(lft_bytes(name.p, name.len));
	return f;
}

static lf_picture_format still_picture(dd_test* t, dd_view_u8 file)
{
	return scan_still(t, file).picture;
}

static dd_string still_picture_name(dd_test* t, dd_view_u8 file)
{
	return picture_name(still_picture(t, file));
}

static void a_picture_format_has_one_name_a_still_s_or_a_video_s(dd_test* t)
{
	lf_picture_format none;
	lf_video_format v;

	lft_begin(t);
	memset(&none, 0, sizeof none);
	DD_EXPECT_STR(t, "", picture_name(none));
	DD_EXPECT_STR(t, "gray", picture_name(pic(LF_CHROMA_FORMAT_GRAY, 8, false, false)));
	DD_EXPECT_STR(t, "graya 16bit", picture_name(pic(LF_CHROMA_FORMAT_GRAY, 16, true, false)));
	DD_EXPECT_STR(t, "yuv420 10bit", picture_name(pic(LF_CHROMA_FORMAT_YUV420, 10, false, false)));
	DD_EXPECT_STR(t, "yuva422", picture_name(pic(LF_CHROMA_FORMAT_YUV422, 8, true, false)));
	DD_EXPECT_STR(t, "yuv411", picture_name(pic(LF_CHROMA_FORMAT_YUV411, 8, false, false)));
	DD_EXPECT_STR(t, "rgba", picture_name(pic(LF_CHROMA_FORMAT_RGB, 8, true, false)));
	DD_EXPECT_STR(t, "cmyk 16bit", picture_name(pic(LF_CHROMA_FORMAT_CMYK, 16, false, false)));
	DD_EXPECT_STR(t, "ycck", picture_name(pic(LF_CHROMA_FORMAT_YCCK, 8, false, false)));
	DD_EXPECT_STR(t, "lab", picture_name(pic(LF_CHROMA_FORMAT_LAB, 8, false, false)));
	DD_EXPECT_STR(t, "palette", picture_name(pic(LF_CHROMA_FORMAT_RGB, 4, false, true)));

	memset(&v, 0, sizeof v);
	v.chroma = (uint32_t)LF_CHROMA_FORMAT_YUV420;
	v.bit_depth = 10;
	DD_EXPECT(t, same_picture(lf_video_format_picture(&v), pic(LF_CHROMA_FORMAT_YUV420, 10, false, false)));
	DD_EXPECT(t, dd_string_eq(video_pixel_format(&v), picture_name(lf_video_format_picture(&v))));
	DD_EXPECT_STR(t, "yuv420 10bit", video_pixel_format(&v));
	lft_end(t);
}

static void gray_is_gray_to_every_scanner_whatever_each_has_always_called_it(dd_test* t)
{
	static const uint32_t gray[] = {0x11};
	still_facts scans[4];
	tiff_field tiff[2];
	size_t i;

	lft_begin(t);
	tiff[0] = field_of(0x0102, 8);
	tiff[1] = field_of(0x0106, 1);
	scans[0] = scan_still(t, png_still(8, 0, 0));
	scans[1] = scan_still(t, jpeg_still(0xC0, 8, gray, 1));
	scans[2] = scan_still(t, psd_still(1, 8, 1));
	scans[3] = scan_still(t, tiff_still(tiff, 2, false));

	DD_EXPECT_STR(t, "gray", scans[0].pixel_format);
	DD_EXPECT_STR(t, "gray8", scans[1].pixel_format);
	DD_EXPECT_STR(t, "gray8", scans[2].pixel_format);
	DD_EXPECT_STR(t, "", scans[3].pixel_format);

	for (i = 0; i < 4; ++i)
	{
		DD_EXPECT(t, scans[i].success);
		DD_EXPECT(t, same_picture(scans[i].picture, pic(LF_CHROMA_FORMAT_GRAY, 8, false, false)));
	}
	lft_end(t);
}

/* A Windows bitmap of the bit count given. */
static dd_view_u8 bmp_still(uint32_t bit_count)
{
	return lft_cat(8, lft_str("BM"), lft_zeros(12), lft_le32(40), lft_le32(64), lft_le32(48), lft_le16(1),
	               lft_le16(bit_count), lft_zeros(24));
}

static void a_still_s_picture_states_the_depth_alpha_and_palette_its_header_does(dd_test* t)
{
	static const uint32_t gray[] = {0x11};
	static const uint32_t yuv422[] = {0x21, 0x11, 0x11};
	static const uint32_t cmyk[] = {0x11, 0x11, 0x11, 0x11};
	still_facts gray_alpha;
	still_facts gray12;
	dd_view_u8 gif;
	tiff_field fields[4];

	lft_begin(t);
	/* PNG: gray with alpha, which the legacy names never covered, and a palette's index depth. */
	gray_alpha = scan_still(t, png_still(16, 4, 0));
	DD_EXPECT_STR(t, "graya 16bit", picture_name(gray_alpha.picture));
	DD_EXPECT_STR(t, "", gray_alpha.pixel_format);
	DD_EXPECT(t, same_picture(still_picture(t, png_still(4, 3, 16)), pic(LF_CHROMA_FORMAT_RGB, 4, false, true)));
	DD_EXPECT_STR(t, "rgba", still_picture_name(t, png_still(8, 6, 0)));

	/* JPEG: the frame's precision, which the legacy name leaves at 8, and the ink models. */
	gray12 = scan_still(t, jpeg_still(0xC1, 12, gray, 1));
	DD_EXPECT_STR(t, "gray8", gray12.pixel_format);
	DD_EXPECT_STR(t, "gray 12bit", picture_name(gray12.picture));
	DD_EXPECT_STR(t, "yuv422", still_picture_name(t, jpeg_still(0xC0, 8, yuv422, 3)));
	DD_EXPECT_STR(t, "cmyk", still_picture_name(t, jpeg_still(0xC0, 8, cmyk, 4)));

	/* GIF and BMP: palettes of the depth stated, and BMP's direct colour. */
	gif = lft_cat(7, lft_str("GIF89a"), lft_le16(64), lft_le16(48), lft_u8s(3, 0x82, 0, 0), lft_zeros(24),
	              lft_cat(2, lft_u8s(1, 0x2C), lft_zeros(8)), lft_u8s(6, 0, 2, 1, 0, 0, 0x3B));
	DD_EXPECT(t, same_picture(still_picture(t, gif), pic(LF_CHROMA_FORMAT_RGB, 3, false, true)));
	DD_EXPECT(t, same_picture(still_picture(t, bmp_still(8)), pic(LF_CHROMA_FORMAT_RGB, 8, false, true)));
	DD_EXPECT(t, same_picture(still_picture(t, bmp_still(24)), pic(LF_CHROMA_FORMAT_RGB, 8, false, false)));
	DD_EXPECT(t, same_picture(still_picture(t, bmp_still(16)), pic(LF_CHROMA_FORMAT_RGB, 0, false, false)));

	/* PSD: its colour modes, at the depth of a channel. */
	DD_EXPECT_STR(t, "rgba", still_picture_name(t, psd_still(4, 8, 3)));
	DD_EXPECT_STR(t, "cmyk", still_picture_name(t, psd_still(4, 8, 4)));
	DD_EXPECT_STR(t, "lab", still_picture_name(t, psd_still(3, 8, 9)));
	DD_EXPECT(t, same_picture(still_picture(t, psd_still(1, 1, 0)), pic(LF_CHROMA_FORMAT_GRAY, 1, false, false)));
	DD_EXPECT(t, same_picture(still_picture(t, psd_still(1, 8, 2)), pic(LF_CHROMA_FORMAT_RGB, 8, false, true)));

	/* TIFF, which names no legacy format: a depth stored past its entry, an alpha among the extra samples, YCbCr's
	   sampling and a palette. */
	fields[0] = field_of(0x0102, 16);
	fields[0].values[1] = 16;
	fields[0].values[2] = 16;
	fields[0].values[3] = 16;
	fields[0].count = 4;
	fields[1] = field_of(0x0106, 2);
	fields[2] = field_of(0x0115, 4);
	fields[3] = field_of(0x0152, 2);
	DD_EXPECT_STR(t, "rgba 16bit", still_picture_name(t, tiff_still(fields, 4, false)));

	fields[0] = field_of(0x0102, 8);
	fields[0].values[1] = 8;
	fields[0].values[2] = 8;
	fields[0].count = 3;
	fields[1] = field_of(0x0106, 6);
	fields[2] = field_of(0x0212, 2);
	fields[2].values[1] = 1;
	fields[2].count = 2;
	DD_EXPECT_STR(t, "yuv422", still_picture_name(t, tiff_still(fields, 3, false)));
	DD_EXPECT_STR(t, "yuv420", still_picture_name(t, tiff_still(fields, 2, false)));

	/* 4:1:0 is a quarter of the chroma both ways, as FFmpeg reads it; a quarter by a half has no name. */
	fields[2].values[0] = 4;
	fields[2].values[1] = 4;
	DD_EXPECT_STR(t, "yuv410", still_picture_name(t, tiff_still(fields, 3, false)));
	fields[2].values[1] = 2;
	DD_EXPECT_STR(t, "", still_picture_name(t, tiff_still(fields, 3, false)));

	fields[0] = field_of(0x0102, 4);
	fields[1] = field_of(0x0106, 3);
	DD_EXPECT(t,
	          same_picture(still_picture(t, tiff_still(fields, 2, false)), pic(LF_CHROMA_FORMAT_RGB, 4, false, true)));

	/* A bilevel TIFF need not state its depth, which is then one bit. */
	fields[0] = field_of(0x0106, 0);
	DD_EXPECT(t, same_picture(still_picture(t, tiff_still(fields, 1, false)),
	                          pic(LF_CHROMA_FORMAT_GRAY, 1, false, false)));
	lft_end(t);
}

static void a_frame_a_still_and_a_video_both_hold_reads_as_the_same_picture_in_each(dd_test* t)
{
	/* The image and video readers follow different references, which part ways only over records that are malformed; a
	   well-formed frame must read the same in each. A JPEG still and a Motion JPEG frame: */
	static const uint32_t gray[] = {0x11};
	static const uint32_t yuv420[] = {0x22, 0x11, 0x11};
	static const uint32_t yuv422[] = {0x21, 0x11, 0x11};
	static const uint32_t yuv444[] = {0x11, 0x11, 0x11};
	static const struct
	{
		uint32_t sof;
		uint32_t precision;
		const uint32_t* sampling;
		size_t count;
	} frames[] = {
		{0xC0, 8, gray, 1}, {0xC1, 12, gray, 1}, {0xC0, 8, yuv420, 3}, {0xC0, 8, yuv422, 3}, {0xC2, 8, yuv444, 3},
	};
	static const uint32_t sizes[][2] = {{300, 200}, {1, 1}, {16383, 3}};
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof frames / sizeof frames[0]; ++i)
	{
		const dd_view_u8 file = jpeg_still(frames[i].sof, frames[i].precision, frames[i].sampling, frames[i].count);
		lf_video_header frame;
		lf_picture_format still;
		lf_video_format video;

		lf_video_header_reset(&frame);
		DD_EXPECT(t, lf_parse_jpeg_frame(file, lft_arena(), &frame));
		still = still_picture(t, file);
		video = as_video(&frame);
		DD_EXPECT(t, still.chroma != (uint32_t)LF_CHROMA_FORMAT_UNKNOWN);
		DD_EXPECT(t, same_picture(lf_video_format_picture(&video), still));
	}

	/* A lossy WebP and a VP8 key frame in a video. */
	for (i = 0; i < sizeof sizes / sizeof sizes[0]; ++i)
	{
		const dd_view_u8 vp8 = lft_vp8_frame(sizes[i][0], sizes[i][1]);
		const still_facts still = scan_still(t, lft_finish_riff(lft_riff_chunk_of("VP8 ", vp8)));
		lf_video_header frame;
		lf_video_format video;

		lf_video_header_reset(&frame);
		DD_EXPECT(t, lf_parse_vp8_frame(vp8, lft_arena(), &frame));
		video = as_video(&frame);
		DD_EXPECT(t, still.picture.chroma != (uint32_t)LF_CHROMA_FORMAT_UNKNOWN);
		DD_EXPECT(t, same_picture(lf_video_format_picture(&video), still.picture));
		DD_EXPECT_EQ_U64(t, video.width, still.width);
		DD_EXPECT_EQ_U64(t, video.height, still.height);
	}
	lft_end(t);
}

typedef struct point
{
	int32_t x;
	int32_t y;
} point;

static point point_at(int32_t x, int32_t y)
{
	point p;
	p.x = x;
	p.y = y;
	return p;
}

/* Where a pixel of a w x h picture shows once it is mirrored and turned as the turn says. */
static point shown(point p, int32_t w, int32_t h, lf_picture_turn turn)
{
	int32_t quarter;

	if (turn.mirrored != 0)
	{
		p.x = w - 1 - p.x;
	}
	for (quarter = 0; quarter < turn.clockwise_degrees / 90; ++quarter)
	{
		const int32_t width = w;
		p = point_at(h - 1 - p.y, p.x);
		w = h;
		h = width;
	}
	return p;
}

static bool same_point(point a, point b)
{
	return a.x == b.x && a.y == b.y;
}

static void a_turn_and_a_mirror_are_exif_s_orientation_for_a_still_and_a_video_alike(dd_test* t)
{
	/* EXIF's definition of each orientation, for a 4 x 3 picture: where its first pixel shows, and the second of its
	   first row, which runs along the side the orientation names. */
	static const point exif[8][2] = {
		{{0, 0}, {1, 0}}, {{3, 0}, {2, 0}}, {{3, 2}, {2, 2}}, {{0, 2}, {1, 2}},
		{{0, 0}, {0, 1}}, {{2, 0}, {2, 1}}, {{2, 3}, {2, 2}}, {{0, 3}, {0, 2}},
	};
	lf_picture_turn turn;
	lf_video_format v;
	uint32_t orientation;

	for (orientation = 1; orientation <= 8; ++orientation)
	{
		turn = lf_turn_from_orientation((dd_orientation)orientation);
		DD_EXPECT(t, same_point(shown(point_at(0, 0), 4, 3, turn), exif[orientation - 1][0]));
		DD_EXPECT(t, same_point(shown(point_at(1, 0), 4, 3, turn), exif[orientation - 1][1]));
		DD_EXPECT_EQ_U64(t, orientation,
		                 (uint32_t)lf_orientation_from_turn(turn.clockwise_degrees, turn.mirrored != 0));
	}

	turn = lf_turn_from_orientation((dd_orientation)0);
	DD_EXPECT(t, turn.clockwise_degrees == 0 && turn.mirrored == 0);
	turn = lf_turn_from_orientation((dd_orientation)9);
	DD_EXPECT(t, turn.clockwise_degrees == 0 && turn.mirrored == 0);
	DD_EXPECT_EQ_U64(t, 8, (uint32_t)lf_orientation_from_turn(-90, false));
	DD_EXPECT_EQ_U64(t, 6, (uint32_t)lf_orientation_from_turn(450, false));

	memset(&v, 0, sizeof v);
	DD_EXPECT_EQ_U64(t, 1, (uint32_t)lf_video_format_orientation(&v));
	v.rotation = 90;
	DD_EXPECT_EQ_U64(t, 6, (uint32_t)lf_video_format_orientation(&v));
	v.mirrored = 1;
	DD_EXPECT_EQ_U64(t, 7, (uint32_t)lf_video_format_orientation(&v));
}

/* How many thumbnails a record locates, of the three a still can hold. */
static size_t thumbnails_located(const lf_scan_record* r)
{
	return (lf_locator_present(&r->parts[LF_PART_EXIF_THUMBNAIL]) ? 1u : 0u) +
	       (lf_locator_present(&r->parts[LF_PART_TIFF_THUMBNAIL]) ? 1u : 0u) +
	       (lf_locator_present(&r->parts[LF_PART_JFIF_THUMBNAIL]) ? 1u : 0u);
}

/* The bytes lf_read_part reads for a stored part; empty, with the test failed, when it cannot. */
static dd_view_u8 part_read(dd_test* t, dd_view_u8 file, const lf_locator* part)
{
	const dd_slice_u8 out = lft_dup(lft_zeros(part->stored <= 4096 ? (size_t)part->stored : 0));
	size_t size = 0;
	return DD_EXPECT_OK(t, lf_read_part(lft_reader(file), part, out, &size, NULL)) ? lft_cut(lft_view(out), size)
	                                                                               : dd_view_u8_make(NULL, 0);
}

static void a_still_s_thumbnails_are_embedded_images_as_a_recording_s_cover_art_is(dd_test* t)
{
	static const uint32_t gray[] = {0x11};
	const dd_view_u8 marks = dd_view_u8_make(jpeg_marks, sizeof jpeg_marks);
	lft_buf exif;
	lft_buf jpeg;
	const lf_scan_parts* scanned;
	tiff_field rgb;
	dd_view_u8 tiff;
	lf_scan_record tiff_record;

	lft_begin(t);
	/* IFD0 with an orientation, and IFD1 pointing at a four-byte JPEG. */
	exif = lft_builder();
	lft_put_text(&exif, "II");
	lft_put_le16(&exif, 42);
	lft_put_le32(&exif, 8);
	lft_put(&exif, lft_cat(6, lft_le16(1), lft_le16(0x0112), lft_le16(3), lft_le32(1), lft_le16(1), lft_le16(0)));
	lft_put_le32(&exif, 26);
	lft_put(&exif, lft_cat(5, lft_le16(2), lft_le16(0x0201), lft_le16(4), lft_le32(1), lft_le32(56)));
	lft_put(&exif, lft_cat(5, lft_le16(0x0202), lft_le16(4), lft_le32(1), lft_le32(4), lft_le32(0)));
	lft_put(&exif, marks);

	jpeg = lft_builder();
	lft_put(&jpeg, lft_u8s(2, 0xFF, 0xD8));
	lft_put(&jpeg, lft_cat(4, lft_u8s(2, 0xFF, 0xE0), lft_be16(16), lft_lit("JFIF\0", 5), lft_zeros(9)));
	lft_put(&jpeg, lft_cat(5, lft_u8s(2, 0xFF, 0xE0), lft_be16(24), lft_lit("JFXX\0", 5), lft_u8s(3, 0x10, 0xFF, 0xD8),
	                       lft_zeros(14)));
	lft_put(&jpeg, lft_cat(4, lft_u8s(2, 0xFF, 0xE1), lft_be16((uint32_t)(8 + exif.len)), lft_lit("Exif\0\0", 6),
	                       lft_buf_view(&exif)));
	lft_put(&jpeg, lft_from(jpeg_still(0xC0, 8, gray, 1), 2));

	/* The EXIF block's thumbnail where it lies inside that block, and the JFIF extension's where it lies in the file:
	   each is located, and read by its locator, as a recording's cover art is. */
	scanned = lft_scan_pack(t, lft_buf_view(&jpeg), NULL);
	if (scanned != NULL)
	{
		const lf_locator* exif_thumbnail = &scanned->record.parts[LF_PART_EXIF_THUMBNAIL];
		const lf_locator* jfif_thumbnail = &scanned->record.parts[LF_PART_JFIF_THUMBNAIL];

		DD_EXPECT_EQ_U64(t, 2, thumbnails_located(&scanned->record));
		DD_EXPECT(t, lf_locator_stored(exif_thumbnail));
		DD_EXPECT_BYTES(t, marks, lf_scan_parts_bytes(scanned, LF_PART_EXIF_THUMBNAIL));
		DD_EXPECT_BYTES(t, marks, part_read(t, lft_buf_view(&jpeg), exif_thumbnail));
		DD_EXPECT(t, lf_locator_stored(jfif_thumbnail));
		DD_EXPECT_EQ_U64(t, 16, jfif_thumbnail->stored);
		DD_EXPECT_BYTES(t, lft_cat(2, lft_u8s(2, 0xFF, 0xD8), lft_zeros(14)),
		                part_read(t, lft_buf_view(&jpeg), jfif_thumbnail));
		DD_EXPECT_BYTES(t, part_read(t, lft_buf_view(&jpeg), jfif_thumbnail),
		                lf_scan_parts_bytes(scanned, LF_PART_JFIF_THUMBNAIL));
	}

	rgb = field_of(0x0106, 2);
	tiff = tiff_still(&rgb, 1, true);
	tiff_record = lft_scan(t, tiff, NULL);
	DD_EXPECT_EQ_U64(t, 1, thumbnails_located(&tiff_record));
	DD_EXPECT(t, lf_locator_stored(&tiff_record.parts[LF_PART_TIFF_THUMBNAIL]));
	DD_EXPECT_BYTES(t, marks, lft_cut(lft_from(tiff, (size_t)tiff_record.parts[LF_PART_TIFF_THUMBNAIL].offset), 4));
	DD_EXPECT_BYTES(t, marks, part_read(t, tiff, &tiff_record.parts[LF_PART_TIFF_THUMBNAIL]));

	tiff_record = lft_scan(t, png_still(8, 2, 0), NULL);
	DD_EXPECT_EQ_U64(t, 0, thumbnails_located(&tiff_record));
	lft_end(t);
}

static void mpeg_audio_reads_back_the_edits_it_keeps_outside_the_packet(dd_test* t)
{
	/* ID3 keeps a recording's own fields. ID3v2.3 keeps the time of day to the minute, so a time with seconds does not
	   read back whole; a file without a tag gains an ID3v2.3 one. */
	const uint32_t id3 = (uint32_t)(LFT_FIELD_ALBUM | LFT_FIELD_ALBUM_ARTIST | LFT_FIELD_ARTIST | LFT_FIELD_COMMENT |
	                                LFT_FIELD_COPYRIGHT | LFT_FIELD_DISC | LFT_FIELD_GENRE | LFT_FIELD_RATING |
	                                LFT_FIELD_TITLE | LFT_FIELD_TRACK | LFT_FIELD_YEAR);

	lft_begin(t);
	lft_check_round_trip(t, "mp3 id3v2.3", lft_cat(2, lft_id3_tag(3, NULL, 0, 64, 0), lft_mpeg_frames(8)), id3);
	lft_check_round_trip(t, "mp3 id3v2.4", lft_cat(2, lft_id3_tag(4, NULL, 0, 64, 0), lft_mpeg_frames(8)),
	                     id3 | (uint32_t)LFT_FIELD_RECORDED);
	lft_check_round_trip(t, "mp3 without a tag", lft_mpeg_frames(8), id3);
	lft_end(t);
}

static const dd_test_case agreement_cases[] = {
	{"scan_and_properties", scan_and_properties},
	{"scan_and_media", scan_and_media},
	{"scan_and_identify", scan_and_identify},
	{"scan_and_pack", scan_and_pack},
	{"identify_names_every_format_by_its_signature", identify_names_every_format_by_its_signature},
	{"identify_puts_unmistakable_signatures_before_weak_ones", identify_puts_unmistakable_signatures_before_weak_ones},
	{"identify_agrees_with_each_area_s_detect_function", identify_agrees_with_each_area_s_detect_function},
	{"the_format_table_describes_every_type_once", the_format_table_describes_every_type_once},
	{"supports_says_what_the_format_table_says_and_holds_what_version_h_says_the_build_holds",
     supports_says_what_the_format_table_says_and_holds_what_version_h_says_the_build_holds},
	{"an_id3_tagged_flac_is_flac_to_every_operation", an_id3_tagged_flac_is_flac_to_every_operation},
	{"read_packet_reads_an_aiff_s_packet_where_its_scan_finds_it",
     read_packet_reads_an_aiff_s_packet_where_its_scan_finds_it},
	{"an_edit_to_an_mp3_whose_id3v2_4_tag_has_itunes_plain_sizes_keeps_every_frame",
     an_edit_to_an_mp3_whose_id3v2_4_tag_has_itunes_plain_sizes_keeps_every_frame},
	{"an_xmp_edit_to_an_mp3_whose_id3v2_4_tag_has_itunes_plain_sizes_keeps_them_plain_and_every_frame",
     an_xmp_edit_to_an_mp3_whose_id3v2_4_tag_has_itunes_plain_sizes_keeps_them_plain_and_every_frame},
	{"an_unsynchronised_id3_tag_s_packet_reads_the_same_in_the_scan_and_read_packet",
     an_unsynchronised_id3_tag_s_packet_reads_the_same_in_the_scan_and_read_packet},
	{"a_damaged_id3_tag_has_no_packet_in_the_scan_or_read_packet",
     a_damaged_id3_tag_has_no_packet_in_the_scan_or_read_packet},
	{"an_id3v2_4_packet_frame_with_a_data_length_indicator_is_read_and_replaced",
     an_id3v2_4_packet_frame_with_a_data_length_indicator_is_read_and_replaced},
	{"a_rating_reads_the_same_whichever_container_holds_it", a_rating_reads_the_same_whichever_container_holds_it},
	{"an_mp4_s_packet_is_found_however_many_boxes_come_before_its_user_data",
     an_mp4_s_packet_is_found_however_many_boxes_come_before_its_user_data},
	{"a_media_scan_inflates_compressed_tags_within_its_budget",
     a_media_scan_inflates_compressed_tags_within_its_budget},
	{"an_ogg_scan_bounds_what_it_checks_of_capture_patterns_that_are_no_pages",
     an_ogg_scan_bounds_what_it_checks_of_capture_patterns_that_are_no_pages},
	{"a_picture_format_has_one_name_a_still_s_or_a_video_s", a_picture_format_has_one_name_a_still_s_or_a_video_s},
	{"gray_is_gray_to_every_scanner_whatever_each_has_always_called_it",
     gray_is_gray_to_every_scanner_whatever_each_has_always_called_it},
	{"a_still_s_picture_states_the_depth_alpha_and_palette_its_header_does",
     a_still_s_picture_states_the_depth_alpha_and_palette_its_header_does},
	{"a_frame_a_still_and_a_video_both_hold_reads_as_the_same_picture_in_each",
     a_frame_a_still_and_a_video_both_hold_reads_as_the_same_picture_in_each},
	{"a_turn_and_a_mirror_are_exif_s_orientation_for_a_still_and_a_video_alike",
     a_turn_and_a_mirror_are_exif_s_orientation_for_a_still_and_a_video_alike},
	{"a_still_s_thumbnails_are_embedded_images_as_a_recording_s_cover_art_is",
     a_still_s_thumbnails_are_embedded_images_as_a_recording_s_cover_art_is},
	{"mpeg_audio_reads_back_the_edits_it_keeps_outside_the_packet",
     mpeg_audio_reads_back_the_edits_it_keeps_outside_the_packet},
};

const dd_test_suite lf_agreement_suite = {"agreement", agreement_cases,
                                          sizeof agreement_cases / sizeof agreement_cases[0]};
