// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing metadata to ASF files - WMV, WMA and ASF. The packet lives where the toolkit keeps it,
// in a top-level XMP object after the data. Title, the artist as author, copyright and the comment as
// description go to the header's Content Description, where Windows, FFmpeg and the taggers that write WMA
// read them; tags and rating to the WM/Category and WM/SharedUserRating descriptors Windows reads, and a
// created date to the File Properties.
//
// A packet that fits is patched where it lies; one that does not is appended at the end of the file,
// and only then does the old object become padding. The header is rewritten where it lies, at the size
// it has, when its padding can take the change - one write, so the file never holds half of it.
// Otherwise the file is rewritten in one pass with a larger header, given room for the next edit.
// Readers take the first XMP object after the data; an update turns any others into
// padding.

#include "asf_internal.h"
#include "date_internal.h"
#include "text_internal.h"
#include "vocabulary_internal.h"
#include "write_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The padding a header is given when the file is rewritten, for later edits to grow into. */
enum
{
	LF_ASF_HEADER_ROOM = 2048u,
	/* The only step after what is appended: what makes it the one read, and the header. */
	LF_ASF_COMMIT = 0u,
	/* The most UTF-16 bytes a 16-bit length holds, less the terminator's room. */
	LF_ASF_MAX_TEXT = 0xFFFCu
};

/* An object of a header held whole, header included, so what is not edited is written back byte for byte. */
typedef struct asf_child
{
	lf_asf_guid id;
	lf_byte_list raw;
	/* Where it lay in the header the file holds. */
	size_t at;
} asf_child;

typedef struct asf_child_list
{
	asf_child* p;
	size_t len;
	size_t cap;
} asf_child_list;

/* The header with its padding held as a size rather than as objects: written back, its objects come first and the
   padding they leave follows as one padding object. */
typedef struct asf_header
{
	lf_byte_list fixed;
	asf_child_list children;
	uint64_t size;
	bool changed;
} asf_header;

static void store_le64(uint8_t* p, uint64_t v)
{
	size_t i;
	for (i = 0; i < 8; ++i)
	{
		p[i] = (uint8_t)(v >> (8 * i));
	}
}

static void store_le32(uint8_t* p, uint32_t v)
{
	size_t i;
	for (i = 0; i < 4; ++i)
	{
		p[i] = (uint8_t)(v >> (8 * i));
	}
}

/* An object: its GUID and 64-bit size, then the payload. */
static void put_object(dd_arena* arena, lf_byte_list* out, const uint8_t* id, dd_view_u8 payload)
{
	lf_byte_list_put(arena, out, lf_view_u8_make(id, 16));
	lf_byte_list_put_le64(arena, out, LF_ASF_OBJECT_HEADER + (uint64_t)payload.len);
	lf_byte_list_put(arena, out, payload);
}

/* A padding object of payload bytes of zeros. */
static void put_padding_object(dd_arena* arena, lf_byte_list* out, uint64_t payload)
{
	lf_byte_list_put(arena, out, lf_view_u8_make(lf_asf_padding_id, 16));
	lf_byte_list_put_le64(arena, out, LF_ASF_OBJECT_HEADER + payload);
	lf_byte_list_put_zeros(arena, out, (size_t)payload);
}

static bool guid_equal(const uint8_t* a, const uint8_t* b)
{
	return memcmp(a, b, 16) == 0;
}

/* Fails the plan, unless the file has failed, which is then the cause. */
static bool fail_malformed(lf_plan_context* context, const char* text)
{
	if (lf_file_ok(context->file))
	{
		lf_plan_fail(context->plan, DD_MALFORMED, text);
	}
	return false;
}

static asf_child* find_child(asf_header* h, const uint8_t* id)
{
	size_t i;

	for (i = 0; i < h->children.len; ++i)
	{
		if (guid_equal(h->children.p[i].id, id))
		{
			return &h->children.p[i];
		}
	}
	return NULL;
}

