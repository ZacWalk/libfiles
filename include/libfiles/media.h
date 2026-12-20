// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Reading what an audio or video file says about itself without decoding it: its container, its streams and
// what each carries, how long it plays, the tags an organizer files it by, its XMP packet and where its cover art lies.
// This is the indexing path for media, so a scan reads headers and indexes - never media it does not need - and locates
// cover art rather than reading it.
//
// A media scan is ONE block, lf_media_scan_result, packed through the caller's dd_pack. What a caller needs of a
// recording at once - its duration, its first streams' facts, its tags' title, artist and album - lf_scan puts in its
// fixed record.

#ifndef LF_MEDIA_H
#define LF_MEDIA_H

#include "libfiles/base.h"
#include "libfiles/identify.h"
#include "libfiles/properties.h"
#include "libfiles/result.h"
#include "libfiles/scan.h"
#include "libfiles/types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The bytes lf_detect_media_format needs to tell every format apart: a transport stream is known only by its sync
   bytes, 188, 192 or 204 bytes apart, from anywhere in its first packet. */
enum
{
	LF_MEDIA_DETECT_BYTES = LF_IDENTIFY_BYTES
};

/* Names a media container from a file's first bytes. Sixteen tell every format but MPEG-TS, which needs
   LF_MEDIA_DETECT_BYTES. MPEG audio without a leading tag is known by a frame header, which lf_scan_media checks
   against the frame that follows it. */
lf_media_format lf_detect_media_format(dd_view_u8 head);

typedef enum lf_media_stream_kind
{
	LF_MEDIA_STREAM_KIND_VIDEO = 0,
	LF_MEDIA_STREAM_KIND_AUDIO = 1,
	LF_MEDIA_STREAM_KIND_SUBTITLE = 2,
	/* Timecode, chapters, GPS tracks and other timed data. */
	LF_MEDIA_STREAM_KIND_DATA = 3
} lf_media_stream_kind;

/* A video stream's format. Block record. */
typedef struct lf_video_format
{
	double frame_rate; /* frames a second, averaged where the container times every frame; zero when unknown */
	/* The picture as decoded and before it is turned: the codec header's size, cropped, where the scan read one, else
	   the container's. */
	uint32_t width;
	uint32_t height;
	/* The shape of a pixel, width to height. Zero when the file does not say, which means square. */
	uint32_t pixel_aspect_width;
	uint32_t pixel_aspect_height;
	/* The clockwise turn a player applies, from the container: 0, 90, 180 or 270; and whether the picture is mirrored
	   before it is turned. */
	int32_t rotation;
	uint32_t mirrored;
	uint32_t chroma;    /* an lf_chroma_format */
	uint32_t bit_depth; /* bits a sample, zero when unknown */
	uint32_t alpha;
	uint32_t interlaced;
	uint32_t full_range;
	/* ITU-T H.273 code points; 2, unspecified, when the stream states none. */
	uint32_t color_primaries;
	uint32_t transfer;
	uint32_t matrix;
	dd_ref profile; /* the profile as the codec's specification names it: "High", "Main 10", "Profile 0" */
} lf_video_format;

/* The chroma, depth and alpha as a still image's picture format states them. */
static inline lf_picture_format lf_video_format_picture(const lf_video_format* format)
{
	lf_picture_format picture;
	picture.chroma = format->chroma;
	picture.bit_depth = format->bit_depth;
	picture.alpha = format->alpha;
	picture.palette = 0;
	return picture;
}

/* The chroma as libfiles names a still image's, followed by the bit depth when it is more than 8: "yuv420 10bit".
   Writes into out when out holds it (LF_PICTURE_NAME_MAX bytes always do), and returns its length. */
static inline size_t lf_video_format_pixel_format(const lf_video_format* format, dd_slice_u8 out)
{
	lf_picture_format picture;
	picture.chroma = format->chroma;
	picture.bit_depth = format->bit_depth;
	picture.alpha = format->alpha;
	picture.palette = 0;
	return lf_picture_format_name(&picture, out);
}

/* The turn and mirror as the EXIF orientation a still image states, 1 to 8. */
static inline dd_orientation lf_video_format_orientation(const lf_video_format* format)
{
	return lf_orientation_from_turn(format->rotation, format->mirrored != 0);
}

/* "PQ" or "HLG" when the stream is tagged with an HDR transfer, else empty. Static text. */
dd_string lf_video_format_hdr_transfer(const lf_video_format* format);

/* An audio stream's format. Block record. */
typedef struct lf_audio_format
{
	uint32_t sample_rate;
	uint32_t channels;
	/* The samples as coded, for PCM and lossless codecs: bits each, and whether floating point. Zero for a lossy
	   codec. */
	uint32_t bits_per_sample;
	uint32_t float_samples;
	/* The profile, where the codec has one worth naming: "LC", "HE-AAC", "HE-AACv2". */
	dd_ref profile;
} lf_audio_format;

/* A tag as the file stores it, its value as text. Block record. */
typedef struct lf_media_tag
{
	/* The container's own name: "©nam", "TIT2", "INAM", "WM/AlbumTitle", "TITLE". */
	dd_ref key;
	/* UTF-8. A number is written in decimal; a binary value is described rather than reproduced. */
	dd_ref value;
	/* ISO 639-2, where the tag names a language. */
	dd_ref language;
} lf_media_tag;

