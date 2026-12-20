// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: JPEG XL files libjxl makes, updated: one made from a JPEG still gives that JPEG back after an edit, its
// packet and the EXIF that had room for it edited, and is turned only where the JPEG it gives back turns with it; and
// an orientation is written in a codestream whatever its header held, the picture after it untouched. Fenced: it calls
// libjxl and Brotli, and is built only with LIBFILES_JXL and LIBFILES_JPEG.

#include "jxl_reference.h"
#include "lf_encode_support.h"
#include "lf_pixels_support.h"
#include "lf_test_support.h"
#include "lf_update_support.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <string.h>

#include <brotli/decode.h>
#include <jxl/encode.h>

/* ---- Brotli, as an application gives it
   ---------------------------------------------------------------------------- */

/* Brotli for the boxes libjxl compresses: the stream decoded into the arena, in a buffer doubled until it holds it. */
static bool real_brotli(void* ctx, dd_view_u8 compressed, dd_string box_type, size_t max_size, dd_arena* arena,
                        dd_view_u8* out)
{
	size_t cap = 4096;

	(void)ctx;
	(void)box_type;
	for (;;)
	{
		const size_t want = cap < max_size ? cap : max_size;
		const dd_slice_u8 buffer = dd_arena_bytes(arena, want);
		size_t size = want;

		if (buffer.p == NULL)
		{
			return false;
		}
		if (BrotliDecoderDecompress(compressed.len, compressed.p, &size, buffer.p) == BROTLI_DECODER_RESULT_SUCCESS)
		{
			*out = dd_view_u8_make(buffer.p, size);
			return true;
		}
		if (want == max_size)
		{
			return false;
		}
		cap *= 2;
	}
}

static const lf_brotli_decompressor real_decompressor = {NULL, real_brotli};

/* ---- JPEGs, and the JPEG XL libjxl makes of them
   ------------------------------------------------------------------ */

/* A 48 by 32 JPEG of a pattern, with the metadata given, by libfiles' encoder. */
static dd_view_u8 make_jpeg(dd_test* t, const lf_embedded_metadata* metadata)
{
	const dd_slice_u8 pixels = lft_dup(lft_zeros((size_t)48 * 32 * 4));
	dd_image_view view;
	lfe_encoded out;
	uint32_t x;
	uint32_t y;

	for (y = 0; pixels.p != NULL && y < 32; ++y)
	{
		for (x = 0; x < 48; ++x)
		{
			uint8_t* p = pixels.p + ((size_t)y * 48 + x) * 4;

			p[0] = (uint8_t)(x * 5);
			p[1] = (uint8_t)(y * 7);
			p[2] = (uint8_t)(255 - x * y);
		}
	}
	view = lft_view_of(pixels.p, (size_t)48 * 4, 48, 32, DD_PIXEL_BGRX8, DD_ORIENTATION_TOP_LEFT);
	lfe_encode_jpeg(t, &view, metadata, NULL, &out);
	return out.data;
}

/* The JPEG XL libjxl makes from a JPEG, keeping what it needs to give the JPEG back, in the test's arena; empty where
   it could not. */
static dd_view_u8 transcode(dd_view_u8 jpeg, bool compress_boxes)
{
	JxlEncoder* encoder = JxlEncoderCreate(NULL);
	dd_slice_u8 file = dd_slice_u8_make(NULL, 0);
	size_t done = 0;
	bool ok = false;

	if (encoder != NULL && JxlEncoderUseContainer(encoder, JXL_TRUE) == JXL_ENC_SUCCESS &&
	    JxlEncoderStoreJPEGMetadata(encoder, JXL_TRUE) == JXL_ENC_SUCCESS)
	{
		JxlEncoderFrameSettings* settings = JxlEncoderFrameSettingsCreate(encoder, NULL);

		if (settings != NULL &&
		    JxlEncoderFrameSettingsSetOption(settings, JXL_ENC_FRAME_SETTING_JPEG_COMPRESS_BOXES,
		                                     compress_boxes ? 1 : 0) == JXL_ENC_SUCCESS &&
		    JxlEncoderAddJPEGFrame(settings, jpeg.p, jpeg.len) == JXL_ENC_SUCCESS)
		{
			JxlEncoderStatus status = JXL_ENC_NEED_MORE_OUTPUT;

			JxlEncoderCloseInput(encoder);
			while (status == JXL_ENC_NEED_MORE_OUTPUT)
			{
				const size_t cap = file.len == 0 ? 4096 : file.len * 2;
				const dd_slice_u8 grown = dd_arena_bytes(lft_arena(), cap);
				uint8_t* next;
				size_t available;

				if (grown.p == NULL)
				{
					break;
				}
				if (done != 0)
				{
					memcpy(grown.p, file.p, done);
				}
				file = grown;
				next = file.p + done;
				available = file.len - done;
				status = JxlEncoderProcessOutput(encoder, &next, &available);
				done = (size_t)(next - file.p);
			}
			ok = status == JXL_ENC_SUCCESS;
		}
	}
	JxlEncoderDestroy(encoder);
	return ok ? dd_view_u8_make(file.p, done) : dd_view_u8_make(NULL, 0);
}

