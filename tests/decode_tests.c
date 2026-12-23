// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Decoding into the caller's memory: the frame a file holds read from its header, the slice sized from it with
// lf_frame_layout and the picture decoded into it, a slice too small or of another format refused with nothing written,
// a sink that refuses or stops the decode, a decoder kept in a block the caller owns, and every allocation the decode
// makes refused in turn - on PNGs this build's PNG encoder makes, so without libpng those cases skip. Then PSD
// composite images, which libfiles decodes itself: each colour mode, raw and PackBits, into memory a test sink provides
// - their profile's colours mapped to sRGB when asked - natively into a document sink, and what a decode reports when
// it cannot.

#include "lf_pixels_support.h"
#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/document.h"
#include "libfiles/encode.h"
#include "libfiles/pixels.h"
#include "libfiles/version.h"

#include <string.h>

/* A picture of width by height BGRA8 pixels in memory from the test's tally, each a pattern of its place. */
typedef struct picture
{
	uint8_t* pixels;
	size_t size;
	dd_image_view view;
} picture;

static bool picture_init(dd_test* t, picture* p, int32_t width, int32_t height)
{
	size_t stride = 0;
	int32_t x;
	int32_t y;

	memset(p, 0, sizeof *p);
	if (!DD_EXPECT(t, dd_image_layout(DD_PIXEL_BGRA8, width, height, &stride, &p->size)))
	{
		return false;
	}
	p->pixels = (uint8_t*)dd_alloc(t->alloc, p->size);
	if (!DD_EXPECT(t, p->pixels != NULL))
	{
		return false;
	}
	for (y = 0; y < height; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			uint8_t* px = p->pixels + (size_t)y * stride + (size_t)x * 4;
			px[0] = (uint8_t)(x * 40);
			px[1] = (uint8_t)(y * 60);
			px[2] = (uint8_t)(x + y);
			px[3] = (uint8_t)(255 - x);
		}
	}
	p->view.pixels = p->pixels;
	p->view.stride = (ptrdiff_t)stride;
	p->view.width = width;
	p->view.height = height;
	p->view.format = DD_PIXEL_BGRA8;
	p->view.orientation = DD_ORIENTATION_TOP_LEFT;
	return true;
}

static void picture_free(dd_test* t, picture* p)
{
	dd_free(t->alloc, p->pixels, p->size);
	p->pixels = NULL;
}

/* The picture as a PNG, in a memory file growing in files. */
static bool encode_png(dd_test* t, const picture* p, dd_arena* files, dd_memory_file* png)
{
	dd_file_writer writer;
	dd_error error;

	dd_memory_file_growable(png, files);
	writer = dd_memory_file_writer(png);
	memset(&error, 0, sizeof error);
	return DD_EXPECT_OK(t, lf_encode_png(&p->view, NULL, t->alloc, NULL, &writer, NULL, &error));
}

static bool needs_png(dd_test* t)
{
	if (LF_HAS_PNG == 0)
	{
		dd_test_skip(t, "built without PNG");
		return false;
	}
	return true;
}

static void info_then_into(dd_test* t)
{
	picture p;
	dd_arena files;
	dd_memory_file png;
	lft_file file;
	lf_frame_info frame;
	lf_decode_outcome outcome;
	dd_image_slice target;
	size_t stride = 0;
	size_t size = 0;
	uint8_t* memory;
	dd_error error;
	int32_t y;

	if (!needs_png(t) || !picture_init(t, &p, 5, 3))
	{
		return;
	}
	lft_scratch_init(&files, t);
	if (encode_png(t, &p, &files, &png))
	{
		lft_file_init(&file, dd_memory_file_bytes(&png));
		memset(&error, 0, sizeof error);
		DD_EXPECT_OK(t, lf_decode_info(&file.reader, NULL, t->alloc, NULL, &frame, &error));
		DD_EXPECT_EQ_U64(t, 5, frame.width);
		DD_EXPECT_EQ_U64(t, 3, frame.height);
		DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRA8, frame.format);
		DD_EXPECT(t, lf_frame_layout(&frame, &stride, &size));

		memory = (uint8_t*)dd_alloc(t->alloc, size);
		if (DD_EXPECT(t, memory != NULL))
		{
			memset(&target, 0, sizeof target);
			target.pixels = memory;
			target.stride = (ptrdiff_t)stride;
			target.width = (int32_t)frame.width;
			target.height = (int32_t)frame.height;
			target.format = frame.format;
			DD_EXPECT_OK(t, lf_decode_into(&file.reader, NULL, t->alloc, NULL, target, &outcome, &error));
			DD_EXPECT(t, !outcome.truncated);
			for (y = 0; y < 3; ++y)
			{
				DD_EXPECT_BYTES(t, dd_view_u8_make(p.pixels + (size_t)y * (size_t)p.view.stride, 20),
				                dd_view_u8_make(memory + (size_t)y * stride, 20));
			}
			dd_free(t->alloc, memory, size);
		}
	}
	dd_arena_free(&files);
	picture_free(t, &p);
}

