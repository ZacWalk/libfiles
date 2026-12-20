// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing metadata to MPEG audio files - MP3, MP2 and MPA - through their ID3v2 tag. The packet
// lives where the toolkit keeps it, in a PRIV frame owned by "XMP"; the edit's other fields go to the text
// frames players read, a rating to the POPM frame Windows Media Player reads and writes.
//
// The tag keeps its version, and every frame the edit does not own is kept byte for byte. When the new
// frames fit the tag's space, the tag is patched where it lies at the size it has; otherwise the file is
// rewritten in one pass with a larger tag, given padding for the next edit. ID3v1, which readers consult
// only when there is no ID3v2 tag, is left as it is. The tag is walked by id3_internal.h as the media scan
// walks it, and a frame is known by its data as the scan decodes it, so the frames an edit replaces are the
// ones a reader takes.

#include "date_internal.h"
#include "id3_internal.h"
#include "legacy.h"
#include "text_internal.h"
#include "vocabulary_internal.h"
#include "write_internal.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The padding a rewritten tag is given for later edits, as the toolkit gives it. */
enum
{
	LF_MP3_NEW_PADDING = 2048u,
	/* The largest size the tag header's 28 bits hold. */
	LF_MP3_MAX_TAG = ((UINT64_C(1) << 28) - 1)
};

/* One frame of the tag as read: its id, the size of its header, its bytes as the file holds them, and - for the frames
   an edit owns by their data - that data as a reader decodes it: its flags' data length, unsynchronisation and
   compression undone. Empty for any other. */
typedef struct mp3_frame
{
	char id[4];
	size_t id_length;
	size_t header;
	dd_view_u8 raw;
	dd_view_u8 data;
} mp3_frame;

typedef struct mp3_tag
{
	bool present;
	uint32_t version;
	/* The frames were walked with plain sizes, as iTunes wrote ID3v2.4's, not syncsafe ones. */
	bool plain_sizes;
	/* What the tag takes at the start of the file: header, frames, padding and footer. */
	uint64_t total;
	mp3_frame* frames;
	size_t frame_count;
	size_t frame_cap;
} mp3_tag;

typedef struct mp3_writer
{
	uint32_t version;
	/* Frames are added with the sizes the tag's own frames have: a syncsafe size among plain ones past 127 bytes reads
	   as neither, and a reader loses every frame after it. */
	bool plain_sizes;
} mp3_writer;

/* What an edit's field owns: the frames named by its ids, and for a packet, a rating and a comment, those whose data
   says so. */
typedef enum mp3_owner
{
	MP3_OWNS_IDS,
	/* A PRIV frame owned by XMP. */
	MP3_OWNS_XMP,
	/* A comment without a descriptor: the one players show. */
	MP3_OWNS_COMMENT,
	/* A POPM frame owned by Windows Media Player. */
	MP3_OWNS_RATING,
} mp3_owner;

/* The fields an edit owns, each with the frames it replaces, and those it writes, concatenated in order in frames. */
typedef struct mp3_field
{
	mp3_owner owner;
	const char* ids[4];
	size_t id_count;
	lf_byte_list frames;
} mp3_field;

typedef struct mp3_field_list
{
	mp3_field* p;
	size_t len;
	size_t cap;
} mp3_field_list;

static bool fail_malformed(lf_plan_context* context, const char* text)
{
	/* A read that failed is the cause: the file's own failure is reported in its place. */
	if (lf_file_ok(context->file))
	{
		lf_plan_fail(context->plan, DD_MALFORMED, text);
	}
	return false;
}

static void append_syncsafe(dd_arena* arena, lf_byte_list* to, uint32_t v)
{
	int32_t shift;
	for (shift = 21; shift >= 0; shift -= 7)
	{
		lf_byte_list_put_u8(arena, to, (uint8_t)(v >> shift & 0x7F));
	}
}

static bool frame_named(const mp3_frame* f, const char* name)
{
	const size_t n = strlen(name);
	return f->id_length == n && memcmp(f->id, name, n) == 0;
}

static bool owned_by(const mp3_frame* f, dd_string owner)
{
	dd_view_u8 payload;
	return lf_id3_owned_payload(f->data, owner, &payload);
}

