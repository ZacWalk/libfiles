// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing XMP to a WebP. The packet is the "XMP " chunk, and the VP8X header must declare
// it. A simple file has no VP8X, so one is added, its canvas and alpha read from the image header -
// the toolkit takes a lossless image's canvas from bytes that are not its size. The chunk is replaced
// where it stands or appended at the end of the RIFF, and every other chunk keeps its place and its
// bytes.

#include "legacy.h"
#include "riff_internal.h"
#include "scan_internal.h"
#include "write_internal.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum
{
	LF_WEBP_XMP_FLAG = 0x04,
	LF_WEBP_ALPHA_FLAG = 0x10
};

/* One replacement of the RIFF: the bytes it takes, the bytes it gives, and the step it is written in. */
typedef struct webp_change
{
	uint64_t offset;
	uint64_t length;
	lf_byte_list data;
	uint8_t step;
} webp_change;

/* The chunks the walk of the RIFF finds: the first VP8X, XMP and EXIF, and whether the form holds an image. */
typedef struct webp_walk
{
	lf_plan_context* context;
	uint64_t riff_end;
	uint64_t walked;
	bool has_vp8x;
	lf_riff_chunk vp8x;
	bool has_xmp;
	lf_riff_chunk xmp;
	bool has_exif;
	lf_riff_chunk exif;
	bool has_image;
} webp_walk;

static void put_le24(dd_arena* arena, lf_byte_list* to, uint32_t v)
{
	lf_byte_list_put_u8(arena, to, (uint8_t)v);
	lf_byte_list_put_u8(arena, to, (uint8_t)(v >> 8));
	lf_byte_list_put_u8(arena, to, (uint8_t)(v >> 16));
}

static bool visit_webp_chunk(void* ctx, const lf_riff_chunk* c)
{
	webp_walk* w = (webp_walk*)ctx;

	if (lf_riff_chunk_padded_size(c) > w->riff_end - c->start)
	{
		lf_plan_fail(w->context->plan, DD_MALFORMED, "a WebP chunk runs past the end of the file");
		return false;
	}

	if (c->id == LF_RIFF_VP8X_ID && !w->has_vp8x)
	{
		w->vp8x = *c;
		w->has_vp8x = true;
	}
	else if (c->id == LF_RIFF_XMP_ID && !w->has_xmp)
	{
		w->xmp = *c;
		w->has_xmp = true;
	}
	else if (c->id == LF_RIFF_EXIF_ID && !w->has_exif)
	{
		w->exif = *c;
		w->has_exif = true;
	}
	else if (c->id == LF_RIFF_VP8_ID || c->id == LF_RIFF_VP8L_ID || c->id == LF_RIFF_ANMF_ID)
	{
		w->has_image = true;
	}

	w->walked = lf_riff_chunk_end(c);
	return true;
}

/* An EXIF chunk's payload begins with "Exif\0\0" where some writers keep it, and that is kept. */
static bool starts_with_exif_header(dd_view_u8 payload)
{
	return payload.len >= 6 && memcmp(payload.p, "Exif\0\0", 6) == 0;
}

