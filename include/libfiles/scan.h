// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Reading what a file says about itself without decoding it, sized so it can be known before the call. A scan
// fills a fixed record of what a caller needs at once - format, dimensions, orientation, flags, dates, rating, short
// camera, lens and title text cut to fit, and for audio and video the duration and the first streams' facts - and
// locates, rather than copies, the parts the caller may not want: EXIF, XMP, IPTC, the ICC profile, Photoshop
// resources, the thumbnails and a recording's cover art. A part stored as
// one run of the file's bytes is read by its locator into the caller's buffer, which the locator sizes; a part the file
// compresses without saying how large it comes to, splits over more runs than a locator holds, or that the scan
// derives, is read packed, with everything else the scan says, by lf_scan_pack. A folder's files scan into the caller's
// array of records: one allocation for the folder, or none in a buffer the caller keeps.
//
// This is the indexing path, so a scan reads only the structure it needs and the metadata the record states, never
// image data. The record holds no pointer, so it can be copied, kept and written to a cache as it is.

#ifndef LF_SCAN_H
#define LF_SCAN_H

#include "libfiles/base.h"
#include "libfiles/exif.h"
#include "libfiles/identify.h"
#include "libfiles/result.h"
#include "libfiles/types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Formats ---------------------------------------------------------------------------------------------------- */

/* Names a still image format from a file's first bytes. Sixteen are enough for every format; fewer are accepted and
   match less. PCX and WPG, which carry no reliable signature here, are named only by lf_identify. */
lf_image_format lf_detect_image_format(dd_view_u8 head);

/* True for the still formats lf_scan reads: all but PCX and WPG, which only lf_decode_document reads. */
bool lf_can_scan(lf_image_format format);

/* A WebP's header, read alone. */
typedef struct lf_webp_header
{
	int32_t width;
	int32_t height;
	bool has_alpha;
	bool has_animation;
	/* 0 mixed or unknown, 1 lossy, 2 lossless, as the WebP bitstream numbers them. */
	int32_t format;
} lf_webp_header;

/* Reads only the header; image data may be absent. False means an invalid or incomplete header, or a reader that
   failed. */
bool lf_probe_webp_header(const dd_file_reader* file, lf_webp_header* out);

/* ---- Options ---------------------------------------------------------------------------------------------------- */

/* What a scan takes. A zeroed struct is the default: index intent, and lf_scan_limits_default's limit for each zero
   size. */
typedef struct lf_scan_options
{
	lf_scan_intent intent;
	lf_scan_limits limits;
} lf_scan_options;

/* ---- Locators --------------------------------------------------------------------------------------------------- */

/* The parts a scan locates. */
typedef enum lf_part
{
	/* A TIFF stream, from its byte-order mark: a JPEG's APP1 after its signature, a PNG's eXIf, a WebP's EXIF chunk, a
	   HEIF's Exif item after its offset, a JPEG XL's Exif box. */
	LF_PART_EXIF = 0,
	/* The XMP packet. */
	LF_PART_XMP = 1,
	/* IPTC-IIM records. */
	LF_PART_IPTC = 2,
	/* The ICC colour profile. */
	LF_PART_ICC = 3,
	/* Photoshop image resources other than those read apart - IPTC, XMP, EXIF, ICC - and the IPTC digest, as '8BIM'
	   blocks. */
	LF_PART_PHOTOSHOP = 4,
	/* The JPEG thumbnail EXIF's IFD1 points to. */
	LF_PART_EXIF_THUMBNAIL = 5,
	/* A TIFF file's own IFD1 thumbnail. */
	LF_PART_TIFF_THUMBNAIL = 6,
	/* A JFIF extension's JPEG thumbnail. */
	LF_PART_JFIF_THUMBNAIL = 7,
	/* A recording's cover art: the front cover its tags hold, else the first picture that can be cover art - not a file
	   icon (ID3's picture types 1 and 2) nor the bright coloured fish (17). Its MIME type is lf_scan_media's. */
	LF_PART_COVER_ART = 8
} lf_part;

enum
{
	LF_PART_COUNT = 9
};

