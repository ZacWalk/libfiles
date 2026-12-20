// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The two pieces of zlib that metadata reading needs: inflating a zlib stream, for PNG's
// compressed text and colour profiles, and CRC-32, for PNG's chunk checks. The inflater decodes a
// bit at a time in the manner of Mark Adler's reference decoder, puff: metadata streams are a few
// kilobytes, so clarity wins over speed. What it accepts is what zlib accepts - complete code sets,
// no distance reaching before the output, and a matching Adler-32 - so a stream that zlib rejects
// is rejected here too. A failure is a status the state keeps, not an unwinding: every step checks it.

#include "zlib_internal.h"

#include <string.h>

enum
{
	ZLIB_MAX_BITS = 15,
	ZLIB_MAX_LITERAL_CODES = 286,
	ZLIB_MAX_DISTANCE_CODES = 30,
	ZLIB_FIXED_LITERAL_CODES = 288
};

typedef enum inflate_status
{
	INFLATE_OK = 0,
	/* The stream is malformed, truncated or larger than asked for. */
	INFLATE_FAILED,
	/* A bounded inflate has produced all it was asked for: not a failure, but the end of the output. */
	INFLATE_FULL,
} inflate_status;

typedef struct huffman
{
	int16_t count[ZLIB_MAX_BITS + 1];
	int16_t symbol[ZLIB_FIXED_LITERAL_CODES];
} huffman;

typedef struct inflate_state
{
	dd_view_u8 in;
	size_t in_pos;
	uint32_t bit_buffer;
	uint32_t bit_count;
	dd_arena* arena;
	uint8_t* out;
	size_t out_len;
	size_t out_cap;
	size_t max_output;
	/* Reaching max_output ends the inflate rather than failing it. */
	bool stop_when_full;
	/* Set when the inflate failed only because the input ran out. */
	bool input_ended;
	inflate_status status;
} inflate_state;

static void out_of_input(inflate_state* s)
{
	s->input_ended = true;
	s->status = INFLATE_FAILED;
}

static uint32_t bits(inflate_state* s, uint32_t need)
{
	uint32_t value;

	if (s->status != INFLATE_OK)
	{
		return 0;
	}
	value = s->bit_buffer;

	while (s->bit_count < need)
	{
		if (s->in_pos == s->in.len)
		{
			out_of_input(s);
			return 0;
		}
		value |= (uint32_t)s->in.p[s->in_pos++] << s->bit_count;
		s->bit_count += 8;
	}

	s->bit_buffer = value >> need;
	s->bit_count -= need;
	return value & ((1u << need) - 1u);
}

static void put(inflate_state* s, uint8_t b)
{
	if (s->status != INFLATE_OK)
	{
		return;
	}

	if (s->out_len >= s->max_output)
	{
		s->status = s->stop_when_full ? INFLATE_FULL : INFLATE_FAILED;
		return;
	}

	if (s->out_len == s->out_cap)
	{
		size_t next = s->out_cap != 0 ? s->out_cap * 2 : 256;
		if (next > s->max_output)
		{
			next = s->max_output;
		}
		s->out = (uint8_t*)dd_arena_grow(s->arena, s->out, s->out_cap, next, 1);
		if (s->out == NULL)
		{
			s->status = INFLATE_FAILED;
			return;
		}
		s->out_cap = next;
	}

	s->out[s->out_len++] = b;
}

static void stored(inflate_state* s)
{
	size_t len;
	size_t nlen;
	size_t i;

	if (s->status != INFLATE_OK)
	{
		return;
	}

	/* A stored block starts on a byte boundary; the rest of the current byte is padding. */
	s->bit_buffer = 0;
	s->bit_count = 0;

	if (s->in.len - s->in_pos < 4)
	{
		out_of_input(s);
		return;
	}

	len = (size_t)s->in.p[s->in_pos] | (size_t)s->in.p[s->in_pos + 1] << 8;
	nlen = (size_t)s->in.p[s->in_pos + 2] | (size_t)s->in.p[s->in_pos + 3] << 8;
	s->in_pos += 4;

	if (len != (~nlen & 0xffffu))
	{
		s->status = INFLATE_FAILED;
		return;
	}

	/* Byte by byte, so a bounded inflate stops exactly where it is full and a stored block cut short yields what it
	   holds before it fails. */
	for (i = 0; i < len; ++i)
	{
		if (s->in_pos == s->in.len)
		{
			out_of_input(s);
			return;
		}
		put(s, s->in.p[s->in_pos++]);
		if (s->status != INFLATE_OK)
		{
			return;
		}
	}
}

