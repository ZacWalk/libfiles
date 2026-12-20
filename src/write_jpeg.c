// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing metadata to a JPEG: the XMP packet in its APP1, EXIF in its APP1 and IPTC in the
// Photoshop resources of APP13. EXIF is edited where it lies, so an edit that fits is a patch and one
// that does not grows the segment at its end; nothing in the EXIF block moves. A packet that fits the
// old one is a patch. Segments the file lacks are added after its leading APP0 and APP1 segments, and
// every other segment keeps its place and its bytes, but for a multi-picture index, whose sizes and
// offsets follow the pictures as the header grows or shrinks. Extended XMP segments are left as they are:
// the main packet keeps the GUID that names them. The packet's gain map signalling is kept true to the
// file: the length of the gain map the index locates, or, when nothing follows the primary, nothing said
// of one - and then an index pointing past the end, and ISO 21496-1's version segment, go too.

#include "gain_map_internal.h"
#include "legacy.h"
#include "lf_file.h"
#include "scan_internal.h"
#include "write_internal.h"
#include "xmp_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The signatures carry their NUL bytes, which DD_STR counts as part of the signature. */
static const dd_string LF_JPEG_EXIF_SIGNATURE = DD_STR("Exif\0\0");
static const dd_string LF_JPEG_XMP_SIGNATURE = DD_STR("http://ns.adobe.com/xap/1.0/\0");
static const dd_string LF_JPEG_PHOTOSHOP_SIGNATURE = DD_STR("Photoshop 3.0\0");

enum
{
	LF_JPEG_EXIF_SIGNATURE_BYTES = 6,
	LF_JPEG_XMP_SIGNATURE_BYTES = 29,
	LF_JPEG_PHOTOSHOP_SIGNATURE_BYTES = 14,
	/* A segment's length field counts itself, and holds at most 65535. */
	LF_JPEG_MAX_SEGMENT_PAYLOAD = 65533
};

typedef struct jpeg_segment
{
	uint64_t start;
	uint8_t marker;
	uint32_t length; /* the length field: the payload and the field itself */
} jpeg_segment;

typedef struct jpeg_segments
{
	jpeg_segment* p;
	size_t len;
	size_t cap;
	bool reached_scan;
} jpeg_segments;

typedef struct jpeg_segment_list
{
	const jpeg_segment** p;
	size_t len;
	size_t cap;
} jpeg_segment_list;

typedef struct jpeg_parts
{
	const jpeg_segment* exif;
	const jpeg_segment* xmp;
	const jpeg_segment* mpf_segment;
	jpeg_segment_list photoshop;
	jpeg_segment_list iso_versions;
	uint64_t insert_at;
} jpeg_parts;

typedef struct jpeg_mpf
{
	bool present;
	lf_mpf_index table;
	uint64_t at;
	dd_view_u8 bytes;
	bool has_gain_map;
	lf_gain_map_signal gain_map;
	bool dangling; /* an entry points at a picture the file does not hold */
} jpeg_mpf;

static uint64_t segment_payload(const jpeg_segment* s)
{
	return s->start + 4;
}

static uint64_t segment_payload_size(const jpeg_segment* s)
{
	return s->length - 2u;
}

static uint64_t segment_end(const jpeg_segment* s)
{
	return s->start + 2 + s->length;
}

static uint64_t least(uint64_t a, uint64_t b)
{
	return a < b ? a : b;
}

/* True while the planner may go on: the file has read, the plan is sound and the scratch arena has not refused. A
   planner that stops returns at once, and the framework reports the file's failure, or the plan's. */
static bool planning(lf_plan_context* context)
{
	if (!lf_file_ok(context->file))
	{
		return false;
	}
	return !lf_plan_refused(context) && context->plan->error.status == DD_OK;
}

