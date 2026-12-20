// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The camera raw rules that need no LibRaw - the highlight roll-off, LibRaw's flip and GPS conventions, the
// bounded conversion of its brightness fractions, and the orientation a raw file's preview is shown with. Built in
// every build, LibRaw or not.

#include "raw_rules_internal.h"

#include "libfiles/raw.h"

#include <math.h>

int32_t lf_raw_output_integer(const float value)
{
	double d;

	if (!isnormal(value))
	{
		return 0;
	}
	d = (double)value;
	if (d < (double)INT32_MIN)
	{
		d = (double)INT32_MIN;
	}
	if (d > (double)INT32_MAX)
	{
		d = (double)INT32_MAX;
	}
	return (int32_t)d;
}

double lf_raw_highlight_rolloff(const double x, const double x_max)
{
	const double knee = 0.8;
	double u;
	double brightest;
	double a;

	if (x <= knee)
	{
		return x < 0.0 ? 0.0 : x;
	}
	if (x_max <= 1.0)
	{
		return 1.0 < x ? 1.0 : x;
	}
	if (x >= x_max)
	{
		return 1.0;
	}

	/* In the shoulder's own units u = (x - knee) / (1 - knee): f(u) = u / (1 + au) leaves the knee with slope 1 and
	   reaches 1 at the brightest, U, when a = (U - 1) / U. */
	u = (x - knee) / (1.0 - knee);
	brightest = (x_max - knee) / (1.0 - knee);
	a = (brightest - 1.0) / brightest;
	return knee + (1.0 - knee) * u / (1.0 + a * u);
}

dd_orientation lf_raw_orientation_of_flip(const int32_t flip)
{
	static const dd_orientation orientations[8] = {
		DD_ORIENTATION_TOP_LEFT, DD_ORIENTATION_TOP_RIGHT,   DD_ORIENTATION_BOTTOM_LEFT, DD_ORIENTATION_BOTTOM_RIGHT,
		DD_ORIENTATION_LEFT_TOP, DD_ORIENTATION_LEFT_BOTTOM, DD_ORIENTATION_RIGHT_TOP,   DD_ORIENTATION_RIGHT_BOTTOM,
	};
	return flip >= 0 && flip < 8 ? orientations[flip] : DD_ORIENTATION_TOP_LEFT;
}

double lf_raw_gps_degrees(const float dms[3])
{
	return (double)dms[0] + (double)dms[1] / 60.0 + (double)dms[2] / 3600.0;
}

bool lf_raw_gps_fix(const bool parsed, const double latitude, const double longitude)
{
	if (!parsed)
	{
		return false;
	}
	return fabs(latitude) <= 90 && fabs(longitude) < 180 && !(latitude == 0.0 && longitude == 0.0);
}

/* Whether a turn swaps width and height: the orientations 5 to 8. */
static bool flips_xy(const dd_orientation orientation)
{
	return orientation >= DD_ORIENTATION_LEFT_TOP && orientation <= DD_ORIENTATION_LEFT_BOTTOM;
}

/* Width to height in tenths, as shown. */
static uint64_t shape_of(uint64_t cx, uint64_t cy, const dd_orientation orientation)
{
	if (flips_xy(orientation))
	{
		const uint64_t t = cx;
		cx = cy;
		cy = t;
	}
	return cx == 0 || cy == 0 ? 0 : cx * 10 / cy;
}

dd_orientation lf_raw_preview_orientation(const uint32_t preview_width, const uint32_t preview_height,
                                          const dd_orientation preview_orientation, const uint32_t image_width,
                                          const uint32_t image_height, const dd_orientation image_orientation)
{
	if (image_width == image_height)
	{
		return preview_orientation;
	}
	return shape_of(image_width, image_height, image_orientation) !=
	               shape_of(preview_width, preview_height, preview_orientation)
	           ? image_orientation
	           : preview_orientation;
}
