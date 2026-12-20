// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The base every libfiles source file uses beside dd.h: stopping on a broken invariant, the checked view and
// slice accessors over dd.h's types, text built into a caller's storage, byte-order loads from memory a caller has
// bounds-checked, and the lists a draft grows in scratch. Arenas, the packer, the block resolvers, the reader and
// writer and checked arithmetic are dd.h's.

#ifndef LF_BASE_INTERNAL_H
#define LF_BASE_INTERNAL_H

#include "libfiles/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Stopping ----------------------------------------------------------------------------------------------- */

/* A broken invariant: a bug, never malformed input. Reports what failed and where, then stops the program. */
#ifdef __cplusplus
[[noreturn]] void lf_trap(const char* what, const char* file, int line);
#else
_Noreturn void lf_trap(const char* what, const char* file, int line);
#endif

#define LF_CHECK(condition) ((condition) ? (void)0 : lf_trap(#condition, __FILE__, __LINE__))

/* ---- Views and slices --------------------------------------------------------------------------------------- */

/* A view of len bytes at p, which must not be null unless len is 0. */
static inline dd_view_u8 lf_view_u8_make(const uint8_t* p, size_t len)
{
	dd_view_u8 v;
	LF_CHECK(p != NULL || len == 0);
	v.p = p;
	v.len = len;
	return v;
}

/* [off, off + len) of v. */
static inline dd_view_u8 lf_view_u8_sub(dd_view_u8 v, size_t off, size_t len)
{
	dd_view_u8 r;
	LF_CHECK(off <= v.len && len <= v.len - off);
	/* Only a view of no bytes has no pointer, and from it off is 0: nothing is added to a null pointer. */
	r.p = off != 0 ? v.p + off : v.p;
	r.len = len;
	return r;
}

/* Everything from off to the end. */
static inline dd_view_u8 lf_view_u8_from(dd_view_u8 v, size_t off)
{
	LF_CHECK(off <= v.len);
	return lf_view_u8_sub(v, off, v.len - off);
}

static inline uint8_t lf_view_u8_at(dd_view_u8 v, size_t i)
{
	LF_CHECK(i < v.len);
	return v.p[i];
}

static inline dd_slice_u8 lf_slice_u8_make(uint8_t* p, size_t len)
{
	dd_slice_u8 s;
	LF_CHECK(p != NULL || len == 0);
	s.p = p;
	s.len = len;
	return s;
}

static inline dd_slice_u8 lf_slice_u8_sub(dd_slice_u8 s, size_t off, size_t len)
{
	dd_slice_u8 r;
	LF_CHECK(off <= s.len && len <= s.len - off);
	r.p = s.p != NULL ? s.p + off : NULL;
	r.len = len;
	return r;
}

static inline dd_view_u8 lf_slice_u8_view(dd_slice_u8 s)
{
	return dd_slice_u8_view(s);
}

/* Copies all of src to the start of dst, which must be large enough. They may overlap. */
static inline void lf_slice_u8_copy(dd_slice_u8 dst, dd_view_u8 src)
{
	LF_CHECK(src.len <= dst.len);
	if (src.len != 0)
	{
		memmove(dst.p, src.p, src.len);
	}
}

static inline void lf_slice_u8_fill(dd_slice_u8 dst, uint8_t value)
{
	if (dst.len != 0)
	{
		memset(dst.p, value, dst.len);
	}
}

/* ---- Text --------------------------------------------------------------------------------------------------- */

/* The text of len bytes at p, which must not be null unless len is 0. */
static inline dd_string lf_string_make(const uint8_t* p, size_t len)
{
	dd_string s;
	LF_CHECK(p != NULL || len == 0);
	s.p = p;
	s.len = len;
	return s;
}

static inline dd_string lf_string_sub(dd_string s, size_t off, size_t len)
{
	dd_string r;
	LF_CHECK(off <= s.len && len <= s.len - off);
	r.p = s.p != NULL ? s.p + off : NULL;
	r.len = len;
	return r;
}

/* Text built into a caller's storage. What does not fit is cut, and `truncated` says so. p[len] is always 0, so the
   text can be handed to a system call as it is. */
typedef struct lf_string_buf
{
	uint8_t* p;
	size_t len;
	size_t cap; /* the most text it holds: the storage's size less the terminator */
	bool truncated;
} lf_string_buf;

static inline lf_string_buf lf_string_buf_make(dd_slice_u8 storage)
{
	lf_string_buf b;
	b.p = storage.len != 0 ? storage.p : NULL; /* no room even for the terminator: nothing is ever written */
	b.len = 0;
	b.cap = storage.len != 0 ? storage.len - 1 : 0;
	b.truncated = false;
	if (b.p != NULL)
	{
		b.p[0] = 0;
	}
	return b;
}

