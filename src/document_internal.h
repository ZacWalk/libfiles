// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Bounds, status and row delivery shared by native image readers: each step returns DD_OK or the status the
// reader stops with, and the reader returns it. The PNG scanner's document walk (scan_png.c) reports through these too.

#ifndef LF_DOCUMENT_INTERNAL_H
#define LF_DOCUMENT_INTERNAL_H

#include "draft_internal.h"
#include "lf_base.h"
#include "lf_file.h"
#include "libfiles/document.h"
#include "result_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A document's outcome as a draft: what the reader did, and the document's facts. */
typedef struct lf_document_draft
{
	lf_document_info info;
	dd_string error_text;
	uint32_t warnings;
	bool refused;
	bool cancelled;
	bool truncated;
	bool resource_limit;
} lf_document_draft;

/* What a native reader is called with, and what it fills in. */
typedef struct lf_document_decode
{
	lf_file* input;
	const lf_document_sink* output;
	const lf_document_options* options;
	const dd_allocator* alloc; /* what libpng allocates through */
	dd_arena* scratch;
	lf_document_draft* result;
	lf_document_frame frame;
} lf_document_decode;

/* The status a reader stops with, with its text recorded in the draft. */
dd_status lf_document_fail(lf_document_decode* d, dd_status status, const char* text);

/* DD_CANCELLED, recorded as cancelled, when the sink asks to stop; DD_OK otherwise. */
dd_status lf_document_check_cancel(lf_document_decode* d);

/* DD_LIMIT, recorded as such, when bytes is more than the working memory budget. */
dd_status lf_document_working_bytes(lf_document_decode* d, uint64_t bytes);

/* The status a refused scratch allocation answers, recorded as a resource limit. */
dd_status lf_document_out_of_memory(lf_document_decode* d);

/* Begins a frame: checks for cancellation and dimensions, and asks the sink. DD_REFUSED when the sink refuses it. */
dd_status lf_document_begin(lf_document_decode* d, const lf_document_frame* value);

/* One row: checks for cancellation and its size, and hands it to the sink. */
dd_status lf_document_row(lf_document_decode* d, uint32_t y, dd_view_u8 bytes);

/* Ends the frame, counting it. */
dd_status lf_document_end(lf_document_decode* d);

/* A warning, given to the sink and counted: what a reader skipped, and went on past. */
void lf_document_warn(lf_document_decode* d, dd_string text);

/* Reports progress through the sink, when it takes it. */
void lf_document_progress(lf_document_decode* d, uint32_t current, uint32_t total);

/* Each native reader. DD_OK when it read the document (frames delivered), otherwise the status it stopped with and its
   text. A build without the format's codec has a reader that answers DD_UNSUPPORTED. */
dd_status lf_document_pcx(lf_document_decode* d);
dd_status lf_document_png(lf_document_decode* d);
dd_status lf_document_jpeg(lf_document_decode* d);
dd_status lf_document_bmp(lf_document_decode* d);
dd_status lf_document_gif(lf_document_decode* d);
dd_status lf_document_tiff(lf_document_decode* d);
dd_status lf_document_wpg(lf_document_decode* d);
dd_status lf_document_psd(lf_document_decode* d);

/* The storage a bit count of an indexed or packed row stands for. */
lf_document_storage lf_storage_from_bits(uint32_t bits);

/* Converts one CIE L*a*b* colour to BGR, written to output's first three bytes. */
void lf_native_lab_to_bgr(int32_t lightness, int32_t a, int32_t b, dd_slice_u8 output);

#ifdef __cplusplus
}
#endif

#endif
