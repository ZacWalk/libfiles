// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing metadata to RIFF files - WAV and AVI. The packet lives where the toolkit keeps it, in a
// `_PMX` chunk at the top of the RIFF form; title, artist, comment, copyright, date and genre go to the
// LIST INFO chunk, a WAV's title to its DISP chunk, and an AVI's original date to IDIT.
//
// Nothing that holds media moves, so an AVI's index offsets stay true. A chunk that fits is patched where
// it lies. One that grows takes the JUNK chunk after it: written inside the JUNK first, then made the
// chunk read by rewriting the eight-byte header in front of it. Otherwise it is appended at the end of
// the form, which the form's size then takes in, and only then does the old chunk become JUNK. Wherever
// the update is interrupted, the file reads whole.
//
// The scan reads an AVI's packet from the first `_PMX` after `movi` in its first form, so that is where it
// is written. It reads every INFO list in the first form and, where two give the same field, takes the one
// before `movi`; so the list edited is the last before `movi`, else the last there is, and one that has to
// move takes room before `movi` where there is some. An AVI whose first form cannot grow - one that
// continues in AVIX forms - takes only what fits. The forms and chunks are read by riff_internal.h, as the
// media scan reads them, and only from a file that stands whole.

#include "bmff_internal.h"
#include "date_internal.h"
#include "legacy.h"
#include "riff_internal.h"
#include "vocabulary_internal.h"
#include "write_internal.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The IDIT chunk's payload: "Www Mmm DD HH:MM:SS YYYY\n" and a NUL. */
enum
{
	LF_RIFF_IDIT_SIZE = 26u
};

/* After what is appended: first what makes it part of the file and what is written inside JUNK, then what makes it the
   chunk read and frees what it replaces. */
enum
{
	LF_RIFF_REVEAL = 0u,
	LF_RIFF_COMMIT = 1u
};

/* Where a chunk must lie for a planner to write its new bytes at it: anywhere, after the movie data of an AVI's first
   form, or before it. */
typedef enum riff_place
{
	RIFF_PLACE_ANYWHERE,
	RIFF_PLACE_AFTER_MOVI,
	RIFF_PLACE_BEFORE_MOVI,
} riff_place;

/* An INFO item: its id, and the whole chunk it is written as, its pad included. */
typedef struct riff_item
{
	uint32_t id;
	dd_view_u8 data;
} riff_item;

typedef struct riff_item_list
{
	riff_item* p;
	size_t len;
	size_t cap;
} riff_item_list;

/* What a planner builds the file's chunks in: the context, the layout, the first form, what is appended at the end of
   the form, and the JUNK chunks already written into. */
typedef struct riff_plan
{
	lf_plan_context* context;
	lf_file* f;
	lf_plan_builder* plan;
	dd_arena* scratch;
	const lf_riff_layout* l;
	const lf_riff_form* first;
	lf_byte_list appended;
	uint64_t* taken;
	size_t taken_count;
	size_t taken_cap;
} riff_plan;

typedef enum riff_info_kind
{
	RIFF_INFO_NONE,
	RIFF_INFO_EMPTY,
	RIFF_INFO_LIST,
} riff_info_kind;

typedef struct riff_info_change
{
	riff_info_kind kind;
	dd_view_u8 data;
} riff_info_change;

static uint32_t riff_code(const char* four)
{
	return (uint32_t)(uint8_t)four[0] | (uint32_t)(uint8_t)four[1] << 8 | (uint32_t)(uint8_t)four[2] << 16 |
	       (uint32_t)(uint8_t)four[3] << 24;
}

/* A chunk: its id, its size, then the payload and a pad byte where the payload is odd. */
static lf_byte_list make_chunk(dd_arena* arena, uint32_t id, dd_view_u8 payload)
{
	lf_byte_list out = {NULL, 0, 0};

	lf_byte_list_put_le32(arena, &out, id);
	lf_byte_list_put_le32(arena, &out, (uint32_t)payload.len);
	lf_byte_list_put(arena, &out, payload);
	if (payload.len & 1)
	{
		lf_byte_list_put_u8(arena, &out, 0);
	}
	return out;
}

/* Two decimal digits of v, as the toolkit writes a date's parts. */
static void put_two(char* out, int32_t v)
{
	out[0] = (char)('0' + v / 10 % 10);
	out[1] = (char)('0' + v % 10);
}

