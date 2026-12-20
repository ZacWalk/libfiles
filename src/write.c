// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The update framework: dispatch to each format's planner, validation of the plan it returns and the digest
// that ties it to its source, patching a file in place, and the one-pass rewrite.

#include "write_internal.h"
#include "draft_internal.h"
#include "result_internal.h"
#include "scan_internal.h"
#include "xmp_internal.h"

#include "libfiles/identify.h"
#include "libfiles/scan.h"

#include <stdio.h>
#include <string.h>

enum
{
	/* The size of the copies a one-pass rewrite makes: larger than the reader's window, so the copies bypass it. */
	LF_WRITE_COPY_BYTES = 1024 * 1024,
	/* The least copy buffer a rewrite works with, and the stack buffer a patch in place checks its file through. */
	LF_WRITE_CHECK_BYTES = 4096,
	/* The source's first bytes a plan's digest covers. */
	LF_WRITE_DIGEST_HEAD = 4096
};

/* FNV-1a, 64 bits. */
static const uint64_t lf_fnv_offset = 0xcbf29ce484222325u;
static const uint64_t lf_fnv_prime = 0x100000001b3u;

/* ---- Plans under construction ---------------------------------------------------------------------------------- */

void lf_plan_fail(lf_plan_builder* plan, dd_status status, const char* text)
{
	if (plan->error.status == DD_OK)
	{
		lf_fail(&plan->error, status, text);
	}
}

void lf_plan_add(lf_plan_builder* plan, uint64_t offset, uint64_t length, dd_view_u8 data, uint8_t step)
{
	lf_replacement replacement;
	lf_replacement* slot;
	uint8_t* copy = NULL;

	if (plan->error.status != DD_OK)
	{
		return;
	}

	if (data.len != 0)
	{
		copy = (uint8_t*)dd_arena_alloc_uninit(plan->arena, data.len, 1);
		if (copy == NULL)
		{
			lf_plan_fail(plan, lf_arena_status(plan->arena), "out of memory");
			return;
		}
		memcpy(copy, data.p, data.len);
	}

	replacement.offset = offset;
	replacement.length = length;
	replacement.data.p = copy;
	replacement.data.len = data.len;
	replacement.step = step;

	slot = (lf_replacement*)lf_draft_push(plan->arena, (void**)&plan->items, &plan->count, &plan->cap,
	                                      sizeof *plan->items, _Alignof(lf_replacement));
	if (slot == NULL)
	{
		lf_plan_fail(plan, lf_arena_status(plan->arena), "out of memory");
		return;
	}
	*slot = replacement;
}

/* The order replacements apply in: by offset, and an insertion before a replacement at the same offset. */
static bool replacement_before(const lf_replacement* a, const lf_replacement* b)
{
	if (a->offset != b->offset)
	{
		return a->offset < b->offset;
	}
	return a->length == 0 && b->length != 0;
}

/* A stable bottom-up merge sort, so replacements that compare equal keep the order their planner gave them. */
static void sort_replacements(lf_replacement* items, lf_replacement* scratch, size_t count)
{
	size_t width;

	for (width = 1; width < count; width *= 2)
	{
		size_t lo;
		for (lo = 0; lo < count; lo += 2 * width)
		{
			const size_t mid = lo + width < count ? lo + width : count;
			const size_t hi = lo + 2 * width < count ? lo + 2 * width : count;
			size_t i = lo;
			size_t j = mid;
			size_t k = lo;

			while (i < mid && j < hi)
			{
				if (replacement_before(&items[j], &items[i]))
				{
					scratch[k++] = items[j++];
				}
				else
				{
					scratch[k++] = items[i++];
				}
			}
			while (i < mid)
			{
				scratch[k++] = items[i++];
			}
			while (j < hi)
			{
				scratch[k++] = items[j++];
			}
		}
		memcpy(items, scratch, count * sizeof *items);
	}
}

/* ---- Byte lists ------------------------------------------------------------------------------------------------ */

