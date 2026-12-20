// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing XMP, and the EXIF a file already holds, to a JPEG XL. The packet is an 'xml ' box and
// the EXIF an 'Exif' box, found as the scan finds them: each is replaced where it stands, a first packet
// goes before the codestream, where libjxl's encoder puts one, and a bare codestream is put in a
// container to hold it. A compressed box is replaced by a plain one, and every other box keeps its place
// and its bytes. A file made from a JPEG - one with a 'jbrd' box - keeps the boxes libjxl gives that JPEG
// back from at their size, or it could no longer give it back. An orientation is written in the codestream's
// header, which libjxl turns the picture by, and the EXIF's is made to agree; the header grows by whole bytes
// where it had no orientation, so the codestream's box grows with it. A file made from a JPEG is turned only
// where its EXIF takes the turn, or the JPEG it gives back would not be.

#include "bmff_internal.h"
#include "legacy.h"
#include "scan_internal.h"
#include "write_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Box types: their four characters, big-endian. */
enum
{
	LF_JXL_BOX_XML = 0x786D6C20,  /* 'xml ' */
	LF_JXL_BOX_EXIF = 0x45786966, /* 'Exif' */
	LF_JXL_BOX_JXLC = 0x6A786C63  /* 'jxlc' */
};

/* The fields EXIF takes, each with what it is written with: a rating's percent follows its stars, and a latitude and
   longitude share the GPS directory. */
typedef enum jxl_exif_field
{
	JXL_EXIF_DESCRIPTION,
	JXL_EXIF_COPYRIGHT,
	JXL_EXIF_CREATORS,
	JXL_EXIF_KEYWORDS,
	JXL_EXIF_RATING,
	JXL_EXIF_DATE_ORIGINAL,
	JXL_EXIF_DATE_DIGITIZED,
	JXL_EXIF_GPS,
	JXL_EXIF_ORIENTATION,
	JXL_EXIF_FIELD_COUNT,
} jxl_exif_field;

/* Copies one EXIF field, its flag included, from one set of edits to another. */
static void copy_exif_field(lf_legacy_edits* to, const lf_legacy_edits* from, jxl_exif_field which)
{
	switch (which)
	{
	case JXL_EXIF_DESCRIPTION:
		to->has_description = from->has_description;
		to->description = from->description;
		break;
	case JXL_EXIF_COPYRIGHT:
		to->has_copyright = from->has_copyright;
		to->copyright = from->copyright;
		break;
	case JXL_EXIF_CREATORS:
		to->has_creators = from->has_creators;
		to->creators = from->creators;
		break;
	case JXL_EXIF_KEYWORDS:
		to->has_keywords = from->has_keywords;
		to->keywords = from->keywords;
		break;
	case JXL_EXIF_RATING:
		to->has_rating = from->has_rating;
		to->rating = from->rating;
		to->has_rating_percent = from->has_rating_percent;
		to->rating_percent = from->rating_percent;
		break;
	case JXL_EXIF_DATE_ORIGINAL:
		to->has_date_original = from->has_date_original;
		to->date_original = from->date_original;
		break;
	case JXL_EXIF_DATE_DIGITIZED:
		to->has_date_digitized = from->has_date_digitized;
		to->date_digitized = from->date_digitized;
		break;
	case JXL_EXIF_GPS:
		to->has_gps_latitude = from->has_gps_latitude;
		to->gps_latitude = from->gps_latitude;
		to->has_gps_longitude = from->has_gps_longitude;
		to->gps_longitude = from->gps_longitude;
		break;
	case JXL_EXIF_ORIENTATION:
		to->has_orientation = from->has_orientation;
		to->orientation = from->orientation;
		break;
	case JXL_EXIF_FIELD_COUNT: break;
	}
}

/* The 32-bit size, or the 64-bit one after it when contents need it or the box replaced had one, so a box that keeps
   its length can still be patched. */
