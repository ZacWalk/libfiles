// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Updating the metadata a file stores, planned and then applied. A plan is made from a structural read of the
// file, as source byte ranges replaced in order, and it records the file it was planned from - its size and a digest of
// its head and of every range it replaces - so applying it to any other file is DD_CHANGED. A plan that changes no
// length, or adds only at the end, can be patched where the file lies, a step at a time so an interruption leaves a
// file that reads whole; any other is written in one pass from the source to a destination the caller has staged, so
// the source is never modified partway.
//
// A plan is an instance, not a result: it is made in an arena the caller gives, where its replacement data lives until
// the arena is freed or restored past it. A packet read is a packed result in the caller's dd_pack.

#ifndef LF_WRITE_H
#define LF_WRITE_H

#include "dd.h"
#include "libfiles/identify.h"
#include "libfiles/types.h"
#include "libfiles/xmp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The bytes [offset, offset + length) of the source, replaced by data. A length of zero inserts. */
typedef struct lf_replacement
{
	uint64_t offset;
	uint64_t length;
	dd_view_u8 data;
	/* When the file is patched where it lies, patches are written a step at a time, lowest first, each step flushed
	   before the next begins. A one-pass rewrite ignores it. */
	uint8_t step;
} lf_replacement;

typedef struct lf_replacement_list
{
	const lf_replacement* p;
	size_t len;
} lf_replacement_list;

/* How a file changes: source ranges replaced, sorted and never overlapping; everything between them is kept as it is. A
   plan is ok when error.status is DD_OK; otherwise error says why the file cannot be updated, and its status what kind
   of refusal it is. An instance: its replacements live in the arena it was planned in. */
typedef struct lf_write_plan
{
	uint64_t source_size;
	/* FNV-1a, 64 bits, over the source's first bytes (up to 4 KiB) and the bytes of every range a replacement replaces,
	   in order, as they were when the plan was made. */
	uint64_t source_digest;
	lf_replacement_list replacements;
	dd_error error;
} lf_write_plan;

bool lf_write_plan_ok(const lf_write_plan* plan);
/* True when no replacement changes length, so the file can be patched where it lies. */
bool lf_write_plan_in_place(const lf_write_plan* plan);
/* True when the file can be updated where it lies without moving anything it holds: every replacement keeps its length,
   except what is added at the very end of the file. */
bool lf_write_plan_patchable(const lf_write_plan* plan);
uint64_t lf_write_plan_result_size(const lf_write_plan* plan);

/* What a file holds outside its XMP packet, written wherever its format keeps it: EXIF, IPTC and Photoshop resources in
   a photo; ID3 frames, RIFF INFO, ASF attributes and MP4 boxes in audio and video. A field that is set replaces what
   the file holds, and an empty text or list removes it; a field that is not set is left as it is. Input only, read
   during the planning call. */
typedef struct lf_legacy_edits
{
	bool has_title;
	dd_string title;
	bool has_description;
	dd_string description;
	bool has_copyright;
	dd_string copyright;
	bool has_creators;
	dd_view_string creators;
	bool has_keywords;
	dd_view_string keywords;
	/* Stars from 0 to 5, and the percent scale Windows reads beside them. Without a percent, a format that keeps one
	   takes the stars' own, lf_percent_from_stars: always in ASF and MP4, which every rating writes, and in EXIF where
	   the block already holds a RatingPercent, which a reader would otherwise take over the new stars. */
	bool has_rating;
	int32_t rating;
	bool has_rating_percent;
	int32_t rating_percent;
	/* As XMP writes dates: "YYYY-MM-DDThh:mm:ss". */
	bool has_date_original;
	dd_string date_original;
	bool has_date_digitized;
	dd_string date_digitized;
	/* As XMP writes GPS coordinates: "DDD,MM,SSk" or "DDD,MM.mmk". Empty takes the coordinate and its reference out. */
	bool has_gps_latitude;
	dd_string gps_latitude;
	bool has_gps_longitude;
	dd_string gps_longitude;
	/* The orientation, 1 to 8 as EXIF numbers them: a photo's EXIF orientation. A HEIF is turned as it shows - the
	   picture libheif decodes, its images' rotations and mirrors applied - by writing them anew, and its EXIF takes the
	   orientation they come to; a JPEG XL's codestream takes it, and its EXIF with it - in one made from a JPEG, only
	   where the EXIF it gives that JPEG back with holds one to take it. */
	bool has_orientation;
	int32_t orientation;
	bool has_city;
	dd_string city;
	bool has_state;
	dd_string state;
	bool has_country;
	dd_string country;
	bool has_credit;
	dd_string credit;
	bool has_source;
	dd_string source;
	/* What audio and video tags hold - ID3 frames, RIFF INFO - beside the packet. A photo keeps its comment in Windows'
	   XPComment too, and in a UserComment its EXIF already holds; its title and description go to Windows' XPTitle and
	   XPSubject. */
	bool has_artist;
	dd_string artist;
	bool has_album;
	dd_string album;
	bool has_album_artist;
	dd_string album_artist;
	bool has_genre;
	dd_string genre;
	bool has_comment;
	dd_string comment;
	/* "3", or "3/12" with the total. */
	bool has_track;
	dd_string track;
	bool has_disc;
	dd_string disc;
	bool has_copyright_url;
	dd_string copyright_url;
	/* A year alone, for a format that keeps a date; date_digitized takes its place when both are set. */
	bool has_year;
	int32_t year;
} lf_legacy_edits;

