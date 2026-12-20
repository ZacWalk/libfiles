// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The positional reader's functions: the window over a file reader, the reads that go through it, and the
// sticky failure.

#include "lf_file.h"

#include <string.h>

void lf_file_init_memory(lf_file* f, dd_view_u8 bytes)
{
	memset(f, 0, sizeof *f);
	f->memory = bytes;
	f->size = bytes.len;
	f->block_size = (size_t)LF_FILE_BLOCK_SIZE;
	f->failed = DD_OK;
}

void lf_file_init_reader(lf_file* f, const dd_file_reader* source, dd_arena* arena, size_t block_size)
{
	uint8_t* first;
	LF_CHECK(arena != NULL && source != NULL);
	memset(f, 0, sizeof *f);
	f->source = source;
	f->arena = arena;
	f->block_size = block_size != 0 ? block_size : (size_t)LF_FILE_BLOCK_SIZE;
	f->size = source->size(source->ctx);
	f->failed = DD_OK;
	first = (uint8_t*)dd_arena_alloc_uninit(arena, f->block_size, 1);
	if (first == NULL)
	{
		f->failed = lf_arena_status(arena);
		return;
	}
	f->window = lf_slice_u8_make(first, f->block_size);
}

dd_view_u8 lf_file_resident(const lf_file* f)
{
	dd_view_u8 empty = {NULL, 0};
	return f->source != NULL ? empty : f->memory;
}

void lf_file_fail(lf_file* f, dd_status status)
{
	if (f->failed == DD_OK)
	{
		f->failed = status;
		f->failure_text = NULL;
	}
}

void lf_file_fail_text(lf_file* f, dd_status status, const char* text)
{
	if (f->failed == DD_OK)
	{
		f->failed = status;
		f->failure_text = text;
	}
}

bool lf_optional_discard(lf_file* f, dd_arena* arena, lf_optional_mark mark)
{
	const bool file_failed = f != NULL && mark.file == DD_OK && !lf_file_ok(f);
	const bool arena_refused = !mark.arena && arena->failed;

	if (!file_failed && !arena_refused)
	{
		return false;
	}
	if (f != NULL)
	{
		f->failed = mark.file;
	}
	arena->failed = mark.arena;
	return true;
}

/* One read of the file, counted. False, with the failure recorded, when the reader does not give all of it: the file
   was checked to hold the range, so a short read is the reader's failure, not the file's end. */
static bool lf_file_fill(lf_file* f, uint64_t offset, uint8_t* data, size_t length)
{
	size_t got = 0;
	dd_status status;
	if (length == 0)
	{
		return true;
	}
	status = f->source->read_at(f->source->ctx, offset, lf_slice_u8_make(data, length), &got);
	++f->source_reads;
	f->source_bytes += got <= length ? got : length;
	if (status != DD_OK || got != length)
	{
		lf_file_fail(f, DD_IO);
		return false;
	}
	return true;
}

/* The bytes [offset, offset + length) at a pointer valid until the next call; null, with the failure recorded, when
   they cannot be read. */
static const uint8_t* lf_file_window(lf_file* f, uint64_t offset, size_t length)
{
	uint64_t window_end, block, start, wanted_end, rounded_end, end, bytes64;
	size_t bytes;
	uint8_t* next;
	uint64_t keep_start, keep_end;
	bool ok;

	if (f->failed != DD_OK)
	{
		return NULL;
	}
	if (!lf_file_contains(f, offset, length))
	{
		lf_file_fail(f, DD_TRUNCATED);
		return NULL;
	}
	if (f->source == NULL)
	{
		return f->memory.p != NULL ? f->memory.p + offset : NULL;
	}
	if (length == 0)
	{
		return f->window.p;
	}

	window_end = f->window_start + f->window_len;
	if (f->window_len != 0 && offset >= f->window_start && offset + length <= window_end)
	{
		return f->window.p + (offset - f->window_start);
	}

	block = (uint64_t)f->block_size;
	start = offset / block * block;
	wanted_end = offset + length;
	rounded_end = wanted_end / block * block + (wanted_end % block ? block : 0);
	end = rounded_end < wanted_end ? f->size : (rounded_end < f->size ? rounded_end : f->size);
	bytes64 = end - start;
	if (bytes64 > SIZE_MAX)
	{
		lf_file_fail(f, DD_TOO_LARGE);
		return NULL;
	}
	bytes = (size_t)bytes64;

	/* The new window reuses the buffer it has when that is large enough; a larger one comes from the arena. */
	if (bytes <= f->window.len)
	{
		next = f->window.p;
	}
	else
	{
		next = (uint8_t*)dd_arena_alloc_uninit(f->arena, bytes, 1);
		if (next == NULL)
		{
			lf_file_fail(f, lf_arena_status(f->arena));
			return NULL;
		}
	}

	/* What the old window already holds of the new one is kept, so a parser stepping over a block boundary reads only
	   the block it has not seen. */
	keep_start = start > f->window_start ? start : f->window_start;
	keep_end = end < window_end ? end : window_end;
	if (keep_start < keep_end)
	{
		memmove(next + (keep_start - start), f->window.p + (keep_start - f->window_start),
		        (size_t)(keep_end - keep_start));
		ok = lf_file_fill(f, start, next, (size_t)(keep_start - start)) &&
		     lf_file_fill(f, keep_end, next + (keep_end - start), (size_t)(end - keep_end));
	}
	else
	{
		ok = lf_file_fill(f, start, next, bytes);
	}
	if (!ok)
	{
		f->window_len = 0;
		return NULL;
	}

	if (next != f->window.p)
	{
		f->window = lf_slice_u8_make(next, bytes);
	}
	f->window_start = start;
	f->window_len = bytes;
	return f->window.p + (offset - start);
}

