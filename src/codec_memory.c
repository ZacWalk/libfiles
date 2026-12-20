// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The caller's allocator for codecs that free without a size: a header of the block's start and size before
// the memory given out, which lf_codec_free reads back.

#include "codec_memory_internal.h"

#include <string.h>

/* Where a block began and how large it was, kept just before the memory given out. */
typedef struct codec_header
{
	uintptr_t base;
	size_t size;
} codec_header;

enum
{
	codec_align = 16,
	/* The header, and room to move up to the alignment from the allocator's 8. */
	codec_overhead = sizeof(codec_header) + codec_align
};

void* lf_codec_alloc(const dd_allocator* alloc, size_t size)
{
	codec_header header;
	size_t total;
	uint8_t* base;
	uintptr_t at;

	if (!dd_add_size(size, codec_overhead, &total))
	{
		return NULL;
	}
	base = (uint8_t*)dd_alloc(alloc, total);
	if (base == NULL)
	{
		return NULL;
	}
	at = ((uintptr_t)base + sizeof header + (codec_align - 1)) & ~(uintptr_t)(codec_align - 1);
	header.base = (uintptr_t)base;
	header.size = total;
	memcpy(base + (at - (uintptr_t)base) - sizeof header, &header, sizeof header);
	return base + (at - (uintptr_t)base);
}

void lf_codec_free(const dd_allocator* alloc, void* p)
{
	codec_header header;
	uint8_t* at = (uint8_t*)p;
	uint8_t* base;

	if (p == NULL)
	{
		return;
	}
	memcpy(&header, at - sizeof header, sizeof header);
	LF_CHECK(header.base <= (uintptr_t)at && (uintptr_t)at - header.base <= codec_overhead);
	base = at - ((uintptr_t)at - header.base);
	dd_free(alloc, base, header.size);
}
