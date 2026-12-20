// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing metadata to ISO base media (MP4, M4A, M4V, 3GP) and QuickTime files without moving
// their media. The packet lives where the toolkit keeps it: a top-level XMP 'uuid' box in an ISO file,
// moov/udta/XMP_ in a QuickTime one. Tags and rating also go to the Xtra box Windows reads, a copyright
// to ISO cprt, a created date to the movie header.
//
// An update is patched into the live file, so wherever it is interrupted the file must still read
// whole. What fits is patched where it lies: the movie's user data keeps free space for its boxes to
// grow into, so the movie box keeps its size. A box that does not fit is written whole at the end of
// the file, then made part of it, and only then does the box it replaces become free space. Chunk
// offsets never change, and no update copies the media.
//
// Readers take the first movie box and the last XMP uuid box, as FFmpeg does; an interrupted update
// can leave more of either, and the next update frees them. The boxes are read through
// mp4_internal.h, which the media scan reads them through too.

#include "date_internal.h"
#include "legacy.h"
#include "mp4_internal.h"
#include "result_internal.h"
#include "text_internal.h"
#include "vocabulary_internal.h"
#include "write_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The free space a movie's user data is given when the movie box moves, for later edits to grow into: room for the
   packet to take its padding again, and for tags. */
enum
{
	LF_MP4_USER_DATA_ROOM = 4096u
};

/* The order of the patches, after what is appended: first what makes the appended boxes part of the file, then what
   makes them the ones read and frees the boxes they replace. */
enum
{
	LF_MP4_REVEAL = 0u,
	LF_MP4_COMMIT = 1u
};

/* A box held whole, header included, so what is not edited is written back byte for byte. */
typedef struct mp4_raw_box
{
	uint32_t type;
	lf_byte_list raw;
} mp4_raw_box;

typedef struct mp4_raw_list
{
	mp4_raw_box* p;
	size_t len;
	size_t cap;
} mp4_raw_list;

typedef struct mp4_index_list
{
	size_t* p;
	size_t len;
	size_t cap;
} mp4_index_list;

/* The movie box, with its user data open for editing. The user data's free space is held as a size rather than as
   boxes: written back, the user data's boxes come first and whatever space is left over follows as one free box. */
typedef struct mp4_movie
{
	size_t header;
	mp4_raw_list children;
	bool terminator;

	bool has_udta_at;
	size_t udta_at;
	bool udta_in_file;
	mp4_raw_list user_data;
	bool user_data_terminator;
	/* The user data's payload as the file holds it, free space included. */
	uint64_t user_data_space;

	bool user_data_changed;
	/* A child other than the user data changed, keeping its size. */
	bool children_changed;
} mp4_movie;

/* The top-level structure of the file as an update reads it: its boxes, whether it is QuickTime, the first movie box,
   and the movie boxes after it and the XMP uuid boxes, as indexes into the boxes. */
typedef struct mp4_layout
{
	lf_mp4_box_list top;
	bool quicktime;
	size_t moov_at;
	mp4_index_list later_moovs;
	mp4_index_list xmp_uuids;
} mp4_layout;

static uint32_t mp4_header_size(const mp4_raw_box* b)
{
	return b->raw.len >= 4 && lf_load_be32(b->raw.p) == 1 ? 16u : 8u;
}

/* Fails the plan with the status and text, unless the file has failed, which is then the cause. */
static bool fail_with(lf_plan_context* context, dd_status status, const char* text)
{
	if (lf_file_ok(context->file))
	{
		lf_plan_fail(context->plan, status, text);
	}
	return false;
}

/* A box with an eight-byte header, or with the sixteen-byte one when asked for or needed. */
static void put_box(dd_arena* arena, lf_byte_list* out, uint32_t type, dd_view_u8 payload, uint32_t header)
{
	if (header == 8 && UINT64_C(8) + payload.len <= 0xFFFFFFFFu)
	{
		lf_byte_list_put_be32(arena, out, (uint32_t)(8 + payload.len));
		lf_byte_list_put_be32(arena, out, type);
	}
	else
	{
		const uint64_t size = UINT64_C(16) + payload.len;
		lf_byte_list_put_be32(arena, out, 1);
		lf_byte_list_put_be32(arena, out, type);
		lf_byte_list_put_be32(arena, out, (uint32_t)(size >> 32));
		lf_byte_list_put_be32(arena, out, (uint32_t)size);
	}
	lf_byte_list_put(arena, out, payload);
}

