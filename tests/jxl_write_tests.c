// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing a JPEG XL's metadata - its packet, the EXIF it holds and the orientation its codestream keeps - in
// files built box by box: a first packet put before the codestream and every other box kept, a packet patched where it
// fits and read whole however a patch is interrupted, a bare codestream given a container, compressed boxes read with
// the decompressor the scan was given, the boxes a file made from a JPEG gives that JPEG back from kept at their size,
// and a file the read stops in left alone. Needs no codec: libjxl's own files are in jxl_write_libjxl.c, real Brotli in
// jxl_write_brotli.c.

#include "lf_base.h"
#include "lf_test_support.h"
#include "lf_update_support.h"

#include "libfiles/exif.h"
#include "libfiles/identify.h"
#include "libfiles/properties.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <string.h>

/* ---- Files to update
   ---------------------------------------------------------------------------------------------- */

static dd_view_u8 codestream(uint32_t width, uint32_t height, uint32_t orientation)
{
	lft_jxl_header h = lft_jxl_header_default();

	if (width != 0)
	{
		h.width = width;
		h.height = height;
	}
	h.orientation = orientation;
	return lft_codestream(&h);
}

static dd_view_u8 default_codestream(void)
{
	return codestream(0, 0, 1);
}

static dd_view_u8 packet_bytes(const lf_xmp_meta* meta, const lf_xmp_serialize_options* options)
{
	return dd_string_bytes(lft_serialized(meta, options));
}

static dd_view_u8 rated_packet(dd_test* t, int32_t rating)
{
	return packet_bytes(lfu_rated(t, rating, dd_string_make(NULL, 0)), NULL);
}

/* The packet lf_read_packet finds, read with a decompressor. */
static const lf_packet_result* read_packet_with(dd_test* t, dd_view_u8 file, const lf_brotli_decompressor* brotli)
{
	dd_pack pack = lft_pack();
	const lf_packet_result* out = NULL;

	return DD_EXPECT_OK(t, lf_read_packet(lft_reader(file), brotli, t->alloc, lft_scratch(), &pack, &out, NULL)) ? out
	                                                                                                             : NULL;
}

/* A decompressor that refuses every box. */
static bool refuse_brotli(void* ctx, dd_view_u8 compressed, dd_string box_type, size_t max_size, dd_arena* arena,
                          dd_view_u8* out)
{
	(void)ctx;
	(void)compressed;
	(void)box_type;
	(void)max_size;
	(void)arena;
	(void)out;
	return false;
}

/* ---- Packets
   ------------------------------------------------------------------------------------------------------ */

static void jpeg_xl_takes_its_first_packet_before_its_codestream_and_keeps_every_other_box(dd_test* t)
{
	lf_metadata_update u;
	lfu_box_list boxes;
	lfu_written first;
	lfu_written into_parts;
	dd_view_u8 stream;
	dd_view_u8 original;
	dd_view_u8 parted;
	const lf_scan_parts* scanned;

	lft_begin(t);
	stream = codestream(320, 200, 1);
	original = lft_container(2, lft_iso_box("Exif", lfu_exif_box_contents(lfu_oriented_tiff(1))),
	                         lft_iso_box("jxlc", stream));
	u = lfu_rating_update(t, 4);
	first = lfu_update(t, original, &u);
	DD_EXPECT(t, lf_write_plan_ok(&first.plan));
	DD_EXPECT(t, !lf_write_plan_patchable(&first.plan));
	DD_EXPECT_STR(t, "JXL ,ftyp,Exif,xml ,jxlc", lfu_types_of(first.file));
	DD_EXPECT_EQ_I64(t, 4, lfu_rating_of(t, first.file, NULL));
	scanned = lfu_scanned(t, first.file, NULL);
	DD_EXPECT(t, scanned != NULL && scanned->record.width == 320);

	/* The boxes before the packet are as they were, and the codestream's every byte. */
	lfu_boxes_between(first.file, 0, first.file.len, &boxes);
	if (DD_EXPECT_EQ_U64(t, 5, boxes.len))
	{
		DD_EXPECT(t, boxes.p[3].offset <= original.len && memcmp(original.p, first.file.p, boxes.p[3].offset) == 0);
		DD_EXPECT_BYTES(t, stream, lfu_box_contents(first.file, &boxes.p[4]));
	}

	/* Partial codestream boxes, with a box between them: the packet goes before the first. */
	parted = lft_container(3, lft_jxlp(0, false, lft_cut(stream, 10)), lft_iso_box("free", lft_zeros(3)),
	                       lft_jxlp(1, true, lft_from(stream, 10)));
	u = lfu_rating_update(t, 3);
	into_parts = lfu_update(t, parted, &u);
	DD_EXPECT(t, lf_write_plan_ok(&into_parts.plan));
	DD_EXPECT_STR(t, "JXL ,ftyp,xml ,jxlp,free,jxlp", lfu_types_of(into_parts.file));
	DD_EXPECT_EQ_I64(t, 3, lfu_rating_of(t, into_parts.file, NULL));
	lft_end(t);
}