typedef struct lf_media_tag_list
{
	const lf_media_tag* p;
	size_t len;
} lf_media_tag_list;

static inline lf_media_tag_list lf_block_media_tags(const dd_block* b, dd_span s)
{
	lf_media_tag_list list;
	size_t count = 0;
	list.p = (const lf_media_tag*)dd_block_array(b, s, sizeof(lf_media_tag), 4, &count);
	list.len = count;
	return list;
}

/* One stream of a recording. Block record. */
typedef struct lf_media_stream
{
	uint64_t id; /* the container's own number for the stream - an MP4 track ID, a Matroska track number, an AVI or ASF
	                stream number, an MPEG-TS PID, an MPEG-PS stream id - by which a player finds it */
	double duration;   /* seconds, zero when unknown */
	uint64_t bit_rate; /* bits a second as the container states it, zero when it does not */
	uint32_t kind;     /* an lf_media_stream_kind */
	uint32_t is_default;
	uint32_t commentary;
	uint32_t audio_description;
	dd_ref codec;     /* "h264", "hevc", "av1", "aac", "mp3", "pcm"...; empty when libfiles does not know the codec */
	dd_ref codec_tag; /* the codec as the container identifies it: "avc1", "XVID", "V_MPEG4/ISO/AVC", "0x0161" */
	dd_ref language;  /* ISO 639-2, or a BCP 47 tag where the container keeps one */
	dd_ref title;
	lf_video_format video; /* both are filled; the kind says which one means something */
	lf_audio_format audio;
	dd_span tags; /* an array of lf_media_tag */
} lf_media_stream;

typedef struct lf_media_stream_list
{
	const lf_media_stream* p;
	size_t len;
} lf_media_stream_list;

static inline lf_media_stream_list lf_block_media_streams(const dd_block* b, dd_span s)
{
	lf_media_stream_list list;
	size_t count = 0;
	list.p = (const lf_media_stream*)dd_block_array(b, s, sizeof(lf_media_stream), 8, &count);
	list.len = count;
	return list;
}

enum
{
	LF_MEDIA_SCAN_RESULT_MAGIC = 0x4C464D53, /* 'LFMS' */
	LF_MEDIA_SCAN_RESULT_VERSION = 2
};

/* What a media scan reports, in one block. */
typedef struct lf_media_scan_result
{
	dd_block block;
	/* Numbers first, largest. */
	double duration; /* seconds: the container's figure, else the longest stream's; zero when unknown */
	uint64_t
		bit_rate; /* bits a second over the whole file: its size over its duration; zero when the duration is unknown */
	lf_properties_data properties; /* what an organizer files the recording by, as the container's own tags give it */
	dd_ref brand;          /* the variant the container names: "isom", "qt  ", "M4A ", "webm", "MPEG-1 Layer 3" */
	dd_span streams;       /* an array of lf_media_stream */
	dd_span tags;          /* the container's own tags, an array of lf_media_tag in file order */
	dd_ref xmp;            /* the XMP packet, found where lf_read_packet finds it */
	dd_span pictures;      /* an array of lf_embedded_image: cover art and the other pictures the tags hold */
	dd_span structure;     /* inspect intent only: an array of lf_structure_row */
	lf_error_record error; /* why the scan stopped, when the file was malformed or unreadable */
	uint32_t format;       /* an lf_media_format: what the signature says, whether or not the rest could be read */
	uint32_t success;
	/* 1 when every audio and video stream is fully described - its codec known, a video stream's size, an audio
	   stream's rate and channels - and so is the duration. */
	uint32_t complete;
	uint32_t pad[2];
} lf_media_scan_result;

/* The streams, tags, pictures and structure of a media scan, as typed lists. */
static inline lf_media_stream_list lf_media_scan_streams(const lf_media_scan_result* scan)
{
	return lf_block_media_streams(&scan->block, scan->streams);
}

static inline lf_media_tag_list lf_media_scan_tags(const lf_media_scan_result* scan)
{
	return lf_block_media_tags(&scan->block, scan->tags);
}

static inline lf_embedded_image_list lf_media_scan_pictures(const lf_media_scan_result* scan)
{
	return lf_block_embedded_images(&scan->block, scan->pictures);
}

static inline lf_structure_row_list lf_media_scan_structure(const lf_media_scan_result* scan)
{
	return lf_block_structure_rows(&scan->block, scan->structure);
}

/* Scans an audio or video file. Never fails for a malformed file: the result's error says what went wrong. A file
   shorter than sixteen bytes is not scanned. The file is identified as lf_identify_file identifies it, and read within
   the options' limits, as lf_scan takes them. The block is packed into *out through pack: in its buffer when it fits,
   else from its allocator, freed with dd_block_free(&(*out)->block, pack->alloc) when pack->allocated says so;
   DD_TOO_SMALL with pack->needed for a buffer too small and no allocator. scratch must not be null; options and error
   may be. */
dd_status lf_scan_media(const dd_file_reader* file, const lf_scan_options* options, dd_arena* scratch, dd_pack* pack,
                        const lf_media_scan_result** out, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
