// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The fenced file jpeg_reference.h describes: libjpeg-turbo called as its own examples call it, its fatal
// errors leaving it by longjmp to the setjmp guarding each call, so no error comes back through libjpeg's frames as if
// it had succeeded. libjpeg's objects live in the callers' frames, outside the functions that set the jump, so they are
// whole when it lands. What the tests keep comes from their allocator; libjpeg's own working memory is its own, given
// back when each object is destroyed.

#include "jpeg_reference.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>

enum
{
	/* The most rows of one component a raw read returns: its sampling factor times its scaled block size. */
	LFJ_RAW_ROWS = 64,
	LFJ_DESTINATION_BLOCK = 4096
};

/* libjpeg's error manager, and where its fatal errors leave to: the buffer of the guarded call in progress, in its own
   frame. */
typedef struct reference_error
{
	struct jpeg_error_mgr manager;
	jmp_buf* jump;
} reference_error;

static void reference_error_exit(j_common_ptr cinfo)
{
	reference_error* e = (reference_error*)(void*)cinfo->err;
	if (e->jump != NULL)
	{
		longjmp(*e->jump, 1);
	}
	abort();
}

static void reference_quiet(j_common_ptr cinfo)
{
	(void)cinfo;
}

static struct jpeg_error_mgr* error_init(reference_error* e)
{
	struct jpeg_error_mgr* manager = jpeg_std_error(&e->manager);
	e->jump = NULL;
	e->manager.error_exit = reference_error_exit;
	e->manager.output_message = reference_quiet;
	return manager;
}

/* ---- Encoding
   ------------------------------------------------------------------------------------------------------- */

lfj_spec lfj_spec_default(void)
{
	lfj_spec s;

	memset(&s, 0, sizeof s);
	s.width = 37;
	s.height = 23;
	s.components = 3;
	s.h_samp = 2;
	s.v_samp = 2;
	s.adobe = true;
	s.precision = 8;
	s.quality = 85;
	return s;
}

uint32_t lfj_sample_at(const lfj_spec* s, int32_t x, int32_t y, int32_t c)
{
	const uint32_t top = (1u << (uint32_t)s->precision) - 1u;
	const uint32_t base = (uint32_t)(x * 7 + y * 5 + c * 61 + (x > s->width / 2 ? 90 : 0)) % 256u;

	return s->precision == 8 ? base : base * top / 255u;
}

/* A destination that appends what libjpeg writes to the caller's buffer, a block at a time. */
typedef struct buffer_destination
{
	struct jpeg_destination_mgr manager;
	lft_buf* out;
	JOCTET block[LFJ_DESTINATION_BLOCK];
} buffer_destination;

static void destination_init(j_compress_ptr c)
{
	buffer_destination* d = (buffer_destination*)(void*)c->dest;
	d->manager.next_output_byte = d->block;
	d->manager.free_in_buffer = sizeof d->block;
}

static boolean destination_empty(j_compress_ptr c)
{
	buffer_destination* d = (buffer_destination*)(void*)c->dest;
	lft_put(d->out, dd_view_u8_make(d->block, sizeof d->block));
	d->manager.next_output_byte = d->block;
	d->manager.free_in_buffer = sizeof d->block;
	return TRUE;
}

static void destination_term(j_compress_ptr c)
{
	buffer_destination* d = (buffer_destination*)(void*)c->dest;
	lft_put(d->out, dd_view_u8_make(d->block, sizeof d->block - d->manager.free_in_buffer));
}

/* The rows a picture's samples need at each precision, from the caller's allocator. */
typedef struct sample_rows
{
	const dd_allocator* alloc;
	size_t samples;
	JSAMPLE* row8;
	J12SAMPLE* row12;
	J16SAMPLE* row16;
} sample_rows;

