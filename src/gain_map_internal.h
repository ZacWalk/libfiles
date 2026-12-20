// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What a gain map is found, signalled and described by, shared by the functions that find and attach a JPEG's,
// the metadata carry that leaves one behind, the metadata writer, the HEIF decoder that reads Apple's and the gain map
// arithmetic: the multi-picture index that locates a JPEG's, the metadata that marks a JPEG as one, the primary's XMP
// that says one follows, and Apple's map said in ISO 21496-1's terms.

#ifndef LF_GAIN_MAP_INTERNAL_H
#define LF_GAIN_MAP_INTERNAL_H

#include "lf_base.h"
#include "libfiles/decode.h"
#include "libfiles/xmp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The identifiers of the APP2 segments a gain map uses. MPF's is "MPF" and a NUL; ISO 21496-1's is its URN and a NUL,
   28 bytes. */
enum
{
	LF_MPF_IDENTIFIER_BYTES = 4,
	LF_ISO_GAIN_MAP_IDENTIFIER_BYTES = 28,
	LF_ISO_VERSION_BYTES = 4
};

static const char LF_MPF_IDENTIFIER[LF_MPF_IDENTIFIER_BYTES] = "MPF";
static const char LF_ISO_GAIN_MAP_IDENTIFIER[LF_ISO_GAIN_MAP_IDENTIFIER_BYTES] = "urn:iso:std:iso:ts:21496:-1";

/* One picture of a multi-picture index: its MP entry, and where the entry lies in the index - the bytes after "MPF\0",
   from which the offsets of the pictures after the first are measured. */
typedef struct lf_mpf_entry
{
	uint32_t attribute;
	uint32_t size;
	uint32_t offset;
	size_t at;
} lf_mpf_entry;

/* An index: whether it is little-endian, and its entries in order. The entries live in the arena the index was read
   in. */
typedef struct lf_mpf_index
{
	bool little_endian;
	lf_mpf_entry* entries;
	size_t count;
} lf_mpf_index;

/* The index an APP2 MPF segment holds, from the bytes after its identifier. False when malformed; the entries are made
   in arena. */
bool lf_read_mpf_index(dd_view_u8 index, dd_arena* arena, lf_mpf_index* out);

/* Writes the entry's size and offset where it lies in the index, which holds the index's bytes. */
void lf_write_mpf_entry(dd_slice_u8 index, const lf_mpf_index* mpf, const lf_mpf_entry* entry);

/* An APP2 payload, identifier and all, indexing primary_size bytes of primary - this segment among them - and the
   gain_map_size bytes that follow it. index_at is where the payload's index lies in the file: four bytes past the
   payload's start. Made in arena. */
dd_view_u8 lf_make_mpf_payload(uint64_t primary_size, uint64_t gain_map_size, uint64_t index_at, dd_arena* arena);

/* Which schemes a JPEG's own metadata follows as a gain map: Adobe's hdrgm XMP, which Ultra HDR shares; ISO 21496-1's
   APP2; Apple's auxiliary-image XMP. Read from the segments before its first scan, as many of them as header holds. */
typedef struct lf_gain_map_schemes
{
	bool adobe;
	bool iso;
	bool apple;
} lf_gain_map_schemes;

static inline bool lf_gain_map_schemes_any(lf_gain_map_schemes s)
{
	return s.adobe || s.iso || s.apple;
}

lf_gain_map_schemes lf_read_gain_map_schemes(dd_view_u8 header);

/* True for the APP2 payload of a primary's ISO 21496-1 versions, which say a gain map follows. */
bool lf_is_iso_version_segment(dd_view_u8 payload);

/* Just past the EOI of the JPEG data starts with: where a picture after it would begin. Zero when data does not start
   with a JPEG, or the JPEG is cut short. */
size_t lf_jpeg_end(dd_view_u8 data);

/* True when packet may hold gain map signalling, without parsing it. */
bool lf_may_signal_gain_map(dd_string packet);

/* True when a primary's own XMP says an Adobe gain map follows it - the hdrgm namespace Ultra HDR declares the gain
   map's version in - without parsing it. A container directory alone says no such thing: motion photos list theirs
   there too. */
bool lf_signals_adobe_gain_map(dd_string packet);

/* What a primary says follows it: the gain map's length, and whether its metadata is Adobe's. */
typedef struct lf_gain_map_signal
{
	uint64_t length;
	bool adobe;
} lf_gain_map_signal;

/* A primary's XMP made to say what follows it. With a gain map: its length in every GainMap item of the container
   directory, and hdrgm:Version when the gain map's metadata is Adobe's. With none (gain_map null): neither, the GainMap
   items removed, and the directory with them when nothing but the primary is left in it. A gain map's own XMP - which
   states hdrgm:GainMapMax - is left as it is. True when meta changed. */
bool lf_signal_gain_map(lf_xmp_meta* primary, const lf_gain_map_signal* gain_map);

/* An APP1 XMP payload, identifier and all, whose packet lf_signal_gain_map has made say what follows the primary, as
   compact as it must be to fit the segment. Empty when the packet already says it, or cannot be read or made to fit. An
   empty payload is a primary with no XMP: one is made only when an Adobe gain map follows. Made in arena. gain_map may
   be null. The signal is optional: where arena cannot take it, the attempt is given back, the result is empty, and the
   picture is written without it. */
dd_slice_u8 lf_optional_signalled_xmp(dd_view_u8 payload, const lf_gain_map_signal* gain_map, dd_arena* arena);

/* What Apple's HDR gain map is said as in ISO 21496-1's terms, once the Apple conversion has rewritten its values: an
   SDR base, gains from none to the headroom's, coded linearly, with no offsets. */
lf_gain_map_metadata lf_apple_gain_map_metadata(double headroom);

#ifdef __cplusplus
}
#endif

#endif
