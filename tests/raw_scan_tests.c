// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Scanning camera raw files: what an index reads, as LibRaw parses it, the date the file's EXIF states, the
// listing an inspector shows, the thumbnail a scan hands back or writes, the rule a GPS position must meet, and
// LibRaw's flip read as an orientation. The files are the DNG SDK's samples, in the --data folder; built with
// LIBFILES_RAW.

#include "lf_test_support.h"

#include "lf_file.h"
#include "libfiles/raw.h"
#include "raw_reference.h"
#include "raw_rules_internal.h"
#include "raw_scan_reference.h"

#include <string.h>

static const lf_raw_scan_result no_scan = {0};

/* Memory a bitmap thumbnail is written to, filled with a byte the writer never writes; the sink's context is this
   object. */
typedef struct thumbnail_sink
{
	lf_image_sink table;
	dd_slice_u8 memory;
	size_t stride;
	uint32_t calls;
	lf_frame_info told;
} thumbnail_sink;

static dd_image_slice thumbnail_allocate(void* ctx, const lf_frame_info* frame)
{
	thumbnail_sink* self = (thumbnail_sink*)ctx;
	dd_image_slice s;

	++self->calls;
	self->told = *frame;
	self->stride = (size_t)4 * frame->width;
	self->memory = lft_dup(lft_fill(self->stride * frame->height, 0xAB));
	memset(&s, 0, sizeof s);
	s.pixels = self->memory.p;
	s.stride = (ptrdiff_t)self->stride;
	s.width = (int32_t)frame->width;
	s.height = (int32_t)frame->height;
	s.format = frame->format;
	return s;
}

static void thumbnail_sink_init(thumbnail_sink* s)
{
	memset(s, 0, sizeof *s);
	s->table.ctx = s;
	s->table.allocate = thumbnail_allocate;
}

/* A raw scan's result, packed into the test's arena; never null. */
static const lf_raw_scan_result* scan_from(dd_test* t, const dd_file_reader* file, const char* name,
                                           lf_scan_intent intent, const lf_image_sink* sink)
{
	dd_pack pack = lft_pack();
	const lf_raw_scan_result* out = NULL;
	return DD_EXPECT_OK(t, lf_scan_raw(file, dd_string_cstr(name), intent, lft_alloc(), lft_scratch(), sink, &pack,
	                                   &out, NULL)) &&
	               out != NULL
	           ? out
	           : &no_scan;
}

static const lf_raw_scan_result* scan_sample(dd_test* t, dd_view_u8 file, const char* name, lf_scan_intent intent,
                                             const lf_image_sink* sink)
{
	return scan_from(t, lft_reader(file), name, intent, sink);
}

static bool begins_with(dd_string s, const char* prefix)
{
	const size_t n = strlen(prefix);
	return s.len >= n && (n == 0 || memcmp(s.p, prefix, n) == 0);
}

static bool ends_with(dd_string s, dd_string suffix)
{
	return s.len >= suffix.len && (suffix.len == 0 || memcmp(s.p + s.len - suffix.len, suffix.p, suffix.len) == 0);
}

static const char* const scanned_samples[2] = {"12_ImageStats_WeightedAverage.dng", "01_jxl_linear_raw_integer.dng"};

/* When each was taken, as its EXIF's DateTimeOriginal and OffsetTimeOriginal state it: "2022:04:12 20:58:05" at
   "+02:00", and "2021:12:15 09:02:56" at "-08:00". */
static const lf_date scanned_dates[2] = {
	{.year = 2022,
     .month = 4,
     .day = 12,
     .hour = 20,
     .minute = 58,
     .second = 5,
     .offset_minutes = 120,
     .has_time = 1,
     .zone = LF_TIME_ZONE_OFFSET},
	{.year = 2021,
     .month = 12,
     .day = 15,
     .hour = 9,
     .minute = 2,
     .second = 56,
     .offset_minutes = -480,
     .has_time = 1,
     .zone = LF_TIME_ZONE_OFFSET},
};

static void expect_date(dd_test* t, const lf_date* expected, const lf_date* actual)
{
	DD_EXPECT_EQ_I64(t, expected->year, actual->year);
	DD_EXPECT_EQ_I64(t, expected->month, actual->month);
	DD_EXPECT_EQ_I64(t, expected->day, actual->day);
	DD_EXPECT_EQ_I64(t, expected->hour, actual->hour);
	DD_EXPECT_EQ_I64(t, expected->minute, actual->minute);
	DD_EXPECT_EQ_I64(t, expected->second, actual->second);
	DD_EXPECT_EQ_I64(t, expected->nanoseconds, actual->nanoseconds);
	DD_EXPECT_EQ_I64(t, expected->offset_minutes, actual->offset_minutes);
	DD_EXPECT_EQ_U64(t, expected->has_time, actual->has_time);
	DD_EXPECT_EQ_U64(t, expected->zone, actual->zone);
}

