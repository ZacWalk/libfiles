// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Updating a file's metadata, planned and then applied, with a PNG, whose planner needs no codec: a packet
// added, which moves what follows it and so is written in one pass to a new file; a packet changed in its own length,
// patched where the file lies; a plan applied to a file that is not the one it was planned from refused with DD_CHANGED
// and nothing written; the packet read back into a buffer, and one too small; and each allocation a plan makes refused.
// Then PNG, GIF and WebP files built here and read back with the scanner: where a first packet goes and that nothing
// else moves, packets patched in place and read whole however a patch is interrupted, files that cannot be updated or
// a packet that cannot be written refused, and the round trip every writable format is held to.

#include "lf_base.h"
#include "lf_test_support.h"
#include "lf_update_support.h"

#include "libfiles/identify.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <string.h>

static const char rated_packet[] =
	"<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
	"<rdf:Description rdf:about='' xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmp:Rating='3'/></rdf:RDF></x:xmpmeta>";

static void small_png(lft_buf* b)
{
	lft_png_begin(b, 4, 4, 2);
	lft_png_end(b);
}

static bool contains(dd_view_u8 haystack, const char* needle)
{
	const size_t n = strlen(needle);
	size_t i;
	if (n > haystack.len)
	{
		return false;
	}
	for (i = 0; i + n <= haystack.len; ++i)
	{
		if (memcmp(haystack.p + i, needle, n) == 0)
		{
			return true;
		}
	}
	return false;
}

/* The packet, parsed into a packet of the test's. */
static lf_xmp_meta* packet_of(dd_test* t, const dd_allocator* alloc, const char* text)
{
	lf_xmp_meta* meta = NULL;
	if (lf_xmp_meta_create(alloc, &meta) != DD_OK)
	{
		return NULL;
	}
	if (!lf_xmp_meta_parse(meta, dd_string_cstr(text)))
	{
		(void)DD_EXPECT(t, false);
		lf_xmp_meta_destroy(meta, alloc);
		return NULL;
	}
	return meta;
}

/* Plans the update of the file in source to meta's packet, in plan_arena. */
static dd_status plan_packet(dd_test* t, dd_view_u8 source, const lf_xmp_meta* meta, dd_arena* plan_arena,
                             lf_write_plan* plan)
{
	lft_file file;
	lf_metadata_update update;
	dd_error error;

	lft_file_init(&file, source);
	memset(&update, 0, sizeof update);
	update.xmp = meta;
	memset(&error, 0, sizeof error);
	return lf_plan_update(&file.reader, &update, t->alloc, NULL, plan_arena, plan, &error);
}

static void add_then_patch_in_place(dd_test* t)
{
	lft_buf png;
	dd_arena plans;
	dd_arena files;
	dd_memory_file updated;
	dd_file_writer w;
	dd_file_reader r;
	lft_file source;
	lf_write_plan plan;
	lf_xmp_meta* meta;
	dd_error error;
	uint64_t before;

	lft_buf_init(&png, t->alloc);
	small_png(&png);
	lft_scratch_init(&plans, t);
	lft_scratch_init(&files, t);
	meta = packet_of(t, t->alloc, rated_packet);
	memset(&error, 0, sizeof error);
	if (lft_buf_ok(t, &png) && DD_EXPECT(t, meta != NULL))
	{
		/* A packet the file lacks goes before its pixels: the file moves, so it is written anew. */
		DD_EXPECT_OK(t, plan_packet(t, lft_buf_view(&png), meta, &plans, &plan));
		DD_EXPECT(t, lf_write_plan_ok(&plan));
		DD_EXPECT(t, !lf_write_plan_patchable(&plan));
		DD_EXPECT_EQ_U64(t, png.len, plan.source_size);

		lft_file_init(&source, lft_buf_view(&png));
		dd_memory_file_growable(&updated, &files);
		w = dd_memory_file_writer(&updated);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_write_in_place(&source.reader, &w, &plan, &error));
		DD_EXPECT_EQ_U64(t, 0, updated.len);
		DD_EXPECT_OK(t, lf_write_updated(&source.reader, &plan, t->alloc, NULL, &w, &error));
		DD_EXPECT_EQ_U64(t, lf_write_plan_result_size(&plan), updated.len);
		DD_EXPECT(t, contains(dd_memory_file_bytes(&updated), "xmp:Rating"));

		/* The same rating changed: the packet keeps its length, so the file is patched where it lies. */
		DD_EXPECT(t, lf_xmp_set_property(meta, LF_XMP_NS_XMP, (dd_string)DD_STR("Rating"), (dd_string)DD_STR("4"), 0));
		DD_EXPECT_OK(t, plan_packet(t, dd_memory_file_bytes(&updated), meta, &plans, &plan));
		DD_EXPECT(t, lf_write_plan_in_place(&plan));
		before = updated.len;
		r = dd_memory_file_reader(&updated);
		DD_EXPECT_OK(t, lf_write_in_place(&r, &w, &plan, &error));
		DD_EXPECT_EQ_U64(t, before, updated.len);
		DD_EXPECT(t, contains(dd_memory_file_bytes(&updated), "4"));
	}
	lf_xmp_meta_destroy(meta, t->alloc);
	dd_arena_free(&files);
	dd_arena_free(&plans);
	lft_buf_free(&png);
}

