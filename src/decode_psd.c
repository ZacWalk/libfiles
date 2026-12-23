// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Decoding a PSD's composite image - the flattened copy Photoshop keeps after the layers - in
// bitmap, grayscale, indexed, RGB, CMYK, multichannel, duotone and Lab modes, raw or PackBits.

#include "decode_internal.h"

#include "document_internal.h"
#include "libfiles/scan.h"
#include "photoshop_internal.h"
#include "pixels_internal.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

enum
{
	PSD_BITMAP_MODE = 0,
	PSD_GRAYSCALE_MODE = 1,
	PSD_INDEXED_MODE = 2,
	PSD_RGB_MODE = 3,
	PSD_CMYK_MODE = 4,
	PSD_MULTICHANNEL_MODE = 7,
	PSD_DUOTONE_MODE = 8,
	PSD_LAB_MODE = 9
};

// The tables a display decode computes once: the sRGB encoding of linear light at 4096 steps, and the Lab lightness
// lookup at 256 steps.
typedef struct psd_lab_lookup
{
	double y;
	double fy;
} psd_lab_lookup;

typedef struct psd_tables
{
	int32_t srgb[4097];
	psd_lab_lookup lab[256];
} psd_tables;

// One read of the composite image: its header and colour table, the rows it decodes into, and why it stopped.
typedef struct psd_run
{
	lf_file* file;
	dd_arena* arena;
	lf_decode_context* context;
	lf_document_decode* document;
	psd_tables* tables;
	uint16_t mode;
	uint16_t channels;
	uint16_t compression;
	uint32_t columns;
	uint32_t rows;
	bool is_bitmap;
	uint32_t pixel_stride;
	uint8_t palette[256][3];
	lf_document_frame native_frame;
	uint32_t native_palette[256];
	lf_frame_memory out;
	size_t native_stride;
	lf_frame_info frame;
	const char* text;
	bool refused;
	bool cancelled;
} psd_run;

// Which byte of a pixel a channel lands in: the first three are red, green and blue (or cyan, magenta and yellow, or L,
// a and b), and every later one shares the fourth byte.
static uint32_t psd_channel_byte(uint32_t channel)
{
	switch (channel)
	{
	case 0: return 2;
	case 1: return 1;
	case 2: return 0;
	default: return 3;
	}
}

// Rounds half away from zero; anything not a normal number is 0.
static int32_t psd_round_to_int(double d)
{
	if (!isnormal(d))
	{
		return 0;
	}
	return (int32_t)round(d);
}

static uint8_t psd_byte_clamp(int32_t n)
{
	return (uint8_t)(n > 255 ? 255 : n < 0 ? 0 : n);
}

// PackBits into exactly dst's bytes; the run must hold that and nothing else.
static bool psd_decode_packbits(dd_slice_u8 dst, dd_view_u8 packed)
{
	size_t at = 0;
	size_t x = 0;

	while (x < dst.len && at < packed.len)
	{
		// The control byte is signed.
		const int8_t control = (int8_t)packed.p[at++];

		if (control >= 0)
		{
			const size_t count = (size_t)control + 1;
			size_t i;
			if (count > dst.len - x || count > packed.len - at)
			{
				return false;
			}
			for (i = 0; i < count; ++i)
			{
				dst.p[x++] = packed.p[at++];
			}
		}
		else if (control != -128)
		{
			const size_t count = (size_t)(1 - (int32_t)control);
			size_t i;
			uint8_t value;
			if (count > dst.len - x || at >= packed.len)
			{
				return false;
			}
			value = packed.p[at++];
			for (i = 0; i < count; ++i)
			{
				dst.p[x++] = value;
			}
		}
	}

	return x == dst.len && at == packed.len;
}

