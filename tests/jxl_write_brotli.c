// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: libfiles' built-in Brotli decoder reads a JPEG XL's brob boxes - for the scan, the packet reader and the
// update - growing its output in its arena only as Brotli asks, and refuses a stream with bytes after its end. The
// boxes are compressed by Brotli's own encoder. Fenced: it calls Brotli, and is built only with LIBFILES_JXL.

#include "lf_test_support.h"
#include "lf_update_support.h"
#include "scan_internal.h"

#include "libfiles/scan.h"
#include "libfiles/write.h"

#include <string.h>

#include <brotli/encode.h>

/* A brob box holding the contents compressed by Brotli, a byte of junk after the stream when trailing; empty where
   Brotli could not compress them. */
static dd_view_u8 real_brob(const char* type, dd_view_u8 contents, bool trailing)
{
	size_t size = BrotliEncoderMaxCompressedSize(contents.len);
	const dd_slice_u8 compressed = lft_dup(lft_zeros(size));

	if (compressed.p == NULL || BrotliEncoderCompress(5, BROTLI_DEFAULT_WINDOW, BROTLI_MODE_GENERIC, contents.len,
	                                                  contents.p, &size, compressed.p) == BROTLI_FALSE)
	{
		return dd_view_u8_make(NULL, 0);
	}
	return lft_iso_box("brob", lft_cat(3, lft_str(type), dd_view_u8_make(compressed.p, size),
	                                   trailing ? lft_u8s(1, 0x7f) : dd_view_u8_make(NULL, 0)));
}

static void built_in_brotli_reads_jpeg_xl_brob_boxes_for_scan_packet_and_update(dd_test* t)
{
	const lf_brotli_decompressor* builtin = lf_default_brotli_decompressor();
	const lft_jxl_header header = lft_jxl_header_default();
	dd_view_u8 plain;
	uint8_t* arena_memory;
	dd_view_u8 packet;
	dd_view_u8 file;
	dd_view_u8 malformed;
	const lf_scan_parts* scanned;
	const lf_packet_result* read;
	lf_metadata_update u;
	lfu_written edited;
	dd_pack pack;

	lft_begin(t);
	plain = lft_str("tiny");
	if (DD_EXPECT(t, builtin != NULL))
	{
		size_t size = BrotliEncoderMaxCompressedSize(plain.len);
		const dd_slice_u8 compressed = lft_dup(lft_zeros(size));
		bool encoded = compressed.p != NULL &&
		               BrotliEncoderCompress(5, BROTLI_DEFAULT_WINDOW, BROTLI_MODE_GENERIC, plain.len, plain.p, &size,
		                                     compressed.p) != BROTLI_FALSE;

		/* The decoder makes its output in the arena, growing it from 64 KiB only as Brotli asks, never by the 16 MiB
		   limit: an arena of 256 KiB of its own - room for that first 64 KiB and Brotli's state and tables - reads the
		   small stream, where a reservation of the limit would not fit. */
		arena_memory = (uint8_t*)dd_alloc(t->alloc, 256u * 1024u);
		if (DD_EXPECT(t, encoded) && DD_EXPECT(t, arena_memory != NULL))
		{
			dd_arena arena;
			dd_view_u8 small = dd_view_u8_make(NULL, 0);
			bool decoded;

			dd_arena_init(&arena, dd_slice_u8_make(arena_memory, 256u * 1024u));
			decoded = builtin->decompress(builtin->ctx, dd_view_u8_make(compressed.p, size), (dd_string)DD_STR("xml "),
			                              16u * 1024u * 1024u, &arena, &small);
			DD_EXPECT(t, decoded && lft_same(small, plain));
		}
		dd_free(t->alloc, arena_memory, 256u * 1024u);
	}

	packet = dd_string_bytes(lft_serialized(lfu_rated(t, 2, dd_string_make(NULL, 0)), NULL));
	file = lft_container(3, lft_iso_box("jxlc", lft_codestream(&header)),
	                     real_brob("Exif", lfu_exif_box_contents(lfu_oriented_tiff(1)), false),
	                     real_brob("xml ", packet, false));
	DD_EXPECT(t, lfu_scans_whole(t, file));
	scanned = lfu_scanned(t, file, NULL);
	if (scanned != NULL)
	{
		DD_EXPECT(t, lf_scan_parts_bytes(scanned, LF_PART_EXIF).len != 0);
		DD_EXPECT_BYTES(t, packet, lf_scan_parts_bytes(scanned, LF_PART_XMP));
	}

	pack = lft_pack();
	read = NULL;
	if (DD_EXPECT_OK(t, lf_read_packet(lft_reader(file), NULL, t->alloc, lft_scratch(), &pack, &read, NULL)))
	{
		DD_EXPECT(t, read->readable != 0);
		DD_EXPECT_BYTES(t, packet, dd_string_bytes(lft_block_text(&read->block, read->packet)));
	}

	u = lfu_rating_update(t, 5);
	edited = lfu_update(t, file, &u);
	DD_EXPECT(t, lf_write_plan_ok(&edited.plan));
	DD_EXPECT_EQ_I64(t, 5, lfu_rating_of(t, edited.file, NULL));

	/* A stream with a byte after its end is refused by the built-in decoder. */
	malformed = lft_container(2, lft_iso_box("jxlc", lft_codestream(&header)), real_brob("xml ", packet, true));
	DD_EXPECT_EQ_U64(t, 0, lfu_packet_of(t, malformed, NULL).len);
	lft_end(t);
}

static const dd_test_case jxl_write_brotli_cases[] = {
	{"built_in_brotli_reads_jpeg_xl_brob_boxes_for_scan_packet_and_update",
     built_in_brotli_reads_jpeg_xl_brob_boxes_for_scan_packet_and_update},
};

const dd_test_suite lf_jxl_write_brotli_suite = {"jxl_write_brotli", jxl_write_brotli_cases,
                                                 sizeof jxl_write_brotli_cases / sizeof jxl_write_brotli_cases[0]};
