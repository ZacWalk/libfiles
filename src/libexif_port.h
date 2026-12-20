// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Ported from libexif (exif-tag.h, exif-format.h, exif-utils.h, exif-entry.h and exif-data.h): Copyright (c) 2001-2022 Lutz Mueller
// <lutz@users.sourceforge.net> and the libexif contributors, LGPL-2.0-or-later. The code is libexif's own, kept as close to it as C allows,
// so that what it renders reads as libexif's does.
//
// Purpose: The libexif types the listing's libexif code works on, and the libexif functions it calls. The block's entries come from libfiles'
// reading of it; these structures only carry them to libexif's presentation code in the shape it expects.
//
// Names: libexif's spelling is kept with the library's prefix - ExifX as lf_libexif_x, EXIF_X as LF_LIBEXIF_X, exif_x as lf_libexif_x - so the
// port's names never collide with the EXIF records of the public API (lf_exif_data and the rest). Memory is the arena's: an lf_libexif_mem
// is the arena a port's tree is built in, freed whole with it, so the port frees nothing piece by piece.

#ifndef LF_LIBEXIF_PORT_H
#define LF_LIBEXIF_PORT_H

#include "lf_base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline size_t lf_libexif_min_size(size_t a, size_t b)
{
	return a < b ? a : b;
}

typedef uint8_t lf_libexif_byte;
typedef int8_t lf_libexif_sbyte;
typedef uint16_t lf_libexif_short;
typedef int16_t lf_libexif_sshort;
typedef uint32_t lf_libexif_long;
typedef int32_t lf_libexif_slong;

typedef struct lf_libexif_rational
{
	lf_libexif_long numerator;
	lf_libexif_long denominator;
} lf_libexif_rational;

typedef struct lf_libexif_srational
{
	lf_libexif_slong numerator;
	lf_libexif_slong denominator;
} lf_libexif_srational;

typedef enum lf_libexif_byte_order
{
	LF_LIBEXIF_BYTE_ORDER_MOTOROLA,
	LF_LIBEXIF_BYTE_ORDER_INTEL,
} lf_libexif_byte_order;

enum
{
	LF_LIBEXIF_FORMAT_BYTE = 1,
	LF_LIBEXIF_FORMAT_ASCII = 2,
	LF_LIBEXIF_FORMAT_SHORT = 3,
	LF_LIBEXIF_FORMAT_LONG = 4,
	LF_LIBEXIF_FORMAT_RATIONAL = 5,
	LF_LIBEXIF_FORMAT_SBYTE = 6,
	LF_LIBEXIF_FORMAT_UNDEFINED = 7,
	LF_LIBEXIF_FORMAT_SSHORT = 8,
	LF_LIBEXIF_FORMAT_SLONG = 9,
	LF_LIBEXIF_FORMAT_SRATIONAL = 10,
	LF_LIBEXIF_FORMAT_FLOAT = 11,
	LF_LIBEXIF_FORMAT_DOUBLE = 12,
};
typedef uint32_t lf_libexif_format;

typedef enum lf_libexif_ifd
{
	LF_LIBEXIF_IFD_0 = 0,
	LF_LIBEXIF_IFD_1,
	LF_LIBEXIF_IFD_EXIF,
	LF_LIBEXIF_IFD_GPS,
	LF_LIBEXIF_IFD_INTEROPERABILITY,
	LF_LIBEXIF_IFD_COUNT,
} lf_libexif_ifd;

enum
{
	LF_LIBEXIF_DATA_OPTION_IGNORE_UNKNOWN_TAGS = 1u << 0,
	LF_LIBEXIF_DATA_OPTION_FOLLOW_SPECIFICATION = 1u << 1,
	LF_LIBEXIF_DATA_OPTION_DONT_CHANGE_MAKER_NOTE = 1u << 2,
};
typedef uint32_t lf_libexif_data_option;

