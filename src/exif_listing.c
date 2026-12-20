// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The loading rules are libexif's exif_data_load_data and exif_data_load_data_content (exif-data.c), Copyright (c) 2001 Lutz Mueller
// <lutz@users.sourceforge.net> and the libexif contributors, LGPL-2.0-or-later.

// Purpose: Listing an EXIF block. The block is read with libfiles' TIFF reader, by libexif's rules for what a listing holds: which entries a
// damaged block still yields and where, the directories a pointer may lead to, a thumbnail found in any directory, and the first 65,534
// bytes only. Then each entry is named and rendered by the code derived from libexif's, and the maker note decoded by its decoders.

#include "libfiles/exif_listing.h"

#include "libexif_makernote.h"
#include "libexif_port.h"
#include "result_internal.h"
#include "tiff_internal.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The buffer libexif's renderers write into, as Diffractor sized it. */
enum
{
	LF_EXIF_LISTING_VALUE_SIZE = 65536u
};

/* The block as libexif's loader leaves it, in libexif's structures. Every structure lives in the arena the listing is made in. */
typedef struct lf_listing_loaded
{
	lf_libexif_data data;
	lf_libexif_content contents[LF_LIBEXIF_IFD_COUNT];
	lf_libexif_entry** ifds[LF_LIBEXIF_IFD_COUNT];
	size_t ifd_count[LF_LIBEXIF_IFD_COUNT];
	size_t ifd_cap[LF_LIBEXIF_IFD_COUNT];
	dd_slice_u8 thumbnail;
	uint32_t offset_mnote;
	/* Whether the load reached the maker note: libexif stops short of it when IFD0's link to IFD1 lies past the end. */
	bool reached_maker_note;
	lf_libexif_mem mem;
	lf_libexif_entry_private entry_private;
	dd_arena* arena;
} lf_listing_loaded;

static void loaded_init(lf_listing_loaded* l, dd_arena* arena)
{
	size_t i;
	memset(l, 0, sizeof *l);
	l->arena = arena;
	l->mem.arena = arena;
	l->entry_private.mem = &l->mem;
	for (i = 0; i < LF_LIBEXIF_IFD_COUNT; ++i)
	{
		l->contents[i].parent = &l->data;
		l->data.ifd[i] = &l->contents[i];
	}
}

/* Points libexif's structures at what was loaded, once nothing more will be. */
static void loaded_finish(lf_listing_loaded* l)
{
	size_t i;
	for (i = 0; i < LF_LIBEXIF_IFD_COUNT; ++i)
	{
		l->contents[i].entries = l->ifds[i];
		l->contents[i].count = (uint32_t)l->ifd_count[i];
	}

	l->data.data = l->thumbnail.len != 0 ? l->thumbnail.p : NULL;
	l->data.size = (uint32_t)l->thumbnail.len;
}

static bool ifd_push(lf_listing_loaded* l, lf_libexif_ifd ifd, lf_libexif_entry* e)
{
	void* grown = l->ifds[ifd];
	lf_libexif_entry** slot = (lf_libexif_entry**)lf_draft_push(l->arena, &grown, &l->ifd_count[ifd], &l->ifd_cap[ifd],
	                                                             sizeof(lf_libexif_entry*), _Alignof(lf_libexif_entry*));
	l->ifds[ifd] = (lf_libexif_entry**)grown;
	if (slot == NULL)
	{
		return false;
	}
	*slot = e;
	return true;
}

static bool listing_overflows(uint32_t offset, uint32_t size, uint32_t length)
{
	return offset >= size || length > size || offset > size - length;
}

static uint32_t level_cost(uint32_t n)
{
	static const double log_1_1 = 0.09531017980432493;
	return (uint32_t)ceil(log(n + 0.1) / log_1_1);
}

/* libexif's loader, over libfiles' reader: d is the TIFF stream from its byte-order mark, ds its size. */
typedef struct lf_listing_loader
{
	lf_tiff_bytes* d;
	uint32_t ds;
	lf_listing_loaded* block;
} lf_listing_loader;

static uint16_t loader_u16(const lf_listing_loader* ld, uint32_t at)
{
	return lf_tiff_u16(ld->d, at);
}

