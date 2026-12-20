// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing XMP, and the EXIF a file already holds, to a HEIF - HEIC, AVIF and the other ISO base media
// still images. The packet is the XMP item the scan reads from the primary image - the last 'mime' item of type
// application/rdf+xml, or 'XMP', that a 'cdsc' reference attaches to it - and the EXIF is its first Exif item. A
// file without a packet gains one, made as libheif makes one: a hidden 'mime' item with a 'cdsc' reference to the
// primary image. A file without EXIF gains none.
//
// Items whose data keeps its length, each in one piece, are patched where they lie. Anything else is rewritten in
// one pass: an item's data in an mdat is replaced where it lies, and data that lies anywhere else, or is new, goes
// at the start of the first mdat; the meta box is rebuilt with the item and its reference; an mdat that changes
// length is given its new size; and every item location moves with the bytes it locates, as an image sequence's
// chunk offsets do. Every other box, every other item's data, and every byte of the meta box but its item
// information, references and locations are kept. A fragmented image sequence, whose offsets lie in boxes an update
// does not read, is refused a rewrite.
//
// An orientation turns the picture libheif decodes: the primary image's rotation and mirror, and those of its
// thumbnails, its auxiliary images - Apple's HDR gain map among them - and the gain map an ISO 21496-1 tone map item
// applies to it, are set to what they come to with the turn - the values of the boxes they have patched where those
// can show it, else the boxes libheif writes for it put in their place - and the EXIF's orientation is made the
// primary image's, as Apple writes it.
//
// The same rewrite finishes an AVIF libheif wrote with a gain map, as libavif writes one: the gain map's item hidden
// and an 'altr' group added, which libheif has no way to write.

#include "bmff_internal.h"
#include "heif_internal.h"
#include "legacy.h"
#include "lf_file.h"
#include "result_internal.h"
#include "scan_internal.h"
#include "write_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Box, item, reference and property types: their four characters, big-endian. */
enum
{
	LF_HEIF_BOX_META = 0x6D657461,  /* 'meta' */
	LF_HEIF_BOX_MDAT = 0x6D646174,  /* 'mdat' */
	LF_HEIF_BOX_IINF = 0x69696E66,  /* 'iinf' */
	LF_HEIF_BOX_IREF = 0x69726566,  /* 'iref' */
	LF_HEIF_BOX_ILOC = 0x696C6F63,  /* 'iloc' */
	LF_HEIF_BOX_INFE = 0x696E6665,  /* 'infe' */
	LF_HEIF_BOX_MOOV = 0x6D6F6F76,  /* 'moov' */
	LF_HEIF_BOX_STCO = 0x7374636F,  /* 'stco' */
	LF_HEIF_BOX_CO64 = 0x636F3634,  /* 'co64' */
	LF_HEIF_BOX_IPRP = 0x69707270,  /* 'iprp' */
	LF_HEIF_BOX_IPCO = 0x6970636F,  /* 'ipco' */
	LF_HEIF_BOX_IPMA = 0x69706D61,  /* 'ipma' */
	LF_HEIF_BOX_GRPL = 0x6772706C,  /* 'grpl' */
	LF_HEIF_BOX_ALTR = 0x616C7472,  /* 'altr' */
	LF_HEIF_ITEM_MIME = 0x6D696D65, /* 'mime' */
	LF_HEIF_ITEM_TMAP = 0x746D6170, /* 'tmap' */
	LF_HEIF_REF_CDSC = 0x63647363,  /* 'cdsc' */
	LF_HEIF_REF_THMB = 0x74686D62,  /* 'thmb' */
	LF_HEIF_REF_AUXL = 0x6175786C,  /* 'auxl' */
	LF_HEIF_REF_DIMG = 0x64696D67,  /* 'dimg' */
	LF_HEIF_PROP_IROT = 0x69726F74, /* 'irot' */
	LF_HEIF_PROP_IMIR = 0x696D6972  /* 'imir' */
};
static const char LF_HEIF_XMP_CONTENT_TYPE[] = "application/rdf+xml";

/* The largest movie box an update reads into memory, as an MP4's update reads one. */
static const uint64_t LF_HEIF_MAX_MOVIE = 256u * 1024u * 1024u;
static const uint64_t LF_HEIF_MAX_U16 = 65535u;
static const uint64_t LF_HEIF_MAX_U32 = 4294967295u;

/* Top-level boxes of a fragmented movie, whose offsets lie where an update does not move them. */
static const uint32_t heif_fragment_boxes[] = {0x6D6F6F66u /* 'moof' */, 0x6D667261u /* 'mfra' */,
                                               0x73696478u /* 'sidx' */};

/* A movie's chunk offsets lie in each track's sample table, which these boxes lead down to from the movie box. */
static const uint32_t heif_sample_table_path[] = {0x7472616Bu /* 'trak' */, 0x6D646961u /* 'mdia' */,
                                                  0x6D696E66u /* 'minf' */, 0x7374626Cu /* 'stbl' */};

/* The eight ways a picture can be turned and mirrored, as where its top left, top right, bottom right and bottom left
   corners go, in the order of the EXIF orientations 1 to 8. */
typedef struct heif_turn
{
	uint8_t v[4];
} heif_turn;

static const heif_turn heif_turns[8] = {
	{{0, 1, 2, 3}}, {{1, 0, 3, 2}}, {{2, 3, 0, 1}}, {{3, 2, 1, 0}},
	{{0, 3, 2, 1}}, {{1, 2, 3, 0}}, {{2, 1, 0, 3}}, {{3, 0, 1, 2}},
};

static bool planning(lf_plan_context* context)
{
	if (!lf_file_ok(context->file))
	{
		return false;
	}
	return !lf_plan_refused(context) && context->plan->error.status == DD_OK;
}

/* Grows a list in scratch by one slot. Null, with the plan failed, where the arena refuses. */
static void* plan_push(lf_plan_context* context, void** items, size_t* count, size_t* cap, size_t size)
{
	void* slot = lf_draft_push(context->scratch, items, count, cap, size, _Alignof(uint64_t));
	if (slot == NULL)
	{
		lf_plan_fail(context->plan, lf_arena_status(context->scratch), "out of memory");
	}
	return slot;
}

static bool turn_equal(heif_turn a, heif_turn b)
{
	return memcmp(a.v, b.v, sizeof a.v) == 0;
}

static heif_turn turn_then(heif_turn first, heif_turn second)
{
	heif_turn out;
	size_t k;

	for (k = 0; k < 4; ++k)
	{
		out.v[k] = second.v[first.v[k]];
	}
	return out;
}

/* The EXIF orientation, 1 to 8, of a turn. */
static uint32_t turn_orientation(heif_turn t)
{
	uint32_t i;

	for (i = 0; i < 8; ++i)
	{
		if (turn_equal(heif_turns[i], t))
		{
			return i + 1;
		}
	}

	return 1;
}

/* What an irot does with its angle - quarter turns anticlockwise - and an imir with its axis, as libheif reads them:
   axis 1 mirrors left and right, 0 top and bottom. */
static heif_turn property_turn(uint32_t type, uint8_t value)
{
	static const uint8_t by_angle[4] = {0, 7, 2, 5};

	if (type == LF_HEIF_PROP_IMIR)
	{
		return heif_turns[(value & 1u) != 0 ? 1 : 3];
	}
	return heif_turns[by_angle[value & 3u]];
}

static bool contains_id(const uint32_t* values, size_t count, uint32_t value)
{
	size_t i;

	for (i = 0; i < count; ++i)
	{
		if (values[i] == value)
		{
			return true;
		}
	}

	return false;
}

/* An item location field: none, four bytes or eight. */
static void append_sized(dd_arena* arena, lf_byte_list* to, uint64_t v, uint32_t size)
{
	if (size == 4)
	{
		lf_byte_list_put_be32(arena, to, (uint32_t)v);
	}
	else if (size == 8)
	{
		lf_byte_list_put_be64(arena, to, v);
	}
}

static bool fits(uint64_t v, uint32_t size)
{
	return size == 8 || (size == 4 && v <= LF_HEIF_MAX_U32) || v == 0;
}

/* A box with an eight-byte header, or the sixteen-byte one when the box had it or its size needs it. */
static lf_byte_list make_box(dd_arena* arena, uint32_t type, dd_view_u8 payload, bool large)
{
	lf_byte_list out = {NULL, 0, 0};
	const uint64_t size = payload.len;

	if (large || size > LF_HEIF_MAX_U32 - 8)
	{
		lf_byte_list_put_be32(arena, &out, 1);
		lf_byte_list_put_be32(arena, &out, type);
		lf_byte_list_put_be64(arena, &out, size + 16);
	}
	else
	{
		lf_byte_list_put_be32(arena, &out, (uint32_t)(size + 8));
		lf_byte_list_put_be32(arena, &out, type);
	}

	lf_byte_list_put(arena, &out, payload);
	return out;
}

static void append_full_box_header(dd_arena* arena, lf_byte_list* to, uint8_t version, uint32_t flags)
{
	lf_byte_list_put_be32(arena, to, (uint32_t)version << 24 | (flags & 0xffffffu));
}

/* The Exif item's data with the edit's EXIF fields written. The block is what the scan reads: after the offset to its
   TIFF header, and after "Exif\0\0" where the item keeps that before it. False when the block cannot be read, or
   nothing in it changes. */
static bool edit_exif(lf_plan_context* context, dd_view_u8 data, const lf_legacy_edits* edits, dd_view_u8* out)
{
	dd_arena* arena = context->scratch;
	const dd_view_u8 none = {NULL, 0};
	uint64_t start;
	dd_view_u8 block;
	lf_file block_file;
	lf_tiff_editor editor;
	lf_photo_legacy legacy = {NULL, false, {NULL, 0}, true};
	dd_view_u8 edited;
	lf_byte_list result = {NULL, 0, 0};

	if (data.len < 4)
	{
		return false;
	}

	start = 4u + (uint64_t)lf_load_be32(data.p);
	if (start > data.len)
	{
		return false;
	}
	block = lf_view_u8_from(data, (size_t)start);
	if (lf_starts_with(block, (dd_string)DD_STR("Exif\0\0")))
	{
		start += 6;
	}

	block = lf_view_u8_from(data, (size_t)start);
	lf_file_init_memory(&block_file, block);
	if (!lf_tiff_editor_open(&editor, &block_file, arena))
	{
		return false;
	}

	legacy.exif = &editor;
	lf_apply_photo_legacy(edits, none, false, arena, &legacy);
	edited = lf_apply_changes(block, lf_tiff_editor_changes(&editor, block.len, arena), arena);
	if (editor.refusal != NULL)
	{
		lf_plan_fail(context->plan, DD_INVALID_ARGUMENT, editor.refusal);
	}
	if (lf_plan_refused(context))
	{
		return false;
	}
	if (edited.len == block.len && (block.len == 0 || memcmp(edited.p, block.p, block.len) == 0))
	{
		return false;
	}

	lf_byte_list_put(arena, &result, lf_view_u8_sub(data, 0, (size_t)start));
	lf_byte_list_put(arena, &result, edited);
	if (lf_plan_refused(context))
	{
		return false;
	}
	*out = lf_byte_list_view(&result);
	return true;
}

typedef struct heif_property_box
{
	uint32_t type;
	size_t at;
	size_t size;
	uint32_t header;
} heif_property_box;