static bool push_child(lf_plan_context* context, asf_child_list* list, const uint8_t* id, lf_byte_list raw)
{
	asf_child* slot = (asf_child*)lf_draft_push(context->scratch, (void**)&list->p, &list->len, &list->cap,
	                                            sizeof *list->p, _Alignof(asf_child));
	if (lf_plan_refused(context))
	{
		return false;
	}
	memcpy(slot->id, id, 16);
	slot->raw = raw;
	slot->at = 0;
	return true;
}

/* The objects of a payload, each whole, appended to out. A damaged one fails the plan, which leaves the header
   unedited. */
typedef struct asf_collect
{
	lf_plan_context* context;
	dd_view_u8 payload;
	size_t base;
	asf_child_list* out;
} asf_collect;

static void visit_object(void* ctx, const lf_asf_object* o)
{
	asf_collect* c = (asf_collect*)ctx;
	asf_child child;
	lf_byte_list raw = {NULL, 0, 0};
	asf_child* slot;

	lf_byte_list_put(c->context->scratch, &raw, lf_view_u8_sub(c->payload, (size_t)o->start, (size_t)o->size));
	memcpy(child.id, o->id, 16);
	child.raw = raw;
	child.at = c->base + (size_t)o->start;

	slot = (asf_child*)lf_draft_push(c->context->scratch, (void**)&c->out->p, &c->out->len, &c->out->cap,
	                                 sizeof *c->out->p, _Alignof(asf_child));
	if (lf_plan_refused(c->context))
	{
		return;
	}
	*slot = child;
}

static bool parse_objects(lf_plan_context* context, dd_view_u8 payload, size_t base, asf_child_list* out)
{
	lf_file f;
	asf_collect collect;
	uint64_t stop;

	collect.context = context;
	collect.payload = payload;
	collect.base = base;
	collect.out = out;

	lf_file_init_memory(&f, payload);
	stop = lf_asf_walk_objects(&f, 0, payload.len, visit_object, &collect);
	if (lf_plan_refused(context))
	{
		return false;
	}
	if (stop != payload.len)
	{
		return fail_malformed(context, "an ASF header holds a damaged object");
	}
	return true;
}

static void erase_padding(asf_child_list* list, size_t* removed)
{
	size_t i;
	size_t n = 0;

	*removed = 0;
	for (i = 0; i < list->len; ++i)
	{
		if (guid_equal(list->p[i].id, lf_asf_padding_id))
		{
			++*removed;
			continue;
		}
		list->p[n++] = list->p[i];
	}
	list->len = n;
}

static uint64_t header_need(const asf_header* h)
{
	uint64_t n = LF_ASF_HEADER_FIXED;
	size_t i;

	for (i = 0; i < h->children.len; ++i)
	{
		n += h->children.p[i].raw.len;
	}
	return n;
}

/* The header at the given size, its objects first and the rest one padding object. */
static bool header_serialize(dd_arena* arena, const asf_header* h, uint64_t at_size, lf_byte_list* out)
{
	size_t count = h->children.len;
	uint64_t left;
	size_t i;

	memset(out, 0, sizeof *out);
	lf_byte_list_put(arena, out, lf_byte_list_view(&h->fixed));
	for (i = 0; i < h->children.len; ++i)
	{
		lf_byte_list_put(arena, out, lf_byte_list_view(&h->children.p[i].raw));
	}

	left = at_size - header_need(h);
	if (left != 0)
	{
		put_padding_object(arena, out, left - LF_ASF_OBJECT_HEADER);
		++count;
	}

	if (arena->failed)
	{
		return false;
	}
	store_le64(out->p + 16, out->len);
	store_le32(out->p + 24, (uint32_t)count);
	return true;
}

/* The author an edit gives: its artist, or failing one its creators, joined as properties' artist joins them. False
   when the edit gives neither. */
static bool author_of(lf_plan_context* context, const lf_legacy_edits* e, dd_string* out)
{
	lf_byte_list joined = {NULL, 0, 0};
	size_t i;

	if (e->has_artist)
	{
		*out = e->artist;
		return true;
	}
	if (!e->has_creators)
	{
		return false;
	}

	for (i = 0; i < e->creators.len; ++i)
	{
		const dd_string creator = e->creators.p[i];

		if (creator.len == 0)
		{
			continue;
		}
		if (joined.len != 0)
		{
			lf_byte_list_put(context->scratch, &joined, dd_string_bytes((dd_string)DD_STR("; ")));
		}
		lf_byte_list_put(context->scratch, &joined, dd_string_bytes(creator));
	}
	if (lf_plan_refused(context))
	{
		return false;
	}

	*out = dd_string_make(joined.p, joined.len);
	return true;
}

