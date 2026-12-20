// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What a file is. One table of every format libfiles knows - its family, name, MIME type and extensions, and
// what libfiles can do with it in this build - and the one identification that lf_scan, lf_scan_media, lf_read_packet
// and lf_plan_update dispatch through, so a scan, a packet read and an update never disagree about what a file is. The
// per-area enums - lf_image_format, lf_media_format and lf_file_format - are defined here too, each a view of the
// table.

#ifndef LF_IDENTIFY_H
#define LF_IDENTIFY_H

#include "libfiles/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Every format libfiles reads, writes or decodes, by what its bytes say it is. */
typedef enum lf_file_type
{
	LF_FILE_TYPE_UNKNOWN,
	/* Still images. */
	LF_FILE_TYPE_JPEG,
	LF_FILE_TYPE_PNG,
	LF_FILE_TYPE_WEBP,
	LF_FILE_TYPE_GIF,
	LF_FILE_TYPE_PSD,
	LF_FILE_TYPE_BMP,
	LF_FILE_TYPE_TIFF,
	/* HEIC, AVIF and the other ISO base media still images. */
	LF_FILE_TYPE_HEIF,
	LF_FILE_TYPE_JXL,
	LF_FILE_TYPE_PCX,
	LF_FILE_TYPE_WPG,
	/* Audio and video. ISO base media and QuickTime: MP4, MOV, M4A, M4V, 3GP and 3G2. */
	LF_FILE_TYPE_MP4,
	/* Matroska and WebM. */
	LF_FILE_TYPE_MATROSKA,
	LF_FILE_TYPE_AVI,
	/* RIFF WAVE, and RF64 and BW64 for files past 4 GiB. */
	LF_FILE_TYPE_WAV,
	/* AIFF and AIFF-C. */
	LF_FILE_TYPE_AIFF,
	/* Advanced Systems Format: WMV, WMA and ASF. */
	LF_FILE_TYPE_ASF,
	/* MPEG audio - MP3, MP2 and MP1 - with its ID3v2, ID3v1 and APE tags. */
	LF_FILE_TYPE_MPEG_AUDIO,
	LF_FILE_TYPE_FLAC,
	/* Ogg: Vorbis, Opus, Speex, FLAC and Theora. */
	LF_FILE_TYPE_OGG,
	LF_FILE_TYPE_FLV,
	/* MPEG transport streams: TS, and the 192-byte packets of M2TS and MTS. */
	LF_FILE_TYPE_MPEG_TS,
	/* MPEG program streams: MPG, VOB, MOD and TOD. */
	LF_FILE_TYPE_MPEG_PS,
} lf_file_type;

typedef enum lf_file_family
{
	LF_FILE_FAMILY_UNKNOWN,
	/* A picture: lf_scan and the decoders read it. */
	LF_FILE_FAMILY_IMAGE,
	/* Audio or video: lf_scan_media reads it. */
	LF_FILE_FAMILY_MEDIA,
} lf_file_family;

/* What libfiles can do with a format, in this build: lf_capability_flag bits, combined with |. */
typedef uint32_t lf_capability;

typedef enum lf_capability_flag
{
	LF_CAPABILITY_NONE = 0,
	/* lf_scan: a still image's size, pixel format and metadata. */
	LF_CAPABILITY_SCAN = 1u << 0,
	/* lf_scan_media: streams, duration, tags and the XMP packet of audio and video. */
	LF_CAPABILITY_SCAN_MEDIA = 1u << 1,
	/* lf_decode: the image into the caller's memory. */
	LF_CAPABILITY_DECODE = 1u << 2,
	/* lf_decode_document: native storage, palettes, frames and pages. */
	LF_CAPABILITY_DECODE_DOCUMENT = 1u << 3,
	/* lf_read_packet: the XMP packet, found where scan and plan_update find it. */
	LF_CAPABILITY_READ_PACKET = 1u << 4,
	/* lf_plan_update: metadata written back into the file. */
	LF_CAPABILITY_UPDATE = 1u << 5
} lf_capability_flag;

/* The requested output, not the family a scanner recognised. AVIF and HEIC share an input family. */
typedef enum lf_encode_format
{
	LF_ENCODE_FORMAT_UNKNOWN,
	LF_ENCODE_FORMAT_BMP,
	LF_ENCODE_FORMAT_GIF,
	LF_ENCODE_FORMAT_JPEG,
	LF_ENCODE_FORMAT_PNG,
	LF_ENCODE_FORMAT_TIFF,
	LF_ENCODE_FORMAT_WEBP,
	LF_ENCODE_FORMAT_JXL,
	LF_ENCODE_FORMAT_AVIF,
	LF_ENCODE_FORMAT_HEIC,
} lf_encode_format;

/* The still image formats lf_scan, lf_decode and lf_decode_document name. */
typedef enum lf_image_format
{
	LF_IMAGE_FORMAT_UNKNOWN,
	LF_IMAGE_FORMAT_JPEG,
	LF_IMAGE_FORMAT_PNG,
	LF_IMAGE_FORMAT_WEBP,
	LF_IMAGE_FORMAT_GIF,
	LF_IMAGE_FORMAT_PSD,
	LF_IMAGE_FORMAT_BMP,
	LF_IMAGE_FORMAT_TIFF,
	LF_IMAGE_FORMAT_HEIF,
	LF_IMAGE_FORMAT_JXL,
	LF_IMAGE_FORMAT_PCX,
	LF_IMAGE_FORMAT_WPG,
} lf_image_format;