/* Fails the plan, unless the file has failed, which is then the cause. */
static bool fail_malformed(riff_plan* p, const char* text)
{
	if (lf_file_ok(p->f))
	{
		lf_plan_fail(p->plan, DD_MALFORMED, text);
	}
	return false;
}

static bool placeable(const riff_plan* p, riff_place where, const lf_riff_chunk* c)
{
	switch (where)
	{
	case RIFF_PLACE_ANYWHERE: return true;
	case RIFF_PLACE_AFTER_MOVI:
		return !p->l->avi || (c->start >= p->l->movi_end && c->start < lf_riff_form_data_end(p->first));
	case RIFF_PLACE_BEFORE_MOVI: return !p->l->avi || c->start < p->l->movi_end;
	}
	return false;
}

/* A same-length patch of the file's bytes: the bytes at offset become data, in step. */
static void patch(riff_plan* p, uint64_t offset, dd_view_u8 data, uint8_t step)
{
	lf_plan_add(p->plan, offset, data.len, data, step);
}

/* A chunk becomes JUNK by its id alone, so it keeps its size and what follows it stays. */
static void to_junk(riff_plan* p, const lf_riff_chunk* c)
{
	lf_byte_list id = {NULL, 0, 0};

	lf_byte_list_put_le32(p->scratch, &id, LF_RIFF_JUNK_ID);
	patch(p, c->start, lf_byte_list_view(&id), LF_RIFF_COMMIT);
}

/* The chunk after c in the first form, or null when c is the last. */
static const lf_riff_chunk* next_of(const riff_plan* p, const lf_riff_chunk* c)
{
	size_t i;

	for (i = 0; i < p->first->child_count; ++i)
	{
		if (p->first->children[i].start == c->start)
		{
			return i + 1 < p->first->child_count ? &p->first->children[i + 1] : NULL;
		}
	}
	return NULL;
}

static bool is_taken(const riff_plan* p, uint64_t start)
{
	size_t i;

	for (i = 0; i < p->taken_count; ++i)
	{
		if (p->taken[i] == start)
		{
			return true;
		}
	}
	return false;
}

/* True when the file holds exactly these bytes as the chunk, its pad included. */
static bool same_bytes(riff_plan* p, const lf_riff_chunk* c, dd_view_u8 whole)
{
	dd_view_u8 original;

	if (lf_riff_chunk_padded_size(c) != whole.len || lf_riff_chunk_end(c) > p->f->size)
	{
		return false;
	}

	original = lf_file_view(p->f, c->start, whole.len);
	if (!lf_file_ok(p->f) || original.len != whole.len)
	{
		return false;
	}
	return memcmp(original.p, whole.p, whole.len) == 0;
}

/* Writes the new chunk inside the JUNK chunk room, then makes it the chunk read with one header write: at room itself,
   or at before, the chunk in front of it, which becomes JUNK too. False when room cannot take it. */
static bool place_in_junk(riff_plan* p, const lf_riff_chunk* room, const lf_riff_chunk* before, dd_view_u8 whole)
{
	lf_byte_list body = {NULL, 0, 0};
	lf_byte_list head = {NULL, 0, 0};
	uint64_t at;
	uint64_t tail;
	uint64_t head_at;

	if (room->id != LF_RIFF_JUNK_ID || is_taken(p, room->start))
	{
		return false;
	}

	at = lf_riff_chunk_payload(room);
	if (whole.len > lf_riff_chunk_end(room) - at)
	{
		return false;
	}

	tail = lf_riff_chunk_end(room) - at - whole.len;
	if (tail != 0 && tail < 8)
	{
		return false;
	}

	lf_byte_list_put(p->scratch, &body, whole);
	if (tail != 0)
	{
		lf_byte_list_put_le32(p->scratch, &body, LF_RIFF_JUNK_ID);
		lf_byte_list_put_le32(p->scratch, &body, (uint32_t)(tail - 8));
	}
	patch(p, at, lf_byte_list_view(&body), LF_RIFF_REVEAL);

	head_at = before != NULL ? before->start : room->start;
	lf_byte_list_put_le32(p->scratch, &head, LF_RIFF_JUNK_ID);
	lf_byte_list_put_le32(p->scratch, &head, (uint32_t)(at - head_at - 8));
	patch(p, head_at, lf_byte_list_view(&head), LF_RIFF_COMMIT);

	{
		uint64_t* slot = (uint64_t*)lf_draft_push(p->scratch, (void**)&p->taken, &p->taken_count, &p->taken_cap,
		                                          sizeof *p->taken, _Alignof(uint64_t));
		if (slot == NULL)
		{
			return false;
		}
		*slot = room->start;
	}
	return true;
}