enum
{
	LF_LIBEXIF_TAG_INTEROPERABILITY_INDEX = 0x0001,
	LF_LIBEXIF_TAG_INTEROPERABILITY_VERSION = 0x0002,
	LF_LIBEXIF_TAG_NEW_SUBFILE_TYPE = 0x00fe,
	LF_LIBEXIF_TAG_IMAGE_WIDTH = 0x0100,
	LF_LIBEXIF_TAG_IMAGE_LENGTH = 0x0101,
	LF_LIBEXIF_TAG_BITS_PER_SAMPLE = 0x0102,
	LF_LIBEXIF_TAG_COMPRESSION = 0x0103,
	LF_LIBEXIF_TAG_PHOTOMETRIC_INTERPRETATION = 0x0106,
	LF_LIBEXIF_TAG_FILL_ORDER = 0x010a,
	LF_LIBEXIF_TAG_DOCUMENT_NAME = 0x010d,
	LF_LIBEXIF_TAG_IMAGE_DESCRIPTION = 0x010e,
	LF_LIBEXIF_TAG_MAKE = 0x010f,
	LF_LIBEXIF_TAG_MODEL = 0x0110,
	LF_LIBEXIF_TAG_STRIP_OFFSETS = 0x0111,
	LF_LIBEXIF_TAG_ORIENTATION = 0x0112,
	LF_LIBEXIF_TAG_SAMPLES_PER_PIXEL = 0x0115,
	LF_LIBEXIF_TAG_ROWS_PER_STRIP = 0x0116,
	LF_LIBEXIF_TAG_STRIP_BYTE_COUNTS = 0x0117,
	LF_LIBEXIF_TAG_X_RESOLUTION = 0x011a,
	LF_LIBEXIF_TAG_Y_RESOLUTION = 0x011b,
	LF_LIBEXIF_TAG_PLANAR_CONFIGURATION = 0x011c,
	LF_LIBEXIF_TAG_RESOLUTION_UNIT = 0x0128,
	LF_LIBEXIF_TAG_TRANSFER_FUNCTION = 0x012d,
	LF_LIBEXIF_TAG_SOFTWARE = 0x0131,
	LF_LIBEXIF_TAG_DATE_TIME = 0x0132,
	LF_LIBEXIF_TAG_ARTIST = 0x013b,
	LF_LIBEXIF_TAG_WHITE_POINT = 0x013e,
	LF_LIBEXIF_TAG_PRIMARY_CHROMATICITIES = 0x013f,
	LF_LIBEXIF_TAG_SUB_IFDS = 0x014a,
	LF_LIBEXIF_TAG_TRANSFER_RANGE = 0x0156,
	LF_LIBEXIF_TAG_JPEG_PROC = 0x0200,
	LF_LIBEXIF_TAG_JPEG_INTERCHANGE_FORMAT = 0x0201,
	LF_LIBEXIF_TAG_JPEG_INTERCHANGE_FORMAT_LENGTH = 0x0202,
	LF_LIBEXIF_TAG_YCBCR_COEFFICIENTS = 0x0211,
	LF_LIBEXIF_TAG_YCBCR_SUB_SAMPLING = 0x0212,
	LF_LIBEXIF_TAG_YCBCR_POSITIONING = 0x0213,
	LF_LIBEXIF_TAG_REFERENCE_BLACK_WHITE = 0x0214,
	LF_LIBEXIF_TAG_XML_PACKET = 0x02bc,
	LF_LIBEXIF_TAG_RELATED_IMAGE_FILE_FORMAT = 0x1000,
	LF_LIBEXIF_TAG_RELATED_IMAGE_WIDTH = 0x1001,
	LF_LIBEXIF_TAG_RELATED_IMAGE_LENGTH = 0x1002,
	LF_LIBEXIF_TAG_IMAGE_DEPTH = 0x80e5,
	LF_LIBEXIF_TAG_CFA_REPEAT_PATTERN_DIM = 0x828d,
	LF_LIBEXIF_TAG_CFA_PATTERN = 0x828e,
	LF_LIBEXIF_TAG_BATTERY_LEVEL = 0x828f,
	LF_LIBEXIF_TAG_COPYRIGHT = 0x8298,
	LF_LIBEXIF_TAG_EXPOSURE_TIME = 0x829a,
	LF_LIBEXIF_TAG_FNUMBER = 0x829d,
	LF_LIBEXIF_TAG_IPTC_NAA = 0x83bb,
	LF_LIBEXIF_TAG_IMAGE_RESOURCES = 0x8649,
	LF_LIBEXIF_TAG_EXIF_IFD_POINTER = 0x8769,
	LF_LIBEXIF_TAG_INTER_COLOR_PROFILE = 0x8773,
	LF_LIBEXIF_TAG_EXPOSURE_PROGRAM = 0x8822,
	LF_LIBEXIF_TAG_SPECTRAL_SENSITIVITY = 0x8824,
	LF_LIBEXIF_TAG_GPS_INFO_IFD_POINTER = 0x8825,
	LF_LIBEXIF_TAG_ISO_SPEED_RATINGS = 0x8827,
	LF_LIBEXIF_TAG_OECF = 0x8828,
	LF_LIBEXIF_TAG_TIME_ZONE_OFFSET = 0x882a,
	LF_LIBEXIF_TAG_SENSITIVITY_TYPE = 0x8830,
	LF_LIBEXIF_TAG_STANDARD_OUTPUT_SENSITIVITY = 0x8831,
	LF_LIBEXIF_TAG_RECOMMENDED_EXPOSURE_INDEX = 0x8832,
	LF_LIBEXIF_TAG_ISO_SPEED = 0x8833,
	LF_LIBEXIF_TAG_ISO_SPEED_LATITUDE_YYY = 0x8834,
	LF_LIBEXIF_TAG_ISO_SPEED_LATITUDE_ZZZ = 0x8835,
	LF_LIBEXIF_TAG_EXIF_VERSION = 0x9000,
	LF_LIBEXIF_TAG_DATE_TIME_ORIGINAL = 0x9003,
	LF_LIBEXIF_TAG_DATE_TIME_DIGITIZED = 0x9004,
	LF_LIBEXIF_TAG_OFFSET_TIME = 0x9010,
	LF_LIBEXIF_TAG_OFFSET_TIME_ORIGINAL = 0x9011,
	LF_LIBEXIF_TAG_OFFSET_TIME_DIGITIZED = 0x9012,
	LF_LIBEXIF_TAG_COMPONENTS_CONFIGURATION = 0x9101,
	LF_LIBEXIF_TAG_COMPRESSED_BITS_PER_PIXEL = 0x9102,
	LF_LIBEXIF_TAG_SHUTTER_SPEED_VALUE = 0x9201,
	LF_LIBEXIF_TAG_APERTURE_VALUE = 0x9202,
	LF_LIBEXIF_TAG_BRIGHTNESS_VALUE = 0x9203,
	LF_LIBEXIF_TAG_EXPOSURE_BIAS_VALUE = 0x9204,
	LF_LIBEXIF_TAG_MAX_APERTURE_VALUE = 0x9205,
	LF_LIBEXIF_TAG_SUBJECT_DISTANCE = 0x9206,
	LF_LIBEXIF_TAG_METERING_MODE = 0x9207,
	LF_LIBEXIF_TAG_LIGHT_SOURCE = 0x9208,
	LF_LIBEXIF_TAG_FLASH = 0x9209,
	LF_LIBEXIF_TAG_FOCAL_LENGTH = 0x920a,
	LF_LIBEXIF_TAG_SUBJECT_AREA = 0x9214,
	LF_LIBEXIF_TAG_TIFF_EP_STANDARD_ID = 0x9216,
	LF_LIBEXIF_TAG_MAKER_NOTE = 0x927c,
	LF_LIBEXIF_TAG_USER_COMMENT = 0x9286,
	LF_LIBEXIF_TAG_SUB_SEC_TIME = 0x9290,
	LF_LIBEXIF_TAG_SUB_SEC_TIME_ORIGINAL = 0x9291,
	LF_LIBEXIF_TAG_SUB_SEC_TIME_DIGITIZED = 0x9292,
	LF_LIBEXIF_TAG_XP_TITLE = 0x9c9b,
	LF_LIBEXIF_TAG_XP_COMMENT = 0x9c9c,
	LF_LIBEXIF_TAG_XP_AUTHOR = 0x9c9d,
	LF_LIBEXIF_TAG_XP_KEYWORDS = 0x9c9e,
	LF_LIBEXIF_TAG_XP_SUBJECT = 0x9c9f,
	LF_LIBEXIF_TAG_FLASH_PIX_VERSION = 0xa000,
	LF_LIBEXIF_TAG_COLOR_SPACE = 0xa001,
	LF_LIBEXIF_TAG_PIXEL_X_DIMENSION = 0xa002,
	LF_LIBEXIF_TAG_PIXEL_Y_DIMENSION = 0xa003,
	LF_LIBEXIF_TAG_RELATED_SOUND_FILE = 0xa004,
	LF_LIBEXIF_TAG_INTEROPERABILITY_IFD_POINTER = 0xa005,
	LF_LIBEXIF_TAG_FLASH_ENERGY = 0xa20b,
	LF_LIBEXIF_TAG_SPATIAL_FREQUENCY_RESPONSE = 0xa20c,
	LF_LIBEXIF_TAG_FOCAL_PLANE_X_RESOLUTION = 0xa20e,
	LF_LIBEXIF_TAG_FOCAL_PLANE_Y_RESOLUTION = 0xa20f,
	LF_LIBEXIF_TAG_FOCAL_PLANE_RESOLUTION_UNIT = 0xa210,
	LF_LIBEXIF_TAG_SUBJECT_LOCATION = 0xa214,
	LF_LIBEXIF_TAG_EXPOSURE_INDEX = 0xa215,
	LF_LIBEXIF_TAG_SENSING_METHOD = 0xa217,
	LF_LIBEXIF_TAG_FILE_SOURCE = 0xa300,
	LF_LIBEXIF_TAG_SCENE_TYPE = 0xa301,
	LF_LIBEXIF_TAG_NEW_CFA_PATTERN = 0xa302,
	LF_LIBEXIF_TAG_CUSTOM_RENDERED = 0xa401,
	LF_LIBEXIF_TAG_EXPOSURE_MODE = 0xa402,
	LF_LIBEXIF_TAG_WHITE_BALANCE = 0xa403,
	LF_LIBEXIF_TAG_DIGITAL_ZOOM_RATIO = 0xa404,
	LF_LIBEXIF_TAG_FOCAL_LENGTH_IN_35MM_FILM = 0xa405,
	LF_LIBEXIF_TAG_SCENE_CAPTURE_TYPE = 0xa406,
	LF_LIBEXIF_TAG_GAIN_CONTROL = 0xa407,
	LF_LIBEXIF_TAG_CONTRAST = 0xa408,
	LF_LIBEXIF_TAG_SATURATION = 0xa409,
	LF_LIBEXIF_TAG_SHARPNESS = 0xa40a,
	LF_LIBEXIF_TAG_DEVICE_SETTING_DESCRIPTION = 0xa40b,
	LF_LIBEXIF_TAG_SUBJECT_DISTANCE_RANGE = 0xa40c,
	LF_LIBEXIF_TAG_IMAGE_UNIQUE_ID = 0xa420,
	LF_LIBEXIF_TAG_CAMERA_OWNER_NAME = 0xa430,
	LF_LIBEXIF_TAG_BODY_SERIAL_NUMBER = 0xa431,
	LF_LIBEXIF_TAG_LENS_SPECIFICATION = 0xa432,
	LF_LIBEXIF_TAG_LENS_MAKE = 0xa433,
	LF_LIBEXIF_TAG_LENS_MODEL = 0xa434,
	LF_LIBEXIF_TAG_LENS_SERIAL_NUMBER = 0xa435,
	LF_LIBEXIF_TAG_COMPOSITE_IMAGE = 0xa460,
	LF_LIBEXIF_TAG_SOURCE_IMAGE_NUMBER_OF_COMPOSITE_IMAGE = 0xa461,
	LF_LIBEXIF_TAG_SOURCE_EXPOSURE_TIMES_OF_COMPOSITE_IMAGE = 0xa462,
	LF_LIBEXIF_TAG_GAMMA = 0xa500,
	LF_LIBEXIF_TAG_PRINT_IMAGE_MATCHING = 0xc4a5,
	LF_LIBEXIF_TAG_PADDING = 0xea1c,
	LF_LIBEXIF_TAG_GPS_VERSION_ID = 0x0000,
	LF_LIBEXIF_TAG_GPS_LATITUDE_REF = 0x0001,
	LF_LIBEXIF_TAG_GPS_LATITUDE = 0x0002,
	LF_LIBEXIF_TAG_GPS_LONGITUDE_REF = 0x0003,
	LF_LIBEXIF_TAG_GPS_LONGITUDE = 0x0004,
	LF_LIBEXIF_TAG_GPS_ALTITUDE_REF = 0x0005,
	LF_LIBEXIF_TAG_GPS_ALTITUDE = 0x0006,
	LF_LIBEXIF_TAG_GPS_TIME_STAMP = 0x0007,
	LF_LIBEXIF_TAG_GPS_SATELLITES = 0x0008,
	LF_LIBEXIF_TAG_GPS_STATUS = 0x0009,
	LF_LIBEXIF_TAG_GPS_MEASURE_MODE = 0x000a,
	LF_LIBEXIF_TAG_GPS_DOP = 0x000b,
	LF_LIBEXIF_TAG_GPS_SPEED_REF = 0x000c,
	LF_LIBEXIF_TAG_GPS_SPEED = 0x000d,
	LF_LIBEXIF_TAG_GPS_TRACK_REF = 0x000e,
	LF_LIBEXIF_TAG_GPS_TRACK = 0x000f,
	LF_LIBEXIF_TAG_GPS_IMG_DIRECTION_REF = 0x0010,
	LF_LIBEXIF_TAG_GPS_IMG_DIRECTION = 0x0011,
	LF_LIBEXIF_TAG_GPS_MAP_DATUM = 0x0012,
	LF_LIBEXIF_TAG_GPS_DEST_LATITUDE_REF = 0x0013,
	LF_LIBEXIF_TAG_GPS_DEST_LATITUDE = 0x0014,
	LF_LIBEXIF_TAG_GPS_DEST_LONGITUDE_REF = 0x0015,
	LF_LIBEXIF_TAG_GPS_DEST_LONGITUDE = 0x0016,
	LF_LIBEXIF_TAG_GPS_DEST_BEARING_REF = 0x0017,
	LF_LIBEXIF_TAG_GPS_DEST_BEARING = 0x0018,
	LF_LIBEXIF_TAG_GPS_DEST_DISTANCE_REF = 0x0019,
	LF_LIBEXIF_TAG_GPS_DEST_DISTANCE = 0x001a,
	LF_LIBEXIF_TAG_GPS_PROCESSING_METHOD = 0x001b,
	LF_LIBEXIF_TAG_GPS_AREA_INFORMATION = 0x001c,
	LF_LIBEXIF_TAG_GPS_DATE_STAMP = 0x001d,
	LF_LIBEXIF_TAG_GPS_DIFFERENTIAL = 0x001e,
	LF_LIBEXIF_TAG_GPS_H_POSITIONING_ERROR = 0x001f,
	LF_LIBEXIF_TAG_UNKNOWN_C4A5 = LF_LIBEXIF_TAG_PRINT_IMAGE_MATCHING,
};
typedef uint32_t lf_libexif_tag;