typedef struct heif_association
{
	uint32_t index;
	bool essential;
} heif_association;

typedef struct heif_item_associations
{
	uint32_t item;
	heif_association* list;
	size_t count;
	size_t cap;
} heif_item_associations;

typedef struct heif_item_properties
{
	size_t iprp_child;
	heif_property_box iprp;
	heif_property_box ipco;
	heif_property_box ipma;
	uint8_t ipma_version;
	uint32_t ipma_flags;
	heif_property_box* boxes;
	size_t box_count;
	size_t box_cap;
	heif_item_associations* items;
	size_t item_count;
	size_t item_cap;
} heif_item_properties;

/* The value byte of an irot or imir, which follows its header. */
static uint8_t heif_property_value(const lf_heif_layout* l, const heif_item_properties* p, uint32_t index)
{
	const heif_property_box* b = &p->boxes[index - 1];
	return l->meta_payload.p[b->at + b->header];
}

/* A box at pos of the meta box's payload, ending no later than end. */
static bool payload_box(lf_plan_context* context, const lf_heif_layout* l, uint64_t pos, uint64_t end,
                        heif_property_box* out)
{
	lf_box_header h;
	uint64_t size;

	if (pos > end || end > l->meta_payload.len)
	{
		lf_plan_fail(context->plan, DD_MALFORMED, "a HEIF item property box is cut short");
		return false;
	}

	if (lf_read_box_header_bytes(lf_view_u8_sub(l->meta_payload, (size_t)pos, (size_t)(end - pos)), &h) !=
	    LF_HEADER_BOX)
	{
		lf_plan_fail(context->plan, DD_MALFORMED, "a HEIF item property box is cut short");
		return false;
	}

	size = h.size == 0 ? end - pos : h.size;
	if (size < h.header || size > end - pos)
	{
		lf_plan_fail(context->plan, DD_MALFORMED, "a HEIF item property box is cut short");
		return false;
	}

	out->type = h.type;
	out->at = (size_t)pos;
	out->size = (size_t)size;
	out->header = h.header;
	return true;
}

static bool read_item_properties(lf_plan_context* context, const lf_heif_layout* l, heif_item_properties* p)
{
	const uint64_t payload_at = l->meta.offset + l->meta.header;
	const lf_heif_box_place* child = NULL;
	size_t child_index;
	bool have_ipco = false;
	bool have_ipma = false;
	uint64_t end;
	uint64_t pos;
	size_t i;
	size_t k;

	memset(p, 0, sizeof *p);

	for (child_index = 0; child_index < l->child_count; ++child_index)
	{
		if (l->children[child_index].type == LF_HEIF_BOX_IPRP)
		{
			child = &l->children[child_index];
			break;
		}
	}

	if (child == NULL)
	{
		lf_plan_fail(context->plan, DD_MALFORMED, "the HEIF file has no item properties");
		return false;
	}

	p->iprp_child = child_index;
	p->iprp.type = LF_HEIF_BOX_IPRP;
	p->iprp.at = (size_t)(child->offset - payload_at);
	p->iprp.size = (size_t)child->size;
	p->iprp.header = child->header;
	end = p->iprp.at + p->iprp.size;

	for (pos = p->iprp.at + p->iprp.header; pos < end;)
	{
		heif_property_box box;

		if (!payload_box(context, l, pos, end, &box))
		{
			return false;
		}

		if (box.type == LF_HEIF_BOX_IPCO && !have_ipco)
		{
			uint64_t at;

			have_ipco = true;
			p->ipco = box;

			for (at = box.at + box.header; at < box.at + box.size;)
			{
				heif_property_box property;
				heif_property_box* slot;

				if (!payload_box(context, l, at, box.at + box.size, &property))
				{
					return false;
				}
				slot = (heif_property_box*)plan_push(context, (void**)&p->boxes, &p->box_count, &p->box_cap,
				                                     sizeof *p->boxes);
				if (slot == NULL)
				{
					return false;
				}
				*slot = property;
				at += property.size;
			}
		}
		else if (box.type == LF_HEIF_BOX_IPMA)
		{
			lf_file r;
			uint32_t head;
			uint32_t count;
			uint64_t at = 8;
			uint32_t n;

			if (have_ipma)
			{
				lf_plan_fail(context->plan, DD_MALFORMED,
				             "the HEIF has property associations in more than one box, which a turn is not written to");
				return false;
			}

			have_ipma = true;
			p->ipma = box;

			lf_file_init_memory(&r, lf_view_u8_sub(l->meta_payload, box.at + box.header, box.size - box.header));
			head = lf_file_be32(&r, 0);
			count = lf_file_be32(&r, 4);
			if (!lf_file_ok(&r))
			{
				lf_plan_fail(context->plan, r.failed, "the file could not be read");
				return false;
			}

			p->ipma_version = (uint8_t)(head >> 24);
			p->ipma_flags = head & 0xffffffu;
			if (p->ipma_version > 1)
			{
				lf_plan_fail(context->plan, DD_MALFORMED, "the HEIF property associations have an unknown version");
				return false;
			}

			for (n = 0; n < count; ++n)
			{
				heif_item_associations entry;
				uint8_t associations;
				const bool wide = (p->ipma_flags & 1u) != 0;

				memset(&entry, 0, sizeof entry);
				entry.item = p->ipma_version < 1 ? lf_file_be16(&r, at) : lf_file_be32(&r, at);
				at += p->ipma_version < 1 ? 2 : 4;
				associations = lf_file_u8(&r, at++);

				for (k = 0; k < associations; ++k)
				{
					const uint32_t value = wide ? lf_file_be16(&r, at) : lf_file_u8(&r, at);
					heif_association* a;

					at += wide ? 2 : 1;
					if (!lf_file_ok(&r))
					{
						break;
					}

					a = (heif_association*)plan_push(context, (void**)&entry.list, &entry.count, &entry.cap,
					                                 sizeof *entry.list);
					if (a == NULL)
					{
						return false;
					}
					a->index = value & (wide ? 0x7fffu : 0x7fu);
					a->essential = (value & (wide ? 0x8000u : 0x80u)) != 0;
				}

				if (!lf_file_ok(&r))
				{
					lf_plan_fail(context->plan, r.failed, "the file could not be read");
					return false;
				}

				{
					heif_item_associations* slot = (heif_item_associations*)plan_push(context, (void**)&p->items,
					                                                                  &p->item_count, &p->item_cap,
					                                                                  sizeof *p->items);
					if (slot == NULL)
					{
						return false;
					}
					*slot = entry;
				}
			}
		}

		pos += box.size;
	}

	if (!have_ipco || !have_ipma)
	{
		lf_plan_fail(context->plan, DD_MALFORMED, "the HEIF file has no item properties");
		return false;
	}

	for (i = 0; i < p->item_count; ++i)
	{
		for (k = 0; k < p->items[i].count; ++k)
		{
			if (p->items[i].list[k].index > p->box_count)
			{
				lf_plan_fail(context->plan, DD_MALFORMED, "a HEIF item names a property there is none of");
				return false;
			}
		}
	}

	return planning(context);
}

typedef struct heif_index_list
{
	uint32_t* p;
	size_t len;
	size_t cap;
} heif_index_list;

typedef struct heif_chosen
{
	uint32_t index;
	uint8_t value;
} heif_chosen;

typedef struct heif_chosen_list
{
	heif_chosen* p;
	size_t len;
	size_t cap;
} heif_chosen_list;

typedef struct heif_view_list
{
	dd_view_u8* p;
	size_t len;
	size_t cap;
} heif_view_list;

typedef struct heif_entry_list
{
	heif_item_associations* p;
	size_t len;
	size_t cap;
} heif_entry_list;

typedef struct heif_wanted
{
	uint32_t item;
	heif_turn turn;
} heif_wanted;

typedef struct heif_wanted_list
{
	heif_wanted* p;
	size_t len;
	size_t cap;
} heif_wanted_list;

typedef struct heif_patch
{
	size_t at;
	uint8_t value;
} heif_patch;

/* A turn of the picture libheif decodes - its rotations and mirrors applied - written where libheif reads it: as the
   rotation and mirror of the primary image, and of the thumbnails and auxiliary images that belong to it - Apple's HDR
   gain map among them - and of the gain map an ISO 21496-1 tone map item applies to it, which libavif turns as it turns
   the primary, leaving the tone map item unturned. orientation is what the EXIF says once the primary image is turned,
   as Apple writes it beside them. */
typedef struct heif_turn_plan
{
	int32_t orientation;
	/* Whether the turn is the value bytes of rotations and mirrors rewritten where they lie in the meta box's payload:
	   these. */
	bool in_place;
	heif_patch* patches;
	size_t patch_count;
	size_t patch_cap;
	/* The item property box with the turn in it, for a meta box written again. */
	lf_byte_list iprp;
} heif_turn_plan;

static bool index_push(lf_plan_context* context, heif_index_list* list, uint32_t value)
{
	uint32_t* slot = (uint32_t*)plan_push(context, (void**)&list->p, &list->len, &list->cap, sizeof *list->p);
	if (slot == NULL)
	{
		return false;
	}
	*slot = value;
	return true;
}

/* The rotations and mirrors an item has, in the order libheif applies them: the indices of their property boxes. */
static bool transforms_of(lf_plan_context* context, const heif_item_properties* p, uint32_t item, heif_index_list* out)
{
	size_t i;
	size_t a;

	for (i = 0; i < p->item_count; ++i)
	{
		const heif_item_associations* e = &p->items[i];

		if (e->item != item)
		{
			continue;
		}

		for (a = 0; a < e->count; ++a)
		{
			const uint32_t index = e->list[a].index;
			const heif_property_box* b;

			if (index == 0)
			{
				continue;
			}
			b = &p->boxes[index - 1];
			if (b->type != LF_HEIF_PROP_IROT && b->type != LF_HEIF_PROP_IMIR)
			{
				continue;
			}

			if (b->size < b->header + 1u)
			{
				lf_plan_fail(context->plan, DD_MALFORMED, "a HEIF rotation or mirror is cut short");
				return false;
			}

			if (!index_push(context, out, index))
			{
				return false;
			}
		}

		return true;
	}

	return true;
}

static heif_chosen* find_value(const heif_chosen_list* values, uint32_t index)
{
	size_t i;

	for (i = 0; i < values->len; ++i)
	{
		if (values->p[i].index == index)
		{
			return &values->p[i];
		}
	}

	return NULL;
}

static bool set_value(lf_plan_context* context, heif_chosen_list* values, uint32_t index, uint8_t value)
{
	heif_chosen* known = find_value(values, index);
	heif_chosen* slot;

	if (known != NULL)
	{
		known->value = value;
		return true;
	}

	slot = (heif_chosen*)plan_push(context, (void**)&values->p, &values->len, &values->cap, sizeof *values->p);
	if (slot == NULL)
	{
		return false;
	}
	slot->index = index;
	slot->value = value;
	return true;
}