static void changed_file_refused(dd_test* t)
{
	lft_buf png;
	dd_arena plans;
	dd_arena files;
	dd_memory_file copy;
	dd_memory_file out;
	dd_file_writer w;
	dd_file_writer out_writer;
	dd_file_reader r;
	lf_write_plan plan;
	lf_xmp_meta* meta;
	dd_error error;

	lft_buf_init(&png, t->alloc);
	small_png(&png);
	lft_scratch_init(&plans, t);
	lft_scratch_init(&files, t);
	meta = packet_of(t, t->alloc, rated_packet);
	memset(&error, 0, sizeof error);
	if (lft_buf_ok(t, &png) && DD_EXPECT(t, meta != NULL) &&
	    DD_EXPECT_OK(t, plan_packet(t, lft_buf_view(&png), meta, &plans, &plan)))
	{
		/* The planned file, then a byte of its head changed: the same size, but not the same file. */
		dd_memory_file_growable(&copy, &files);
		w = dd_memory_file_writer(&copy);
		if (DD_EXPECT_OK(t, w.write_at(w.ctx, 0, lft_buf_view(&png))) && DD_EXPECT(t, copy.len > 20))
		{
			copy.p[20] ^= 0x01;
			r = dd_memory_file_reader(&copy);
			dd_memory_file_growable(&out, &files);
			out_writer = dd_memory_file_writer(&out);
			DD_EXPECT_STATUS(t, DD_CHANGED, lf_write_updated(&r, &plan, t->alloc, NULL, &out_writer, &error));
			DD_EXPECT_EQ_U64(t, 0, out.len);
			DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_write_in_place(&r, &w, &plan, &error));

			/* A file of another size is not the file either. */
			copy.p[20] ^= 0x01;
			if (DD_EXPECT_OK(t, w.write_at(w.ctx, copy.len, lft_text("tail"))))
			{
				DD_EXPECT_STATUS(t, DD_CHANGED, lf_write_updated(&r, &plan, t->alloc, NULL, &out_writer, &error));
				DD_EXPECT_EQ_U64(t, 0, out.len);
			}
		}
	}
	lf_xmp_meta_destroy(meta, t->alloc);
	dd_arena_free(&files);
	dd_arena_free(&plans);
	lft_buf_free(&png);
}

static void patch_refused_on_changed_file(dd_test* t)
{
	lft_buf png;
	dd_arena plans;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	dd_file_reader r;
	lft_file source;
	lf_write_plan plan;
	lf_xmp_meta* meta;
	dd_error error;

	lft_buf_init(&png, t->alloc);
	small_png(&png);
	lft_scratch_init(&plans, t);
	lft_scratch_init(&files, t);
	meta = packet_of(t, t->alloc, rated_packet);
	memset(&error, 0, sizeof error);
	if (lft_buf_ok(t, &png) && DD_EXPECT(t, meta != NULL) &&
	    DD_EXPECT_OK(t, plan_packet(t, lft_buf_view(&png), meta, &plans, &plan)))
	{
		/* The file with its packet, then a plan that patches it in place. */
		lft_file_init(&source, lft_buf_view(&png));
		dd_memory_file_growable(&m, &files);
		w = dd_memory_file_writer(&m);
		DD_EXPECT_OK(t, lf_write_updated(&source.reader, &plan, t->alloc, NULL, &w, &error));
		DD_EXPECT(t, lf_xmp_set_property(meta, LF_XMP_NS_XMP, (dd_string)DD_STR("Rating"), (dd_string)DD_STR("5"), 0));
		if (DD_EXPECT_OK(t, plan_packet(t, dd_memory_file_bytes(&m), meta, &plans, &plan)) &&
		    DD_EXPECT(t, lf_write_plan_in_place(&plan)) && DD_EXPECT(t, plan.replacements.len != 0))
		{
			/* A byte the plan replaces, changed since: DD_CHANGED, and the file is as it was. */
			const size_t at = (size_t)plan.replacements.p[0].offset;
			uint8_t* snapshot = (uint8_t*)dd_alloc(t->alloc, m.len);
			const size_t len = m.len;

			if (DD_EXPECT(t, snapshot != NULL))
			{
				m.p[at] ^= 0x20;
				memcpy(snapshot, m.p, len);
				r = dd_memory_file_reader(&m);
				DD_EXPECT_STATUS(t, DD_CHANGED, lf_write_in_place(&r, &w, &plan, &error));
				DD_EXPECT_BYTES(t, dd_view_u8_make(snapshot, len), dd_memory_file_bytes(&m));
				dd_free(t->alloc, snapshot, len);
			}
		}
	}
	lf_xmp_meta_destroy(meta, t->alloc);
	dd_arena_free(&files);
	dd_arena_free(&plans);
	lft_buf_free(&png);
}

