// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: libfiles_png alone, as fast-draw and zpilot link it: a PNG encoded from BGRA pixels into a memory file, with
// libpng's memory from the caller's allocator, each allocation refused in turn, and a writer too small for the file; a
// turned view given an EXIF of its orientation; an HDR picture's chunks made without libfiles' HDR mapping; and a view
// that is not valid refused, saying why. Its own program, linked to libfiles::png and nothing else of libfiles.

#include "dd_test.h"

#include "libfiles/encode.h"
#include "libfiles/pixels.h"

#include <string.h>

static const uint8_t png_signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};

typedef struct picture
{
	uint8_t pixels[8 * 8 * 4];
	dd_image_view view;
} picture;

static void picture_init(picture* p)
{
	size_t i;
	for (i = 0; i < sizeof p->pixels; ++i)
	{
		p->pixels[i] = (uint8_t)(i * 13);
	}
	memset(&p->view, 0, sizeof p->view);
	p->view.pixels = p->pixels;
	p->view.stride = 8 * 4;
	p->view.width = 8;
	p->view.height = 8;
	p->view.format = DD_PIXEL_BGRA8;
	p->view.orientation = DD_ORIENTATION_TOP_LEFT;
}

static dd_status encode_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const picture* p = (const picture*)ctx;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	dd_error error;
	dd_status status;

	dd_arena_init_growable(&files, alloc, 0);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	status = lf_encode_png(&p->view, NULL, alloc, NULL, &w, NULL, &error);
	if (status == DD_OK &&
	    !dd_test_expect(t, m.len > 8 && memcmp(m.p, png_signature, 8) == 0, "a PNG's signature", __FILE__, __LINE__))
	{
		status = DD_MALFORMED;
	}
	dd_arena_free(&files);
	return status;
}

static void encodes_alone(dd_test* t)
{
	picture p;
	picture_init(&p);
	DD_EXPECT_OK(t, encode_with(t, t->alloc, &p));
}

static void refuse_each(dd_test* t)
{
	picture p;
	picture_init(&p);
	dd_test_refuse_each(t, encode_with, &p);
}

static void writer_too_small(dd_test* t)
{
	picture p;
	uint8_t buffer[32];
	dd_memory_file m;
	dd_file_writer w;
	dd_error error;

	picture_init(&p);
	dd_memory_file_fixed(&m, dd_slice_u8_make(buffer, sizeof buffer), 0);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_encode_png(&p.view, NULL, t->alloc, NULL, &w, NULL, &error));
	DD_EXPECT_EQ_U64(t, 0, m.len);
}

/* Whether a PNG holds a chunk of the type. */
static bool has_chunk(dd_view_u8 png, const char* type)
{
	size_t at = 8;

	while (at + 12 <= png.len)
	{
		const size_t length = (size_t)png.p[at] << 24 | (size_t)png.p[at + 1] << 16 | (size_t)png.p[at + 2] << 8 |
		                      png.p[at + 3];

		if (memcmp(png.p + at + 4, type, 4) == 0)
		{
			return true;
		}
		at += 12 + length;
	}
	return false;
}

/* A view shown turned is written with an EXIF holding its orientation alone, there being none else to write. */
static void turned_view_is_given_an_exif_of_its_orientation(dd_test* t)
{
	picture p;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	dd_error error;

	picture_init(&p);
	p.view.orientation = DD_ORIENTATION_RIGHT_TOP;
	DD_EXPECT(t, lf_image_view_valid(&p.view));
	dd_arena_init_growable(&files, t->alloc, 0);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	if (DD_EXPECT_OK(t, lf_encode_png(&p.view, NULL, t->alloc, NULL, &w, NULL, &error)))
	{
		DD_EXPECT(t, m.len > 8 && memcmp(m.p, png_signature, 8) == 0);
		DD_EXPECT(t, has_chunk(dd_memory_file_bytes(&m), "eXIf"));
	}
	dd_arena_free(&files);
}

/* An HDR picture's description becomes its cICP chunk, made by libfiles_png without libfiles' HDR mapping. */
static void encodes_an_hdr_picture_without_libfiles_hdr_mapping(dd_test* t)
{
	uint8_t wide[2 * 2 * 8];
	lf_embedded_metadata metadata;
	dd_image_view view;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	dd_error error;

	memset(wide, 0x40, sizeof wide);
	memset(&view, 0, sizeof view);
	view.pixels = wide;
	view.stride = 16;
	view.width = 2;
	view.height = 2;
	view.format = DD_PIXEL_RGBA16;
	view.orientation = DD_ORIENTATION_TOP_LEFT;
	memset(&metadata, 0, sizeof metadata);
	metadata.has_hdr = true;
	dd_arena_init_growable(&files, t->alloc, 0);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	if (DD_EXPECT_OK(t, lf_encode_png(&view, &metadata, t->alloc, NULL, &w, NULL, &error)))
	{
		DD_EXPECT(t, m.len > 8 && memcmp(m.p, png_signature, 8) == 0);
		DD_EXPECT(t, has_chunk(dd_memory_file_bytes(&m), "cICP"));
	}
	dd_arena_free(&files);
}

/* A view that is not valid is refused, the writer untouched, and the refusal says why. */
static void refuses_a_view_that_is_not_valid_saying_why(dd_test* t)
{
	dd_image_view empty;
	uint8_t buffer[64];
	dd_memory_file m;
	dd_file_writer w;
	dd_error error;

	memset(&empty, 0, sizeof empty);
	DD_EXPECT(t, !lf_image_view_valid(&empty));
	dd_memory_file_fixed(&m, dd_slice_u8_make(buffer, sizeof buffer), 0);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_encode_png(&empty, NULL, t->alloc, NULL, &w, NULL, &error));
	DD_EXPECT(t, error.text[0] != '\0');
	DD_EXPECT_EQ_U64(t, 0, m.len);
	DD_EXPECT(t, dd_status_name(DD_MALFORMED).len != 0);
}

static const dd_test_case png_standalone_cases[] = {
	{"encodes_alone", encodes_alone},
	{"refuse_each", refuse_each},
	{"writer_too_small", writer_too_small},
	{"turned_view_is_given_an_exif_of_its_orientation", turned_view_is_given_an_exif_of_its_orientation},
	{"encodes_an_hdr_picture_without_libfiles_hdr_mapping", encodes_an_hdr_picture_without_libfiles_hdr_mapping},
	{"refuses_a_view_that_is_not_valid_saying_why", refuses_a_view_that_is_not_valid_saying_why},
};

static const dd_test_suite png_standalone_suite = {"png_standalone", png_standalone_cases,
                                                   sizeof png_standalone_cases / sizeof png_standalone_cases[0]};

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {&png_standalone_suite};
	return dd_test_main(argc, argv, suites, 1);
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"