static void slice_too_small_writes_nothing(dd_test* t)
{
	picture p;
	dd_arena files;
	dd_memory_file png;
	lft_file file;
	lf_decode_outcome outcome;
	dd_image_slice target;
	uint8_t memory[4 * 4 * 4];
	dd_error error;
	size_t i;
	bool untouched = true;

	if (!needs_png(t) || !picture_init(t, &p, 5, 3))
	{
		return;
	}
	lft_scratch_init(&files, t);
	if (encode_png(t, &p, &files, &png))
	{
		lft_file_init(&file, dd_memory_file_bytes(&png));
		memset(memory, 0xA5, sizeof memory);
		memset(&target, 0, sizeof target);
		target.pixels = memory;
		target.stride = 16;
		target.width = 4;
		target.height = 4;
		target.format = DD_PIXEL_BGRA8;
		memset(&error, 0, sizeof error);
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_decode_into(&file.reader, NULL, t->alloc, NULL, target, &outcome, &error));
		DD_EXPECT_EQ_U64(t, 5, outcome.frame.width);
		for (i = 0; i < sizeof memory; ++i)
		{
			untouched = untouched && memory[i] == 0xA5;
		}
		DD_EXPECT(t, untouched);

		/* The right size in another format is the caller's mistake, not the file's. */
		target.width = 8;
		target.format = DD_PIXEL_BGRX8;
		target.stride = 32;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 lf_decode_into(&file.reader, NULL, t->alloc, NULL, target, &outcome, &error));

		target.pixels = NULL;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 lf_decode_into(&file.reader, NULL, t->alloc, NULL, target, &outcome, &error));
	}
	dd_arena_free(&files);
	picture_free(t, &p);
}

/* A sink that refuses the frame, or one that stops the decode after its memory is taken. */
typedef struct test_sink
{
	uint8_t* memory;
	size_t size;
	size_t stride;
	bool refuse;
	bool stop;
	uint32_t allocations;
} test_sink;

static dd_image_slice sink_allocate(void* ctx, const lf_frame_info* frame)
{
	test_sink* s = (test_sink*)ctx;
	dd_image_slice slice;

	memset(&slice, 0, sizeof slice);
	s->allocations += 1;
	if (s->refuse)
	{
		return slice;
	}
	slice.pixels = s->memory;
	slice.stride = (ptrdiff_t)s->stride;
	slice.width = (int32_t)frame->width;
	slice.height = (int32_t)frame->height;
	slice.format = frame->format;
	return slice;
}

static bool sink_cancelled(void* ctx)
{
	return ((const test_sink*)ctx)->stop;
}

static void sink_refuses_and_stops(dd_test* t)
{
	picture p;
	dd_arena files;
	dd_memory_file png;
	lft_file file;
	lf_image_sink sink;
	test_sink state;
	lf_decode_outcome outcome;
	uint8_t memory[5 * 3 * 4];
	dd_error error;

	if (!needs_png(t) || !picture_init(t, &p, 5, 3))
	{
		return;
	}
	lft_scratch_init(&files, t);
	if (encode_png(t, &p, &files, &png))
	{
		lft_file_init(&file, dd_memory_file_bytes(&png));
		memset(&state, 0, sizeof state);
		state.memory = memory;
		state.size = sizeof memory;
		state.stride = 20;
		memset(&sink, 0, sizeof sink);
		sink.ctx = &state;
		sink.allocate = sink_allocate;
		sink.cancelled = sink_cancelled;
		memset(&error, 0, sizeof error);

		state.refuse = true;
		DD_EXPECT_STATUS(t, DD_REFUSED, lf_decode(&file.reader, NULL, t->alloc, NULL, &sink, &outcome, &error));
		DD_EXPECT_EQ_U64(t, 1, state.allocations);

		state.refuse = false;
		state.stop = true;
		DD_EXPECT_STATUS(t, DD_CANCELLED, lf_decode(&file.reader, NULL, t->alloc, NULL, &sink, &outcome, &error));

		state.stop = false;
		DD_EXPECT_OK(t, lf_decode(&file.reader, NULL, t->alloc, NULL, &sink, &outcome, &error));
		DD_EXPECT_BYTES(t, dd_view_u8_make(p.pixels, 20), dd_view_u8_make(memory, 20));
	}
	dd_arena_free(&files);
	picture_free(t, &p);
}

static void decoder_in_caller_block(dd_test* t)
{
	picture p;
	dd_arena files;
	dd_memory_file png;
	lft_file file;
	lf_decoder* decoder = NULL;
	lf_image_sink sink;
	test_sink state;
	lf_decode_outcome outcome;
	uint8_t memory[5 * 3 * 4];
	uint8_t* block;
	size_t size = lf_decoder_size();
	dd_error error;

	if (!needs_png(t) || !picture_init(t, &p, 5, 3))
	{
		return;
	}
	lft_scratch_init(&files, t);
	block = (uint8_t*)dd_alloc(t->alloc, size);
	if (DD_EXPECT(t, block != NULL) && encode_png(t, &p, &files, &png))
	{
		/* Too small a block is the caller's mistake. */
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_decoder_init(dd_slice_u8_make(block, size - 1), &decoder));
		DD_EXPECT_OK(t, lf_decoder_init(dd_slice_u8_make(block, size), &decoder));

		lft_file_init(&file, dd_memory_file_bytes(&png));
		memset(&state, 0, sizeof state);
		state.memory = memory;
		state.stride = 20;
		memset(&sink, 0, sizeof sink);
		sink.ctx = &state;
		sink.allocate = sink_allocate;
		memset(&error, 0, sizeof error);
		/* One decoder, two decodes. */
		DD_EXPECT_OK(t, lf_decoder_decode(decoder, &file.reader, NULL, t->alloc, NULL, &sink, &outcome, &error));
		DD_EXPECT_OK(t, lf_decoder_decode(decoder, &file.reader, NULL, t->alloc, NULL, &sink, &outcome, &error));
		DD_EXPECT_EQ_U64(t, 2, state.allocations);
		lf_decoder_close(decoder);
	}
	dd_free(t->alloc, block, size);

	decoder = NULL;
	DD_EXPECT_OK(t, lf_decoder_create(t->alloc, &decoder));
	lf_decoder_destroy(decoder, t->alloc);
	lf_decoder_destroy(NULL, t->alloc);
	dd_arena_free(&files);
	picture_free(t, &p);
}

