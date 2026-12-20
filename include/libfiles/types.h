// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The values every area of libfiles shares - so a photo, a raw file and a recording describe the same thing
// the same way, and a reader and a writer convert it by the same rule.
//
// Records marked "block record" are stored inside a packed result: they hold only fixed-width integers, float, double,
// dd_ref and dd_span, with explicit padding, and their enumerations are stored as uint32_t. The enum constants below
// are the values those fields take. Records and enums not so marked are arguments only.

#ifndef LF_TYPES_H
#define LF_TYPES_H

#include "libfiles/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Scans ------------------------------------------------------------------------------------------------------ */

typedef enum lf_scan_intent
{
	/* The cheapest read that still yields dimensions and metadata: what indexing wants. */
	LF_SCAN_INTENT_INDEX = 0,
	/* Also report how the file is assembled, which costs extra reads and formatting: what a packed scan keeps as
	   structure rows. */
	LF_SCAN_INTENT_INSPECT = 1
} lf_scan_intent;

/* Decompresses a Brotli stream into at most max_size bytes, for the metadata boxes a JPEG XL container keeps compressed
   in 'brob' boxes. box_type is "Exif" or "xml ". Returns false when the bytes are not one whole Brotli stream, or
   decompress to more than max_size. On success *out is the decompressed bytes in arena, which live until the arena is
   freed or restored. decompress may be null: the built-in bounded decoder then, when this build has one. */
typedef struct lf_brotli_decompressor
{
	void* ctx;
	bool (*decompress)(void* ctx, dd_view_u8 compressed, dd_string box_type, size_t max_size, dd_arena* arena,
	                   dd_view_u8* out);
} lf_brotli_decompressor;

/* What a scan of any kind may hold or be helped by. Zero sizes are not limits: each takes lf_scan_limits_default's. */
typedef struct lf_scan_limits
{
	/* The most a JPEG's APP13 segments may contribute in Photoshop resources; a resource that would cross it is dropped
	   whole. */
	size_t jpeg_photoshop_resources;
	/* The Brotli decompressor for compressed JPEG XL metadata boxes. Its decompress is null for libfiles' built-in
	   bounded decoder, when this build has one. A box is limited to 16 MiB and all boxes to 32 MiB. */
	lf_brotli_decompressor brotli;
	/* The most a scan inflates in all - compressed ID3 frames, a Matroska track's compressed codec header - and never
	   more than 16 MiB of one. What would pass it is described rather than read. */
	size_t media_inflated_bytes;
} lf_scan_limits;

/* The limits a scan takes when it is given none: 16 MiB of Photoshop resources, the built-in Brotli decoder and 32 MiB
   of inflated media. */
lf_scan_limits lf_scan_limits_default(void);

/* ---- Positions -------------------------------------------------------------------------------------------------- */

/* A range of bytes: where something lies, by offset and size. Block record. */
typedef struct lf_byte_range
{
	uint64_t offset;
	uint64_t size;
} lf_byte_range;

static inline bool lf_byte_range_empty(lf_byte_range range)
{
	return range.size == 0;
}

/* ---- Structure reports ------------------------------------------------------------------------------------------ */

/* The kind of a structure row's detail, which says which of its fields holds it. */
typedef enum lf_structure_detail_kind
{
	LF_STRUCTURE_DETAIL_KIND_NONE = 0,
	LF_STRUCTURE_DETAIL_KIND_TEXT = 1,
	LF_STRUCTURE_DETAIL_KIND_BYTES = 2,
	LF_STRUCTURE_DETAIL_KIND_TABLE = 3
} lf_structure_detail_kind;

/* Expanded detail of a structure row: prose, the leading bytes of a payload, or a table of 16-bit values. Block record:
   32 bytes. Only the fields its kind names are meaningful. */
typedef struct lf_structure_detail
{
	uint32_t kind;   /* an lf_structure_detail_kind */
	int32_t columns; /* a table's columns */
	dd_ref text;     /* text */
	dd_ref bytes;    /* the leading bytes of a payload */
	dd_ref values;   /* a table's values, two bytes each, little-endian: read with lf_structure_table_u16 */
} lf_structure_detail;

