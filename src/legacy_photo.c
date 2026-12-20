// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: A photo's legacy metadata after an edit. Each field the edit sets is written to EXIF and IPTC where the
// toolkit reconciled it, and nothing else in either block changes. IPTC is written as UTF-8 and declares it; each
// dataset's header in the block is read by the IPTC reader's rule, every dataset is kept, and text already in it is
// carried over as the reader reads it - UTF-8 when it is valid UTF-8, Windows-1252 otherwise - so no existing value
// changes meaning. Also the Photoshop image resources a file keeps: split by kind for a scan, and listed, edited and
// written back by the writers.

#include "legacy.h"
#include "date_internal.h"
#include "gps_internal.h"
#include "iptc_internal.h"
#include "photoshop_internal.h"
#include "result_internal.h"
#include "tiff_internal.h"
#include "libfiles/iptc.h"
#include "libfiles/scan.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* The most a Photoshop image resource's blocks hold, of each kind and in all: 16 MiB, as the scans count them. */
enum
{
	LF_PHOTOSHOP_MAX_METADATA_BYTES = 16u * 1024u * 1024u
};

/* The IPTC-IIM dataset of record 2 an edit writes, with the most bytes it may hold. */
typedef struct lf_iim_field
{
	uint8_t number;
	size_t max_bytes;
} lf_iim_field;

static const lf_iim_field iim_object_name = {5, 64};
static const lf_iim_field iim_keywords = {25, 64};
static const lf_iim_field iim_date_created = {55, 8};
static const lf_iim_field iim_time_created = {60, 11};
static const lf_iim_field iim_digital_date = {62, 8};
static const lf_iim_field iim_digital_time = {63, 11};
static const lf_iim_field iim_by_line = {80, 32};
static const lf_iim_field iim_city = {90, 32};
static const lf_iim_field iim_state = {95, 32};
static const lf_iim_field iim_country = {101, 64};
static const lf_iim_field iim_credit = {110, 32};
static const lf_iim_field iim_source = {115, 32};
static const lf_iim_field iim_copyright = {116, 128};
static const lf_iim_field iim_caption = {120, 2000};

/* A string of the arena, a copy of its bytes made in it. */
static dd_string arena_text(dd_arena* arena, const uint8_t* p, size_t len)
{
	dd_string none = {NULL, 0};
	dd_slice_u8 s = dd_arena_bytes(arena, len);
	if (s.p == NULL && len != 0)
	{
		return none;
	}
	if (len != 0)
	{
		memcpy(s.p, p, len);
	}
	return lf_string_make(s.p, len);
}

/* The values of a list joined with a separator. A separator goes only where the text so far is not empty, as the
   toolkit's join writes it. */
static dd_string join_values(dd_arena* arena, dd_view_string items, dd_string separator)
{
	lf_byte_list out = {NULL, 0, 0};
	size_t i;

	for (i = 0; i < items.len; ++i)
	{
		if (out.len != 0 && !lf_byte_list_append(arena, &out, dd_string_bytes(separator)))
		{
			return lf_string_make(NULL, 0);
		}
		if (!lf_byte_list_append(arena, &out, dd_string_bytes(items.p[i])))
		{
			return lf_string_make(NULL, 0);
		}
	}

	return lf_string_make(out.p, out.len);
}

/* A text value as an ASCII tag: an empty one takes the tag out. */
static void set_ascii_or_remove(lf_tiff_editor* x, lf_tiff_directory d, uint16_t tag, dd_string value)
{
	if (value.len == 0)
	{
		lf_tiff_editor_remove(x, d, tag);
	}
	else
	{
		lf_tiff_editor_set_ascii(x, d, tag, value);
	}
}

/* Windows' own title, subject, comment and keywords: UTF-16LE text ending in a NUL, stored as bytes whatever the
   block's byte order. */
static void set_windows_bytes(dd_arena* arena, lf_tiff_editor* x, uint16_t tag, dd_string value)
{
	dd_view_u8 units = lf_text_utf16le(arena, dd_string_bytes(value));
	dd_slice_u8 bytes = dd_arena_bytes(arena, units.len + 2);
	if (bytes.p == NULL)
	{
		return;
	}
	if (units.len != 0)
	{
		memcpy(bytes.p, units.p, units.len);
	}
	bytes.p[units.len] = 0;
	bytes.p[units.len + 1] = 0;
	lf_tiff_editor_set(x, LF_TIFF_DIRECTORY_IFD0, tag, LF_TIFF_TYPE_BYTE, (uint32_t)(units.len + 2),
	                   lf_slice_u8_view(bytes));
}