/* What to store. Input only, read during the planning call. */
typedef struct lf_metadata_update
{
	/* The packet, serialized here in the form and place the container needs. Null leaves the file's XMP as it is. A
	   packet whose status is a failure - rejected whole as it was parsed, or an edit that could not be made - is
	   refused, and the plan's error says why, so a packet that lost what the file's held is never written over it. */
	const lf_xmp_meta* xmp;
	lf_legacy_edits legacy;
	/* For a JPEG XL that keeps its XMP or EXIF in a Brotli-compressed box: a decompressor given here overrides
	   libfiles' built-in bounded decoder, so the update reads the file as the scan read it. Null for the built-in
	   decoder. */
	const lf_brotli_decompressor* brotli;
} lf_metadata_update;

/* The file format a file's first bytes say: sixteen are enough; fewer match less. An ID3v2 tag reads as MPEG audio
   whatever follows it: lf_plan_update and lf_read_packet go by lf_identify_file, which looks past it. */
lf_file_format lf_detect_file_format(dd_view_u8 head);

bool lf_can_update(lf_file_format format);

enum
{
	LF_PACKET_RESULT_MAGIC = 0x4C46504B, /* 'LFPK' */
	LF_PACKET_RESULT_VERSION = 2
};

/* The XMP packet a file holds, found where the update would write it and where the scans find it. readable is 0 when
   the file's structure cannot be read, so its packet is unknown rather than absent. A JPEG XL container's packet is
   read from its last 'xml ' box; when that box is Brotli-compressed the packet is read with the decompressor given, or
   libfiles' bounded decoder when brotli is null. A bare JPEG XL codestream has no packet. A HEIF's is read from the XMP
   item attached to its primary image. An AIFF's packet is read from its last APPL chunk signed "XMP ", and a FLAC's
   from the ID3v2 tag some taggers put before it. A packed result: records of fixed-width integers and refs. */
typedef struct lf_packet_result
{
	dd_block block;
	dd_ref packet;
	uint32_t readable;
	uint32_t pad;
} lf_packet_result;

/* The packet of the file in source, packed into pack - the caller's buffer, or its allocator - and *out set to it;
   freed with dd_block_free when pack's allocated says so. DD_TOO_SMALL, with pack's needed set, when the buffer is too
   small and pack has no allocator. Working memory comes from scratch, or an arena over alloc when scratch is null.
   brotli may be null. */
dd_status lf_read_packet(const dd_file_reader* source, const lf_brotli_decompressor* brotli, const dd_allocator* alloc,
                         dd_arena* scratch, dd_pack* pack, const lf_packet_result** out, dd_error* error);

/* Plans an update of the file in source into *out, its replacements and their data in arena, where the plan lives. The
   planner's own drafts are in scratch, or an arena over alloc when scratch is null, released before this returns. A
   file that cannot be updated is no failure of the call's: out->error says why, and its status is returned.
   DD_NO_MEMORY or DD_LIMIT when arena or scratch refuse. *out is written whatever the status. */
dd_status lf_plan_update(const dd_file_reader* source, const lf_metadata_update* update, const dd_allocator* alloc,
                         dd_arena* scratch, dd_arena* arena, lf_write_plan* out, dd_error* error);

/* Applies a patchable plan to the file it was planned from, read through file and written through writer - the same
   file. What the plan adds at the end is written and flushed first, as bytes nothing refers to yet; then the patches, a
   step at a time, each step flushed before the next (a writer with no flush has nothing to make durable).
   DD_INVALID_ARGUMENT for a plan that is not ok or not patchable; DD_CHANGED, with nothing written, where the file is
   not the one the plan was made from - its size, or the digest of its head and the ranges the plan replaces; the
   reader's or the writer's failure where a read, a write or a flush fails - the file as the steps written so far leave
   it. Takes no memory: the file is checked through a buffer on the stack. */
dd_status lf_write_in_place(const dd_file_reader* file, const dd_file_writer* writer, const lf_write_plan* plan,
                            dd_error* error);

/* Writes the updated file to destination in one pass over the source, from offset 0, cuts the destination to the
   result's size where it can be resized, and flushes it where it can be flushed. The destination must not be the
   source. DD_INVALID_ARGUMENT for a plan that is not ok; DD_CHANGED, with nothing written, where the source is not the
   one the plan was made from, and where it is found shorter as it is copied - a destination then partly written, the
   caller's to discard; the reader's or the writer's failure where a read, a write, a resize or a flush fails. The
   copy's buffer - up to 1 MiB, as much as scratch gives down to 4 KiB - comes from scratch, or an arena over alloc when
   scratch is null. The source is never touched. */
dd_status lf_write_updated(const dd_file_reader* source, const lf_write_plan* plan, const dd_allocator* alloc,
                           dd_arena* scratch, const dd_file_writer* destination, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
