// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What libfiles adds to dd.h's vocabulary, which every libfiles call is written in: the refs an array in a
// packed result holds, and reading them back. Views, slices, strings, refs, spans, blocks, the allocator, arenas,
// statuses, pictures and files are dd.h's.
//
// A call that makes a variable-sized result packs it through a dd_pack: into the caller's buffer when it fits, else one
// allocation of exactly its size from the caller's allocator, freed with dd_block_free(&result->block, alloc). Records
// inside a block hold only fixed-width integers, float, double, dd_ref and dd_span, with explicit padding; their
// enumerations are stored as uint32_t.

#ifndef LF_BASE_H
#define LF_BASE_H

#include "dd.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The refs an array in a block holds, one an element: its keywords, its warnings. Valid as long as the block is. */
typedef struct lf_ref_list
{
	const dd_ref* p;
	size_t len;
} lf_ref_list;

/* The refs s covers in b; empty unless they lie inside it. */
static inline lf_ref_list lf_block_ref_list(const dd_block* b, dd_span s)
{
	lf_ref_list list;
	size_t count = 0;
	list.p = (const dd_ref*)dd_block_array(b, s, sizeof(dd_ref), 4, &count);
	list.len = count;
	return list;
}

/* The text at element i of a list of refs in b; empty when i is out of range or the text is not there. */
static inline dd_string lf_block_string_at(const dd_block* b, lf_ref_list refs, size_t i)
{
	return i < refs.len ? dd_block_string(b, refs.p[i]) : dd_string_make(NULL, 0);
}

#ifdef __cplusplus
}
#endif

#endif
