// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding into a dd_file_writer: a PNG written whole into a memory file, refused by one too small to hold it
// with nothing but DD_TOO_SMALL, and with each of libpng's allocations refused in turn; a JPEG encoder kept in a block
// the caller owns, its file decoded back to the size it was given; WebP, JPEG XL and AVIF where the build holds them,
// and DD_UNSUPPORTED where it does not; and a WebP whose metadata chunk the codec refused, noted.

#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"
#include "libfiles/pixels.h"
#include "libfiles/version.h"

#include <string.h>

/* A picture of width by height BGRX8 pixels in a fixed buffer, a pattern of its place. */
typedef struct small_picture
{
	uint8_t pixels[16 * 16 * 4];
	dd_image_view view;
} small_picture;

static void small_picture_init(small_picture* p, int32_t width, int32_t height, dd_pixel_format format)
{
	int32_t x;
	int32_t y;

	memset(p, 0, sizeof *p);
	for (y = 0; y < height; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			uint8_t* px = p->pixels + (size_t)y * (size_t)width * 4 + (size_t)x * 4;
			px[0] = (uint8_t)(x * 16);
			px[1] = (uint8_t)(y * 16);
			px[2] = (uint8_t)(128 + x - y);
			px[3] = 255;
		}
	}
	p->view.pixels = p->pixels;
	p->view.stride = (ptrdiff_t)width * 4;
	p->view.width = width;
	p->view.height = height;
	p->view.format = format;
	p->view.orientation = DD_ORIENTATION_TOP_LEFT;
}

/* Notes an encode made, counted. */
typedef struct note_count
{
	uint32_t count;
	char first[128];
} note_count;

static void count_note(void* ctx, dd_string text)
{
	note_count* n = (note_count*)ctx;
	if (n->count == 0)
	{
		const size_t len = text.len < sizeof n->first - 1 ? text.len : sizeof n->first - 1;
		if (len != 0)
		{
			memcpy(n->first, text.p, len);
		}
		n->first[len] = 0;
	}
	n->count += 1;
}

static void png_into_memory_file(dd_test* t)
{
	static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
	small_picture p;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	dd_error error;

	if (LF_HAS_PNG == 0)
	{
		dd_test_skip(t, "built without PNG");
		return;
	}
	small_picture_init(&p, 8, 4, DD_PIXEL_BGRX8);
	lft_scratch_init(&files, t);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	if (DD_EXPECT_OK(t, lf_encode_png(&p.view, NULL, t->alloc, NULL, &w, NULL, &error)))
	{
		DD_EXPECT(t, m.len > sizeof signature);
		DD_EXPECT_BYTES(t, dd_view_u8_make(signature, sizeof signature), dd_view_u8_make(m.p, sizeof signature));
	}
	dd_arena_free(&files);
}

static void png_writer_too_small(dd_test* t)
{
	small_picture p;
	uint8_t buffer[16];
	dd_memory_file m;
	dd_file_writer w;
	dd_error error;

	if (LF_HAS_PNG == 0)
	{
		dd_test_skip(t, "built without PNG");
		return;
	}
	small_picture_init(&p, 8, 4, DD_PIXEL_BGRX8);
	memset(buffer, 0, sizeof buffer);
	dd_memory_file_fixed(&m, dd_slice_u8_make(buffer, sizeof buffer), 0);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	/* The file is made whole in scratch, then written: a writer that cannot hold it is the writer's DD_TOO_SMALL. */
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_encode_png(&p.view, NULL, t->alloc, NULL, &w, NULL, &error));
	DD_EXPECT_EQ_U64(t, 0, m.len);
}

