// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: A JPEG's segments, which need no codec: a gain map marked with its metadata, attached after a primary, found
// again through the primary's index and read back; a re-encoding given the source's descriptive segments; a header read
// no further than the first scan; each written whole to a dd_file_writer, and each allocation an attach makes refused
// in turn.

#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"

#include <string.h>

static void small_jpeg(lft_buf* b, uint32_t width, uint32_t height)
{
	lft_jpeg_begin(b);
	lft_jpeg_end(b, width, height);
}

static void jpeg_with_xmp(lft_buf* b, const char* packet)
{
	lft_jpeg_begin(b);
	lft_jpeg_xmp(b, lft_text(packet));
	lft_jpeg_end(b, 8, 8);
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

static lf_gain_map_metadata doubling(void)
{
	lf_gain_map_metadata m = lf_gain_map_metadata_default();
	size_t c;
	for (c = 0; c < 3; ++c)
	{
		m.gain_max[c] = 1.0;
	}
	m.alternate_headroom = 1.0;
	return m;
}

static void gain_map_marked_attached_found(dd_test* t)
{
	lft_buf primary;
	lft_buf gain_map;
	dd_arena files;
	dd_arena scratch;
	dd_memory_file marked;
	dd_memory_file attached;
	dd_file_writer w;
	const lf_gain_map_metadata metadata = doubling();
	lf_gain_map_metadata read;
	dd_view_u8 found;
	dd_error error;

	lft_buf_init(&primary, t->alloc);
	lft_buf_init(&gain_map, t->alloc);
	small_jpeg(&primary, 16, 16);
	small_jpeg(&gain_map, 8, 8);
	lft_scratch_init(&files, t);
	lft_scratch_init(&scratch, t);
	memset(&error, 0, sizeof error);
	if (lft_buf_ok(t, &primary) && lft_buf_ok(t, &gain_map))
	{
		DD_EXPECT_EQ_U64(t, 0, lf_find_jpeg_gain_map(lft_buf_view(&primary)).len);

		dd_memory_file_growable(&marked, &files);
		w = dd_memory_file_writer(&marked);
		DD_EXPECT_OK(t, lf_mark_jpeg_gain_map(lft_buf_view(&gain_map), &metadata, t->alloc, NULL, &w, &error));

		dd_memory_file_growable(&attached, &files);
		w = dd_memory_file_writer(&attached);
		DD_EXPECT_OK(t, lf_attach_jpeg_gain_map(lft_buf_view(&primary), dd_memory_file_bytes(&marked), t->alloc, NULL,
		                                        &w, &error));

		found = lf_find_jpeg_gain_map(dd_memory_file_bytes(&attached));
		DD_EXPECT_BYTES(t, dd_memory_file_bytes(&marked), found);
		/* The primary says one follows: Adobe's hdrgm namespace in its XMP. */
		DD_EXPECT(t, contains(dd_view_u8_make(attached.p, attached.len - found.len), "hdr-gain-map"));

		memset(&read, 0, sizeof read);
		DD_EXPECT(t, lf_read_jpeg_gain_map_metadata(found, &scratch, &read));
		DD_EXPECT_NEAR(t, 1.0, read.gain_max[0], 1e-6);
		DD_EXPECT_NEAR(t, 1.0, read.alternate_headroom, 1e-6);
		DD_EXPECT(t, !lf_read_jpeg_gain_map_metadata(lft_buf_view(&primary), &scratch, &read));
	}
	dd_arena_free(&scratch);
	dd_arena_free(&files);
	lft_buf_free(&gain_map);
	lft_buf_free(&primary);
}

static void gain_map_rejects_what_is_not_jpeg(dd_test* t)
{
	static const uint8_t junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	lft_buf primary;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	const lf_gain_map_metadata metadata = doubling();
	dd_error error;

	lft_buf_init(&primary, t->alloc);
	small_jpeg(&primary, 16, 16);
	lft_scratch_init(&files, t);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	if (lft_buf_ok(t, &primary))
	{
		DD_EXPECT_STATUS(t, DD_MALFORMED,
		                 lf_attach_jpeg_gain_map(dd_view_u8_make(junk, sizeof junk), lft_buf_view(&primary), t->alloc,
		                                         NULL, &w, &error));
		DD_EXPECT_STATUS(t, DD_MALFORMED,
		                 lf_attach_jpeg_gain_map(lft_buf_view(&primary), dd_view_u8_make(junk, sizeof junk), t->alloc,
		                                         NULL, &w, &error));
		DD_EXPECT_STATUS(t, DD_MALFORMED,
		                 lf_mark_jpeg_gain_map(dd_view_u8_make(junk, sizeof junk), &metadata, t->alloc, NULL, &w,
		                                       &error));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 lf_mark_jpeg_gain_map(lft_buf_view(&primary), NULL, t->alloc, NULL, &w, &error));
		DD_EXPECT_EQ_U64(t, 0, m.len);
		DD_EXPECT_EQ_U64(t, 0, lf_find_jpeg_gain_map(dd_view_u8_make(junk, sizeof junk)).len);
	}
	dd_arena_free(&files);
	lft_buf_free(&primary);
}

typedef struct attach_run
{
	dd_view_u8 primary;
	dd_view_u8 gain_map;
	lf_gain_map_metadata metadata;
} attach_run;