static void jpeg_xl_packet_that_fits_is_patched_where_it_lies_and_an_interrupted_patch_reads_whole(dd_test* t)
{
	lf_metadata_update u;
	lfu_box_list boxes;
	lfu_written first;
	lfu_written second;
	lfu_written wide_edit;
	lfu_written open_edit;
	lft_views states;
	dd_view_u8 packet;
	dd_view_u8 wide;
	dd_view_u8 open;
	size_t i;

	lft_begin(t);
	u = lfu_rating_update(t, 1);
	first = lfu_update(t, lft_container(1, lft_iso_box("jxlc", default_codestream())), &u);
	u = lfu_rating_update(t, 5);
	second = lfu_update(t, first.file, &u);
	DD_EXPECT(t, lf_write_plan_ok(&second.plan));
	DD_EXPECT(t, lf_write_plan_in_place(&second.plan));
	DD_EXPECT_EQ_U64(t, first.file.len, second.file.len);
	DD_EXPECT_EQ_I64(t, 5, lfu_rating_of(t, second.file, NULL));

	states = lft_patch_states(t, first.file, &second.plan);
	DD_EXPECT(t, states.len >= 2);
	DD_EXPECT(t, states.len != 0 && lft_same(states.p[states.len - 1], second.file));
	for (i = 0; i < states.len; ++i)
	{
		const int32_t rating = lfu_rating_of(t, states.p[i], NULL);

		DD_EXPECT(t, lfu_scans_whole(t, states.p[i]));
		DD_EXPECT(t, rating == 1 || rating == 5);
	}

	/* A packet in a box with a 64-bit size keeps it, so the edit is still a patch; one in a box that runs to the end of
	   the file is given its size. */
	packet = rated_packet(t, 2);
	wide = lft_container(2, lft_iso_box("jxlc", default_codestream()),
	                     lft_cat(4, lft_be32(1), lft_str("xml "), lft_be64((uint64_t)packet.len + 16), packet));
	u = lfu_rating_update(t, 4);
	wide_edit = lfu_update(t, wide, &u);
	DD_EXPECT(t, lf_write_plan_in_place(&wide_edit.plan));
	DD_EXPECT_EQ_I64(t, 4, lfu_rating_of(t, wide_edit.file, NULL));
	lfu_boxes_between(wide_edit.file, 0, wide_edit.file.len, &boxes);
	DD_EXPECT(t, boxes.len != 0 && boxes.p[boxes.len - 1].header == 16);

	open = lft_cat(2, lft_container(1, lft_iso_box("jxlc", default_codestream())),
	               lft_cat(3, lft_be32(0), lft_str("xml "), packet));
	open_edit = lfu_update(t, open, &u);
	DD_EXPECT(t, lf_write_plan_in_place(&open_edit.plan));
	DD_EXPECT_EQ_I64(t, 4, lfu_rating_of(t, open_edit.file, NULL));
	lfu_boxes_between(open_edit.file, 0, open_edit.file.len, &boxes);
	DD_EXPECT(t, boxes.len != 0 &&
	                 lf_load_be32(open_edit.file.p + boxes.p[boxes.len - 1].offset) == (uint32_t)(packet.len + 8));
	lft_end(t);
}

