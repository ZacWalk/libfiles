// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: How ASF's objects are read, by the media scan and the writer alike: the GUIDs that name them, the walk over
// a run of objects and the layout of the file's top level, the File Properties' fields, the Content Description's five
// fields, and the descriptors of the Extended Content Description, Metadata and Metadata Library objects. Each walk
// stops at the first object or descriptor that does not fit where it lies and says so: the writer then refuses the
// header, and the scan keeps what came before.

#ifndef LF_ASF_INTERNAL_H
#define LF_ASF_INTERNAL_H

#include "lf_base.h"
#include "lf_file.h"
#include "libfiles/result.h"
#include "libfiles/types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A GUID as its sixteen bytes, in the order they are stored. */
typedef uint8_t lf_asf_guid[16];

/* The top-level objects. The XMP object is Adobe's, which its toolkit writes after the data. */
static const lf_asf_guid lf_asf_header_id = {0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
                                             0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};
static const lf_asf_guid lf_asf_data_id = {0x36, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
                                           0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};
static const lf_asf_guid lf_asf_simple_index_id = {0x90, 0x08, 0x00, 0x33, 0xB1, 0xE5, 0xCF, 0x11,
                                                   0x89, 0xF4, 0x00, 0xA0, 0xC9, 0x03, 0x49, 0xCB};
static const lf_asf_guid lf_asf_index_id = {0xD3, 0x29, 0xE2, 0xD6, 0xDA, 0x35, 0xD1, 0x11,
                                            0x90, 0x34, 0x00, 0xA0, 0xC9, 0x03, 0x49, 0xBE};
static const lf_asf_guid lf_asf_media_object_index_id = {0xF8, 0x03, 0xB1, 0xFE, 0xAD, 0x12, 0x64, 0x4C,
                                                         0x84, 0x0F, 0x2A, 0x1D, 0x2F, 0x7A, 0xD4, 0x8C};
static const lf_asf_guid lf_asf_timecode_index_id = {0xD0, 0x3F, 0xB7, 0x3C, 0x4A, 0x0C, 0x03, 0x48,
                                                     0x95, 0x3D, 0xED, 0xF7, 0xB6, 0x22, 0x8F, 0x0C};
static const lf_asf_guid lf_asf_xmp_id = {0xCB, 0xCF, 0x7A, 0xBE, 0xA9, 0x97, 0xE8, 0x42,
                                          0x9C, 0x71, 0x99, 0x94, 0x91, 0xE3, 0xAF, 0xAC};

/* The header's objects. */
static const lf_asf_guid lf_asf_file_properties_id = {0xA1, 0xDC, 0xAB, 0x8C, 0x47, 0xA9, 0xCF, 0x11,
                                                      0x8E, 0xE4, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};
static const lf_asf_guid lf_asf_stream_properties_id = {0x91, 0x07, 0xDC, 0xB7, 0xB7, 0xA9, 0xCF, 0x11,
                                                        0x8E, 0xE6, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};
static const lf_asf_guid lf_asf_header_extension_id = {0xB5, 0x03, 0xBF, 0x5F, 0x2E, 0xA9, 0xCF, 0x11,
                                                       0x8E, 0xE3, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};
static const lf_asf_guid lf_asf_codec_list_id = {0x40, 0x52, 0xD1, 0x86, 0x1D, 0x31, 0xD0, 0x11,
                                                 0xA3, 0xA4, 0x00, 0xA0, 0xC9, 0x03, 0x48, 0xF6};
static const lf_asf_guid lf_asf_script_command_id = {0x30, 0x1A, 0xFB, 0x1E, 0x62, 0x0B, 0xD0, 0x11,
                                                     0xA3, 0x9B, 0x00, 0xA0, 0xC9, 0x03, 0x48, 0xF6};
static const lf_asf_guid lf_asf_marker_id = {0x01, 0xCD, 0x87, 0xF4, 0x51, 0xA9, 0xCF, 0x11,
                                             0x8E, 0xE6, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};
