// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Camera raw's rules, which need no LibRaw - the highlight roll-off, LibRaw's flip, the bounded brightness
// fraction, the GPS fix and the orientation a preview is shown with - and the calls' refusals: a file LibRaw does not
// read, and a build without LibRaw.

#include "lf_test_support.h"

#include "raw_rules_internal.h"

#include "libfiles/raw.h"
#include "libfiles/version.h"

#include <float.h>
#include <math.h>
#include <string.h>

static void highlight_rolloff(dd_test* t)
{
	double previous = 0.0;
	double x;

	/* Below the knee the light is shown as it is; an image with nothing past white is clipped as LibRaw clips it. */
	DD_EXPECT_NEAR(t, 0.5, lf_raw_highlight_rolloff(0.5, 4.0), 1e-12);
	DD_EXPECT_NEAR(t, 0.0, lf_raw_highlight_rolloff(-1.0, 4.0), 1e-12);
	DD_EXPECT_NEAR(t, 0.9, lf_raw_highlight_rolloff(0.9, 1.0), 1e-12);
	DD_EXPECT_NEAR(t, 1.0, lf_raw_highlight_rolloff(1.5, 1.0), 1e-12);
	/* Above it, the shoulder meets the line at the knee and reaches white at the brightest. */
	DD_EXPECT_NEAR(t, 0.8, lf_raw_highlight_rolloff(0.8, 4.0), 1e-12);
	DD_EXPECT_NEAR(t, 1.0, lf_raw_highlight_rolloff(4.0, 4.0), 1e-12);
	DD_EXPECT_NEAR(t, 1.0, lf_raw_highlight_rolloff(9.0, 4.0), 1e-12);
	for (x = 0.8; x <= 4.0; x += 0.05)
	{
		const double shown = lf_raw_highlight_rolloff(x, 4.0);
		DD_EXPECT(t, shown >= previous && shown <= 1.0);
		previous = shown;
	}
}

static void output_integer_bounded(dd_test* t)
{
	DD_EXPECT_EQ_I64(t, 0, lf_raw_output_integer(NAN));
	DD_EXPECT_EQ_I64(t, 0, lf_raw_output_integer(INFINITY));
	DD_EXPECT_EQ_I64(t, 0, lf_raw_output_integer(FLT_MIN / 2.0f));
	DD_EXPECT_EQ_I64(t, 1, lf_raw_output_integer(1.9f));
	DD_EXPECT_EQ_I64(t, -1, lf_raw_output_integer(-1.9f));
	DD_EXPECT_EQ_I64(t, INT32_MAX, lf_raw_output_integer(1e20f));
	DD_EXPECT_EQ_I64(t, INT32_MIN, lf_raw_output_integer(-1e20f));
}

static void flips(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT, lf_raw_orientation_of_flip(0));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_RIGHT, lf_raw_orientation_of_flip(1));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_BOTTOM_LEFT, lf_raw_orientation_of_flip(2));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_BOTTOM_RIGHT, lf_raw_orientation_of_flip(3));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_LEFT_TOP, lf_raw_orientation_of_flip(4));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_LEFT_BOTTOM, lf_raw_orientation_of_flip(5));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_RIGHT_TOP, lf_raw_orientation_of_flip(6));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_RIGHT_BOTTOM, lf_raw_orientation_of_flip(7));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT, lf_raw_orientation_of_flip(8));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT, lf_raw_orientation_of_flip(-1));
}

static void preview_orientation(dd_test* t)
{
	/* A square image says nothing of shape: the preview's own turn. */
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_RIGHT_TOP,
	                 lf_raw_preview_orientation(160, 120, DD_ORIENTATION_RIGHT_TOP, 100, 100, DD_ORIENTATION_TOP_LEFT));
	/* A preview turned to the raw image's shape keeps its own. */
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT,
	                 lf_raw_preview_orientation(160, 120, DD_ORIENTATION_TOP_LEFT, 6000, 4500,
	                                            DD_ORIENTATION_TOP_LEFT));
	/* A preview whose turn does not give the raw image's shape takes the raw data's. */
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_RIGHT_TOP,
	                 lf_raw_preview_orientation(160, 120, DD_ORIENTATION_TOP_LEFT, 6000, 4500,
	                                            DD_ORIENTATION_RIGHT_TOP));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT,
	                 lf_raw_preview_orientation(0, 0, DD_ORIENTATION_TOP_LEFT, 6000, 4500, DD_ORIENTATION_TOP_LEFT));
}