static void bare_jpeg_xl_codestream_is_put_in_a_container_to_take_a_packet(dd_test* t)
{
	lf_metadata_update u;
	lf_metadata_update legacy_only;
	lfu_written first;
	lfu_written untouched;
	dd_view_u8 stream;
	dd_view_u8 signature;
	const lf_scan_parts* scanned;

	lft_begin(t);
	stream = codestream(640, 480, 6);
	u = lfu_rating_update(t, 4);
	first = lfu_update(t, stream, &u);
	DD_EXPECT(t, lf_write_plan_ok(&first.plan));
	DD_EXPECT_STR(t, "JXL ,ftyp,xml ,jxlc", lfu_types_of(first.file));
	DD_EXPECT_BYTES(t, stream, lfu_first_contents(first.file, "jxlc"));
	signature = lft_jxl_signature();
	DD_EXPECT(t, first.file.len >= signature.len && memcmp(first.file.p, signature.p, signature.len) == 0);
	DD_EXPECT_EQ_I64(t, 4, lfu_rating_of(t, first.file, NULL));
	scanned = lfu_scanned(t, first.file, NULL);
	if (DD_EXPECT(t, scanned != NULL))
	{
		DD_EXPECT_EQ_U64(t, 640, scanned->record.width);
		DD_EXPECT(t, (scanned->record.flags & LF_SCAN_HAS_ORIENTATION) != 0 && scanned->record.orientation == 6);
	}

	/* What a bare codestream keeps outside a packet is nothing, so an edit of that alone changes nothing. */
	memset(&legacy_only, 0, sizeof legacy_only);
	legacy_only.legacy.has_rating = true;
	legacy_only.legacy.rating = 3;
	untouched = lfu_update(t, stream, &legacy_only);
	DD_EXPECT(t, lf_write_plan_ok(&untouched.plan));
	DD_EXPECT_EQ_U64(t, 0, untouched.plan.replacements.len);
	lft_end(t);
}

static void compressed_jpeg_xl_box_is_read_with_the_decompressor_its_scan_was_given_and_replaced_by_a_plain_one(
	dd_test* t)
{
	const lf_brotli_decompressor rejects = {NULL, refuse_brotli};
	const lf_brotli_decompressor fake = {NULL, lft_fake_brotli};
	const lf_scan_limits with_brotli = lft_with_brotli();
	lf_metadata_update rejected;
	lf_metadata_update u;
	lf_metadata_update exif_edit;
	lfu_written rejected_update;
	lfu_written edited;
	lfu_written refused_exif;
	lfu_written both;
	const lf_packet_result* packet;
	const lf_properties_result* both_properties;
	lf_xmp_meta* meta;
	dd_view_u8 file;

	lft_begin(t);
	file = lft_container(3, lft_iso_box("jxlc", default_codestream()),
	                     lft_brob("Exif", lfu_exif_box_contents(lfu_oriented_tiff(1))),
	                     lft_brob("xml ", rated_packet(t, 2)));

	/* An explicitly supplied decompressor still controls the result, including one that refuses the box. */
	rejected = lfu_rating_update(t, 5);
	rejected.brotli = &rejects;
	rejected_update = lfu_update(t, file, &rejected);
	DD_EXPECT(t, !lf_write_plan_ok(&rejected_update.plan));

	packet = read_packet_with(t, file, &rejects);
	DD_EXPECT(t, packet != NULL && packet->readable == 0);
	packet = read_packet_with(t, file, &fake);
	DD_EXPECT(t, packet != NULL && packet->readable != 0 &&
	                 lft_same(dd_string_bytes(lft_block_text(&packet->block, packet->packet)), rated_packet(t, 2)));

	meta = lfu_rated(t, 5, dd_string_make(NULL, 0));
	u = lfu_packet_update(meta);
	u.brotli = &fake;
	edited = lfu_update(t, file, &u);
	DD_EXPECT(t, lf_write_plan_ok(&edited.plan));
	DD_EXPECT_STR(t, "JXL ,ftyp,jxlc,brob,xml ", lfu_types_of(edited.file));
	DD_EXPECT(t, edited.file.len != 0);
	DD_EXPECT_EQ_I64(t, 5, lfu_rating_of(t, edited.file, &with_brotli));

	/* A compressed EXIF the edit writes to needs one too; a packet alone does not touch it. */
	exif_edit = lfu_packet_update(meta);
	exif_edit.legacy.has_rating = true;
	exif_edit.legacy.rating = 5;
	refused_exif = lfu_update(t, file, &exif_edit);
	DD_EXPECT(t, !lf_write_plan_ok(&refused_exif.plan));
	exif_edit.brotli = &fake;
	both = lfu_update(t, file, &exif_edit);
	DD_EXPECT(t, lf_write_plan_ok(&both.plan));
	DD_EXPECT_STR(t, "JXL ,ftyp,jxlc,Exif,xml ", lfu_types_of(both.file));
	both_properties = lfu_exif_properties(t, both.file, NULL);
	DD_EXPECT(t, both_properties != NULL && both_properties->values.has_rating != 0 &&
	                 both_properties->values.rating == 5);
	lft_end(t);
}