static const lf_asf_guid lf_asf_bitrate_mutual_exclusion_id = {0xDC, 0x29, 0xE2, 0xD6, 0xDA, 0x35, 0xD1, 0x11,
                                                               0x90, 0x34, 0x00, 0xA0, 0xC9, 0x03, 0x49, 0xBE};
static const lf_asf_guid lf_asf_error_correction_id = {0x35, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
                                                       0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};
static const lf_asf_guid lf_asf_content_description_id = {0x33, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
                                                          0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};
static const lf_asf_guid lf_asf_extended_content_id = {0x40, 0xA4, 0xD0, 0xD2, 0x07, 0xE3, 0xD2, 0x11,
                                                       0x97, 0xF0, 0x00, 0xA0, 0xC9, 0x5E, 0xA8, 0x50};
static const lf_asf_guid lf_asf_content_branding_id = {0xFA, 0xB3, 0x11, 0x22, 0x23, 0xBD, 0xD2, 0x11,
                                                       0xB4, 0xB7, 0x00, 0xA0, 0xC9, 0x55, 0xFC, 0x6E};
static const lf_asf_guid lf_asf_stream_bitrate_id = {0xCE, 0x75, 0xF8, 0x7B, 0x8D, 0x46, 0xD1, 0x11,
                                                     0x8D, 0x82, 0x00, 0x60, 0x97, 0xC9, 0xA2, 0xB2};
static const lf_asf_guid lf_asf_content_encryption_id = {0xFB, 0xB3, 0x11, 0x22, 0x23, 0xBD, 0xD2, 0x11,
                                                         0xB4, 0xB7, 0x00, 0xA0, 0xC9, 0x55, 0xFC, 0x6E};
static const lf_asf_guid lf_asf_extended_content_encryption_id = {0x14, 0xE6, 0x8A, 0x29, 0x22, 0x26, 0x17, 0x4C,
                                                                  0xB9, 0x35, 0xDA, 0xE0, 0x7E, 0xE9, 0x28, 0x9C};
static const lf_asf_guid lf_asf_digital_signature_id = {0xFC, 0xB3, 0x11, 0x22, 0x23, 0xBD, 0xD2, 0x11,
                                                        0xB4, 0xB7, 0x00, 0xA0, 0xC9, 0x55, 0xFC, 0x6E};
static const lf_asf_guid lf_asf_padding_id = {0x74, 0xD4, 0x06, 0x18, 0xDF, 0xCA, 0x09, 0x45,
                                              0xA4, 0xBA, 0x9A, 0xAB, 0xCB, 0x96, 0xAA, 0xE8};

/* The header extension's objects. */
static const lf_asf_guid lf_asf_extended_stream_properties_id = {0xCB, 0xA5, 0xE6, 0x14, 0x72, 0xC6, 0x32, 0x43,
                                                                 0x83, 0x99, 0xA9, 0x69, 0x52, 0x06, 0x5B, 0x5A};
static const lf_asf_guid lf_asf_advanced_mutual_exclusion_id = {0xCF, 0x49, 0x86, 0xA0, 0x75, 0x47, 0x70, 0x46,
                                                                0x8A, 0x16, 0x6E, 0x35, 0x35, 0x75, 0x66, 0xCD};
static const lf_asf_guid lf_asf_group_mutual_exclusion_id = {0x40, 0x5A, 0x46, 0xD1, 0x79, 0x5A, 0x38, 0x43,
                                                             0xB7, 0x1B, 0xE3, 0x6B, 0x8F, 0xD6, 0xC2, 0x49};
static const lf_asf_guid lf_asf_stream_prioritization_id = {0x5B, 0xD1, 0xFE, 0xD4, 0xD3, 0x88, 0x4F, 0x45,
                                                            0x81, 0xF0, 0xED, 0x5C, 0x45, 0x99, 0x9E, 0x24};
