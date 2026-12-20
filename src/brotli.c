// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The Brotli decoder libfiles builds in when it holds libjxl, which brings Brotli with it: what reads the
// metadata boxes a JPEG XL container keeps compressed in 'brob' boxes, bounded by the most the caller lets it produce.
// A fenced adapter to a third-party codec, chosen by CMake against brotli_none.c. Brotli's own memory comes from the
// scan's arena, through the allocation functions Brotli takes, so it needs nothing of the C runtime's.

#include "scan_internal.h"

#include <brotli/decode.h>

#include <string.h>

static void* brotli_alloc(void* opaque, size_t size)
{
	return dd_arena_alloc_uninit((dd_arena*)opaque, size, 16);
}

/* What Brotli frees goes back when the scan's arena is restored. */
static void brotli_free(void* opaque, void* address)
{
	(void)opaque;
	(void)address;
}

/* A decompressor that reads a Brotli stream into at most max_size bytes, growing its output only as Brotli asks for
   more. */
static bool brotli_decompress(void* ctx, dd_view_u8 compressed, dd_string box_type, size_t max_size, dd_arena* arena,
                              dd_view_u8* out)
{
	const size_t initial = 64u * 1024u;
	BrotliDecoderState* state;
	uint8_t* output;
	size_t size;
	size_t input_left = compressed.len;
	size_t produced = 0;
	size_t output_left;
	const uint8_t* input_next = compressed.p;
	uint8_t* output_next;
	bool ok = false;

	(void)ctx;
	(void)box_type;
	*out = lf_view_u8_make(NULL, 0);
	if (max_size == 0)
	{
		return false;
	}

	state = BrotliDecoderCreateInstance(brotli_alloc, brotli_free, arena);
	if (state == NULL)
	{
		return false;
	}

	size = max_size < initial ? max_size : initial;
	output = (uint8_t*)dd_arena_grow(arena, NULL, 0, size, 1);
	if (output == NULL)
	{
		BrotliDecoderDestroyInstance(state);
		return false;
	}
	output_left = size;
	output_next = output;

	for (;;)
	{
		BrotliDecoderResult result;

		if (output_left == 0)
		{
			size_t grown;

			if (size == max_size)
			{
				break;
			}
			grown = size * 2 > size + initial ? size * 2 : size + initial;
			if (grown > max_size)
			{
				grown = max_size;
			}
			output = (uint8_t*)dd_arena_grow(arena, output, size, grown, 1);
			if (output == NULL)
			{
				break;
			}
			size = grown;
			output_next = output + produced;
			output_left = size - produced;
		}

		result = BrotliDecoderDecompressStream(state, &input_left, &input_next, &output_left, &output_next, NULL);
		if (result == BROTLI_DECODER_RESULT_SUCCESS)
		{
			if (input_left == 0)
			{
				*out = lf_view_u8_make(output, size - output_left);
				ok = true;
			}
			break;
		}
		if (result == BROTLI_DECODER_RESULT_ERROR)
		{
			break;
		}

		produced = size - output_left;
		/* NEEDS_MORE_INPUT with no input left is a truncated stream. Otherwise continue until the decoder reports
		   success, an over-budget output, or a malformed stream. */
		if (result == BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT && input_left == 0)
		{
			break;
		}
	}

	BrotliDecoderDestroyInstance(state);
	return ok;
}

static const lf_brotli_decompressor built_in = {NULL, brotli_decompress};

const lf_brotli_decompressor* lf_default_brotli_decompressor(void)
{
	return &built_in;
}