/* A copy of the item associations, in scratch, that the turn may change. */
static bool copy_items(lf_plan_context* context, const heif_item_properties* p, heif_entry_list* items)
{
	size_t i;
	size_t a;

	for (i = 0; i < p->item_count; ++i)
	{
		heif_item_associations* slot = (heif_item_associations*)plan_push(context, (void**)&items->p, &items->len,
		                                                                  &items->cap, sizeof *items->p);
		if (slot == NULL)
		{
			return false;
		}

		memset(slot, 0, sizeof *slot);
		slot->item = p->items[i].item;

		for (a = 0; a < p->items[i].count; ++a)
		{
			heif_association* copy = (heif_association*)plan_push(context, (void**)&slot->list, &slot->count,
			                                                      &slot->cap, sizeof *slot->list);
			if (copy == NULL)
			{
				return false;
			}
			*copy = p->items[i].list[a];
		}
	}

	return true;
}

/* The index of a property box of type with value, which is one the file holds or else one added: its index, counted
   from one. */
static bool property_index(lf_plan_context* context, const lf_heif_layout* l, const heif_item_properties* p,
                           heif_view_list* added, uint32_t type, uint8_t value, uint32_t* out)
{
	const lf_byte_list box = make_box(context->scratch, type, lf_view_u8_make(&value, 1), false);
	const dd_view_u8 bytes = lf_byte_list_view(&box);
	size_t i;
	size_t found;

	for (i = 0; i < p->box_count; ++i)
	{
		const heif_property_box* b = &p->boxes[i];
		if (b->type == type && b->size == b->header + 1u && l->meta_payload.p[b->at + b->header] == value)
		{
			*out = (uint32_t)(i + 1);
			return true;
		}
	}

	if (lf_plan_refused(context))
	{
		return false;
	}

	for (found = 0; found < added->len; ++found)
	{
		if (added->p[found].len == bytes.len && memcmp(added->p[found].p, bytes.p, bytes.len) == 0)
		{
			break;
		}
	}

	if (found == added->len)
	{
		dd_view_u8* slot = (dd_view_u8*)plan_push(context, (void**)&added->p, &added->len, &added->cap,
		                                          sizeof *added->p);
		if (slot == NULL)
		{
			return false;
		}
		*slot = bytes;
	}

	*out = (uint32_t)(p->box_count + found + 1);
	return true;
}

static bool plan_turn(lf_plan_context* context, const lf_heif_layout* l, const heif_item_properties* p,
                      int32_t orientation, heif_turn_plan* out)
{
	const int32_t clamped = orientation < 1 ? 1 : (orientation > 8 ? 8 : orientation);
	const heif_turn by = heif_turns[clamped - 1];
	heif_index_list turned = {NULL, 0, 0};
	heif_wanted_list wanted = {NULL, 0, 0};
	heif_chosen_list values = {NULL, 0, 0};
	bool in_place = true;
	size_t i;
	size_t r;

	memset(out, 0, sizeof *out);
	out->orientation = 1;

	/* The primary image is always turned: the references below add the items that show it too. */
	if (!index_push(context, &turned, l->primary))
	{
		return false;
	}

	for (r = 0; r < l->reference_count; ++r)
	{
		const lf_heif_reference* ref = &l->references[r];
		const lf_heif_item_entry* from;

		if ((ref->type == LF_HEIF_REF_THMB || ref->type == LF_HEIF_REF_AUXL) &&
		    contains_id(ref->to, ref->to_count, l->primary) && !contains_id(turned.p, turned.len, ref->from))
		{
			if (!index_push(context, &turned, ref->from))
			{
				return false;
			}
		}

		/* A tone map item's inputs are the base image, the primary, then its gain map. */
		from = lf_heif_item_of(l, ref->from);
		if (ref->type == LF_HEIF_REF_DIMG && from != NULL && from->type == LF_HEIF_ITEM_TMAP && ref->to_count == 2 &&
		    ref->to[0] == l->primary && !contains_id(turned.p, turned.len, ref->to[1]))
		{
			if (!index_push(context, &turned, ref->to[1]))
			{
				return false;
			}
		}
	}

	for (i = 0; i < turned.len; ++i)
	{
		const uint32_t item = turned.p[i];
		heif_index_list transforms = {NULL, 0, 0};
		heif_turn now = heif_turns[0];
		heif_wanted* w;
		size_t t;

		if (!transforms_of(context, p, item, &transforms))
		{
			return false;
		}
		for (t = 0; t < transforms.len; ++t)
		{
			const uint32_t index = transforms.p[t];
			now = turn_then(now, property_turn(p->boxes[index - 1].type, heif_property_value(l, p, index)));
		}

		w = (heif_wanted*)plan_push(context, (void**)&wanted.p, &wanted.len, &wanted.cap, sizeof *wanted.p);
		if (w == NULL)
		{
			return false;
		}
		w->item = item;
		w->turn = turn_then(now, by);

		if (item == l->primary)
		{
			out->orientation = (int32_t)turn_orientation(w->turn);
		}
	}

	/* In place: each turned item keeps the rotations and mirrors it has, with values that make its turn - fewest
	   changed first - agreeing with every other turned item that shares one, and changing none an item left alone
	   shares. */
	for (i = 0; i < wanted.len && in_place; ++i)
	{
		heif_index_list own = {NULL, 0, 0};
		uint8_t best[4] = {0, 0, 0, 0};
		bool has_best = false;
		uint32_t best_changes = 0;
		size_t choice;
		size_t choices;
		size_t k;

		if (!transforms_of(context, p, wanted.p[i].item, &own))
		{
			return false;
		}
		if (own.len > 4)
		{
			in_place = false;
			break;
		}

		choices = (size_t)1 << (2 * own.len);
		for (choice = 0; choice < choices; ++choice)
		{
			heif_turn t = heif_turns[0];
			uint8_t chosen[4] = {0, 0, 0, 0};
			uint32_t changes = 0;
			bool possible = true;

			for (k = 0; k < own.len && possible; ++k)
			{
				const uint32_t index = own.p[k];
				const uint32_t type = p->boxes[index - 1].type;
				const uint8_t v = (uint8_t)((choice >> (2 * k)) & 3u);
				const uint8_t mask = type == LF_HEIF_PROP_IROT ? 3u : 1u;
				const uint8_t old = heif_property_value(l, p, index);
				const uint8_t value = (uint8_t)((old & ~mask) | v);
				const heif_chosen* known = find_value(&values, index);

				possible = v <= mask && (known == NULL || known->value == value);
				chosen[k] = value;
				t = turn_then(t, property_turn(type, value));
				if (value != old)
				{
					++changes;
				}
			}

			if (possible && turn_equal(t, wanted.p[i].turn) && (!has_best || changes < best_changes))
			{
				memcpy(best, chosen, sizeof best);
				has_best = true;
				best_changes = changes;
			}
		}

		if (!has_best)
		{
			in_place = false;
			break;
		}

		for (k = 0; k < own.len; ++k)
		{
			if (!set_value(context, &values, own.p[k], best[k]))
			{
				return false;
			}
		}
	}

	for (i = 0; i < p->item_count && in_place; ++i)
	{
		const heif_item_associations* e = &p->items[i];
		size_t a;

		if (contains_id(turned.p, turned.len, e->item))
		{
			continue;
		}

		for (a = 0; a < e->count; ++a)
		{
			const heif_chosen* known = find_value(&values, e->list[a].index);
			if (known != NULL && known->value != heif_property_value(l, p, e->list[a].index))
			{
				in_place = false;
			}
		}
	}

	if (!planning(context))
	{
		return false;
	}

	{
		const dd_view_u8 iprp_bytes = lf_view_u8_sub(l->meta_payload, p->iprp.at, p->iprp.size);

		if (in_place)
		{
			size_t v;

			out->in_place = true;
			lf_byte_list_put(context->scratch, &out->iprp, iprp_bytes);

			/* The patches are made in the order of their property boxes, as the values were chosen. */
			for (i = 1; i < values.len; ++i)
			{
				const heif_chosen key = values.p[i];
				size_t at = i;

				while (at > 0 && values.p[at - 1].index > key.index)
				{
					values.p[at] = values.p[at - 1];
					--at;
				}
				values.p[at] = key;
			}

			for (v = 0; v < values.len; ++v)
			{
				const heif_property_box* b = &p->boxes[values.p[v].index - 1];
				const size_t at = b->at + b->header;
				heif_patch* patch;

				if (values.p[v].value == l->meta_payload.p[at])
				{
					continue;
				}

				patch = (heif_patch*)plan_push(context, (void**)&out->patches, &out->patch_count, &out->patch_cap,
				                               sizeof *out->patches);
				if (patch == NULL)
				{
					return false;
				}
				patch->at = at;
				patch->value = values.p[v].value;
				out->iprp.p[at - p->iprp.at] = values.p[v].value;
			}

			return planning(context);
		}
	}

	/* Written again: each turned item's rotations and mirrors replaced, after its other properties, by those libheif
	   writes for its turn - a rotation, then a mirror - shared with a box ipco holds where one has the value, and added
	   where none has. */
	{
		static const int8_t canonical_angle[8] = {-1, -1, 2, -1, 3, 3, 3, 1};
		static const int8_t canonical_axis[8] = {-1, 1, -1, 0, 1, -1, 0, -1};
		heif_view_list added = {NULL, 0, 0};
		heif_entry_list items = {NULL, 0, 0};
		lf_byte_list ipco = {NULL, 0, 0};
		lf_byte_list ipma = {NULL, 0, 0};
		lf_byte_list children = {NULL, 0, 0};
		bool wide;
		size_t pos;

		if (!copy_items(context, p, &items))
		{
			return false;
		}

		for (i = 0; i < wanted.len; ++i)
		{
			const uint32_t want_item = wanted.p[i].item;
			size_t entry = items.len;
			size_t lo = 0;
			size_t hi;
			size_t k;
			size_t kept = 0;
			uint32_t canonical;

			for (k = 0; k < items.len; ++k)
			{
				if (items.p[k].item == want_item)
				{
					entry = k;
					break;
				}
			}

			if (entry == items.len)
			{
				/* The entry an item without one gets: where it sorts among them. */
				hi = items.len;
				while (lo < hi)
				{
					const size_t mid = lo + (hi - lo) / 2;
					if (want_item < items.p[mid].item)
					{
						hi = mid;
					}
					else
					{
						lo = mid + 1;
					}
				}

				entry = lo;
				{
					heif_item_associations* slot = (heif_item_associations*)plan_push(context, (void**)&items.p,
					                                                                  &items.len, &items.cap,
					                                                                  sizeof *items.p);
					if (slot == NULL)
					{
						return false;
					}
					memmove(items.p + entry + 1, items.p + entry, (items.len - 1 - entry) * sizeof *items.p);
					memset(&items.p[entry], 0, sizeof items.p[entry]);
					items.p[entry].item = want_item;
				}
			}

			for (k = 0; k < items.p[entry].count; ++k)
			{
				const heif_association a = items.p[entry].list[k];
				const uint32_t type = a.index == 0 ? 0 : p->boxes[a.index - 1].type;
				if (type == LF_HEIF_PROP_IROT || type == LF_HEIF_PROP_IMIR)
				{
					continue;
				}
				items.p[entry].list[kept++] = a;
			}
			items.p[entry].count = kept;

			canonical = turn_orientation(wanted.p[i].turn) - 1;
			if (canonical_angle[canonical] >= 0)
			{
				uint32_t index;
				heif_association* a;
				if (!property_index(context, l, p, &added, LF_HEIF_PROP_IROT, (uint8_t)canonical_angle[canonical],
				                    &index))
				{
					return false;
				}
				a = (heif_association*)plan_push(context, (void**)&items.p[entry].list, &items.p[entry].count,
				                                 &items.p[entry].cap, sizeof *a);
				if (a == NULL)
				{
					return false;
				}
				a->index = index;
				a->essential = true;
			}

			if (canonical_axis[canonical] >= 0)
			{
				uint32_t index;
				heif_association* a;
				if (!property_index(context, l, p, &added, LF_HEIF_PROP_IMIR, (uint8_t)canonical_axis[canonical],
				                    &index))
				{
					return false;
				}
				a = (heif_association*)plan_push(context, (void**)&items.p[entry].list, &items.p[entry].count,
				                                 &items.p[entry].cap, sizeof *a);
				if (a == NULL)
				{
					return false;
				}
				a->index = index;
				a->essential = true;
			}
		}

		lf_byte_list_put(context->scratch, &ipco,
		                 lf_view_u8_sub(l->meta_payload, p->ipco.at + p->ipco.header, p->ipco.size - p->ipco.header));
		for (i = 0; i < added.len; ++i)
		{
			lf_byte_list_put(context->scratch, &ipco, added.p[i]);
		}
		if (!planning(context))
		{
			return false;
		}

		wide = (p->ipma_flags & 1u) != 0 || p->box_count + added.len > 0x7f;
		if (p->box_count + added.len > 0x7fff)
		{
			lf_plan_fail(context->plan, DD_MALFORMED, "the HEIF has too many item properties");
			return false;
		}

		append_full_box_header(context->scratch, &ipma, p->ipma_version, p->ipma_flags | (wide ? 1u : 0u));
		lf_byte_list_put_be32(context->scratch, &ipma, (uint32_t)items.len);

		for (i = 0; i < items.len; ++i)
		{
			const heif_item_associations* e = &items.p[i];
			size_t a;

			if (e->count > 0xff)
			{
				lf_plan_fail(context->plan, DD_MALFORMED, "a HEIF item has too many properties");
				return false;
			}

			if (p->ipma_version < 1)
			{
				lf_byte_list_put_be16(context->scratch, &ipma, (uint16_t)e->item);
			}
			else
			{
				lf_byte_list_put_be32(context->scratch, &ipma, e->item);
			}
			lf_byte_list_put_u8(context->scratch, &ipma, (uint8_t)e->count);

			for (a = 0; a < e->count; ++a)
			{
				const heif_association* assoc = &e->list[a];
				if (wide)
				{
					lf_byte_list_put_be16(context->scratch, &ipma,
					                      (uint16_t)((assoc->essential ? 0x8000u : 0u) | assoc->index));
				}
				else
				{
					lf_byte_list_put_u8(context->scratch, &ipma,
					                    (uint8_t)((assoc->essential ? 0x80u : 0u) | assoc->index));
				}
			}
		}

		for (pos = p->iprp.at + p->iprp.header; pos < p->iprp.at + p->iprp.size;)
		{
			heif_property_box box;
			lf_byte_list written = {NULL, 0, 0};

			if (!payload_box(context, l, pos, p->iprp.at + p->iprp.size, &box))
			{
				return false;
			}

			if (box.at == p->ipco.at)
			{
				written = make_box(context->scratch, LF_HEIF_BOX_IPCO, lf_byte_list_view(&ipco), box.header == 16);
			}
			else if (box.at == p->ipma.at)
			{
				written = make_box(context->scratch, LF_HEIF_BOX_IPMA, lf_byte_list_view(&ipma), box.header == 16);
			}
			else
			{
				lf_byte_list_put(context->scratch, &written, lf_view_u8_sub(l->meta_payload, box.at, box.size));
			}

			lf_byte_list_put(context->scratch, &children, lf_byte_list_view(&written));
			pos += box.size;
		}

		out->iprp = make_box(context->scratch, LF_HEIF_BOX_IPRP, lf_byte_list_view(&children), p->iprp.header == 16);
	}

	return planning(context);
}

