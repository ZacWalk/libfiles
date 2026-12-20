// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The caller's allocator handed to a codec whose free is not told the size - libpng's malloc_fn and free_fn,
// libjxl's JxlMemoryManager: each block carries its size and where it began before the memory the codec is given, which
// is aligned to 16 as a C runtime's malloc aligns it, for the jmp_buf libpng keeps in its struct. A codec that frees
// from its worker threads needs an allocator that is safe to call from them. lf_base.h has the allocator over an arena,
// and lf_arena_status.

#ifndef LF_CODEC_MEMORY_INTERNAL_H
#define LF_CODEC_MEMORY_INTERNAL_H

#include "lf_base.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* size bytes from alloc, aligned to 16; null when refused or when size cannot be counted with its header. */
void* lf_codec_alloc(const dd_allocator* alloc, size_t size);

/* Gives back what lf_codec_alloc returned, to the allocator it came from. Null is ignored. */
void lf_codec_free(const dd_allocator* alloc, void* p);

#ifdef __cplusplus
}
#endif

#endif
