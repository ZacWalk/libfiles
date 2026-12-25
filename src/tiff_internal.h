// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Reading TIFF directories, which an EXIF block and a TIFF file are built from alike. Every TIFF reading in
// libfiles goes through these - lf_read_exif, lf_summarize_exif and with it the JPEG decoder's orientation, and the
// TIFF scanner - so one rule decides which entries count, which orientation stands, where IFD1's thumbnail is and where
// the picture was taken.

#ifndef LF_TIFF_INTERNAL_H
#define LF_TIFF_INTERNAL_H

#include "draft_internal.h"
#include "lf_base.h"
#include "lf_file.h"
#include "libfiles/scan.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The TIFF and EXIF tag numbers libfiles reads and writes, named once for the reader, the scanners, the writers and the
   editor. */
enum
{
	LF_TIFF_TAG_IMAGE_WIDTH = 0x0100,
	LF_TIFF_TAG_IMAGE_LENGTH = 0x0101,
	LF_TIFF_TAG_BITS_PER_SAMPLE = 0x0102,
	LF_TIFF_TAG_PHOTOMETRIC = 0x0106,
	LF_TIFF_TAG_IMAGE_DESCRIPTION = 0x010e,
	LF_TIFF_TAG_MAKE = 0x010f,
	LF_TIFF_TAG_MODEL = 0x0110,
	LF_TIFF_TAG_ORIENTATION = 0x0112,
	LF_TIFF_TAG_SAMPLES_PER_PIXEL = 0x0115,
	LF_TIFF_TAG_SOFTWARE = 0x0131,
	LF_TIFF_TAG_DATE_TIME = 0x0132,
	LF_TIFF_TAG_ARTIST = 0x013b,
	LF_TIFF_TAG_EXTRA_SAMPLES = 0x0152,
	LF_TIFF_TAG_JPEG_INTERCHANGE_FORMAT = 0x0201,
	LF_TIFF_TAG_JPEG_INTERCHANGE_FORMAT_LENGTH = 0x0202,
	LF_TIFF_TAG_YCBCR_SUBSAMPLING = 0x0212,
	LF_TIFF_TAG_XMP = 0x02bc,
	LF_TIFF_TAG_RATING = 0x4746,
	LF_TIFF_TAG_RATING_PERCENT = 0x4749,
	LF_TIFF_TAG_COPYRIGHT = 0x8298,
	LF_TIFF_TAG_EXPOSURE_TIME = 0x829a,
	LF_TIFF_TAG_F_NUMBER = 0x829d,
	/* IPTC-IIM, as Photoshop keeps it in a TIFF's own directory, and the Photoshop resources beside it. */
	LF_TIFF_TAG_IPTC = 0x83bb,
	LF_TIFF_TAG_PHOTOSHOP = 0x8649,
	/* The ICC profile the picture's colours are in (InterColorProfile). */
	LF_TIFF_TAG_ICC_PROFILE = 0x8773,
	LF_TIFF_TAG_EXIF_IFD = 0x8769,
	LF_TIFF_TAG_GPS_IFD = 0x8825,
	LF_TIFF_TAG_ISO_SPEED = 0x8827,
	LF_TIFF_TAG_DATE_TIME_ORIGINAL = 0x9003,
	LF_TIFF_TAG_DATE_TIME_DIGITIZED = 0x9004,
	LF_TIFF_TAG_OFFSET_TIME = 0x9010,
	LF_TIFF_TAG_OFFSET_TIME_ORIGINAL = 0x9011,
	LF_TIFF_TAG_OFFSET_TIME_DIGITIZED = 0x9012,
	LF_TIFF_TAG_SHUTTER_SPEED = 0x9201,
	LF_TIFF_TAG_APERTURE = 0x9202,
	LF_TIFF_TAG_MAX_APERTURE = 0x9205,
	LF_TIFF_TAG_FOCAL_LENGTH = 0x920a,
	LF_TIFF_TAG_MAKER_NOTE = 0x927c,
	LF_TIFF_TAG_USER_COMMENT = 0x9286,
	LF_TIFF_TAG_SUB_SEC_TIME = 0x9290,
	LF_TIFF_TAG_SUB_SEC_TIME_ORIGINAL = 0x9291,
	LF_TIFF_TAG_SUB_SEC_TIME_DIGITIZED = 0x9292,
	LF_TIFF_TAG_XP_TITLE = 0x9c9b,
	LF_TIFF_TAG_XP_COMMENT = 0x9c9c,
	LF_TIFF_TAG_XP_AUTHOR = 0x9c9d,
	LF_TIFF_TAG_XP_KEYWORDS = 0x9c9e,
	LF_TIFF_TAG_XP_SUBJECT = 0x9c9f,
	LF_TIFF_TAG_PIXEL_X_DIMENSION = 0xa002,
	LF_TIFF_TAG_PIXEL_Y_DIMENSION = 0xa003,
	LF_TIFF_TAG_INTEROP_IFD = 0xa005,
	LF_TIFF_TAG_FOCAL_LENGTH_35MM = 0xa405,
	LF_TIFF_TAG_LENS_MODEL = 0xa434,
	LF_TIFF_TAG_DNG_VERSION = 0xc612,
	/* In the GPS directory. */
	LF_TIFF_TAG_GPS_VERSION = 0x0000,
	LF_TIFF_TAG_GPS_LATITUDE_REF = 0x0001,
	LF_TIFF_TAG_GPS_LATITUDE = 0x0002,
	LF_TIFF_TAG_GPS_LONGITUDE_REF = 0x0003,
	LF_TIFF_TAG_GPS_LONGITUDE = 0x0004,
	LF_TIFF_TAG_GPS_ALTITUDE_REF = 0x0005,
	LF_TIFF_TAG_GPS_ALTITUDE = 0x0006,
	LF_TIFF_TAG_GPS_TIME_STAMP = 0x0007,
	LF_TIFF_TAG_GPS_SPEED_REF = 0x000c,
	LF_TIFF_TAG_GPS_SPEED = 0x000d,
	LF_TIFF_TAG_GPS_DATE_STAMP = 0x001d
};

