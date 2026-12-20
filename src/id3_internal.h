// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The one reader of an ID3v2 tag's structure - its header, its extended header and the headers
// of its frames, how each frame's data lies behind its flags, the faults that make a tag one an update
// cannot take, and the rule for which frame holds a file's XMP packet - shared by the media scan, which
// reads the frames, read_packet, which reads the packet, and the MP3 writer, which keeps the frames.

#ifndef LF_ID3_INTERNAL_H
#define LF_ID3_INTERNAL_H

#include "lf_base.h"
#include "lf_file.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	LF_ID3_HEADER_SIZE = 10
};

/* The most a tag reader holds of one frame - room for a 16 MiB picture and the fields before it - and the most frames
   one tag is read for: far past any tagger's, and short of what a crafted tag could make a reader hold. */
enum
{
	LF_ID3_MAX_FRAME = ((16u << 20) + (64u << 10)),
	LF_ID3_MAX_FRAMES = 65536
};

/* The faults a walk finds. */
static const char LF_ID3_DAMAGED_EXTENDED_HEADER[] = "the ID3 tag's extended header is damaged";
static const char LF_ID3_FRAME_OVERRAN[] = "an ID3 frame runs past the end of its tag";

/* Seven bits a byte, most significant first. */
uint32_t lf_id3_syncsafe(const uint8_t* p);

typedef struct lf_id3_header
{
	/* The major version: 2, 3 or 4 for ID3v2.2, 2.3 and 2.4. */
	uint32_t version;
	uint8_t revision;
	uint8_t flags;
	/* What follows the header up to any footer: the extended header, the frames and the padding. */
	uint64_t size;
	/* False when a byte of the size has its high bit set, which a syncsafe size never has: damage. */
	bool size_syncsafe;
} lf_id3_header;

/* A version libfiles reads and writes: 2.2, 2.3 or 2.4, its revision not 0xFF. */
static inline bool lf_id3_known_version(const lf_id3_header* h)
{
	return h->version >= 2 && h->version <= 4 && h->revision != 0xFF;
}

/* ID3v2.2 and 2.3 unsynchronise the whole tag after its header; ID3v2.4 each frame. */
static inline bool lf_id3_unsynchronised(const lf_id3_header* h)
{
	return (h->flags & 0x80) != 0;
}

static inline bool lf_id3_extended(const lf_id3_header* h)
{
	return h->version >= 3 && (h->flags & 0x40) != 0;
}

/* ID3v2.2's compression, for which no scheme was ever defined: such a tag cannot be read. */
static inline bool lf_id3_compressed(const lf_id3_header* h)
{
	return h->version == 2 && (h->flags & 0x40) != 0;
}

static inline bool lf_id3_has_footer(const lf_id3_header* h)
{
	return h->version == 4 && (h->flags & 0x10) != 0;
}

/* Where the frames and padding end, from the start of the tag. */
static inline uint64_t lf_id3_end(const lf_id3_header* h)
{
	return LF_ID3_HEADER_SIZE + h->size;
}

/* What the whole tag takes, its footer included. */
static inline uint64_t lf_id3_total(const lf_id3_header* h)
{
	return lf_id3_end(h) + (lf_id3_has_footer(h) ? LF_ID3_HEADER_SIZE : 0);
}

/* The header in the first ten bytes. False when they do not begin "ID3". */
bool lf_id3_parse_header(dd_view_u8 bytes, lf_id3_header* out);

/* What an ID3v2 tag at the start of a file's first bytes takes, footer included, as lf_identify reads it: a version
   from 2 to 4 and a syncsafe size; 0 when there is none. */
uint64_t lf_leading_id3_size(dd_view_u8 head);

/* Where the frames begin in [begin, end) of the file, after the extended header when the tag has one. False when the
   extended header's size is damaged, or the file cannot be read. */
bool lf_id3_frames_begin(lf_file* f, const lf_id3_header* header, uint64_t begin, uint64_t end, uint64_t* out);

typedef struct lf_id3_frame
{
	/* Four characters, or three in ID3v2.2. */
	char id[4];
	size_t id_length;
	/* Where the frame's header lies in what the walk reads, and the size of its body as stored there. */
	uint64_t offset;
	size_t header_size;
	uint64_t size;
	/* ID3v2.3 and 2.4's status and format flags, the format flags in the low byte. ID3v2.2 has none. */
	uint16_t flags;
} lf_id3_frame;

static inline uint64_t lf_id3_frame_body(const lf_id3_frame* f)
{
	return f->offset + f->header_size;
}

/* How an ID3v2.4 tag's frame sizes are written: syncsafe as the standard has them - though a size with a high bit set
   can only be a plain number - or all as plain numbers, as iTunes wrote some. */
typedef enum lf_id3_sizes
{
	LF_ID3_SIZES_STANDARD,
	LF_ID3_SIZES_PLAIN,
} lf_id3_sizes;