/* Appends a segment as the markers find it. False, with the plan failed, where the arena refuses. */
static bool push_segment(lf_plan_context* context, jpeg_segments* segments, uint8_t marker, uint64_t start,
                         uint32_t length)
{
	jpeg_segment* slot = (jpeg_segment*)lf_draft_push(context->scratch, (void**)&segments->p, &segments->len,
	                                                  &segments->cap, sizeof *segments->p, _Alignof(jpeg_segment));
	if (slot == NULL)
	{
		lf_plan_fail(context->plan, lf_arena_status(context->scratch), "out of memory");
		return false;
	}

	slot->start = start;
	slot->marker = marker;
	slot->length = length;
	return true;
}

/* Appends a reference to a segment to a list in scratch. False, with the plan failed, where the arena refuses. */
static bool push_part(lf_plan_context* context, jpeg_segment_list* list, const jpeg_segment* s)
{
	const jpeg_segment** slot = (const jpeg_segment**)lf_draft_push(context->scratch, (void**)&list->p, &list->len,
	                                                                &list->cap, sizeof *list->p,
	                                                                _Alignof(const jpeg_segment*));
	if (slot == NULL)
	{
		lf_plan_fail(context->plan, lf_arena_status(context->scratch), "out of memory");
		return false;
	}

	*slot = s;
	return true;
}

static lf_byte_list make_segment(dd_arena* arena, uint8_t marker, dd_string signature, dd_view_u8 data)
{
	lf_byte_list s = {NULL, 0, 0};
	const uint64_t length = 2 + (uint64_t)signature.len + data.len;

	lf_byte_list_put_u8(arena, &s, 0xFF);
	lf_byte_list_put_u8(arena, &s, marker);
	lf_byte_list_put_be16(arena, &s, (uint16_t)length);
	lf_byte_list_put(arena, &s, lf_view_u8_make(signature.p, signature.len));
	lf_byte_list_put(arena, &s, data);
	return s;
}

/* The toolkit's packet for options, in scratch. False, with the plan failed, where the toolkit cannot say it. */
static bool toolkit_packet(lf_plan_context* context, const lf_xmp_meta* meta, const lf_xmp_serialize_options* options,
                           dd_view_u8* out)
{
	dd_string text = {NULL, 0};
	dd_error error = {DD_OK, ""};

	if (!lf_toolkit_serialize(meta, options, context->scratch, &text, &error))
	{
		lf_plan_fail(context->plan, error.status != DD_OK ? error.status : DD_MALFORMED, error.text);
		return false;
	}

	*out = lf_view_u8_make(text.p, text.len);
	return !lf_plan_refused(context);
}

/* The packet as it fits a segment: as the toolkit sized it when that fits, else compact with no formatting and modest
   padding. */
static bool jpeg_packet(lf_plan_context* context, const lf_xmp_meta* meta, uint64_t old_size, dd_view_u8* out)
{
	const uint64_t max_packet = LF_JPEG_MAX_SEGMENT_PAYLOAD - LF_JPEG_XMP_SIGNATURE_BYTES;
	lf_xmp_serialize_options tight;
	lf_xmp_serialize_options padded;
	dd_view_u8 packet;
	uint64_t minimum;

	if (!lf_plan_packet(context, meta, old_size, &packet))
	{
		return false;
	}
	if (packet.len <= max_packet)
	{
		*out = packet;
		return true;
	}

	memset(&tight, 0, sizeof tight);
	tight.use_compact_format = true;
	tight.omit_all_formatting = true;
	tight.read_only_packet = true;
	if (!toolkit_packet(context, meta, &tight, &packet))
	{
		return false;
	}
	minimum = packet.len;

	if (minimum > max_packet)
	{
		lf_plan_fail(context->plan, DD_MALFORMED, "the XMP packet is too large for a JPEG segment");
		return false;
	}

	memset(&padded, 0, sizeof padded);
	padded.use_compact_format = true;
	padded.omit_all_formatting = true;
	padded.exact_packet_length = true;
	padded.padding = (uint32_t)least(minimum + 2048, max_packet);
	return toolkit_packet(context, meta, &padded, out);
}