static dd_status attach_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const attach_run* run = (const attach_run*)ctx;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	dd_error error;
	dd_status status;

	(void)t;
	dd_arena_init_growable(&files, alloc, 0);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	status = lf_attach_jpeg_gain_map(run->primary, run->gain_map, alloc, NULL, &w, &error);
	dd_arena_free(&files);
	return status;
}

static dd_status mark_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const attach_run* run = (const attach_run*)ctx;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	dd_error error;
	dd_status status;

	(void)t;
	dd_arena_init_growable(&files, alloc, 0);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	status = lf_mark_jpeg_gain_map(run->gain_map, &run->metadata, alloc, NULL, &w, &error);
	dd_arena_free(&files);
	return status;
}

/* The mark, and the attach of none to a primary whose XMP says nothing of one: neither has an optional part that a
   refusal could leave out and still succeed, so every refusal is a failure. */
static void mark_and_attach_refuse_each(dd_test* t)
{
	lft_buf primary;
	lft_buf gain_map;
	attach_run run;

	lft_buf_init(&primary, t->alloc);
	lft_buf_init(&gain_map, t->alloc);
	jpeg_with_xmp(&primary, "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/"
	                        "22-rdf-syntax-ns#'><rdf:Description rdf:about=''/></rdf:RDF></x:xmpmeta>");
	small_jpeg(&gain_map, 8, 8);
	if (lft_buf_ok(t, &primary) && lft_buf_ok(t, &gain_map))
	{
		run.primary = lft_buf_view(&primary);
		run.gain_map = lft_buf_view(&gain_map);
		run.metadata = doubling();
		dd_test_refuse_each(t, mark_with, &run);
		run.gain_map = dd_view_u8_make(NULL, 0);
		dd_test_refuse_each(t, attach_with, &run);
	}
	lft_buf_free(&gain_map);
	lft_buf_free(&primary);
}

static void carry_keeps_descriptive_segments(dd_test* t)
{
	static const char packet[] = "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/"
								 "22-rdf-syntax-ns#'><rdf:Description rdf:about='' xmlns:dc='http://purl.org/dc/"
								 "elements/1.1/' dc:format='image/jpeg'/></rdf:RDF></x:xmpmeta>";
	lft_buf source;
	lft_buf encoded;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	dd_error error;

	lft_buf_init(&source, t->alloc);
	lft_buf_init(&encoded, t->alloc);
	jpeg_with_xmp(&source, packet);
	small_jpeg(&encoded, 8, 8);
	lft_scratch_init(&files, t);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	if (lft_buf_ok(t, &source) && lft_buf_ok(t, &encoded))
	{
		DD_EXPECT_OK(t, lf_carry_jpeg_metadata(lft_buf_view(&source), lft_buf_view(&encoded), 8, 8, t->alloc, NULL, &w,
		                                       &error));
		DD_EXPECT(t, contains(dd_memory_file_bytes(&m), "image/jpeg"));
		DD_EXPECT(t, m.len > encoded.len);
		DD_EXPECT_STATUS(t, DD_MALFORMED,
		                 lf_carry_jpeg_metadata(lft_text("not a jpeg"), lft_buf_view(&encoded), 8, 8, t->alloc, NULL,
		                                        &w, &error));
	}
	dd_arena_free(&files);
	lft_buf_free(&encoded);
	lft_buf_free(&source);
}

static void header_stops_at_scan(dd_test* t)
{
	lft_buf jpeg;
	lft_file file;
	lft_file junk;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	dd_error error;
	size_t i;
	bool has_scan = false;

	lft_buf_init(&jpeg, t->alloc);
	jpeg_with_xmp(&jpeg, "<x:xmpmeta xmlns:x='adobe:ns:meta/'/>");
	lft_scratch_init(&files, t);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	if (lft_buf_ok(t, &jpeg))
	{
		lft_file_init(&file, lft_buf_view(&jpeg));
		DD_EXPECT_OK(t, lf_read_jpeg_header(&file.reader, t->alloc, NULL, &w, &error));
		DD_EXPECT(t, m.len >= 2 && m.p[0] == 0xFF && m.p[1] == 0xD8);
		DD_EXPECT(t, m.len < jpeg.len);
		for (i = 0; i + 1 < m.len; ++i)
		{
			has_scan = has_scan || (m.p[i] == 0xFF && m.p[i + 1] == 0xDA);
		}
		DD_EXPECT(t, !has_scan);
		DD_EXPECT(t, contains(dd_memory_file_bytes(&m), "xmpmeta"));

		lft_file_init(&junk, lft_text("GIF89a, not a JPEG at all"));
		DD_EXPECT_STATUS(t, DD_MALFORMED, lf_read_jpeg_header(&junk.reader, t->alloc, NULL, &w, &error));
	}
	dd_arena_free(&files);
	lft_buf_free(&jpeg);
}

static const dd_test_case jpeg_metadata_cases[] = {
	{"gain_map_marked_attached_found", gain_map_marked_attached_found},
	{"gain_map_rejects_what_is_not_jpeg", gain_map_rejects_what_is_not_jpeg},
	{"mark_and_attach_refuse_each", mark_and_attach_refuse_each},
	{"carry_keeps_descriptive_segments", carry_keeps_descriptive_segments},
	{"header_stops_at_scan", header_stops_at_scan},
};

const dd_test_suite lf_jpeg_metadata_suite = {"jpeg_metadata", jpeg_metadata_cases,
                                              sizeof jpeg_metadata_cases / sizeof jpeg_metadata_cases[0]};