typedef struct heif_span_edit
{
	uint64_t offset;
	uint64_t length;
	uint64_t new_length;
} heif_span_edit;

typedef struct heif_replaced
{
	uint32_t id;
	uint64_t offset;
	uint64_t length;
	dd_view_u8 data;
} heif_replaced;

typedef struct heif_placed
{
	/* Zero for the packet item the file gains, until it has an id. */
	uint32_t id;
	/* Where its data starts in what is placed. */
	uint64_t offset;
	dd_view_u8 data;
} heif_placed;

typedef struct heif_child
{
	size_t index;
	dd_view_u8 bytes;
} heif_child;

/* New data for an item: one the file holds, or the packet item it gains, which has no id yet. */
typedef struct heif_item_change
{
	bool has_id;
	uint32_t id;
	dd_view_u8 data;
} heif_item_change;

typedef struct heif_rewrite
{
	lf_plan_context* context;
	const lf_heif_layout* l;
	heif_replaced* replaced;
	size_t replaced_count;
	size_t replaced_cap;
	heif_placed* placed;
	size_t placed_count;
	size_t placed_cap;
	heif_span_edit* edits;
	size_t edit_count;
	size_t edit_cap;
	lf_heif_location_format format;
	uint32_t new_id;
	heif_child* children;
	size_t child_count;
	size_t child_cap;
	heif_view_list appended;
} heif_rewrite;

/* Where a position of the source lies in the result: after every edit that ends at or before it, and after what is
   inserted where it is. Lengths only add up to a position, so the sum is taken modulo 2^64. */
static uint64_t moved(const heif_span_edit* edits, size_t count, uint64_t at)
{
	uint64_t result = at;
	size_t i;

	for (i = 0; i < count; ++i)
	{
		const heif_span_edit* e = &edits[i];
		if (e->length == 0 ? e->offset <= at : e->offset + e->length <= at)
		{
			result = result + e->new_length - e->length;
		}
	}

	return result;
}

/* The bytes of the meta box's payload that lie from one file position to another. */
static dd_view_u8 meta_bytes(const lf_heif_layout* l, uint64_t from, uint64_t to)
{
	const uint64_t payload_at = l->meta.offset + l->meta.header;
	return lf_view_u8_sub(l->meta_payload, (size_t)(from - payload_at), (size_t)(to - from));
}

static bool extent_start(const lf_heif_layout* l, const lf_heif_location* loc, const lf_heif_extent* extent,
                         uint64_t* out)
{
	const uint64_t max = UINT64_MAX;
	uint64_t origin = 0;

	if (loc->data_reference != 0 || loc->method > 1 || (loc->method == 1 && !l->has_idat_data))
	{
		return false;
	}
	if (loc->method == 1)
	{
		origin = l->idat_data;
	}
	if (loc->base > max - origin || extent->offset > max - origin - loc->base)
	{
		return false;
	}

	*out = origin + loc->base + extent->offset;
	return true;
}

/* Where an item's data lies in the file when it lies there in one piece. */
static bool single_place(const lf_heif_layout* l, const lf_heif_location* loc, uint64_t* out)
{
	if (loc == NULL || loc->extent_count != 1 || loc->extents[0].length == 0)
	{
		return false;
	}
	return extent_start(l, loc, &loc->extents[0], out);
}

/* Whether another item's data in the file shares a byte of the range, so rewriting it would change that item. */
static bool shares_data(const lf_heif_layout* l, uint32_t id, uint64_t at, uint64_t length)
{
	size_t i;
	size_t e;

	for (i = 0; i < l->location_count; ++i)
	{
		const lf_heif_location* other = &l->locations[i];

		if (other->item == id)
		{
			continue;
		}

		for (e = 0; e < other->extent_count; ++e)
		{
			uint64_t start;

			if (!extent_start(l, other, &other->extents[e], &start))
			{
				continue;
			}
			if (start >= at ? start - at < length : at - start < other->extents[e].length)
			{
				return true;
			}
		}
	}

	return false;
}

/* Every item that keeps its length, in one piece that no other item shares, is patched where it lies; false, and
   nothing planned, when one does not. */
static bool patch_in_place(lf_plan_context* context, const lf_heif_layout* l, const heif_item_change* changes,
                           size_t count)
{
	uint64_t* places = (uint64_t*)dd_arena_alloc(context->scratch, count * sizeof *places, _Alignof(uint64_t));
	size_t i;

	if (places == NULL)
	{
		return false;
	}

	for (i = 0; i < count; ++i)
	{
		const lf_heif_location* loc = changes[i].has_id ? lf_heif_location_of(l, changes[i].id) : NULL;
		uint64_t at;

		if (!single_place(l, loc, &at) || loc->extents[0].length != changes[i].data.len)
		{
			return false;
		}
		if (shares_data(l, changes[i].id, at, changes[i].data.len))
		{
			return false;
		}
		places[i] = at;
	}

	for (i = 0; i < count; ++i)
	{
		lf_plan_push_changed(context->file, context->plan, places[i], changes[i].data, 0);
	}
	return true;
}

static bool rw_push_edit(heif_rewrite* rw, uint64_t offset, uint64_t length, uint64_t new_length)
{
	heif_span_edit* e = (heif_span_edit*)plan_push(rw->context, (void**)&rw->edits, &rw->edit_count, &rw->edit_cap,
	                                               sizeof *rw->edits);
	if (e == NULL)
	{
		return false;
	}
	e->offset = offset;
	e->length = length;
	e->new_length = new_length;
	return true;
}

static bool rw_push_replaced(heif_rewrite* rw, uint32_t id, uint64_t offset, uint64_t length, dd_view_u8 data)
{
	heif_replaced* r = (heif_replaced*)plan_push(rw->context, (void**)&rw->replaced, &rw->replaced_count,
	                                             &rw->replaced_cap, sizeof *rw->replaced);
	if (r == NULL)
	{
		return false;
	}
	r->id = id;
	r->offset = offset;
	r->length = length;
	r->data = data;
	return true;
}

static bool rw_push_placed(heif_rewrite* rw, uint32_t id, dd_view_u8 data)
{
	heif_placed* p = (heif_placed*)plan_push(rw->context, (void**)&rw->placed, &rw->placed_count, &rw->placed_cap,
	                                         sizeof *rw->placed);
	if (p == NULL)
	{
		return false;
	}
	p->id = id;
	p->offset = 0;
	p->data = data;
	return true;
}

static bool rw_push_child(heif_rewrite* rw, size_t index, dd_view_u8 bytes)
{
	heif_child* c = (heif_child*)plan_push(rw->context, (void**)&rw->children, &rw->child_count, &rw->child_cap,
	                                       sizeof *rw->children);
	if (c == NULL)
	{
		return false;
	}
	c->index = index;
	c->bytes = bytes;
	return true;
}

static bool rw_push_appended(heif_rewrite* rw, dd_view_u8 bytes)
{
	dd_view_u8* slot = (dd_view_u8*)plan_push(rw->context, (void**)&rw->appended.p, &rw->appended.len,
	                                          &rw->appended.cap, sizeof *rw->appended.p);
	if (slot == NULL)
	{
		return false;
	}
	*slot = bytes;
	return true;
}

static uint64_t rw_total_placed(const heif_rewrite* rw)
{
	uint64_t total = 0;
	size_t i;

	for (i = 0; i < rw->placed_count; ++i)
	{
		total += rw->placed[i].data.len;
	}
	return total;
}

