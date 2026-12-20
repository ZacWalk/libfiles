// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The one reader of ISO base media and QuickTime structure, shared by the MP4 media scan and the MP4 writer:
// box headers as FFmpeg reads them - the decode HEIF and JPEG XL share, with a 32-bit size of zero running to the end -
// the top-level walk, lists of boxes with QuickTime's terminator, what makes a file QuickTime, the XMP uuid box and
// where read_packet takes a packet from, and the entries of the Xtra box Windows keeps tags and a rating in.

#ifndef LF_MP4_INTERNAL_H
#define LF_MP4_INTERNAL_H

#include "bmff_internal.h"
#include "lf_base.h"
#include "lf_file.h"
#include "libfiles/result.h"
#include "libfiles/types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	LF_MP4_FTYP = 0x66747970u,    /* ftyp */
	LF_MP4_MOOV = 0x6D6F6F76u,    /* moov */
	LF_MP4_MDAT = 0x6D646174u,    /* mdat */
	LF_MP4_FREE = 0x66726565u,    /* free */
	LF_MP4_SKIP = 0x736B6970u,    /* skip */
	LF_MP4_WIDE = 0x77696465u,    /* wide */
	LF_MP4_PNOT = 0x706E6F74u,    /* pnot */
	LF_MP4_UUID = 0x75756964u,    /* uuid */
	LF_MP4_UDTA = 0x75647461u,    /* udta */
	LF_MP4_MVHD = 0x6D766864u,    /* mvhd */
	LF_MP4_XMP_BOX = 0x584D505Fu, /* XMP_ */
	LF_MP4_XTRA = 0x58747261u,    /* Xtra */
	LF_MP4_CPRT = 0x63707274u,    /* cprt */
	LF_MP4_QT_BRAND = 0x71742020u /* qt   */
};

/* The 16-byte uuid of an XMP box. */
static const uint8_t lf_mp4_xmp_uuid[16] = {0xBE, 0x7A, 0xCF, 0xCB, 0x97, 0xA9, 0x42, 0xE8,
                                            0x9C, 0x71, 0x99, 0x94, 0x91, 0xE3, 0xAF, 0xAC};

/* The largest movie box an update reads into memory. read_packet reads no packet from a file whose movie box is larger,
   since an update could not write one there. */
enum
{
	LF_MP4_MAX_MOOV = ((uint64_t)256 * 1024 * 1024)
};

typedef struct lf_mp4_box
{
	uint64_t start;
	uint64_t size;
	uint32_t type;
	uint32_t header;
	/* A size field of zero: the box runs to the end of what holds it. */
	bool to_end;
} lf_mp4_box;

static inline uint64_t lf_mp4_box_end(const lf_mp4_box* b)
{
	return b->start + b->size;
}

static inline uint64_t lf_mp4_box_payload(const lf_mp4_box* b)
{
	return b->start + b->header;
}

static inline uint64_t lf_mp4_box_payload_size(const lf_mp4_box* b)
{
	return b->size - b->header;
}

typedef enum lf_mp4_header_status
{
	LF_MP4_HEADER_BOX,
	/* Fewer than eight bytes are left, so no box starts here. */
	LF_MP4_HEADER_NONE,
	/* A 64-bit size the bytes left cannot hold. */
	LF_MP4_HEADER_CUT,
	/* A size smaller than the box's own header, or larger than the bytes left. */
	LF_MP4_HEADER_DAMAGED,
} lf_mp4_header_status;

/* The header of the box at pos, in a list that ends at end. */
lf_mp4_header_status lf_mp4_read_box(lf_file* f, uint64_t pos, uint64_t end, lf_mp4_box* out);

typedef enum lf_mp4_list_end
{
	LF_MP4_LIST_WHOLE,
	/* QuickTime's four zero bytes ended the list. */
	LF_MP4_LIST_TERMINATOR,
	/* What follows the last box is not a whole box. */
	LF_MP4_LIST_DAMAGED,
} lf_mp4_list_end;

typedef void (*lf_mp4_box_visitor)(void* ctx, const lf_mp4_box* box);

/* Passes each box from start to end to visit, in order, where every byte belongs to a box but for the four zero bytes
   QuickTime may end a list with. */