/* lf_decode_into with scratch over alloc, into memory the sweep does not count. */
typedef struct into_run
{
	dd_view_u8 png;
	dd_image_slice target;
} into_run;

static dd_status decode_into_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const into_run* run = (const into_run*)ctx;
	lft_file file;
	lf_decode_outcome outcome;
	dd_error error;

	(void)t;
	lft_file_init(&file, run->png);
	memset(&error, 0, sizeof error);
	return lf_decode_into(&file.reader, NULL, alloc, NULL, run->target, &outcome, &error);
}

static void decode_refuse_each(dd_test* t)
{
	picture p;
	dd_arena files;
	dd_memory_file png;
	into_run run;
	uint8_t memory[5 * 3 * 4];

	if (!needs_png(t) || !picture_init(t, &p, 5, 3))
	{
		return;
	}
	lft_scratch_init(&files, t);
	if (encode_png(t, &p, &files, &png))
	{
		run.png = dd_memory_file_bytes(&png);
		memset(&run.target, 0, sizeof run.target);
		run.target.pixels = memory;
		run.target.stride = 20;
		run.target.width = 5;
		run.target.height = 3;
		run.target.format = DD_PIXEL_BGRA8;
		dd_test_refuse_each(t, decode_into_with, &run);
	}
	dd_arena_free(&files);
	picture_free(t, &p);
}

static void unknown_bytes_unsupported(dd_test* t)
{
	static const uint8_t junk[32] = {'n', 'o', 't', ' ', 'a', 'n', ' ', 'i', 'm', 'a', 'g', 'e'};
	lft_file file;
	lf_frame_info frame;
	dd_error error;

	lft_file_init(&file, dd_view_u8_make(junk, sizeof junk));
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, lf_decode_info(&file.reader, NULL, t->alloc, NULL, &frame, &error));
	DD_EXPECT(t, error.text[0] != 0);
	DD_EXPECT(t, lf_can_decode(LF_IMAGE_FORMAT_PSD));
	DD_EXPECT(t, lf_can_decode(LF_IMAGE_FORMAT_PNG) == (LF_HAS_PNG != 0));
}

/* ---- PSD composites, built byte by byte ------------------------------------------------------------------------- */

typedef struct psd_spec
{
	uint32_t mode;
	uint32_t depth;
	uint32_t width;
	uint32_t height;
	/* One per channel: its rows, one after another. */
	const dd_view_u8* planes;
	size_t plane_count;
	dd_view_u8 colour_table;
	/* The image resources section's records, as psd_resource lays one out. */
	dd_view_u8 resources;
	bool packbits;
} psd_spec;

/* An RGB composite of 2 by 2 at 8 bits a channel, stored raw, of the planes given. */
static psd_spec psd_of(const dd_view_u8* planes, size_t count)
{
	psd_spec s;

	memset(&s, 0, sizeof s);
	s.mode = 3;
	s.depth = 8;
	s.width = 2;
	s.height = 2;
	s.planes = planes;
	s.plane_count = count;
	return s;
}

/* An image resource: its signature, id, an empty name and its data, padded to an even length. */
static dd_view_u8 psd_resource(uint32_t id, dd_view_u8 data)
{
	lft_buf b = lft_builder();

	lft_put_text(&b, "8BIM");
	lft_put_be16(&b, id);
	lft_put_be16(&b, 0);
	lft_put_be32(&b, (uint32_t)data.len);
	lft_put(&b, data);
	if (data.len % 2 != 0)
	{
		lft_put_u8(&b, 0);
	}
	return lft_buf_view(&b);
}

/* The file: its header, colour table, resources, an empty layer section, then the composite's planes - raw, or each row
   as PackBits literal runs of at most 128 bytes, every row's run length first. */
static dd_view_u8 make_psd(const psd_spec* s)
{
	const size_t row_bytes = ((size_t)s->width * s->depth + 7) / 8;
	lft_buf b = lft_builder();
	size_t i;
	uint32_t y;
	size_t at;

	lft_put_text(&b, "8BPS");
	lft_put_be16(&b, 1);
	lft_put_zeros(&b, 6);
	lft_put_be16(&b, (uint32_t)s->plane_count);
	lft_put_be32(&b, s->height);
	lft_put_be32(&b, s->width);
	lft_put_be16(&b, s->depth);
	lft_put_be16(&b, s->mode);
	lft_put_be32(&b, (uint32_t)s->colour_table.len);
	lft_put(&b, s->colour_table);
	lft_put_be32(&b, (uint32_t)s->resources.len);
	lft_put(&b, s->resources);
	lft_put_be32(&b, 0);
	lft_put_be16(&b, s->packbits ? 1 : 0);

	if (!s->packbits)
	{
		for (i = 0; i < s->plane_count; ++i)
		{
			lft_put(&b, s->planes[i]);
		}
		return lft_buf_view(&b);
	}

	for (i = 0; i < s->plane_count; ++i)
	{
		for (y = 0; y < s->height; ++y)
		{
			lft_put_be16(&b, (uint32_t)(row_bytes + (row_bytes + 127) / 128));
		}
	}
	for (i = 0; i < s->plane_count; ++i)
	{
		for (y = 0; y < s->height; ++y)
		{
			for (at = 0; at < row_bytes; at += 128)
			{
				const size_t take = row_bytes - at < 128 ? row_bytes - at : 128;
				lft_put_u8(&b, (uint32_t)(take - 1));
				lft_put(&b, dd_view_u8_make(s->planes[i].p + (size_t)y * row_bytes + at, take));
			}
		}
	}
	return lft_buf_view(&b);
}

