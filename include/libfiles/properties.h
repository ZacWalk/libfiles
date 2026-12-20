// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What a file says about the picture or recording it holds, as one set of properties whatever the format and
// wherever the file keeps them: a photo's EXIF, IPTC and XMP, a recording's tags and XMP. Each block is read into the
// same properties by one table, which records what the block states, and the blocks are reconciled by one rule - the
// table and the rule Diffractor files a library by.
//
// A read of properties is ONE block, lf_properties_result, packed through the caller's dd_pack. The properties record,
// lf_properties_data, is also embedded in a media scan's result; lf_scan's record holds its scalars.

#ifndef LF_PROPERTIES_H
#define LF_PROPERTIES_H

#include "libfiles/base.h"
#include "libfiles/exif.h"
#include "libfiles/iptc.h"
#include "libfiles/result.h"
#include "libfiles/scan.h"
#include "libfiles/types.h"
#include "libfiles/xmp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

struct lf_media_scan_result;

/* Text in the language a tag names. Block record. */
typedef struct lf_media_text
{
	dd_ref text;
	/* ISO 639-2, empty or "und" when the tag names none. */
	dd_ref language;
} lf_media_text;

typedef struct lf_media_text_list
{
	const lf_media_text* p;
	size_t len;
} lf_media_text_list;

static inline lf_media_text_list lf_block_media_texts(const dd_block* b, dd_span s)
{
	lf_media_text_list list;
	size_t count = 0;
	list.p = (const lf_media_text*)dd_block_array(b, s, sizeof(lf_media_text), 4, &count);
	list.len = count;
	return list;
}

/* The tag a photo's date was read from. Stored as uint32_t in records. */
typedef enum lf_date_source
{
	/* EXIF's DateTimeOriginal, DateTimeDigitized and DateTime - when the file last changed - each with the zone and the
	   fraction of a second EXIF keeps beside it. */
	LF_DATE_SOURCE_EXIF_ORIGINAL,
	LF_DATE_SOURCE_EXIF_DIGITIZED,
	LF_DATE_SOURCE_EXIF_MODIFIED,
	/* EXIF's GPSDateStamp and GPSTimeStamp: the moment of the fix, in UTC. */
	LF_DATE_SOURCE_EXIF_GPS,
	/* IPTC's Date Created and Digital Creation Date, each with its time. */
	LF_DATE_SOURCE_IPTC_CREATED,
	LF_DATE_SOURCE_IPTC_DIGITIZED,
	/* XMP's photoshop:DateCreated, xmp:CreateDate, xmp:ModifyDate, exif:DateTimeDigitized and exif:DateTimeOriginal. */
	LF_DATE_SOURCE_XMP_PHOTOSHOP_CREATED,
	LF_DATE_SOURCE_XMP_CREATE,
	LF_DATE_SOURCE_XMP_MODIFY,
	LF_DATE_SOURCE_XMP_EXIF_DIGITIZED,
	LF_DATE_SOURCE_XMP_EXIF_ORIGINAL,
} lf_date_source;

/* A date, and the tag it was read from. Block record. */
typedef struct lf_dated
{
	lf_date when;
	uint32_t source; /* an lf_date_source */
	uint32_t pad;
} lf_dated;

typedef struct lf_dated_list
{
	const lf_dated* p;
	size_t len;
} lf_dated_list;

static inline lf_dated_list lf_block_dates(const dd_block* b, dd_span s)
{
	lf_dated_list list;
	size_t count = 0;
	list.p = (const lf_dated*)dd_block_array(b, s, sizeof(lf_dated), 4, &count);
	list.len = count;
	return list;
}

/* What a picture declares itself a panorama in, as Google's photo sphere schema has it declare one. Stored as
   uint32_t. */
