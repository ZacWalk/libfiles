// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: How FLV's tags and script data are read, by the media scan and the writer alike: the header, each tag's
// header, and the AMF0 values a script tag holds, walked without trusting any length to lie inside the tag. The rules
// are flv_internal.h's.

#include "flv_internal.h"
#include "result_internal.h"

#include <string.h>

/* The longest name a script tag's first value may be: a longer one is no name. */
enum
{
	LF_FLV_MAX_NAME = ((uint64_t)64 * 1024)
};

dd_status lf_flv_first_tag(lf_file* f, uint64_t* out, dd_error* error)
{
	const uint64_t size = f->size;
	uint32_t data_offset;

	if (size < 13)
	{
		return lf_fail(error, DD_MALFORMED, "the FLV is cut short");
	}

	data_offset = lf_file_be32(f, 5);
	if (!lf_file_ok(f))
	{
		return f->failed;
	}

	if (data_offset < 9 || data_offset > size - 4)
	{
		return lf_fail(error, DD_MALFORMED, "the FLV header is damaged");
	}

	*out = data_offset + UINT64_C(4);
	return DD_OK;
}

bool lf_flv_read_tag(lf_file* f, uint64_t pos, lf_flv_tag* out)
{
	const uint64_t size = f->size;
	dd_view_u8 h;

	if (pos > size || size - pos < LF_FLV_TAG_HEADER + 4)
	{
		return false;
	}

	h = lf_file_view(f, pos, LF_FLV_TAG_HEADER);
	if (h.len < LF_FLV_TAG_HEADER)
	{
		return false;
	}

	memset(out, 0, sizeof *out);
	out->start = pos;
	out->type = h.p[0] & 0x1F;
	out->filtered = (h.p[0] & 0x20) != 0;
	out->data_size = (uint32_t)h.p[1] << 16 | (uint32_t)h.p[2] << 8 | h.p[3];
	out->timestamp = (uint32_t)h.p[7] << 24 | (uint32_t)h.p[4] << 16 | (uint32_t)h.p[5] << 8 | h.p[6];

	return lf_flv_tag_end(out) <= size;
}

/* The walk over AMF0 values. A value is walked from its type byte; a value that cannot be followed ends the walk, with
   false. */

static void amf_found(lf_amf_walker* w, dd_string key, uint8_t type, uint64_t at, uint64_t length, int32_t depth,
                      bool in_array)
{
	lf_amf_value value;

	if (w->on_value == NULL)
	{
		return;
	}
	memset(&value, 0, sizeof value);
	value.key = key;
	value.type = type;
	value.at = at;
	value.length = length;
	value.depth = depth;
	value.in_array = in_array;
	w->on_value(w->ctx, &value);
}

static bool amf_walk(lf_amf_walker* w, uint64_t pos, dd_string key, int32_t depth, bool element, uint64_t* next);

/* Named values until an empty name and the end marker. Some writers end the outermost array at the end of the data
   without one. */
static bool amf_properties(lf_amf_walker* w, uint64_t pos, int32_t depth, uint64_t* next)
{
	lf_file* f = w->file;

	while (w->end - pos >= 2)
	{
		const uint16_t length = lf_file_be16(f, pos);
		dd_view_u8 name;
		uint64_t after;

		pos += 2;
		if (!lf_file_ok(f))
		{
			return false;
		}

		if (length == 0)
		{
			if (pos < w->end && lf_file_u8(f, pos) == LF_AMF_OBJECT_END)
			{
				*next = pos + 1;
				return true;
			}
			return false;
		}

		if (w->end - pos < length)
		{
			return false;
		}

		name = lf_file_copy(f, pos, length, w->arena);
		if (!lf_file_ok(f))
		{
			return false;
		}
		pos += length;

		if (!amf_walk(w, pos, lf_string_make(name.p, name.len), depth + 1, false, &after))
		{
			return false;
		}
		pos = after;
	}

	if (pos == w->end)
	{
		*next = pos;
		return true;
	}
	return false;
}