static void should_scan_a_raw_file_s_size_camera_and_exposure_as_libraw_parses_them_without_developing_it(dd_test* t)
{
	size_t k;

	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		dd_view_u8 file;
		lfrs_parsed expected;
		const lf_raw_scan_result* scan;

		if (!lft_fixture(t, scanned_samples[k], &file))
		{
			break;
		}
		expected = lfrs_parse(file);
		DD_EXPECT(t, expected.read);

		scan = scan_sample(t, file, scanned_samples[k], LF_SCAN_INTENT_INDEX, NULL);
		DD_EXPECT(t, scan->success != 0);
		DD_EXPECT_EQ_U64(t, (uint32_t)expected.width, scan->width);
		DD_EXPECT_EQ_U64(t, (uint32_t)expected.height, scan->height);
		DD_EXPECT(t, scan->width > 0 && scan->height > 0);
		DD_EXPECT_EQ_U64(t, 1, scan->orientation);
		DD_EXPECT_STR(t, expected.make, lft_block_text(&scan->block, scan->camera_make));
		DD_EXPECT_STR(t, expected.model, lft_block_text(&scan->block, scan->camera_model));
		DD_EXPECT_STR(t, expected.cdesc, lft_block_text(&scan->block, scan->pixel_format));
		DD_EXPECT(t, scan->f_number == expected.aperture);
		DD_EXPECT(t, scan->exposure_time == expected.shutter);
		DD_EXPECT(t, scan->focal_length == expected.focal_length);
		DD_EXPECT_EQ_U64(t, expected.xmp_length, dd_block_bytes(&scan->block, scan->xmp).len);
		/* An index asks for no listing, and with no sink, no thumbnail. */
		DD_EXPECT_EQ_U64(t, 0, lf_raw_scan_listing(scan).len);
		DD_EXPECT(t, dd_block_bytes(&scan->block, scan->thumbnail_jpeg).len == 0 && scan->thumbnail_written == 0);

		/* The date is the one the file's EXIF states, at the offset it states. */
		DD_EXPECT(t, scan->has_created != 0);
		expect_date(t, &scanned_dates[k], &scan->created);
	}
	lft_end(t);
}

static void should_date_a_raw_file_by_its_exif_original_time_and_fraction_not_when_it_was_saved(dd_test* t)
{
	dd_view_u8 file;

	lft_begin(t);
	/* DateTimeOriginal "2021:12:15 08:48:47", SubSecTimeOriginal "1" - a tenth of a second - and OffsetTimeOriginal
	   "-08:00". */
	if (lft_fixture(t, "02_jxl_linear_raw_float.dng", &file))
	{
		const lf_date taken = {.year = 2021,
		                       .month = 12,
		                       .day = 15,
		                       .hour = 8,
		                       .minute = 48,
		                       .second = 47,
		                       .nanoseconds = 100000000,
		                       .offset_minutes = -480,
		                       .has_time = 1,
		                       .zone = LF_TIME_ZONE_OFFSET};
		const lf_raw_scan_result* scan = scan_sample(t, file, "02_jxl_linear_raw_float.dng", LF_SCAN_INTENT_INDEX,
		                                             NULL);
		DD_EXPECT(t, scan->success != 0 && scan->has_created != 0);
		expect_date(t, &taken, &scan->created);
	}
	/* IFD0's DateTime and the EXIF's OffsetTime alone: when the file was saved, which LibRaw's own timestamp falls back
	   to, is not when the picture was taken. */
	if (lft_fixture(t, "05_PGTM2_unsigned8.dng", &file))
	{
		const lf_raw_scan_result* scan = scan_sample(t, file, "05_PGTM2_unsigned8.dng", LF_SCAN_INTENT_INDEX, NULL);
		DD_EXPECT(t, scan->success != 0);
		DD_EXPECT_EQ_U64(t, 0, scan->has_created);
		DD_EXPECT(t, !lf_date_valid(&scan->created));
	}
	lft_end(t);
}