/* One row of a structure report: how a file is assembled, as its scanner read it. Rows are in file order; depth and
   container give the hierarchy. The text is English and unformatted for any particular display. Block record: 80
   bytes. */
typedef struct lf_structure_row
{
	dd_ref key;   /* the row's name */
	dd_ref value; /* the value as text */
	dd_ref shape; /* the raw form, such as a marker code or a byte count */
	dd_ref id;    /* stable across scans of the same file, so a display can keep a row open */
	lf_structure_detail detail;
	int32_t depth;
	uint32_t container;
	uint32_t open_by_default; /* a section worth reading before anyone asks, whatever its size */
	uint32_t pad;
} lf_structure_row;

/* The structure rows a block holds, in file order. */
typedef struct lf_structure_row_list
{
	const lf_structure_row* p;
	size_t len;
} lf_structure_row_list;

static inline lf_structure_row_list lf_block_structure_rows(const dd_block* b, dd_span s)
{
	lf_structure_row_list list;
	size_t count = 0;
	list.p = (const lf_structure_row*)dd_block_array(b, s, sizeof(lf_structure_row), 4, &count);
	list.len = count;
	return list;
}

/* A structure report as a result of its own, for the listings that are only rows: an ICC profile's, a raw file's. */
enum
{
	LF_STRUCTURE_LISTING_MAGIC = 0x4C46534C, /* 'LFSL' */
	LF_STRUCTURE_LISTING_VERSION = 2
};

typedef struct lf_structure_listing
{
	dd_block block;
	dd_span rows; /* an array of lf_structure_row, in file order */
} lf_structure_listing;

static inline lf_structure_row_list lf_structure_listing_rows(const lf_structure_listing* listing)
{
	return lf_block_structure_rows(&listing->block, listing->rows);
}

/* The values of a table detail, read from the block its row lies in: two bytes each, little-endian, in the table's
   order. Writes them into out when out holds all of them, and returns how many the table holds, so a call with an empty
   out sizes it. Zero for a detail that is not a table, and when the block is null. */
size_t lf_structure_table_u16(const dd_block* block, const lf_structure_detail* detail, dd_slice_u16 out);

/* ---- Pictures --------------------------------------------------------------------------------------------------- */

/* How a picture's colour is coded, as its own header states it. Stored as uint32_t in records. */
typedef enum lf_chroma_format
{
	LF_CHROMA_FORMAT_UNKNOWN = 0,
	LF_CHROMA_FORMAT_GRAY = 1,
	LF_CHROMA_FORMAT_YUV420 = 2,
	LF_CHROMA_FORMAT_YUV422 = 3,
	LF_CHROMA_FORMAT_YUV444 = 4,
	LF_CHROMA_FORMAT_YUV411 = 5,
	LF_CHROMA_FORMAT_YUV410 = 6,
	LF_CHROMA_FORMAT_YUV440 = 7,
	LF_CHROMA_FORMAT_RGB = 8,
	/* Printing inks; JPEG's Adobe YCCK, which a decoder turns into them; and CIE L*a*b*. */
	LF_CHROMA_FORMAT_CMYK = 9,
	LF_CHROMA_FORMAT_YCCK = 10,
	LF_CHROMA_FORMAT_LAB = 11
} lf_chroma_format;

/* What a picture's samples are, however its format names them. Block record: 16 bytes. */
typedef struct lf_picture_format
{
	uint32_t chroma;    /* an lf_chroma_format */
	uint32_t bit_depth; /* bits a sample, or a palette index, as stored; zero when the file does not say */
	uint32_t alpha;     /* 1 when the picture has alpha */
	uint32_t palette;   /* 1 when each pixel is an index into a table of colours */
} lf_picture_format;

enum
{
	/* The longest name lf_picture_format_name writes: "yuva444 16bit" and the like. */
	LF_PICTURE_NAME_MAX = 32
};

/* The one name libfiles gives a format: the chroma's - "gray", "yuv420", "rgb", "cmyk" - with alpha marked as video
   names it - "graya", "yuva420", "rgba" - and a depth past 8 bits after it, "yuv420 10bit"; or "palette". Empty when
   the chroma is unknown. Writes into out when out.len holds the name - LF_PICTURE_NAME_MAX bytes always do - and
   returns its length. */
size_t lf_picture_format_name(const lf_picture_format* format, dd_slice_u8 out);

