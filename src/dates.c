// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The date rules readers and writers share: the strict form an edit gives a date in, the calendar
// arithmetic every count of seconds a container keeps is converted by, in both directions, and EXIF's text.
// The lenient parser of the forms tags write is media_tags.c's, beside the helpers it shares with them.

#include "date_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* A fixed number of digits at `at`, read as an int: an optional minus sign, then digits, all of the window. */
static bool parse_number(dd_string s, size_t at, size_t digits, int32_t* out)
{
	const uint8_t* first;
	size_t i = 0;
	bool negative = false;
	int32_t value = 0;

	if (s.len < at + digits)
	{
		return false;
	}
	first = s.p + at;
	if (digits != 0 && first[0] == '-')
	{
		negative = true;
		i = 1;
	}
	if (i >= digits)
	{
		return false;
	}
	for (; i < digits; ++i)
	{
		if (first[i] < '0' || first[i] > '9')
		{
			return false;
		}
		value = value * 10 + (first[i] - '0');
	}
	*out = negative ? -value : value;
	return true;
}

static bool parse_xmp(dd_string s, lf_date* d)
{
	size_t at;
	int32_t zone_hour = 0;
	int32_t zone_minute = 0;

	if (!parse_number(s, 0, 4, &d->year))
	{
		return false;
	}
	if (s.len < 10 || s.p[4] != '-' || s.p[7] != '-')
	{
		return false;
	}
	if (!parse_number(s, 5, 2, &d->month) || !parse_number(s, 8, 2, &d->day))
	{
		return false;
	}
	if (s.len == 10)
	{
		return true;
	}

	if (s.p[10] != 'T' || s.len < 16 || s.p[13] != ':')
	{
		return false;
	}
	if (!parse_number(s, 11, 2, &d->hour) || !parse_number(s, 14, 2, &d->minute))
	{
		return false;
	}
	d->has_time = 1;

	at = 16;
	if (at < s.len && s.p[at] == ':')
	{
		if (!parse_number(s, at + 1, 2, &d->second))
		{
			return false;
		}
		at += 3;
		if (at < s.len && s.p[at] == '.')
		{
			++at;
			while (at < s.len && s.p[at] >= '0' && s.p[at] <= '9')
			{
				++at;
			}
		}
	}

	if (at == s.len)
	{
		return true;
	}

	if (s.p[at] == 'Z')
	{
		d->zone = LF_TIME_ZONE_UTC;
		return at + 1 == s.len;
	}

	if ((s.p[at] != '+' && s.p[at] != '-') || s.len != at + 6 || s.p[at + 3] != ':')
	{
		return false;
	}
	if (!parse_number(s, at + 1, 2, &zone_hour) || !parse_number(s, at + 4, 2, &zone_minute))
	{
		return false;
	}

	d->zone = LF_TIME_ZONE_OFFSET;
	d->offset_minutes = (zone_hour * 60 + zone_minute) * (s.p[at] == '-' ? -1 : 1);
	return true;
}

bool lf_parse_xmp_date(dd_string text, lf_date* out)
{
	lf_date d;
	memset(&d, 0, sizeof d);
	if (!parse_xmp(text, &d))
	{
		memset(out, 0, sizeof *out);
		return false;
	}
	*out = d;
	return true;
}

int64_t lf_days_from_civil(int32_t year, uint32_t month, uint32_t day)
{
	/* Howard Hinnant's days_from_civil. */
	int64_t y = year;
	int64_t era;
	uint32_t yoe;
	uint32_t shifted;
	uint32_t doy;
	uint32_t doe;

	if (month <= 2)
	{
		--y;
	}
	era = (y >= 0 ? y : y - 399) / 400;
	yoe = (uint32_t)(y - era * 400);
	shifted = month > 2 ? month - 3 : month + 9;
	doy = (153 * shifted + 2) / 5 + day - 1;
	doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + (int64_t)doe - 719468;
}

int64_t lf_seconds_since(int32_t epoch_year, const lf_date* d)
{
	const int64_t days = lf_days_from_civil(d->year, (uint32_t)d->month, (uint32_t)d->day) -
	                     lf_days_from_civil(epoch_year, 1, 1);
	int64_t seconds = days * 86400 + (int64_t)d->hour * 3600 + (int64_t)d->minute * 60 + d->second;
	if (lf_date_zoned(d))
	{
		seconds -= (int64_t)d->offset_minutes * 60;
	}
	return seconds;
}

void lf_utc_date_from_seconds(int64_t seconds_since_1970, lf_date* out)
{
	/* Howard Hinnant's civil_from_days, over whole days and the seconds left in the last. */
	const int64_t day = 86400;
	int64_t days = seconds_since_1970 / day;
	int64_t rest = seconds_since_1970 % day;
	int64_t z;
	int64_t era;
	int64_t doe;
	int64_t yoe;
	int64_t doy;
	int64_t mp;
	int64_t dd;
	int64_t m;
	int64_t y;

	memset(out, 0, sizeof *out);
	if (rest < 0)
	{
		rest += day;
		--days;
	}

	z = days + 719468;
	era = (z >= 0 ? z : z - 146096) / 146097;
	doe = z - era * 146097;
	yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	mp = (5 * doy + 2) / 153;
	dd = doy - (153 * mp + 2) / 5 + 1;
	m = mp < 10 ? mp + 3 : mp - 9;
	y = yoe + era * 400 + (m <= 2 ? 1 : 0);

	if (y < 1 || y > 9999)
	{
		return;
	}

	out->year = (int32_t)y;
	out->month = (int32_t)m;
	out->day = (int32_t)dd;
	out->has_time = 1;
	out->hour = (int32_t)(rest / 3600);
	out->minute = (int32_t)(rest / 60 % 60);
	out->second = (int32_t)(rest % 60);
	out->zone = LF_TIME_ZONE_UTC;
}

size_t lf_exif_date_text(const lf_date* d, dd_slice_u8 out)
{
	char text[128];
	int written = snprintf(text, sizeof text,
	                       "%04" PRId32 ":%02" PRId32 ":%02" PRId32 " %02" PRId32 ":%02" PRId32 ":%02" PRId32, d->year,
	                       d->month, d->day, d->hour, d->minute, d->second);
	size_t len;
	LF_CHECK(written > 0 && (size_t)written < sizeof text);
	len = (size_t)written;
	if (len <= out.len)
	{
		memcpy(out.p, text, len);
	}
	return len;
}