static lf_byte_list make_box(dd_arena* arena, uint32_t type, dd_view_u8 contents, bool large)
{
	lf_byte_list out = {NULL, 0, 0};
	const uint64_t size = contents.len;

	if (large || size > (uint64_t)UINT32_MAX - 8u)
	{
		lf_byte_list_put_be32(arena, &out, 1);
		lf_byte_list_put_be32(arena, &out, type);
		lf_byte_list_put_be32(arena, &out, (uint32_t)((size + 16) >> 32));
		lf_byte_list_put_be32(arena, &out, (uint32_t)(size + 16));
	}
	else
	{
		lf_byte_list_put_be32(arena, &out, (uint32_t)(size + 8));
		lf_byte_list_put_be32(arena, &out, type);
	}

	lf_byte_list_put(arena, &out, contents);
	return out;
}

/* A box replaced where it stands: patched when it keeps its length, else rewritten. */
static void replace_box(lf_plan_context* context, const lf_jxl_box_place* box, dd_view_u8 replaced)
{
	if (!box->compressed && replaced.len == box->size)
	{
		lf_plan_push_changed(context->file, context->plan, box->offset, replaced, 0);
	}
	else
	{
		lf_plan_add(context->plan, box->offset, box->size, replaced, 0);
	}
}

/* The block with the edit's EXIF fields written, as every photo's EXIF takes them, and plain's without Windows' own
   tags beside them. A block that cannot be read is left as it is. */
static dd_view_u8 edit_block(lf_plan_context* context, dd_arena* arena, dd_view_u8 block, const lf_legacy_edits* edits,
                             const lf_legacy_edits* plain)
{
	lf_file block_file;
	lf_tiff_editor editor;
	lf_replacement_list changes;
	const dd_view_u8 none = {NULL, 0};

	lf_file_init_memory(&block_file, block);
	if (!lf_tiff_editor_open(&editor, &block_file, arena))
	{
		return block;
	}

	{
		lf_photo_legacy legacy = {&editor, false, {NULL, 0}, true};

		lf_apply_photo_legacy(edits, none, false, arena, &legacy);
		legacy.windows_tags = false;
		lf_apply_photo_legacy(plain, none, false, arena, &legacy);
	}

	changes = lf_tiff_editor_changes(&editor, block.len, arena);
	if (editor.refusal != NULL)
	{
		lf_plan_fail(context->plan, DD_INVALID_ARGUMENT, editor.refusal);
		return none;
	}
	return lf_apply_changes(block, changes, arena);
}

/* As edit_block, but the block keeps its size: the fields that fit where they lie are written, and one that would grow
   the block is left as it is, for the packet to hold - or, where Windows' own tag beside it is what would grow it,
   written without that tag. Should the fields that fit alone not fit together, none is written. */
static dd_view_u8 edit_block_in_place(lf_plan_context* context, dd_arena* arena, dd_view_u8 block,
                                      const lf_legacy_edits* edits)
{
	const lf_legacy_edits none = {0};
	dd_view_u8 all = edit_block(context, arena, block, edits, &none);
	lf_legacy_edits fitting;
	lf_legacy_edits plain;
	dd_view_u8 some;
	size_t w;

	if (all.len == block.len)
	{
		return all;
	}

	memset(&fitting, 0, sizeof fitting);
	memset(&plain, 0, sizeof plain);

	for (w = 0; w < JXL_EXIF_FIELD_COUNT; ++w)
	{
		lf_legacy_edits one;

		memset(&one, 0, sizeof one);
		copy_exif_field(&one, edits, (jxl_exif_field)w);
		if (!lf_touches_exif(&one))
		{
			continue;
		}

		if (edit_block(context, arena, block, &one, &none).len == block.len)
		{
			copy_exif_field(&fitting, edits, (jxl_exif_field)w);
		}
		else if (edit_block(context, arena, block, &none, &one).len == block.len)
		{
			copy_exif_field(&plain, edits, (jxl_exif_field)w);
		}
	}

	some = edit_block(context, arena, block, &fitting, &plain);
	return some.len == block.len ? some : block;
}

/* The packet of the file as a JPEG XL holds it: an 'xml ' box where the packet box is, or a new box before the
   codestream. */
