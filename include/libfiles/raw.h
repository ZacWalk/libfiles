// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Camera raw files, through LibRaw and Adobe's DNG SDK: the image a raw file holds - its largest embedded
// preview a decoder can read, or its raw data developed - and what a scan reads of it without developing it: its
// metadata, an inspector's listing and a thumbnail. A raw format has no signature to dispatch on - a caller knows one
// by its name - so these take the file as a dd_file_reader and the name it is known by, which LibRaw uses to find a
// companion file a few formats keep beside the raw one. libfiles never opens a path itself.
//
// Decoded pixels go to the sink's memory; a JPEG preview or thumbnail, as the file holds it, to a dd_file_writer or
// into the scan's packed result. LibRaw and the DNG SDK are C++, reached through a fenced adapter that catches
// everything they throw; they allocate their own working memory, which is theirs to give back before the call returns.

#ifndef LF_RAW_H
#define LF_RAW_H

#include "dd.h"
#include "libfiles/decode.h"
#include "libfiles/types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* What a raw load found: written whatever the status, into memory the caller holds. */
typedef struct lf_raw_load_outcome
{
	/* What went to the sink: a bitmap preview, or the developed image. */
	lf_decode_outcome decoded;
	/* The JPEG preview's length, as the file holds it, written to the preview writer; 0 when the image went to the
	   sink. */
	uint64_t jpeg_bytes;
	/* The turn to show the image with: the preview's own, or the raw data's where they disagree in shape. */
	dd_orientation orientation;
	/* The embedded preview rather than the raw data developed. */
	bool preview;
} lf_raw_load_outcome;

/* The image a raw file holds. With prefer_preview, its largest embedded preview a decoder can read - a bitmap written
   to the sink, or a JPEG written as it is to preview, for the caller to decode and turn by out->orientation; otherwise,
   or without one, its raw data developed with the camera's white balance and LibRaw's auto-brightness, left unturned,
   into the sink. The sink is asked to accept the raw data's declared size before LibRaw develops it, and refusing it
   refuses the image. sink may be null when the caller wants only the preview's JPEG, and preview may be null when it
   wants only pixels. DD_OK when the image was found; DD_REFUSED, DD_CANCELLED, DD_TOO_SMALL as lf_decode's;
   DD_UNSUPPORTED without LibRaw, or for a file LibRaw does not read; DD_MALFORMED or DD_TRUNCATED for one it cannot;
   DD_NO_MEMORY where LibRaw could not get memory; DD_IO where the file fails, and the writer's failure where it does.
   DD_INVALID_ARGUMENT with neither a sink nor a preview writer. Working memory comes from scratch, or an arena over
   alloc when scratch is null: LibRaw's processor itself - some hundreds of KiB - is made there, and the DNG SDK's host,
   and the development's tone table. */
dd_status lf_load_raw(const dd_file_reader* file, dd_string name, bool prefer_preview, bool allow_16bit,
                      const dd_allocator* alloc, dd_arena* scratch, const lf_image_sink* sink,
                      const dd_file_writer* preview, lf_raw_load_outcome* out, dd_error* error);

/* The orientation to show a raw file's preview with: its own, unless the raw image is not square and the preview,
   turned by its own, is not the raw image's shape turned by the raw data's, when the raw data's applies. Shapes are
   width to height in tenths, and a preview of no size has none. */
dd_orientation lf_raw_preview_orientation(uint32_t preview_width, uint32_t preview_height,
                                          dd_orientation preview_orientation, uint32_t image_width,
                                          uint32_t image_height, dd_orientation image_orientation);

enum
{
	LF_RAW_SCAN_RESULT_MAGIC = 0x4C465253, /* 'LFRS' */
	LF_RAW_SCAN_RESULT_VERSION = 3
};

/* What a raw file holds besides its image, with LibRaw's parse alone: nothing is developed. Its largest thumbnail is a
   JPEG's bytes in thumbnail_jpeg, or a bitmap written to the thumbnail sink. A packed result: 200 bytes of record, its
   text and bytes after it. */
typedef struct lf_raw_scan_result
{
	dd_block block;
	lf_gps_position gps; /* where it was taken: both coordinates in range, and not exactly 0, 0; when has_gps */
	/* When the picture was taken, as the file's own EXIF states it: DateTimeOriginal, else DateTimeDigitized, with the
	   fraction of the second of its SubSecTime tag and the zone of its OffsetTime tag where the file has them - read by
	   the rules a photo's EXIF is read by, and in no zone the file does not state. When has_created. */
	lf_date created;
	dd_ref xmp;            /* the XMP packet the file holds */
	dd_ref thumbnail_jpeg; /* a JPEG thumbnail's bytes, read only when the raw image has a size */
	dd_ref pixel_format;   /* LibRaw's colour description, "RGBG" for a Bayer sensor */
	dd_ref camera_make;
	dd_ref camera_model;
	dd_ref comment;
	dd_ref artist;
	dd_span listing; /* LF_SCAN_INTENT_INSPECT only: an array of lf_structure_row, what LibRaw parsed, by section */
	float exposure_time;
	float f_number;
	float focal_length;
	uint32_t width;
	uint32_t height;
	uint32_t orientation; /* LibRaw's flip, as a dd_orientation's number */
	uint32_t success;     /* LibRaw read the file and sized its image */
	uint32_t has_created;
	uint32_t has_gps;
	int32_t iso_speed;
	uint32_t image_width;
	uint32_t image_height;
	uint32_t image_orientation;
	uint32_t thumbnail_written; /* the bitmap thumbnail went to the sink: thumbnail_width by thumbnail_height */
	uint32_t thumbnail_width;
	uint32_t thumbnail_height;
} lf_raw_scan_result;

/* What LibRaw parsed of a raw file, packed into pack - the caller's buffer, or its allocator - with *out set to it,
   freed with dd_block_free when pack's allocated says so; DD_TOO_SMALL, with pack's needed set, when the buffer is too
   small and pack has no allocator. A file LibRaw cannot read is a result whose success is 0, not a failure.
   thumbnail_sink, which may be null, takes a bitmap thumbnail. Working memory comes from scratch, or an arena over
   alloc when scratch is null. DD_UNSUPPORTED without LibRaw. */
dd_status lf_scan_raw(const dd_file_reader* file, dd_string name, lf_scan_intent intent, const dd_allocator* alloc,
                      dd_arena* scratch, const lf_image_sink* thumbnail_sink, dd_pack* pack,
                      const lf_raw_scan_result** out, dd_error* error);

static inline lf_structure_row_list lf_raw_scan_listing(const lf_raw_scan_result* scan)
{
	return lf_block_structure_rows(&scan->block, scan->listing);
}

#ifdef __cplusplus
}
#endif

#endif
