// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The structure RIFF files share - WAV, AVI and WebP: forms and the chunks and lists in them, with the 64-bit
// sizes of RF64 and BW64 - read by the one chunk walker the scans and the writers use, the chunk ids, and the rule for
// which `_PMX` chunk holds a WAV's or AVI's packet.
//
// A writer takes a file only as it stands whole, and refuses one that does not; a scan reads what it can of a file cut
// short. So the walker refuses nothing: it visits a chunk that runs past the end of what holds it, as the last, and its
// caller decides. The layout walk keeps a WAV's or AVI's form or chunk cut there, and notes as the layout's fault why
// the writer would not take the file.

#ifndef LF_RIFF_INTERNAL_H
#define LF_RIFF_INTERNAL_H

#include "lf_base.h"
#include "lf_file.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Four-character codes, as the number a little-endian read of their bytes gives, the code beside it. BMFF keeps its
   own, big-endian. */
enum
{
	LF_RIFF_RIFF_ID = 0x46464952u,   /* RIFF */
	LF_RIFF_RF64_ID = 0x34364652u,   /* RF64 */
	LF_RIFF_BW64_ID = 0x34365742u,   /* BW64 */
	LF_RIFF_LIST_ID = 0x5453494Cu,   /* LIST */
	LF_RIFF_JUNK_ID = 0x4B4E554Au,   /* JUNK */
	LF_RIFF_DS64_ID = 0x34367364u,   /* ds64 */
	LF_RIFF_DATA_ID = 0x61746164u,   /* data */
	LF_RIFF_PMX_ID = 0x584D505Fu,    /* _PMX */
	LF_RIFF_DISP_ID = 0x50534944u,   /* DISP */
	LF_RIFF_IDIT_ID = 0x54494449u,   /* IDIT */
	LF_RIFF_WAVE_TYPE = 0x45564157u, /* WAVE */
	LF_RIFF_AVI_TYPE = 0x20495641u,  /* AVI  */
	LF_RIFF_AVIX_TYPE = 0x58495641u, /* AVIX */
	LF_RIFF_INFO_TYPE = 0x4F464E49u, /* INFO */
	LF_RIFF_HDRL_TYPE = 0x6C726468u, /* hdrl */
	LF_RIFF_MOVI_TYPE = 0x69766F6Du  /* movi */
};

/* WebP's form and chunks. */
enum
{
	LF_RIFF_WEBP_TYPE = 0x50424557u, /* WEBP */
	LF_RIFF_VP8X_ID = 0x58385056u,   /* VP8X */
	LF_RIFF_VP8_ID = 0x20385056u,    /* VP8  */
	LF_RIFF_VP8L_ID = 0x4C385056u,   /* VP8L */
	LF_RIFF_ALPH_ID = 0x48504C41u,   /* ALPH */
	LF_RIFF_ANIM_ID = 0x4D494E41u,   /* ANIM */
	LF_RIFF_ANMF_ID = 0x464D4E41u,   /* ANMF */
	LF_RIFF_ICCP_ID = 0x50434349u,   /* ICCP */
	LF_RIFF_EXIF_ID = 0x46495845u,   /* EXIF */
	LF_RIFF_XMP_ID = 0x20504D58u     /* XMP  */
};

/* The 32-bit size an RF64 or BW64 chunk gives when its ds64 chunk holds the real one. */
static const uint32_t LF_RIFF_SIZE_IN_DS64 = 0xFFFFFFFFu;

/* No file is this large, and a 64-bit size past it would overflow the arithmetic on it. */
static const uint64_t LF_RIFF_MAX_SIZE_64 = UINT64_C(4611686018427387904); /* 2 to the 62 */

typedef struct lf_riff_chunk
{
	uint64_t start;
	uint32_t id;
	/* The payload's size: the header's, or the ds64 chunk's for an RF64 or BW64 chunk that leaves it there. */
	uint64_t size;
	/* A LIST's or RIFF's type. */
	uint32_t type;
} lf_riff_chunk;

static inline uint64_t lf_riff_chunk_payload(const lf_riff_chunk* c)
{
	return c->start + 8;
}

static inline uint64_t lf_riff_chunk_padded_size(const lf_riff_chunk* c)
{
	return 8u + c->size + (c->size & 1u);
}

static inline uint64_t lf_riff_chunk_end(const lf_riff_chunk* c)
{
	return c->start + lf_riff_chunk_padded_size(c);
}

/* The 64-bit sizes of an RF64 or BW64 file (EBU Tech 3306, ITU-R BS.2088), from the ds64 chunk that comes first in its
   form. The table - any other chunk's size, by id - is in the arena the sizes were read in. */
