// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the format scanners share and do not export: the structure-row helpers, the scan's draft and where each
// part lies, each format's scanner, the scan run that lf_scan, lf_scan_pack and lf_read_properties share, and the JPEG
// XL box layout the scanner and writer share. A scanner interprets its file into the draft it is given and returns a
// status: DD_MALFORMED with its text for a file it cannot read as its format, the file's failed read status when the
// reader failed, DD_OK otherwise.

#ifndef LF_SCAN_INTERNAL_H
#define LF_SCAN_INTERNAL_H

#include "lf_base.h"
#include "lf_file.h"
#include "draft_internal.h"
#include "libfiles/identify.h"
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

enum
{
	/* The largest image edge a scan reports as read. The decoders that consume a scan bound their allocations by it, so
	   a header field past it is treated as a fault rather than a size. */
	LF_MAX_IMAGE_DIMENSION = 65535,
	/* A structure row keeps at most this much of a payload: as much as a hex listing would show. */
	LF_MAX_STRUCTURE_BYTES = 4096
};

/* Whether the bytes begin with prefix. */
static inline bool lf_starts_with(dd_view_u8 bytes, dd_string prefix)
{
	size_t i;
	if (bytes.len < prefix.len)
	{
		return false;
	}
	for (i = 0; i < prefix.len; ++i)
	{
		if (bytes.p[i] != prefix.p[i])
		{
			return false;
		}
	}
	return true;
}

/* The structure report's rows. A leaf row sits at depth 1 under the section before it. Each adds to the draft's rows,
   returning the new row (valid until the next add), or null when the arena refuses. The strings are copied into the
   arena. */
lf_row_draft* lf_rows_add(dd_arena* arena, lf_rows_draft* rows, dd_string key, dd_string value);
void lf_rows_add_structure(dd_arena* arena, lf_rows_draft* rows, dd_string key, dd_string value, dd_string shape,
                           dd_string detail);
/* As above, keeping up to LF_MAX_STRUCTURE_BYTES of the payload for a hex listing. */
void lf_rows_add_bytes(dd_arena* arena, lf_rows_draft* rows, dd_string key, dd_string value, dd_string shape,
                       dd_view_u8 payload);
void lf_rows_add_section(dd_arena* arena, lf_rows_draft* rows, dd_string key, dd_string id, bool open_by_default);
/* Drops the sections a file had nothing to put in, and counts the rows of the rest into their keys, as "Name (3)". The
   new keys are in arena. */
void lf_rows_finish_sections(dd_arena* arena, lf_rows_draft* rows);

/* A still's scan as a draft: what the record and the packed scan are made from. Each part's bytes are a view - into
   scratch, or the file's window until the next read - and located says where the scanner found them: a part a scanner
   did not locate is derived. */
typedef struct lf_scan_draft
{
	uint32_t format; /* an lf_image_format */
	bool success;
	uint32_t width;
	uint32_t height;
	dd_string pixel_format;
	lf_picture_format picture;
	bool has_orientation;
	uint16_t orientation;
	bool container_transform;
	bool animated;
	bool hdr;
	bool gain_map;
	uint8_t colour_primaries;
	uint8_t colour_transfer;
	dd_view_u8 exif;
	dd_view_u8 xmp;
	dd_view_u8 iptc;
	dd_view_u8 icc;
	dd_view_u8 photoshop;
	bool has_tiff_metadata;
	lf_exif_draft tiff_metadata;
	lf_byte_range jfif_thumbnail;
	lf_byte_range exif_thumbnail;
	lf_byte_range tiff_thumbnail;
	bool has_gps;
	lf_gps_position gps;
	lf_rows_draft structure;
	dd_status error_status; /* why the scan stopped; DD_OK when it did not */
	dd_string error_text;
	lf_locator located[LF_PART_COUNT];
} lf_scan_draft;

/* Records where a part a scanner sets lies in the file: stored bytes at offset, or the first run of pieces, or the run
   a compressed part was inflated from. */
static inline void lf_scan_locate(lf_scan_draft* d, lf_part part, uint64_t offset, uint64_t stored,
                                  lf_part_encoding encoding, uint32_t pieces)
{
	lf_locator* l = &d->located[part];
	l->offset = offset;
	l->stored = stored;
	l->expanded = encoding == LF_PART_STORED ? stored : 0;
	l->encoding = (uint32_t)encoding;
	l->pieces = pieces;
}

