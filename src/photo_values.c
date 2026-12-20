// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The rules the values in a photo's EXIF, IPTC and XMP are read by, as photo_internal.h states them.

#include "photo_internal.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest number a scanned item holds. A longer run is cut to this many characters, which only a damaged value
   would reach. */
enum
{
	LF_PHOTO_ITEM_MAX = 512,
	/* The longest coordinate part a decimal conversion reads; a longer one is not a coordinate. */
	LF_PHOTO_DECIMAL_MAX = 128
};

/* Text read as the C library's sscanf reads it - by glibc's rules, which MSVC's break where a 0xFF byte meets a number,
   reading it as the end of the text and swallowing it - for the conversions these values use. White space is the C
   locale's, and the text ends at its length or a NUL. */
typedef struct scanned
{
	const uint8_t* s;
	size_t len;
	size_t at;
} scanned;

static scanned scanned_make(dd_string text)
{
	scanned t;
	size_t n = 0;
	while (n < text.len && text.p[n] != 0)
	{
		++n;
	}
	t.s = text.p;
	t.len = n;
	t.at = 0;
	return t;
}

static int32_t peek(const scanned* t)
{
	return t->at < t->len ? (int32_t)t->s[t->at] : -1;
}

static bool is_space(int32_t c)
{
	return c == ' ' || (c >= '\t' && c <= '\r');
}

static bool is_digit(int32_t c)
{
	return c >= '0' && c <= '9';
}

static bool is_hex_digit(int32_t c)
{
	return is_digit(c) || ((c | 0x20) >= 'a' && (c | 0x20) <= 'f');
}

static int32_t lower_of(int32_t c)
{
	return c >= 'A' && c <= 'Z' ? c | 0x20 : c;
}

static void spaces(scanned* t)
{
	while (is_space(peek(t)))
	{
		++t->at;
	}
}

/* An ordinary character in a format, which white space before it does not match. */
static bool is_char(scanned* t, char c)
{
	if (peek(t) != (uint8_t)c)
	{
		return false;
	}
	++t->at;
	return true;
}

/* %Ns, N one less than the buffer: after white space, 1 to N characters that are not. */
static bool word(scanned* t, char* out, size_t n)
{
	size_t k = 0;
	spaces(t);
	while (k + 1 < n && peek(t) >= 0 && !is_space(peek(t)))
	{
		out[k++] = (char)t->s[t->at++];
	}
	out[k] = 0;
	return k != 0;
}

/* %d, or %Nd for a width (0: none): after white space, a sign and digits within the width. A value a 64-bit long cannot
   hold is held at its limit, then cut to an int, as glibc's strtol and assignment do. */
static bool scanned_integer(scanned* t, int32_t* out, size_t width)
{
	size_t left = width == 0 ? SIZE_MAX : width;
	bool negative = false;
	uint64_t magnitude = 0;
	bool digits = false;
	bool past = false;
	int64_t value;

	spaces(t);
	if (left != 0 && (peek(t) == '+' || peek(t) == '-'))
	{
		negative = peek(t) == '-';
		++t->at;
		--left;
	}

	for (; left != 0 && is_digit(peek(t)); ++t->at, --left)
	{
		const uint64_t d = (uint64_t)(peek(t) - '0');
		if (magnitude > (UINT64_MAX - d) / 10)
		{
			past = true;
		}
		else
		{
			magnitude = magnitude * 10 + d;
		}
		digits = true;
	}

	if (!digits)
	{
		return false;
	}

	if (negative)
	{
		value = past || magnitude > (uint64_t)INT64_MAX + 1 ? INT64_MIN : (int64_t)(0 - magnitude);
	}
	else
	{
		value = past || magnitude > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)magnitude;
	}
	*out = (int32_t)(uint32_t)(uint64_t)value;
	return true;
}

/* %lu: after white space, a sign and digits, as glibc's strtoul reads them into a 64-bit unsigned long - a minus sign
   negating the value there, and a value past what it holds held at its limit - then cut to the 32 bits a rational's
   terms hold. */