static bool refuse_what_cannot_move(heif_rewrite* rw)
{
	const lf_heif_layout* l = rw->l;
	const uint32_t sizes[4] = {l->locations_format.offset_size, l->locations_format.length_size,
	                           l->locations_format.base_size, l->locations_format.index_size};
	bool has_movie_box = false;
	size_t i;
	size_t k;

	if (l->cut)
	{
		lf_plan_fail(rw->context->plan, DD_MALFORMED, "the HEIF file is cut short");
		return false;
	}

	for (i = 0; i < l->box_count; ++i)
	{
		const lf_heif_box_place* b = &l->boxes[i];

		for (k = 0; k < sizeof heif_fragment_boxes / sizeof heif_fragment_boxes[0]; ++k)
		{
			if (b->type == heif_fragment_boxes[k])
			{
				lf_plan_fail(rw->context->plan, DD_MALFORMED,
				             "the HEIF holds a fragmented image sequence, whose media an update does not move");
				return false;
			}
		}

		if (b->type == LF_HEIF_BOX_MOOV)
		{
			has_movie_box = true;
		}
	}

	if (l->movie && !has_movie_box)
	{
		lf_plan_fail(rw->context->plan, DD_MALFORMED, "the HEIF's movie box lies where an update does not read it");
		return false;
	}

	for (i = 0; i < l->box_count; ++i)
	{
		if (l->boxes[i].size < l->boxes[i].header)
		{
			lf_plan_fail(rw->context->plan, DD_MALFORMED, "a HEIF top-level box is smaller than its header");
			return false;
		}
	}

	for (k = 0; k < 4; ++k)
	{
		if (sizes[k] != 0 && sizes[k] != 4 && sizes[k] != 8)
		{
			lf_plan_fail(rw->context->plan, DD_MALFORMED,
			             "the HEIF item locations have a field width libfiles does not write");
			return false;
		}
	}

	if (!l->has_iloc_child)
	{
		lf_plan_fail(rw->context->plan, DD_MALFORMED, "the HEIF file has no item locations");
		return false;
	}

	return true;
}

/* The bytes of the item's data when it can be replaced where it lies: one piece of this file, inside an mdat's payload,
   that no other item's data shares. */
static bool replaceable(const heif_rewrite* rw, const heif_item_change* c, uint64_t* offset, uint64_t* length)
{
	const lf_heif_layout* l = rw->l;
	const lf_heif_location* loc;
	uint64_t at;
	uint64_t len;
	uint64_t end;
	bool in_mdat = false;
	size_t i;

	if (!c->has_id)
	{
		return false;
	}

	loc = lf_heif_location_of(l, c->id);
	if (loc == NULL || loc->method != 0 || loc->data_reference != 0)
	{
		return false;
	}
	if (!single_place(l, loc, &at))
	{
		return false;
	}

	len = loc->extents[0].length;
	end = at + len;
	if (end < at)
	{
		return false;
	}

	for (i = 0; i < l->box_count && !in_mdat; ++i)
	{
		const lf_heif_box_place* b = &l->boxes[i];
		in_mdat = b->type == LF_HEIF_BOX_MDAT && b->offset + b->header <= at && end <= lf_heif_box_end(b);
	}

	if (!in_mdat || shares_data(l, c->id, at, len))
	{
		return false;
	}

	*offset = at;
	*length = len;
	return true;
}

/* Wide enough fields for every position the result can hold. The meta box can at most double, with room for the entries
   the update adds. */
static void choose_widths(heif_rewrite* rw, const heif_item_change* changes, size_t count)
{
	uint64_t growth = rw->l->meta.size + 65536;
	uint64_t longest = 0;
	size_t i;

	for (i = 0; i < count; ++i)
	{
		growth += changes[i].data.len;
		if (changes[i].data.len > longest)
		{
			longest = changes[i].data.len;
		}
	}

	if (rw->placed_count != 0 && rw->format.offset_size == 0 && rw->format.base_size == 0)
	{
		rw->format.offset_size = 4;
	}
	if (rw->format.length_size == 0 && (rw->placed_count != 0 || rw->replaced_count != 0))
	{
		rw->format.length_size = 4;
	}

	if (rw->l->file_size + growth > LF_HEIF_MAX_U32)
	{
		if (rw->format.offset_size == 4)
		{
			rw->format.offset_size = 8;
		}
		if (rw->format.base_size == 4)
		{
			rw->format.base_size = 8;
		}
	}

	if (longest > LF_HEIF_MAX_U32 && rw->format.length_size == 4)
	{
		rw->format.length_size = 8;
	}
}

/* The next id after every one the file gives, in the widths the item boxes hold it in. */
static bool choose_new_id(heif_rewrite* rw)
{
	const lf_heif_layout* l = rw->l;
	const bool narrow = rw->format.version < 2 || (l->has_iref_child && l->iref_version == 0);
	size_t i;

	rw->new_id = l->largest_id + 1;
	if (rw->new_id == 0 || (narrow && rw->new_id > LF_HEIF_MAX_U16))
	{
		lf_plan_fail(rw->context->plan, DD_MALFORMED, "the HEIF has no item id left for its packet");
		return false;
	}

	if (l->has_iref_child && l->iref_version == 0 && l->primary > LF_HEIF_MAX_U16)
	{
		lf_plan_fail(rw->context->plan, DD_MALFORMED, "the HEIF's references cannot name its primary image");
		return false;
	}

	for (i = 0; i < rw->placed_count; ++i)
	{
		if (rw->placed[i].id == 0)
		{
			rw->placed[i].id = rw->new_id;
		}
	}

	return true;
}

static bool rewrite_init(lf_plan_context* context, heif_rewrite* rw, const lf_heif_layout* l,
                         const heif_item_change* changes, size_t count)
{
	size_t i;

	memset(rw, 0, sizeof *rw);
	rw->context = context;
	rw->l = l;

	if (!refuse_what_cannot_move(rw))
	{
		return false;
	}

	for (i = 0; i < count; ++i)
	{
		uint64_t offset;
		uint64_t length;

		if (replaceable(rw, &changes[i], &offset, &length))
		{
			if (!rw_push_replaced(rw, changes[i].id, offset, length, changes[i].data))
			{
				return false;
			}
		}
		else if (!rw_push_placed(rw, changes[i].has_id ? changes[i].id : 0, changes[i].data))
		{
			return false;
		}
	}

	rw->format = l->locations_format;
	choose_widths(rw, changes, count);

	for (i = 0; i < rw->placed_count; ++i)
	{
		if (rw->placed[i].id == 0)
		{
			if (!choose_new_id(rw))
			{
				return false;
			}
			break;
		}
	}

	return planning(context);
}

/* No other item's data may lie in what is rewritten - the meta box, the data replaced, an mdat's size - or across where
   the placed data goes in. */
static bool refuse_overlaps(heif_rewrite* rw, uint64_t insert_at, bool nothing_inserted)
{
	const lf_heif_layout* l = rw->l;
	const uint64_t meta_end = lf_heif_box_end(&l->meta);
	size_t i;
	size_t e;
	size_t k;

	for (i = 0; i < l->location_count; ++i)
	{
		const lf_heif_location* loc = &l->locations[i];
		bool skip = false;

		if (loc->method != 0 || loc->data_reference != 0)
		{
			continue;
		}

		for (k = 0; k < rw->replaced_count; ++k)
		{
			if (rw->replaced[k].id == loc->item)
			{
				skip = true;
			}
		}

		for (k = 0; k < rw->placed_count; ++k)
		{
			if (rw->placed[k].id == loc->item)
			{
				skip = true;
			}
		}

		if (skip)
		{
			continue;
		}

		for (e = 0; e < loc->extent_count; ++e)
		{
			const uint64_t start = loc->base + loc->extents[e].offset;
			const uint64_t end = start + (loc->extents[e].length > 1 ? loc->extents[e].length : 1);
			bool overlaps = false;
			size_t b;

			if (start < loc->base || end < start)
			{
				lf_plan_fail(rw->context->plan, DD_MALFORMED, "a HEIF item lies past the end of what a file can hold");
				return false;
			}

			overlaps = start < meta_end && l->meta.offset < end;
			for (b = 0; b < l->box_count; ++b)
			{
				const lf_heif_box_place* box = &l->boxes[b];
				if (box->type == LF_HEIF_BOX_MDAT && start < box->offset + box->header && box->offset < end)
				{
					overlaps = true;
				}
			}

			if (overlaps)
			{
				lf_plan_fail(rw->context->plan, DD_MALFORMED, "a HEIF item's data lies in a box the update rewrites");
				return false;
			}

			for (k = 0; k < rw->replaced_count; ++k)
			{
				if (start < rw->replaced[k].offset + rw->replaced[k].length && rw->replaced[k].offset < end)
				{
					lf_plan_fail(rw->context->plan, DD_MALFORMED,
					             "a HEIF item's data lies in data the update replaces");
					return false;
				}
			}

			if (!nothing_inserted && start < insert_at && insert_at < start + loc->extents[e].length)
			{
				lf_plan_fail(rw->context->plan, DD_MALFORMED,
				             "a HEIF item's data lies across where the update puts its own");
				return false;
			}
		}
	}

	return planning(rw->context);
}

/* An item location moved with the bytes it locates: as offsets from no base where extents have offsets, else as its
   base. The extents are copies in scratch. */
static bool rebased(const heif_rewrite* rw, const lf_heif_location* loc, lf_heif_location* out)
{
	size_t k;

	*out = *loc;
	if (loc->extent_count != 0)
	{
		out->extents = (lf_heif_extent*)dd_arena_alloc(rw->context->scratch, loc->extent_count * sizeof *out->extents,
		                                               _Alignof(uint64_t));
		if (out->extents == NULL)
		{
			lf_plan_fail(rw->context->plan, lf_arena_status(rw->context->scratch), "out of memory");
			return false;
		}
		memcpy(out->extents, loc->extents, loc->extent_count * sizeof *out->extents);
	}

	if (rw->format.offset_size != 0)
	{
		out->base = 0;
		for (k = 0; k < loc->extent_count; ++k)
		{
			out->extents[k].offset = moved(rw->edits, rw->edit_count, loc->base + loc->extents[k].offset);
		}
	}
	else
	{
		out->base = moved(rw->edits, rw->edit_count, loc->base);
	}

	return true;
}

/* A location of one extent, which the caller holds, that places an item's data at at. */
static void placed_at(const heif_rewrite* rw, uint32_t id, uint64_t at, uint64_t length, lf_heif_location* out,
                      lf_heif_extent* extent)
{
	memset(out, 0, sizeof *out);
	memset(extent, 0, sizeof *extent);

	out->item = id;
	extent->length = length;
	if (rw->format.offset_size != 0)
	{
		extent->offset = at;
	}
	else
	{
		out->base = at;
	}

	out->extents = extent;
	out->extent_count = 1;
}

static bool find_placed(const heif_rewrite* rw, uint32_t id, size_t* index)
{
	size_t i;

	for (i = 0; i < rw->placed_count; ++i)
	{
		if (rw->placed[i].id == id)
		{
			*index = i;
			return true;
		}
	}

	return false;
}

static bool find_replaced(const heif_rewrite* rw, uint32_t id, size_t* index)
{
	size_t i;

	for (i = 0; i < rw->replaced_count; ++i)
	{
		if (rw->replaced[i].id == id)
		{
			*index = i;
			return true;
		}
	}

	return false;
}

