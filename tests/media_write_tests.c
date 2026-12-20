// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The media writers, reached through lf_plan_update: a recording's tags - RIFF INFO, ID3 frames - and its XMP
// packet, planned, written to a file in memory, and read back by the media scan and lf_read_packet.

#include "lf_test_support.h"

#include "libfiles/media.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <string.h>

/* Plans the update of bytes and writes the result into out, which grows in arena. */
static bool updated(dd_test* t, dd_view_u8 bytes, const lf_metadata_update* update, dd_arena* arena,
                    dd_memory_file* out)
{
	lft_file source;
	dd_arena scratch;
	lf_write_plan plan;
	dd_file_writer writer;
	bool ok = false;

	lft_file_init(&source, bytes);
	lft_scratch_init(&scratch, t);
	dd_memory_file_growable(out, arena);
	writer = dd_memory_file_writer(out);
	if (DD_EXPECT_OK(t, lf_plan_update(&source.reader, update, t->alloc, &scratch, arena, &plan, NULL)) &&
	    DD_EXPECT(t, lf_write_plan_ok(&plan)))
	{
		ok = DD_EXPECT_OK(t, lf_write_updated(&source.reader, &plan, t->alloc, &scratch, &writer, NULL));
	}
	dd_arena_free(&scratch);
	return ok;
}

static void build_mp3(lft_buf* file)
{
	const size_t tag = lft_id3_begin(file);
	lft_id3_text(file, "TIT2", "Old");
	lft_id3_end(file, tag);
	lft_mp3_frames(file, 8);
}

/* The media scan of a file in memory, from the test's allocator; the caller frees it. */
static const lf_media_scan_result* rescanned(dd_test* t, const dd_memory_file* file)
{
	lft_file f;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_media_scan_result* m = NULL;

	lft_file_init(&f, dd_memory_file_bytes(file));
	lft_scratch_init(&scratch, t);
	if (!DD_EXPECT_OK(t, lf_scan_media(&f.reader, NULL, &scratch, &pack, &m, NULL)))
	{
		m = NULL;
	}
	dd_arena_free(&scratch);
	return m;
}

static void wav_title(dd_test* t)
{
	lft_buf file;
	dd_arena arena;
	dd_memory_file out;
	lf_metadata_update update;

	memset(&update, 0, sizeof update);
	update.legacy.has_title = true;
	update.legacy.title = dd_string_cstr("Harbour Bells");
	update.legacy.has_artist = true;
	update.legacy.artist = dd_string_cstr("Ann");
	lft_buf_init(&file, t->alloc);
	lft_wav(&file, 8000, 1, 8, 800);
	lft_scratch_init(&arena, t);
	if (lft_buf_ok(t, &file) && updated(t, lft_buf_view(&file), &update, &arena, &out))
	{
		const lf_media_scan_result* m = rescanned(t, &out);
		if (m != NULL)
		{
			DD_EXPECT_STR(t, "Harbour Bells", lft_block_text(&m->block, m->properties.title));
			DD_EXPECT_STR(t, "Ann", lft_block_text(&m->block, m->properties.artist));
			DD_EXPECT_NEAR(t, 0.1, m->duration, 0.001);
			dd_block_free(&m->block, t->alloc);
		}
	}
	dd_arena_free(&arena);
	lft_buf_free(&file);
}

static void mp3_title(dd_test* t)
{
	lft_buf file;
	dd_arena arena;
	dd_memory_file out;
	lf_metadata_update update;

	memset(&update, 0, sizeof update);
	update.legacy.has_title = true;
	update.legacy.title = dd_string_cstr("New");
	update.legacy.has_album = true;
	update.legacy.album = dd_string_cstr("Tides");
	lft_buf_init(&file, t->alloc);
	build_mp3(&file);
	lft_scratch_init(&arena, t);
	if (lft_buf_ok(t, &file) && updated(t, lft_buf_view(&file), &update, &arena, &out))
	{
		const lf_media_scan_result* m = rescanned(t, &out);
		if (m != NULL)
		{
			DD_EXPECT_STR(t, "New", lft_block_text(&m->block, m->properties.title));
			DD_EXPECT_STR(t, "Tides", lft_block_text(&m->block, m->properties.album));
			DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_AUDIO, m->format);
			dd_block_free(&m->block, t->alloc);
		}
	}
	dd_arena_free(&arena);
	lft_buf_free(&file);
}

static void packet_round_trip(dd_test* t)
{
	lft_buf file;
	dd_arena arena;
	dd_memory_file out;
	lf_metadata_update update;
	lf_xmp_meta* meta = NULL;

	lft_buf_init(&file, t->alloc);
	lft_wav(&file, 8000, 1, 8, 800);
	lft_scratch_init(&arena, t);
	if (lft_buf_ok(t, &file) && DD_EXPECT_OK(t, lf_xmp_meta_create(t->alloc, &meta)))
	{
		DD_EXPECT(t, lf_xmp_set_property(meta, LF_XMP_NS_XMP, dd_string_cstr("Label"), dd_string_cstr("Blue"), 0));
		memset(&update, 0, sizeof update);
		update.xmp = meta;
		if (updated(t, lft_buf_view(&file), &update, &arena, &out))
		{
			lft_file f;
			dd_arena scratch;
			dd_pack pack = dd_pack_alloc(t->alloc);
			const lf_packet_result* packet = NULL;

			lft_file_init(&f, dd_memory_file_bytes(&out));
			lft_scratch_init(&scratch, t);
			if (DD_EXPECT_OK(t, lf_read_packet(&f.reader, NULL, t->alloc, &scratch, &pack, &packet, NULL)))
			{
				lf_xmp_meta* back = NULL;
				dd_string label = {NULL, 0};

				DD_EXPECT_EQ_U64(t, 1, packet->readable);
				if (DD_EXPECT_OK(t, lf_xmp_meta_create(t->alloc, &back)))
				{
					DD_EXPECT(t, lf_xmp_meta_parse(back, lft_block_text(&packet->block, packet->packet)));
					DD_EXPECT(t, lf_xmp_get_property(back, LF_XMP_NS_XMP, dd_string_cstr("Label"), &label, NULL));
					DD_EXPECT_STR(t, "Blue", label);
					lf_xmp_meta_destroy(back, t->alloc);
				}
				dd_block_free(&packet->block, t->alloc);
			}
			dd_arena_free(&scratch);
		}
		lf_xmp_meta_destroy(meta, t->alloc);
	}
	dd_arena_free(&arena);
	lft_buf_free(&file);
}

static const dd_test_case media_write_cases[] = {
	{"wav_title", wav_title},
	{"mp3_title", mp3_title},
	{"packet_round_trip", packet_round_trip},
};

const dd_test_suite lf_media_write_suite = {"media_write", media_write_cases,
                                            sizeof media_write_cases / sizeof media_write_cases[0]};