static uint32_t loader_u32(const lf_listing_loader* ld, uint32_t at)
{
	return lf_tiff_u32(ld->d, at);
}

static void load_thumbnail(lf_listing_loader* ld, uint32_t o, uint32_t s)
{
	dd_slice_u8 bytes;

	if (o >= ld->ds || listing_overflows(o, ld->ds, s))
	{
		return;
	}

	bytes = dd_arena_bytes(ld->block->arena, s);
	if (bytes.p == NULL && s != 0)
	{
		return;
	}
	lf_file_read(ld->d->file, o, bytes);
	ld->block->thumbnail = bytes;
}

static void load_entry(lf_listing_loader* ld, lf_libexif_ifd ifd, uint32_t offset)
{
	const lf_libexif_tag tag = loader_u16(ld, offset);
	const lf_libexif_format format = loader_u16(ld, offset + 2);
	const uint32_t components = loader_u32(ld, offset + 4);
	/* libexif's 32-bit product: taken in 64 bits and truncated, so every platform wraps it alike. */
	const uint32_t s = (uint32_t)((uint64_t)lf_libexif_format_get_size((lf_libexif_format)format) * components);
	uint32_t doff;
	dd_slice_u8 value;
	lf_libexif_entry* e;
	size_t i;

	if (s < components || s == 0)
	{
		return;
	}

	doff = s > 4 ? loader_u32(ld, offset + 8) : offset + 8;
	if (doff >= ld->ds)
	{
		return;
	}
	if (s > ld->ds - doff)
	{
		return;
	}

	value = dd_arena_bytes(ld->block->arena, s);
	if (value.p == NULL)
	{
		return;
	}
	lf_file_read(ld->d->file, doff, value);

	if (tag == LF_LIBEXIF_TAG_MAKER_NOTE)
	{
		ld->block->offset_mnote = doff;
	}

	/* One tag can only be added once to a directory. */
	for (i = 0; i < ld->block->ifd_count[ifd]; ++i)
	{
		if (ld->block->ifds[ifd][i]->tag == tag)
		{
			return;
		}
	}

	e = (lf_libexif_entry*)dd_arena_alloc(ld->block->arena, sizeof *e, _Alignof(lf_libexif_entry));
	if (e == NULL)
	{
		return;
	}
	e->tag = tag;
	e->format = format;
	e->components = components;
	e->data = value.p;
	e->size = s;
	e->parent = &ld->block->contents[ifd];
	e->priv = &ld->block->entry_private;
	ifd_push(ld->block, ifd, e);
}

static void loader_content(lf_listing_loader* ld, lf_libexif_ifd ifd, uint32_t offset, uint32_t recursion_cost);

/* Loads the directory a pointer leads to, unless it is this one or one already loaded. */
static void load_sub_directory(lf_listing_loader* ld, lf_libexif_ifd ifd, lf_libexif_ifd target, uint32_t o, uint32_t n,
                               uint32_t recursion_cost)
{
	if (target == ifd || ld->block->ifd_count[target] != 0)
	{
		return;
	}
	loader_content(ld, target, o, recursion_cost + level_cost(n));
}

