// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: A native document as a GIF, with giflib: indexed frames with their offsets, delays, disposals, transparency
// and local palettes, the comments, and a looping animation's NETSCAPE2.0 extension. A fenced adapter to giflib, whose
// failures are its error returns; giflib allocates its writer and colour maps itself, and they go back to it. The file
// is made in the job's arena. Built with LIBFILES_GIF; gif_none.c stands in without it.

#include "encode_document_internal.h"

#include "write_internal.h"

#include <gif_lib.h>
#include <string.h>

typedef struct gif_output
{
	dd_arena* arena;
	lf_byte_list bytes;
	bool failed;
} gif_output;

/* giflib's output function: what it writes, appended in the arena. */
static int gif_write(GifFileType* file, const GifByteType* bytes, int count)
{
	gif_output* output = (gif_output*)file->UserData;
	if (count < 0)
	{
		return 0;
	}
	if (!lf_byte_list_append(output->arena, &output->bytes, lf_view_u8_make(bytes, (size_t)count)))
	{
		output->failed = true;
		return 0;
	}
	return count;
}

static ColorMapObject* gif_make_palette(dd_view_u32 source)
{
	ColorMapObject* map;
	size_t i;

	if (source.len == 0 || source.len > 256 || (source.len & (source.len - 1)) != 0)
	{
		return NULL;
	}
	map = GifMakeMapObject((int)source.len, NULL);
	if (map == NULL)
	{
		return NULL;
	}
	for (i = 0; i < source.len; ++i)
	{
		map->Colors[i].Red = (GifByteType)(source.p[i] >> 16);
		map->Colors[i].Green = (GifByteType)(source.p[i] >> 8);
		map->Colors[i].Blue = (GifByteType)source.p[i];
	}
	return map;
}

static bool gif_same_palette(const ColorMapObject* map, dd_view_u32 source)
{
	size_t i;

	if (map == NULL || map->ColorCount < 0 || (size_t)map->ColorCount != source.len)
	{
		return false;
	}
	for (i = 0; i < source.len; ++i)
	{
		if (map->Colors[i].Red != (GifByteType)(source.p[i] >> 16) ||
		    map->Colors[i].Green != (GifByteType)(source.p[i] >> 8) || map->Colors[i].Blue != (GifByteType)source.p[i])
		{
			return false;
		}
	}
	return true;
}

/* The frame's one transparent index - its own, or the palette entry whose alpha is 0 - or -1 for none. False, with
   error set, for alpha a GIF cannot say. */
static bool gif_transparency(const lf_decoded_frame* frame, int32_t* transparent, const char** error)
{
	size_t i;

	*transparent = frame->has_transparent ? (int32_t)frame->transparent : -1;
	if (frame->has_transparent && frame->transparent >= frame->palette.len)
	{
		*error = "GIF transparency index is out of range";
		return false;
	}
	for (i = 0; i < frame->palette.len; ++i)
	{
		const uint8_t alpha = (uint8_t)(frame->palette.p[i] >> 24);
		if (alpha != 0 && alpha != 255)
		{
			*error = "GIF cannot represent partial palette alpha";
			return false;
		}
		if (alpha == 0)
		{
			if (*transparent >= 0 && *transparent != (int32_t)i)
			{
				*error = "GIF has more than one transparent palette entry";
				return false;
			}
			*transparent = (int32_t)i;
		}
	}
	return true;
}

/* The giflib objects an encode holds, given back to giflib whatever the encode came to. */
typedef struct gif_held
{
	GifFileType* file;
	ColorMapObject* global;
	ColorMapObject* local;
} gif_held;

static void gif_release(gif_held* held)
{
	int error_code = 0;

	if (held->local != NULL)
	{
		GifFreeMapObject(held->local);
		held->local = NULL;
	}
	if (held->file != NULL)
	{
		(void)EGifCloseFile(held->file, &error_code);
		held->file = NULL;
	}
	if (held->global != NULL)
	{
		GifFreeMapObject(held->global);
		held->global = NULL;
	}
}