void lf_plan_webp(lf_plan_context* context)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const lf_xmp_meta* xmp_meta = context->update->xmp;
	dd_view_u8 packet;
	lf_byte_list xmp_chunk = {NULL, 0, 0};
	lf_byte_list size_field = {NULL, 0, 0};
	webp_change changes[3];
	webp_walk walk;
	uint32_t riff_id;
	uint32_t webp_type;
	uint64_t riff_size;
	uint64_t riff_end;
	uint64_t new_riff_size;
	size_t change_count = 0;
	size_t i;

	if (xmp_meta == NULL)
	{
		return;
	}

	riff_id = lf_file_le32(f, 0);
	webp_type = lf_file_le32(f, 8);
	if (!lf_file_ok(f))
	{
		return;
	}
	if (riff_id != LF_RIFF_RIFF_ID || webp_type != LF_RIFF_WEBP_TYPE)
	{
		lf_plan_fail(plan, DD_MALFORMED, "not a WebP file");
		return;
	}

	riff_size = lf_file_le32(f, 4);
	if (!lf_file_ok(f))
	{
		return;
	}
	if (riff_size < 4 || riff_size > f->size - 8)
	{
		lf_plan_fail(plan, DD_MALFORMED, "the WebP is cut short");
		return;
	}

	riff_end = riff_size + 8;
	memset(&walk, 0, sizeof walk);
	walk.context = context;
	walk.riff_end = riff_end;
	walk.walked = 12;

	/* Every byte of the form belongs to a whole chunk, pad byte and all. */
	(void)lf_riff_for_each_chunk(f, 12, riff_end, NULL, visit_webp_chunk, &walk);
	if (!lf_file_ok(f))
	{
		return;
	}
	if (plan->error.status != DD_OK)
	{
		return;
	}

	if (walk.walked != riff_end)
	{
		lf_plan_fail(plan, DD_MALFORMED, "the WebP is cut short");
		return;
	}
	if (!walk.has_image)
	{
		lf_plan_fail(plan, DD_MALFORMED, "the WebP holds no image");
		return;
	}

	if (!lf_plan_packet(context, xmp_meta, walk.has_xmp ? walk.xmp.size : 0, &packet))
	{
		return;
	}
	if (packet.len > 0xFFFFFFF0u)
	{
		lf_plan_fail(plan, DD_MALFORMED, "the XMP packet is too large for a WebP chunk");
		return;
	}

	lf_byte_list_put_le32(scratch, &xmp_chunk, LF_RIFF_XMP_ID);
	lf_byte_list_put_le32(scratch, &xmp_chunk, (uint32_t)packet.len);
	lf_byte_list_put(scratch, &xmp_chunk, packet);
	if ((packet.len & 1u) != 0)
	{
		lf_byte_list_put_u8(scratch, &xmp_chunk, 0);
	}

	if (walk.has_vp8x)
	{
		const uint32_t flags = lf_file_le32(f, walk.vp8x.start + 8);
		if (!lf_file_ok(f))
		{
			return;
		}

		/* After the RIFF size that takes in a chunk appended at the end, so no file announces a packet it does not yet
		   hold. */
		if ((flags & LF_WEBP_XMP_FLAG) == 0)
		{
			lf_byte_list bytes = {NULL, 0, 0};

			lf_byte_list_put_le32(scratch, &bytes, flags | LF_WEBP_XMP_FLAG);
			changes[change_count].offset = walk.vp8x.start + 8;
			changes[change_count].length = 4;
			changes[change_count].data = bytes;
			changes[change_count].step = 1;
			++change_count;
		}
	}
	else
	{
		uint32_t width = 0;
		uint32_t height = 0;
		bool has_alpha = false;
		lf_byte_list bytes = {NULL, 0, 0};

		if (!lf_webp_canvas(f, &width, &height, &has_alpha))
		{
			if (lf_file_ok(f))
			{
				lf_plan_fail(plan, DD_MALFORMED, "the WebP image header cannot be read");
			}
			return;
		}

		lf_byte_list_put_le32(scratch, &bytes, LF_RIFF_VP8X_ID);
		lf_byte_list_put_le32(scratch, &bytes, 10);
		lf_byte_list_put_le32(scratch, &bytes, LF_WEBP_XMP_FLAG | (has_alpha ? LF_WEBP_ALPHA_FLAG : 0u));
		put_le24(scratch, &bytes, width - 1);
		put_le24(scratch, &bytes, height - 1);
		changes[change_count].offset = 12;
		changes[change_count].length = 0;
		changes[change_count].data = bytes;
		changes[change_count].step = 0;
		++change_count;
	}

	changes[change_count].offset = walk.has_xmp ? walk.xmp.start : riff_end;
	changes[change_count].length = walk.has_xmp ? lf_riff_chunk_padded_size(&walk.xmp) : 0;
	changes[change_count].data = xmp_chunk;
	changes[change_count].step = 0;
	++change_count;

	/* The EXIF a WebP already holds takes the edit too, as the toolkit writes it; a WebP without one does not gain one.
	   Some writers keep the JPEG signature at its start, and it is kept. */
	if (walk.has_exif && lf_touches_exif(&context->update->legacy))
	{
		const dd_view_u8 payload = lf_file_copy(f, lf_riff_chunk_payload(&walk.exif), (size_t)walk.exif.size, scratch);
		if (!lf_file_ok(f))
		{
			return;
		}

		{
			const size_t prefix = starts_with_exif_header(payload) ? 6 : 0;
			const dd_view_u8 block = lf_view_u8_from(payload, prefix);
			lf_file block_file;
			lf_tiff_editor editor;

			lf_file_init_memory(&block_file, block);
			if (lf_tiff_editor_open(&editor, &block_file, scratch))
			{
				lf_photo_legacy legacy = {&editor, false, {NULL, 0}, true};
				const dd_view_u8 none = {NULL, 0};
				lf_byte_list data = {NULL, 0, 0};
				lf_byte_list exif_chunk = {NULL, 0, 0};
				dd_view_u8 edited;

				lf_apply_photo_legacy(&context->update->legacy, none, false, scratch, &legacy);
				edited = lf_apply_changes(block, lf_tiff_editor_changes(&editor, block.len, scratch), scratch);
				if (editor.refusal != NULL)
				{
					lf_plan_fail(plan, DD_INVALID_ARGUMENT, editor.refusal);
					return;
				}

				lf_byte_list_put(scratch, &data, lf_view_u8_sub(payload, 0, prefix));
				lf_byte_list_put(scratch, &data, edited);

				lf_byte_list_put_le32(scratch, &exif_chunk, LF_RIFF_EXIF_ID);
				lf_byte_list_put_le32(scratch, &exif_chunk, (uint32_t)data.len);
				lf_byte_list_put(scratch, &exif_chunk, lf_byte_list_view(&data));
				if ((data.len & 1u) != 0)
				{
					lf_byte_list_put_u8(scratch, &exif_chunk, 0);
				}
				if (lf_plan_refused(context))
				{
					return;
				}

				changes[change_count].offset = walk.exif.start;
				changes[change_count].length = lf_riff_chunk_padded_size(&walk.exif);
				changes[change_count].data = exif_chunk;
				changes[change_count].step = 0;
				++change_count;
			}
		}
	}

	new_riff_size = riff_size;
	for (i = 0; i < change_count; ++i)
	{
		new_riff_size = new_riff_size - changes[i].length + changes[i].data.len;
	}

	if (new_riff_size > 0xFFFFFFFEu)
	{
		lf_plan_fail(plan, DD_MALFORMED, "the WebP would be too large");
		return;
	}

	lf_byte_list_put_le32(scratch, &size_field, (uint32_t)new_riff_size);
	if (lf_plan_refused(context))
	{
		return;
	}

	/* After the RIFF size that takes in a chunk appended at the end: the size is written where it stands, as a
	   patch. */
	lf_plan_push_changed(f, plan, 4, lf_byte_list_view(&size_field), 0);

	for (i = 0; i < change_count; ++i)
	{
		const webp_change* c = &changes[i];

		if (c->length != 0 && c->length == c->data.len)
		{
			lf_plan_push_changed(f, plan, c->offset, lf_byte_list_view(&c->data), c->step);
		}
		else
		{
			lf_plan_add(plan, c->offset, c->length, lf_byte_list_view(&c->data), c->step);
		}
	}
}