/* True when the primary is all the file holds, its EOI the file's end, so no picture follows it. */
static bool primary_is_whole_file(lf_plan_context* context)
{
	lf_file* f = context->file;
	dd_view_u8 resident;
	dd_view_u8 whole;

	/* Read whole only for a file whose signalling is at odds with its index, which a photo this large is not worth. */
	const uint64_t most = UINT64_C(512) * 1024 * 1024;
	if (f->size > most)
	{
		return false;
	}

	resident = lf_file_resident(f);
	if (resident.len != 0)
	{
		return lf_jpeg_end(resident) == resident.len;
	}

	whole = lf_file_copy(f, 0, (size_t)f->size, context->scratch);
	return lf_jpeg_end(whole) == whole.len;
}

/* Whether nothing follows the primary, which is asked of the file once and kept. */
static bool nothing_follows(lf_plan_context* context, int8_t* whole_file)
{
	if (*whole_file < 0)
	{
		*whole_file = primary_is_whole_file(context) ? 1 : 0;
	}
	return *whole_file != 0;
}

/* The gain map a multi-picture index locates: the first picture after the primary whose own metadata marks it as one.
   dangling when the index points at a picture the file does not hold. */
static void locate_gain_map(lf_plan_context* context, jpeg_mpf* mpf)
{
	lf_file* f = context->file;
	size_t e;

	/* A gain map's metadata comes long before its first scan. */
	const uint64_t header_bytes = 256 * 1024;

	for (e = 1; e < mpf->table.count; ++e)
	{
		const lf_mpf_entry* entry = &mpf->table.entries[e];
		const uint64_t need = entry->size > 2 ? entry->size : 2u;
		uint64_t start;
		dd_view_u8 head;
		lf_gain_map_schemes schemes;

		if (entry->offset == 0)
		{
			continue;
		}

		start = mpf->at + entry->offset;
		if (!lf_file_contains(f, start, need) || lf_file_be16(f, start) != 0xFFD8)
		{
			mpf->dangling = true;
			continue;
		}

		if (mpf->has_gain_map)
		{
			continue;
		}

		head = lf_file_copy(f, start, (size_t)least(entry->size, header_bytes), context->scratch);
		if (!lf_file_ok(f))
		{
			return;
		}

		schemes = lf_read_gain_map_schemes(head);
		if (lf_gain_map_schemes_any(schemes))
		{
			mpf->has_gain_map = true;
			mpf->gain_map.length = entry->size;
			mpf->gain_map.adobe = schemes.adobe;
		}
	}
}

static void read_index(lf_plan_context* context, const jpeg_parts* parts, jpeg_mpf* mpf)
{
	if (parts->mpf_segment == NULL || segment_payload_size(parts->mpf_segment) <= LF_MPF_IDENTIFIER_BYTES)
	{
		return;
	}

	mpf->at = segment_payload(parts->mpf_segment) + LF_MPF_IDENTIFIER_BYTES;
	mpf->bytes = lf_file_copy(context->file, mpf->at,
	                          (size_t)(segment_payload_size(parts->mpf_segment) - LF_MPF_IDENTIFIER_BYTES),
	                          context->scratch);
	if (!planning(context))
	{
		return;
	}

	mpf->present = lf_read_mpf_index(mpf->bytes, context->scratch, &mpf->table);
	if (!planning(context))
	{
		return;
	}
	if (mpf->present)
	{
		locate_gain_map(context, mpf);
	}
}

/* The segments the markers of the file lead to, up to its first scan. False, with the plan failed or the file's read
   failed, where the markers cannot be read. */