static void set_windows_text(dd_arena* arena, lf_tiff_editor* x, uint16_t tag, dd_string value)
{
	if (value.len == 0)
	{
		lf_tiff_editor_remove(x, LF_TIFF_DIRECTORY_IFD0, tag);
		return;
	}
	set_windows_bytes(arena, x, tag, value);
}

static int32_t clamp_int(int32_t value, int32_t low, int32_t high)
{
	if (value < low)
	{
		return low;
	}
	if (value > high)
	{
		return high;
	}
	return value;
}

/* The fields of the IPTC block: the datasets, and whether a field the edit sets is one IPTC holds. */
bool lf_touches_iptc(const lf_legacy_edits* e)
{
	return e->has_title || e->has_description || e->has_copyright || e->has_creators || e->has_keywords ||
	       e->has_city || e->has_state || e->has_country || e->has_credit || e->has_source || e->has_date_original ||
	       e->has_date_digitized;
}

bool lf_needs_exif(const lf_legacy_edits* e)
{
	return e->has_description || e->has_copyright || e->has_creators || e->has_rating || e->has_rating_percent ||
	       e->has_keywords || e->has_orientation || e->has_date_original || e->has_date_digitized ||
	       e->has_gps_latitude || e->has_gps_longitude;
}

bool lf_touches_exif(const lf_legacy_edits* e)
{
	return e->has_title || e->has_comment || lf_needs_exif(e);
}

/* Cut to at most max bytes, on a character boundary. */
static dd_string truncate_utf8(dd_string text, size_t max)
{
	size_t cut;
	if (text.len <= max)
	{
		return text;
	}
	cut = max;
	while (cut > 0 && (text.p[cut] & 0xC0) == 0x80)
	{
		--cut;
	}
	return lf_string_sub(text, 0, cut);
}

/* IIM ends lines with CR. */
static dd_string with_iim_line_ends(dd_arena* arena, dd_string text)
{
	dd_slice_u8 out = dd_arena_bytes(arena, text.len);
	size_t n = 0;
	size_t i;

	if (out.p == NULL && text.len != 0)
	{
		return lf_string_make(NULL, 0);
	}
	for (i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '\r' && i + 1 < text.len && text.p[i + 1] == '\n')
		{
			continue;
		}
		out.p[n++] = text.p[i] == '\n' ? '\r' : text.p[i];
	}

	return lf_string_make(out.p, n);
}

static bool dataset_push(dd_arena* arena, lf_iptc_dataset_list* list, uint8_t record, uint8_t number, dd_view_u8 data)
{
	void* grown = list->p;
	lf_iptc_dataset* slot = (lf_iptc_dataset*)lf_draft_push(arena, &grown, &list->len, &list->cap,
	                                                        sizeof(lf_iptc_dataset), _Alignof(lf_iptc_dataset));
	list->p = (lf_iptc_dataset*)grown;
	if (slot == NULL)
	{
		return false;
	}
	slot->record = record;
	slot->number = number;
	slot->data = data;
	return true;
}

/* Drops the record-2 datasets of a field, then adds one for each value that is not empty. */
static bool replace_values(dd_arena* arena, lf_iptc_dataset_list* datasets, lf_iim_field field, const dd_string* values,
                           size_t count)
{
	size_t i;
	size_t kept = 0;
	size_t v;

	for (i = 0; i < datasets->len; ++i)
	{
		if (datasets->p[i].record == 2 && datasets->p[i].number == field.number)
		{
			continue;
		}
		datasets->p[kept++] = datasets->p[i];
	}
	datasets->len = kept;

	for (v = 0; v < count; ++v)
	{
		dd_string text;
		if (values[v].len == 0)
		{
			continue;
		}
		text = truncate_utf8(with_iim_line_ends(arena, values[v]), field.max_bytes);
		if (!dataset_push(arena, datasets, 2, field.number, dd_string_bytes(text)))
		{
			return false;
		}
	}

	return true;
}

