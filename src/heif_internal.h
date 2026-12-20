// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the HEIF scanner reads of a file's structure that its writer needs too: the items, where they lie and
// what refers to them, the boxes that hold them, and the metadata items the scan takes from the primary image.
// scan_heif.c is the one parser that reads them, for the scan and for the writer alike. Lists are arrays in the arena
// the layout was read in, and the items are sorted by id so a lookup is a binary search.

#ifndef LF_HEIF_INTERNAL_H
#define LF_HEIF_INTERNAL_H

#include "lf_base.h"
#include "lf_file.h"
#include "libfiles/result.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* An item's entry in the item information box. Its strings are views into the file's bytes, copied into the arena. */
typedef struct lf_heif_item_entry
{
	uint32_t id;
	uint32_t type;
	bool hidden;
	dd_string content_type;
	dd_string content_encoding;
} lf_heif_item_entry;

/* An extent of an item: the item an extent of an item built from others takes its bytes from, where iloc gives one, and
   the range. */
typedef struct lf_heif_extent
{
	uint64_t index;
	uint64_t offset;
	uint64_t length;
} lf_heif_extent;

/* An item's location: its construction method, its data reference (zero for this file), its base offset and its
   extents. */
typedef struct lf_heif_location
{
	uint32_t item;
	uint8_t method;
	uint16_t data_reference;
	uint64_t base;
	lf_heif_extent* extents;
	size_t extent_count;
} lf_heif_location;

/* An item location box's version, and the width in bytes of each of its fields. */
typedef struct lf_heif_location_format
{
	uint8_t version;
	uint32_t offset_size;
	uint32_t length_size;
	uint32_t base_size;
	uint32_t index_size;
} lf_heif_location_format;

/* An item reference: its type, the item it is from, and the items it is to. */
typedef struct lf_heif_reference
{
	uint32_t type;
	uint32_t from;
	uint32_t* to;
	size_t to_count;
} lf_heif_reference;

/* A box where it lies in the file, from its header to its end. */
typedef struct lf_heif_box_place
{
	uint32_t type;
	uint64_t offset;
	uint64_t size;
	/* Eight bytes, or sixteen with a 64-bit size. */
	uint32_t header;
	/* The size field, which is zero for a box that runs to the end of what holds it. */
	uint64_t declared;
} lf_heif_box_place;

static inline uint64_t lf_heif_box_end(const lf_heif_box_place* box)
{
	return box->offset + box->size;
}

/* A metadata item the scan reads from the primary image: its data's length as the scan reads it, and its data when the
   scan keeps a block that large. */
typedef struct lf_heif_metadata_item
{
	uint32_t id;
	uint64_t size;
	bool has_data;
	dd_view_u8 data;
} lf_heif_metadata_item;

/* What a writer needs of a file the scan reads whole. */
typedef struct lf_heif_layout
{
	uint64_t file_size;
	/* The top-level boxes the scan steps through, in order. The scan stops short of a box that begins in the file's
	   last 32 bytes, as libheif does. */
	lf_heif_box_place* boxes;
	size_t box_count;
	/* Whether a top-level box runs past the end of the file. */
	bool cut;
	/* Whether the file holds a movie box - an image sequence - whose chunk offsets a rewrite moves with the media. */
	bool movie;

	/* The meta box the scan reads - the last - with its payload: its full box header, then its children. */
	lf_heif_box_place meta;
	dd_view_u8 meta_payload;
	lf_heif_box_place* children;
	size_t child_count;
	/* Which of the children the scan reads: the first item locations, item information and references. */
	bool has_iloc_child;
	size_t iloc_child;
	bool has_iinf_child;
	size_t iinf_child;
	bool has_iref_child;
	size_t iref_child;

	lf_heif_location_format locations_format;
	lf_heif_location* locations;
	size_t location_count;
	uint8_t iinf_version;
	/* Where the item entries the item information declares end; nothing after them is read. */
	uint64_t iinf_entries_end;
	uint8_t iref_version;
	lf_heif_reference* references;
	size_t reference_count;
	/* The items, sorted by id. */
	lf_heif_item_entry* items;
	size_t item_count;
	/* Where the first idat box's data starts, which construction method 1 counts from. */
	bool has_idat_data;
	uint64_t idat_data;

	uint32_t primary;
	/* The largest id an item, a reference or an entity group gives, so a new item can take the next. */
	uint32_t largest_id;

	/* The first Exif and the last XMP item attached to the primary image, as the scan takes them. */
	bool has_exif;
	lf_heif_metadata_item exif;
	bool has_xmp;
	lf_heif_metadata_item xmp;
} lf_heif_layout;

/* The location an item has, or null when it has none. */
const lf_heif_location* lf_heif_location_of(const lf_heif_layout* layout, uint32_t id);

/* The entry an item has in the item information, or null when it has none. */
const lf_heif_item_entry* lf_heif_item_of(const lf_heif_layout* layout, uint32_t id);

/* The file as the scan reads it, into out, its arrays in arena. DD_OK when the layout was read; otherwise the status
   the file's fault gives (DD_MALFORMED with error's text for a file the scan refuses; the reader's failure, or
   DD_LIMIT, otherwise). */
dd_status lf_heif_read_layout(lf_file* f, dd_arena* arena, lf_heif_layout* out, dd_error* error);

/* An AVIF libheif wrote with an ISO 21496-1 tone map item made into one that readers of gain maps find as libavif
   writes it: the gain map's item hidden, and an 'altr' entity group of the tone map item and the primary image, the
   tone map item first. Every item's data moves with the meta box. Returns the new file in *out, in arena. DD_MALFORMED
   with error's text when the file is not one libheif writes. */
dd_status lf_heif_finish_gain_map(dd_view_u8 file, uint32_t tone_map, uint32_t gain_map, dd_arena* arena,
                                  dd_view_u8* out, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
