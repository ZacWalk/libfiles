// This file is part of libfiles.
// Copyright 1998-2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Uncompressed native BMP rows, and 16- and 32-bit bitfields; a compressed DIB is DD_UNSUPPORTED, left to a
// decoder of the host's.

#include "document_internal.h"

#include <string.h>

dd_status lf_document_bmp(lf_document_decode* d)
{
	lf_file* input = d->input;
	int32_t width;
	int32_t signed_height;
	uint32_t compression;
	uint16_t source_bits;
	uint32_t height;
	lf_document_storage storage;
	uint32_t mask_offset = 54;
	uint32_t declared_colors;
	size_t entries;
	size_t colors;
	size_t minimum_offset;
	uint32_t declared_offset;
	uint64_t offset;
	size_t stride;
	uint32_t palette[256];
	lf_document_frame frame;
	dd_slice_u8 row;
	uint32_t y;
	dd_status status;

	if (input->size < 54 || lf_file_le16(input, 0) != 0x4d42 || lf_file_le32(input, 14) != 40 ||
	    lf_file_le16(input, 26) != 1)
	{
		return lf_document_fail(d, DD_MALFORMED, "invalid BMP header");
	}
	width = (int32_t)lf_file_le32(input, 18);
	signed_height = (int32_t)lf_file_le32(input, 22);
	if (width <= 0 || signed_height == 0 || signed_height == INT32_MIN)
	{
		return lf_document_fail(d, DD_MALFORMED, "invalid BMP dimensions");
	}
	compression = lf_file_le32(input, 30);
	source_bits = lf_file_le16(input, 28);
	if (compression != 0 && !(compression == 3 && (source_bits == 16 || source_bits == 32)))
	{
		return lf_document_fail(d, DD_UNSUPPORTED, "this BMP compression requires a different decoder");
	}
	height = (uint32_t)(signed_height < 0 ? -signed_height : signed_height);
	storage = lf_storage_from_bits(source_bits);
	if (compression == 3)
	{
		const uint32_t red = lf_file_le32(input, 54);
		const uint32_t green = lf_file_le32(input, 58);
		const uint32_t blue = lf_file_le32(input, 62);
		if (source_bits == 16 && red == 0x7c00 && green == 0x03e0 && blue == 0x001f)
		{
			storage = LF_DOCUMENT_STORAGE_BGR555;
		}
		else if (source_bits == 16 && red == 0xf800 && green == 0x07e0 && blue == 0x001f)
		{
			storage = LF_DOCUMENT_STORAGE_BGR565;
		}
		else
		{
			return lf_document_fail(d, DD_UNSUPPORTED, "unsupported BMP bitfield masks");
		}
		mask_offset += 12;
	}
	entries = lf_palette_entries(storage);
	declared_colors = lf_file_le32(input, 46);
	colors = declared_colors == 0 || declared_colors > entries ? entries : declared_colors;
	minimum_offset = mask_offset + colors * 4;
	declared_offset = lf_file_le32(input, 10);
	offset = declared_offset == 0 ? minimum_offset : declared_offset;
	stride = lf_document_row_bytes((uint32_t)width, storage);
	if (offset < minimum_offset || !lf_file_contains(input, offset, (uint64_t)stride * height))
	{
		return lf_document_fail(d, DD_TRUNCATED, "the BMP pixel data is truncated or its offset is invalid");
	}
	memset(palette, 0, sizeof palette);
	{
		size_t i;
		for (i = 0; i < entries; ++i)
		{
			const uint32_t gray = entries == 2 ? (uint32_t)(i * 255) : (uint32_t)i;
			palette[i] = 0xff000000u | gray * 0x010101u;
		}
		for (i = 0; i < colors; ++i)
		{
			palette[i] = lf_file_le32(input, mask_offset + i * 4) | 0xff000000u;
		}
	}
	if (!lf_file_ok(input))
	{
		return input->failed;
	}

	memset(&frame, 0, sizeof frame);
	frame.sequential = true;
	frame.width = (uint32_t)width;
	frame.height = height;
	frame.storage = storage;
	frame.palette.p = palette;
	frame.palette.len = entries;
	status = lf_document_working_bytes(d, stride);
	if (status != DD_OK)
	{
		return status;
	}
	status = lf_document_begin(d, &frame);
	if (status != DD_OK)
	{
		return status;
	}
	row = dd_arena_bytes(d->scratch, stride);
	if (row.p == NULL && stride != 0)
	{
		return DD_LIMIT;
	}
	for (y = 0; y < height; ++y)
	{
		const uint32_t source_y = signed_height < 0 ? y : height - 1 - y;
		lf_file_read(input, offset + (uint64_t)source_y * stride, row);
		if (!lf_file_ok(input))
		{
			return input->failed;
		}
		status = lf_document_row(d, y, lf_slice_u8_view(row));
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
	{
		lf_document_info* info = &d->result->info;
		info->width = (uint32_t)width;
		info->height = height;
		info->storage = storage;
		info->bits_per_pixel = storage == LF_DOCUMENT_STORAGE_BGR555 ? 15 : lf_storage_bits(storage);
		info->has_resolution = 1;
		info->pixels_per_meter_x = lf_file_le32(input, 38);
		info->pixels_per_meter_y = lf_file_le32(input, 42);
	}
	return DD_OK;
}