static bool scanned_unsigned(scanned* t, uint32_t* out)
{
	bool negative = false;
	uint64_t magnitude = 0;
	bool digits = false;
	bool past = false;
	uint64_t value;

	spaces(t);
	if (peek(t) == '+' || peek(t) == '-')
	{
		negative = peek(t) == '-';
		++t->at;
	}

	for (; is_digit(peek(t)); ++t->at)
	{
		const uint64_t d = (uint64_t)(peek(t) - '0');
		if (magnitude > (UINT64_MAX - d) / 10)
		{
			past = true;
		}
		else
		{
			magnitude = magnitude * 10 + d;
		}
		digits = true;
	}

	if (!digits)
	{
		return false;
	}

	value = past ? UINT64_MAX : negative ? 0 - magnitude : magnitude;
	*out = (uint32_t)value;
	return true;
}

/* A text item the real conversion collects, its characters kept as the text reads them. */
typedef struct item
{
	char text[LF_PHOTO_ITEM_MAX];
	size_t len;
} item;

static void item_add(item* i, char c)
{
	if (i->len + 1 < sizeof i->text)
	{
		i->text[i->len++] = c;
		i->text[i->len] = 0;
	}
}

static bool take_word(scanned* t, const char* word_text, item* i)
{
	const char* w;
	for (w = word_text; *w != 0; ++w)
	{
		if (lower_of(peek(t)) != (uint8_t)*w)
		{
			return false;
		}
		item_add(i, (char)t->s[t->at++]);
	}
	return true;
}

/* What strtod makes of the number an item holds: false when it begins with none. A value past a double's range is
   infinity, and one below its range is zero. */
static bool convert(const item* i, double* out)
{
	char* end = NULL;
	double value;

	errno = 0;
	value = strtod(i->text, &end);
	if (end == i->text)
	{
		return false;
	}
	if (errno == ERANGE && fabs(value) < DBL_MIN)
	{
		value = 0.0;
	}
	*out = value;
	return true;
}

/* %lg: after white space, a sign, then "nan", "inf" or "infinity", or the longest run that a number could go on from -
   digits, a point, an exponent, hexadecimal after 0x - read by strtod. As glibc does, a run strtod reads none of fails,
   and so does a sign or a 0x with nothing after. */
static bool scanned_real(scanned* t, double* out)
{
	item i;
	int32_t c;
	bool signed_item;
	bool hex = false;
	bool got_digit = false;
	bool got_dot = false;
	bool got_e = false;
	char exp_char = 'e';
	size_t sign;

	i.len = 0;
	i.text[0] = 0;

	spaces(t);
	c = peek(t);
	if (c < 0)
	{
		return false;
	}

	signed_item = c == '-' || c == '+';
	if (signed_item)
	{
		item_add(&i, (char)c);
		++t->at;
		c = peek(t);
		if (c < 0)
		{
			return false;
		}
	}

	if (lower_of(c) == 'n')
	{
		return take_word(t, "nan", &i) && convert(&i, out);
	}

	if (lower_of(c) == 'i')
	{
		if (!take_word(t, "inf", &i))
		{
			return false;
		}
		if (lower_of(peek(t)) == 'i' && !take_word(t, "inity", &i))
		{
			return false;
		}
		return convert(&i, out);
	}

	if (c == '0')
	{
		item_add(&i, '0');
		++t->at;
		c = peek(t);

		if (lower_of(c) == 'x')
		{
			item_add(&i, (char)c);
			++t->at;
			c = peek(t);
			hex = true;
			exp_char = 'p';
		}
		else
		{
			got_digit = true;
		}
	}

	for (; c >= 0; ++t->at, c = peek(t))
	{
		if (is_digit(c) || (hex && !got_e && is_hex_digit(c)))
		{
			item_add(&i, (char)c);
			got_digit = true;
		}
		else if (got_e && i.len != 0 && i.text[i.len - 1] == exp_char && (c == '-' || c == '+'))
		{
			item_add(&i, (char)c);
		}
		else if (got_digit && !got_e && lower_of(c) == exp_char)
		{
			item_add(&i, exp_char);
			got_e = got_dot = true;
		}
		else if (!got_dot && c == '.')
		{
			item_add(&i, '.');
			got_dot = true;
		}
		else
		{
			break;
		}
	}

	sign = signed_item ? 1 : 0;
	if (i.len == sign || (hex && i.len == 2 + sign))
	{
		return false;
	}
	return convert(&i, out);
}

