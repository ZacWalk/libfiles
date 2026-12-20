// This file is part of libfiles.
// Copyright 1998-2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: WPG level 1 and 2 native rasters, palettes and byte-run decoding.

#include "document_internal.h"
#include "decode_internal.h"
#include "write_internal.h"

#include <string.h>

typedef struct palette_color
{
	uint8_t red;
	uint8_t blue;
	uint8_t green;
} palette_color;

// clang-format off
static const palette_color default_palette[256] = {
	{0, 0, 0}, {0, 0, 168}, {0, 168, 0}, {0, 168, 168},
	{168, 0, 0}, {168, 0, 168}, {168, 84, 0}, {168, 168, 168},
	{84, 84, 84}, {84, 84, 252}, {84, 252, 84}, {84, 252, 252},
	{252, 84, 84}, {252, 84, 252}, {252, 252, 84}, {252, 252, 252},
	{0, 0, 0}, {20, 20, 20}, {32, 32, 32}, {44, 44, 44},
	{56, 56, 56}, {68, 68, 68}, {80, 80, 80}, {96, 96, 96},
	{112, 112, 112}, {128, 128, 128}, {144, 144, 144}, {160, 160, 160},
	{180, 180, 180}, {200, 200, 200}, {224, 224, 224}, {252, 252, 252},
	{0, 0, 252}, {64, 0, 252}, {124, 0, 252}, {188, 0, 252},
	{252, 0, 252}, {252, 0, 188}, {252, 0, 124}, {252, 0, 64},
	{252, 0, 0}, {252, 64, 0}, {252, 124, 0}, {252, 188, 0},
	{252, 252, 0}, {188, 252, 0}, {124, 252, 0}, {64, 252, 0},
	{0, 252, 0}, {0, 252, 64}, {0, 252, 124}, {0, 252, 188},
	{0, 252, 252}, {0, 188, 252}, {0, 124, 252}, {0, 64, 252},
	{124, 124, 252}, {156, 124, 252}, {188, 124, 252}, {220, 124, 252},
	{252, 124, 252}, {252, 124, 220}, {252, 124, 188}, {252, 124, 156},
	{252, 124, 124}, {252, 156, 124}, {252, 188, 124}, {252, 220, 124},
	{252, 252, 124}, {220, 252, 124}, {188, 252, 124}, {156, 252, 124},
	{124, 252, 124}, {124, 252, 156}, {124, 252, 188}, {124, 252, 220},
	{124, 252, 252}, {124, 220, 252}, {124, 188, 252}, {124, 156, 252},
	{180, 180, 252}, {196, 180, 252}, {216, 180, 252}, {232, 180, 252},
	{252, 180, 252}, {252, 180, 232}, {252, 180, 216}, {252, 180, 196},
	{252, 180, 180}, {252, 196, 180}, {252, 216, 180}, {252, 232, 180},
	{252, 252, 180}, {232, 252, 180}, {216, 252, 180}, {196, 252, 180},
	{180, 220, 180}, {180, 252, 196}, {180, 252, 216}, {180, 252, 232},
	{180, 252, 252}, {180, 232, 252}, {180, 216, 252}, {180, 196, 252},
	{0, 0, 112}, {28, 0, 112}, {56, 0, 112}, {84, 0, 112},
	{112, 0, 112}, {112, 0, 84}, {112, 0, 56}, {112, 0, 28},
	{112, 0, 0}, {112, 28, 0}, {112, 56, 0}, {112, 84, 0},
	{112, 112, 0}, {84, 112, 0}, {56, 112, 0}, {28, 112, 0},
	{0, 112, 0}, {0, 112, 28}, {0, 112, 56}, {0, 112, 84},
	{0, 112, 112}, {0, 84, 112}, {0, 56, 112}, {0, 28, 112},
	{56, 56, 112}, {68, 56, 112}, {84, 56, 112}, {96, 56, 112},
	{112, 56, 112}, {112, 56, 96}, {112, 56, 84}, {112, 56, 68},
	{112, 56, 56}, {112, 68, 56}, {112, 84, 56}, {112, 96, 56},
	{112, 112, 56}, {96, 112, 56}, {84, 112, 56}, {68, 112, 56},
	{56, 112, 56}, {56, 112, 69}, {56, 112, 84}, {56, 112, 96},
	{56, 112, 112}, {56, 96, 112}, {56, 84, 112}, {56, 68, 112},
	{80, 80, 112}, {88, 80, 112}, {96, 80, 112}, {104, 80, 112},
	{112, 80, 112}, {112, 80, 104}, {112, 80, 96}, {112, 80, 88},
	{112, 80, 80}, {112, 88, 80}, {112, 96, 80}, {112, 104, 80},
	{112, 112, 80}, {104, 112, 80}, {96, 112, 80}, {88, 112, 80},
	{80, 112, 80}, {80, 112, 88}, {80, 112, 96}, {80, 112, 104},
	{80, 112, 112}, {80, 114, 112}, {80, 96, 112}, {80, 88, 112},
	{0, 0, 64}, {16, 0, 64}, {32, 0, 64}, {48, 0, 64},
	{64, 0, 64}, {64, 0, 48}, {64, 0, 32}, {64, 0, 16},
	{64, 0, 0}, {64, 16, 0}, {64, 32, 0}, {64, 48, 0},
	{64, 64, 0}, {48, 64, 0}, {32, 64, 0}, {16, 64, 0},
	{0, 64, 0}, {0, 64, 16}, {0, 64, 32}, {0, 64, 48},
	{0, 64, 64}, {0, 48, 64}, {0, 32, 64}, {0, 16, 64},
	{32, 32, 64}, {40, 32, 64}, {48, 32, 64}, {56, 32, 64},
	{64, 32, 64}, {64, 32, 56}, {64, 32, 48}, {64, 32, 40},
	{64, 32, 32}, {64, 40, 32}, {64, 48, 32}, {64, 56, 32},
	{64, 64, 32}, {56, 64, 32}, {48, 64, 32}, {40, 64, 32},
	{32, 64, 32}, {32, 64, 40}, {32, 64, 48}, {32, 64, 56},
	{32, 64, 64}, {32, 56, 64}, {32, 48, 64}, {32, 40, 64},
	{44, 44, 64}, {48, 44, 64}, {52, 44, 64}, {60, 44, 64},
	{64, 44, 64}, {64, 44, 60}, {64, 44, 52}, {64, 44, 48},
	{64, 44, 44}, {64, 48, 44}, {64, 52, 44}, {64, 60, 44},
	{64, 64, 44}, {60, 64, 44}, {52, 64, 44}, {48, 64, 44},
	{44, 64, 44}, {44, 64, 48}, {44, 64, 52}, {44, 64, 60},
	{44, 64, 64}, {44, 60, 64}, {44, 55, 64}, {44, 48, 64},
	{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0},
	{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}
};
// clang-format on

