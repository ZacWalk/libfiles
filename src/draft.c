// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The layouts every draft shares: the EXIF data a block embeds, and the structure rows a scan or a listing
// reports. A draft holds pointers and strings in scratch memory; these functions pack them into a block's records and
// text, so the one layout runs twice
// - measuring, then writing - and the two passes cannot disagree.

#include "draft_internal.h"

_Static_assert(sizeof(lf_exif_date) == 24, "lf_exif_date is three refs");
_Static_assert(sizeof(lf_exif_data) == 280, "lf_exif_data is 280 bytes: the scan and EXIF blocks depend on it");
_Static_assert(sizeof(lf_structure_detail) == 32, "lf_structure_detail is 32 bytes");
_Static_assert(sizeof(lf_structure_row) == 80, "lf_structure_row is 80 bytes");
_Static_assert(_Alignof(lf_structure_row) == 4, "structure.h's accessors read rows at an alignment of 4");

static lf_exif_date pack_exif_date(dd_packer* p, const lf_exif_date_draft* d)
{
	lf_exif_date date;
	date.text = dd_pack_string(p, d->text);
	date.offset = dd_pack_string(p, d->offset);
	date.sub_second = dd_pack_string(p, d->sub_second);
	return date;
}

void lf_pack_exif_data(dd_packer* p, const lf_exif_draft* d, lf_exif_data* out)
{
	const lf_exif_date modified = pack_exif_date(p, &d->modified);
	const lf_exif_date original = pack_exif_date(p, &d->original);
	const lf_exif_date digitized = pack_exif_date(p, &d->digitized);
	const dd_ref camera_make = dd_pack_string(p, d->camera_make);
	const dd_ref camera_model = dd_pack_string(p, d->camera_model);
	const dd_ref lens = dd_pack_string(p, d->lens);
	const dd_ref software = dd_pack_string(p, d->software);
	const dd_ref artist = dd_pack_string(p, d->artist);
	const dd_ref copyright = dd_pack_string(p, d->copyright);
	const dd_ref description = dd_pack_string(p, d->description);
	const dd_ref comment = dd_pack_string(p, d->comment);
	const dd_ref title = dd_pack_string(p, d->title);
	const dd_ref keywords = dd_pack_string(p, d->keywords);
	const dd_ref windows_comment = dd_pack_string(p, d->windows_comment);
	const dd_ref windows_subject = dd_pack_string(p, d->windows_subject);
	const dd_ref gps_date = dd_pack_string(p, d->gps_date);

	if (out == NULL)
	{
		return;
	}

	out->latitude = d->latitude;
	out->longitude = d->longitude;
	out->gps_time[0] = d->gps_time[0];
	out->gps_time[1] = d->gps_time[1];
	out->gps_time[2] = d->gps_time[2];
	out->modified = modified;
	out->original = original;
	out->digitized = digitized;
	out->f_number = d->f_number;
	out->exposure_time = d->exposure_time;
	out->focal_length = d->focal_length;
	out->altitude = d->altitude;
	out->speed = d->speed;
	out->camera_make = camera_make;
	out->camera_model = camera_model;
	out->lens = lens;
	out->software = software;
	out->artist = artist;
	out->copyright = copyright;
	out->description = description;
	out->comment = comment;
	out->title = title;
	out->keywords = keywords;
	out->windows_comment = windows_comment;
	out->windows_subject = windows_subject;
	out->gps_date = gps_date;
	out->orientation = d->orientation;
	out->has_orientation = d->has_orientation ? 1u : 0u;
	out->focal_length_35mm = d->focal_length_35mm;
	out->iso_speed = d->iso_speed;
	out->rating = d->rating;
	out->has_rating = d->has_rating ? 1u : 0u;
	out->has_latitude = d->has_latitude ? 1u : 0u;
	out->has_longitude = d->has_longitude ? 1u : 0u;
	out->has_gps_time = d->has_gps_time ? 1u : 0u;
	out->pad[0] = 0;
	out->pad[1] = 0;
}

dd_span lf_pack_structure_rows(dd_packer* p, const lf_rows_draft* rows)
{
	const dd_span array = dd_pack_array(p, rows->count, sizeof(lf_structure_row), _Alignof(lf_structure_row));
	lf_structure_row* out = (lf_structure_row*)dd_packer_records(p, array);
	size_t i;

	for (i = 0; i < rows->count; ++i)
	{
		const lf_row_draft* d = &rows->rows[i];
		lf_structure_row row;

		row.key = dd_pack_string(p, d->key);
		row.value = dd_pack_string(p, d->value);
		row.shape = dd_pack_string(p, d->shape);
		row.id = dd_pack_string(p, d->id);
		row.detail.kind = d->detail.kind;
		row.detail.columns = d->detail.columns;
		row.detail.text = dd_pack_string(p, d->detail.text);
		row.detail.bytes = dd_pack_bytes(p, d->detail.bytes);
		row.detail.values = dd_pack_bytes(p, d->detail.values);
		row.depth = d->depth;
		row.container = d->container ? 1u : 0u;
		row.open_by_default = d->open_by_default ? 1u : 0u;
		row.pad = 0;

		if (out != NULL)
		{
			out[i] = row;
		}
	}

	return array;
}