/* ---- What a JPEG XL keeps outside its packet
   ---------------------------------------------------------------------- */

static void jpeg_xl_reads_back_the_edits_it_keeps_outside_the_packet_and_keeps_its_orientation_in_its_codestream(
	dd_test* t)
{
	lf_metadata_update turn_edit;
	const lf_properties_result* properties;
	const lf_scan_parts* scanned;
	lfu_written edited;
	dd_view_u8 with_exif;

	DD_EXPECT(t, lf_can_update(LF_FILE_FORMAT_JXL));
	lft_begin(t);
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_JXL, (uint64_t)lf_detect_file_format(default_codestream()));
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_JXL,
	                 (uint64_t)lf_detect_file_format(lft_container(1, lft_iso_box("jxlc", default_codestream()))));

	/* Nothing but the packet in a JPEG XL without EXIF; it does not gain one. */
	lft_check_round_trip(t, "jxl", lft_container(1, lft_iso_box("jxlc", default_codestream())), 0);
	lft_check_round_trip(t, "jxl codestream", default_codestream(), 0);

	/* One that holds EXIF keeps what a WebP's EXIF keeps. The orientation goes in the codestream, which libjxl turns
	   the picture by, and the EXIF's is made to agree with it. */
	with_exif = lft_container(2, lft_iso_box("Exif", lfu_exif_box_contents(lfu_oriented_tiff(3))),
	                          lft_iso_box("jxlc", codestream(0, 0, 3)));
	lft_check_round_trip(t, "jxl with exif", with_exif,
	                     LFT_FIELD_COMMENT | LFT_FIELD_COPYRIGHT | LFT_FIELD_CREATORS | LFT_FIELD_DESCRIPTION |
	                         LFT_FIELD_DIGITIZED | LFT_FIELD_KEYWORDS | LFT_FIELD_LOCATION | LFT_FIELD_ORIENTATION |
	                         LFT_FIELD_RATING | LFT_FIELD_TAKEN | LFT_FIELD_TITLE | LFT_FIELD_YEAR);

	memset(&turn_edit, 0, sizeof turn_edit);
	turn_edit.legacy.has_orientation = true;
	turn_edit.legacy.orientation = 6;
	turn_edit.legacy.has_rating = true;
	turn_edit.legacy.rating = 2;
	edited = lfu_update(t, with_exif, &turn_edit);
	DD_EXPECT(t, lf_write_plan_ok(&edited.plan));
	properties = lfu_exif_properties(t, edited.file, NULL);
	DD_EXPECT(t, properties != NULL && properties->values.has_orientation != 0 && properties->values.orientation == 6);
	DD_EXPECT(t, properties != NULL && properties->values.has_rating != 0 && properties->values.rating == 2);
	scanned = lfu_scanned(t, edited.file, NULL);
	DD_EXPECT(t, scanned != NULL && (scanned->record.flags & LF_SCAN_HAS_ORIENTATION) != 0 &&
	                 scanned->record.orientation == 6);
	lft_end(t);
}