/* A box as a list of its own. */
static lf_byte_list make_box(dd_arena* arena, uint32_t type, dd_view_u8 payload, uint32_t header)
{
	lf_byte_list out = {NULL, 0, 0};
	put_box(arena, &out, type, payload, header);
	return out;
}

/* The bytes of a list, as a view. */
static dd_view_u8 view_of(const lf_byte_list* list)
{
	return lf_byte_list_view(list);
}

/* Appends one list element, zeroed, and returns it; null, with the arena failed, when it refuses. */
static mp4_raw_box* push_raw(dd_arena* arena, mp4_raw_list* list)
{
	return (mp4_raw_box*)lf_draft_push(arena, (void**)&list->p, &list->len, &list->cap, sizeof *list->p,
	                                   _Alignof(mp4_raw_box));
}

static bool push_index(dd_arena* arena, mp4_index_list* list, size_t index)
{
	size_t* slot = (size_t*)lf_draft_push(arena, (void**)&list->p, &list->len, &list->cap, sizeof *list->p,
	                                      _Alignof(size_t));
	if (slot == NULL)
	{
		return false;
	}
	*slot = index;
	return true;
}

/* Patches the bytes at offset to data, in step. */
static void patch(lf_plan_builder* plan, uint64_t offset, dd_view_u8 data, uint8_t step)
{
	lf_plan_add(plan, offset, data.len, data, step);
}

/* A box becomes free space by its type alone, so it keeps its size and what follows it stays. */
static void free_box_at(lf_plan_builder* plan, uint64_t start)
{
	const uint8_t type[4] = {'f', 'r', 'e', 'e'};
	patch(plan, start + 4, lf_view_u8_make(type, 4), LF_MP4_COMMIT);
}

/* The differences between original and updated, as lf_plan_diff_patches finds them, all at the commit step: the movie's
   patches follow the appended boxes. */
static void diff_patches_commit(lf_plan_builder* plan, uint64_t offset, dd_view_u8 original, dd_view_u8 updated)
{
	const size_t first = plan->count;
	size_t i;

	lf_plan_diff_patches(plan, offset, original, updated);
	for (i = first; i < plan->count; ++i)
	{
		plan->items[i].step = LF_MP4_COMMIT;
	}
}

/* The children of a box's payload, each whole. QuickTime may end a list of them with four zero bytes. */
static bool parse_children(lf_plan_context* context, dd_view_u8 payload, mp4_raw_list* out, bool* terminator)
{
	lf_file f;
	lf_mp4_box_list list;
	dd_status status;
	size_t i;

	lf_file_init_memory(&f, payload);
	status = lf_mp4_list_boxes(&f, 0, payload.len, SIZE_MAX, context->scratch, &list);
	if (lf_plan_refused(context))
	{
		return false;
	}
	if (status != DD_OK)
	{
		return fail_with(context, status, "an MP4 box holds a damaged child");
	}
	if (list.damaged)
	{
		return fail_with(context, DD_MALFORMED, "an MP4 box holds a damaged child");
	}

	*terminator = list.terminator;
	for (i = 0; i < list.count; ++i)
	{
		const lf_mp4_box* b = &list.boxes[i];
		mp4_raw_box* slot;

		slot = push_raw(context->scratch, out);
		if (slot == NULL || lf_plan_refused(context))
		{
			return false;
		}

		slot->type = b->type;
		slot->raw.p = NULL;
		slot->raw.len = 0;
		slot->raw.cap = 0;
		lf_byte_list_put(context->scratch, &slot->raw, lf_view_u8_sub(payload, (size_t)b->start, (size_t)b->size));
		if (lf_plan_refused(context))
		{
			return false;
		}
	}
	return true;
}

static mp4_raw_box* find_raw(mp4_raw_list* list, uint32_t type)
{
	size_t i;

	for (i = 0; i < list->len; ++i)
	{
		if (list->p[i].type == type)
		{
			return &list->p[i];
		}
	}
	return NULL;
}

static bool is_free_or_skip(uint32_t type)
{
	return type == LF_MP4_FREE || type == LF_MP4_SKIP;
}