/* A JPEG from its first scan to its end: the picture, whatever its segments before it hold. */
static dd_view_u8 entropy_coded(dd_view_u8 jpeg)
{
	size_t pos = 2;

	while (pos + 4 <= jpeg.len && jpeg.p[pos] == 0xFF)
	{
		if (jpeg.p[pos + 1] == 0xDA)
		{
			return lft_from(jpeg, pos);
		}
		pos += 2 + ((size_t)jpeg.p[pos + 2] << 8 | jpeg.p[pos + 3]);
	}
	return dd_view_u8_make(NULL, 0);
}

/* The JPEG a JPEG XL made from one gives back, in the test's arena; empty where it gives none. */
static dd_view_u8 reconstruct(dd_test* t, dd_view_u8 file)
{
	dd_memory_file out;
	dd_file_writer writer;

	dd_memory_file_growable(&out, lft_arena());
	writer = dd_memory_file_writer(&out);
	if (lf_reconstruct_jpeg(file, t->alloc, lft_scratch(), &writer, NULL) != DD_OK)
	{
		return dd_view_u8_make(NULL, 0);
	}
	return dd_memory_file_bytes(&out);
}

/* The pixels libfiles decodes of a file, in the test's arena, and the orientation it says they are shown at; empty
   where the decode fails. */
static dd_view_u8 decoded_pixels(dd_test* t, dd_view_u8 file, dd_orientation* orientation)
{
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_view_u8 pixels = dd_view_u8_make(NULL, 0);

	memset(&outcome, 0, sizeof outcome);
	if (lfe_decode(t, file, NULL, &sink, &outcome) == DD_OK)
	{
		pixels = lft_view(lft_dup(lfp_sink_bytes(&sink)));
		if (orientation != NULL)
		{
			*orientation = outcome.frame.orientation;
		}
	}
	lfp_sink_free(&sink);
	return pixels;
}

/* ---- Made from a JPEG
   --------------------------------------------------------------------------------------------- */

