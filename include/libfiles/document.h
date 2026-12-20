// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Native, indexed and multi-page image decoding into the caller's row stream, frame by frame; any document's
// rows as BGRA; and a whole document kept in an arena the caller owns.
//
// The rows go to the sink as they are decoded, never into memory libfiles keeps. What a decode did - the document's
// facts, and how many warnings it gave the sink - is a fixed record, lf_document_outcome, in the caller's memory. A
// document kept whole is an instance: lf_document_keeper keeps its frames in an arena the caller passes, since its
// pixels are large uniform data.

#ifndef LF_DOCUMENT_H
#define LF_DOCUMENT_H

#include "dd.h"
#include "libfiles/identify.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* How a native document's rows are stored: indexed by a palette of 1, 2, 4, 8 or 8 with alpha, grey, packed 15- or
   16-bit, 24-bit or 32-bit colour, or 32-bit colour with alpha. Stored as uint32_t in records. */
typedef enum lf_document_storage
{
	LF_DOCUMENT_STORAGE_INDEXED1 = 0,
	LF_DOCUMENT_STORAGE_INDEXED2 = 1,
	LF_DOCUMENT_STORAGE_INDEXED4 = 2,
	LF_DOCUMENT_STORAGE_INDEXED8 = 3,
	LF_DOCUMENT_STORAGE_INDEXED8_ALPHA = 4,
	LF_DOCUMENT_STORAGE_GRAY8 = 5,
	LF_DOCUMENT_STORAGE_BGR555 = 6,
	LF_DOCUMENT_STORAGE_BGR565 = 7,
	LF_DOCUMENT_STORAGE_BGR24 = 8,
	LF_DOCUMENT_STORAGE_BGRX32 = 9,
	LF_DOCUMENT_STORAGE_BGRA32 = 10
} lf_document_storage;

enum
{
	LF_DOCUMENT_STORAGE_COUNT = 11
};

/* A storage from a record's number: false for one that names none. */
bool lf_document_storage_from_u32(uint32_t value, lf_document_storage* out);

uint32_t lf_storage_bits(lf_document_storage format);
size_t lf_palette_entries(lf_document_storage format);
/* The bytes a row of width pixels takes, four-byte aligned; 0 for a width that cannot be counted. */
size_t lf_document_row_bytes(uint32_t width, lf_document_storage format);

/* One frame of a document as a sink is told of it. Its palette lives only while the sink is asked. */
typedef struct lf_document_frame
{
	int32_t left;
	int32_t top;
	uint32_t width;
	uint32_t height;
	lf_document_storage storage;
	bool sequential;
	dd_view_u32 palette;
	bool has_transparent;
	uint32_t transparent;
	bool has_background;
	uint32_t background;
	bool has_delay_ms;
	uint32_t delay_ms;
	bool has_disposal;
	uint32_t disposal;
} lf_document_frame;

/* The kinds of metadata block a document may hold. Stored as uint32_t in records. */
typedef enum lf_document_metadata
{
	LF_DOCUMENT_METADATA_EXIF = 0,
	LF_DOCUMENT_METADATA_IPTC = 1,
	LF_DOCUMENT_METADATA_XMP = 2,
	LF_DOCUMENT_METADATA_ICC = 3,
	LF_DOCUMENT_METADATA_SOURCE_ICC = 4,
	LF_DOCUMENT_METADATA_PHOTOSHOP = 5,
	LF_DOCUMENT_METADATA_COMMENT = 6,
	LF_DOCUMENT_METADATA_AUTHOR = 7,
	/* A tEXt or uncompressed iTXt chunk: its four-byte name followed by its PNG payload. */
	LF_DOCUMENT_METADATA_PNG_TEXT = 8
} lf_document_metadata;

/* What a document is: its size, storage and its header's facts. A record: every field a uint32_t, 1 or 0 for the
   flags. */
typedef struct lf_document_info
{
	uint32_t width;
	uint32_t height;
	uint32_t storage; /* an lf_document_storage */
	uint32_t bits_per_pixel;
	uint32_t has_resolution;
	uint32_t pixels_per_meter_x;
	uint32_t pixels_per_meter_y;
	uint32_t frames;
	uint32_t encoding;
	uint32_t color_model;
	uint32_t version;
	uint32_t interlace_passes;
} lf_document_info;