/* A comment without a descriptor: the one players show. */
static bool plain_comment(const mp3_frame* f)
{
	const dd_view_u8 b = f->data;
	dd_view_u8 d;

	if (b.len < 5)
	{
		return false;
	}

	d = lf_view_u8_from(b, 4);
	if (b.p[0] == 0 || b.p[0] == 3)
	{
		return d.p[0] == 0;
	}
	if (d.len >= 2 && d.p[0] == 0 && d.p[1] == 0)
	{
		return true;
	}
	return d.len >= 4 && ((d.p[0] == 0xFF && d.p[1] == 0xFE) || (d.p[0] == 0xFE && d.p[1] == 0xFF)) && d.p[2] == 0 &&
	       d.p[3] == 0;
}

static bool field_owns(const mp3_field* field, const mp3_frame* f)
{
	size_t i;

	switch (field->owner)
	{
	case MP3_OWNS_IDS:
		for (i = 0; i < field->id_count; ++i)
		{
			if (frame_named(f, field->ids[i]))
			{
				return true;
			}
		}
		return false;
	case MP3_OWNS_XMP: return frame_named(f, field->ids[0]) && owned_by(f, (dd_string)DD_STR("XMP"));
	case MP3_OWNS_COMMENT: return frame_named(f, field->ids[0]) && plain_comment(f);
	case MP3_OWNS_RATING: return frame_named(f, field->ids[0]) && owned_by(f, dd_string_cstr(LF_ID3_WMP_RATING_OWNER));
	}
	return false;
}

/* Walks the frames of the tag from first to its end, with the sizes given. The frames replace t's. Sets overran and
   stray as the walk ends; false when the file cannot be read or the arena refuses, which the file or the plan
   reports. */
static bool walk_frames(lf_plan_context* context, const lf_id3_header* h, uint64_t first, mp3_tag* t,
                        lf_id3_sizes sizes, bool* overran, bool* stray)
{
	lf_file* f = context->file;
	dd_arena* arena = context->scratch;
	lf_id3_frame_walker walker;
	lf_id3_frame found;
	size_t inflated = 0;

	t->frame_count = 0;
	lf_id3_walker_init(&walker, f, t->version, first, lf_id3_end(h), sizes);

	while (lf_id3_walker_next(&walker, &found))
	{
		const lf_id3_frame_layout layout = lf_id3_layout_of(h, &found);
		const bool by_data = lf_is_id3_private_frame(found.id, found.id_length) ||
		                     (found.id_length == 4 && memcmp(found.id, "POPM", 4) == 0) ||
		                     (found.id_length == 3 && memcmp(found.id, "POP", 3) == 0) ||
		                     (found.id_length == 4 && memcmp(found.id, "COMM", 4) == 0) ||
		                     (found.id_length == 3 && memcmp(found.id, "COM", 3) == 0);
		mp3_frame frame;
		mp3_frame* slot;
		bool decoded = false;
		dd_view_u8 decoded_bytes = {NULL, 0};

		memset(&frame, 0, sizeof frame);
		memcpy(frame.id, found.id, found.id_length);
		frame.id_length = found.id_length;
		frame.header = found.header_size;
		frame.raw = lf_file_copy(f, found.offset, (size_t)(found.header_size + found.size), arena);
		if (!lf_file_ok(f) || lf_plan_refused(context))
		{
			return false;
		}

		if (by_data && !(lf_id3_layout_plain(&layout) && layout.prefix == 0))
		{
			/* What a compressed frame inflates to is bounded across the whole tag, so a crafted tag cannot make a
			   reader hold more. */
			const size_t room = LF_ID3_MAX_FRAME - (inflated < LF_ID3_MAX_FRAME ? inflated : LF_ID3_MAX_FRAME);
			decoded = lf_id3_frame_data(f, &found, &layout, layout.compressed ? room : LF_ID3_MAX_FRAME, arena,
			                            &decoded_bytes);
			if (decoded && layout.compressed)
			{
				inflated += decoded_bytes.len;
			}
		}
		if (!lf_file_ok(f) || lf_plan_refused(context))
		{
			return false;
		}

		if (decoded)
		{
			frame.data = decoded_bytes;
		}
		else if (by_data)
		{
			frame.data = lf_view_u8_from(frame.raw, frame.header);
		}

		slot = (mp3_frame*)lf_draft_push(arena, (void**)&t->frames, &t->frame_count, &t->frame_cap, sizeof *t->frames,
		                                 _Alignof(mp3_frame));
		if (lf_plan_refused(context))
		{
			return false;
		}
		*slot = frame;
	}

	*overran = walker.overran;
	*stray = walker.stray;
	return lf_file_ok(context->file);
}