// The run's rows, as the decoder fills them: each row is delivered as it completes, or kept for the composition of a
// later frame.
typedef struct wpg_rows
{
	lf_document_decode* d;
	lf_document_frame frame;
	size_t stride;
	size_t packed;
	size_t x;
	uint32_t y;
	bool first;
	dd_slice_u8 line;
	dd_slice_u8 saved;
} wpg_rows;

static uint32_t record_size(lf_cursor* input)
{
	const uint8_t first = lf_cursor_u8(input);
	uint16_t value;

	if (first != 255)
	{
		return first;
	}
	value = lf_cursor_le16(input);
	return value < 0x8000 ? value : ((value & 0x7fffu) << 16) | lf_cursor_le16(input);
}

static dd_status wpg_rows_init(wpg_rows* rows, lf_document_decode* d, lf_document_frame frame)
{
	dd_status status;

	rows->d = d;
	rows->frame = frame;
	rows->stride = lf_document_row_bytes(frame.width, frame.storage);
	rows->packed = ((size_t)frame.width * lf_storage_bits(frame.storage) + 7) / 8;
	rows->x = 0;
	rows->y = 0;
	rows->first = d->result->info.frames == 0;
	rows->line.p = NULL;
	rows->line.len = 0;
	rows->saved.p = NULL;
	rows->saved.len = 0;
	status = lf_document_working_bytes(d, rows->stride + (rows->first ? 0 : (uint64_t)rows->stride * frame.height));
	if (status != DD_OK)
	{
		return status;
	}
	rows->line = dd_arena_bytes(d->scratch, rows->stride);
	if (rows->line.p == NULL && rows->stride != 0)
	{
		return DD_LIMIT;
	}
	if (rows->first)
	{
		return lf_document_begin(d, &frame);
	}
	rows->saved = dd_arena_bytes(d->scratch, rows->stride * frame.height);
	if (rows->saved.p == NULL && rows->stride * frame.height != 0)
	{
		return DD_LIMIT;
	}
	return DD_OK;
}

