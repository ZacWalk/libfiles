// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Raw output conversion and loading: the DNG SDK's own sample DNGs developed into the sink as LibRaw's own
// dcraw_make_mem_image makes them below the highlights, which are rolled off rather than clipped, and at sixteen bits
// when asked; their embedded previews taken as they are and turned as the raw data says; and what lf_load_raw reports
// for a size refused, a file LibRaw cannot open, a file cut short and a reader that fails part-way. LibRaw's own
// development is reached through raw_reference.h. The samples are read from the DNG SDK's sample_files folder, which
// the run names as its --data folder: without it those cases skip. Built only with LibRaw.

#include "lf_pixels_support.h"
#include "lf_test_support.h"
#include "raw_reference.h"
#include "raw_rules_internal.h"

#include "libfiles/raw.h"

#include <float.h>
#include <math.h>
#include <string.h>

/* A sink for whatever the developer asks, eight bytes of padding past each row. */
static void raw_sink_init(lfp_sink* s, dd_test* t)
{
	lfp_sink_init(s, t);
	s->padding = 8;
}

/* What a raw load did: its status, its outcome and error, and the JPEG preview it wrote, in the test's arena. */
typedef struct raw_load
{
	dd_status status;
	lf_raw_load_outcome outcome;
	dd_error error;
	dd_memory_file preview;
} raw_load;

static void load_from(dd_test* t, const dd_file_reader* file, const char* name, lfp_sink* sink, bool prefer_preview,
                      bool allow_16bit, raw_load* out)
{
	const lf_image_sink table = lfp_sink_table(sink);
	dd_file_writer writer;

	memset(&out->error, 0, sizeof out->error);
	dd_memory_file_growable(&out->preview, lft_arena());
	writer = dd_memory_file_writer(&out->preview);
	out->status = lf_load_raw(file, dd_string_cstr(name), prefer_preview, allow_16bit, t->alloc, NULL, &table, &writer,
	                          &out->outcome, &out->error);
}

static void load_bytes(dd_test* t, dd_view_u8 bytes, const char* name, lfp_sink* sink, bool prefer_preview,
                       bool allow_16bit, raw_load* out)
{
	lft_file file;

	lft_file_init(&file, bytes);
	load_from(t, &file.reader, name, sink, prefer_preview, allow_16bit, out);
}

static void raw_output_integers_truncate_as_libraw_does_at_fractional_brightness_boundaries(dd_test* t)
{
	DD_EXPECT_EQ_I64(t, 0, lf_raw_output_integer(0.75f));
	DD_EXPECT_EQ_I64(t, 1, lf_raw_output_integer(1.75f));
	DD_EXPECT_EQ_I64(t, 123, lf_raw_output_integer(123.99f));
	DD_EXPECT_EQ_I64(t, -1, lf_raw_output_integer(-1.75f));
	DD_EXPECT_EQ_I64(t, 0, lf_raw_output_integer(0.0f));
	DD_EXPECT_EQ_I64(t, 0, lf_raw_output_integer(INFINITY));
	DD_EXPECT_EQ_I64(t, 0, lf_raw_output_integer(NAN));
	DD_EXPECT_EQ_I64(t, INT32_MAX, lf_raw_output_integer(FLT_MAX));
	DD_EXPECT_EQ_I64(t, INT32_MIN, lf_raw_output_integer(-FLT_MAX));
}

static uint8_t max3(const uint8_t* p)
{
	const uint8_t m = p[0] > p[1] ? p[0] : p[1];
	return m > p[2] ? m : p[2];
}

/* LibRaw's own developer clips its top percent of pixels to white; libfiles' development is the same below a shoulder
   at four fifths of that white, and above it rolls what lies past white off into it - never brighter than LibRaw shows
   it, and white only at the brightest the image holds. */