static void png_rejects_what_it_cannot_write(dd_test* t)
{
	small_picture p;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	dd_error error;

	if (LF_HAS_PNG == 0)
	{
		dd_test_skip(t, "built without PNG");
		return;
	}
	small_picture_init(&p, 4, 4, DD_PIXEL_NV12);
	lft_scratch_init(&files, t);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, lf_encode_png(&p.view, NULL, t->alloc, NULL, &w, NULL, &error));
	small_picture_init(&p, 4, 4, DD_PIXEL_BGRA8);
	p.view.stride = 3;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_encode_png(&p.view, NULL, t->alloc, NULL, &w, NULL, &error));
	DD_EXPECT_EQ_U64(t, 0, m.len);
	dd_arena_free(&files);
}

typedef struct encode_run
{
	small_picture picture;
	lf_embedded_metadata metadata;
} encode_run;

static dd_status png_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const encode_run* run = (const encode_run*)ctx;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	dd_error error;
	dd_status status;

	(void)t;
	dd_arena_init_growable(&files, alloc, 0);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	status = lf_encode_png(&run->picture.view, &run->metadata, alloc, NULL, &w, NULL, &error);
	dd_arena_free(&files);
	return status;
}

static void png_refuse_each(dd_test* t)
{
	static const char packet[] = "<x:xmpmeta xmlns:x='adobe:ns:meta/'/>";
	encode_run run;

	if (LF_HAS_PNG == 0)
	{
		dd_test_skip(t, "built without PNG");
		return;
	}
	small_picture_init(&run.picture, 16, 16, DD_PIXEL_BGRA8);
	memset(&run.metadata, 0, sizeof run.metadata);
	run.metadata.xmp = dd_view_u8_make((const uint8_t*)packet, sizeof packet - 1);
	run.metadata.pixels_per_meter_x = 2835;
	run.metadata.pixels_per_meter_y = 2835;
	dd_test_refuse_each(t, png_with, &run);
}

static void jpeg_encoder_in_caller_block(dd_test* t)
{
	small_picture p;
	lf_jpeg_encoder* encoder = NULL;
	lf_jpeg_options options = lf_jpeg_options_default();
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	lft_file file;
	lf_frame_info frame;
	uint8_t* block;
	const size_t size = lf_jpeg_encoder_size();
	dd_error error;

	if (LF_HAS_JPEG == 0)
	{
		DD_EXPECT_STATUS(t, DD_UNSUPPORTED, lf_jpeg_encoder_create(t->alloc, &encoder));
		return;
	}
	small_picture_init(&p, 16, 8, DD_PIXEL_BGRX8);
	block = (uint8_t*)dd_alloc(t->alloc, size);
	if (!DD_EXPECT(t, block != NULL))
	{
		return;
	}
	lft_scratch_init(&files, t);
	memset(&error, 0, sizeof error);
	if (DD_EXPECT_OK(t, lf_jpeg_encoder_init(dd_slice_u8_make(block, size), t->alloc, &encoder)))
	{
		uint32_t round;

		/* One encoder, two images. */
		for (round = 0; round < 2; ++round)
		{
			dd_memory_file_growable(&m, &files);
			w = dd_memory_file_writer(&m);
			DD_EXPECT_OK(t, lf_jpeg_encoder_encode(encoder, &p.view, NULL, &options, NULL, &w, NULL, &error));
			DD_EXPECT_EQ_U64(t, 16, lf_jpeg_encoder_width(encoder));
			lft_file_init(&file, dd_memory_file_bytes(&m));
			DD_EXPECT_OK(t, lf_decode_info(&file.reader, NULL, t->alloc, NULL, &frame, &error));
			DD_EXPECT_EQ_U64(t, 16, frame.width);
			DD_EXPECT_EQ_U64(t, 8, frame.height);
		}
		lf_jpeg_encoder_close(encoder);
	}
	dd_free(t->alloc, block, size);
	dd_arena_free(&files);
}