/* The port's memory: the arena a tree is built in, which the caller frees whole. Allocation zeroes, as libexif's calloc does. */
typedef struct lf_libexif_mem
{
	dd_arena* arena;
} lf_libexif_mem;

void* lf_libexif_mem_alloc(lf_libexif_mem* mem, lf_libexif_long size);
void* lf_libexif_mem_realloc(lf_libexif_mem* mem, void* pointer, lf_libexif_long old_size, lf_libexif_long size);
/* Frees nothing: the arena that holds the memory frees it whole. */
void lf_libexif_mem_free(lf_libexif_mem* mem, void* pointer);

/* libexif logs through this; the port does not log, so a log has no state. */
typedef struct lf_libexif_log
{
	int unused;
} lf_libexif_log;

typedef struct lf_libexif_entry_private
{
	lf_libexif_mem* mem;
} lf_libexif_entry_private;

typedef struct lf_libexif_data lf_libexif_data;
typedef struct lf_libexif_content lf_libexif_content;

typedef struct lf_libexif_entry
{
	lf_libexif_tag tag;
	lf_libexif_format format;
	uint32_t components;
	uint8_t* data;
	uint32_t size;
	lf_libexif_content* parent;
	lf_libexif_entry_private* priv;
} lf_libexif_entry;

struct lf_libexif_content
{
	lf_libexif_entry** entries;
	uint32_t count;
	lf_libexif_data* parent;
};

