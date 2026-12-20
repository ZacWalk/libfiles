// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the native document encoders share: the job an encode works in - its scratch, options, notes and
// progress - the outcome it builds, and the checks and metadata helpers every format uses. BMP, and the JPEG and the
// one-image PNG through the public encoders, live in encode_document.c; the PNG, GIF and TIFF documents each in a
// fenced adapter to their codec - encode_document_png.c, encode_document_gif.c, encode_document_tiff.c - or the codec's
// stub where the build lacks it.

#ifndef LF_ENCODE_DOCUMENT_INTERNAL_H
#define LF_ENCODE_DOCUMENT_INTERNAL_H

#include "encode_internal.h"
#include "libfiles/document.h"
#include "libfiles/encode.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* What an encode works with: the arena it builds in, the caller's allocator - libpng allocates through it - its
   options, where its notes go, and whether progress has asked it to stop. */
typedef struct lf_doc_job
{
	dd_arena* arena;
	const dd_allocator* alloc;
	const lf_document_encode_options* options;
	const lf_note_sink* notes; /* may be null */
	bool stopped;
} lf_doc_job;

/* What an encode made: the file, in the job's arena, or why it made none - a status, and NUL-terminated text that lives
   as long as the arena. */
typedef struct lf_doc_result
{
	dd_view_u8 data;
	dd_status status;
	const char* error;
} lf_doc_result;

static inline lf_doc_result lf_doc_made(dd_view_u8 data)
{
	lf_doc_result r;
	r.data = data;
	r.status = DD_OK;
	r.error = "";
	return r;
}

static inline lf_doc_result lf_doc_fail(dd_status status, const char* text)
{
	lf_doc_result r;
	r.data = dd_view_u8_make(NULL, 0);
	r.status = status;
	r.error = text;
	return r;
}

/* The arena refused: DD_NO_MEMORY from a growable one, DD_LIMIT from a fixed one's budget. */
static inline lf_doc_result lf_doc_out_of_memory(const lf_doc_job* j)
{
	return lf_doc_fail(lf_arena_status(j->arena), "out of memory");
}

static inline lf_doc_result lf_doc_cancelled(void)
{
	return lf_doc_fail(DD_CANCELLED, "encoding was cancelled");
}

/* A warning, given to the caller's sink as it is made. */
static inline void lf_doc_note(const lf_doc_job* j, dd_string text)
{
	if (j->notes != NULL && j->notes->note != NULL)
	{
		j->notes->note(j->notes->ctx, text);
	}
}

static inline void lf_doc_warn(const lf_doc_job* j, const char* text)
{
	lf_doc_note(j, dd_string_cstr(text));
}

/* Reports done of total, and remembers when the caller asked to stop: the encode then ends at its next row. */
static inline void lf_doc_progress(lf_doc_job* j, uint64_t done, uint64_t total)
{
	if (!dd_progress_report(j->options->progress, done, total))
	{
		j->stopped = true;
	}
}

static inline bool lf_doc_working_allowed(const lf_doc_job* j, uint64_t bytes)
{
	return bytes <= j->options->maximum_working_bytes;
}

/* prefix and text, in arena, NUL-terminated; prefix alone when the arena refuses. */
const char* lf_doc_join(dd_arena* arena, const char* prefix, dd_string text);

/* The last block of a kind a document carries, as a view; empty when it carries none. */
dd_view_u8 lf_doc_metadata_block(const lf_decoded_document* document, lf_document_metadata kind);

/* The blocks a document carries, as an encoder embeds them: a Photoshop block a JPEG decoder kept whole is not taken
   for raw IPTC. */
lf_embedded_metadata lf_doc_embedded(const lf_decoded_document* document);

/* The metadata an orientation-reset encode carries: its EXIF and XMP brought up to date for upright pixels of width by
   height, made in the job's arena. False, with why set, when the blocks cannot be made to say it. */
bool lf_doc_normalize_metadata(lf_doc_job* j, lf_embedded_metadata* metadata, bool reset, uint32_t width,
                               uint32_t height, const char** why);

/* The Photoshop resources a TIFF carries: the opaque ones, and the IPTC block wrapped as an 8BIM record of its own. In
   arena; empty, with the arena failed, when it refuses. */
dd_view_u8 lf_doc_tiff_photoshop(dd_arena* arena, const lf_embedded_metadata* metadata);

/* The density a document states, else the options'. */
uint32_t lf_doc_resolution_x(const lf_decoded_document* document, const lf_document_encode_options* options);
uint32_t lf_doc_resolution_y(const lf_decoded_document* document, const lf_document_encode_options* options);

/* The palette index of pixel x in a row of indexed storage; 0 for storage that is not indexed. */
uint32_t lf_doc_index_at(const lf_decoded_frame* frame, const uint8_t* row, uint32_t x);

/* The index of the first zero byte at or after from, or the view's length when there is none. */
size_t lf_doc_find_nul(dd_view_u8 bytes, size_t from);

/* Whether a document holds what it describes, for format: false, with error set, when it does not. */
bool lf_doc_valid_document(const lf_decoded_document* document, lf_image_format format, const char** error);

/* ---- The codec formats: each a fenced adapter, or its codec's stub
   --------------------------------------------------- */

lf_doc_result lf_doc_png_encode(lf_doc_job* j, const lf_decoded_document* document);
lf_doc_result lf_doc_gif_encode(lf_doc_job* j, const lf_decoded_document* document);
lf_doc_result lf_doc_tiff_encode(lf_doc_job* j, const lf_decoded_document* document);
/* One BGRX8 or BGRA8 image as a TIFF. */
lf_doc_result lf_doc_tiff_encode_image(lf_doc_job* j, const dd_image_view* view, const lf_document_info* info,
                                       const lf_embedded_metadata* metadata);

#ifdef __cplusplus
}
#endif

#endif