/* The tag at the start of the file, its frames walked. False, with the plan failed or the file's failure left to
   report, where the tag cannot be updated. */
static bool read_tag(lf_plan_context* context, mp3_tag* t)
{
	lf_file* f = context->file;
	lf_id3_header h;
	dd_view_u8 head;
	const char* fault;
	uint64_t first = 0;
	bool overran = false;
	bool stray = false;

	memset(t, 0, sizeof *t);
	t->version = 3;

	if (f->size < LF_ID3_HEADER_SIZE)
	{
		return true;
	}

	head = lf_file_view(f, 0, LF_ID3_HEADER_SIZE);
	if (!lf_file_ok(f))
	{
		return false;
	}
	if (!lf_id3_parse_header(head, &h))
	{
		return true;
	}

	t->present = true;
	t->version = h.version;

	fault = lf_id3_fault(&h, 0, f->size);
	if (!lf_id3_known_version(&h) || !h.size_syncsafe)
	{
		return fail_malformed(context, fault != NULL ? fault : "the ID3 tag cannot be read");
	}
	if (lf_id3_unsynchronised(&h))
	{
		return fail_malformed(context, "an ID3 tag with unsynchronisation cannot be updated");
	}
	if (fault != NULL)
	{
		return fail_malformed(context, fault);
	}

	t->total = lf_id3_total(&h);

	/* An extended header is skipped, and not written back: what it checks is rewritten. */
	if (!lf_id3_frames_begin(f, &h, LF_ID3_HEADER_SIZE, lf_id3_end(&h), &first))
	{
		return fail_malformed(context, LF_ID3_DAMAGED_EXTENDED_HEADER);
	}

	/* Every frame is kept, however many, so a rewrite drops none; the walk is the scan's, so the frames kept are the
	   ones the scan reads. */
	if (!walk_frames(context, &h, first, t, LF_ID3_SIZES_STANDARD, &overran, &stray))
	{
		return false;
	}
	if (lf_id3_retry_with_plain_sizes(f, 0, &h, overran || stray))
	{
		if (!walk_frames(context, &h, first, t, LF_ID3_SIZES_PLAIN, &overran, &stray))
		{
			return false;
		}
		t->plain_sizes = true;
	}
	if (!lf_file_ok(f))
	{
		return false;
	}
	if (overran)
	{
		return fail_malformed(context, LF_ID3_FRAME_OVERRAN);
	}
	return true;
}

/* A frame's text, UTF-16 with a byte order mark when it is not ASCII, as the toolkit chose. */
static bool is_ascii(dd_string text)
{
	size_t i;
	for (i = 0; i < text.len; ++i)
	{
		if (text.p[i] >= 0x80)
		{
			return false;
		}
	}
	return true;
}

static uint8_t text_encoding(dd_string text)
{
	return is_ascii(text) ? 0 : 1;
}

static void put_text(dd_arena* arena, lf_byte_list* to, dd_string text)
{
	if (is_ascii(text))
	{
		lf_byte_list_put(arena, to, dd_string_bytes(text));
	}
	else
	{
		lf_byte_list_put_u8(arena, to, 0xFF);
		lf_byte_list_put_u8(arena, to, 0xFE);
		lf_byte_list_put(arena, to, lf_text_utf16le(arena, dd_string_bytes(text)));
	}
}

static const char* writer_id(const mp3_writer* w, const char* v22, const char* v23)
{
	return w->version == 2 ? v22 : v23;
}

/* A frame with its id, its size and flags, then the body. */
static lf_byte_list frame_of(dd_arena* arena, const mp3_writer* w, const char* frame_id, dd_view_u8 body)
{
	lf_byte_list out = {NULL, 0, 0};
	const uint32_t size = (uint32_t)body.len;
	size_t i;

	for (i = 0; frame_id[i] != 0; ++i)
	{
		lf_byte_list_put_u8(arena, &out, (uint8_t)frame_id[i]);
	}

	if (w->version == 2)
	{
		lf_byte_list_put_u8(arena, &out, (uint8_t)(size >> 16));
		lf_byte_list_put_u8(arena, &out, (uint8_t)(size >> 8));
		lf_byte_list_put_u8(arena, &out, (uint8_t)size);
	}
	else
	{
		if (w->version == 3 || w->plain_sizes)
		{
			lf_byte_list_put_be32(arena, &out, size);
		}
		else
		{
			append_syncsafe(arena, &out, size);
		}
		lf_byte_list_put_u8(arena, &out, 0);
		lf_byte_list_put_u8(arena, &out, 0);
	}

	lf_byte_list_put(arena, &out, body);
	return out;
}