static void should_list_what_libraw_parsed_by_section_each_named_with_what_it_holds_the_empty_ones_left_out(dd_test* t)
{
	dd_view_u8 file;
	const lf_raw_scan_result* scan;
	lf_structure_row_list rows;
	uint32_t sections = 0;
	size_t i;

	lft_begin(t);
	if (lft_fixture(t, "12_ImageStats_WeightedAverage.dng", &file))
	{
		scan = scan_sample(t, file, "12_ImageStats_WeightedAverage.dng", LF_SCAN_INTENT_INSPECT, NULL);
		rows = lf_raw_scan_listing(scan);
		DD_EXPECT(t, scan->success != 0);
		DD_EXPECT(t, rows.len > 10);
		DD_EXPECT(t, rows.len > 0 && rows.p[0].container != 0);
		DD_EXPECT(t, rows.len > 0 && begins_with(lft_block_text(&scan->block, rows.p[0].key), "Identification ("));

		for (i = 0; i < rows.len; ++i)
		{
			const lf_structure_row* row = &rows.p[i];
			if (row->container != 0)
			{
				size_t count = 0;
				++sections;
				while (i + 1 + count < rows.len && rows.p[i + 1 + count].container == 0)
				{
					++count;
				}
				DD_EXPECT_EQ_I64(t, 0, row->depth);
				DD_EXPECT(t, begins_with(lft_block_text(&scan->block, row->id), "raw."));
				DD_EXPECT_EQ_U64(t, 0, lft_block_text(&scan->block, row->value).len);
				DD_EXPECT(t, count > 0 && ends_with(lft_block_text(&scan->block, row->key),
				                                    lft_concat(3, dd_string_cstr(" ("), lft_u64_text(count),
				                                               dd_string_cstr(")"))));
			}
			else
			{
				DD_EXPECT_EQ_I64(t, 1, row->depth);
				DD_EXPECT(t, lft_block_text(&scan->block, row->key).len != 0 &&
				                 lft_block_text(&scan->block, row->value).len != 0);
			}
		}
		DD_EXPECT(t, sections > 3);
	}
	lft_end(t);
}

static void should_hand_back_a_raw_file_s_jpeg_thumbnail_and_write_a_bitmap_one_to_the_sink_turned(dd_test* t)
{
	dd_view_u8 preview_file;
	dd_view_u8 bitmap_file;
	thumbnail_sink jpeg_sink;
	thumbnail_sink bitmap_sink;
	lfr_image expected;
	const lf_raw_scan_result* jpeg;
	const lf_raw_scan_result* bitmap;

	lft_begin(t);
	if (lft_fixture(t, "04_PGTM2_per_profile.dng", &preview_file) &&
	    lft_fixture(t, "01_jxl_linear_raw_integer.dng", &bitmap_file))
	{
		dd_view_u8 jpeg_bytes;

		thumbnail_sink_init(&jpeg_sink);
		jpeg = scan_sample(t, preview_file, "04_PGTM2_per_profile.dng", LF_SCAN_INTENT_INDEX, &jpeg_sink.table);
		jpeg_bytes = dd_block_bytes(&jpeg->block, jpeg->thumbnail_jpeg);
		DD_EXPECT(t, jpeg_bytes.len > 16 && jpeg_bytes.p[0] == 0xFF && jpeg_bytes.p[1] == 0xD8);
		DD_EXPECT_EQ_U64(t, 0, jpeg_sink.calls);
		DD_EXPECT_EQ_U64(t, jpeg->width, jpeg->image_width);
		DD_EXPECT_EQ_U64(t, jpeg->height, jpeg->image_height);
		DD_EXPECT_EQ_U64(t, 1, jpeg->image_orientation);

		memset(&expected, 0, sizeof expected);
		expected.alloc = t->alloc;
		if (DD_EXPECT(t, lfr_bitmap_thumbnail(bitmap_file, t->alloc, &expected) && expected.colors == 3))
		{
			const size_t pixels = (size_t)expected.width * (size_t)expected.height;
			bool same = expected.rgb != NULL;
			size_t i;

			thumbnail_sink_init(&bitmap_sink);
			bitmap = scan_sample(t, bitmap_file, "01_jxl_linear_raw_integer.dng", LF_SCAN_INTENT_INDEX,
			                     &bitmap_sink.table);
			DD_EXPECT(t, dd_block_bytes(&bitmap->block, bitmap->thumbnail_jpeg).len == 0 &&
			                 bitmap->thumbnail_written != 0);
			DD_EXPECT_EQ_U64(t, 1, bitmap_sink.calls);
			DD_EXPECT_EQ_I64(t, expected.width, (int64_t)bitmap_sink.told.width);
			DD_EXPECT_EQ_I64(t, expected.height, (int64_t)bitmap_sink.told.height);
			DD_EXPECT_EQ_U64(t,
			                 (uint32_t)lf_raw_preview_orientation((uint32_t)expected.width, (uint32_t)expected.height,
			                                                      DD_ORIENTATION_TOP_LEFT, bitmap->width,
			                                                      bitmap->height,
			                                                      dd_orientation_from_u32(bitmap->orientation)),
			                 (uint32_t)bitmap_sink.told.orientation);

			same = same && bitmap_sink.memory.len >= pixels * 4 && expected.size >= pixels * 3;
			for (i = 0; same && i < pixels; ++i)
			{
				const uint8_t* got = bitmap_sink.memory.p + i * 4;
				const uint8_t* want = expected.rgb + i * 3;
				same = got[0] == want[2] && got[1] == want[1] && got[2] == want[0] && got[3] == 0;
			}
			DD_EXPECT(t, same);
		}
		lfr_image_free(&expected);
	}
	lft_end(t);
}