static void read_packet_packed(dd_test* t)
{
	lft_buf png;
	dd_arena plans;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	dd_file_reader r;
	lft_file source;
	lf_write_plan plan;
	lf_xmp_meta* meta;
	const lf_packet_result* packet = NULL;
	uint8_t tiny[16];
	dd_pack pack;
	dd_error error;

	lft_buf_init(&png, t->alloc);
	small_png(&png);
	lft_scratch_init(&plans, t);
	lft_scratch_init(&files, t);
	meta = packet_of(t, t->alloc, rated_packet);
	memset(&error, 0, sizeof error);
	if (lft_buf_ok(t, &png) && DD_EXPECT(t, meta != NULL) &&
	    DD_EXPECT_OK(t, plan_packet(t, lft_buf_view(&png), meta, &plans, &plan)))
	{
		lft_file_init(&source, lft_buf_view(&png));
		dd_memory_file_growable(&m, &files);
		w = dd_memory_file_writer(&m);
		DD_EXPECT_OK(t, lf_write_updated(&source.reader, &plan, t->alloc, NULL, &w, &error));
		r = dd_memory_file_reader(&m);

		pack = dd_pack_into(dd_slice_u8_make(tiny, sizeof tiny));
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_read_packet(&r, NULL, t->alloc, NULL, &pack, &packet, &error));
		DD_EXPECT(t, pack.needed > sizeof tiny);

		pack = dd_pack_alloc(t->alloc);
		if (DD_EXPECT_OK(t, lf_read_packet(&r, NULL, t->alloc, NULL, &pack, &packet, &error)))
		{
			DD_EXPECT_EQ_U64(t, 1, packet->readable);
			DD_EXPECT(t, contains(dd_block_bytes(&packet->block, packet->packet), "Rating"));
			if (pack.allocated)
			{
				dd_block_free(&packet->block, t->alloc);
			}
		}
	}
	lf_xmp_meta_destroy(meta, t->alloc);
	dd_arena_free(&files);
	dd_arena_free(&plans);
	lft_buf_free(&png);
}

typedef struct plan_run
{
	dd_view_u8 png;
} plan_run;

/* A packet parsed, planned into a file and applied, all from alloc. */
static dd_status plan_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const plan_run* run = (const plan_run*)ctx;
	dd_arena plans;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	lft_file source;
	lf_metadata_update update;
	lf_write_plan plan;
	lf_xmp_meta* meta = NULL;
	dd_error error;
	dd_status status;

	(void)t;
	status = lf_xmp_meta_create(alloc, &meta);
	if (status != DD_OK)
	{
		return status;
	}
	(void)lf_xmp_meta_parse(meta, dd_string_cstr(rated_packet));
	if (lf_xmp_meta_status(meta).status != DD_OK)
	{
		status = lf_xmp_meta_status(meta).status;
		lf_xmp_meta_destroy(meta, alloc);
		return status;
	}
	dd_arena_init_growable(&plans, alloc, 0);
	dd_arena_init_growable(&files, alloc, 0);
	lft_file_init(&source, run->png);
	memset(&update, 0, sizeof update);
	update.xmp = meta;
	memset(&error, 0, sizeof error);
	status = lf_plan_update(&source.reader, &update, alloc, NULL, &plans, &plan, &error);
	if (status == DD_OK)
	{
		dd_memory_file_growable(&m, &files);
		w = dd_memory_file_writer(&m);
		status = lf_write_updated(&source.reader, &plan, alloc, NULL, &w, &error);
	}
	dd_arena_free(&files);
	dd_arena_free(&plans);
	lf_xmp_meta_destroy(meta, alloc);
	return status;
}

static void plan_refuse_each(dd_test* t)
{
	lft_buf png;
	plan_run run;

	lft_buf_init(&png, t->alloc);
	small_png(&png);
	if (lft_buf_ok(t, &png))
	{
		run.png = lft_buf_view(&png);
		dd_test_refuse_each(t, plan_with, &run);
	}
	lft_buf_free(&png);
}

static void too_short_and_unknown(dd_test* t)
{
	static const uint8_t junk[32] = {'n', 'o', 't', ' ', 'a', ' ', 'f', 'o', 'r', 'm', 'a', 't'};
	dd_arena plans;
	lf_write_plan plan;
	lf_xmp_meta* meta;

	lft_scratch_init(&plans, t);
	meta = packet_of(t, t->alloc, rated_packet);
	if (DD_EXPECT(t, meta != NULL))
	{
		DD_EXPECT_STATUS(t, DD_TRUNCATED, plan_packet(t, dd_view_u8_make(junk, 8), meta, &plans, &plan));
		DD_EXPECT(t, !lf_write_plan_ok(&plan));
		DD_EXPECT_STATUS(t, DD_UNSUPPORTED, plan_packet(t, dd_view_u8_make(junk, sizeof junk), meta, &plans, &plan));
		DD_EXPECT_EQ_U64(t, 0, plan.replacements.len);
	}
	lf_xmp_meta_destroy(meta, t->alloc);
	dd_arena_free(&plans);
}

