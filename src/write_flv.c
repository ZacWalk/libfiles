// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing metadata to FLV files. The packet lives where the toolkit keeps it, as the "liveXML"
// string of an onXMPData script tag among the tags at time zero, after onMetaData. A packet that fits is
// patched where it lies; otherwise the file is rewritten in one pass with a new tag, given padding for
// the next edit. A rewrite moves the media, so the file positions onMetaData keeps for seeking - its
// keyframe index and file size - are moved with it, which the toolkit does not do.

#include "flv_internal.h"
#include "legacy.h"
#include "write_internal.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* How many tags at time zero are looked through for onMetaData and onXMPData. */
enum
{
	LF_FLV_MAX_SCAN_TAGS = 64
};

/* The tags read at the start: the first tag, onMetaData and onXMPData where they are, and the liveXML string's bytes,
   its terminator included. */
typedef struct flv_layout
{
	uint64_t first_tag;
	bool has_meta;
	lf_flv_tag meta;
	bool has_xmp;
	lf_flv_tag xmp;
	uint64_t xml_at;
	uint64_t xml_length;
} flv_layout;

/* Keeps the liveXML string of the onXMPData tag that the walk passes. */
static void visit_live_xml(void* ctx, const lf_amf_value* v)
{
	flv_layout* l = (flv_layout*)ctx;
	const bool text = v->type == LF_AMF_STRING || v->type == LF_AMF_LONG_STRING;

	if (text && dd_string_eq(v->key, (dd_string)DD_STR("liveXML")) && l->xml_length == 0)
	{
		l->xml_at = v->at;
		l->xml_length = v->length;
	}
}

static dd_status read_layout(lf_file* f, dd_arena* arena, flv_layout* l, dd_error* error)
{
	dd_status status;
	uint64_t pos;
	uint32_t n;

	memset(l, 0, sizeof *l);
	status = lf_flv_first_tag(f, &l->first_tag, error);
	if (status != DD_OK)
	{
		return status;
	}

	pos = l->first_tag;
	for (n = 0; n < LF_FLV_MAX_SCAN_TAGS; ++n)
	{
		lf_flv_tag t;

		if (!lf_flv_read_tag(f, pos, &t) || t.timestamp != 0)
		{
			break;
		}

		if (t.type == LF_FLV_SCRIPT_TAG)
		{
			uint64_t after = 0;
			const dd_string name = lf_flv_script_name(f, &t, arena, &after);

			if (dd_string_eq(name, (dd_string)DD_STR("onMetaData")) && !l->has_meta)
			{
				l->has_meta = true;
				l->meta = t;
			}
			else if (dd_string_eq(name, (dd_string)DD_STR("onXMPData")) && !l->has_xmp)
			{
				lf_amf_walker walker;
				uint64_t end = 0;

				l->has_xmp = true;
				l->xmp = t;

				walker.file = f;
				walker.end = lf_flv_tag_data(&t) + t.data_size;
				walker.arena = arena;
				walker.on_value = visit_live_xml;
				walker.ctx = l;
				(void)lf_amf_value_end(&walker, after, dd_string_make(NULL, 0), &end);
			}
		}

		pos = lf_flv_tag_end(&t);
	}

	return lf_file_ok(f) ? DD_OK : f->failed;
}

bool lf_is_flv(dd_view_u8 head)
{
	return head.len >= 9 && head.p[0] == 'F' && head.p[1] == 'L' && head.p[2] == 'V' && head.p[3] == 1 &&
	       lf_load_be32(head.p + 5) >= 9;
}

void lf_read_flv_packet(lf_file* f, dd_arena* arena, lf_packet_reading* out)
{
	flv_layout l;
	dd_error error = {DD_OK, ""};

	out->packet = lf_view_u8_make(NULL, 0);
	out->readable = false;

	if (read_layout(f, arena, &l, &error) != DD_OK)
	{
		return;
	}

	if (l.has_xmp && l.xml_length > 0)
	{
		const dd_view_u8 copy = lf_file_copy(f, l.xml_at, (size_t)l.xml_length, arena);
		size_t n = copy.len;

		/* The packet's terminator, and any NUL after it, is not part of the packet. */
		while (n > 0 && copy.p[n - 1] == 0)
		{
			--n;
		}
		out->packet = lf_view_u8_sub(copy, 0, n);
	}

	out->readable = true;
}

