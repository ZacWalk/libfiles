// This file is part of libfiles.
// Copyright 1998-2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Native GIF frames, local palettes, disposal and comments, through giflib.

#include "document_internal.h"
#include "write_internal.h"

#include <gif_lib.h>

#include <string.h>

// What giflib's input callback reads through: the decode, the next byte to read, and whether a read failed.
typedef struct gif_input
{
	lf_document_decode* d;
	uint64_t position;
	bool failed;
} gif_input;

// giflib's input: a read past what the file holds, or a stream that fails, is giflib's error, not the decode's. The
// read's failure is recorded in the input and cleared from the file, so the frames read before it are kept as a damaged
// stream, as they always were.
static int gif_read(GifFileType* file, GifByteType* bytes, int requested)
{
	gif_input* input = (gif_input*)file->UserData;
	uint64_t available;
	size_t count;

	if (requested <= 0)
	{
		return 0;
	}
	available = input->d->input->size - input->position;
	count = (uint64_t)requested < available ? (size_t)requested : (size_t)available;
	lf_file_read(input->d->input, input->position, lf_slice_u8_make(bytes, count));
	if (!lf_file_ok(input->d->input))
	{
		// A read refused for want of memory or past its limit fails this callback, and the decode reports a resource
		// limit.
		if (input->d->input->failed == DD_LIMIT || input->d->input->failed == DD_NO_MEMORY)
		{
			input->d->result->resource_limit = true;
		}
		input->failed = true;
		input->d->input->failed = DD_OK;
		return 0;
	}
	input->position += count;
	return (int)count;
}

static dd_string gif_joined(dd_arena* arena, dd_string first, const char* rest)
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

// One row of a frame: read by giflib, then delivered (the first frame) or kept for composition. complete is false when
// giflib fails.
static dd_status gif_row(lf_document_decode* d, GifFileType* file, const GifImageDesc* image, dd_slice_u8 row,
                         bool first, dd_slice_u8 saved, size_t stride, uint32_t y, uint32_t frame_width, bool* complete)
{
	dd_status status = lf_document_check_cancel(d);
	if (status != DD_OK)
	{
		return status;
	}
	*complete = DGifGetLine(file, row.p, image->Width) != GIF_ERROR;
	if (!*complete)
	{
		return DD_OK;
	}
	if (first)
	{
		return lf_document_row(d, y, lf_slice_u8_view(row));
	}
	memcpy(saved.p + (size_t)y * stride, row.p, frame_width);
	return DD_OK;
}