static bool replace_one(dd_arena* arena, lf_iptc_dataset_list* datasets, lf_iim_field field, bool has, dd_string value)
{
	if (!has)
	{
		return true;
	}
	return replace_values(arena, datasets, field, &value, 1);
}

/* An XMP date as IPTC writes it: CCYYMMDD, and HHMMSS with the zone, or with none where the date states none. */
static bool write_iptc_date(dd_arena* arena, lf_iptc_dataset_list* datasets, lf_iim_field date, lf_iim_field time,
                            dd_string xmp_date)
{
	lf_date d;
	dd_string text;
	char buffer[32];
	int n;

	if (!lf_parse_xmp_date(xmp_date, &d))
	{
		return true;
	}

	n = snprintf(buffer, sizeof buffer, "%04" PRId32 "%02" PRId32 "%02" PRId32, d.year, d.month, d.day);
	if (n < 0)
	{
		return false;
	}
	text = arena_text(arena, (const uint8_t*)buffer, (size_t)n);
	if (!replace_values(arena, datasets, date, &text, 1))
	{
		return false;
	}

	if (!d.has_time)
	{
		if (!replace_values(arena, datasets, time, NULL, 0))
		{
			return false;
		}
	}
	else if (lf_date_zoned(&d))
	{
		const int32_t zone = d.offset_minutes < 0 ? -d.offset_minutes : d.offset_minutes;
		n = snprintf(buffer, sizeof buffer, "%02" PRId32 "%02" PRId32 "%02" PRId32 "%c%02" PRId32 "%02" PRId32, d.hour,
		             d.minute, d.second, d.offset_minutes < 0 ? '-' : '+', zone / 60, zone % 60);
		if (n < 0)
		{
			return false;
		}
		text = arena_text(arena, (const uint8_t*)buffer, (size_t)n);
		if (!replace_values(arena, datasets, time, &text, 1))
		{
			return false;
		}
	}
	else
	{
		n = snprintf(buffer, sizeof buffer, "%02" PRId32 "%02" PRId32 "%02" PRId32, d.hour, d.minute, d.second);
		if (n < 0)
		{
			return false;
		}
		text = arena_text(arena, (const uint8_t*)buffer, (size_t)n);
		if (!replace_values(arena, datasets, time, &text, 1))
		{
			return false;
		}
	}

	return true;
}

/* Every dataset but the binary ones: the record version, the rasterized caption and the preview. */
static bool is_binary_dataset(const lf_iptc_dataset* d)
{
	return d->record != 2 || d->number == 0 || d->number == 125 || d->number >= 200;
}

static bool dataset_before(const lf_iptc_dataset* a, const lf_iptc_dataset* b)
{
	return a->record != b->record ? a->record < b->record : a->number < b->number;
}

/* A stable bottom-up merge sort, record by record and within a record by dataset: repeated datasets keep their
   order. */
static bool sort_datasets(dd_arena* arena, lf_iptc_dataset_list* list)
{
	const size_t n = list->len;
	lf_iptc_dataset* tmp;
	size_t width;

	if (n < 2)
	{
		return true;
	}
	tmp = (lf_iptc_dataset*)dd_arena_array(arena, n, sizeof *tmp, _Alignof(lf_iptc_dataset));
	if (tmp == NULL)
	{
		return false;
	}

	for (width = 1; width < n; width *= 2)
	{
		size_t lo;
		for (lo = 0; lo < n; lo += 2 * width)
		{
			const size_t mid = lo + width < n ? lo + width : n;
			const size_t hi = lo + 2 * width < n ? lo + 2 * width : n;
			size_t i = lo;
			size_t j = mid;
			size_t k = lo;

			while (i < mid && j < hi)
			{
				if (dataset_before(&list->p[j], &list->p[i]))
				{
					tmp[k++] = list->p[j++];
				}
				else
				{
					tmp[k++] = list->p[i++];
				}
			}
			while (i < mid)
			{
				tmp[k++] = list->p[i++];
			}
			while (j < hi)
			{
				tmp[k++] = list->p[j++];
			}
		}
		memcpy(list->p, tmp, n * sizeof *tmp);
	}

	return true;
}