struct lf_libexif_data
{
	lf_libexif_content* ifd[LF_LIBEXIF_IFD_COUNT];
	uint8_t* data;
	uint32_t size;
	lf_libexif_byte_order order;
};

static inline lf_libexif_byte_order lf_libexif_data_get_byte_order(const lf_libexif_data* data)
{
	return data->order;
}

lf_libexif_entry* lf_libexif_content_get_entry(lf_libexif_content* content, lf_libexif_tag tag);
lf_libexif_ifd lf_libexif_content_get_ifd(lf_libexif_content* content);

static inline lf_libexif_ifd lf_libexif_entry_get_ifd(lf_libexif_entry* entry)
{
	return entry != NULL ? lf_libexif_content_get_ifd(entry->parent) : LF_LIBEXIF_IFD_COUNT;
}

/* The entry with the tag in the first of IFD0, IFD1, Exif, GPS and Interoperability that holds it, or null. */
static inline lf_libexif_entry* lf_libexif_data_get_entry(const lf_libexif_data* data, lf_libexif_tag tag)
{
	static const lf_libexif_ifd order[5] = {LF_LIBEXIF_IFD_0, LF_LIBEXIF_IFD_1, LF_LIBEXIF_IFD_EXIF, LF_LIBEXIF_IFD_GPS,
	                                        LF_LIBEXIF_IFD_INTEROPERABILITY};
	size_t i;
	for (i = 0; i < 5; ++i)
	{
		lf_libexif_entry* e = lf_libexif_content_get_entry(data->ifd[order[i]], tag);
		if (e != NULL)
		{
			return e;
		}
	}
	return NULL;
}

