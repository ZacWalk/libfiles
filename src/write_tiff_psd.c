// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing metadata to a TIFF file, by appending. The packet is tag 700 of IFD0; EXIF lives in
// the file's own directories, and IPTC in tag 33723 with its digest in the Photoshop resources of tag
// 34377. A packet that fits the old one is written over it. Anything else is appended at the end of
// the file and the entries that point to it are repointed, so the image data and every offset into
// it stay where they are. A DNG carries no IPTC, as the DNG specification asks.

#include "legacy.h"
#include "photoshop_internal.h"
#include "tiff_internal.h"
#include "write_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum
{
	LF_PSD_SIGNATURE = 0x38425053, /* '8BPS' */
	LF_PSD_RESOURCE_PACKET = 0x0424,
	LF_PSD_RESOURCE_EXIF = 0x0422,
	LF_PSD_RESOURCE_IPTC = 0x0404
};

/* Sets the resource of the id to data: the first resource of that id takes it, else a new resource is added at the end.
   False, with the plan failed, when the scratch arena refuses. */
static bool set_resource(lf_plan_context* context, lf_photoshop_resource_list* resources, uint16_t id, dd_view_u8 data)
{
	lf_photoshop_resource* existing = lf_find_photoshop_resource(resources, id);
	lf_photoshop_resource* added;

	if (existing != NULL)
	{
		existing->data = data;
		return true;
	}

	added = (lf_photoshop_resource*)lf_draft_push(context->scratch, (void**)&resources->p, &resources->len,
	                                              &resources->cap, sizeof *resources->p,
	                                              _Alignof(lf_photoshop_resource));
	if (lf_plan_refused(context))
	{
		return false;
	}
	added->id = id;
	added->name.p = NULL;
	added->name.len = 0;
	added->data = data;
	added->data_offset = 0;
	return true;
}

void lf_plan_tiff(lf_plan_context* context)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const lf_metadata_update* update = context->update;
	lf_tiff_editor editor;
	lf_replacement_list changes;
	size_t i;

	if (!lf_tiff_editor_open(&editor, f, scratch))
	{
		if (lf_file_ok(f))
		{
			lf_plan_fail(plan, DD_MALFORMED, "only a classic TIFF file can be updated");
		}
		return;
	}

	if (update->xmp != NULL)
	{
		lf_byte_range old = {0, 0};
		const bool has_old = lf_tiff_editor_value_range(&editor, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_XMP, &old);
		const bool reuse = has_old && old.size > 4;
		dd_view_u8 packet;

		if (!lf_plan_packet(context, update->xmp, reuse ? old.size : 0, &packet))
		{
			return;
		}

		if (reuse && packet.len == old.size)
		{
			lf_plan_push_changed(f, plan, old.offset, packet, 0);
		}
		else
		{
			lf_tiff_editor_set(&editor, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_XMP, LF_TIFF_TYPE_UNDEFINED,
			                   (uint32_t)packet.len, packet);
		}
	}

	if (lf_touches_exif(&update->legacy) || lf_touches_iptc(&update->legacy))
	{
		const bool is_dng = lf_tiff_editor_has(&editor, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_DNG_VERSION);
		const dd_view_u8 none = {NULL, 0};
		dd_view_u8 existing_iptc = none;
		lf_byte_range range = {0, 0};
		lf_photo_legacy legacy = {&editor, false, {NULL, 0}, true};

		if (lf_tiff_editor_value_range(&editor, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_IPTC, &range))
		{
			existing_iptc = lf_file_copy(f, range.offset, (size_t)range.size, scratch);
			if (!lf_file_ok(f))
			{
				return;
			}
		}

		lf_apply_photo_legacy(&update->legacy, existing_iptc, !is_dng, scratch, &legacy);

		if (legacy.has_iptc)
		{
			lf_tiff_editor_set(&editor, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_IPTC, LF_TIFF_TYPE_UNDEFINED,
			                   (uint32_t)legacy.iptc.len, legacy.iptc);

			/* The digest beside the IPTC tells an Adobe reader the two still agree. */
			if (lf_tiff_editor_value_range(&editor, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_PHOTOSHOP, &range))
			{
				const dd_view_u8 block = lf_file_copy(f, range.offset, (size_t)range.size, scratch);
				lf_photoshop_resource_list resources = {NULL, 0, 0};

				if (!lf_file_ok(f))
				{
					return;
				}

				if (lf_read_photoshop_resources(block, scratch, &resources))
				{
					dd_view_u8 updated;

					if (!lf_set_iptc_resources(&resources, legacy.iptc, scratch))
					{
						lf_plan_fail(plan, lf_arena_status(scratch), "out of memory");
						return;
					}

					updated = lf_serialize_photoshop_resources(&resources, scratch);
					if (lf_plan_refused(context))
					{
						return;
					}

					lf_tiff_editor_set(&editor, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_PHOTOSHOP, LF_TIFF_TYPE_UNDEFINED,
					                   (uint32_t)updated.len, updated);
				}
			}
		}
	}

	changes = lf_tiff_editor_changes(&editor, f->size, scratch);
	if (editor.refusal != NULL)
	{
		lf_plan_fail(plan, DD_INVALID_ARGUMENT, editor.refusal);
	}
	if (lf_plan_refused(context))
	{
		return;
	}

	for (i = 0; i < changes.len; ++i)
	{
		const lf_replacement* c = &changes.p[i];
		lf_plan_add(plan, c->offset, c->length, c->data, c->step);
	}
}

