// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Text rules shared by every reader and writer - see text_internal.h. Text is made in an arena, sized to an
// upper bound and exact in length.

#include "text_internal.h"

#include <string.h>

/* Text is made in the arena: a buffer of n bytes, never a null pointer, so a made text always has an address. */
static uint8_t* lf_text_buffer(dd_arena* arena, size_t n)
{
	return (uint8_t*)dd_arena_alloc_uninit(arena, n != 0 ? n : 1, 1);
}

static dd_string lf_text_result(const uint8_t* p, size_t len)
{
	dd_string s;
	s.p = p;
	s.len = len;
	return s;
}

bool lf_text_is_utf8(const uint8_t* p, size_t size)
{
	/* The byte classes and the state machine of Bjoern Hoehrmann's UTF-8 decoder. */
	static const uint8_t byte_class[256] = {
		/* clang-format off */
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
		2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
		3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
		3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
		4, 4, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
		5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
		6, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 8, 7, 7,
		9, 10, 10, 10, 11, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
		/* clang-format on */
	};

	enum
	{
		S_START,
		S_A,
		S_B,
		S_C,
		S_D,
		S_E,
		S_F,
		S_G,
		S_ERROR,
		S_COUNT
	};

	static const uint8_t transitions[] = {
		/* clang-format off */
		S_START, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR,
		S_ERROR, S_START, S_A, S_ERROR, S_A, S_B, S_ERROR, S_B, S_ERROR,
		S_ERROR, S_START, S_A, S_ERROR, S_A, S_B, S_B, S_ERROR, S_ERROR,
		S_ERROR, S_START, S_A, S_A, S_ERROR, S_B, S_B, S_ERROR, S_ERROR,
		S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR,
		S_A, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR,
		S_C, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR,
		S_B, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR,
		S_D, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR,
		S_F, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR,
		S_E, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR,
		S_G, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR, S_ERROR,
		/* clang-format on */
	};

	uint32_t current = S_START;
	const uint8_t* limit = p + size;

	while (p < limit && current != S_ERROR)
	{
		current = transitions[byte_class[*p++] * S_COUNT + current];
	}
	return current == S_START;
}

uint32_t lf_text_windows_1252(uint8_t byte)
{
	static const uint16_t high[32] = {
		0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
		0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
		0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
	};
	return byte >= 0x80 && byte < 0xA0 ? high[byte - 0x80] : byte;
}