static void loader_content(lf_listing_loader* ld, lf_libexif_ifd ifd, uint32_t offset, uint32_t recursion_cost)
{
	uint32_t n;
	uint32_t i;
	uint32_t thumbnail_offset = 0;
	uint32_t thumbnail_length = 0;

	if (recursion_cost > 170)
	{
		return;
	}
	if (listing_overflows(offset, ld->ds, 2))
	{
		return;
	}

	n = loader_u16(ld, offset);
	offset += 2;

	if (listing_overflows(offset, ld->ds, 12 * n))
	{
		n = (ld->ds - offset) / 12;
	}

	for (i = 0; i < n; i++)
	{
		const uint32_t at = offset + 12 * i;
		const uint16_t tag = loader_u16(ld, at);

		switch (tag)
		{
		case LF_LIBEXIF_TAG_EXIF_IFD_POINTER:
		case LF_LIBEXIF_TAG_GPS_INFO_IFD_POINTER:
		case LF_LIBEXIF_TAG_INTEROPERABILITY_IFD_POINTER:
		case LF_LIBEXIF_TAG_JPEG_INTERCHANGE_FORMAT_LENGTH:
		case LF_LIBEXIF_TAG_JPEG_INTERCHANGE_FORMAT:
		{
			const uint32_t o = loader_u32(ld, at + 8);

			if (o >= ld->ds)
			{
				if (recursion_cost > 0)
				{
					return;
				}
				break;
			}

			switch (tag)
			{
			case LF_LIBEXIF_TAG_EXIF_IFD_POINTER:
				load_sub_directory(ld, ifd, LF_LIBEXIF_IFD_EXIF, o, n, recursion_cost);
				break;
			case LF_LIBEXIF_TAG_GPS_INFO_IFD_POINTER:
				load_sub_directory(ld, ifd, LF_LIBEXIF_IFD_GPS, o, n, recursion_cost);
				break;
			case LF_LIBEXIF_TAG_INTEROPERABILITY_IFD_POINTER:
				load_sub_directory(ld, ifd, LF_LIBEXIF_IFD_INTEROPERABILITY, o, n, recursion_cost);
				break;
			case LF_LIBEXIF_TAG_JPEG_INTERCHANGE_FORMAT:
				thumbnail_offset = o;
				if (thumbnail_offset && thumbnail_length)
				{
					load_thumbnail(ld, thumbnail_offset, thumbnail_length);
				}
				break;
			default:
				thumbnail_length = o;
				if (thumbnail_offset && thumbnail_length)
				{
					load_thumbnail(ld, thumbnail_offset, thumbnail_length);
				}
				break;
			}
		}
		break;
		default:
			/* An unknown tag is kept, as libexif keeps it with its option to ignore them off; only an entry of tag and format 0, which
			   Photoshop writes, is skipped. */
			if (!lf_libexif_tag_get_name_in_ifd((lf_libexif_tag)tag, ifd) && loader_u16(ld, at) == 0 &&
			    loader_u16(ld, at + 2) == 0)
			{
				break;
			}

			load_entry(ld, ifd, at);
			break;
		}
	}
}

static void load_block(dd_view_u8 block, lf_listing_loaded* out)
{
	const uint32_t fullds = block.len > UINT32_MAX ? UINT32_MAX : (uint32_t)block.len;
	uint32_t ds = fullds;
	const uint8_t* d = block.p;
	lf_file file;
	lf_tiff_bytes tiff;
	lf_listing_loader ld;
	uint32_t offset;
	uint32_t n;

	if (ds < 14)
	{
		return;
	}
	if (ds > 0xfffe)
	{
		ds = 0xfffe;
	}

	if (memcmp(d + 6, "II", 2) == 0)
	{
		out->data.order = LF_LIBEXIF_BYTE_ORDER_INTEL;
	}
	else if (memcmp(d + 6, "MM", 2) == 0)
	{
		out->data.order = LF_LIBEXIF_BYTE_ORDER_MOTOROLA;
	}
	else
	{
		return;
	}

	lf_file_init_memory(&file, lf_view_u8_make(d + 6, ds - 6));
	tiff.file = &file;
	tiff.little_endian = out->data.order == LF_LIBEXIF_BYTE_ORDER_INTEL;

	if (lf_tiff_u16(&tiff, 2) != 0x002a)
	{
		return;
	}

	offset = lf_tiff_u32(&tiff, 4);
	if (offset > ds || offset + 6 + 2 > ds)
	{
		return;
	}

	ld.d = &tiff;
	ld.ds = ds - 6;
	ld.block = out;
	loader_content(&ld, LF_LIBEXIF_IFD_0, offset, 0);

	n = lf_tiff_u16(&tiff, offset);
	if (offset + 6 + 2 + 12 * n + 4 > ds)
	{
		return;
	}

	offset = lf_tiff_u32(&tiff, offset + 2 + 12 * n);

	if (offset && offset <= ds - 6)
	{
		loader_content(&ld, LF_LIBEXIF_IFD_1, offset, 0);
	}

	out->reached_maker_note = true;
}

