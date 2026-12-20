// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Listing an EXIF block for an inspector: every entry of every directory with its name, its English title and
// description, and its value as text, the maker note decoded where its maker's format is known, and the thumbnail. The
// listing reads as libexif's does - the entries it takes from a damaged block, its names, titles and words - so that an
// application that lists EXIF with libexif shows the same.
//
// The listing is ONE block, lf_exif_listing, packed through the caller's dd_pack.

#ifndef LF_EXIF_LISTING_H
#define LF_EXIF_LISTING_H

#include "libfiles/base.h"
#include "libfiles/exif.h"
#include "libfiles/result.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* One entry of a directory. Block record. Its name, title and description are present only where the flags say. */
typedef struct lf_exif_listing_entry
{
	dd_ref name;        /* "ExposureTime", "GPSLatitude": none for a tag libexif's table does not record there */
	dd_ref title;       /* libexif's English title: "Exposure Time", "Latitude" */
	dd_ref description; /* its description, empty where the table gives none */
	dd_ref value; /* the value as text: "1/60 sec.", "f/2.8", "Top-left", "72"; for a blob, "4 bytes undefined data" */
	dd_ref bytes; /* the value as stored */
	uint32_t tag;
	uint32_t type;
	uint32_t count;
	uint32_t has_name;
	uint32_t has_title;
	uint32_t has_description;
} lf_exif_listing_entry;

/* A directory that holds an entry: IFD0, IFD1, Exif, GPS or Interoperability. Block record. */
typedef struct lf_exif_listing_directory
{
	dd_span entries;    /* an array of lf_exif_listing_entry */
	uint32_t directory; /* an lf_exif_directory */
	uint32_t pad;
} lf_exif_listing_directory;

/* One value of a maker note: Canon's, Fuji's, Nikon's, Olympus', Pentax's and the formats like them. An array of
   settings is listed a value at a time. Block record. */
typedef struct lf_exif_maker_note_value
{
	dd_ref name;
	dd_ref title;
	dd_ref description;
	dd_ref value;
	uint32_t id;
	uint32_t has_name;
	uint32_t has_title;
	uint32_t has_description;
} lf_exif_maker_note_value;

enum
{
	LF_EXIF_LISTING_MAGIC = 0x4C46454C, /* 'LFEL' */
	LF_EXIF_LISTING_VERSION = 2
};

/* An EXIF block listed. */
typedef struct lf_exif_listing
{
	dd_block block;
	/* An array of lf_exif_listing_directory: each directory that holds an entry, in the order IFD0, IFD1, Exif, GPS,
	   Interoperability. */
	dd_span directories;
	dd_span maker_note; /* an array of lf_exif_maker_note_value */
	dd_ref thumbnail;   /* the thumbnail the JPEGInterchangeFormat entries point to */
	uint32_t little_endian;
	uint32_t pad;
} lf_exif_listing;

typedef struct lf_exif_listing_directory_list
{
	const lf_exif_listing_directory* p;
	size_t len;
} lf_exif_listing_directory_list;

typedef struct lf_exif_listing_entry_list
{
	const lf_exif_listing_entry* p;
	size_t len;
} lf_exif_listing_entry_list;

typedef struct lf_exif_maker_note_value_list
{
	const lf_exif_maker_note_value* p;
	size_t len;
} lf_exif_maker_note_value_list;

static inline lf_exif_listing_directory_list lf_exif_listing_directories(const lf_exif_listing* listing)
{
	lf_exif_listing_directory_list list;
	size_t count = 0;
	list.p = (const lf_exif_listing_directory*)dd_block_array(&listing->block, listing->directories,
	                                                          sizeof(lf_exif_listing_directory), 4, &count);
	list.len = count;
	return list;
}

/* The entries of one of the listing's directories. */
static inline lf_exif_listing_entry_list lf_exif_directory_entries(const lf_exif_listing* listing,
                                                                   const lf_exif_listing_directory* directory)
{
	lf_exif_listing_entry_list list;
	size_t count = 0;
	list.p = (const lf_exif_listing_entry*)dd_block_array(&listing->block, directory->entries,
	                                                      sizeof(lf_exif_listing_entry), 4, &count);
	list.len = count;
	return list;
}

static inline lf_exif_maker_note_value_list lf_exif_listing_maker_notes(const lf_exif_listing* listing)
{
	lf_exif_maker_note_value_list list;
	size_t count = 0;
	list.p = (const lf_exif_maker_note_value*)dd_block_array(&listing->block, listing->maker_note,
	                                                         sizeof(lf_exif_maker_note_value), 4, &count);
	list.len = count;
	return list;
}

/* libexif's EXIF_DATA_OPTION_IGNORE_UNKNOWN_TAGS, which its defaults set: an entry whose tag libexif's table does not
   name in its directory is left out, and a maker note decoder gives a value it does not know no name or title - as
   Canon's does for an unknown part of its settings. Off by default. Input only. */
typedef struct lf_exif_listing_options
{
	bool ignore_unknown_tags;
} lf_exif_listing_options;

/* Lists an EXIF block, from its "Exif\0\0" signature or its byte-order mark. Only the first 65,534 bytes are read for
   directories, as libexif reads them; a maker note may lie anywhere. options may be null; scratch must not be. The
   listing is packed into *out through pack, freed with dd_block_free(&(*out)->block, pack->alloc) when pack->allocated
   says so; DD_TOO_SMALL with pack->needed for a buffer too small and no allocator. */
dd_status lf_list_exif(dd_view_u8 block, const lf_exif_listing_options* options, dd_arena* scratch, dd_pack* pack,
                       const lf_exif_listing** out, dd_error* error);

/* The name of a TIFF type, as the listing gives it: "Short", "Rational", "ASCII"; empty for a type past DOUBLE. Static
   text. */
dd_string lf_exif_type_name(uint16_t type);

#ifdef __cplusplus
}
#endif

#endif