bool lf_byte_list_append(dd_arena* arena, lf_byte_list* list, dd_view_u8 bytes)
{
	size_t need;
	size_t next;
	uint8_t* grown;

	if (!dd_add_size(list->len, bytes.len, &need))
	{
		return false;
	}
	if (need > list->cap)
	{
		next = list->cap != 0 ? list->cap : 64;
		while (next < need)
		{
			if (!dd_mul_size(next, 2, &next))
			{
				return false;
			}
		}
		grown = (uint8_t*)dd_arena_grow(arena, list->p, list->cap, next, 1);
		if (grown == NULL)
		{
			return false;
		}
		list->p = grown;
		list->cap = next;
	}
	if (bytes.len != 0)
	{
		memcpy(list->p + list->len, bytes.p, bytes.len);
	}
	list->len = need;
	return true;
}

bool lf_byte_list_append_be32(dd_arena* arena, lf_byte_list* list, uint32_t value)
{
	uint8_t b[4] = {(uint8_t)(value >> 24), (uint8_t)(value >> 16), (uint8_t)(value >> 8), (uint8_t)value};
	return lf_byte_list_append(arena, list, lf_view_u8_make(b, 4));
}

bool lf_byte_list_append_le32(dd_arena* arena, lf_byte_list* list, uint32_t value)
{
	uint8_t b[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
	return lf_byte_list_append(arena, list, lf_view_u8_make(b, 4));
}

/* ---- Patches ---------------------------------------------------------------------------------------------------- */

void lf_plan_diff_patches(lf_plan_builder* plan, uint64_t offset, dd_view_u8 original, dd_view_u8 updated)
{
	/* Unchanged runs shorter than this are written over rather than splitting the patch. */
	const size_t join = 16;
	const size_t n = original.len < updated.len ? original.len : updated.len;
	size_t i = 0;

	while (i < n)
	{
		size_t start;
		size_t end;
		size_t j;

		if (original.p[i] == updated.p[i])
		{
			++i;
			continue;
		}

		start = i;
		end = i + 1;
		for (j = i + 1; j < n && j - end < join; ++j)
		{
			if (original.p[j] != updated.p[j])
			{
				end = j + 1;
			}
		}

		lf_plan_add(plan, offset + start, end - start, lf_view_u8_sub(updated, start, end - start), 0);
		i = end;
	}
}

void lf_plan_changed_span(lf_plan_builder* plan, uint64_t offset, dd_view_u8 original, dd_view_u8 updated, uint8_t step)
{
	size_t first = 0;
	size_t last;

	LF_CHECK(original.len == updated.len);
	while (first < original.len && original.p[first] == updated.p[first])
	{
		++first;
	}
	if (first == original.len)
	{
		return;
	}

	last = original.len;
	while (last > first && original.p[last - 1] == updated.p[last - 1])
	{
		--last;
	}

	lf_plan_add(plan, offset + first, last - first, lf_view_u8_sub(updated, first, last - first), step);
}

void lf_plan_push_changed(lf_file* f, lf_plan_builder* plan, uint64_t offset, dd_view_u8 updated, uint8_t step)
{
	const dd_view_u8 original = lf_file_view(f, offset, updated.len);
	if (!lf_file_ok(f))
	{
		return;
	}
	lf_plan_changed_span(plan, offset, original, updated, step);
}

/* ---- Packets ---------------------------------------------------------------------------------------------------- */

bool lf_serialize_packet(const lf_xmp_meta* meta, uint64_t old_length, dd_arena* arena, dd_view_u8* out,
                         dd_error* error)
{
	const dd_error state = lf_xmp_meta_status(meta);
	lf_xmp_serialize_options options;
	dd_string text = dd_string_make(NULL, 0);
	dd_error ignored;

	/* What a rejected parse or a failed edit left is never written as though it were the whole packet. */
	if (state.status != DD_OK)
	{
		if (error != NULL)
		{
			*error = state;
		}
		return false;
	}

	/* Where the packet fits its old length, the exact one: a packet written in place of the old one. */
	if (old_length > 0 && old_length <= UINT32_MAX)
	{
		const dd_arena_mark mark = dd_arena_save(arena);

		memset(&options, 0, sizeof options);
		options.use_compact_format = true;
		options.exact_packet_length = true;
		options.padding = (uint32_t)old_length;
		memset(&ignored, 0, sizeof ignored);
		if (lf_toolkit_serialize(meta, &options, arena, &text, &ignored) && text.len == old_length)
		{
			*out = dd_string_bytes(text);
			return true;
		}
		lf_arena_restore_keeping(arena, mark);
	}

	/* Otherwise compact, with the default padding. What RDF cannot say fails the call. */
	memset(&options, 0, sizeof options);
	options.use_compact_format = true;
	memset(&ignored, 0, sizeof ignored);
	if (!lf_toolkit_serialize(meta, &options, arena, &text, error != NULL ? error : &ignored))
	{
		return false;
	}
	*out = dd_string_bytes(text);
	return true;
}

/* ---- Format detection and the plan's checks
   ----------------------------------------------------------------------- */

/* The update format of a still image's: unknown for one no planner updates. */
static lf_file_format still_update_format(lf_image_format format)
{
	switch (format)
	{
	case LF_IMAGE_FORMAT_JPEG: return LF_FILE_FORMAT_JPEG;
	case LF_IMAGE_FORMAT_PNG: return LF_FILE_FORMAT_PNG;
	case LF_IMAGE_FORMAT_GIF: return LF_FILE_FORMAT_GIF;
	case LF_IMAGE_FORMAT_WEBP: return LF_FILE_FORMAT_WEBP;
	case LF_IMAGE_FORMAT_TIFF: return LF_FILE_FORMAT_TIFF;
	case LF_IMAGE_FORMAT_PSD: return LF_FILE_FORMAT_PSD;
	case LF_IMAGE_FORMAT_JXL: return LF_FILE_FORMAT_JXL;
	case LF_IMAGE_FORMAT_HEIF: return LF_FILE_FORMAT_HEIF;
	case LF_IMAGE_FORMAT_UNKNOWN:
	case LF_IMAGE_FORMAT_BMP:
	case LF_IMAGE_FORMAT_PCX:
	case LF_IMAGE_FORMAT_WPG: return LF_FILE_FORMAT_UNKNOWN;
	}
	return LF_FILE_FORMAT_UNKNOWN;
}

lf_file_format lf_detect_file_format(dd_view_u8 head)
{
	const lf_file_format still = still_update_format(lf_detect_image_format(head));

	if (still != LF_FILE_FORMAT_UNKNOWN)
	{
		return still;
	}
	if (head.len >= 16 && lf_is_asf(head))
	{
		return LF_FILE_FORMAT_ASF;
	}
	if (head.len >= 12 && lf_is_riff_media(head))
	{
		return LF_FILE_FORMAT_RIFF;
	}
	if (head.len >= 9 && lf_is_flv(head))
	{
		return LF_FILE_FORMAT_FLV;
	}
	if (head.len >= 8 && lf_is_iso_media(head))
	{
		return LF_FILE_FORMAT_MP4;
	}
	if (head.len >= 4 && lf_is_mpeg_audio(head))
	{
		return LF_FILE_FORMAT_MP3;
	}
	return LF_FILE_FORMAT_UNKNOWN;
}

bool lf_can_update(lf_file_format format)
{
	return format != LF_FILE_FORMAT_UNKNOWN;
}

bool lf_write_plan_ok(const lf_write_plan* plan)
{
	return plan->error.status == DD_OK;
}

bool lf_write_plan_in_place(const lf_write_plan* plan)
{
	size_t i;
	if (!lf_write_plan_ok(plan))
	{
		return false;
	}
	for (i = 0; i < plan->replacements.len; ++i)
	{
		const lf_replacement* r = &plan->replacements.p[i];
		if (r->length != r->data.len)
		{
			return false;
		}
	}
	return true;
}

bool lf_write_plan_patchable(const lf_write_plan* plan)
{
	size_t i;
	if (!lf_write_plan_ok(plan))
	{
		return false;
	}
	for (i = 0; i < plan->replacements.len; ++i)
	{
		const lf_replacement* r = &plan->replacements.p[i];
		if (!(r->length == r->data.len || (r->length == 0 && r->offset == plan->source_size)))
		{
			return false;
		}
	}
	return true;
}

uint64_t lf_write_plan_result_size(const lf_write_plan* plan)
{
	uint64_t size = plan->source_size;
	size_t i;
	for (i = 0; i < plan->replacements.len; ++i)
	{
		const lf_replacement* r = &plan->replacements.p[i];
		size = size - r->length + r->data.len;
	}
	return size;
}

/* ---- The source's digest ---------------------------------------------------------------------------------------- */

static uint64_t digest_bytes(uint64_t h, dd_view_u8 bytes)
{
	size_t i;
	for (i = 0; i < bytes.len; ++i)
	{
		h ^= bytes.p[i];
		h *= lf_fnv_prime;
	}
	return h;
}

/* h folded over the source's bytes [offset, offset + length), read through buffer. DD_TRUNCATED when the source ends
   first. */
static dd_status digest_range(const dd_file_reader* source, uint64_t offset, uint64_t length, dd_slice_u8 buffer,
                              uint64_t* h)
{
	while (length != 0)
	{
		const size_t n = (size_t)(length < buffer.len ? length : buffer.len);
		const dd_slice_u8 part = lf_slice_u8_sub(buffer, 0, n);
		const dd_status status = dd_file_read_exact(source, offset, part);

		if (status != DD_OK)
		{
			return status;
		}
		*h = digest_bytes(*h, lf_slice_u8_view(part));
		offset += n;
		length -= n;
	}
	return DD_OK;
}

/* What lf_write_plan's source_digest says: the source's head, then each range the replacements replace, in order. */
static dd_status digest_source(const dd_file_reader* source, uint64_t size, lf_replacement_list replacements,
                               dd_slice_u8 buffer, uint64_t* out)
{
	uint64_t h = lf_fnv_offset;
	size_t i;
	dd_status status = digest_range(source, 0, size < LF_WRITE_DIGEST_HEAD ? size : LF_WRITE_DIGEST_HEAD, buffer, &h);

	for (i = 0; i < replacements.len && status == DD_OK; ++i)
	{
		status = digest_range(source, replacements.p[i].offset, replacements.p[i].length, buffer, &h);
	}
	*out = h;
	return status;
}

/* Whether the source is still the file the plan was made from: its size, then its digest. DD_OK when it is, DD_CHANGED
   when it is not, or the read's failure. */
static dd_status check_source(const dd_file_reader* source, const lf_write_plan* plan, dd_slice_u8 buffer)
{
	uint64_t digest = 0;
	dd_status status;

	if (source->size(source->ctx) != plan->source_size)
	{
		return DD_CHANGED;
	}
	status = digest_source(source, plan->source_size, plan->replacements, buffer, &digest);
	if (status == DD_TRUNCATED || (status == DD_OK && digest != plan->source_digest))
	{
		return DD_CHANGED;
	}
	return status;
}

/* The buffer copies and checks go through: LF_WRITE_COPY_BYTES from a growable arena, whose allocator refusing it fails
   the call as any refusal does; from a fixed one the largest its budget holds, from LF_WRITE_COPY_BYTES down to
   LF_WRITE_CHECK_BYTES. Empty, with the arena failed, when it gives none. */
static dd_slice_u8 copy_buffer(dd_arena* arena)
{
	size_t size;

	if (arena->failed)
	{
		return dd_slice_u8_make(NULL, 0);
	}
	if (arena->alloc != NULL)
	{
		return dd_arena_bytes(arena, LF_WRITE_COPY_BYTES);
	}
	for (size = LF_WRITE_COPY_BYTES; size > LF_WRITE_CHECK_BYTES; size /= 4)
	{
		const dd_arena_mark mark = dd_arena_save(arena);
		const dd_slice_u8 buffer = dd_arena_bytes(arena, size);
		if (buffer.p != NULL)
		{
			return buffer;
		}
		dd_arena_restore(arena, mark);
	}
	return dd_arena_bytes(arena, LF_WRITE_CHECK_BYTES);
}

/* ---- Planning ---------------------------------------------------------------------------------------------------- */

static void run_planner(lf_plan_context* context, lf_file_format format)
{
	switch (format)
	{
	case LF_FILE_FORMAT_JPEG: lf_plan_jpeg(context); break;
	case LF_FILE_FORMAT_PNG: lf_plan_png(context); break;
	case LF_FILE_FORMAT_GIF: lf_plan_gif(context); break;
	case LF_FILE_FORMAT_WEBP: lf_plan_webp(context); break;
	case LF_FILE_FORMAT_TIFF: lf_plan_tiff(context); break;
	case LF_FILE_FORMAT_PSD: lf_plan_psd(context); break;
	case LF_FILE_FORMAT_JXL: lf_plan_jxl(context); break;
	case LF_FILE_FORMAT_HEIF: lf_plan_heif(context); break;
	case LF_FILE_FORMAT_MP4: lf_plan_mp4(context); break;
	case LF_FILE_FORMAT_ASF: lf_plan_asf(context); break;
	case LF_FILE_FORMAT_RIFF: lf_plan_riff(context); break;
	case LF_FILE_FORMAT_MP3: lf_plan_mp3(context); break;
	case LF_FILE_FORMAT_FLV: lf_plan_flv(context); break;
	case LF_FILE_FORMAT_UNKNOWN:
		lf_plan_fail(context->plan, DD_UNSUPPORTED, "this file format cannot be updated");
		break;
	}
}

/* The plan's replacements in the order they apply, checked to lie in the file without overlapping. The merge's
   temporary copy is in scratch. */
static void order_replacements(lf_plan_builder* plan, dd_arena* scratch, uint64_t size)
{
	uint64_t end = 0;
	size_t i;

	if (plan->count > 1)
	{
		lf_replacement* sorted = (lf_replacement*)dd_arena_array(scratch, plan->count, sizeof *plan->items,
		                                                         _Alignof(lf_replacement));
		if (sorted == NULL)
		{
			lf_plan_fail(plan, lf_arena_status(scratch), "out of memory");
			return;
		}
		/* Insertions come before a replacement at the same offset, and keep the order their planner gave them. */
		sort_replacements(plan->items, sorted, plan->count);
	}

	for (i = 0; i < plan->count; ++i)
	{
		const lf_replacement* r = &plan->items[i];
		if (r->offset < end || r->offset > size || r->length > size - r->offset)
		{
			lf_plan_fail(plan, DD_MALFORMED, "the planned changes overlap or leave the file");
			return;
		}
		end = r->offset + r->length;
	}
}

dd_status lf_plan_update(const dd_file_reader* source, const lf_metadata_update* update, const dd_allocator* alloc,
                         dd_arena* scratch, dd_arena* arena, lf_write_plan* out, dd_error* error)
{
	lf_scratch s;
	lf_file file;
	lf_plan_builder plan;
	lf_plan_context context;
	uint64_t size;

	memset(out, 0, sizeof *out);
	if (source == NULL || update == NULL || arena == NULL)
	{
		(void)lf_fail(&out->error, DD_INVALID_ARGUMENT, "a source, an update and an arena are required");
		return lf_fail(error, DD_INVALID_ARGUMENT, out->error.text);
	}

	lf_scratch_begin(&s, scratch, alloc);
	memset(&plan, 0, sizeof plan);
	plan.arena = arena;
	size = source->size(source->ctx);
	plan.source_size = size;
	out->source_size = size;

	if (size < 16)
	{
		lf_plan_fail(&plan, DD_TRUNCATED, "the file is too short to update");
	}
	else if (update->xmp != NULL && lf_xmp_meta_status(update->xmp).status != DD_OK)
	{
		/* A packet that lost its content - rejected whole as it was parsed, or an edit - is never written over the
		   file's. */
		char text[320];
		const dd_error state = lf_xmp_meta_status(update->xmp);
		(void)snprintf(text, sizeof text, "the XMP packet cannot be written: %s", state.text);
		lf_plan_fail(&plan, DD_INVALID_ARGUMENT, text);
	}
	else
	{
		lf_file_init_reader(&file, source, s.arena, 0);
		context.file = &file;
		context.update = update;
		context.plan = &plan;
		context.scratch = s.arena;
		run_planner(&context, lf_file_type_info_of(lf_identify_file(source))->update_format);
		if (!lf_file_ok(&file))
		{
			lf_plan_fail(&plan, file.failed, "the file could not be read");
		}
		if (plan.error.status == DD_OK)
		{
			order_replacements(&plan, s.arena, size);
		}
	}

	if (plan.error.status == DD_OK)
	{
		out->replacements.p = plan.items;
		out->replacements.len = plan.count;

		/* The plan is tied to the bytes it was made from, so it is never applied to another file. */
		{
			const dd_slice_u8 buffer = copy_buffer(s.arena);
			if (buffer.p == NULL)
			{
				lf_plan_fail(&plan, lf_arena_status(s.arena), "out of memory");
			}
			else
			{
				const dd_status status = digest_source(source, size, out->replacements, buffer, &out->source_digest);
				if (status != DD_OK)
				{
					lf_plan_fail(&plan, status == DD_TRUNCATED ? DD_CHANGED : status, "the file could not be read");
				}
			}
		}
		if (plan.error.status != DD_OK)
		{
			out->replacements.p = NULL;
			out->replacements.len = 0;
			out->source_digest = 0;
		}
	}
	out->error = plan.error;
	lf_scratch_end(&s);
	if (out->error.status != DD_OK && error != NULL)
	{
		*error = out->error;
	}
	return out->error.status;
}

/* ---- Reading a packet
   --------------------------------------------------------------------------------------------- */

static void layout_packet_result(dd_packer* p, const void* draft)
{
	const lf_packet_reading* d = (const lf_packet_reading*)draft;
	const dd_ref root = dd_pack_space(p, sizeof(lf_packet_result), _Alignof(lf_packet_result));
	const dd_ref packet = dd_pack_bytes(p, d->packet);
	lf_packet_result* r = (lf_packet_result*)dd_packer_at(p, root);
	if (r != NULL)
	{
		r->packet = packet;
		r->readable = d->readable ? 1u : 0u;
		r->pad = 0;
	}
}

/* A still image's packet, as its scan finds it. */
static void read_still_packet(lf_file* f, dd_arena* arena, lf_packet_reading* out)
{
	lf_scan_draft draft;

	if (lf_scan_draft_file(f, NULL, arena, &draft) != DD_OK)
	{
		return;
	}
	out->readable = draft.success;
	out->packet = draft.xmp;
}

/* A HEIF's packet, from the XMP item attached to its primary image, or a JPEG XL's, from its last 'xml ' box. */
static void read_box_packet(lf_file* f, lf_file_type type, const lf_brotli_decompressor* brotli, dd_arena* arena,
                            lf_packet_reading* out)
{
	dd_view_u8 packet = dd_view_u8_make(NULL, 0);
	bool readable = false;
	dd_status status;

	if (type == LF_FILE_TYPE_HEIF)
	{
		status = lf_heif_packet(f, arena, &packet, &readable);
	}
	else
	{
		/* A null decompressor is libfiles' built-in bounded decoder, as for lf_plan_update. */
		status = lf_jxl_packet(f, arena, brotli != NULL ? brotli : lf_default_brotli_decompressor(), &packet,
		                       &readable);
	}
	out->readable = status == DD_OK && readable;
	if (out->readable != 0)
	{
		out->packet = packet;
	}
}

static void read_packet_of(lf_file* f, lf_file_type type, const lf_brotli_decompressor* brotli, dd_arena* arena,
                           lf_packet_reading* out)
{
	switch (type)
	{
	case LF_FILE_TYPE_HEIF:
	case LF_FILE_TYPE_JXL: read_box_packet(f, type, brotli, arena, out); break;
	case LF_FILE_TYPE_MP4: lf_read_mp4_packet(f, arena, out); break;
	case LF_FILE_TYPE_ASF: lf_read_asf_packet(f, arena, out); break;
	case LF_FILE_TYPE_AVI:
	case LF_FILE_TYPE_WAV: lf_read_riff_packet(f, arena, out); break;
	case LF_FILE_TYPE_MPEG_AUDIO:
	case LF_FILE_TYPE_FLAC: lf_read_mp3_packet(f, arena, out); break;
	case LF_FILE_TYPE_FLV: lf_read_flv_packet(f, arena, out); break;
	case LF_FILE_TYPE_AIFF: lf_read_aiff_packet(f, arena, out); break;
	case LF_FILE_TYPE_JPEG:
	case LF_FILE_TYPE_PNG:
	case LF_FILE_TYPE_GIF:
	case LF_FILE_TYPE_WEBP:
	case LF_FILE_TYPE_TIFF:
	case LF_FILE_TYPE_PSD: read_still_packet(f, arena, out); break;
	case LF_FILE_TYPE_UNKNOWN:
	case LF_FILE_TYPE_BMP:
	case LF_FILE_TYPE_PCX:
	case LF_FILE_TYPE_WPG:
	case LF_FILE_TYPE_MATROSKA:
	case LF_FILE_TYPE_OGG:
	case LF_FILE_TYPE_MPEG_TS:
	case LF_FILE_TYPE_MPEG_PS: break;
	}
}

dd_status lf_read_packet(const dd_file_reader* source, const lf_brotli_decompressor* brotli, const dd_allocator* alloc,
                         dd_arena* scratch, dd_pack* pack, const lf_packet_result** out, dd_error* error)
{
	lf_scratch s;
	lf_file f;
	lf_packet_reading reading;
	const dd_block* block = NULL;
	dd_status status;

	if (source == NULL || pack == NULL || out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a source, a pack and an out are required");
	}
	memset(&reading, 0, sizeof reading);
	lf_scratch_begin(&s, scratch, alloc);
	lf_file_init_reader(&f, source, s.arena, 0);
	if (f.size >= 16)
	{
		read_packet_of(&f, lf_identify_file(source), brotli, s.arena, &reading);
	}

	/* A read that failed leaves the packet unknown, as a structure that cannot be read does. */
	if (!lf_file_ok(&f))
	{
		memset(&reading, 0, sizeof reading);
	}

	if (s.arena->failed)
	{
		status = lf_fail(error, lf_arena_status(s.arena), "out of memory");
	}
	else
	{
		status = dd_pack_make(layout_packet_result, &reading, LF_PACKET_RESULT_MAGIC, LF_PACKET_RESULT_VERSION, pack,
		                      &block);
		if (status == DD_OK)
		{
			*out = (const lf_packet_result*)block;
		}
		else
		{
			(void)lf_fail(error, status,
			              status == DD_TOO_SMALL ? "the buffer cannot hold the packet" : "out of memory");
		}
	}
	lf_scratch_end(&s);
	return status;
}

/* ---- Writing ----------------------------------------------------------------------------------------------------- */

static dd_status flush_writer(const dd_file_writer* writer)
{
	return writer->flush != NULL ? writer->flush(writer->ctx) : DD_OK;
}

static bool appends(const lf_write_plan* plan, const lf_replacement* r)
{
	return r->length == 0 && r->offset == plan->source_size;
}

dd_status lf_write_in_place(const dd_file_reader* file, const dd_file_writer* writer, const lf_write_plan* plan,
                            dd_error* error)
{
	uint8_t buffer[LF_WRITE_CHECK_BYTES];
	uint64_t end;
	size_t i;
	bool present[256];
	bool any = false;
	uint32_t step;
	dd_status status;

	if (file == NULL || writer == NULL || plan == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a file, a writer and a plan are required");
	}
	if (!lf_write_plan_ok(plan))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, plan->error.text);
	}
	if (!lf_write_plan_patchable(plan))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the plan moves what the file holds");
	}

	status = check_source(file, plan, lf_slice_u8_make(buffer, sizeof buffer));
	if (status == DD_CHANGED)
	{
		return lf_fail(error, DD_CHANGED, "the file changed after the update was planned");
	}
	if (status != DD_OK)
	{
		return lf_fail(error, status, "the file could not be read");
	}

	/* What is added at the end goes first: until a patch refers to it, it is only bytes after the end of everything the
	   file describes. */
	end = plan->source_size;
	for (i = 0; i < plan->replacements.len; ++i)
	{
		const lf_replacement* r = &plan->replacements.p[i];
		if (!appends(plan, r) || r->data.len == 0)
		{
			continue;
		}
		status = writer->write_at(writer->ctx, end, r->data);
		if (status != DD_OK)
		{
			return lf_fail(error, status, "the file could not be written");
		}
		end += r->data.len;
	}
	if (end != plan->source_size)
	{
		status = flush_writer(writer);
		if (status != DD_OK)
		{
			return lf_fail(error, status, "the file could not be flushed");
		}
	}

	memset(present, 0, sizeof present);
	for (i = 0; i < plan->replacements.len; ++i)
	{
		const lf_replacement* r = &plan->replacements.p[i];
		if (!appends(plan, r))
		{
			present[r->step] = true;
		}
	}

	/* The patches, a step at a time, each step flushed before the next begins. */
	for (step = 0; step < 256; ++step)
	{
		if (!present[step])
		{
			continue;
		}
		any = true;
		for (i = 0; i < plan->replacements.len; ++i)
		{
			const lf_replacement* r = &plan->replacements.p[i];
			if (appends(plan, r) || r->step != step || r->data.len == 0)
			{
				continue;
			}
			status = writer->write_at(writer->ctx, r->offset, r->data);
			if (status != DD_OK)
			{
				return lf_fail(error, status, "the file could not be written");
			}
		}
		status = flush_writer(writer);
		if (status != DD_OK)
		{
			return lf_fail(error, status, "the file could not be flushed");
		}
	}

	if (!any && end == plan->source_size)
	{
		status = flush_writer(writer);
		if (status != DD_OK)
		{
			return lf_fail(error, status, "the file could not be flushed");
		}
	}
	return DD_OK;
}