/* The text of an IPTC value, as IPTC reads it, copied into arena. */
static dd_view_u8 iptc_text_copy(dd_arena* arena, dd_view_u8 bytes)
{
	dd_view_u8 none = {NULL, 0};
	const size_t n = lf_iptc_text(bytes, lf_slice_u8_make(NULL, 0));
	dd_slice_u8 s = dd_arena_bytes(arena, n);
	if (s.p == NULL && n != 0)
	{
		return none;
	}
	lf_iptc_text(bytes, s);
	return lf_slice_u8_view(s);
}

void lf_apply_photo_legacy(const lf_legacy_edits* e, dd_view_u8 existing_iptc, bool allow_iptc, dd_arena* arena,
                           lf_photo_legacy* out)
{
	lf_tiff_editor* x = out->exif;

	if (x != NULL)
	{
		/* Windows' own title, subject and comment, which Explorer shows before the packet's or EXIF's own. The subject
		   is the description. */
		if (e->has_description)
		{
			set_ascii_or_remove(x, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_IMAGE_DESCRIPTION, e->description);
		}
		if (e->has_copyright)
		{
			set_ascii_or_remove(x, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_COPYRIGHT, e->copyright);
		}
		if (e->has_creators)
		{
			set_ascii_or_remove(x, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_ARTIST,
			                    join_values(arena, e->creators, dd_string_cstr("; ")));
		}

		if (out->windows_tags)
		{
			if (e->has_title)
			{
				set_windows_text(arena, x, LF_TIFF_TAG_XP_TITLE, e->title);
			}
			if (e->has_description)
			{
				set_windows_text(arena, x, LF_TIFF_TAG_XP_SUBJECT, e->description);
			}
			if (e->has_comment)
			{
				set_windows_text(arena, x, LF_TIFF_TAG_XP_COMMENT, e->comment);
			}
		}

		/* A UserComment the block holds is read before XPComment, so it takes the comment too, marked UNICODE in the
		   block's own byte order as the reader decodes it. A block without one gains none. */
		if (e->has_comment && lf_tiff_editor_has(x, LF_TIFF_DIRECTORY_EXIF, LF_TIFF_TAG_USER_COMMENT))
		{
			if (e->comment.len == 0)
			{
				lf_tiff_editor_remove(x, LF_TIFF_DIRECTORY_EXIF, LF_TIFF_TAG_USER_COMMENT);
			}
			else
			{
				const dd_view_u8 units = lf_text_utf16le(arena, dd_string_bytes(e->comment));
				const size_t count = 8 + (units.len / 2) * 2;
				dd_slice_u8 text = dd_arena_bytes(arena, count);
				size_t i;
				size_t n = 0;

				if (text.p == NULL)
				{
					return;
				}
				memcpy(text.p, "UNICODE\0", 8);
				n = 8;
				for (i = 0; i + 1 < units.len; i += 2)
				{
					text.p[n++] = x->little_endian ? units.p[i] : units.p[i + 1];
					text.p[n++] = x->little_endian ? units.p[i + 1] : units.p[i];
				}
				lf_tiff_editor_set(x, LF_TIFF_DIRECTORY_EXIF, LF_TIFF_TAG_USER_COMMENT, LF_TIFF_TYPE_UNDEFINED,
				                   (uint32_t)n, lf_view_u8_make(text.p, n));
			}
		}

		if (e->has_rating)
		{
			lf_tiff_editor_set_short(x, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_RATING,
			                         (uint16_t)clamp_int(e->rating, 0, 5));
		}

		/* A reader takes the later of the two tags, so a percent the file holds follows the stars, on Windows' scale,
		   unless the edit gives one; a block without one gains none, so a patch stays a patch. */
		if (e->has_rating_percent)
		{
			lf_tiff_editor_set_short(x, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_RATING_PERCENT,
			                         (uint16_t)clamp_int(e->rating_percent, 0, 100));
		}
		else if (e->has_rating && lf_tiff_editor_has(x, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_RATING_PERCENT))
		{
			lf_tiff_editor_set_short(x, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_RATING_PERCENT,
			                         (uint16_t)lf_percent_from_stars(e->rating));
		}

		if (e->has_keywords && out->windows_tags)
		{
			if (e->keywords.len == 0)
			{
				lf_tiff_editor_remove(x, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_XP_KEYWORDS);
			}
			else
			{
				set_windows_bytes(arena, x, LF_TIFF_TAG_XP_KEYWORDS,
				                  join_values(arena, e->keywords, dd_string_cstr(";")));
			}
		}

		if (e->has_orientation && e->orientation >= 1 && e->orientation <= 8)
		{
			lf_tiff_editor_set_short(x, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_ORIENTATION, (uint16_t)e->orientation);
		}

		if (e->has_date_original || e->has_date_digitized)
		{
			const bool has[2] = {e->has_date_original, e->has_date_digitized};
			const dd_string values[2] = {e->date_original, e->date_digitized};
			const uint16_t tags[2] = {LF_TIFF_TAG_DATE_TIME_ORIGINAL, LF_TIFF_TAG_DATE_TIME_DIGITIZED};
			size_t k;
			for (k = 0; k < 2; ++k)
			{
				lf_date d;
				uint8_t buffer[32];
				size_t n;
				if (!has[k] || !lf_parse_xmp_date(values[k], &d))
				{
					continue;
				}
				n = lf_exif_date_text(&d, lf_slice_u8_make(buffer, sizeof buffer));
				lf_tiff_editor_set_ascii(x, LF_TIFF_DIRECTORY_EXIF, tags[k], lf_string_make(buffer, n));
			}
		}

		if (e->has_gps_latitude || e->has_gps_longitude)
		{
			const bool has[2] = {e->has_gps_latitude, e->has_gps_longitude};
			const dd_string values[2] = {e->gps_latitude, e->gps_longitude};
			const uint16_t ref_tags[2] = {LF_TIFF_TAG_GPS_LATITUDE_REF, LF_TIFF_TAG_GPS_LONGITUDE_REF};
			const uint16_t tags[2] = {LF_TIFF_TAG_GPS_LATITUDE, LF_TIFF_TAG_GPS_LONGITUDE};
			size_t k;
			for (k = 0; k < 2; ++k)
			{
				lf_gps_parts g;
				lf_rational rationals[3];
				char reference[1];
				size_t i;

				if (!has[k])
				{
					continue;
				}

				/* An empty text takes the coordinate and its reference out, as it takes out any other field. */
				if (values[k].len == 0)
				{
					lf_tiff_editor_remove(x, LF_TIFF_DIRECTORY_GPS, ref_tags[k]);
					lf_tiff_editor_remove(x, LF_TIFF_DIRECTORY_GPS, tags[k]);
					continue;
				}

				if (!lf_parse_xmp_gps(values[k], &g))
				{
					continue;
				}

				reference[0] = g.reference;
				lf_tiff_editor_set_ascii(x, LF_TIFF_DIRECTORY_GPS, ref_tags[k],
				                         lf_string_make((const uint8_t*)reference, 1));
				for (i = 0; i < 3; ++i)
				{
					rationals[i].numerator = g.numerator[i];
					rationals[i].denominator = g.denominator[i];
				}
				lf_tiff_editor_set_rationals(x, LF_TIFF_DIRECTORY_GPS, tags[k], rationals, 3);
				if (!lf_tiff_editor_has(x, LF_TIFF_DIRECTORY_GPS, LF_TIFF_TAG_GPS_VERSION))
				{
					static const uint8_t version[4] = {2, 2, 0, 0};
					lf_tiff_editor_set(x, LF_TIFF_DIRECTORY_GPS, LF_TIFF_TAG_GPS_VERSION, LF_TIFF_TYPE_BYTE, 4,
					                   lf_view_u8_make(version, 4));
				}
			}
		}
	}

	if (!allow_iptc || !lf_touches_iptc(e))
	{
		return;
	}

	{
		lf_iptc_dataset_list datasets = {NULL, 0, 0};
		size_t i;
		static const uint8_t escape[3] = {0x1B, 0x25, 0x47};
		static const uint8_t version[2] = {0x00, 0x04};

		if (!lf_parse_iptc(existing_iptc, arena, &datasets))
		{
			return;
		}

		/* Everything written is UTF-8, so the block says so, and text already in it is carried over as the reader reads
		   it. */
		for (i = 0; i < datasets.len; ++i)
		{
			if (is_binary_dataset(&datasets.p[i]))
			{
				continue;
			}
			datasets.p[i].data = iptc_text_copy(arena, datasets.p[i].data);
		}

		/* The character set's escape, which declares UTF-8: record 1, dataset 90, replaced by one. */
		{
			size_t kept = 0;
			for (i = 0; i < datasets.len; ++i)
			{
				if (datasets.p[i].record == 1 && datasets.p[i].number == 90)
				{
					continue;
				}
				datasets.p[kept++] = datasets.p[i];
			}
			datasets.len = kept;
		}
		if (!dataset_push(arena, &datasets, 1, 90, lf_view_u8_make(escape, 3)))
		{
			return;
		}

		{
			bool has_version = false;
			for (i = 0; i < datasets.len; ++i)
			{
				if (datasets.p[i].record == 2 && datasets.p[i].number == 0)
				{
					has_version = true;
				}
			}
			if (!has_version && !dataset_push(arena, &datasets, 2, 0, lf_view_u8_make(version, 2)))
			{
				return;
			}
		}

		if (!replace_one(arena, &datasets, iim_object_name, e->has_title, e->title))
		{
			return;
		}
		if (!replace_one(arena, &datasets, iim_caption, e->has_description, e->description))
		{
			return;
		}
		if (!replace_one(arena, &datasets, iim_copyright, e->has_copyright, e->copyright))
		{
			return;
		}
		if (!replace_one(arena, &datasets, iim_city, e->has_city, e->city))
		{
			return;
		}
		if (!replace_one(arena, &datasets, iim_state, e->has_state, e->state))
		{
			return;
		}
		if (!replace_one(arena, &datasets, iim_country, e->has_country, e->country))
		{
			return;
		}
		if (!replace_one(arena, &datasets, iim_credit, e->has_credit, e->credit))
		{
			return;
		}
		if (!replace_one(arena, &datasets, iim_source, e->has_source, e->source))
		{
			return;
		}
		if (e->has_creators && !replace_values(arena, &datasets, iim_by_line, e->creators.p, e->creators.len))
		{
			return;
		}
		if (e->has_keywords && !replace_values(arena, &datasets, iim_keywords, e->keywords.p, e->keywords.len))
		{
			return;
		}
		if (e->has_date_original &&
		    !write_iptc_date(arena, &datasets, iim_date_created, iim_time_created, e->date_original))
		{
			return;
		}
		if (e->has_date_digitized &&
		    !write_iptc_date(arena, &datasets, iim_digital_date, iim_digital_time, e->date_digitized))
		{
			return;
		}

		if (!sort_datasets(arena, &datasets))
		{
			return;
		}

		out->iptc = lf_serialize_iptc(&datasets, arena);
		out->has_iptc = true;
	}
}