/* The next symbol, or -1 with the status set. A canonical code of each length begins at first, which code never falls
   below, so code - first is the symbol's place among that length's. */
static int32_t decode(inflate_state* s, const huffman* h)
{
	uint32_t code = 0;
	uint32_t first = 0;
	uint32_t index = 0;
	uint32_t len;

	for (len = 1; len <= ZLIB_MAX_BITS; ++len)
	{
		uint32_t count;

		code |= bits(s, 1);
		if (s->status != INFLATE_OK)
		{
			return -1;
		}

		/* A count is never negative: construct only adds to it. */
		count = (uint32_t)h->count[len];
		if (code < first + count)
		{
			return h->symbol[index + (code - first)];
		}
		index += count;
		first += count;
		first <<= 1;
		code <<= 1;
	}

	s->status = INFLATE_FAILED;
	return -1;
}

/* Builds the decoding tables for a canonical code from its code lengths, each 0 to ZLIB_MAX_BITS. Returns 0 for a
   complete code, a positive count for an incomplete one and a negative for an over-subscribed one. */
static int32_t construct(huffman* h, dd_view_i16 lengths)
{
	int16_t offsets[ZLIB_MAX_BITS + 1];
	size_t symbol;
	uint32_t len;
	int32_t left = 1;

	memset(h->count, 0, sizeof h->count);
	for (symbol = 0; symbol < lengths.len; ++symbol)
	{
		++h->count[lengths.p[symbol]];
	}

	/* A count is never negative. */
	if ((size_t)h->count[0] == lengths.len)
	{
		return 0;
	}

	for (len = 1; len <= ZLIB_MAX_BITS; ++len)
	{
		left <<= 1;
		left -= h->count[len];
		if (left < 0)
		{
			return left;
		}
	}

	memset(offsets, 0, sizeof offsets);
	for (len = 1; len < ZLIB_MAX_BITS; ++len)
	{
		offsets[len + 1] = (int16_t)(offsets[len] + h->count[len]);
	}

	/* Fewer than ZLIB_FIXED_LITERAL_CODES symbols, which an int16_t holds. */
	for (symbol = 0; symbol < lengths.len; ++symbol)
	{
		if (lengths.p[symbol] != 0)
		{
			h->symbol[offsets[lengths.p[symbol]]++] = (int16_t)symbol;
		}
	}

	return left;
}