static dd_status wpg_store(wpg_rows* rows)
{
	size_t i;

	if (rows->y >= rows->frame.height)
	{
		return lf_document_fail(rows->d, DD_MALFORMED, "a WPG run exceeds its raster");
	}
	if (rows->frame.storage == LF_DOCUMENT_STORAGE_BGR24)
	{
		for (i = 0; i < rows->packed; i += 3)
		{
			const uint8_t swap = rows->line.p[i];
			rows->line.p[i] = rows->line.p[i + 2];
			rows->line.p[i + 2] = swap;
		}
	}
	if (rows->first)
	{
		const dd_status status = lf_document_row(rows->d, rows->y, lf_slice_u8_view(rows->line));
		if (status != DD_OK)
		{
			return status;
		}
	}
	else
	{
		memcpy(rows->saved.p + (size_t)rows->y * rows->stride, rows->line.p, rows->stride);
	}
	++rows->y;
	return DD_OK;
}

static dd_status wpg_put(wpg_rows* rows, uint8_t value)
{
	if (rows->y >= rows->frame.height)
	{
		return DD_OK;
	}
	rows->line.p[rows->x++] = value;
	if (rows->x == rows->packed)
	{
		const dd_status status = wpg_store(rows);
		if (status != DD_OK)
		{
			return status;
		}
		rows->x = 0;
	}
	return DD_OK;
}

static dd_status wpg_repeat(wpg_rows* rows, uint32_t count)
{
	uint32_t i;

	if (count != 0 && (rows->x != 0 || rows->y == 0))
	{
		return lf_document_fail(rows->d, DD_MALFORMED, "a WPG row repeat has no complete preceding row");
	}
	for (i = 0; i < count; ++i)
	{
		const dd_status status = wpg_store(rows);
		if (status != DD_OK)
		{
			return status;
		}
	}
	return DD_OK;
}

static dd_status wpg_finish(wpg_rows* rows)
{
	uint32_t row;
	dd_status status;

	if (rows->y != rows->frame.height || rows->x != 0)
	{
		return lf_document_fail(rows->d, DD_MALFORMED, "the WPG raster is incomplete");
	}
	if (!rows->first)
	{
		status = lf_document_begin(rows->d, &rows->frame);
		if (status != DD_OK)
		{
			return status;
		}
		for (row = 0; row < rows->frame.height; ++row)
		{
			status = lf_document_row(rows->d, row,
			                         lf_view_u8_make(rows->saved.p + (size_t)row * rows->stride, rows->stride));
			if (status != DD_OK)
			{
				return status;
			}
		}
	}
	return lf_document_end(rows->d);
}

static dd_status unpack_wpg1(lf_cursor* input, wpg_rows* rows)
{
	dd_status status;

	while (rows->y < rows->frame.height)
	{
		uint32_t count;
		uint8_t control;

		status = lf_document_check_cancel(rows->d);
		if (status != DD_OK)
		{
			return status;
		}
		control = lf_cursor_u8(input);
		if (!lf_file_ok(input->file))
		{
			return input->file->failed;
		}
		count = control & 0x7fu;
		if ((control & 0x80) != 0)
		{
			uint8_t value = 255;
			uint32_t repeats;
			uint32_t i;

			if (count != 0)
			{
				value = lf_cursor_u8(input);
				if (!lf_file_ok(input->file))
				{
					return input->file->failed;
				}
			}
			repeats = count != 0 ? count : lf_cursor_u8(input);
			if (!lf_file_ok(input->file))
			{
				return input->file->failed;
			}
			for (i = 0; i < repeats; ++i)
			{
				status = wpg_put(rows, value);
				if (status != DD_OK)
				{
					return status;
				}
			}
		}
		else if (count != 0)
		{
			uint32_t i;
			for (i = 0; i < count; ++i)
			{
				const uint8_t value = lf_cursor_u8(input);
				if (!lf_file_ok(input->file))
				{
					return input->file->failed;
				}
				status = wpg_put(rows, value);
				if (status != DD_OK)
				{
					return status;
				}
			}
		}
		else
		{
			const uint8_t times = lf_cursor_u8(input);
			if (!lf_file_ok(input->file))
			{
				return input->file->failed;
			}
			status = wpg_repeat(rows, times);
			if (status != DD_OK)
			{
				return status;
			}
		}
	}
	return DD_OK;
}

