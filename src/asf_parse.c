// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: How ASF's objects are read, by the media scan and the writer alike: the walk over a run of objects, the
// layout of the file's top level, the Content Description's fields, and the descriptors of the Extended Content
// Description, Metadata and Metadata Library objects. The rules are asf_internal.h's; each walk stops at the first
// object or descriptor that does not fit where it lies.

#include "asf_internal.h"
#include "result_internal.h"

#include <string.h>

/* A walk over objects, for one layout: the objects in order, the first data object, and the XMP objects after it. */
typedef struct asf_layout_build
{
	dd_arena* arena;
	lf_asf_layout* out;
	size_t objects_cap;
	size_t xmp_cap;
	bool found_data;
	bool failed;
} asf_layout_build;

static void asf_layout_add(asf_layout_build* b, const lf_asf_object* o)
{
	lf_asf_object* slot;
	lf_asf_layout* out = b->out;

	if (memcmp(o->id, lf_asf_data_id, sizeof o->id) == 0 && !b->found_data)
	{
		out->data_at = out->count;
		b->found_data = true;
	}
	else if (memcmp(o->id, lf_asf_xmp_id, sizeof o->id) == 0 && b->found_data)
	{
		size_t* at = (size_t*)lf_draft_push(b->arena, (void**)&out->xmp_at, &out->xmp_count, &b->xmp_cap,
		                                    sizeof *out->xmp_at, _Alignof(size_t));
		if (at == NULL)
		{
			b->failed = true;
			return;
		}
		*at = out->count;
	}

	slot = (lf_asf_object*)lf_draft_push(b->arena, (void**)&out->objects, &out->count, &b->objects_cap,
	                                     sizeof *out->objects, _Alignof(lf_asf_object));
	if (slot == NULL)
	{
		b->failed = true;
		return;
	}
	*slot = *o;
}

static void asf_layout_visit(void* ctx, const lf_asf_object* o)
{
	asf_layout_add((asf_layout_build*)ctx, o);
}

uint64_t lf_asf_walk_objects(lf_file* f, uint64_t begin, uint64_t end, lf_asf_object_visitor visit, void* ctx)
{
	uint64_t pos = begin;

	while (pos <= end && end - pos >= LF_ASF_OBJECT_HEADER)
	{
		const dd_view_u8 h = lf_file_view(f, pos, LF_ASF_OBJECT_HEADER);
		lf_asf_object o;

		if (h.len < LF_ASF_OBJECT_HEADER)
		{
			return pos;
		}

		memset(&o, 0, sizeof o);
		o.start = pos;
		memcpy(o.id, h.p, sizeof o.id);
		o.size = lf_asf_load_le64(h.p + 16);

		if (o.size < LF_ASF_OBJECT_HEADER || o.size > end - pos)
		{
			break;
		}

		visit(ctx, &o);
		pos += o.size;
	}

	return pos;
}

dd_status lf_asf_read_layout(lf_file* f, const lf_asf_object* header, dd_arena* arena, lf_asf_layout* out,
                             dd_error* error)
{
	asf_layout_build b;
	uint64_t begin = 0;
	uint64_t stop;
	const uint64_t size = f->size;

	memset(out, 0, sizeof *out);
	memset(&b, 0, sizeof b);
	b.arena = arena;
	b.out = out;

	if (header != NULL)
	{
		asf_layout_add(&b, header);
		begin = lf_asf_object_end(header);
	}

	if (!b.failed)
	{
		stop = lf_asf_walk_objects(f, begin, size, asf_layout_visit, &b);
		if (!lf_file_ok(f))
		{
			return f->failed;
		}
		if (b.failed)
		{
			return DD_LIMIT;
		}

		/* Fewer bytes than an object header may follow the last object; anything larger is damage. */
		if (size - stop >= LF_ASF_OBJECT_HEADER)
		{
			return lf_fail(error, DD_MALFORMED, "an ASF object runs past the end of the file");
		}
	}
	else
	{
		return DD_LIMIT;
	}

	if (out->count == 0 || memcmp(out->objects[0].id, lf_asf_header_id, sizeof out->objects[0].id) != 0)
	{
		return lf_fail(error, DD_MALFORMED, "the ASF has no header object");
	}
	if (!b.found_data)
	{
		return lf_fail(error, DD_MALFORMED, "the ASF has no data object");
	}
	if (out->objects[0].size > LF_ASF_MAX_HEADER)
	{
		return lf_fail(error, DD_MALFORMED, "the ASF header is too large to update");
	}
	return DD_OK;
}