static lf_byte_list text_frame(dd_arena* arena, const mp3_writer* w, const char* frame_id, dd_string value)
{
	lf_byte_list body = {NULL, 0, 0};

	lf_byte_list_put_u8(arena, &body, text_encoding(value));
	put_text(arena, &body, value);
	return frame_of(arena, w, frame_id, lf_byte_list_view(&body));
}

static lf_byte_list comment_frame(dd_arena* arena, const mp3_writer* w, dd_string value)
{
	lf_byte_list body = {NULL, 0, 0};
	const uint8_t encoding = text_encoding(value);

	lf_byte_list_put_u8(arena, &body, encoding);
	lf_byte_list_put(arena, &body, dd_string_bytes((dd_string)DD_STR("eng")));
	if (encoding == 0)
	{
		lf_byte_list_put_u8(arena, &body, 0);
	}
	else
	{
		lf_byte_list_put_u8(arena, &body, 0xFF);
		lf_byte_list_put_u8(arena, &body, 0xFE);
		lf_byte_list_put_u8(arena, &body, 0);
		lf_byte_list_put_u8(arena, &body, 0);
	}
	put_text(arena, &body, value);
	return frame_of(arena, w, writer_id(w, "COM", "COMM"), lf_byte_list_view(&body));
}

/* Adds a field, with no frames yet. Null, with the plan failed, when the arena refuses. */
static mp3_field* add_field(lf_plan_context* context, mp3_field_list* fields, mp3_owner owner)
{
	mp3_field* field = (mp3_field*)lf_draft_push(context->scratch, (void**)&fields->p, &fields->len, &fields->cap,
	                                             sizeof *fields->p, _Alignof(mp3_field));
	if (lf_plan_refused(context))
	{
		return NULL;
	}
	field->owner = owner;
	return field;
}

static bool add_text_field(lf_plan_context* context, const mp3_writer* w, mp3_field_list* fields, bool has,
                           dd_string value, const char* v22, const char* v23)
{
	mp3_field* field;

	if (!has)
	{
		return true;
	}

	field = add_field(context, fields, MP3_OWNS_IDS);
	if (field == NULL)
	{
		return false;
	}
	field->ids[0] = writer_id(w, v22, v23);
	field->id_count = 1;

	if (value.len != 0)
	{
		const lf_byte_list frame = text_frame(context->scratch, w, field->ids[0], value);
		lf_byte_list_put(context->scratch, &field->frames, lf_byte_list_view(&frame));
	}
	return !lf_plan_refused(context);
}

/* Two decimal digits of v, as the toolkit writes a date's parts. */
static void put_two(char* out, int32_t v)
{
	out[0] = (char)('0' + v / 10 % 10);
	out[1] = (char)('0' + v % 10);
}