static bool read_segments(lf_plan_context* context, jpeg_segments* segments)
{
	lf_file* f = context->file;
	const uint64_t size = f->size;
	uint64_t pos = 2;

	segments->reached_scan = false;
	while (size - pos >= 2)
	{
		const uint8_t lead = lf_file_u8(f, pos);
		uint8_t marker;
		uint32_t length;

		if (!lf_file_ok(f))
		{
			return false;
		}
		if (lead != 0xFF)
		{
			lf_plan_fail(context->plan, DD_MALFORMED, "the JPEG's markers are damaged");
			return false;
		}

		marker = lf_file_u8(f, pos + 1);
		while (marker == 0xFF && size - pos >= 3)
		{
			++pos;
			marker = lf_file_u8(f, pos + 1);
		}
		if (!lf_file_ok(f))
		{
			return false;
		}

		if (marker == 0xDA || marker == 0xD9)
		{
			segments->reached_scan = true;
			break;
		}

		if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7))
		{
			pos += 2;
			continue;
		}

		if (size - pos < 4)
		{
			break;
		}

		length = lf_file_be16(f, pos + 2);
		if (!lf_file_ok(f))
		{
			return false;
		}
		if (length < 2 || length > size - pos - 2)
		{
			lf_plan_fail(context->plan, DD_MALFORMED, "a JPEG segment runs past the end of the file");
			return false;
		}

		if (!push_segment(context, segments, marker, pos, length))
		{
			return false;
		}
		pos += 2 + (uint64_t)length;
	}

	return true;
}

/* False when the plan or the file's read has failed. */
static bool classify_segments(lf_plan_context* context, const jpeg_segments* segments, jpeg_parts* parts)
{
	lf_file* f = context->file;
	bool leading = true;
	size_t i;

	memset(parts, 0, sizeof *parts);
	parts->insert_at = 2;

	for (i = 0; i < segments->len; ++i)
	{
		const jpeg_segment* s = &segments->p[i];

		if (leading && (s->marker == 0xE0 || s->marker == 0xE1))
		{
			parts->insert_at = segment_end(s);
		}
		else
		{
			leading = false;
		}

		if (s->marker == 0xE1)
		{
			const dd_view_u8 head = lf_file_view(f, segment_payload(s),
			                                     (size_t)least(segment_payload_size(s), LF_JPEG_XMP_SIGNATURE_BYTES));

			if (!planning(context))
			{
				return false;
			}
			if (parts->exif == NULL && lf_starts_with(head, LF_JPEG_EXIF_SIGNATURE))
			{
				parts->exif = s;
			}
			else if (parts->xmp == NULL && lf_starts_with(head, LF_JPEG_XMP_SIGNATURE))
			{
				parts->xmp = s;
			}
		}
		else if (s->marker == 0xE2)
		{
			const uint64_t iso_size = LF_ISO_GAIN_MAP_IDENTIFIER_BYTES + LF_ISO_VERSION_BYTES;
			const dd_view_u8 head = lf_file_view(f, segment_payload(s),
			                                     (size_t)least(segment_payload_size(s), iso_size));

			if (!planning(context))
			{
				return false;
			}
			if (parts->mpf_segment == NULL &&
			    lf_starts_with(head, lf_string_make((const uint8_t*)LF_MPF_IDENTIFIER, LF_MPF_IDENTIFIER_BYTES)))
			{
				parts->mpf_segment = s;
			}
			else if (segment_payload_size(s) == iso_size && lf_is_iso_version_segment(head))
			{
				if (!push_part(context, &parts->iso_versions, s))
				{
					return false;
				}
			}
		}
		else if (s->marker == 0xED)
		{
			const dd_view_u8 head = lf_file_view(f, segment_payload(s),
			                                     (size_t)least(segment_payload_size(s),
			                                                   LF_JPEG_PHOTOSHOP_SIGNATURE_BYTES));

			if (!planning(context))
			{
				return false;
			}
			if (lf_starts_with(head, LF_JPEG_PHOTOSHOP_SIGNATURE))
			{
				if (!push_part(context, &parts->photoshop, s))
				{
					return false;
				}
			}
		}
	}

	return planning(context);
}