bool lf_asf_walk_content_descriptors(lf_file* f, uint64_t begin, uint64_t end, lf_asf_descriptor_visitor visit,
                                     void* ctx, bool lavf_lengths)
{
	uint64_t pos;
	uint32_t count;
	uint32_t i;

	if (begin > end || end - begin < 2)
	{
		return false;
	}

	count = lf_file_le16(f, begin);
	pos = begin + 2;

	for (i = 0; i < count; ++i)
	{
		lf_asf_descriptor d;

		if (end - pos < 2)
		{
			return false;
		}

		memset(&d, 0, sizeof d);
		d.start = pos;
		d.name_length = lf_file_le16(f, pos);
		if (lavf_lengths && (d.name_length & 1) != 0)
		{
			++d.name_length;
		}
		if (end - pos < 6u + d.name_length)
		{
			return false;
		}

		d.name_at = pos + 2;
		d.type = lf_file_le16(f, d.name_at + d.name_length);
		d.value_length = lf_file_le16(f, d.name_at + d.name_length + 2);
		if (lavf_lengths && d.type == LF_ASF_UNICODE_VALUE && (d.value_length & 1) != 0)
		{
			++d.value_length;
		}
		d.value_at = d.name_at + d.name_length + 4;
		if (end - d.value_at < d.value_length)
		{
			return false;
		}
		if (!lf_file_ok(f))
		{
			return false;
		}

		visit(ctx, &d);
		pos = lf_asf_descriptor_end(&d);
	}

	return true;
}

bool lf_asf_walk_metadata_records(lf_file* f, uint64_t begin, uint64_t end, lf_asf_descriptor_visitor visit, void* ctx)
{
	uint64_t pos;
	uint32_t count;
	uint32_t i;

	if (begin > end || end - begin < 2)
	{
		return false;
	}

	count = lf_file_le16(f, begin);
	pos = begin + 2;

	for (i = 0; i < count; ++i)
	{
		lf_asf_descriptor d;
		dd_view_u8 h;

		if (end - pos < 12)
		{
			return false;
		}

		h = lf_file_view(f, pos, 12);
		if (h.len < 12)
		{
			return false;
		}

		memset(&d, 0, sizeof d);
		d.start = pos;
		d.language = lf_load_le16(h.p);
		d.stream = lf_load_le16(h.p + 2);
		d.name_length = lf_load_le16(h.p + 4);
		d.type = lf_load_le16(h.p + 6);
		d.value_length = lf_load_le32(h.p + 8);
		d.name_at = pos + 12;
		if (end - d.name_at < d.name_length)
		{
			return false;
		}

		d.value_at = d.name_at + d.name_length;
		if (end - d.value_at < d.value_length)
		{
			return false;
		}

		visit(ctx, &d);
		pos = lf_asf_descriptor_end(&d);
	}

	return true;
}

size_t lf_asf_content_description_fields(lf_file* f, uint64_t begin, uint64_t end, lf_byte_range fields[5])
{
	uint64_t pos;
	size_t i;

	if (begin > end || end - begin < 10)
	{
		return 0;
	}

	pos = begin + 10;
	for (i = 0; i < 5; ++i)
	{
		const uint64_t length = lf_file_le16(f, begin + 2 * i);
		if (length > end - pos)
		{
			return i;
		}

		fields[i].offset = pos;
		fields[i].size = length;
		pos += length;
	}

	return 5;
}
