// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The rule a GPS coordinate is read by in the text XMP writes it as - "DDD,MM,SSk" or "DDD,MM.mmk" - for the
// writer, which keeps it in EXIF as rationals, and for a reader of properties, which takes it in signed decimal
// degrees.

#ifndef LF_GPS_INTERNAL_H
#define LF_GPS_INTERNAL_H

#include "lf_base.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Degrees, minutes and seconds as rationals - the seconds 0/1 when the minutes carry a fraction - and the reference
   letter: N, S, E or W. */
typedef struct lf_gps_parts
{
	uint32_t numerator[3];
	uint32_t denominator[3];
	char reference;
} lf_gps_parts;

/* False for any other text, so a writer never guesses at what it was given. */
bool lf_parse_xmp_gps(dd_string text, lf_gps_parts* out);

/* The coordinate in signed decimal degrees: south and west are negative. */
double lf_gps_degrees(const lf_gps_parts* parts);

#ifdef __cplusplus
}
#endif

#endif