/* A month's English name in three letters, of either case: 1 to 12, or 0. */
static int32_t month_number(const char* name)
{
	static const char* const names[12] = {"jan", "feb", "mar", "apr", "may", "jun",
	                                      "jul", "aug", "sep", "oct", "nov", "dec"};
	size_t i;

	if (strlen(name) != 3)
	{
		return 0;
	}

	for (i = 0; i < 12; ++i)
	{
		size_t k;
		bool same = true;
		for (k = 0; k < 3 && same; ++k)
		{
			same = lower_of((uint8_t)name[k]) == (uint8_t)names[i][k];
		}
		if (same)
		{
			return (int32_t)i + 1;
		}
	}

	return 0;
}

/* Fields a photo date reads into, as the sscanf formats fill them. */
typedef struct photo_fields
{
	int32_t yyyy;
	int32_t mm;
	int32_t dd;
	int32_t hh;
	int32_t min;
	int32_t ss;
	double sec;
	char day_name[4];
	char month_name[4];
} photo_fields;

/* "%3s %3s %d %d:%d:%d %d", or with a colon before the year: "%3s %3s %d %d:%d:%d: %d". */
static bool read_camera(const dd_string r, photo_fields* f, bool colon)
{
	scanned t = scanned_make(r);
	if (!word(&t, f->day_name, sizeof f->day_name))
	{
		return false;
	}
	if (!word(&t, f->month_name, sizeof f->month_name))
	{
		return false;
	}
	if (!scanned_integer(&t, &f->dd, 0))
	{
		return false;
	}
	if (!scanned_integer(&t, &f->hh, 0))
	{
		return false;
	}
	if (!is_char(&t, ':'))
	{
		return false;
	}
	if (!scanned_integer(&t, &f->min, 0))
	{
		return false;
	}
	if (!is_char(&t, ':'))
	{
		return false;
	}
	if (!scanned_integer(&t, &f->ss, 0))
	{
		return false;
	}
	if (colon && !is_char(&t, ':'))
	{
		return false;
	}
	return scanned_integer(&t, &f->yyyy, 0);
}

/* A separator in a format: a character, a run of white space for a space, or none for 0. */
static bool separator(scanned* t, char s)
{
	if (s == 0)
	{
		return true;
	}
	if (s == ' ')
	{
		spaces(t);
		return true;
	}
	return is_char(t, s);
}

/* "%4d<a>%2d<a>%2d<b>%2d<c>%2d<c>%lg", each separator a character, a space or none. */
static bool read_numeric(const dd_string r, photo_fields* f, char a, char b, char c)
{
	scanned t = scanned_make(r);
	return scanned_integer(&t, &f->yyyy, 4) && separator(&t, a) && scanned_integer(&t, &f->mm, 2) && separator(&t, a) &&
	       scanned_integer(&t, &f->dd, 2) && separator(&t, b) && scanned_integer(&t, &f->hh, 2) && separator(&t, c) &&
	       scanned_integer(&t, &f->min, 2) && separator(&t, c) && scanned_real(&t, &f->sec);
}

/* "%4d-%2d-%2d", or with the month's name: "%4d-%3s-%2d". */
static bool read_date_only(const dd_string r, photo_fields* f, bool named)
{
	scanned t = scanned_make(r);
	if (!scanned_integer(&t, &f->yyyy, 4) || !is_char(&t, '-'))
	{
		return false;
	}
	if (named)
	{
		if (!word(&t, f->month_name, sizeof f->month_name))
		{
			return false;
		}
	}
	else if (!scanned_integer(&t, &f->mm, 2))
	{
		return false;
	}
	return is_char(&t, '-') && scanned_integer(&t, &f->dd, 2);
}