// Merges one decoded plane into a row of columns pixels, pixel_stride bytes each, its values into one byte of each
// pixel. A bitmap-mode row packs eight pixels to the byte, most significant bit first, and a set bit is black.
static void psd_scatter_plane(dd_slice_u8 row, dd_view_u8 plane, uint32_t columns, uint16_t depth, uint32_t byte,
                              uint32_t pixel_stride, bool replace)
{
	uint32_t x;

	if (byte >= pixel_stride)
	{
		return;
	}
	LF_CHECK(row.len >= (size_t)columns * pixel_stride && plane.len >= ((size_t)columns * depth + 7) / 8);
	if (depth == 1)
	{
		for (x = 0; x < columns; x++)
		{
			const bool is_black = ((plane.p[x / 8] >> (7 - (x % 8))) & 1) != 0;
			uint8_t* value = &row.p[(size_t)x * pixel_stride + byte];
			if (replace)
			{
				*value = is_black ? 0 : 0xff;
			}
			else
			{
				*value |= is_black ? 0 : 0xff;
			}
		}
	}
	else
	{
		for (x = 0; x < columns; x++)
		{
			uint8_t* value = &row.p[(size_t)x * pixel_stride + byte];
			const uint8_t sample = depth == 16
			                           ? (uint8_t)(((uint32_t)plane.p[2 * x] * 256 + plane.p[2 * x + 1] + 128) / 257)
			                           : plane.p[x];
			*value = replace ? sample : (uint8_t)(*value | sample);
		}
	}
}

static void psd_build_tables(psd_tables* tables)
{
	size_t i;

	for (i = 0; i < 4097; ++i)
	{
		const double v = (double)i / 4096.0;
		const double srgb = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1.0 / 2.4) - 0.055;
		tables->srgb[i] = psd_byte_clamp(psd_round_to_int(srgb * 255.0));
	}
	for (i = 0; i < 256; ++i)
	{
		const double l = (double)i * 100.0 / 255.0;
		const double fy = (l + 16.0) / 116.0;
		double y = fy * fy * fy;
		if (y < 0.008856)
		{
			y = l / 903.3;
		}
		tables->lab[i].y = y;
		tables->lab[i].fy = y > 0.008856 ? fy : 7.787 * y + 16.0 / 116.0;
	}
}

static int32_t psd_linear_to_srgb_byte(const psd_tables* tables, double v)
{
	const double clamped = v < 0.0 ? 0.0 : v > 1.0 ? 1.0 : v;
	return tables->srgb[(size_t)psd_round_to_int(clamped * 4096.0)];
}

static double psd_cube(double v)
{
	return v * v * v;
}

// CIE Lab to sRGB through XYZ, with BT.709 primaries and a D65 white, after Mark A. Ruzon.
static void psd_lab_to_rgb(const psd_tables* tables, uint8_t stored_l, int32_t a, int32_t b, int32_t* red,
                           int32_t* green, int32_t* blue)
{
	const psd_lab_lookup lookup = tables->lab[stored_l];
	const double y = lookup.y;
	const double fy = lookup.fy;
	const double fx = a / 500.0 + fy;
	double x = fx > 0.206893 ? psd_cube(fx) : (fx - 16.0 / 116.0) / 7.787;
	const double fz = fy - b / 200.0;
	double z = fz > 0.206893 ? psd_cube(fz) : (fz - 16.0 / 116.0) / 7.787;

	x *= 0.950456;
	z *= 1.088754;

	*red = psd_linear_to_srgb_byte(tables, 3.240479 * x - 1.537150 * y - 0.498535 * z);
	*green = psd_linear_to_srgb_byte(tables, -0.969256 * x + 1.875992 * y + 0.041556 * z);
	*blue = psd_linear_to_srgb_byte(tables, 0.055648 * x - 0.204043 * y + 1.057311 * z);
}

// A pixel's four bytes, each value a byte's: what the tables and the clamp give.
static void psd_put(uint8_t* p, int32_t b, int32_t g, int32_t r, int32_t fourth)
{
	p[0] = (uint8_t)b;
	p[1] = (uint8_t)g;
	p[2] = (uint8_t)r;
	p[3] = (uint8_t)fourth;
}

static bool psd_cancelled(psd_run* run)
{
	if (run->document != NULL)
	{
		return run->document->output->cancelled != NULL && run->document->output->cancelled(run->document->output->ctx);
	}
	return lf_decode_cancelled(run->context);
}

// Row y of what the planes are decoded into: its columns' pixels, pixel_stride bytes each.
static dd_slice_u8 psd_row(const psd_run* run, uint32_t y)
{
	return lf_slice_u8_make(lf_frame_row(&run->out, y), (size_t)run->columns * run->pixel_stride);
}