typedef struct lf_riff_size_entry
{
	uint32_t id;
	uint64_t size;
} lf_riff_size_entry;

typedef struct lf_riff_sizes_64
{
	uint64_t riff;
	uint64_t data;
	uint64_t samples;
	lf_riff_size_entry* table;
	size_t table_count;
} lf_riff_sizes_64;

typedef struct lf_riff_form
{
	lf_riff_chunk header;
	lf_riff_chunk* children;
	size_t child_count;
	/* Where the walk of its chunks ended: where its size says, or at the end of the file for a form that runs past
	   it. */
	uint64_t end;
} lf_riff_form;

static inline uint64_t lf_riff_form_data_end(const lf_riff_form* f)
{
	return f->header.start + 8 + f->header.size;
}

typedef struct lf_riff_layout
{
	lf_riff_form* forms;
	size_t form_count;
	bool avi;
	/* Where the first form's movie data ends, or 0. */
	uint64_t movi_end;
	/* An RF64 or BW64 file's 64-bit sizes, when it has them. */
	bool has_sizes;
	lf_riff_sizes_64 sizes;
	/* The first reason the writer cannot take the file as it stands, or null. */
	const char* fault;
} lf_riff_layout;

/* How a walk over chunks ended: at the end of what held them, at a chunk that runs past that end - visited, and the
   last - or where the visitor stopped it. */
typedef enum lf_riff_walk_end
{
	LF_RIFF_WALK_WHOLE,
	LF_RIFF_WALK_CUT,
	LF_RIFF_WALK_STOPPED,
} lf_riff_walk_end;

/* The ds64 chunk at pos, when there is one whole enough to read; its table is made in arena. False otherwise. */
bool lf_riff_read_ds64(lf_file* f, uint64_t pos, dd_arena* arena, lf_riff_sizes_64* out);

/* The size a chunk has: its header's, or the ds64 chunk's when sizes are given and the header says so. */
uint64_t lf_riff_chunk_size(uint32_t id, uint32_t size, const lf_riff_sizes_64* sizes);

/* True when the chunk's payload lies wholly before end. Its pad byte need not. */
static inline bool lf_riff_fits(const lf_riff_chunk* c, uint64_t end)
{
	return lf_riff_chunk_payload(c) <= end && c->size <= end - lf_riff_chunk_payload(c);
}

/* Calls visit, with ctx, with each chunk in [pos, end), in order, until it returns false. A chunk that runs past end,
   or past the end of the file, is visited too, as the last. */
typedef bool (*lf_riff_chunk_visitor)(void* ctx, const lf_riff_chunk* chunk);
lf_riff_walk_end lf_riff_for_each_chunk(lf_file* f, uint64_t pos, uint64_t end, const lf_riff_sizes_64* sizes,
                                        lf_riff_chunk_visitor visit, void* ctx);

/* The chunks in [pos, end) as the writer takes them, in arena: refused, with false, when one runs past end. */
bool lf_riff_parse_children(lf_file* f, uint64_t pos, uint64_t end, dd_arena* arena, lf_riff_chunk** out,
                            size_t* count);

/* The forms of a WAV or AVI file - the first, and the AVIX forms an AVI continues in - and the chunks at the top of
   each, in file order. The visitor sees each chunk as it is read, with the index of its form and where that form's
   chunks end inside the file, so a caller can read inside it before the walk moves on; when it returns false the walk
   ends there. The layout's arrays are in arena. */
typedef bool (*lf_riff_layout_visitor)(void* ctx, size_t form_index, const lf_riff_chunk* chunk, uint64_t form_end);
dd_status lf_riff_walk_layout(lf_file* f, dd_arena* arena, lf_riff_layout_visitor visit, void* ctx,
                              lf_riff_layout* out);

/* The layout the writer takes: lf_riff_walk_layout's, refused when the file is not whole - its fault set. */
dd_status lf_riff_read_layout(lf_file* f, dd_arena* arena, lf_riff_layout* out);

/* The packet chunk the scan and read_packet read. An AVI's is the first `_PMX` after `movi` in its first form, where
   the writer keeps it; otherwise, and in a WAV, it is the last there is, as the toolkit reads it. Null when there is
   none. */
const lf_riff_chunk* lf_riff_current_packet(const lf_riff_layout* layout);

/* The packet read_packet gives a whole file: the payload of the chunk lf_riff_current_packet names, without the NULs
   that may end it, copied into arena. Empty when there is none. */
dd_view_u8 lf_riff_read_current_packet(lf_file* f, const lf_riff_layout* layout, dd_arena* arena);

#ifdef __cplusplus
}
#endif

#endif