static bool append_location(const heif_rewrite* rw, lf_byte_list* out, const lf_heif_location* loc)
{
	const lf_heif_location_format* f = &rw->format;
	dd_arena* arena = rw->context->scratch;
	bool writable = fits(loc->base, f->base_size);
	size_t k;

	for (k = 0; k < loc->extent_count; ++k)
	{
		const lf_heif_extent* e = &loc->extents[k];
		writable = writable && fits(e->offset, f->offset_size) && fits(e->length, f->length_size) &&
		           fits(e->index, f->version >= 1 ? f->index_size : 0);
	}

	if (!writable)
	{
		lf_plan_fail(rw->context->plan, DD_MALFORMED, "the HEIF item locations cannot hold where the update puts data");
		return false;
	}

	if (f->version < 2)
	{
		lf_byte_list_put_be16(arena, out, (uint16_t)loc->item);
	}
	else
	{
		lf_byte_list_put_be32(arena, out, loc->item);
	}
	if (f->version >= 1)
	{
		lf_byte_list_put_be16(arena, out, loc->method);
	}
	lf_byte_list_put_be16(arena, out, loc->data_reference);
	append_sized(arena, out, loc->base, f->base_size);
	lf_byte_list_put_be16(arena, out, (uint16_t)loc->extent_count);

	for (k = 0; k < loc->extent_count; ++k)
	{
		const lf_heif_extent* e = &loc->extents[k];
		if (f->version >= 1)
		{
			append_sized(arena, out, e->index, f->index_size);
		}
		append_sized(arena, out, e->offset, f->offset_size);
		append_sized(arena, out, e->length, f->length_size);
	}

	return !lf_plan_refused(rw->context);
}

static bool build_iloc(const heif_rewrite* rw, uint64_t placed_at_start, lf_byte_list* out)
{
	const lf_heif_layout* l = rw->l;
	dd_arena* arena = rw->context->scratch;
	const lf_heif_box_place* child = &l->children[l->iloc_child];
	const dd_view_u8 head = meta_bytes(l, child->offset + child->header, child->offset + child->header + 4);
	lf_byte_list payload = {NULL, 0, 0};
	size_t added = 0;
	uint64_t count;
	size_t i;

	append_full_box_header(arena, &payload, rw->format.version, lf_load_be32(head.p) & 0xffffffu);
	lf_byte_list_put_u8(arena, &payload, (uint8_t)(rw->format.offset_size << 4 | rw->format.length_size));
	lf_byte_list_put_u8(arena, &payload,
	                    (uint8_t)(rw->format.base_size << 4 | (rw->format.version >= 1 ? rw->format.index_size : 0)));

	for (i = 0; i < rw->placed_count; ++i)
	{
		if (lf_heif_location_of(l, rw->placed[i].id) == NULL)
		{
			++added;
		}
	}

	count = l->location_count + added;
	if (rw->format.version < 2 && count > LF_HEIF_MAX_U16)
	{
		lf_plan_fail(rw->context->plan, DD_MALFORMED, "the HEIF has too many items to locate");
		return false;
	}

	if (rw->format.version < 2)
	{
		lf_byte_list_put_be16(arena, &payload, (uint16_t)count);
	}
	else
	{
		lf_byte_list_put_be32(arena, &payload, (uint32_t)count);
	}

	for (i = 0; i < l->location_count; ++i)
	{
		const lf_heif_location* loc = &l->locations[i];
		size_t index;

		if (find_placed(rw, loc->item, &index))
		{
			lf_heif_location at_place;
			lf_heif_extent extent;

			placed_at(rw, loc->item, placed_at_start + rw->placed[index].offset, rw->placed[index].data.len, &at_place,
			          &extent);
			if (!append_location(rw, &payload, &at_place))
			{
				return false;
			}
		}
		else if (find_replaced(rw, loc->item, &index))
		{
			lf_heif_location moved_loc;

			if (!rebased(rw, loc, &moved_loc))
			{
				return false;
			}
			moved_loc.extents[0].length = rw->replaced[index].data.len;
			if (!append_location(rw, &payload, &moved_loc))
			{
				return false;
			}
		}
		else if (loc->method == 0 && loc->data_reference == 0)
		{
			lf_heif_location moved_loc;

			if (!rebased(rw, loc, &moved_loc))
			{
				return false;
			}
			if (!append_location(rw, &payload, &moved_loc))
			{
				return false;
			}
		}
		else
		{
			if (!append_location(rw, &payload, loc))
			{
				return false;
			}
		}
	}

	for (i = 0; i < rw->placed_count; ++i)
	{
		if (lf_heif_location_of(l, rw->placed[i].id) == NULL)
		{
			lf_heif_location at_place;
			lf_heif_extent extent;

			placed_at(rw, rw->placed[i].id, placed_at_start + rw->placed[i].offset, rw->placed[i].data.len, &at_place,
			          &extent);
			if (!append_location(rw, &payload, &at_place))
			{
				return false;
			}
		}
	}

	*out = make_box(arena, LF_HEIF_BOX_ILOC, lf_byte_list_view(&payload), child->header == 16);
	return !lf_plan_refused(rw->context);
}

/* The packet item's entry, as libheif's add_XMP_metadata writes one. */
static lf_byte_list packet_entry(const heif_rewrite* rw)
{
	dd_arena* arena = rw->context->scratch;
	lf_byte_list payload = {NULL, 0, 0};
	const uint8_t version = rw->new_id > LF_HEIF_MAX_U16 ? 3 : 2;

	append_full_box_header(arena, &payload, version, 1);
	if (version == 2)
	{
		lf_byte_list_put_be16(arena, &payload, (uint16_t)rw->new_id);
	}
	else
	{
		lf_byte_list_put_be32(arena, &payload, rw->new_id);
	}
	lf_byte_list_put_be16(arena, &payload, 0);
	lf_byte_list_put_be32(arena, &payload, LF_HEIF_ITEM_MIME);
	lf_byte_list_put_u8(arena, &payload, 0);
	lf_byte_list_put(arena, &payload,
	                 lf_view_u8_make((const uint8_t*)LF_HEIF_XMP_CONTENT_TYPE, sizeof(LF_HEIF_XMP_CONTENT_TYPE) - 1));
	lf_byte_list_put_u8(arena, &payload, 0);
	lf_byte_list_put_u8(arena, &payload, 0);
	return make_box(arena, LF_HEIF_BOX_INFE, lf_byte_list_view(&payload), false);
}

static bool build_iinf(const heif_rewrite* rw, lf_byte_list* out)
{
	const lf_heif_layout* l = rw->l;
	dd_arena* arena = rw->context->scratch;
	const lf_heif_box_place* child = &l->children[l->iinf_child];
	const uint64_t start = child->offset + child->header;
	const dd_view_u8 head = meta_bytes(l, start, start + 4);
	const uint8_t version = head.p[0];
	const size_t count_size = version == 0 ? 2 : 4;
	const dd_view_u8 count_bytes = meta_bytes(l, start + 4, start + 4 + count_size);
	const uint64_t count = version == 0 ? (uint64_t)count_bytes.p[0] << 8 | count_bytes.p[1]
	                                    : lf_load_be32(count_bytes.p);
	lf_byte_list payload = {NULL, 0, 0};
	lf_byte_list entry;

	lf_byte_list_put(arena, &payload, head);
	if (version == 0 && count + 1 > LF_HEIF_MAX_U16)
	{
		payload.p[0] = 1;
	}

	if (payload.p[0] == 0)
	{
		lf_byte_list_put_be16(arena, &payload, (uint16_t)(count + 1));
	}
	else
	{
		lf_byte_list_put_be32(arena, &payload, (uint32_t)(count + 1));
	}

	lf_byte_list_put(arena, &payload, meta_bytes(l, start + 4 + count_size, l->iinf_entries_end));
	entry = packet_entry(rw);
	lf_byte_list_put(arena, &payload, lf_byte_list_view(&entry));

	*out = make_box(arena, LF_HEIF_BOX_IINF, lf_byte_list_view(&payload), child->header == 16);
	return !lf_plan_refused(rw->context);
}

/* The item references with the packet item's 'cdsc' to the primary image after them. */
static lf_byte_list build_iref(const heif_rewrite* rw)
{
	const lf_heif_layout* l = rw->l;
	dd_arena* arena = rw->context->scratch;
	lf_byte_list payload = {NULL, 0, 0};
	uint8_t version = (rw->new_id > LF_HEIF_MAX_U16 || l->primary > LF_HEIF_MAX_U16) ? 1 : 0;
	bool large = false;

	if (l->has_iref_child)
	{
		const lf_heif_box_place* child = &l->children[l->iref_child];
		lf_byte_list_put(arena, &payload, meta_bytes(l, child->offset + child->header, lf_heif_box_end(child)));
		version = l->iref_version;
		large = child->header == 16;
	}
	else
	{
		append_full_box_header(arena, &payload, version, 0);
	}

	lf_byte_list_put_be32(arena, &payload, version == 0 ? 14u : 18u);
	lf_byte_list_put_be32(arena, &payload, LF_HEIF_REF_CDSC);
	if (version == 0)
	{
		lf_byte_list_put_be16(arena, &payload, (uint16_t)rw->new_id);
	}
	else
	{
		lf_byte_list_put_be32(arena, &payload, rw->new_id);
	}
	lf_byte_list_put_be16(arena, &payload, 1);
	if (version == 0)
	{
		lf_byte_list_put_be16(arena, &payload, (uint16_t)l->primary);
	}
	else
	{
		lf_byte_list_put_be32(arena, &payload, l->primary);
	}

	return make_box(arena, LF_HEIF_BOX_IREF, lf_byte_list_view(&payload), large);
}

