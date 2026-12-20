// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The shared test builders lf_test_support.h describes.

#include "lf_test_support.h"

#include "lf_base.h"
#include "text_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ---- Bytes ------------------------------------------------------------------------------------------------------- */

void lft_buf_init(lft_buf* b, const dd_allocator* alloc)
{
	b->p = NULL;
	b->len = 0;
	b->cap = 0;
	b->alloc = alloc;
	b->failed = false;
}

void lft_buf_free(lft_buf* b)
{
	if (b->p != NULL)
	{
		dd_free(b->alloc, b->p, b->cap);
	}
	b->p = NULL;
	b->len = 0;
	b->cap = 0;
}

bool lft_buf_ok(dd_test* t, const lft_buf* b)
{
	return DD_EXPECT(t, !b->failed);
}

dd_view_u8 lft_buf_view(const lft_buf* b)
{
	return dd_view_u8_make(b->p, b->len);
}

/* Room for n more bytes; false, with the buffer failed, when the allocator refuses. */
static bool reserve(lft_buf* b, size_t n)
{
	size_t cap;
	uint8_t* grown;

	if (b->failed)
	{
		return false;
	}
	if (b->cap - b->len >= n)
	{
		return true;
	}
	cap = b->cap != 0 ? b->cap : 256;
	while (cap - b->len < n)
	{
		cap *= 2;
	}
	grown = (uint8_t*)dd_alloc(b->alloc, cap);
	if (grown == NULL)
	{
		b->failed = true;
		return false;
	}
	if (b->len != 0)
	{
		memcpy(grown, b->p, b->len);
	}
	if (b->p != NULL)
	{
		dd_free(b->alloc, b->p, b->cap);
	}
	b->p = grown;
	b->cap = cap;
	return true;
}

void lft_put(lft_buf* b, dd_view_u8 bytes)
{
	if (bytes.len == 0 || !reserve(b, bytes.len))
	{
		return;
	}
	memcpy(b->p + b->len, bytes.p, bytes.len);
	b->len += bytes.len;
}

void lft_put_text(lft_buf* b, const char* text)
{
	lft_put(b, lft_text(text));
}

void lft_put_u8(lft_buf* b, uint32_t v)
{
	if (!reserve(b, 1))
	{
		return;
	}
	b->p[b->len++] = (uint8_t)(v & 0xFFu);
}

void lft_put_be16(lft_buf* b, uint32_t v)
{
	lft_put_u8(b, v >> 8);
	lft_put_u8(b, v);
}

void lft_put_le16(lft_buf* b, uint32_t v)
{
	lft_put_u8(b, v);
	lft_put_u8(b, v >> 8);
}

void lft_put_be24(lft_buf* b, uint32_t v)
{
	lft_put_u8(b, v >> 16);
	lft_put_be16(b, v & 0xFFFFu);
}

void lft_put_be32(lft_buf* b, uint32_t v)
{
	lft_put_be16(b, v >> 16);
	lft_put_be16(b, v & 0xFFFFu);
}

void lft_put_le32(lft_buf* b, uint32_t v)
{
	lft_put_le16(b, v & 0xFFFFu);
	lft_put_le16(b, v >> 16);
}

void lft_put_be64(lft_buf* b, uint64_t v)
{
	lft_put_be32(b, (uint32_t)(v >> 32));
	lft_put_be32(b, (uint32_t)(v & 0xFFFFFFFFu));
}

void lft_put_le64(lft_buf* b, uint64_t v)
{
	lft_put_le32(b, (uint32_t)(v & 0xFFFFFFFFu));
	lft_put_le32(b, (uint32_t)(v >> 32));
}

void lft_put_zeros(lft_buf* b, size_t n)
{
	if (n == 0 || !reserve(b, n))
	{
		return;
	}
	memset(b->p + b->len, 0, n);
	b->len += n;
}

void lft_patch_be32(lft_buf* b, size_t at, uint32_t v)
{
	if (b->failed || at + 4 > b->len)
	{
		return;
	}
	b->p[at] = (uint8_t)(v >> 24);
	b->p[at + 1] = (uint8_t)((v >> 16) & 0xFFu);
	b->p[at + 2] = (uint8_t)((v >> 8) & 0xFFu);
	b->p[at + 3] = (uint8_t)(v & 0xFFu);
}

void lft_patch_le32(lft_buf* b, size_t at, uint32_t v)
{
	if (b->failed || at + 4 > b->len)
	{
		return;
	}
	b->p[at] = (uint8_t)(v & 0xFFu);
	b->p[at + 1] = (uint8_t)((v >> 8) & 0xFFu);
	b->p[at + 2] = (uint8_t)((v >> 16) & 0xFFu);
	b->p[at + 3] = (uint8_t)(v >> 24);
}

void lft_patch_be16(lft_buf* b, size_t at, uint32_t v)
{
	if (b->failed || at + 2 > b->len)
	{
		return;
	}
	b->p[at] = (uint8_t)((v >> 8) & 0xFFu);
	b->p[at + 1] = (uint8_t)(v & 0xFFu);
}

dd_view_u8 lft_text(const char* text)
{
	return dd_view_u8_make((const uint8_t*)text, strlen(text));
}

dd_string lft_block_text(const dd_block* block, dd_ref ref)
{
	return dd_string_of_bytes(dd_block_bytes(block, ref));
}

/* ---- Files and scratch ------------------------------------------------------------------------------------------- */

void lft_file_init(lft_file* f, dd_view_u8 bytes)
{
	f->view.bytes = bytes;
	f->reader = dd_view_file_reader(&f->view);
}

void lft_scratch_init(dd_arena* scratch, dd_test* t)
{
	dd_arena_init_growable(scratch, t->alloc, 16384);
}

static uint64_t failing_size(void* ctx)
{
	return (uint64_t)((const lft_failing_file*)ctx)->bytes.len;
}

static dd_status failing_read(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	const lft_failing_file* f = (const lft_failing_file*)ctx;
	uint64_t end = offset + (uint64_t)out.len;
	size_t n = 0;

	*got = 0;
	if (end > (uint64_t)f->bytes.len)
	{
		end = (uint64_t)f->bytes.len;
	}
	if (offset < f->good && offset < end)
	{
		const uint64_t stop = end < f->good ? end : f->good;
		n = (size_t)(stop - offset);
		memcpy(out.p, f->bytes.p + (size_t)offset, n);
	}
	*got = n;
	return end > f->good ? DD_IO : DD_OK;
}

void lft_failing_file_init(lft_failing_file* f, dd_view_u8 bytes, uint64_t good)
{
	f->bytes = bytes;
	f->good = good;
	f->reader.size = failing_size;
	f->reader.read_at = failing_read;
	f->reader.ctx = f;
}

static uint64_t counting_size(void* ctx)
{
	return ((const lft_counting_file*)ctx)->bytes.len;
}

static dd_status counting_read_at(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	lft_counting_file* f = (lft_counting_file*)ctx;
	size_t n = 0;
	f->reads += 1;
	if (offset < f->bytes.len)
	{
		n = f->bytes.len - (size_t)offset;
		if (n > out.len)
		{
			n = out.len;
		}
		if (n != 0)
		{
			memcpy(out.p, f->bytes.p + (size_t)offset, n);
		}
	}
	f->returned += n;
	*got = n;
	return DD_OK;
}

void lft_counting_file_init(lft_counting_file* f, dd_view_u8 bytes)
{
	f->bytes = bytes;
	f->reads = 0;
	f->returned = 0;
	f->reader.size = counting_size;
	f->reader.read_at = counting_read_at;
	f->reader.ctx = f;
}

/* ---- JPEG -------------------------------------------------------------------------------------------------------- */

void lft_jpeg_begin(lft_buf* b)
{
	lft_put_u8(b, 0xFF);
	lft_put_u8(b, 0xD8);
}

void lft_jpeg_segment(lft_buf* b, uint32_t marker, dd_view_u8 payload)
{
	lft_put_u8(b, 0xFF);
	lft_put_u8(b, marker);
	lft_put_be16(b, (uint32_t)payload.len + 2);
	lft_put(b, payload);
}

/* A segment whose payload is a signature and then the bytes. */
static void signed_segment(lft_buf* b, uint32_t marker, dd_view_u8 signature, dd_view_u8 bytes)
{
	lft_put_u8(b, 0xFF);
	lft_put_u8(b, marker);
	lft_put_be16(b, (uint32_t)(signature.len + bytes.len) + 2);
	lft_put(b, signature);
	lft_put(b, bytes);
}

void lft_jpeg_exif(lft_buf* b, dd_view_u8 tiff)
{
	static const uint8_t signature[] = {'E', 'x', 'i', 'f', 0, 0};
	signed_segment(b, 0xE1, dd_view_u8_make(signature, sizeof signature), tiff);
}

void lft_jpeg_xmp(lft_buf* b, dd_view_u8 packet)
{
	static const char signature[] = "http://ns.adobe.com/xap/1.0/";
	signed_segment(b, 0xE1, dd_view_u8_make((const uint8_t*)signature, sizeof signature), packet);
}

void lft_jpeg_icc(lft_buf* b, dd_view_u8 chunk, uint32_t number, uint32_t count)
{
	static const char signature[] = "ICC_PROFILE";
	lft_put_u8(b, 0xFF);
	lft_put_u8(b, 0xE2);
	lft_put_be16(b, (uint32_t)(sizeof signature + 2 + chunk.len) + 2);
	lft_put(b, dd_view_u8_make((const uint8_t*)signature, sizeof signature));
	lft_put_u8(b, number);
	lft_put_u8(b, count);
	lft_put(b, chunk);
}

