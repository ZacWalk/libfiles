// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: XMP's GPS coordinate text, read into the rationals EXIF keeps and the degrees a position is read in.

#include "gps_internal.h"

#include <string.h>

/* One component of a coordinate as a rational: the whole part with its fraction's digits (at most six) over a power of
   ten. The integer part is its leading digits, at least one. False for a component that is not a number. */
static bool lf_gps_rational(dd_string s, uint32_t* numerator, uint32_t* denominator)
{
	size_t dot = s.len;
	uint32_t value = 0;
	size_t i;
	size_t fraction_len;
	uint32_t den = 1;

	for (i = 0; i < s.len; ++i)
	{
		if (s.p[i] == '.')
		{
			dot = i;
			break;
		}
	}

	/* The integer part: at least one digit at its start, then whatever digits there are. */
	if (dot == 0 || s.p[0] < '0' || s.p[0] > '9')
	{
		return false;
	}
	for (i = 0; i < dot && s.p[i] >= '0' && s.p[i] <= '9'; ++i)
	{
		const uint32_t digit = (uint32_t)(s.p[i] - '0');
		if (value > (UINT32_MAX - digit) / 10)
		{
			return false;
		}
		value = value * 10 + digit;
	}

	if (dot == s.len)
	{
		*numerator = value;
		*denominator = 1;
		return true;
	}

	fraction_len = s.len - dot - 1;
	if (fraction_len > 6)
	{
		fraction_len = 6;
	}
	for (i = 0; i < fraction_len; ++i)
	{
		const uint8_t c = s.p[dot + 1 + i];
		uint32_t digit;
		if (c < '0' || c > '9')
		{
			return false;
		}
		digit = (uint32_t)(c - '0');
		if (value > (UINT32_MAX - digit) / 10)
		{
			return false;
		}
		value = value * 10 + digit;
		den *= 10;
	}

	*numerator = value;
	*denominator = den;
	return true;
}

bool lf_parse_xmp_gps(dd_string s, lf_gps_parts* out)
{
	size_t parts_count = 0;
	size_t start = 0;
	size_t i;
	char reference;

	if (s.len < 3)
	{
		return false;
	}
	reference = (char)s.p[s.len - 1];
	if (reference != 'N' && reference != 'S' && reference != 'E' && reference != 'W')
	{
		return false;
	}
	s.len -= 1;

	/* Three components at most, separated by commas: two or three are a coordinate. */
	for (i = 0; i <= s.len; ++i)
	{
		if (i == s.len || s.p[i] == ',')
		{
			dd_string part;
			if (parts_count == 3)
			{
				return false;
			}
			part = lf_string_sub(s, start, i - start);
			if (!lf_gps_rational(part, &out->numerator[parts_count], &out->denominator[parts_count]))
			{
				return false;
			}
			++parts_count;
			start = i + 1;
		}
	}
	if (parts_count != 2 && parts_count != 3)
	{
		return false;
	}
	if (parts_count == 2)
	{
		out->numerator[2] = 0;
		out->denominator[2] = 1;
	}
	out->reference = reference;
	return true;
}

double lf_gps_degrees(const lf_gps_parts* parts)
{
	double degrees = 0.0;
	double unit = 1.0;
	size_t i;
	for (i = 0; i < 3; ++i)
	{
		if (parts->denominator[i] != 0)
		{
			degrees += (double)parts->numerator[i] / (double)parts->denominator[i] / unit;
		}
		unit *= 60.0;
	}
	return parts->reference == 'S' || parts->reference == 'W' ? -degrees : degrees;
}