typedef enum lf_panorama_projection
{
	LF_PANORAMA_PROJECTION_NONE,
	/* A panorama, in a projection it does not name. */
	LF_PANORAMA_PROJECTION_UNSPECIFIED,
	LF_PANORAMA_PROJECTION_EQUIRECTANGULAR,
	LF_PANORAMA_PROJECTION_CYLINDRICAL,
} lf_panorama_projection;

/* A property a block can state. Each is one bit of the stated and joined masks, in this order: they are sixty-four
   bits. */
typedef enum lf_property
{
	LF_PROPERTY_TITLE,
	LF_PROPERTY_ARTIST,
	LF_PROPERTY_ALBUM,
	LF_PROPERTY_ALBUM_ARTIST,
	LF_PROPERTY_COMPOSER,
	LF_PROPERTY_PERFORMER,
	LF_PROPERTY_GENRE,
	LF_PROPERTY_PUBLISHER,
	LF_PROPERTY_COPYRIGHT,
	LF_PROPERTY_DESCRIPTION,
	LF_PROPERTY_SYNOPSIS,
	LF_PROPERTY_SHOW,
	LF_PROPERTY_ENCODER,
	LF_PROPERTY_CAMERA_MAKE,
	LF_PROPERTY_CAMERA_MODEL,
	LF_PROPERTY_COMMENTS,
	LF_PROPERTY_KEYWORDS,
	LF_PROPERTY_RATING,
	LF_PROPERTY_YEAR,
	/* The track, the disc, the season and the episode each with what it is of. */
	LF_PROPERTY_TRACK,
	LF_PROPERTY_DISC,
	LF_PROPERTY_SEASON,
	LF_PROPERTY_EPISODE,
	LF_PROPERTY_MEDIA_KIND,
	LF_PROPERTY_ORIGINAL_RELEASE,
	LF_PROPERTY_LOCATION,
	LF_PROPERTY_ALTITUDE,
	LF_PROPERTY_SPEED,
	LF_PROPERTY_LENS,
	LF_PROPERTY_F_NUMBER,
	LF_PROPERTY_EXPOSURE_TIME,
	LF_PROPERTY_FOCAL_LENGTH,
	LF_PROPERTY_FOCAL_LENGTH_35MM,
	LF_PROPERTY_ISO_SPEED,
	LF_PROPERTY_ORIENTATION,
	LF_PROPERTY_CITY,
	LF_PROPERTY_STATE,
	LF_PROPERTY_COUNTRY,
	LF_PROPERTY_CREDIT,
	LF_PROPERTY_SOURCE,
	LF_PROPERTY_CREATORS,
	LF_PROPERTY_COPYRIGHT_URL,
	LF_PROPERTY_LABEL,
	LF_PROPERTY_RAW_FILE_NAME,
	LF_PROPERTY_PANORAMA,
	/* The people a packet names and the faces it marks. The last. */
	LF_PROPERTY_PEOPLE,
} lf_property;

/* Where a region lies on the picture as it is stored - before its orientation turns it - as fractions of the picture's
   width and height, measured from its top left corner. Block record. */
typedef struct lf_region_area
{
	double left;
	double top;
	double width;
	double height;
} lf_region_area;

/* A face a packet marks: whom it names, if anyone, and where the face is, where the packet says. Block record. */
typedef struct lf_face_region
{
	lf_region_area area;
	dd_ref name;
	uint32_t has_area;
	uint32_t pad;
} lf_face_region;

typedef struct lf_face_region_list
{
	const lf_face_region* p;
	size_t len;
} lf_face_region_list;

static inline lf_face_region_list lf_block_face_regions(const dd_block* b, dd_span s)
{
	lf_face_region_list list;
	size_t count = 0;
	list.p = (const lf_face_region*)dd_block_array(b, s, sizeof(lf_face_region), 8, &count);
	list.len = count;
	return list;
}

/* What an organizer files a picture or a recording by. Text is UTF-8, as the file holds it; empty text, zero and an
   invalid date are a property the file does not give. Block record: its refs are into the block that holds it, its
   flags 1 or 0. */