static void plan_exif(lf_plan_context* context, const jpeg_parts* parts, lf_byte_list* new_exif)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const lf_legacy_edits* edits = &context->update->legacy;
	const dd_view_u8 none = {NULL, 0};

	/* Windows' own title and comment are written where they can be. An EXIF that cannot take them is left as it is, as
	   it was before they were written, and they go to the packet alone. */
	const bool required = lf_needs_exif(edits);

	if (parts->exif != NULL)
	{
		const uint64_t base = segment_payload(parts->exif) + LF_JPEG_EXIF_SIGNATURE_BYTES;
		const dd_view_u8 block = lf_file_copy(f, base,
		                                      (size_t)(segment_payload_size(parts->exif) -
		                                               LF_JPEG_EXIF_SIGNATURE_BYTES),
		                                      scratch);
		lf_file block_file;
		lf_tiff_editor editor;

		if (!planning(context))
		{
			return;
		}
		lf_file_init_memory(&block_file, block);

		if (!lf_tiff_editor_open(&editor, &block_file, scratch))
		{
			if (required)
			{
				lf_plan_fail(plan, DD_MALFORMED, "the JPEG's EXIF block cannot be read");
			}
			return;
		}

		{
			lf_photo_legacy legacy = {&editor, false, {NULL, 0}, true};
			lf_replacement_list changes;
			uint64_t grown = 0;
			uint64_t length;
			size_t i;

			lf_apply_photo_legacy(edits, none, false, scratch, &legacy);
			changes = lf_tiff_editor_changes(&editor, block.len, scratch);
			if (editor.refusal != NULL)
			{
				lf_plan_fail(plan, DD_INVALID_ARGUMENT, editor.refusal);
			}
			if (!planning(context))
			{
				return;
			}

			for (i = 0; i < changes.len; ++i)
			{
				grown += changes.p[i].data.len - changes.p[i].length;
			}
			length = parts->exif->length + grown;

			if (grown == 0 || length <= 0xFFFF)
			{
				for (i = 0; i < changes.len; ++i)
				{
					const lf_replacement* c = &changes.p[i];
					lf_plan_add(plan, c->offset + base, c->length, c->data, c->step);
				}

				if (grown != 0)
				{
					lf_byte_list field = {NULL, 0, 0};

					lf_byte_list_put_be16(scratch, &field, (uint16_t)length);
					if (!planning(context))
					{
						return;
					}
					lf_plan_add(plan, parts->exif->start + 2, 2, lf_byte_list_view(&field), 0);
				}
			}
			else if (required)
			{
				lf_plan_fail(plan, DD_MALFORMED, "the EXIF block would not fit its JPEG segment");
			}
		}
	}
	else
	{
		const dd_view_u8 empty = lf_tiff_editor_empty_stream(scratch);
		lf_file block_file;
		lf_tiff_editor editor;
		dd_view_u8 block;

		if (!planning(context))
		{
			return;
		}
		lf_file_init_memory(&block_file, empty);
		(void)lf_tiff_editor_open(&editor, &block_file, scratch);

		{
			lf_photo_legacy legacy = {&editor, false, {NULL, 0}, true};
			lf_apply_photo_legacy(edits, none, false, scratch, &legacy);
		}

		block = lf_apply_changes(empty, lf_tiff_editor_changes(&editor, empty.len, scratch), scratch);
		if (editor.refusal != NULL)
		{
			lf_plan_fail(plan, DD_INVALID_ARGUMENT, editor.refusal);
		}
		if (!planning(context))
		{
			return;
		}

		if (block.len + LF_JPEG_EXIF_SIGNATURE_BYTES <= LF_JPEG_MAX_SEGMENT_PAYLOAD)
		{
			*new_exif = make_segment(scratch, 0xE1, LF_JPEG_EXIF_SIGNATURE, block);
		}
		else if (required)
		{
			lf_plan_fail(plan, DD_MALFORMED, "the EXIF block is too large for a JPEG segment");
		}
	}
}