static void raw_develops_as_libraws_own_developer_does_below_its_highlights(dd_test* t)
{
	/* An 8-bit DNG, which LibRaw hands the DNG SDK and which develops to white, and one that develops below the
	   shoulder almost throughout. Blended towards white, the SDK's samples develop neutral: the colour 12_ImageStats
	   showed clipped was the clipping's. */
	static const char* const names[2] = {"05_PGTM2_unsigned8.dng", "12_ImageStats_WeightedAverage.dng"};
	size_t k;

	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		dd_view_u8 file;
		lfr_image expected;
		lfp_sink sink;
		raw_load load;
		bool shaped;
		bool same_below = true;
		bool never_brighter = true;
		uint32_t compared = 0;
		size_t x;
		size_t y;
		size_t c;

		if (!lft_fixture(t, names[k], &file))
		{
			break;
		}
		if (!DD_EXPECT(t, lfr_develop_reference(file, t->alloc, &expected)))
		{
			continue;
		}
		DD_EXPECT(t, expected.width > 0 && expected.colors == 3);
		DD_EXPECT_EQ_I64(t, 0, expected.flip);

		raw_sink_init(&sink, t);
		load_bytes(t, file, names[k], &sink, false, false, &load);
		DD_EXPECT_OK(t, load.status);
		DD_EXPECT(t, !load.outcome.preview && load.outcome.jpeg_bytes == 0);
		DD_EXPECT_EQ_U64(t, 1, sink.accepts);
		DD_EXPECT_EQ_U64(t, 1, sink.calls);
		DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, sink.frame.format);
		DD_EXPECT_EQ_I64(t, expected.width, (int64_t)sink.frame.width);
		DD_EXPECT_EQ_I64(t, expected.height, (int64_t)sink.frame.height);
		DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT, load.outcome.orientation);

		shaped = sink.memory != NULL && expected.size == (size_t)3 * sink.frame.width * sink.frame.height;
		for (y = 0; shaped && y < sink.frame.height; ++y)
		{
			for (x = 0; x < sink.frame.width; ++x)
			{
				const uint8_t* got = lfp_sink_row(&sink, y) + x * 4;
				const uint8_t* want = expected.rgb + (y * sink.frame.width + x) * 3;
				const uint8_t developed[3] = {got[2], got[1], got[0]};

				/* The shoulder starts at 0.8 of white, which LibRaw's gamma shows at 228 of 255. */
				if (max3(want) <= 225)
				{
					same_below = same_below && developed[0] == want[0] && developed[1] == want[1] &&
					             developed[2] == want[2] && got[3] == 0;
					compared += 1;
				}
				for (c = 0; c < 3; ++c)
				{
					never_brighter = never_brighter && developed[c] <= want[c];
				}
			}
		}
		DD_EXPECT(t, shaped);
		DD_EXPECT(t, compared > 0 || k == 0);
		DD_EXPECT(t, same_below);
		DD_EXPECT(t, never_brighter);
		/* Nothing past each row's pixels is written. */
		DD_EXPECT(t, sink.memory != NULL && sink.memory[sink.stride - 1] == LFP_UNTOUCHED);
		lfp_sink_free(&sink);
		lfr_image_free(&expected);
	}
	lft_end(t);
}

