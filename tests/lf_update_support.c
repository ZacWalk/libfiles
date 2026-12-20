// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What lf_update_support.h describes.

#include "lf_update_support.h"

#include "lf_base.h"

#include <string.h>

/* ---- Packets and updates
   ------------------------------------------------------------------------------------------- */

lf_xmp_meta* lfu_rated(dd_test* t, int32_t rating, dd_string title)
{
	lf_xmp_meta* meta = lft_xmp(t);

	if (meta == NULL)
	{
		return NULL;
	}
	(void)lf_xmp_set_property_int(meta, LF_XMP_NS_XMP, (dd_string)DD_STR("Rating"), rating, 0);
	if (title.len != 0)
	{
		(void)lf_xmp_set_localized_text(meta, LF_XMP_NS_DC, (dd_string)DD_STR("title"), (dd_string)DD_STR(""),
		                                (dd_string)DD_STR("x-default"), title);
	}
	return meta;
}

lf_metadata_update lfu_packet_update(const lf_xmp_meta* packet)
{
	lf_metadata_update u;

	memset(&u, 0, sizeof u);
	u.xmp = packet;
	return u;
}

lf_metadata_update lfu_rating_update(dd_test* t, int32_t rating)
{
	return lfu_packet_update(lfu_rated(t, rating, dd_string_make(NULL, 0)));
}

lf_write_plan lfu_plan(dd_test* t, dd_view_u8 file, const lf_metadata_update* u)
{
	lf_write_plan plan;

	memset(&plan, 0, sizeof plan);
	/* A refusal is the plan's: its error says why, and lf_write_plan_ok reads it. */
	(void)lf_plan_update(lft_reader(file), u, t->alloc, lft_scratch(), lft_arena(), &plan, NULL);
	return plan;
}

lfu_written lfu_update(dd_test* t, dd_view_u8 file, const lf_metadata_update* u)
{
	dd_memory_file out;
	dd_file_writer writer;
	lfu_written w;

	w.plan = lfu_plan(t, file, u);
	dd_memory_file_growable(&out, lft_arena());
	writer = dd_memory_file_writer(&out);
	if (lf_write_plan_ok(&w.plan))
	{
		DD_EXPECT_OK(t, lf_write_updated(lft_reader(file), &w.plan, t->alloc, lft_scratch(), &writer, NULL));
	}
	w.file = dd_memory_file_bytes(&out);
	return w;
}

bool lfu_planned_cleanly(dd_test* t, const lfu_written* w)
{
	return DD_EXPECT_STR(t, "", dd_string_cstr(w->plan.error.text));
}

bool lfu_refused_for(const lfu_written* w, const char* words)
{
	return !lf_write_plan_ok(&w->plan) && strstr(w->plan.error.text, words) != NULL;
}

/* ---- Reading back
   ------------------------------------------------------------------------------------------------- */

const lf_scan_parts* lfu_scanned(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits)
{
	lf_scan_options options = lft_options(LF_SCAN_INTENT_INDEX);

	if (limits != NULL)
	{
		options.limits = *limits;
	}
	return lft_scan_pack(t, file, &options);
}

bool lfu_scans_whole(dd_test* t, dd_view_u8 file)
{
	return lfu_scan_says(t, file, LF_SCAN_SUCCESS);
}

bool lfu_scan_says(dd_test* t, dd_view_u8 file, uint32_t flag)
{
	const lf_scan_parts* s = lfu_scanned(t, file, NULL);

	return s != NULL && (s->record.flags & flag) != 0;
}

dd_view_u8 lfu_packet_of(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits)
{
	const lf_scan_parts* s = lfu_scanned(t, file, limits);

	return s != NULL ? lf_scan_parts_bytes(s, LF_PART_XMP) : dd_view_u8_make(NULL, 0);
}

int32_t lfu_rating_of(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits)
{
	const lf_scan_parts* s = lfu_scanned(t, file, limits);
	dd_view_u8 xmp;
	lf_xmp_meta* meta;
	int32_t rating = LFU_RATING_ABSENT;

	if (s == NULL || (s->record.flags & LF_SCAN_SUCCESS) == 0)
	{
		return LFU_NO_RATING;
	}
	xmp = lf_scan_parts_bytes(s, LF_PART_XMP);
	if (xmp.len == 0)
	{
		return LFU_NO_RATING;
	}
	meta = lft_xmp_parsed(t, dd_string_of_bytes(xmp));
	if (meta != NULL)
	{
		(void)lf_xmp_get_property_int(meta, LF_XMP_NS_XMP, (dd_string)DD_STR("Rating"), &rating, NULL);
	}
	return rating;
}

const lf_exif_metadata* lfu_exif_of(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits)
{
	const lf_scan_parts* s = lfu_scanned(t, file, limits);
	const lf_exif_metadata* exif = NULL;
	dd_pack pack = lft_pack();

	if (s == NULL ||
	    !DD_EXPECT_OK(t, lf_read_exif(lf_scan_parts_bytes(s, LF_PART_EXIF), lft_scratch(), &pack, &exif, NULL)))
	{
		return NULL;
	}
	return exif;
}

const lf_properties_result* lfu_exif_properties(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits)
{
	const lf_exif_metadata* exif = lfu_exif_of(t, file, limits);
	const lf_properties_result* properties = NULL;
	dd_pack pack = lft_pack();

	if (exif == NULL || !DD_EXPECT_OK(t, lf_properties_from_exif(exif, lft_scratch(), &pack, &properties, NULL)))
	{
		return NULL;
	}
	return properties;
}

