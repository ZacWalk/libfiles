// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Reading an EXIF block - the TIFF stream a JPEG's APP1 segment, a PNG's eXIf chunk, a WebP's EXIF chunk or a
// HEIF's Exif item carries - for what an application shows of a photograph: the camera and lens, the exposure, the
// dates, where it was taken, its rating and how it is turned. And writing one: a fresh block for a picture whose file
// has none, and the numbers a turned picture changes.
//
// lf_read_exif packs ONE block, lf_exif_metadata, through the caller's dd_pack. The EXIF data record inside it
// (lf_exif_data) is also embedded in a packed scan, for a TIFF file's own directories. lf_make_exif writes into the
// caller's buffer.

#ifndef LF_EXIF_H
#define LF_EXIF_H

#include "libfiles/base.h"
#include "libfiles/result.h"
#include "libfiles/types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A date as EXIF records it: the "YYYY:MM:DD HH:MM:SS" text, without its trailing NULs and spaces, and the OffsetTime
   and SubSecTime that go with it. Block record. */
typedef struct lf_exif_date
{
	dd_ref text;
	dd_ref offset;
	dd_ref sub_second;
} lf_exif_date;

/* What an EXIF block says about its picture. Text is UTF-8: read from ASCII and UTF-8, from the UTF-16 of Windows' XP
   tags and of a UserComment marked "UNICODE", and trimmed. Text that turns out to be binary reads as empty, and a text
   tag stored as a number reads as "?", but for the XP tags, which Windows writes as bytes. Block record: its fields are
   refs into the block it is in, and its flags are 1 or 0. */
typedef struct lf_exif_data
{
	double latitude;  /* where it was taken, in signed decimal degrees, when has_latitude; never exactly 0, 0 */
	double longitude; /* when has_longitude */
	double gps_time[3];
	lf_exif_date modified;
	lf_exif_date original;
	lf_exif_date digitized;

	float f_number;      /* FNumber, else ApertureValue or MaxApertureValue, converted from APEX */
	float exposure_time; /* in seconds: ExposureTime, else ShutterSpeedValue, converted from APEX */
	float focal_length;
	float altitude; /* metres, negative below sea level */
	float speed;    /* kilometres an hour */

	dd_ref camera_make;
	dd_ref camera_model;
	dd_ref lens; /* LensModel, or what a Canon maker note says if it comes first */
	dd_ref software;
	dd_ref artist; /* Artist, else the XPAuthor Windows writes */
	dd_ref copyright;
	dd_ref description;     /* ImageDescription, else XPSubject */
	dd_ref comment;         /* UserComment, else XPComment */
	dd_ref title;           /* XPTitle */
	dd_ref keywords;        /* XPKeywords */
	dd_ref windows_comment; /* Windows' own XPComment, apart from the comment above that it may stand in for */
	dd_ref windows_subject; /* Windows' own XPSubject, likewise */
	dd_ref gps_date;        /* GPSDateStamp: the moment of the fix, in UTC */

	uint32_t orientation; /* as stored: the last Orientation in IFD0, else the last in IFD1 (the thumbnail's) */
	uint32_t has_orientation;
	uint32_t focal_length_35mm;
	uint32_t iso_speed;
	int32_t rating; /* Windows' Rating, or its RatingPercent: -1 for rejected, else 0 to 5 stars */
	uint32_t has_rating;
	uint32_t has_latitude;
	uint32_t has_longitude;
	uint32_t has_gps_time; /* GPSTimeStamp, in gps_time */
	uint32_t pad[2];
} lf_exif_data;

enum
{
	LF_EXIF_METADATA_MAGIC = 0x4C46454D, /* 'LFEM' */
	LF_EXIF_METADATA_VERSION = 2
};

/* An EXIF block read: its data, in one block. */
typedef struct lf_exif_metadata
{
	dd_block block;
	lf_exif_data data;
} lf_exif_metadata;

/* Reads a TIFF stream: an EXIF block after its "Exif\0\0" signature. It walks IFD0 and the Exif, GPS and
   Interoperability directories it points to and a Canon maker note, and IFD1 for the orientation alone. An entry counts
   only if it is well formed - a type no wider than FLOAT, at least one value, and its values inside the block - and
   where two tags record the same thing, the one read later wins unless this header says otherwise. A block that is not
   TIFF reads as empty, and a damaged one as far as it can be read. The block is packed into *out through pack: in its
   buffer when it fits, else from its allocator, freed with dd_block_free(&(*out)->block, pack->alloc) when
   pack->allocated says so; DD_TOO_SMALL with pack->needed for a buffer too small and no allocator. scratch must not be
   null; error may be. */