/* Opens the movie box's children and its user data, for editing. */
static bool open_movie(lf_plan_context* context, dd_view_u8 moov_bytes, size_t moov_header, mp4_movie* m)
{
	size_t i;

	memset(m, 0, sizeof *m);
	m->header = moov_header;

	if (!parse_children(context, lf_view_u8_from(moov_bytes, moov_header), &m->children, &m->terminator))
	{
		return false;
	}

	for (i = 0; i < m->children.len; ++i)
	{
		const mp4_raw_box* box = &m->children.p[i];
		size_t n = 0;
		size_t k;

		if (box->type != LF_MP4_UDTA)
		{
			continue;
		}

		m->has_udta_at = true;
		m->udta_at = i;
		m->udta_in_file = true;
		m->user_data_space = box->raw.len - mp4_header_size(box);
		if (!parse_children(context, lf_view_u8_from(view_of(&box->raw), mp4_header_size(box)), &m->user_data,
		                    &m->user_data_terminator))
		{
			return false;
		}

		/* The user data's free space and skip boxes are not kept: the space is held as a size. */
		for (k = 0; k < m->user_data.len; ++k)
		{
			if (is_free_or_skip(m->user_data.p[k].type))
			{
				continue;
			}
			m->user_data.p[n++] = m->user_data.p[k];
		}
		m->user_data.len = n;
		break;
	}
	return true;
}

/* Puts the box where the first of its type was, or at the end, and drops the others. */
static bool set_udta(lf_plan_context* context, mp4_movie* m, uint32_t type, lf_byte_list raw)
{
	mp4_raw_box* first = find_raw(&m->user_data, type);

	if (first == NULL)
	{
		mp4_raw_box* slot = push_raw(context->scratch, &m->user_data);
		if (slot == NULL || lf_plan_refused(context))
		{
			return false;
		}
		slot->type = type;
		slot->raw = raw;
	}
	else
	{
		size_t i;
		size_t n = 0;
		bool first_kept = false;

		for (i = 0; i < m->user_data.len; ++i)
		{
			mp4_raw_box* b = &m->user_data.p[i];

			if (b->type == type)
			{
				if (first_kept)
				{
					continue;
				}
				first_kept = true;
				b->raw = raw;
			}
			m->user_data.p[n++] = *b;
		}
		m->user_data.len = n;
	}

	if (!m->has_udta_at)
	{
		mp4_raw_box* slot = push_raw(context->scratch, &m->children);
		if (slot == NULL || lf_plan_refused(context))
		{
			return false;
		}
		slot->type = LF_MP4_UDTA;
		slot->raw.p = NULL;
		slot->raw.len = 0;
		slot->raw.cap = 0;
		m->udta_at = m->children.len - 1;
		m->has_udta_at = true;
	}

	m->user_data_changed = true;
	return true;
}

static void remove_udta(mp4_movie* m, uint32_t type)
{
	size_t i;
	size_t n = 0;
	size_t removed = 0;

	for (i = 0; i < m->user_data.len; ++i)
	{
		if (m->user_data.p[i].type == type)
		{
			++removed;
			continue;
		}
		m->user_data.p[n++] = m->user_data.p[i];
	}
	m->user_data.len = n;
	if (removed != 0)
	{
		m->user_data_changed = true;
	}
}

/* The bytes the user data's boxes take, free space aside. */
static uint64_t user_data_need(const mp4_movie* m)
{
	uint64_t need = m->user_data_terminator ? 4 : 0;
	size_t i;

	for (i = 0; i < m->user_data.len; ++i)
	{
		need += m->user_data.p[i].raw.len;
	}
	return need;
}

/* True when the edited user data fits the space it has, with nothing left over or with enough for a free box. */
static bool user_data_fits(const mp4_movie* m)
{
	const uint64_t need = user_data_need(m);
	return m->udta_in_file && (need == m->user_data_space || need + 8 <= m->user_data_space);
}

/* Where the user data the file holds lies in the movie box, its header included: the offsets of its start and its
   end. */
static void user_data_range(const mp4_movie* m, uint64_t* start, uint64_t* end)
{
	uint64_t at = m->header;
	size_t i;

	for (i = 0; i < m->udta_at; ++i)
	{
		at += m->children.p[i].raw.len;
	}
	*start = at;
	*end = at + m->children.p[m->udta_at].raw.len;
}

/* The movie box, its user data given space bytes when it changed. False when the space cannot hold what the user data
   takes. */