// The composite image's header, colour table, resources, and planes. The planes land in the sink's memory for a display
// decode, or in the rows the document keeps whole. A failure is its status, with the reason in run->text; a
// cancellation or refusal sets its flag.
static dd_status psd_read(psd_run* run, lf_cursor* in)
{
	lf_file* file = run->file;
	uint32_t signature;
	uint16_t version;
	uint16_t depth;
	uint32_t table_length;
	uint32_t resources_length;
	uint32_t num_colors = 0;
	size_t plane_bytes;
	dd_slice_u8 plane;
	dd_slice_u8 native_pixels = {NULL, 0};
	uint32_t decoded_channels;
	bool is_single_channel;
	uint32_t channel;
	uint32_t y;

	signature = lf_cursor_be32(in);
	version = lf_cursor_be16(in);
	if (!lf_file_ok(file))
	{
		return file->failed;
	}
	if (signature != 0x38425053u || version != 1)
	{
		run->text = "not a PSD file of a version that is decoded";
		return DD_MALFORMED;
	}

	lf_cursor_skip(in, 6);
	run->channels = lf_cursor_be16(in);
	run->rows = lf_cursor_be32(in);
	run->columns = lf_cursor_be32(in);
	depth = lf_cursor_be16(in);
	run->mode = lf_cursor_be16(in);
	if (!lf_file_ok(file))
	{
		return file->failed;
	}
	if (!lf_psd_valid_header(run->columns, run->rows, run->channels, depth, run->mode))
	{
		run->text = "the PSD's header describes no image that is decoded";
		return DD_MALFORMED;
	}

	run->is_bitmap = run->mode == PSD_BITMAP_MODE;
	run->pixel_stride = 4;
	run->frame.source_width = run->columns;
	run->frame.source_height = run->rows;
	run->frame.width = run->columns;
	run->frame.height = run->rows;

	if (run->document != NULL)
	{
		lf_document_storage storage;

		switch (run->mode)
		{
		case PSD_BITMAP_MODE:
			if (depth != 1 || run->channels != 1)
			{
				run->text = "invalid bitmap PSD sample layout";
				return DD_MALFORMED;
			}
			storage = LF_DOCUMENT_STORAGE_INDEXED1;
			break;
		case PSD_GRAYSCALE_MODE: storage = LF_DOCUMENT_STORAGE_GRAY8; break;
		case PSD_INDEXED_MODE:
		case PSD_MULTICHANNEL_MODE:
		case PSD_DUOTONE_MODE: storage = LF_DOCUMENT_STORAGE_INDEXED8; break;
		case PSD_RGB_MODE:
		case PSD_LAB_MODE:
			if (run->channels < 3)
			{
				run->text = "the PSD has too few colour channels";
				return DD_MALFORMED;
			}
			storage = run->channels >= 4 ? LF_DOCUMENT_STORAGE_BGRA32 : LF_DOCUMENT_STORAGE_BGR24;
			break;
		case PSD_CMYK_MODE:
			if (run->channels < 4)
			{
				run->text = "the PSD has too few CMYK channels";
				return DD_MALFORMED;
			}
			storage = run->channels >= 5 ? LF_DOCUMENT_STORAGE_BGRA32 : LF_DOCUMENT_STORAGE_BGR24;
			break;
		default: run->text = "unsupported PSD colour mode"; return DD_UNSUPPORTED;
		}
		run->native_frame.width = run->columns;
		run->native_frame.height = run->rows;
		run->native_frame.storage = storage;
		run->native_frame.sequential = true;
		{
			const uint32_t bits = lf_storage_bits(storage);
			run->pixel_stride = bits / 8 > 1 ? bits / 8 : 1;
		}
		for (channel = 0; channel < 256; ++channel)
		{
			run->native_palette[channel] = channel * 0x010101u;
		}
		if (run->mode == PSD_BITMAP_MODE)
		{
			run->native_palette[0] = 0xffffffffu;
			run->native_palette[1] = 0xff000000u;
		}
	}

	is_single_channel = run->is_bitmap;
	switch (run->mode)
	{
	case PSD_GRAYSCALE_MODE:
	case PSD_INDEXED_MODE:
	case PSD_MULTICHANNEL_MODE:
	case PSD_DUOTONE_MODE: is_single_channel = true; break;
	default: break;
	}

	// The colour table, which only an indexed image's is read.
	table_length = lf_cursor_be32(in);
	if (run->document != NULL && table_length > 3072)
	{
		run->text = "the PSD colour table is too large";
		return DD_TOO_LARGE;
	}
	if (table_length != 0)
	{
		if ((run->mode == PSD_INDEXED_MODE && table_length == 768) ||
		    (run->document != NULL && run->mode != PSD_DUOTONE_MODE))
		{
			uint8_t table[3072];
			uint32_t i;
			const uint32_t limit = table_length / 3 < 256u ? table_length / 3 : 256u;

			num_colors = table_length / 3;
			memset(table, 0, sizeof table);
			lf_cursor_read(in, lf_slice_u8_make(table, table_length));
			if (!lf_file_ok(file))
			{
				return file->failed;
			}

			// Every red, then every green, then every blue.
			for (i = 0; i < limit; ++i)
			{
				run->palette[i][0] = table[i + num_colors * 2];
				run->palette[i][1] = table[i + num_colors];
				run->palette[i][2] = table[i];
				run->native_palette[i] = 0xff000000u | ((uint32_t)table[i] << 16) |
				                         ((uint32_t)table[i + num_colors] << 8) | table[i + num_colors * 2];
			}
		}
		else
		{
			lf_cursor_skip(in, table_length);
			if (!lf_file_ok(file))
			{
				return file->failed;
			}
		}
	}

	if (run->document == NULL && run->mode == PSD_INDEXED_MODE && num_colors != 256)
	{
		run->text = "the indexed PSD has no full colour table";
		return DD_MALFORMED;
	}

	resources_length = lf_cursor_be32(in);
	if (!lf_file_ok(file))
	{
		return file->failed;
	}
	if (resources_length > lf_cursor_remaining(in))
	{
		run->text = "the PSD's image resources run past the end of the file";
		return DD_MALFORMED;
	}

	if (run->document != NULL && resources_length != 0)
	{
		const lf_photoshop_blocks* blocks = NULL;
		dd_pack pack;
		dd_error error;
		dd_slice_u8 copy;
		dd_status status;
		dd_view_u8 iptc;

		status = lf_document_working_bytes(run->document, resources_length);
		if (status != DD_OK)
		{
			return status;
		}
		copy = dd_arena_bytes(run->arena, resources_length);
		if (copy.p == NULL)
		{
			return lf_document_out_of_memory(run->document);
		}
		lf_file_read(file, in->pos, copy);
		if (!lf_file_ok(file))
		{
			return file->failed;
		}
		/* The split blocks are packed into the scratch arena, given back with it: measured, then made. */
		pack = dd_pack_into(dd_slice_u8_make(NULL, 0));
		status = lf_parse_photoshop_resources(lf_slice_u8_view(copy), false, run->arena, &pack, &blocks, &error);
		if (status == DD_TOO_SMALL)
		{
			uint8_t* buffer = (uint8_t*)dd_arena_alloc(run->arena, pack.needed, 8);
			if (buffer == NULL)
			{
				return lf_document_out_of_memory(run->document);
			}
			pack = dd_pack_into(dd_slice_u8_make(buffer, pack.needed));
			status = lf_parse_photoshop_resources(lf_slice_u8_view(copy), false, run->arena, &pack, &blocks, &error);
		}
		if (status != DD_OK)
		{
			return status;
		}
		iptc = dd_block_bytes(&blocks->block, blocks->iptc);
		if (iptc.len != 0 && run->document->output->metadata != NULL)
		{
			run->document->output->metadata(run->document->output->ctx, LF_DOCUMENT_METADATA_IPTC, iptc);
		}
	}
	lf_cursor_skip(in, resources_length);
	if (!lf_file_ok(file))
	{
		return file->failed;
	}

	// The layer and mask information, which the composite image follows.
	table_length = lf_cursor_be32(in);
	if (table_length == 8)
	{
		// Two lengths: the layer information's, which is passed over, and the global layer mask's.
		lf_cursor_be32(in);
		table_length = lf_cursor_be32(in);
	}
	if (table_length != 0)
	{
		lf_cursor_skip(in, table_length);
	}
	run->compression = lf_cursor_be16(in);
	if (!lf_file_ok(file))
	{
		return file->failed;
	}

	if (run->compression > 1)
	{
		run->text = "the PSD's composite image is compressed in a way that is not decoded";
		return DD_UNSUPPORTED;
	}

	plane_bytes = ((size_t)run->columns * depth + 7) / 8;
	decoded_channels = is_single_channel ? 1u : (uint32_t)run->channels;
	/* Reject missing planes or row tables before asking the sink for a full-size image. */
	const uint64_t required = (uint64_t)run->rows * run->channels *
	                          (run->compression == 0 ? plane_bytes : sizeof(uint16_t));
	if (required > lf_cursor_remaining(in))
	{
		lf_file_fail_text(file, DD_TRUNCATED, "the PSD composite data is incomplete");
		return file->failed;
	}
	if (run->document == NULL)
	{
		const dd_status allocated = lf_decode_allocate(run->context, &run->frame, &run->out);
		if (allocated != DD_OK)
		{
			run->refused = allocated == DD_REFUSED;
			return allocated;
		}
		for (y = 0; y < run->rows; ++y)
		{
			memset(lf_frame_row(&run->out, y), 0, (size_t)4 * run->columns);
		}
	}
	else
	{
		const lf_document_storage intermediate = run->is_bitmap               ? LF_DOCUMENT_STORAGE_GRAY8
		                                         : run->mode == PSD_CMYK_MODE ? LF_DOCUMENT_STORAGE_BGRA32
		                                                                      : run->native_frame.storage;
		if (run->mode == PSD_CMYK_MODE)
		{
			run->pixel_stride = 4;
		}
		const uint64_t bytes = (uint64_t)lf_document_row_bytes(run->columns, intermediate) * run->rows;
		lf_document_info* info = &run->document->result->info;
		dd_status status;

		run->native_frame.palette.p = run->native_palette;
		run->native_frame.palette.len = lf_palette_entries(run->native_frame.storage);
		status = lf_document_begin(run->document, &run->native_frame);
		if (status != DD_OK)
		{
			return status;
		}
		run->native_stride = lf_document_row_bytes(run->columns, intermediate);
		status = lf_document_working_bytes(run->document, bytes);
		if (status != DD_OK)
		{
			return status;
		}
		native_pixels = dd_arena_bytes(run->arena, (size_t)bytes);
		if (native_pixels.p == NULL && bytes != 0)
		{
			return lf_document_out_of_memory(run->document);
		}
		run->out.pixels = native_pixels.p;
		run->out.stride = run->native_stride;

		info->width = run->columns;
		info->height = run->rows;
		info->storage = (uint32_t)run->native_frame.storage;
		info->bits_per_pixel = lf_storage_bits(run->native_frame.storage);
		info->encoding = run->compression;
		info->color_model = run->mode;
	}

	// Grayscale, duotone, indexed and bitmap images are mapped from the first byte afterwards, so their single plane is
	// decoded there.
	plane = dd_arena_bytes(run->arena, plane_bytes);
	if (plane.p == NULL && plane_bytes != 0)
	{
		return lf_arena_status(run->arena);
	}

	if (run->compression == 1)
	{
		const uint64_t table_bytes = (uint64_t)run->rows * run->channels * sizeof(uint16_t);
		const size_t count = (size_t)run->rows * run->channels;
		uint16_t* run_lengths;
		uint16_t longest = 0;
		dd_slice_u8 packed;
		size_t i;
		dd_status status;

		if (run->document != NULL)
		{
			status = lf_document_working_bytes(run->document, (uint64_t)native_pixels.len + table_bytes);
			if (status != DD_OK)
			{
				return status;
			}
		}
		run_lengths = (uint16_t*)dd_arena_array(run->arena, count, sizeof(uint16_t), _Alignof(uint16_t));
		if (run_lengths == NULL)
		{
			return lf_arena_status(run->arena);
		}
		for (i = 0; i < count; ++i)
		{
			run_lengths[i] = lf_cursor_be16(in);
			if (run_lengths[i] > longest)
			{
				longest = run_lengths[i];
			}
		}
		if (!lf_file_ok(file))
		{
			return file->failed;
		}
		packed = dd_arena_bytes(run->arena, longest);
		if (packed.p == NULL && longest != 0)
		{
			return lf_arena_status(run->arena);
		}

		for (channel = 0; channel < decoded_channels; ++channel)
		{
			for (y = 0; y < run->rows; ++y)
			{
				uint16_t length;

				if (psd_cancelled(run))
				{
					run->cancelled = true;
					return DD_CANCELLED;
				}
				length = run_lengths[(size_t)channel * run->rows + y];
				if (length > lf_cursor_remaining(in))
				{
					run->text = "a PSD row runs past the end of the file";
					return DD_TRUNCATED;
				}
				lf_cursor_read(in, lf_slice_u8_make(packed.p, length));
				if (!lf_file_ok(file))
				{
					return file->failed;
				}
				if (!psd_decode_packbits(plane, lf_view_u8_make(packed.p, length)))
				{
					run->text = "a PSD row's PackBits run does not fill the row";
					return DD_MALFORMED;
				}
				psd_scatter_plane(psd_row(run, y), lf_slice_u8_view(plane), run->columns, depth,
				                  is_single_channel ? 0 : psd_channel_byte(channel), run->pixel_stride,
				                  run->document != NULL);
			}
		}
		for (channel = decoded_channels; channel < run->channels; ++channel)
		{
			for (y = 0; y < run->rows; ++y)
			{
				lf_cursor_skip(in, run_lengths[(size_t)channel * run->rows + y]);
			}
		}
		if (!lf_file_ok(file))
		{
			return file->failed;
		}
	}
	else
	{
		for (channel = 0; channel < decoded_channels; channel++)
		{
			for (y = 0; y < run->rows; ++y)
			{
				if (psd_cancelled(run))
				{
					run->cancelled = true;
					return DD_CANCELLED;
				}
				lf_cursor_read(in, lf_slice_u8_make(plane.p, plane.len));
				if (!lf_file_ok(file))
				{
					return file->failed;
				}
				psd_scatter_plane(psd_row(run, y), lf_slice_u8_view(plane), run->columns, depth,
				                  is_single_channel ? 0 : psd_channel_byte(channel), run->pixel_stride,
				                  run->document != NULL);
			}
		}
	}
	return DD_OK;
}