/* The types an entry may hold, and the bytes in one value of each type up to FLOAT. DOUBLE, 12, is not counted: an
   entry of that type is not well formed here. */
enum
{
	LF_TIFF_TYPE_BYTE = 1,
	LF_TIFF_TYPE_ASCII = 2,
	LF_TIFF_TYPE_SHORT = 3,
	LF_TIFF_TYPE_LONG = 4,
	LF_TIFF_TYPE_RATIONAL = 5,
	LF_TIFF_TYPE_UNDEFINED = 7,
	LF_TIFF_TYPE_LIMIT = 12
};
static const uint32_t lf_tiff_bytes_per_type[13] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8};

/* A TIFF stream's bytes in its own byte order: an EXIF block in memory, or a TIFF file however the reader reads it.
   Every offset comes from the file, so the caller bounds each one. The file is read through its window, so the reader
   is not const. */
typedef struct lf_tiff_bytes
{
	lf_file* file;
	bool little_endian;
} lf_tiff_bytes;

static inline bool lf_tiff_overflows(const lf_tiff_bytes* data, uint64_t i, uint64_t size)
{
	return !lf_file_contains(data->file, i, size);
}

uint16_t lf_tiff_u16(lf_tiff_bytes* data, uint64_t i);
uint32_t lf_tiff_u32(lf_tiff_bytes* data, uint64_t i);
int16_t lf_tiff_s16(lf_tiff_bytes* data, uint64_t i);

/* A text value. UserComment says how it is encoded in its first eight bytes; the rest is recognised as UTF-16 or UTF-8,
   and anything else is shown as "?". Made in arena. */
dd_string lf_tiff_text(lf_tiff_bytes* data, uint32_t i, uint32_t size, dd_arena* arena);

/* The kind of directory an entry is in, which says what its tags mean. */
typedef enum lf_tiff_directory_kind
{
	LF_TIFF_KIND_EXIF,
	LF_TIFF_KIND_GPS,
	LF_TIFF_KIND_CANON,
	LF_TIFF_KIND_THUMBNAIL,
} lf_tiff_directory_kind;