/* Sixteen bits a channel are the same development, with the precision a byte drops. */
static void raw_develops_at_sixteen_bits_for_a_caller_that_takes_them(dd_test* t)
{
	const char* const name = "12_ImageStats_WeightedAverage.dng";
	dd_view_u8 file;
	lfp_sink bytes_sink;
	lfp_sink wide_sink;
	raw_load narrow;
	raw_load wide_load;
	bool matches = true;
	bool opaque = true;
	size_t x;
	size_t y;

	lft_begin(t);
	if (!lft_fixture(t, name, &file))
	{
		lft_end(t);
		return;
	}
	raw_sink_init(&bytes_sink, t);
	raw_sink_init(&wide_sink, t);
	load_bytes(t, file, name, &bytes_sink, false, false, &narrow);
	load_bytes(t, file, name, &wide_sink, false, true, &wide_load);
	DD_EXPECT_OK(t, narrow.status);
	DD_EXPECT_OK(t, wide_load.status);
	DD_EXPECT_EQ_U64(t, DD_PIXEL_RGBX16, wide_sink.declared.format);
	DD_EXPECT_EQ_U64(t, DD_PIXEL_RGBX16, wide_sink.frame.format);
	DD_EXPECT(t, wide_sink.frame.width == bytes_sink.frame.width && wide_sink.frame.height == bytes_sink.frame.height);

	for (y = 0; wide_sink.memory != NULL && bytes_sink.memory != NULL && y < wide_sink.frame.height; ++y)
	{
		for (x = 0; x < wide_sink.frame.width; ++x)
		{
			uint16_t channels[4];
			const uint8_t* byte = lfp_sink_row(&bytes_sink, y) + x * 4;

			lfp_sink_wide(&wide_sink, x, y, channels);
			matches = matches && channels[0] >> 8 == byte[2] && channels[1] >> 8 == byte[1] &&
			          channels[2] >> 8 == byte[0];
			opaque = opaque && channels[3] == 0xFFFF;
		}
	}
	DD_EXPECT(t, matches);
	DD_EXPECT(t, opaque);
	lfp_sink_free(&wide_sink);
	lfp_sink_free(&bytes_sink);
	lft_end(t);
}

static void raw_highlights_roll_off_from_four_fifths_of_white_into_white_at_the_brightest(dd_test* t)
{
	double previous = 0.0;
	double slope;
	bool rising = true;
	int32_t step;

	/* Nothing past white is shown as LibRaw shows it, clipped at white. */
	DD_EXPECT(t, lf_raw_highlight_rolloff(0.5, 1.0) == 0.5);
	DD_EXPECT(t, lf_raw_highlight_rolloff(0.95, 1.0) == 0.95);
	DD_EXPECT(t, lf_raw_highlight_rolloff(1.2, 1.0) == 1.0);

	/* Below the shoulder nothing moves; above it, the light rises strictly into white at the brightest. */
	DD_EXPECT(t, lf_raw_highlight_rolloff(0.8, 3.0) == 0.8);
	DD_EXPECT(t, lf_raw_highlight_rolloff(3.0, 3.0) == 1.0);
	DD_EXPECT(t, lf_raw_highlight_rolloff(4.0, 3.0) == 1.0);

	for (step = 0; step <= 300; ++step)
	{
		const double shown = lf_raw_highlight_rolloff(step / 100.0, 3.0);
		rising = rising && shown >= previous && shown <= 1.0;
		previous = shown;
	}
	DD_EXPECT(t, rising);

	/* It leaves the shoulder with the slope it arrives with, so no tone bands at the join. */
	slope = (lf_raw_highlight_rolloff(0.8 + 1e-6, 3.0) - 0.8) / 1e-6;
	DD_EXPECT_NEAR(t, 1.0, slope, 1e-3);
}