// A display decode's pixels, mapped from the planes they hold: the colour model of the mode, in place.
static void psd_finish_display(const psd_run* run)
{
	uint32_t y;

	for (y = 0; y < run->rows; ++y)
	{
		uint8_t* row = lf_frame_row(&run->out, y);
		uint32_t x;

		for (x = 0; x < run->columns; ++x)
		{
			uint8_t* p = row + (size_t)x * 4;
			switch (run->mode)
			{
			case PSD_CMYK_MODE:
			{
				// Ink plus black routinely exceeds 255, so this is signed.
				const int32_t black = p[3];
				psd_put(p, psd_byte_clamp(255 - (p[0] + black)), psd_byte_clamp(255 - (p[1] + black)),
				        psd_byte_clamp(255 - (p[2] + black)), 255);
				break;
			}
			case PSD_LAB_MODE:
			{
				int32_t red = 0;
				int32_t green = 0;
				int32_t blue = 0;
				psd_lab_to_rgb(run->tables, p[2], p[1] - 128, p[0] - 128, &red, &green, &blue);
				psd_put(p, blue, green, red, 255);
				break;
			}
			case PSD_GRAYSCALE_MODE:
			case PSD_DUOTONE_MODE:
			case PSD_BITMAP_MODE: psd_put(p, p[0], p[0], p[0], 0); break;
			case PSD_INDEXED_MODE:
			{
				const uint8_t* c = run->palette[p[0]];
				psd_put(p, c[0], c[1], c[2], 0);
				break;
			}
			default: break;
			}
		}
	}
}