lf_mp4_list_end lf_mp4_for_each_box(lf_file* f, uint64_t start, uint64_t end, lf_mp4_box_visitor visit, void* ctx);

/* The boxes a list holds, of which at most max_boxes are kept in the array the list is made in (the rest are still
   read, so that damage after them is found, and so is the first user data box). */
typedef struct lf_mp4_box_list
{
	lf_mp4_box* boxes;
	size_t count;
	/* The first user data box, found however many boxes come before it: a movie's packet is in its first, whichever
	   list of the movie's boxes it is looked for in. */
	bool has_first_user_data;
	lf_mp4_box first_user_data;
	bool terminator;
	bool damaged;
} lf_mp4_box_list;

dd_status lf_mp4_list_boxes(lf_file* f, uint64_t start, uint64_t end, size_t max_boxes, dd_arena* arena,
                            lf_mp4_box_list* out);

/* Passes each top-level box to visit, in file order. Fewer than eight bytes after the last are not a box. Returns the
   status of the walk's end: LF_MP4_HEADER_NONE when the walk reached the end of the file, else the fault that stopped
   it. */
lf_mp4_header_status lf_mp4_for_each_top_level_box(lf_file* f, lf_mp4_box_visitor visit, void* ctx);

/* The top-level boxes, as an update needs them, in arena: a box that runs past the end of the file is a fault.
   DD_MALFORMED, with error's text, for that; the reader's failure when the file cannot be read. */
dd_status lf_mp4_top_level_boxes(lf_file* f, dd_arena* arena, lf_mp4_box_list* out, dd_error* error);

bool lf_mp4_is_xmp_uuid(lf_file* f, const lf_mp4_box* b);

/* A file is QuickTime when its first file type box names "qt " as its major brand, or when it has none: the oldest
   QuickTime files begin with their movie or their media. first_ftyp may be null. */
bool lf_mp4_is_quicktime(lf_file* f, const lf_mp4_box* first_ftyp);

/* The XMP_ box a QuickTime file keeps its packet in: the first in the movie's first user data box, however many boxes
   come before it. DD_MALFORMED for a movie's boxes, or the user data's, that are damaged, as an update would find
   them. */
dd_status lf_mp4_movie_xmp(lf_file* f, const lf_mp4_box_list* movie, dd_arena* arena, bool* found, lf_mp4_box* out,
                           dd_error* error);

/* The packet read_packet takes: a QuickTime file's from its movie's user data, an ISO file's from its last XMP uuid
   box, each from the other place when that is the only one it has. False when there is neither. */
bool lf_mp4_packet_place(bool quicktime, bool has_in_movie, const lf_mp4_box* in_movie, const lf_mp4_box* in_uuid,
                         lf_byte_range* out);

/* One entry of an Xtra box: its size, its name's length and name, its value count, then the values. */
typedef struct lf_mp4_xtra_entry
{
	/* The entry whole, from its size field. */
	dd_view_u8 bytes;
	/* Empty, with no values, when the name's length does not fit the entry. */
	dd_string name;
	uint32_t value_count;
	dd_view_u8 values;
} lf_mp4_xtra_entry;

typedef void (*lf_mp4_xtra_entry_visitor)(void* ctx, const lf_mp4_xtra_entry* entry);

/* Passes each entry of an Xtra box's payload to visit, to the first whose size does not fit. */
void lf_mp4_for_each_xtra_entry(dd_view_u8 content, lf_mp4_xtra_entry_visitor visit, void* ctx);

/* One value of an Xtra entry: its size, a Windows VARTYPE, then its data, numbers little-endian and text UTF-16LE. */
typedef struct lf_mp4_xtra_value
{
	uint16_t type;
	dd_view_u8 data;
} lf_mp4_xtra_value;

typedef void (*lf_mp4_xtra_value_visitor)(void* ctx, const lf_mp4_xtra_value* value);

/* Passes each of an entry's values to visit, to the first that does not fit the entry. */
void lf_mp4_for_each_xtra_value(const lf_mp4_xtra_entry* entry, lf_mp4_xtra_value_visitor visit, void* ctx);

#ifdef __cplusplus
}
#endif

#endif
