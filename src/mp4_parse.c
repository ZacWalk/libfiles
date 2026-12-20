// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The one reader of ISO base media and QuickTime structure, shared by the MP4 media scan and the MP4 writer:
// box headers as FFmpeg reads them - the decode HEIF and JPEG XL share, with a 32-bit size of zero running to the end -
// the top-level walk, lists of boxes with QuickTime's terminator, what makes a file QuickTime, the XMP uuid box and
// where read_packet takes a packet from, and the entries of the Xtra box Windows keeps tags and a rating in. The rules
// are mp4_internal.h's.

#include "mp4_internal.h"
#include "result_internal.h"

#include <string.h>

lf_mp4_header_status lf_mp4_read_box(lf_file* f, uint64_t pos, uint64_t end, lf_mp4_box* out)
{
	lf_box_header h;
	uint64_t left;
	lf_header_status status;

	if (pos > end)
	{
		return LF_MP4_HEADER_NONE;
	}

	left = end - pos;
	status = lf_read_box_header(f, pos, left, &h);
	if (status == LF_HEADER_NONE)
	{
		return LF_MP4_HEADER_NONE;
	}

	memset(out, 0, sizeof *out);
	out->header = 8;
	out->start = pos;
	out->type = h.type;
	if (status == LF_HEADER_CUT)
	{
		return LF_MP4_HEADER_CUT;
	}

	out->size = h.size;
	out->header = h.header;

	if (!lf_box_large(&h) && h.size == 0)
	{
		out->size = left;
		out->to_end = true;
	}

	return out->size < out->header || out->size > left ? LF_MP4_HEADER_DAMAGED : LF_MP4_HEADER_BOX;
}

lf_mp4_list_end lf_mp4_for_each_box(lf_file* f, uint64_t start, uint64_t end, lf_mp4_box_visitor visit, void* ctx)
{
	uint64_t pos = start;

	while (pos < end)
	{
		const uint64_t left = end - pos;
		lf_mp4_box b;

		if (left < 8)
		{
			if (!lf_file_ok(f))
			{
				return LF_MP4_LIST_DAMAGED;
			}
			return left == 4 && lf_file_be32(f, pos) == 0 ? LF_MP4_LIST_TERMINATOR : LF_MP4_LIST_DAMAGED;
		}

		if (lf_mp4_read_box(f, pos, end, &b) != LF_MP4_HEADER_BOX)
		{
			return LF_MP4_LIST_DAMAGED;
		}
		if (!lf_file_ok(f))
		{
			return LF_MP4_LIST_DAMAGED;
		}

		visit(ctx, &b);
		pos = lf_mp4_box_end(&b);
	}

	return LF_MP4_LIST_WHOLE;
}

/* The boxes a list keeps, as the list is read: the first max_boxes, and the first user data box whatever comes before
   it. */
typedef struct mp4_list_build
{
	dd_arena* arena;
	lf_mp4_box_list* out;
	size_t max_boxes;
	size_t cap;
	bool failed;
} mp4_list_build;

static void mp4_list_visit(void* ctx, const lf_mp4_box* b)
{
	mp4_list_build* build = (mp4_list_build*)ctx;
	lf_mp4_box* slot;

	if (b->type == LF_MP4_UDTA && !build->out->has_first_user_data)
	{
		build->out->has_first_user_data = true;
		build->out->first_user_data = *b;
	}

	if (build->out->count >= build->max_boxes)
	{
		return;
	}

	slot = (lf_mp4_box*)lf_draft_push(build->arena, (void**)&build->out->boxes, &build->out->count, &build->cap,
	                                  sizeof *build->out->boxes, _Alignof(lf_mp4_box));
	if (slot == NULL)
	{
		build->failed = true;
		return;
	}
	*slot = *b;
}