/* ---- PNG, GIF and WebP, built here and read back with the scanner
   ------------------------------------------------- */

/* A packet with its rating, and an xmp:Label when one is given. */
static lf_xmp_meta* labelled(dd_test* t, int32_t rating, const char* label)
{
	lf_xmp_meta* meta = lfu_rated(t, rating, dd_string_make(NULL, 0));

	if (meta != NULL && label != NULL)
	{
		(void)lf_xmp_set_property(meta, LF_XMP_NS_XMP, (dd_string)DD_STR("Label"), dd_string_cstr(label), 0);
	}
	return meta;
}

static lfu_written update_to(dd_test* t, dd_view_u8 file, const lf_xmp_meta* meta)
{
	const lf_metadata_update u = lfu_packet_update(meta);

	return lfu_update(t, file, &u);
}

static lf_write_plan plan_to(dd_test* t, dd_view_u8 file, const lf_xmp_meta* meta)
{
	const lf_metadata_update u = lfu_packet_update(meta);

	return lfu_plan(t, file, &u);
}

/* A 16 by 8 RGB PNG of one IDAT, and an XMP tEXt after it when asked. */
static dd_view_u8 make_png(bool with_trailing_text_xmp)
{
	const dd_view_u8 old_text = lft_cat(2, lft_lit("XML:com.adobe.xmp\0", 18), lft_str("<old/>"));

	return lft_cat(5, lft_png_signature(), lft_png_chunk_of("IHDR", lft_png_ihdr(16, 8, 2), false),
	               lft_png_chunk_of("IDAT", lft_fill(40, 7), false),
	               with_trailing_text_xmp ? lft_png_chunk_of("tEXt", old_text, false) : dd_view_u8_make(NULL, 0),
	               lft_png_chunk_of("IEND", dd_view_u8_make(NULL, 0), false));
}

/* A 16 by 8 GIF of one image, of the version given. */
static dd_view_u8 make_gif(const char* version)
{
	return lft_cat(6, lft_str(version), lft_le16(16), lft_le16(8), lft_u8s(3, 0x80, 0, 0), lft_zeros(6),
	               lft_cat(4, lft_u8s(1, 0x2C), lft_zeros(8), lft_u8s(3, 0, 2, 3),
	                       lft_cat(2, lft_str("abc"), lft_u8s(2, 0, 0x3B))));
}

static dd_view_u8 make_simple_webp(bool lossless)
{
	return lft_finish_riff(lossless ? lft_riff_chunk_of("VP8L", lft_vp8l_frame(37, 21, true))
	                                : lft_riff_chunk_of("VP8 ", lft_vp8_frame(300, 200)));
}

static bool same_bytes(dd_view_u8 a, size_t a_from, dd_view_u8 b, size_t b_from, size_t n)
{
	return a.len >= a_from + n && b.len >= b_from + n && memcmp(a.p + a_from, b.p + b_from, n) == 0;
}

/* False when a WebP's VP8X declares a packet that no chunk within its RIFF size holds. */
static bool webp_holds_what_it_declares(dd_view_u8 file)
{
	size_t riff_end;
	size_t pos = 12;
	bool declared = false;
	bool held = false;

	if (file.len < 12)
	{
		return false;
	}
	riff_end = (size_t)lf_load_le32(file.p + 4) + 8;
	if (riff_end > file.len)
	{
		riff_end = file.len;
	}
	while (pos + 8 <= riff_end)
	{
		const size_t size = lf_load_le32(file.p + pos + 4);

		if (memcmp(file.p + pos, "VP8X", 4) == 0 && pos + 8 < file.len)
		{
			declared = (file.p[pos + 8] & 0x04u) != 0;
		}
		if (memcmp(file.p + pos, "XMP ", 4) == 0)
		{
			held = true;
		}
		pos += 8 + size + (size & 1u);
	}
	return !declared || held;
}

/* The file patched where it lies, by a plan, through a memory file in the test's arena. */
static dd_view_u8 patched(dd_test* t, dd_view_u8 file, const lf_write_plan* plan)
{
	lft_mfile m;

	lft_mfile_init(&m, file);
	DD_EXPECT_OK(t, lf_write_in_place(&m.reader, &m.writer, plan, NULL));
	return lft_mfile_bytes(&m);
}