/* The fields an edit owns, in the order the tag holds them. False, with the plan failed, where the arena refuses. */
static bool fields_of(lf_plan_context* context, const mp3_writer* w, const mp3_tag* t, mp3_field_list* fields)
{
	const lf_metadata_update* update = context->update;
	const lf_legacy_edits* e = &update->legacy;
	dd_arena* scratch = context->scratch;
	size_t i;

	if (update->xmp != NULL)
	{
		const char* frame_id = writer_id(w, "PRV", "PRIV");
		const mp3_frame* old = NULL;
		size_t old_length = 0;
		bool terminated = true;
		lf_byte_list body = {NULL, 0, 0};
		dd_view_u8 packet;
		mp3_field* field;

		for (i = 0; i < t->frame_count && old == NULL; ++i)
		{
			if (frame_named(&t->frames[i], frame_id) && owned_by(&t->frames[i], (dd_string)DD_STR("XMP")))
			{
				old = &t->frames[i];
			}
		}

		/* Sized to what the old packet took, so an edit that fits leaves every other frame where it is. */
		if (old != NULL && old->data.len >= 4)
		{
			const dd_view_u8 old_packet = lf_view_u8_from(old->data, 4);
			terminated = old_packet.len != 0 && old_packet.p[old_packet.len - 1] == 0;
			old_length = old_packet.len - (terminated ? 1 : 0);
		}

		lf_byte_list_put_u8(scratch, &body, 'X');
		lf_byte_list_put_u8(scratch, &body, 'M');
		lf_byte_list_put_u8(scratch, &body, 'P');
		lf_byte_list_put_u8(scratch, &body, 0);
		if (!lf_plan_packet(context, update->xmp, old_length, &packet))
		{
			return false;
		}
		lf_byte_list_put(scratch, &body, packet);
		if (terminated)
		{
			lf_byte_list_put_u8(scratch, &body, 0);
		}

		field = add_field(context, fields, MP3_OWNS_XMP);
		if (field == NULL)
		{
			return false;
		}
		field->ids[0] = frame_id;
		field->id_count = 1;
		{
			const lf_byte_list frame = frame_of(scratch, w, frame_id, lf_byte_list_view(&body));
			lf_byte_list_put(scratch, &field->frames, lf_byte_list_view(&frame));
		}
		if (lf_plan_refused(context))
		{
			return false;
		}
	}

	if (!add_text_field(context, w, fields, e->has_title, e->title, LF_ID3_TITLE_22, LF_ID3_TITLE_23))
	{
		return false;
	}
	if (!add_text_field(context, w, fields, e->has_artist, e->artist, LF_ID3_ARTIST_22, LF_ID3_ARTIST_23))
	{
		return false;
	}
	if (!add_text_field(context, w, fields, e->has_album, e->album, LF_ID3_ALBUM_22, LF_ID3_ALBUM_23))
	{
		return false;
	}
	if (!add_text_field(context, w, fields, e->has_album_artist, e->album_artist, LF_ID3_ALBUM_ARTIST_22,
	                    LF_ID3_ALBUM_ARTIST_23))
	{
		return false;
	}
	if (!add_text_field(context, w, fields, e->has_genre, e->genre, LF_ID3_GENRE_22, LF_ID3_GENRE_23))
	{
		return false;
	}
	if (!add_text_field(context, w, fields, e->has_track, e->track, LF_ID3_TRACK_22, LF_ID3_TRACK_23))
	{
		return false;
	}
	if (!add_text_field(context, w, fields, e->has_disc, e->disc, LF_ID3_DISC_22, LF_ID3_DISC_23))
	{
		return false;
	}
	if (!add_text_field(context, w, fields, e->has_copyright, e->copyright, LF_ID3_COPYRIGHT_22, LF_ID3_COPYRIGHT_23))
	{
		return false;
	}

	if (e->has_comment)
	{
		mp3_field* field = add_field(context, fields, MP3_OWNS_COMMENT);
		if (field == NULL)
		{
			return false;
		}
		field->ids[0] = writer_id(w, LF_ID3_COMMENT_22, LF_ID3_COMMENT_23);
		field->id_count = 1;

		if (e->comment.len != 0)
		{
			const lf_byte_list frame = comment_frame(scratch, w, e->comment);
			lf_byte_list_put(scratch, &field->frames, lf_byte_list_view(&frame));
		}
	}

	if (e->has_copyright_url)
	{
		const char* frame_id = writer_id(w, LF_ID3_COPYRIGHT_URL_22, LF_ID3_COPYRIGHT_URL_23);
		mp3_field* field = add_field(context, fields, MP3_OWNS_IDS);
		if (field == NULL)
		{
			return false;
		}
		field->ids[0] = frame_id;
		field->id_count = 1;

		if (e->copyright_url.len != 0)
		{
			const lf_byte_list frame = frame_of(scratch, w, frame_id, dd_string_bytes(e->copyright_url));
			lf_byte_list_put(scratch, &field->frames, lf_byte_list_view(&frame));
		}
	}

	if (e->has_rating)
	{
		const char* frame_id = writer_id(w, LF_ID3_RATING_22, LF_ID3_RATING_23);
		mp3_field* field = add_field(context, fields, MP3_OWNS_RATING);
		if (field == NULL)
		{
			return false;
		}
		field->ids[0] = frame_id;
		field->id_count = 1;

		/* Windows Media Player's scale. */
		if (e->rating > 0)
		{
			lf_byte_list body = {NULL, 0, 0};

			lf_byte_list_put(scratch, &body, dd_string_bytes(dd_string_cstr(LF_ID3_WMP_RATING_OWNER)));
			lf_byte_list_put_u8(scratch, &body, 0);
			lf_byte_list_put_u8(scratch, &body, (uint8_t)lf_popm_from_stars(e->rating));
			lf_byte_list_put_zeros(scratch, &body, 4);
			{
				const lf_byte_list rating = frame_of(scratch, w, frame_id, lf_byte_list_view(&body));
				lf_byte_list_put(scratch, &field->frames, lf_byte_list_view(&rating));
			}
		}
		if (lf_plan_refused(context))
		{
			return false;
		}
	}

	/* The date: TDRC in ID3v2.4, the year, day and time frames before it. */
	{
		lf_date date;
		bool have_date = false;

		memset(&date, 0, sizeof date);
		if (e->has_date_digitized)
		{
			have_date = lf_parse_xmp_date(e->date_digitized, &date);
		}
		if (!have_date && e->has_year)
		{
			memset(&date, 0, sizeof date);
			date.year = e->year;
			have_date = true;
		}

		if (have_date && date.year > 0 && date.year <= 9999)
		{
			mp3_field* field;
			char year_plain[16];
			char text[32];
			size_t n;
			const int32_t year = date.year;

			field = add_field(context, fields, MP3_OWNS_IDS);
			if (field == NULL)
			{
				return false;
			}
			field->ids[0] = writer_id(w, LF_ID3_YEAR_22, LF_ID3_YEAR_23);
			field->ids[1] = writer_id(w, LF_ID3_DAY_MONTH_22, LF_ID3_DAY_MONTH_23);
			field->ids[2] = writer_id(w, LF_ID3_TIME_22, LF_ID3_TIME_23);
			field->id_count = 3;
			if (w->version != 2)
			{
				field->ids[3] = LF_ID3_RECORDING_TIME;
				field->id_count = 4;
			}

			snprintf(year_plain, sizeof year_plain, "%" PRId32, year);

			if (w->version == 4)
			{
				/* The year, zero-padded to four digits, then the day and time the date states. */
				n = (size_t)snprintf(text, sizeof text, "%04" PRId32, year);
				if (date.month > 0)
				{
					text[n++] = '-';
					put_two(text + n, date.month);
					n += 2;
					text[n++] = '-';
					put_two(text + n, date.day);
					n += 2;
				}
				if (date.month > 0 && date.has_time)
				{
					text[n++] = 'T';
					put_two(text + n, date.hour);
					n += 2;
					text[n++] = ':';
					put_two(text + n, date.minute);
					n += 2;
					text[n++] = ':';
					put_two(text + n, date.second);
					n += 2;
				}

				{
					const lf_byte_list frame = text_frame(scratch, w, LF_ID3_RECORDING_TIME,
					                                      dd_string_make((const uint8_t*)text, n));
					lf_byte_list_put(scratch, &field->frames, lf_byte_list_view(&frame));
				}
			}
			else
			{
				{
					const lf_byte_list frame = text_frame(scratch, w, writer_id(w, LF_ID3_YEAR_22, LF_ID3_YEAR_23),
					                                      dd_string_cstr(year_plain));
					lf_byte_list_put(scratch, &field->frames, lf_byte_list_view(&frame));
				}
				if (date.month > 0)
				{
					char day_month[4];
					put_two(day_month, date.day);
					put_two(day_month + 2, date.month);
					{
						const lf_byte_list frame = text_frame(scratch, w,
						                                      writer_id(w, LF_ID3_DAY_MONTH_22, LF_ID3_DAY_MONTH_23),
						                                      dd_string_make((const uint8_t*)day_month, 4));
						lf_byte_list_put(scratch, &field->frames, lf_byte_list_view(&frame));
					}
				}
				if (date.month > 0 && date.has_time)
				{
					char hour_minute[4];
					put_two(hour_minute, date.hour);
					put_two(hour_minute + 2, date.minute);
					{
						const lf_byte_list frame = text_frame(scratch, w, writer_id(w, LF_ID3_TIME_22, LF_ID3_TIME_23),
						                                      dd_string_make((const uint8_t*)hour_minute, 4));
						lf_byte_list_put(scratch, &field->frames, lf_byte_list_view(&frame));
					}
				}
			}
			if (lf_plan_refused(context))
			{
				return false;
			}
		}
	}

	return !lf_plan_refused(context);
}