/* A copy of the source's bytes in [in, end) through the destination, which takes what the replacements give in
   between. */
typedef struct lf_copy_state
{
	const dd_file_reader* source;
	const dd_file_writer* destination;
	dd_slice_u8 buffer;
	uint64_t in;
	uint64_t out;
	const char* text; /* why the copy stopped */
} lf_copy_state;

static dd_status copy_to(lf_copy_state* s, uint64_t end)
{
	while (s->in < end)
	{
		const size_t n = (size_t)(end - s->in < s->buffer.len ? end - s->in : s->buffer.len);
		const dd_slice_u8 part = lf_slice_u8_sub(s->buffer, 0, n);
		dd_status status = dd_file_read_exact(s->source, s->in, part);

		if (status == DD_TRUNCATED)
		{
			s->text = "the file changed after the update was planned";
			return DD_CHANGED;
		}
		if (status != DD_OK)
		{
			s->text = "the file could not be read";
			return status;
		}
		status = s->destination->write_at(s->destination->ctx, s->out, lf_slice_u8_view(part));
		if (status != DD_OK)
		{
			s->text = "the file could not be written";
			return status;
		}
		s->in += n;
		s->out += n;
	}
	return DD_OK;
}

static dd_status put(lf_copy_state* s, dd_view_u8 data)
{
	dd_status status;

	if (data.len == 0)
	{
		return DD_OK;
	}
	status = s->destination->write_at(s->destination->ctx, s->out, data);
	if (status != DD_OK)
	{
		s->text = "the file could not be written";
		return status;
	}
	s->out += data.len;
	return DD_OK;
}