/* The listing's drafts: the directories, their entries and the maker note's values, as the layout packs them. */
typedef struct lf_listing_entry_draft
{
	dd_string name;
	dd_string title;
	dd_string description;
	dd_string value;
	dd_view_u8 bytes;
	uint32_t tag;
	uint32_t type;
	uint32_t count;
	bool has_name;
	bool has_title;
	bool has_description;
} lf_listing_entry_draft;

typedef struct lf_listing_directory_draft
{
	uint32_t directory;
	lf_listing_entry_draft* entries;
	size_t count;
	size_t cap;
} lf_listing_directory_draft;

typedef struct lf_listing_value_draft
{
	dd_string name;
	dd_string title;
	dd_string description;
	dd_string value;
	uint32_t id;
	bool has_name;
	bool has_title;
	bool has_description;
} lf_listing_value_draft;

typedef struct lf_listing_draft
{
	lf_listing_directory_draft* directories;
	size_t directory_count;
	size_t directory_cap;
	lf_listing_value_draft* values;
	size_t value_count;
	size_t value_cap;
	dd_view_u8 thumbnail;
	bool little_endian;
} lf_listing_draft;

/* A string made from libexif's C string in the arena: a copy, so the buffer it was rendered in may be reused. */
static dd_string text_of(dd_arena* arena, const char* text)
{
	return dd_arena_string(arena, lf_string_make((const uint8_t*)text, strlen(text)));
}

/* The length of a C string, at most max bytes. */
static size_t bounded_length(const char* text, size_t max)
{
	size_t n = 0;
	while (n < max && text[n] != 0)
	{
		++n;
	}
	return n;
}

/* The scratch arena a listing drafts in: the caller's, given back to its mark when the call returns. */
static dd_arena* listing_begin(dd_arena* scratch, dd_arena_mark* mark)
{
	*mark = dd_arena_save(scratch);
	return scratch;
}

static void listing_end(dd_arena* scratch, dd_arena_mark mark)
{
	dd_arena_restore(scratch, mark);
}

static dd_status listing_failed(dd_arena* scratch, dd_arena_mark mark, dd_error* error)
{
	const dd_status refused = lf_arena_status(scratch);
	listing_end(scratch, mark);
	return lf_fail(error, refused, "the EXIF listing would not fit in scratch");
}

/* The maker note's values, as libexif's decoder for its format gives them. */
static void maker_note_values(dd_arena* arena, lf_listing_loaded* loaded, dd_view_u8 block, char* buffer, lf_libexif_data_option options,
                              lf_listing_draft* draft)
{
	const uint32_t size = block.len > UINT32_MAX ? UINT32_MAX : (uint32_t)block.len;
	lf_libexif_mnote_data* md;
	uint32_t count;
	uint32_t i;

	if (!loaded->reached_maker_note)
	{
		return;
	}

	md = lf_libexif_interpret_maker_note(&loaded->data, &loaded->mem, loaded->offset_mnote, block.p, size, options);
	if (md == NULL)
	{
		return;
	}

	count = lf_libexif_mnote_data_count(md);

	/* The listing named the note after the camera's make before it read a value, in the same buffer, so a decoder that reads what it did
	   not write finds what it always found. */
	if (count != 0)
	{
		lf_libexif_entry* make = lf_libexif_data_get_entry(&loaded->data, LF_LIBEXIF_TAG_MAKE);
		if (make != NULL)
		{
			buffer[0] = 0;
			lf_libexif_entry_get_value(make, buffer, LF_EXIF_LISTING_VALUE_SIZE);
		}
	}

	for (i = 0; i < count; ++i)
	{
		lf_listing_value_draft v;
		const char* text;
		void* grown;
		lf_listing_value_draft* slot;

		memset(&v, 0, sizeof v);
		v.id = lf_libexif_mnote_data_get_id(md, i);

		text = lf_libexif_mnote_data_get_name(md, i);
		if (text != NULL)
		{
			v.name = text_of(arena, text);
			v.has_name = true;
		}
		text = lf_libexif_mnote_data_get_title(md, i);
		if (text != NULL)
		{
			v.title = text_of(arena, text);
			v.has_title = true;
		}
		text = lf_libexif_mnote_data_get_description(md, i);
		if (text != NULL)
		{
			v.description = text_of(arena, text);
			v.has_description = true;
		}

		buffer[0] = 0;
		text = lf_libexif_mnote_data_get_value(md, i, buffer, LF_EXIF_LISTING_VALUE_SIZE);
		if (text != NULL)
		{
			v.value = dd_arena_string(arena, lf_string_make((const uint8_t*)text,
			                                                bounded_length(text, LF_EXIF_LISTING_VALUE_SIZE)));
		}

		grown = draft->values;
		slot = (lf_listing_value_draft*)lf_draft_push(arena, &grown, &draft->value_count, &draft->value_cap, sizeof(lf_listing_value_draft),
		                                              _Alignof(lf_listing_value_draft));
		draft->values = (lf_listing_value_draft*)grown;
		if (slot != NULL)
		{
			*slot = v;
		}
	}

	lf_libexif_mnote_data_unref(md);
}

