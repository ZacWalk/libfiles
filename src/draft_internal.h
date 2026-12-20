// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The drafts the shared parts of libfiles build while they interpret a file, before dd_pack_make makes the
// block. A draft may hold pointers, strings and counts; its layout function turns it into records and refs. Drafts live
// in the call's scratch arena and are released when the call returns. A list in a draft is grown with lf_draft_push.

#ifndef LF_DRAFT_INTERNAL_H
#define LF_DRAFT_INTERNAL_H

#include "lf_base.h"
#include "libfiles/exif.h"
#include "libfiles/properties.h"
#include "libfiles/types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* One detail of a structure row: text, bytes or a table of 16-bit values, which is held as its bytes, two a value,
   little-endian. */
typedef struct lf_detail_draft
{
	uint32_t kind; /* an lf_structure_detail_kind */
	int32_t columns;
	dd_string text;
	dd_view_u8 bytes;
	dd_view_u8 values;
} lf_detail_draft;

/* One row of a structure report. */
typedef struct lf_row_draft
{
	dd_string key;
	dd_string value;
	dd_string shape;
	dd_string id;
	lf_detail_draft detail;
	int32_t depth;
	bool container;
	bool open_by_default;
} lf_row_draft;

/* A set of structure rows in draft form: the rows in file order. */
typedef struct lf_rows_draft
{
	lf_row_draft* rows;
	size_t count;
	size_t cap;
} lf_rows_draft;

/* An EXIF block's data in draft form: the same facts as lf_exif_data, with strings. Filled by the EXIF reader. */
typedef struct lf_exif_date_draft
{
	dd_string text;
	dd_string offset;
	dd_string sub_second;
} lf_exif_date_draft;

typedef struct lf_exif_draft
{
	double latitude;
	double longitude;
	double gps_time[3];
	lf_exif_date_draft modified;
	lf_exif_date_draft original;
	lf_exif_date_draft digitized;
	float f_number;
	float exposure_time;
	float focal_length;
	float altitude;
	float speed;
	dd_string camera_make;
	dd_string camera_model;
	dd_string lens;
	dd_string software;
	dd_string artist;
	dd_string copyright;
	dd_string description;
	dd_string comment;
	dd_string title;
	dd_string keywords;
	dd_string windows_comment;
	dd_string windows_subject;
	dd_string gps_date;
	uint32_t orientation;
	bool has_orientation;
	uint32_t focal_length_35mm;
	uint32_t iso_speed;
	int32_t rating;
	bool has_rating;
	bool has_latitude;
	bool has_longitude;
	bool has_gps_time;
} lf_exif_draft;

/* A position as drafts hold it: where a coordinate was read, or nothing. */
typedef struct lf_position_draft
{
	bool present;
	lf_gps_position position;
} lf_position_draft;

/* Packs the text of an EXIF draft, and writes the record that holds it at out - an lf_exif_data embedded in a larger
   block, so the caller reserves its bytes. out is null while measuring, and the same text is packed in the same order
   in both passes. */
void lf_pack_exif_data(dd_packer* p, const lf_exif_draft* d, lf_exif_data* out);

/* An EXIF draft packed as lf_read_exif packs a block, in arena, to be read back where it is; null when the arena
   refuses. */
const lf_exif_metadata* lf_exif_metadata_in(dd_arena* arena, const lf_exif_draft* d);

/* A TIFF stream read as lf_read_exif reads it, and packed in arena as lf_exif_metadata_in packs a draft. */
const lf_exif_metadata* lf_exif_read_in(dd_arena* arena, dd_view_u8 tiff);

/* Reserves and packs a structure report's rows, in file order, with their text and payloads. Returns the array's
   span. */
dd_span lf_pack_structure_rows(dd_packer* p, const lf_rows_draft* rows);

/* A date a tag states, with the source it came from (an lf_date_source). */
typedef struct lf_dated_draft
{
	lf_date when;
	uint32_t source;
} lf_dated_draft;