static void should_not_scan_what_libraw_cannot_open(dd_test* t)
{
	thumbnail_sink sink;
	const lf_raw_scan_result* scan;

	lft_begin(t);
	thumbnail_sink_init(&sink);
	scan = scan_sample(t, lft_str("This is not a raw file, whatever its name says."), "not-raw.dng",
	                   LF_SCAN_INTENT_INSPECT, &sink.table);
	DD_EXPECT(t, scan->success == 0);
	DD_EXPECT(t, lf_raw_scan_listing(scan).len == 0 && scan->width == 0);
	DD_EXPECT(t, dd_block_bytes(&scan->block, scan->thumbnail_jpeg).len == 0 && scan->thumbnail_written == 0);
	DD_EXPECT_EQ_U64(t, 0, sink.calls);
	scan = scan_sample(t, lft_str("FOVb\001\000\002\000"), "truncated.x3f", LF_SCAN_INTENT_INDEX, &sink.table);
	DD_EXPECT(t, !scan->success && !scan->thumbnail_written && sink.calls == 0);
	lft_end(t);
}

/* Diffractor's SRC-022: a coordinate of zero is a position when the other has a fix. */
static void should_take_a_gps_position_libraw_parsed_only_in_range_on_the_equator_and_the_meridian_too(dd_test* t)
{
	static const float dms[3] = {51.0f, 28.0f, 40.0f};

	DD_EXPECT(t, lf_raw_gps_fix(true, 0.0, 37.0667));
	DD_EXPECT(t, lf_raw_gps_fix(true, 51.4778, 0.0));
	DD_EXPECT(t, lf_raw_gps_fix(true, 0.0, -37.0667));
	DD_EXPECT(t, lf_raw_gps_fix(true, -51.4778, 0.0));

	DD_EXPECT(t, !lf_raw_gps_fix(false, 0.0, 37.0667));
	DD_EXPECT(t, !lf_raw_gps_fix(true, 0.0, 0.0));
	DD_EXPECT(t, !lf_raw_gps_fix(true, 91.0, 10.0));
	DD_EXPECT(t, !lf_raw_gps_fix(true, 10.0, 180.0));

	DD_EXPECT(t, lf_raw_gps_degrees(dms) == 51.0 + 28.0 / 60.0 + 40.0 / 3600.0);
}

static void should_take_libraw_s_gps_position_with_south_and_west_negative_where_it_has_a_fix(dd_test* t)
{
	static const float latitude[3] = {51.0f, 28.0f, 40.0f};
	static const float longitude[3] = {0.0f, 0.0f, 5.0f};
	lf_gps_position position;

	memset(&position, 0, sizeof position);
	DD_EXPECT(t, lfrs_gps_position(true, latitude, longitude, 'N', 'W', &position));
	DD_EXPECT(t, position.latitude == 51.0 + 28.0 / 60.0 + 40.0 / 3600.0);
	DD_EXPECT(t, position.longitude == -(5.0 / 3600.0));

	DD_EXPECT(t, lfrs_gps_position(true, latitude, longitude, 'S', 'E', &position));
	DD_EXPECT(t, position.latitude == -(51.0 + 28.0 / 60.0 + 40.0 / 3600.0));
	DD_EXPECT(t, position.longitude == 5.0 / 3600.0);

	DD_EXPECT(t, !lfrs_gps_position(false, latitude, longitude, 'S', 'E', &position));
}

