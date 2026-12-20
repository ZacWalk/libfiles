// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Decoding a JPEG with libjpeg-turbo - baseline, extended and progressive, lossless up to 16 bits, in YCbCr,
// RGB, grayscale, CMYK and YCCK - reduced by 2, 4 or 8 while it decodes when the caller shows it smaller, to B8G8R8X8,
// or to NV12 for a GPU to convert; and a JPEG as a native document, its rows as BGR or grey with the metadata its
// markers carry. A fenced adapter to libjpeg-turbo: libjpeg allocates its own working memory, which closing the
// decompressor gives back, and its fatal errors leave it by longjmp to a setjmp guarding the call in progress.

#include "decode_internal.h"

#include "document_internal.h"
#include "libfiles/scan.h"
#include "pixels_internal.h"
#include "scan_internal.h"
#include "write_internal.h"

#include <stdio.h>

#include <jpeglib.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Rows asked of libjpeg at a time. NV12's raw reads must take a whole iMCU row at once, so the sampling that path
   accepts is capped against this. */
enum
{
	jpeg_max_chunk = 2 * DCTSIZE,
	/* Bytes read from a file that is not resident, a block at a time. */
	jpeg_stream_block = 64 * 1024
};

/* Where DD_PIXEL_BGRX8 keeps each colour, as libjpeg-turbo's JCS_EXT_BGRX writes it. */
enum
{
	jpeg_bgrx_blue = 0,
	jpeg_bgrx_green = 1,
	jpeg_bgrx_red = 2
};

/* The decompressor and what its callbacks read through, in memory its holder gives: a decoder's block keeps one between
   images, and a document read makes one in its scratch. */
struct lf_jpeg_state
{
	struct jpeg_decompress_struct dinfo;
	struct jpeg_error_mgr jerr;
	struct jpeg_source_mgr source;
	bool created;
	/* Where a read's block comes from: the scratch of the call in progress. */
	dd_arena* arena;
	/* A file that is not resident is read a block at a time, from next. */
	lf_file* file;
	uint64_t next;
	dd_slice_u8 block;
	/* The data ran out, and libjpeg was given an end of image in its place. */
	bool ended;
	bool suspend_at_eof;
	/* A document read's warnings go to its sink; a decode's to the decode's. */
	lf_document_decode* document;
	lf_decode_context* decode;
	/* Where libjpeg's fatal errors leave to: the setjmp that guards the call in progress. */
	jmp_buf* jump;
	char message[JMSG_LENGTH_MAX];
};

size_t lf_jpeg_state_size(void)
{
	return (sizeof(struct lf_jpeg_state) + 7u) & ~(size_t)7u;
}

/* libjpeg's fatal errors: the message is formatted, and the call in progress is left by longjmp to the setjmp guarding
   it. */
static void jpeg_error_exit(j_common_ptr info)
{
	lf_jpeg_state* s = (lf_jpeg_state*)info->client_data;

	(*info->err->format_message)(info, s->message);
	longjmp(*s->jump, 1);
}

/* Warnings: a decode keeps none, and a document read gives each to its sink. */
static void jpeg_output_message(j_common_ptr info)
{
	const lf_jpeg_state* s = (const lf_jpeg_state*)info->client_data;

	if (s->document != NULL)
	{
		char message[JMSG_LENGTH_MAX];

		memset(message, 0, sizeof message);
		(*info->err->format_message)(info, message);
		lf_document_warn(s->document, dd_string_cstr(message));
	}
}

static void jpeg_source_noop(j_decompress_ptr d)
{
	(void)d;
}

/* The next block of a file that is not resident. At the end, an end-of-image marker returned as a suspension: libjpeg
   stops at the rows it has, or takes the marker on its next read and fills what is missing. */
static boolean jpeg_fill_input_buffer(j_decompress_ptr d)
{
	static const JOCTET end_of_image[] = {0xFF, JPEG_EOI};
	lf_jpeg_state* s = (lf_jpeg_state*)d->client_data;

	if (s->file != NULL && s->next < s->file->size && lf_file_ok(s->file))
	{
		const uint64_t remaining = s->file->size - s->next;
		const size_t n = remaining < (uint64_t)s->block.len ? (size_t)remaining : s->block.len;

		lf_file_read(s->file, s->next, lf_slice_u8_make(s->block.p, n));
		if (lf_file_ok(s->file))
		{
			s->next += n;
			d->src->next_input_byte = s->block.p;
			d->src->bytes_in_buffer = n;
			return TRUE;
		}
	}

	s->ended = true;
	d->src->next_input_byte = end_of_image;
	d->src->bytes_in_buffer = sizeof end_of_image;
	return s->suspend_at_eof ? FALSE : TRUE;
}

static void jpeg_skip_input_data(j_decompress_ptr d, long num_bytes)
{
	lf_jpeg_state* s = (lf_jpeg_state*)d->client_data;
	/* libjpeg's callback spells num_bytes as long: it is converted at once. */
	const int64_t wanted = num_bytes;
	size_t skip;
	size_t in_buffer;

	if (wanted <= 0)
	{
		return;
	}
	skip = (size_t)wanted;
	in_buffer = skip < d->src->bytes_in_buffer ? skip : d->src->bytes_in_buffer;
	d->src->next_input_byte += in_buffer;
	d->src->bytes_in_buffer -= in_buffer;

	/* A skip past the block continues in the file. */
	if (s->file != NULL && skip > in_buffer)
	{
		const uint64_t ahead = (uint64_t)(skip - in_buffer);
		const uint64_t room = s->file->size - s->next;

		s->next += ahead < room ? ahead : room;
	}
}

