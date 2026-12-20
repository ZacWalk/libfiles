// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Positional, bounds-checked reading of a file for the format parsers. Over memory it borrows the bytes. Over
// a dd_file_reader it reads through one block-aligned window, so a parser walking a file's headers costs one read per
// block it touches rather than one per field - and over a network share every read is a round trip. Not public: calls
// take a dd_file_reader and build one of these.
//
// A failed read is a status, never a jump: a read past the end of the file sets DD_TRUNCATED, a reader that does not
// give the bytes asked of it sets DD_IO, a read too large to hold sets DD_TOO_LARGE, and a window the arena refuses
// sets the arena's status - DD_NO_MEMORY where its allocator refused, DD_LIMIT at a fixed arena's end. The first
// failure stays set. The accessors then yield zero and make no further reads. A parser checks lf_file_ok once after a
// structure, and inside any loop whose count the file gives.

#ifndef LF_FILE_INTERNAL_H
#define LF_FILE_INTERNAL_H

#include "lf_base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The window a reader over a file reads through, in bytes. */
enum
{
	LF_FILE_BLOCK_SIZE = 65536
};

typedef struct lf_file
{
	const dd_file_reader* source; /* null over memory */
	dd_view_u8 memory;            /* the whole file, over memory */
	dd_arena* arena;              /* where a window that must grow is allocated, over a reader */
	dd_slice_u8 window; /* the block-aligned window reads go through: its length is the largest it holds so far */
	uint64_t window_start;
	size_t window_len; /* bytes of the window that hold the file's bytes from window_start */
	size_t block_size;
	uint64_t size;            /* the file's length */
	uint64_t source_reads;    /* reads issued to the reader: the measure of a scan over a network share */
	uint64_t source_bytes;    /* bytes those reads returned */
	dd_status failed;         /* DD_OK until a read fails, then the first failure */
	const char* failure_text; /* words for a failure a cursor's skip or seek recorded: null for any other failure */
} lf_file;

/* A reader over bytes the caller holds. Nothing is copied. */
void lf_file_init_memory(lf_file* f, dd_view_u8 bytes);

/* A reader over source. The window is allocated in arena: a block of block_size bytes (0: LF_FILE_BLOCK_SIZE), grown
   there when one read needs more. arena must not be null; source must outlive the reader. */
void lf_file_init_reader(lf_file* f, const dd_file_reader* source, dd_arena* arena, size_t block_size);

static inline bool lf_file_ok(const lf_file* f)
{
	return f->failed == DD_OK;
}

/* A scanner that catches a failed read - keeping what it had and reporting the scan - clears the failure once it reads
   nothing more, so the scan does not discard the result for it. */
static inline void lf_file_clear_failure(lf_file* f)
{
	f->failed = DD_OK;
}

/* The failures an optional read can leave: the file's, when it reads one (f may be null), and the arena's, saved before
   the read. A read whose result the scan drops sets both back with lf_optional_discard, so the scan goes on without
   it. */
typedef struct lf_optional_mark
{
	dd_status file;
	bool arena;
} lf_optional_mark;

static inline lf_optional_mark lf_optional_begin(const lf_file* f, const dd_arena* arena)
{
	lf_optional_mark mark;
	mark.file = f != NULL ? f->failed : DD_OK;
	mark.arena = arena->failed;
	return mark;
}

/* True, with the failures set back to mark, when the optional read since mark failed: its file read, or an allocation
   it made, was refused. */
bool lf_optional_discard(lf_file* f, dd_arena* arena, lf_optional_mark mark);

/* True when [offset, offset + length) lies inside the file. Both come from untrusted fields, so the sum is never
   formed. */
static inline bool lf_file_contains(const lf_file* f, uint64_t offset, uint64_t length)
{
	return offset <= f->size && length <= f->size - offset;
}

/* The whole file without copying when the reader is over memory, otherwise empty. */
dd_view_u8 lf_file_resident(const lf_file* f);

/* Borrows [offset, offset + length). Valid until the next call on this reader. Past the end, or a failed read, an empty
   view and failed. */
dd_view_u8 lf_file_view(lf_file* f, uint64_t offset, size_t length);

/* Copies dst.len bytes at offset into dst; on failure dst is zeroed. */
void lf_file_read(lf_file* f, uint64_t offset, dd_slice_u8 dst);

/* A copy of [offset, offset + length) in arena. */
dd_view_u8 lf_file_copy(lf_file* f, uint64_t offset, size_t length, dd_arena* arena);

/* The integers at offset, in the byte order their names give. Past the end they yield 0 and set failed. */
uint8_t lf_file_u8(lf_file* f, uint64_t offset);
uint16_t lf_file_be16(lf_file* f, uint64_t offset);
uint16_t lf_file_le16(lf_file* f, uint64_t offset);
uint32_t lf_file_be32(lf_file* f, uint64_t offset);
uint32_t lf_file_le32(lf_file* f, uint64_t offset);
uint64_t lf_file_be64(lf_file* f, uint64_t offset);
uint64_t lf_file_le64(lf_file* f, uint64_t offset);

/* Records a failure, unless one is already set. */
void lf_file_fail(lf_file* f, dd_status status);

/* Records a failure with words for it, unless one is already set. text is static. */
void lf_file_fail_text(lf_file* f, dd_status status, const char* text);

#ifdef __cplusplus
}
#endif

#endif