static dd_status unpack_wpg2(lf_cursor* input, wpg_rows* rows)
{
	uint32_t sample_size = 1;
	uint8_t sample[8];
	dd_status status;

	memset(sample, 0, sizeof sample);
	while (rows->y < rows->frame.height)
	{
		uint8_t control;

		status = lf_document_check_cancel(rows->d);
		if (status != DD_OK)
		{
			return status;
		}
		control = lf_cursor_u8(input);
		if (!lf_file_ok(input->file))
		{
			return input->file->failed;
		}
		if (control == 0x7d)
		{
			sample_size = lf_cursor_u8(input);
			if (!lf_file_ok(input->file))
			{
				return input->file->failed;
			}
			if (sample_size == 0 || sample_size > sizeof sample)
			{
				return lf_document_fail(rows->d, DD_MALFORMED, "invalid WPG sample size");
			}
		}
		else if (control == 0x7e)
		{
			lf_document_warn(rows->d, dd_string_cstr("the WPG XOR token is not supported"));
		}
		else if (control == 0x7f || control == 0xff)
		{
			const uint32_t count = ((uint32_t)lf_cursor_u8(input) + 1) * sample_size;
			uint32_t i;
			if (!lf_file_ok(input->file))
			{
				return input->file->failed;
			}
			for (i = 0; i < count; ++i)
			{
				status = wpg_put(rows, control == 0xff ? 255 : 0);
				if (status != DD_OK)
				{
					return status;
				}
			}
		}
		else if (control == 0xfe)
		{
			const uint32_t times = (uint32_t)lf_cursor_u8(input) + 1;
			if (!lf_file_ok(input->file))
			{
				return input->file->failed;
			}
			status = wpg_repeat(rows, times);
			if (status != DD_OK)
			{
				return status;
			}
		}
		else if (control == 0xfd || (control & 0x80) != 0)
		{
			const uint32_t count = control == 0xfd ? (uint32_t)lf_cursor_u8(input) + 1 : (uint32_t)(control & 0x7f) + 1;
			uint32_t i;
			if (control != 0xfd)
			{
				lf_cursor_read(input, lf_slice_u8_make(sample, sample_size));
			}
			if (!lf_file_ok(input->file))
			{
				return input->file->failed;
			}
			for (i = 0; i < count; ++i)
			{
				uint32_t j;
				for (j = 0; j < sample_size; ++j)
				{
					status = wpg_put(rows, sample[j]);
					if (status != DD_OK)
					{
						return status;
					}
				}
			}
		}
		else
		{
			uint32_t i;
			for (i = 0; i < sample_size * ((uint32_t)control + 1); ++i)
			{
				const uint8_t value = lf_cursor_u8(input);
				if (!lf_file_ok(input->file))
				{
					return input->file->failed;
				}
				status = wpg_put(rows, value);
				if (status != DD_OK)
				{
					return status;
				}
			}
		}
	}
	return DD_OK;
}