static void clear_error(dd_error* error)
{
	memset(error, 0, sizeof *error);
}

static void native_psd_preserves_rgb_storage_and_refuses_every_incomplete_plane(dd_test* t)
{
	static const uint8_t expected[] = {90, 50, 10, 100, 60, 20, 0, 0, 110, 70, 30, 120, 80, 40, 0, 0};
	uint32_t pass;

	lft_begin(t);
	for (pass = 0; pass < 2; ++pass)
	{
		const dd_view_u8 planes[3] = {lft_u8s(4, 10, 20, 30, 40), lft_u8s(4, 50, 60, 70, 80),
		                              lft_u8s(4, 90, 100, 110, 120)};
		psd_spec spec = psd_of(planes, 3);
		dd_view_u8 file;
		lfp_capture sink;
		lf_document_outcome outcome;
		dd_error error;
		size_t length;

		spec.packbits = pass == 1;
		file = make_psd(&spec);
		lfp_capture_init(&sink, t);
		clear_error(&error);
		DD_EXPECT_OK(t, lfp_decode_document(t, file, LF_IMAGE_FORMAT_PSD, NULL, &sink, &outcome, &error));
		DD_EXPECT(t, sink.frame_count == 1 && sink.frames[0].frame.storage == LF_DOCUMENT_STORAGE_BGR24);
		DD_EXPECT_BYTES(t, dd_view_u8_make(expected, sizeof expected), lfp_captured_pixels(&sink, 0));
		lfp_capture_free(&sink);

		for (length = 0; length < file.len; ++length)
		{
			lfp_capture failed;
			dd_status status;

			lfp_capture_init(&failed, t);
			clear_error(&error);
			status = lfp_decode_document(t, lft_cut(file, length), LF_IMAGE_FORMAT_PSD, NULL, &failed, &outcome,
			                             &error);
			DD_EXPECT(t, status != DD_OK && error.text[0] != '\0');
			lfp_capture_free(&failed);
		}
	}
	lft_end(t);
}

static void native_psd_keeps_palette_indices_grayscale_and_initialized_bitmap_pixels(dd_test* t)
{
	static const uint8_t indexed_rows[] = {0, 1, 0, 0, 2, 255, 0, 0};
	static const uint8_t bitmap_row[] = {0x80, 0, 0, 0};
	lfp_capture indexed;
	lfp_capture gray;
	lfp_capture bitmap;
	lf_document_outcome outcome;
	dd_error error;
	dd_slice_u8 table;
	dd_view_u8 planes[1];
	psd_spec spec;
	uint32_t i;

	lft_begin(t);
	planes[0] = lft_u8s(4, 0, 1, 2, 255);
	spec = psd_of(planes, 1);
	spec.mode = 2;
	table = lft_dup(lft_zeros(768));
	for (i = 0; i < 256 && table.p != NULL; ++i)
	{
		table.p[i] = (uint8_t)i;
		table.p[i + 256] = (uint8_t)(255 - i);
	}
	spec.colour_table = lft_view(table);
	lfp_capture_init(&indexed, t);
	clear_error(&error);
	DD_EXPECT_OK(t, lfp_decode_document(t, make_psd(&spec), LF_IMAGE_FORMAT_PSD, NULL, &indexed, &outcome, &error));
	DD_EXPECT(t, indexed.frame_count == 1 && indexed.frames[0].frame.storage == LF_DOCUMENT_STORAGE_INDEXED8);
	DD_EXPECT(t, indexed.frame_count == 1 && indexed.frames[0].palette_len > 1 &&
	                 indexed.frames[0].palette[1] == 0xff01fe00u);
	DD_EXPECT_BYTES(t, dd_view_u8_make(indexed_rows, sizeof indexed_rows), lfp_captured_pixels(&indexed, 0));

	spec.mode = 1;
	spec.colour_table = dd_view_u8_make(NULL, 0);
	lfp_capture_init(&gray, t);
	DD_EXPECT_OK(t, lfp_decode_document(t, make_psd(&spec), LF_IMAGE_FORMAT_PSD, NULL, &gray, &outcome, &error));
	DD_EXPECT(t, gray.frame_count == 1 && gray.frames[0].frame.storage == LF_DOCUMENT_STORAGE_GRAY8);
	DD_EXPECT_BYTES(t, lfp_captured_pixels(&indexed, 0), lfp_captured_pixels(&gray, 0));

	spec.mode = 0;
	spec.depth = 1;
	spec.width = 9;
	spec.height = 1;
	planes[0] = lft_u8s(2, 0x80, 0);
	lfp_capture_init(&bitmap, t);
	DD_EXPECT_OK(t, lfp_decode_document(t, make_psd(&spec), LF_IMAGE_FORMAT_PSD, NULL, &bitmap, &outcome, &error));
	DD_EXPECT(t, bitmap.frame_count == 1 && bitmap.frames[0].frame.storage == LF_DOCUMENT_STORAGE_INDEXED1);
	DD_EXPECT(t, bitmap.frame_count == 1 && bitmap.frames[0].palette_len == 2 &&
	                 bitmap.frames[0].palette[0] == 0xffffffffu && bitmap.frames[0].palette[1] == 0xff000000u);
	DD_EXPECT_BYTES(t, dd_view_u8_make(bitmap_row, sizeof bitmap_row), lfp_captured_pixels(&bitmap, 0));

	lfp_capture_free(&bitmap);
	lfp_capture_free(&gray);
	lfp_capture_free(&indexed);
	lft_end(t);
}