static lf_exif_directory to_directory(lf_libexif_ifd ifd)
{
	switch (ifd)
	{
	case LF_LIBEXIF_IFD_0: return LF_EXIF_DIRECTORY_PRIMARY;
	case LF_LIBEXIF_IFD_1: return LF_EXIF_DIRECTORY_THUMBNAIL;
	case LF_LIBEXIF_IFD_EXIF: return LF_EXIF_DIRECTORY_EXIF;
	case LF_LIBEXIF_IFD_GPS: return LF_EXIF_DIRECTORY_GPS;
	case LF_LIBEXIF_IFD_INTEROPERABILITY:
	case LF_LIBEXIF_IFD_COUNT: return LF_EXIF_DIRECTORY_INTEROPERABILITY;
	}
	return LF_EXIF_DIRECTORY_INTEROPERABILITY;
}

/* The entries of one directory, each named, titled, rendered and kept as its bytes. */
static void list_directory(dd_arena* arena, lf_listing_loaded* loaded, lf_libexif_ifd ifd, char* buffer, const lf_exif_listing_options* options,
                           lf_listing_directory_draft* directory)
{
	size_t i;

	directory->directory = (uint32_t)to_directory(ifd);

	for (i = 0; i < loaded->ifd_count[ifd]; ++i)
	{
		lf_libexif_entry* e = loaded->ifds[ifd][i];
		const char* name = lf_libexif_tag_get_name_in_ifd(e->tag, ifd);
		const char* text;
		lf_listing_entry_draft entry;
		void* grown;
		lf_listing_entry_draft* slot;
		dd_slice_u8 bytes;

		if (name == NULL && options != NULL && options->ignore_unknown_tags)
		{
			continue;
		}

		memset(&entry, 0, sizeof entry);
		entry.tag = e->tag;
		entry.type = e->format;
		entry.count = (uint32_t)e->components;

		if (name != NULL)
		{
			entry.name = text_of(arena, name);
			entry.has_name = true;
		}
		text = lf_libexif_tag_get_title_in_ifd(e->tag, ifd);
		if (text != NULL)
		{
			entry.title = text_of(arena, text);
			entry.has_title = true;
		}
		text = lf_libexif_tag_get_description_in_ifd(e->tag, ifd);
		if (text != NULL)
		{
			entry.description = text_of(arena, text);
			entry.has_description = true;
		}

		buffer[0] = 0;
		lf_libexif_entry_get_value(e, buffer, LF_EXIF_LISTING_VALUE_SIZE);
		entry.value = text_of(arena, buffer);

		bytes = dd_arena_bytes(arena, e->size);
		if (bytes.p == NULL && e->size != 0)
		{
			continue;
		}
		if (e->size != 0)
		{
			memcpy(bytes.p, e->data, e->size);
		}
		entry.bytes = lf_slice_u8_view(bytes);

		grown = directory->entries;
		slot = (lf_listing_entry_draft*)lf_draft_push(arena, &grown, &directory->count, &directory->cap, sizeof(lf_listing_entry_draft),
		                                              _Alignof(lf_listing_entry_draft));
		directory->entries = (lf_listing_entry_draft*)grown;
		if (slot != NULL)
		{
			*slot = entry;
		}
	}
}