static bool amf_walk(lf_amf_walker* w, uint64_t pos, dd_string key, int32_t depth, bool element, uint64_t* next)
{
	lf_file* f = w->file;
	uint8_t type;

	if (depth > 16 || pos >= w->end)
	{
		return false;
	}

	type = lf_file_u8(f, pos);
	++pos;
	if (!lf_file_ok(f))
	{
		return false;
	}

	switch (type)
	{
	case LF_AMF_NUMBER:
		if (w->end - pos < 8)
		{
			return false;
		}
		amf_found(w, key, type, pos, 8, depth, element);
		*next = pos + 8;
		return true;
	case LF_AMF_BOOLEAN:
		if (w->end - pos < 1)
		{
			return false;
		}
		amf_found(w, key, type, pos, 1, depth, element);
		*next = pos + 1;
		return true;
	case LF_AMF_STRING:
	case LF_AMF_LONG_STRING:
	case LF_AMF_XML_DOCUMENT:
	{
		const bool wide = type != LF_AMF_STRING;
		uint64_t length;

		if (w->end - pos < (wide ? 4u : 2u))
		{
			return false;
		}
		length = wide ? lf_file_be32(f, pos) : lf_file_be16(f, pos);
		pos += wide ? 4 : 2;
		if (!lf_file_ok(f))
		{
			return false;
		}
		if (w->end - pos < length)
		{
			return false;
		}

		amf_found(w, key, type, pos, length, depth, element);
		*next = pos + length;
		return true;
	}
	case LF_AMF_OBJECT: return amf_properties(w, pos, depth, next);
	case LF_AMF_NULL:
	case LF_AMF_UNDEFINED: *next = pos; return true;
	case LF_AMF_REFERENCE:
		if (w->end - pos < 2)
		{
			return false;
		}
		*next = pos + 2;
		return true;
	case LF_AMF_ECMA_ARRAY:
		/* A count, then named values. */
		if (w->end - pos < 4)
		{
			return false;
		}
		return amf_properties(w, pos + 4, depth, next);
	case LF_AMF_STRICT_ARRAY:
	{
		/* A count, then values under the array's name. */
		uint32_t count;
		uint32_t i;

		if (w->end - pos < 4)
		{
			return false;
		}
		count = lf_file_be32(f, pos);
		pos += 4;
		if (!lf_file_ok(f))
		{
			return false;
		}

		for (i = 0; i < count; ++i)
		{
			uint64_t after;
			if (!amf_walk(w, pos, key, depth + 1, true, &after))
			{
				return false;
			}
			pos = after;
		}

		*next = pos;
		return true;
	}
	case LF_AMF_DATE:
		if (w->end - pos < 10)
		{
			return false;
		}
		amf_found(w, key, type, pos, 10, depth, element);
		*next = pos + 10;
		return true;
	case LF_AMF_TYPED_OBJECT:
	{
		/* A class name, then named values. */
		uint64_t length;

		if (w->end - pos < 2)
		{
			return false;
		}
		length = lf_file_be16(f, pos);
		if (w->end - pos - 2 < length)
		{
			return false;
		}
		return amf_properties(w, pos + 2 + length, depth, next);
	}
	default: return false;
	}
}

bool lf_amf_value_end(lf_amf_walker* walker, uint64_t pos, dd_string key, uint64_t* end)
{
	return amf_walk(walker, pos, key, 0, false, end);
}

/* The name a script tag's data starts with: the last string the walk passes, and whether the one it names is too long
   to be a name. */
typedef struct flv_script_capture
{
	lf_file* file;
	dd_arena* arena;
	dd_string name;
	bool too_long;
} flv_script_capture;

static void flv_script_value(void* ctx, const lf_amf_value* v)
{
	flv_script_capture* cap = (flv_script_capture*)ctx;
	dd_view_u8 text;

	if (v->type != LF_AMF_STRING && v->type != LF_AMF_LONG_STRING)
	{
		return;
	}

	cap->too_long = v->length > LF_FLV_MAX_NAME;
	if (cap->too_long)
	{
		return;
	}

	text = lf_file_copy(cap->file, v->at, (size_t)v->length, cap->arena);
	cap->name = lf_string_make(text.p, text.len);
}

dd_string lf_flv_script_name(lf_file* f, const lf_flv_tag* t, dd_arena* arena, uint64_t* after)
{
	dd_string none = {NULL, 0};
	flv_script_capture cap;
	lf_amf_walker walker;
	uint64_t end;
	size_t len;

	memset(&cap, 0, sizeof cap);
	cap.file = f;
	cap.arena = arena;

	walker.file = f;
	walker.end = lf_flv_tag_data(t) + t->data_size;
	walker.arena = arena;
	walker.on_value = flv_script_value;
	walker.ctx = &cap;

	if (!lf_amf_value_end(&walker, lf_flv_tag_data(t), none, &end))
	{
		return none;
	}
	*after = end;
	if (cap.too_long)
	{
		return none;
	}

	/* The trailing NULs a writer leaves are not part of the name. */
	len = cap.name.len;
	while (len != 0 && cap.name.p[len - 1] == 0)
	{
		--len;
	}
	return lf_string_make(cap.name.p, len);
}