static bool plan_packet(lf_plan_context* context, const lf_jxl_layout* layout, const lf_xmp_meta* meta)
{
	dd_view_u8 packet;
	lf_byte_list box;

	if (!layout->has_xmp_box)
	{
		if (!lf_plan_packet(context, meta, 0, &packet))
		{
			return false;
		}
		box = make_box(context->scratch, LF_JXL_BOX_XML, packet, false);
		if (lf_plan_refused(context))
		{
			return false;
		}
		lf_plan_add(context->plan, layout->codestream_box, 0, lf_byte_list_view(&box), 0);
		return true;
	}

	if (!layout->has_xmp)
	{
		lf_plan_fail(context->plan, DD_MALFORMED,
		             "the JPEG XL's packet is compressed, and its Brotli stream could not be read");
		return false;
	}

	{
		const lf_jxl_box_place box_place = layout->xmp_box;
		const uint64_t old_size = layout->xmp.len;

		if (!lf_plan_packet(context, meta, old_size, &packet))
		{
			return false;
		}

		/* libjxl gives a JPEG back with the first packet box as its XMP segment, which has to be the size the segment
		   was. */
		if (layout->jpeg_reconstruction && layout->has_first_xmp_box && layout->first_xmp_box == box_place.offset &&
		    packet.len != old_size)
		{
			lf_plan_fail(context->plan, DD_MALFORMED,
			             "the JPEG XL keeps the JPEG it was made from, whose XMP has no room for the edit");
			return false;
		}

		box = make_box(context->scratch, LF_JXL_BOX_XML, packet, !box_place.compressed && box_place.header == 16);
		if (lf_plan_refused(context))
		{
			return false;
		}
		replace_box(context, &box_place, lf_byte_list_view(&box));
	}
	return true;
}

/* The block an Exif box holds: after the offset to its TIFF header, past anything kept before it. False when the box is
   too short to say where it starts. */
static bool exif_block(dd_view_u8 contents, dd_view_u8* block)
{
	uint64_t start;

	if (contents.len < 4)
	{
		return false;
	}
	start = 4u + (uint64_t)lf_load_be32(contents.p);
	if (start > contents.len)
	{
		return false;
	}

	*block = lf_view_u8_from(contents, (size_t)start);
	return true;
}

/* Whether the EXIF libjxl gives a JPEG back with - the first Exif box, kept at its size - takes the orientation where
   it lies. */
static bool exif_takes_orientation(lf_plan_context* context, dd_arena* arena, const lf_jxl_layout* layout,
                                   uint32_t orientation)
{
	dd_view_u8 block;
	lf_legacy_edits turn;
	lf_exif_summary summary;

	if (!layout->has_exif_box || !layout->has_first_exif_box || layout->first_exif_box != layout->exif_box.offset)
	{
		return false;
	}
	if (!exif_block(layout->exif, &block))
	{
		return false;
	}

	memset(&turn, 0, sizeof turn);
	turn.has_orientation = true;
	turn.orientation = (int32_t)orientation;

	summary = lf_summarize_exif(edit_block_in_place(context, arena, block, &turn));
	return summary.has_orientation && summary.orientation == orientation;
}

static void plan_exif(lf_plan_context* context, const lf_jxl_layout* layout, const lf_legacy_edits* edits)
{
	dd_view_u8 block;
	dd_view_u8 edited;
	lf_byte_list updated = {NULL, 0, 0};
	lf_byte_list box;
	bool keep_size;

	/* Windows' own title and comment alone leave an EXIF that cannot be read as it is, for the packet to hold. */
	if (layout->exif_unread)
	{
		if (!lf_needs_exif(edits))
		{
			return;
		}
		lf_plan_fail(context->plan, DD_MALFORMED,
		             "the JPEG XL's EXIF is compressed, and its Brotli stream could not be read");
		return;
	}

	/* A JPEG XL without EXIF does not gain one, as a WebP does not. */
	if (!layout->has_exif_box)
	{
		return;
	}

	if (!exif_block(layout->exif, &block))
	{
		return;
	}

	/* libjxl gives a JPEG back with the first Exif box as its EXIF segment, which keeps its size. */
	keep_size = layout->jpeg_reconstruction && layout->has_first_exif_box &&
	            layout->first_exif_box == layout->exif_box.offset;
	edited = keep_size ? edit_block_in_place(context, context->scratch, block, edits)
	                   : edit_block(context, context->scratch, block, edits, &(lf_legacy_edits){0});
	if (lf_plan_refused(context))
	{
		return;
	}
	if (edited.len == block.len && (block.len == 0 || memcmp(edited.p, block.p, block.len) == 0))
	{
		return;
	}

	lf_byte_list_put(context->scratch, &updated, lf_view_u8_sub(layout->exif, 0, layout->exif.len - block.len));
	lf_byte_list_put(context->scratch, &updated, edited);
	box = make_box(context->scratch, LF_JXL_BOX_EXIF, lf_byte_list_view(&updated),
	               !layout->exif_box.compressed && layout->exif_box.header == 16);
	if (lf_plan_refused(context))
	{
		return;
	}
	replace_box(context, &layout->exif_box, lf_byte_list_view(&box));
}