/* UTF-16LE and its terminator, cut at a whole character to what a 16-bit length holds. */
static lf_byte_list asf_string(dd_arena* arena, dd_string text)
{
	const dd_view_u8 s = lf_text_utf16le(arena, dd_string_bytes(text));
	size_t n = s.len;
	lf_byte_list out = {NULL, 0, 0};

	if (n > LF_ASF_MAX_TEXT)
	{
		const uint16_t last = lf_load_le16(s.p + LF_ASF_MAX_TEXT - 2);
		n = LF_ASF_MAX_TEXT;
		if (last >= 0xD800 && last <= 0xDBFF)
		{
			n = LF_ASF_MAX_TEXT - 2;
		}
	}

	lf_byte_list_put(arena, &out, lf_view_u8_sub(s, 0, n));
	lf_byte_list_put_u8(arena, &out, 0);
	lf_byte_list_put_u8(arena, &out, 0);
	return out;
}

static void set_text(dd_arena* arena, lf_byte_list* field, bool has, dd_string value)
{
	if (!has)
	{
		return;
	}
	if (value.len == 0)
	{
		memset(field, 0, sizeof *field);
		return;
	}
	*field = asf_string(arena, value);
}

/* The Content Description's five fields - title, author, copyright, description and rating - in the order the object
   keeps them, rewritten by the edit, and the object replaced or added when they change. */
static bool update_content_description(lf_plan_context* context, asf_header* h, const lf_legacy_edits* e)
{
	dd_arena* scratch = context->scratch;
	dd_string author = {NULL, 0};
	bool has_author;
	lf_byte_list fields[5];
	lf_byte_list payload = {NULL, 0, 0};
	lf_byte_list raw = {NULL, 0, 0};
	asf_child* existing;
	bool any = false;
	size_t i;

	has_author = author_of(context, e, &author);
	if (lf_plan_refused(context))
	{
		return false;
	}
	if (!e->has_title && !has_author && !e->has_copyright && !e->has_comment)
	{
		return true;
	}

	memset(fields, 0, sizeof fields);
	existing = find_child(h, lf_asf_content_description_id);

	if (existing != NULL)
	{
		lf_file f;
		lf_byte_range where[5];
		const dd_view_u8 whole = lf_byte_list_view(&existing->raw);

		lf_file_init_memory(&f, whole);
		if (lf_asf_content_description_fields(&f, LF_ASF_OBJECT_HEADER, whole.len, where) != 5)
		{
			return fail_malformed(context, "an ASF header holds a damaged content description");
		}

		for (i = 0; i < 5; ++i)
		{
			lf_byte_list_put(scratch, &fields[i],
			                 lf_view_u8_sub(whole, (size_t)where[i].offset, (size_t)where[i].size));
		}
		if (lf_plan_refused(context))
		{
			return false;
		}
	}

	set_text(scratch, &fields[LF_ASF_CD_TITLE], e->has_title, e->title);
	set_text(scratch, &fields[LF_ASF_CD_AUTHOR], has_author, author);
	set_text(scratch, &fields[LF_ASF_CD_COPYRIGHT], e->has_copyright, e->copyright);
	set_text(scratch, &fields[LF_ASF_CD_DESCRIPTION], e->has_comment, e->comment);

	for (i = 0; i < 5; ++i)
	{
		lf_byte_list_put_le16(scratch, &payload, (uint16_t)fields[i].len);
	}
	for (i = 0; i < 5; ++i)
	{
		lf_byte_list_put(scratch, &payload, lf_byte_list_view(&fields[i]));
	}
	put_object(scratch, &raw, lf_asf_content_description_id, lf_byte_list_view(&payload));
	if (lf_plan_refused(context))
	{
		return false;
	}

	if (existing != NULL)
	{
		const dd_view_u8 old = lf_byte_list_view(&existing->raw);
		if (old.len == raw.len && memcmp(old.p, raw.p, raw.len) == 0)
		{
			return true;
		}
		existing->raw = raw;
		h->changed = true;
		return true;
	}

	for (i = 0; i < 5; ++i)
	{
		if (fields[i].len != 0)
		{
			any = true;
		}
	}
	if (any)
	{
		if (!push_child(context, &h->children, lf_asf_content_description_id, raw))
		{
			return false;
		}
		h->changed = true;
	}
	return true;
}

