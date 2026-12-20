// This file is part of libfiles.
// Copyright 1998-2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: PCX packed indices and planar RGB.

#include "document_internal.h"

#include <string.h>

// The PCX pixel stream: its run-length bytes, read through windows the file lends, up to end.
typedef struct pcx_stream
{
	lf_document_decode* d;
	lf_file* file;
	uint64_t position;
	uint64_t end;
	const uint8_t* next;
	size_t available;
} pcx_stream;

static dd_status pcx_read_byte(pcx_stream* s, uint8_t* value)
{
	if (s->available == 0)
	{
		uint64_t count;
		dd_view_u8 bytes;

		if (s->position >= s->end)
		{
			return lf_document_fail(s->d, DD_TRUNCATED, "the PCX pixels are incomplete");
		}
		count = s->end - s->position;
		if (count > LF_FILE_BLOCK_SIZE)
		{
			count = LF_FILE_BLOCK_SIZE;
		}
		bytes = lf_file_view(s->file, s->position, (size_t)count);
		if (!lf_file_ok(s->file))
		{
			return s->file->failed;
		}
		s->next = bytes.p;
		s->available = bytes.len;
	}
	++s->position;
	--s->available;
	*value = *s->next++;
	return DD_OK;
}

dd_status lf_document_pcx(lf_document_decode* d)
{
	lf_file* input = d->input;
	int32_t width;
	int32_t height;
	uint8_t bits;
	uint8_t planes;
	int32_t bytes_per_line;
	bool true_color;
	bool indexed;
	lf_document_storage format;
	size_t stride;
	size_t row_bytes;
	uint32_t palette[256];
	uint64_t end;
	bool has_vga_palette = false;
	size_t entries = 0;
	size_t colors;
	uint64_t offset;
	lf_document_frame frame;
	dd_slice_u8 plane;
	dd_slice_u8 row;
	pcx_stream s;
	uint32_t repetitions = 0;
	uint8_t repeated = 0;
	uint32_t y;
	dd_status status;

	if (input->size < 128 || lf_file_u8(input, 0) != 0x0a || lf_file_u8(input, 2) != 1)
	{
		return lf_document_fail(d, DD_MALFORMED, "invalid PCX header");
	}

	width = 1 + (int16_t)lf_file_le16(input, 8) - (int16_t)lf_file_le16(input, 4);
	height = 1 + (int16_t)lf_file_le16(input, 10) - (int16_t)lf_file_le16(input, 6);
	bits = lf_file_u8(input, 3);
	planes = lf_file_u8(input, 65);
	bytes_per_line = (int16_t)lf_file_le16(input, 66);
	true_color = planes == 3 && bits == 8;
	indexed = planes == 1 && (bits == 1 || bits == 2 || bits == 4 || bits == 8);
	if (width <= 0 || height <= 0 || bytes_per_line <= 0 || (!true_color && !indexed) ||
	    bytes_per_line < (width * bits + 7) / 8)
	{
		return lf_document_fail(d, DD_MALFORMED, "invalid PCX dimensions or sample layout");
	}
	if (!lf_file_ok(input))
	{
		return input->failed;
	}

	format = true_color ? LF_DOCUMENT_STORAGE_BGR24 : lf_storage_from_bits(bits);
	stride = lf_document_row_bytes((uint32_t)width, format);
	row_bytes = (size_t)bytes_per_line * planes;
	status = lf_document_working_bytes(d, row_bytes + (stride > row_bytes ? stride : row_bytes));
	if (status != DD_OK)
	{
		return status;
	}
	memset(palette, 0, sizeof palette);
	end = input->size;

	if (indexed)
	{
		size_t i;
		entries = lf_palette_entries(format);
		colors = entries < 16 ? entries : 16;
		offset = 16;
		if (bits == 8 && input->size > 768 && lf_file_u8(input, input->size - 769) == 0x0c)
		{
			offset = input->size - 768;
			end = offset - 1;
			colors = entries;
			has_vga_palette = true;
		}
		for (i = 0; i < colors; ++i)
		{
			const uint8_t red = lf_file_u8(input, offset++);
			const uint8_t green = lf_file_u8(input, offset++);
			const uint8_t blue = lf_file_u8(input, offset++);
			palette[i] = 0xff000000u | ((uint32_t)red << 16) | ((uint32_t)green << 8) | blue;
		}
		if (!lf_file_ok(input))
		{
			return input->failed;
		}
		for (i = colors; i < entries; ++i)
		{
			palette[i] = 0xff000000u;
		}
		if (bits == 1 && palette[0] == palette[1])
		{
			palette[1] = 0xffffffffu;
		}
	}

	memset(&frame, 0, sizeof frame);
	frame.sequential = true;
	frame.width = (uint32_t)width;
	frame.height = (uint32_t)height;
	frame.storage = format;
	frame.palette.p = palette;
	frame.palette.len = lf_palette_entries(format);
	status = lf_document_begin(d, &frame);
	if (status != DD_OK)
	{
		return status;
	}
	plane = dd_arena_bytes(d->scratch, row_bytes);
	row = dd_arena_bytes(d->scratch, stride > row_bytes ? stride : row_bytes);
	/* Neither is empty, as bytes_per_line is positive, so a null is a refusal: a refused slice's len is 0 too. */
	if (plane.p == NULL || row.p == NULL)
	{
		return DD_LIMIT;
	}

	s.d = d;
	s.file = input;
	s.position = 128;
	s.end = end;
	s.next = NULL;
	s.available = 0;
	for (y = 0; y < (uint32_t)height; ++y)
	{
		size_t i;
		for (i = 0; i < plane.len; ++i)
		{
			if (repetitions == 0)
			{
				uint8_t value;
				if (s.position >= end)
				{
					return lf_document_fail(d, DD_TRUNCATED, "the PCX pixels are incomplete");
				}
				status = pcx_read_byte(&s, &value);
				if (status != DD_OK)
				{
					return status;
				}
				repetitions = (value & 0xc0) == 0xc0 ? value & 0x3fu : 1;
				if (repetitions == 0 || ((value & 0xc0) == 0xc0 && s.position >= end))
				{
					return lf_document_fail(d, DD_MALFORMED, "invalid PCX run");
				}
				if ((value & 0xc0) == 0xc0)
				{
					status = pcx_read_byte(&s, &repeated);
					if (status != DD_OK)
					{
						return status;
					}
				}
				else
				{
					repeated = value;
				}
			}
			plane.p[i] = repeated;
			--repetitions;
		}
		if (true_color)
		{
			const size_t line = (size_t)bytes_per_line;
			size_t x;
			for (x = 0; x < (size_t)width; ++x)
			{
				row.p[x * 3] = plane.p[2 * line + x];
				row.p[x * 3 + 1] = plane.p[line + x];
				row.p[x * 3 + 2] = plane.p[x];
			}
		}
		else
		{
			memcpy(row.p, plane.p, (size_t)bytes_per_line < stride ? (size_t)bytes_per_line : stride);
		}
		status = lf_document_row(d, y, lf_slice_u8_view(row));
		if (status != DD_OK)
		{
			return status;
		}
		lf_document_progress(d, y, (uint32_t)height);
	}
	if (indexed && bits == 8 && !has_vga_palette && s.position != end)
	{
		return lf_document_fail(d, DD_TRUNCATED, "the PCX trailing palette is incomplete");
	}
	status = lf_document_end(d);
	if (status != DD_OK)
	{
		return status;
	}
	d->result->info.width = (uint32_t)width;
	d->result->info.height = (uint32_t)height;
	d->result->info.storage = format;
	d->result->info.bits_per_pixel = (uint32_t)bits * planes;
	return DD_OK;
}