static void jpeg_xl_made_from_a_jpeg_keeps_the_boxes_it_gives_the_jpeg_back_from_at_their_size(dd_test* t)
{
	lf_xmp_serialize_options bare;
	lf_metadata_update u;
	lf_metadata_update shorter;
	lf_metadata_update five;
	lf_xmp_meta* meta;
	const lf_properties_result* kept;
	const lf_properties_result* described_properties;
	const lf_properties_result* grown;
	const lf_exif_metadata* described_exif;
	lfu_written edited;
	lfu_written described;
	lfu_written plain;
	lfu_written refused;
	lfu_written second;
	dd_view_u8 jbrd;
	dd_view_u8 padded;
	dd_view_u8 exif;
	dd_view_u8 file;
	dd_view_u8 tight;
	dd_view_u8 two;

	lft_begin(t);
	jbrd = lft_iso_box("jbrd", lft_u8s(4, 1, 2, 3, 4));
	padded = rated_packet(t, 1);
	exif = lfu_camera_exif(t);
	file = lft_container(4, jbrd, lft_iso_box("Exif", lfu_exif_box_contents(exif)), lft_iso_box("xml ", padded),
	                     lft_iso_box("jxlc", default_codestream()));

	meta = lfu_rated(t, 4, dd_string_make(NULL, 0));
	u = lfu_packet_update(meta);
	u.legacy.has_date_original = true;
	u.legacy.date_original = dd_string_cstr("2021-06-15T10:20:30");
	u.legacy.has_description = true;
	u.legacy.description = dd_string_cstr("A description far longer than the one the camera wrote");
	u.legacy.has_rating = true;
	u.legacy.rating = 4;

	edited = lfu_update(t, file, &u);
	DD_EXPECT(t, lf_write_plan_ok(&edited.plan));
	DD_EXPECT(t, lf_write_plan_in_place(&edited.plan));
	DD_EXPECT_EQ_U64(t, file.len, edited.file.len);
	DD_EXPECT_EQ_I64(t, 4, lfu_rating_of(t, edited.file, NULL));

	/* What fits where it lies is written, and what would grow the block is left to the packet. */
	kept = lfu_exif_properties(t, edited.file, NULL);
	if (DD_EXPECT(t, kept != NULL))
	{
		DD_EXPECT(t, lfu_same_moment(kept->values.created, 2021, 6, 15, 10, 20, 30));
		DD_EXPECT_STR(t, "Short", lft_block_text(&kept->block, kept->values.description));
		DD_EXPECT(t, kept->values.has_rating == 0);
	}

	/* A description that fits where the camera's lies is written there, though Windows' own subject beside it would
	   grow the block, and so is left out. */
	shorter = lfu_packet_update(meta);
	shorter.legacy.has_description = true;
	shorter.legacy.description = dd_string_cstr("Tiny");
	described = lfu_update(t, file, &shorter);
	DD_EXPECT(t, lf_write_plan_ok(&described.plan));
	DD_EXPECT_EQ_U64(t, file.len, described.file.len);
	described_properties = lfu_exif_properties(t, described.file, NULL);
	DD_EXPECT(t, described_properties != NULL && dd_string_eq(lft_block_text(&described_properties->block,
	                                                                         described_properties->values.description),
	                                                          dd_string_cstr("Tiny")));
	described_exif = lfu_exif_of(t, described.file, NULL);
	DD_EXPECT(t, described_exif != NULL &&
	                 lft_block_text(&described_exif->block, described_exif->data.windows_subject).len == 0);

	/* A file without the box takes every field. */
	plain = lfu_update(t,
	                   lft_container(3, lft_iso_box("Exif", lfu_exif_box_contents(exif)), lft_iso_box("xml ", padded),
	                                 lft_iso_box("jxlc", default_codestream())),
	                   &u);
	DD_EXPECT(t, lf_write_plan_ok(&plain.plan));
	grown = lfu_exif_properties(t, plain.file, NULL);
	if (DD_EXPECT(t, grown != NULL))
	{
		DD_EXPECT_STR(t, "A description far longer than the one the camera wrote",
		              lft_block_text(&grown->block, grown->values.description));
		DD_EXPECT(t, grown->values.has_rating != 0 && grown->values.rating == 4);
	}

	/* A packet that has no room is refused rather than written at another size. */
	memset(&bare, 0, sizeof bare);
	bare.omit_packet_wrapper = true;
	tight = lft_container(3, jbrd, lft_iso_box("xml ", packet_bytes(lfu_rated(t, 1, dd_string_make(NULL, 0)), &bare)),
	                      lft_iso_box("jxlc", default_codestream()));
	five = lfu_rating_update(t, 5);
	refused = lfu_update(t, tight, &five);
	DD_EXPECT(t, lfu_refused_for(&refused, "no room"));

	/* A second packet box is not the one the JPEG is given back with, and takes any size. */
	two = lft_container(4, jbrd, lft_iso_box("xml ", padded),
	                    lft_iso_box("xml ", packet_bytes(lfu_rated(t, 2, dd_string_make(NULL, 0)), &bare)),
	                    lft_iso_box("jxlc", default_codestream()));
	second = lfu_update(t, two, &five);
	DD_EXPECT(t, lf_write_plan_ok(&second.plan));
	DD_EXPECT_EQ_I64(t, 5, lfu_rating_of(t, second.file, NULL));
	DD_EXPECT_BYTES(t, padded, lfu_first_contents(second.file, "xml "));
	lft_end(t);
}