static void layout_listing(dd_packer* p, const void* draft_ptr)
{
	const lf_listing_draft* d = (const lf_listing_draft*)draft_ptr;
	const dd_ref root = dd_pack_space(p, sizeof(lf_exif_listing), _Alignof(lf_exif_listing));
	lf_exif_listing* r = (lf_exif_listing*)dd_packer_at(p, root);
	const dd_span directories = dd_pack_array(p, d->directory_count, sizeof(lf_exif_listing_directory), _Alignof(lf_exif_listing_directory));
	lf_exif_listing_directory* dir_out = (lf_exif_listing_directory*)dd_packer_records(p, directories);
	const dd_span maker_notes = dd_pack_array(p, d->value_count, sizeof(lf_exif_maker_note_value), _Alignof(lf_exif_maker_note_value));
	lf_exif_maker_note_value* value_out = (lf_exif_maker_note_value*)dd_packer_records(p, maker_notes);
	const dd_ref thumbnail = dd_pack_bytes(p, d->thumbnail);
	size_t i;
	size_t j;

	for (i = 0; i < d->directory_count; ++i)
	{
		const lf_listing_directory_draft* dir = &d->directories[i];
		const dd_span entries = dd_pack_array(p, dir->count, sizeof(lf_exif_listing_entry), _Alignof(lf_exif_listing_entry));
		lf_exif_listing_entry* entry_out = (lf_exif_listing_entry*)dd_packer_records(p, entries);

		for (j = 0; j < dir->count; ++j)
		{
			const lf_listing_entry_draft* e = &dir->entries[j];
			const dd_ref name = dd_pack_string(p, e->name);
			const dd_ref title = dd_pack_string(p, e->title);
			const dd_ref description = dd_pack_string(p, e->description);
			const dd_ref value = dd_pack_string(p, e->value);
			const dd_ref bytes = dd_pack_bytes(p, e->bytes);

			if (entry_out == NULL)
			{
				continue;
			}
			entry_out[j].name = name;
			entry_out[j].title = title;
			entry_out[j].description = description;
			entry_out[j].value = value;
			entry_out[j].bytes = bytes;
			entry_out[j].tag = e->tag;
			entry_out[j].type = e->type;
			entry_out[j].count = e->count;
			entry_out[j].has_name = e->has_name ? 1u : 0u;
			entry_out[j].has_title = e->has_title ? 1u : 0u;
			entry_out[j].has_description = e->has_description ? 1u : 0u;
		}

		if (dir_out != NULL)
		{
			dir_out[i].entries = entries;
			dir_out[i].directory = dir->directory;
			dir_out[i].pad = 0;
		}
	}

	for (i = 0; i < d->value_count; ++i)
	{
		const lf_listing_value_draft* v = &d->values[i];
		const dd_ref name = dd_pack_string(p, v->name);
		const dd_ref title = dd_pack_string(p, v->title);
		const dd_ref description = dd_pack_string(p, v->description);
		const dd_ref value = dd_pack_string(p, v->value);

		if (value_out == NULL)
		{
			continue;
		}
		value_out[i].name = name;
		value_out[i].title = title;
		value_out[i].description = description;
		value_out[i].value = value;
		value_out[i].id = v->id;
		value_out[i].has_name = v->has_name ? 1u : 0u;
		value_out[i].has_title = v->has_title ? 1u : 0u;
		value_out[i].has_description = v->has_description ? 1u : 0u;
	}

	if (r == NULL)
	{
		return;
	}
	r->directories = directories;
	r->maker_note = maker_notes;
	r->thumbnail = thumbnail;
	r->little_endian = d->little_endian ? 1u : 0u;
	r->pad = 0;
}

_Static_assert(sizeof(lf_exif_listing) == 48, "lf_exif_listing is 48 bytes: a block's record depends on it");
_Static_assert(sizeof(lf_exif_listing_directory) == 16, "lf_exif_listing_directory is 16 bytes: a block's record depends on it");
_Static_assert(sizeof(lf_exif_listing_entry) == 64, "lf_exif_listing_entry is 64 bytes: a block's record depends on it");
_Static_assert(sizeof(lf_exif_maker_note_value) == 48, "lf_exif_maker_note_value is 48 bytes: a block's record depends on it");