static dd_status gif_decode(lf_document_decode* d, GifFileType* file, gif_input* source)
{
	lf_document_info* info = &d->result->info;
	lf_byte_list comment = {NULL, 0, 0};
	dd_slice_u8 row = {NULL, 0};
	dd_slice_u8 saved = {NULL, 0};
	int32_t transparent = -1;
	uint32_t delay = 0;
	uint32_t disposal = 2;
	dd_string damage = {NULL, 0};
	bool done = false;
	dd_status status;

	info->width = (uint32_t)file->SWidth;
	info->height = (uint32_t)file->SHeight;
	info->storage = LF_DOCUMENT_STORAGE_INDEXED8;

	while (!done)
	{
		GifRecordType type = 0;

		status = lf_document_check_cancel(d);
		if (status != DD_OK)
		{
			return status;
		}
		if (DGifGetRecordType(file, &type) == GIF_ERROR)
		{
			if (source->failed || file->Error != D_GIF_ERR_READ_FAILED)
			{
				damage = dd_string_cstr("the GIF record stream is damaged");
			}
			break;
		}
		if (type == TERMINATE_RECORD_TYPE)
		{
			break;
		}
		if (type == IMAGE_DESC_RECORD_TYPE)
		{
			const GifImageDesc* image;
			const ColorMapObject* colors;
			uint32_t palette[256];
			lf_document_frame frame;
			size_t stride;
			bool first;
			bool complete = true;
			size_t i;
			uint32_t y;

			if (DGifGetImageDesc(file) == GIF_ERROR)
			{
				damage = dd_string_cstr("a GIF image descriptor is incomplete");
				break;
			}
			image = &file->Image;
			if (image->Left + image->Width > file->SWidth || image->Top + image->Height > file->SHeight ||
			    image->Width <= 0 || image->Height <= 0)
			{
				damage = dd_string_cstr("a GIF frame exceeds its canvas");
				break;
			}

			memset(palette, 0, sizeof palette);
			colors = image->ColorMap != NULL ? image->ColorMap : file->SColorMap;
			if (colors != NULL)
			{
				info->storage = lf_storage_from_bits((uint32_t)colors->BitsPerPixel);
				for (i = 0; (int)i < colors->ColorCount && i < 256; ++i)
				{
					palette[i] = 0xff000000u | ((uint32_t)colors->Colors[i].Red << 16) |
					             ((uint32_t)colors->Colors[i].Green << 8) | (uint32_t)colors->Colors[i].Blue;
				}
			}
			else
			{
				for (i = 0; i < 256; ++i)
				{
					palette[i] = (uint32_t)i * 0x010101u;
				}
			}
			memset(&frame, 0, sizeof frame);
			frame.left = image->Left;
			frame.top = image->Top;
			frame.width = (uint32_t)image->Width;
			frame.height = (uint32_t)image->Height;
			frame.storage = LF_DOCUMENT_STORAGE_INDEXED8;
			frame.sequential = image->Interlace == 0;
			frame.palette.p = palette;
			frame.palette.len = 256;
			frame.has_delay_ms = true;
			frame.delay_ms = delay;
			frame.has_disposal = true;
			frame.disposal = (uint32_t)disposal;
			if (transparent >= 0)
			{
				frame.has_transparent = true;
				frame.transparent = (uint32_t)transparent;
				frame.has_background = true;
				frame.background = (uint32_t)transparent;
			}
			info->interlace_passes = image->Interlace ? 4 : 1;
			stride = lf_document_row_bytes(frame.width, frame.storage);
			first = info->frames == 0;
			status = lf_document_working_bytes(d, stride + (first ? 0 : (uint64_t)stride * frame.height));
			if (status != DD_OK)
			{
				return status;
			}
			if (row.len < stride)
			{
				row = dd_arena_bytes(d->scratch, stride);
				if (row.p == NULL)
				{
					return DD_LIMIT;
				}
			}
			if (first)
			{
				status = lf_document_begin(d, &frame);
				if (status != DD_OK)
				{
					return status;
				}
			}
			else
			{
				const size_t needed = stride * frame.height;
				if (saved.len < needed)
				{
					saved = dd_arena_bytes(d->scratch, needed);
					if (saved.p == NULL)
					{
						return DD_LIMIT;
					}
				}
				memset(saved.p, 0, needed);
			}
			if (image->Interlace)
			{
				static const uint32_t offsets[4] = {0, 4, 2, 1};
				static const uint32_t jumps[4] = {8, 8, 4, 2};
				uint32_t pass;
				for (pass = 0; complete && pass < 4; ++pass)
				{
					for (y = offsets[pass]; complete && y < frame.height; y += jumps[pass])
					{
						status = gif_row(d, file, image, row, first, saved, stride, y, frame.width, &complete);
						if (status != DD_OK)
						{
							return status;
						}
					}
				}
			}
			else
			{
				for (y = 0; complete && y < frame.height; ++y)
				{
					status = gif_row(d, file, image, row, first, saved, stride, y, frame.width, &complete);
					if (status != DD_OK)
					{
						return status;
					}
				}
			}
			if (!complete)
			{
				damage = dd_string_cstr("a GIF frame is incomplete");
				break;
			}
			if (!first)
			{
				frame.sequential = true;
				status = lf_document_begin(d, &frame);
				if (status != DD_OK)
				{
					return status;
				}
				for (y = 0; y < frame.height; ++y)
				{
					status = lf_document_row(d, y, lf_view_u8_make(saved.p + (size_t)y * stride, stride));
					if (status != DD_OK)
					{
						return status;
					}
				}
			}
			status = lf_document_end(d);
			if (status != DD_OK)
			{
				return status;
			}
			transparent = -1;
			disposal = 2;
		}
		else if (type == EXTENSION_RECORD_TYPE)
		{
			int code = 0;
			GifByteType* extension = NULL;

			if (DGifGetExtension(file, &code, &extension) == GIF_ERROR)
			{
				damage = dd_string_cstr("a GIF extension block is incomplete");
				break;
			}
			while (extension != NULL)
			{
				if (code == COMMENT_EXT_FUNC_CODE)
				{
					const uint64_t total = (uint64_t)comment.len + extension[0];
					status = lf_document_working_bytes(d, total);
					if (status != DD_OK)
					{
						return status;
					}
					if (!lf_byte_list_append(d->scratch, &comment, lf_view_u8_make(extension + 1, extension[0])))
					{
						return DD_LIMIT;
					}
				}
				else if (code == GRAPHICS_EXT_FUNC_CODE)
				{
					if (extension[0] < 4)
					{
						damage = dd_string_cstr("a GIF control extension is incomplete");
						done = true;
						break;
					}
					transparent = (extension[1] & 1) != 0 ? extension[4] : -1;
					disposal = (extension[1] >> 2) & 7;
					delay = (uint32_t)(int16_t)(extension[2] | (extension[3] << 8)) * 10;
				}
				if (DGifGetExtensionNext(file, &extension) == GIF_ERROR)
				{
					damage = dd_string_cstr("a GIF extension block is incomplete");
					done = true;
					break;
				}
			}
		}
	}

	if (d->result->resource_limit)
	{
		return lf_document_fail(d, DD_LIMIT, "not enough memory to read the GIF");
	}
	if (info->frames == 0)
	{
		return lf_document_fail(d, DD_MALFORMED,
		                        damage.len == 0 ? "the GIF image data is incomplete" : (const char*)damage.p);
	}
	if (damage.len != 0)
	{
		lf_document_warn(d, gif_joined(d->scratch, damage, "; complete frames before it were kept"));
	}
	if (comment.len != 0 && d->output->metadata != NULL)
	{
		d->output->metadata(d->output->ctx, LF_DOCUMENT_METADATA_COMMENT, lf_byte_list_view(&comment));
	}
	info->bits_per_pixel = lf_storage_bits(info->storage);
	return DD_OK;
}

dd_status lf_document_gif(lf_document_decode* d)
{
	uint8_t signature[6];
	gif_input source;
	int error = 0;
	GifFileType* file;
	dd_status status;

	lf_file_read(d->input, 0, lf_slice_u8_make(signature, sizeof signature));
	if (!lf_file_ok(d->input))
	{
		return d->input->failed;
	}
	if (memcmp(signature, "GIF87a", 6) != 0 && memcmp(signature, "GIF89a", 6) != 0)
	{
		return lf_document_fail(d, DD_MALFORMED, "invalid GIF signature");
	}

	source.d = d;
	source.position = 0;
	source.failed = false;
	file = DGifOpen(&source, gif_read, &error);
	if (file == NULL)
	{
		return lf_document_fail(d, DD_MALFORMED, "the GIF header could not be read");
	}
	status = gif_decode(d, file, &source);
	if (status != DD_OK)
	{
		DGifCloseFile(file, &error);
		return status;
	}
	if (DGifCloseFile(file, &error) == GIF_ERROR)
	{
		return lf_document_fail(d, DD_MALFORMED, "the GIF stream could not be closed");
	}
	return DD_OK;
}
