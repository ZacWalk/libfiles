// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The TIFF document encoder keeps libtiff's errors to the handle it opened: a working budget too small for
// libtiff is refused in libtiff's own words, on the document path and the row path alike, and encodes on four threads
// at once all succeed - while handlers set process-wide are never called. Fenced: it sets libtiff's global handlers,
// and is built only with LIBFILES_TIFF.

#include "lf_test_support.h"
#include "lfp_threads.h"

#include "libfiles/document.h"
#include "libfiles/encode.h"

#include <stdarg.h>
#include <string.h>
#include <tiffio.h>

enum
{
	WORKERS = 4,
	ENCODES_EACH = 4,
	WORKER_SCRATCH = 1024 * 1024,
	WORKER_OUTPUT = 256 * 1024
};

/* How often a handler set process-wide was called: never, when every handle has its own. */
static int global_calls;

static void count_global_call(const char* module, const char* format, va_list ap)
{
	(void)module;
	(void)format;
	(void)ap;
	global_calls += 1;
}

/* A BGR24 gradient document of one frame, its rows in the test's arena. */
typedef struct rgb_document
{
	lf_decoded_document document;
	lf_decoded_frame frame;
} rgb_document;

static void rgb_document_init(rgb_document* d, uint32_t width, uint32_t height)
{
	dd_slice_u8 pixels;
	uint32_t x;
	uint32_t y;

	memset(d, 0, sizeof *d);
	d->document.info.width = width;
	d->document.info.height = height;
	d->document.info.storage = (uint32_t)LF_DOCUMENT_STORAGE_BGR24;
	d->document.info.bits_per_pixel = 24;
	d->document.info.frames = 1;
	d->frame.width = width;
	d->frame.height = height;
	d->frame.storage = LF_DOCUMENT_STORAGE_BGR24;
	d->frame.stride = lf_document_row_bytes(width, LF_DOCUMENT_STORAGE_BGR24);
	pixels = lft_dup(lft_zeros(d->frame.stride * height));
	for (y = 0; pixels.p != NULL && y < height; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			uint8_t* pixel = pixels.p + (size_t)y * d->frame.stride + (size_t)x * 3;

			pixel[0] = (uint8_t)(x * 17);
			pixel[1] = (uint8_t)(y * 29);
			pixel[2] = (uint8_t)(100 + x + y);
		}
	}
	d->frame.pixels = lft_view(pixels);
	d->document.frames.p = &d->frame;
	d->document.frames.len = 1;
}

/* What an encode said. */
typedef struct tiff_encoded
{
	dd_status status;
	dd_error error;
} tiff_encoded;

static bool says(const tiff_encoded* e, const char* words)
{
	return strstr(e->error.text, words) != NULL;
}

/* One worker's document, its own memory, and whether all its encodes succeeded. */
typedef struct tiff_worker
{
	rgb_document source;
	dd_slice_u8 scratch;
	dd_slice_u8 output;
	bool ok;
} tiff_worker;

/* Each worker encodes its document again and again, in memory of its own: no allocator, a fixed scratch, a fixed
   file. */
static void encode_on_thread(void* ctx, size_t index, uint32_t worker)
{
	tiff_worker* w = &((tiff_worker*)ctx)[index];
	const lf_document_encode_options options = lf_document_encode_options_default();
	int n;

	(void)worker;
	w->ok = true;
	for (n = 0; n < ENCODES_EACH; ++n)
	{
		dd_arena scratch;
		dd_memory_file file;
		dd_file_writer writer;
		dd_status status;

		dd_arena_init(&scratch, w->scratch);
		dd_memory_file_fixed(&file, w->output, 0);
		writer = dd_memory_file_writer(&file);
		status = lf_encode_document(&w->source.document, LF_IMAGE_FORMAT_TIFF, &options, NULL, &scratch, &writer, NULL,
		                            NULL);
		if (status != DD_OK || file.len == 0)
		{
			w->ok = false;
		}
	}
}