dd_status lf_mp4_list_boxes(lf_file* f, uint64_t start, uint64_t end, size_t max_boxes, dd_arena* arena,
                            lf_mp4_box_list* out)
{
	mp4_list_build build;
	lf_mp4_list_end how;

	memset(out, 0, sizeof *out);
	memset(&build, 0, sizeof build);
	build.arena = arena;
	build.out = out;
	build.max_boxes = max_boxes;

	how = lf_mp4_for_each_box(f, start, end, mp4_list_visit, &build);
	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	if (build.failed)
	{
		return DD_LIMIT;
	}

	out->terminator = how == LF_MP4_LIST_TERMINATOR;
	out->damaged = how == LF_MP4_LIST_DAMAGED;
	return DD_OK;
}

lf_mp4_header_status lf_mp4_for_each_top_level_box(lf_file* f, lf_mp4_box_visitor visit, void* ctx)
{
	uint64_t pos = 0;

	for (;;)
	{
		lf_mp4_box b;
		const lf_mp4_header_status status = lf_mp4_read_box(f, pos, f->size, &b);

		if (!lf_file_ok(f))
		{
			return LF_MP4_HEADER_NONE;
		}
		if (status != LF_MP4_HEADER_BOX)
		{
			return status;
		}

		visit(ctx, &b);
		pos = lf_mp4_box_end(&b);
	}
}

/* The top-level boxes an update needs, kept in arena. */
typedef struct mp4_top_build
{
	dd_arena* arena;
	lf_mp4_box_list* out;
	size_t cap;
	bool failed;
} mp4_top_build;

static void mp4_top_visit(void* ctx, const lf_mp4_box* b)
{
	mp4_top_build* build = (mp4_top_build*)ctx;
	lf_mp4_box* slot = (lf_mp4_box*)lf_draft_push(build->arena, (void**)&build->out->boxes, &build->out->count,
	                                              &build->cap, sizeof *slot, _Alignof(lf_mp4_box));
	if (slot == NULL)
	{
		build->failed = true;
		return;
	}
	*slot = *b;
}

dd_status lf_mp4_top_level_boxes(lf_file* f, dd_arena* arena, lf_mp4_box_list* out, dd_error* error)
{
	mp4_top_build build;
	lf_mp4_header_status status;

	memset(out, 0, sizeof *out);
	memset(&build, 0, sizeof build);
	build.arena = arena;
	build.out = out;

	status = lf_mp4_for_each_top_level_box(f, mp4_top_visit, &build);
	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	if (build.failed)
	{
		return DD_LIMIT;
	}

	if (status == LF_MP4_HEADER_CUT)
	{
		return lf_fail(error, DD_MALFORMED, "an MP4 box header runs past the end of the file");
	}
	if (status == LF_MP4_HEADER_DAMAGED)
	{
		return lf_fail(error, DD_MALFORMED, "an MP4 box runs past the end of the file");
	}
	return DD_OK;
}

bool lf_mp4_is_xmp_uuid(lf_file* f, const lf_mp4_box* b)
{
	dd_view_u8 id;

	if (b->type != LF_MP4_UUID || b->size < b->header + 16u)
	{
		return false;
	}
	id = lf_file_view(f, lf_mp4_box_payload(b), 16);
	return id.len == 16 && memcmp(id.p, lf_mp4_xmp_uuid, sizeof lf_mp4_xmp_uuid) == 0;
}

bool lf_mp4_is_quicktime(lf_file* f, const lf_mp4_box* first_ftyp)
{
	if (first_ftyp == NULL || first_ftyp->size < first_ftyp->header + 4u)
	{
		return true;
	}
	return lf_file_be32(f, lf_mp4_box_payload(first_ftyp)) == LF_MP4_QT_BRAND;
}

/* The first XMP_ box in a movie's first user data box: the box is found, or not, and a damaged list is an error. */
typedef struct mp4_xmp_find
{
	bool found;
	lf_mp4_box box;
} mp4_xmp_find;