/* The part's bytes as one stored run at offset. */
static inline void lf_scan_locate_stored(lf_scan_draft* d, lf_part part, uint64_t offset, uint64_t length)
{
	lf_scan_locate(d, part, offset, length, LF_PART_STORED, 1);
}

/* A scanner's draft, its reader and its scratch: what each format's scanner is called with. */
typedef struct lf_scan_context
{
	lf_file* file;
	lf_scan_intent intent;
	const lf_scan_limits* limits; /* never null: the defaults for each zero limit */
	dd_arena* scratch;
	lf_scan_draft* out;
} lf_scan_context;

/* Each scanner: DD_OK with the draft filled in, or the status it stopped with after setting out->error_text. */
dd_status lf_scan_jpeg(lf_scan_context* context);
dd_status lf_scan_png(lf_scan_context* context);
/* The PNG walk a native document reader runs over the same chunks - lf_scan_png's, with the document's working bytes,
   warnings and metadata reported to it. Its scan context is as lf_scan_png takes it. */
typedef struct lf_document_decode lf_document_decode;
dd_status lf_scan_png_for_document(lf_scan_context* context, lf_document_decode* document);
dd_status lf_scan_webp(lf_scan_context* context);
dd_status lf_scan_gif(lf_scan_context* context);
dd_status lf_scan_psd(lf_scan_context* context);
dd_status lf_scan_bmp(lf_scan_context* context);
dd_status lf_scan_tiff(lf_scan_context* context);
dd_status lf_scan_heif(lf_scan_context* context);
dd_status lf_scan_jxl(lf_scan_context* context);

/* The XMP packet of a HEIF or JPEG XL file, found as lf_scan finds it but read alone. DD_OK with the packet set: false,
   with DD_OK, means the packet is there but cannot be read - a JPEG XL packet in a Brotli-compressed box with no
   decompressor to read it, or one larger than a scan keeps. A file whose structure cannot be read returns its
   failure. */
dd_status lf_heif_packet(lf_file* f, dd_arena* scratch, dd_view_u8* packet, bool* readable);
dd_status lf_jxl_packet(lf_file* f, dd_arena* scratch, const lf_brotli_decompressor* brotli, dd_view_u8* packet,
                        bool* readable);

/* The decompressor libfiles builds in when LF_HAS_JXL is set, or null when this build has none. */
const lf_brotli_decompressor* lf_default_brotli_decompressor(void);

/* What one JPEG XL scan lets the caller's Brotli decompressor produce, across all of its compressed boxes: twice the 16
   MiB a scan keeps of one metadata block. */
enum
{
	LF_MAX_JXL_DECOMPRESSED = 32u * 1024u * 1024u
};

/* The signature box that begins a JPEG XL container, and so every JPEG XL file but a bare codestream. */
static const uint8_t lf_jxl_container_signature[12] = {0, 0, 0, 0x0C, 'J', 'X', 'L', ' ', 0x0D, 0x0A, 0x87, 0x0A};

/* A box of a JPEG XL container, where the read passed it. */
typedef struct lf_jxl_box_place
{
	uint64_t offset;
	/* The whole box, its header included; a box of size zero runs to the end of the file. */
	uint64_t size;
	uint32_t header;
	/* A 'brob' box, which holds the box Brotli-compressed. */
	bool compressed;
} lf_jxl_box_place;

/* Where a JPEG XL file keeps what its writer changes, read as the scan reads the file. */
typedef struct lf_jxl_layout
{
	/* The read reached the end of the file without a fault, and the codestream's headers read. */
	bool whole;
	bool container;
	/* The box the packet is read from - the last XMP box - and the packet, which is none when the box is compressed and
	   no decompressor was given. */
	bool has_xmp_box;
	lf_jxl_box_place xmp_box;
	bool has_xmp;
	dd_view_u8 xmp;
	/* The box the EXIF is read from - the last that could be read - and what it holds: the offset to the TIFF header,
	   then the block. */
	bool has_exif_box;
	lf_jxl_box_place exif_box;
	dd_view_u8 exif;
	/* The last Exif box was left unread - compressed, with no decompressor to read it. */
	bool exif_unread;
	/* The first XMP and Exif boxes, which libjxl takes to give back the JPEG a 'jbrd' box describes, and whether the
	   file has such a box. */
	bool has_first_xmp_box;
	uint64_t first_xmp_box;
	bool has_first_exif_box;
	uint64_t first_exif_box;
	bool jpeg_reconstruction;
	/* Where the codestream's first box begins. */
	uint64_t codestream_box;
	/* The part of the codestream its header lies in: where its bytes start and how many it holds, and whether libjxl
	   reads it first. */
	uint64_t codestream_data;
	uint64_t codestream_part;
	bool codestream_first;
	/* A 'jxli' box, whose offsets count the codestream's bytes. */
	bool frame_index;
} lf_jxl_layout;