bool lf_photo_parse_date(dd_string text, lf_date* out)
{
	photo_fields f;
	uint16_t year;
	uint16_t month;
	uint16_t day;
	uint16_t hour;
	uint16_t minute;
	uint16_t second;
	uint16_t checked_month;
	uint16_t checked_day;
	bool success = false;
	bool has_time = true;
	bool leap;
	static const uint16_t days_in_month[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

	if (text.len == 0)
	{
		return false;
	}

	memset(&f, 0, sizeof f);

	/* Each form is tried in turn, and the one that reads sets every field it gives. */
	if (read_camera(text, &f, false) || read_camera(text, &f, true))
	{
		f.mm = month_number(f.month_name);
		f.sec = f.ss;
		success = f.mm != 0;
	}
	else if (read_numeric(text, &f, '-', ' ', ':') || /* "2006-01-14 15:51:31" */
	         read_numeric(text, &f, ':', ' ', ':') || /* "2006:01:14 15:51:31" */
	         read_numeric(text, &f, '-', 'T', ':') || /* "2006-01-14T15:51:31" */
	         read_numeric(text, &f, 0, 'T', 0) ||     /* "20060114T155131" */
	         read_numeric(text, &f, 0, 0, 0))         /* "20060114155131" */
	{
		success = true;
	}
	else if (read_date_only(text, &f, false)) /* "2006-01-14" */
	{
		f.hh = 0;
		f.min = 0;
		has_time = false;
		success = true;
	}
	else if (read_date_only(text, &f, true)) /* "2006-jan-14", or a month of none for a name it is not */
	{
		f.mm = month_number(f.month_name);
		f.hh = 0;
		f.min = 0;
		has_time = false;
		success = true;
	}

	/* %lg reads "inf", "nan" and overflowing exponents, which are no clock's seconds. */
	if (!success || !isfinite(f.sec) || f.sec < 0.0 || f.sec >= 61.0)
	{
		return false;
	}

	/* As Windows' calendar takes a date, each field held in 16 bits and a month or a day of 0 read as 1. */
	year = (uint16_t)f.yyyy;
	month = (uint16_t)f.mm;
	day = (uint16_t)f.dd;
	hour = (uint16_t)f.hh;
	minute = (uint16_t)f.min;
	second = (uint16_t)floor(f.sec + 0.1);
	checked_month = month == 0 ? 1 : month;
	checked_day = day == 0 ? 1 : day;

	if (year < 1601 || year > 30827 || checked_month > 12 || hour > 23 || minute > 59 || second > 59)
	{
		return false;
	}

	leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
	if (checked_day > days_in_month[checked_month - 1] + (checked_month == 2 && leap ? 1 : 0))
	{
		return false;
	}

	/* A clock never set. */
	if (year < 1800 || ((year == 1970 || year == 1904) && checked_month == 1 && checked_day == 1))
	{
		return false;
	}

	memset(out, 0, sizeof *out);
	out->year = year;
	out->month = month;
	out->day = day;
	out->has_time = has_time ? 1u : 0u;
	out->hour = hour;
	out->minute = minute;
	out->second = second;
	return true;
}

void lf_photo_read_zone(dd_string text, lf_date* d)
{
	size_t n = text.len;
	const uint8_t* tail;
	int32_t hours;
	int32_t minutes;

	while (n > 0 && (text.p[n - 1] == 0 || text.p[n - 1] == ' '))
	{
		--n;
	}

	if (n > 10 && (text.p[n - 1] == 'Z' || text.p[n - 1] == 'z'))
	{
		d->zone = LF_TIME_ZONE_UTC;
		d->offset_minutes = 0;
		return;
	}

	if (n < 6)
	{
		return;
	}

	tail = text.p + n - 6;
	if ((tail[0] != '+' && tail[0] != '-') || tail[3] != ':')
	{
		return;
	}
	if (!is_digit(tail[1]) || !is_digit(tail[2]) || !is_digit(tail[4]) || !is_digit(tail[5]))
	{
		return;
	}

	hours = (tail[1] - '0') * 10 + (tail[2] - '0');
	minutes = (tail[4] - '0') * 10 + (tail[5] - '0');

	/* No zone is further than 14 hours from Greenwich, and 75 minutes is not a reading. */
	if (hours > 14 || minutes > 59)
	{
		return;
	}

	d->zone = LF_TIME_ZONE_OFFSET;
	d->offset_minutes = (tail[0] == '-' ? -1 : 1) * (hours * 60 + minutes);
}

int32_t lf_photo_sub_second_nanoseconds(dd_string digits)
{
	const size_t digits_read = 7;
	int64_t value = 0;
	size_t used = 0;
	size_t i;

	for (i = 0; i < digits.len; ++i)
	{
		const uint8_t c = digits.p[i];
		if (!is_digit(c) || used == digits_read)
		{
			break;
		}
		value = value * 10 + (c - '0');
		++used;
	}

	if (used == 0)
	{
		return 0;
	}
	for (i = used; i < 9; ++i)
	{
		value *= 10;
	}
	return (int32_t)value;
}

bool lf_photo_exif_date(dd_string date, dd_string sub_second, dd_string offset, lf_date* out)
{
	lf_date d;

	if (!lf_photo_parse_date(date, &d))
	{
		return false;
	}
	d.nanoseconds = lf_photo_sub_second_nanoseconds(sub_second);
	lf_photo_read_zone(offset, &d);
	*out = d;
	return true;
}

int32_t lf_photo_leading_int(dd_string text)
{
	size_t i = 0;
	bool negative = false;
	uint64_t magnitude = 0;
	bool digits = false;

	/* A minus sign is taken, and no plus. */
	if (i < text.len && text.p[i] == '-')
	{
		negative = true;
		++i;
	}

	for (; i < text.len && is_digit(text.p[i]); ++i)
	{
		magnitude = magnitude * 10 + (uint64_t)(text.p[i] - '0');
		digits = true;
		if (magnitude > (uint64_t)INT32_MAX + 1)
		{
			return 0;
		}
	}

	if (!digits)
	{
		return 0;
	}
	if (!negative && magnitude > (uint64_t)INT32_MAX)
	{
		return 0;
	}
	return negative ? (int32_t)(0 - magnitude) : (int32_t)magnitude;
}

bool lf_photo_is_number(dd_string text)
{
	size_t digits = 0;
	size_t i;

	for (i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (is_digit(c))
		{
			++digits;
		}
		else if (c != '.' && c != ',')
		{
			return false;
		}
	}

	return digits > 0;
}

void lf_photo_parse_number_pair(dd_string text, int32_t* first, int32_t* second)
{
	scanned t;
	int32_t of = 0;
	int32_t total = 0;

	if (lf_photo_is_number(text))
	{
		*first = lf_photo_leading_int(text);
		*second = 0;
		return;
	}

	/* "%d/%d" */
	t = scanned_make(text);
	if (scanned_integer(&t, &of, 0) && is_char(&t, '/') && scanned_integer(&t, &total, 0))
	{
		*first = of;
		*second = total;
		return;
	}

	*first = 0;
	*second = 0;
}

bool lf_photo_parse_rational(dd_string text, uint32_t* numerator, uint32_t* denominator)
{
	/* "%lu/%lu%c": two items, or one and a denominator of 1; a third - anything after the rational - fails it. */
	scanned t = scanned_make(text);
	uint32_t num = 0;
	uint32_t den = 1;

	if (!scanned_unsigned(&t, &num))
	{
		return false;
	}

	if (is_char(&t, '/'))
	{
		uint32_t read = 0;

		if (scanned_unsigned(&t, &read))
		{
			if (t.at != t.len)
			{
				return false;
			}
			den = read;
		}
	}

	if (den == 0)
	{
		return false;
	}
	*numerator = num;
	*denominator = den;
	return true;
}

int32_t lf_photo_round_to_int(double value)
{
	double rounded;

	if (!isnormal(value))
	{
		return 0;
	}
	rounded = round(value);

	/* What MSVC's conversion makes of a value past an int's range. */
	if (!(rounded >= -2147483648.0 && rounded < 2147483648.0))
	{
		return INT32_MIN;
	}
	return (int32_t)rounded;
}

/* Trims the characters a coordinate's text may have around it: white space and NUL. */
static dd_string trimmed(dd_string text)
{
	size_t start = 0;
	size_t end = text.len;

	while (start < end &&
	       (text.p[start] == ' ' || text.p[start] == '\n' || text.p[start] == '\r' || text.p[start] == '\t' ||
	        text.p[start] == '\f' || text.p[start] == '\v' || text.p[start] == 0))
	{
		++start;
	}
	while (end > start &&
	       (text.p[end - 1] == ' ' || text.p[end - 1] == '\n' || text.p[end - 1] == '\r' || text.p[end - 1] == '\t' ||
	        text.p[end - 1] == '\f' || text.p[end - 1] == '\v' || text.p[end - 1] == 0))
	{
		--end;
	}

	return lf_string_sub(text, start, end - start);
}

/* A non-negative decimal number, all of the text: digits with at most one point, at least one digit, and an optional
   exponent. */
static bool decimal_part(dd_string s, double* out)
{
	char buf[LF_PHOTO_DECIMAL_MAX];
	size_t i = 0;
	size_t digits = 0;
	char* end = NULL;
	double value;

	if (s.len == 0 || s.len >= sizeof buf)
	{
		return false;
	}

	while (i < s.len && is_digit(s.p[i]))
	{
		++i, ++digits;
	}
	if (i < s.len && s.p[i] == '.')
	{
		++i;
		while (i < s.len && is_digit(s.p[i]))
		{
			++i, ++digits;
		}
	}
	if (digits == 0)
	{
		return false;
	}
	if (i < s.len && (s.p[i] == 'e' || s.p[i] == 'E'))
	{
		size_t exponent_digits = 0;
		++i;
		if (i < s.len && (s.p[i] == '+' || s.p[i] == '-'))
		{
			++i;
		}
		while (i < s.len && is_digit(s.p[i]))
		{
			++i, ++exponent_digits;
		}
		if (exponent_digits == 0)
		{
			return false;
		}
	}
	if (i != s.len)
	{
		return false;
	}

	memcpy(buf, s.p, s.len);
	buf[s.len] = 0;
	errno = 0;
	value = strtod(buf, &end);
	if (end != buf + s.len || errno == ERANGE)
	{
		return false;
	}
	*out = value;
	return true;
}

bool lf_photo_parse_real(dd_string text, double* out)
{
	const bool negative = text.len != 0 && text.p[0] == '-';
	double magnitude;

	if (negative)
	{
		text = lf_string_sub(text, 1, text.len - 1);
	}
	if (!decimal_part(text, &magnitude))
	{
		return false;
	}
	*out = negative ? -magnitude : magnitude;
	return true;
}

bool lf_photo_parse_coordinate(dd_string raw, bool latitude, double* out)
{
	const dd_string text = trimmed(raw);
	const size_t len = text.len;
	dd_string body;
	size_t first_comma;
	size_t second_comma = SIZE_MAX;
	size_t k;
	double degrees = 0.0;
	double minutes = 0.0;
	double seconds = 0.0;
	double magnitude;
	double coordinate;
	bool north;
	bool south;
	bool east;
	bool west;
	const uint8_t reference = len != 0 ? text.p[len - 1] : 0;

	if (len < 4)
	{
		return false;
	}

	north = reference == 'N' || reference == 'n';
	south = reference == 'S' || reference == 's';
	east = reference == 'E' || reference == 'e';
	west = reference == 'W' || reference == 'w';
	if (latitude ? !(north || south) : !(east || west))
	{
		return false;
	}

	body = lf_string_sub(text, 0, len - 1);
	first_comma = SIZE_MAX;
	for (k = 0; k < body.len && first_comma == SIZE_MAX; ++k)
	{
		if (body.p[k] == ',')
		{
			first_comma = k;
		}
	}
	if (first_comma == SIZE_MAX)
	{
		return false;
	}

	for (k = first_comma + 1; k < body.len && second_comma == SIZE_MAX; ++k)
	{
		if (body.p[k] == ',')
		{
			second_comma = k;
		}
	}
	if (second_comma != SIZE_MAX)
	{
		for (k = second_comma + 1; k < body.len; ++k)
		{
			if (body.p[k] == ',')
			{
				return false;
			}
		}
	}

	if (!decimal_part(lf_string_sub(body, 0, first_comma), &degrees))
	{
		return false;
	}

	if (second_comma == SIZE_MAX)
	{
		if (!decimal_part(lf_string_sub(body, first_comma + 1, body.len - first_comma - 1), &minutes))
		{
			return false;
		}
	}
	else
	{
		if (!decimal_part(lf_string_sub(body, first_comma + 1, second_comma - first_comma - 1), &minutes))
		{
			return false;
		}
		if (!decimal_part(lf_string_sub(body, second_comma + 1, body.len - second_comma - 1), &seconds))
		{
			return false;
		}
	}

	if (minutes >= 60.0 || seconds >= 60.0)
	{
		return false;
	}

	magnitude = degrees + minutes / 60.0 + seconds / 3600.0;
	coordinate = south || west ? -magnitude : magnitude;
	if (latitude ? !(fabs(coordinate) <= 90.0) : !(fabs(coordinate) < 180.0))
	{
		return false;
	}

	*out = coordinate;
	return true;
}