/* Where a byte of the file lands once the tags have moved: past what the new tag takes in, and short of the old
   onXMPData tag. */
typedef struct flv_move
{
	uint64_t insert_at;
	uint64_t added;
	uint64_t removed;
	bool has_xmp;
	uint64_t xmp_end;
} flv_move;

static uint64_t flv_moved(const flv_move* m, uint64_t p)
{
	uint64_t q = p;
	if (p >= m->insert_at)
	{
		q += m->added;
	}
	if (m->has_xmp && p >= m->xmp_end)
	{
		q -= m->removed;
	}
	return q;
}

/* The onMetaData values the walk passes, with the positions the tags moved by, and the file size the rewrite makes. */
typedef struct flv_fix
{
	lf_plan_builder* plan;
	lf_file* file;
	uint64_t old_size;
	uint64_t new_size;
	flv_move move;
} flv_fix;

static void be_double_bytes(double v, uint8_t out[8])
{
	uint64_t bits;
	size_t i;

	memcpy(&bits, &v, sizeof bits);
	for (i = 0; i < 8; ++i)
	{
		out[i] = (uint8_t)(bits >> (56 - 8 * i));
	}
}

static void visit_position_fix(void* ctx, const lf_amf_value* v)
{
	flv_fix* fix = (flv_fix*)ctx;
	uint64_t bits;
	double value;
	uint64_t position;
	uint64_t updated;

	if (v->type != LF_AMF_NUMBER)
	{
		return;
	}

	bits = lf_file_be64(fix->file, v->at);
	memcpy(&value, &bits, sizeof value);
	if (!isfinite(value) || value < 0 || value != floor(value) || value > (double)fix->old_size)
	{
		return;
	}

	position = (uint64_t)value;
	updated = position;

	if ((dd_string_eq(v->key, (dd_string)DD_STR("filepositions")) ||
	     dd_string_eq(v->key, (dd_string)DD_STR("lastkeyframelocation"))) &&
	    position < fix->old_size)
	{
		updated = flv_moved(&fix->move, position);
	}
	else if (dd_string_eq(v->key, (dd_string)DD_STR("filesize")) && position == fix->old_size)
	{
		updated = fix->new_size;
	}

	if (updated != position)
	{
		uint8_t data[8];

		be_double_bytes((double)updated, data);
		lf_plan_add(fix->plan, v->at, 8, lf_view_u8_make(data, 8), 0);
	}
}