static void write_rows(j_compress_ptr c, const lfj_spec* s, const sample_rows* rows)
{
	int32_t x;
	int32_t y;
	int32_t i;

	for (y = 0; y < s->height; ++y)
	{
		for (x = 0; x < s->width; ++x)
		{
			for (i = 0; i < s->components; ++i)
			{
				const uint32_t v = s->sample != NULL ? s->sample(s->sample_ctx, x, y, i) : lfj_sample_at(s, x, y, i);
				const size_t at = (size_t)x * (size_t)s->components + (size_t)i;
				rows->row8[at] = (JSAMPLE)v;
				rows->row12[at] = (J12SAMPLE)v;
				rows->row16[at] = (J16SAMPLE)v;
			}
		}

		if (s->precision <= 8)
		{
			JSAMPROW one[1];
			one[0] = rows->row8;
			(void)jpeg_write_scanlines(c, one, 1);
		}
		else if (s->precision <= 12)
		{
			J12SAMPROW one[1];
			one[0] = rows->row12;
			(void)jpeg12_write_scanlines(c, one, 1);
		}
		else
		{
			J16SAMPROW one[1];
			one[0] = rows->row16;
			(void)jpeg16_write_scanlines(c, one, 1);
		}
	}
}

/* The profile in one APP2 marker, as ICC.1 lays it out: its name, the marker's number and how many there are. */
static void write_profile(j_compress_ptr c, dd_view_u8 icc)
{
	static const uint8_t name[14] = {'I', 'C', 'C', '_', 'P', 'R', 'O', 'F', 'I', 'L', 'E', 0, 1, 1};
	size_t k;

	jpeg_write_m_header(c, JPEG_APP0 + 2, (unsigned int)(sizeof name + icc.len));
	for (k = 0; k < sizeof name; ++k)
	{
		jpeg_write_m_byte(c, name[k]);
	}
	for (k = 0; k < icc.len; ++k)
	{
		jpeg_write_m_byte(c, icc.p[k]);
	}
}

static bool encode_guarded(j_compress_ptr c, reference_error* err, buffer_destination* dest, const lfj_spec* s,
                           const sample_rows* rows)
{
	jmp_buf jump;
	size_t k;

	err->jump = &jump;
	if (setjmp(jump) != 0)
	{
		err->jump = NULL;
		return false;
	}
	jpeg_create_compress(c);
	dest->manager.init_destination = destination_init;
	dest->manager.empty_output_buffer = destination_empty;
	dest->manager.term_destination = destination_term;
	c->dest = &dest->manager;

	c->image_width = (JDIMENSION)s->width;
	c->image_height = (JDIMENSION)s->height;
	c->input_components = s->components;
	c->in_color_space = s->components == 1   ? JCS_GRAYSCALE
	                    : s->components == 4 ? JCS_CMYK
	                    : s->ycbcr           ? JCS_YCbCr
	                                         : JCS_RGB;
	c->data_precision = s->precision;
	jpeg_set_defaults(c);
	if (s->predictor != 0)
	{
		if (s->ycbcr)
		{
			int ci;
			for (ci = 0; ci < c->num_components; ++ci)
			{
				c->comp_info[ci].h_samp_factor = 1;
				c->comp_info[ci].v_samp_factor = 1;
			}
		}
		jpeg_enable_lossless(c, s->predictor, 0);
	}
	else
	{
		jpeg_set_quality(c, s->quality, TRUE);
		if (s->components == 3)
		{
			c->comp_info[0].h_samp_factor = s->h_samp;
			c->comp_info[0].v_samp_factor = s->v_samp;
		}
		if (s->progressive)
		{
			jpeg_simple_progression(c);
		}
	}
	c->write_Adobe_marker = s->adobe ? TRUE : FALSE;
	jpeg_start_compress(c, TRUE);

	for (k = 0; k < s->app1_count; ++k)
	{
		jpeg_write_marker(c, JPEG_APP0 + 1, s->app1[k].p, (unsigned int)s->app1[k].len);
	}
	if (s->icc.len != 0)
	{
		write_profile(c, s->icc);
	}
	write_rows(c, s, rows);
	jpeg_finish_compress(c);
	err->jump = NULL;
	return true;
}

static void sample_rows_free(sample_rows* rows)
{
	if (rows->row8 != NULL)
	{
		dd_free(rows->alloc, rows->row8, rows->samples * sizeof(JSAMPLE));
	}
	if (rows->row12 != NULL)
	{
		dd_free(rows->alloc, rows->row12, rows->samples * sizeof(J12SAMPLE));
	}
	if (rows->row16 != NULL)
	{
		dd_free(rows->alloc, rows->row16, rows->samples * sizeof(J16SAMPLE));
	}
}