static void raw_jpeg_preview_is_taken_as_it_is_rather_than_developed(dd_test* t)
{
	const char* const name = "04_PGTM2_per_profile.dng";
	dd_view_u8 file;
	dd_view_u8 jpeg;
	lfp_sink sink;
	raw_load load;

	lft_begin(t);
	if (!lft_fixture(t, name, &file))
	{
		lft_end(t);
		return;
	}
	raw_sink_init(&sink, t);
	load_bytes(t, file, name, &sink, true, false, &load);
	jpeg = dd_memory_file_bytes(&load.preview);
	DD_EXPECT_OK(t, load.status);
	DD_EXPECT(t, load.outcome.preview);
	DD_EXPECT(t, jpeg.len > 16 && jpeg.p[0] == 0xFF && jpeg.p[1] == 0xD8);
	DD_EXPECT_EQ_U64(t, jpeg.len, load.outcome.jpeg_bytes);
	DD_EXPECT_EQ_U64(t, 0, sink.accepts);
	DD_EXPECT_EQ_U64(t, 0, sink.calls);
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT, load.outcome.orientation);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void raw_read_in_blocks_loads_as_it_loads_read_whole(dd_test* t)
{
	uint32_t pass;

	lft_begin(t);
	/* Developed, and taken as its preview. */
	for (pass = 0; pass < 2; ++pass)
	{
		const bool prefer_preview = pass == 1;
		const char* const name = prefer_preview ? "04_PGTM2_per_profile.dng" : "05_PGTM2_unsigned8.dng";
		dd_view_u8 file;
		lft_file whole;
		lfp_blocked_reader blocked;
		lfp_sink whole_sink;
		lfp_sink blocked_sink;
		raw_load by_whole;
		raw_load by_blocks;

		if (!lft_fixture(t, name, &file))
		{
			break;
		}
		raw_sink_init(&whole_sink, t);
		raw_sink_init(&blocked_sink, t);
		load_bytes(t, file, name, &whole_sink, prefer_preview, false, &by_whole);
		lft_file_init(&whole, file);
		lfp_blocked_reader_init(&blocked, &whole.reader, 4096);
		load_from(t, &blocked.reader, name, &blocked_sink, prefer_preview, false, &by_blocks);

		DD_EXPECT_OK(t, by_whole.status);
		DD_EXPECT_OK(t, by_blocks.status);
		DD_EXPECT(t, by_blocks.outcome.preview == by_whole.outcome.preview);
		DD_EXPECT_BYTES(t, dd_memory_file_bytes(&by_whole.preview), dd_memory_file_bytes(&by_blocks.preview));
		DD_EXPECT_EQ_U64(t, by_whole.outcome.orientation, by_blocks.outcome.orientation);
		DD_EXPECT_BYTES(t, lfp_sink_bytes(&whole_sink), lfp_sink_bytes(&blocked_sink));
		lfp_sink_free(&blocked_sink);
		lfp_sink_free(&whole_sink);
	}
	lft_end(t);
}

static void raw_bitmap_preview_is_written_to_the_sink_as_bgrx(dd_test* t)
{
	const char* const name = "01_jxl_linear_raw_integer.dng";
	dd_view_u8 file;
	lfr_image thumbnail;
	lfp_sink sink;
	raw_load load;
	bool same;
	size_t x;
	size_t y;

	lft_begin(t);
	if (!lft_fixture(t, name, &file))
	{
		lft_end(t);
		return;
	}
	/* The thumbnail as LibRaw unpacks it: RGB. */
	if (!DD_EXPECT(t, lfr_bitmap_thumbnail(file, t->alloc, &thumbnail)))
	{
		lft_end(t);
		return;
	}

	raw_sink_init(&sink, t);
	load_bytes(t, file, name, &sink, true, false, &load);
	DD_EXPECT_OK(t, load.status);
	DD_EXPECT(t, load.outcome.preview && load.outcome.jpeg_bytes == 0);
	DD_EXPECT_EQ_U64(t, 0, sink.accepts);
	DD_EXPECT_EQ_U64(t, 1, sink.calls);
	DD_EXPECT_EQ_I64(t, thumbnail.width, (int64_t)sink.frame.width);
	DD_EXPECT_EQ_I64(t, thumbnail.height, (int64_t)sink.frame.height);
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, sink.frame.format);

	same = sink.memory != NULL && thumbnail.size == (size_t)3 * sink.frame.width * sink.frame.height;
	for (y = 0; same && y < sink.frame.height; ++y)
	{
		for (x = 0; same && x < sink.frame.width; ++x)
		{
			const uint8_t* got = lfp_sink_row(&sink, y) + x * 4;
			const uint8_t* want = thumbnail.rgb + (y * sink.frame.width + x) * 3;
			same = got[0] == want[2] && got[1] == want[1] && got[2] == want[0] && got[3] == 0;
		}
	}
	DD_EXPECT(t, same);
	lfp_sink_free(&sink);
	lfr_image_free(&thumbnail);
	lft_end(t);
}