/* The meta box with its item information, references and locations rebuilt, and every other child kept as it is. */
static bool build_meta(const heif_rewrite* rw, uint64_t insert_at, uint64_t block_header, lf_byte_list* out)
{
	const lf_heif_layout* l = rw->l;
	dd_arena* arena = rw->context->scratch;
	const bool adding = rw->new_id != 0;
	const heif_span_edit* last = &rw->edits[rw->edit_count - 1];
	const uint64_t placed_start = moved(rw->edits, rw->edit_count, insert_at) -
	                              (last->length == 0 ? last->new_length : 0) + block_header;
	lf_byte_list payload = {NULL, 0, 0};
	size_t i;

	lf_byte_list_put(arena, &payload, lf_view_u8_sub(l->meta_payload, 0, 4));

	for (i = 0; i < l->child_count; ++i)
	{
		const lf_heif_box_place* child = &l->children[i];
		const heif_child* replaced = NULL;
		size_t k;

		for (k = 0; k < rw->child_count && replaced == NULL; ++k)
		{
			if (rw->children[k].index == i)
			{
				replaced = &rw->children[k];
			}
		}

		if (l->has_iloc_child && i == l->iloc_child)
		{
			lf_byte_list b = {NULL, 0, 0};
			if (!build_iloc(rw, placed_start, &b))
			{
				return false;
			}
			lf_byte_list_put(arena, &payload, lf_byte_list_view(&b));
		}
		else if (replaced != NULL)
		{
			lf_byte_list_put(arena, &payload, replaced->bytes);
		}
		else if (adding && l->has_iinf_child && i == l->iinf_child)
		{
			lf_byte_list b = {NULL, 0, 0};
			if (!build_iinf(rw, &b))
			{
				return false;
			}
			lf_byte_list_put(arena, &payload, lf_byte_list_view(&b));
			if (!l->has_iref_child)
			{
				const lf_byte_list r = build_iref(rw);
				lf_byte_list_put(arena, &payload, lf_byte_list_view(&r));
			}
		}
		else if (adding && l->has_iref_child && i == l->iref_child)
		{
			const lf_byte_list r = build_iref(rw);
			lf_byte_list_put(arena, &payload, lf_byte_list_view(&r));
		}
		else
		{
			const size_t at = payload.len;

			lf_byte_list_put(arena, &payload, meta_bytes(l, child->offset, lf_heif_box_end(child)));
			if (lf_plan_refused(rw->context))
			{
				return false;
			}

			/* A box that ran to the end of the meta box may not now: it is given its size. */
			if (child->declared == 0)
			{
				uint32_t size;

				if (child->header == 16 || child->size > LF_HEIF_MAX_U32)
				{
					lf_plan_fail(rw->context->plan, DD_MALFORMED, "a HEIF box runs to the end of the meta box");
					return false;
				}

				size = (uint32_t)child->size;
				payload.p[at] = (uint8_t)(size >> 24);
				payload.p[at + 1] = (uint8_t)(size >> 16);
				payload.p[at + 2] = (uint8_t)(size >> 8);
				payload.p[at + 3] = (uint8_t)size;
			}
		}
	}

	for (i = 0; i < rw->appended.len; ++i)
	{
		lf_byte_list_put(arena, &payload, rw->appended.p[i]);
	}

	if (adding && !l->has_iinf_child)
	{
		lf_plan_fail(rw->context->plan, DD_MALFORMED, "the HEIF file has no item information");
		return false;
	}

	*out = make_box(arena, LF_HEIF_BOX_META, lf_byte_list_view(&payload), l->meta.header == 16);
	return !lf_plan_refused(rw->context);
}

/* The size of each mdat whose payload changes length, where it declares one. */
static bool resize_mdats(const heif_rewrite* rw, bool has_first, size_t first)
{
	const lf_heif_layout* l = rw->l;
	lf_plan_builder* plan = rw->context->plan;
	dd_arena* arena = rw->context->scratch;
	size_t i;
	size_t k;

	for (i = 0; i < l->box_count; ++i)
	{
		const lf_heif_box_place* b = &l->boxes[i];
		uint64_t delta = 0;
		uint64_t size;
		lf_byte_list field = {NULL, 0, 0};

		if (b->type != LF_HEIF_BOX_MDAT)
		{
			continue;
		}

		for (k = 0; k < rw->replaced_count; ++k)
		{
			const heif_replaced* rep = &rw->replaced[k];
			if (b->offset + b->header <= rep->offset && rep->offset + rep->length <= lf_heif_box_end(b))
			{
				delta += rep->data.len - rep->length;
			}
		}

		if (has_first && i == first)
		{
			delta += rw_total_placed(rw);
		}
		if (delta == 0 || b->declared == 0)
		{
			continue;
		}

		size = b->declared + delta;

		if (b->header == 16)
		{
			lf_byte_list_put_be64(arena, &field, size);
			lf_plan_add(plan, b->offset + 8, 8, lf_byte_list_view(&field), 0);
		}
		else
		{
			if (size > LF_HEIF_MAX_U32)
			{
				lf_plan_fail(plan, DD_MALFORMED, "a HEIF media data box would outgrow its 32-bit size");
				return false;
			}

			lf_byte_list_put_be32(arena, &field, (uint32_t)size);
			lf_plan_add(plan, b->offset, 4, lf_byte_list_view(&field), 0);
		}
	}

	return !lf_plan_refused(rw->context);
}

/* A chunk offset table - its version and flags, its count, then the offsets - written anew where any offset moves. A
   chunk may not begin in what the update rewrites, nor a four-byte offset pass them. */
static bool move_table(const heif_rewrite* rw, dd_view_u8 movie, uint64_t movie_at, uint64_t from, uint64_t to,
                       bool wide)
{
	const lf_heif_layout* l = rw->l;
	dd_arena* arena = rw->context->scratch;
	const uint64_t width = wide ? 8u : 4u;
	lf_byte_list table = {NULL, 0, 0};
	uint32_t count;
	bool changed = false;
	uint32_t i;

	if (to - from < 8)
	{
		lf_plan_fail(rw->context->plan, DD_MALFORMED, "a HEIF track's chunk offsets are damaged");
		return false;
	}

	count = lf_load_be32(movie.p + from + 4);
	if ((uint64_t)count * width > to - from - 8)
	{
		lf_plan_fail(rw->context->plan, DD_MALFORMED, "a HEIF track's chunk offsets are damaged");
		return false;
	}

	for (i = 0; i < count; ++i)
	{
		const uint8_t* p = movie.p + from + 8 + (uint64_t)i * width;
		const uint64_t offset = wide ? (uint64_t)lf_load_be32(p) << 32 | lf_load_be32(p + 4) : lf_load_be32(p);
		bool rewritten = l->meta.offset <= offset && offset < lf_heif_box_end(&l->meta);
		uint64_t at;
		size_t k;

		for (k = 0; k < rw->replaced_count; ++k)
		{
			if (rw->replaced[k].offset <= offset && offset < rw->replaced[k].offset + rw->replaced[k].length)
			{
				rewritten = true;
			}
		}

		if (rewritten)
		{
			lf_plan_fail(rw->context->plan, DD_MALFORMED, "a HEIF track's media lies in what the update rewrites");
			return false;
		}

		at = moved(rw->edits, rw->edit_count, offset);
		if (!wide && at > LF_HEIF_MAX_U32)
		{
			lf_plan_fail(rw->context->plan, DD_MALFORMED, "a HEIF track's chunk offset would outgrow 32 bits");
			return false;
		}

		changed = changed || at != offset;
		if (wide)
		{
			lf_byte_list_put_be64(arena, &table, at);
		}
		else
		{
			lf_byte_list_put_be32(arena, &table, (uint32_t)at);
		}
	}

	if (lf_plan_refused(rw->context))
	{
		return false;
	}
	if (changed)
	{
		lf_plan_add(rw->context->plan, movie_at + from + 8, table.len, lf_byte_list_view(&table), 0);
	}
	return true;
}

/* The boxes between from and to of a movie box read whole, which lies at movie_at: the way down a track to its sample
   table, depth boxes along, and the chunk offsets there. */
static bool move_offsets_in(const heif_rewrite* rw, dd_view_u8 movie, uint64_t movie_at, uint64_t from, uint64_t to,
                            size_t depth)
{
	const size_t path_length = sizeof heif_sample_table_path / sizeof heif_sample_table_path[0];

	while (from < to)
	{
		lf_box_header h;
		const lf_header_status status = lf_read_box_header_bytes(lf_view_u8_sub(movie, (size_t)from,
		                                                                        (size_t)(to - from)),
		                                                         &h);
		uint64_t size;

		if (status == LF_HEADER_NONE)
		{
			return true;
		}

		size = h.size == 0 ? to - from : h.size;
		if (status != LF_HEADER_BOX || size < h.header || size > to - from)
		{
			lf_plan_fail(rw->context->plan, DD_MALFORMED, "the HEIF's movie box is damaged");
			return false;
		}

		if (depth < path_length && h.type == heif_sample_table_path[depth])
		{
			if (!move_offsets_in(rw, movie, movie_at, from + h.header, from + size, depth + 1))
			{
				return false;
			}
		}
		else if (depth == path_length && (h.type == LF_HEIF_BOX_STCO || h.type == LF_HEIF_BOX_CO64))
		{
			if (!move_table(rw, movie, movie_at, from + h.header, from + size, h.type == LF_HEIF_BOX_CO64))
			{
				return false;
			}
		}

		from += size;
	}

	return true;
}

/* An image sequence's chunk offsets, moved with the media they locate: each table rewritten where it lies, at its
   size. */
static bool move_chunk_offsets(heif_rewrite* rw)
{
	const lf_heif_layout* l = rw->l;
	size_t i;

	for (i = 0; i < l->box_count; ++i)
	{
		const lf_heif_box_place* b = &l->boxes[i];
		dd_view_u8 movie;

		if (b->type != LF_HEIF_BOX_MOOV)
		{
			continue;
		}

		if (b->size > LF_HEIF_MAX_MOVIE)
		{
			lf_plan_fail(rw->context->plan, DD_MALFORMED, "the HEIF's movie box is too large to update");
			return false;
		}

		movie = lf_file_copy(rw->context->file, b->offset, (size_t)b->size, rw->context->scratch);
		if (!planning(rw->context))
		{
			return false;
		}
		if (!move_offsets_in(rw, movie, b->offset, b->header, movie.len, 0))
		{
			return false;
		}
	}

	return true;
}

/* What is placed goes at the start of the first mdat, or in an mdat of its own after the meta box; the meta box is
   rebuilt, and every item location moves with the bytes it locates. */
static bool rewrite_write_into(heif_rewrite* rw)
{
	const lf_heif_layout* l = rw->l;
	lf_plan_context* context = rw->context;
	dd_arena* arena = context->scratch;
	lf_byte_list block = {NULL, 0, 0};
	lf_byte_list meta_first = {NULL, 0, 0};
	lf_byte_list meta_second = {NULL, 0, 0};
	bool has_first_mdat = false;
	bool own_mdat;
	size_t first_mdat = 0;
	uint64_t insert_at;
	uint64_t block_header;
	size_t i;

	for (i = 0; i < rw->placed_count; ++i)
	{
		rw->placed[i].offset = block.len;
		lf_byte_list_put(arena, &block, rw->placed[i].data);
	}

	if (!planning(context))
	{
		return false;
	}

	for (i = 0; i < l->box_count && !has_first_mdat; ++i)
	{
		if (l->boxes[i].type == LF_HEIF_BOX_MDAT)
		{
			has_first_mdat = true;
			first_mdat = i;
		}
	}

	own_mdat = rw->placed_count != 0 && !has_first_mdat;
	if (own_mdat)
	{
		block = make_box(arena, LF_HEIF_BOX_MDAT, lf_byte_list_view(&block), false);
	}
	if (!planning(context))
	{
		return false;
	}

	insert_at = (own_mdat || !has_first_mdat) ? lf_heif_box_end(&l->meta)
	                                          : l->boxes[first_mdat].offset + l->boxes[first_mdat].header;
	block_header = own_mdat ? block.len - rw_total_placed(rw) : 0;

	if (!rw_push_edit(rw, l->meta.offset, l->meta.size, l->meta.size))
	{
		return false;
	}
	for (i = 0; i < rw->replaced_count; ++i)
	{
		if (!rw_push_edit(rw, rw->replaced[i].offset, rw->replaced[i].length, rw->replaced[i].data.len))
		{
			return false;
		}
	}
	if (block.len != 0 && !rw_push_edit(rw, insert_at, 0, block.len))
	{
		return false;
	}

	if (!refuse_overlaps(rw, insert_at, block.len == 0))
	{
		return false;
	}

	/* The meta box's length does not depend on the positions it holds, so it is built twice. */
	if (!build_meta(rw, insert_at, block_header, &meta_first))
	{
		return false;
	}
	rw->edits[0].new_length = meta_first.len;
	if (!build_meta(rw, insert_at, block_header, &meta_second))
	{
		return false;
	}
	if (meta_second.len != rw->edits[0].new_length)
	{
		lf_plan_fail(context->plan, DD_MALFORMED, "the HEIF meta box changed length when its positions did");
		return false;
	}

	lf_plan_add(context->plan, l->meta.offset, l->meta.size, lf_byte_list_view(&meta_second), 0);
	for (i = 0; i < rw->replaced_count; ++i)
	{
		lf_plan_add(context->plan, rw->replaced[i].offset, rw->replaced[i].length, rw->replaced[i].data, 0);
	}
	if (block.len != 0)
	{
		lf_plan_add(context->plan, insert_at, 0, lf_byte_list_view(&block), 0);
	}
	if (!own_mdat && !resize_mdats(rw, has_first_mdat, first_mdat))
	{
		return false;
	}

	return move_chunk_offsets(rw);
}