dd_status lf_write_updated(const dd_file_reader* source, const lf_write_plan* plan, const dd_allocator* alloc,
                           dd_arena* scratch, const dd_file_writer* destination, dd_error* error)
{
	lf_scratch s;
	lf_copy_state state;
	dd_status status;
	size_t i;

	if (source == NULL || plan == NULL || destination == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a source, a plan and a destination are required");
	}
	if (!lf_write_plan_ok(plan))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, plan->error.text);
	}

	lf_scratch_begin(&s, scratch, alloc);
	memset(&state, 0, sizeof state);
	state.source = source;
	state.destination = destination;
	state.buffer = copy_buffer(s.arena);
	if (state.buffer.p == NULL)
	{
		status = lf_fail(error, lf_arena_status(s.arena), "out of memory");
		lf_scratch_end(&s);
		return status;
	}

	status = check_source(source, plan, state.buffer);
	if (status == DD_CHANGED)
	{
		state.text = "the file changed after the update was planned";
	}
	else if (status != DD_OK)
	{
		state.text = "the file could not be read";
	}

	for (i = 0; i < plan->replacements.len && status == DD_OK; ++i)
	{
		const lf_replacement* r = &plan->replacements.p[i];
		status = copy_to(&state, r->offset);
		if (status == DD_OK)
		{
			status = put(&state, r->data);
		}
		state.in = r->offset + r->length;
	}
	if (status == DD_OK)
	{
		status = copy_to(&state, plan->source_size);
	}
	if (status == DD_OK && destination->resize != NULL)
	{
		status = destination->resize(destination->ctx, state.out);
		if (status != DD_OK)
		{
			state.text = "the file could not be cut to size";
		}
	}
	if (status == DD_OK)
	{
		status = flush_writer(destination);
		if (status != DD_OK)
		{
			state.text = "the file could not be flushed";
		}
	}
	lf_scratch_end(&s);
	if (status != DD_OK)
	{
		return lf_fail(error, status, state.text);
	}
	return DD_OK;
}