/* Puts a whole chunk - header, payload and pad - in place of old when keep accepts where it lies, otherwise in a JUNK
   chunk room accepts, otherwise at the end of the form. */
static void put(riff_plan* p, const lf_riff_chunk* old, dd_view_u8 whole, riff_place keep, riff_place room)
{
	size_t i;
	bool placed = false;

	if (old != NULL && placeable(p, keep, old))
	{
		if (lf_riff_chunk_padded_size(old) == whole.len && lf_riff_chunk_end(old) <= p->f->size)
		{
			const dd_view_u8 original = lf_file_view(p->f, old->start, whole.len);
			if (!lf_file_ok(p->f))
			{
				return;
			}
			lf_plan_changed_span(p->plan, old->start, original, whole, LF_RIFF_COMMIT);
			return;
		}

		{
			const lf_riff_chunk* next = next_of(p, old);
			if (next != NULL && placeable(p, room, next) && place_in_junk(p, next, old, whole))
			{
				return;
			}
		}
	}

	for (i = 0; i < p->first->child_count; ++i)
	{
		const lf_riff_chunk* c = &p->first->children[i];
		if (c->id == LF_RIFF_JUNK_ID && placeable(p, room, c) && place_in_junk(p, c, NULL, whole))
		{
			placed = true;
			break;
		}
	}

	if (!placed)
	{
		lf_byte_list_put(p->scratch, &p->appended, whole);
	}
	if (old != NULL)
	{
		to_junk(p, old);
	}
}

/* A field an edit sets in the LIST INFO chunk: the id of its item, and its text. */
typedef struct riff_info_field
{
	uint32_t id;
	dd_string value;
} riff_info_field;

static bool items_insert(riff_plan* p, riff_item_list* items, size_t at, riff_item item)
{
	riff_item* slot = (riff_item*)lf_draft_push(p->scratch, (void**)&items->p, &items->len, &items->cap,
	                                            sizeof *items->p, _Alignof(riff_item));
	if (slot == NULL)
	{
		return false;
	}
	memmove(items->p + at + 1, items->p + at, (items->len - 1 - at) * sizeof *items->p);
	items->p[at] = item;
	return true;
}

/* Removes every item of the id, keeping the others in order. */
static void items_erase(riff_item_list* items, uint32_t id)
{
	size_t i;
	size_t n = 0;

	for (i = 0; i < items->len; ++i)
	{
		if (items->p[i].id != id)
		{
			items->p[n++] = items->p[i];
		}
	}
	items->len = n;
}

/* The INFO list with the edit's fields set and the others kept as they are: none when the edit sets no field, empty
   when nothing is left. False, with the plan failed, where the chunk cannot be read or the arena refuses. */