/* The file read as lf_scan_jxl reads it, with the Brotli decompressor for its compressed boxes (null for the built-in
   bounded decoder). */
dd_status lf_read_jxl_layout(lf_file* f, dd_arena* scratch, const lf_brotli_decompressor* brotli, lf_jxl_layout* out);
/* The most codestream parts a JPEG XL read holds at once, out of order included, which the tests bound. Zero when the
   read fails. */
size_t lf_jxl_parts_held(lf_file* f, dd_arena* scratch);

/* A JPEG XL codestream's first bytes rewritten: its first `replaced` bytes give way to `bytes`. */
typedef struct lf_jxl_header_edit
{
	size_t replaced;
	dd_view_u8 bytes;
} lf_jxl_header_edit;

/* The codestream's header with its orientation, 1 to 8, as libjxl reads it. False when the header cannot be read from
   these bytes. The edit is made in arena. */
bool lf_jxl_orientation_edit(dd_view_u8 codestream, uint32_t orientation, dd_arena* arena, lf_jxl_header_edit* out);

/* Removes what HEIF and JPEG XL put before an Exif block's TIFF header: the four-byte offset to that header, then a
   JPEG "Exif\0\0" signature if one follows it. Returns the stripped block, a view of the input. */
dd_view_u8 lf_strip_exif_offset(dd_view_u8 exif);

/* The canvas a WebP's header declares, read as lf_scan_webp reads it. False when it cannot be read. */
bool lf_webp_canvas(lf_file* f, uint32_t* width, uint32_t* height, bool* has_alpha);

/* lf_scan, reading the file through blocks of block_size bytes instead of LF_FILE_BLOCK_SIZE: for the tests that check
   how far a scan reads. Otherwise the same call, with the same record; lf_scan is this with the default block. */
dd_status lf_scan_with_block_size(const dd_file_reader* file, size_t block_size, const lf_scan_options* options,
                                  dd_arena* scratch, lf_scan_record* out, dd_error* error);

/* A still's draft of the file f reads - format, success, width, height and the parts' bytes, expanded, in scratch - as
   lf_scan reads it: for libfiles' own callers, a decoder or a writer, that want what a file carries rather than its
   record. options may be null. DD_OK, or scratch's failure; the draft's error_status says why the file could not be
   read. */
dd_status lf_scan_draft_file(lf_file* f, const lf_scan_options* options, dd_arena* scratch, lf_scan_draft* out);

/* The limits a scan takes: options' own, each zero one the default's. options may be null. */
lf_scan_limits lf_scan_limits_of(const lf_scan_options* options);

/* ---- The scan run lf_scan, lf_scan_pack, lf_scan_folder and lf_read_properties share
   ------------------------------------- */

typedef struct lf_media_draft lf_media_draft;

/* A file scanned: its reader, its type, and the draft of the kind of file it is - a still's or a recording's - in
   scratch. */
typedef struct lf_scan_run
{
	lf_file file;
	lf_file_type type;
	bool media;           /* the scan is media_draft's, not still's */
	lf_scan_draft* still; /* in scratch */
	lf_media_draft* media_draft;
} lf_scan_run;

/* Identifies the file - a still by its signature, then audio and video as lf_identify_file names them - and scans it
   into run, in arena. DD_OK, or arena's failure: what the file holds, or a reader that fails, is the draft's error. */
dd_status lf_scan_run_file(const dd_file_reader* file, size_t block_size, const lf_scan_options* options,
                           dd_arena* arena, lf_scan_run* run);

/* The record a scan run makes, with its properties reconciled as lf_read_properties reconciles them, in arena. */
dd_status lf_scan_run_record(lf_scan_run* run, dd_arena* arena, lf_scan_record* out);

#ifdef __cplusplus
}
#endif

#endif
