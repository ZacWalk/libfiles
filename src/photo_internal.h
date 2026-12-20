// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The rules the values in a photo's EXIF, IPTC and XMP are read by - dates and their zones and fractions,
// numbers, rationals and coordinates - which stay fixed, since a library of photos files them by what these rules
// give. Each reads text as the C library's sscanf does, by glibc's rules, and a date as Windows' calendar takes it.

#ifndef LF_PHOTO_INTERNAL_H
#define LF_PHOTO_INTERNAL_H

#include "lf_base.h"
#include "libfiles/types.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A date as a camera or an editor writes one: "2006:01:14 15:51:31", "2006-01-14 15:51:31", "2006-01-14T15:51:31.25",
   "20060114T155131", "20060114155131", "2006-01-14", "2006-jan-14", and the "THU OCT 26 16:46:04 2006" some cameras
   write. The seconds are read as a real number and rounded down unless within a tenth of the next. A zone the text goes
   on to state is not read: lf_photo_read_zone reads it. False for a day the calendar does not hold, or for one before
   1800 or on the first of January 1970 or 1904 - a clock never set. A month or a day of 0 is kept as none, and checked
   as January or the first. */
bool lf_photo_parse_date(dd_string text, lf_date* out);

/* The zone the end of a date's text states, onto the date: "+02:00", as EXIF's OffsetTime tags hold it whole and an XMP
   date ends; or "Z", ending a date of more than ten characters. Trailing NULs and spaces are ignored. An offset past 14
   hours, or of 60 minutes or more, states none. */
void lf_photo_read_zone(dd_string text, lf_date* d);

/* EXIF's SubSecTime: digits after an implied point, as nanoseconds - "5" is half a second. Read to the first character
   that is not a digit, and to seven digits; 0 for none. */
int32_t lf_photo_sub_second_nanoseconds(dd_string digits);

/* A date as EXIF keeps one: the text of a DateTime tag, by lf_photo_parse_date, with the fraction of the second its
   SubSecTime tag gives and the zone its OffsetTime tag states, where the file has them (empty where it has not). False
   where the date's text is no date, and out is left as it was. */
bool lf_photo_exif_date(dd_string date, dd_string sub_second, dd_string offset, lf_date* out);

/* The leading integer of the text: a minus sign and digits at its start, and 0 for none or for one an int cannot
   hold. */
int32_t lf_photo_leading_int(dd_string text);

/* Whether the text is a number: digits, with points and commas among them, and nothing else. */
bool lf_photo_is_number(dd_string text);

/* "3", or "3/12" with what it is of, as a track, a disc or an episode is numbered: a number alone read by
   lf_photo_leading_int, else two integers about a slash. 0, 0 for anything else. */
void lf_photo_parse_number_pair(dd_string text, int32_t* first, int32_t* second);

/* A rational as XMP writes one, "33/10", or an integer, as numerator and denominator: false for a denominator of 0, or
   for text that goes on after the rational. */
bool lf_photo_parse_rational(dd_string text, uint32_t* numerator, uint32_t* denominator);

/* Rounded half away from zero; INT32_MIN for a value past what an int holds, and 0 for one that is not a normal
   number. */
int32_t lf_photo_round_to_int(double value);

/* A coordinate as XMP writes one, "DDD,MM,SSk" or "DDD,MM.mmk", in signed decimal degrees: read about white space, with
   a reference letter of either case, and false for a minute or second of 60 or more, or for a latitude past 90 degrees
   or a longitude of 180 or more. */
bool lf_photo_parse_coordinate(dd_string text, bool latitude, double* out);

/* A real number, all of the text: an optional minus sign, digits with at most one point, and an optional exponent.
   False for a plus sign, for a value past a double's range, and for anything else. */
bool lf_photo_parse_real(dd_string text, double* out);

#ifdef __cplusplus
}
#endif

#endif