void lft_jpeg_end(lft_buf* b, uint32_t width, uint32_t height)
{
	static const uint8_t tables[] = {0x00, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	                                 1,    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	                                 1,    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
	static const uint8_t scan[] = {3, 1, 0x00, 2, 0x11, 3, 0x11, 0, 63, 0};
	lft_buf frame;
	uint32_t c;

	lft_jpeg_segment(b, 0xDB, dd_view_u8_make(tables, sizeof tables));

	lft_buf_init(&frame, b->alloc);
	lft_put_u8(&frame, 8);
	lft_put_be16(&frame, height);
	lft_put_be16(&frame, width);
	lft_put_u8(&frame, 3);
	for (c = 1; c <= 3; ++c)
	{
		lft_put_u8(&frame, c);
		lft_put_u8(&frame, c == 1 ? 0x22u : 0x11u);
		lft_put_u8(&frame, c == 1 ? 0u : 1u);
	}
	if (frame.failed)
	{
		b->failed = true;
	}
	lft_jpeg_segment(b, 0xC0, lft_buf_view(&frame));
	lft_buf_free(&frame);

	lft_jpeg_segment(b, 0xDA, dd_view_u8_make(scan, sizeof scan));
	lft_put_u8(b, 0x11);
	lft_put_u8(b, 0xFF);
	lft_put_u8(b, 0x00);
	lft_put_u8(b, 0x11);
	lft_put_u8(b, 0xFF);
	lft_put_u8(b, 0xD0);
	lft_put_u8(b, 0x11);
	lft_put_u8(b, 0xFF);
	lft_put_u8(b, 0xD9);
}

/* ---- PNG --------------------------------------------------------------------------------------------------------- */

static uint32_t crc_table_entry(uint32_t n)
{
	uint32_t c = n;
	uint32_t k;
	for (k = 0; k < 8; ++k)
	{
		c = (c & 1u) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
	}
	return c;
}

static uint32_t crc32_of(dd_view_u8 bytes)
{
	uint32_t c = 0xFFFFFFFFu;
	size_t i;
	for (i = 0; i < bytes.len; ++i)
	{
		c = crc_table_entry((c ^ bytes.p[i]) & 0xFFu) ^ (c >> 8);
	}
	return c ^ 0xFFFFFFFFu;
}

void lft_png_begin(lft_buf* b, uint32_t width, uint32_t height, uint32_t colour_type)
{
	static const uint8_t signature[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
	uint8_t ihdr[13];

	lft_put(b, dd_view_u8_make(signature, sizeof signature));
	ihdr[0] = (uint8_t)(width >> 24);
	ihdr[1] = (uint8_t)((width >> 16) & 0xFFu);
	ihdr[2] = (uint8_t)((width >> 8) & 0xFFu);
	ihdr[3] = (uint8_t)(width & 0xFFu);
	ihdr[4] = (uint8_t)(height >> 24);
	ihdr[5] = (uint8_t)((height >> 16) & 0xFFu);
	ihdr[6] = (uint8_t)((height >> 8) & 0xFFu);
	ihdr[7] = (uint8_t)(height & 0xFFu);
	ihdr[8] = 8;
	ihdr[9] = (uint8_t)colour_type;
	ihdr[10] = 0;
	ihdr[11] = 0;
	ihdr[12] = 0;
	lft_png_chunk(b, "IHDR", dd_view_u8_make(ihdr, sizeof ihdr));
}

void lft_png_chunk(lft_buf* b, const char* type, dd_view_u8 data)
{
	size_t start;

	lft_put_be32(b, (uint32_t)data.len);
	start = b->len;
	lft_put(b, dd_view_u8_make((const uint8_t*)type, 4));
	lft_put(b, data);
	if (!b->failed)
	{
		lft_put_be32(b, crc32_of(dd_view_u8_make(b->p + start, b->len - start)));
	}
}

void lft_png_end(lft_buf* b)
{
	static const uint8_t idat[] = {0x78, 0x01, 0x01, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x01};
	lft_png_chunk(b, "IDAT", dd_view_u8_make(idat, sizeof idat));
	lft_png_chunk(b, "IEND", dd_view_u8_make(NULL, 0));
}

void lft_zlib_stored(lft_buf* b, dd_view_u8 data)
{
	uint32_t s1 = 1;
	uint32_t s2 = 0;
	size_t at = 0;
	size_t i;

	lft_put_u8(b, 0x78);
	lft_put_u8(b, 0x01);
	do
	{
		const size_t n = data.len - at < 65535u ? data.len - at : 65535u;
		const bool last = at + n == data.len;
		lft_put_u8(b, last ? 1u : 0u);
		lft_put_le16(b, (uint32_t)n);
		lft_put_le16(b, (uint32_t)(~n & 0xFFFFu));
		lft_put(b, dd_view_u8_make(data.p + at, n));
		at += n;
	} while (at < data.len);
	for (i = 0; i < data.len; ++i)
	{
		s1 = (s1 + data.p[i]) % 65521u;
		s2 = (s2 + s1) % 65521u;
	}
	lft_put_be32(b, (s2 << 16) | s1);
}

/* ---- ISO boxes, RIFF chunks -------------------------------------------------------------------------------------- */

size_t lft_box_begin(lft_buf* b, const char* type)
{
	const size_t begin = b->len;
	lft_put_be32(b, 0);
	lft_put(b, dd_view_u8_make((const uint8_t*)type, 4));
	return begin;
}

void lft_box_end(lft_buf* b, size_t begin)
{
	lft_patch_be32(b, begin, (uint32_t)(b->len - begin));
}

void lft_box(lft_buf* b, const char* type, dd_view_u8 payload)
{
	const size_t begin = lft_box_begin(b, type);
	lft_put(b, payload);
	lft_box_end(b, begin);
}

size_t lft_full_box_begin(lft_buf* b, const char* type, uint32_t version, uint32_t flags)
{
	const size_t begin = lft_box_begin(b, type);
	lft_put_u8(b, version);
	lft_put_be24(b, flags);
	return begin;
}

size_t lft_riff_begin(lft_buf* b, const char* id)
{
	const size_t begin = b->len;
	lft_put(b, dd_view_u8_make((const uint8_t*)id, 4));
	lft_put_le32(b, 0);
	return begin;
}

void lft_riff_end(lft_buf* b, size_t begin)
{
	const size_t size = b->len - begin - 8;
	lft_patch_le32(b, begin + 4, (uint32_t)size);
	if ((size & 1u) != 0)
	{
		lft_put_u8(b, 0);
	}
}

void lft_riff_chunk(lft_buf* b, const char* id, dd_view_u8 data)
{
	const size_t begin = lft_riff_begin(b, id);
	lft_put(b, data);
	lft_riff_end(b, begin);
}

/* ---- TIFF -------------------------------------------------------------------------------------------------------- */

lft_tiff_entry lft_tag_short(uint32_t tag, uint32_t value)
{
	lft_tiff_entry e;
	memset(&e, 0, sizeof e);
	e.tag = tag;
	e.type = LFT_TIFF_SHORT;
	e.count = 1;
	e.small[0] = (uint8_t)(value & 0xFFu);
	e.small[1] = (uint8_t)((value >> 8) & 0xFFu);
	return e;
}

lft_tiff_entry lft_tag_long(uint32_t tag, uint32_t value)
{
	lft_tiff_entry e;
	memset(&e, 0, sizeof e);
	e.tag = tag;
	e.type = LFT_TIFF_LONG;
	e.count = 1;
	e.small[0] = (uint8_t)(value & 0xFFu);
	e.small[1] = (uint8_t)((value >> 8) & 0xFFu);
	e.small[2] = (uint8_t)((value >> 16) & 0xFFu);
	e.small[3] = (uint8_t)(value >> 24);
	return e;
}

lft_tiff_entry lft_tag_ascii(uint32_t tag, const char* text)
{
	lft_tiff_entry e;
	memset(&e, 0, sizeof e);
	e.tag = tag;
	e.type = LFT_TIFF_ASCII;
	e.long_value = dd_view_u8_make((const uint8_t*)text, strlen(text) + 1);
	e.count = (uint32_t)e.long_value.len;
	return e;
}

lft_tiff_entry lft_tag_rational(uint32_t tag, uint32_t numerator, uint32_t denominator)
{
	lft_tiff_entry e;
	memset(&e, 0, sizeof e);
	e.tag = tag;
	e.type = LFT_TIFF_RATIONAL;
	e.count = 1;
	e.small[0] = (uint8_t)(numerator & 0xFFu);
	e.small[1] = (uint8_t)((numerator >> 8) & 0xFFu);
	e.small[2] = (uint8_t)((numerator >> 16) & 0xFFu);
	e.small[3] = (uint8_t)(numerator >> 24);
	e.small[4] = (uint8_t)(denominator & 0xFFu);
	e.small[5] = (uint8_t)((denominator >> 8) & 0xFFu);
	e.small[6] = (uint8_t)((denominator >> 16) & 0xFFu);
	e.small[7] = (uint8_t)(denominator >> 24);
	return e;
}

lft_tiff_entry lft_tag_undefined(uint32_t tag, dd_view_u8 value)
{
	lft_tiff_entry e;
	memset(&e, 0, sizeof e);
	e.tag = tag;
	e.type = LFT_TIFF_UNDEFINED;
	e.count = (uint32_t)value.len;
	e.long_value = value;
	return e;
}

static size_t type_size(uint32_t type)
{
	switch (type)
	{
	case LFT_TIFF_SHORT: return 2;
	case LFT_TIFF_LONG: return 4;
	case LFT_TIFF_RATIONAL:
	case LFT_TIFF_SRATIONAL: return 8;
	default: return 1;
	}
}

static size_t entry_bytes(const lft_tiff_entry* e)
{
	return type_size(e->type) * (size_t)e->count;
}

static const uint8_t* entry_value(const lft_tiff_entry* e)
{
	return e->long_value.len != 0 ? e->long_value.p : e->small;
}

static size_t ifd_total(lft_tiff_entries ifd, size_t pointers)
{
	size_t n = 2 + 12 * (ifd.len + pointers) + 4;
	size_t i;
	for (i = 0; i < ifd.len; ++i)
	{
		const size_t v = entry_bytes(&ifd.p[i]);
		if (v > 4)
		{
			n += v + (v & 1u);
		}
	}
	return n;
}

static void put_entry(lft_buf* b, const lft_tiff_entry* e, size_t* data)
{
	const size_t v = entry_bytes(e);
	lft_put_le16(b, e->tag);
	lft_put_le16(b, e->type);
	lft_put_le32(b, e->count);
	if (v <= 4)
	{
		lft_put(b, dd_view_u8_make(entry_value(e), v));
		lft_put_zeros(b, 4 - v);
	}
	else
	{
		lft_put_le32(b, (uint32_t)*data);
		*data += v + (v & 1u);
	}
}

static void put_value(lft_buf* b, const lft_tiff_entry* e)
{
	const size_t v = entry_bytes(e);
	if (v > 4)
	{
		lft_put(b, dd_view_u8_make(entry_value(e), v));
		lft_put_zeros(b, v & 1u);
	}
}

static void write_ifd(lft_buf* b, size_t origin, lft_tiff_entries ifd, const lft_tiff_entry* pointers, size_t count)
{
	size_t data = b->len - origin + 2 + 12 * (ifd.len + count) + 4;
	size_t i;

	lft_put_le16(b, (uint32_t)(ifd.len + count));
	for (i = 0; i < ifd.len; ++i)
	{
		put_entry(b, &ifd.p[i], &data);
	}
	for (i = 0; i < count; ++i)
	{
		put_entry(b, &pointers[i], &data);
	}
	lft_put_le32(b, 0);
	for (i = 0; i < ifd.len; ++i)
	{
		put_value(b, &ifd.p[i]);
	}
}

void lft_tiff(lft_buf* b, lft_tiff_entries ifd0, lft_tiff_entries exif, lft_tiff_entries gps)
{
	const size_t origin = b->len;
	const size_t pointer_count = (exif.len != 0 ? 1u : 0u) + (gps.len != 0 ? 1u : 0u);
	const size_t exif_at = 8 + ifd_total(ifd0, pointer_count);
	const size_t gps_at = exif_at + (exif.len != 0 ? ifd_total(exif, 0) : 0);
	lft_tiff_entry pointers[2];
	size_t n = 0;
	const lft_tiff_entries none = {NULL, 0};

	if (exif.len != 0)
	{
		pointers[n++] = lft_tag_long(0x8769, (uint32_t)exif_at);
	}
	if (gps.len != 0)
	{
		pointers[n++] = lft_tag_long(0x8825, (uint32_t)gps_at);
	}
	lft_put_text(b, "II");
	lft_put_le16(b, 42);
	lft_put_le32(b, 8);
	write_ifd(b, origin, ifd0, pointers, n);
	if (exif.len != 0)
	{
		write_ifd(b, origin, exif, none.p, 0);
	}
	if (gps.len != 0)
	{
		write_ifd(b, origin, gps, none.p, 0);
	}
}

/* ---- XMP, ICC, IPTC ---------------------------------------------------------------------------------------------- */

void lft_xmp_packet(lft_buf* b, const char* attributes, const char* body)
{
	lft_put_text(b, "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
	                "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
	                "<rdf:Description rdf:about=\"\" ");
	lft_put_text(b, attributes);
	lft_put_text(b, ">");
	lft_put_text(b, body);
	lft_put_text(b, "</rdf:Description></rdf:RDF></x:xmpmeta>");
}

void lft_icc_rgb_profile(lft_buf* b)
{
	static const uint8_t d50[] = {0, 0, 0xF6, 0xD6, 0, 1, 0, 0, 0, 0, 0xD3, 0x2D};
	const size_t at = b->len;

	lft_put_zeros(b, 132);
	if (b->failed)
	{
		return;
	}
	b->p[at + 3] = 132;
	b->p[at + 8] = 0x02;
	b->p[at + 9] = 0x10;
	memcpy(b->p + at + 12, "mntrRGB XYZ ", 12);
	memcpy(b->p + at + 36, "acsp", 4);
	memcpy(b->p + at + 68, d50, sizeof d50);
}

void lft_icc_rgb_profile_with_copyright(lft_buf* b, const char* copyright)
{
	const size_t at = b->len;
	size_t tag_size;

	lft_icc_rgb_profile(b);
	lft_put_zeros(b, 12);
	lft_put_text(b, "text");
	lft_put_zeros(b, 4);
	lft_put_text(b, copyright);
	lft_put_u8(b, 0);
	if (b->failed)
	{
		return;
	}
	tag_size = b->len - at - 144;
	while (((b->len - at) & 3u) != 0)
	{
		lft_put_u8(b, 0);
	}
	if (b->failed)
	{
		return;
	}
	memcpy(b->p + at + 132, "cprt", 4);
	lft_patch_be32(b, at, (uint32_t)(b->len - at));
	lft_patch_be32(b, at + 128, 1);
	lft_patch_be32(b, at + 136, 144);
	lft_patch_be32(b, at + 140, (uint32_t)tag_size);
}

void lft_iptc_dataset(lft_buf* b, uint32_t record, uint32_t dataset, const char* text)
{
	const size_t n = strlen(text);
	lft_put_u8(b, 0x1C);
	lft_put_u8(b, record);
	lft_put_u8(b, dataset);
	lft_put_be16(b, (uint32_t)n);
	lft_put(b, dd_view_u8_make((const uint8_t*)text, n));
}

/* ---- Audio ------------------------------------------------------------------------------------------------------- */

void lft_wav(lft_buf* b, uint32_t sample_rate, uint32_t channels, uint32_t bits, uint32_t data_bytes)
{
	const uint32_t block = channels * ((bits + 7) / 8);
	const size_t riff = lft_riff_begin(b, "RIFF");
	size_t fmt;
	size_t data;

	lft_put_text(b, "WAVE");
	fmt = lft_riff_begin(b, "fmt ");
	lft_put_le16(b, 1);
	lft_put_le16(b, channels);
	lft_put_le32(b, sample_rate);
	lft_put_le32(b, sample_rate * block);
	lft_put_le16(b, block);
	lft_put_le16(b, bits);
	lft_riff_end(b, fmt);
	data = lft_riff_begin(b, "data");
	lft_put_zeros(b, data_bytes);
	lft_riff_end(b, data);
	lft_riff_end(b, riff);
}

size_t lft_id3_begin(lft_buf* b)
{
	const size_t begin = b->len;
	lft_put_text(b, "ID3");
	lft_put_u8(b, 3);
	lft_put_u8(b, 0);
	lft_put_u8(b, 0);
	lft_put_be32(b, 0);
	return begin;
}

void lft_id3_text(lft_buf* b, const char* id, const char* text)
{
	const size_t n = strlen(text);
	lft_put(b, dd_view_u8_make((const uint8_t*)id, 4));
	lft_put_be32(b, (uint32_t)n + 1);
	lft_put_be16(b, 0);
	lft_put_u8(b, 0);
	lft_put(b, dd_view_u8_make((const uint8_t*)text, n));
}

void lft_id3_end(lft_buf* b, size_t begin)
{
	const uint32_t size = (uint32_t)(b->len - begin - 10);
	const uint32_t syncsafe = ((size & 0x0FE00000u) << 3) | ((size & 0x001FC000u) << 2) | ((size & 0x00003F80u) << 1) |
	                          (size & 0x0000007Fu);
	lft_patch_be32(b, begin + 6, syncsafe);
}

void lft_mp3_frames(lft_buf* b, size_t count)
{
	size_t i;
	for (i = 0; i < count; ++i)
	{
		lft_put_u8(b, 0xFF);
		lft_put_u8(b, 0xFB);
		lft_put_u8(b, 0x90);
		lft_put_u8(b, 0x00);
		lft_put_zeros(b, 417 - 4);
	}
}

/* ==== The toolkit in the test's arena
   ============================================================================== */

/* The test now running: its arena, its scratch, and the allocator over the arena. One test at a time. */
static struct lft_state
{
	dd_test* t;
	dd_arena arena;
	dd_arena scratch;
	dd_allocator alloc;
	bool open;
} lft_now;

void lft_begin(dd_test* t)
{
	lft_now.t = t;
	dd_arena_init_growable(&lft_now.arena, t->alloc, 65536);
	dd_arena_init_growable(&lft_now.scratch, t->alloc, 65536);
	lft_now.alloc = lf_arena_allocator(&lft_now.arena);
	lft_now.open = true;
}

void lft_end(dd_test* t)
{
	DD_EXPECT(t, !lft_now.arena.failed);
	dd_arena_free(&lft_now.arena);
	dd_arena_free(&lft_now.scratch);
	lft_now.open = false;
	lft_now.t = NULL;
}

dd_arena* lft_arena(void)
{
	return &lft_now.arena;
}

dd_arena* lft_scratch(void)
{
	return &lft_now.scratch;
}

const dd_allocator* lft_alloc(void)
{
	return &lft_now.alloc;
}

dd_pack lft_pack(void)
{
	return dd_pack_alloc(&lft_now.alloc);
}

/* n bytes of the test's arena; null for none, or when it refuses. */
static uint8_t* take(size_t n)
{
	return n == 0 ? NULL : (uint8_t*)dd_arena_alloc_uninit(&lft_now.arena, n, 8);
}

static dd_view_u8 made(const uint8_t* p, size_t n)
{
	return dd_view_u8_make(p, p != NULL ? n : 0);
}

dd_view_u8 lft_bytes(const void* p, size_t n)
{
	uint8_t* out = take(n);
	if (out != NULL && p != NULL)
	{
		memcpy(out, p, n);
	}
	return made(out, n);
}

dd_view_u8 lft_str(const char* text)
{
	return lft_bytes(text, strlen(text));
}

dd_view_u8 lft_lit(const char* text, size_t n)
{
	return lft_bytes(text, n);
}

dd_view_u8 lft_u8s(size_t n, ...)
{
	uint8_t* out = take(n);
	va_list ap;
	size_t i;

	va_start(ap, n);
	for (i = 0; i < n; ++i)
	{
		const int v = va_arg(ap, int);
		if (out != NULL)
		{
			out[i] = (uint8_t)((uint32_t)v & 0xFFu);
		}
	}
	va_end(ap);
	return made(out, n);
}

dd_view_u8 lft_zeros(size_t n)
{
	return lft_fill(n, 0);
}

dd_view_u8 lft_fill(size_t n, uint32_t value)
{
	uint8_t* out = take(n);
	if (out != NULL)
	{
		memset(out, (int)(value & 0xFFu), n);
	}
	return made(out, n);
}

static dd_view_u8 number(uint64_t v, size_t n, bool big)
{
	uint8_t bytes[8];
	size_t i;
	for (i = 0; i < n; ++i)
	{
		const size_t shift = 8 * (big ? n - 1 - i : i);
		bytes[i] = (uint8_t)((v >> shift) & 0xFFu);
	}
	return lft_bytes(bytes, n);
}

dd_view_u8 lft_be16(uint32_t v)
{
	return number(v, 2, true);
}

dd_view_u8 lft_be24(uint32_t v)
{
	return number(v, 3, true);
}

dd_view_u8 lft_be32(uint32_t v)
{
	return number(v, 4, true);
}

dd_view_u8 lft_be64(uint64_t v)
{
	return number(v, 8, true);
}

dd_view_u8 lft_le16(uint32_t v)
{
	return number(v, 2, false);
}

dd_view_u8 lft_le32(uint32_t v)
{
	return number(v, 4, false);
}

dd_view_u8 lft_le64(uint64_t v)
{
	return number(v, 8, false);
}

dd_view_u8 lft_cat(size_t n, ...)
{
	va_list ap;
	va_list again;
	size_t total = 0;
	size_t at = 0;
	size_t i;
	uint8_t* out;

	va_start(ap, n);
	va_copy(again, ap);
	for (i = 0; i < n; ++i)
	{
		total += va_arg(ap, dd_view_u8).len;
	}
	va_end(ap);
	out = take(total);
	for (i = 0; i < n; ++i)
	{
		const dd_view_u8 part = va_arg(again, dd_view_u8);
		if (out != NULL && part.len != 0)
		{
			memcpy(out + at, part.p, part.len);
		}
		at += part.len;
	}
	va_end(again);
	return made(out, total);
}

dd_view_u8 lft_join(const dd_view_u8* parts, size_t n)
{
	size_t total = 0;
	size_t at = 0;
	size_t i;
	uint8_t* out;

	for (i = 0; i < n; ++i)
	{
		total += parts[i].len;
	}
	out = take(total);
	for (i = 0; i < n && out != NULL; ++i)
	{
		if (parts[i].len != 0)
		{
			memcpy(out + at, parts[i].p, parts[i].len);
		}
		at += parts[i].len;
	}
	return made(out, total);
}

dd_view_u8 lft_cut(dd_view_u8 v, size_t n)
{
	return dd_view_u8_make(v.p, n < v.len ? n : v.len);
}

dd_view_u8 lft_from(dd_view_u8 v, size_t at)
{
	return at < v.len ? dd_view_u8_make(v.p + at, v.len - at) : dd_view_u8_make(NULL, 0);
}

dd_slice_u8 lft_dup(dd_view_u8 v)
{
	uint8_t* out = take(v.len);
	if (out != NULL && v.len != 0)
	{
		memcpy(out, v.p, v.len);
	}
	return dd_slice_u8_make(out, out != NULL ? v.len : 0);
}

dd_view_u8 lft_view(dd_slice_u8 s)
{
	return dd_view_u8_make(s.p, s.len);
}

void lft_poke_be32(dd_slice_u8 s, size_t at, uint32_t v)
{
	if (at + 4 <= s.len)
	{
		s.p[at] = (uint8_t)(v >> 24);
		s.p[at + 1] = (uint8_t)((v >> 16) & 0xFFu);
		s.p[at + 2] = (uint8_t)((v >> 8) & 0xFFu);
		s.p[at + 3] = (uint8_t)(v & 0xFFu);
	}
}

void lft_poke_be16(dd_slice_u8 s, size_t at, uint32_t v)
{
	if (at + 2 <= s.len)
	{
		s.p[at] = (uint8_t)((v >> 8) & 0xFFu);
		s.p[at + 1] = (uint8_t)(v & 0xFFu);
	}
}

void lft_poke_le32(dd_slice_u8 s, size_t at, uint32_t v)
{
	if (at + 4 <= s.len)
	{
		s.p[at] = (uint8_t)(v & 0xFFu);
		s.p[at + 1] = (uint8_t)((v >> 8) & 0xFFu);
		s.p[at + 2] = (uint8_t)((v >> 16) & 0xFFu);
		s.p[at + 3] = (uint8_t)(v >> 24);
	}
}

void lft_poke(dd_slice_u8 s, size_t at, uint32_t v)
{
	if (at < s.len)
	{
		s.p[at] = (uint8_t)(v & 0xFFu);
	}
}

dd_view_u8 lft_with_byte(dd_view_u8 v, size_t at, uint32_t value)
{
	const dd_slice_u8 copy = lft_dup(v);
	lft_poke(copy, at, value);
	return lft_view(copy);
}

bool lft_same(dd_view_u8 a, dd_view_u8 b)
{
	return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

bool lft_contains(dd_view_u8 hay, dd_view_u8 needle)
{
	size_t i;
	if (needle.len == 0)
	{
		return true;
	}
	for (i = 0; i + needle.len <= hay.len; ++i)
	{
		if (memcmp(hay.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

dd_string lft_u64_text(uint64_t v)
{
	char digits[24];
	const int n = snprintf(digits, sizeof digits, "%" PRIu64, v);
	return dd_string_of_bytes(lft_bytes(digits, n > 0 ? (size_t)n : 0));
}

dd_string lft_concat(size_t n, ...)
{
	lft_buf out = lft_builder();
	va_list ap;
	size_t i;

	va_start(ap, n);
	for (i = 0; i < n; ++i)
	{
		lft_put(&out, dd_string_bytes(va_arg(ap, dd_string)));
	}
	va_end(ap);
	return dd_string_of_bytes(lft_buf_view(&out));
}

dd_view_string lft_strings(size_t n, ...)
{
	dd_string* out = (dd_string*)dd_arena_array(&lft_now.arena, n, sizeof(dd_string), _Alignof(dd_string));
	dd_view_string list;
	va_list ap;
	size_t i;

	va_start(ap, n);
	for (i = 0; i < n; ++i)
	{
		const char* text = va_arg(ap, const char*);
		if (out != NULL)
		{
			out[i] = dd_string_cstr(text);
		}
	}
	va_end(ap);
	list.p = out;
	list.len = out != NULL ? n : 0;
	return list;
}

lft_buf lft_builder(void)
{
	lft_buf b;
	lft_buf_init(&b, &lft_now.alloc);
	return b;
}

/* ---- Blocks, files and fixtures
   ----------------------------------------------------------------------------------- */

bool lft_texts_are_list(dd_test* t, const dd_block* block, dd_span refs, const char* const* expected, size_t n)
{
	const lf_ref_list list = lf_block_ref_list(block, refs);
	size_t i;
	bool ok = DD_EXPECT_EQ_U64(t, n, list.len);
	for (i = 0; ok && i < n; ++i)
	{
		ok = DD_EXPECT_STR(t, expected[i], dd_string_of_bytes(dd_block_bytes(block, list.p[i])));
	}
	return ok;
}

bool lft_texts_are(dd_test* t, const dd_block* block, dd_span refs, size_t n, ...)
{
	const char* expected[64];
	va_list ap;
	size_t i;

	va_start(ap, n);
	for (i = 0; i < n && i < 64; ++i)
	{
		expected[i] = va_arg(ap, const char*);
	}
	va_end(ap);
	return lft_texts_are_list(t, block, refs, expected, n < 64 ? n : 64);
}

const dd_file_reader* lft_reader(dd_view_u8 bytes)
{
	static lft_file none;
	lft_file* f = (lft_file*)dd_arena_alloc(&lft_now.arena, sizeof(lft_file), _Alignof(lft_file));
	if (f == NULL)
	{
		lft_file_init(&none, dd_view_u8_make(NULL, 0));
		return &none.reader;
	}
	lft_file_init(f, bytes);
	return &f->reader;
}

void lft_mfile_init(lft_mfile* f, dd_view_u8 contents)
{
	dd_memory_file_growable(&f->memory, &lft_now.arena);
	if (contents.len != 0)
	{
		(void)dd_memory_file_write_at(&f->memory, 0, contents);
	}
	f->reader = dd_memory_file_reader(&f->memory);
	f->writer = dd_memory_file_writer(&f->memory);
}

dd_view_u8 lft_mfile_bytes(const lft_mfile* f)
{
	return dd_memory_file_bytes(&f->memory);
}

bool lft_fixture(dd_test* t, const char* name, dd_view_u8* out)
{
	uint32_t failures;

	out->p = NULL;
	out->len = 0;
	if (t->data_dir == NULL)
	{
		dd_test_skip(t, "the run has no --data folder");
		return false;
	}
	failures = t->failures;
	*out = dd_test_fixture(t, name);
	return t->failures == failures;
}

/* ---- Scans, packets and properties
   -------------------------------------------------------------------------------- */

lf_scan_options lft_options(lf_scan_intent intent)
{
	lf_scan_options o;
	memset(&o, 0, sizeof o);
	o.intent = intent;
	o.limits = lf_scan_limits_default();
	return o;
}

lf_scan_record lft_scan(dd_test* t, dd_view_u8 file, const lf_scan_options* options)
{
	lf_scan_record r;
	memset(&r, 0, sizeof r);
	if (!DD_EXPECT_OK(t, lf_scan(lft_reader(file), options, &lft_now.scratch, &r, NULL)))
	{
		memset(&r, 0, sizeof r);
	}
	return r;
}

const lf_scan_parts* lft_scan_pack(dd_test* t, dd_view_u8 file, const lf_scan_options* options)
{
	dd_pack pack = lft_pack();
	const lf_scan_parts* out = NULL;
	return DD_EXPECT_OK(t, lf_scan_pack(lft_reader(file), options, &lft_now.scratch, &pack, &out, NULL)) ? out : NULL;
}

const lf_media_scan_result* lft_scan_media(dd_test* t, dd_view_u8 file, const lf_scan_options* options)
{
	dd_pack pack = lft_pack();
	const lf_media_scan_result* out = NULL;
	return DD_EXPECT_OK(t, lf_scan_media(lft_reader(file), options, &lft_now.scratch, &pack, &out, NULL)) ? out : NULL;
}

const lf_properties_result* lft_read_properties(dd_test* t, dd_view_u8 file)
{
	dd_pack pack = lft_pack();
	const lf_properties_result* out = NULL;
	return DD_EXPECT_OK(t, lf_read_properties(lft_reader(file), NULL, &lft_now.scratch, &pack, &out, NULL)) ? out
	                                                                                                        : NULL;
}

const lf_packet_result* lft_read_packet(dd_test* t, dd_view_u8 file)
{
	dd_pack pack = lft_pack();
	const lf_packet_result* out = NULL;
	return DD_EXPECT_OK(t, lf_read_packet(lft_reader(file), NULL, &lft_now.alloc, &lft_now.scratch, &pack, &out, NULL))
	           ? out
	           : NULL;
}

dd_view_u8 lft_packet_bytes(dd_test* t, dd_view_u8 file)
{
	const lf_packet_result* p = lft_read_packet(t, file);
	return p != NULL ? dd_block_bytes(&p->block, p->packet) : dd_view_u8_make(NULL, 0);
}

/* ---- Media scans, never null
   ---------------------------------------------------------------------------------------- */

static const lf_media_scan_result no_media_scan = {0};
static const lf_media_stream no_media_stream = {0};

const lf_media_scan_result* lft_media(dd_test* t, dd_view_u8 file, lf_scan_intent intent)
{
	const lf_scan_options options = lft_options(intent);
	const lf_media_scan_result* m = lft_scan_media(t, file, &options);
	return m != NULL ? m : &no_media_scan;
}

dd_string lft_media_text(const lf_media_scan_result* m, dd_ref ref)
{
	return lft_block_text(&m->block, ref);
}

const lf_media_stream* lft_media_stream(const lf_media_scan_result* m, size_t index)
{
	const lf_media_stream_list streams = lf_media_scan_streams(m);
	return index < streams.len ? &streams.p[index] : &no_media_stream;
}

static dd_string tag_value_in(const lf_media_scan_result* m, lf_media_tag_list tags, const char* key)
{
	const dd_string want = dd_string_cstr(key);
	size_t i;
	for (i = 0; i < tags.len; ++i)
	{
		if (dd_string_eq(lft_block_text(&m->block, tags.p[i].key), want))
		{
			return lft_block_text(&m->block, tags.p[i].value);
		}
	}
	return dd_string_make(NULL, 0);
}

dd_string lft_media_tag(const lf_media_scan_result* m, const char* key)
{
	return tag_value_in(m, lf_media_scan_tags(m), key);
}

dd_string lft_stream_tag(const lf_media_scan_result* m, const lf_media_stream* stream, const char* key)
{
	return tag_value_in(m, lf_block_media_tags(&m->block, stream->tags), key);
}

size_t lft_media_tag_count(const lf_media_scan_result* m, const char* key)
{
	const lf_media_tag_list tags = lf_media_scan_tags(m);
	const dd_string want = dd_string_cstr(key);
	size_t n = 0;
	size_t i;
	for (i = 0; i < tags.len; ++i)
	{
		n += dd_string_eq(lft_block_text(&m->block, tags.p[i].key), want) ? 1u : 0u;
	}
	return n;
}

bool lft_near(double a, double b)
{
	const double d = a - b;
	return d < 1e-6 && d > -1e-6;
}

lf_xmp_meta* lft_xmp(dd_test* t)
{
	lf_xmp_meta* meta = NULL;
	return DD_EXPECT_OK(t, lf_xmp_meta_create(&lft_now.alloc, &meta)) ? meta : NULL;
}

lf_xmp_meta* lft_xmp_parsed(dd_test* t, dd_string text)
{
	lf_xmp_meta* meta = lft_xmp(t);
	if (meta != NULL)
	{
		(void)lf_xmp_meta_parse(meta, text);
	}
	return meta;
}

dd_string lft_serialized(const lf_xmp_meta* meta, const lf_xmp_serialize_options* options)
{
	dd_pack pack = lft_pack();
	const lf_xmp_text* text = NULL;
	if (lf_xmp_serialize(meta, options, &lft_now.scratch, &pack, &text, NULL) != DD_OK)
	{
		return dd_string_make(NULL, 0);
	}
	return lft_block_text(&text->block, text->text);
}

dd_image_view lft_view_of(const void* pixels, size_t stride, uint32_t width, uint32_t height, dd_pixel_format format,
                          dd_orientation orientation)
{
	dd_image_view v;
	memset(&v, 0, sizeof v);
	v.pixels = (const uint8_t*)pixels;
	v.stride = (ptrdiff_t)stride;
	v.width = (int32_t)width;
	v.height = (int32_t)height;
	v.format = format;
	v.orientation = orientation;
	return v;
}

dd_view_u8 lft_utf16le(const char* text)
{
	return lf_text_utf16le(&lft_now.arena, lft_text(text));
}

/* ---- Still images
   ------------------------------------------------------------------------------------------------- */

static void put_segment(lft_buf* b, uint32_t marker, dd_view_u8 payload)
{
	lft_put_u8(b, 0xFF);
	lft_put_u8(b, marker);
	lft_put_be16(b, (uint32_t)payload.len + 2);
	lft_put(b, payload);
}

dd_view_u8 lft_jpeg_of(const lft_segment* segments, size_t count, uint32_t fill)
{
	lft_buf j = lft_builder();
	size_t i;

	lft_put_u8(&j, 0xFF);
	lft_put_u8(&j, 0xD8);
	for (i = 0; i < count; ++i)
	{
		put_segment(&j, segments[i].marker, segments[i].payload);
	}
	put_segment(&j, 0xDB, lft_text("tables"));
	put_segment(&j, 0xC0, lft_text("frame"));
	put_segment(&j, 0xDA, lft_text("scan"));
	lft_put_u8(&j, fill);
	lft_put_u8(&j, 0xFF);
	lft_put_u8(&j, 0x00);
	lft_put_u8(&j, fill);
	lft_put_u8(&j, 0xFF);
	lft_put_u8(&j, 0xD0);
	lft_put_u8(&j, fill);
	lft_put_u8(&j, 0xFF);
	lft_put_u8(&j, 0xD9);
	return lft_buf_view(&j);
}

size_t lft_jpeg_segments(dd_view_u8 jpeg, lft_segment* out, size_t cap)
{
	size_t at = 2;
	size_t n = 0;

	while (at + 4 <= jpeg.len && jpeg.p[at] == 0xFF && jpeg.p[at + 1] != 0xDA && jpeg.p[at + 1] != 0xD9)
	{
		const size_t length = (size_t)jpeg.p[at + 2] << 8 | jpeg.p[at + 3];
		if (length < 2 || at + 2 + length > jpeg.len)
		{
			break;
		}
		if (n < cap)
		{
			out[n].marker = jpeg.p[at + 1];
			out[n].payload = dd_view_u8_make(jpeg.p + at + 4, length - 2);
		}
		++n;
		at += 2 + length;
	}
	return n;
}

dd_view_u8 lft_png_chunk_of(const char* type, dd_view_u8 data, bool damage)
{
	lft_buf p = lft_builder();
	size_t start;

	lft_put_be32(&p, (uint32_t)data.len);
	start = p.len;
	lft_put(&p, dd_view_u8_make((const uint8_t*)type, 4));
	lft_put(&p, data);
	if (!p.failed)
	{
		uint32_t crc = crc32_of(dd_view_u8_make(p.p + start, p.len - start));
		if (damage)
		{
			crc ^= 1u;
		}
		lft_put_be32(&p, crc);
	}
	return lft_buf_view(&p);
}

dd_view_u8 lft_png_ihdr(uint32_t width, uint32_t height, uint32_t colour_type)
{
	return lft_cat(4, lft_be32(width), lft_be32(height), lft_u8s(2, 8, (int)colour_type), lft_zeros(3));
}

dd_view_u8 lft_png_signature(void)
{
	return lft_u8s(8, 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A);
}

dd_view_u8 lft_riff_chunk_of(const char* fourcc, dd_view_u8 data)
{
	return lft_cat(4, lft_lit(fourcc, 4), lft_le32((uint32_t)data.len), data, lft_zeros(data.len & 1u));
}

dd_view_u8 lft_finish_riff(dd_view_u8 body)
{
	return lft_cat(4, lft_str("RIFF"), lft_le32((uint32_t)body.len + 4), lft_str("WEBP"), body);
}

dd_view_u8 lft_vp8_frame(uint32_t width, uint32_t height)
{
	/* Key frame, version 0, shown, first partition 16 bytes. */
	const uint32_t bits = 0u | (0u << 1) | (1u << 4) | (16u << 5);
	return lft_cat(5, lft_u8s(3, (int)(bits & 0xFFu), (int)((bits >> 8) & 0xFFu), (int)(bits >> 16)),
	               lft_u8s(3, 0x9D, 0x01, 0x2A), lft_le16(width), lft_le16(height), lft_zeros(200));
}

dd_view_u8 lft_vp8l_frame(uint32_t width, uint32_t height, bool alpha)
{
	const uint32_t bits = (width - 1) | (height - 1) << 14 | (alpha ? 1u : 0u) << 28;
	return lft_cat(3, lft_u8s(1, 0x2F), lft_le32(bits), lft_zeros(8));
}

dd_view_u8 lft_vp8x(uint32_t flags, uint32_t width, uint32_t height)
{
	const uint32_t w = width - 1;
	const uint32_t h = height - 1;
	return lft_cat(3, lft_le32(flags), lft_u8s(3, (int)(w & 0xFFu), (int)((w >> 8) & 0xFFu), (int)((w >> 16) & 0xFFu)),
	               lft_u8s(3, (int)(h & 0xFFu), (int)((h >> 8) & 0xFFu), (int)((h >> 16) & 0xFFu)));
}

dd_view_u8 lft_xmp_packet_of(const char* description)
{
	return lft_cat(3,
	               lft_str("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
	                       "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"),
	               lft_str(description), lft_str("</rdf:RDF></x:xmpmeta>"));
}

dd_view_u8 lft_xmp_app1(const char* description)
{
	return lft_cat(2, lft_lit("http://ns.adobe.com/xap/1.0/\0", 29), lft_xmp_packet_of(description));
}

dd_string lft_ultra_hdr_primary_description(size_t length)
{
	return lft_concat(3,
	                  dd_string_cstr(
						  "<rdf:Description rdf:about=\"\" xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" "
						  "xmlns:Container=\"http://ns.google.com/photos/1.0/container/\" "
						  "xmlns:Item=\"http://ns.google.com/photos/1.0/container/item/\" hdrgm:Version=\"1.0\">"
						  "<Container:Directory><rdf:Seq>"
						  "<rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"Primary\" "
						  "Item:Mime=\"image/jpeg\"/></rdf:li>"
						  "<rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"GainMap\" "
						  "Item:Mime=\"image/jpeg\" Item:Length=\""),
	                  lft_u64_text((uint64_t)length),
	                  dd_string_cstr("\"/></rdf:li></rdf:Seq></Container:Directory></rdf:Description>"));
}

const char lft_gain_map_description[] =
	"<rdf:Description rdf:about=\"\" xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" "
	"hdrgm:Version=\"1.0\" hdrgm:GainMapMax=\"2.5\" hdrgm:HDRCapacityMax=\"2.5\"/>";

dd_view_u8 lft_iso_gain_map_app2(dd_view_u8 metadata)
{
	return lft_cat(2, lft_lit("urn:iso:std:iso:ts:21496:-1\0", 28), metadata);
}

dd_view_u8 lft_big_endian_orientation_tiff(uint32_t orientation)
{
	return lft_cat(11, lft_str("MM"), lft_be16(42), lft_be32(8), lft_be16(1), lft_be16(0x0112), lft_be16(3),
	               lft_be32(1), lft_be16(orientation), lft_be16(0), lft_be32(0), lft_zeros(8));
}

dd_view_u8 lft_icc_rgb(void)
{
	static const uint8_t d50[] = {0, 0, 0xF6, 0xD6, 0, 1, 0, 0, 0, 0, 0xD3, 0x2D};
	const dd_slice_u8 icc = lft_dup(lft_zeros(132));
	if (icc.len == 132)
	{
		icc.p[3] = 132;
		icc.p[8] = 0x02;
		icc.p[9] = 0x10;
		memcpy(icc.p + 12, "mntrRGB XYZ ", 12);
		memcpy(icc.p + 36, "acsp", 4);
		memcpy(icc.p + 68, d50, sizeof d50);
	}
	return lft_view(icc);
}

dd_view_u8 lft_icc_rgb_with_copyright(void)
{
	static const char copyright[] =
		"Copyright 2026 Example. This RGB profile retains a standard copyright tag while testing "
		"lossless metadata transfer between independent image encoders and decoders.";
	const dd_view_u8 head = lft_cat(3, lft_icc_rgb(), lft_zeros(12), lft_u8s(8, 't', 'e', 'x', 't', 0, 0, 0, 0));
	const dd_view_u8 body = lft_cat(2, head, lft_lit(copyright, sizeof copyright));
	const size_t tag_size = body.len - 144;
	const dd_slice_u8 icc = lft_dup(lft_cat(2, body, lft_zeros((4 - body.len % 4) % 4)));
	if (icc.len >= 144)
	{
		memcpy(icc.p + 132, "cprt", 4);
		lft_poke_be32(icc, 0, (uint32_t)icc.len);
		lft_poke_be32(icc, 128, 1);
		lft_poke_be32(icc, 136, 144);
		lft_poke_be32(icc, 140, (uint32_t)tag_size);
	}
	return lft_view(icc);
}

/* ---- ISO base media and HEIF
   -------------------------------------------------------------------------------------- */

dd_view_u8 lft_iso_box(const char* type, dd_view_u8 payload)
{
	return lft_cat(3, lft_be32((uint32_t)payload.len + 8), lft_lit(type, 4), payload);
}

dd_view_u8 lft_iso_full_box(const char* type, uint32_t version, uint32_t flags, dd_view_u8 payload)
{
	return lft_iso_box(type, lft_cat(3, lft_u8s(1, (int)version), lft_be24(flags), payload));
}

dd_view_u8 lft_ispe(uint32_t width, uint32_t height)
{
	return lft_iso_full_box("ispe", 0, 0, lft_cat(2, lft_be32(width), lft_be32(height)));
}

dd_view_u8 lft_hvcc(uint32_t chroma, uint32_t luma_bits, uint32_t chroma_bits)
{
	return lft_iso_box("hvcC", lft_cat(10, lft_u8s(2, 1, 1), lft_be32(0x60000000u), lft_zeros(6), lft_u8s(1, 90),
	                                   lft_be16(0xF000), lft_u8s(1, 0xFC),
	                                   lft_u8s(3, (int)(0xFCu | chroma), (int)(0xF8u | (luma_bits - 8)),
	                                           (int)(0xF8u | (chroma_bits - 8))),
	                                   lft_be16(0), lft_u8s(1, 0x0F), lft_u8s(1, 0)));
}

void lft_heif_spec_init(lft_heif_spec* s)
{
	memset(s, 0, sizeof *s);
	s->major = "heic";
	s->brands[0] = "mif1";
	s->brands[1] = "heic";
	s->brand_count = 2;
	s->primary = 1;
	s->iloc_version = 1;
	s->iloc_bases = true;
}

uint32_t lft_heif_add_property(lft_heif_spec* s, dd_view_u8 box)
{
	if (s->property_count < sizeof s->properties / sizeof s->properties[0])
	{
		s->properties[s->property_count++] = box;
	}
	return (uint32_t)s->property_count;
}

lft_heif_item* lft_heif_add_item(lft_heif_spec* s, lft_heif_item item)
{
	if (s->item_count >= LFT_HEIF_MAX)
	{
		return &s->items[LFT_HEIF_MAX - 1];
	}
	s->items[s->item_count] = item;
	return &s->items[s->item_count++];
}

void lft_heif_item_property(lft_heif_item* item, uint32_t index, bool essential)
{
	if (item->property_count < LFT_HEIF_MAX)
	{
		item->property_index[item->property_count] = index;
		item->property_essential[item->property_count] = essential;
		++item->property_count;
	}
}

lft_heif_reference* lft_heif_add_reference(lft_heif_spec* s, const char* type, uint32_t from, size_t n, ...)
{
	lft_heif_reference* r = &s->references[s->reference_count < LFT_HEIF_MAX ? s->reference_count : LFT_HEIF_MAX - 1];
	va_list ap;
	size_t i;

	memset(r, 0, sizeof *r);
	r->type = type;
	r->from = from;
	va_start(ap, n);
	for (i = 0; i < n && i < LFT_HEIF_MAX; ++i)
	{
		r->to[i] = va_arg(ap, uint32_t);
	}
	va_end(ap);
	r->to_count = n < LFT_HEIF_MAX ? n : LFT_HEIF_MAX;
	if (s->reference_count < LFT_HEIF_MAX)
	{
		++s->reference_count;
	}
	return r;
}

lft_heif_item lft_image_item(uint32_t id, const char* type)
{
	lft_heif_item item;
	memset(&item, 0, sizeof item);
	item.id = id;
	item.type = type;
	item.data = lft_fill(32, 0x55);
	item.extents = 1;
	return item;
}

lft_heif_item lft_exif_item(uint32_t id, uint32_t orientation)
{
	lft_heif_item item;
	memset(&item, 0, sizeof item);
	item.id = id;
	item.type = "Exif";
	item.data = lft_cat(3, lft_be32(6), lft_lit("Exif\0\0", 6), lft_big_endian_orientation_tiff(orientation));
	item.extents = 1;
	return item;
}

lft_heif_item lft_mime_item(uint32_t id, const char* content_type, const char* text)
{
	lft_heif_item item;
	memset(&item, 0, sizeof item);
	item.id = id;
	item.type = "mime";
	item.content_type = content_type;
	item.data = lft_str(text);
	item.extents = 1;
	return item;
}

void lft_simple_heic(lft_heif_spec* s, size_t n_extra, const dd_view_u8* extra)
{
	lft_heif_item* item;
	size_t i;

	lft_heif_spec_init(s);
	(void)lft_heif_add_property(s, lft_ispe(640, 480));
	(void)lft_heif_add_property(s, lft_hvcc(1, 8, 8));
	item = lft_heif_add_item(s, lft_image_item(1, "hvc1"));
	lft_heif_item_property(item, 1, false);
	lft_heif_item_property(item, 2, true);
	for (i = 0; i < n_extra; ++i)
	{
		lft_heif_item_property(item, lft_heif_add_property(s, extra[i]), false);
	}
}

dd_view_u8 lft_make_heif_meta(const lft_heif_spec* s, uint32_t mdat_payload)
{
	lft_buf iinf = lft_builder();
	lft_buf iloc = lft_builder();
	lft_buf idat = lft_builder();
	lft_buf ipco = lft_builder();
	lft_buf ipma = lft_builder();
	lft_buf iref = lft_builder();
	lft_buf meta = lft_builder();
	uint32_t mdat_at = 0;
	uint32_t idat_at = 0;
	dd_view_u8 payload;
	size_t i;
	size_t e;

	lft_put_be16(&iinf, (uint32_t)s->item_count);
	for (i = 0; i < s->item_count; ++i)
	{
		const lft_heif_item* item = &s->items[i];
		lft_buf infe = lft_builder();
		lft_put_be16(&infe, item->id);
		lft_put_be16(&infe, 0);
		lft_put(&infe, lft_lit(item->type, 4));
		lft_put_u8(&infe, 0);
		if (strcmp(item->type, "mime") == 0)
		{
			lft_put_text(&infe, item->content_type != NULL ? item->content_type : "");
			lft_put_u8(&infe, 0);
			lft_put_text(&infe, item->content_encoding != NULL ? item->content_encoding : "");
			lft_put_u8(&infe, 0);
		}
		lft_put(&iinf, lft_iso_full_box("infe", 2, item->hidden ? 1u : 0u, lft_buf_view(&infe)));
	}

	/* Four-byte offsets and lengths, with four-byte base offsets unless they are left out. */
	lft_put_u8(&iloc, 0x44);
	lft_put_u8(&iloc, s->iloc_bases ? 0x40u : 0x00u);
	if (s->iloc_version < 2)
	{
		lft_put_be16(&iloc, (uint32_t)s->item_count);
	}
	else
	{
		lft_put_be32(&iloc, (uint32_t)s->item_count);
	}
	for (i = 0; i < s->item_count; ++i)
	{
		const lft_heif_item* item = &s->items[i];
		const size_t extents = item->extents != 0 ? item->extents : 1;
		const uint32_t base = item->in_idat ? 0 : mdat_payload;
		uint32_t* at = item->in_idat ? &idat_at : &mdat_at;
		const uint32_t size = (uint32_t)item->data.len;

		if (s->iloc_version < 2)
		{
			lft_put_be16(&iloc, item->id);
		}
		else
		{
			lft_put_be32(&iloc, item->id);
		}
		if (s->iloc_version >= 1)
		{
			lft_put_be16(&iloc, item->in_idat ? 1u : 0u);
		}
		lft_put_be16(&iloc, 0);
		if (s->iloc_bases)
		{
			lft_put_be32(&iloc, base);
		}
		lft_put_be16(&iloc, (uint32_t)extents);
		for (e = 0; e < extents; ++e)
		{
			const uint32_t begin = (uint32_t)((uint64_t)size * e / extents);
			const uint32_t end = (uint32_t)((uint64_t)size * (e + 1) / extents);
			const uint32_t where = item->has_idat_offset ? item->idat_offset : *at;
			lft_put_be32(&iloc, (s->iloc_bases ? 0u : base) + where + begin);
			lft_put_be32(&iloc, end - begin);
		}
		if (item->in_idat)
		{
			lft_put(&idat, item->data);
		}
		*at += size;
	}

	for (i = 0; i < s->property_count; ++i)
	{
		lft_put(&ipco, s->properties[i]);
	}

	lft_put_be32(&ipma, (uint32_t)s->item_count);
	for (i = 0; i < s->item_count; ++i)
	{
		const lft_heif_item* item = &s->items[i];
		lft_put_be16(&ipma, item->id);
		lft_put_u8(&ipma, (uint32_t)item->property_count);
		for (e = 0; e < item->property_count; ++e)
		{
			lft_put_u8(&ipma, (item->property_essential[e] ? 0x80u : 0u) | item->property_index[e]);
		}
	}

	for (i = 0; i < s->reference_count; ++i)
	{
		const lft_heif_reference* r = &s->references[i];
		lft_buf entry = lft_builder();
		lft_put_be16(&entry, r->from);
		lft_put_be16(&entry, (uint32_t)r->to_count);
		for (e = 0; e < r->to_count; ++e)
		{
			lft_put_be16(&entry, r->to[e]);
		}
		lft_put(&iref, lft_iso_box(r->type, lft_buf_view(&entry)));
	}

	lft_put(&meta,
	        lft_iso_full_box("hdlr", 0, 0, lft_cat(4, lft_be32(0), lft_str("pict"), lft_zeros(12), lft_u8s(1, 0))));
	lft_put(&meta, lft_iso_full_box("pitm", 0, 0, lft_be16(s->primary)));
	lft_put(&meta, lft_iso_full_box("iinf", 0, 0, lft_buf_view(&iinf)));
	lft_put(&meta, lft_iso_full_box("iloc", s->iloc_version, 0, lft_buf_view(&iloc)));
	lft_put(&meta, lft_iso_box("iprp", lft_cat(2, lft_iso_box("ipco", lft_buf_view(&ipco)),
	                                           lft_iso_full_box("ipma", 0, 0, lft_buf_view(&ipma)))));
	if (s->reference_count != 0)
	{
		lft_put(&meta, lft_iso_full_box("iref", 0, 0, lft_buf_view(&iref)));
	}
	if (idat.len != 0)
	{
		lft_put(&meta, lft_iso_box("idat", lft_buf_view(&idat)));
	}
	for (i = 0; i < s->meta_box_count; ++i)
	{
		lft_put(&meta, s->meta_boxes[i]);
	}

	payload = lft_cat(2, lft_be32(0), lft_buf_view(&meta));
	if (s->large_meta_header)
	{
		return lft_cat(5, lft_be32(1), lft_str("meta"), lft_be32(0), lft_be32((uint32_t)payload.len + 16), payload);
	}
	return lft_iso_box("meta", payload);
}

dd_view_u8 lft_make_heif(const lft_heif_spec* s)
{
	lft_buf ftyp_payload = lft_builder();
	lft_buf mdat_payload = lft_builder();
	dd_view_u8 ftyp;
	dd_view_u8 mdat;
	dd_view_u8 probe;
	dd_view_u8 meta;
	uint32_t mdat_payload_at;
	size_t i;

	lft_put_text(&ftyp_payload, s->major);
	lft_put_be32(&ftyp_payload, 0);
	for (i = 0; i < s->brand_count; ++i)
	{
		lft_put_text(&ftyp_payload, s->brands[i]);
	}
	ftyp = lft_iso_box("ftyp", lft_buf_view(&ftyp_payload));

	for (i = 0; i < s->item_count; ++i)
	{
		if (!s->items[i].in_idat)
		{
			lft_put(&mdat_payload, s->items[i].data);
		}
	}
	mdat = s->mdat_to_end ? lft_cat(3, lft_be32(0), lft_str("mdat"), lft_buf_view(&mdat_payload))
	                      : lft_iso_box("mdat", lft_buf_view(&mdat_payload));

	/* The meta box's size does not depend on the offsets it holds, so it is built twice. */
	probe = lft_make_heif_meta(s, 0);
	mdat_payload_at = (uint32_t)(ftyp.len + s->before_meta.len + (s->mdat_first ? 0 : probe.len) + 8);
	meta = lft_make_heif_meta(s, mdat_payload_at);
	return s->mdat_first ? lft_cat(5, ftyp, s->before_meta, mdat, meta, s->after_mdat)
	                     : lft_cat(5, ftyp, s->before_meta, meta, mdat, s->after_mdat);
}

/* ---- JPEG XL
   ------------------------------------------------------------------------------------------------------- */

void lft_bits_init(lft_bits* w)
{
	w->b = lft_builder();
	w->bits = 0;
}

void lft_bits_put(lft_bits* w, uint64_t value, uint32_t count)
{
	uint32_t i;
	for (i = 0; i < count; ++i, ++w->bits)
	{
		if (w->bits % 8 == 0)
		{
			lft_put_u8(&w->b, 0);
		}
		if (!w->b.failed && w->b.len != 0)
		{
			w->b.p[w->b.len - 1] = (uint8_t)(w->b.p[w->b.len - 1] | (((value >> i) & 1u) << (w->bits % 8)));
		}
	}
}

void lft_bits_pad(lft_bits* w)
{
	while (w->bits % 8 != 0)
	{
		lft_bits_put(w, 0, 1);
	}
}

dd_view_u8 lft_bits_view(const lft_bits* w)
{
	return lft_buf_view(&w->b);
}

/* ---- Codec headers
   -------------------------------------------------------------------------------------------------- */

lft_msb lft_msb_begin(void)
{
	lft_msb w;
	w.b = lft_builder();
	w.count = 0;
	return w;
}

void lft_msb_put(lft_msb* w, uint64_t value, uint32_t n)
{
	uint32_t i;
	for (i = n; i > 0; --i, ++w->count)
	{
		if (w->count % 8 == 0)
		{
			lft_put_u8(&w->b, 0);
		}
		if ((value >> (i - 1) & 1) != 0 && !w->b.failed)
		{
			w->b.p[w->b.len - 1] = (uint8_t)(w->b.p[w->b.len - 1] | 0x80u >> w->count % 8);
		}
	}
}

void lft_msb_ue(lft_msb* w, uint32_t value)
{
	const uint64_t coded = (uint64_t)value + 1;
	uint32_t width = 0;
	while (coded >> width != 0)
	{
		++width;
	}
	lft_msb_put(w, 0, width - 1);
	lft_msb_put(w, coded, width);
}

void lft_msb_align(lft_msb* w)
{
	while (w->count % 8 != 0)
	{
		lft_msb_put(w, 0, 1);
	}
}

void lft_msb_trailing(lft_msb* w)
{
	lft_msb_put(w, 1, 1);
	lft_msb_align(w);
}

dd_view_u8 lft_msb_view(const lft_msb* w)
{
	return lft_buf_view(&w->b);
}

dd_view_u8 lft_annexb(dd_view_u8 nal)
{
	lft_buf out = lft_builder();
	uint32_t zeros = 0;
	size_t i;

	lft_put_be32(&out, 1);
	for (i = 0; i < nal.len; ++i)
	{
		const uint8_t v = nal.p[i];
		if (zeros >= 2 && v <= 3)
		{
			lft_put_u8(&out, 3);
			zeros = 0;
		}
		lft_put_u8(&out, v);
		zeros = v == 0 ? zeros + 1 : 0;
	}
	return lft_buf_view(&out);
}

lft_jxl_header lft_jxl_header_default(void)
{
	lft_jxl_header h;
	memset(&h, 0, sizeof h);
	h.width = 64;
	h.height = 48;
	h.orientation = 1;
	h.name_length = 48;
	return h;
}

dd_view_u8 lft_codestream(const lft_jxl_header* h)
{
	lft_bits w;
	uint32_t c;
	uint32_t i;

	lft_bits_init(&w);
	lft_bits_put(&w, 0xFF, 8);
	lft_bits_put(&w, 0x0A, 8);
	if (h->small)
	{
		lft_bits_put(&w, 1, 1);
		lft_bits_put(&w, h->height / 8 - 1, 5);
		lft_bits_put(&w, 0, 3);
		lft_bits_put(&w, h->width / 8 - 1, 5);
	}
	else
	{
		lft_bits_put(&w, 0, 1);
		lft_bits_put(&w, 1, 2);
		lft_bits_put(&w, h->height - 1, 13);
		lft_bits_put(&w, 0, 3);
		lft_bits_put(&w, 1, 2);
		lft_bits_put(&w, h->width - 1, 13);
	}

	/* Not all default, with the extra fields: the orientation, and no size, preview or animation. */
	lft_bits_put(&w, 0, 1);
	lft_bits_put(&w, 1, 1);
	lft_bits_put(&w, h->orientation - 1, 3);
	lft_bits_put(&w, 0, 1);
	lft_bits_put(&w, 0, 1);
	lft_bits_put(&w, 0, 1);
	/* Eight-bit integer samples, and the modular buffer flag. */
	lft_bits_put(&w, 0, 1);
	lft_bits_put(&w, 0, 2);
	lft_bits_put(&w, 1, 1);

	if (h->named_channels > 0)
	{
		/* Alpha, eight bits, full size, and a name of 48 to 1071 bytes. */
		lft_bits_put(&w, 3, 2);
		lft_bits_put(&w, h->named_channels - 1, 12);
		for (c = 0; c < h->named_channels; ++c)
		{
			lft_bits_put(&w, 0, 1);
			lft_bits_put(&w, 0, 2);
			lft_bits_put(&w, 0, 1);
			lft_bits_put(&w, 0, 2);
			lft_bits_put(&w, 0, 2);
			lft_bits_put(&w, 3, 2);
			lft_bits_put(&w, h->name_length - 48, 10);
			for (i = 0; i < h->name_length; ++i)
			{
				lft_bits_put(&w, 'a' + i % 26, 8);
			}
			lft_bits_put(&w, 0, 1);
		}
	}
	else if (h->alpha)
	{
		/* One extra channel: alpha, eight bits, full size, unnamed. */
		lft_bits_put(&w, 1, 2);
		lft_bits_put(&w, 0, 1);
		lft_bits_put(&w, 0, 2);
		lft_bits_put(&w, 0, 1);
		lft_bits_put(&w, 0, 2);
		lft_bits_put(&w, 0, 2);
		lft_bits_put(&w, 0, 2);
		lft_bits_put(&w, h->premultiplied ? 1u : 0u, 1);
	}
	else
	{
		lft_bits_put(&w, 0, 2);
	}

	lft_bits_put(&w, 1, 1);
	if (h->grey)
	{
		/* Grey, D65, the sRGB transfer function, relative intent. */
		lft_bits_put(&w, 0, 1);
		lft_bits_put(&w, 0, 1);
		lft_bits_put(&w, 1, 2);
		lft_bits_put(&w, 1, 2);
		lft_bits_put(&w, 0, 1);
		lft_bits_put(&w, 2, 2);
		lft_bits_put(&w, 13 - 2, 4);
		lft_bits_put(&w, 1, 2);
	}
	else
	{
		lft_bits_put(&w, 1, 1);
	}

	/* Default tone mapping, no extensions, default transform data. */
	lft_bits_put(&w, 1, 1);
	lft_bits_put(&w, 0, 2);
	lft_bits_put(&w, 1, 1);
	lft_bits_pad(&w);
	return lft_cat(2, lft_bits_view(&w), lft_fill(48, 0x5A));
}

dd_view_u8 lft_jxl_signature(void)
{
	return lft_u8s(12, 0, 0, 0, 0x0C, 'J', 'X', 'L', ' ', 0x0D, 0x0A, 0x87, 0x0A);
}

dd_view_u8 lft_jxl_ftyp(void)
{
	return lft_iso_box("ftyp", lft_cat(3, lft_str("jxl "), lft_be32(0), lft_str("jxl ")));
}

dd_view_u8 lft_jxlp(uint32_t index, bool last, dd_view_u8 part)
{
	return lft_iso_box("jxlp", lft_cat(2, lft_be32(index | (last ? 0x80000000u : 0u)), part));
}

dd_view_u8 lft_brob(const char* type, dd_view_u8 contents)
{
	return lft_iso_box("brob", lft_cat(3, lft_lit(type, 4), lft_str("Z"), contents));
}

bool lft_fake_brotli(void* ctx, dd_view_u8 compressed, dd_string box_type, size_t max_size, dd_arena* arena,
                     dd_view_u8* out)
{
	dd_slice_u8 bytes;

	(void)ctx;
	(void)box_type;
	if (compressed.len == 0 || compressed.p[0] != 'Z' || compressed.len - 1 > max_size)
	{
		return false;
	}
	bytes = dd_arena_bytes(arena, compressed.len - 1);
	if (bytes.p == NULL && compressed.len > 1)
	{
		return false;
	}
	if (bytes.len != 0)
	{
		memcpy(bytes.p, compressed.p + 1, bytes.len);
	}
	*out = dd_view_u8_make(bytes.p, bytes.len);
	return true;
}

lf_scan_limits lft_with_brotli(void)
{
	lf_scan_limits limits = lf_scan_limits_default();
	limits.brotli.ctx = NULL;
	limits.brotli.decompress = lft_fake_brotli;
	return limits;
}

dd_view_u8 lft_container(size_t n, ...)
{
	lft_buf file = lft_builder();
	va_list ap;
	size_t i;

	lft_put(&file, lft_jxl_signature());
	lft_put(&file, lft_jxl_ftyp());
	va_start(ap, n);
	for (i = 0; i < n; ++i)
	{
		lft_put(&file, va_arg(ap, dd_view_u8));
	}
	va_end(ap);
	return lft_buf_view(&file);
}

/* ---- Audio: ID3, MPEG audio, FLAC, Vorbis comments, AIFF
   ---------------------------------------------------------- */

static dd_view_u8 syncsafe(uint64_t v)
{
	return lft_u8s(4, (int)((v >> 21) & 0x7Fu), (int)((v >> 14) & 0x7Fu), (int)((v >> 7) & 0x7Fu), (int)(v & 0x7Fu));
}

dd_view_u8 lft_id3_frame(uint32_t version, const char* id, dd_view_u8 body, uint32_t flags, bool plain_size)
{
	const uint32_t size = (uint32_t)body.len;
	dd_view_u8 size_bytes;

	if (version == 2)
	{
		size_bytes = lft_be24(size);
	}
	else if (version == 4 && !plain_size)
	{
		size_bytes = syncsafe(size);
	}
	else
	{
		size_bytes = lft_be32(size);
	}
	return lft_cat(4, lft_str(id), size_bytes, version != 2 ? lft_be16(flags) : lft_zeros(0), body);
}

dd_view_u8 lft_id3_text_frame(uint32_t version, const char* id, const char* text)
{
	return lft_id3_frame(version, id, lft_cat(2, lft_u8s(1, 0), lft_str(text)), 0, false);
}

dd_view_u8 lft_id3_private_frame(uint32_t version, const char* owner, dd_view_u8 data, uint32_t flags)
{
	return lft_id3_frame(version, version == 2 ? "PRV" : "PRIV", lft_cat(3, lft_str(owner), lft_u8s(1, 0), data), flags,
	                     false);
}

dd_view_u8 lft_id3_tag(uint32_t version, const dd_view_u8* frames, size_t count, size_t padding, uint32_t flags)
{
	const dd_view_u8 body = lft_cat(2, lft_join(frames, count), lft_zeros(padding));
	return lft_cat(4, lft_str("ID3"), lft_u8s(3, (int)version, 0, (int)flags), syncsafe(body.len), body);
}

dd_view_u8 lft_id3_tag_of(uint32_t version, size_t padding, uint32_t flags, size_t count, ...)
{
	dd_view_u8 frames[64];
	va_list ap;
	size_t i;

	va_start(ap, count);
	for (i = 0; i < count && i < 64; ++i)
	{
		frames[i] = va_arg(ap, dd_view_u8);
	}
	va_end(ap);
	return lft_id3_tag(version, frames, count < 64 ? count : 64, padding, flags);
}

dd_view_u8 lft_unsynchronised(dd_view_u8 in)
{
	lft_buf out = lft_builder();
	size_t i;
	for (i = 0; i < in.len; ++i)
	{
		lft_put_u8(&out, in.p[i]);
		if (in.p[i] == 0xFF)
		{
			lft_put_u8(&out, 0);
		}
	}
	return lft_buf_view(&out);
}

dd_view_u8 lft_zlib_stored_block(dd_view_u8 data)
{
	uint32_t a = 1;
	uint32_t b = 0;
	size_t i;
	const uint32_t length = (uint32_t)data.len;

	for (i = 0; i < data.len; ++i)
	{
		a = (a + data.p[i]) % 65521u;
		b = (b + a) % 65521u;
	}
	return lft_cat(5, lft_u8s(3, 0x78, 0x01, 0x01), lft_le16(length), lft_le16(~length & 0xFFFFu), data,
	               lft_be32(b << 16 | a));
}

dd_view_u8 lft_id3_compressed_frame(const char* id, dd_view_u8 data)
{
	return lft_id3_frame(3, id, lft_cat(2, lft_be32((uint32_t)data.len), lft_zlib_stored_block(data)), 0x0080, false);
}

dd_view_u8 lft_mpeg_frames(size_t count)
{
	lft_buf b = lft_builder();
	size_t i;
	for (i = 0; i < count; ++i)
	{
		lft_put_be32(&b, LFT_MP3_FRAME_HEADER);
		lft_put_zeros(&b, LFT_MP3_FRAME_SIZE - 4);
	}
	return lft_buf_view(&b);
}

dd_view_u8 lft_flac_streaminfo(uint32_t rate, uint32_t channels, uint32_t bits, uint64_t total)
{
	const uint64_t packed = (uint64_t)rate << 44 | (uint64_t)(channels - 1) << 41 | (uint64_t)(bits - 1) << 36 | total;
	return lft_cat(7, lft_be16(4096), lft_be16(4096), lft_be24(0), lft_be24(0), lft_be32((uint32_t)(packed >> 32)),
	               lft_be32((uint32_t)(packed & 0xFFFFFFFFu)), lft_zeros(16));
}

dd_view_u8 lft_flac_block(uint32_t type, dd_view_u8 data, bool last)
{
	return lft_cat(3, lft_u8s(1, (int)((last ? 0x80u : 0u) | type)), lft_be24((uint32_t)data.len), data);
}

dd_view_u8 lft_vorbis_comment_block(const char* const* fields, size_t count, const char* vendor)
{
	const char* v = vendor != NULL ? vendor : "libfiles test";
	lft_buf b = lft_builder();
	size_t i;

	lft_put_le32(&b, (uint32_t)strlen(v));
	lft_put_text(&b, v);
	lft_put_le32(&b, (uint32_t)count);
	for (i = 0; i < count; ++i)
	{
		lft_put_le32(&b, (uint32_t)strlen(fields[i]));
		lft_put_text(&b, fields[i]);
	}
	return lft_buf_view(&b);
}

dd_view_u8 lft_aiff_chunk(const char* id, dd_view_u8 payload)
{
	return lft_cat(4, lft_lit(id, 4), lft_be32((uint32_t)payload.len), payload, lft_zeros(payload.len & 1u));
}

dd_view_u8 lft_aiff_form(const char* type, const dd_view_u8* chunks, size_t count)
{
	const dd_view_u8 body = lft_cat(2, lft_lit(type, 4), lft_join(chunks, count));
	return lft_cat(3, lft_str("FORM"), lft_be32((uint32_t)body.len), body);
}

dd_view_u8 lft_aiff_comm(uint32_t channels, uint32_t frames, uint32_t bits, double rate)
{
	int exponent = 0;
	const uint64_t significand = (uint64_t)ldexp(frexp(rate, &exponent), 64);
	return lft_aiff_chunk("COMM",
	                      lft_cat(6, lft_be16(channels), lft_be32(frames), lft_be16(bits),
	                              lft_be16((uint32_t)(exponent - 1 + 16383)), lft_be32((uint32_t)(significand >> 32)),
	                              lft_be32((uint32_t)(significand & 0xFFFFFFFFu))));
}

dd_view_u8 lft_aiff_xmp_chunk(const char* packet)
{
	return lft_aiff_chunk("APPL", lft_cat(2, lft_str("XMP "), lft_str(packet)));
}

/* ---- ICC profiles
   -------------------------------------------------------------------------------------------------- */

static void icc_put16(lft_buf* b, uint32_t v)
{
	lft_put_be16(b, v & 0xFFFFu);
}

static void icc_put_s15(lft_buf* b, double v)
{
	lft_put_be32(b, (uint32_t)(int32_t)lround(v * 65536.0));
}

dd_view_u8 lft_icc_typed(uint32_t type)
{
	return lft_cat(2, lft_be32(type), lft_be32(0));
}

dd_view_u8 lft_icc_desc(const char* text, size_t len, uint32_t count)
{
	return lft_cat(4, lft_icc_typed(0x64657363), lft_be32(count != 0xFFFFFFFFu ? count : (uint32_t)len + 1),
	               lft_bytes(text, len), lft_u8s(1, 0));
}

dd_view_u8 lft_icc_text(const char* value, size_t len, bool terminated)
{
	return lft_cat(3, lft_icc_typed(0x74657874), lft_bytes(value, len), lft_zeros(terminated ? 1u : 0u));
}

dd_view_u8 lft_icc_mluc(const uint16_t* const* texts, const size_t* lengths, size_t count, uint32_t record_size)
{
	lft_buf b = lft_builder();
	uint32_t offset = (uint32_t)(16 + count * record_size);
	size_t i;
	size_t k;

	lft_put(&b, lft_icc_typed(0x6D6C7563));
	lft_put_be32(&b, (uint32_t)count);
	lft_put_be32(&b, record_size);
	for (i = 0; i < count; ++i)
	{
		const size_t record_at = b.len;
		icc_put16(&b, 0x656E);
		icc_put16(&b, (uint32_t)(0x5553 + i));
		lft_put_be32(&b, (uint32_t)(lengths[i] * 2));
		lft_put_be32(&b, offset);
		offset += (uint32_t)(lengths[i] * 2);
		/* The record is record_size bytes, cut or padded with zeros. */
		if (b.len > record_at + record_size)
		{
			b.len = record_at + record_size;
		}
		else
		{
			lft_put_zeros(&b, record_at + record_size - b.len);
		}
	}
	for (i = 0; i < count; ++i)
	{
		for (k = 0; k < lengths[i]; ++k)
		{
			icc_put16(&b, texts[i][k]);
		}
	}
	return lft_buf_view(&b);
}

dd_view_u8 lft_icc_xyz(double x, double y, double z)
{
	lft_buf b = lft_builder();
	lft_put(&b, lft_icc_typed(0x58595A20));
	icc_put_s15(&b, x);
	icc_put_s15(&b, y);
	icc_put_s15(&b, z);
	return lft_buf_view(&b);
}

dd_view_u8 lft_icc_curve(const uint16_t* points, size_t count)
{
	lft_buf b = lft_builder();
	size_t i;
	lft_put(&b, lft_icc_typed(0x63757276));
	lft_put_be32(&b, (uint32_t)count);
	for (i = 0; i < count; ++i)
	{
		icc_put16(&b, points[i]);
	}
	return lft_buf_view(&b);
}

dd_view_u8 lft_icc_parametric(uint32_t function, const double* parameters, size_t count)
{
	lft_buf b = lft_builder();
	size_t i;
	lft_put(&b, lft_icc_typed(0x70617261));
	icc_put16(&b, function);
	icc_put16(&b, 0);
	for (i = 0; i < count; ++i)
	{
		icc_put_s15(&b, parameters[i]);
	}
	return lft_buf_view(&b);
}

dd_view_u8 lft_icc_opaque(uint32_t type, size_t size, uint32_t seed)
{
	lft_buf b = lft_builder();
	size_t i;
	lft_put(&b, lft_icc_typed(type));
	for (i = 0; i < size; ++i)
	{
		lft_put_u8(&b, (uint32_t)((seed + i * 7) & 0xFFu));
	}
	return lft_buf_view(&b);
}

lft_icc_header lft_icc_header_default(void)
{
	lft_icc_header h;
	memset(&h, 0, sizeof h);
	h.cmm = 0x6C636D73; /* 'lcms' */
	h.version = 0x04300000;
	h.device_class = 0x6D6E7472;     /* 'mntr' */
	h.colour_space = 0x52474220;     /* 'RGB ' */
	h.connection_space = 0x58595A20; /* 'XYZ ' */
	h.created[0] = 2026;
	h.created[1] = 10;
	h.created[2] = 31;
	h.created[3] = 12;
	h.created[4] = 30;
	h.created[5] = 15;
	h.signature = 0x61637370; /* 'acsp' */
	h.platform = 0x4D534654;  /* 'MSFT' */
	h.intent = 0;
	h.illuminant[0] = 0.9642;
	h.illuminant[1] = 1.0;
	h.illuminant[2] = 0.8249;
	h.creator = 0x6C636D73; /* 'lcms' */
	return h;
}

dd_view_u8 lft_icc_profile(const lft_icc_header* h, const lft_icc_tag* tags, size_t count)
{
	lft_buf p = lft_builder();
	uint32_t region_offset[64];
	uint32_t region_size[64];
	size_t directory;
	size_t i;
	dd_slice_u8 out;

	lft_put_be32(&p, 0);
	lft_put_be32(&p, h->cmm);
	lft_put_be32(&p, h->version);
	lft_put_be32(&p, h->device_class);
	lft_put_be32(&p, h->colour_space);
	lft_put_be32(&p, h->connection_space);
	for (i = 0; i < 6; ++i)
	{
		icc_put16(&p, h->created[i]);
	}
	lft_put_be32(&p, h->signature);
	lft_put_be32(&p, h->platform);
	lft_put_be32(&p, h->flags);
	lft_put_be32(&p, h->manufacturer);
	lft_put_be32(&p, h->model);
	lft_put_be32(&p, (uint32_t)(h->attributes >> 32));
	lft_put_be32(&p, (uint32_t)(h->attributes & 0xFFFFFFFFu));
	lft_put_be32(&p, h->intent);
	for (i = 0; i < 3; ++i)
	{
		icc_put_s15(&p, h->illuminant[i]);
	}
	lft_put_be32(&p, h->creator);
	lft_put_zeros(&p, 128 - p.len);

	lft_put_be32(&p, (uint32_t)count);
	directory = p.len;
	lft_put_zeros(&p, count * 12);
	for (i = 0; i < count && i < 64; ++i)
	{
		if (tags[i].shares >= 0 && (size_t)tags[i].shares < i)
		{
			region_offset[i] = region_offset[tags[i].shares];
			region_size[i] = region_size[tags[i].shares];
		}
		else
		{
			lft_put_zeros(&p, (4 - p.len % 4) % 4);
			region_offset[i] = (uint32_t)p.len;
			region_size[i] = (uint32_t)tags[i].payload.len;
			lft_put(&p, tags[i].payload);
		}
		lft_patch_be32(&p, directory + i * 12, tags[i].signature);
		lft_patch_be32(&p, directory + i * 12 + 4, region_offset[i]);
		lft_patch_be32(&p, directory + i * 12 + 8, region_size[i]);
	}
	lft_patch_be32(&p, 0, (uint32_t)p.len);
	out = dd_slice_u8_make(p.p, p.failed ? 0 : p.len);
	return lft_view(out);
}

size_t lft_icc_entry(size_t index)
{
	return 132 + index * 12;
}

/* A tag of a signature and a payload, or one that shares an earlier tag's region. */
static lft_icc_tag icc_tag(uint32_t signature, dd_view_u8 payload)
{
	lft_icc_tag t;
	t.signature = signature;
	t.payload = payload;
	t.shares = -1;
	return t;
}

static lft_icc_tag icc_shared(uint32_t signature, int32_t index)
{
	lft_icc_tag t;
	t.signature = signature;
	t.payload = dd_view_u8_make(NULL, 0);
	t.shares = index;
	return t;
}

enum
{
	ICC_RED_COLORANT = 0x7258595A,   /* rXYZ */
	ICC_GREEN_COLORANT = 0x6758595A, /* gXYZ */
	ICC_BLUE_COLORANT = 0x6258595A,  /* bXYZ */
	ICC_RED_CURVE = 0x72545243,      /* rTRC */
	ICC_GREEN_CURVE = 0x67545243,    /* gTRC */
	ICC_BLUE_CURVE = 0x62545243      /* bTRC */
};

static size_t add_colorants(lft_icc_tag* tags, size_t n, const double v[9])
{
	tags[n++] = icc_tag(ICC_RED_COLORANT, lft_icc_xyz(v[0], v[1], v[2]));
	tags[n++] = icc_tag(ICC_GREEN_COLORANT, lft_icc_xyz(v[3], v[4], v[5]));
	tags[n++] = icc_tag(ICC_BLUE_COLORANT, lft_icc_xyz(v[6], v[7], v[8]));
	return n;
}

/* One curve shared by all three channels, as the sRGB profile most cameras embed has it. */
static size_t add_shared_curves(lft_icc_tag* tags, size_t n, dd_view_u8 curve)
{
	const int32_t first = (int32_t)n;
	tags[n++] = icc_tag(ICC_RED_CURVE, curve);
	tags[n++] = icc_shared(ICC_GREEN_CURVE, first);
	tags[n++] = icc_shared(ICC_BLUE_CURVE, first);
	return n;
}

static dd_view_u8 ramp_curve(size_t count)
{
	uint16_t* points = (uint16_t*)dd_arena_array(&lft_now.arena, count, sizeof(uint16_t), _Alignof(uint16_t));
	size_t i;
	if (points == NULL)
	{
		return dd_view_u8_make(NULL, 0);
	}
	for (i = 0; i < count; ++i)
	{
		points[i] = (uint16_t)(i * 65535 / (count - 1));
	}
	return lft_icc_curve(points, count);
}

/* A text of ASCII as UTF-16 units, in the test's arena. */
static const uint16_t* units_of(const char* text, size_t* len)
{
	const size_t n = strlen(text);
	uint16_t* units = (uint16_t*)dd_arena_array(&lft_now.arena, n != 0 ? n : 1, sizeof(uint16_t), _Alignof(uint16_t));
	size_t i;
	*len = units != NULL ? n : 0;
	for (i = 0; units != NULL && i < n; ++i)
	{
		units[i] = (uint8_t)text[i];
	}
	return units;
}

/* An mluc of one or two ASCII texts. */
static dd_view_u8 mluc_ascii(const char* first, const char* second, uint32_t record_size)
{
	const uint16_t* texts[2];
	size_t lengths[2];
	texts[0] = units_of(first, &lengths[0]);
	if (second != NULL)
	{
		texts[1] = units_of(second, &lengths[1]);
	}
	return lft_icc_mluc(texts, lengths, second != NULL ? 2u : 1u, record_size);
}

static dd_view_u8 mluc_units(const uint16_t* units, size_t len)
{
	const uint16_t* texts[1];
	size_t lengths[1];
	texts[0] = units;
	lengths[0] = len;
	return lft_icc_mluc(texts, lengths, 1, 12);
}

static void push_view(lft_buf* list, dd_view_u8 v)
{
	lft_put(list, dd_view_u8_make((const uint8_t*)&v, sizeof v));
}

static lft_views views_of(const lft_buf* list)
{
	lft_views out;
	out.p = (dd_view_u8*)(void*)list->p;
	out.len = list->failed ? 0 : list->len / sizeof(dd_view_u8);
	return out;
}

lft_views lft_icc_profiles(void)
{
	static const double srgb[9] = {0.4360, 0.2225, 0.0139, 0.3851, 0.7169, 0.0971, 0.1431, 0.0606, 0.7141};
	static const double adobe[9] = {0.6097, 0.3111, 0.0195, 0.2052, 0.6257, 0.0609, 0.1492, 0.0632, 0.7448};
	static const double p3[9] = {0.5151, 0.2412, -0.0011, 0.2920, 0.6922, 0.0419, 0.1571, 0.0666, 0.7841};
	static const double rec2020[9] = {0.6734, 0.2790, -0.0019, 0.1656, 0.6757, 0.0299, 0.1250, 0.0453, 0.7973};
	static const double prophoto[9] = {0.7977, 0.2880, 0.0000, 0.1352, 0.7119, 0.0000, 0.0313, 0.0001, 0.8249};
	static const double custom[9] = {0.5000, 0.3000, 0.1000, 0.3000, 0.6000, 0.1000, 0.1500, 0.1000, 0.7000};
	lft_buf all = lft_builder();
	lft_icc_tag tags[64];
	lft_icc_header h;
	size_t n;
	uint32_t i;

	{
		/* sRGB as the version 2 profile cameras embed it: ASCII names, one table curve for all three. */
		static const char copyright[] = "Copyright (c) 1998 Hewlett-Packard Company";
		static const char name[] = "sRGB IEC61966-2.1";
		static const char maker[] = "IEC http://www.iec.ch";
		static const char model[] = "IEC 61966-2.1 Default RGB colour space - sRGB";
		h = lft_icc_header_default();
		h.version = 0x02100000;
		h.platform = 0x4D534654;     /* 'MSFT' */
		h.manufacturer = 0x49454320; /* 'IEC ' */
		h.model = 0x73524742;        /* 'sRGB' */
		h.creator = 0x48502020;      /* 'HP  ' */
		n = 0;
		tags[n++] = icc_tag(0x63707274, lft_icc_text(copyright, sizeof copyright - 1, true));
		tags[n++] = icc_tag(0x64657363, lft_icc_desc(name, sizeof name - 1, 0xFFFFFFFFu));
		tags[n++] = icc_tag(0x77747074, lft_icc_xyz(0.9642, 1.0, 0.8249));
		n = add_colorants(tags, n, srgb);
		n = add_shared_curves(tags, n, ramp_curve(1024));
		tags[n++] = icc_tag(0x646D6E64, lft_icc_desc(maker, sizeof maker - 1, 0xFFFFFFFFu));
		tags[n++] = icc_tag(0x646D6464, lft_icc_desc(model, sizeof model - 1, 0xFFFFFFFFu));
		tags[n++] = icc_tag(0x6C756D69, lft_icc_xyz(76.0365, 80.0, 87.1246));
		tags[n++] = icc_tag(0x76696577, lft_icc_opaque(0x76696577, 28, 3));
		tags[n++] = icc_tag(0x74656368, lft_icc_opaque(0x73696720, 4, 9));
		push_view(&all, lft_icc_profile(&h, tags, n));
	}

	{
		/* Display P3 as Apple writes it: version 4, localized names, a parametric sRGB-style curve. */
		static const double curve[] = {2.39999, 0.94786, 0.05214, 0.07739, 0.04045};
		h = lft_icc_header_default();
		h.version = 0x04000000;
		h.platform = 0x4150504C; /* 'APPL' */
		h.creator = 0x6170706C;  /* 'appl' */
		h.cmm = 0x6170706C;
		n = 0;
		tags[n++] = icc_tag(0x64657363, mluc_ascii("Display P3", NULL, 12));
		tags[n++] = icc_tag(0x63707274, mluc_ascii("Copyright Apple Inc., 2017", NULL, 12));
		tags[n++] = icc_tag(0x77747074, lft_icc_xyz(0.96419, 1.0, 0.82489));
		n = add_colorants(tags, n, p3);
		n = add_shared_curves(tags, n, lft_icc_parametric(3, curve, 5));
		tags[n++] = icc_tag(0x63686164, lft_icc_opaque(0x73663332, 36, 17));
		push_view(&all, lft_icc_profile(&h, tags, n));
	}

	{
		/* Adobe RGB (1998): a gamma given as a single curve entry, and a D65 media white point. */
		static const char copyright[] = "Copyright 1999 Adobe Systems Incorporated";
		static const char name[] = "Adobe RGB (1998)";
		static const uint16_t gamma[] = {563};
		h = lft_icc_header_default();
		h.version = 0x02100000;
		h.platform = 0x4150504C;
		h.manufacturer = 0x6E6F6E65; /* 'none' */
		h.creator = 0x41444245;      /* 'ADBE' */
		h.cmm = 0x41444245;
		n = 0;
		tags[n++] = icc_tag(0x63707274, lft_icc_text(copyright, sizeof copyright - 1, true));
		tags[n++] = icc_tag(0x64657363, lft_icc_desc(name, sizeof name - 1, 0xFFFFFFFFu));
		tags[n++] = icc_tag(0x77747074, lft_icc_xyz(0.9505, 1.0, 1.0891));
		n = add_colorants(tags, n, adobe);
		n = add_shared_curves(tags, n, lft_icc_curve(gamma, 1));
		push_view(&all, lft_icc_profile(&h, tags, n));
	}

	{
		/* Rec. 2020: two localized names, of which the first is the profile's, a parametric gamma, and a D55 white
		   point. */
		static const double gamma[] = {2.4};
		h = lft_icc_header_default();
		h.intent = 1;
		n = 0;
		tags[n++] = icc_tag(0x64657363, mluc_ascii("Rec. 2020", "ITU-R BT.2020", 12));
		tags[n++] = icc_tag(0x77747074, lft_icc_xyz(0.9568, 1.0, 0.9214));
		n = add_colorants(tags, n, rec2020);
		n = add_shared_curves(tags, n, lft_icc_parametric(0, gamma, 1));
		push_view(&all, lft_icc_profile(&h, tags, n));
	}

	{
		/* ProPhoto RGB from a scanner: a linear red curve and gamma green and blue, a D93 white point. */
		static const char name[] = "ProPhoto RGB";
		static const uint16_t gamma[] = {461};
		h = lft_icc_header_default();
		h.version = 0x02200000;
		h.device_class = 0x73636E72; /* 'scnr' */
		h.platform = 0x53474920;     /* 'SGI ' */
		h.creator = 0x4B4F4441;      /* 'KODA' */
		h.intent = 2;
		h.flags = 3;
		h.attributes = UINT64_C(0x0000000100000002);
		n = 0;
		tags[n++] = icc_tag(0x64657363, lft_icc_desc(name, sizeof name - 1, 0xFFFFFFFFu));
		tags[n++] = icc_tag(0x77747074, lft_icc_xyz(0.9529, 1.0, 1.4130));
		n = add_colorants(tags, n, prophoto);
		tags[n++] = icc_tag(ICC_RED_CURVE, lft_icc_curve(NULL, 0));
		tags[n++] = icc_tag(ICC_GREEN_CURVE, lft_icc_curve(gamma, 1));
		tags[n] = icc_shared(ICC_BLUE_CURVE, (int32_t)(n - 1));
		++n;
		push_view(&all, lft_icc_profile(&h, tags, n));
	}

	{
		/* Nothing recognised: custom primaries, a parametric curve of another type, an unnamed white point, an unknown
		   intent, class, space and platform, and no creator, CMM or date. */
		static const char name[] = "Custom profile";
		static const double curve[] = {2.2, 1.0, 0.0, 0.1, 0.05, 0.0, 0.0};
		h = lft_icc_header_default();
		h.cmm = 0;
		h.creator = 0;
		h.device_class = 0x73706163;     /* 'spac' */
		h.colour_space = 0x59436272;     /* 'YCbr' */
		h.connection_space = 0x4C616220; /* 'Lab ' */
		h.platform = 0x5A5A5A5A;         /* 'ZZZZ' */
		h.intent = 7;
		for (i = 0; i < 6; ++i)
		{
			h.created[i] = 0;
		}
		h.attributes = UINT64_C(0xFEDCBA9876543210);
		h.flags = 0x80000001u;
		n = 0;
		tags[n++] = icc_tag(0x64657363, lft_icc_text(name, sizeof name - 1, true));
		tags[n++] = icc_tag(0x77747074, lft_icc_xyz(0.95, 1.0, 0.5));
		n = add_colorants(tags, n, custom);
		n = add_shared_curves(tags, n, lft_icc_parametric(4, curve, 7));
		push_view(&all, lft_icc_profile(&h, tags, n));
	}

	{
		/* Greyscale: one curve, no colorants and a white point of zeros. */
		static const char name[] = "Gray Gamma 2.2";
		static const uint16_t gamma[] = {563};
		h = lft_icc_header_default();
		h.colour_space = 0x47524159; /* 'GRAY' */
		h.platform = 0;
		n = 0;
		tags[n++] = icc_tag(0x64657363, lft_icc_text(name, sizeof name - 1, true));
		tags[n++] = icc_tag(0x6B545243, lft_icc_curve(gamma, 1));
		tags[n++] = icc_tag(0x77747074, lft_icc_xyz(0.0, 0.0, 0.0));
		push_view(&all, lft_icc_profile(&h, tags, n));
	}

	{
		/* A press: CMYK to Lab through tables nothing here reads, so they list by size. */
		static const char name[] = "Coated FOGRA39 (ISO 12647-2:2004)";
		static const char copyright[] = "Copyright FOGRA";
		h = lft_icc_header_default();
		h.version = 0x02400000;
		h.device_class = 0x70727472;     /* 'prtr' */
		h.colour_space = 0x434D594B;     /* 'CMYK' */
		h.connection_space = 0x4C616220; /* 'Lab ' */
		h.platform = 0;
		h.intent = 3;
		h.created[0] = 2001;
		h.created[1] = 1;
		h.created[2] = 1;
		h.created[3] = 0;
		h.created[4] = 0;
		h.created[5] = 0;
		n = 0;
		tags[n++] = icc_tag(0x64657363, lft_icc_desc(name, sizeof name - 1, 0xFFFFFFFFu));
		tags[n++] = icc_tag(0x63707274, lft_icc_text(copyright, sizeof copyright - 1, true));
		tags[n++] = icc_tag(0x41324230, lft_icc_opaque(0x6D667432, 600, 1));
		tags[n++] = icc_tag(0x42324130, lft_icc_opaque(0x6D667432, 700, 2));
		tags[n++] = icc_tag(0x67616D74, lft_icc_opaque(0x6D667431, 300, 3));
		tags[n++] = icc_tag(0x77747074, lft_icc_xyz(0.9642, 1.0, 0.8249));
		push_view(&all, lft_icc_profile(&h, tags, n));
	}

	{
		/* Text that is not what it claims: counts of none and of too much, NULs inside and around, no terminator, and
		   UTF-16 with surrogates paired, alone, and in odd lengths. */
		static const uint16_t lone_high[] = {'A', 0xD800, 'B'};
		static const uint16_t lone_low[] = {0xDC00, 'x'};
		static const uint16_t smile[] = {0xD83D, 0xDE00, ' ', 's', 'm', 'i', 'l', 'e'};
		dd_slice_u8 odd;
		dd_slice_u8 early;
		dd_slice_u8 beyond;
		dd_slice_u8 many;
		h = lft_icc_header_default();
		n = 0;
		/* The text up to its first NUL, "Name", and a count of none. */
		tags[n++] = icc_tag(0x64657363, lft_icc_desc("Name", 4, 0));
		tags[n++] = icc_tag(0x63707274, lft_icc_desc("Copyright", 9, 4000));
		tags[n++] = icc_tag(0x646D6E64, lft_icc_desc("\0\0Maker\0", 8, 0xFFFFFFFFu));
		tags[n++] = icc_tag(0x646D6464, lft_icc_text("Model", 5, false));
		tags[n++] = icc_tag(0x74737431, lft_icc_text("\0\0\0", 3, true));
		tags[n++] = icc_tag(0x74737432, mluc_units(lone_high, 3));
		tags[n++] = icc_tag(0x74737433, mluc_units(lone_low, 2));
		tags[n++] = icc_tag(0x74737434, mluc_units(smile, 8));
		tags[n++] = icc_tag(0x74737435, mluc_ascii("Wide", "Second", 16));
		tags[n++] = icc_tag(0x74737436, mluc_ascii("Zero", NULL, 0));
		tags[n++] = icc_tag(0x74737437, lft_icc_desc("Inner\0NUL", 9, 0xFFFFFFFFu));
		odd = lft_dup(mluc_ascii("Odd", NULL, 12));
		lft_poke_be32(odd, 20, 5);
		tags[n++] = icc_tag(0x74737438, lft_view(odd));
		early = lft_dup(mluc_ascii("Early", "Later", 12));
		lft_poke_be32(early, 24, 0);
		tags[n++] = icc_tag(0x74737439, lft_view(early));
		beyond = lft_dup(mluc_ascii("Beyond", NULL, 12));
		lft_poke_be32(beyond, 24, 0xFFFFFFFFu);
		tags[n++] = icc_tag(0x7473743A, lft_view(beyond));
		many = lft_dup(mluc_ascii("Many", NULL, 12));
		lft_poke_be32(many, 8, 0x40000000u);
		tags[n++] = icc_tag(0x7473743B, lft_view(many));
		tags[n++] = icc_tag(0x7473743C, lft_icc_typed(0x64657363));
		tags[n++] = icc_tag(0x7473743D, lft_icc_typed(0x6D6C7563));
		push_view(&all, lft_icc_profile(&h, tags, n));
	}

	{
		/* A directory that lies: an entry past the end, one of no size, one running off the end, one whose type is cut
		   off, a signature twice, and tags whose regions add up to more than the profile, the later ones refused. */
		lft_icc_tag overlapping[13];
		dd_slice_u8 p;
		dd_slice_u8 q;
		dd_slice_u8 declared;
		uint32_t pad_at;
		h = lft_icc_header_default();
		n = 0;
		tags[n++] = icc_tag(0x64657363, lft_icc_desc("Directory", 9, 0xFFFFFFFFu));
		for (i = 0; i < 6; ++i)
		{
			tags[n++] = icc_tag(0x64697230 + i, lft_icc_opaque(0x62696E30 + i, 40 + i, i));
		}
		tags[n++] = icc_tag(0x64657363, lft_icc_desc("Directory again", 15, 0xFFFFFFFFu));
		p = lft_dup(lft_icc_profile(&h, tags, n));
		lft_poke_be32(p, lft_icc_entry(1) + 4, (uint32_t)(p.len + 10));
		lft_poke_be32(p, lft_icc_entry(2) + 8, 0);
		lft_poke_be32(p, lft_icc_entry(3) + 8, (uint32_t)p.len);
		lft_poke_be32(p, lft_icc_entry(4) + 4, (uint32_t)(p.len - 2));
		lft_poke_be32(p, lft_icc_entry(4) + 8, 2);
		push_view(&all, lft_view(p));

		for (i = 0; i < 12; ++i)
		{
			overlapping[i] = icc_tag(0x6F766C30 + i, lft_icc_opaque(0x62696E61, 4, 0));
		}
		overlapping[12] = icc_tag(0x70616431, lft_icc_opaque(0x62696E62, 1200, 5));
		q = lft_dup(lft_icc_profile(&h, overlapping, 13));
		pad_at = (uint32_t)(q.len - 1208);
		for (i = 0; i < 12; ++i)
		{
			lft_poke_be32(q, lft_icc_entry(i) + 4, pad_at + i);
			lft_poke_be32(q, lft_icc_entry(i) + 8, 1000);
		}
		push_view(&all, lft_view(q));

		declared = lft_dup(lft_icc_profile(&h, tags, n));
		lft_poke_be32(declared, 128, 60);
		push_view(&all, lft_view(declared));
	}

	{
		/* Headers that are not a profile's: too short, a size below the header's own or beyond the block, no signature,
		   a header and nothing else, more tags than any profile has, and none. */
		lft_icc_tag one;
		dd_view_u8 base;
		dd_slice_u8 v;
		h = lft_icc_header_default();
		one = icc_tag(0x64657363, lft_icc_desc("Header", 6, 0xFFFFFFFFu));
		base = lft_icc_profile(&h, &one, 1);
		push_view(&all, lft_cut(base, 127));
		v = lft_dup(base);
		lft_poke_be32(v, 0, 127);
		push_view(&all, lft_view(v));
		v = lft_dup(base);
		lft_poke_be32(v, 0, (uint32_t)(base.len + 1));
		push_view(&all, lft_view(v));
		v = lft_dup(base);
		lft_poke_be32(v, 36, 0x61637371);
		push_view(&all, lft_view(v));
		v = lft_dup(lft_cut(base, 128));
		lft_poke_be32(v, 0, 128);
		push_view(&all, lft_view(v));
		v = lft_dup(base);
		lft_poke_be32(v, 128, 1001);
		push_view(&all, lft_view(v));
		v = lft_dup(base);
		lft_poke_be32(v, 128, 1000);
		push_view(&all, lft_view(v));
		push_view(&all, lft_icc_profile(&h, NULL, 0));
	}

	return views_of(&all);
}

dd_view_u8 lft_icc_display_p3(void)
{
	const lft_views all = lft_icc_profiles();
	return all.len > 1 ? all.p[1] : dd_view_u8_make(NULL, 0);
}

dd_view_u8 lft_icc_srgb_parametric(void)
{
	static const double srgb[9] = {0.4361, 0.2225, 0.0139, 0.3851, 0.7169, 0.0971, 0.1431, 0.0606, 0.7141};
	const double curve[] = {2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045};
	const lft_icc_header h = lft_icc_header_default();
	lft_icc_tag tags[8];
	size_t n = 0;

	tags[n++] = icc_tag(0x64657363, lft_icc_text("sRGB", 4, true));
	tags[n++] = icc_tag(0x77747074, lft_icc_xyz(0.9642, 1.0, 0.8249));
	n = add_colorants(tags, n, srgb);
	n = add_shared_curves(tags, n, lft_icc_parametric(3, curve, 5));
	return lft_icc_profile(&h, tags, n);
}

dd_view_u8 lft_icc_oversized(void)
{
	const lft_icc_header h = lft_icc_header_default();
	lft_icc_tag tags[2];
	tags[0] = icc_tag(0x64657363, lft_icc_desc("Oversized", 9, 0xFFFFFFFFu));
	tags[1] = icc_tag(0x6269676F, lft_icc_opaque(0x62696E7A, 1024 * 1024 + 16, 11));
	return lft_icc_profile(&h, tags, 2);
}

lft_views lft_icc_variants(dd_view_u8 p, size_t parts)
{
	lft_buf out = lft_builder();
	const size_t n = p.len;
	const size_t step = n / parts > 0 ? n / parts : 1;
	const size_t corrupt_step = n / (parts * 2) > 0 ? n / (parts * 2) : 1;
	size_t length;
	size_t at;

	push_view(&out, p);
	for (length = 0; length < n && length < 140; ++length)
	{
		push_view(&out, lft_cut(p, length));
	}
	for (length = 140; length < n; length += step)
	{
		push_view(&out, lft_cut(p, length));
	}
	for (length = 128; length < n; length += step)
	{
		const dd_slice_u8 v = lft_dup(lft_cut(p, length));
		lft_poke_be32(v, 0, (uint32_t)length);
		push_view(&out, lft_view(v));
	}
	for (at = 0; at < n; at += corrupt_step)
	{
		push_view(&out, lft_with_byte(p, at, (uint32_t)(~p.p[at]) & 0xFFu));
		push_view(&out, lft_with_byte(p, at, (uint32_t)(p.p[at] + 1u) & 0xFFu));
	}
	return views_of(&out);
}

/* ---- Interrupted writes
   ------------------------------------------------------------------------------------------- */

static uint64_t recording_size(void* ctx)
{
	return (uint64_t)((const lft_recording*)ctx)->file.len;
}

static dd_status recording_read(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	const lft_recording* r = (const lft_recording*)ctx;
	size_t n = 0;
	if (offset < (uint64_t)r->file.len)
	{
		const size_t at = (size_t)offset;
		n = r->file.len - at < out.len ? r->file.len - at : out.len;
		if (n != 0)
		{
			memcpy(out.p, r->file.p + at, n);
		}
	}
	*got = n;
	return DD_OK;
}

void lft_apply_write(lft_buf* file, const lft_write_record* w)
{
	const size_t end = (size_t)w->offset + w->data.len;
	if (file->len < end)
	{
		lft_put_zeros(file, end - file->len);
	}
	if (!file->failed && w->data.len != 0)
	{
		memcpy(file->p + (size_t)w->offset, w->data.p, w->data.len);
	}
}

static dd_status recording_write(void* ctx, uint64_t offset, dd_view_u8 data)
{
	lft_recording* r = (lft_recording*)ctx;
	const dd_view_u8 saved = lft_bytes(data.p, data.len);

	if (saved.len != data.len)
	{
		return DD_NO_MEMORY;
	}
	lft_write_record* w = (lft_write_record*)lf_draft_push(&lft_now.arena, (void**)&r->writes, &r->write_count,
	                                                       &r->write_cap, sizeof(lft_write_record),
	                                                       _Alignof(lft_write_record));
	if (w == NULL)
	{
		return DD_NO_MEMORY;
	}
	w->offset = offset;
	w->data = saved;
	w->flushes_before = r->flushes;
	lft_apply_write(&r->file, w);
	return r->file.failed ? DD_NO_MEMORY : DD_OK;
}

static dd_status recording_resize(void* ctx, uint64_t size)
{
	lft_recording* r = (lft_recording*)ctx;
	if (size < (uint64_t)r->file.len)
	{
		r->file.len = (size_t)size;
	}
	else
	{
		lft_put_zeros(&r->file, (size_t)size - r->file.len);
	}
	return r->file.failed ? DD_NO_MEMORY : DD_OK;
}

static dd_status recording_flush(void* ctx)
{
	++((lft_recording*)ctx)->flushes;
	return DD_OK;
}

void lft_recording_init(lft_recording* r, dd_view_u8 original)
{
	memset(r, 0, sizeof *r);
	r->file = lft_builder();
	lft_put(&r->file, original);
	r->reader.size = recording_size;
	r->reader.read_at = recording_read;
	r->reader.ctx = r;
	r->writer.write_at = recording_write;
	r->writer.resize = recording_resize;
	r->writer.flush = recording_flush;
	r->writer.ctx = r;
}

dd_view_u8 lft_recording_bytes(const lft_recording* r)
{
	return lft_buf_view(&r->file);
}

lft_views lft_interrupted_states(dd_view_u8 original, const lft_write_record* writes, size_t count)
{
	lft_buf states = lft_builder();
	lft_buf settled = lft_builder();
	lft_views none = {NULL, 0};
	size_t i = 0;

	lft_put(&settled, original);
	while (i < count)
	{
		size_t j = i;
		size_t n;
		uint32_t landed;
		size_t k;

		while (j < count && writes[j].flushes_before == writes[i].flushes_before)
		{
			++j;
		}
		n = j - i;
		if (n > 12)
		{
			return none;
		}
		for (landed = 0; landed < (1u << n); ++landed)
		{
			lft_buf state = lft_builder();
			lft_put(&state, lft_buf_view(&settled));
			for (k = 0; k < n; ++k)
			{
				if ((landed & (1u << k)) != 0)
				{
					lft_apply_write(&state, &writes[i + k]);
				}
			}
			push_view(&states, lft_buf_view(&state));
		}
		for (k = i; k < j; ++k)
		{
			lft_apply_write(&settled, &writes[k]);
		}
		i = j;
	}
	push_view(&states, lft_buf_view(&settled));
	return views_of(&states);
}

lft_views lft_patch_states(dd_test* t, dd_view_u8 original, const lf_write_plan* plan)
{
	lft_recording* live;
	lft_views none = {NULL, 0};

	if (!lf_write_plan_patchable(plan))
	{
		return none;
	}
	live = (lft_recording*)dd_arena_alloc(&lft_now.arena, sizeof(lft_recording), _Alignof(lft_recording));
	if (!DD_EXPECT(t, live != NULL))
	{
		return none;
	}
	lft_recording_init(live, original);
	DD_EXPECT_OK(t, lf_write_in_place(&live->reader, &live->writer, plan, NULL));
	return lft_interrupted_states(original, live->writes, live->write_count);
}

/* ---- The round trip
   ------------------------------------------------------------------------------------------------ */

lf_legacy_edits lft_every_edit(void)
{
	static const dd_string creators[] = {DD_STR("First Creator"), DD_STR("Second Creator")};
	static const dd_string keywords[] = {DD_STR("alpha"), DD_STR("beta")};
	lf_legacy_edits e;

	memset(&e, 0, sizeof e);
	e.has_title = true;
	e.title = (dd_string)DD_STR("Trip title");
	e.has_description = true;
	e.description = (dd_string)DD_STR("Trip description");
	e.has_copyright = true;
	e.copyright = (dd_string)DD_STR("Trip copyright");
	e.has_creators = true;
	e.creators.p = creators;
	e.creators.len = 2;
	e.has_keywords = true;
	e.keywords.p = keywords;
	e.keywords.len = 2;
	e.has_rating = true;
	e.rating = 4;
	e.has_date_original = true;
	e.date_original = (dd_string)DD_STR("2021-06-15T10:20:30");
	e.has_date_digitized = true;
	e.date_digitized = (dd_string)DD_STR("2021-06-16T11:21:31");
	e.has_gps_latitude = true;
	e.gps_latitude = (dd_string)DD_STR("51,30.5N");
	e.has_gps_longitude = true;
	e.gps_longitude = (dd_string)DD_STR("0,7.5W");
	e.has_orientation = true;
	e.orientation = 6;
	e.has_city = true;
	e.city = (dd_string)DD_STR("Trip city");
	e.has_state = true;
	e.state = (dd_string)DD_STR("Trip state");
	e.has_country = true;
	e.country = (dd_string)DD_STR("Trip country");
	e.has_credit = true;
	e.credit = (dd_string)DD_STR("Trip credit");
	e.has_source = true;
	e.source = (dd_string)DD_STR("Trip source");
	e.has_artist = true;
	e.artist = (dd_string)DD_STR("Trip artist");
	e.has_album = true;
	e.album = (dd_string)DD_STR("Trip album");
	e.has_album_artist = true;
	e.album_artist = (dd_string)DD_STR("Trip album artist");
	e.has_genre = true;
	e.genre = (dd_string)DD_STR("Trip genre");
	e.has_comment = true;
	e.comment = (dd_string)DD_STR("Trip comment");
	e.has_track = true;
	e.track = (dd_string)DD_STR("3/12");
	e.has_disc = true;
	e.disc = (dd_string)DD_STR("1/2");
	e.has_year = true;
	e.year = 2019;
	return e;
}

lft_round_trip lft_write_every_edit(dd_test* t, dd_view_u8 original, const lf_xmp_meta* packet)
{
	lft_round_trip out;
	lf_metadata_update update;
	lf_write_plan plan;
	lft_mfile* rewritten;

	memset(&out, 0, sizeof out);
	memset(&update, 0, sizeof update);
	update.xmp = packet;
	update.legacy = lft_every_edit();
	(void)lf_plan_update(lft_reader(original), &update, &lft_now.alloc, &lft_now.scratch, &lft_now.arena, &plan, NULL);
	if (!lf_write_plan_ok(&plan))
	{
		out.error = plan.error.text[0] != '\0' ? dd_string_of_bytes(lft_str(plan.error.text))
		                                       : dd_status_name(plan.error.status);
		return out;
	}

	rewritten = (lft_mfile*)dd_arena_alloc(&lft_now.arena, sizeof(lft_mfile), _Alignof(lft_mfile));
	if (!DD_EXPECT(t, rewritten != NULL))
	{
		return out;
	}
	lft_mfile_init(rewritten, dd_view_u8_make(NULL, 0));
	DD_EXPECT_OK(t, lf_write_updated(lft_reader(original), &plan, &lft_now.alloc, &lft_now.scratch, &rewritten->writer,
	                                 NULL));
	out.rewritten = lft_mfile_bytes(rewritten);

	if (lf_write_plan_patchable(&plan))
	{
		lft_mfile* live = (lft_mfile*)dd_arena_alloc(&lft_now.arena, sizeof(lft_mfile), _Alignof(lft_mfile));
		if (DD_EXPECT(t, live != NULL))
		{
			lft_mfile_init(live, original);
			DD_EXPECT_OK(t, lf_write_in_place(&live->reader, &live->writer, &plan, NULL));
			out.patched = lft_mfile_bytes(live);
			out.has_patched = true;
		}
	}
	return out;
}

/* A recording's container tags, or a still's EXIF - its TIFF directories, else its EXIF block - with its IPTC over
   it. */
static const lf_properties_result* still_native_properties(dd_test* t, const lf_scan_parts* scanned)
{
	dd_pack pack = lft_pack();
	const lf_properties_result* values = NULL;
	bool built = false;
	const dd_view_u8 iptc = lf_scan_parts_bytes(scanned, LF_PART_IPTC);

	if (lf_scan_has(&scanned->record, LF_SCAN_TIFF_METADATA))
	{
		built = lf_properties_from_scan_exif(scanned, &lft_now.scratch, &pack, &values, NULL) == DD_OK;
	}
	else
	{
		const dd_view_u8 exif = lf_scan_parts_bytes(scanned, LF_PART_EXIF);
		const lf_exif_metadata* metadata = NULL;
		if (exif.len != 0 && lf_read_exif(exif, &lft_now.scratch, &pack, &metadata, NULL) == DD_OK)
		{
			built = lf_properties_from_exif(metadata, &lft_now.scratch, &pack, &values, NULL) == DD_OK;
		}
	}
	if (!built && !DD_EXPECT_OK(t, lf_properties_from_xmp_bytes(dd_view_u8_make(NULL, 0), &lft_now.scratch, &pack,
	                                                            &values, NULL)))
	{
		return NULL;
	}

	if (iptc.len != 0)
	{
		const lf_iptc_fields* fields = NULL;
		const lf_properties_result* over = NULL;
		const lf_properties_result* merged = NULL;
		if (lf_read_iptc(iptc, &lft_now.scratch, &pack, &fields, NULL) == DD_OK &&
		    lf_properties_from_iptc(fields, &lft_now.scratch, &pack, &over, NULL) == DD_OK &&
		    lf_properties_overlay(values, over, &lft_now.scratch, &pack, &merged, NULL) == DD_OK)
		{
			values = merged;
		}
	}
	return values;
}

static bool is_media(dd_view_u8 file)
{
	const lf_file_type_info* type = lf_file_type_info_of(lf_identify_file(lft_reader(file)));
	return type != NULL && type->media != LF_MEDIA_FORMAT_UNKNOWN;
}

static bool same_moment(const lf_date* d, int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute,
                        int32_t second)
{
	return d->year == year && d->month == month && d->day == day && d->has_time != 0 && d->hour == hour &&
	       d->minute == minute && d->second == second;
}

static bool text_is(const dd_block* b, dd_ref r, const char* text)
{
	return dd_string_eq(dd_string_of_bytes(dd_block_bytes(b, r)), dd_string_cstr(text));
}

static bool has_comment(const dd_block* b, dd_span comments, const char* text)
{
	const lf_media_text_list list = lf_block_media_texts(b, comments);
	size_t i;
	for (i = 0; i < list.len; ++i)
	{
		if (text_is(b, list.p[i].text, text))
		{
			return true;
		}
	}
	return false;
}

static bool keywords_are_alpha_beta(const dd_block* b, dd_span keywords)
{
	const lf_ref_list list = lf_block_ref_list(b, keywords);
	return list.len == 2 && text_is(b, list.p[0], "alpha") && text_is(b, list.p[1], "beta");
}

static uint32_t fields_of(const dd_block* b, const lf_properties_data* x)
{
	uint32_t held = 0;
	if (text_is(b, x->title, "Trip title"))
	{
		held |= (uint32_t)LFT_FIELD_TITLE;
	}
	if (text_is(b, x->description, "Trip description"))
	{
		held |= (uint32_t)LFT_FIELD_DESCRIPTION;
	}
	if (text_is(b, x->copyright, "Trip copyright"))
	{
		held |= (uint32_t)LFT_FIELD_COPYRIGHT;
	}
	if (text_is(b, x->artist, "First Creator; Second Creator"))
	{
		held |= (uint32_t)LFT_FIELD_CREATORS;
	}
	if (text_is(b, x->artist, "Trip artist"))
	{
		held |= (uint32_t)LFT_FIELD_ARTIST;
	}
	if (keywords_are_alpha_beta(b, x->keywords))
	{
		held |= (uint32_t)LFT_FIELD_KEYWORDS;
	}
	if (x->has_rating != 0 && x->rating == 4)
	{
		held |= (uint32_t)LFT_FIELD_RATING;
	}
	if (same_moment(&x->created, 2021, 6, 15, 10, 20, 30))
	{
		held |= (uint32_t)LFT_FIELD_TAKEN;
	}
	if (same_moment(&x->digitized, 2021, 6, 16, 11, 21, 31))
	{
		held |= (uint32_t)LFT_FIELD_DIGITIZED;
	}
	if (same_moment(&x->created, 2021, 6, 16, 11, 21, 31))
	{
		held |= (uint32_t)LFT_FIELD_RECORDED;
	}
	if (x->year == 2021)
	{
		held |= (uint32_t)LFT_FIELD_YEAR;
	}
	if (x->has_location != 0 && fabs(x->location.latitude - (51.0 + 30.5 / 60)) < 1e-6 &&
	    fabs(x->location.longitude + 7.5 / 60) < 1e-6)
	{
		held |= (uint32_t)LFT_FIELD_LOCATION;
	}
	if (x->has_orientation != 0 && x->orientation == 6)
	{
		held |= (uint32_t)LFT_FIELD_ORIENTATION;
	}
	if (text_is(b, x->city, "Trip city"))
	{
		held |= (uint32_t)LFT_FIELD_CITY;
	}
	if (text_is(b, x->state, "Trip state"))
	{
		held |= (uint32_t)LFT_FIELD_STATE;
	}
	if (text_is(b, x->country, "Trip country"))
	{
		held |= (uint32_t)LFT_FIELD_COUNTRY;
	}
	if (text_is(b, x->credit, "Trip credit"))
	{
		held |= (uint32_t)LFT_FIELD_CREDIT;
	}
	if (text_is(b, x->source, "Trip source"))
	{
		held |= (uint32_t)LFT_FIELD_SOURCE;
	}
	if (text_is(b, x->album, "Trip album"))
	{
		held |= (uint32_t)LFT_FIELD_ALBUM;
	}
	if (text_is(b, x->album_artist, "Trip album artist"))
	{
		held |= (uint32_t)LFT_FIELD_ALBUM_ARTIST;
	}
	if (text_is(b, x->genre, "Trip genre"))
	{
		held |= (uint32_t)LFT_FIELD_GENRE;
	}
	if (has_comment(b, x->comments, "Trip comment"))
	{
		held |= (uint32_t)LFT_FIELD_COMMENT;
	}
	if (x->track == 3 && x->track_count == 12)
	{
		held |= (uint32_t)LFT_FIELD_TRACK;
	}
	if (x->disc == 1 && x->disc_count == 2)
	{
		held |= (uint32_t)LFT_FIELD_DISC;
	}
	return held;
}

uint32_t lft_fields_held(dd_test* t, dd_view_u8 file)
{
	if (is_media(file))
	{
		const lf_media_scan_result* m = lft_scan_media(t, file, NULL);
		return m != NULL ? fields_of(&m->block, &m->properties) : 0;
	}
	{
		const lf_scan_parts* scanned = lft_scan_pack(t, file, NULL);
		const lf_properties_result* values = scanned != NULL ? still_native_properties(t, scanned) : NULL;
		return values != NULL ? fields_of(&values->block, &values->values) : 0;
	}
}

dd_string lft_describe_fields(uint32_t fields)
{
	/* By name, in a fixed order. */
	static const struct
	{
		const char* name;
		uint32_t bit;
	} names[] = {
		{"album", LFT_FIELD_ALBUM},         {"album artist", LFT_FIELD_ALBUM_ARTIST},
		{"artist", LFT_FIELD_ARTIST},       {"city", LFT_FIELD_CITY},
		{"comment", LFT_FIELD_COMMENT},     {"copyright", LFT_FIELD_COPYRIGHT},
		{"country", LFT_FIELD_COUNTRY},     {"creators", LFT_FIELD_CREATORS},
		{"credit", LFT_FIELD_CREDIT},       {"description", LFT_FIELD_DESCRIPTION},
		{"digitized", LFT_FIELD_DIGITIZED}, {"disc", LFT_FIELD_DISC},
		{"genre", LFT_FIELD_GENRE},         {"keywords", LFT_FIELD_KEYWORDS},
		{"location", LFT_FIELD_LOCATION},   {"orientation", LFT_FIELD_ORIENTATION},
		{"rating", LFT_FIELD_RATING},       {"recorded", LFT_FIELD_RECORDED},
		{"source", LFT_FIELD_SOURCE},       {"state", LFT_FIELD_STATE},
		{"taken", LFT_FIELD_TAKEN},         {"title", LFT_FIELD_TITLE},
		{"track", LFT_FIELD_TRACK},         {"year", LFT_FIELD_YEAR},
	};
	lft_buf out = lft_builder();
	size_t i;
	for (i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		if ((fields & names[i].bit) != 0)
		{
			if (out.len != 0)
			{
				lft_put_text(&out, ", ");
			}
			lft_put_text(&out, names[i].name);
		}
	}
	return dd_string_of_bytes(lft_buf_view(&out));
}

dd_string lft_scan_fault(dd_test* t, dd_view_u8 file)
{
	if (is_media(file))
	{
		const lf_media_scan_result* m = lft_scan_media(t, file, NULL);
		if (m == NULL)
		{
			return dd_string_of_bytes(lft_str("media scan: the call failed"));
		}
		if (m->success != 0)
		{
			return dd_string_make(NULL, 0);
		}
		{
			const dd_string why = lft_block_text(&m->block, m->error.text);
			return dd_string_of_bytes(lft_cat(2, lft_str("media scan: "), dd_string_bytes(why)));
		}
	}
	{
		const lf_scan_record r = lft_scan(t, file, NULL);
		if (lf_scan_has(&r, LF_SCAN_SUCCESS))
		{
			return dd_string_make(NULL, 0);
		}
		return dd_string_of_bytes(lft_cat(2, lft_str("scan: "), dd_string_bytes(lf_short_text_string(&r.error))));
	}
}

/* A failure that names the case: label, then what was found where something else was expected. */
static void fail_labelled(dd_test* t, const char* label, const char* what, dd_string found, dd_string expected)
{
	const dd_view_u8 text = lft_cat(9, lft_str(label), lft_str(": "), lft_str(what), lft_str(": found '"),
	                                dd_string_bytes(found), lft_str("', expected '"), dd_string_bytes(expected),
	                                lft_str("'"), lft_u8s(1, 0));
	(void)dd_test_failed_at(t, __FILE__, __LINE__, text.p != NULL ? (const char*)text.p : what);
}

void lft_check_round_trip(dd_test* t, const char* label, dd_view_u8 original, uint32_t kept)
{
	lf_xmp_meta* packet = lft_xmp(t);
	lft_round_trip trip;
	dd_string fault;
	uint32_t held;
	const lf_properties_result* read;

	++t->checks;
	fault = lft_scan_fault(t, original);
	if (fault.len != 0)
	{
		fail_labelled(t, label, "the original's scan", fault, dd_string_make(NULL, 0));
		return;
	}
	if (packet == NULL)
	{
		return;
	}
	(void)lf_xmp_set_localized_text(packet, LF_XMP_NS_DC, (dd_string)DD_STR("title"), (dd_string)DD_STR(""),
	                                (dd_string)DD_STR("x-default"), (dd_string)DD_STR("Packet title"));

	trip = lft_write_every_edit(t, original, packet);
	if (trip.error.len != 0)
	{
		fail_labelled(t, label, "the plan", trip.error, dd_string_make(NULL, 0));
		return;
	}
	fault = lft_scan_fault(t, trip.rewritten);
	if (fault.len != 0)
	{
		fail_labelled(t, label, "the rewritten file's scan", fault, dd_string_make(NULL, 0));
	}
	held = lft_fields_held(t, trip.rewritten);
	++t->checks;
	if (held != kept)
	{
		fail_labelled(t, label, "the fields held", lft_describe_fields(held), lft_describe_fields(kept));
	}
	if (trip.has_patched)
	{
		DD_EXPECT(t, lft_same(trip.patched, trip.rewritten));
	}

	read = lft_read_properties(t, trip.rewritten);
	if (read == NULL)
	{
		return;
	}
	DD_EXPECT(t, lf_properties_result_ok(read));
	DD_EXPECT_STR(t, "Packet title", lft_block_text(&read->block, read->values.title));
}