/* The planes the RGB cases decode: three of 2 by 2. */
static void rgb_planes(dd_view_u8 planes[3])
{
	planes[0] = lft_u8s(4, 1, 2, 3, 4);
	planes[1] = lft_u8s(4, 5, 6, 7, 8);
	planes[2] = lft_u8s(4, 9, 10, 11, 12);
}

static void psd_rgb_composite_decodes_to_bgrx_raw_and_packbits_alike(dd_test* t)
{
	uint32_t pass;

	lft_begin(t);
	for (pass = 0; pass < 2; ++pass)
	{
		const dd_view_u8 planes[3] = {lft_u8s(4, 10, 20, 30, 40), lft_u8s(4, 50, 60, 70, 80),
		                              lft_u8s(4, 90, 100, 110, 120)};
		psd_spec s = psd_of(planes, 3);
		lfp_sink sink;
		lf_decode_outcome outcome;
		dd_error error;

		s.packbits = pass == 1;
		lfp_sink_init(&sink, t);
		sink.only_bgrx = true;
		clear_error(&error);
		DD_EXPECT_OK(t, lfp_decode(t, make_psd(&s), NULL, &sink, &outcome, &error));
		DD_EXPECT(t, error.text[0] == '\0');
		DD_EXPECT_EQ_U64(t, 2, outcome.frame.width);
		DD_EXPECT_EQ_U64(t, 2, outcome.frame.height);
		DD_EXPECT_EQ_U64(t, 1, sink.calls);
		DD_EXPECT_EQ_U64(t, 2, sink.frame.source_width);
		DD_EXPECT_EQ_U64(t, 1, sink.frame.scale_denominator);
		DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 90, 50, 10, 0));
		DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 100, 60, 20, 0));
		DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 1, 120, 80, 40, 0));
		lfp_sink_free(&sink);
	}
	lft_end(t);
}

static void psd_channels_after_the_third_share_the_fourth_byte(dd_test* t)
{
	dd_view_u8 planes[5];
	psd_spec s;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	planes[0] = lft_u8s(1, 1);
	planes[1] = lft_u8s(1, 2);
	planes[2] = lft_u8s(1, 3);
	planes[3] = lft_u8s(1, 0x0F);
	planes[4] = lft_u8s(1, 0xF0);
	s = psd_of(planes, 5);
	s.width = 1;
	s.height = 1;
	lfp_sink_init(&sink, t);
	sink.only_bgrx = true;
	DD_EXPECT_OK(t, lfp_decode(t, make_psd(&s), NULL, &sink, &outcome, &error));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 3, 2, 1, 0xFF));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void psd_profile_not_srgb_comes_mapped_when_asked_and_as_it_was_otherwise(dd_test* t)
{
	dd_view_u8 planes[3];
	psd_spec s;
	dd_view_u8 file;
	lf_decode_options mapping = lf_decode_options_default();
	lfp_sink mapped;
	lfp_sink plain;
	lf_decode_outcome outcome;
	dd_error error;
	const uint8_t* first;

	/* Display P3's (187, 105, 62), which is sRGB's (200, 100, 50), and its red, past sRGB's, which clips to it. */
	lft_begin(t);
	planes[0] = lft_u8s(2, 187, 255);
	planes[1] = lft_u8s(2, 105, 0);
	planes[2] = lft_u8s(2, 62, 0);
	s = psd_of(planes, 3);
	s.height = 1;
	s.resources = psd_resource(0x040F, lft_icc_display_p3());
	file = make_psd(&s);

	mapping.map_to_srgb = true;
	lfp_sink_init(&mapped, t);
	mapped.only_bgrx = true;
	DD_EXPECT_OK(t, lfp_decode(t, file, &mapping, &mapped, &outcome, &error));
	DD_EXPECT(t, outcome.frame.profile_mapped);
	if (mapped.memory != NULL)
	{
		first = lfp_sink_row(&mapped, 0);
		DD_EXPECT(t, first[0] >= 48 && first[0] <= 52 && first[1] >= 98 && first[1] <= 102 && first[2] >= 198 &&
		                 first[2] <= 202);
	}
	DD_EXPECT(t, lfp_sink_pixel_is(&mapped, 1, 0, 0, 0, 255, 0));

	lfp_sink_init(&plain, t);
	plain.only_bgrx = true;
	DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &plain, &outcome, &error));
	DD_EXPECT(t, !outcome.frame.profile_mapped);
	DD_EXPECT(t, lfp_sink_pixel_is(&plain, 0, 0, 62, 105, 187, 0));
	lfp_sink_free(&plain);
	lfp_sink_free(&mapped);
	lft_end(t);
}

/* Decodes the file into a BGRX sink, which the caller frees. */
static dd_status decode_psd(dd_test* t, const psd_spec* s, lfp_sink* sink, lf_decode_outcome* outcome)
{
	dd_error error;

	lfp_sink_init(sink, t);
	sink->only_bgrx = true;
	clear_error(&error);
	return lfp_decode(t, make_psd(s), NULL, sink, outcome, &error);
}