static bool serialize_movie(dd_arena* arena, const mp4_movie* m, uint64_t space, lf_byte_list* out)
{
	lf_byte_list payload = {NULL, 0, 0};
	size_t i;

	for (i = 0; i < m->children.len; ++i)
	{
		const mp4_raw_box* child = &m->children.p[i];

		if (!m->has_udta_at || i != m->udta_at || !m->user_data_changed)
		{
			lf_byte_list_put(arena, &payload, view_of(&child->raw));
			continue;
		}

		{
			lf_byte_list user = {NULL, 0, 0};
			const uint64_t need = user_data_need(m);
			size_t j;

			if (need > space)
			{
				return false;
			}

			for (j = 0; j < m->user_data.len; ++j)
			{
				const mp4_raw_box* b = &m->user_data.p[j];
				const size_t at = user.len;

				lf_byte_list_put(arena, &user, view_of(&b->raw));

				/* A box that ran to the end of the user data stops where it ends now. */
				if (b->raw.len >= 4 && lf_load_be32(b->raw.p) == 0)
				{
					lf_byte_list size = {NULL, 0, 0};

					lf_byte_list_put_be32(arena, &size, (uint32_t)b->raw.len);
					if (arena->failed)
					{
						return false;
					}
					memcpy(user.p + at, size.p, 4);
				}
			}
			if (arena->failed)
			{
				return false;
			}

			if (space - need != 0)
			{
				const uint64_t left = space - need;
				lf_byte_list room = {NULL, 0, 0};

				if (left < 8)
				{
					return false;
				}
				lf_byte_list_put_zeros(arena, &room, (size_t)(left - 8));
				put_box(arena, &user, LF_MP4_FREE, view_of(&room), 8);
			}

			if (m->user_data_terminator)
			{
				lf_byte_list_put_zeros(arena, &user, 4);
			}

			put_box(arena, &payload, LF_MP4_UDTA, view_of(&user), child->raw.len == 0 ? 8u : mp4_header_size(child));
		}
	}

	if (m->terminator)
	{
		lf_byte_list_put_zeros(arena, &payload, 4);
	}

	memset(out, 0, sizeof *out);
	put_box(arena, out, LF_MP4_MOOV, view_of(&payload), (uint32_t)m->header);
	return !arena->failed;
}

/* One Xtra entry: its size, its name's length and name, its value count, then the values. */
static void put_xtra_entry(dd_arena* arena, lf_byte_list* to, dd_string name, uint32_t count, dd_view_u8 values)
{
	lf_byte_list_put_be32(arena, to, (uint32_t)(12 + name.len + values.len));
	lf_byte_list_put_be32(arena, to, (uint32_t)name.len);
	lf_byte_list_put(arena, to, dd_string_bytes(name));
	lf_byte_list_put_be32(arena, to, count);
	lf_byte_list_put(arena, to, values);
}

typedef struct mp4_xtra_collect
{
	lf_plan_context* context;
	bool owns_category;
	bool owns_rating;
	lf_byte_list* content;
} mp4_xtra_collect;

static void visit_xtra_entry(void* ctx, const lf_mp4_xtra_entry* entry)
{
	mp4_xtra_collect* c = (mp4_xtra_collect*)ctx;
	bool owned;

	owned = (c->owns_category && dd_string_eq(entry->name, dd_string_cstr(LF_WM_CATEGORY))) ||
	        (c->owns_rating && dd_string_eq(entry->name, dd_string_cstr(LF_WM_SHARED_USER_RATING)));
	if (!owned)
	{
		lf_byte_list_put(c->context->scratch, c->content, entry->bytes);
	}
}

/* The Xtra box Windows Explorer and Media Player read tags and rating from. Entries the edit does not own are kept as
   they are. False, with the plan failed, where the arena refuses. */