/* A bare codestream has nowhere to keep a packet, so it goes into a container: the signature and file type boxes, the
   packet, then the codestream in a 'jxlc' box, every byte of it as it was. */
static bool container_head(lf_plan_context* context, const lf_xmp_meta* meta, uint64_t codestream_size,
                           lf_byte_list* out)
{
	dd_arena* arena = context->scratch;
	static const uint8_t file_type[20] = {0,   0,   0, 20, 'f', 't', 'y', 'p', 'j', 'x',
	                                      'l', ' ', 0, 0,  0,   0,   'j', 'x', 'l', ' '};
	dd_view_u8 packet;
	lf_byte_list packet_box;

	if (!lf_plan_packet(context, meta, 0, &packet))
	{
		return false;
	}
	packet_box = make_box(arena, LF_JXL_BOX_XML, packet, false);

	lf_byte_list_put(arena, out, lf_view_u8_make(lf_jxl_container_signature, sizeof lf_jxl_container_signature));
	lf_byte_list_put(arena, out, lf_view_u8_make(file_type, sizeof file_type));
	lf_byte_list_put(arena, out, lf_byte_list_view(&packet_box));

	if (codestream_size > (uint64_t)UINT32_MAX - 8u)
	{
		lf_byte_list_put_be32(arena, out, 1);
		lf_byte_list_put_be32(arena, out, LF_JXL_BOX_JXLC);
		lf_byte_list_put_be32(arena, out, (uint32_t)((codestream_size + 16) >> 32));
		lf_byte_list_put_be32(arena, out, (uint32_t)(codestream_size + 16));
	}
	else
	{
		lf_byte_list_put_be32(arena, out, (uint32_t)(codestream_size + 8));
		lf_byte_list_put_be32(arena, out, LF_JXL_BOX_JXLC);
	}
	return !lf_plan_refused(context);
}

/* A box whose contents grow: its size made larger to hold them, unless it runs to the end of the file. */
static void plan_box_growth(lf_plan_context* context, uint64_t box, uint64_t grown)
{
	lf_file* f = context->file;
	const uint32_t size = lf_file_be32(f, box);
	lf_byte_list field = {NULL, 0, 0};

	if (!lf_file_ok(f))
	{
		return;
	}
	if (size == 0)
	{
		return;
	}

	if (size == 1)
	{
		const uint64_t large = lf_file_be64(f, box + 8) + grown;
		if (!lf_file_ok(f))
		{
			return;
		}
		lf_byte_list_put_be32(context->scratch, &field, (uint32_t)(large >> 32));
		lf_byte_list_put_be32(context->scratch, &field, (uint32_t)large);
		if (lf_plan_refused(context))
		{
			return;
		}
		lf_plan_add(context->plan, box + 8, 8, lf_byte_list_view(&field), 0);
		return;
	}

	if ((uint64_t)size + grown > UINT32_MAX)
	{
		lf_plan_fail(context->plan, DD_MALFORMED, "the JPEG XL's codestream box would outgrow its 32-bit size");
		return;
	}

	lf_byte_list_put_be32(context->scratch, &field, (uint32_t)(size + grown));
	if (lf_plan_refused(context))
	{
		return;
	}
	lf_plan_add(context->plan, box, 4, lf_byte_list_view(&field), 0);
}

/* Reads the file's JPEG XL layout, refusing it, with the plan failed, when it cannot be read whole. */
static bool read_whole_layout(lf_plan_context* context, const lf_metadata_update* update, lf_jxl_layout* layout)
{
	const lf_brotli_decompressor* brotli = update->brotli != NULL ? update->brotli : lf_default_brotli_decompressor();
	const dd_status status = lf_read_jxl_layout(context->file, context->scratch, brotli, layout);

	if (!lf_file_ok(context->file))
	{
		return false;
	}
	if (status != DD_OK || !layout->whole)
	{
		lf_plan_fail(context->plan, status != DD_OK ? status : DD_MALFORMED, "the JPEG XL cannot be read whole");
		return false;
	}
	return true;
}