static void png_gains_its_packet_after_ihdr_and_keeps_every_other_chunk(dd_test* t)
{
	dd_view_u8 original;
	lfu_written first;
	size_t tail;

	lft_begin(t);
	original = make_png(false);
	first = update_to(t, original, lfu_rated(t, 4, dd_string_make(NULL, 0)));
	DD_EXPECT(t, lf_write_plan_ok(&first.plan));
	DD_EXPECT(t, !lf_write_plan_in_place(&first.plan));
	DD_EXPECT_EQ_I64(t, 4, lfu_rating_of(t, first.file, NULL));

	/* IHDR is 8 + 25 bytes in; the new chunk follows it, and IDAT and IEND follow that unchanged. */
	DD_EXPECT(t, first.file.len >= 41 && memcmp(first.file.p + 33 + 4, "iTXt", 4) == 0);
	tail = original.len - 33;
	DD_EXPECT(t, first.file.len >= tail && same_bytes(first.file, first.file.len - tail, original, 33, tail));
	lft_end(t);
}

static void png_packet_that_still_fits_is_patched_in_place(dd_test* t)
{
	lfu_written first;
	lf_write_plan plan;
	dd_view_u8 result;

	lft_begin(t);
	first = update_to(t, make_png(false), lfu_rated(t, 1, dd_string_make(NULL, 0)));
	plan = plan_to(t, first.file, labelled(t, 5, "Approved"));
	DD_EXPECT(t, lf_write_plan_ok(&plan));
	DD_EXPECT(t, lf_write_plan_in_place(&plan));
	DD_EXPECT_EQ_U64(t, first.file.len, lf_write_plan_result_size(&plan));

	result = patched(t, first.file, &plan);
	DD_EXPECT_EQ_U64(t, first.file.len, result.len);
	DD_EXPECT_EQ_I64(t, 5, lfu_rating_of(t, result, NULL));
	lft_end(t);
}

static void png_keeps_one_packet_when_another_xmp_chunk_follows_the_image(dd_test* t)
{
	lfu_written result;

	lft_begin(t);
	result = update_to(t, make_png(true), lfu_rated(t, 2, dd_string_make(NULL, 0)));
	DD_EXPECT(t, lf_write_plan_ok(&result.plan));
	DD_EXPECT_EQ_I64(t, 2, lfu_rating_of(t, result.file, NULL));
	DD_EXPECT(t, !contains(result.file, "tEXt"));
	DD_EXPECT(t, !contains(result.file, "<old/>"));
	lft_end(t);
}

static void damaged_png_is_not_updated(dd_test* t)
{
	dd_view_u8 png;
	lf_write_plan plan;

	lft_begin(t);
	png = make_png(false);
	plan = plan_to(t, lft_cut(png, png.len - 12), lfu_rated(t, 3, dd_string_make(NULL, 0)));
	DD_EXPECT(t, !lf_write_plan_ok(&plan));
	DD_EXPECT_EQ_U64(t, 0, plan.replacements.len);
	lft_end(t);
}

static void gif_gains_an_xmp_extension_before_its_trailer_then_is_patched_in_place(dd_test* t)
{
	dd_view_u8 original;
	lfu_written first;
	lf_write_plan plan;

	lft_begin(t);
	original = make_gif("GIF89a");
	first = update_to(t, original, lfu_rated(t, 3, dd_string_make(NULL, 0)));
	DD_EXPECT(t, lf_write_plan_ok(&first.plan));
	DD_EXPECT_EQ_I64(t, 3, lfu_rating_of(t, first.file, NULL));
	DD_EXPECT(t, same_bytes(first.file, 0, original, 0, original.len - 1));
	DD_EXPECT(t, first.file.len != 0 && first.file.p[first.file.len - 1] == 0x3B);

	plan = plan_to(t, first.file, lfu_rated(t, 1, dd_string_make(NULL, 0)));
	DD_EXPECT(t, lf_write_plan_in_place(&plan));
	DD_EXPECT_EQ_I64(t, 1, lfu_rating_of(t, patched(t, first.file, &plan), NULL));
	lft_end(t);
}

static void gif87a_cannot_hold_xmp(dd_test* t)
{
	lf_write_plan plan;

	lft_begin(t);
	plan = plan_to(t, make_gif("GIF87a"), lfu_rated(t, 3, dd_string_make(NULL, 0)));
	DD_EXPECT(t, !lf_write_plan_ok(&plan));
	lft_end(t);
}

static void simple_webp_becomes_extended_with_its_canvas_from_the_image_header(dd_test* t)
{
	int k;

	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		const bool lossless = k == 1;
		const lfu_written result = update_to(t, make_simple_webp(lossless), lfu_rated(t, 4, dd_string_make(NULL, 0)));
		const lf_scan_parts* scanned;

		DD_EXPECT(t, lf_write_plan_ok(&result.plan));
		DD_EXPECT_EQ_I64(t, 4, lfu_rating_of(t, result.file, NULL));
		scanned = lfu_scanned(t, result.file, NULL);
		if (DD_EXPECT(t, scanned != NULL))
		{
			DD_EXPECT_EQ_U64(t, lossless ? 37u : 300u, scanned->record.width);
			DD_EXPECT_EQ_U64(t, lossless ? 21u : 200u, scanned->record.height);
			DD_EXPECT_STR(t, lossless ? "rgba" : "yuv420", lf_short_text_string(&scanned->record.pixel_format));
		}

		/* VP8X first, declaring XMP and, for the lossless image, alpha; the RIFF size counts everything after
		   itself. */
		if (DD_EXPECT(t, result.file.len > 20))
		{
			DD_EXPECT(t, memcmp(result.file.p + 12, "VP8X", 4) == 0);
			DD_EXPECT_EQ_U64(t, lossless ? 0x14u : 0x04u, result.file.p[20]);
			DD_EXPECT_EQ_U64(t, result.file.len, (uint64_t)lf_load_le32(result.file.p + 4) + 8);
		}
	}
	lft_end(t);
}