dd_view_u8 lf_file_view(lf_file* f, uint64_t offset, size_t length)
{
	dd_view_u8 v = {NULL, 0};
	const uint8_t* p = lf_file_window(f, offset, length);
	if (p == NULL)
	{
		return v;
	}
	v.p = p;
	v.len = length;
	return v;
}

void lf_file_read(lf_file* f, uint64_t offset, dd_slice_u8 dst)
{
	const uint8_t* p;
	uint64_t window_end;

	if (dst.len == 0)
	{
		return;
	}
	if (f->failed == DD_OK && f->source != NULL && dst.len >= f->block_size)
	{
		window_end = f->window_start + f->window_len;
		if (!lf_file_contains(f, offset, dst.len))
		{
			lf_file_fail(f, DD_TRUNCATED);
		}
		else if (offset < f->window_start || offset + dst.len > window_end)
		{
			/* A read this large goes straight into the caller's buffer: through the window it would be read and then
			   copied. */
			if (!lf_file_fill(f, offset, dst.p, dst.len))
			{
				memset(dst.p, 0, dst.len);
			}
			return;
		}
	}
	p = lf_file_window(f, offset, dst.len);
	if (p == NULL)
	{
		memset(dst.p, 0, dst.len);
		return;
	}
	memcpy(dst.p, p, dst.len);
}

dd_view_u8 lf_file_copy(lf_file* f, uint64_t offset, size_t length, dd_arena* arena)
{
	dd_view_u8 v = {NULL, 0};
	dd_slice_u8 s;
	if (!lf_file_ok(f))
	{
		return v;
	}
	if (!lf_file_contains(f, offset, length))
	{
		lf_file_fail(f, DD_TRUNCATED);
		return v;
	}
	s = dd_arena_bytes(arena, length);
	if (length != 0 && s.p == NULL)
	{
		lf_file_fail(f, lf_arena_status(arena));
		return v;
	}
	lf_file_read(f, offset, s);
	if (!lf_file_ok(f))
	{
		return v;
	}
	v.p = s.p;
	v.len = length;
	return v;
}

uint8_t lf_file_u8(lf_file* f, uint64_t offset)
{
	const uint8_t* p = lf_file_window(f, offset, 1);
	return p != NULL ? p[0] : 0;
}

uint16_t lf_file_be16(lf_file* f, uint64_t offset)
{
	const uint8_t* p = lf_file_window(f, offset, 2);
	return p != NULL ? (uint16_t)((uint32_t)p[0] << 8u | (uint32_t)p[1]) : 0;
}

uint16_t lf_file_le16(lf_file* f, uint64_t offset)
{
	const uint8_t* p = lf_file_window(f, offset, 2);
	return p != NULL ? (uint16_t)((uint32_t)p[1] << 8u | (uint32_t)p[0]) : 0;
}

uint32_t lf_file_be32(lf_file* f, uint64_t offset)
{
	const uint8_t* p = lf_file_window(f, offset, 4);
	if (p == NULL)
	{
		return 0;
	}
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

uint32_t lf_file_le32(lf_file* f, uint64_t offset)
{
	const uint8_t* p = lf_file_window(f, offset, 4);
	if (p == NULL)
	{
		return 0;
	}
	return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

uint64_t lf_file_be64(lf_file* f, uint64_t offset)
{
	const uint8_t* p = lf_file_window(f, offset, 8);
	uint64_t v = 0;
	size_t i;
	if (p == NULL)
	{
		return 0;
	}
	for (i = 0; i < 8; ++i)
	{
		v = v << 8 | p[i];
	}
	return v;
}

uint64_t lf_file_le64(lf_file* f, uint64_t offset)
{
	const uint8_t* p = lf_file_window(f, offset, 8);
	uint64_t v = 0;
	size_t i;
	if (p == NULL)
	{
		return 0;
	}
	for (i = 8; i > 0; --i)
	{
		v = v << 8 | p[i - 1];
	}
	return v;
}