/* Where a native reader puts its frames, rows and metadata. Rows are top-down and four-byte aligned; what a callback is
   given lives only through the callback. The functions receive ctx, and must not throw. begin_frame and row are
   required; the rest may be null. */
typedef struct lf_document_sink
{
	void* ctx;
	/* Called before pixel memory is taken. False refuses the frame without decoding it: DD_REFUSED. */
	bool (*begin_frame)(void* ctx, const lf_document_frame* frame);
	void (*row)(void* ctx, uint32_t y, dd_view_u8 bytes);
	void (*end_frame)(void* ctx, const lf_document_frame* frame);
	void (*metadata)(void* ctx, lf_document_metadata kind, dd_view_u8 bytes);
	void (*metadata_complete)(void* ctx);
	/* Asked between rows: true stops the decode, which returns DD_CANCELLED. */
	bool (*cancelled)(void* ctx);
	void (*progress)(void* ctx, uint32_t current, uint32_t total);
	/* What a reader skipped or could not read, and went on past, as it is found. */
	void (*warning)(void* ctx, dd_string text);
} lf_document_sink;

/* What a document decode takes. Input only. Zero is not a default for every field: use lf_document_options_default. */
typedef struct lf_document_options
{
	uint32_t thumbnail_width;
	uint32_t thumbnail_height;
	/* Metadata-only mode never delivers or retains raster rows. It does not validate pixels. True by default. */
	bool pixels;
	/* Scratch rasters and strips are separate from the sink's retained frames and codec bookkeeping: DD_LIMIT past it.
	   256 MiB by default. */
	uint64_t maximum_working_bytes;
	/* Delivers a TIFF strip's unassociated alpha as the ignored byte of BGRX rather than as BGRA. */
	bool legacy_tiff_storage;
} lf_document_options;

/* The options a document decode takes when it is given none: pixels on and a 256 MiB working budget. */
static inline lf_document_options lf_document_options_default(void)
{
	lf_document_options o;
	memset(&o, 0, sizeof o);
	o.pixels = true;
	o.maximum_working_bytes = UINT64_C(256) * 1024 * 1024;
	return o;
}

/* What a document decode did: written whatever the status, into memory the caller holds. */
typedef struct lf_document_outcome
{
	/* The document's facts, as far as its header was read. */
	lf_document_info info;
	/* Warnings the sink was given. */
	uint32_t warnings;
} lf_document_outcome;

/* True when this build decodes documents of this format. */
bool lf_can_decode_document(lf_image_format format);

/* Decodes a document of the named format from input into sink, frame by frame. options may be null, for the defaults.
   Working memory comes from scratch, or an arena over alloc when scratch is null, and scratch is restored when the call
   returns - so a keeper's arena must not be the scratch, or the restore would release what the keeper holds; libpng
   allocates through alloc. *out is written whatever the status.
   DD_OK: read. DD_REFUSED: the sink refused a frame. DD_CANCELLED: the sink asked to stop. DD_LIMIT: past the working
   budget, or a keeper past its own. DD_TRUNCATED: the file ends early. DD_MALFORMED, DD_UNSUPPORTED: the file, with the
   reason in error. DD_NO_MEMORY: memory was refused. DD_IO: the file could not be read. */
dd_status lf_decode_document(const dd_file_reader* input, lf_image_format format, const lf_document_options* options,
                             const dd_allocator* alloc, dd_arena* scratch, const lf_document_sink* sink,
                             lf_document_outcome* out, dd_error* error);

/* ---- Pixels as BGRA, and a document kept whole ------------------------------------------------------------------- */

/* Rows of pixels in a document's storage, borrowed: top-down, as a decoder gives them, or bottom-up, as a Windows
   bitmap holds them. Each row is four-byte aligned. Input only. */
typedef struct lf_pixel_rows
{
	uint32_t width;
	uint32_t height;
	lf_document_storage storage;
	size_t stride;
	bool bottom_up;
	dd_view_u8 pixels;
	/* BGRA, which indexed storage indexes. */
	dd_view_u32 palette;
	/* The index indexed storage draws as transparent. */
	bool has_transparent;
	uint32_t transparent;
} lf_pixel_rows;