lf_libexif_sshort lf_libexif_get_sshort(const uint8_t* buf, lf_libexif_byte_order order);
lf_libexif_short lf_libexif_get_short(const uint8_t* buf, lf_libexif_byte_order order);
lf_libexif_slong lf_libexif_get_slong(const uint8_t* b, lf_libexif_byte_order order);
lf_libexif_long lf_libexif_get_long(const uint8_t* buf, lf_libexif_byte_order order);
lf_libexif_rational lf_libexif_get_rational(const uint8_t* buf, lf_libexif_byte_order order);
lf_libexif_srational lf_libexif_get_srational(const uint8_t* buf, lf_libexif_byte_order order);
void lf_libexif_convert_utf16_to_utf8(char* out, uint32_t outlen, const uint8_t* in, uint32_t inlen);
void lf_libexif_set_sshort(uint8_t* b, lf_libexif_byte_order order, lf_libexif_sshort value);
void lf_libexif_set_short(uint8_t* b, lf_libexif_byte_order order, lf_libexif_short value);
void lf_libexif_set_slong(uint8_t* b, lf_libexif_byte_order order, lf_libexif_slong value);
void lf_libexif_set_long(uint8_t* b, lf_libexif_byte_order order, lf_libexif_long value);
void lf_libexif_set_srational(uint8_t* buf, lf_libexif_byte_order order, lf_libexif_srational value);
void lf_libexif_set_rational(uint8_t* buf, lf_libexif_byte_order order, lf_libexif_rational value);
void lf_libexif_array_set_byte_order(lf_libexif_format f, uint8_t* b, uint32_t n, lf_libexif_byte_order o_orig,
                                     lf_libexif_byte_order o_new);

const char* lf_libexif_format_get_name(lf_libexif_format format);
uint8_t lf_libexif_format_get_size(lf_libexif_format format);

const char* lf_libexif_tag_get_name(lf_libexif_tag tag);
const char* lf_libexif_tag_get_name_in_ifd(lf_libexif_tag tag, lf_libexif_ifd ifd);
const char* lf_libexif_tag_get_title_in_ifd(lf_libexif_tag tag, lf_libexif_ifd ifd);
const char* lf_libexif_tag_get_description_in_ifd(lf_libexif_tag tag, lf_libexif_ifd ifd);

const char* lf_libexif_entry_get_value(lf_libexif_entry* entry, char* val, uint32_t maxlen);

#ifdef __cplusplus
}
#endif

#endif