static inline void lf_string_buf_add(lf_string_buf* b, dd_string s)
{
	size_t take = s.len;
	if (take > b->cap - b->len)
	{
		take = b->cap - b->len;
		b->truncated = true;
	}
	if (take != 0)
	{
		memcpy(b->p + b->len, s.p, take);
	}
	b->len += take;
	if (b->p != NULL)
	{
		b->p[b->len] = 0;
	}
}

static inline void lf_string_buf_add_u64(lf_string_buf* b, uint64_t value)
{
	uint8_t digits[20];
	size_t n = 0;
	do
	{
		digits[sizeof digits - 1 - n] = (uint8_t)('0' + value % 10);
		value /= 10;
		++n;
	} while (value != 0);
	lf_string_buf_add(b, lf_string_make(digits + sizeof digits - n, n));
}

static inline dd_string lf_string_buf_text(const lf_string_buf* b)
{
	return lf_string_make(b->p, b->len);
}

/* ---- Byte order, from memory already checked to hold the bytes ----------------------------------------------- */

static inline uint16_t lf_load_be16(const uint8_t* p)
{
	return (uint16_t)(((uint32_t)p[0] << 8) | (uint32_t)p[1]);
}

static inline uint16_t lf_load_le16(const uint8_t* p)
{
	return (uint16_t)(((uint32_t)p[1] << 8) | (uint32_t)p[0]);
}

static inline uint32_t lf_load_be32(const uint8_t* p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline uint32_t lf_load_le32(const uint8_t* p)
{
	return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[0];
}

/* ---- Drafts: lists grown in scratch while a result is interpreted -------------------------------------------- */

/* Appends one element of size bytes, aligned to align, to a list held as items, count and capacity in the arena. The
   list grows by doubling, in place when it is the arena's newest piece, else copied into a larger one. Returns the new
   element, zeroed; null, with the arena failed, when it cannot grow. Pointers into the list are valid until the next
   append. */
void* lf_draft_push(dd_arena* a, void** items, size_t* count, size_t* cap, size_t size, size_t align);

/* ---- Scratch as an allocator ---------------------------------------------------------------------------------- */

static inline void* lf_arena_allocator_alloc(void* ctx, size_t size)
{
	return dd_arena_alloc_uninit((dd_arena*)ctx, size, 16);
}

static inline void lf_arena_allocator_free(void* ctx, void* p, size_t size)
{
	(void)ctx;
	(void)p;
	(void)size;
}

/* An allocator that takes from an arena, aligned to 16 as a C runtime's malloc aligns, and gives nothing back - its
   frees are nothing - for what a call makes in its scratch: a packet it parses, a block it packs to read back. All of
   it goes when the arena is restored past it. a must outlive it, and the allocator must not outlive the arena's
   mark. */
static inline dd_allocator lf_arena_allocator(dd_arena* a)
{
	dd_allocator alloc;
	alloc.alloc = lf_arena_allocator_alloc;
	alloc.free = lf_arena_allocator_free;
	alloc.ctx = a;
	return alloc;
}

/* A temporary arena beside a call's scratch, to give back what one step needed before the call ends: its chunks come
   from scratch's allocator when scratch grows, and go back to it when temp is freed; else from scratch itself, through
   adapter, and go back only when scratch is restored. adapter must outlive temp; chunk_size as dd_arena_init_growable
   takes it. */
static inline void lf_temp_arena_init(dd_arena* temp, dd_arena* scratch, dd_allocator* adapter, size_t chunk_size)
{
	if (scratch->alloc != NULL)
	{
		dd_arena_init_growable(temp, scratch->alloc, chunk_size);
	}
	else
	{
		*adapter = lf_arena_allocator(scratch);
		dd_arena_init_growable(temp, adapter, chunk_size != 0 ? chunk_size : (size_t)4096);
	}
}

/* Restores a to mark, keeping a refusal it had latched before: dd_arena_restore clears it, but a helper that uses an
   arena it was handed in the middle of a caller's work must not hide the caller's failure. */
static inline void lf_arena_restore_keeping(dd_arena* a, dd_arena_mark mark)
{
	const bool failed = a->failed;
	dd_arena_restore(a, mark);
	a->failed = failed;
}

/* What a refused arena is, as a status: a fixed arena's budget reached, or a growable one's allocator refusing. */
static inline dd_status lf_arena_status(const dd_arena* a)
{
	return a->alloc != NULL ? DD_NO_MEMORY : DD_LIMIT;
}

#ifdef __cplusplus
}
#endif

#endif