/* ---- Photoshop image resources
   ------------------------------------------------------------------------------------------ */

bool lf_read_photoshop_resources(dd_view_u8 block, dd_arena* arena, lf_photoshop_resource_list* out)
{
	size_t pos = 0;

	while (pos < block.len)
	{
		lf_photoshop_resource_header header;
		lf_photoshop_resource r;
		size_t data;
		void* grown;

		if (!lf_read_photoshop_resource(lf_view_u8_from(block, pos), block.len - pos, &header))
		{
			return false;
		}

		r.id = header.id;
		r.name = lf_view_u8_sub(block, pos + 6, header.name_size);
		data = pos + header.data_offset;
		r.data = lf_view_u8_sub(block, data, header.length);
		r.data_offset = data;

		/* The name and the data are copies: an edit may replace the data, and the block the caller holds is not the
		   resources' to change. */
		{
			dd_slice_u8 name = dd_arena_bytes(arena, r.name.len);
			dd_slice_u8 bytes = dd_arena_bytes(arena, r.data.len);
			if ((name.p == NULL && r.name.len != 0) || (bytes.p == NULL && r.data.len != 0))
			{
				return false;
			}
			if (r.name.len != 0)
			{
				memcpy(name.p, r.name.p, r.name.len);
			}
			if (r.data.len != 0)
			{
				memcpy(bytes.p, r.data.p, r.data.len);
			}
			r.name = lf_slice_u8_view(name);
			r.data = lf_slice_u8_view(bytes);
		}

		grown = out->p;
		{
			lf_photoshop_resource* slot = (lf_photoshop_resource*)lf_draft_push(arena, &grown, &out->len, &out->cap,
			                                                                    sizeof(lf_photoshop_resource),
			                                                                    _Alignof(lf_photoshop_resource));
			out->p = (lf_photoshop_resource*)grown;
			if (slot == NULL)
			{
				return false;
			}
			*slot = r;
		}

		pos += header.size;
	}

	return true;
}