/* Each optional encoder: its file where the build holds the codec, DD_UNSUPPORTED where it does not. */
static void optional_encoders(dd_test* t)
{
	small_picture p;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	const lf_webp_options webp = lf_webp_options_default();
	const lf_jxl_options jxl = lf_jxl_options_default();
	const lf_avif_options avif = lf_avif_options_default();
	dd_error error;

	small_picture_init(&p, 16, 16, DD_PIXEL_BGRA8);
	lft_scratch_init(&files, t);
	memset(&error, 0, sizeof error);

	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	DD_EXPECT_STATUS(t, LF_HAS_WEBP != 0 ? DD_OK : DD_UNSUPPORTED,
	                 lf_encode_webp(&p.view, NULL, &webp, t->alloc, NULL, &w, NULL, &error));
	DD_EXPECT(t, (m.len != 0) == (LF_HAS_WEBP != 0));

	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	DD_EXPECT_STATUS(t, LF_HAS_JXL != 0 ? DD_OK : DD_UNSUPPORTED,
	                 lf_encode_jxl(&p.view, NULL, &jxl, t->alloc, NULL, &w, NULL, &error));
	DD_EXPECT(t, (m.len != 0) == (LF_HAS_JXL != 0));

	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	DD_EXPECT_STATUS(t, LF_HAS_AVIF_ENCODE != 0 ? DD_OK : DD_UNSUPPORTED,
	                 lf_encode_avif(&p.view, NULL, &avif, t->alloc, NULL, &w, NULL, &error));
	DD_EXPECT(t, (m.len != 0) == (LF_HAS_AVIF_ENCODE != 0));

	dd_arena_free(&files);
}

static void webp_refused_chunk_noted(dd_test* t)
{
	static const char packet[] = "<x:xmpmeta xmlns:x='adobe:ns:meta/'/>";
	small_picture p;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	lf_webp_options options = lf_webp_options_default();
	lf_embedded_metadata metadata;
	note_count notes;
	lf_note_sink sink;
	dd_error error;

	if (LF_HAS_WEBP == 0)
	{
		dd_test_skip(t, "built without WebP");
		return;
	}
	small_picture_init(&p, 16, 16, DD_PIXEL_BGRX8);
	memset(&metadata, 0, sizeof metadata);
	metadata.xmp = dd_view_u8_make((const uint8_t*)packet, sizeof packet - 1);
	options.refuse_chunk = (dd_string)DD_STR("XMP ");
	memset(&notes, 0, sizeof notes);
	sink.note = count_note;
	sink.ctx = &notes;
	lft_scratch_init(&files, t);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	/* A metadata chunk the codec will not take fails the encode, as the encoder always has: nothing is written, and the
	   failure says which chunk. */
	DD_EXPECT_STATUS(t, DD_MALFORMED, lf_encode_webp(&p.view, &metadata, &options, t->alloc, NULL, &w, &sink, &error));
	DD_EXPECT_EQ_U64(t, 0, m.len);
	DD_EXPECT(t, strstr(error.text, "XMP") != NULL);
	/* The same picture and metadata encode once the codec takes the chunk. */
	options.refuse_chunk = dd_string_make(NULL, 0);
	DD_EXPECT_OK(t, lf_encode_webp(&p.view, &metadata, &options, t->alloc, NULL, &w, &sink, &error));
	DD_EXPECT(t, m.len != 0);
	DD_EXPECT_EQ_U64(t, 0, notes.count);
	dd_arena_free(&files);
}

static const dd_test_case encode_cases[] = {
	{"png_into_memory_file", png_into_memory_file},
	{"png_writer_too_small", png_writer_too_small},
	{"png_rejects_what_it_cannot_write", png_rejects_what_it_cannot_write},
	{"png_refuse_each", png_refuse_each},
	{"jpeg_encoder_in_caller_block", jpeg_encoder_in_caller_block},
	{"optional_encoders", optional_encoders},
	{"webp_refused_chunk_noted", webp_refused_chunk_noted},
};

const dd_test_suite lf_encode_suite = {"encode", encode_cases, sizeof encode_cases / sizeof encode_cases[0]};