static bool jpeg_state_block(lf_jpeg_state* s)
{
	if (s->block.p == NULL)
	{
		s->block = dd_arena_bytes(s->arena, jpeg_stream_block);
	}
	return s->block.p != NULL;
}

/* A decompressor in s - zeroed memory of lf_jpeg_state_size() bytes - with its source and error handling set up: the
   state libjpeg's calls read and report through. A failure's message is in s. */
static dd_status jpeg_state_init(lf_jpeg_state* s)
{
	jmp_buf jump;

	s->suspend_at_eof = true;
	s->dinfo.err = jpeg_std_error(&s->jerr);
	s->jerr.error_exit = jpeg_error_exit;
	s->jerr.output_message = jpeg_output_message;
	s->dinfo.client_data = s;

	s->jump = &jump;
	if (setjmp(jump) != 0)
	{
		jpeg_destroy_decompress(&s->dinfo);
		s->jump = NULL;
		return DD_NO_MEMORY;
	}

	jpeg_create_decompress(&s->dinfo);
	s->created = true;
	s->dinfo.client_data = s;
	s->dinfo.src = &s->source;
	s->source.init_source = jpeg_source_noop;
	s->source.fill_input_buffer = jpeg_fill_input_buffer;
	s->source.skip_input_data = jpeg_skip_input_data;
	s->source.resync_to_restart = jpeg_resync_to_restart;
	s->source.term_source = jpeg_source_noop;

	/* libjpeg discards APPn segments unless asked; APP1 holds the EXIF orientation. */
	jpeg_save_markers(&s->dinfo, JPEG_APP0 + 1, 0xFFFF);
	s->jump = NULL;
	return DD_OK;
}

void lf_jpeg_state_close(lf_jpeg_state* state)
{
	if (state != NULL && state->created)
	{
		jpeg_destroy_decompress(&state->dinfo);
		state->created = false;
	}
}

/* NV12 has one chroma pair for each 2 by 2 luma block, so each chroma axis must be at full or half resolution for a
   whole number of samples to average into it, and Cb and Cr must match, since one set of factors indexes both. The raw
   reads take jpeg_max_chunk rows at a time, and libjpeg refuses one shorter than an iMCU row, so a vertical sampling
   factor above 2 decodes as BGRX. */
static bool jpeg_can_write_nv12(const struct jpeg_decompress_struct* d)
{
	const jpeg_component_info* luma;
	const jpeg_component_info* cb;
	const jpeg_component_info* cr;

	if (d->jpeg_color_space != JCS_YCbCr || d->num_components != 3 || d->data_precision != 8 || d->comp_info == NULL)
	{
		return false;
	}
	luma = &d->comp_info[0];
	cb = &d->comp_info[1];
	cr = &d->comp_info[2];
	if (cb->h_samp_factor != cr->h_samp_factor || cb->v_samp_factor != cr->v_samp_factor)
	{
		return false;
	}
	if (luma->v_samp_factor * DCTSIZE > (int)jpeg_max_chunk)
	{
		return false;
	}
	return (luma->h_samp_factor == cb->h_samp_factor || luma->h_samp_factor == cb->h_samp_factor * 2) &&
	       (luma->v_samp_factor == cb->v_samp_factor || luma->v_samp_factor == cb->v_samp_factor * 2);
}

static uint64_t jpeg_round_up(uint64_t value, uint64_t to)
{
	return to > 0 ? (value + to - 1) / to * to : value;
}

/* What one whole-image coefficient array holds for the stream whose header has been read: always at full resolution,
   since a reduced decode reduces the transform's output, never the coefficients it reads. Nothing for a lossless
   stream, whose data units are single samples. */
static uint64_t jpeg_coefficient_bytes(const struct jpeg_decompress_struct* d)
{
	uint64_t result = 0;
	size_t components;
	size_t ci;

	if (d->comp_info == NULL || d->num_components <= 0 || d->block_size != DCTSIZE)
	{
		return 0;
	}
	/* jdcoefct pads the array to a whole number of sampling blocks each way. */
	components = (size_t)d->num_components;
	for (ci = 0; ci < components; ++ci)
	{
		const jpeg_component_info* comp = &d->comp_info[ci];

		result += jpeg_round_up(comp->width_in_blocks, (uint64_t)comp->h_samp_factor) *
		          jpeg_round_up(comp->height_in_blocks, (uint64_t)comp->v_samp_factor) * sizeof(JBLOCK);
	}
	return result;
}

/* True when the stream must be buffered whole before a row comes out: a progressive or non-interleaved one. The test
   jdinput applies before jdmaster asks for whole-image arrays. */
static bool jpeg_buffers_whole_image(const struct jpeg_decompress_struct* d)
{
	return d->progressive_mode || d->comps_in_scan < d->num_components;
}

/* The TIFF stream of the last EXIF block libjpeg kept, or nothing. */
static dd_view_u8 jpeg_last_exif_block(const struct jpeg_decompress_struct* d)
{
	dd_view_u8 block = dd_view_u8_make(NULL, 0);
	jpeg_saved_marker_ptr m;

	for (m = d->marker_list; m != NULL; m = m->next)
	{
		if (m->marker != JPEG_APP0 + 1 || m->data_length < 6 || memcmp(m->data, "Exif\0\0", 6) != 0)
		{
			continue;
		}
		block = dd_view_u8_make(m->data + 6, m->data_length - 6);
	}
	return block;
}

static void jpeg_clear_rows(const lf_frame_memory* out, uint32_t first, uint32_t end, size_t row_bytes)
{
	uint32_t y;

	for (y = first; y < end; ++y)
	{
		memset(lf_frame_row(out, y), 0, row_bytes);
	}
}