// The decode proper: the records of the file, in order, with every raster it completes delivered to the sink.
static dd_status wpg_decode(lf_document_decode* d)
{
	lf_file* file = d->input;
	lf_document_info* info = &d->result->info;
	lf_cursor input;
	uint64_t next;
	uint32_t palette[256];
	uint32_t colors = 0;
	uint32_t precision = 0;
	uint16_t level;
	dd_status status;

	if (file->size < 18 || lf_file_le32(file, 0) != 0x435057ffu || (lf_file_le16(file, 8) >> 8) != 0x16 ||
	    lf_file_le16(file, 14) != 0)
	{
		return lf_document_fail(d, DD_MALFORMED, "invalid WPG header");
	}
	level = lf_file_le16(file, 10);
	if (level != 1 && level != 2)
	{
		return lf_document_fail(d, DD_UNSUPPORTED, "unsupported WPG level");
	}
	input.file = file;
	input.pos = 18;
	next = lf_file_le32(file, 4);
	memset(palette, 0, sizeof palette);

	while (input.pos < file->size)
	{
		uint8_t type;
		uint32_t length;

		status = lf_document_check_cancel(d);
		if (status != DD_OK)
		{
			return status;
		}
		if (next <= file->size)
		{
			lf_cursor_seek(&input, next);
		}
		else
		{
			lf_document_warn(d, dd_string_cstr("an invalid WPG record offset was read sequentially"));
		}
		if (!lf_file_ok(file))
		{
			return file->failed;
		}
		if (input.pos == file->size)
		{
			break;
		}
		if (level == 2)
		{
			lf_cursor_u8(&input);
			if (!lf_file_ok(file))
			{
				return file->failed;
			}
		}
		type = lf_cursor_u8(&input);
		if (level == 2)
		{
			record_size(&input);
			if (!lf_file_ok(file))
			{
				return file->failed;
			}
		}
		length = record_size(&input);
		if (!lf_file_ok(file))
		{
			return file->failed;
		}
		next = input.pos + length;
		if ((level == 1 && type == 0x0e) || (level == 2 && type == 0x0c))
		{
			const uint16_t start = lf_cursor_le16(&input);
			size_t i;
			const uint16_t count = lf_cursor_le16(&input);
			colors = count < 256 ? count : 256;
			if (!lf_file_ok(file))
			{
				return file->failed;
			}
			for (i = start < colors ? start : colors; i < colors; ++i)
			{
				const uint8_t red = lf_cursor_u8(&input);
				const uint8_t green = lf_cursor_u8(&input);
				const uint8_t blue = lf_cursor_u8(&input);
				palette[i] = 0xff000000u | ((uint32_t)red << 16) | ((uint32_t)green << 8) | blue;
				if (level == 2)
				{
					lf_cursor_u8(&input);
				}
				if (!lf_file_ok(file))
				{
					return file->failed;
				}
			}
		}
		else if ((level == 1 && (type == 0x0b || type == 0x14)) || (level == 2 && type == 0x0e))
		{
			uint16_t width;
			uint16_t height;
			uint32_t bits = 0;
			uint32_t compression = 1;
			lf_document_frame frame;
			size_t entries;
			wpg_rows rows;

			if (level == 1 && type == 0x14)
			{
				lf_cursor_skip(&input, 10);
			}
			width = lf_cursor_le16(&input);
			height = lf_cursor_le16(&input);
			if (level == 1)
			{
				bits = lf_cursor_le16(&input);
				lf_cursor_skip(&input, 4);
			}
			else
			{
				const uint8_t depth = lf_cursor_u8(&input);
				compression = lf_cursor_u8(&input);
				if (!lf_file_ok(file))
				{
					return file->failed;
				}
				if (compression > 1)
				{
					continue;
				}
				bits = depth == 1 ? 1 : depth == 2 ? 2 : depth == 3 ? 4 : depth == 4 ? 8 : depth == 8 ? 24 : 0;
				if (bits == 0)
				{
					continue;
				}
			}
			if (!lf_file_ok(file))
			{
				return file->failed;
			}
			if (width == 0 || height == 0 || (bits != 1 && bits != 2 && bits != 4 && bits != 8 && bits != 24))
			{
				return lf_document_fail(d, DD_MALFORMED, "invalid WPG raster layout");
			}

			memset(&frame, 0, sizeof frame);
			frame.width = width;
			frame.height = height;
			frame.storage = lf_storage_from_bits(bits);
			frame.sequential = false;
			entries = lf_palette_entries(frame.storage);
			if (colors == 0 && entries != 0)
			{
				size_t i;
				colors = (uint32_t)entries;
				for (i = 0; i < colors; ++i)
				{
					const palette_color c = default_palette[i];
					palette[i] = 0xff000000u | ((uint32_t)c.red << 16) | ((uint32_t)c.green << 8) | c.blue;
				}
			}
			if (bits == 1 && (palette[0] & 0xffffffu) == 0 && (palette[1] & 0xffffffu) == 0)
			{
				palette[1] = 0xffffffffu;
			}
			{
				size_t i;
				for (i = 0; i < 256; ++i)
				{
					palette[i] |= 0xff000000u;
				}
			}
			frame.palette.p = palette;
			frame.palette.len = entries;
			status = wpg_rows_init(&rows, d, frame);
			if (status != DD_OK)
			{
				return status;
			}
			if (level == 1)
			{
				status = unpack_wpg1(&input, &rows);
			}
			else if (compression != 0)
			{
				status = unpack_wpg2(&input, &rows);
			}
			else
			{
				status = DD_OK;
				while (rows.y < height)
				{
					lf_cursor_read(&input, lf_slice_u8_make(rows.line.p, rows.packed));
					if (!lf_file_ok(file))
					{
						return file->failed;
					}
					status = wpg_store(&rows);
					if (status != DD_OK)
					{
						return status;
					}
				}
			}
			if (status != DD_OK)
			{
				return status;
			}
			status = wpg_finish(&rows);
			if (status != DD_OK)
			{
				return status;
			}
			info->width = width;
			info->height = height;
			info->storage = frame.storage;
			info->bits_per_pixel = (uint32_t)bits;
			if (level == 1 && type == 0x14)
			{
				colors = 0;
			}
		}
		else if (level == 2 && type == 1)
		{
			lf_cursor_skip(&input, 4);
			precision = lf_cursor_u8(&input);
			if (!lf_file_ok(file))
			{
				return file->failed;
			}
		}
		else if (level == 2 && type == 0x1b)
		{
			const uint16_t flags = lf_cursor_le16(&input);
			if ((flags & 0x80) != 0)
			{
				lf_cursor_skip(&input, 4);
			}
			if ((flags & 0x20) != 0)
			{
				lf_cursor_skip(&input, precision != 0 ? 4 : 2);
			}
			if ((flags & 0x10) != 0)
			{
				lf_cursor_skip(&input, 4);
			}
			if ((flags & 0x18) != 0)
			{
				lf_cursor_skip(&input, 8);
			}
			if ((flags & 0x14) != 0)
			{
				lf_cursor_skip(&input, 8);
			}
			if ((flags & 2) != 0)
			{
				lf_cursor_skip(&input, 16);
			}
			if ((flags & 1) != 0)
			{
				lf_cursor_skip(&input, 8);
			}
			if (!lf_file_ok(file))
			{
				return file->failed;
			}
		}
	}
	if (info->frames == 0)
	{
		return lf_document_fail(d, DD_MALFORMED, "the WPG contains no complete raster");
	}
	return DD_OK;
}