/* How a part lies in the file. */
typedef enum lf_part_encoding
{
	/* The file holds no such part. */
	LF_PART_NONE = 0,
	/* One run of the file's bytes, as they are: lf_read_part reads it. */
	LF_PART_STORED = 1,
	/* A zlib stream - a PNG's compressed text and profile - which the file does not say the size of: lf_scan_pack gives
	   it. */
	LF_PART_DEFLATE = 2,
	/* A JPEG XL 'brob' box, Brotli-compressed: lf_scan_pack gives it. */
	LF_PART_BROTLI = 3,
	/* Split over more runs than a locator holds - a JPEG's ICC and extended-XMP chunks, a HEIF item's extents,
	   Photoshop resources spread over APP13 segments: lf_scan_pack gives it. The locator holds the first run. */
	LF_PART_PIECES = 4,
	/* Made by the scan from what the file holds - Photoshop resources less those read apart, a thumbnail inside a part
	   that is not stored as it is: lf_scan_pack gives it. The locator holds the run it was made from, where there is
	   one. */
	LF_PART_DERIVED = 5
} lf_part_encoding;

/* Where a part is. Block record: thirty-two bytes. */
typedef struct lf_locator
{
	uint64_t offset; /* where its stored bytes begin in the file: its first run's, for pieces */
	uint64_t stored; /* how many bytes the file stores there */
	uint64_t
		expanded; /* how many bytes the part comes to: stored, for a stored part; else what the scan measured, or 0 */
	uint32_t encoding; /* an lf_part_encoding */
	uint32_t pieces;   /* the runs it is split over: 1, or more for LF_PART_PIECES */
} lf_locator;

/* Whether the file holds the part, and whether lf_read_part reads it. */
static inline bool lf_locator_present(const lf_locator* part)
{
	return part->encoding != (uint32_t)LF_PART_NONE;
}

static inline bool lf_locator_stored(const lf_locator* part)
{
	return part->encoding == (uint32_t)LF_PART_STORED;
}

/* ---- The record ------------------------------------------------------------------------------------------------- */

/* Text a record holds in place: UTF-8, ended by a zero byte within its sixty-four, so at most sixty-three bytes of it.
   Text the file holds longer is cut at a character's boundary, and the record's cut flags say which. */
typedef struct lf_short_text
{
	uint8_t bytes[64];
} lf_short_text;

/* The text, up to its zero byte. Valid as long as the record is. */
static inline dd_string lf_short_text_string(const lf_short_text* text)
{
	size_t len = 0;
	while (len < sizeof text->bytes - 1 && text->bytes[len] != 0)
	{
		++len;
	}
	return dd_string_make(text->bytes, len);
}

/* What a record says beside its numbers: bits of its flags. */
typedef enum lf_scan_flag
{
	/* A still's header was read; audio and video's container was. */
	LF_SCAN_SUCCESS = 1 << 0,
	/* orientation holds the orientation the file states. */
	LF_SCAN_HAS_ORIENTATION = 1 << 1,
	/* The container turns the image itself - a HEIF item's rotation or mirror, which its decoder applies: width and
	   height are those of the turned image. */
	LF_SCAN_CONTAINER_TRANSFORM = 1 << 2,
	/* The first frame of an animation. */
	LF_SCAN_ANIMATED = 1 << 3,
	/* The picture's colour description names PQ or HLG. */
	LF_SCAN_HDR = 1 << 4,
	/* The photo carries a gain map. */
	LF_SCAN_GAIN_MAP = 1 << 5,
	/* location, altitude and rating hold what the file states. */
	LF_SCAN_HAS_LOCATION = 1 << 6,
	LF_SCAN_HAS_ALTITUDE = 1 << 7,
	LF_SCAN_HAS_RATING = 1 << 8,
	/* A TIFF file keeps its EXIF in its own directories, which lf_scan_pack gives as tiff_metadata. */
	LF_SCAN_TIFF_METADATA = 1 << 9,
	/* Audio and video: every audio and video stream is fully described - its codec known, a video stream's size, an
	   audio stream's rate and channels - and so is the duration. */
	LF_SCAN_COMPLETE = 1 << 10,
	/* Audio and video: the recording holds a video stream, an audio stream. */
	LF_SCAN_HAS_VIDEO = 1 << 11,
	LF_SCAN_HAS_AUDIO = 1 << 12
} lf_scan_flag;