static void codes(inflate_state* s, const huffman* literal_code, const huffman* distance_code)
{
	static const uint16_t length_base[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
	                                         31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
	static const uint8_t length_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
	                                         2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
	static const uint16_t distance_base[30] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
	                                           33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
	                                           1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
	static const uint8_t distance_extra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
	                                           6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

	for (;;)
	{
		int32_t symbol = decode(s, literal_code);
		if (s->status != INFLATE_OK)
		{
			return;
		}

		if (symbol < 256)
		{
			put(s, (uint8_t)symbol);
			if (s->status != INFLATE_OK)
			{
				return;
			}
		}
		else if (symbol == 256)
		{
			return;
		}
		else
		{
			size_t len;
			size_t distance;
			size_t i;

			symbol -= 257;
			if (symbol >= 29)
			{
				s->status = INFLATE_FAILED;
				return;
			}

			len = (size_t)length_base[symbol] + bits(s, length_extra[symbol]);
			if (s->status != INFLATE_OK)
			{
				return;
			}

			symbol = decode(s, distance_code);
			if (s->status != INFLATE_OK)
			{
				return;
			}
			if (symbol >= 30)
			{
				s->status = INFLATE_FAILED;
				return;
			}

			distance = (size_t)distance_base[symbol] + bits(s, distance_extra[symbol]);
			if (s->status != INFLATE_OK)
			{
				return;
			}

			/* There is no preset dictionary, so a distance may reach back only into what has been written. */
			if (distance > s->out_len)
			{
				s->status = INFLATE_FAILED;
				return;
			}

			for (i = 0; i < len; ++i)
			{
				put(s, s->out[s->out_len - distance]);
				if (s->status != INFLATE_OK)
				{
					return;
				}
			}
		}
	}
}

static void fixed_codes(huffman* literal, huffman* distance)
{
	int16_t lengths[ZLIB_FIXED_LITERAL_CODES];
	size_t symbol;

	for (symbol = 0; symbol < ZLIB_FIXED_LITERAL_CODES; ++symbol)
	{
		lengths[symbol] = (int16_t)(symbol < 144 ? 8 : symbol < 256 ? 9 : symbol < 280 ? 7 : 8);
	}
	/* The fixed codes are complete, but for the two distance codes deflate never uses. */
	(void)construct(literal, (dd_view_i16){lengths, ZLIB_FIXED_LITERAL_CODES});

	for (symbol = 0; symbol < ZLIB_FIXED_LITERAL_CODES; ++symbol)
	{
		lengths[symbol] = 5;
	}
	(void)construct(distance, (dd_view_i16){lengths, ZLIB_MAX_DISTANCE_CODES});
}

static void dynamic(inflate_state* s)
{
	static const int16_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

	int16_t lengths[ZLIB_MAX_LITERAL_CODES + ZLIB_MAX_DISTANCE_CODES];
	huffman literal_code;
	huffman distance_code;
	uint32_t literal_count;
	uint32_t distance_count;
	uint32_t code_count;
	size_t index;
	int32_t err;

	memset(lengths, 0, sizeof lengths);

	literal_count = bits(s, 5) + 257;
	distance_count = bits(s, 5) + 1;
	code_count = bits(s, 4) + 4;
	if (s->status != INFLATE_OK)
	{
		return;
	}

	if (literal_count > ZLIB_MAX_LITERAL_CODES || distance_count > ZLIB_MAX_DISTANCE_CODES)
	{
		s->status = INFLATE_FAILED;
		return;
	}

	for (index = 0; index < code_count; ++index)
	{
		lengths[order[index]] = (int16_t)bits(s, 3);
	}
	for (; index < 19; ++index)
	{
		lengths[order[index]] = 0;
	}
	if (s->status != INFLATE_OK)
	{
		return;
	}

	/* The code-length code must be complete. */
	if (construct(&literal_code, (dd_view_i16){lengths, 19}) != 0)
	{
		s->status = INFLATE_FAILED;
		return;
	}

	index = 0;
	while (index < literal_count + distance_count)
	{
		const int32_t symbol = decode(s, &literal_code);
		if (s->status != INFLATE_OK)
		{
			return;
		}

		if (symbol < 16)
		{
			lengths[index++] = (int16_t)symbol;
		}
		else
		{
			int16_t repeat_length = 0;
			uint32_t repeat;

			if (symbol == 16)
			{
				if (index == 0)
				{
					s->status = INFLATE_FAILED;
					return;
				}
				repeat_length = lengths[index - 1];
				repeat = 3 + bits(s, 2);
			}
			else if (symbol == 17)
			{
				repeat = 3 + bits(s, 3);
			}
			else
			{
				repeat = 11 + bits(s, 7);
			}
			if (s->status != INFLATE_OK)
			{
				return;
			}

			if (index + repeat > literal_count + distance_count)
			{
				s->status = INFLATE_FAILED;
				return;
			}
			while (repeat-- > 0)
			{
				lengths[index++] = repeat_length;
			}
		}
	}

	/* Without an end-of-block code no block can end. */
	if (lengths[256] == 0)
	{
		s->status = INFLATE_FAILED;
		return;
	}

	/* An incomplete code is allowed only when it is a single code of one bit, as zlib allows. */
	err = construct(&literal_code, (dd_view_i16){lengths, literal_count});
	if (err != 0 && (err < 0 || literal_count != (uint32_t)(literal_code.count[0] + literal_code.count[1])))
	{
		s->status = INFLATE_FAILED;
		return;
	}

	err = construct(&distance_code, (dd_view_i16){lengths + literal_count, distance_count});
	if (err != 0 && (err < 0 || distance_count != (uint32_t)(distance_code.count[0] + distance_code.count[1])))
	{
		s->status = INFLATE_FAILED;
		return;
	}

	codes(s, &literal_code, &distance_code);
}

static uint32_t zlib_be32(const uint8_t* p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint32_t adler32(dd_view_u8 data)
{
	uint32_t a = 1;
	uint32_t b = 0;
	size_t i;

	for (i = 0; i < data.len; ++i)
	{
		a = (a + data.p[i]) % 65521u;
		b = (b + a) % 65521u;
	}

	return b << 16 | a;
}

/* Deflate with a window of at most 32K, a valid check, and no preset dictionary. */
static bool valid_zlib_header(dd_view_u8 in)
{
	uint8_t cmf;
	uint8_t flg;

	if (in.len < 2)
	{
		return false;
	}
	cmf = in.p[0];
	flg = in.p[1];
	return (cmf & 0x0f) == 8 && (cmf >> 4) <= 7 && ((uint32_t)cmf << 8 | flg) % 31 == 0 && (flg & 0x20) == 0;
}

static void inflate_blocks(inflate_state* s)
{
	bool last;

	do
	{
		last = bits(s, 1) != 0;
		if (s->status != INFLATE_OK)
		{
			return;
		}

		switch (bits(s, 2))
		{
		case 0: stored(s); break;
		case 1:
		{
			huffman literal;
			huffman distance;
			fixed_codes(&literal, &distance);
			codes(s, &literal, &distance);
			break;
		}
		case 2: dynamic(s); break;
		default: s->status = INFLATE_FAILED; break;
		}
		if (s->status != INFLATE_OK)
		{
			return;
		}
	} while (!last);
}

static void inflate_setup(inflate_state* s, dd_view_u8 in, dd_arena* arena, size_t max_output, bool stop_when_full)
{
	memset(s, 0, sizeof *s);
	s->in = in;
	s->arena = arena;
	s->max_output = max_output;
	s->stop_when_full = stop_when_full;
}

static dd_view_u8 output_of(const inflate_state* s)
{
	dd_view_u8 v;
	v.p = s->out;
	v.len = s->out_len;
	return v;
}

bool lf_zlib_inflate(dd_view_u8 in, dd_arena* arena, size_t max_output, dd_view_u8* out)
{
	inflate_state s;
	bool ok = false;

	out->p = NULL;
	out->len = 0;
	if (!valid_zlib_header(in))
	{
		return false;
	}

	inflate_setup(&s, lf_view_u8_from(in, 2), arena, max_output, false);
	inflate_blocks(&s);

	/* The Adler-32 follows on the next byte boundary, which is where the unread input begins. */
	if (s.status == INFLATE_OK && s.in.len - s.in_pos >= 4 && zlib_be32(s.in.p + s.in_pos) == adler32(output_of(&s)))
	{
		*out = output_of(&s);
		ok = true;
	}
	return ok;
}

bool lf_zlib_inflate_prefix(dd_view_u8 in, dd_arena* arena, size_t length, dd_view_u8* out, bool* input_ended)
{
	inflate_state s;

	out->p = NULL;
	out->len = 0;
	if (input_ended != NULL)
	{
		*input_ended = false;
	}

	if (!valid_zlib_header(in))
	{
		if (input_ended != NULL)
		{
			*input_ended = in.len < 2;
		}
		return false;
	}

	inflate_setup(&s, lf_view_u8_from(in, 2), arena, length, true);
	inflate_blocks(&s);

	if (s.status == INFLATE_FAILED)
	{
		if (input_ended != NULL)
		{
			*input_ended = s.input_ended;
		}
		return false;
	}

	if (s.out_len != length)
	{
		return false;
	}
	*out = output_of(&s);
	return true;
}

uint32_t lf_crc32(uint32_t crc, dd_view_u8 data)
{
	size_t i;

	crc = ~crc;
	for (i = 0; i < data.len; ++i)
	{
		uint32_t c = (crc ^ data.p[i]) & 0xffu;
		uint32_t k;
		for (k = 0; k < 8; ++k)
		{
			c = (c & 1) != 0 ? 0xedb88320u ^ (c >> 1) : c >> 1;
		}
		crc = c ^ (crc >> 8);
	}
	return ~crc;
}