static void extended_webp_keeps_its_chunks_in_order_and_replaces_its_packet(dd_test* t)
{
	dd_view_u8 original;
	lfu_written result;
	dd_view_u8 xmp_at;
	size_t xmp;
	size_t exif;

	lft_begin(t);
	original = lft_finish_riff(lft_cat(5, lft_riff_chunk_of("VP8X", lft_vp8x(0x08 | 0x20, 300, 200)),
	                                   lft_riff_chunk_of("ICCP", lft_str("profile")),
	                                   lft_riff_chunk_of("VP8 ", lft_vp8_frame(300, 200)),
	                                   lft_riff_chunk_of("XMP ", lft_str("<x:xmpmeta xmlns:x='adobe:ns:meta/'/>")),
	                                   lft_riff_chunk_of("EXIF", lft_lit("II*\0exif", 8))));
	result = update_to(t, original, lfu_rated(t, 2, dd_string_make(NULL, 0)));
	DD_EXPECT(t, lf_write_plan_ok(&result.plan));
	DD_EXPECT_EQ_I64(t, 2, lfu_rating_of(t, result.file, NULL));

	/* The flags gain XMP; ICCP and the image keep their place and bytes; EXIF still follows XMP. */
	DD_EXPECT(t, result.file.len >= 24 && lf_load_le32(result.file.p + 20) == (0x08u | 0x20u | 0x04u));
	DD_EXPECT(t, same_bytes(result.file, 30, original, 30, 8 + 8 + 8 + 210));
	xmp = SIZE_MAX;
	exif = SIZE_MAX;
	for (xmp_at = result.file; xmp_at.len >= 4; xmp_at = lft_from(xmp_at, 1))
	{
		const size_t at = result.file.len - xmp_at.len;

		if (xmp == SIZE_MAX && memcmp(xmp_at.p, "XMP ", 4) == 0)
		{
			xmp = at;
		}
		if (exif == SIZE_MAX && memcmp(xmp_at.p, "EXIF", 4) == 0)
		{
			exif = at;
		}
	}
	DD_EXPECT(t, xmp != SIZE_MAX && xmp < exif);
	DD_EXPECT(t, contains(result.file, "II*"));
	lft_end(t);
}

static void formats_that_cannot_be_updated_say_so(dd_test* t)
{
	dd_view_u8 bmp;
	lf_write_plan plan;

	lft_begin(t);
	bmp = lft_cat(8, lft_str("BM"), lft_zeros(12), lft_le32(40), lft_le32(4), lft_le32(4), lft_le16(1), lft_le16(24),
	              lft_zeros(24));
	plan = plan_to(t, bmp, lfu_rated(t, 1, dd_string_make(NULL, 0)));
	DD_EXPECT(t, !lf_write_plan_ok(&plan));
	DD_EXPECT(t, !lf_can_update(lf_detect_file_format(bmp)));
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_UNKNOWN, (uint64_t)lf_detect_file_format(bmp));
	DD_EXPECT(t, lf_can_update(LF_FILE_FORMAT_JPEG));
	DD_EXPECT(t, lf_can_update(LF_FILE_FORMAT_MP4));
	lft_end(t);
}

static void plan_is_applied_only_to_the_file_it_was_made_for(dd_test* t)
{
	lfu_written first;
	lfu_written grow;
	lf_write_plan plan;
	lft_mfile shorter;
	lft_mfile target;
	lft_mfile larger;
	dd_view_u8 png;

	lft_begin(t);
	png = make_png(false);
	first = update_to(t, png, lfu_rated(t, 1, dd_string_make(NULL, 0)));
	plan = plan_to(t, first.file, lfu_rated(t, 2, dd_string_make(NULL, 0)));

	/* A patch for the file, given the file a byte shorter: DD_CHANGED. */
	lft_mfile_init(&shorter, lft_cut(first.file, first.file.len - 1));
	DD_EXPECT_STATUS(t, DD_CHANGED, lf_write_in_place(&shorter.reader, &shorter.writer, &plan, NULL));

	/* A plan that moves what the file holds is no patch. */
	grow = update_to(t, png, lfu_rated(t, 1, dd_string_make(NULL, 0)));
	lft_mfile_init(&target, png);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_write_in_place(&target.reader, &target.writer, &grow.plan, NULL));

	/* A destination holding more than the result is cut to it. */
	lft_mfile_init(&larger, lft_fill(10000, 1));
	DD_EXPECT_OK(t, lf_write_updated(lft_reader(png), &grow.plan, t->alloc, lft_scratch(), &larger.writer, NULL));
	DD_EXPECT_BYTES(t, grow.file, lft_mfile_bytes(&larger));
	lft_end(t);
}