static bool updated_xtra(lf_plan_context* context, const mp4_raw_box* existing, const lf_legacy_edits* e,
                         lf_byte_list* out, bool* has)
{
	dd_arena* scratch = context->scratch;
	const bool owns_category = e->has_keywords;
	const bool owns_rating = e->has_rating;
	lf_byte_list content = {NULL, 0, 0};
	size_t i;

	*has = false;
	if (!owns_category && !owns_rating)
	{
		return true;
	}

	if (existing != NULL)
	{
		mp4_xtra_collect collect;
		const dd_view_u8 old = lf_view_u8_from(view_of(&existing->raw), mp4_header_size(existing));

		collect.context = context;
		collect.owns_category = owns_category;
		collect.owns_rating = owns_rating;
		collect.content = &content;
		lf_mp4_for_each_xtra_entry(old, visit_xtra_entry, &collect);
	}

	if (owns_category)
	{
		lf_byte_list values = {NULL, 0, 0};
		uint32_t count = 0;

		for (i = 0; i < e->keywords.len; ++i)
		{
			const dd_string keyword = e->keywords.p[i];
			lf_byte_list text = {NULL, 0, 0};

			if (keyword.len == 0)
			{
				continue;
			}

			lf_byte_list_put(scratch, &text, lf_text_utf16le(scratch, dd_string_bytes(keyword)));
			lf_byte_list_put_u8(scratch, &text, 0);
			lf_byte_list_put_u8(scratch, &text, 0);
			lf_byte_list_put_be32(scratch, &values, (uint32_t)(6 + text.len));
			lf_byte_list_put_be16(scratch, &values, 8); /* VT_LPWSTR */
			lf_byte_list_put(scratch, &values, view_of(&text));
			++count;
		}

		if (count > 0)
		{
			put_xtra_entry(scratch, &content, dd_string_cstr(LF_WM_CATEGORY), count, view_of(&values));
		}
	}

	if (owns_rating && e->rating > 0)
	{
		lf_byte_list value = {NULL, 0, 0};

		lf_byte_list_put_be32(scratch, &value, 14);
		lf_byte_list_put_be16(scratch, &value, 19); /* VT_UI8 */
		lf_byte_list_put_le64(scratch, &value, (uint64_t)lf_percent_from_stars(e->rating));
		put_xtra_entry(scratch, &content, dd_string_cstr(LF_WM_SHARED_USER_RATING), 1, view_of(&value));
	}

	if (lf_plan_refused(context))
	{
		return false;
	}
	*out = content;
	*has = true;
	return true;
}

/* Seconds since 1904, the epoch of the movie header, for an XMP date read as UTC. False when the date is not one. */
static bool movie_seconds(dd_string xmp_date, uint64_t* out)
{
	lf_date d;
	int64_t seconds;

	if (!lf_parse_xmp_date(xmp_date, &d))
	{
		return false;
	}

	seconds = lf_seconds_since(1904, &d);
	if (seconds < 0)
	{
		return false;
	}
	*out = (uint64_t)seconds;
	return true;
}

/* The top-level boxes, the movie box and the XMP boxes of the file. Refused, with the status and text, when the file is
   not one an update can read. */
static dd_status read_layout(lf_file* f, dd_arena* arena, mp4_layout* l, dd_error* error)
{
	bool found_moov = false;
	const lf_mp4_box* first_ftyp = NULL;
	dd_status status;
	size_t i;

	memset(l, 0, sizeof *l);

	status = lf_mp4_top_level_boxes(f, arena, &l->top, error);
	if (status != DD_OK)
	{
		return status;
	}

	for (i = 0; i < l->top.count; ++i)
	{
		if (l->top.boxes[i].type == LF_MP4_FTYP)
		{
			first_ftyp = &l->top.boxes[i];
			break;
		}
	}
	l->quicktime = lf_mp4_is_quicktime(f, first_ftyp);

	for (i = 0; i < l->top.count; ++i)
	{
		const lf_mp4_box* b = &l->top.boxes[i];

		if (b->type == LF_MP4_MOOV)
		{
			if (found_moov)
			{
				if (!push_index(arena, &l->later_moovs, i))
				{
					return lf_fail(error, DD_LIMIT, "out of memory");
				}
			}
			else
			{
				l->moov_at = i;
			}
			found_moov = true;
		}
		else if (lf_mp4_is_xmp_uuid(f, b))
		{
			if (!push_index(arena, &l->xmp_uuids, i))
			{
				return lf_fail(error, DD_LIMIT, "out of memory");
			}
		}
	}

	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	if (!found_moov)
	{
		return lf_fail(error, DD_MALFORMED, "the MP4 has no movie box");
	}
	if (l->top.boxes[l->moov_at].size > LF_MP4_MAX_MOOV)
	{
		return lf_fail(error, DD_MALFORMED, "the MP4's movie box is too large to update");
	}
	return DD_OK;
}

bool lf_is_iso_media(dd_view_u8 head)
{
	uint32_t type;

	if (head.len < 8)
	{
		return false;
	}

	/* Canon's CR3 raw is ISO base media too, but a photo, and libfiles does not write raw files. */
	type = lf_load_be32(head.p + 4);
	if (type == LF_MP4_FTYP && head.len >= 12 && lf_load_be32(head.p + 8) == 0x63727820u /* crx  */)
	{
		return false;
	}

	return type == LF_MP4_FTYP || type == LF_MP4_MOOV || type == LF_MP4_MDAT || type == LF_MP4_FREE ||
	       type == LF_MP4_SKIP || type == LF_MP4_WIDE || type == LF_MP4_PNOT;
}