static void jpeg_clear_chroma_rows(const lf_frame_memory* out, uint32_t first, uint32_t end, size_t row_bytes)
{
	uint32_t y;

	for (y = first; y < end; ++y)
	{
		memset(lf_frame_chroma_row(out, y), 0, row_bytes);
	}
}

/* B8G8R8X8 a chunk of rows at a time, the rows the data never reached cleared. The rows libjpeg produced. */
static uint32_t jpeg_read_bgrx(lf_decode_context* context, struct jpeg_decompress_struct* d, const lf_frame_memory* out)
{
	uint32_t y = 0;
	const uint32_t cy = d->output_height;
	const uint32_t cx = d->output_width;
	const int precision = d->data_precision;
	JSAMPROW rows[jpeg_max_chunk];

	/* 12- and 16-bit scans come out of their own entry points with a wider sample, so they are read into scratch rows
	   and scaled down into the 8-bit output. */
	const bool wide = precision > 8;
	const uint32_t wide_max = wide ? (1u << (uint32_t)precision) - 1u : 1u;
	const uint32_t components = (uint32_t)d->out_color_components;
	const uint32_t row_samples = cx * components;
	uint16_t* scratch = NULL;
	uint16_t* wide_rows[jpeg_max_chunk];

	if (wide)
	{
		scratch = (uint16_t*)dd_arena_alloc(context->scratch, (size_t)row_samples * jpeg_max_chunk * sizeof *scratch,
		                                    _Alignof(uint16_t));
		if (scratch == NULL)
		{
			return 0;
		}
	}

	while (y < cy)
	{
		uint32_t chunk;
		uint32_t read = 0;
		uint32_t i;

		if (lf_decode_cancelled(context))
		{
			break;
		}
		chunk = cy - y < (uint32_t)jpeg_max_chunk ? cy - y : (uint32_t)jpeg_max_chunk;
		for (i = 0; i < chunk; i++)
		{
			rows[i] = lf_frame_row(out, y + i);
		}

		if (wide)
		{
			for (i = 0; i < chunk; i++)
			{
				wide_rows[i] = scratch + (size_t)row_samples * i;
			}
			read = precision <= 12 ? jpeg12_read_scanlines(d, (J12SAMPARRAY)wide_rows, chunk)
			                       : jpeg16_read_scanlines(d, wide_rows, chunk);
			for (i = 0; i < read; i++)
			{
				const uint16_t* const src = wide_rows[i];
				uint8_t* const dst = rows[i];

				if (components == 1)
				{
					uint32_t x;

					for (x = 0; x < cx; x++)
					{
						const uint8_t v = (uint8_t)(((uint32_t)src[x] * 255u + wide_max / 2u) / wide_max);

						dst[x * 4 + 0] = v;
						dst[x * 4 + 1] = v;
						dst[x * 4 + 2] = v;
						dst[x * 4 + 3] = 0xff;
					}
				}
				else
				{
					uint32_t n;

					for (n = 0; n < row_samples; n++)
					{
						dst[n] = (uint8_t)(((uint32_t)src[n] * 255u + wide_max / 2u) / wide_max);
					}
				}
			}
		}
		else
		{
			read = jpeg_read_scanlines(d, rows, chunk);

			/* Grayscale arrives a byte a pixel and is spread in place, from the end. */
			if (components == 1)
			{
				for (i = 0; i < read; ++i)
				{
					uint8_t* const row = rows[i];
					uint32_t x;

					for (x = cx; x-- > 0;)
					{
						const uint8_t value = row[x];

						row[x * 4 + 0] = value;
						row[x * 4 + 1] = value;
						row[x * 4 + 2] = value;
						row[x * 4 + 3] = 0xff;
					}
				}
			}
		}

		if (read == 0)
		{
			break;
		}

		if (d->out_color_space == JCS_CMYK)
		{
			/* Adobe stores CMYK inverted, 255 meaning no ink; without its marker the values are direct, and inverted
			   here. */
			const bool adobe = d->saw_Adobe_marker != 0;
			uint32_t yy;

			for (yy = 0; yy < read; yy++)
			{
				uint8_t* const row = rows[yy];
				uint32_t x;

				for (x = 0; x < cx; x++)
				{
					const uint32_t xx = x * 4;
					const uint32_t c = adobe ? row[xx + 0] : 255u - row[xx + 0];
					const uint32_t m = adobe ? row[xx + 1] : 255u - row[xx + 1];
					const uint32_t ye = adobe ? row[xx + 2] : 255u - row[xx + 2];
					const uint32_t k = adobe ? row[xx + 3] : 255u - row[xx + 3];

					row[xx + jpeg_bgrx_red] = (uint8_t)((c * k + 127u) / 255u);
					row[xx + jpeg_bgrx_green] = (uint8_t)((m * k + 127u) / 255u);
					row[xx + jpeg_bgrx_blue] = (uint8_t)((ye * k + 127u) / 255u);
					row[xx + 3] = 0;
				}
			}
		}
		y += read;
	}

	jpeg_clear_rows(out, y, cy, (size_t)4 * cx);
	return y;
}

/* One iMCU row's chroma, averaged down to a pair a 2 by 2 block where a plane holds more, written to the chroma rows
   the luma rows from y take. */