static void packet_an_edit_failed_on_or_a_parse_rejected_whole_is_not_written_over_the_files(dd_test* t)
{
	static const char french_caption[] =
		"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
		"<rdf:Description rdf:about=\"\" xmlns:photoshop=\"http://ns.adobe.com/photoshop/1.0/\">"
		"<photoshop:Caption xml:lang=\"fr\">Quai</photoshop:Caption>"
		"</rdf:Description></rdf:RDF></x:xmpmeta>";
	static const char refusal[] = "the XMP packet cannot be written: ";
	lf_xmp_meta* edited;
	lf_xmp_meta* rejected;
	lf_write_plan refused;
	lf_write_plan rejected_plan;
	lf_write_plan cleared_plan;
	dd_memory_file out;
	dd_file_writer writer;
	dd_view_u8 png;

	lft_begin(t);
	png = make_png(false);
	edited = lfu_rated(t, 1, dd_string_make(NULL, 0));
	DD_EXPECT(t, edited != NULL && !lf_xmp_set_property(edited, LF_XMP_NS_DC, (dd_string)DD_STR("title[x]"),
	                                                    (dd_string)DD_STR("Quay"), 0));
	refused = plan_to(t, png, edited);
	DD_EXPECT(t, !lf_write_plan_ok(&refused));
	DD_EXPECT(t, strncmp(refused.error.text, refusal, sizeof refusal - 1) == 0);

	rejected = lft_xmp(t);
	DD_EXPECT(t, rejected != NULL && !lf_xmp_meta_parse(rejected, dd_string_cstr(french_caption)));
	rejected_plan = plan_to(t, png, rejected);
	DD_EXPECT(t, !lf_write_plan_ok(&rejected_plan));
	dd_memory_file_growable(&out, lft_arena());
	writer = dd_memory_file_writer(&out);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 lf_write_updated(lft_reader(png), &rejected_plan, t->alloc, lft_scratch(), &writer, NULL));

	/* Cleared, it is an empty packet the caller meant, and written. */
	if (rejected != NULL)
	{
		lf_xmp_meta_clear(rejected);
	}
	cleared_plan = plan_to(t, png, rejected);
	DD_EXPECT(t, lf_write_plan_ok(&cleared_plan));
	lft_end(t);
}

/* Every state an interruption of the rewrite to a new rating could leave reads whole, with the old rating or the new;
   and, where webp is set, holds the packet its VP8X declares. */
static void replay(dd_test* t, dd_view_u8 file, int32_t old_rating, int32_t new_rating, bool webp)
{
	const lfu_written rewritten = update_to(t, file, lfu_rated(t, new_rating, dd_string_make(NULL, 0)));
	const lft_views states = lft_patch_states(t, file, &rewritten.plan);
	size_t i;

	DD_EXPECT(t, states.len >= 2);
	DD_EXPECT(t, states.len != 0 && lft_same(states.p[states.len - 1], rewritten.file));
	for (i = 0; i < states.len; ++i)
	{
		const int32_t rating = lfu_rating_of(t, states.p[i], NULL);

		DD_EXPECT(t, lfu_scans_whole(t, states.p[i]));
		DD_EXPECT(t, rating == old_rating || rating == new_rating);
		if (webp)
		{
			DD_EXPECT(t, webp_holds_what_it_declares(states.p[i]));
		}
	}
}

static void interrupted_png_gif_and_webp_patches_read_whole(dd_test* t)
{
	dd_view_u8 extended;

	lft_begin(t);
	replay(t, update_to(t, make_png(false), lfu_rated(t, 1, dd_string_make(NULL, 0))).file, 1, 5, false);
	replay(t, update_to(t, make_gif("GIF89a"), lfu_rated(t, 3, dd_string_make(NULL, 0))).file, 3, 1, false);

	/* An extended WebP takes its first packet at the end, and declares it once the RIFF holds it. */
	extended = lft_finish_riff(lft_cat(2, lft_riff_chunk_of("VP8X", lft_vp8x(0, 300, 200)),
	                                   lft_riff_chunk_of("VP8 ", lft_vp8_frame(300, 200))));
	replay(t, extended, LFU_NO_RATING, 2, true);
	replay(t, update_to(t, extended, lfu_rated(t, 2, dd_string_make(NULL, 0))).file, 2, 4, true);
	lft_end(t);
}