dd_view_u8 lf_serialize_photoshop_resources(const lf_photoshop_resource_list* resources, dd_arena* arena)
{
	lf_byte_list out = {NULL, 0, 0};
	size_t i;

	for (i = 0; i < resources->len; ++i)
	{
		const lf_photoshop_resource* r = &resources->p[i];
		const uint8_t id[2] = {(uint8_t)(r->id >> 8), (uint8_t)r->id};
		const uint8_t empty_name[2] = {0, 0};

		if (!lf_byte_list_append(arena, &out, lf_view_u8_make((const uint8_t*)"8BIM", 4)))
		{
			return lf_view_u8_make(NULL, 0);
		}
		if (!lf_byte_list_append(arena, &out, lf_view_u8_make(id, 2)))
		{
			return lf_view_u8_make(NULL, 0);
		}
		if (r->name.len == 0)
		{
			if (!lf_byte_list_append(arena, &out, lf_view_u8_make(empty_name, 2)))
			{
				return lf_view_u8_make(NULL, 0);
			}
		}
		else if (!lf_byte_list_append(arena, &out, r->name))
		{
			return lf_view_u8_make(NULL, 0);
		}
		if (!lf_byte_list_append_be32(arena, &out, (uint32_t)r->data.len))
		{
			return lf_view_u8_make(NULL, 0);
		}
		if (!lf_byte_list_append(arena, &out, r->data))
		{
			return lf_view_u8_make(NULL, 0);
		}
		if (r->data.len & 1u)
		{
			const uint8_t pad = 0;
			if (!lf_byte_list_append(arena, &out, lf_view_u8_make(&pad, 1)))
			{
				return lf_view_u8_make(NULL, 0);
			}
		}
	}

	return lf_view_u8_make(out.p, out.len);
}