/* The descriptor's name without its terminator, and whether it is the text. */
static bool named(dd_arena* arena, dd_view_u8 name, dd_string text)
{
	size_t n = name.len;
	dd_view_u8 wanted;

	while (n >= 2 && name.p[n - 1] == 0 && name.p[n - 2] == 0)
	{
		n -= 2;
	}

	wanted = lf_text_utf16le(arena, dd_string_bytes(text));
	return n == wanted.len && (n == 0 || memcmp(name.p, wanted.p, n) == 0);
}

/* One Extended Content Description descriptor: its name, type and value, as the object keeps them. */
static void put_descriptor(dd_arena* arena, lf_byte_list* to, dd_string name, uint16_t type, dd_view_u8 value)
{
	lf_byte_list n = {NULL, 0, 0};

	lf_byte_list_put(arena, &n, lf_text_utf16le(arena, dd_string_bytes(name)));
	lf_byte_list_put_u8(arena, &n, 0);
	lf_byte_list_put_u8(arena, &n, 0);

	lf_byte_list_put_le16(arena, to, (uint16_t)n.len);
	lf_byte_list_put(arena, to, lf_byte_list_view(&n));
	lf_byte_list_put_le16(arena, to, type);
	lf_byte_list_put_le16(arena, to, (uint16_t)value.len);
	lf_byte_list_put(arena, to, value);
}

typedef struct asf_descriptor_visit
{
	lf_plan_context* context;
	dd_view_u8 raw;
	bool owns_category;
	bool owns_rating;
	lf_byte_list* descriptors;
	uint32_t count;
} asf_descriptor_visit;

static void visit_descriptor(void* ctx, const lf_asf_descriptor* d)
{
	asf_descriptor_visit* v = (asf_descriptor_visit*)ctx;
	const dd_view_u8 name = lf_view_u8_sub(v->raw, (size_t)d->name_at, d->name_length);
	const bool owned = (v->owns_category && named(v->context->scratch, name, dd_string_cstr(LF_WM_CATEGORY))) ||
	                   (v->owns_rating && named(v->context->scratch, name, dd_string_cstr(LF_WM_SHARED_USER_RATING)));

	if (owned)
	{
		return;
	}

	lf_byte_list_put(v->context->scratch, v->descriptors,
	                 lf_view_u8_sub(v->raw, (size_t)d->start, (size_t)(lf_asf_descriptor_end(d) - d->start)));
	++v->count;
}