bool lf_is_mpeg_audio(dd_view_u8 head)
{
	if (head.len >= 4 && head.p[0] == 'I' && head.p[1] == 'D' && head.p[2] == '3')
	{
		return head.p[3] >= 2 && head.p[3] <= 4;
	}
	if (head.len < 4 || head.p[0] != 0xFF || (head.p[1] & 0xE0) != 0xE0)
	{
		return false;
	}

	/* A frame header: a known version and layer, and a bit rate and sample rate that exist. */
	return ((head.p[1] >> 3) & 3) != 1 && ((head.p[1] >> 1) & 3) != 0 && (head.p[2] >> 4) != 15 &&
	       ((head.p[2] >> 2) & 3) != 3;
}

void lf_read_mp3_packet(lf_file* f, dd_arena* arena, lf_packet_reading* out)
{
	lf_id3_packet_reading p = {false, {NULL, 0}};
	const dd_status status = lf_id3_packet(f, 0, arena, &p);

	out->readable = status == DD_OK && p.readable;
	out->packet = out->readable ? p.packet : lf_view_u8_make(NULL, 0);
}

void lf_plan_mp3(lf_plan_context* context)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	mp3_tag t;
	mp3_writer w;
	mp3_field_list fields = {NULL, 0, 0};
	lf_byte_list frames = {NULL, 0, 0};
	lf_byte_list tag_bytes = {NULL, 0, 0};
	bool* written;
	size_t i;
	bool fits;
	uint64_t total;

	if (!read_tag(context, &t))
	{
		return;
	}

	w.version = t.present ? t.version : 3;
	w.plain_sizes = t.present ? t.plain_sizes : false;

	if (!fields_of(context, &w, &t, &fields))
	{
		return;
	}
	if (fields.len == 0)
	{
		return;
	}

	written = (bool*)dd_arena_array(scratch, fields.len, sizeof *written, _Alignof(bool));
	if (lf_plan_refused(context))
	{
		return;
	}

	for (i = 0; i < t.frame_count; ++i)
	{
		const mp3_frame* frame = &t.frames[i];
		size_t owner = fields.len;
		size_t index;

		/* The first field that owns the frame takes it: its frames are written in its place, once. */
		for (index = 0; index < fields.len; ++index)
		{
			if (field_owns(&fields.p[index], frame))
			{
				owner = index;
				break;
			}
		}

		if (owner == fields.len)
		{
			lf_byte_list_put(scratch, &frames, frame->raw);
			continue;
		}

		if (written[owner])
		{
			continue;
		}

		lf_byte_list_put(scratch, &frames, lf_byte_list_view(&fields.p[owner].frames));
		written[owner] = true;
	}

	for (i = 0; i < fields.len; ++i)
	{
		if (!written[i])
		{
			lf_byte_list_put(scratch, &frames, lf_byte_list_view(&fields.p[i].frames));
		}
	}
	if (lf_plan_refused(context))
	{
		return;
	}

	fits = t.present && LF_ID3_HEADER_SIZE + frames.len <= t.total;
	total = fits ? t.total : LF_ID3_HEADER_SIZE + frames.len + LF_MP3_NEW_PADDING;
	if (total - LF_ID3_HEADER_SIZE > LF_MP3_MAX_TAG)
	{
		lf_plan_fail(plan, DD_MALFORMED, "the ID3 tag would grow past what its header can hold");
		return;
	}

	lf_byte_list_put_u8(scratch, &tag_bytes, 'I');
	lf_byte_list_put_u8(scratch, &tag_bytes, 'D');
	lf_byte_list_put_u8(scratch, &tag_bytes, '3');
	lf_byte_list_put_u8(scratch, &tag_bytes, (uint8_t)w.version);
	lf_byte_list_put_u8(scratch, &tag_bytes, 0);
	lf_byte_list_put_u8(scratch, &tag_bytes, 0);
	append_syncsafe(scratch, &tag_bytes, (uint32_t)(total - LF_ID3_HEADER_SIZE));
	lf_byte_list_put(scratch, &tag_bytes, lf_byte_list_view(&frames));
	lf_byte_list_put_zeros(scratch, &tag_bytes, (size_t)(total - LF_ID3_HEADER_SIZE - frames.len));
	if (lf_plan_refused(context))
	{
		return;
	}

	if (fits)
	{
		const dd_view_u8 original = lf_file_copy(f, 0, (size_t)t.total, scratch);
		if (!lf_file_ok(f))
		{
			return;
		}
		lf_plan_changed_span(plan, 0, original, lf_byte_list_view(&tag_bytes), 0);
	}
	else
	{
		lf_plan_add(plan, 0, t.total, lf_byte_list_view(&tag_bytes), 0);
	}
}