static bool updated_info(riff_plan* p, const lf_riff_chunk* existing, const lf_legacy_edits* e, riff_info_change* out)
{
	dd_arena* scratch = p->scratch;
	riff_info_field fields[6];
	size_t field_count = 0;
	char year_text[16];
	riff_item_list items = {NULL, 0, 0};
	size_t i;

	out->kind = RIFF_INFO_NONE;
	out->data = lf_view_u8_make(NULL, 0);

	if (e->has_title)
	{
		fields[field_count].id = riff_code(LF_INFO_TITLE);
		fields[field_count++].value = e->title;
	}
	if (e->has_artist)
	{
		fields[field_count].id = riff_code(LF_INFO_ARTIST);
		fields[field_count++].value = e->artist;
	}
	if (e->has_comment)
	{
		fields[field_count].id = riff_code(LF_INFO_COMMENT);
		fields[field_count++].value = e->comment;
	}
	if (e->has_copyright)
	{
		fields[field_count].id = riff_code(LF_INFO_COPYRIGHT);
		fields[field_count++].value = e->copyright;
	}
	if (e->has_genre)
	{
		fields[field_count].id = riff_code(LF_INFO_GENRE);
		fields[field_count++].value = e->genre;
	}
	if (e->has_date_digitized)
	{
		fields[field_count].id = riff_code(LF_INFO_CREATED);
		fields[field_count++].value = e->date_digitized;
	}
	else if (e->has_year)
	{
		snprintf(year_text, sizeof year_text, "%" PRId32, e->year);
		fields[field_count].id = riff_code(LF_INFO_CREATED);
		fields[field_count++].value = dd_string_cstr(year_text);
	}

	if (field_count == 0)
	{
		return true;
	}

	if (existing != NULL && existing->size >= 4)
	{
		lf_riff_chunk* children = NULL;
		size_t count = 0;

		if (!lf_riff_parse_children(p->f, lf_riff_chunk_payload(existing) + 4,
		                            lf_riff_chunk_payload(existing) + existing->size, scratch, &children, &count))
		{
			return fail_malformed(p, "a RIFF chunk runs past the end of its form");
		}

		for (i = 0; i < count; ++i)
		{
			const lf_riff_chunk* c = &children[i];
			const dd_view_u8 copy = lf_file_copy(p->f, c->start, 8 + (size_t)c->size, scratch);
			lf_byte_list item = {NULL, 0, 0};
			riff_item entry;

			if (!lf_file_ok(p->f))
			{
				return false;
			}

			lf_byte_list_put(scratch, &item, copy);
			if (c->size & 1)
			{
				lf_byte_list_put_u8(scratch, &item, 0);
			}
			entry.id = c->id;
			entry.data = lf_byte_list_view(&item);
			if (!items_insert(p, &items, items.len, entry))
			{
				return false;
			}
		}
	}

	for (i = 0; i < field_count; ++i)
	{
		const uint32_t id = fields[i].id;
		size_t at = items.len;
		size_t k;
		lf_byte_list text = {NULL, 0, 0};
		lf_byte_list whole = {NULL, 0, 0};
		riff_item entry;

		/* The first item of the id is where the new one goes: the others of the id are replaced by it. */
		for (k = 0; k < items.len; ++k)
		{
			if (items.p[k].id == id)
			{
				at = k;
				break;
			}
		}
		items_erase(&items, id);

		if (fields[i].value.len == 0)
		{
			continue;
		}

		lf_byte_list_put(scratch, &text, dd_string_bytes(fields[i].value));
		lf_byte_list_put_u8(scratch, &text, 0);
		whole = make_chunk(scratch, id, lf_byte_list_view(&text));

		if (at > items.len)
		{
			at = items.len;
		}
		entry.id = id;
		entry.data = lf_byte_list_view(&whole);
		if (!items_insert(p, &items, at, entry))
		{
			return false;
		}
	}

	if (lf_plan_refused(p->context))
	{
		return false;
	}

	if (items.len == 0)
	{
		out->kind = RIFF_INFO_EMPTY;
		return true;
	}

	{
		lf_byte_list payload = {NULL, 0, 0};
		lf_byte_list list;

		lf_byte_list_put_le32(scratch, &payload, LF_RIFF_INFO_TYPE);
		for (i = 0; i < items.len; ++i)
		{
			lf_byte_list_put(scratch, &payload, items.p[i].data);
		}
		list = make_chunk(scratch, LF_RIFF_LIST_ID, lf_byte_list_view(&payload));

		out->kind = RIFF_INFO_LIST;
		out->data = lf_byte_list_view(&list);
	}
	return !lf_plan_refused(p->context);
}

/* The IDIT text for a date, as the toolkit writes it: "Www Mmm DD HH:MM:SS YYYY\n" and a NUL. False when the date is not
   one IDIT holds. */