/* The tags and rating Windows Explorer and Media Player read. Descriptors the edit does not own are kept as they are. */
static bool update_extended_content(lf_plan_context* context, asf_header* h, const lf_legacy_edits* e)
{
	dd_arena* scratch = context->scratch;
	const bool owns_category = e->has_keywords;
	const bool owns_rating = e->has_rating;
	lf_byte_list descriptors = {NULL, 0, 0};
	lf_byte_list payload = {NULL, 0, 0};
	lf_byte_list raw = {NULL, 0, 0};
	uint32_t count = 0;
	asf_child* existing;
	size_t i;

	if (!owns_category && !owns_rating)
	{
		return true;
	}

	existing = find_child(h, lf_asf_extended_content_id);
	if (existing != NULL)
	{
		lf_file f;
		asf_descriptor_visit visit;
		const dd_view_u8 whole = lf_byte_list_view(&existing->raw);
		bool whole_walk;

		lf_file_init_memory(&f, whole);
		visit.context = context;
		visit.raw = whole;
		visit.owns_category = owns_category;
		visit.owns_rating = owns_rating;
		visit.descriptors = &descriptors;
		visit.count = 0;

		whole_walk = lf_asf_walk_content_descriptors(&f, LF_ASF_OBJECT_HEADER, whole.len, visit_descriptor, &visit,
		                                             false);
		if (lf_plan_refused(context))
		{
			return false;
		}
		if (!whole_walk)
		{
			return fail_malformed(context, "an ASF header holds damaged descriptors");
		}
		count = visit.count;
	}

	if (owns_category)
	{
		for (i = 0; i < e->keywords.len; ++i)
		{
			const dd_string keyword = e->keywords.p[i];
			lf_byte_list value;

			if (keyword.len == 0 || count >= 0xFFFF)
			{
				continue;
			}
			value = asf_string(scratch, keyword);
			put_descriptor(scratch, &descriptors, dd_string_cstr(LF_WM_CATEGORY), 0, lf_byte_list_view(&value));
			++count;
		}
	}

	if (owns_rating && e->rating > 0 && count < 0xFFFF)
	{
		lf_byte_list value = {NULL, 0, 0};

		lf_byte_list_put_le32(scratch, &value, (uint32_t)lf_percent_from_stars(e->rating));
		put_descriptor(scratch, &descriptors, dd_string_cstr(LF_WM_SHARED_USER_RATING), 3, lf_byte_list_view(&value));
		++count;
	}
	if (lf_plan_refused(context))
	{
		return false;
	}

	lf_byte_list_put_le16(scratch, &payload, (uint16_t)count);
	lf_byte_list_put(scratch, &payload, lf_byte_list_view(&descriptors));
	put_object(scratch, &raw, lf_asf_extended_content_id, lf_byte_list_view(&payload));
	if (lf_plan_refused(context))
	{
		return false;
	}

	if (existing != NULL)
	{
		const dd_view_u8 old = lf_byte_list_view(&existing->raw);
		if (old.len == raw.len && memcmp(old.p, raw.p, raw.len) == 0)
		{
			return true;
		}
		existing->raw = raw;
		h->changed = true;
		return true;
	}

	if (count > 0)
	{
		if (!push_child(context, &h->children, lf_asf_extended_content_id, raw))
		{
			return false;
		}
		h->changed = true;
	}
	return true;
}

/* The created date, as the 100-nanosecond intervals since 1601 the File Properties hold. A broadcast file's date is not
   a creation date, so it is left as it is. */
static void update_created(asf_header* h, const lf_legacy_edits* e)
{
	asf_child* properties;
	lf_date d;
	int64_t seconds;
	uint64_t filetime;

	if (!e->has_date_digitized)
	{
		return;
	}

	properties = find_child(h, lf_asf_file_properties_id);
	if (properties == NULL || properties->raw.len < LF_ASF_FILE_PROPERTIES_SIZE ||
	    lf_asf_broadcast(lf_byte_list_view(&properties->raw)))
	{
		return;
	}

	if (!lf_parse_xmp_date(e->date_digitized, &d))
	{
		return;
	}

	seconds = lf_seconds_since(1601, &d);
	if (seconds < 0)
	{
		return;
	}

	filetime = (uint64_t)seconds * 10000000u;
	if (lf_asf_load_le64(properties->raw.p + LF_ASF_CREATION_DATE_AT) == filetime)
	{
		return;
	}

	store_le64(properties->raw.p + LF_ASF_CREATION_DATE_AT, filetime);
	h->changed = true;
}

/* The header object, as the file holds it, read and its children parsed: padding is room, in the header and in its
   extension, where real files keep it. */