/* The rows as BGRA pixels in destination, stride pixels apart, top-down unless bottom_up: indexed storage through its
   palette, the transparent index's alpha cleared, and storage without alpha opaque. DD_INVALID_ARGUMENT, with nothing
   written, for rows that do not hold what they describe or a destination too small for them or overlapping them; and
   DD_MALFORMED for an index past the palette, the pixels before it written. */
dd_status lf_copy_bgra(const lf_pixel_rows* source, dd_slice_u32 destination, size_t stride, bool bottom_up,
                       dd_error* error);

/* A frame kept whole: as lf_document_frame describes it, with its rows - top-down and four-byte aligned - and its
   palette, in an arena. */
typedef struct lf_decoded_frame
{
	int32_t left;
	int32_t top;
	uint32_t width;
	uint32_t height;
	lf_document_storage storage;
	size_t stride;
	dd_view_u8 pixels;
	/* BGRA. */
	dd_view_u32 palette;
	bool has_transparent;
	uint32_t transparent;
	bool has_background;
	uint32_t background;
	bool has_delay_ms;
	uint32_t delay_ms;
	bool has_disposal;
	uint32_t disposal;
} lf_decoded_frame;

typedef struct lf_decoded_frame_list
{
	const lf_decoded_frame* p;
	size_t len;
} lf_decoded_frame_list;

/* The frame's rows as a pixel_rows view of them. */
static inline lf_pixel_rows lf_decoded_frame_rows(const lf_decoded_frame* frame)
{
	lf_pixel_rows rows;
	rows.width = frame->width;
	rows.height = frame->height;
	rows.storage = frame->storage;
	rows.stride = frame->stride;
	rows.bottom_up = false;
	rows.pixels = frame->pixels;
	rows.palette = frame->palette;
	rows.has_transparent = frame->has_transparent;
	rows.transparent = frame->transparent;
	return rows;
}

/* One block of metadata a document held. */
typedef struct lf_decoded_metadata
{
	lf_document_metadata kind;
	dd_view_u8 bytes;
} lf_decoded_metadata;

typedef struct lf_decoded_metadata_list
{
	const lf_decoded_metadata* p;
	size_t len;
} lf_decoded_metadata_list;

/* A document kept whole: its frames and metadata in the arena it was kept in. */
typedef struct lf_decoded_document
{
	lf_document_info info;
	lf_decoded_frame_list frames;
	lf_decoded_metadata_list metadata;
} lf_decoded_document;

/* A sink that keeps every frame and every block of metadata it is given, whole, in an arena the caller passes: an
   instance, not a result. Set progress after lf_document_keeper_init for a decode that can report progress and be
   stopped, and pass &keeper->sink as the sink. When the decode is done, keeper->document holds the document, which
   lives until the arena is freed or restored past it. Past its budget or what its arena gives, it refuses what it is
   given, and the decode answers DD_LIMIT. */
typedef struct lf_document_keeper
{
	lf_document_sink sink;
	dd_arena* arena;
	uint64_t maximum_retained_bytes;
	bool count_palette_in_retained_bytes;
	uint64_t retained_bytes;
	bool failed;
	/* Progress, and the caller's way to stop the decode. May be null; held while the keeper is used. */
	const dd_progress* progress;
	uint64_t progress_done;
	uint64_t progress_total;
	lf_decoded_document document;
	lf_decoded_frame* frame_buf;
	size_t frame_cap;
	lf_decoded_metadata* metadata_buf;
	size_t metadata_cap;
	dd_slice_u8 writing; /* the newest frame's rows, as the keeper writes them */
} lf_document_keeper;

/* A keeper that keeps into arena, which must outlive what it keeps, within maximum_retained_bytes (256 MiB is the
   default). count_palette_in_retained_bytes counts each frame's palette table against that budget too. */
void lf_document_keeper_init(lf_document_keeper* keeper, dd_arena* arena, uint64_t maximum_retained_bytes,
                             bool count_palette_in_retained_bytes);

#ifdef __cplusplus
}
#endif

#endif