void lf_plan_flv(lf_plan_context* context)
{
	lf_file* f = context->file;
	lf_plan_builder* plan = context->plan;
	dd_arena* scratch = context->scratch;
	const lf_xmp_meta* xmp = context->update->xmp;
	flv_layout l;
	dd_error error = {DD_OK, ""};
	dd_status status;
	dd_view_u8 packet;
	lf_byte_list data = {NULL, 0, 0};
	lf_byte_list unit = {NULL, 0, 0};
	uint64_t insert_at;
	uint64_t added;
	uint64_t removed;
	uint64_t old_size;
	uint64_t new_size;

	if (xmp == NULL)
	{
		return;
	}

	status = read_layout(f, scratch, &l, &error);
	if (status != DD_OK)
	{
		if (lf_file_ok(f))
		{
			lf_plan_fail(plan, status, error.text);
		}
		return;
	}

	if (l.has_xmp && l.xml_length > 0)
	{
		size_t old_length = (size_t)l.xml_length;
		const dd_view_u8 last = lf_file_view(f, l.xml_at + old_length - 1, 1);

		if (!lf_file_ok(f))
		{
			return;
		}
		if (last.p[0] == 0)
		{
			--old_length;
		}

		if (!lf_plan_packet(context, xmp, old_length, &packet))
		{
			return;
		}

		if (packet.len == old_length)
		{
			lf_plan_push_changed(f, plan, l.xml_at, packet, 0);
			return;
		}
	}

	/* The tag: the name, then an array holding the packet and its terminator, as the toolkit writes it. */
	if (!lf_plan_packet(context, xmp, 0, &packet))
	{
		return;
	}

	lf_byte_list_put_u8(scratch, &data, 0x02);
	lf_byte_list_put_u8(scratch, &data, 0x00);
	lf_byte_list_put_u8(scratch, &data, 0x09);
	lf_byte_list_put(scratch, &data, dd_string_bytes((dd_string)DD_STR("onXMPData")));
	lf_byte_list_put_u8(scratch, &data, 0x08);
	lf_byte_list_put_be32(scratch, &data, 1);
	lf_byte_list_put_u8(scratch, &data, 0x00);
	lf_byte_list_put_u8(scratch, &data, 0x07);
	lf_byte_list_put(scratch, &data, dd_string_bytes((dd_string)DD_STR("liveXML")));

	{
		const uint64_t length = packet.len + 1;

		if (length <= 0xFFFF)
		{
			lf_byte_list_put_u8(scratch, &data, 0x02);
			lf_byte_list_put_u8(scratch, &data, (uint8_t)(length >> 8));
			lf_byte_list_put_u8(scratch, &data, (uint8_t)length);
		}
		else
		{
			lf_byte_list_put_u8(scratch, &data, 0x0C);
			lf_byte_list_put_be32(scratch, &data, (uint32_t)length);
		}
	}

	lf_byte_list_put(scratch, &data, packet);
	lf_byte_list_put_u8(scratch, &data, 0);
	/* The array's end: an empty name and the end marker. */
	lf_byte_list_put_u8(scratch, &data, 0x00);
	lf_byte_list_put_u8(scratch, &data, 0x00);
	lf_byte_list_put_u8(scratch, &data, 0x09);
	if (lf_plan_refused(context))
	{
		return;
	}

	if (data.len > 0xFFFFFF)
	{
		lf_plan_fail(plan, DD_MALFORMED, "the XMP packet is too large for an FLV tag");
		return;
	}

	{
		const uint32_t data_size = (uint32_t)data.len;

		lf_byte_list_put_u8(scratch, &unit, LF_FLV_SCRIPT_TAG);
		lf_byte_list_put_u8(scratch, &unit, (uint8_t)(data_size >> 16));
		lf_byte_list_put_u8(scratch, &unit, (uint8_t)(data_size >> 8));
		lf_byte_list_put_u8(scratch, &unit, (uint8_t)data_size);
		lf_byte_list_put_zeros(scratch, &unit, 7);
		lf_byte_list_put(scratch, &unit, lf_byte_list_view(&data));
		lf_byte_list_put_be32(scratch, &unit, LF_FLV_TAG_HEADER + data_size);
	}
	if (lf_plan_refused(context))
	{
		return;
	}

	insert_at = l.has_meta ? lf_flv_tag_end(&l.meta) : l.first_tag;
	added = unit.len;
	removed = l.has_xmp ? lf_flv_tag_end(&l.xmp) - l.xmp.start : 0;

	if (l.has_xmp && l.xmp.start == insert_at)
	{
		lf_plan_add(plan, insert_at, removed, lf_byte_list_view(&unit), 0);
	}
	else
	{
		lf_plan_add(plan, insert_at, 0, lf_byte_list_view(&unit), 0);
		if (l.has_xmp)
		{
			lf_plan_add(plan, l.xmp.start, removed, lf_view_u8_make(NULL, 0), 0);
		}
	}

	if (!l.has_meta)
	{
		return;
	}

	old_size = f->size;
	new_size = old_size + added - removed;
	{
		flv_fix fix;
		lf_amf_walker walker;
		uint64_t after = 0;
		uint64_t end = 0;
		dd_string name;

		fix.plan = plan;
		fix.file = f;
		fix.old_size = old_size;
		fix.new_size = new_size;
		fix.move.insert_at = insert_at;
		fix.move.added = added;
		fix.move.removed = removed;
		fix.move.has_xmp = l.has_xmp;
		fix.move.xmp_end = l.has_xmp ? lf_flv_tag_end(&l.xmp) : 0;

		walker.file = f;
		walker.end = lf_flv_tag_data(&l.meta) + l.meta.data_size;
		walker.arena = scratch;
		walker.on_value = visit_position_fix;
		walker.ctx = &fix;

		name = lf_flv_script_name(f, &l.meta, scratch, &after);
		if (!lf_file_ok(f))
		{
			return;
		}
		/* A walk that stops early leaves the positions after it unfixed, so the file would index its tags wrongly. */
		if (name.len != 0 && !lf_amf_value_end(&walker, after, dd_string_make(NULL, 0), &end))
		{
			if (lf_file_ok(f))
			{
				lf_plan_fail(plan, DD_MALFORMED, "the FLV's onMetaData cannot be read whole");
			}
			return;
		}
	}
}