static const lf_asf_guid lf_asf_bandwidth_sharing_id = {0xE6, 0x09, 0x96, 0xA6, 0x7B, 0x51, 0xD2, 0x11,
                                                        0xB6, 0xAF, 0x00, 0xC0, 0x4F, 0xD9, 0x08, 0xE9};
static const lf_asf_guid lf_asf_language_list_id = {0xA9, 0x46, 0x43, 0x7C, 0xE0, 0xEF, 0xFC, 0x4B,
                                                    0xB2, 0x29, 0x39, 0x3E, 0xDE, 0x41, 0x5C, 0x85};
static const lf_asf_guid lf_asf_metadata_id = {0xEA, 0xCB, 0xF8, 0xC5, 0xAF, 0x5B, 0x77, 0x48,
                                               0x84, 0x67, 0xAA, 0x8C, 0x44, 0xFA, 0x4C, 0xCA};
static const lf_asf_guid lf_asf_metadata_library_id = {0x94, 0x1C, 0x23, 0x44, 0x98, 0x94, 0xD1, 0x49,
                                                       0xA1, 0x41, 0x1D, 0x13, 0x4E, 0x45, 0x70, 0x54};
static const lf_asf_guid lf_asf_index_parameters_id = {0xDF, 0x29, 0xE2, 0xD6, 0xDA, 0x35, 0xD1, 0x11,
                                                       0x90, 0x34, 0x00, 0xA0, 0xC9, 0x03, 0x49, 0xBE};
static const lf_asf_guid lf_asf_media_object_index_parameters_id = {0xAD, 0x3B, 0x20, 0x6B, 0x11, 0x3F, 0xE4, 0x48,
                                                                    0xAC, 0xA8, 0xD7, 0x61, 0x3D, 0xE2, 0xCF, 0xA7};
static const lf_asf_guid lf_asf_timecode_index_parameters_id = {0x6D, 0x49, 0x5E, 0xF5, 0x97, 0x97, 0x5D, 0x4B,
                                                                0x8C, 0x8B, 0x60, 0x4D, 0xFE, 0x9B, 0xFB, 0x24};
static const lf_asf_guid lf_asf_compatibility_id = {0x5D, 0x8B, 0xF1, 0x26, 0x84, 0x45, 0xEC, 0x47,
                                                    0x9F, 0x5F, 0x0E, 0x65, 0x1F, 0x04, 0x52, 0xC9};
static const lf_asf_guid lf_asf_advanced_content_encryption_id = {0x33, 0x85, 0x05, 0x43, 0x81, 0x69, 0xE6, 0x49,
                                                                  0x9B, 0x74, 0xAD, 0x12, 0xCB, 0x86, 0xD5, 0x8C};

/* What a stream carries: the stream type a Stream Properties object names. */
static const lf_asf_guid lf_asf_audio_media_id = {0x40, 0x9E, 0x69, 0xF8, 0x4D, 0x5B, 0xCF, 0x11,
                                                  0xA8, 0xFD, 0x00, 0x80, 0x5F, 0x5C, 0x44, 0x2B};
static const lf_asf_guid lf_asf_video_media_id = {0xC0, 0xEF, 0x19, 0xBC, 0x4D, 0x5B, 0xCF, 0x11,
                                                  0xA8, 0xFD, 0x00, 0x80, 0x5F, 0x5C, 0x44, 0x2B};
static const lf_asf_guid lf_asf_command_media_id = {0xC0, 0xCF, 0xDA, 0x59, 0xE6, 0x59, 0xD0, 0x11,
                                                    0xA3, 0xAC, 0x00, 0xA0, 0xC9, 0x03, 0x48, 0xF6};
static const lf_asf_guid lf_asf_jfif_media_id = {0x00, 0xE1, 0x1B, 0xB6, 0x4E, 0x5B, 0xCF, 0x11,
                                                 0xA8, 0xFD, 0x00, 0x80, 0x5F, 0x5C, 0x44, 0x2B};