static lf_doc_result gif_check(const lf_doc_job* j, const lf_decoded_document* document)
{
	const char* why = NULL;
	size_t i;

	(void)j;
	if (!lf_doc_valid_document(document, LF_IMAGE_FORMAT_GIF, &why))
	{
		return lf_doc_fail(DD_INVALID_ARGUMENT, why);
	}
	if (document->info.width > 65535u || document->info.height > 65535u)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "GIF canvas exceeds its 16-bit dimensions");
	}
	for (i = 0; i < document->frames.len; ++i)
	{
		const lf_decoded_frame* frame = &document->frames.p[i];
		if (lf_palette_entries(frame->storage) == 0)
		{
			return lf_doc_fail(DD_UNSUPPORTED, "GIF encoding requires indexed frames");
		}
		if (frame->palette.len == 0 || frame->palette.len > 256)
		{
			return lf_doc_fail(DD_UNSUPPORTED, "GIF frame palette is invalid");
		}
		if (frame->left > 65535 || frame->top > 65535 || frame->width > 65535u || frame->height > 65535u)
		{
			return lf_doc_fail(DD_UNSUPPORTED, "GIF frame exceeds its 16-bit dimensions");
		}
	}
	return lf_doc_made(dd_view_u8_make(NULL, 0));
}

/* The comments, a block at a time in sub-blocks of 255, and a looping animation's application extension. */
static lf_doc_result gif_put_extensions(gif_held* held, const lf_decoded_document* document)
{
	size_t i;

	for (i = 0; i < document->metadata.len; ++i)
	{
		const lf_decoded_metadata* block = &document->metadata.p[i];
		size_t at;

		if (block->kind != LF_DOCUMENT_METADATA_COMMENT || block->bytes.len == 0)
		{
			continue;
		}
		for (at = 0; at < block->bytes.len;)
		{
			const size_t count = block->bytes.len - at < 255 ? block->bytes.len - at : 255;
			if (EGifPutExtension(held->file, COMMENT_EXT_FUNC_CODE, (int)count, block->bytes.p + at) == GIF_ERROR)
			{
				return lf_doc_fail(DD_MALFORMED, "could not write GIF comment");
			}
			at += count;
		}
	}
	if (document->frames.len > 1)
	{
		static const uint8_t application[11] = {'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0'};
		static const uint8_t loop[3] = {1, 0, 0};
		if (EGifPutExtensionLeader(held->file, APPLICATION_EXT_FUNC_CODE) == GIF_ERROR ||
		    EGifPutExtensionBlock(held->file, (int)sizeof application, application) == GIF_ERROR ||
		    EGifPutExtensionBlock(held->file, (int)sizeof loop, loop) == GIF_ERROR ||
		    EGifPutExtensionTrailer(held->file) == GIF_ERROR)
		{
			return lf_doc_fail(DD_MALFORMED, "could not write GIF animation extension");
		}
	}
	return lf_doc_made(dd_view_u8_make(NULL, 0));
}

/* One frame: its control extension, its descriptor and local palette, and its rows of indices. */
static lf_doc_result gif_put_frame(lf_doc_job* j, gif_held* held, const lf_decoded_document* document, size_t i,
                                   GifByteType* indices)
{
	const lf_decoded_frame* frame = &document->frames.p[i];
	const char* error = NULL;
	int32_t transparent = -1;
	uint32_t delay;
	uint32_t disposal;
	uint8_t control[4];
	uint32_t y;

	if (!gif_transparency(frame, &transparent, &error))
	{
		return lf_doc_fail(DD_UNSUPPORTED, error);
	}
	delay = frame->has_delay_ms ? frame->delay_ms / 10 : 0;
	delay = delay < 65535u ? delay : 65535u;
	disposal = frame->has_disposal ? frame->disposal : 0;
	disposal = disposal < 7u ? disposal : 7u;
	control[0] = (uint8_t)(((disposal & 7) << 2) | (transparent >= 0 ? 1u : 0u));
	control[1] = (uint8_t)delay;
	control[2] = (uint8_t)(delay >> 8);
	control[3] = (uint8_t)(transparent < 0 ? 0 : transparent);
	if (EGifPutExtension(held->file, GRAPHICS_EXT_FUNC_CODE, (int)sizeof control, control) == GIF_ERROR)
	{
		return lf_doc_fail(DD_MALFORMED, "could not write GIF frame control");
	}

	if (!gif_same_palette(held->global, frame->palette))
	{
		held->local = gif_make_palette(frame->palette);
		if (held->local == NULL)
		{
			return lf_doc_fail(DD_UNSUPPORTED, "GIF local palette is invalid");
		}
	}
	if (EGifPutImageDesc(held->file, frame->left, frame->top, (int)frame->width, (int)frame->height, false,
	                     held->local) == GIF_ERROR)
	{
		return lf_doc_fail(DD_MALFORMED, "could not write GIF frame descriptor");
	}

	for (y = 0; y < frame->height; ++y)
	{
		const uint8_t* source = frame->pixels.p + (size_t)y * frame->stride;
		uint32_t x;

		if (j->stopped)
		{
			return lf_doc_cancelled();
		}
		for (x = 0; x < frame->width; ++x)
		{
			indices[x] = (GifByteType)lf_doc_index_at(frame, source, x);
		}
		if (EGifPutLine(held->file, indices, (int)frame->width) == GIF_ERROR)
		{
			return lf_doc_fail(DD_MALFORMED, "could not write GIF pixels");
		}
		lf_doc_progress(j, (uint64_t)i * frame->height + y + 1, (uint64_t)document->frames.len * frame->height);
	}
	if (held->local != NULL)
	{
		GifFreeMapObject(held->local);
		held->local = NULL;
	}
	return lf_doc_made(dd_view_u8_make(NULL, 0));
}