/* A picture a file carries besides its own: the cover art a recording's tags hold. Block record: 48 bytes. */
typedef struct lf_embedded_image
{
	lf_byte_range location; /* where the bytes are in the file; empty when they are not one run of file bytes */
	dd_ref data;            /* the image's bytes, held in the block where they are not one run of file bytes */
	dd_ref mime_type;       /* "image/jpeg" or "image/png"; empty when the container does not say */
	dd_ref description;
	int32_t type; /* the ID3 and FLAC picture type; 3 is the front cover, 0 any other picture */
	uint32_t pad;
} lf_embedded_image;

typedef struct lf_embedded_image_list
{
	const lf_embedded_image* p;
	size_t len;
} lf_embedded_image_list;

static inline lf_embedded_image_list lf_block_embedded_images(const dd_block* b, dd_span s)
{
	lf_embedded_image_list list;
	size_t count = 0;
	list.p = (const lf_embedded_image*)dd_block_array(b, s, sizeof(lf_embedded_image), 8, &count);
	list.len = count;
	return list;
}

/* ---- Orientation ------------------------------------------------------------------------------------------------ */
/*
   EXIF's orientation, 1 to 8 - dd.h's dd_orientation - is the one way libfiles states how a picture is turned for
   display: a still image states it, and a video's container gives it as a turn and a mirror.
*/

/* The orientation of a clockwise turn of 0, 90, 180 or 270 degrees, after a horizontal mirror when mirrored: 1, 6, 3
   and 8, or mirrored 2, 7, 4 and 5. Any other turn counts as the quarter below it. */
static inline dd_orientation lf_orientation_from_turn(int32_t clockwise_degrees, bool mirrored)
{
	static const dd_orientation plain[4] = {DD_ORIENTATION_TOP_LEFT, DD_ORIENTATION_RIGHT_TOP,
	                                        DD_ORIENTATION_BOTTOM_RIGHT, DD_ORIENTATION_LEFT_BOTTOM};
	static const dd_orientation flipped[4] = {DD_ORIENTATION_TOP_RIGHT, DD_ORIENTATION_RIGHT_BOTTOM,
	                                          DD_ORIENTATION_BOTTOM_LEFT, DD_ORIENTATION_LEFT_TOP};
	const int32_t quarter = (clockwise_degrees % 360 + 360) % 360 / 90;
	return mirrored ? flipped[quarter] : plain[quarter];
}

/* A turn: clockwise degrees, and whether the picture is mirrored horizontally before it. Block record. */
typedef struct lf_picture_turn
{
	int32_t clockwise_degrees;
	uint32_t mirrored;
} lf_picture_turn;

/* The turn an orientation stands for; none stated is no turn: 0 degrees, unmirrored. */
static inline lf_picture_turn lf_turn_from_orientation(dd_orientation orientation)
{
	lf_picture_turn turn;
	turn.clockwise_degrees = 0;
	turn.mirrored = 0;
	switch (orientation)
	{
	case DD_ORIENTATION_NONE:
	case DD_ORIENTATION_TOP_LEFT: break;
	case DD_ORIENTATION_TOP_RIGHT: turn.mirrored = 1; break;
	case DD_ORIENTATION_BOTTOM_RIGHT: turn.clockwise_degrees = 180; break;
	case DD_ORIENTATION_BOTTOM_LEFT:
		turn.clockwise_degrees = 180;
		turn.mirrored = 1;
		break;
	case DD_ORIENTATION_LEFT_TOP:
		turn.clockwise_degrees = 270;
		turn.mirrored = 1;
		break;
	case DD_ORIENTATION_RIGHT_TOP: turn.clockwise_degrees = 90; break;
	case DD_ORIENTATION_RIGHT_BOTTOM:
		turn.clockwise_degrees = 90;
		turn.mirrored = 1;
		break;
	case DD_ORIENTATION_LEFT_BOTTOM: turn.clockwise_degrees = 270; break;
	}
	return turn;
}

/* ---- Places ----------------------------------------------------------------------------------------------------- */

/* Where a picture was taken, in signed decimal degrees: south and west are negative. Block record. */
typedef struct lf_gps_position
{
	double latitude;
	double longitude;
} lf_gps_position;