/* The frames of a tag, front to back, in [begin, end) of the file. */
typedef struct lf_id3_frame_walker
{
	lf_file* file;
	uint32_t version;
	uint64_t position;
	uint64_t end;
	lf_id3_sizes sizes;
	/* The walk ended at a frame that runs past the end of the tag. */
	bool overran;
	/* The walk ended at bytes that are neither a frame, the padding nor the end. */
	bool stray;
} lf_id3_frame_walker;

void lf_id3_walker_init(lf_id3_frame_walker* walker, lf_file* file, uint32_t version, uint64_t begin, uint64_t end,
                        lf_id3_sizes sizes);

/* The next frame into out. False at the padding or the end, at bytes that are not a frame's header, or at a frame that
   claims more than the tag has left; a file read that fails leaves the file failed, which the caller checks. */
bool lf_id3_walker_next(lf_id3_frame_walker* walker, lf_id3_frame* out);

/* Whether reading every ID3v2.4 frame size of the tag at offset as a plain number walks its frames to their end. */
bool lf_id3_walks_with_plain_sizes(lf_file* f, uint64_t offset, const lf_id3_header* tag);

/* The one rule for when a tag's frames are walked again with plain sizes: iTunes wrote ID3v2.4 tags with ID3v2.3's
   plain sizes, which read as syncsafe send the walk astray. Every reader of a tag - the scan, read_packet and the
   writer - asks this after a standard walk, so all of them see the same frames. */
bool lf_id3_retry_with_plain_sizes(lf_file* f, uint64_t offset, const lf_id3_header* tag, bool standard_walk_damaged);

/* Why the tag at offset cannot be updated, or read for its packet, before its frames are walked: an unknown version, a
   damaged size, ID3v2.2's compression, or a tag that runs past the end of the file. Null when there is no such
   fault. */
const char* lf_id3_fault(const lf_id3_header* tag, uint64_t offset, uint64_t file_size);

/* The bytes after an ID3v2.2 or 2.3 tag's header with the tag's unsynchronisation undone - each zero that follows an
   0xFF dropped - read on demand, so that a large picture is never held whole. The reader is a table over the file; it
   is made in arena, which holds its marks. */
typedef struct lf_id3_resynchronised
{
	dd_file_reader reader;
	lf_file* file;
	uint64_t end;
	uint64_t size;
	/* Where each block of the tag starts in the file, how many bytes are kept before it, and whether the byte before it
	   is an 0xFF. */
	struct lf_id3_block_mark* marks;
	size_t mark_count;
} lf_id3_resynchronised;

/* Makes the reader over [begin, end) of the file. False when the arena refuses or the file cannot be read. */
bool lf_id3_resynchronised_init(lf_id3_resynchronised* s, lf_file* file, uint64_t begin, uint64_t end, dd_arena* arena);

/* Drops the zero unsynchronisation put after each 0xFF of an ID3v2.4 frame, in place; returns the new length. */
size_t lf_id3_resynchronise(dd_slice_u8 bytes);

/* How a frame's data is stored behind its header. */
typedef struct lf_id3_frame_layout
{
	/* The bytes before the data: a group, an encryption method and a data length. */
	uint64_t prefix;
	bool unsynchronised;
	bool compressed;
	bool encrypted;
} lf_id3_frame_layout;

static inline bool lf_id3_layout_plain(const lf_id3_frame_layout* l)
{
	return !l->unsynchronised && !l->compressed && !l->encrypted;
}

lf_id3_frame_layout lf_id3_layout_of(const lf_id3_header* tag, const lf_id3_frame* f);

/* A frame's data with its unsynchronisation and compression undone and the bytes before it dropped, in arena; false
   when it is encrypted, damaged, or more than max_size before or after inflating. */
bool lf_id3_frame_data(lf_file* source, const lf_id3_frame* f, const lf_id3_frame_layout* l, size_t max_size,
                       dd_arena* arena, dd_view_u8* out);

/* What follows the owner in a PRIV frame's data when the owner, NUL-terminated, is the one named. */
bool lf_id3_owned_payload(dd_view_u8 data, dd_string owner, dd_view_u8* out);

/* A PRIV frame's packet when its owner is "XMP", trailing NULs removed: the toolkit's place for one. A view into
   data. */
bool lf_id3_xmp_payload(dd_view_u8 data, dd_view_u8* out);

/* PRIV, or PRV, the MP3 writer's name for a packet frame in ID3v2.2, which defined none. */
bool lf_is_id3_private_frame(const char* id, size_t id_length);

typedef struct lf_id3_packet_reading
{
	/* False when the tag is damaged so that its packet is unknown rather than absent. */
	bool readable;
	/* Copied into the arena the reading was made in. */
	dd_view_u8 packet;
} lf_id3_packet_reading;

/* The XMP packet of the ID3v2 tag at offset, by the rule the scan, read_packet and the writer share: the first PRIV
   frame owned by "XMP" whose data decodes, of a tag walked as lf_id3_retry_with_plain_sizes says. A tag with an id3
   fault, a damaged extended header or a frame that runs past its end has none readable. No tag there reads as a
   readable tag with no packet. */
dd_status lf_id3_packet(lf_file* f, uint64_t offset, dd_arena* arena, lf_id3_packet_reading* out);

#ifdef __cplusplus
}
#endif

#endif
