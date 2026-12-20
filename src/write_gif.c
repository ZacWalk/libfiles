// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing XMP to a GIF. The packet is the "XMP DataXMP" application extension of the XMP
// specification: the raw packet, then a 258-byte "magic trailer" that lets a GIF reader, which takes
// the packet's bytes for sub-block sizes, step over it. A packet that fits the old one's exact length
// is patched in place; a new one goes before the GIF trailer. GIF87a cannot carry an extension, so
// it is refused, as the toolkit refuses it.

#include "write_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum
{
	LF_GIF_IMAGE_DESCRIPTOR = 0x2C,
	LF_GIF_EXTENSION = 0x21,
	LF_GIF_TRAILER = 0x3B,
	LF_GIF_XMP_APPLICATION_ID_BYTES = 11,
	LF_GIF_MAGIC_TRAILER_BYTES = 258
};
static const dd_string LF_GIF_XMP_APPLICATION_ID = DD_STR("XMP DataXMP");

/* The packet's bytes in the file: where its first sub-block size lies, and how many bytes it takes without the magic
   trailer. */
typedef struct gif_span
{
	uint64_t offset;
	uint64_t length;
} gif_span;

/* Steps over a chain of sub-blocks, starting at the first size byte. A read past the end yields zero, which ends the
   chain. */
static void skip_sub_blocks(lf_file* f, uint64_t* pos)
{
	for (;;)
	{
		const uint8_t n = lf_file_u8(f, *pos);
		*pos += 1;
		if (n == 0)
		{
			return;
		}
		*pos += n;
	}
}

static void put_magic_trailer(dd_arena* arena, lf_byte_list* to)
{
	uint32_t b;

	lf_byte_list_put_u8(arena, to, 0x01);
	for (b = 0xFF; b > 0; --b)
	{
		lf_byte_list_put_u8(arena, to, (uint8_t)b);
	}
	lf_byte_list_put_u8(arena, to, 0x00);
	lf_byte_list_put_u8(arena, to, 0x00);
}

void lf_plan_gif(lf_plan_context* context)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const lf_xmp_meta* xmp = context->update->xmp;
	const uint64_t size = f->size;
	dd_view_u8 signature;
	dd_view_u8 packet_bytes;
	gif_span packet = {0, 0};
	bool has_packet = false;
	uint64_t trailer_offset = 0;
	bool has_trailer = false;
	uint64_t global_table;
	uint64_t pos;
	uint8_t fields;

	if (xmp == NULL)
	{
		return;
	}

	signature = lf_file_view(f, 0, 6);
	if (!lf_file_ok(f))
	{
		return;
	}
	if (memcmp(signature.p, "GIF89a", 6) != 0)
	{
		lf_plan_fail(plan, DD_MALFORMED, "XMP can be stored only in a GIF89a file");
		return;
	}

	fields = lf_file_u8(f, 10);
	if (!lf_file_ok(f))
	{
		return;
	}
	global_table = (fields & 0x80) != 0 ? UINT64_C(3) << ((fields & 0x07) + 1) : UINT64_C(0);
	pos = 13 + global_table;

	while (pos < size)
	{
		const uint8_t block = lf_file_u8(f, pos);
		pos += 1;
		if (!lf_file_ok(f))
		{
			return;
		}

		if (block == LF_GIF_IMAGE_DESCRIPTOR)
		{
			const uint8_t packed = lf_file_u8(f, pos + 8);
			pos += 9;
			if ((packed & 0x80) != 0)
			{
				pos += UINT64_C(3) << ((packed & 0x07) + 1);
			}
			pos += 1; /* the LZW minimum code size */
			skip_sub_blocks(f, &pos);
			if (!lf_file_ok(f))
			{
				return;
			}
		}
		else if (block == LF_GIF_EXTENSION)
		{
			const uint8_t label = lf_file_u8(f, pos);
			const uint8_t block_size = lf_file_u8(f, pos + 1);
			pos += 2;

			if (label == 0xFF && block_size == LF_GIF_XMP_APPLICATION_ID_BYTES)
			{
				const dd_view_u8 id = lf_file_view(f, pos, LF_GIF_XMP_APPLICATION_ID_BYTES);
				const bool is_xmp = id.len == LF_GIF_XMP_APPLICATION_ID_BYTES &&
				                    memcmp(id.p, LF_GIF_XMP_APPLICATION_ID.p, LF_GIF_XMP_APPLICATION_ID_BYTES) == 0;
				uint64_t start;

				if (!lf_file_ok(f))
				{
					return;
				}
				pos += LF_GIF_XMP_APPLICATION_ID_BYTES;
				start = pos;
				skip_sub_blocks(f, &pos);
				if (!lf_file_ok(f))
				{
					return;
				}

				/* As the toolkit reads it: the last XMP extension is the packet. */
				if (is_xmp)
				{
					if (pos - start < LF_GIF_MAGIC_TRAILER_BYTES)
					{
						lf_plan_fail(plan, DD_MALFORMED, "a GIF XMP extension is damaged");
						return;
					}
					packet.offset = start;
					packet.length = pos - start - LF_GIF_MAGIC_TRAILER_BYTES;
					has_packet = true;
				}
			}
			else
			{
				pos += block_size;
				skip_sub_blocks(f, &pos);
				if (!lf_file_ok(f))
				{
					return;
				}
			}
		}
		else if (block == LF_GIF_TRAILER)
		{
			trailer_offset = pos - 1;
			has_trailer = true;
			break;
		}
		else
		{
			lf_plan_fail(plan, DD_MALFORMED, "the GIF holds a block that is not GIF");
			return;
		}
	}

	if (!has_trailer)
	{
		lf_plan_fail(plan, DD_MALFORMED, "the GIF is cut short");
		return;
	}

	if (has_packet)
	{
		dd_view_u8 updated;

		if (!lf_plan_packet(context, xmp, packet.length, &updated))
		{
			return;
		}
		if (updated.len == packet.length)
		{
			lf_plan_push_changed(f, plan, packet.offset, updated, 0);
		}
		else
		{
			lf_plan_add(plan, packet.offset, packet.length, updated, 0);
		}
		return;
	}

	{
		lf_byte_list bytes = {NULL, 0, 0};

		if (!lf_plan_packet(context, xmp, 0, &packet_bytes))
		{
			return;
		}

		lf_byte_list_put_u8(scratch, &bytes, LF_GIF_EXTENSION);
		lf_byte_list_put_u8(scratch, &bytes, 0xFF);
		lf_byte_list_put_u8(scratch, &bytes, LF_GIF_XMP_APPLICATION_ID_BYTES);
		lf_byte_list_put(scratch, &bytes, dd_string_bytes(LF_GIF_XMP_APPLICATION_ID));
		lf_byte_list_put(scratch, &bytes, packet_bytes);
		put_magic_trailer(scratch, &bytes);
		if (lf_plan_refused(context))
		{
			return;
		}

		lf_plan_add(plan, trailer_offset, 0, lf_byte_list_view(&bytes), 0);
	}
}