static void jpeg_write_chroma(const lf_frame_memory* out, JSAMPROW* pu, JSAMPROW* pv, uint32_t y, uint32_t read,
                              uint32_t cy_div2, uint32_t cx_div2, uint32_t taps_x, uint32_t taps_y)
{
	const uint32_t taps = taps_x * taps_y;
	/* Each call returns one iMCU row: at 1:8, a source with no vertical subsampling gives a single luma row and a
	   single chroma row. A chroma pair starts on an even luma row, so a call starting on an odd one adds none, and one
	   holding fewer than taps_y chroma rows averages the rows it has rather than reading scratch it did not fill. */
	const uint32_t chroma_lines = read * taps_y / 2;
	uint32_t yy;

	for (yy = y & 1u; yy < read && y + yy < cy_div2; yy += 2)
	{
		const uint32_t src_row = ((y + yy) / 2) * taps_y - y * taps_y / 2;
		uint8_t* puvp;
		uint32_t xx;

		if (src_row >= chroma_lines)
		{
			break;
		}
		puvp = lf_frame_chroma_row(out, (y + yy) / 2);
		if (taps == 1)
		{
			const uint8_t* const pup = pu[src_row];
			const uint8_t* const pvp = pv[src_row];

			for (xx = 0; xx < cx_div2; xx += 2)
			{
				puvp[xx + 0] = pup[xx / 2];
				puvp[xx + 1] = pvp[xx / 2];
			}
		}
		else
		{
			const uint32_t rows = taps_y < chroma_lines - src_row ? taps_y : chroma_lines - src_row;
			const uint32_t n = taps_x * rows;

			for (xx = 0; xx < cx_div2; xx += 2)
			{
				const uint32_t src_col = (xx / 2) * taps_x;
				uint32_t u_sum = 0;
				uint32_t v_sum = 0;
				uint32_t sy;

				for (sy = 0; sy < rows; sy++)
				{
					const uint8_t* const pup = pu[src_row + sy];
					const uint8_t* const pvp = pv[src_row + sy];
					uint32_t sx;

					for (sx = 0; sx < taps_x; sx++)
					{
						u_sum += pup[src_col + sx];
						v_sum += pvp[src_col + sx];
					}
				}
				puvp[xx + 0] = (uint8_t)((u_sum + n / 2) / n);
				puvp[xx + 1] = (uint8_t)((v_sum + n / 2) / n);
			}
		}
	}
}

/* NV12 from libjpeg's raw planes: the luma rows as they are, the chroma averaged down to one pair a 2 by 2 block where
   a plane holds more. The rows the data never reached are cleared. */
static uint32_t jpeg_read_nv12(lf_decode_context* context, struct jpeg_decompress_struct* d, const lf_frame_memory* out)
{
	const uint32_t cx = d->output_width;
	const uint32_t cy = d->output_height;
	const uint32_t ucx = d->comp_info[1].downsampled_width;
	const uint32_t ucy = d->comp_info[1].downsampled_height;

	/* A 4:2:0 axis needs one sample an output pair; a full resolution one, two averaged. */
	const uint32_t taps_x = 2 * ucx / cx > 1 ? 2 * ucx / cx : 1;
	const uint32_t taps_y = 2 * ucy / cy > 1 ? 2 * ucy / cy : 1;

	JSAMPROW py[jpeg_max_chunk];
	JSAMPROW pu[jpeg_max_chunk];
	JSAMPROW pv[jpeg_max_chunk];
	JSAMPARRAY plane[3];

	/* The raw path bypasses the upsampler, so libjpeg transforms whole blocks and the last one overruns the component's
	   width; the scratch rows carry that padding. */
	const size_t scratch_stride = ((size_t)cx + DCTSIZE + 15) & ~(size_t)15;
	uint8_t* scratch = (uint8_t*)dd_arena_alloc(context->scratch, scratch_stride * jpeg_max_chunk * 3, 1);
	const uint32_t cy_div2 = cy & ~1u;
	const uint32_t cx_div2 = cx & ~1u;
	uint32_t i;
	uint32_t y = 0;

	if (scratch == NULL)
	{
		return 0;
	}
	plane[0] = py;
	plane[1] = pu;
	plane[2] = pv;
	for (i = 0; i < jpeg_max_chunk; i++)
	{
		py[i] = scratch + scratch_stride * i;
		pu[i] = scratch + scratch_stride * (i + jpeg_max_chunk);
		pv[i] = scratch + scratch_stride * (i + jpeg_max_chunk * 2);
	}

	while (y < cy_div2)
	{
		uint32_t read;
		uint32_t yy;

		if (lf_decode_cancelled(context))
		{
			break;
		}
		read = jpeg_read_raw_data(d, plane, jpeg_max_chunk);
		if (read == 0)
		{
			break;
		}
		for (yy = 0; yy < read && y + yy < cy_div2; yy++)
		{
			memcpy(lf_frame_row(out, y + yy), py[yy], cx_div2);
		}
		jpeg_write_chroma(out, pu, pv, y, read, cy_div2, cx_div2, taps_x, taps_y);
		y += read;
	}

	/* Only what libjpeg never wrote: the tail of the luma plane and the matching tail of the chroma. Clearing all the
	   chroma would leave Cb and Cr at 0, which renders green. */
	{
		const uint32_t luma_rows = y < cy_div2 ? y : cy_div2;
		const uint32_t chroma_rows = (luma_rows + 1) / 2;

		jpeg_clear_rows(out, luma_rows, cy_div2, cx_div2);
		jpeg_clear_chroma_rows(out, chroma_rows, cy_div2 / 2, cx_div2);
	}
	return y;
}

/* Finishes a decompression that produced every row, abandons one that did not; an error finishing is no reason to
   discard rows already written. An error comes back by longjmp, and is not reported: the rows stand. */
static void jpeg_close(lf_jpeg_state* s)
{
	struct jpeg_decompress_struct* d = &s->dinfo;
	jmp_buf jump;
	jmp_buf* const previous = s->jump;
	/* volatile: kept in memory, so a second jump back here sees that the abandon was tried. */
	volatile bool abandoning = false;

	s->jump = &jump;
	if (setjmp(jump) == 0)
	{
		if (d->output_scanline < d->output_height)
		{
			jpeg_abort_decompress(d);
		}
		else
		{
			jpeg_finish_decompress(d);
		}
	}
	else if (!abandoning)
	{
		abandoning = true;
		jpeg_abort_decompress(d);
	}
	s->jump = previous;
}

