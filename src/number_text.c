// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: A double or a float as text: the shortest decimal that reads back as the same value, in fixed or scientific
// notation, whichever is shorter, fixed on a tie. The MP4, FLV and Matroska scanners write their numbers so.

#include "text_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes format_number writes: at most 17 digits, a point, an exponent of three digits and a sign, or a whole
   number of about 25 digits. */
enum
{
	number_text_cap = 64
};

/* Whether the digits, with their exponent, read back as v: as a double, or as a float when single. */
static bool reads_back(const char* digits, int32_t n, int32_t exponent, double v, bool single)
{
	char text[40];

	(void)snprintf(text, sizeof text, "%c.%.*se%+03" PRId32, digits[0], (int)(n - 1), digits + 1, exponent);
	return single ? strtof(text, NULL) == (float)v : strtod(text, NULL) == v;
}

/* The n significant digits nearest to v, a positive finite number, and the exponent of the first. */
static void nearest_digits(double v, int32_t n, char* digits, int32_t* exponent)
{
	char text[40];
	const char* p;
	size_t k = 0;

	(void)snprintf(text, sizeof text, "%.*e", (int)(n - 1), v);
	for (p = text; *p != 'e'; ++p)
	{
		if (*p >= '0' && *p <= '9')
		{
			digits[k++] = *p;
		}
	}
	/* A double's exponent, which a long holds and so does an int32_t. */
	*exponent = (int32_t)strtol(p + 1, NULL, 10);
}

/* Moves the n digits of a positive value one unit in their last place, up or down; returns the exponent after the
   move. */
static int32_t step_digits(char* digits, int32_t n, int32_t exponent, bool up)
{
	int32_t i;

	if (up)
	{
		for (i = n - 1; i >= 0 && digits[i] == '9'; --i)
		{
			digits[i] = '0';
		}
		if (i >= 0)
		{
			++digits[i];
			return exponent;
		}
		/* 99..9 rolls over to 100..0, one exponent up. */
		digits[0] = '1';
		return exponent + 1;
	}

	for (i = n - 1; i >= 0 && digits[i] == '0'; --i)
	{
		digits[i] = '9';
	}
	--digits[i];
	if (digits[0] != '0')
	{
		return exponent;
	}
	/* 10..0 rolls down to 0 9..9: the zero is dropped and the exponent falls. */
	memmove(digits, digits + 1, (size_t)n - 1);
	digits[n - 1] = '0';
	return exponent - 1;
}

/* The neighbour of the nearest n-digit decimal on the far side of v, when it reads back. The nearest is the candidate,
   and the neighbour on its own side is farther from v, so it cannot read back either: only the neighbour across v can.
   That happens where the rounding interval is wider above v than below, which is at a power of two. */
static bool neighbour_reads_back(char* digits, int32_t n, int32_t* exponent, double v, bool single)
{
	char candidate[18];
	uint32_t dir;

	for (dir = 0; dir < 2; ++dir)
	{
		int32_t e;

		memcpy(candidate, digits, (size_t)n);
		e = step_digits(candidate, n, *exponent, dir == 0);
		if (reads_back(candidate, n, e, v, single))
		{
			memcpy(digits, candidate, (size_t)n);
			*exponent = e;
			return true;
		}
	}
	return false;
}

/* The shortest digits that read back as v, a positive finite number: their count and the exponent of the first. */
static int32_t shortest_digits(double v, bool single, char digits[18], int32_t* exponent)
{
	const int32_t limit = single ? 9 : 17;
	int32_t n;

	for (n = 1; n < limit; ++n)
	{
		nearest_digits(v, n, digits, exponent);
		if (reads_back(digits, n, *exponent, v, single) || neighbour_reads_back(digits, n, exponent, v, single))
		{
			return n;
		}
	}
	nearest_digits(v, limit, digits, exponent);
	return limit;
}

/* Writes the text of v into out, which holds number_text_cap bytes: its length. */
static size_t format_number(double v, bool single, char* out)
{
	const bool negative = signbit(v) != 0;
	char digits[18];
	int32_t exponent;
	int32_t n;
	int32_t i;
	size_t len = 0;
	size_t fixed_len;
	size_t sci_len;

	if (isnan(v))
	{
		return (size_t)snprintf(out, number_text_cap, negative ? "-nan" : "nan");
	}
	if (isinf(v))
	{
		return (size_t)snprintf(out, number_text_cap, negative ? "-inf" : "inf");
	}

	n = shortest_digits(fabs(v), single, digits, &exponent);
	while (n > 1 && digits[n - 1] == '0')
	{
		--n;
	}
	if (negative)
	{
		out[len++] = '-';
	}

	sci_len = (size_t)n + (n > 1 ? 1u : 0u) + 2u + ((exponent >= 100 || exponent <= -100) ? 3u : 2u);
	if (exponent >= 0)
	{
		fixed_len = (size_t)exponent + 1u + (n > exponent + 1 ? 1u + (size_t)(n - exponent - 1) : 0u);
	}
	else
	{
		fixed_len = 2u + (size_t)(-exponent - 1) + (size_t)n;
	}

	if (fixed_len <= sci_len)
	{
		if (exponent >= 0)
		{
			/* A whole number is written with every digit of its value, as printf writes it: the shortest digits may not
			   reach them all. */
			if (n <= exponent + 1)
			{
				len += (size_t)snprintf(out + len, number_text_cap - len, "%.0f", fabs(v));
			}
			else
			{
				for (i = 0; i <= exponent; ++i)
				{
					out[len++] = digits[i];
				}
				out[len++] = '.';
				for (i = exponent + 1; i < n; ++i)
				{
					out[len++] = digits[i];
				}
			}
		}
		else
		{
			out[len++] = '0';
			out[len++] = '.';
			for (i = 0; i < -exponent - 1; ++i)
			{
				out[len++] = '0';
			}
			for (i = 0; i < n; ++i)
			{
				out[len++] = digits[i];
			}
		}
	}
	else
	{
		out[len++] = digits[0];
		if (n > 1)
		{
			out[len++] = '.';
			for (i = 1; i < n; ++i)
			{
				out[len++] = digits[i];
			}
		}
		len += (size_t)snprintf(out + len, number_text_cap - len, "e%c%02" PRId32, exponent < 0 ? '-' : '+',
		                        exponent < 0 ? -exponent : exponent);
	}
	return len;
}

dd_string lf_number_text(dd_arena* arena, double v, bool single)
{
	char out[number_text_cap];
	const size_t len = format_number(v, single, out);

	return dd_arena_string(arena, lf_string_make((const uint8_t*)out, len));
}