static void mp4_xmp_visit(void* ctx, const lf_mp4_box* b)
{
	mp4_xmp_find* find = (mp4_xmp_find*)ctx;
	if (!find->found && b->type == LF_MP4_XMP_BOX)
	{
		find->found = true;
		find->box = *b;
	}
}

dd_status lf_mp4_movie_xmp(lf_file* f, const lf_mp4_box_list* movie, dd_arena* arena, bool* found, lf_mp4_box* out,
                           dd_error* error)
{
	mp4_xmp_find find;
	lf_mp4_list_end how;

	(void)arena;
	*found = false;
	if (movie->damaged)
	{
		return lf_fail(error, DD_MALFORMED, "an MP4 box holds a damaged child");
	}
	if (!movie->has_first_user_data)
	{
		return DD_OK;
	}

	memset(&find, 0, sizeof find);
	how = lf_mp4_for_each_box(f, lf_mp4_box_payload(&movie->first_user_data), lf_mp4_box_end(&movie->first_user_data),
	                          mp4_xmp_visit, &find);
	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	if (how == LF_MP4_LIST_DAMAGED)
	{
		return lf_fail(error, DD_MALFORMED, "an MP4 box holds a damaged child");
	}

	*found = find.found;
	if (find.found)
	{
		*out = find.box;
	}
	return DD_OK;
}

bool lf_mp4_packet_place(bool quicktime, bool has_in_movie, const lf_mp4_box* in_movie, const lf_mp4_box* in_uuid,
                         lf_byte_range* out)
{
	if (quicktime)
	{
		if (has_in_movie)
		{
			out->offset = lf_mp4_box_payload(in_movie);
			out->size = lf_mp4_box_payload_size(in_movie);
			return true;
		}
		if (in_uuid != NULL)
		{
			out->offset = lf_mp4_box_payload(in_uuid) + 16;
			out->size = lf_mp4_box_payload_size(in_uuid) - 16;
			return true;
		}
	}
	else
	{
		if (in_uuid != NULL)
		{
			out->offset = lf_mp4_box_payload(in_uuid) + 16;
			out->size = lf_mp4_box_payload_size(in_uuid) - 16;
			return true;
		}
		if (has_in_movie)
		{
			out->offset = lf_mp4_box_payload(in_movie);
			out->size = lf_mp4_box_payload_size(in_movie);
			return true;
		}
	}

	return false;
}

void lf_mp4_for_each_xtra_entry(dd_view_u8 content, lf_mp4_xtra_entry_visitor visit, void* ctx)
{
	size_t pos = 0;

	while (content.len - pos >= 12)
	{
		const uint32_t size = lf_load_be32(content.p + pos);
		const uint32_t name_length = lf_load_be32(content.p + pos + 4);
		lf_mp4_xtra_entry entry;

		if (size < 12 || size > content.len - pos)
		{
			break;
		}

		memset(&entry, 0, sizeof entry);
		entry.bytes = lf_view_u8_sub(content, pos, size);

		if (name_length > 0 && name_length <= size - 12)
		{
			entry.name = lf_string_make(content.p + pos + 8, name_length);
			entry.value_count = lf_load_be32(content.p + pos + 8 + name_length);
			entry.values = lf_view_u8_sub(content, pos + 12 + name_length, size - 12 - name_length);
		}

		visit(ctx, &entry);
		pos += size;
	}
}

void lf_mp4_for_each_xtra_value(const lf_mp4_xtra_entry* entry, lf_mp4_xtra_value_visitor visit, void* ctx)
{
	size_t pos = 0;
	uint32_t i;

	for (i = 0; i < entry->value_count && entry->values.len - pos >= 6; ++i)
	{
		const uint32_t size = lf_load_be32(entry->values.p + pos);
		lf_mp4_xtra_value value;

		if (size < 6 || size > entry->values.len - pos)
		{
			break;
		}

		value.type = lf_load_be16(entry->values.p + pos + 4);
		value.data = lf_view_u8_sub(entry->values, pos + 6, size - 6);
		visit(ctx, &value);
		pos += size;
	}
}
