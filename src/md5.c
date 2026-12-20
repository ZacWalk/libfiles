// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: MD5 (RFC 1321). Photoshop stores the MD5 of the IPTC block beside it, and an Adobe reader
// that finds the two disagree takes the IPTC as newer than the XMP, so an IPTC write updates it.

#include "legacy.h"

#include <string.h>

static const uint32_t md5_k[64] = {0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613,
                                   0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193,
                                   0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d,
                                   0x02441453, 0xd8a1e681, 0xe7d3fbc8, 0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed,
                                   0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122,
                                   0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa,
                                   0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665, 0xf4292244,
                                   0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
                                   0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb,
                                   0xeb86d391};

static const uint32_t md5_shifts[64] = {
	7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, /* round 1 */
	5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, /* round 2 */
	4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, /* round 3 */
	6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, /* round 4 */
};

static uint32_t md5_rotate_left(uint32_t x, uint32_t c)
{
	return x << c | x >> (32 - c);
}

static uint32_t md5_load_le32(const uint8_t* p)
{
	return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

static void md5_transform(uint32_t state[4], const uint8_t block[64])
{
	uint32_t m[16];
	uint32_t a, b, c, d;
	size_t i;

	for (i = 0; i < 16; ++i)
	{
		m[i] = md5_load_le32(block + i * 4);
	}

	a = state[0];
	b = state[1];
	c = state[2];
	d = state[3];

	for (i = 0; i < 64; ++i)
	{
		uint32_t f = 0;
		size_t g = 0;
		uint32_t next;

		if (i < 16)
		{
			f = (b & c) | (~b & d);
			g = i;
		}
		else if (i < 32)
		{
			f = (d & b) | (~d & c);
			g = (5 * i + 1) % 16;
		}
		else if (i < 48)
		{
			f = b ^ c ^ d;
			g = (3 * i + 5) % 16;
		}
		else
		{
			f = c ^ (b | ~d);
			g = (7 * i) % 16;
		}

		next = d;
		d = c;
		c = b;
		b = b + md5_rotate_left(a + f + md5_k[i] + m[g], md5_shifts[i]);
		a = next;
	}

	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
}

void lf_md5(dd_view_u8 data, uint8_t digest[16])
{
	uint32_t state[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
	uint8_t tail[128];
	size_t i = 0;
	size_t rest;
	size_t tail_blocks;
	uint64_t bits;
	size_t b;
	size_t w;

	for (; i + 64 <= data.len; i += 64)
	{
		md5_transform(state, data.p + i);
	}

	/* The tail: the rest of the data, a 1 bit, zeros, and the length in bits - one or two final blocks. */
	memset(tail, 0, sizeof tail);
	rest = data.len - i;
	if (rest != 0)
	{
		memcpy(tail, data.p + i, rest);
	}
	tail[rest] = 0x80;

	tail_blocks = rest < 56 ? 1u : 2u;
	bits = (uint64_t)data.len * 8u;
	for (b = 0; b < 8; ++b)
	{
		tail[tail_blocks * 64 - 8 + b] = (uint8_t)(bits >> (8 * b));
	}

	for (b = 0; b < tail_blocks; ++b)
	{
		md5_transform(state, tail + b * 64);
	}

	for (w = 0; w < 4; ++w)
	{
		size_t byte;
		for (byte = 0; byte < 4; ++byte)
		{
			digest[w * 4 + byte] = (uint8_t)(state[w] >> (8 * byte));
		}
	}
}