static void plan_xmp(lf_plan_context* context, const jpeg_parts* parts, const jpeg_mpf* mpf, int8_t* whole_file,
                     lf_byte_list* new_xmp)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const lf_xmp_meta* source = context->update->xmp;
	const dd_allocator packet_memory = lf_arena_allocator(scratch);
	lf_xmp_meta* signalled = NULL;
	const lf_xmp_meta* packet_meta;
	dd_view_u8 packet;
	uint64_t old_size;
	bool resignalled;
	bool packed;
	dd_status status;

	/* The packet says a gain map follows exactly when one does: with the length of the one the index locates, or
	   nothing said of one when nothing follows the primary. Its copy's memory is the plan's scratch. */
	status = lf_xmp_meta_create(&packet_memory, &signalled);
	if (status != DD_OK)
	{
		lf_plan_fail(plan, status, "out of memory");
		return;
	}

	status = lf_xmp_meta_copy(signalled, source);
	if (status != DD_OK)
	{
		lf_xmp_meta_destroy(signalled, &packet_memory);
		lf_plan_fail(plan, status, "out of memory");
		return;
	}

	resignalled = lf_signal_gain_map(signalled, mpf->has_gain_map ? &mpf->gain_map : NULL) &&
	              (mpf->has_gain_map || nothing_follows(context, whole_file));
	packet_meta = resignalled ? signalled : source;
	old_size = parts->xmp != NULL ? segment_payload_size(parts->xmp) - LF_JPEG_XMP_SIGNATURE_BYTES : 0;
	packed = jpeg_packet(context, packet_meta, old_size, &packet);
	lf_xmp_meta_destroy(signalled, &packet_memory);
	if (!packed || !planning(context))
	{
		return;
	}

	if (parts->xmp != NULL && packet.len == old_size)
	{
		lf_plan_push_changed(f, plan, segment_payload(parts->xmp) + LF_JPEG_XMP_SIGNATURE_BYTES, packet, 0);
	}
	else if (parts->xmp != NULL)
	{
		const lf_byte_list seg = make_segment(scratch, 0xE1, LF_JPEG_XMP_SIGNATURE, packet);

		if (!planning(context))
		{
			return;
		}
		lf_plan_add(plan, parts->xmp->start, segment_end(parts->xmp) - parts->xmp->start, lf_byte_list_view(&seg), 0);
	}
	else
	{
		*new_xmp = make_segment(scratch, 0xE1, LF_JPEG_XMP_SIGNATURE, packet);
	}
}

