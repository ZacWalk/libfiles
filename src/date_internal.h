// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The rules a date is read and written by, in every form a file keeps one, so a reader and a writer of the
// same field agree: the forms tags write dates in, the strict form an edit gives one in, the counts of seconds
// containers keep, and the text EXIF, IPTC and an AVI's IDIT chunk hold. A date is an lf_date; the result is invalid
// (year 0) for text that is no date.

#ifndef LF_DATE_INTERNAL_H
#define LF_DATE_INTERNAL_H

#include "libfiles/types.h"

#include "lf_base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The forms tags write dates in: "2011", "2011-03", "2011-03-13", ISO 8601 with "T" or a space and an optional zone,
   "2011:03:13 15:13:49" as cameras write it, and AVI's "Sun Mar 13 15:13:49 2011". What a reader of a file takes a date
   from. Defined in media_tags.c. The date is invalid (year 0) for any other text. */
void lf_parse_media_date(dd_string text, lf_date* out);

/* The form an edit gives a date in, as XMP writes dates: "YYYY-MM-DD[Thh:mm[:ss[.s]][Z|+hh:mm|-hh:mm]]". False for any
   other text, so a writer never guesses at what it was given. */
bool lf_parse_xmp_date(dd_string text, lf_date* out);

/* Days from 1970-01-01 to a day of the proleptic Gregorian calendar. */
int64_t lf_days_from_civil(int32_t year, uint32_t month, uint32_t day);

/* Seconds from the start of epoch_year, January 1, to the date, read as UTC unless it states a zone. Negative when the
   date comes first. */
int64_t lf_seconds_since(int32_t epoch_year, const lf_date* d);

/* A count of seconds from 1970 in UTC, as a date. Out of range years give an invalid date. */
void lf_utc_date_from_seconds(int64_t seconds_since_1970, lf_date* out);

/* "YYYY:MM:DD HH:MM:SS", as EXIF keeps a date and time: written into out when out holds it (19 bytes do), returns its
   length. */
size_t lf_exif_date_text(const lf_date* d, dd_slice_u8 out);

#ifdef __cplusplus
}
#endif

#endif