/* However the decode ends, the decompressor lets go of the reader, and of the image's memory. An error doing so is not
   reported. */
static void jpeg_release(lf_jpeg_state* s)
{
	jmp_buf jump;
	jmp_buf* const previous = s->jump;

	s->file = NULL;
	s->jump = &jump;
	if (setjmp(jump) == 0)
	{
		jpeg_abort_decompress(&s->dinfo);
	}
	s->jump = previous;
	s->arena = NULL;
	s->block = dd_slice_u8_make(NULL, 0);
	s->document = NULL;
	s->decode = NULL;
}

/* A libjpeg failure reports its message, as a file cut short when the data ran out, and malformed otherwise. */
static dd_status jpeg_stop_status(const lf_jpeg_state* s)
{
	return s->ended ? DD_TRUNCATED : DD_MALFORMED;
}

static dd_status jpeg_failed(lf_decode_context* context, lf_jpeg_state* s)
{
	context->out->truncated = s->ended;
	return lf_decode_fail(context, jpeg_stop_status(s), s->message);
}

/* The frame a decode writes, from the header and the options: its size reduced for the target, and its format. */
static lf_frame_info jpeg_frame_of(lf_decode_context* context, struct jpeg_decompress_struct* d, bool* nv12)
{
	const lf_decode_options* options = context->options;
	lf_frame_info frame;
	lf_image_size target;
	lf_exif_summary summary;
	uint32_t scale;
	uint32_t scaled_width;
	uint32_t scaled_height;

	memset(&frame, 0, sizeof frame);
	frame.source_width = d->image_width;
	frame.source_height = d->image_height;
	frame.exif = jpeg_last_exif_block(d);
	summary = lf_summarize_exif(frame.exif);
	frame.orientation = summary.has_orientation ? lf_orientation_or_upright(summary.orientation)
	                                            : DD_ORIENTATION_TOP_LEFT;

	if (options->fit_within_target && options->target_width != 0 && options->target_height != 0)
	{
		target = lf_scaled_size_for(d->image_width, d->image_height, options->target_width, options->target_height);
	}
	else
	{
		target.width = options->target_width;
		target.height = options->target_height;
	}

	frame.scale_denominator = lf_scale_denominator_for(d->image_width, d->image_height, target.width, target.height);
	frame.working_bytes = jpeg_buffers_whole_image(d) ? jpeg_coefficient_bytes(d) : 0;

	scale = frame.scale_denominator;
	scaled_width = (d->image_width + scale - 1) / scale;
	scaled_height = (d->image_height + scale - 1) / scale;
	*nv12 = options->allow_nv12 && jpeg_can_write_nv12(d) && scaled_width >= 2 && scaled_height >= 2;

	if (d->jpeg_color_space == JCS_YCCK || d->jpeg_color_space == JCS_CMYK)
	{
		d->out_color_space = JCS_CMYK;
		d->raw_data_out = FALSE;
	}
	else if (d->jpeg_color_space == JCS_GRAYSCALE)
	{
		/* Lossless grayscale permits no colour conversion, even at eight bits. */
		d->out_color_space = JCS_GRAYSCALE;
		d->raw_data_out = FALSE;
	}
	else
	{
		d->out_color_space = *nv12 ? JCS_YCbCr : JCS_EXT_BGRX;
		d->raw_data_out = *nv12 ? TRUE : FALSE;
	}

	/* Box-filtered chroma shows as blocky colour on saturated edges, so the caller decides, not the scale. NV12
	   bypasses the upsampler: whoever samples it resolves its chroma. */
	d->do_fancy_upsampling = !*nv12 && options->smooth_chroma ? TRUE : FALSE;
	d->do_block_smoothing = FALSE;
	d->dct_method = JDCT_ISLOW;

	/* Powers of two only: NV12's scratch rows rely on the scaled block size being one. */
	d->scale_num = 1;
	d->scale_denom = scale;
	jpeg_calc_output_dimensions(d);

	frame.format = *nv12 ? DD_PIXEL_NV12 : DD_PIXEL_BGRX8;
	frame.width = *nv12 ? d->output_width & ~1u : d->output_width;
	frame.height = *nv12 ? d->output_height & ~1u : d->output_height;
	return frame;
}

/* The decode proper: the header, the size the caller asks for, the memory the sink gives, and the rows libjpeg writes
   into it. */
static dd_status jpeg_decode_image(lf_decode_context* context, lf_jpeg_state* s)
{
	struct jpeg_decompress_struct* d = &s->dinfo;
	lf_frame_info frame;
	lf_frame_memory out;
	bool nv12 = false;
	uint32_t rows;
	dd_status status;

	jpeg_abort_decompress(d);
	if (jpeg_read_header(d, TRUE) != JPEG_HEADER_OK)
	{
		context->out->truncated = s->ended;
		return lf_decode_fail(context, jpeg_stop_status(s), "the JPEG's header cannot be read");
	}

	frame = jpeg_frame_of(context, d, &nv12);
	context->out->frame = frame;
	context->out->frame.exif = dd_view_u8_make(NULL, 0);
	if (frame.width == 0 || frame.height == 0)
	{
		return lf_decode_fail(context, DD_MALFORMED, "the JPEG's image is empty");
	}

	/* The EXIF block lies in libjpeg's memory, which the decode lets go of, so only the sink sees it. */
	status = lf_decode_allocate(context, &frame, &out);
	if (status != DD_OK)
	{
		return status;
	}

	if (jpeg_start_decompress(d) == FALSE)
	{
		context->out->truncated = s->ended;
		return lf_decode_fail(context, jpeg_stop_status(s), "the JPEG's data ends before its first row");
	}

	rows = nv12 ? jpeg_read_nv12(context, d, &out) : jpeg_read_bgrx(context, d, &out);
	jpeg_close(s);

	context->out->truncated = s->ended;
	if (lf_decode_cancelled(context))
	{
		return DD_CANCELLED;
	}
	if (rows > 0)
	{
		return DD_OK;
	}
	return lf_decode_fail(context, jpeg_stop_status(s), "the JPEG's data ends before its first row");
}