lf_photoshop_resource* lf_find_photoshop_resource(lf_photoshop_resource_list* resources, uint16_t id)
{
	lf_photoshop_resource* first = NULL;
	size_t i;

	for (i = 0; i < resources->len; ++i)
	{
		lf_photoshop_resource* r = &resources->p[i];
		if (r->id != id)
		{
			continue;
		}
		if (r->data.len != 0)
		{
			return r;
		}
		if (first == NULL)
		{
			first = r;
		}
	}

	return first;
}

/* The metadata kinds a split keeps, in the order of its blocks: IPTC, XMP, EXIF and the colour profile. False for a
   resource of no kind it keeps. */
static bool photoshop_kind(uint16_t id, size_t* kind)
{
	switch (id)
	{
	case 0x0404: *kind = 0; return true;
	case 0x0424: *kind = 1; return true;
	case 0x0422: *kind = 2; return true;
	case 0x040f: *kind = 3; return true;
	default: return false;
	}
}

/* The Photoshop resources a file holds, split: each metadata kind from the first resource of its kind that holds
   anything, within the 16 MiB the kinds share, and the rest, except the IPTC digest, in photoshop. Returns whether the
   resources were well formed; what was read before a fault is kept. */
typedef struct lf_photoshop_split
{
	dd_view_u8 blocks[4];
	bool taken[4];
	size_t accepted;
	lf_byte_list photoshop;
} lf_photoshop_split;

/* The split of one resource: a metadata block taken, a rest record kept. */
static void split_resource(dd_arena* arena, lf_photoshop_split* split, dd_view_u8 resources, size_t pos,
                           const lf_photoshop_resource_header* h)
{
	size_t kind;

	if (photoshop_kind(h->id, &kind))
	{
		/* The first resource of a kind takes the kind, even when the cap refuses it. */
		if (h->length == 0 || split->taken[kind])
		{
			return;
		}
		split->taken[kind] = true;
		if (h->length > LF_PHOTOSHOP_MAX_METADATA_BYTES ||
		    split->accepted > LF_PHOTOSHOP_MAX_METADATA_BYTES - h->length)
		{
			return;
		}
		split->accepted += h->length;
		split->blocks[kind] = lf_view_u8_sub(resources, pos + h->data_offset, h->length);
		return;
	}

	if (h->id != 0x0425)
	{
		/* A resource the block ends without its pad byte keeps it, as the writers put it back. */
		dd_view_u8 record = lf_view_u8_sub(resources, pos, h->size);
		if (!lf_byte_list_append(arena, &split->photoshop, record))
		{
			return;
		}
		if (lf_photoshop_lacks_pad(h))
		{
			const uint8_t pad = 0;
			lf_byte_list_append(arena, &split->photoshop, lf_view_u8_make(&pad, 1));
		}
	}
}