static void png_gif_and_webp_read_back_the_edits_they_keep_outside_the_packet(dd_test* t)
{
	lft_begin(t);
	/* PNG and GIF keep nothing outside the packet, nor does a WebP without EXIF. */
	lft_check_round_trip(t, "png", make_png(false), 0);
	lft_check_round_trip(t, "gif", make_gif("GIF89a"), 0);
	lft_check_round_trip(t, "webp", make_simple_webp(false), 0);

	/* A WebP that already holds EXIF keeps what EXIF does: all but the place, which is IPTC's. */
	lft_check_round_trip(t, "webp with exif",
	                     lft_finish_riff(lft_cat(3, lft_riff_chunk_of("VP8X", lft_vp8x(0x08, 300, 200)),
	                                             lft_riff_chunk_of("VP8 ", lft_vp8_frame(300, 200)),
	                                             lft_riff_chunk_of("EXIF", lfu_oriented_tiff(1)))),
	                     LFT_FIELD_COMMENT | LFT_FIELD_COPYRIGHT | LFT_FIELD_CREATORS | LFT_FIELD_DESCRIPTION |
	                         LFT_FIELD_DIGITIZED | LFT_FIELD_KEYWORDS | LFT_FIELD_LOCATION | LFT_FIELD_ORIENTATION |
	                         LFT_FIELD_RATING | LFT_FIELD_TAKEN | LFT_FIELD_TITLE | LFT_FIELD_YEAR);
	lft_end(t);
}

static void recording_write_refuses_when_it_cannot_copy(dd_test* t)
{
	const dd_view_u8 original = dd_string_bytes((dd_string)DD_STR("old"));
	const dd_view_u8 replacement = dd_string_bytes((dd_string)DD_STR("new"));
	lft_recording live;

	lft_begin(t);
	lft_recording_init(&live, original);
	if (DD_EXPECT_OK(t, live.writer.write_at(live.writer.ctx, 0, replacement)))
	{
		dd_arena* arena = lft_arena();
		const dd_arena_mark mark = dd_arena_save(arena);
		if (DD_EXPECT(t, dd_arena_alloc_uninit(arena, arena->cap - arena->used, 1) != NULL))
		{
			dd_tally_refuse_nth(&t->tally, 1);
			DD_EXPECT_STATUS(t, DD_NO_MEMORY, live.writer.write_at(live.writer.ctx, 0, original));
			dd_tally_refuse_nth(&t->tally, 0);
			DD_EXPECT_EQ_U64(t, 1, live.write_count);
			DD_EXPECT_BYTES(t, replacement, lft_recording_bytes(&live));
		}
		dd_arena_restore(arena, mark);
	}
	lft_end(t);
}

static const dd_test_case write_cases[] = {
	{"add_then_patch_in_place", add_then_patch_in_place},
	{"changed_file_refused", changed_file_refused},
	{"patch_refused_on_changed_file", patch_refused_on_changed_file},
	{"read_packet_packed", read_packet_packed},
	{"plan_refuse_each", plan_refuse_each},
	{"recording_write_refuses_when_it_cannot_copy", recording_write_refuses_when_it_cannot_copy},
	{"too_short_and_unknown", too_short_and_unknown},
	{"png_gains_its_packet_after_ihdr_and_keeps_every_other_chunk",
     png_gains_its_packet_after_ihdr_and_keeps_every_other_chunk},
	{"png_packet_that_still_fits_is_patched_in_place", png_packet_that_still_fits_is_patched_in_place},
	{"png_keeps_one_packet_when_another_xmp_chunk_follows_the_image",
     png_keeps_one_packet_when_another_xmp_chunk_follows_the_image},
	{"damaged_png_is_not_updated", damaged_png_is_not_updated},
	{"gif_gains_an_xmp_extension_before_its_trailer_then_is_patched_in_place",
     gif_gains_an_xmp_extension_before_its_trailer_then_is_patched_in_place},
	{"gif87a_cannot_hold_xmp", gif87a_cannot_hold_xmp},
	{"simple_webp_becomes_extended_with_its_canvas_from_the_image_header",
     simple_webp_becomes_extended_with_its_canvas_from_the_image_header},
	{"extended_webp_keeps_its_chunks_in_order_and_replaces_its_packet",
     extended_webp_keeps_its_chunks_in_order_and_replaces_its_packet},
	{"formats_that_cannot_be_updated_say_so", formats_that_cannot_be_updated_say_so},
	{"plan_is_applied_only_to_the_file_it_was_made_for", plan_is_applied_only_to_the_file_it_was_made_for},
	{"packet_an_edit_failed_on_or_a_parse_rejected_whole_is_not_written_over_the_files",
     packet_an_edit_failed_on_or_a_parse_rejected_whole_is_not_written_over_the_files},
	{"interrupted_png_gif_and_webp_patches_read_whole", interrupted_png_gif_and_webp_patches_read_whole},
	{"png_gif_and_webp_read_back_the_edits_they_keep_outside_the_packet",
     png_gif_and_webp_read_back_the_edits_they_keep_outside_the_packet},
};

const dd_test_suite lf_write_suite = {"write", write_cases, sizeof write_cases / sizeof write_cases[0]};
