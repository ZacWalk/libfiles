// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The fenced file png_reference.h describes: libpng writing a PNG as its manual has it, rows written once a
// pass so interlacing is libpng's own, and its fatal errors leaving it by png_longjmp to the setjmp in its own state.
// libpng's working memory is its own, given back when the write struct is destroyed; what it writes is appended to the
// caller's buffer.

#include "png_reference.h"

#include <setjmp.h>
#include <string.h>

#include <png.h>

lfpng_spec lfpng_spec_default(void)
{
	lfpng_spec s;

	memset(&s, 0, sizeof s);
	s.width = 3;
	s.height = 2;
	s.bit_depth = 8;
	s.colour_type = LFPNG_RGB;
	return s;
}

static void PNGCBAPI write_failed(png_structp png, png_const_charp message)
{
	(void)message;
	png_longjmp(png, 1);
}

static void PNGCBAPI write_quietly(png_structp png, png_const_charp message)
{
	(void)png;
	(void)message;
}

static void PNGCBAPI append(png_structp png, png_bytep data, size_t length)
{
	lft_put((lft_buf*)png_get_io_ptr(png), dd_view_u8_make(data, length));
}

static void PNGCBAPI flush_nothing(png_structp png)
{
	(void)png;
}

static int colour_type_of(lfpng_colour_type type)
{
	switch (type)
	{
	case LFPNG_GRAY: return PNG_COLOR_TYPE_GRAY;
	case LFPNG_RGB: return PNG_COLOR_TYPE_RGB;
	case LFPNG_PALETTE: return PNG_COLOR_TYPE_PALETTE;
	case LFPNG_GRAY_ALPHA: return PNG_COLOR_TYPE_GRAY_ALPHA;
	case LFPNG_RGB_ALPHA: return PNG_COLOR_TYPE_RGB_ALPHA;
	}
	return PNG_COLOR_TYPE_RGB;
}

/* The chunks before the image data, then the rows once for each pass, with the jump set in libpng's state. */
static bool write_guarded(png_structp png, png_infop info, const lfpng_spec* s, const dd_view_u8* rows,
                          size_t row_count)
{
	png_color colours[256];
	png_color_16 transparent;
	size_t i;
	int passes;
	int pass;
	uint32_t y;

	if (setjmp(png_jmpbuf(png)) != 0)
	{
		return false;
	}
	png_set_IHDR(png, info, s->width, s->height, s->bit_depth, colour_type_of(s->colour_type),
	             s->interlaced ? PNG_INTERLACE_ADAM7 : PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
	             PNG_FILTER_TYPE_DEFAULT);

	if (s->palette_count != 0 && s->palette_count <= 256)
	{
		for (i = 0; i < s->palette_count; ++i)
		{
			colours[i].red = s->palette[i].red;
			colours[i].green = s->palette[i].green;
			colours[i].blue = s->palette[i].blue;
		}
		png_set_PLTE(png, info, colours, (int)s->palette_count);
	}
	if (s->palette_alpha_count != 0)
	{
		png_set_tRNS(png, info, s->palette_alpha, (int)s->palette_alpha_count, NULL);
	}
	if (s->has_transparent)
	{
		memset(&transparent, 0, sizeof transparent);
		transparent.red = s->transparent_red;
		transparent.green = s->transparent_green;
		transparent.blue = s->transparent_blue;
		transparent.gray = s->transparent_gray;
		png_set_tRNS(png, info, NULL, 0, &transparent);
	}
	if (s->srgb)
	{
		png_set_sRGB_gAMA_and_cHRM(png, info, PNG_sRGB_INTENT_PERCEPTUAL);
	}
	else if (s->gamma > 0)
	{
		png_set_gAMA(png, info, s->gamma);
	}
	if (s->icc.len != 0)
	{
		png_set_iCCP(png, info, "icc", PNG_COMPRESSION_TYPE_BASE, s->icc.p, (png_uint_32)s->icc.len);
	}

	png_write_info(png, info);
	passes = png_set_interlace_handling(png);
	for (pass = 0; pass < passes; ++pass)
	{
		for (y = 0; y < s->height && y < row_count; ++y)
		{
			png_write_row(png, rows[y].p);
		}
	}
	png_write_end(png, info);
	return true;
}

bool lfpng_write(const lfpng_spec* s, const dd_view_u8* rows, size_t row_count, lft_buf* out)
{
	png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, write_failed, write_quietly);
	png_infop info = NULL;
	bool ok = false;

	if (png == NULL)
	{
		return false;
	}
	info = png_create_info_struct(png);
	if (info != NULL && row_count >= s->height)
	{
		png_set_write_fn(png, out, append, flush_nothing);
		ok = write_guarded(png, info, s, rows, row_count);
	}
	png_destroy_write_struct(&png, &info);
	return ok && !out->failed;
}