void lf_plan_jxl(lf_plan_context* context)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const lf_metadata_update* update = context->update;
	lf_jxl_layout layout;
	lf_jxl_header_edit header;
	bool has_header = false;
	uint64_t grown = 0;

	memset(&layout, 0, sizeof layout);
	if (!read_whole_layout(context, update, &layout))
	{
		return;
	}

	/* A JPEG XL's orientation is its codestream's, which libjxl turns the picture by: it is written there, and the
	   EXIF's is made to agree. */
	memset(&header, 0, sizeof header);
	if (update->legacy.has_orientation)
	{
		dd_view_u8 head;
		size_t head_len;

		if (!layout.codestream_first)
		{
			lf_plan_fail(plan, DD_MALFORMED, "the JPEG XL's codestream begins in a part read out of order");
			return;
		}

		head_len = (size_t)(layout.codestream_part < (1u << 20) ? layout.codestream_part : (1u << 20));
		head = lf_file_copy(f, layout.codestream_data, head_len, scratch);
		if (!lf_file_ok(f))
		{
			return;
		}

		if (!lf_jxl_orientation_edit(head, (uint32_t)update->legacy.orientation, scratch, &header))
		{
			if (lf_plan_refused(context))
			{
				return;
			}
			lf_plan_fail(plan, DD_MALFORMED, "the JPEG XL's codestream header cannot be read");
			return;
		}
		has_header = true;

		/* The orientation the codestream has already is left as it is. */
		if (header.bytes.len == header.replaced && header.replaced <= head.len &&
		    (header.replaced == 0 || memcmp(header.bytes.p, head.p, header.replaced) == 0))
		{
			has_header = false;
		}
	}

	if (has_header)
	{
		if (header.bytes.len != header.replaced && layout.frame_index)
		{
			lf_plan_fail(plan, DD_MALFORMED,
			             "the JPEG XL's frame index counts the codestream bytes its orientation would move");
			return;
		}

		/* A file made from a JPEG gives that JPEG back with its first Exif box as the JPEG's EXIF: a turn that box
		   cannot take where it lies would leave the JPEG given back as it was. */
		if (layout.jpeg_reconstruction &&
		    !exif_takes_orientation(context, scratch, &layout, (uint32_t)update->legacy.orientation))
		{
			lf_plan_fail(plan, DD_MALFORMED,
			             "the JPEG XL keeps the JPEG it was made from, whose EXIF has no orientation to turn");
			return;
		}
	}

	if (has_header)
	{
		grown = header.bytes.len - header.replaced;
	}

	if (!layout.container)
	{
		if (has_header)
		{
			lf_byte_list head = {NULL, 0, 0};

			if (update->xmp != NULL && !container_head(context, update->xmp, f->size + grown, &head))
			{
				return;
			}
			lf_byte_list_put(scratch, &head, header.bytes);
			if (lf_plan_refused(context))
			{
				return;
			}
			lf_plan_add(plan, 0, header.replaced, lf_byte_list_view(&head), 0);
		}
		else if (update->xmp != NULL)
		{
			lf_byte_list head = {NULL, 0, 0};

			if (!container_head(context, update->xmp, f->size, &head))
			{
				return;
			}
			lf_plan_add(plan, 0, 0, lf_byte_list_view(&head), 0);
		}
		return;
	}

	if (has_header)
	{
		lf_plan_add(plan, layout.codestream_data, header.replaced, header.bytes, 0);
		if (grown != 0)
		{
			plan_box_growth(context, layout.codestream_box, grown);
		}
		if (lf_plan_refused(context) || plan->error.status != DD_OK)
		{
			return;
		}
	}

	if (update->xmp != NULL)
	{
		if (!plan_packet(context, &layout, update->xmp))
		{
			return;
		}
	}
	if (lf_touches_exif(&update->legacy))
	{
		plan_exif(context, &layout, &update->legacy);
	}
}