dd_status lf_list_exif(dd_view_u8 block, const lf_exif_listing_options* options, dd_arena* scratch, dd_pack* pack,
                       const lf_exif_listing** out, dd_error* error)
{
	static const uint8_t exif_signature[6] = {'E', 'x', 'i', 'f', 0, 0};
	dd_arena_mark mark;
	dd_arena* arena;
	dd_view_u8 bytes = block;
	lf_listing_loaded* loaded;
	lf_listing_draft draft;
	char* buffer;
	const lf_libexif_data_option mnote_options = options != NULL && options->ignore_unknown_tags ? LF_LIBEXIF_DATA_OPTION_IGNORE_UNKNOWN_TAGS : 0;
	size_t i;
	const dd_block* result = NULL;
	dd_status status;

	if (out == NULL || pack == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the result is required");
	}
	if (scratch == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "scratch is required");
	}
	arena = listing_begin(scratch, &mark);

	/* Without its signature, the block is given one, as the listing always gave it. */
	if (block.len < 6 || memcmp(block.p, exif_signature, sizeof exif_signature) != 0)
	{
		dd_slice_u8 signed_block = dd_arena_bytes(arena, sizeof exif_signature + block.len);
		if (signed_block.p == NULL)
		{
			return listing_failed(scratch, mark, error);
		}
		memcpy(signed_block.p, exif_signature, sizeof exif_signature);
		if (block.len != 0)
		{
			memcpy(signed_block.p + sizeof exif_signature, block.p, block.len);
		}
		bytes = lf_slice_u8_view(signed_block);
	}

	loaded = (lf_listing_loaded*)dd_arena_alloc(arena, sizeof *loaded, _Alignof(lf_listing_loaded));
	buffer = (char*)dd_arena_alloc(arena, LF_EXIF_LISTING_VALUE_SIZE, 1);
	if (loaded == NULL || buffer == NULL)
	{
		return listing_failed(scratch, mark, error);
	}

	loaded_init(loaded, arena);
	load_block(bytes, loaded);
	loaded_finish(loaded);

	memset(&draft, 0, sizeof draft);
	draft.little_endian = loaded->data.order == LF_LIBEXIF_BYTE_ORDER_INTEL;

	for (i = 0; i < LF_LIBEXIF_IFD_COUNT; ++i)
	{
		lf_listing_directory_draft directory;
		void* grown;
		lf_listing_directory_draft* slot;

		if (loaded->ifd_count[i] == 0)
		{
			continue;
		}

		memset(&directory, 0, sizeof directory);
		list_directory(arena, loaded, (lf_libexif_ifd)i, buffer, options, &directory);
		if (directory.count == 0)
		{
			continue;
		}

		grown = draft.directories;
		slot = (lf_listing_directory_draft*)lf_draft_push(arena, &grown, &draft.directory_count, &draft.directory_cap,
		                                                  sizeof(lf_listing_directory_draft), _Alignof(lf_listing_directory_draft));
		draft.directories = (lf_listing_directory_draft*)grown;
		if (slot != NULL)
		{
			*slot = directory;
		}
	}

	maker_note_values(arena, loaded, bytes, buffer, mnote_options, &draft);
	draft.thumbnail = lf_slice_u8_view(loaded->thumbnail);

	if (arena->failed)
	{
		return listing_failed(scratch, mark, error);
	}

	status = dd_pack_make(layout_listing, &draft, LF_EXIF_LISTING_MAGIC, LF_EXIF_LISTING_VERSION, pack, &result);
	listing_end(scratch, mark);
	if (status != DD_OK)
	{
		return lf_fail(error, status, "the EXIF listing could not be packed");
	}

	*out = (const lf_exif_listing*)result;
	return DD_OK;
}

dd_string lf_exif_type_name(uint16_t type)
{
	return dd_string_cstr(lf_libexif_format_get_name((lf_libexif_format)type));
}