bool lfj_encode(const lfj_spec* s, lft_buf* out)
{
	struct jpeg_compress_struct c;
	reference_error err;
	buffer_destination dest;
	sample_rows rows;
	bool ok = false;

	if (s->width <= 0 || s->height <= 0 || s->components <= 0)
	{
		return false;
	}
	rows.alloc = out->alloc;
	rows.samples = (size_t)s->width * (size_t)s->components;
	rows.row8 = (JSAMPLE*)dd_alloc(out->alloc, rows.samples * sizeof(JSAMPLE));
	rows.row12 = (J12SAMPLE*)dd_alloc(out->alloc, rows.samples * sizeof(J12SAMPLE));
	rows.row16 = (J16SAMPLE*)dd_alloc(out->alloc, rows.samples * sizeof(J16SAMPLE));
	if (rows.row8 != NULL && rows.row12 != NULL && rows.row16 != NULL)
	{
		memset(&c, 0, sizeof c);
		memset(&dest, 0, sizeof dest);
		dest.out = out;
		c.err = error_init(&err);
		ok = encode_guarded(&c, &err, &dest, s, &rows);
		jpeg_destroy_compress(&c);
	}
	sample_rows_free(&rows);
	return ok && !out->failed;
}

/* ---- Decoding
   ------------------------------------------------------------------------------------------------------- */

static J_COLOR_SPACE space_of(lfj_space space, J_COLOR_SPACE file_default)
{
	switch (space)
	{
	case LFJ_SPACE_DEFAULT: return file_default;
	case LFJ_SPACE_BGRX: return JCS_EXT_BGRX;
	case LFJ_SPACE_YCBCR: return JCS_YCbCr;
	case LFJ_SPACE_GRAY: return JCS_GRAYSCALE;
	case LFJ_SPACE_CMYK: return JCS_CMYK;
	}
	return file_default;
}

static bool read_rows(j_decompress_ptr d, lfj_reference* out)
{
	const size_t row_samples = (size_t)d->output_width * (size_t)d->out_color_components;
	size_t i;

	out->sample_count = row_samples * (size_t)d->output_height;
	out->samples = (uint16_t*)dd_alloc(out->alloc, out->sample_count * sizeof(uint16_t));
	if (out->samples == NULL)
	{
		return false;
	}
	out->row_size = row_samples * sizeof(uint16_t);
	out->row = dd_alloc(out->alloc, out->row_size);
	if (out->row == NULL)
	{
		return false;
	}

	while (d->output_scanline < d->output_height)
	{
		uint16_t* dst = out->samples + (size_t)d->output_scanline * row_samples;

		if (d->data_precision <= 8)
		{
			JSAMPLE* row = (JSAMPLE*)out->row;
			JSAMPROW one[1];
			one[0] = row;
			(void)jpeg_read_scanlines(d, one, 1);
			for (i = 0; i < row_samples; ++i)
			{
				dst[i] = row[i];
			}
		}
		else if (d->data_precision <= 12)
		{
			J12SAMPLE* row = (J12SAMPLE*)out->row;
			J12SAMPROW one[1];
			one[0] = row;
			(void)jpeg12_read_scanlines(d, one, 1);
			for (i = 0; i < row_samples; ++i)
			{
				dst[i] = (uint16_t)row[i];
			}
		}
		else
		{
			J16SAMPLE* row = (J16SAMPLE*)out->row;
			J16SAMPROW one[1];
			one[0] = row;
			(void)jpeg16_read_scanlines(d, one, 1);
			for (i = 0; i < row_samples; ++i)
			{
				dst[i] = row[i];
			}
		}
	}
	return true;
}