// A document's planes, converted row by row into the rows it keeps: a bitmap packed to its bits, the others with CMYK
// and Lab mapped.
static dd_status psd_finish_document(const psd_run* run)
{
	lf_document_decode* d = run->document;
	const size_t stride = lf_document_row_bytes(run->columns, run->native_frame.storage);
	dd_slice_u8 bitmap = {NULL, 0};
	dd_status status;
	uint32_t y;

	if (run->mode == PSD_BITMAP_MODE)
	{
		bitmap = dd_arena_bytes(d->scratch, stride);
		if (bitmap.p == NULL && stride != 0)
		{
			return lf_document_out_of_memory(d);
		}
	}
	for (y = 0; y < run->rows; ++y)
	{
		uint8_t* pixels = lf_frame_row(&run->out, y);

		if (run->mode == PSD_BITMAP_MODE)
		{
			uint32_t x;
			memset(bitmap.p, 0, bitmap.len);
			for (x = 0; x < run->columns; ++x)
			{
				if (pixels[x] == 0)
				{
					bitmap.p[x / 8] |= (uint8_t)(1u << (7 - x % 8));
				}
			}
			status = lf_document_row(d, y, lf_slice_u8_view(bitmap));
		}
		else
		{
			uint32_t x;
			for (x = 0; x < run->columns; ++x)
			{
				uint8_t* p = pixels + (size_t)x * run->pixel_stride;
				if (run->mode == PSD_CMYK_MODE)
				{
					const int32_t black = p[3];
					const size_t output_stride = run->native_frame.storage == LF_DOCUMENT_STORAGE_BGR24 ? 3u : 4u;
					uint8_t* out = pixels + (size_t)x * output_stride;
					size_t c;
					for (c = 0; c < 3; ++c)
					{
						out[c] = psd_byte_clamp(255 - (p[c] + black));
					}
					if (output_stride == 4)
					{
						out[3] = 255;
					}
				}
				else if (run->mode == PSD_LAB_MODE)
				{
					lf_native_lab_to_bgr((int32_t)p[2], (int32_t)p[1], (int32_t)p[0], lf_slice_u8_make(p, 3));
					if (run->pixel_stride == 4)
					{
						p[3] = 255;
					}
				}
			}
			if (run->mode == PSD_CMYK_MODE && run->native_frame.storage == LF_DOCUMENT_STORAGE_BGR24)
			{
				const size_t used = (size_t)run->columns * 3;
				memset(pixels + used, 0, stride - used);
			}
			status = lf_document_row(d, y, lf_view_u8_make(pixels, stride));
		}
		if (status != DD_OK)
		{
			return status;
		}
	}
	status = lf_document_end(d);
	if (status != DD_OK)
	{
		return status;
	}
	if (d->output->metadata_complete != NULL)
	{
		d->output->metadata_complete(d->output->ctx);
	}
	return DD_OK;
}