typedef struct lf_properties_data
{
	/* Numbers first, largest. */
	lf_gps_position location; /* when has_location */
	double altitude;          /* metres above sea level, negative below it; when has_altitude */
	double speed;             /* kilometres an hour, as the receiver measured it at the fix; 0 when unknown */
	double f_number;          /* a photo's lens and exposure: 0 when unknown */
	double exposure_time;     /* seconds */
	double focal_length;      /* millimetres */
	uint64_t
		stated; /* one bit per property the blocks state: what a block states replaces what the blocks before gave. A
	               recording's container tags, as a media scan reads them, mark none but the year */
	uint64_t joined; /* one bit per property the blocks add to, rather than replace */

	/* Dates. */
	lf_date created; /* the first of EXIF's DateTimeOriginal, XMP's exif:DateTimeOriginal, IPTC's Date Created and
	                    photoshop:DateCreated, else the digitized date */
	lf_date original_release; /* when the recording was first released */
	lf_date digitized;        /* the first of DateTimeDigitized, exif:DateTimeDigitized, Digital Creation Date and
	                             xmp:CreateDate */
	lf_date modified;         /* EXIF's DateTime, else xmp:ModifyDate */

	/* Text. */
	dd_ref title;
	dd_ref artist; /* a recording's artist, or a photo's as EXIF's Artist and IPTC's by-lines name it; joined by "; " */
	dd_ref album;
	dd_ref album_artist;
	dd_ref composer;
	dd_ref performer;
	dd_ref genre;
	dd_ref publisher;
	dd_ref copyright;
	dd_ref description;
	dd_ref synopsis;
	dd_ref show;    /* the TV show an episode belongs to */
	dd_ref encoder; /* the software that wrote the file */
	dd_ref camera_make;
	dd_ref camera_model;
	dd_ref lens;
	dd_ref city;
	dd_ref state;
	dd_ref country;
	dd_ref credit;
	dd_ref source;
	dd_ref copyright_url;
	dd_ref label;         /* xmp:Label */
	dd_ref raw_file_name; /* crs:RawFileName */

	/* Arrays, each an array of the record its name says: comments of lf_media_text, keywords, creators and people of
	   dd_ref to text, faces of lf_face_region and dates of lf_dated. */
	dd_span comments;
	dd_span keywords;
	dd_span creators;
	dd_span people;
	dd_span faces;
	dd_span dates;

	/* Integers. */
	int32_t rating; /* 1 to 5 stars, 0 for none and -1 for rejected; when has_rating */
	int32_t year;
	int32_t track;
	int32_t track_count;
	int32_t disc;
	int32_t disc_count;
	int32_t season;
	int32_t episode;
	int32_t episode_count;
	int32_t
		media_kind; /* iTunes' stik atom: 9 a film, 10 a TV episode, 6 a music video, 1 music; when has_media_kind */
	int32_t focal_length_35mm;
	int32_t iso_speed;
	int32_t faces_width; /* the pixels mwg-rs:AppliedToDimensions says the regions were measured on; zero where none */
	int32_t faces_height;

	uint32_t has_rating;
	uint32_t has_media_kind;
	uint32_t has_location;
	uint32_t has_altitude;
	uint32_t has_orientation;
	uint32_t orientation; /* EXIF's 1 to 8 */
	uint32_t panorama;    /* an lf_panorama_projection */
	uint32_t pad;
} lf_properties_data;

/* Whether the blocks state the property, and whether they join it. */
static inline bool lf_properties_states(const lf_properties_data* p, lf_property property)
{
	return ((p->stated >> (uint32_t)property) & 1u) != 0;
}

static inline bool lf_properties_joins(const lf_properties_data* p, lf_property property)
{
	return ((p->joined >> (uint32_t)property) & 1u) != 0;
}

enum
{
	LF_PROPERTIES_RESULT_MAGIC = 0x4C465052, /* 'LFPR' */
	LF_PROPERTIES_RESULT_VERSION = 2
};