void lf_read_mp4_packet(lf_file* f, dd_arena* arena, lf_packet_reading* out)
{
	mp4_layout l;
	dd_error error = {DD_OK, ""};
	const lf_mp4_box* movie_box;
	const lf_mp4_box* in_uuid = NULL;
	lf_mp4_box_list movie;
	lf_mp4_box in_movie;
	lf_byte_range place;
	bool in_movie_found = false;

	out->packet = lf_view_u8_make(NULL, 0);
	out->readable = false;

	if (read_layout(f, arena, &l, &error) != DD_OK)
	{
		return;
	}

	movie_box = &l.top.boxes[l.moov_at];
	if (lf_mp4_list_boxes(f, lf_mp4_box_payload(movie_box), lf_mp4_box_end(movie_box), SIZE_MAX, arena, &movie) !=
	    DD_OK)
	{
		return;
	}
	if (lf_mp4_movie_xmp(f, &movie, arena, &in_movie_found, &in_movie, &error) != DD_OK)
	{
		return;
	}

	if (l.xmp_uuids.len != 0)
	{
		in_uuid = &l.top.boxes[l.xmp_uuids.p[l.xmp_uuids.len - 1]];
	}
	if (lf_mp4_packet_place(l.quicktime, in_movie_found, &in_movie, in_uuid, &place))
	{
		out->packet = lf_file_copy(f, place.offset, (size_t)place.size, arena);
	}

	out->readable = true;
}