static bool idit_text(dd_arena* arena, dd_string xmp_date, lf_byte_list* out)
{
	static const char* const months[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
	                                       "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
	static const char* const days[7] = {"Thu", "Fri", "Sat", "Sun", "Mon", "Tue", "Wed"};
	lf_date d;
	lf_date day_only;
	int64_t since_1970;
	size_t weekday;
	char text[40];
	int head;
	int tail;
	size_t n;

	if (!lf_parse_xmp_date(xmp_date, &d) || d.year < 1800 || d.year > 3999 || d.month < 1 || d.month > 12 ||
	    d.day < 1 || d.day > 31)
	{
		return false;
	}

	day_only = d;
	day_only.hour = 0;
	day_only.minute = 0;
	day_only.second = 0;
	day_only.zone = LF_TIME_ZONE_UNSTATED;
	since_1970 = lf_seconds_since(1970, &day_only) / 86400;
	weekday = (size_t)(((since_1970 % 7) + 7) % 7);

	head = snprintf(text, sizeof text, "%s %s ", days[weekday], months[d.month - 1]);
	if (head < 0)
	{
		return false;
	}
	n = (size_t)head;
	put_two(text + n, d.day);
	n += 2;
	text[n++] = ' ';
	put_two(text + n, d.hour);
	n += 2;
	text[n++] = ':';
	put_two(text + n, d.minute);
	n += 2;
	text[n++] = ':';
	put_two(text + n, d.second);
	n += 2;
	tail = snprintf(text + n, sizeof text - n, " %" PRId32 "\n", d.year);
	if (tail < 0)
	{
		return false;
	}
	n += (size_t)tail;
	if (n != (size_t)LF_RIFF_IDIT_SIZE - 1)
	{
		return false;
	}

	lf_byte_list_put(arena, out, dd_string_bytes(dd_string_make((const uint8_t*)text, n)));
	lf_byte_list_put_u8(arena, out, 0);
	return true;
}

/* The layout the writer takes. False, with the plan failed, when the file is not whole: the layout's fault says why. */
static bool read_layout(lf_plan_context* context, lf_riff_layout* l)
{
	const dd_status status = lf_riff_read_layout(context->file, context->scratch, l);

	if (status == DD_OK && l->fault == NULL)
	{
		return true;
	}
	if (lf_file_ok(context->file))
	{
		lf_plan_fail(context->plan, status != DD_OK ? status : DD_MALFORMED,
		             l->fault != NULL ? l->fault : "the RIFF file cannot be read whole");
	}
	return false;
}

bool lf_is_riff_media(dd_view_u8 head)
{
	uint32_t type;

	if (head.len < 12 || lf_load_le32(head.p) != LF_RIFF_RIFF_ID)
	{
		return false;
	}
	type = lf_load_le32(head.p + 8);
	return type == LF_RIFF_WAVE_TYPE || type == LF_RIFF_AVI_TYPE;
}

void lf_read_riff_packet(lf_file* f, dd_arena* arena, lf_packet_reading* out)
{
	lf_riff_layout l;

	out->packet = lf_view_u8_make(NULL, 0);
	out->readable = false;

	if (lf_riff_read_layout(f, arena, &l) != DD_OK || l.fault != NULL)
	{
		return;
	}

	out->packet = lf_riff_read_current_packet(f, &l, arena);
	out->readable = true;
}

/* The AIFF chunk at pos, of a form that ends at end, as the reader walks them: its id, its size, and whether it runs
   past end. */
typedef struct aiff_chunk
{
	uint64_t start;
	uint32_t id;
	uint32_t size;
	bool cut;
} aiff_chunk;

void lf_read_aiff_packet(lf_file* f, dd_arena* arena, lf_packet_reading* out)
{
	const uint32_t form_size = lf_file_be32(f, 4);
	const bool form_cut = form_size < 4 || form_size > f->size - 8;
	const uint64_t end = form_cut ? f->size : 8 + (uint64_t)form_size;
	const uint32_t appl_id = 0x4150504Cu /* APPL */;
	const uint32_t xmp_signature = 0x584D5020u /* XMP  */;
	bool has_packet = false;
	aiff_chunk packet = {0, 0, 0, false};
	uint64_t pos = 12;

	out->packet = lf_view_u8_make(NULL, 0);
	out->readable = false;
	if (!lf_file_ok(f))
	{
		return;
	}

	/* The toolkit's packet: an APPL chunk signed "XMP ", whole. Of several, the toolkit reads the last. */
	while (end > pos && end - pos >= 8)
	{
		aiff_chunk c;
		bool is_packet;

		c.start = pos;
		c.id = lf_file_be32(f, pos);
		c.size = lf_file_be32(f, pos + 4);
		c.cut = c.size > end - pos - 8;
		if (!lf_file_ok(f))
		{
			return;
		}

		is_packet = c.id == appl_id && !c.cut && c.size >= 4 && lf_file_be32(f, c.start + 8) == xmp_signature;
		if (!lf_file_ok(f))
		{
			return;
		}
		if (is_packet)
		{
			packet = c;
			has_packet = true;
		}
		if (c.cut)
		{
			break;
		}
		pos = c.start + 8 + c.size + (c.size & 1);
	}

	if (has_packet)
	{
		dd_view_u8 copy = lf_file_copy(f, packet.start + 12, (size_t)packet.size - 4, arena);
		size_t n = copy.len;

		if (!lf_file_ok(f))
		{
			return;
		}
		while (n > 0 && copy.p[n - 1] == 0)
		{
			--n;
		}
		out->packet = lf_view_u8_sub(copy, 0, n);
	}

	out->readable = true;
}

void lf_plan_riff(lf_plan_context* context)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const lf_metadata_update* update = context->update;
	lf_riff_layout l;
	riff_plan p;
	const lf_riff_form* first;
	size_t ci;
	size_t fi;

	memset(&p, 0, sizeof p);
	if (!read_layout(context, &l))
	{
		return;
	}
	if (l.form_count == 0)
	{
		lf_plan_fail(plan, DD_MALFORMED, "the RIFF file has no form");
		return;
	}

	first = &l.forms[0];
	p.context = context;
	p.f = f;
	p.plan = plan;
	p.scratch = scratch;
	p.l = &l;
	p.first = first;

	/* The packet, and any stale copy beside it. */
	if (update->xmp != NULL)
	{
		const lf_riff_chunk* current = lf_riff_current_packet(&l);
		const bool current_after = current != NULL && placeable(&p, RIFF_PLACE_AFTER_MOVI, current);
		const uint64_t old_length = current_after ? current->size : 0;
		dd_view_u8 packet;

		if (!lf_plan_packet(context, update->xmp, old_length, &packet))
		{
			return;
		}

		if (current_after && packet.len == old_length)
		{
			patch(&p, lf_riff_chunk_payload(current), packet, LF_RIFF_COMMIT);
		}
		else
		{
			lf_byte_list payload = {NULL, 0, 0};
			lf_byte_list whole;

			lf_byte_list_put(scratch, &payload, packet);
			if (payload.len & 1)
			{
				lf_byte_list_put_u8(scratch, &payload, ' ');
			}
			whole = make_chunk(scratch, LF_RIFF_PMX_ID, lf_byte_list_view(&payload));
			if (lf_plan_refused(context))
			{
				return;
			}

			put(&p, current, lf_byte_list_view(&whole), RIFF_PLACE_AFTER_MOVI, RIFF_PLACE_AFTER_MOVI);
		}

		for (fi = 0; fi < l.form_count; ++fi)
		{
			for (ci = 0; ci < l.forms[fi].child_count; ++ci)
			{
				const lf_riff_chunk* c = &l.forms[fi].children[ci];
				if (c->id == LF_RIFF_PMX_ID && c != current)
				{
					to_junk(&p, c);
				}
			}
		}
	}

	/* LIST INFO: the list whose fields the scan reads over any other's - an AVI's last before `movi`, else the last in
	   the form. */
	{
		const lf_riff_chunk* info = NULL;
		riff_info_change change;

		for (ci = 0; ci < first->child_count; ++ci)
		{
			const lf_riff_chunk* c = &first->children[ci];
			if (c->id != LF_RIFF_LIST_ID || c->type != LF_RIFF_INFO_TYPE)
			{
				continue;
			}
			if (info == NULL || !l.avi || placeable(&p, RIFF_PLACE_BEFORE_MOVI, c) ||
			    !placeable(&p, RIFF_PLACE_BEFORE_MOVI, info))
			{
				info = c;
			}
		}

		if (!updated_info(&p, info, &update->legacy, &change))
		{
			return;
		}

		if (change.kind == RIFF_INFO_EMPTY)
		{
			if (info != NULL)
			{
				to_junk(&p, info);
			}
		}
		else if (change.kind == RIFF_INFO_LIST)
		{
			/* An INFO list that has to move takes a JUNK chunk before an AVI's `movi` where one has room, where its
			   fields go on winning over a list after `movi`; else it goes to the end of the form. */
			if (info == NULL || !same_bytes(&p, info, change.data))
			{
				put(&p, info, change.data, RIFF_PLACE_ANYWHERE, RIFF_PLACE_BEFORE_MOVI);
			}
		}
	}

	/* A WAV's DISP title, where the file has one. */
	if (!l.avi && update->legacy.has_title)
	{
		const lf_riff_chunk* disp = NULL;

		for (ci = 0; ci < first->child_count; ++ci)
		{
			const lf_riff_chunk* c = &first->children[ci];
			if (c->id == LF_RIFF_DISP_ID && c->size >= 4 && lf_file_le32(f, lf_riff_chunk_payload(c)) == 1)
			{
				disp = c;
			}
		}
		if (!lf_file_ok(f))
		{
			return;
		}

		if (disp != NULL)
		{
			if (update->legacy.title.len == 0)
			{
				to_junk(&p, disp);
			}
			else
			{
				lf_byte_list payload = {NULL, 0, 0};
				lf_byte_list text = {NULL, 0, 0};
				lf_byte_list whole;

				lf_byte_list_put_le32(scratch, &payload, 1);
				lf_byte_list_put(scratch, &text, dd_string_bytes(update->legacy.title));
				lf_byte_list_put_u8(scratch, &text, 0);
				lf_byte_list_put(scratch, &payload, lf_byte_list_view(&text));
				whole = make_chunk(scratch, LF_RIFF_DISP_ID, lf_byte_list_view(&payload));
				if (lf_plan_refused(context))
				{
					return;
				}

				if (!same_bytes(&p, disp, lf_byte_list_view(&whole)))
				{
					put(&p, disp, lf_byte_list_view(&whole), RIFF_PLACE_ANYWHERE, RIFF_PLACE_ANYWHERE);
				}
			}
		}
	}

	/* An AVI's IDIT original date, where the file has one. */
	if (l.avi && update->legacy.has_date_original)
	{
		for (ci = 0; ci < first->child_count; ++ci)
		{
			const lf_riff_chunk* c = &first->children[ci];
			lf_riff_chunk* kids = NULL;
			size_t count = 0;
			size_t k;

			if (c->id != LF_RIFF_LIST_ID || c->type != LF_RIFF_HDRL_TYPE)
			{
				continue;
			}

			if (!lf_riff_parse_children(f, lf_riff_chunk_payload(c) + 4, lf_riff_chunk_payload(c) + c->size, scratch,
			                            &kids, &count))
			{
				lf_plan_fail(plan, DD_MALFORMED, "a RIFF chunk runs past the end of its form");
				return;
			}

			for (k = 0; k < count; ++k)
			{
				const lf_riff_chunk* h = &kids[k];
				lf_byte_list text = {NULL, 0, 0};
				dd_view_u8 original;

				if (h->id != LF_RIFF_IDIT_ID || h->size != LF_RIFF_IDIT_SIZE)
				{
					continue;
				}
				{
					const bool idit_ok = idit_text(scratch, update->legacy.date_original, &text);
					if (lf_plan_refused(context))
					{
						return;
					}
					if (!idit_ok)
					{
						continue;
					}
				}

				original = lf_file_view(f, lf_riff_chunk_payload(h), LF_RIFF_IDIT_SIZE);
				if (!lf_file_ok(f))
				{
					return;
				}
				if (original.len != LF_RIFF_IDIT_SIZE || memcmp(original.p, text.p, LF_RIFF_IDIT_SIZE) != 0)
				{
					patch(&p, lf_riff_chunk_payload(h), lf_byte_list_view(&text), LF_RIFF_COMMIT);
				}
			}
		}
	}

	if (p.appended.len == 0)
	{
		return;
	}

	/* Appended at the end of the first form, which takes it in once it is written. */
	{
		const uint64_t data_end = lf_riff_form_data_end(first);
		const uint64_t aligned = data_end + (data_end & 1);
		const uint64_t insert_at = aligned <= f->size ? aligned : data_end;
		lf_byte_list appended = {NULL, 0, 0};
		uint64_t form_size;
		lf_byte_list size = {NULL, 0, 0};

		if (l.form_count > 1)
		{
			lf_plan_fail(plan, DD_MALFORMED,
			             "the AVI continues in further forms, so its first cannot grow to take the metadata");
			return;
		}
		if (insert_at & 1)
		{
			lf_byte_list_put_u8(scratch, &appended, 0);
		}
		lf_byte_list_put(scratch, &appended, lf_byte_list_view(&p.appended));
		if (lf_plan_refused(context))
		{
			return;
		}

		form_size = insert_at + appended.len - first->header.start - 8;
		if (form_size > 0xFFFFFFFFu)
		{
			lf_plan_fail(plan, DD_MALFORMED, "the RIFF form would grow past 4 GB");
			return;
		}

		lf_byte_list_put_le32(scratch, &size, (uint32_t)form_size);
		patch(&p, first->header.start + 4, lf_byte_list_view(&size), LF_RIFF_REVEAL);
		lf_plan_add(plan, insert_at, 0, lf_byte_list_view(&appended), LF_RIFF_REVEAL);
	}
}
