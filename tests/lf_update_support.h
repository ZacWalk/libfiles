// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the metadata writers' tests share: packets with a rating, an update planned and written in one pass
// into the test's arena, a file read back through its scan - its packet's rating, its EXIF's properties - and an ISO
// base media file's boxes read by their headers alone. Everything lives in the test's arena, between lft_begin and
// lft_end.

#ifndef LF_UPDATE_SUPPORT_H
#define LF_UPDATE_SUPPORT_H

#include "dd_test.h"
#include "lf_test_support.h"

#include "libfiles/exif.h"
#include "libfiles/properties.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	/* What lfu_rating_of answers for a file that does not scan, or holds no packet; and for a packet without a
	   rating. */
	LFU_NO_RATING = -100,
	LFU_RATING_ABSENT = -99,
	LFU_BOXES_CAP = 32
};

/* ---- Packets and updates
   ------------------------------------------------------------------------------------------- */

/* A packet with its rating set, and its x-default title when title is not empty; from the test's allocator. */
lf_xmp_meta* lfu_rated(dd_test* t, int32_t rating, dd_string title);
/* An update that writes the packet and sets no legacy field: the caller sets the fields it means. */
lf_metadata_update lfu_packet_update(const lf_xmp_meta* packet);
lf_metadata_update lfu_rating_update(dd_test* t, int32_t rating);

/* The plan an update makes of a file, its replacements in the test's arena; a refusal is in its error. */
lf_write_plan lfu_plan(dd_test* t, dd_view_u8 file, const lf_metadata_update* u);

/* The file an update makes - written whole in one pass when its plan is ok, else empty - and its plan. */
typedef struct lfu_written
{
	dd_view_u8 file;
	lf_write_plan plan;
} lfu_written;

lfu_written lfu_update(dd_test* t, dd_view_u8 file, const lf_metadata_update* u);
/* The plan's error is empty: the test fails, saying it, where it is not. */
bool lfu_planned_cleanly(dd_test* t, const lfu_written* w);
/* Whether the plan's error holds the words. */
bool lfu_refused_for(const lfu_written* w, const char* words);

/* ---- Reading back
   ------------------------------------------------------------------------------------------------- */

/* The index scan of a file, packed, with the limits given (null for the defaults); null, the test failed, where the
   call fails. */
const lf_scan_parts* lfu_scanned(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits);
bool lfu_scans_whole(dd_test* t, dd_view_u8 file);
/* Whether the scan sets a flag. */
bool lfu_scan_says(dd_test* t, dd_view_u8 file, uint32_t flag);
/* The packet the scan reads; empty where there is none. */
dd_view_u8 lfu_packet_of(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits);
/* The rating the packet a scan reads gives: LFU_NO_RATING, LFU_RATING_ABSENT, or the stars. */
int32_t lfu_rating_of(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits);
/* The EXIF a file's scan reads, and the properties it gives; null, the test failed, where they cannot be read. */
const lf_exif_metadata* lfu_exif_of(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits);
const lf_properties_result* lfu_exif_properties(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits);
/* The EXIF's rating and orientation; INT32_MIN where it states none. */
int32_t lfu_exif_rating(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits);
int32_t lfu_exif_orientation(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits);
dd_string lfu_exif_description(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits);

/* ---- Boxes
   -------------------------------------------------------------------------------------------------------- */

/* A box as a test reads one, by its header alone: its type, where it lies, its size and its header's. */
typedef struct lfu_box
{
	char type[5];
	size_t offset;
	size_t size;
	size_t header;
} lfu_box;

typedef struct lfu_box_list
{
	lfu_box p[LFU_BOXES_CAP];
	size_t len;
} lfu_box_list;

/* The boxes from from to to, as far as their headers hold: at most LFU_BOXES_CAP. */
void lfu_boxes_between(dd_view_u8 data, size_t from, size_t to, lfu_box_list* out);
const lfu_box* lfu_first_box(const lfu_box_list* boxes, const char* type);
const lfu_box* lfu_last_box(const lfu_box_list* boxes, const char* type);
/* The top-level boxes' types, comma-separated, in the test's arena. */
dd_string lfu_types_of(dd_view_u8 file);
/* A box's contents, after its header; and the first top-level box's of a type, empty where there is none. */
dd_view_u8 lfu_box_contents(dd_view_u8 file, const lfu_box* box);
dd_view_u8 lfu_first_contents(dd_view_u8 file, const char* type);

/* Text in the test's arena, terminated, for the builders that take a C string. */
const char* lfu_cstr(dd_string s);

/* ---- Blocks
   ------------------------------------------------------------------------------------------------------- */

/* The EXIF block lf_make_exif writes of the fields, in the test's arena; empty, the test failed, where it cannot. */
dd_view_u8 lfu_make_exif(dd_test* t, const lf_exif_fields* fields);
/* An EXIF block as a camera leaves one: the description "Short", and 2001:02:03 04:05:06 as the time it was taken. */
dd_view_u8 lfu_camera_exif(dd_test* t);
/* A little-endian TIFF stream whose one entry is the orientation. */
dd_view_u8 lfu_oriented_tiff(uint32_t orientation);
/* A JPEG XL Exif box's contents: the offset to the TIFF header, zero, then the stream. */
dd_view_u8 lfu_exif_box_contents(dd_view_u8 tiff);
/* Whether a date is the moment given. */
bool lfu_same_moment(lf_date d, int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute, int32_t second);

#endif