static void jpeg_xl_libjxl_made_from_a_jpeg_still_gives_the_jpeg_back_after_an_edit(dd_test* t)
{
	lf_embedded_metadata metadata;
	lf_scan_limits limits = lf_scan_limits_default();
	dd_view_u8 jpeg;
	int k;

	lft_begin(t);
	memset(&metadata, 0, sizeof metadata);
	metadata.exif = lfu_camera_exif(t);
	metadata.xmp = dd_string_bytes(lft_serialized(lfu_rated(t, 1, dd_string_make(NULL, 0)), NULL));
	jpeg = make_jpeg(t, &metadata);
	DD_EXPECT(t, jpeg.len != 0);
	limits.brotli = real_decompressor;

	for (k = 0; k < 2; ++k)
	{
		const bool compress = k == 0;
		const dd_view_u8 file = transcode(jpeg, compress);
		const lf_properties_result* edited_exif;
		const lf_properties_result* back_exif;
		lf_metadata_update u;
		lf_metadata_update too_much;
		lf_xmp_meta* crowded;
		lfu_written edited;
		lfu_written refused;
		dd_view_u8 back;
		dd_view_u8 before;
		dd_view_u8 after;
		dd_string types;

		if (!DD_EXPECT(t, file.len != 0))
		{
			continue;
		}
		DD_EXPECT_BYTES(t, jpeg, reconstruct(t, file));
		types = lfu_types_of(file);
		DD_EXPECT(t, lft_contains(dd_string_bytes(types), lft_str("jbrd")));
		DD_EXPECT(t, lft_contains(dd_string_bytes(types), lft_str("brob")) == compress);

		u = lfu_packet_update(lfu_rated(t, 5, dd_string_make(NULL, 0)));
		u.legacy.has_rating = true;
		u.legacy.rating = 5;
		u.legacy.has_date_original = true;
		u.legacy.date_original = dd_string_cstr("2021-06-15T10:20:30");
		u.legacy.has_description = true;
		u.legacy.description = dd_string_cstr("A description far longer than the one the camera wrote");
		u.brotli = &real_decompressor;
		edited = lfu_update(t, file, &u);
		lfu_planned_cleanly(t, &edited);
		DD_EXPECT(t, lf_write_plan_patchable(&edited.plan) == !compress);
		DD_EXPECT_EQ_I64(t, 5, lfu_rating_of(t, edited.file, &limits));
		edited_exif = lfu_exif_properties(t, edited.file, &limits);
		DD_EXPECT(t, edited_exif != NULL && lfu_same_moment(edited_exif->values.created, 2021, 6, 15, 10, 20, 30));

		/* The JPEG it gives back is the one it was made from, with the edit in its packet and in the EXIF that had room
		   for it. */
		back = reconstruct(t, edited.file);
		if (!DD_EXPECT(t, back.len != 0))
		{
			continue;
		}
		DD_EXPECT_EQ_U64(t, jpeg.len, back.len);
		DD_EXPECT(t, entropy_coded(jpeg).len != 0);
		DD_EXPECT_BYTES(t, entropy_coded(jpeg), entropy_coded(back));
		DD_EXPECT_EQ_I64(t, 5, lfu_rating_of(t, back, NULL));
		back_exif = lfu_exif_properties(t, back, NULL);
		if (DD_EXPECT(t, back_exif != NULL))
		{
			DD_EXPECT(t, lfu_same_moment(back_exif->values.created, 2021, 6, 15, 10, 20, 30));
			DD_EXPECT_STR(t, "Short", lft_block_text(&back_exif->block, back_exif->values.description));
		}

		/* And libfiles decodes its picture as before. */
		before = decoded_pixels(t, file, NULL);
		after = decoded_pixels(t, edited.file, NULL);
		DD_EXPECT(t, before.len != 0);
		DD_EXPECT_BYTES(t, before, after);

		/* A packet the JPEG's segment has no room for is refused. */
		crowded = lfu_rated(t, 5, dd_string_make(NULL, 0));
		if (crowded != NULL)
		{
			(void)lf_xmp_set_property(crowded, LF_XMP_NS_XMP, (dd_string)DD_STR("Label"),
			                          dd_string_of_bytes(lft_fill(4000, 'x')), 0);
		}
		too_much = lfu_packet_update(crowded);
		too_much.brotli = &real_decompressor;
		refused = lfu_update(t, file, &too_much);
		DD_EXPECT(t, lfu_refused_for(&refused, "no room"));
	}
	lft_end(t);
}

/* A JPEG XL made from a JPEG gives that JPEG back with the EXIF its first Exif box holds, whose orientation a reader of
   the JPEG turns it by. A turn is written where that EXIF takes it, so the JPEG given back turns with the JPEG XL, and
   refused where it does not; the orientation the file has already is no turn. */