/* What reading the properties of a file answers: the properties, and an error when a block could not be read. Values
   from readable blocks are kept even when another block could not be read. */
typedef struct lf_properties_result
{
	dd_block block;
	lf_properties_data values;
	lf_error_record error;
	uint32_t pad;
} lf_properties_result;

/* True when no block failed to read. */
static inline bool lf_properties_result_ok(const lf_properties_result* result)
{
	return result->error.status == (uint32_t)DD_OK;
}

/* Each call below packs one block into *out through pack: in its buffer when it fits, else from its allocator, freed
   with dd_block_free(&(*out)->block, pack->alloc) when pack->allocated says so; DD_TOO_SMALL with pack->needed for a
   buffer too small and no allocator. scratch must not be null; error may be. Never fails for what a file holds. */

/* Each block's properties, read by libfiles' one table of where each block keeps each property - the tables in
   docs/design.md, which the writers follow too - marking what the block states. EXIF and IPTC state a property by
   holding text, a number or a date for it; XMP by holding the property at all, even empty. A packet's property in
   another form than its schema gives reads as none, and the rest of the packet still reads. The packet is not const: a
   query the packet cannot answer records a failure in its status, as the XMP queries do. */
dd_status lf_properties_from_exif(const lf_exif_metadata* exif, dd_arena* scratch, dd_pack* pack,
                                  const lf_properties_result** out, dd_error* error);
/* The properties a packed scan's TIFF directories give, as lf_properties_from_exif gives an EXIF block's. A TIFF file
   keeps its EXIF in directories of its own, which the packed scan holds. A scan of any other file has none, and its
   result states nothing. */
dd_status lf_properties_from_scan_exif(const lf_scan_parts* scanned, dd_arena* scratch, dd_pack* pack,
                                       const lf_properties_result** out, dd_error* error);
dd_status lf_properties_from_iptc(const lf_iptc_fields* iptc, dd_arena* scratch, dd_pack* pack,
                                  const lf_properties_result** out, dd_error* error);
dd_status lf_properties_from_xmp_meta(lf_xmp_meta* packet, dd_arena* scratch, dd_pack* pack,
                                      const lf_properties_result** out, dd_error* error);
/* A packet as a scan gives it or a sidecar holds it, after a JPEG segment's signature if one leads it. One that does
   not parse states nothing. */
dd_status lf_properties_from_xmp_bytes(dd_view_u8 packet, dd_arena* scratch, dd_pack* pack,
                                       const lf_properties_result** out, dd_error* error);

/* The one rule blocks are reconciled by: from read over into, as a block over what the blocks before it gave. What from
   states replaces into's, and what it joins is added to into's; its dates join into's. created, digitized, modified and
   year then settle on what all the dates give. The reconciled properties are a new block; its error is the first
   failure of the two blocks, if either has one. */
dd_status lf_properties_overlay(const lf_properties_result* into, const lf_properties_result* from, dd_arena* scratch,
                                dd_pack* pack, const lf_properties_result** out, dd_error* error);

/* Reconciles the blocks of a packed scan, without reading the file again: the EXIF, IPTC and packet it holds. A
   successful result can have no properties. */
dd_status lf_read_properties_scanned(const lf_scan_parts* scanned, dd_arena* scratch, dd_pack* pack,
                                     const lf_properties_result** out, dd_error* error);
/* The same for a media scan. */
dd_status lf_read_properties_media_scanned(const struct lf_media_scan_result* scanned, dd_arena* scratch, dd_pack* pack,
                                           const lf_properties_result** out, dd_error* error);
/* Reads a file's blocks - a still's scan, or a recording's, and its packet - and reconciles them. limits may be null
   for the defaults. */
dd_status lf_read_properties(const dd_file_reader* file, const lf_scan_limits* limits, dd_arena* scratch, dd_pack* pack,
                             const lf_properties_result** out, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