/* The decode with its jump armed: libjpeg's errors return to the setjmp here. */
static dd_status jpeg_decode_guarded(lf_decode_context* context, lf_jpeg_state* s)
{
	jmp_buf jump;
	dd_status status;

	s->jump = &jump;
	if (setjmp(jump) == 0)
	{
		status = jpeg_decode_image(context, s);
	}
	else
	{
		status = jpeg_failed(context, s);
	}
	s->jump = NULL;
	return status;
}

dd_status lf_decode_jpeg(lf_decode_context* context)
{
	lf_jpeg_state* s = context->decoder->jpeg;
	dd_view_u8 resident;
	dd_status status;

	if (!context->decoder->jpeg_ready)
	{
		status = jpeg_state_init(s);
		if (status != DD_OK)
		{
			return lf_decode_fail(context, status, s->message);
		}
		context->decoder->jpeg_ready = true;
	}

	/* The decompressor is reused for every image, so one abandoned part way, or left by an error, must not leave parse
	   state or markers for this one to resume into. */
	s->ended = false;
	s->next = 0;
	s->suspend_at_eof = true;
	s->document = NULL;
	s->decode = context;
	s->arena = context->scratch;
	s->block = dd_slice_u8_make(NULL, 0);

	resident = lf_file_resident(context->file);
	if (resident.len != 0 || context->file->size == 0)
	{
		s->file = NULL;
		s->source.next_input_byte = resident.p;
		s->source.bytes_in_buffer = resident.len;
	}
	else
	{
		if (!jpeg_state_block(s))
		{
			return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
		}
		s->file = context->file;
		s->source.next_input_byte = NULL;
		s->source.bytes_in_buffer = 0;
	}

	status = jpeg_decode_guarded(context, s);
	jpeg_release(s);
	return status;
}

/* ---- The native document reader ---------------------------------------------------------------------------------- */

/* What a document's markers carry, gathered as libjpeg kept them. */
typedef struct jpeg_document_metadata
{
	lf_byte_list photoshop;
	lf_byte_list profile;
	dd_view_u8 icc[256];
	bool has_icc[256];
	dd_view_u8 xmp;
} jpeg_document_metadata;

/* The metadata the markers carry, to the sink: EXIF as each block is met, then the ICC profile joined in its order, the
   Photoshop resources joined, and the XMP. */
static dd_status jpeg_document_markers(lf_document_decode* d, struct jpeg_decompress_struct* dinfo,
                                       jpeg_document_metadata* meta)
{
	static const char xmp_id[] = "http://ns.adobe.com/xap/1.0/";
	static const char photoshop_id[] = "Photoshop 3.0";
	static const char icc_id[] = "ICC_PROFILE";
	jpeg_saved_marker_ptr m;
	size_t sequence;
	dd_status status;

	for (m = dinfo->marker_list; m != NULL; m = m->next)
	{
		const dd_view_u8 bytes = lf_view_u8_make(m->data, m->data_length);

		if (m->marker == JPEG_APP0 + 1)
		{
			if (bytes.len > sizeof xmp_id && memcmp(bytes.p, xmp_id, sizeof xmp_id) == 0)
			{
				meta->xmp = lf_view_u8_from(bytes, sizeof xmp_id);
			}
			else if (bytes.len > 6 && memcmp(bytes.p, "Exif\0\0", 6) == 0 && d->output->metadata != NULL)
			{
				d->output->metadata(d->output->ctx, LF_DOCUMENT_METADATA_EXIF, bytes);
			}
		}
		else if (m->marker == JPEG_APP0 + 13 && bytes.len > 24 &&
		         memcmp(bytes.p, photoshop_id, sizeof photoshop_id) == 0)
		{
			if (meta->photoshop.len == 0 &&
			    !lf_byte_list_append(d->scratch, &meta->photoshop, lf_view_u8_sub(bytes, 0, sizeof photoshop_id)))
			{
				return lf_document_out_of_memory(d);
			}
			if (!lf_byte_list_append(d->scratch, &meta->photoshop, lf_view_u8_from(bytes, sizeof photoshop_id)))
			{
				return lf_document_out_of_memory(d);
			}
			status = lf_document_working_bytes(d, meta->photoshop.len);
			if (status != DD_OK)
			{
				return status;
			}
		}
		else if (m->marker == JPEG_APP0 + 2 && bytes.len > sizeof icc_id + 2 &&
		         memcmp(bytes.p, icc_id, sizeof icc_id) == 0)
		{
			const uint8_t at = bytes.p[sizeof icc_id];

			meta->icc[at] = lf_view_u8_from(bytes, sizeof icc_id + 2);
			meta->has_icc[at] = true;
		}
	}

	for (sequence = 0; sequence < 256; ++sequence)
	{
		if (!meta->has_icc[sequence])
		{
			continue;
		}
		status = lf_document_working_bytes(d, meta->profile.len + meta->icc[sequence].len);
		if (status != DD_OK)
		{
			return status;
		}
		if (!lf_byte_list_append(d->scratch, &meta->profile, meta->icc[sequence]))
		{
			return lf_document_out_of_memory(d);
		}
	}

	if (d->output->metadata != NULL)
	{
		if (meta->profile.len != 0)
		{
			d->output->metadata(d->output->ctx, LF_DOCUMENT_METADATA_ICC, lf_byte_list_view(&meta->profile));
		}
		if (meta->photoshop.len != 0)
		{
			d->output->metadata(d->output->ctx, LF_DOCUMENT_METADATA_PHOTOSHOP, lf_byte_list_view(&meta->photoshop));
		}
		if (meta->xmp.len != 0)
		{
			d->output->metadata(d->output->ctx, LF_DOCUMENT_METADATA_XMP, meta->xmp);
		}
	}
	if (d->output->metadata_complete != NULL)
	{
		d->output->metadata_complete(d->output->ctx);
	}
	return DD_OK;
}

