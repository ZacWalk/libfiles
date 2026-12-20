// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Reading an IPTC-IIM block for what it says: the fields an organizer files, and the listing an inspector
// shows. The walk follows IIM 4.1's extended lengths and stops at a header it cannot trust; text is UTF-8 where it is
// valid and Windows-1252 where it is not, as Photoshop and the wire services wrote it for years.
//
// Each result is ONE block, packed through the caller's dd_pack: in its buffer when it fits, else from its allocator,
// freed with dd_block_free(&result->block, pack->alloc) when pack->allocated says so; DD_TOO_SMALL with pack->needed
// for a buffer too small and no allocator.

#ifndef LF_IPTC_H
#define LF_IPTC_H

#include "libfiles/base.h"
#include "libfiles/result.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	LF_IPTC_FIELDS_MAGIC = 0x4C464946, /* 'LFIF' */
	LF_IPTC_FIELDS_VERSION = 2
};

/* The application record's datasets an organizer files. A single one holds the text of the last dataset that had any,
   with its padding of NULs removed; the repeatable ones keep every dataset, in order. Text is UTF-8. */
typedef struct lf_iptc_fields
{
	dd_block block;
	dd_span keywords;   /* 2:25, an array of refs to text */
	dd_span bylines;    /* 2:80, an array of refs to text */
	dd_ref object_name; /* 2:5 */
	dd_ref caption;     /* 2:120, its CR line ends read as LF */
	dd_ref city;        /* 2:90 */
	dd_ref state;       /* 2:95 */
	dd_ref country;     /* 2:101 */
	dd_ref credit;      /* 2:110 */
	dd_ref source;      /* 2:115 */
	dd_ref copyright;   /* 2:116 */
	/* CCYYMMDD and HHMMSS+HHMM as the last dataset of each stored them, whitespace trimmed. */
	dd_ref date_created;          /* 2:55 */
	dd_ref time_created;          /* 2:60 */
	dd_ref digital_creation_date; /* 2:62 */
	dd_ref digital_creation_time; /* 2:63 */
} lf_iptc_fields;

/* Reads the fields of an IPTC-IIM block into *out. scratch must not be null; error may be. */
dd_status lf_read_iptc(dd_view_u8 block, dd_arena* scratch, dd_pack* pack, const lf_iptc_fields** out, dd_error* error);

/* The keywords and by-lines of a field block, each the text of one dataset in order. */
static inline lf_ref_list lf_iptc_keywords(const lf_iptc_fields* fields)
{
	return lf_block_ref_list(&fields->block, fields->keywords);
}

static inline lf_ref_list lf_iptc_bylines(const lf_iptc_fields* fields)
{
	return lf_block_ref_list(&fields->block, fields->bylines);
}

/* One dataset of a listing. Block record. */
typedef struct lf_iptc_listing_entry
{
	dd_ref title; /* the dataset's title in the IIM table - "Keywords", "By-line" - or "?" for one it lacks */
	dd_ref value; /* a number for the numeric formats, else the text */
	uint32_t record;
	uint32_t dataset;
} lf_iptc_listing_entry;

enum
{
	LF_IPTC_LISTING_MAGIC = 0x4C46494C, /* 'LFIL' */
	LF_IPTC_LISTING_VERSION = 2
};

typedef struct lf_iptc_listing
{
	dd_block block;
	dd_span entries; /* an array of lf_iptc_listing_entry */
} lf_iptc_listing;

typedef struct lf_iptc_listing_entry_list
{
	const lf_iptc_listing_entry* p;
	size_t len;
} lf_iptc_listing_entry_list;

static inline lf_iptc_listing_entry_list lf_iptc_listing_entries(const lf_iptc_listing* listing)
{
	lf_iptc_listing_entry_list list;
	size_t count = 0;
	list.p = (const lf_iptc_listing_entry*)dd_block_array(&listing->block, listing->entries,
	                                                      sizeof(lf_iptc_listing_entry), 4, &count);
	list.len = count;
	return list;
}

/* Every dataset in order but the binary ones - a preview, the character set's escape - with its title and its value as
   text. One with no text left once its NULs are removed is not listed. scratch must not be null; error may be. */
dd_status lf_list_iptc(dd_view_u8 block, dd_arena* scratch, dd_pack* pack, const lf_iptc_listing** out,
                       dd_error* error);

/* IPTC text: as it is where it is valid UTF-8, and read as Windows-1252 where it is not. Writes it into out when
   out.len holds it, and returns its length either way: call with an empty out to size it first. */
size_t lf_iptc_text(dd_view_u8 bytes, dd_slice_u8 out);

#ifdef __cplusplus
}
#endif

#endif