static void raw_the_sink_refuses_at_its_declared_size_is_refused_before_it_is_developed(dd_test* t)
{
	const char* const name = "05_PGTM2_unsigned8.dng";
	dd_view_u8 file;
	lfp_sink sink;
	raw_load load;

	lft_begin(t);
	if (!lft_fixture(t, name, &file))
	{
		lft_end(t);
		return;
	}
	raw_sink_init(&sink, t);
	sink.refuse_declared = true;
	load_bytes(t, file, name, &sink, false, false, &load);
	DD_EXPECT_STATUS(t, DD_REFUSED, load.status);
	DD_EXPECT_EQ_U64(t, 1, sink.accepts);
	DD_EXPECT_EQ_U64(t, 0, sink.calls);
	DD_EXPECT(t, sink.declared.source_width > 0 && sink.declared.source_height > 0);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void raw_not_loaded_when_libraw_cannot_open_it_nor_when_cut_short(dd_test* t)
{
	dd_view_u8 whole;
	lfp_sink sink;
	raw_load load;

	lft_begin(t);
	raw_sink_init(&sink, t);
	load_bytes(t, lft_str("This is not a raw file, whatever its name says."), "not-raw.dng", &sink, true, false, &load);
	DD_EXPECT(t, load.status != DD_OK);
	DD_EXPECT(t, load.error.text[0] != '\0');
	DD_EXPECT_EQ_U64(t, 0, sink.calls);
	lfp_sink_free(&sink);

	if (lft_fixture(t, "05_PGTM2_unsigned8.dng", &whole))
	{
		raw_sink_init(&sink, t);
		load_bytes(t, lft_cut(whole, whole.len / 3), "cut.dng", &sink, false, false, &load);
		DD_EXPECT(t, load.status != DD_OK);
		lfp_sink_free(&sink);
	}
	lft_end(t);
}

static void raw_not_loaded_whose_reader_fails_part_way_as_it_is_not_loaded_cut_short_there(dd_test* t)
{
	static const char* const names[4] = {"05_PGTM2_unsigned8.dng", "06_PGTM2_unsigned16.dng",
	                                     "12_ImageStats_WeightedAverage.dng", "01_jxl_linear_raw_integer.dng"};
	size_t k;

	lft_begin(t);
	for (k = 0; k < 4; ++k)
	{
		dd_view_u8 whole;
		uint64_t fails_from;
		lft_failing_file failing;
		lfp_sink cut_sink;
		lfp_sink dropped_sink;
		raw_load cut;
		raw_load dropped;

		if (!lft_fixture(t, names[k], &whole))
		{
			break;
		}
		fails_from = (uint64_t)whole.len * 3 / 5;

		raw_sink_init(&cut_sink, t);
		load_bytes(t, lft_cut(whole, (size_t)fails_from), names[k], &cut_sink, false, false, &cut);
		DD_EXPECT(t, cut.status != DD_OK);
		lfp_sink_free(&cut_sink);

		/* The reader says it holds the whole file, but supplies only its start, as a share that drops does. */
		lft_failing_file_init(&failing, whole, fails_from);
		raw_sink_init(&dropped_sink, t);
		load_from(t, &failing.reader, names[k], &dropped_sink, false, false, &dropped);
		DD_EXPECT_STATUS(t, DD_IO, dropped.status);
		DD_EXPECT_STR(t, "the file could not be read", dd_string_cstr(dropped.error.text));
		lfp_sink_free(&dropped_sink);
	}
	lft_end(t);
}

static void raw_preview_is_shown_turned_as_the_raw_data_is_unless_it_is_the_raw_images_shape_as_shown(dd_test* t)
{
	/* A square raw image says nothing of the preview's shape. */
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_BOTTOM_RIGHT,
	                 lf_raw_preview_orientation(160, 120, DD_ORIENTATION_BOTTOM_RIGHT, 4000, 4000,
	                                            DD_ORIENTATION_RIGHT_TOP));
	/* A preview stored upright keeps its own orientation, as does one that states the raw data's turn. */
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT,
	                 lf_raw_preview_orientation(120, 160, DD_ORIENTATION_TOP_LEFT, 4000, 3000,
	                                            DD_ORIENTATION_RIGHT_TOP));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_RIGHT_TOP,
	                 lf_raw_preview_orientation(160, 120, DD_ORIENTATION_RIGHT_TOP, 4000, 3000,
	                                            DD_ORIENTATION_RIGHT_TOP));
	/* One stored as the sensor saw it, stating no turn, takes the raw data's; and one stating a turn it does not need
	   takes the raw data's none. */
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_RIGHT_TOP,
	                 lf_raw_preview_orientation(160, 120, DD_ORIENTATION_TOP_LEFT, 4000, 3000,
	                                            DD_ORIENTATION_RIGHT_TOP));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT,
	                 lf_raw_preview_orientation(160, 120, DD_ORIENTATION_LEFT_BOTTOM, 4000, 3000,
	                                            DD_ORIENTATION_TOP_LEFT));
	/* Shapes are compared in tenths: 1.45 is not 3 to 2, but 1.55 is. */
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT,
	                 lf_raw_preview_orientation(145, 100, DD_ORIENTATION_TOP_RIGHT, 3000, 2000,
	                                            DD_ORIENTATION_TOP_LEFT));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_RIGHT,
	                 lf_raw_preview_orientation(155, 100, DD_ORIENTATION_TOP_RIGHT, 3000, 2000,
	                                            DD_ORIENTATION_TOP_LEFT));
	/* A preview of no size takes the raw data's. */
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT,
	                 lf_raw_preview_orientation(0, 100, DD_ORIENTATION_BOTTOM_RIGHT, 3000, 2000,
	                                            DD_ORIENTATION_TOP_LEFT));
}