static dd_string wpg_joined(dd_arena* arena, dd_string first, const char* rest)
{
	const size_t rest_len = strlen(rest);
	dd_string out = {NULL, 0};
	dd_slice_u8 s = dd_arena_bytes(arena, first.len + rest_len + 1);
	if (s.p == NULL)
	{
		return out;
	}
	if (first.len != 0)
	{
		memcpy(s.p, first.p, first.len);
	}
	memcpy(s.p + first.len, rest, rest_len);
	s.p[first.len + rest_len] = 0;
	out.p = s.p;
	out.len = first.len + rest_len;
	return out;
}

// A WPG that stops after a complete raster keeps the rasters, with a warning, unless the stop was the caller's or the
// budget's.
dd_status lf_document_wpg(lf_document_decode* d)
{
	const dd_status status = wpg_decode(d);
	const bool file_failed = !lf_file_ok(d->input);

	if (status == DD_OK && !file_failed)
	{
		return DD_OK;
	}
	if (d->result->info.frames == 0)
	{
		return file_failed ? d->input->failed : status;
	}
	if (file_failed)
	{
		const char* text = d->input->failure_text != NULL     ? d->input->failure_text
		                   : d->input->failed == DD_TRUNCATED ? "read past the end of the file"
		                   : d->input->failed == DD_TOO_LARGE ? "read too large to hold"
		                                                      : "the file could not be read";
		lf_document_warn(d, wpg_joined(d->scratch, dd_string_cstr(text), "; complete WPG rasters were kept"));
		d->input->failed = DD_OK;
		return DD_OK;
	}
	if (d->result->refused || d->result->cancelled || d->result->resource_limit || status == DD_LIMIT ||
	    status == DD_CANCELLED || status == DD_REFUSED)
	{
		return status;
	}
	lf_document_warn(d, wpg_joined(d->scratch, d->result->error_text, "; complete WPG rasters were kept"));
	d->result->error_text = dd_string_cstr("");
	return DD_OK;
}