/* A comment: its text and its language. */
typedef struct lf_media_text_draft
{
	dd_string text;
	dd_string language;
} lf_media_text_draft;

/* A face region in draft form: its area and the name of the person in it. */
typedef struct lf_face_draft
{
	lf_region_area area;
	dd_string name;
	bool has_area;
} lf_face_draft;

/* The shared properties in draft form: the same facts as lf_properties_data, with the text, the lists and the dates a
   draft keeps in memory. The properties layout packs it into the record, in the same order in both passes. Each list is
   grown with lf_draft_push. */
typedef struct lf_properties_draft
{
	lf_gps_position location;
	double altitude;
	double speed;
	double f_number;
	double exposure_time;
	double focal_length;
	uint64_t stated;
	uint64_t joined;
	lf_date created;
	lf_date original_release;
	lf_date digitized;
	lf_date modified;
	dd_string title;
	dd_string artist;
	dd_string album;
	dd_string album_artist;
	dd_string composer;
	dd_string performer;
	dd_string genre;
	dd_string publisher;
	dd_string copyright;
	dd_string description;
	dd_string synopsis;
	dd_string show;
	dd_string encoder;
	dd_string camera_make;
	dd_string camera_model;
	dd_string lens;
	dd_string city;
	dd_string state;
	dd_string country;
	dd_string credit;
	dd_string source;
	dd_string copyright_url;
	dd_string label;
	dd_string raw_file_name;
	lf_media_text_draft* comments;
	size_t comment_count;
	size_t comment_cap;
	dd_string* keywords;
	size_t keyword_count;
	size_t keyword_cap;
	dd_string* creators;
	size_t creator_count;
	size_t creator_cap;
	dd_string* people;
	size_t people_count;
	size_t people_cap;
	lf_face_draft* faces;
	size_t face_count;
	size_t face_cap;
	lf_dated_draft* dates;
	size_t date_count;
	size_t date_cap;
	int32_t rating;
	int32_t year;
	int32_t track;
	int32_t track_count;
	int32_t disc;
	int32_t disc_count;
	int32_t season;
	int32_t episode;
	int32_t episode_count;
	int32_t media_kind;
	int32_t focal_length_35mm;
	int32_t iso_speed;
	int32_t faces_width;
	int32_t faces_height;
	bool has_rating;
	bool has_media_kind;
	bool has_location;
	bool has_altitude;
	bool has_orientation;
	uint32_t orientation;
	uint32_t panorama;
} lf_properties_draft;

/* Packs a properties draft into the record at out (an lf_properties_data embedded in a larger block; out is null while
   measuring). Its text, lists and dates are packed in the same order in both passes. */
void lf_pack_properties_data(dd_packer* p, const lf_properties_draft* d, lf_properties_data* out);

/* The scratch a call works in: the caller's arena, restored to its mark when the call returns; else, when the caller
   gave none, a growable arena over alloc, freed then; else a fixed arena over nothing, which refuses every piece, so a
   call that needs scratch and was given neither fails cleanly. */
typedef struct lf_scratch
{
	dd_arena own;
	dd_arena* arena;
	dd_arena_mark mark;
	bool borrowed;
} lf_scratch;

static inline void lf_scratch_begin(lf_scratch* s, dd_arena* scratch, const dd_allocator* alloc)
{
	s->borrowed = scratch != NULL;
	if (scratch != NULL)
	{
		s->arena = scratch;
	}
	else
	{
		if (alloc != NULL)
		{
			dd_arena_init_growable(&s->own, alloc, 0);
		}
		else
		{
			dd_arena_init(&s->own, dd_slice_u8_make(NULL, 0));
		}
		s->arena = &s->own;
	}
	s->mark = dd_arena_save(s->arena);
}

static inline void lf_scratch_end(lf_scratch* s)
{
	if (s->borrowed)
	{
		dd_arena_restore(s->arena, s->mark);
	}
	else
	{
		dd_arena_free(&s->own);
	}
}

#ifdef __cplusplus
}
#endif

#endif