/* The document's facts, from its header. */
static void jpeg_document_info(lf_document_decode* d, const struct jpeg_decompress_struct* dinfo)
{
	lf_document_info* info = &d->result->info;

	info->width = dinfo->image_width;
	info->height = dinfo->image_height;
	info->storage = dinfo->jpeg_color_space == JCS_GRAYSCALE ? (uint32_t)LF_DOCUMENT_STORAGE_GRAY8
	                                                         : (uint32_t)LF_DOCUMENT_STORAGE_BGR24;
	info->bits_per_pixel = dinfo->jpeg_color_space == JCS_GRAYSCALE ? lf_storage_bits(LF_DOCUMENT_STORAGE_GRAY8)
	                                                                : lf_storage_bits(LF_DOCUMENT_STORAGE_BGR24);
	if (dinfo->saw_JFIF_marker != FALSE)
	{
		info->version = ((uint32_t)dinfo->JFIF_major_version << 8 | (uint32_t)dinfo->JFIF_minor_version) & 0xFFFFu;
	}
	info->has_resolution = dinfo->density_unit == 1 || dinfo->density_unit == 2 ? 1u : 0u;
	if (dinfo->density_unit == 1)
	{
		info->pixels_per_meter_x = (uint32_t)dinfo->X_density * 3937u / 100u;
		info->pixels_per_meter_y = (uint32_t)dinfo->Y_density * 3937u / 100u;
	}
	else if (dinfo->density_unit == 2)
	{
		info->pixels_per_meter_x = (uint32_t)dinfo->X_density * 100u;
		info->pixels_per_meter_y = (uint32_t)dinfo->Y_density * 100u;
	}
}

/* A decoded line in libjpeg's colour space, as the document's BGR or grey row. */
static void jpeg_document_line(const uint8_t* source, uint8_t* row, size_t line_bytes, uint32_t width,
                               J_COLOR_SPACE color_space, bool inverted)
{
	uint32_t x;

	if (color_space == JCS_GRAYSCALE)
	{
		memcpy(row, source, line_bytes);
	}
	else if (color_space == JCS_CMYK)
	{
		for (x = 0; x < width; ++x)
		{
			const uint32_t black = inverted ? source[x * 4 + 3] : 255u - source[x * 4 + 3];
			uint32_t color;

			for (color = 0; color < 3; ++color)
			{
				const uint32_t ink = source[x * 4 + 2 - color];

				row[x * 3 + color] = (uint8_t)((inverted ? ink : 255u - ink) * black / 255u);
			}
		}
	}
	else
	{
		for (x = 0; x < width; ++x)
		{
			row[x * 3] = source[x * 3 + 2];
			row[x * 3 + 1] = source[x * 3 + 1];
			row[x * 3 + 2] = source[x * 3];
		}
	}
}

/* The rows, converted to BGR or grey, to the sink. */
static dd_status jpeg_document_rows(lf_document_decode* d, struct jpeg_decompress_struct* dinfo)
{
	lf_document_frame frame;
	size_t line_bytes;
	size_t stride;
	size_t row_len;
	uint8_t* pixels;
	uint8_t* row;
	JSAMPROW lines[4];
	const bool inverted = dinfo->saw_Adobe_marker != 0;
	dd_status status;

	memset(&frame, 0, sizeof frame);
	frame.sequential = true;
	frame.width = dinfo->output_width;
	frame.height = dinfo->output_height;
	frame.storage = dinfo->jpeg_color_space == JCS_GRAYSCALE ? LF_DOCUMENT_STORAGE_GRAY8 : LF_DOCUMENT_STORAGE_BGR24;
	status = lf_document_begin(d, &frame);
	if (status != DD_OK)
	{
		return status;
	}

	line_bytes = (size_t)dinfo->output_components * dinfo->output_width;
	stride = lf_document_row_bytes(frame.width, frame.storage);
	row_len = stride > line_bytes ? stride : line_bytes;
	status = lf_document_working_bytes(d, (uint64_t)line_bytes * 4 + row_len);
	if (status != DD_OK)
	{
		return status;
	}
	pixels = (uint8_t*)dd_arena_alloc(d->scratch, line_bytes * 4, 1);
	row = (uint8_t*)dd_arena_alloc(d->scratch, row_len, 1);
	if (pixels == NULL || row == NULL)
	{
		return lf_document_out_of_memory(d);
	}
	lines[0] = pixels;
	lines[1] = pixels + line_bytes;
	lines[2] = pixels + line_bytes * 2;
	lines[3] = pixels + line_bytes * 3;

	while (dinfo->output_scanline < dinfo->output_height)
	{
		const JDIMENSION first = dinfo->output_scanline;
		const JDIMENSION count = jpeg_read_scanlines(dinfo, lines, 4);
		JDIMENSION y;

		if (count == 0)
		{
			return lf_document_fail(d, DD_MALFORMED, "the JPEG decoder produced no complete row");
		}
		for (y = 0; y < count; ++y)
		{
			jpeg_document_line(lines[y], row, line_bytes, dinfo->output_width, dinfo->out_color_space, inverted);
			status = lf_document_row(d, first + y, lf_view_u8_make(row, row_len));
			if (status != DD_OK)
			{
				return status;
			}
		}
		lf_document_progress(d, dinfo->output_scanline, dinfo->output_height);
	}
	status = lf_document_end(d);
	if (status != DD_OK)
	{
		return status;
	}
	jpeg_finish_decompress(dinfo);
	return DD_OK;
}