/* ---- Dates ------------------------------------------------------------------------------------------------------ */

/* The zone a date states: none, UTC, or an offset from UTC. Stored as uint32_t in records. */
typedef enum lf_time_zone
{
	LF_TIME_ZONE_UNSTATED = 0,
	LF_TIME_ZONE_UTC = 1,
	LF_TIME_ZONE_OFFSET = 2
} lf_time_zone;

/* A date as a file states it: a year alone, a day, or a time of day; in UTC, at a stated offset from it, or in a zone
   the file does not name. A zero year is no date. Block record: forty bytes, every field written. */
typedef struct lf_date
{
	int32_t year;
	/* 1 to 12, or 0 when only the year is known. */
	int32_t month;
	/* 1 to 31, or 0 when the day is not known. */
	int32_t day;
	int32_t hour;
	int32_t minute;
	int32_t second;
	/* The fraction of the second, 0 to 999,999,999, where the file states one. */
	int32_t nanoseconds;
	/* East of UTC, when the zone is an offset. */
	int32_t offset_minutes;
	/* 1 when the date states a time of day, else 0. */
	uint32_t has_time;
	/* An lf_time_zone. */
	uint32_t zone;
} lf_date;

static inline bool lf_date_valid(const lf_date* date)
{
	return date->year != 0;
}

/* A zone the date states, UTC or an offset: what its offset_minutes are from UTC. */
static inline bool lf_date_zoned(const lf_date* date)
{
	return date->zone != (uint32_t)LF_TIME_ZONE_UNSTATED;
}

static inline bool lf_date_equal(const lf_date* a, const lf_date* b)
{
	return a->year == b->year && a->month == b->month && a->day == b->day && a->hour == b->hour &&
	       a->minute == b->minute && a->second == b->second && a->nanoseconds == b->nanoseconds &&
	       a->offset_minutes == b->offset_minutes && a->has_time == b->has_time && a->zone == b->zone;
}

/* ---- Ratings ---------------------------------------------------------------------------------------------------- */
/*
   Stars run from 1 to 5, with 0 for none and -1 for rejected, as XMP's xmp:Rating has them. Windows keeps a percent
   beside them - EXIF's RatingPercent, and the WM/SharedUserRating of ASF and of an MP4's Xtra box - and Windows Media
   Player a byte in ID3's POPM frame. Each scale is written and read here, by one rule each way.
*/

/* Windows' percent for a number of stars, as Windows writes it: 1, 25, 50, 75 or 99; 0 for none or rejected. */
static inline int32_t lf_percent_from_stars(int32_t stars)
{
	static const int32_t percent[6] = {0, 1, 25, 50, 75, 99};
	return stars <= 0 ? 0 : percent[stars > 5 ? 5 : stars];
}

/* Stars from Windows' percent, as Windows reads it: 1 to 12 is one star, 13 to 37 two, 38 to 62 three, 63 to 87 four,
   and 88 and above five; 0 and below is none. */
static inline int32_t lf_stars_from_percent(int32_t percent)
{
	int32_t stars = 5;
	if (percent <= 0)
	{
		stars = 0;
	}
	else if (percent <= 12)
	{
		stars = 1;
	}
	else if (percent <= 37)
	{
		stars = 2;
	}
	else if (percent <= 62)
	{
		stars = 3;
	}
	else if (percent <= 87)
	{
		stars = 4;
	}
	return stars;
}

/* The POPM rating byte Windows Media Player writes for a number of stars: 1, 64, 128, 196 or 255; 0 for none or
   rejected. */
static inline int32_t lf_popm_from_stars(int32_t stars)
{
	static const int32_t value[6] = {0, 1, 64, 128, 196, 255};
	return stars <= 0 ? 0 : value[stars > 5 ? 5 : stars];
}

/* Stars from a POPM rating byte: 1 to 51 is one star, 52 to 103 two, 104 to 155 three, 156 to 207 four, and 208 and
   above five; 0 is none. */
static inline int32_t lf_stars_from_popm(int32_t value)
{
	int32_t stars;
	if (value <= 0)
	{
		return 0;
	}
	stars = 1 + value / 52;
	return stars > 5 ? 5 : stars;
}

#ifdef __cplusplus
}
#endif

#endif