static bool parse_header(lf_plan_context* context, dd_view_u8 raw, asf_header* h)
{
	size_t removed;
	asf_child* extension;

	memset(h, 0, sizeof *h);
	if (raw.len < LF_ASF_HEADER_FIXED)
	{
		return fail_malformed(context, "the ASF header is cut short");
	}

	h->size = raw.len;
	lf_byte_list_put(context->scratch, &h->fixed, lf_view_u8_sub(raw, 0, LF_ASF_HEADER_FIXED));
	if (!parse_objects(context, lf_view_u8_from(raw, LF_ASF_HEADER_FIXED), LF_ASF_HEADER_FIXED, &h->children))
	{
		return false;
	}
	erase_padding(&h->children, &removed);

	extension = find_child(h, lf_asf_header_extension_id);
	if (extension != NULL)
	{
		const dd_view_u8 e = lf_byte_list_view(&extension->raw);
		asf_child_list inner = {NULL, 0, 0};
		size_t inner_removed = 0;
		size_t i;

		if (e.len < LF_ASF_EXTENSION_FIXED)
		{
			return fail_malformed(context, "an ASF header holds a damaged extension");
		}
		if (lf_load_le32(e.p + LF_ASF_EXTENSION_DATA_SIZE_AT) != e.len - LF_ASF_EXTENSION_FIXED)
		{
			return fail_malformed(context, "an ASF header holds a damaged extension");
		}

		if (!parse_objects(context, lf_view_u8_from(e, LF_ASF_EXTENSION_FIXED), 0, &inner))
		{
			return false;
		}
		erase_padding(&inner, &inner_removed);

		if (inner_removed != 0)
		{
			lf_byte_list rebuilt = {NULL, 0, 0};

			lf_byte_list_put(context->scratch, &rebuilt, lf_view_u8_sub(e, 0, LF_ASF_EXTENSION_FIXED));
			for (i = 0; i < inner.len; ++i)
			{
				lf_byte_list_put(context->scratch, &rebuilt, lf_byte_list_view(&inner.p[i].raw));
			}
			if (lf_plan_refused(context))
			{
				return false;
			}

			store_le64(rebuilt.p + 16, rebuilt.len);
			store_le32(rebuilt.p + LF_ASF_EXTENSION_DATA_SIZE_AT, (uint32_t)(rebuilt.len - LF_ASF_EXTENSION_FIXED));
			extension->raw = rebuilt;
		}
	}

	return !lf_plan_refused(context);
}

/* Lays out a patch: its bytes written at offset, in the step given. */
static void patch(lf_plan_builder* plan, uint64_t offset, dd_view_u8 data)
{
	lf_plan_add(plan, offset, data.len, data, LF_ASF_COMMIT);
}

/* An object becomes padding by its GUID alone, so it keeps its size and what follows it stays. */
static void pad_object_at(lf_plan_builder* plan, uint64_t start)
{
	patch(plan, start, lf_view_u8_make(lf_asf_padding_id, 16));
}

bool lf_is_asf(dd_view_u8 head)
{
	return lf_asf_is(head, lf_asf_header_id);
}

void lf_read_asf_packet(lf_file* f, dd_arena* arena, lf_packet_reading* out)
{
	lf_asf_layout l;
	dd_error error = {DD_OK, ""};

	out->packet = lf_view_u8_make(NULL, 0);
	out->readable = false;

	if (lf_asf_read_layout(f, NULL, arena, &l, &error) != DD_OK)
	{
		return;
	}

	if (l.xmp_count != 0)
	{
		const lf_asf_object* x = &l.objects[l.xmp_at[0]];
		const uint64_t length = x->size - LF_ASF_OBJECT_HEADER;

		/* A packet longer than memory can address, as on a 32-bit build, cannot be read, and is not taken as empty. */
		if (length > (uint64_t)SIZE_MAX)
		{
			return;
		}
		out->packet = lf_file_copy(f, x->start + LF_ASF_OBJECT_HEADER, (size_t)length, arena);
	}
	out->readable = true;
}