static void should_take_libraw_s_flip_as_the_orientation_it_describes_numbered_as_exif_numbers_them(dd_test* t)
{
	static const uint32_t expected[8] = {1, 2, 4, 3, 5, 8, 6, 7};
	int32_t flip;

	for (flip = 0; flip < 8; ++flip)
	{
		DD_EXPECT_EQ_U64(t, expected[flip], (uint32_t)lf_raw_orientation_of_flip(flip));
	}
	DD_EXPECT_EQ_U64(t, 1, (uint32_t)lf_raw_orientation_of_flip(8));
	DD_EXPECT_EQ_U64(t, 1, (uint32_t)lf_raw_orientation_of_flip(-1));
}

/* A row as key=value, for comparing two listings. */
static dd_string row_text(const lf_raw_scan_result* scan, const lf_structure_row* row)
{
	return lft_concat(3, lft_block_text(&scan->block, row->key), dd_string_cstr("="),
	                  lft_block_text(&scan->block, row->value));
}

static void should_scan_a_raw_file_read_through_a_reader_as_it_scans_the_file_by_its_path(dd_test* t)
{
	static const char* const names[3] = {"12_ImageStats_WeightedAverage.dng", "01_jxl_linear_raw_integer.dng",
	                                     "04_PGTM2_per_profile.dng"};
	size_t k;

	lft_begin(t);
	for (k = 0; k < 3; ++k)
	{
		dd_view_u8 file;
		thumbnail_sink by_path_sink;
		thumbnail_sink by_reader_sink;
		lft_file whole;
		lft_counting_file counted;
		const lf_raw_scan_result* by_path;
		const lf_raw_scan_result* by_reader;
		const lf_raw_scan_result* through_stream;
		lf_structure_row_list reader_rows;
		lf_structure_row_list path_rows;
		size_t i;

		if (!lft_fixture(t, names[k], &file))
		{
			break;
		}
		DD_EXPECT(t, file.len > 1024);

		/* The same bytes through two readers: the toolkit's and a view file's of its own. */
		thumbnail_sink_init(&by_path_sink);
		thumbnail_sink_init(&by_reader_sink);
		by_path = scan_sample(t, file, names[k], LF_SCAN_INTENT_INSPECT, &by_path_sink.table);
		lft_file_init(&whole, file);
		by_reader = scan_from(t, &whole.reader, names[k], LF_SCAN_INTENT_INSPECT, &by_reader_sink.table);

		DD_EXPECT(t, by_path->success != 0 && by_reader->success != 0);
		DD_EXPECT_EQ_U64(t, by_path->width, by_reader->width);
		DD_EXPECT_EQ_U64(t, by_path->height, by_reader->height);
		DD_EXPECT_EQ_U64(t, by_path->orientation, by_reader->orientation);
		DD_EXPECT_BYTES(t, dd_block_bytes(&by_path->block, by_path->xmp),
		                dd_block_bytes(&by_reader->block, by_reader->xmp));
		DD_EXPECT_EQ_U64(t, by_path->has_created, by_reader->has_created);
		DD_EXPECT_BYTES(t, dd_block_bytes(&by_path->block, by_path->pixel_format),
		                dd_block_bytes(&by_reader->block, by_reader->pixel_format));
		DD_EXPECT_BYTES(t, dd_block_bytes(&by_path->block, by_path->camera_make),
		                dd_block_bytes(&by_reader->block, by_reader->camera_make));
		DD_EXPECT_BYTES(t, dd_block_bytes(&by_path->block, by_path->camera_model),
		                dd_block_bytes(&by_reader->block, by_reader->camera_model));
		DD_EXPECT_EQ_I64(t, by_path->iso_speed, by_reader->iso_speed);
		DD_EXPECT(t, by_reader->exposure_time == by_path->exposure_time && by_reader->f_number == by_path->f_number);

		reader_rows = lf_raw_scan_listing(by_reader);
		path_rows = lf_raw_scan_listing(by_path);
		DD_EXPECT_EQ_U64(t, path_rows.len, reader_rows.len);
		DD_EXPECT_BYTES(t, dd_block_bytes(&by_path->block, by_path->thumbnail_jpeg),
		                dd_block_bytes(&by_reader->block, by_reader->thumbnail_jpeg));
		DD_EXPECT_BYTES(t, lft_view(by_path_sink.memory), lft_view(by_reader_sink.memory));
		for (i = 0; i < reader_rows.len && i < path_rows.len; ++i)
		{
			DD_EXPECT_BYTES(t, dd_string_bytes(row_text(by_path, &path_rows.p[i])),
			                dd_string_bytes(row_text(by_reader, &reader_rows.p[i])));
		}

		/* Over a stream, LibRaw's reads go through the reader's window: a read of the stream for each block they touch,
		   not for each of LibRaw's own. */
		lft_counting_file_init(&counted, file);
		through_stream = scan_from(t, &counted.reader, names[k], LF_SCAN_INTENT_INDEX, NULL);
		DD_EXPECT(t, through_stream->success != 0 && through_stream->width == by_path->width);
		DD_EXPECT(t, counted.reads <= file.len / LF_FILE_BLOCK_SIZE + 8);
	}

	/* A file cut short scans as nothing, and so does one whose reader fails: neither faults. */
	{
		dd_view_u8 file;
		if (lft_fixture(t, "12_ImageStats_WeightedAverage.dng", &file))
		{
			lft_failing_file failing;
			const lf_raw_scan_result* short_scan = scan_sample(t, lft_cut(file, 512),
			                                                   "12_ImageStats_WeightedAverage.dng",
			                                                   LF_SCAN_INTENT_INDEX, NULL);
			const lf_raw_scan_result* through_failure;

			DD_EXPECT(t, short_scan->success == 0);
			lft_failing_file_init(&failing, file, 512);
			through_failure = scan_from(t, &failing.reader, "12_ImageStats_WeightedAverage.dng", LF_SCAN_INTENT_INSPECT,
			                            NULL);
			DD_EXPECT(t, through_failure->success == 0 && through_failure->width == 0 &&
			                 lf_raw_scan_listing(through_failure).len == 0);
			through_failure = scan_from(t, &failing.reader, "12_ImageStats_WeightedAverage.dng", LF_SCAN_INTENT_INDEX,
			                            NULL);
			DD_EXPECT(t, through_failure->success == 0 && through_failure->width == 0);
			const lf_raw_scan_result* retry = scan_sample(t, file, "12_ImageStats_WeightedAverage.dng",
			                                              LF_SCAN_INTENT_INDEX, NULL);
			DD_EXPECT(t, retry->success != 0 && retry->width != 0);
		}
	}
	lft_end(t);
}