static void jpeg_xl_the_read_stops_in_is_not_updated(dd_test* t)
{
	lf_metadata_update u;
	lf_metadata_update cut_edit;
	lf_metadata_update first;
	dd_view_u8 files[3];
	dd_view_u8 whole;
	uint64_t planned_unscannable = 0;
	size_t i;
	size_t cut;

	lft_begin(t);
	u = lfu_rating_update(t, 2);
	files[0] = lft_container(1, lft_iso_box("xml ", rated_packet(t, 1)));
	files[1] = lft_cat(2, lft_jxl_signature(), lft_iso_box("jxlc", default_codestream()));
	files[2] = lft_container(2, lft_iso_box("jxlc", default_codestream()),
	                         lft_cat(3, lft_be32(400), lft_str("xml "), lft_str("cut")));
	for (i = 0; i < 3; ++i)
	{
		const lf_write_plan plan = lfu_plan(t, files[i], &u);

		DD_EXPECT(t, !lf_write_plan_ok(&plan));
		DD_EXPECT_EQ_U64(t, 0, plan.replacements.len);
	}

	/* Nor is any cut of one. */
	first = lfu_rating_update(t, 1);
	whole = lfu_update(t,
	                   lft_container(2, lft_iso_box("Exif", lfu_exif_box_contents(lfu_oriented_tiff(1))),
	                                 lft_iso_box("jxlc", default_codestream())),
	                   &first)
	            .file;
	cut_edit = u;
	cut_edit.legacy.has_rating = true;
	cut_edit.legacy.rating = 3;
	for (cut = 16; cut < whole.len; ++cut)
	{
		const dd_view_u8 part = lft_cut(whole, cut);
		const lf_write_plan plan = lfu_plan(t, part, &cut_edit);

		if (lf_write_plan_ok(&plan) && !lfu_scans_whole(t, part))
		{
			planned_unscannable += 1;
		}
	}
	DD_EXPECT_EQ_U64(t, 0, planned_unscannable);
	lft_end(t);
}

static const dd_test_case jxl_write_cases[] = {
	{"jpeg_xl_takes_its_first_packet_before_its_codestream_and_keeps_every_other_box",
     jpeg_xl_takes_its_first_packet_before_its_codestream_and_keeps_every_other_box},
	{"jpeg_xl_packet_that_fits_is_patched_where_it_lies_and_an_interrupted_patch_reads_whole",
     jpeg_xl_packet_that_fits_is_patched_where_it_lies_and_an_interrupted_patch_reads_whole},
	{"bare_jpeg_xl_codestream_is_put_in_a_container_to_take_a_packet",
     bare_jpeg_xl_codestream_is_put_in_a_container_to_take_a_packet},
	{"compressed_jpeg_xl_box_is_read_with_the_decompressor_its_scan_was_given_and_replaced_by_a_plain_one",
     compressed_jpeg_xl_box_is_read_with_the_decompressor_its_scan_was_given_and_replaced_by_a_plain_one},
	{"jpeg_xl_reads_back_the_edits_it_keeps_outside_the_packet_and_keeps_its_orientation_in_its_codestream",
     jpeg_xl_reads_back_the_edits_it_keeps_outside_the_packet_and_keeps_its_orientation_in_its_codestream},
	{"jpeg_xl_made_from_a_jpeg_keeps_the_boxes_it_gives_the_jpeg_back_from_at_their_size",
     jpeg_xl_made_from_a_jpeg_keeps_the_boxes_it_gives_the_jpeg_back_from_at_their_size},
	{"jpeg_xl_the_read_stops_in_is_not_updated", jpeg_xl_the_read_stops_in_is_not_updated},
};

const dd_test_suite lf_jxl_write_suite = {"jxl_write", jxl_write_cases,
                                          sizeof jxl_write_cases / sizeof jxl_write_cases[0]};
