// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing XMP to a PNG. The packet lives in an uncompressed iTXt chunk keyed
// "XML:com.adobe.xmp" with no language, as the XMP specification and the toolkit write it. A packet
// that fits the one such chunk is patched in place with its CRC. Otherwise every XMP text chunk, in
// whatever form, is removed and one new chunk follows IHDR: a reader that took a later chunk would
// otherwise never see the edit.

#include "write_internal.h"
#include "zlib_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static const uint8_t png_signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};

/* The keyword, then no compression, no method, no language and no translated keyword. */
static const char png_itxt_header[] = "XML:com.adobe.xmp\0\0\0\0\0";
static const char png_xmp_key[] = "XML:com.adobe.xmp";

enum
{
	LF_PNG_ITXT_HEADER_BYTES = sizeof png_itxt_header - 1,
	LF_PNG_XMP_KEY_BYTES = sizeof png_xmp_key - 1
};

/* Chunk types: their four characters, big-endian. */
enum
{
	LF_PNG_IHDR = 0x49484452,
	LF_PNG_IEND = 0x49454E44,
	LF_PNG_TEXT = 0x74455874,
	LF_PNG_ZTXT = 0x7A545874,
	LF_PNG_ITXT = 0x69545874
};

/* A chunk where it lies: the offset of its length field, and the length. */
typedef struct png_chunk
{
	uint64_t start;
	uint32_t length;
} png_chunk;

static uint64_t png_chunk_size(const png_chunk* c)
{
	return 12u + (uint64_t)c->length;
}

static bool is_xmp_text_chunk(lf_file* f, const png_chunk* c, uint32_t type)
{
	dd_view_u8 key;

	if (type != LF_PNG_TEXT && type != LF_PNG_ZTXT && type != LF_PNG_ITXT)
	{
		return false;
	}
	if (c->length < LF_PNG_XMP_KEY_BYTES + 1)
	{
		return false;
	}

	key = lf_file_view(f, c->start + 8, LF_PNG_XMP_KEY_BYTES + 1);
	return key.len == LF_PNG_XMP_KEY_BYTES + 1 && memcmp(key.p, png_xmp_key, LF_PNG_XMP_KEY_BYTES) == 0 &&
	       key.p[LF_PNG_XMP_KEY_BYTES] == 0;
}

static bool is_toolkit_form(lf_file* f, const png_chunk* c, uint32_t type)
{
	dd_view_u8 head;

	if (type != LF_PNG_ITXT || c->length < LF_PNG_ITXT_HEADER_BYTES)
	{
		return false;
	}

	head = lf_file_view(f, c->start + 8, LF_PNG_ITXT_HEADER_BYTES);
	return head.len == LF_PNG_ITXT_HEADER_BYTES && memcmp(head.p, png_itxt_header, LF_PNG_ITXT_HEADER_BYTES) == 0;
}

/* The CRC of an iTXt chunk: its type, then its data. */
static uint32_t png_itxt_crc(dd_view_u8 data)
{
	const uint32_t crc = lf_crc32(0, dd_string_bytes((dd_string)DD_STR("iTXt")));
	return lf_crc32(crc, data);
}