static void psd_wide_samples_need_both_bytes_in_each_row(dd_test* t)
{
	lft_begin(t);
	for (uint32_t pass = 0; pass < 2; ++pass)
	{
		const dd_view_u8 plane = lft_u8s(8, 0, 0, 0, 255, 128, 128, 255, 255);
		psd_spec s = psd_of(&plane, 1);
		s.mode = 1;
		s.depth = 16;
		s.packbits = pass != 0;
		lfp_sink sink;
		lf_decode_outcome outcome;
		DD_EXPECT_OK(t, decode_psd(t, &s, &sink, &outcome));
		DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 1, 1, 1, 0));
		DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 1, 128, 128, 128, 0));
		DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 1, 255, 255, 255, 0));
		lfp_sink_free(&sink);
		const dd_view_u8 file = make_psd(&s);
		dd_error error = {0};
		lfp_sink_init(&sink, t);
		DD_EXPECT(t, lfp_decode(t, lft_cut(file, file.len - 1), NULL, &sink, &outcome, &error) != DD_OK);
		if (!s.packbits)
		{
			DD_EXPECT_EQ_U64(t, 0, sink.calls);
		}
		lfp_sink_free(&sink);
	}
	lft_end(t);
}

static void psd_grayscale_duotone_bitmap_indexed_and_multichannel_map_from_their_one_plane(dd_test* t)
{
	dd_view_u8 planes[2];
	psd_spec gray;
	psd_spec duotone;
	psd_spec bits;
	psd_spec indexed;
	psd_spec multi;
	dd_slice_u8 table;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	planes[0] = lft_u8s(4, 0, 128, 255, 7);
	gray = psd_of(planes, 1);
	gray.mode = 1;
	DD_EXPECT_OK(t, decode_psd(t, &gray, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 128, 128, 128, 0));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 1, 7, 7, 7, 0));
	lfp_sink_free(&sink);

	/* A duotone's table is not read; its plane is gray. */
	duotone = gray;
	duotone.mode = 8;
	duotone.colour_table = lft_fill(40, 9);
	DD_EXPECT_OK(t, decode_psd(t, &duotone, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 1, 255, 255, 255, 0));
	lfp_sink_free(&sink);

	/* Ten pixels a row in two bytes, a set bit black. */
	planes[0] = lft_u8s(2, 0xA0, 0x40);
	bits = psd_of(planes, 1);
	bits.mode = 0;
	bits.depth = 1;
	bits.width = 10;
	bits.height = 1;
	bits.packbits = true;
	DD_EXPECT_OK(t, decode_psd(t, &bits, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 0, 0, 0, 0));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 255, 255, 255, 0));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 2, 0, 0, 0, 0, 0));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 9, 0, 0, 0, 0, 0));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 8, 0, 255, 255, 255, 0));
	lfp_sink_free(&sink);

	/* Every red, then every green, then every blue. */
	planes[0] = lft_u8s(4, 5, 0, 0, 5);
	indexed = psd_of(planes, 1);
	indexed.mode = 2;
	table = lft_dup(lft_zeros(768));
	lft_poke(table, 5, 200);
	lft_poke(table, 256 + 5, 100);
	lft_poke(table, 512 + 5, 50);
	indexed.colour_table = lft_view(table);
	DD_EXPECT_OK(t, decode_psd(t, &indexed, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 50, 100, 200, 0));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 0, 0, 0, 0));
	lfp_sink_free(&sink);

	/* An indexed image without a full table is not decoded. */
	indexed.colour_table = lft_cut(lft_view(table), 300);
	DD_EXPECT(t, decode_psd(t, &indexed, &sink, &outcome) != DD_OK);
	lfp_sink_free(&sink);

	/* Only the first of a multichannel image's channels is read, into the first byte. */
	planes[0] = lft_fill(4, 9);
	planes[1] = lft_fill(4, 4);
	multi = psd_of(planes, 2);
	multi.mode = 7;
	DD_EXPECT_OK(t, decode_psd(t, &multi, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 9, 0, 0, 0));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void psd_cmyk_and_lab_convert_to_rgb(dd_test* t)
{
	dd_view_u8 planes[4];
	psd_spec cmyk;
	psd_spec lab;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	planes[0] = lft_u8s(4, 0, 255, 0, 100);
	planes[1] = lft_u8s(4, 0, 255, 0, 0);
	planes[2] = lft_u8s(4, 0, 255, 0, 0);
	planes[3] = lft_u8s(4, 0, 0, 255, 0);
	cmyk = psd_of(planes, 4);
	cmyk.mode = 4;
	DD_EXPECT_OK(t, decode_psd(t, &cmyk, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 255, 255, 255, 255));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 0, 0, 0, 255));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 1, 0, 0, 0, 255));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 1, 255, 255, 155, 255));
	lfp_sink_free(&sink);
	{
		const dd_view_u8 wide[] = {lft_fill(8, 0), lft_fill(8, 0), lft_fill(8, 0),
		                           lft_u8s(8, 0, 0, 255, 255, 128, 128, 0, 0)};
		psd_spec spec = psd_of(wide, 4);
		spec.depth = 16;
		spec.mode = 4;
		lfp_capture capture;
		lf_document_outcome doc;
		dd_error error = {0};
		lfp_capture_init(&capture, t);
		DD_EXPECT_OK(t, lfp_decode_document(t, make_psd(&spec), LF_IMAGE_FORMAT_PSD, NULL, &capture, &doc, &error));
		const uint8_t expected[] = {255, 255, 255, 0, 0, 0, 0, 0, 127, 127, 127, 255, 255, 255, 0, 0};
		DD_EXPECT_BYTES(t, dd_view_u8_make(expected, sizeof expected), lfp_captured_pixels(&capture, 0));
		lfp_capture_free(&capture);
	}

	/* L at 100 with a and b at 0 is white; L at 0 is black. */
	planes[0] = lft_u8s(4, 255, 0, 255, 0);
	planes[1] = lft_fill(4, 128);
	planes[2] = lft_fill(4, 128);
	lab = psd_of(planes, 3);
	lab.mode = 9;
	DD_EXPECT_OK(t, decode_psd(t, &lab, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 255, 255, 255, 255));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 0, 0, 0, 255));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void psd_decode_writes_each_rows_pixels_and_nothing_past_them(dd_test* t)
{
	dd_view_u8 planes[3];
	psd_spec s;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	rgb_planes(planes);
	s = psd_of(planes, 3);
	lfp_sink_init(&sink, t);
	sink.only_bgrx = true;
	sink.padding = 8;
	DD_EXPECT_OK(t, lfp_decode(t, make_psd(&s), NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 16, sink.stride);
	DD_EXPECT(t, lfp_sink_padding_untouched(&sink));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 1, 12, 8, 4, 0));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void psd_the_sink_refuses_is_reported_not_decoded(dd_test* t)
{
	dd_view_u8 planes[3];
	psd_spec s;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	rgb_planes(planes);
	s = psd_of(planes, 3);
	lfp_sink_init(&sink, t);
	sink.refuse = true;
	clear_error(&error);
	DD_EXPECT_STATUS(t, DD_REFUSED, lfp_decode(t, make_psd(&s), NULL, &sink, &outcome, &error));
	DD_EXPECT(t, !outcome.truncated);
	DD_EXPECT(t, error.text[0] == '\0');
	DD_EXPECT_EQ_U64(t, 1, sink.calls);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void psd_decode_stops_when_the_sink_asks(dd_test* t)
{
	dd_view_u8 planes[3];
	psd_spec s;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	rgb_planes(planes);
	s = psd_of(planes, 3);
	lfp_sink_init(&sink, t);
	sink.cancel_after = 2;
	clear_error(&error);
	DD_EXPECT_STATUS(t, DD_CANCELLED, lfp_decode(t, make_psd(&s), NULL, &sink, &outcome, &error));
	DD_EXPECT(t, error.text[0] == '\0');
	lfp_sink_free(&sink);
	lft_end(t);
}

static void psd_cut_short_says_so_and_a_malformed_one_does_not(dd_test* t)
{
	dd_view_u8 planes[3];
	psd_spec s;
	dd_view_u8 whole;
	dd_slice_u8 bad_run;
	dd_slice_u8 long_resources;
	size_t cuts[3];
	size_t i;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	rgb_planes(planes);
	s = psd_of(planes, 3);
	whole = make_psd(&s);

	/* Cut in the header, past the signature that names it a PSD and before the sink is asked, and in the pixels
	   after. */
	cuts[0] = 10;
	cuts[1] = 20;
	cuts[2] = whole.len - 1;
	for (i = 0; i < 3; ++i)
	{
		lfp_sink_init(&sink, t);
		clear_error(&error);
		DD_EXPECT(t, lfp_decode(t, lft_cut(whole, cuts[i]), NULL, &sink, &outcome, &error) != DD_OK);
		DD_EXPECT(t, outcome.truncated);
		DD_EXPECT(t, error.text[0] != '\0');
		lfp_sink_free(&sink);
	}

	/* A PackBits run that overfills its row is malformed, not short. */
	s.packbits = true;
	bad_run = lft_dup(make_psd(&s));
	lft_poke(bad_run, bad_run.len - 3, 0x7F);
	lfp_sink_init(&sink, t);
	clear_error(&error);
	DD_EXPECT(t, lfp_decode(t, lft_view(bad_run), NULL, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT(t, !outcome.truncated);
	DD_EXPECT(t, error.text[0] != '\0');
	lfp_sink_free(&sink);

	/* Image resources longer than the file is malformed too: the length is checked, not read past. */
	long_resources = lft_dup(make_psd(&s));
	lft_poke(long_resources, 26 + 4 + 3, 0xFF);
	lfp_sink_init(&sink, t);
	clear_error(&error);
	DD_EXPECT(t, lfp_decode(t, lft_view(long_resources), NULL, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT(t, !outcome.truncated);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void formats_libfiles_does_not_decode_say_so(dd_test* t)
{
	static const uint8_t gif[] = {'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0, 0, 0, 0x2C, 0, 0};
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	DD_EXPECT(t, lf_can_decode(LF_IMAGE_FORMAT_PSD));
	DD_EXPECT(t, !lf_can_decode(LF_IMAGE_FORMAT_GIF));
	DD_EXPECT(t, lf_can_decode(LF_IMAGE_FORMAT_JPEG) == (LF_HAS_JPEG != 0));

	lfp_sink_init(&sink, t);
	clear_error(&error);
	DD_EXPECT(t, lfp_decode(t, dd_view_u8_make(gif, sizeof gif), NULL, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT(t, !outcome.truncated);
	DD_EXPECT(t, error.text[0] != '\0');
	DD_EXPECT_EQ_U64(t, 0, sink.calls);
	lfp_sink_free(&sink);
}

static void reduction_for_a_target_is_the_largest_power_of_two_that_still_covers_it(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, 1, lf_scale_denominator_for(4000, 3000, 0, 0));
	DD_EXPECT_EQ_U64(t, 8, lf_scale_denominator_for(4000, 3000, 500, 375));
	DD_EXPECT_EQ_U64(t, 4, lf_scale_denominator_for(4000, 3000, 501, 375));
	DD_EXPECT_EQ_U64(t, 4, lf_scale_denominator_for(4000, 3000, 1000, 0));
	DD_EXPECT_EQ_U64(t, 2, lf_scale_denominator_for(4000, 3000, 0, 1500));
	DD_EXPECT_EQ_U64(t, 1, lf_scale_denominator_for(4000, 3000, 2001, 10));
	DD_EXPECT_EQ_U64(t, 4, lf_scale_denominator_for(7, 7, 1, 1));
}

static void frame_view_is_the_memory_a_decode_wrote_and_valid_only_where_it_names_pixels(dd_test* t)
{
	uint8_t memory[64];
	lf_frame_info frame;
	dd_image_slice slice;
	dd_image_view view;
	dd_image_view v;

	memset(memory, 0, sizeof memory);
	memset(&frame, 0, sizeof frame);
	frame.width = 4;
	frame.height = 2;
	frame.format = DD_PIXEL_NV12;
	frame.limited_range = true;
	frame.orientation = DD_ORIENTATION_RIGHT_TOP;
	memset(&slice, 0, sizeof slice);
	slice.pixels = memory;
	slice.stride = 8;
	slice.width = 4;
	slice.height = 2;
	slice.format = DD_PIXEL_NV12;

	view = lf_frame_info_view(&frame, slice);
	DD_EXPECT(t, view.pixels == memory && view.stride == 8 && view.width == 4 && view.height == 2);
	DD_EXPECT(t, view.format == DD_PIXEL_NV12 && view.limited_range && view.orientation == DD_ORIENTATION_RIGHT_TOP);
	/* The chroma follows the slice's luma, as a decode writes it. */
	DD_EXPECT(t, view.chroma == memory + 16 && view.chroma_stride == 8 && lf_image_view_valid(&view));

	v = view;
	v.stride = 3;
	DD_EXPECT(t, !lf_image_view_valid(&v));
	v = view;
	v.width = 0;
	DD_EXPECT(t, !lf_image_view_valid(&v));
	v = view;
	v.pixels = NULL;
	DD_EXPECT(t, !lf_image_view_valid(&v));
	/* A chroma plane of its own must hold a row of pairs. */
	v = view;
	v.chroma = memory + 32;
	v.chroma_stride = 2;
	DD_EXPECT(t, !lf_image_view_valid(&v));
	v.chroma_stride = 4;
	DD_EXPECT(t, lf_image_view_valid(&v));

	v = view;
	v.format = DD_PIXEL_RGBX16;
	DD_EXPECT(t, !lf_image_view_valid(&v));
	v.stride = 32;
	DD_EXPECT(t, lf_image_view_valid(&v));
	v.format = (dd_pixel_format)200;
	DD_EXPECT(t, !lf_image_view_valid(&v));
}

static const dd_test_case decode_cases[] = {
	{"info_then_into", info_then_into},
	{"slice_too_small_writes_nothing", slice_too_small_writes_nothing},
	{"sink_refuses_and_stops", sink_refuses_and_stops},
	{"decoder_in_caller_block", decoder_in_caller_block},
	{"decode_refuse_each", decode_refuse_each},
	{"unknown_bytes_unsupported", unknown_bytes_unsupported},
	{"native_psd_preserves_rgb_storage_and_refuses_every_incomplete_plane",
     native_psd_preserves_rgb_storage_and_refuses_every_incomplete_plane},
	{"native_psd_keeps_palette_indices_grayscale_and_initialized_bitmap_pixels",
     native_psd_keeps_palette_indices_grayscale_and_initialized_bitmap_pixels},
	{"psd_rgb_composite_decodes_to_bgrx_raw_and_packbits_alike",
     psd_rgb_composite_decodes_to_bgrx_raw_and_packbits_alike},
	{"psd_channels_after_the_third_share_the_fourth_byte", psd_channels_after_the_third_share_the_fourth_byte},
	{"psd_profile_not_srgb_comes_mapped_when_asked_and_as_it_was_otherwise",
     psd_profile_not_srgb_comes_mapped_when_asked_and_as_it_was_otherwise},
	{"psd_grayscale_duotone_bitmap_indexed_and_multichannel_map_from_their_one_plane",
     psd_grayscale_duotone_bitmap_indexed_and_multichannel_map_from_their_one_plane},
	{"psd_wide_samples_need_both_bytes_in_each_row", psd_wide_samples_need_both_bytes_in_each_row},
	{"psd_cmyk_and_lab_convert_to_rgb", psd_cmyk_and_lab_convert_to_rgb},
	{"psd_decode_writes_each_rows_pixels_and_nothing_past_them",
     psd_decode_writes_each_rows_pixels_and_nothing_past_them},
	{"psd_the_sink_refuses_is_reported_not_decoded", psd_the_sink_refuses_is_reported_not_decoded},
	{"psd_decode_stops_when_the_sink_asks", psd_decode_stops_when_the_sink_asks},
	{"psd_cut_short_says_so_and_a_malformed_one_does_not", psd_cut_short_says_so_and_a_malformed_one_does_not},
	{"formats_libfiles_does_not_decode_say_so", formats_libfiles_does_not_decode_say_so},
	{"reduction_for_a_target_is_the_largest_power_of_two_that_still_covers_it",
     reduction_for_a_target_is_the_largest_power_of_two_that_still_covers_it},
	{"frame_view_is_the_memory_a_decode_wrote_and_valid_only_where_it_names_pixels",
     frame_view_is_the_memory_a_decode_wrote_and_valid_only_where_it_names_pixels},
};

const dd_test_suite lf_decode_suite = {"decode", decode_cases, sizeof decode_cases / sizeof decode_cases[0]};