void lf_plan_heif(lf_plan_context* context)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const lf_metadata_update* update = context->update;
	lf_heif_layout layout;
	dd_error error = {DD_OK, ""};
	dd_status status;
	lf_legacy_edits edits = update->legacy;
	heif_item_properties properties;
	heif_turn_plan turned;
	bool has_turned = false;
	heif_item_change* changes = NULL;
	size_t change_count = 0;
	size_t change_cap = 0;
	heif_rewrite written;

	memset(&layout, 0, sizeof layout);
	memset(&properties, 0, sizeof properties);
	memset(&turned, 0, sizeof turned);

	status = lf_heif_read_layout(f, scratch, &layout, &error);
	if (status != DD_OK)
	{
		if (lf_file_ok(f))
		{
			lf_plan_fail(plan, status, error.text);
		}
		return;
	}

	/* A HEIF's orientation is its images' rotations and mirrors, which libheif turns the picture by: a turn of the
	   picture as libheif decodes it is written there, and the EXIF orientation made the one they come to. */
	if (edits.has_orientation)
	{
		if (!read_item_properties(context, &layout, &properties))
		{
			return;
		}
		if (!plan_turn(context, &layout, &properties, edits.orientation, &turned))
		{
			return;
		}
		has_turned = true;
		edits.orientation = turned.orientation;
	}

	if (update->xmp != NULL)
	{
		const dd_allocator packet_memory = lf_arena_allocator(scratch);
		lf_xmp_meta* packet = NULL;
		dd_view_u8 bytes;
		heif_item_change* slot;
		uint64_t old_size;
		bool packed;

		/* A packet that states an orientation states the one the EXIF is made. Its memory is the plan's scratch. */
		status = lf_xmp_meta_create(&packet_memory, &packet);
		if (status != DD_OK)
		{
			lf_plan_fail(plan, status, "out of memory");
			return;
		}

		status = lf_xmp_meta_copy(packet, update->xmp);
		if (status != DD_OK)
		{
			lf_xmp_meta_destroy(packet, &packet_memory);
			lf_plan_fail(plan, status, "out of memory");
			return;
		}

		if (has_turned && lf_xmp_exists(packet, LF_XMP_NS_TIFF, (dd_string)DD_STR("Orientation")))
		{
			(void)lf_xmp_set_property_int(packet, LF_XMP_NS_TIFF, (dd_string)DD_STR("Orientation"), turned.orientation,
			                              0);
		}

		old_size = layout.has_xmp ? layout.xmp.size : 0;
		packed = lf_plan_packet(context, packet, old_size, &bytes);
		lf_xmp_meta_destroy(packet, &packet_memory);
		if (!packed)
		{
			return;
		}

		slot = (heif_item_change*)plan_push(context, (void**)&changes, &change_count, &change_cap, sizeof *changes);
		if (slot == NULL)
		{
			return;
		}
		slot->has_id = layout.has_xmp;
		slot->id = layout.xmp.id;
		slot->data = bytes;
	}

	/* Windows' own title and comment alone leave an EXIF too large to edit as it is, for the packet to hold. */
	if (layout.has_exif && lf_touches_exif(&edits))
	{
		if (!layout.exif.has_data)
		{
			if (lf_needs_exif(&edits))
			{
				lf_plan_fail(plan, DD_MALFORMED, "the HEIF's EXIF is too large to edit");
				return;
			}
		}
		else
		{
			dd_view_u8 edited;

			if (edit_exif(context, layout.exif.data, &edits, &edited))
			{
				heif_item_change* slot = (heif_item_change*)plan_push(context, (void**)&changes, &change_count,
				                                                      &change_cap, sizeof *changes);
				if (slot == NULL)
				{
					return;
				}
				slot->has_id = true;
				slot->id = layout.exif.id;
				slot->data = edited;
			}
		}
	}

	if (!planning(context))
	{
		return;
	}

	if ((!has_turned || turned.in_place) &&
	    (change_count == 0 || patch_in_place(context, &layout, changes, change_count)))
	{
		if (has_turned)
		{
			const uint64_t payload_at = layout.meta.offset + layout.meta.header;
			size_t i;

			for (i = 0; i < turned.patch_count; ++i)
			{
				const uint8_t value = turned.patches[i].value;
				lf_plan_push_changed(f, plan, payload_at + turned.patches[i].at, lf_view_u8_make(&value, 1), 0);
			}
		}

		return;
	}

	if (!rewrite_init(context, &written, &layout, changes, change_count))
	{
		return;
	}
	if (has_turned && !rw_push_child(&written, properties.iprp_child, lf_byte_list_view(&turned.iprp)))
	{
		return;
	}
	(void)rewrite_write_into(&written);
}

dd_status lf_heif_finish_gain_map(dd_view_u8 file, uint32_t tone_map, uint32_t gain_map, dd_arena* arena,
                                  dd_view_u8* out, dd_error* error)
{
	lf_file f;
	lf_heif_layout layout;
	dd_status status;
	lf_byte_list entries = {NULL, 0, 0};
	lf_byte_list altr = {NULL, 0, 0};
	lf_byte_list group;
	const lf_heif_box_place* iinf;
	uint64_t payload_at;
	uint64_t first;
	size_t count_size;
	size_t pos;
	bool hidden = false;
	lf_plan_builder plan;
	lf_plan_context context;
	heif_rewrite written;
	lf_byte_list result = {NULL, 0, 0};
	uint64_t in = 0;
	size_t i;

	lf_file_init_memory(&f, file);
	status = lf_heif_read_layout(&f, arena, &layout, error);
	if (status != DD_OK)
	{
		return status;
	}
	if (!layout.has_iinf_child)
	{
		return lf_fail(error, DD_MALFORMED, "the HEIF has no item information");
	}

	/* The gain map's entry marked hidden, by the lowest bit of its flags, as libavif writes it: it is an input of the
	   tone map item, not a picture of its own. */
	iinf = &layout.children[layout.iinf_child];
	payload_at = layout.meta.offset + layout.meta.header;
	first = iinf->offset - payload_at;
	lf_byte_list_put(arena, &entries, lf_view_u8_sub(layout.meta_payload, (size_t)first, (size_t)iinf->size));
	if (arena->failed)
	{
		return lf_fail(error, lf_arena_status(arena), "out of memory");
	}

	count_size = entries.len > iinf->header && entries.p[iinf->header] == 0 ? 2 : 4;

	for (pos = iinf->header + 4 + count_size; pos + 8 <= entries.len;)
	{
		lf_box_header h;
		const lf_header_status box_status = lf_read_box_header_bytes(lf_view_u8_sub(lf_byte_list_view(&entries), pos,
		                                                                            entries.len - pos),
		                                                             &h);
		const uint64_t size = h.size == 0 ? entries.len - pos : h.size;
		size_t at;

		if (box_status != LF_HEADER_BOX || size < h.header || size > entries.len - pos)
		{
			break;
		}

		at = pos + h.header;
		if (h.type == LF_HEIF_BOX_INFE && size >= h.header + 6)
		{
			const uint8_t version = entries.p[at];
			const uint32_t id = version >= 3 && size >= h.header + 8
			                        ? lf_load_be32(entries.p + at + 4)
			                        : (uint32_t)entries.p[at + 4] << 8 | entries.p[at + 5];
			if (id == gain_map)
			{
				entries.p[at + 3] |= 1u;
				hidden = true;
			}
		}

		pos += (size_t)size;
	}

	if (!hidden)
	{
		return lf_fail(error, DD_MALFORMED, "the HEIF has no entry for its gain map");
	}

	/* The tone map item and the primary image as alternatives, the tone map item preferred: a reader that does not
	   apply a gain map shows the primary. */
	append_full_box_header(arena, &altr, 0, 0);
	lf_byte_list_put_be32(arena, &altr, layout.largest_id + 1);
	lf_byte_list_put_be32(arena, &altr, 2);
	lf_byte_list_put_be32(arena, &altr, tone_map);
	lf_byte_list_put_be32(arena, &altr, layout.primary);
	if (arena->failed)
	{
		return lf_fail(error, lf_arena_status(arena), "out of memory");
	}

	memset(&plan, 0, sizeof plan);
	plan.arena = arena;
	plan.source_size = file.len;
	plan.error.status = DD_OK;

	memset(&context, 0, sizeof context);
	context.file = &f;
	context.plan = &plan;
	context.scratch = arena;

	if (!rewrite_init(&context, &written, &layout, NULL, 0))
	{
		return lf_fail(error, plan.error.status, plan.error.text);
	}
	if (!rw_push_child(&written, layout.iinf_child, lf_byte_list_view(&entries)))
	{
		return lf_fail(error, lf_arena_status(arena), "out of memory");
	}

	altr = make_box(arena, LF_HEIF_BOX_ALTR, lf_byte_list_view(&altr), false);
	group = make_box(arena, LF_HEIF_BOX_GRPL, lf_byte_list_view(&altr), false);
	if (!rw_push_appended(&written, lf_byte_list_view(&group)))
	{
		return lf_fail(error, lf_arena_status(arena), "out of memory");
	}

	(void)rewrite_write_into(&written);
	if (plan.error.status != DD_OK)
	{
		return lf_fail(error, plan.error.status, plan.error.text);
	}

	/* Stable by offset, so replacements that share one keep the order their planner gave them. */
	for (i = 1; i < plan.count; ++i)
	{
		const lf_replacement key = plan.items[i];
		size_t j = i;

		while (j > 0 && plan.items[j - 1].offset > key.offset)
		{
			plan.items[j] = plan.items[j - 1];
			--j;
		}

		plan.items[j] = key;
	}

	/* The file as the replacements leave it, in arena. */
	for (i = 0; i < plan.count; ++i)
	{
		const lf_replacement* r = &plan.items[i];
		if (r->offset < in || r->offset > file.len || r->length > file.len - r->offset)
		{
			return lf_fail(error, DD_MALFORMED, "the gain map could not be written: its changes overlap");
		}
		lf_byte_list_put(arena, &result, lf_view_u8_sub(file, (size_t)in, (size_t)(r->offset - in)));
		lf_byte_list_put(arena, &result, r->data);
		in = r->offset + r->length;
	}
	lf_byte_list_put(arena, &result, lf_view_u8_sub(file, (size_t)in, (size_t)(file.len - in)));
	if (arena->failed)
	{
		return lf_fail(error, lf_arena_status(arena), "out of memory");
	}

	*out = lf_byte_list_view(&result);
	return DD_OK;
}