static const dd_test_case raw_load_cases[] = {
	{"raw_output_integers_truncate_as_libraw_does_at_fractional_brightness_boundaries",
     raw_output_integers_truncate_as_libraw_does_at_fractional_brightness_boundaries},
	{"raw_develops_as_libraws_own_developer_does_below_its_highlights",
     raw_develops_as_libraws_own_developer_does_below_its_highlights},
	{"raw_develops_at_sixteen_bits_for_a_caller_that_takes_them",
     raw_develops_at_sixteen_bits_for_a_caller_that_takes_them},
	{"raw_highlights_roll_off_from_four_fifths_of_white_into_white_at_the_brightest",
     raw_highlights_roll_off_from_four_fifths_of_white_into_white_at_the_brightest},
	{"raw_jpeg_preview_is_taken_as_it_is_rather_than_developed",
     raw_jpeg_preview_is_taken_as_it_is_rather_than_developed},
	{"raw_read_in_blocks_loads_as_it_loads_read_whole", raw_read_in_blocks_loads_as_it_loads_read_whole},
	{"raw_bitmap_preview_is_written_to_the_sink_as_bgrx", raw_bitmap_preview_is_written_to_the_sink_as_bgrx},
	{"raw_the_sink_refuses_at_its_declared_size_is_refused_before_it_is_developed",
     raw_the_sink_refuses_at_its_declared_size_is_refused_before_it_is_developed},
	{"raw_not_loaded_when_libraw_cannot_open_it_nor_when_cut_short",
     raw_not_loaded_when_libraw_cannot_open_it_nor_when_cut_short},
	{"raw_not_loaded_whose_reader_fails_part_way_as_it_is_not_loaded_cut_short_there",
     raw_not_loaded_whose_reader_fails_part_way_as_it_is_not_loaded_cut_short_there},
	{"raw_preview_is_shown_turned_as_the_raw_data_is_unless_it_is_the_raw_images_shape_as_shown",
     raw_preview_is_shown_turned_as_the_raw_data_is_unless_it_is_the_raw_images_shape_as_shown},
};

const dd_test_suite lf_raw_load_suite = {"raw_load", raw_load_cases, sizeof raw_load_cases / sizeof raw_load_cases[0]};