static const dd_test_case raw_scan_cases[] = {
	{"should_scan_a_raw_file_s_size_camera_and_exposure_as_libraw_parses_them_without_developing_it",
     should_scan_a_raw_file_s_size_camera_and_exposure_as_libraw_parses_them_without_developing_it},
	{"should_date_a_raw_file_by_its_exif_original_time_and_fraction_not_when_it_was_saved",
     should_date_a_raw_file_by_its_exif_original_time_and_fraction_not_when_it_was_saved},
	{"should_list_what_libraw_parsed_by_section_each_named_with_what_it_holds_the_empty_ones_left_out",
     should_list_what_libraw_parsed_by_section_each_named_with_what_it_holds_the_empty_ones_left_out},
	{"should_hand_back_a_raw_file_s_jpeg_thumbnail_and_write_a_bitmap_one_to_the_sink_turned",
     should_hand_back_a_raw_file_s_jpeg_thumbnail_and_write_a_bitmap_one_to_the_sink_turned},
	{"should_not_scan_what_libraw_cannot_open", should_not_scan_what_libraw_cannot_open},
	{"should_take_a_gps_position_libraw_parsed_only_in_range_on_the_equator_and_the_meridian_too",
     should_take_a_gps_position_libraw_parsed_only_in_range_on_the_equator_and_the_meridian_too},
	{"should_take_libraw_s_gps_position_with_south_and_west_negative_where_it_has_a_fix",
     should_take_libraw_s_gps_position_with_south_and_west_negative_where_it_has_a_fix},
	{"should_take_libraw_s_flip_as_the_orientation_it_describes_numbered_as_exif_numbers_them",
     should_take_libraw_s_flip_as_the_orientation_it_describes_numbered_as_exif_numbers_them},
	{"should_scan_a_raw_file_read_through_a_reader_as_it_scans_the_file_by_its_path",
     should_scan_a_raw_file_read_through_a_reader_as_it_scans_the_file_by_its_path},
};

const dd_test_suite lf_raw_scan_suite = {"raw_scan", raw_scan_cases, sizeof raw_scan_cases / sizeof raw_scan_cases[0]};