_Static_assert(sizeof(lf_photoshop_blocks) == 64, "lf_photoshop_blocks is 64 bytes: a scan's block depends on it");

void lf_split_photoshop_resources(dd_view_u8 resources, bool has_photoshop_signature, dd_arena* arena,
                                  lf_photoshop_parts* out)
{
	static const uint8_t signature[14] = {'P', 'h', 'o', 't', 'o', 's', 'h', 'o', 'p', ' ', '3', '.', '0', 0};
	lf_photoshop_split split;
	dd_view_u8 rest = resources;
	size_t pos = 0;

	memset(&split, 0, sizeof split);
	memset(out, 0, sizeof *out);
	out->well_formed = true;

	if (has_photoshop_signature)
	{
		if (rest.len < sizeof signature || memcmp(rest.p, signature, sizeof signature) != 0)
		{
			out->well_formed = false;
			rest = lf_view_u8_make(NULL, 0);
		}
		else
		{
			rest = lf_view_u8_from(rest, sizeof signature);
		}
	}

	while (out->well_formed && pos + 12u <= rest.len)
	{
		lf_photoshop_resource_header header;
		if (!lf_read_photoshop_resource(lf_view_u8_from(rest, pos), rest.len - pos, &header))
		{
			out->well_formed = false;
			break;
		}
		split_resource(arena, &split, rest, pos, &header);
		pos += header.size;
	}

	out->exif = split.blocks[2];
	out->xmp = split.blocks[1];
	out->iptc = split.blocks[0];
	out->icc = split.blocks[3];
	out->photoshop = lf_view_u8_make(split.photoshop.p, split.photoshop.len);
}

static void layout_photoshop_blocks(dd_packer* p, const void* draft)
{
	const lf_photoshop_parts* d = (const lf_photoshop_parts*)draft;
	const dd_ref root = dd_pack_space(p, sizeof(lf_photoshop_blocks), _Alignof(lf_photoshop_blocks));
	lf_photoshop_blocks* r = (lf_photoshop_blocks*)dd_packer_at(p, root);
	const dd_ref exif = dd_pack_bytes(p, d->exif);
	const dd_ref xmp = dd_pack_bytes(p, d->xmp);
	const dd_ref iptc = dd_pack_bytes(p, d->iptc);
	const dd_ref icc = dd_pack_bytes(p, d->icc);
	const dd_ref photoshop = dd_pack_bytes(p, d->photoshop);

	if (r == NULL)
	{
		return;
	}
	r->exif = exif;
	r->xmp = xmp;
	r->iptc = iptc;
	r->icc = icc;
	r->photoshop = photoshop;
	r->well_formed = d->well_formed ? 1u : 0u;
	r->pad = 0;
}

dd_status lf_parse_photoshop_resources(dd_view_u8 resources, bool has_photoshop_signature, dd_arena* scratch,
                                       dd_pack* pack, const lf_photoshop_blocks** out, dd_error* error)
{
	dd_arena_mark mark;
	lf_photoshop_parts parts;
	const dd_block* block = NULL;
	dd_status status;

	if (out == NULL || pack == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the result is required");
	}
	if (scratch == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "scratch is required");
	}

	mark = dd_arena_save(scratch);
	lf_split_photoshop_resources(resources, has_photoshop_signature, scratch, &parts);
	if (scratch->failed)
	{
		status = lf_fail(error, lf_arena_status(scratch), "the Photoshop resources would not fit in scratch");
	}
	else
	{
		status = dd_pack_make(layout_photoshop_blocks, &parts, LF_PHOTOSHOP_BLOCKS_MAGIC, LF_PHOTOSHOP_BLOCKS_VERSION,
		                      pack, &block);
		if (status != DD_OK)
		{
			status = lf_fail(error, status, "the Photoshop resources could not be packed");
		}
	}
	dd_arena_restore(scratch, mark);
	if (status == DD_OK)
	{
		*out = (const lf_photoshop_blocks*)block;
	}
	return status;
}