int32_t lfu_exif_rating(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits)
{
	const lf_properties_result* p = lfu_exif_properties(t, file, limits);

	return p != NULL && p->values.has_rating != 0 ? p->values.rating : INT32_MIN;
}

int32_t lfu_exif_orientation(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits)
{
	const lf_properties_result* p = lfu_exif_properties(t, file, limits);

	return p != NULL && p->values.has_orientation != 0 ? (int32_t)p->values.orientation : INT32_MIN;
}

dd_string lfu_exif_description(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits)
{
	const lf_properties_result* p = lfu_exif_properties(t, file, limits);

	return p != NULL ? lft_block_text(&p->block, p->values.description) : dd_string_make(NULL, 0);
}

/* ---- Boxes
   -------------------------------------------------------------------------------------------------------- */

void lfu_boxes_between(dd_view_u8 data, size_t from, size_t to, lfu_box_list* out)
{
	size_t pos = from;

	out->len = 0;
	while (pos + 8 <= to && to <= data.len && out->len < LFU_BOXES_CAP)
	{
		lfu_box* box = &out->p[out->len];
		uint64_t size = lf_load_be32(data.p + pos);

		box->offset = pos;
		box->header = 8;
		memcpy(box->type, data.p + pos + 4, 4);
		box->type[4] = '\0';
		if (size == 1 && pos + 16 <= to)
		{
			size = (uint64_t)lf_load_be32(data.p + pos + 8) << 32 | lf_load_be32(data.p + pos + 12);
			box->header = 16;
		}
		else if (size == 0)
		{
			size = to - pos;
		}
		if (size < box->header || size > to - pos)
		{
			break;
		}
		box->size = (size_t)size;
		out->len += 1;
		pos += box->size;
	}
}

const lfu_box* lfu_first_box(const lfu_box_list* boxes, const char* type)
{
	size_t i;

	for (i = 0; i < boxes->len; ++i)
	{
		if (strcmp(boxes->p[i].type, type) == 0)
		{
			return &boxes->p[i];
		}
	}
	return NULL;
}

const lfu_box* lfu_last_box(const lfu_box_list* boxes, const char* type)
{
	const lfu_box* found = NULL;
	size_t i;

	for (i = 0; i < boxes->len; ++i)
	{
		if (strcmp(boxes->p[i].type, type) == 0)
		{
			found = &boxes->p[i];
		}
	}
	return found;
}

dd_string lfu_types_of(dd_view_u8 file)
{
	lfu_box_list boxes;
	lft_buf out = lft_builder();
	size_t i;

	lfu_boxes_between(file, 0, file.len, &boxes);
	for (i = 0; i < boxes.len; ++i)
	{
		if (i != 0)
		{
			lft_put_text(&out, ",");
		}
		lft_put_text(&out, boxes.p[i].type);
	}
	return dd_string_of_bytes(lft_buf_view(&out));
}

dd_view_u8 lfu_box_contents(dd_view_u8 file, const lfu_box* box)
{
	return box != NULL ? dd_view_u8_make(file.p + box->offset + box->header, box->size - box->header)
	                   : dd_view_u8_make(NULL, 0);
}

dd_view_u8 lfu_first_contents(dd_view_u8 file, const char* type)
{
	lfu_box_list boxes;

	lfu_boxes_between(file, 0, file.len, &boxes);
	return lfu_box_contents(file, lfu_first_box(&boxes, type));
}

const char* lfu_cstr(dd_string s)
{
	lft_buf b = lft_builder();

	lft_put(&b, dd_string_bytes(s));
	lft_put_u8(&b, 0);
	return b.p != NULL ? (const char*)b.p : "";
}

/* ---- Blocks
   ------------------------------------------------------------------------------------------------------- */

dd_view_u8 lfu_make_exif(dd_test* t, const lf_exif_fields* fields)
{
	size_t size = 0;
	dd_slice_u8 out;

	if (!DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_make_exif(fields, lft_scratch(), dd_slice_u8_make(NULL, 0), &size, NULL)))
	{
		return dd_view_u8_make(NULL, 0);
	}
	out = lft_dup(lft_zeros(size));
	if (out.p == NULL || !DD_EXPECT_OK(t, lf_make_exif(fields, lft_scratch(), out, &size, NULL)))
	{
		return dd_view_u8_make(NULL, 0);
	}
	return dd_view_u8_make(out.p, size);
}

dd_view_u8 lfu_camera_exif(dd_test* t)
{
	lf_exif_fields fields;

	memset(&fields, 0, sizeof fields);
	fields.description = dd_string_cstr("Short");
	fields.original = dd_string_cstr("2001:02:03 04:05:06");
	return lfu_make_exif(t, &fields);
}

dd_view_u8 lfu_oriented_tiff(uint32_t orientation)
{
	return lft_cat(8, lft_lit("II", 2), lft_le16(42), lft_le32(8), lft_le16(1),
	               lft_cat(3, lft_le16(0x0112), lft_le16(3), lft_le32(1)), lft_le16(orientation), lft_le16(0),
	               lft_le32(0));
}

dd_view_u8 lfu_exif_box_contents(dd_view_u8 tiff)
{
	return lft_cat(2, lft_be32(0), tiff);
}

bool lfu_same_moment(lf_date d, int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute, int32_t second)
{
	return d.year == year && d.month == month && d.day == day && d.hour == hour && d.minute == minute &&
	       d.second == second;
}