static void gps_fix(dd_test* t)
{
	const float dms[3] = {51.0f, 30.0f, 36.0f};

	DD_EXPECT_NEAR(t, 51.51, lf_raw_gps_degrees(dms), 1e-9);
	DD_EXPECT(t, lf_raw_gps_fix(true, 51.5, -0.1));
	DD_EXPECT(t, lf_raw_gps_fix(true, 0.0, 12.0));
	DD_EXPECT(t, !lf_raw_gps_fix(true, 0.0, 0.0));
	DD_EXPECT(t, !lf_raw_gps_fix(false, 51.5, -0.1));
	DD_EXPECT(t, !lf_raw_gps_fix(true, 91.0, 0.0));
	DD_EXPECT(t, !lf_raw_gps_fix(true, 10.0, 180.0));
}

/* A sink that takes nothing: a raw load that reaches it is a test failure. */
static dd_image_slice refuse_all(void* ctx, const lf_frame_info* frame)
{
	dd_image_slice none;
	(void)ctx;
	(void)frame;
	memset(&none, 0, sizeof none);
	return none;
}

static void not_raw_refused(dd_test* t)
{
	static const uint8_t junk[64] = {'n', 'o', 't', ' ', 'a', ' ', 'r', 'a', 'w', ' ', 'f', 'i', 'l', 'e'};
	lft_file file;
	lf_image_sink sink;
	lf_raw_load_outcome outcome;
	const lf_raw_scan_result* scanned = NULL;
	dd_pack pack;
	dd_error error;
	dd_status status;

	lft_file_init(&file, dd_view_u8_make(junk, sizeof junk));
	memset(&sink, 0, sizeof sink);
	sink.allocate = refuse_all;
	memset(&error, 0, sizeof error);

	/* Neither a sink nor a preview writer: nothing could take the image. */
	DD_EXPECT_STATUS(t, LF_HAS_RAW != 0 ? DD_INVALID_ARGUMENT : DD_UNSUPPORTED,
	                 lf_load_raw(&file.reader, (dd_string)DD_STR("junk.cr2"), false, false, t->alloc, NULL, NULL, NULL,
	                             &outcome, &error));
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED,
	                 lf_load_raw(&file.reader, (dd_string)DD_STR("junk.cr2"), false, false, t->alloc, NULL, &sink, NULL,
	                             &outcome, &error));
	DD_EXPECT(t, !outcome.preview);

	pack = dd_pack_alloc(t->alloc);
	status = lf_scan_raw(&file.reader, (dd_string)DD_STR("junk.cr2"), LF_SCAN_INTENT_INSPECT, t->alloc, NULL, NULL,
	                     &pack, &scanned, &error);
	if (LF_HAS_RAW == 0)
	{
		DD_EXPECT_STATUS(t, DD_UNSUPPORTED, status);
	}
	else if (DD_EXPECT_OK(t, status))
	{
		/* A file LibRaw cannot read is a scan that says so, not a failure. */
		DD_EXPECT_EQ_U64(t, 0, scanned->success);
		DD_EXPECT_EQ_U64(t, 0, lf_raw_scan_listing(scanned).len);
		if (pack.allocated)
		{
			dd_block_free(&scanned->block, t->alloc);
		}
	}
}

static const dd_test_case raw_cases[] = {
	{"highlight_rolloff", highlight_rolloff},
	{"output_integer_bounded", output_integer_bounded},
	{"flips", flips},
	{"preview_orientation", preview_orientation},
	{"gps_fix", gps_fix},
	{"not_raw_refused", not_raw_refused},
};

const dd_test_suite lf_raw_suite = {"raw", raw_cases, sizeof raw_cases / sizeof raw_cases[0]};
