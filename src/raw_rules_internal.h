// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The camera raw rules written in C, which need no LibRaw: the highlight roll-off, LibRaw's flip and GPS
// conventions, and the bounded conversion of its brightness fractions. Defined in raw_rules.c, built whatever codecs
// the build holds, so they are tested in every build.

#ifndef LF_RAW_RULES_INTERNAL_H
#define LF_RAW_RULES_INTERNAL_H

#include "dd.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* LibRaw truncates output brightness fractions; non-normal values remain zero and the conversion is bounded. */
int32_t lf_raw_output_integer(float value);

/* A development's highlights: linear light x, in units of the auto-brightness white, to the light shown, 0 to 1. Below
   four fifths of white it is x, as LibRaw's own developer shows it; above, the light up to the brightest the image
   holds, x_max, rolls off into white along u / (1 + au), which meets the line with its slope and reaches white at x_max
   - where LibRaw's developer clips its top percent. An image with nothing past white is shown as LibRaw shows it. */
double lf_raw_highlight_rolloff(double x, double x_max);

/* LibRaw's flip, 0 to 7, as the orientation it describes; TOP_LEFT for any other. */
dd_orientation lf_raw_orientation_of_flip(int32_t flip);

/* Degrees, minutes and seconds as LibRaw parses them, in decimal degrees. */
double lf_raw_gps_degrees(const float dms[3]);

/* Whether LibRaw parsed a position: a GPS directory, both coordinates in range, and not exactly 0, 0. A coordinate on
   the equator or the meridian is a position. */
bool lf_raw_gps_fix(bool parsed, double latitude, double longitude);

#ifdef __cplusplus
}
#endif

#endif