/* The native document reader: the header and every marker it keeps, the metadata the markers carry, and the rows in the
   sink's memory, converted to BGR or grey. Called with the state's jump armed. */
static dd_status jpeg_document_read(lf_document_decode* d, lf_jpeg_state* s)
{
	static const uint32_t document_markers[3] = {1, 2, 13};
	struct jpeg_decompress_struct* dinfo = &s->dinfo;
	jpeg_document_metadata* meta;
	const dd_view_u8 resident = lf_file_resident(d->input);
	bool thumbnail;
	dd_status status;
	uint32_t index;

	meta = (jpeg_document_metadata*)dd_arena_alloc(d->scratch, sizeof *meta, _Alignof(jpeg_document_metadata));
	if (meta == NULL)
	{
		return lf_document_out_of_memory(d);
	}
	if (resident.len != 0)
	{
		s->source.next_input_byte = resident.p;
		s->source.bytes_in_buffer = resident.len;
	}
	else
	{
		if (!jpeg_state_block(s))
		{
			return lf_document_out_of_memory(d);
		}
		s->file = d->input;
	}

	for (index = 0; index < 16; ++index)
	{
		jpeg_save_markers(dinfo, JPEG_APP0 + (int)index, 0);
	}
	jpeg_save_markers(dinfo, JPEG_COM, 0);
	for (index = 0; index < 3; ++index)
	{
		jpeg_save_markers(dinfo, JPEG_APP0 + (int)document_markers[index], 0xffff);
	}

	if (jpeg_read_header(dinfo, TRUE) != JPEG_HEADER_OK || dinfo->image_width > 32767 || dinfo->image_height > 32767)
	{
		return lf_document_fail(d, DD_MALFORMED, "invalid JPEG dimensions or header");
	}

	thumbnail = d->options->thumbnail_width != 0 && d->options->thumbnail_height != 0;
	dinfo->scale_denom = 1;
	if (thumbnail)
	{
		static const uint32_t divisors[3] = {8u, 4u, 2u};

		for (index = 0; index < 3; ++index)
		{
			if (dinfo->image_width > (uint64_t)d->options->thumbnail_width * divisors[index] &&
			    dinfo->image_height > (uint64_t)d->options->thumbnail_height * divisors[index])
			{
				dinfo->scale_denom = divisors[index];
				break;
			}
		}
	}

	dinfo->dither_mode = JDITHER_NONE;
	dinfo->two_pass_quantize = FALSE;
	dinfo->quantize_colors = FALSE;
	if (dinfo->jpeg_color_space == JCS_GRAYSCALE)
	{
		dinfo->out_color_space = JCS_GRAYSCALE;
	}
	else if (dinfo->jpeg_color_space == JCS_CMYK || dinfo->jpeg_color_space == JCS_YCCK)
	{
		dinfo->out_color_space = JCS_CMYK;
	}
	else
	{
		dinfo->out_color_space = JCS_RGB;
	}
	dinfo->dct_method = thumbnail ? JDCT_FASTEST : JDCT_FLOAT;
	dinfo->do_fancy_upsampling = thumbnail ? FALSE : TRUE;
	dinfo->do_block_smoothing = thumbnail ? FALSE : TRUE;

	if (d->options->pixels)
	{
		status = lf_document_working_bytes(d, jpeg_buffers_whole_image(dinfo) ? jpeg_coefficient_bytes(dinfo) : 0);
		if (status != DD_OK)
		{
			return status;
		}
		if (jpeg_start_decompress(dinfo) == FALSE)
		{
			return lf_document_fail(d, DD_MALFORMED, "the JPEG decoder did not start");
		}
	}

	status = jpeg_document_markers(d, dinfo, meta);
	if (status != DD_OK)
	{
		return status;
	}
	jpeg_document_info(d, dinfo);
	if (!d->options->pixels)
	{
		d->result->info.frames = 1;
		jpeg_abort_decompress(dinfo);
		return DD_OK;
	}
	return jpeg_document_rows(d, dinfo);
}

/* The document read with the state's jump armed. */
static dd_status jpeg_document_guarded(lf_document_decode* d, lf_jpeg_state* s)
{
	jmp_buf jump;

	s->jump = &jump;
	if (setjmp(jump) != 0)
	{
		s->jump = NULL;
		d->result->truncated = s->ended;
		return lf_document_fail(d, jpeg_stop_status(s), s->message);
	}
	{
		const dd_status status = jpeg_document_read(d, s);
		s->jump = NULL;
		return status;
	}
}

dd_status lf_document_jpeg(lf_document_decode* d)
{
	lf_jpeg_state* s = (lf_jpeg_state*)dd_arena_alloc(d->scratch, lf_jpeg_state_size(), 8);
	dd_status status;

	if (s == NULL)
	{
		return lf_document_out_of_memory(d);
	}
	status = jpeg_state_init(s);
	if (status != DD_OK)
	{
		return lf_document_fail(d, status, s->message);
	}
	s->document = d;
	s->suspend_at_eof = false;
	s->arena = d->scratch;
	status = jpeg_document_guarded(d, s);
	lf_jpeg_state_close(s);
	return status;
}