size_t lf_text_put_utf8(uint8_t* out, uint32_t cp)
{
	if (cp < 0x80)
	{
		out[0] = (uint8_t)cp;
		return 1;
	}
	if (cp < 0x800)
	{
		out[0] = (uint8_t)(0xC0 | (cp >> 6));
		out[1] = (uint8_t)(0x80 | (cp & 0x3F));
		return 2;
	}
	if (cp < 0x10000)
	{
		out[0] = (uint8_t)(0xE0 | (cp >> 12));
		out[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
		out[2] = (uint8_t)(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = (uint8_t)(0xF0 | (cp >> 18));
	out[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
	out[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
	out[3] = (uint8_t)(0x80 | (cp & 0x3F));
	return 4;
}

dd_string lf_text_from_utf16_units(dd_arena* arena, const uint16_t* units, size_t count)
{
	uint8_t* out = lf_text_buffer(arena, count * 3);
	size_t len = 0;
	size_t i = 0;
	if (out == NULL)
	{
		return lf_text_result(NULL, 0);
	}

	while (i < count)
	{
		uint32_t cp = units[i++];
		if (cp >= 0xD800 && cp <= 0xDBFF)
		{
			if (i < count && units[i] >= 0xDC00 && units[i] <= 0xDFFF)
			{
				cp = 0x10000 + ((cp - 0xD800) << 10) + (units[i++] - 0xDC00);
			}
			else
			{
				cp = 0xFFFD;
			}
		}
		else if (cp >= 0xDC00 && cp <= 0xDFFF)
		{
			cp = 0xFFFD;
		}
		len += lf_text_put_utf8(out + len, cp);
	}
	return lf_text_result(out, len);
}

dd_view_u8 lf_text_utf16le(dd_arena* arena, dd_view_u8 text)
{
	/* Each UTF-8 sequence makes at most as many bytes of UTF-16 as it has, a malformed byte two: twice the input bounds
	   it. */
	uint8_t* out = lf_text_buffer(arena, text.len * 2);
	size_t len = 0;
	size_t i = 0;
	dd_view_u8 empty = {NULL, 0};
	if (out == NULL)
	{
		return empty;
	}

	while (i < text.len)
	{
		const uint8_t c = text.p[i];
		uint32_t cp = 0xFFFD;
		size_t n = 1;

		if (c < 0x80)
		{
			cp = c;
		}
		else if ((c & 0xE0) == 0xC0 && i + 1 < text.len)
		{
			cp = (uint32_t)(c & 0x1Fu) << 6 | (text.p[i + 1] & 0x3Fu);
			n = 2;
		}
		else if ((c & 0xF0) == 0xE0 && i + 2 < text.len)
		{
			cp = (uint32_t)(c & 0x0Fu) << 12 | (uint32_t)(text.p[i + 1] & 0x3Fu) << 6 | (text.p[i + 2] & 0x3Fu);
			n = 3;
		}
		else if ((c & 0xF8) == 0xF0 && i + 3 < text.len)
		{
			cp = (uint32_t)(c & 0x07u) << 18 | (uint32_t)(text.p[i + 1] & 0x3Fu) << 12 |
			     (uint32_t)(text.p[i + 2] & 0x3Fu) << 6 | (text.p[i + 3] & 0x3Fu);
			n = 4;
		}

		if (cp >= 0x10000)
		{
			cp -= 0x10000;
			uint32_t hi = 0xD800 + (cp >> 10);
			uint32_t lo = 0xDC00 + (cp & 0x3FF);
			out[len++] = (uint8_t)hi;
			out[len++] = (uint8_t)(hi >> 8);
			out[len++] = (uint8_t)lo;
			out[len++] = (uint8_t)(lo >> 8);
		}
		else
		{
			out[len++] = (uint8_t)cp;
			out[len++] = (uint8_t)(cp >> 8);
		}
		i += n;
	}
	return lf_view_u8_make(out, len);
}

/* Copies bytes into the arena, exactly. */
static dd_string lf_text_copy(dd_arena* arena, const uint8_t* p, size_t len)
{
	uint8_t* out = lf_text_buffer(arena, len);
	if (out == NULL)
	{
		return lf_text_result(NULL, 0);
	}
	if (len != 0)
	{
		memcpy(out, p, len);
	}
	return lf_text_result(out, len);
}

/* Windows-1252 bytes as UTF-8, each byte a character. */
static dd_string lf_text_from_1252_bytes(dd_arena* arena, const uint8_t* p, size_t len)
{
	uint8_t* out = lf_text_buffer(arena, len * 3);
	size_t n = 0;
	size_t i;
	if (out == NULL)
	{
		return lf_text_result(NULL, 0);
	}
	for (i = 0; i < len; ++i)
	{
		n += lf_text_put_utf8(out + n, lf_text_windows_1252(p[i]));
	}
	return lf_text_result(out, n);
}

/* The bytes before the first NUL. */
static dd_view_u8 lf_text_before_nul(dd_view_u8 bytes)
{
	size_t n = 0;
	while (n < bytes.len && bytes.p[n] != 0)
	{
		++n;
	}
	return lf_view_u8_make(bytes.p, n);
}

dd_string lf_text_from_utf8_or_1252(dd_arena* arena, dd_view_u8 bytes)
{
	if (bytes.len == 0 || lf_text_is_utf8(bytes.p, bytes.len))
	{
		return lf_text_copy(arena, bytes.p, bytes.len);
	}
	return lf_text_from_1252_bytes(arena, bytes.p, bytes.len);
}

dd_string lf_text_from_windows_1252(dd_arena* arena, dd_view_u8 bytes)
{
	dd_view_u8 text = lf_text_before_nul(bytes);
	return lf_text_from_1252_bytes(arena, text.p, text.len);
}

dd_string lf_text_from_utf8(dd_arena* arena, dd_view_u8 bytes)
{
	dd_view_u8 text = lf_text_before_nul(bytes);
	uint8_t* out;
	size_t n = 0;
	size_t i = 0;

	if (lf_text_is_utf8(text.p, text.len))
	{
		return lf_text_copy(arena, text.p, text.len);
	}

	/* Lenient: each byte that does not begin a well-formed sequence stands for U+FFFD. */
	out = lf_text_buffer(arena, text.len * 3);
	if (out == NULL)
	{
		return lf_text_result(NULL, 0);
	}
	while (i < text.len)
	{
		const uint8_t c = text.p[i];
		size_t length = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;

		if (length != 0 && i + length <= text.len && lf_text_is_utf8(text.p + i, length))
		{
			memcpy(out + n, text.p + i, length);
			n += length;
			i += length;
		}
		else
		{
			n += lf_text_put_utf8(out + n, 0xFFFD);
			++i;
		}
	}
	return lf_text_result(out, n);
}

dd_string lf_text_from_utf16(dd_arena* arena, dd_view_u8 bytes, bool big_endian)
{
	dd_view_u8 data = bytes;
	uint16_t* units;
	size_t count = 0;
	size_t i;

	if (data.len >= 2 && data.p[0] == 0xFE && data.p[1] == 0xFF)
	{
		big_endian = true;
		data = lf_view_u8_from(data, 2);
	}
	else if (data.len >= 2 && data.p[0] == 0xFF && data.p[1] == 0xFE)
	{
		big_endian = false;
		data = lf_view_u8_from(data, 2);
	}

	units = (uint16_t*)dd_arena_array(arena, data.len / 2 + 1, sizeof(uint16_t), _Alignof(uint16_t));
	if (units == NULL)
	{
		return lf_text_result(NULL, 0);
	}
	for (i = 0; i + 1 < data.len; i += 2)
	{
		const uint16_t unit = big_endian ? (uint16_t)((uint32_t)data.p[i] << 8u | (uint32_t)data.p[i + 1])
		                                 : (uint16_t)((uint32_t)data.p[i + 1] << 8u | (uint32_t)data.p[i]);
		if (unit == 0)
		{
			break;
		}
		units[count++] = unit;
	}
	return lf_text_from_utf16_units(arena, units, count);
}

dd_string lf_text_from_unknown(dd_arena* arena, dd_view_u8 bytes)
{
	return lf_text_from_utf8_or_1252(arena, lf_text_before_nul(bytes));
}

static bool lf_text_trim_byte(uint8_t c)
{
	return c == 0 || c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

dd_string lf_text_trim(dd_string text)
{
	size_t first = 0;
	size_t last = text.len;
	if (text.p == NULL)
	{
		return text;
	}
	while (first < last && lf_text_trim_byte(text.p[first]))
	{
		++first;
	}
	while (last > first && lf_text_trim_byte(text.p[last - 1]))
	{
		--last;
	}
	return lf_text_result(text.p + first, last - first);
}