static bool read_raw(j_decompress_ptr d, lfj_reference* out)
{
	const JDIMENSION rows_per_call = (JDIMENSION)(d->max_v_samp_factor * d->min_DCT_v_scaled_size);
	JSAMPROW rows[3][LFJ_RAW_ROWS];
	JSAMPARRAY image[3];
	size_t per_read[3];
	JDIMENSION call = 0;
	size_t c;
	size_t r;

	if (d->num_components != 3)
	{
		return false;
	}
	for (c = 0; c < 3; ++c)
	{
		const jpeg_component_info* comp = &d->comp_info[c];
		per_read[c] = (size_t)comp->v_samp_factor * (size_t)comp->DCT_v_scaled_size;
		if (per_read[c] > LFJ_RAW_ROWS)
		{
			return false;
		}
		out->plane_stride[c] = (size_t)comp->width_in_blocks * (size_t)comp->DCT_h_scaled_size + 16;
		out->plane_size[c] = per_read[c] * (size_t)d->total_iMCU_rows * out->plane_stride[c];
		out->planes[c] = (uint8_t*)dd_alloc(out->alloc, out->plane_size[c]);
		if (out->planes[c] == NULL)
		{
			return false;
		}
		image[c] = rows[c];
	}
	out->chroma_width = d->comp_info[1].downsampled_width;
	out->chroma_height = d->comp_info[1].downsampled_height;
	out->rows_per_read = rows_per_call;

	while (d->output_scanline < d->output_height && call < d->total_iMCU_rows)
	{
		for (c = 0; c < 3; ++c)
		{
			for (r = 0; r < per_read[c]; ++r)
			{
				rows[c][r] = out->planes[c] + ((size_t)call * per_read[c] + r) * out->plane_stride[c];
			}
		}
		(void)jpeg_read_raw_data(d, image, rows_per_call);
		call += 1;
	}
	for (c = 0; c < 3; ++c)
	{
		out->plane_rows[c] = (size_t)call * per_read[c];
	}
	return true;
}

/* The decode a request asks for, with the jump set: libjpeg's errors return here. */
typedef struct decode_request
{
	dd_view_u8 file;
	lfj_space space;
	uint32_t scale;
	bool fancy;
	bool raw;
} decode_request;

static bool decode_guarded(j_decompress_ptr d, reference_error* err, const decode_request* request, lfj_reference* out)
{
	jmp_buf jump;
	bool read;

	err->jump = &jump;
	if (setjmp(jump) != 0)
	{
		err->jump = NULL;
		return false;
	}
	jpeg_create_decompress(d);
	jpeg_mem_src(d, request->file.p, (unsigned long)request->file.len);
	(void)jpeg_read_header(d, TRUE);
	d->out_color_space = space_of(request->space, d->out_color_space);
	d->raw_data_out = request->raw ? TRUE : FALSE;
	d->do_fancy_upsampling = request->fancy ? TRUE : FALSE;
	d->do_block_smoothing = FALSE;
	d->dct_method = JDCT_ISLOW;
	d->scale_num = 1;
	d->scale_denom = request->scale;
	(void)jpeg_start_decompress(d);

	out->width = d->output_width;
	out->height = d->output_height;
	out->components = (uint32_t)d->out_color_components;
	out->precision = d->data_precision;
	out->adobe = d->saw_Adobe_marker != 0;
	read = request->raw ? read_raw(d, out) : read_rows(d, out);
	if (read)
	{
		(void)jpeg_finish_decompress(d);
	}
	err->jump = NULL;
	return read;
}

bool lfj_decode_reference(dd_view_u8 file, lfj_space space, uint32_t scale, bool fancy, bool raw,
                          const dd_allocator* alloc, lfj_reference* out)
{
	struct jpeg_decompress_struct d;
	reference_error err;
	decode_request request;
	bool ok;

	memset(out, 0, sizeof *out);
	out->alloc = alloc;
	request.file = file;
	request.space = space;
	request.scale = scale;
	request.fancy = fancy;
	request.raw = raw;
	memset(&d, 0, sizeof d);
	d.err = error_init(&err);
	ok = decode_guarded(&d, &err, &request, out);
	jpeg_destroy_decompress(&d);
	if (!ok)
	{
		lfj_reference_free(out);
	}
	return ok;
}

void lfj_reference_free(lfj_reference* r)
{
	size_t c;

	if (r->samples != NULL)
	{
		dd_free(r->alloc, r->samples, r->sample_count * sizeof(uint16_t));
	}
	if (r->row != NULL)
	{
		dd_free(r->alloc, r->row, r->row_size);
	}
	for (c = 0; c < 3; ++c)
	{
		if (r->planes[c] != NULL)
		{
			dd_free(r->alloc, r->planes[c], r->plane_size[c]);
		}
		r->planes[c] = NULL;
	}
	r->samples = NULL;
	r->row = NULL;
}

uint32_t lfj_reference_at(const lfj_reference* r, size_t y, size_t i)
{
	return r->samples[y * (size_t)r->width * (size_t)r->components + i];
}

const uint8_t* lfj_reference_plane_row(const lfj_reference* r, size_t c, size_t y)
{
	return r->planes[c] + y * r->plane_stride[c];
}