/* Which of a record's texts were cut to fit: bits of its cut. */
typedef enum lf_scan_cut
{
	LF_SCAN_CUT_PIXEL_FORMAT = 1 << 0,
	LF_SCAN_CUT_CAMERA_MAKE = 1 << 1,
	LF_SCAN_CUT_CAMERA_MODEL = 1 << 2,
	LF_SCAN_CUT_LENS = 1 << 3,
	LF_SCAN_CUT_TITLE = 1 << 4,
	LF_SCAN_CUT_ARTIST = 1 << 5,
	LF_SCAN_CUT_ALBUM = 1 << 6,
	LF_SCAN_CUT_BRAND = 1 << 7,
	LF_SCAN_CUT_VIDEO_CODEC = 1 << 8,
	LF_SCAN_CUT_AUDIO_CODEC = 1 << 9,
	LF_SCAN_CUT_ERROR = 1 << 10
} lf_scan_cut;

/* What a scan says of one file. A scan reports a file whole or not at all: where it was malformed or could not be read,
   its status and error say why, and nothing but type, image_format, media_format, file_size, its success flag and those
   is set. The dates, rating, location, exposure and texts are the file's EXIF, IPTC and XMP - or a recording's tags and
   XMP - reconciled by the one rule lf_read_properties follows, so they agree with its properties. Block record:
   fixed-width numbers and text, no pointer, its enumerations uint32_t and its flags bits. */
typedef struct lf_scan_record
{
	/* Numbers first, largest. */
	uint64_t file_size; /* the file's length when it was scanned */
	double
		duration; /* audio and video: seconds, the container's figure, else the longest stream's; zero when unknown */
	uint64_t bit_rate; /* audio and video: bits a second over the whole file; zero when the duration is unknown */
	double frame_rate; /* the first video stream's frames a second; zero when unknown */
	lf_gps_position location; /* where it was taken, when LF_SCAN_HAS_LOCATION */
	double altitude;          /* metres above sea level, negative below it, when LF_SCAN_HAS_ALTITUDE */
	double f_number;          /* the exposure as the camera recorded it; zero when unknown */
	double exposure_time;     /* seconds */
	double focal_length;      /* millimetres */
	lf_date created;          /* when the picture was taken, as lf_properties_data's created */
	lf_date digitized;
	lf_date modified;
	lf_locator parts[LF_PART_COUNT]; /* indexed by lf_part */
	uint32_t type;                   /* an lf_file_type: what the file's bytes say it is */
	uint32_t image_format;           /* an lf_image_format: a still's; unknown for audio and video */
	uint32_t media_format;           /* an lf_media_format: audio and video's; unknown for a still */
	uint32_t status; /* a dd_status: DD_OK, or why the scan stopped - the file's fault, its end, its reader's failure */
	uint32_t flags;  /* lf_scan_flag bits */
	uint32_t cut;    /* lf_scan_cut bits */
	uint32_t width;  /* a still's; the first video stream's as decoded, before it is turned */
	uint32_t height;
	uint32_t orientation; /* 1 to 8 as EXIF numbers it, when LF_SCAN_HAS_ORIENTATION; a video's turn and mirror */
	int32_t rating;       /* 1 to 5 stars, 0 for none and -1 for rejected, when LF_SCAN_HAS_RATING */
	uint32_t iso_speed;
	uint32_t focal_length_35mm;
	lf_picture_format picture; /* a still's samples, or the first video stream's */
	uint32_t colour_primaries; /* ITU-T H.273 code points of the colour description; 2 when none */
	uint32_t colour_transfer;
	uint32_t streams;     /* audio and video: how many streams, of every kind */
	uint32_t sample_rate; /* the first audio stream's */
	uint32_t channels;
	uint32_t pad;
	lf_short_text pixel_format; /* the pixel format as each format's scanner names it: "yuv420", "rgba", "pal8" */
	lf_short_text camera_make;
	lf_short_text camera_model;
	lf_short_text lens;
	lf_short_text title;
	lf_short_text artist;
	lf_short_text album;
	lf_short_text brand;       /* audio and video: the variant the container names: "isom", "M4A ", "webm" */
	lf_short_text video_codec; /* the first video stream's: "h264", "hevc", "av1" */
	lf_short_text audio_codec; /* the first audio stream's: "aac", "mp3", "flac" */
	lf_short_text error;       /* why the scan stopped, in words; empty when it did not */
} lf_scan_record;

