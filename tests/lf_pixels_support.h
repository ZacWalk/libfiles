// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the pixels side's tests share besides lf_test_support's builders: an image sink over memory from the
// test's tally, its padding filled with a byte no decoder writes; a document sink that keeps every frame, row and block
// of metadata it is given; a reader that hands a file over in blocks; and the decodes run through them, each with the
// test's allocator and no scratch of its own, so the tally sees everything they take.

#ifndef LF_PIXELS_SUPPORT_H
#define LF_PIXELS_SUPPORT_H

#include "dd.h"
#include "dd_test.h"
#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/document.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	/* What a sink fills its memory with first: no decoder writes it into padding, and a test that finds it in a row's
	   pixels knows the row was not written. */
	LFP_UNTOUCHED = 0xAB,
	/* The longest EXIF block an image sink copies. */
	LFP_EXIF_CAP = 512,
	/* The frames, and blocks of metadata, a document sink keeps. */
	LFP_CAPTURE_FRAMES = 16,
	LFP_CAPTURE_METADATA = 16,
	/* The longest record of warnings a sink keeps: each warning's words and a newline, as long as they fit. */
	LFP_WARNING_CAP = 2048
};

/* ---- Image sinks
   ---------------------------------------------------------------------------------------------------- */

/* Memory for whatever frame the decoder asks for - or, when only_bgrx, for a BGRX8 frame alone - padding bytes past
   each row, all filled with LFP_UNTOUCHED. It records what it was told; refuse makes it refuse the frame,
   refuse_declared refuse it when a decoder asks first whether it takes the size the file declares, and cancel_after
   answers that many polls before it stops the decode. */
typedef struct lfp_sink
{
	dd_test* t;
	bool only_bgrx;
	size_t padding;
	bool refuse;
	bool refuse_declared;
	uint32_t cancel_after;
	uint32_t accepts;
	uint32_t calls;
	uint32_t polls;
	uint32_t warnings;
	char warning_text[LFP_WARNING_CAP];
	/* What the decoder said the file declares, when it asked; and the frame it allocated for. */
	lf_frame_info declared;
	lf_frame_info frame;
	/* The EXIF block the sink was shown, copied: the frame's own lies in the decoder's memory. exif_len is SIZE_MAX
	   when it was longer than LFP_EXIF_CAP. */
	uint8_t exif[LFP_EXIF_CAP];
	size_t exif_len;
	uint8_t* memory;
	size_t size;
	size_t stride;
	size_t rows;
} lfp_sink;

/* A sink that takes any format, with no padding, that never refuses or cancels. */
void lfp_sink_init(lfp_sink* s, dd_test* t);
void lfp_sink_free(lfp_sink* s);
lf_image_sink lfp_sink_table(lfp_sink* s);
/* Row y of what the sink holds: the luma's rows, then for NV12 the chroma's. */
const uint8_t* lfp_sink_row(const lfp_sink* s, size_t y);
/* Whether the four bytes of pixel x of row y are b0 to b3. */
bool lfp_sink_pixel_is(const lfp_sink* s, size_t x, size_t y, uint32_t b0, uint32_t b1, uint32_t b2, uint32_t b3);
/* Whether every byte past each row's pixels is still LFP_UNTOUCHED. */
bool lfp_sink_padding_untouched(const lfp_sink* s);
/* Whether a warning the sink was given holds the words. */
bool lfp_sink_warned(const lfp_sink* s, const char* words);
/* The memory the decode wrote: the frame's size and format over the sink's memory. */
dd_image_slice lfp_sink_slice(const lfp_sink* s);
dd_view_u8 lfp_sink_bytes(const lfp_sink* s);
/* The four 16-bit channels of pixel x of row y, as an RGBX16 or RGBA16 frame holds them. */
void lfp_sink_wide(const lfp_sink* s, size_t x, size_t y, uint16_t out[4]);

/* lf_decode of the bytes into the sink, with the test's allocator. */
dd_status lfp_decode(dd_test* t, dd_view_u8 bytes, const lf_decode_options* options, lfp_sink* sink,
                     lf_decode_outcome* out, dd_error* error);
/* The same through a reader the caller made. */
dd_status lfp_decode_reader(dd_test* t, const dd_file_reader* file, const lf_decode_options* options, lfp_sink* sink,
                            lf_decode_outcome* out, dd_error* error);

/* ---- Document sinks
   ------------------------------------------------------------------------------------------------- */

/* One frame a document sink was given: as it was told of it, its palette copied, and its rows. */
typedef struct lfp_captured_frame
{
	lf_document_frame frame; /* its palette view cleared: the palette is copied below */
	uint32_t palette[256];
	size_t palette_len;
	uint8_t* pixels;
	size_t size;
	size_t stride;
	uint32_t rows; /* rows the sink was given */
	bool ended;
} lfp_captured_frame;

typedef struct lfp_captured_metadata
{
	lf_document_metadata kind;
	uint8_t* bytes;
	size_t len;
} lfp_captured_metadata;

/* A document sink that keeps what it is given, in memory from the test's tally. refuse_frame refuses the frame of that
   number (1 the first; 0 none); cancel_after answers that many polls before it stops the decode. */
typedef struct lfp_capture
{
	dd_test* t;
	uint32_t refuse_frame;
	uint32_t cancel_after;
	uint32_t polls;
	uint32_t begun;
	/* LFP_CAPTURE_FRAMES of them, from the test's tally when the first frame begins: inline, they would make a test's
	   frame larger than dd's docs/c.md allows. */
	lfp_captured_frame* frames;
	uint32_t frame_count;
	lfp_captured_metadata metadata[LFP_CAPTURE_METADATA];
	uint32_t metadata_count;
	bool metadata_complete;
	uint32_t progress_calls;
	uint32_t progress_current;
	uint32_t progress_total;
	uint32_t warnings;
	char warning_text[LFP_WARNING_CAP];
	/* A row given out of order, past its frame, or of another length than the frame's rows. */
	bool row_mismatch;
} lfp_capture;

void lfp_capture_init(lfp_capture* c, dd_test* t);
void lfp_capture_free(lfp_capture* c);
lf_document_sink lfp_capture_sink(lfp_capture* c);
/* Whether a warning the sink was given holds the words. */
bool lfp_capture_warned(const lfp_capture* c, const char* words);
/* The first block of metadata of that kind the sink was given; empty when none. */
dd_view_u8 lfp_capture_metadata(const lfp_capture* c, lf_document_metadata kind);
/* Frame i's rows, whole. */
dd_view_u8 lfp_captured_pixels(const lfp_capture* c, uint32_t i);

/* lf_decode_document of the bytes into the capture, with the test's allocator. */
dd_status lfp_decode_document(dd_test* t, dd_view_u8 bytes, lf_image_format format, const lf_document_options* options,
                              lfp_capture* c, lf_document_outcome* out, dd_error* error);

/* ---- Readers
   -------------------------------------------------------------------------------------------------------- */

/* A reader over another that reads at most block bytes at a time, as a reader over a stream does: a read is filled as
   dd_file_reader asks, short only at the end. It must not move once initialised. */
typedef struct lfp_blocked_reader
{
	const dd_file_reader* inner;
	size_t block;
	uint32_t reads;
	dd_file_reader reader;
} lfp_blocked_reader;

void lfp_blocked_reader_init(lfp_blocked_reader* b, const dd_file_reader* inner, size_t block);

#endif