static void jpeg_xl_made_from_a_jpeg_is_turned_only_where_the_jpeg_it_gives_back_turns_with_it(dd_test* t)
{
	lf_exif_fields upright;
	lf_embedded_metadata metadatas[3];
	lf_metadata_update turn;
	lf_metadata_update unturned;
	const lf_scan_parts* turned_scan;
	const lf_properties_result* back_properties;
	lfu_written turned;
	dd_view_u8 jpeg;
	dd_view_u8 back;
	size_t k;

	lft_begin(t);
	memset(&upright, 0, sizeof upright);
	upright.description = dd_string_cstr("Short");
	upright.has_orientation = true;
	upright.orientation = 1;
	memset(metadatas, 0, sizeof metadatas);
	metadatas[0].exif = lfu_make_exif(t, &upright);
	metadatas[2].exif = lfu_camera_exif(t);

	memset(&turn, 0, sizeof turn);
	turn.legacy.has_orientation = true;
	turn.legacy.orientation = 6;
	turn.legacy.has_description = true;
	turn.legacy.description = dd_string_cstr("A description far longer than the one the camera wrote");

	jpeg = make_jpeg(t, &metadatas[0]);
	turned = lfu_update(t, transcode(jpeg, false), &turn);
	lfu_planned_cleanly(t, &turned);
	turned_scan = lfu_scanned(t, turned.file, NULL);
	DD_EXPECT(t, turned_scan != NULL && (turned_scan->record.flags & LF_SCAN_HAS_ORIENTATION) != 0 &&
	                 turned_scan->record.orientation == 6);

	/* Turned beside a field that would grow the block, which is left for the packet. */
	back = reconstruct(t, turned.file);
	DD_EXPECT(t, entropy_coded(jpeg).len != 0);
	DD_EXPECT_BYTES(t, entropy_coded(jpeg), entropy_coded(back));
	back_properties = lfu_exif_properties(t, back, NULL);
	if (DD_EXPECT(t, back_properties != NULL))
	{
		DD_EXPECT(t, back_properties->values.has_orientation != 0 && back_properties->values.orientation == 6);
		DD_EXPECT_STR(t, "Short", lft_block_text(&back_properties->block, back_properties->values.description));
	}

	/* A JPEG with no EXIF, and one whose EXIF holds no orientation, cannot be turned; and the orientation it has is no
	   turn. */
	memset(&unturned, 0, sizeof unturned);
	unturned.legacy.has_orientation = true;
	unturned.legacy.orientation = 1;
	for (k = 1; k < 3; ++k)
	{
		const dd_view_u8 plain = transcode(make_jpeg(t, &metadatas[k]), false);
		lfu_written refused;
		lfu_written same;

		if (!DD_EXPECT(t, plain.len != 0))
		{
			continue;
		}
		refused = lfu_update(t, plain, &turn);
		DD_EXPECT(t, lfu_refused_for(&refused, "no orientation"));
		same = lfu_update(t, plain, &unturned);
		lfu_planned_cleanly(t, &same);
		DD_EXPECT_BYTES(t, plain, same.file);
	}
	lft_end(t);
}

/* ---- Orientation in the codestream
   --------------------------------------------------------------------------------- */

/* A JPEG XL file libfiles encodes, and how it was made. */
typedef struct orientation_example
{
	const char* name;
	bool lossless;
	uint32_t orientation;
	bool icc;
	bool exif;
	bool packet;
} orientation_example;

/* A turn written in the codestream, as libjxl reads it: the orientation rewritten where the header holds one, and
   written in where it holds none - its whole metadata the default, or with a colour profile after it - by whole bytes,
   the picture after the header untouched. The EXIF, where there is one, is made to agree. */