/* The record's flag. */
static inline bool lf_scan_has(const lf_scan_record* record, lf_scan_flag flag)
{
	return (record->flags & (uint32_t)flag) != 0;
}

/* ---- Scanning ---------------------------------------------------------------------------------------------------- */

/* Scans the file into *out. Never fails for what the file holds: a malformed, short or unreadable file is a record
   whose status and error say why, and a file shorter than sixteen bytes is not scanned. The call's own failures are its
   status, with error saying why: scratch refused - DD_NO_MEMORY from a growable arena's allocator, DD_LIMIT from a
   fixed one's budget - or DD_INVALID_ARGUMENT. scratch must not be null; it is restored to its mark before the call
   returns. options may be null, for the defaults; error may be null. *out is written whole on DD_OK, and left as it was
   otherwise. */
dd_status lf_scan(const dd_file_reader* file, const lf_scan_options* options, dd_arena* scratch, lf_scan_record* out,
                  dd_error* error);

/* Reads a stored part from file into out: exactly part->stored bytes, their count in *size. *size is the part's size
   whether or not it fit; DD_TOO_SMALL, writing nothing, when out is shorter. DD_NOT_FOUND for a part the file does not
   hold, DD_UNSUPPORTED for one that is not stored as it is (lf_scan_pack gives it), DD_CHANGED where the file no longer
   holds the run, and DD_IO where its reader fails. size may be null; error may be null. */
dd_status lf_read_part(const dd_file_reader* file, const lf_locator* part, dd_slice_u8 out, size_t* size,
                       dd_error* error);

/* ---- A scan packed ---------------------------------------------------------------------------------------------- */

enum
{
	LF_SCAN_PARTS_MAGIC = 0x4C465350, /* 'LFSP' */
	LF_SCAN_PARTS_VERSION = 1
};

/* Everything a scan says of a file, in one block: its record, every part's bytes - expanded, joined and derived - its
   structure rows when it was made with LF_SCAN_INTENT_INSPECT, a TIFF file's own directories read as EXIF, and why the
   scan stopped in all its words. For a source that cannot be read again, and for the parts lf_read_part does not
   read. */
typedef struct lf_scan_parts
{
	dd_block block;
	lf_scan_record record;
	lf_exif_data tiff_metadata; /* when the record's LF_SCAN_TIFF_METADATA is set; zero otherwise */
	dd_ref parts
		[LF_PART_COUNT]; /* each part's bytes, indexed by lf_part: a thumbnail lies inside the bytes it came from */
	dd_span structure;   /* an array of lf_structure_row, in file order */
	lf_error_record error;
	uint32_t pad;
} lf_scan_parts;

/* The part's bytes; empty when the file holds none. Valid as long as the block is. */
static inline dd_view_u8 lf_scan_parts_bytes(const lf_scan_parts* scan, lf_part part)
{
	return dd_block_bytes(&scan->block, scan->parts[part]);
}

/* The scan's structure rows, in file order; empty unless the scan was made with LF_SCAN_INTENT_INSPECT. */
static inline lf_structure_row_list lf_scan_parts_structure(const lf_scan_parts* scan)
{
	return lf_block_structure_rows(&scan->block, scan->structure);
}

/* Scans the file as lf_scan does, and packs what it says into *out through pack: in pack's buffer when it fits, else
   from its allocator, freed with dd_block_free(&(*out)->block, pack->alloc) when pack->allocated says so. DD_TOO_SMALL,
   with pack->needed set, for a buffer too small and no allocator. Never fails for what the file holds. scratch must not
   be null; options and error may be. */