/* One directory entry: a tag, its type, how many values, and where the entry lies. */
typedef struct lf_tiff_dir_entry
{
	lf_tiff_directory_kind kind;
	lf_tiff_bytes* data;
	uint32_t offset;
	uint16_t tag;
	uint32_t type;
	uint32_t count;
} lf_tiff_dir_entry;

/* The entry at offset in data, read as its tag, type and count. */
lf_tiff_dir_entry lf_tiff_entry_at(lf_tiff_directory_kind kind, lf_tiff_bytes* data, uint32_t offset);

/* The bytes the entry's values take: UINT32_MAX for a count too vast to size in 32 bits, and zero for a type past
   FLOAT. */
uint32_t lf_tiff_entry_size(const lf_tiff_dir_entry* e);

uint32_t lf_tiff_entry_value_offset(const lf_tiff_dir_entry* e);

/* A type no wider than FLOAT, at least one value, and its values inside the stream. */
bool lf_tiff_entry_well_formed(const lf_tiff_dir_entry* e);

/* The value field, read as one number whatever the type. */
uint16_t lf_tiff_entry_field_u16(const lf_tiff_dir_entry* e);
int16_t lf_tiff_entry_field_s16(const lf_tiff_dir_entry* e);
uint32_t lf_tiff_entry_field_u32(const lf_tiff_dir_entry* e);

/* The first value of a SHORT or a LONG where it lies - in the field, or where the field points when the values do not
   fit in it - cut to sixteen bits. Any other type's field is read as one number, as lf_tiff_entry_field_u16 reads
   it. */
uint16_t lf_tiff_entry_first_u16(const lf_tiff_dir_entry* e);

/* The i-th SHORT of the value, signed; 0 when it lies outside the stream. */
int16_t lf_tiff_entry_s16_at(const lf_tiff_dir_entry* e, uint32_t i);

/* The i-th RATIONAL or SRATIONAL of the value as a double; 0 for a zero denominator or a value outside the stream. */
double lf_tiff_entry_rational_at(const lf_tiff_dir_entry* e, uint32_t i);
double lf_tiff_entry_signed_rational_at(const lf_tiff_dir_entry* e, uint32_t i);

/* The value's bytes, as stored: a view valid until the next read of the stream. Empty when they are not inside it. */
dd_view_u8 lf_tiff_entry_raw(const lf_tiff_dir_entry* e);

uint8_t lf_tiff_entry_first_byte(const lf_tiff_dir_entry* e);

/* The value as text, decoded, in arena. A number stored where text belongs reads as "?". */
dd_string lf_tiff_entry_text(const lf_tiff_dir_entry* e, dd_arena* arena);

/* An ASCII value spans its whole count, so it ends in a NUL and may be padded with spaces: its text without them, in
   arena. */
dd_string lf_tiff_entry_ascii(const lf_tiff_dir_entry* e, dd_arena* arena);

/* Where IFD0 is: false when the stream is not classic TIFF. */
bool lf_tiff_first_directory(lf_tiff_bytes* data, uint32_t* out);

/* The directory linked after the one at offset - IFD1 after IFD0 - or 0 for none. */
uint32_t lf_tiff_next_directory(lf_tiff_bytes* data, uint32_t offset);

/* Calls visit, with ctx, for each well-formed entry of the directory at offset, in order. Its count is an unvalidated
   field, so the entries stop where the stream does. */
typedef void (*lf_tiff_entry_visitor)(void* ctx, const lf_tiff_dir_entry* entry);
void lf_tiff_for_each_entry(lf_tiff_bytes* data, uint32_t offset, lf_tiff_directory_kind kind,
                            lf_tiff_entry_visitor visit, void* ctx);

/* The orientation and IFD1's thumbnail, by the one rule: the last well-formed Orientation in IFD0, else the last in
   IFD1, and the thumbnail where one SHORT or LONG offset and length in IFD1 put it. Orientation tags anywhere else are
   not the image's. */
lf_exif_summary lf_tiff_summarize(lf_tiff_bytes* data);

/* The EXIF reading of a TIFF stream, as draft: the metadata the directories hold, with each value at most value_limit
   bytes, in arena. */
bool lf_tiff_read_metadata(lf_tiff_bytes* data, uint32_t value_limit, dd_arena* arena, lf_exif_draft* out);

#ifdef __cplusplus
}
#endif

#endif