dd_status lf_decode_psd(lf_decode_context* context)
{
	psd_run run;
	lf_cursor in;
	dd_status status;

	memset(&run, 0, sizeof run);
	run.frame.scale_denominator = 1;
	run.frame.orientation = DD_ORIENTATION_TOP_LEFT;
	run.frame.format = DD_PIXEL_BGRX8;
	run.tables = (psd_tables*)dd_arena_alloc(context->scratch, sizeof *run.tables, _Alignof(psd_tables));
	if (run.tables == NULL)
	{
		return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
	}
	psd_build_tables(run.tables);
	run.file = context->file;
	run.arena = context->scratch;
	run.context = context;
	run.document = NULL;
	in.file = context->file;
	in.pos = 0;

	status = psd_read(&run, &in);
	if (status == DD_OK)
	{
		psd_finish_display(&run);
		context->out->frame = run.frame;
		return DD_OK;
	}
	if (run.cancelled || status == DD_CANCELLED)
	{
		context->out->cancelled = true;
		return DD_CANCELLED;
	}
	if (run.refused || status == DD_REFUSED || status == DD_TOO_SMALL || status == DD_INVALID_ARGUMENT)
	{
		return status;
	}
	if (!lf_file_ok(context->file))
	{
		return context->file->failed;
	}
	return lf_decode_fail(context, status, run.text);
}

dd_status lf_document_psd(lf_document_decode* d)
{
	psd_run run;
	lf_cursor in;
	dd_status status;

	memset(&run, 0, sizeof run);
	run.file = d->input;
	run.arena = d->scratch;
	run.context = NULL;
	run.document = d;
	in.file = d->input;
	in.pos = 0;

	status = psd_read(&run, &in);
	if (status == DD_OK)
	{
		return psd_finish_document(&run);
	}
	if (run.cancelled)
	{
		d->result->cancelled = true;
		return DD_CANCELLED;
	}
	if (!lf_file_ok(d->input))
	{
		return d->input->failed;
	}
	return lf_document_fail(d, status, run.text);
}