static const lf_asf_guid lf_asf_degradable_jpeg_media_id = {0xE0, 0x7D, 0x90, 0x35, 0x15, 0xE4, 0xCF, 0x11,
                                                            0xA9, 0x17, 0x00, 0x80, 0x5F, 0x5C, 0x44, 0x2B};
static const lf_asf_guid lf_asf_file_transfer_media_id = {0x2C, 0x22, 0xBD, 0x91, 0x1C, 0xF2, 0x7A, 0x49,
                                                          0x8B, 0x6D, 0x5A, 0xA8, 0x6B, 0xFC, 0x01, 0x85};
static const lf_asf_guid lf_asf_binary_media_id = {0xE2, 0x65, 0xFB, 0x3A, 0xEF, 0x47, 0xF2, 0x40,
                                                   0xAC, 0x2C, 0x70, 0xA9, 0x0D, 0x71, 0xD3, 0x43};

/* An object's GUID and 64-bit size. */
enum
{
	LF_ASF_OBJECT_HEADER = 24,
	/* The header object's own fields: its object header, a child count and two reserved bytes. */
	LF_ASF_HEADER_FIXED = 30,
	/* The header extension's: its object header, a reserved GUID and word, and its data size. */
	LF_ASF_EXTENSION_FIXED = 46,
	LF_ASF_EXTENSION_DATA_SIZE_AT = 42
};

/* The File Properties object's fields, from its start, and its size. */
enum
{
	LF_ASF_FILE_SIZE_AT = 40,
	LF_ASF_CREATION_DATE_AT = 48,
	LF_ASF_DATA_PACKETS_AT = 56,
	LF_ASF_PLAY_DURATION_AT = 64,
	LF_ASF_SEND_DURATION_AT = 72,
	LF_ASF_PREROLL_AT = 80,
	LF_ASF_FLAGS_AT = 88,
	LF_ASF_MIN_PACKET_SIZE_AT = 92,
	LF_ASF_MAX_PACKET_SIZE_AT = 96,
	LF_ASF_MAX_BITRATE_AT = 100,
	LF_ASF_FILE_PROPERTIES_SIZE = 104
};

/* The fixed part of a Stream Properties object, up to its type-specific data. */
enum
{
	LF_ASF_STREAM_PROPERTIES_FIXED = 78
};

/* The types a descriptor's value takes. A BOOL is 32 bits in an Extended Content Description and 16 in a Metadata or
   Metadata Library object; a GUID is only in the Metadata Library. */
enum
{
	LF_ASF_UNICODE_VALUE = 0,
	LF_ASF_BYTE_ARRAY_VALUE = 1,
	LF_ASF_BOOL_VALUE = 2,
	LF_ASF_DWORD_VALUE = 3,
	LF_ASF_QWORD_VALUE = 4,
	LF_ASF_WORD_VALUE = 5,
	LF_ASF_GUID_VALUE = 6
};

/* The largest header the writer takes on, and so whose file's packet is read. */
enum
{
	LF_ASF_MAX_HEADER = ((uint64_t)16 * 1024 * 1024)
};

static inline uint64_t lf_asf_load_le64(const uint8_t* p)
{
	uint64_t v = 0;
	size_t i;
	for (i = 8; i > 0; --i)
	{
		v = v << 8 | p[i - 1];
	}
	return v;
}

/* Whether the bytes at p begin with the GUID id. */
static inline bool lf_asf_is(dd_view_u8 at, const lf_asf_guid id)
{
	size_t i;
	if (at.len < 16)
	{
		return false;
	}
	for (i = 0; i < 16; ++i)
	{
		if (at.p[i] != id[i])
		{
			return false;
		}
	}
	return true;
}

/* Whether a File Properties object says the file is still being written, so that its date, duration and size are not to
   be relied on. */