static void jpeg_xls_orientation_is_written_in_its_codestream_whatever_its_header_held_its_picture_untouched(dd_test* t)
{
	static const orientation_example examples[5] = {
		{"all default", false, 1, false, false, false},   {"all default, given a packet", false, 1, false, false, true},
		{"no extra fields", true, 1, false, true, false}, {"no extra fields, a profile", false, 1, true, true, false},
		{"an orientation", true, 3, false, false, false},
	};
	lf_jxl_options lossless = lf_jxl_options_default();
	dd_slice_u8 pixels;
	dd_view_u8 profile = dd_view_u8_make(NULL, 0);
	dd_image_view grey;
	lfe_encoded plain;
	lft_buf icc;
	size_t i;

	lft_begin(t);
	pixels = lft_dup(lft_zeros((size_t)40 * 24 * 4));
	for (i = 0; i < pixels.len; ++i)
	{
		pixels.p[i] = (uint8_t)(i * 7 % 251);
	}

	/* The profile libjxl describes sRGB with, which a JPEG XL encoded with it then holds as its own. */
	lossless.lossless = true;
	grey = lft_view_of(lft_fill((size_t)8 * 8 * 4, 0x80).p, 32, 8, 8, DD_PIXEL_BGRX8, DD_ORIENTATION_TOP_LEFT);
	lfe_encode_jxl(t, &grey, NULL, &lossless, &plain);
	icc = lft_builder();
	if (DD_EXPECT_OK(t, plain.status) && DD_EXPECT(t, lfx_icc_of(plain.data, &icc)))
	{
		profile = lft_buf_view(&icc);
	}
	DD_EXPECT(t, profile.len != 0);

	for (i = 0; i < 5; ++i)
	{
		const orientation_example* e = &examples[i];
		lf_embedded_metadata metadata;
		lf_jxl_options options = lf_jxl_options_default();
		lf_metadata_update u;
		const lf_scan_parts* after;
		lfe_encoded encoded;
		lfu_written edited;
		dd_image_view view;
		dd_orientation decoded_orientation = DD_ORIENTATION_TOP_LEFT;
		dd_view_u8 before;
		dd_view_u8 now;
		bool kept = true;

		memset(&metadata, 0, sizeof metadata);
		if (e->icc)
		{
			metadata.icc = profile;
		}
		if (e->exif)
		{
			metadata.exif = lfu_oriented_tiff(1);
		}
		options.lossless = e->lossless;
		view = lft_view_of(pixels.p, (size_t)40 * 4, 40, 24, DD_PIXEL_BGRX8, (dd_orientation)e->orientation);
		lfe_encode_jxl(t, &view, &metadata, &options, &encoded);
		kept = DD_EXPECT(t, encoded.data.len != 0 && encoded.notes.count == 0) && kept;

		memset(&u, 0, sizeof u);
		u.xmp = e->packet ? lfu_rated(t, 4, dd_string_make(NULL, 0)) : NULL;
		u.legacy.has_orientation = true;
		u.legacy.orientation = 6;
		edited = lfu_update(t, encoded.data, &u);
		kept = lfu_planned_cleanly(t, &edited) && kept;
		kept = DD_EXPECT(t, lf_write_plan_in_place(&edited.plan) == (e->orientation != 1)) && kept;

		after = lfu_scanned(t, edited.file, NULL);
		kept = DD_EXPECT(t, after != NULL && (after->record.flags & LF_SCAN_SUCCESS) != 0) && kept;
		kept = DD_EXPECT(t, after != NULL && (after->record.flags & LF_SCAN_HAS_ORIENTATION) != 0 &&
		                        after->record.orientation == 6) &&
		       kept;
		if (e->exif)
		{
			kept = DD_EXPECT_EQ_I64(t, 6, lfu_exif_orientation(t, edited.file, NULL)) && kept;
		}
		if (e->packet)
		{
			kept = DD_EXPECT_EQ_I64(t, 4, lfu_rating_of(t, edited.file, NULL)) && kept;
		}

		before = decoded_pixels(t, encoded.data, NULL);
		now = decoded_pixels(t, edited.file, &decoded_orientation);
		kept = DD_EXPECT(t, before.len != 0) && kept;
		kept = DD_EXPECT_EQ_U64(t, DD_ORIENTATION_RIGHT_TOP, (uint64_t)decoded_orientation) && kept;
		kept = DD_EXPECT_BYTES(t, before, now) && kept;
		if (!kept)
		{
			dd_test_note(t, e->name);
		}
	}
	lft_end(t);
}

static const dd_test_case jxl_write_libjxl_cases[] = {
	{"jpeg_xl_libjxl_made_from_a_jpeg_still_gives_the_jpeg_back_after_an_edit",
     jpeg_xl_libjxl_made_from_a_jpeg_still_gives_the_jpeg_back_after_an_edit},
	{"jpeg_xl_made_from_a_jpeg_is_turned_only_where_the_jpeg_it_gives_back_turns_with_it",
     jpeg_xl_made_from_a_jpeg_is_turned_only_where_the_jpeg_it_gives_back_turns_with_it},
	{"jpeg_xls_orientation_is_written_in_its_codestream_whatever_its_header_held_its_picture_untouched",
     jpeg_xls_orientation_is_written_in_its_codestream_whatever_its_header_held_its_picture_untouched},
};

const dd_test_suite lf_jxl_write_libjxl_suite = {"jxl_write_libjxl", jxl_write_libjxl_cases,
                                                 sizeof jxl_write_libjxl_cases / sizeof jxl_write_libjxl_cases[0]};