static void plan_iptc(lf_plan_context* context, const jpeg_parts* parts, lf_byte_list* new_photoshop)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const dd_view_u8 none = {NULL, 0};
	const size_t chunk = LF_JPEG_MAX_SEGMENT_PAYLOAD - LF_JPEG_PHOTOSHOP_SIGNATURE_BYTES;
	lf_byte_list block = {NULL, 0, 0};
	lf_photoshop_resource_list resources = {NULL, 0, 0};
	lf_photoshop_resource* existing;
	dd_view_u8 existing_iptc = {NULL, 0};
	lf_photo_legacy legacy = {NULL, false, {NULL, 0}, true};
	dd_view_u8 updated;
	lf_byte_list segments_bytes = {NULL, 0, 0};
	size_t i;
	size_t at;

	for (i = 0; i < parts->photoshop.len; ++i)
	{
		const jpeg_segment* s = parts->photoshop.p[i];
		const dd_view_u8 body = lf_file_copy(f, segment_payload(s) + LF_JPEG_PHOTOSHOP_SIGNATURE_BYTES,
		                                     (size_t)(segment_payload_size(s) - LF_JPEG_PHOTOSHOP_SIGNATURE_BYTES),
		                                     scratch);

		if (!planning(context))
		{
			return;
		}
		lf_byte_list_put(scratch, &block, body);
	}

	{
		const bool parsed = lf_read_photoshop_resources(lf_byte_list_view(&block), scratch, &resources);

		if (!planning(context))
		{
			return;
		}
		if (!parsed)
		{
			lf_plan_fail(plan, DD_MALFORMED, "the JPEG's Photoshop resources cannot be read");
			return;
		}
	}

	existing = lf_find_photoshop_resource(&resources, 0x0404);
	if (existing != NULL)
	{
		existing_iptc = existing->data;
	}

	lf_apply_photo_legacy(&context->update->legacy, existing_iptc, true, scratch, &legacy);
	if (!planning(context))
	{
		return;
	}
	if (!legacy.has_iptc)
	{
		return;
	}

	if (!lf_set_iptc_resources(&resources, legacy.iptc, scratch))
	{
		lf_plan_fail(plan, lf_arena_status(scratch), "out of memory");
		return;
	}

	updated = lf_serialize_photoshop_resources(&resources, scratch);
	if (!planning(context))
	{
		return;
	}

	/* A block larger than a segment continues in the next, each with the signature. */
	for (at = 0; at < updated.len; at += chunk)
	{
		const size_t n = (updated.len - at) < chunk ? (updated.len - at) : chunk;
		const lf_byte_list seg = make_segment(scratch, 0xED, LF_JPEG_PHOTOSHOP_SIGNATURE,
		                                      lf_view_u8_sub(updated, at, n));

		lf_byte_list_put(scratch, &segments_bytes, lf_byte_list_view(&seg));
	}
	if (!planning(context))
	{
		return;
	}

	if (parts->photoshop.len == 0)
	{
		*new_photoshop = segments_bytes;
	}
	else
	{
		const jpeg_segment* first = parts->photoshop.p[0];
		const size_t first_size = (size_t)(segment_end(first) - first->start);

		if (parts->photoshop.len == 1 && lf_byte_list_view(&segments_bytes).len == first_size)
		{
			lf_plan_push_changed(f, plan, first->start, lf_byte_list_view(&segments_bytes), 0);
		}
		else
		{
			lf_plan_add(plan, first->start, first_size, lf_byte_list_view(&segments_bytes), 0);

			for (i = 1; i < parts->photoshop.len; ++i)
			{
				const jpeg_segment* s = parts->photoshop.p[i];
				lf_plan_add(plan, s->start, segment_end(s) - s->start, none, 0);
			}
		}
	}
}

/* New segments in the order a JPEG normally holds them: EXIF, XMP, then the Photoshop resources. */
static void insert_new(lf_plan_context* context, const jpeg_parts* parts, const lf_byte_list* new_exif,
                       const lf_byte_list* new_xmp, const lf_byte_list* new_photoshop)
{
	dd_arena* scratch = context->scratch;
	lf_byte_list added = {NULL, 0, 0};

	lf_byte_list_put(scratch, &added, lf_byte_list_view(new_exif));
	lf_byte_list_put(scratch, &added, lf_byte_list_view(new_xmp));
	lf_byte_list_put(scratch, &added, lf_byte_list_view(new_photoshop));
	if (!planning(context))
	{
		return;
	}

	if (added.len != 0)
	{
		lf_plan_add(context->plan, parts->insert_at, 0, lf_byte_list_view(&added), 0);
	}
}

/* The pictures after the primary move with what changes before them, and the primary's size with all of it; offsets are
   measured from the index, which moves with what changes before it. */