/* The frames, through the writer held: what went wrong, or the file's bytes still to be closed out. */
static lf_doc_result gif_put_document(lf_doc_job* j, gif_held* held, const lf_decoded_document* document)
{
	uint32_t widest = 0;
	GifByteType* indices;
	lf_doc_result r;
	size_t i;

	held->global = gif_make_palette(document->frames.p[0].palette);
	if (held->global == NULL)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "GIF global palette is invalid");
	}
	if (EGifPutScreenDesc(held->file, (int)document->info.width, (int)document->info.height, held->global->BitsPerPixel,
	                      0, held->global) == GIF_ERROR)
	{
		return lf_doc_fail(DD_MALFORMED, "could not write GIF screen descriptor");
	}

	r = gif_put_extensions(held, document);
	if (r.status != DD_OK)
	{
		return r;
	}

	for (i = 0; i < document->frames.len; ++i)
	{
		widest = document->frames.p[i].width > widest ? document->frames.p[i].width : widest;
	}
	if (!lf_doc_working_allowed(j, widest))
	{
		return lf_doc_fail(DD_LIMIT, "GIF row exceeds the encoder working-memory limit");
	}
	indices = (GifByteType*)dd_arena_array(j->arena, widest, sizeof(GifByteType), _Alignof(GifByteType));
	if (indices == NULL)
	{
		return lf_doc_out_of_memory(j);
	}

	for (i = 0; i < document->frames.len; ++i)
	{
		r = gif_put_frame(j, held, document, i, indices);
		if (r.status != DD_OK)
		{
			return r;
		}
	}
	return lf_doc_made(dd_view_u8_make(NULL, 0));
}

lf_doc_result lf_doc_gif_encode(lf_doc_job* j, const lf_decoded_document* document)
{
	gif_output output;
	gif_held held;
	lf_doc_result r = gif_check(j, document);
	int error_code = 0;
	size_t i;

	if (r.status != DD_OK)
	{
		return r;
	}
	for (i = 0; i < document->metadata.len; ++i)
	{
		if (document->metadata.p[i].kind != LF_DOCUMENT_METADATA_COMMENT)
		{
			lf_doc_warn(j, "GIF has no standard metadata blocks beyond comments; opaque metadata was not embedded");
			break;
		}
	}

	memset(&output, 0, sizeof output);
	output.arena = j->arena;
	memset(&held, 0, sizeof held);
	held.file = EGifOpen(&output, gif_write, &error_code);
	if (held.file == NULL)
	{
		return lf_doc_fail(DD_NO_MEMORY, "could not create GIF writer");
	}

	r = gif_put_document(j, &held, document);
	if (r.status == DD_OK)
	{
		/* Closing writes the trailer: a close that fails is a file not made. */
		const int closed = EGifCloseFile(held.file, &error_code);
		held.file = NULL;
		if (closed == GIF_ERROR)
		{
			r = lf_doc_fail(DD_MALFORMED, "could not close GIF output");
		}
	}
	gif_release(&held);
	if (r.status != DD_OK)
	{
		return r;
	}
	if (output.failed)
	{
		return lf_doc_out_of_memory(j);
	}
	return lf_doc_made(lf_byte_list_view(&output.bytes));
}