/* The containers lf_scan_media names. */
typedef enum lf_media_format
{
	LF_MEDIA_FORMAT_UNKNOWN,
	/* ISO base media and QuickTime: MP4, MOV, M4A, M4V, 3GP and 3G2. */
	LF_MEDIA_FORMAT_MP4,
	/* Matroska and WebM. */
	LF_MEDIA_FORMAT_MATROSKA,
	LF_MEDIA_FORMAT_AVI,
	/* RIFF WAVE, and RF64 and BW64 for files past 4 GiB. */
	LF_MEDIA_FORMAT_WAV,
	/* AIFF and AIFF-C. */
	LF_MEDIA_FORMAT_AIFF,
	/* Advanced Systems Format: WMV, WMA and ASF. */
	LF_MEDIA_FORMAT_ASF,
	/* MPEG audio - MP3, MP2 and MP1 - with its ID3v2, ID3v1 and APE tags. */
	LF_MEDIA_FORMAT_MPEG_AUDIO,
	LF_MEDIA_FORMAT_FLAC,
	/* Ogg: Vorbis, Opus, Speex, FLAC and Theora. */
	LF_MEDIA_FORMAT_OGG,
	LF_MEDIA_FORMAT_FLV,
	/* MPEG transport streams: TS, and the 192-byte packets of M2TS and MTS. */
	LF_MEDIA_FORMAT_MPEG_TS,
	/* MPEG program streams: MPG, VOB, MOD and TOD. */
	LF_MEDIA_FORMAT_MPEG_PS,
} lf_media_format;

/* The formats lf_plan_update writes, as its writers group them. */
typedef enum lf_file_format
{
	LF_FILE_FORMAT_UNKNOWN,
	LF_FILE_FORMAT_JPEG,
	LF_FILE_FORMAT_PNG,
	LF_FILE_FORMAT_GIF,
	LF_FILE_FORMAT_WEBP,
	LF_FILE_FORMAT_TIFF,
	LF_FILE_FORMAT_PSD,
	LF_FILE_FORMAT_JXL,
	/* HEIF: HEIC, AVIF and the other ISO base media still images. */
	LF_FILE_FORMAT_HEIF,
	/* ISO base media - MP4, M4A, M4V, 3GP - and QuickTime. */
	LF_FILE_FORMAT_MP4,
	/* ASF: WMV, WMA and ASF. */
	LF_FILE_FORMAT_ASF,
	/* RIFF: WAV and AVI. */
	LF_FILE_FORMAT_RIFF,
	/* MPEG audio, MP3 and MP2, with or without an ID3v2 tag. */
	LF_FILE_FORMAT_MP3,
	LF_FILE_FORMAT_FLV,
} lf_file_format;

/* One row of the format table. The table is static: its strings and lists live as long as the program. */
typedef struct lf_file_type_info
{
	lf_file_type type;
	lf_file_family family;
	/* For a person: "JPEG", "MP4 and QuickTime". */
	dd_string name;
	/* The registered type, "image/jpeg", or the one in common use where none is registered. */
	dd_string mime_type;
	/* Lower case, with the dot - ".jpg", ".jpeg" - the usual one first. Empty for unknown. */
	dd_view_string extensions;
	/* The format as each area's enum names it; unknown where that area does not read it. */
	lf_image_format image;
	lf_media_format media;
	lf_file_format update_format;
	lf_capability capabilities;
} lf_file_type_info;

/* A list of rows of the table, in lf_file_type order. */
typedef struct lf_file_type_info_list
{
	const lf_file_type_info* p;
	size_t len;
} lf_file_type_info_list;

/* True when the row can do all of `what`: its capabilities hold every flag of it, and it names at least one. */
bool lf_file_type_info_can(const lf_file_type_info* info, lf_capability what);

/* Every format libfiles knows, in lf_file_type order, unknown excluded. */
lf_file_type_info_list lf_file_types(void);

/* The table's row for a type; unknown's for unknown. */
const lf_file_type_info* lf_file_type_info_of(lf_file_type type);

/* The type an extension names, with or without its dot, whatever its case; unknown for one no format claims. For a
   caller that has a name but no bytes - a file's bytes say what it is. */
lf_file_type lf_file_type_from_extension(dd_string extension);

/* The bytes identify needs to tell every format apart: an MPEG transport stream is known only by its sync bytes, 188,
   192 or 204 bytes apart - three from its first packet, or four from anywhere in it where a capture began mid-packet.
   Sixteen tell every other format. */
enum
{
	LF_IDENTIFY_BYTES = 816
};

/* What a file's first bytes say it is. Signatures that cannot be mistaken come first, then audio and video, then BMP's
   two bytes, WordPerfect graphics and PCX. A leading ID3v2 tag reads as MPEG audio: lf_identify_file looks past it. */
lf_file_type lf_identify(dd_view_u8 head);

/* What a file is, from its first LF_IDENTIFY_BYTES and, after a leading ID3v2 tag, what follows it: a FLAC stream that
   some taggers put behind one is FLAC. Never fails for a malformed file; unknown when the file cannot be read. Reads
   into memory of its own on the stack: it takes no scratch. */
lf_file_type lf_identify_file(const dd_file_reader* file);

/* What this build does with a format: its row's capabilities in lf_file_types(), which the codecs the build holds
   decide - as version.h's LF_HAS_* say at compile time. None for unknown. */
lf_capability lf_supports_file_type(lf_file_type type);
lf_capability lf_supports_image_format(lf_image_format format);

/* True when this build does all of `what` with the format: lf_supports_image_format_capability(LF_IMAGE_FORMAT_HEIF,
   LF_CAPABILITY_DECODE) where it holds libheif. */
bool lf_supports_file_type_capability(lf_file_type type, lf_capability what);
bool lf_supports_image_format_capability(lf_image_format format, lf_capability what);

/* Whether this build has an encoder for the requested output (see encode.h). */
bool lf_supports_encode_format(lf_encode_format output);

#ifdef __cplusplus
}
#endif

#endif