void lf_plan_asf(lf_plan_context* context)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const lf_metadata_update* update = context->update;
	lf_asf_layout l;
	dd_error error = {DD_OK, ""};
	dd_status status;
	lf_byte_list appended = {NULL, 0, 0};
	const lf_asf_object* current = NULL;
	const lf_asf_object* ho;
	dd_view_u8 original;
	asf_header h;
	uint64_t need;
	uint64_t header_size;
	uint64_t result_size;
	lf_byte_list updated = {NULL, 0, 0};
	asf_child* properties = NULL;
	size_t properties_index = 0;
	bool fits;
	bool keeps_size;
	size_t i;

	status = lf_asf_read_layout(f, NULL, scratch, &l, &error);
	if (status != DD_OK)
	{
		if (lf_file_ok(f))
		{
			lf_plan_fail(plan, status, error.text);
		}
		return;
	}
	ho = &l.objects[0];

	/* The packet. */
	if (update->xmp != NULL)
	{
		dd_view_u8 packet;
		uint64_t old_length;

		current = l.xmp_count != 0 ? &l.objects[l.xmp_at[0]] : NULL;
		old_length = current != NULL ? current->size - LF_ASF_OBJECT_HEADER : 0;
		if (!lf_plan_packet(context, update->xmp, old_length, &packet))
		{
			return;
		}

		if (current != NULL && packet.len == old_length)
		{
			patch(plan, current->start + LF_ASF_OBJECT_HEADER, packet);
		}
		else
		{
			put_object(scratch, &appended, lf_asf_xmp_id, packet);
			if (current != NULL)
			{
				pad_object_at(plan, current->start);
			}
		}

		/* Packets after the first are stale, and a reader that takes the last would show one. */
		for (i = 1; i < l.xmp_count; ++i)
		{
			pad_object_at(plan, l.objects[l.xmp_at[i]].start);
		}
	}

	if (lf_plan_refused(context))
	{
		return;
	}

	original = lf_file_copy(f, ho->start, (size_t)ho->size, scratch);
	if (!lf_file_ok(f))
	{
		return;
	}
	if (!parse_header(context, original, &h))
	{
		return;
	}

	if (!update_content_description(context, &h, &update->legacy))
	{
		return;
	}
	if (!update_extended_content(context, &h, &update->legacy))
	{
		return;
	}
	update_created(&h, &update->legacy);

	need = header_need(&h);
	fits = need == ho->size || need + LF_ASF_OBJECT_HEADER <= ho->size;
	header_size = !h.changed ? ho->size : fits ? ho->size : need + LF_ASF_HEADER_ROOM;
	result_size = f->size - ho->size + header_size + appended.len;

	/* The File Properties keep the file's size, which a broadcast file does not know. */
	for (i = 0; i < h.children.len; ++i)
	{
		if (guid_equal(h.children.p[i].id, lf_asf_file_properties_id))
		{
			properties = &h.children.p[i];
			properties_index = i;
			break;
		}
	}
	keeps_size = properties != NULL && properties->raw.len >= LF_ASF_FILE_PROPERTIES_SIZE &&
	             !lf_asf_broadcast(lf_byte_list_view(&properties->raw));

	if (h.changed)
	{
		if (!header_serialize(scratch, &h, header_size, &updated))
		{
			return;
		}
		if (lf_plan_refused(context))
		{
			return;
		}

		if (keeps_size)
		{
			size_t at = LF_ASF_HEADER_FIXED;
			for (i = 0; i < properties_index; ++i)
			{
				at += h.children.p[i].raw.len;
			}
			store_le64(updated.p + at + LF_ASF_FILE_SIZE_AT, result_size);
		}

		if (fits)
		{
			lf_plan_changed_span(plan, ho->start, original, lf_byte_list_view(&updated), LF_ASF_COMMIT);
		}
		else
		{
			lf_plan_add(plan, ho->start, ho->size, lf_byte_list_view(&updated), LF_ASF_COMMIT);
		}
	}
	else if (keeps_size && result_size != f->size &&
	         lf_asf_load_le64(properties->raw.p + LF_ASF_FILE_SIZE_AT) != result_size)
	{
		lf_byte_list size = {NULL, 0, 0};

		lf_byte_list_put_le64(scratch, &size, result_size);
		if (lf_plan_refused(context))
		{
			return;
		}
		patch(plan, ho->start + properties->at + LF_ASF_FILE_SIZE_AT, lf_byte_list_view(&size));
	}

	if (appended.len != 0)
	{
		if (lf_asf_object_end(&l.objects[l.count - 1]) != f->size)
		{
			lf_plan_fail(plan, DD_MALFORMED, "the ASF ends with bytes that are not an object");
			return;
		}
		lf_plan_add(plan, f->size, 0, lf_byte_list_view(&appended), LF_ASF_COMMIT);
	}
}