void lf_plan_png(lf_plan_context* context)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const lf_xmp_meta* xmp = context->update->xmp;
	const uint64_t size = f->size;
	dd_view_u8 signature;
	dd_view_u8 packet;
	dd_view_u8 header;
	lf_byte_list data = {NULL, 0, 0};
	lf_byte_list bytes = {NULL, 0, 0};
	png_chunk* xmp_chunks = NULL;
	size_t xmp_count = 0;
	size_t xmp_cap = 0;
	uint64_t pos = 8;
	uint64_t ihdr_end = 0;
	bool have_ihdr = false;
	bool toolkit_form = false;
	bool ended = false;
	size_t i;

	if (xmp == NULL)
	{
		return;
	}

	if (size < sizeof png_signature)
	{
		lf_plan_fail(plan, DD_MALFORMED, "not a PNG file");
		return;
	}
	signature = lf_file_view(f, 0, sizeof png_signature);
	if (!lf_file_ok(f))
	{
		return;
	}
	if (memcmp(signature.p, png_signature, sizeof png_signature) != 0)
	{
		lf_plan_fail(plan, DD_MALFORMED, "not a PNG file");
		return;
	}

	while (size - pos >= 12u)
	{
		png_chunk c;
		uint32_t type;

		c.start = pos;
		c.length = lf_file_be32(f, pos);
		type = lf_file_be32(f, pos + 4);
		if (!lf_file_ok(f))
		{
			return;
		}

		if (c.length > 0x7fffffffu || c.length > size - pos - 12u)
		{
			lf_plan_fail(plan, DD_MALFORMED, "a PNG chunk runs past the end of the file");
			return;
		}

		if (!have_ihdr)
		{
			if (type != LF_PNG_IHDR)
			{
				lf_plan_fail(plan, DD_MALFORMED, "the PNG does not start with IHDR");
				return;
			}
			have_ihdr = true;
			ihdr_end = pos + png_chunk_size(&c);
		}

		if (is_xmp_text_chunk(f, &c, type))
		{
			png_chunk* slot = (png_chunk*)lf_draft_push(scratch, (void**)&xmp_chunks, &xmp_count, &xmp_cap,
			                                            sizeof *xmp_chunks, _Alignof(png_chunk));
			if (lf_plan_refused(context))
			{
				return;
			}
			*slot = c;
			toolkit_form = is_toolkit_form(f, &c, type);
			if (!lf_file_ok(f))
			{
				return;
			}
		}

		pos += png_chunk_size(&c);

		if (type == LF_PNG_IEND)
		{
			ended = true;
			break;
		}
	}

	/* A damaged file is not made worse by an edit: whatever follows the damage is unknown. */
	if (!lf_file_ok(f))
	{
		return;
	}
	if (!ended)
	{
		lf_plan_fail(plan, DD_MALFORMED, "the PNG is cut short");
		return;
	}

	header = lf_view_u8_make((const uint8_t*)png_itxt_header, LF_PNG_ITXT_HEADER_BYTES);

	if (xmp_count == 1 && toolkit_form)
	{
		const png_chunk old = xmp_chunks[0];
		const uint64_t old_length = old.length - LF_PNG_ITXT_HEADER_BYTES;

		if (!lf_plan_packet(context, xmp, old_length, &packet))
		{
			return;
		}

		if (packet.len == old_length)
		{
			lf_byte_list patch = {NULL, 0, 0};

			lf_byte_list_put(scratch, &data, header);
			lf_byte_list_put(scratch, &data, packet);

			/* The packet and the CRC after it, as one write, so the chunk never holds one without the other. */
			lf_byte_list_put(scratch, &patch, packet);
			lf_byte_list_put_be32(scratch, &patch, png_itxt_crc(lf_byte_list_view(&data)));
			if (lf_plan_refused(context))
			{
				return;
			}

			lf_plan_push_changed(f, plan, old.start + 8 + LF_PNG_ITXT_HEADER_BYTES, lf_byte_list_view(&patch), 0);
			return;
		}
	}

	if (!lf_plan_packet(context, xmp, 0, &packet))
	{
		return;
	}

	lf_byte_list_put(scratch, &data, header);
	lf_byte_list_put(scratch, &data, packet);

	lf_byte_list_put_be32(scratch, &bytes, (uint32_t)data.len);
	lf_byte_list_put(scratch, &bytes, dd_string_bytes((dd_string)DD_STR("iTXt")));
	lf_byte_list_put(scratch, &bytes, lf_byte_list_view(&data));
	lf_byte_list_put_be32(scratch, &bytes, png_itxt_crc(lf_byte_list_view(&data)));
	if (lf_plan_refused(context))
	{
		return;
	}

	/* The new chunk follows IHDR, taking the place of an old one that did. */
	{
		bool inserted = false;

		for (i = 0; i < xmp_count; ++i)
		{
			const png_chunk old = xmp_chunks[i];

			if (!inserted && old.start == ihdr_end)
			{
				lf_plan_add(plan, old.start, png_chunk_size(&old), lf_byte_list_view(&bytes), 0);
				inserted = true;
			}
			else
			{
				lf_plan_add(plan, old.start, png_chunk_size(&old), lf_view_u8_make(NULL, 0), 0);
			}
		}

		if (!inserted)
		{
			lf_plan_add(plan, ihdr_end, 0, lf_byte_list_view(&bytes), 0);
		}
	}
}