void lf_plan_mp4(lf_plan_context* context)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const lf_metadata_update* update = context->update;
	mp4_layout l;
	mp4_movie m;
	dd_error error = {DD_OK, ""};
	dd_status status;
	const lf_mp4_box* mb;
	dd_view_u8 moov_bytes;
	lf_byte_list appended = {NULL, 0, 0};
	bool moov_moves;
	size_t i;

	status = read_layout(f, scratch, &l, &error);
	if (status != DD_OK)
	{
		if (lf_file_ok(f))
		{
			lf_plan_fail(plan, status, error.text);
		}
		return;
	}
	mb = &l.top.boxes[l.moov_at];

	moov_bytes = lf_file_copy(f, mb->start, (size_t)mb->size, scratch);
	if (!lf_file_ok(f))
	{
		return;
	}
	if (!open_movie(context, moov_bytes, (size_t)mb->header, &m))
	{
		return;
	}

	for (i = 0; i < l.later_moovs.len; ++i)
	{
		free_box_at(plan, l.top.boxes[l.later_moovs.p[i]].start);
	}

	/* A QuickTime packet is part of the movie; an ISO one, in its uuid box, is placed once the movie box's place is
	   known. */
	if (update->xmp != NULL)
	{
		if (l.quicktime)
		{
			const mp4_raw_box* old = find_raw(&m.user_data, LF_MP4_XMP_BOX);
			dd_view_u8 packet;
			lf_byte_list box;

			if (!lf_plan_packet(context, update->xmp, old != NULL ? old->raw.len - mp4_header_size(old) : 0, &packet))
			{
				return;
			}
			box = make_box(scratch, LF_MP4_XMP_BOX, packet, 8);
			if (lf_plan_refused(context))
			{
				return;
			}
			if (!set_udta(context, &m, LF_MP4_XMP_BOX, box))
			{
				return;
			}

			/* A packet in a uuid box would be read as well. */
			for (i = 0; i < l.xmp_uuids.len; ++i)
			{
				free_box_at(plan, l.top.boxes[l.xmp_uuids.p[i]].start);
			}
		}
		else
		{
			remove_udta(&m, LF_MP4_XMP_BOX);
		}
	}

	/* The Xtra box. */
	{
		const mp4_raw_box* existing = find_raw(&m.user_data, LF_MP4_XTRA);
		lf_byte_list content = {NULL, 0, 0};
		bool has = false;

		if (!updated_xtra(context, existing, &update->legacy, &content, &has))
		{
			return;
		}
		if (has)
		{
			const mp4_raw_box* old = find_raw(&m.user_data, LF_MP4_XTRA);
			bool same = false;

			if (old != NULL)
			{
				const dd_view_u8 body = lf_view_u8_from(view_of(&old->raw), mp4_header_size(old));
				same = body.len == content.len && (content.len == 0 || memcmp(body.p, content.p, content.len) == 0);
			}

			if (!same)
			{
				if (content.len == 0)
				{
					remove_udta(&m, LF_MP4_XTRA);
				}
				else
				{
					const lf_byte_list box = make_box(scratch, LF_MP4_XTRA, view_of(&content), 8);
					if (lf_plan_refused(context))
					{
						return;
					}
					if (!set_udta(context, &m, LF_MP4_XTRA, box))
					{
						return;
					}
				}
			}
		}
	}

	/* The ISO copyright, where the file has user data for it to join. */
	if (update->legacy.has_copyright && m.has_udta_at)
	{
		remove_udta(&m, LF_MP4_CPRT);

		if (update->legacy.copyright.len != 0)
		{
			lf_byte_list payload = {NULL, 0, 0};
			lf_byte_list box;

			/* The version and flags, then the language 'und', as ISO writes it. */
			lf_byte_list_put(scratch, &payload, lf_view_u8_make((const uint8_t*)"\0\0\0\0\x55\xC4", 6));
			lf_byte_list_put(scratch, &payload, dd_string_bytes(update->legacy.copyright));
			lf_byte_list_put_u8(scratch, &payload, 0);
			box = make_box(scratch, LF_MP4_CPRT, view_of(&payload), 8);
			if (lf_plan_refused(context))
			{
				return;
			}
			if (!set_udta(context, &m, LF_MP4_CPRT, box))
			{
				return;
			}
		}
	}

	/* The created date, in the movie header. */
	if (update->legacy.has_date_digitized)
	{
		uint64_t seconds;

		if (movie_seconds(update->legacy.date_digitized, &seconds))
		{
			mp4_raw_box* header_box = find_raw(&m.children, LF_MP4_MVHD);

			if (header_box != NULL)
			{
				lf_byte_list* raw = &header_box->raw;
				const size_t at = mp4_header_size(header_box);

				if (raw->len >= at + 12 && raw->p[at] == 0 && seconds <= 0xFFFFFFFFu)
				{
					raw->p[at + 4] = (uint8_t)(seconds >> 24);
					raw->p[at + 5] = (uint8_t)(seconds >> 16);
					raw->p[at + 6] = (uint8_t)(seconds >> 8);
					raw->p[at + 7] = (uint8_t)seconds;
					m.children_changed = true;
				}
				else if (raw->len >= at + 20 && raw->p[at] == 1)
				{
					const uint32_t hi = (uint32_t)(seconds >> 32);
					const uint32_t lo = (uint32_t)seconds;

					raw->p[at + 4] = (uint8_t)(hi >> 24);
					raw->p[at + 5] = (uint8_t)(hi >> 16);
					raw->p[at + 6] = (uint8_t)(hi >> 8);
					raw->p[at + 7] = (uint8_t)hi;
					raw->p[at + 8] = (uint8_t)(lo >> 24);
					raw->p[at + 9] = (uint8_t)(lo >> 16);
					raw->p[at + 10] = (uint8_t)(lo >> 8);
					raw->p[at + 11] = (uint8_t)lo;
					m.children_changed = true;
				}
			}
		}
	}

	moov_moves = m.user_data_changed && !user_data_fits(&m);

	if (moov_moves)
	{
		/* Written whole at the end of the file, with room for later edits to grow into. */
		lf_byte_list updated = {NULL, 0, 0};

		if (!serialize_movie(scratch, &m, user_data_need(&m) + LF_MP4_USER_DATA_ROOM, &updated))
		{
			if (!lf_plan_refused(context))
			{
				lf_plan_fail(plan, DD_MALFORMED, "the MP4's user data cannot be laid out");
			}
			return;
		}
		lf_byte_list_put(scratch, &appended, view_of(&updated));
		free_box_at(plan, mb->start);
	}
	else if (m.user_data_changed || m.children_changed)
	{
		/* The same size, so nothing in the movie box moves but the user data's boxes. A size field of zero stays zero,
		   so what is appended is revealed by one patch alone. */
		lf_byte_list updated = {NULL, 0, 0};
		uint64_t u0 = moov_bytes.len;
		uint64_t u1 = moov_bytes.len;

		if (!serialize_movie(scratch, &m, m.user_data_space, &updated))
		{
			if (!lf_plan_refused(context))
			{
				lf_plan_fail(plan, DD_MALFORMED, "the MP4's user data cannot be laid out");
			}
			return;
		}
		if (m.user_data_changed)
		{
			user_data_range(&m, &u0, &u1);
		}
		if (lf_plan_refused(context))
		{
			return;
		}

		memcpy(updated.p, moov_bytes.p, mb->header);

		diff_patches_commit(plan, mb->start, lf_view_u8_sub(moov_bytes, 0, (size_t)u0),
		                    lf_view_u8_sub(view_of(&updated), 0, (size_t)u0));
		lf_plan_changed_span(plan, mb->start + u0, lf_view_u8_sub(moov_bytes, (size_t)u0, (size_t)(u1 - u0)),
		                     lf_view_u8_sub(view_of(&updated), (size_t)u0, (size_t)(u1 - u0)), LF_MP4_COMMIT);
		diff_patches_commit(plan, mb->start + u1, lf_view_u8_from(moov_bytes, (size_t)u1),
		                    lf_view_u8_from(view_of(&updated), (size_t)u1));
	}

	/* An ISO packet's uuid box. FFmpeg reads none that comes before the movie box, so the packet is written where it
	   lies only when it fits there and follows a movie box that stays; otherwise it is appended after everything, the
	   movie box included. */
	if (!l.quicktime)
	{
		const lf_mp4_box* current = l.xmp_uuids.len != 0 ? &l.top.boxes[l.xmp_uuids.p[l.xmp_uuids.len - 1]] : NULL;
		const bool follows_movie = current != NULL && current->start > mb->start;

		if (update->xmp != NULL)
		{
			const uint64_t old_length = current != NULL ? current->size - current->header - 16 : 0;
			const bool stays = follows_movie && !moov_moves;
			dd_view_u8 packet;

			if (!lf_plan_packet(context, update->xmp, stays ? old_length : 0, &packet))
			{
				return;
			}

			if (stays && packet.len == old_length)
			{
				patch(plan, current->start + current->header + 16, packet, LF_MP4_COMMIT);
			}
			else
			{
				lf_byte_list payload = {NULL, 0, 0};
				lf_byte_list box;

				lf_byte_list_put(scratch, &payload, lf_view_u8_make(lf_mp4_xmp_uuid, 16));
				lf_byte_list_put(scratch, &payload, packet);
				box = make_box(scratch, LF_MP4_UUID, view_of(&payload), 8);
				if (lf_plan_refused(context))
				{
					return;
				}
				lf_byte_list_put(scratch, &appended, view_of(&box));
				if (current != NULL)
				{
					free_box_at(plan, current->start);
				}
			}

			/* Older packets - an interrupted update's, or another tool's - are stale, and a reader that takes the first
			   would show one. */
			for (i = 0; i < l.xmp_uuids.len; ++i)
			{
				const lf_mp4_box* b = &l.top.boxes[l.xmp_uuids.p[i]];
				if (b != current)
				{
					free_box_at(plan, b->start);
				}
			}
		}
		else if (follows_movie && moov_moves)
		{
			/* The packet the file holds follows the movie box to the end, as it is. */
			const dd_view_u8 copy = lf_file_copy(f, current->start, (size_t)current->size, scratch);
			lf_byte_list box = {NULL, 0, 0};

			if (!lf_file_ok(f))
			{
				return;
			}
			lf_byte_list_put(scratch, &box, copy);
			if (current->to_end)
			{
				lf_byte_list size = {NULL, 0, 0};

				lf_byte_list_put_be32(scratch, &size, (uint32_t)box.len);
				if (lf_plan_refused(context))
				{
					return;
				}
				memcpy(box.p, size.p, 4);
			}

			lf_byte_list_put(scratch, &appended, view_of(&box));
			free_box_at(plan, current->start);
		}
	}

	if (appended.len != 0)
	{
		const lf_mp4_box* last = &l.top.boxes[l.top.count - 1];

		if (lf_mp4_box_end(last) != f->size)
		{
			lf_plan_fail(plan, DD_MALFORMED, "the MP4 ends with bytes that are not a box");
			return;
		}

		/* A last box that runs to the end of the file would take in what follows it, so once that is written it is
		   closed where it ends now. */
		if (last->to_end)
		{
			lf_byte_list size = {NULL, 0, 0};

			if (last->size > 0xFFFFFFFFu)
			{
				lf_plan_fail(plan, DD_MALFORMED, "the MP4's last box is too large to follow");
				return;
			}
			lf_byte_list_put_be32(scratch, &size, (uint32_t)last->size);
			if (lf_plan_refused(context))
			{
				return;
			}
			patch(plan, last->start, view_of(&size), LF_MP4_REVEAL);
		}

		if (lf_plan_refused(context))
		{
			return;
		}
		lf_plan_add(plan, f->size, 0, view_of(&appended), LF_MP4_REVEAL);
	}
}