static void native_tiff_encoder_uses_per_handle_error_handlers_and_supports_concurrent_encoding(dd_test* t)
{
	lf_document_encode_options tiny_budget = lf_document_encode_options_default();
	const TIFFErrorHandler previous_error = TIFFSetErrorHandler(count_global_call);
	const TIFFErrorHandler previous_warning = TIFFSetWarningHandler(count_global_call);
	tiff_worker workers[WORKERS];
	rgb_document source;
	dd_image_view rows;
	dd_memory_file file;
	dd_file_writer writer;
	tiff_encoded encoded;
	size_t i;
	bool all_ok = true;

	lft_begin(t);
	global_calls = 0;

	/* A budget too small for libtiff's own allocations, on the document path and the row path: refused in libtiff's
	   words, after the writer was made. */
	tiny_budget.maximum_working_bytes = 64;
	rgb_document_init(&source, 8, 8);
	dd_memory_file_growable(&file, lft_arena());
	writer = dd_memory_file_writer(&file);
	memset(&encoded, 0, sizeof encoded);
	encoded.status = lf_encode_document(&source.document, LF_IMAGE_FORMAT_TIFF, &tiny_budget, t->alloc, NULL, &writer,
	                                    NULL, &encoded.error);
	DD_EXPECT(t, encoded.status != DD_OK);
	DD_EXPECT(t, encoded.error.text[0] != '\0');
	DD_EXPECT(t, !says(&encoded, "could not create TIFF writer"));

	rows = lft_view_of(lft_fill(8 * 8 * 4, 0x7F).p, 8 * 4, 8, 8, DD_PIXEL_BGRX8, DD_ORIENTATION_TOP_LEFT);
	memset(&encoded, 0, sizeof encoded);
	encoded.status = lf_encode_document_image(&rows, LF_IMAGE_FORMAT_TIFF, NULL, NULL, &tiny_budget, t->alloc, NULL,
	                                          &writer, NULL, &encoded.error);
	DD_EXPECT(t, encoded.status != DD_OK);
	DD_EXPECT(t, encoded.error.text[0] != '\0');
	DD_EXPECT(t, !says(&encoded, "could not create TIFF writer"));
	DD_EXPECT_EQ_U64(t, 0, file.len);

	/* Four threads encoding at once, none touching the handlers set process-wide. */
	for (i = 0; i < WORKERS; ++i)
	{
		rgb_document_init(&workers[i].source, 16 + (uint32_t)i, 12);
		workers[i].scratch = dd_arena_bytes(lft_arena(), WORKER_SCRATCH);
		workers[i].output = dd_arena_bytes(lft_arena(), WORKER_OUTPUT);
		workers[i].ok = false;
		all_ok = all_ok && workers[i].scratch.p != NULL && workers[i].output.p != NULL;
	}
	if (DD_EXPECT(t, all_ok) && DD_EXPECT(t, lfp_run_on_threads(WORKERS, encode_on_thread, workers)))
	{
		for (i = 0; i < WORKERS; ++i)
		{
			all_ok = all_ok && workers[i].ok;
		}
		DD_EXPECT(t, all_ok);
	}
	DD_EXPECT_EQ_I64(t, 0, global_calls);

	/* The handlers were the process's before the test, and are again. */
	(void)TIFFSetErrorHandler(previous_error);
	(void)TIFFSetWarningHandler(previous_warning);
	lft_end(t);
}

static const dd_test_case document_encode_tiff_cases[] = {
	{"native_tiff_encoder_uses_per_handle_error_handlers_and_supports_concurrent_encoding",
     native_tiff_encoder_uses_per_handle_error_handlers_and_supports_concurrent_encoding},
};

const dd_test_suite lf_document_encode_tiff_suite = {"document_encode_tiff", document_encode_tiff_cases,
                                                     sizeof document_encode_tiff_cases /
                                                         sizeof document_encode_tiff_cases[0]};
