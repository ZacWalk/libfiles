// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The base's functions: the trap a broken invariant stops at, and the list a draft grows in scratch.

#include "lf_base.h"

#include <stdio.h>
#include <stdlib.h>

_Noreturn void lf_trap(const char* what, const char* file, int line)
{
	(void)fprintf(stderr, "lf: check failed: %s at %s:%d\n", what, file, line);
	(void)fflush(stderr);
	abort();
}

void* lf_draft_push(dd_arena* a, void** items, size_t* count, size_t* cap, size_t size, size_t align)
{
	size_t next_cap;
	size_t old_bytes;
	size_t bytes;
	uint8_t* grown;
	uint8_t* at;

	if (*count == *cap)
	{
		next_cap = *cap != 0 ? *cap * 2 : 8;
		if (!dd_mul_size(next_cap, size, &bytes) || !dd_mul_size(*cap, size, &old_bytes))
		{
			a->failed = true;
			return NULL;
		}
		grown = (uint8_t*)dd_arena_grow(a, *items, old_bytes, bytes, align);
		if (grown == NULL)
		{
			return NULL;
		}
		*items = grown;
		*cap = next_cap;
	}
	at = (uint8_t*)*items + *count * size;
	memset(at, 0, size);
	++*count;
	return at;
}