dd_status lf_scan_pack(const dd_file_reader* file, const lf_scan_options* options, dd_arena* scratch, dd_pack* pack,
                       const lf_scan_parts** out, dd_error* error);

/* ---- A folder at a time ------------------------------------------------------------------------------------------ */

/* The files a folder scan reads, as the caller opens them: libfiles names no path. With a dispatch, open and close are
   called from its workers at once, and must be safe to be. */
typedef struct lf_scan_source
{
	/* Opens file index for reading into *out, which stays valid until close. A status other than DD_OK is that file's
	   record's. */
	dd_status (*open)(void* ctx, size_t index, dd_file_reader* out);
	/* Closes what open opened; called once for each open that succeeded, on the same worker. */
	void (*close)(void* ctx, size_t index, const dd_file_reader* file);
	void* ctx;
} lf_scan_source;

/* The caller's records, one a file. */
typedef struct lf_scan_record_slice
{
	lf_scan_record* p;
	size_t len;
} lf_scan_record_slice;

/* The scratch arenas of a folder scan: one for each of its dispatch's workers. */
typedef struct lf_arena_slice
{
	dd_arena* p;
	size_t len;
} lf_arena_slice;

/* Scans out.len files - file i into out.p[i] - each as lf_scan scans it. With dispatch, files are scanned on its
   workers at once, worker w working in scratch.p[w], so scratch holds at least dd_dispatch_width(dispatch) arenas;
   without, in order on this thread in scratch.p[0]. Progress, which may be null, is reported on this thread between
   batches of files, as files done of out.len; when it asks to stop, the files not yet scanned have the status
   DD_CANCELLED in their records, and so has the call. A file that cannot be opened, or scanned, says why in its record;
   the call's own failures - an arena refused, too few arenas - are its status, with the records of the files they
   stopped holding it too. options and error may be null. */
dd_status lf_scan_folder(const lf_scan_source* source, const lf_scan_options* options, const dd_dispatch* dispatch,
                         const dd_progress* progress, lf_arena_slice scratch, lf_scan_record_slice out,
                         dd_error* error);

/* ---- EXIF summaries and Photoshop resources ---------------------------------------------------------------------- */

/* What a scan takes from an EXIF block: the orientation - the last well-formed one in IFD0, else the last in IFD1,
   which is lf_read_exif's rule too - and the IFD1 thumbnail's place in the block. A plain value: nothing in it is
   allocated. */
typedef struct lf_exif_summary
{
	bool has_orientation;
	uint16_t orientation;
	lf_byte_range thumbnail;
} lf_exif_summary;

lf_exif_summary lf_summarize_exif(dd_view_u8 tiff);

enum
{
	LF_PHOTOSHOP_BLOCKS_MAGIC = 0x4C465053, /* 'LFPS' */
	LF_PHOTOSHOP_BLOCKS_VERSION = 2
};

/* Photoshop image resources split by kind: IPTC (0x0404), XMP (0x0424), EXIF (0x0422) and ICC (0x040F) each from the
   first resource of its kind that holds anything, and the rest, except the IPTC digest (0x0425), in photoshop. */
typedef struct lf_photoshop_blocks
{
	dd_block block;
	dd_ref exif;
	dd_ref xmp;
	dd_ref iptc;
	dd_ref icc;
	dd_ref photoshop;
	uint32_t well_formed; /* 0 when the resources were malformed, keeping what was read before the fault */
	uint32_t pad;
} lf_photoshop_blocks;

/* Splits Photoshop image resources. Each block is capped at 16 MiB, and so is their total. The pad byte after the last
   resource's data may be missing; photoshop keeps that resource padded. has_photoshop_signature is true when the bytes
   begin with "Photoshop 3.0". A malformed resource is well_formed 0, not a failure. The block is packed into *out
   through pack, freed with dd_block_free(&(*out)->block, pack->alloc) when pack->allocated says so. scratch must not be
   null. */
dd_status lf_parse_photoshop_resources(dd_view_u8 resources, bool has_photoshop_signature, dd_arena* scratch,
                                       dd_pack* pack, const lf_photoshop_blocks** out, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