static inline bool lf_asf_broadcast(dd_view_u8 file_properties)
{
	return file_properties.len >= LF_ASF_FILE_PROPERTIES_SIZE && (file_properties.p[LF_ASF_FLAGS_AT] & 1) != 0;
}

/* An object: where it starts in the file, its size, and its GUID. */
typedef struct lf_asf_object
{
	uint64_t start;
	uint64_t size;
	lf_asf_guid id;
} lf_asf_object;

static inline uint64_t lf_asf_object_end(const lf_asf_object* o)
{
	return o->start + o->size;
}

typedef void (*lf_asf_object_visitor)(void* ctx, const lf_asf_object* object);

/* Calls visit with each object of those that fill [begin, end), in order. Returns where the walk stopped: end when the
   objects fill the range, else where the first that cannot be one starts - in fewer bytes than an object header, or
   with a size too small for one or running past end. */
uint64_t lf_asf_walk_objects(lf_file* f, uint64_t begin, uint64_t end, lf_asf_object_visitor visit, void* ctx);

/* The top-level objects, in the order of the file. */
typedef struct lf_asf_layout
{
	lf_asf_object* objects;
	size_t count;
	size_t data_at;
	/* The XMP objects after the data, in the order of the file: their indexes into objects. */
	size_t* xmp_at;
	size_t xmp_count;
} lf_asf_layout;

/* The file's top-level objects. They must fill it, but for fewer bytes than an object header at its end, start with the
   header object and hold a data object, and the header must be one the writer takes on; else DD_MALFORMED with error's
   text. A caller that has read the header object at the start of the file passes it (header may be null), so that it is
   not read again. The layout's arrays are in arena. */
dd_status lf_asf_read_layout(lf_file* f, const lf_asf_object* header, dd_arena* arena, lf_asf_layout* out,
                             dd_error* error);

/* A descriptor of an Extended Content Description object, or a description record of a Metadata or Metadata Library
   object, each part where it lies. */
typedef struct lf_asf_descriptor
{
	uint64_t start;
	uint64_t name_at;
	/* In bytes, its terminator included. */
	uint32_t name_length;
	uint16_t type;
	uint64_t value_at;
	uint64_t value_length;
	/* A record's stream, 0 for the file; and a Metadata Library record's index into the Language List. */
	uint16_t stream;
	uint16_t language;
} lf_asf_descriptor;

static inline uint64_t lf_asf_descriptor_end(const lf_asf_descriptor* d)
{
	return d->value_at + d->value_length;
}

typedef void (*lf_asf_descriptor_visitor)(void* ctx, const lf_asf_descriptor* descriptor);

/* Calls visit with each descriptor of the Extended Content Description object whose payload, after its object header,
   is [begin, end). False when the count or a descriptor runs past end, after visiting those before it. lavf_lengths
   reads an odd name length, and an odd length of a text value, as one byte more, as FFmpeg does for the files early
   versions of it wrote one byte short. */
bool lf_asf_walk_content_descriptors(lf_file* f, uint64_t begin, uint64_t end, lf_asf_descriptor_visitor visit,
                                     void* ctx, bool lavf_lengths);

/* Calls visit with each description record of the Metadata or Metadata Library object whose payload is [begin, end).
   False when the count or a record runs past end, after visiting those before it. */
bool lf_asf_walk_metadata_records(lf_file* f, uint64_t begin, uint64_t end, lf_asf_descriptor_visitor visit, void* ctx);

/* The Content Description object's fields - title, author, copyright, description and rating, in that order - where
   each lies, from its payload [begin, end), in fields (five). Returns how many lie whole inside it, the fields before
   the first that runs past end. */
size_t lf_asf_content_description_fields(lf_file* f, uint64_t begin, uint64_t end, lf_byte_range fields[5]);

#ifdef __cplusplus
}
#endif

#endif