static void update_index(lf_plan_context* context, const jpeg_parts* parts, const jpeg_mpf* mpf)
{
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	int64_t before = 0;
	int64_t after = 0;
	size_t i;
	size_t e;

	for (i = 0; i < plan->count; ++i)
	{
		const lf_replacement* c = &plan->items[i];
		const int64_t delta = (int64_t)c->data.len - (int64_t)c->length;

		if (c->offset + c->length <= parts->mpf_segment->start)
		{
			before += delta;
		}
		else if (c->offset >= segment_end(parts->mpf_segment))
		{
			after += delta;
		}
	}

	if (before == 0 && after == 0)
	{
		return;
	}

	{
		dd_slice_u8 updated = dd_arena_bytes(scratch, mpf->bytes.len);

		if (!planning(context))
		{
			return;
		}
		memcpy(updated.p, mpf->bytes.p, mpf->bytes.len);

		for (e = 0; e < mpf->table.count; ++e)
		{
			lf_mpf_entry entry = mpf->table.entries[e];

			if (e == 0)
			{
				entry.size = (uint32_t)((int64_t)entry.size + before + after);
			}
			else if (entry.offset != 0)
			{
				entry.offset = (uint32_t)((int64_t)entry.offset + after);
			}
			lf_write_mpf_entry(updated, &mpf->table, &entry);
		}

		lf_plan_push_changed(context->file, plan, mpf->at, lf_slice_u8_view(updated), 0);
	}
}

void lf_plan_jpeg(lf_plan_context* context)
{
	lf_plan_builder* plan = context->plan;
	const lf_metadata_update* update = context->update;
	const dd_view_u8 none = {NULL, 0};
	jpeg_segments segments;
	jpeg_parts parts;
	jpeg_mpf mpf;
	lf_byte_list new_exif = {NULL, 0, 0};
	lf_byte_list new_xmp = {NULL, 0, 0};
	lf_byte_list new_photoshop = {NULL, 0, 0};
	int8_t whole_file = -1;
	bool drop_mpf = false;
	uint16_t soi;
	size_t i;

	memset(&segments, 0, sizeof segments);
	memset(&parts, 0, sizeof parts);
	memset(&mpf, 0, sizeof mpf);

	soi = lf_file_be16(context->file, 0);
	if (!lf_file_ok(context->file))
	{
		return;
	}
	if (soi != 0xFFD8)
	{
		lf_plan_fail(plan, DD_MALFORMED, "not a JPEG file");
		return;
	}

	if (!read_segments(context, &segments))
	{
		return;
	}

	/* An edit is not written into a file whose structure is already broken. */
	if (!segments.reached_scan)
	{
		lf_plan_fail(plan, DD_MALFORMED, "the JPEG is cut short");
		return;
	}

	if (!classify_segments(context, &segments, &parts))
	{
		return;
	}

	/* What the multi-picture index says follows the primary, and the gain map among it. */
	read_index(context, &parts, &mpf);
	if (!planning(context))
	{
		return;
	}

	/* An index pointing past the end and a version segment saying a gain map follows go when nothing does. */
	if (!mpf.has_gain_map && ((mpf.present && mpf.dangling) || parts.iso_versions.len != 0))
	{
		const bool whole = nothing_follows(context, &whole_file);

		if (!planning(context))
		{
			return;
		}
		if (whole)
		{
			drop_mpf = mpf.present && mpf.dangling;
			if (drop_mpf)
			{
				const jpeg_segment* s = parts.mpf_segment;
				lf_plan_add(plan, s->start, segment_end(s) - s->start, none, 0);
			}

			for (i = 0; i < parts.iso_versions.len; ++i)
			{
				const jpeg_segment* s = parts.iso_versions.p[i];
				lf_plan_add(plan, s->start, segment_end(s) - s->start, none, 0);
			}

			if (!planning(context))
			{
				return;
			}
		}
	}

	if (lf_touches_exif(&update->legacy))
	{
		plan_exif(context, &parts, &new_exif);
	}
	if (!planning(context))
	{
		return;
	}

	if (update->xmp != NULL)
	{
		plan_xmp(context, &parts, &mpf, &whole_file, &new_xmp);
	}
	if (!planning(context))
	{
		return;
	}

	if (lf_touches_iptc(&update->legacy))
	{
		plan_iptc(context, &parts, &new_photoshop);
	}
	if (!planning(context))
	{
		return;
	}

	insert_new(context, &parts, &new_exif, &new_xmp, &new_photoshop);
	if (!planning(context))
	{
		return;
	}

	if (mpf.present && !drop_mpf)
	{
		update_index(context, &parts, &mpf);
	}
}