dd_status lf_read_exif(dd_view_u8 tiff, dd_arena* scratch, dd_pack* pack, const lf_exif_metadata** out,
                       dd_error* error);

/* What lf_make_exif writes for a picture whose file carries no EXIF. A field not set is not written, and an empty text
   is not written. Text is written as given: an ASCII entry with its NUL, and UserComment behind its eight-byte ASCII
   mark. An entry that would pass 65,536 bytes is not written, as libexif writes none. Input only. */
typedef struct lf_exif_fields
{
	bool has_orientation;
	uint16_t orientation;
	/* Written as a rational to four decimal places, reduced; zero, negative or past 429,496 is not written. */
	bool has_f_number;
	double f_number;
	/* In seconds: under one second as 1/n, the nearest n, else as f_number is. */
	bool has_exposure_time;
	double exposure_time;
	bool has_iso_speed;
	uint16_t iso_speed;
	bool has_focal_length;
	double focal_length;
	bool has_focal_length_35mm;
	uint16_t focal_length_35mm;
	dd_string camera_make;
	dd_string camera_model;
	dd_string artist;
	dd_string lens;
	dd_string copyright;
	dd_string description;
	/* UserComment, marked ASCII. */
	dd_string comment;
	/* "YYYY:MM:DD HH:MM:SS": DateTimeOriginal, DateTime and DateTimeDigitized. */
	dd_string original;
	dd_string modified;
	dd_string digitized;
} lf_exif_fields;

/* A little-endian TIFF stream, from its byte-order mark, laid out byte for byte as libexif lays out a new block: the
   entries libexif makes mandatory for a compressed image - 72 dpi, centred YCbCr positioning, Exif version 2.1, Y Cb Cr
   components, Flashpix 1.0, an uncalibrated colour space and pixel dimensions of 0 - then the fields, IFD0 and the Exif
   directory each sorted by tag, the values longer than four bytes after their directory in the order above, padded to
   even lengths. Written into out, the block's length in *size; *size is the length whether or not it fit, and
   DD_TOO_SMALL, writing nothing, says out is shorter - so a call with an empty out sizes it. scratch must not be null;
   error may be. */
dd_status lf_make_exif(const lf_exif_fields* fields, dd_arena* scratch, dd_slice_u8 out, size_t* size, dd_error* error);

/* The directories of an EXIF block, found as libexif finds them: IFD0, the IFD1 it links to, and the Exif, GPS and
   Interoperability directories the first pointer to each leads to. */
typedef enum lf_exif_directory
{
	LF_EXIF_DIRECTORY_PRIMARY = 0,
	LF_EXIF_DIRECTORY_THUMBNAIL = 1,
	LF_EXIF_DIRECTORY_EXIF = 2,
	LF_EXIF_DIRECTORY_GPS = 3,
	LF_EXIF_DIRECTORY_INTEROPERABILITY = 4
} lf_exif_directory;

/* A number to write over one the block holds. Input only. */
typedef struct lf_exif_number
{
	lf_exif_directory directory;
	uint16_t tag;
	uint32_t value;
} lf_exif_number;

typedef struct lf_exif_number_list
{
	const lf_exif_number* p;
	size_t len;
} lf_exif_number_list;

/* Overwrites numbers the block already holds, where they are: every well-formed entry with each tag in its directory,
   if it is a SHORT, a LONG or an SLONG, takes the value as its first - cut to sixteen bits for a SHORT. A block that
   repeats a tag reads back as written whichever copy a reader takes, lf_read_exif's last included. Nothing else in the
   block changes or moves, so maker notes keep the offsets they rely on; an entry the block lacks is not added. Returns
   how many were overwritten. */
size_t lf_set_exif_numbers(dd_slice_u8 tiff, lf_exif_number_list numbers);

/* Unlinks IFD1, the thumbnail's directory, where it stands: the link that ends IFD0 becomes 0, so a reader no longer
   finds the thumbnail - which shows the picture as it was before an edit - and nothing else in the block changes. False
   when the block is not TIFF, or IFD0 and its link do not lie wholly in it. */
bool lf_unlink_exif_thumbnail(dd_slice_u8 tiff);

#ifdef __cplusplus
}
#endif

#endif