void lf_plan_psd(lf_plan_context* context)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const lf_metadata_update* update = context->update;
	const dd_view_u8 none = {NULL, 0};
	lf_photoshop_resource_list resources = {NULL, 0, 0};
	dd_view_u8 packet = {NULL, 0};
	dd_view_u8 block;
	uint32_t signature;
	uint16_t version;
	uint32_t section_length_field;
	uint64_t pos;
	uint64_t section_start;
	uint64_t section_length;
	bool has_packet = false;

	signature = lf_file_be32(f, 0);
	version = lf_file_be16(f, 4);
	if (!lf_file_ok(f))
	{
		return;
	}
	if (signature != LF_PSD_SIGNATURE)
	{
		lf_plan_fail(plan, DD_MALFORMED, "not a PSD file");
		return;
	}
	if (version != 1 && version != 2)
	{
		lf_plan_fail(plan, DD_MALFORMED, "the PSD version is not one that can be updated");
		return;
	}

	pos = 26;
	section_length_field = lf_file_be32(f, pos);
	if (!lf_file_ok(f))
	{
		return;
	}
	pos += 4 + (uint64_t)section_length_field;

	section_start = pos;
	section_length = lf_file_be32(f, pos);
	if (!lf_file_ok(f))
	{
		return;
	}
	if (!lf_file_contains(f, pos + 4, section_length))
	{
		lf_plan_fail(plan, DD_MALFORMED, "the PSD is cut short");
		return;
	}

	block = lf_file_copy(f, pos + 4, (size_t)section_length, scratch);
	if (!lf_file_ok(f))
	{
		return;
	}
	if (!lf_read_photoshop_resources(block, scratch, &resources))
	{
		lf_plan_fail(plan, DD_MALFORMED, "the PSD's image resources cannot be read");
		return;
	}

	if (update->xmp != NULL)
	{
		const lf_photoshop_resource* old = lf_find_photoshop_resource(&resources, LF_PSD_RESOURCE_PACKET);

		if (!lf_plan_packet(context, update->xmp, old != NULL ? old->data.len : 0, &packet))
		{
			return;
		}
		has_packet = true;

		/* Only the packet changes and it fits: written where it lies. */
		if (old != NULL && packet.len == old->data.len && !lf_touches_exif(&update->legacy) &&
		    !lf_touches_iptc(&update->legacy))
		{
			lf_plan_push_changed(f, plan, section_start + 4 + old->data_offset, packet, 0);
			return;
		}
	}

	if (has_packet && !set_resource(context, &resources, LF_PSD_RESOURCE_PACKET, packet))
	{
		return;
	}

	if (lf_touches_exif(&update->legacy))
	{
		const lf_photoshop_resource* old = lf_find_photoshop_resource(&resources, LF_PSD_RESOURCE_EXIF);
		const dd_view_u8 exif = old != NULL ? old->data : lf_tiff_editor_empty_stream(scratch);
		lf_file exif_file;
		lf_tiff_editor editor;

		lf_file_init_memory(&exif_file, exif);

		/* Windows' own title and comment alone leave an EXIF that cannot be read as it is, for the packet to hold. */
		if (lf_tiff_editor_open(&editor, &exif_file, scratch))
		{
			lf_photo_legacy legacy = {&editor, false, {NULL, 0}, true};
			dd_view_u8 edited;

			lf_apply_photo_legacy(&update->legacy, none, false, scratch, &legacy);
			edited = lf_apply_changes(exif, lf_tiff_editor_changes(&editor, exif.len, scratch), scratch);
			if (editor.refusal != NULL)
			{
				lf_plan_fail(plan, DD_INVALID_ARGUMENT, editor.refusal);
			}
			if (lf_plan_refused(context))
			{
				return;
			}

			if (!set_resource(context, &resources, LF_PSD_RESOURCE_EXIF, edited))
			{
				return;
			}
		}
		else if (lf_needs_exif(&update->legacy))
		{
			lf_plan_fail(plan, DD_MALFORMED, "the PSD's EXIF block cannot be read");
			return;
		}
	}

	if (lf_touches_iptc(&update->legacy))
	{
		const lf_photoshop_resource* old = lf_find_photoshop_resource(&resources, LF_PSD_RESOURCE_IPTC);
		const dd_view_u8 existing = old != NULL ? old->data : none;
		lf_photo_legacy legacy = {NULL, false, {NULL, 0}, true};

		lf_apply_photo_legacy(&update->legacy, existing, true, scratch, &legacy);
		if (legacy.has_iptc)
		{
			if (!lf_set_iptc_resources(&resources, legacy.iptc, scratch))
			{
				lf_plan_fail(plan, lf_arena_status(scratch), "out of memory");
				return;
			}
		}
	}

	{
		const dd_view_u8 updated = lf_serialize_photoshop_resources(&resources, scratch);
		lf_byte_list section = {NULL, 0, 0};

		if (lf_plan_refused(context))
		{
			return;
		}
		if (updated.len > 0xFFFFFFFFu)
		{
			lf_plan_fail(plan, DD_MALFORMED, "the PSD's image resources would be too large");
			return;
		}

		lf_byte_list_put_be32(scratch, &section, (uint32_t)updated.len);
		lf_byte_list_put(scratch, &section, updated);
		if (lf_plan_refused(context))
		{
			return;
		}

		if (section.len == 4 + section_length)
		{
			lf_plan_push_changed(f, plan, section_start, lf_byte_list_view(&section), 0);
		}
		else
		{
			lf_plan_add(plan, section_start, 4 + section_length, lf_byte_list_view(&section), 0);
		}
	}
}
