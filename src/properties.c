// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The one table of where each block keeps each property - EXIF's tags, IPTC's datasets and the XMP
// properties the Metadata Working Group, Adobe's media schema and Google's photo sphere schema name - read into
// drafts with what each block states, and the rule the blocks are reconciled by: each read over those before it.
// The faces a packet's region schemas mark, and the people it names, are read here too. A read builds its drafts
// in scratch and packs them once; text stays in the blocks and packets it was read from until that pack, which
// copies it.

#include "libfiles/properties.h"

#include "draft_internal.h"
#include "iptc_internal.h"
#include "libfiles/identify.h"
#include "libfiles/media.h"
#include "libfiles/scan.h"
#include "libfiles/xmp.h"
#include "photo_internal.h"
#include "properties_internal.h"
#include "result_internal.h"
#include "scan_internal.h"
#include "xmp_internal.h"
#include "media_internal.h"

#include <math.h>
#include <string.h>

_Static_assert(sizeof(lf_properties_data) == 560, "lf_properties_data is 560 bytes: the media scan's block embeds it");
_Static_assert(sizeof(lf_properties_result) == 592, "lf_properties_result is 592 bytes");
_Static_assert(sizeof(lf_face_region) == 48, "lf_face_region is 48 bytes");
_Static_assert(sizeof(lf_dated) == 48, "lf_dated is 48 bytes");
_Static_assert(sizeof(lf_media_text) == 16, "lf_media_text is 16 bytes");
_Static_assert((uint32_t)LF_PROPERTY_PEOPLE < 64, "the stated and joined masks hold a bit for each property");

/* The namespaces the table reads that the public header does not name. */
static const dd_string LF_NS_MWG_REGIONS = DD_STR("http://www.metadataworkinggroup.com/schemas/regions/");
static const dd_string LF_NS_ST_AREA = DD_STR("http://ns.adobe.com/xmp/sType/Area#");
static const dd_string LF_NS_MICROSOFT_REGIONS = DD_STR("http://ns.microsoft.com/photo/1.2/");
static const dd_string LF_NS_MICROSOFT_REGION_INFO = DD_STR("http://ns.microsoft.com/photo/1.2/t/RegionInfo#");
static const dd_string LF_NS_MICROSOFT_REGION = DD_STR("http://ns.microsoft.com/photo/1.2/t/Region#");

/* Text lists, in the (items, count, cap) form a draft keeps them in. */
typedef struct lf_text_list
{
	dd_string* p;
	size_t count;
	size_t cap;
} lf_text_list;

typedef struct lf_face_list
{
	lf_face_draft* p;
	size_t count;
	size_t cap;
} lf_face_list;

/* ---- Text ---------------------------------------------------------------------------------------------------- */

static dd_string piece(dd_string s, size_t off, size_t len)
{
	return len == 0 ? dd_string_make(NULL, 0) : dd_string_make(s.p + off, len);
}

static bool is_trim_byte(uint8_t c)
{
	return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\v' || c == 0;
}

/* Text with its white space and NULs cut from both ends. */
static dd_string trimmed(dd_string s)
{
	size_t start = 0;
	size_t end = s.len;

	while (start < end && is_trim_byte(s.p[start]))
	{
		++start;
	}
	while (end > start && is_trim_byte(s.p[end - 1]))
	{
		--end;
	}
	return piece(s, start, end - start);
}

/* Text as a packet holds it, but for NULs at either end. */
static dd_string without_nuls(dd_string s)
{
	size_t start = 0;
	size_t end = s.len;

	while (start < end && s.p[start] == 0)
	{
		++start;
	}
	while (end > start && s.p[end - 1] == 0)
	{
		--end;
	}
	return piece(s, start, end - start);
}

static uint8_t lower_ascii(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c | 0x20) : c;
}

/* Text compared without regard to the case of its ASCII letters. */
static bool ascii_less(dd_string a, dd_string b)
{
	size_t i;

	for (i = 0; i < a.len && i < b.len; ++i)
	{
		const uint8_t x = lower_ascii(a.p[i]);
		const uint8_t y = lower_ascii(b.p[i]);
		if (x != y)
		{
			return x < y;
		}
	}

	return a.len < b.len;
}

static bool ascii_equal(dd_string a, dd_string b)
{
	size_t i;

	if (a.len != b.len)
	{
		return false;
	}
	for (i = 0; i < a.len; ++i)
	{
		if (lower_ascii(a.p[i]) != lower_ascii(b.p[i]))
		{
			return false;
		}
	}

	return true;
}

static size_t index_of(dd_string s, uint8_t c)
{
	size_t i;

	for (i = 0; i < s.len; ++i)
	{
		if (s.p[i] == c)
		{
			return i;
		}
	}

	return SIZE_MAX;
}

/* A decimal number as text, written into digits, which must hold twenty bytes. */
static dd_string index_text(uint8_t* digits, size_t cap, uint64_t value)
{
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(digits, cap));
	lf_string_buf_add_u64(&b, value);
	return lf_string_buf_text(&b);
}

/* The first n of the parts, one after another, in a new piece of scratch. */
static dd_string cat_arena(dd_arena* a, const dd_string* parts, size_t n)
{
	size_t total = 0;
	size_t at = 0;
	size_t i;
	dd_slice_u8 out;

	for (i = 0; i < n; ++i)
	{
		total += parts[i].len;
	}

	if (total == 0)
	{
		return dd_string_make(NULL, 0);
	}
	out = dd_arena_bytes(a, total);
	if (out.p == NULL)
	{
		return dd_string_make(NULL, 0);
	}

	for (i = 0; i < n; ++i)
	{
		if (parts[i].len != 0)
		{
			memcpy(out.p + at, parts[i].p, parts[i].len);
		}
		at += parts[i].len;
	}

	return dd_string_make(out.p, total);
}

/* A real number as XMP writes one: an optional plus sign, which is dropped, then what lf_photo_parse_real reads. */
static bool real_in(dd_string text, double* out)
{
	text = trimmed(text);
	if (text.len != 0 && text.p[0] == '+')
	{
		text = piece(text, 1, text.len - 1);
	}
	return lf_photo_parse_real(text, out);
}

/* ---- Drafts ----------------------------------------------------------------------------------------------------- */

static bool states(const lf_properties_draft* p, lf_property id)
{
	return ((p->stated >> (uint32_t)id) & 1u) != 0;
}

static bool joins(const lf_properties_draft* p, lf_property id)
{
	return ((p->joined >> (uint32_t)id) & 1u) != 0;
}

static void mark_stated(lf_properties_draft* p, lf_property id)
{
	p->stated |= (uint64_t)1 << (uint32_t)id;
}

static void mark_joined(lf_properties_draft* p, lf_property id)
{
	mark_stated(p, id);
	p->joined |= (uint64_t)1 << (uint32_t)id;
}

/* A float as EXIF gives it is stated unless it is +0: -0 is a reading, of an altitude at a reference below sea
   level. */
static bool holds(float value)
{
	uint32_t bits;

	memcpy(&bits, &value, sizeof bits);
	return bits != 0;
}

static void set_text(lf_properties_draft* p, dd_string* field, dd_string value, lf_property id)
{
	if (value.len == 0)
	{
		return;
	}
	*field = value;
	mark_stated(p, id);
}

static void set_real(lf_properties_draft* p, double* field, float value, lf_property id)
{
	if (!holds(value))
	{
		return;
	}
	*field = value;
	mark_stated(p, id);
}

static int32_t clamp_int(int32_t value, int32_t low, int32_t high)
{
	return value < low ? low : value > high ? high : value;
}

static void push_text(dd_arena* a, dd_string** items, size_t* count, size_t* cap, dd_string value)
{
	dd_string* slot = (dd_string*)lf_draft_push(a, (void**)items, count, cap, sizeof(dd_string), _Alignof(dd_string));
	if (slot != NULL)
	{
		*slot = value;
	}
}

static void push_comment(dd_arena* a, lf_media_text_draft** items, size_t* count, size_t* cap, dd_string text,
                         dd_string language)
{
	lf_media_text_draft* slot = (lf_media_text_draft*)lf_draft_push(a, (void**)items, count, cap,
	                                                                sizeof(lf_media_text_draft),
	                                                                _Alignof(lf_media_text_draft));
	if (slot == NULL)
	{
		return;
	}
	slot->text = text;
	slot->language = language;
}

static void push_face(dd_arena* a, lf_face_draft** items, size_t* count, size_t* cap, lf_region_area area,
                      dd_string name, bool has_area)
{
	lf_face_draft* slot = (lf_face_draft*)lf_draft_push(a, (void**)items, count, cap, sizeof(lf_face_draft),
	                                                    _Alignof(lf_face_draft));
	if (slot == NULL)
	{
		return;
	}
	slot->area = area;
	slot->name = name;
	slot->has_area = has_area;
}

static void push_dated(dd_arena* a, lf_dated_draft** items, size_t* count, size_t* cap, lf_date when, uint32_t source)
{
	lf_dated_draft* slot = (lf_dated_draft*)lf_draft_push(a, (void**)items, count, cap, sizeof(lf_dated_draft),
	                                                      _Alignof(lf_dated_draft));
	if (slot == NULL)
	{
		return;
	}
	slot->when = when;
	slot->source = source;
}

/* Each name between semicolons, trimmed, that is not empty: views into text. */
static void names_in(dd_arena* a, dd_string text, lf_text_list* out)
{
	size_t start = 0;
	size_t i;

	for (i = 0; i <= text.len; ++i)
	{
		if (i == text.len || text.p[i] == ';')
		{
			const dd_string name = trimmed(piece(text, start, i - start));
			if (name.len != 0)
			{
				push_text(a, &out->p, &out->count, &out->cap, name);
			}
			start = i + 1;
		}
	}
}

/* Names joined as an artist holds them: each once whatever its case, the first spelling kept, and "; " between them. */
static dd_string joined_names(dd_arena* a, const lf_text_list* names)
{
	bool* keep;
	size_t i;
	size_t j;
	size_t kept = 0;
	size_t total = 0;
	size_t at = 0;
	dd_slice_u8 out;

	if (names->count == 0)
	{
		return dd_string_make(NULL, 0);
	}
	keep = (bool*)dd_arena_array(a, names->count, sizeof(bool), _Alignof(bool));
	if (keep == NULL)
	{
		return dd_string_make(NULL, 0);
	}

	for (i = 0; i < names->count; ++i)
	{
		keep[i] = true;
		for (j = 0; j < i; ++j)
		{
			if (keep[j] && ascii_equal(names->p[j], names->p[i]))
			{
				keep[i] = false;
				break;
			}
		}

		if (!keep[i])
		{
			continue;
		}
		total += names->p[i].len + (kept != 0 ? 2 : 0);
		++kept;
	}

	if (total == 0)
	{
		return dd_string_make(NULL, 0);
	}
	out = dd_arena_bytes(a, total);
	if (out.p == NULL)
	{
		return dd_string_make(NULL, 0);
	}

	kept = 0;
	for (i = 0; i < names->count; ++i)
	{
		if (!keep[i])
		{
			continue;
		}
		if (kept != 0)
		{
			out.p[at++] = ';';
			out.p[at++] = ' ';
		}
		memcpy(out.p + at, names->p[i].p, names->p[i].len);
		at += names->p[i].len;
		++kept;
	}

	return dd_string_make(out.p, total);
}

/* Keywords sorted, each once whatever its case. The sort is stable, so the first spelling of a keyword is the one
   kept. Returns the count kept. */
static size_t sort_unique(dd_string* keys, size_t count)
{
	size_t i;
	size_t kept = 0;

	for (i = 1; i < count; ++i)
	{
		const dd_string key = keys[i];
		size_t j = i;

		while (j > 0 && ascii_less(key, keys[j - 1]))
		{
			keys[j] = keys[j - 1];
			--j;
		}
		keys[j] = key;
	}

	for (i = 0; i < count; ++i)
	{
		if (kept != 0 && ascii_equal(keys[kept - 1], keys[i]))
		{
			continue;
		}
		keys[kept++] = keys[i];
	}

	return kept;
}

/* The first date with a source on the ladder, taking the ladder's rungs in order and the dates in the order they
   were read. */
static const lf_date* first_dated(const lf_properties_draft* p, const uint32_t* ladder, size_t rungs)
{
	size_t i;
	size_t j;

	for (i = 0; i < rungs; ++i)
	{
		for (j = 0; j < p->date_count; ++j)
		{
			if (p->dates[j].source == ladder[i])
			{
				return &p->dates[j].when;
			}
		}
	}

	return NULL;
}

/* created, digitized, modified and year, from the dates: the first of each by the one ladder, the tags that record a
   moment directly ahead of those an editor rewrites. */
static void settle(lf_properties_draft* p)
{
	static const uint32_t original[] = {LF_DATE_SOURCE_EXIF_ORIGINAL, LF_DATE_SOURCE_XMP_EXIF_ORIGINAL,
	                                    LF_DATE_SOURCE_IPTC_CREATED, LF_DATE_SOURCE_XMP_PHOTOSHOP_CREATED};
	static const uint32_t digitized[] = {LF_DATE_SOURCE_EXIF_DIGITIZED, LF_DATE_SOURCE_XMP_EXIF_DIGITIZED,
	                                     LF_DATE_SOURCE_IPTC_DIGITIZED, LF_DATE_SOURCE_XMP_CREATE};
	static const uint32_t modified[] = {LF_DATE_SOURCE_EXIF_MODIFIED, LF_DATE_SOURCE_XMP_MODIFY};
	const lf_date* const first_original = first_dated(p, original, sizeof original / sizeof original[0]);
	const lf_date* const first_digitized = first_dated(p, digitized, sizeof digitized / sizeof digitized[0]);
	const lf_date* const first_modified = first_dated(p, modified, sizeof modified / sizeof modified[0]);

	if (first_original != NULL)
	{
		p->created = *first_original;
	}
	else if (first_digitized != NULL)
	{
		p->created = *first_digitized;
	}
	if (first_digitized != NULL)
	{
		p->digitized = *first_digitized;
	}
	if (first_modified != NULL)
	{
		p->modified = *first_modified;
	}
	if (!states(p, LF_PROPERTY_YEAR) && lf_date_valid(&p->created))
	{
		p->year = p->created.year;
	}
}

/* Replaces a property of into with from's value, and the flags that go with it. */
static void copy_draft(lf_properties_draft* into, const lf_properties_draft* from, lf_property id)
{
	switch (id)
	{
	case LF_PROPERTY_TITLE: into->title = from->title; break;
	case LF_PROPERTY_ARTIST: into->artist = from->artist; break;
	case LF_PROPERTY_ALBUM: into->album = from->album; break;
	case LF_PROPERTY_ALBUM_ARTIST: into->album_artist = from->album_artist; break;
	case LF_PROPERTY_COMPOSER: into->composer = from->composer; break;
	case LF_PROPERTY_PERFORMER: into->performer = from->performer; break;
	case LF_PROPERTY_GENRE: into->genre = from->genre; break;
	case LF_PROPERTY_PUBLISHER: into->publisher = from->publisher; break;
	case LF_PROPERTY_COPYRIGHT: into->copyright = from->copyright; break;
	case LF_PROPERTY_DESCRIPTION: into->description = from->description; break;
	case LF_PROPERTY_SYNOPSIS: into->synopsis = from->synopsis; break;
	case LF_PROPERTY_SHOW: into->show = from->show; break;
	case LF_PROPERTY_ENCODER: into->encoder = from->encoder; break;
	case LF_PROPERTY_CAMERA_MAKE: into->camera_make = from->camera_make; break;
	case LF_PROPERTY_CAMERA_MODEL: into->camera_model = from->camera_model; break;
	case LF_PROPERTY_COMMENTS:
		into->comments = from->comments;
		into->comment_count = from->comment_count;
		into->comment_cap = from->comment_count;
		break;
	case LF_PROPERTY_KEYWORDS:
		into->keywords = from->keywords;
		into->keyword_count = from->keyword_count;
		into->keyword_cap = from->keyword_count;
		break;
	case LF_PROPERTY_RATING:
		into->rating = from->rating;
		into->has_rating = from->has_rating;
		break;
	case LF_PROPERTY_YEAR: into->year = from->year; break;
	case LF_PROPERTY_TRACK:
		into->track = from->track;
		into->track_count = from->track_count;
		break;
	case LF_PROPERTY_DISC:
		into->disc = from->disc;
		into->disc_count = from->disc_count;
		break;
	case LF_PROPERTY_SEASON: into->season = from->season; break;
	case LF_PROPERTY_EPISODE:
		into->episode = from->episode;
		into->episode_count = from->episode_count;
		break;
	case LF_PROPERTY_MEDIA_KIND:
		into->media_kind = from->media_kind;
		into->has_media_kind = from->has_media_kind;
		break;
	case LF_PROPERTY_ORIGINAL_RELEASE: into->original_release = from->original_release; break;
	case LF_PROPERTY_LOCATION:
		into->location = from->location;
		into->has_location = from->has_location;
		break;
	case LF_PROPERTY_ALTITUDE:
		into->altitude = from->altitude;
		into->has_altitude = from->has_altitude;
		break;
	case LF_PROPERTY_SPEED: into->speed = from->speed; break;
	case LF_PROPERTY_LENS: into->lens = from->lens; break;
	case LF_PROPERTY_F_NUMBER: into->f_number = from->f_number; break;
	case LF_PROPERTY_EXPOSURE_TIME: into->exposure_time = from->exposure_time; break;
	case LF_PROPERTY_FOCAL_LENGTH: into->focal_length = from->focal_length; break;
	case LF_PROPERTY_FOCAL_LENGTH_35MM: into->focal_length_35mm = from->focal_length_35mm; break;
	case LF_PROPERTY_ISO_SPEED: into->iso_speed = from->iso_speed; break;
	case LF_PROPERTY_ORIENTATION:
		into->orientation = from->orientation;
		into->has_orientation = from->has_orientation;
		break;
	case LF_PROPERTY_CITY: into->city = from->city; break;
	case LF_PROPERTY_STATE: into->state = from->state; break;
	case LF_PROPERTY_COUNTRY: into->country = from->country; break;
	case LF_PROPERTY_CREDIT: into->credit = from->credit; break;
	case LF_PROPERTY_SOURCE: into->source = from->source; break;
	case LF_PROPERTY_CREATORS:
		into->creators = from->creators;
		into->creator_count = from->creator_count;
		into->creator_cap = from->creator_count;
		break;
	case LF_PROPERTY_COPYRIGHT_URL: into->copyright_url = from->copyright_url; break;
	case LF_PROPERTY_LABEL: into->label = from->label; break;
	case LF_PROPERTY_RAW_FILE_NAME: into->raw_file_name = from->raw_file_name; break;
	case LF_PROPERTY_PANORAMA: into->panorama = from->panorama; break;
	case LF_PROPERTY_PEOPLE:
		into->faces = from->faces;
		into->face_count = from->face_count;
		into->face_cap = from->face_count;
		into->faces_width = from->faces_width;
		into->faces_height = from->faces_height;
		into->people = from->people;
		into->people_count = from->people_count;
		into->people_cap = from->people_count;
		break;
	}
}

/* What a block that joins a property adds to it: IPTC's keywords to those before them, sorted; and its by-lines to the
   artist's names, after them. */
static void join_draft(dd_arena* a, lf_properties_draft* into, const lf_properties_draft* from, lf_property id)
{
	if (id == LF_PROPERTY_KEYWORDS)
	{
		const size_t total = from->keyword_count + into->keyword_count;
		dd_string* merged;
		size_t i;

		if (total == 0)
		{
			into->keywords = NULL;
			into->keyword_count = 0;
			into->keyword_cap = 0;
			return;
		}

		merged = (dd_string*)dd_arena_array(a, total, sizeof(dd_string), _Alignof(dd_string));
		if (merged == NULL)
		{
			return;
		}
		for (i = 0; i < from->keyword_count; ++i)
		{
			merged[i] = from->keywords[i];
		}
		for (i = 0; i < into->keyword_count; ++i)
		{
			merged[from->keyword_count + i] = into->keywords[i];
		}

		into->keywords = merged;
		into->keyword_count = sort_unique(merged, total);
		into->keyword_cap = total;
	}
	else if (id == LF_PROPERTY_ARTIST)
	{
		lf_text_list names = {NULL, 0, 0};

		names_in(a, into->artist, &names);
		names_in(a, from->artist, &names);
		into->artist = joined_names(a, &names);
	}
	else
	{
		copy_draft(into, from, id);
	}
}

/* The one rule: what from states replaces into's, or joins it; from's dates join into's; then the dates settle. */
static void overlay_draft(dd_arena* a, lf_properties_draft* into, const lf_properties_draft* from)
{
	size_t i;

	for (i = 0; i <= (size_t)LF_PROPERTY_PEOPLE; ++i)
	{
		const lf_property id = (lf_property)i;

		if (!states(from, id))
		{
			continue;
		}
		if (joins(from, id))
		{
			join_draft(a, into, from, id);
		}
		else
		{
			copy_draft(into, from, id);
		}
		mark_stated(into, id);
	}

	for (i = 0; i < from->date_count; ++i)
	{
		push_dated(a, &into->dates, &into->date_count, &into->date_cap, from->dates[i].when, from->dates[i].source);
	}

	settle(into);
}

/* ---- EXIF and IPTC dates ---------------------------------------------------------------------------------------- */

static void put(uint8_t* buf, size_t* n, dd_string s)
{
	if (s.len != 0)
	{
		memcpy(buf + *n, s.p, s.len);
	}
	*n += s.len;
}

static void add_exif_date(dd_arena* a, lf_properties_draft* p, const dd_block* b, const lf_exif_date* e,
                          uint32_t source)
{
	lf_date d;

	if (!lf_photo_exif_date(dd_block_string(b, e->text), dd_block_string(b, e->sub_second),
	                        dd_block_string(b, e->offset), &d))
	{
		return;
	}
	push_dated(a, &p->dates, &p->date_count, &p->date_cap, d, source);
}

/* GPSDateStamp's day, CCYY:MM:DD, at the time GPSTimeStamp gives in UTC: the moment of the fix. */
static void add_gps_stamp(dd_arena* a, lf_properties_draft* p, const dd_block* b, const lf_exif_data* m)
{
	const dd_string day = dd_block_string(b, m->gps_date);
	lf_date d = {0};
	uint64_t seconds;

	if (day.len == 0 || !m->has_gps_time)
	{
		return;
	}
	if (!lf_photo_parse_date(cat_arena(a, (const dd_string[]){day, (dd_string)DD_STR(" 00:00:00")}, 2), &d))
	{
		return;
	}

	seconds = (uint64_t)m->gps_time[0] * 3600u + (uint64_t)m->gps_time[1] * 60u + (uint64_t)m->gps_time[2];
	if (seconds >= 24u * 3600u)
	{
		return;
	}

	d.has_time = 1u;
	d.hour = (int32_t)(seconds / 3600u);
	d.minute = (int32_t)(seconds / 60u % 60u);
	d.second = (int32_t)(seconds % 60u);
	d.zone = LF_TIME_ZONE_UTC;
	push_dated(a, &p->dates, &p->date_count, &p->date_cap, d, LF_DATE_SOURCE_EXIF_GPS);
}

/* IPTC's CCYYMMDD, and its HHMMSS+-HHMM when there is one: a day alone is midnight, as the standard means it, and a
   time with no day says nothing. */
static void add_iptc_date(dd_arena* a, lf_properties_draft* p, dd_string day, dd_string time, uint32_t source)
{
	uint8_t text[32];
	size_t n = 0;
	lf_date d = {0};
	bool timed;
	bool zoned = false;
	dd_string zone = dd_string_make(NULL, 0);

	if (day.len != 8 || !lf_photo_is_number(day))
	{
		return;
	}
	timed = time.len >= 6 && lf_photo_is_number(piece(time, 0, 6));

	put(text, &n, piece(day, 0, 4));
	put(text, &n, (dd_string)DD_STR(":"));
	put(text, &n, piece(day, 4, 2));
	put(text, &n, (dd_string)DD_STR(":"));
	put(text, &n, piece(day, 6, 2));

	if (timed)
	{
		put(text, &n, (dd_string)DD_STR(" "));
		put(text, &n, piece(time, 0, 2));
		put(text, &n, (dd_string)DD_STR(":"));
		put(text, &n, piece(time, 2, 2));
		put(text, &n, (dd_string)DD_STR(":"));
		put(text, &n, piece(time, 4, 2));

		if (time.len == 11 && (time.p[6] == '+' || time.p[6] == '-') && lf_photo_is_number(piece(time, 7, 4)))
		{
			zone = cat_arena(a,
			                 (const dd_string[]){piece(time, 6, 1), piece(time, 7, 2), (dd_string)DD_STR(":"),
			                                     piece(time, 9, 2)},
			                 4);
			zoned = true;
		}
	}
	else
	{
		put(text, &n, (dd_string)DD_STR(" 00:00:00"));
	}

	if (!lf_photo_parse_date(dd_string_make(text, n), &d))
	{
		return;
	}

	d.has_time = timed ? 1u : 0u;
	if (zoned)
	{
		lf_photo_read_zone(zone, &d);
	}
	push_dated(a, &p->dates, &p->date_count, &p->date_cap, d, source);
}

/* ---- XMP -------------------------------------------------------------------------------------------------------- */

/* The prefix the packet knows a namespace by, colon and all; empty for one it does not know. */
static dd_string prefix_of(const lf_xmp_meta* m, dd_string uri)
{
	dd_string prefix = dd_string_make(NULL, 0);

	if (!lf_xmp_namespace_prefix(m, uri, &prefix))
	{
		return dd_string_make(NULL, 0);
	}
	return prefix;
}

static bool held(lf_xmp_meta* m, dd_string schema, dd_string path, dd_string* value)
{
	return lf_xmp_get_property(m, schema, path, value, NULL);
}

/* Whether a property is in the form its schema gives it. */
static bool has_form(lf_xmp_meta* m, dd_string schema, dd_string name, bool (*form)(lf_xmp_option))
{
	lf_xmp_option options = 0;

	return lf_xmp_get_property(m, schema, name, NULL, &options) && form(options);
}

/* An alt-text's x-default item. Alt-text whose items are not each simple with a language is refused by the toolkit,
   and reads as none. */
static bool localized(lf_xmp_meta* m, dd_string schema, dd_string name, dd_string* value)
{
	dd_string text = dd_string_make(NULL, 0);

	if (!lf_xmp_get_localized_text(m, schema, name, (dd_string)DD_STR(""), (dd_string)DD_STR("x-default"), NULL, &text,
	                               NULL))
	{
		return false;
	}
	*value = without_nuls(text);
	return true;
}

/* An array's items that hold text, in order. False for a property absent or not an array. */
static bool items(dd_arena* a, lf_xmp_meta* m, dd_string schema, dd_string name, lf_text_list* out)
{
	int32_t count;
	int32_t i;

	out->p = NULL;
	out->count = 0;
	out->cap = 0;
	if (!has_form(m, schema, name, lf_xmp_is_array))
	{
		return false;
	}

	count = lf_xmp_count_array_items(m, schema, name);
	for (i = 1; i <= count; ++i)
	{
		dd_string value = dd_string_make(NULL, 0);

		if (lf_xmp_get_array_item(m, schema, name, i, &value, NULL) && value.len != 0)
		{
			push_text(a, &out->p, &out->count, &out->cap, value);
		}
	}

	return true;
}

static bool rational(lf_xmp_meta* m, dd_string schema, dd_string name, double* out)
{
	dd_string text = dd_string_make(NULL, 0);
	uint32_t numerator = 0;
	uint32_t denominator = 0;

	if (!held(m, schema, name, &text) || !lf_photo_parse_rational(text, &numerator, &denominator))
	{
		return false;
	}
	*out = (double)numerator / (double)denominator;
	return true;
}

static bool real_at(lf_xmp_meta* m, dd_string schema, dd_string path, double* out)
{
	dd_string text = dd_string_make(NULL, 0);

	return held(m, schema, path, &text) && real_in(text, out);
}

/* An area of a positive size, or none. */
static bool area_of(double left, double top, double width, double height, lf_region_area* out)
{
	if (!(width > 0.0) || !(height > 0.0))
	{
		return false;
	}
	out->left = left;
	out->top = top;
	out->width = width;
	out->height = height;
	return true;
}

static void xmp_text(lf_xmp_meta* m, lf_properties_draft* p, dd_string* field, dd_string schema, dd_string name,
                     lf_property id)
{
	dd_string value = dd_string_make(NULL, 0);

	if (!held(m, schema, name, &value))
	{
		return;
	}
	*field = without_nuls(value);
	mark_stated(p, id);
}

static void xmp_alt(lf_xmp_meta* m, lf_properties_draft* p, dd_string* field, dd_string schema, dd_string name,
                    lf_property id)
{
	dd_string value = dd_string_make(NULL, 0);

	if (!localized(m, schema, name, &value))
	{
		return;
	}
	*field = value;
	mark_stated(p, id);
}

static void xmp_rational(lf_xmp_meta* m, lf_properties_draft* p, double* field, dd_string schema, dd_string name,
                         lf_property id)
{
	double value = 0.0;

	if (!rational(m, schema, name, &value))
	{
		return;
	}
	*field = value;
	mark_stated(p, id);
}

/* A date with the zone its text ends in. Text that holds no date is returned in rest, for xmp:CreateDate's year. */
static bool xmp_date(dd_arena* a, lf_xmp_meta* m, lf_properties_draft* p, dd_string schema, dd_string name,
                     uint32_t source, dd_string* rest)
{
	dd_string value = dd_string_make(NULL, 0);
	lf_date d = {0};

	if (!held(m, schema, name, &value))
	{
		return false;
	}
	if (lf_photo_parse_date(value, &d))
	{
		lf_photo_read_zone(value, &d);
		push_dated(a, &p->dates, &p->date_count, &p->date_cap, d, source);
		return false;
	}

	if (rest != NULL)
	{
		*rest = value;
	}
	return true;
}

/* A "number of total" pair - a track or a disc - with both counts at least zero. */
static void xmp_numbered(lf_xmp_meta* m, lf_properties_draft* p, dd_string schema, dd_string name, int32_t* of,
                         int32_t* total, lf_property id)
{
	dd_string value = dd_string_make(NULL, 0);
	int32_t number = 0;
	int32_t count = 0;

	if (!held(m, schema, name, &value))
	{
		return;
	}
	lf_photo_parse_number_pair(value, &number, &count);
	*of = number > 0 ? number : 0;
	*total = count > 0 ? count : 0;
	mark_stated(p, id);
}

/* What Google's photo sphere schema has the file declare: the projection it names, or a panorama in none for a writer
   that names none but sets a property only one writes. */
static uint32_t panorama_of(lf_xmp_meta* m)
{
	const dd_string gpano = LF_XMP_NS_GPANO;
	dd_string projection = dd_string_make(NULL, 0);

	if (held(m, gpano, (dd_string)DD_STR("ProjectionType"), &projection))
	{
		const dd_string text = trimmed(projection);

		if (ascii_equal(text, (dd_string)DD_STR("equirectangular")))
		{
			return LF_PANORAMA_PROJECTION_EQUIRECTANGULAR;
		}
		if (ascii_equal(text, (dd_string)DD_STR("cylindrical")))
		{
			return LF_PANORAMA_PROJECTION_CYLINDRICAL;
		}
		if (text.len != 0)
		{
			return LF_PANORAMA_PROJECTION_UNSPECIFIED;
		}
	}

	if (lf_xmp_exists(m, gpano, (dd_string)DD_STR("UsePanoramaViewer")) ||
	    lf_xmp_exists(m, gpano, (dd_string)DD_STR("FullPanoWidthPixels")) ||
	    lf_xmp_exists(m, gpano, (dd_string)DD_STR("CroppedAreaImageWidthPixels")))
	{
		return LF_PANORAMA_PROJECTION_UNSPECIFIED;
	}

	return LF_PANORAMA_PROJECTION_NONE;
}

/* The faces the Metadata Working Group's regions mark - each mwg-rs:RegionList item whose mwg-rs:Type is Face - and the
   pixels mwg-rs:AppliedToDimensions measured them on. False for a packet without mwg-rs:Regions. */
static bool mwg_faces(dd_arena* a, lf_xmp_meta* m, int32_t* width, int32_t* height, lf_face_list* out)
{
	const dd_string mwg = LF_NS_MWG_REGIONS;
	const dd_string rs = prefix_of(m, mwg);
	const dd_string dim = prefix_of(m, LF_XMP_NS_XMP_DIMENSIONS);
	const dd_string area_prefix = prefix_of(m, LF_NS_ST_AREA);
	dd_string list;
	int32_t count;
	int32_t i;

	out->p = NULL;
	out->count = 0;
	out->cap = 0;
	if (rs.len == 0 || !has_form(m, mwg, (dd_string)DD_STR("Regions"), lf_xmp_is_struct))
	{
		return false;
	}

	if (dim.len != 0)
	{
		const dd_string applied = cat_arena(a,
		                                    (const dd_string[]){(dd_string)DD_STR("Regions/"), rs,
		                                                        (dd_string)DD_STR("AppliedToDimensions/"), dim},
		                                    4);
		double w = 0.0;
		double h = 0.0;

		if (real_at(m, mwg, cat_arena(a, (const dd_string[]){applied, (dd_string)DD_STR("w")}, 2), &w) &&
		    real_at(m, mwg, cat_arena(a, (const dd_string[]){applied, (dd_string)DD_STR("h")}, 2), &h) && w >= 1.0 &&
		    h >= 1.0 && w < 1e9 && h < 1e9)
		{
			*width = (int32_t)lround(w);
			*height = (int32_t)lround(h);
		}
	}

	list = cat_arena(a, (const dd_string[]){(dd_string)DD_STR("Regions/"), rs, (dd_string)DD_STR("RegionList")}, 3);
	count = lf_xmp_count_array_items(m, mwg, list);

	for (i = 1; i <= count; ++i)
	{
		uint8_t digits[24];
		const dd_string parts[] = {list, DD_STR("["), index_text(digits, sizeof digits, (uint64_t)i), DD_STR("]/"), rs};
		const dd_string item = cat_arena(a, parts, 5);
		dd_string type = dd_string_make(NULL, 0);
		dd_string name = dd_string_make(NULL, 0);
		lf_region_area area = {0.0, 0.0, 0.0, 0.0};
		bool has_area = false;

		if (!held(m, mwg, cat_arena(a, (const dd_string[]){item, (dd_string)DD_STR("Type")}, 2), &type) ||
		    !ascii_equal(trimmed(type), (dd_string)DD_STR("Face")))
		{
			continue;
		}

		if (held(m, mwg, cat_arena(a, (const dd_string[]){item, (dd_string)DD_STR("Name")}, 2), &name))
		{
			name = trimmed(without_nuls(name));
		}

		if (area_prefix.len != 0)
		{
			/* The guidelines measure an area from its centre, as fractions of the picture; a writer that gave pixels
			   instead is read against the dimensions it gave beside them. */
			const dd_string at = cat_arena(a, (const dd_string[]){item, (dd_string)DD_STR("Area/"), area_prefix}, 3);
			dd_string unit = dd_string_make(NULL, 0);
			double x = 0.0;
			double y = 0.0;
			double w = 0.0;
			double h = 0.0;
			const bool have_x = real_at(m, mwg, cat_arena(a, (const dd_string[]){at, (dd_string)DD_STR("x")}, 2), &x);
			const bool have_y = real_at(m, mwg, cat_arena(a, (const dd_string[]){at, (dd_string)DD_STR("y")}, 2), &y);
			const bool have_w = real_at(m, mwg, cat_arena(a, (const dd_string[]){at, (dd_string)DD_STR("w")}, 2), &w);
			const bool have_h = real_at(m, mwg, cat_arena(a, (const dd_string[]){at, (dd_string)DD_STR("h")}, 2), &h);
			const bool pixels = held(m, mwg, cat_arena(a, (const dd_string[]){at, (dd_string)DD_STR("unit")}, 2),
			                         &unit) &&
			                    ascii_equal(trimmed(unit), (dd_string)DD_STR("pixel"));

			if (have_x && have_y && have_w && have_h && (!pixels || (*width > 0 && *height > 0)))
			{
				const double sx = pixels ? 1.0 / *width : 1.0;
				const double sy = pixels ? 1.0 / *height : 1.0;

				has_area = area_of((x - w / 2.0) * sx, (y - h / 2.0) * sy, w * sx, h * sy, &area);
			}
		}

		push_face(a, &out->p, &out->count, &out->cap, area, name, has_area);
	}

	return true;
}

/* The faces Microsoft's regions mark, which Windows Photo Gallery wrote: each MPRI:Regions item, with its
   MPReg:PersonDisplayName and its MPReg:Rectangle - the left, the top, the width and the height. False for a packet
   without MP:RegionInfo. */
static bool microsoft_faces(dd_arena* a, lf_xmp_meta* m, lf_face_list* out)
{
	const dd_string regions = LF_NS_MICROSOFT_REGIONS;
	dd_string info;
	dd_string region;
	dd_string list;
	int32_t count;
	int32_t i;

	out->p = NULL;
	out->count = 0;
	out->cap = 0;
	if (prefix_of(m, regions).len == 0 || !has_form(m, regions, (dd_string)DD_STR("RegionInfo"), lf_xmp_is_struct))
	{
		return false;
	}

	info = prefix_of(m, LF_NS_MICROSOFT_REGION_INFO);
	region = prefix_of(m, LF_NS_MICROSOFT_REGION);
	if (info.len == 0 || region.len == 0)
	{
		return true;
	}

	list = cat_arena(a, (const dd_string[]){(dd_string)DD_STR("RegionInfo/"), info, (dd_string)DD_STR("Regions")}, 3);
	count = lf_xmp_count_array_items(m, regions, list);

	for (i = 1; i <= count; ++i)
	{
		uint8_t digits[24];
		const dd_string parts[] = {list, DD_STR("["), index_text(digits, sizeof digits, (uint64_t)i), DD_STR("]/"),
		                           region};
		const dd_string item = cat_arena(a, parts, 5);
		dd_string name = dd_string_make(NULL, 0);
		dd_string rectangle = dd_string_make(NULL, 0);
		lf_region_area area = {0.0, 0.0, 0.0, 0.0};
		bool has_area = false;

		if (held(m, regions, cat_arena(a, (const dd_string[]){item, (dd_string)DD_STR("PersonDisplayName")}, 2), &name))
		{
			name = trimmed(without_nuls(name));
		}

		if (held(m, regions, cat_arena(a, (const dd_string[]){item, (dd_string)DD_STR("Rectangle")}, 2), &rectangle))
		{
			double values[5] = {0.0, 0.0, 0.0, 0.0, 0.0};
			size_t n = 0;
			dd_string rest = rectangle;

			while (n < 5)
			{
				const size_t comma = index_of(rest, ',');
				double value = 0.0;

				if (!real_in(comma == SIZE_MAX ? rest : piece(rest, 0, comma), &value))
				{
					break;
				}
				values[n++] = value;
				if (comma == SIZE_MAX)
				{
					break;
				}
				rest = piece(rest, comma + 1, rest.len - comma - 1);
			}

			if (n == 4)
			{
				has_area = area_of(values[0], values[1], values[2], values[3], &area);
			}
		}

		push_face(a, &out->p, &out->count, &out->cap, area, name, has_area);
	}

	return true;
}

/* The faces a packet marks, and the people it names: the Metadata Working Group's faces where it holds any, else
   Microsoft's, and Iptc4xmpExt:PersonInImage. Stated wherever the packet holds one of them, even empty. */
static void read_people(dd_arena* a, lf_xmp_meta* m, lf_properties_draft* p)
{
	int32_t width = 0;
	int32_t height = 0;
	lf_face_list faces = {NULL, 0, 0};
	lf_face_list microsoft = {NULL, 0, 0};
	lf_text_list in_image = {NULL, 0, 0};
	lf_text_list names = {NULL, 0, 0};
	bool has_faces;
	bool has_in_image;
	size_t i;

	has_faces = mwg_faces(a, m, &width, &height, &faces);
	if (!(has_faces && faces.count != 0) && microsoft_faces(a, m, &microsoft))
	{
		faces = microsoft;
		has_faces = true;
		width = 0;
		height = 0;
	}

	has_in_image = items(a, m, LF_XMP_NS_IPTC_EXT, (dd_string)DD_STR("PersonInImage"), &in_image);
	if (!has_faces && !has_in_image)
	{
		return;
	}

	if (has_faces)
	{
		for (i = 0; i < faces.count; ++i)
		{
			if (faces.p[i].name.len != 0)
			{
				push_text(a, &names.p, &names.count, &names.cap, faces.p[i].name);
			}
		}
	}

	if (has_in_image)
	{
		for (i = 0; i < in_image.count; ++i)
		{
			const dd_string name = trimmed(without_nuls(in_image.p[i]));

			if (name.len != 0)
			{
				push_text(a, &names.p, &names.count, &names.cap, name);
			}
		}
	}

	for (i = 0; i < names.count; ++i)
	{
		size_t j;
		bool seen = false;

		for (j = 0; j < p->people_count && !seen; ++j)
		{
			seen = ascii_equal(p->people[j], names.p[i]);
		}
		if (!seen)
		{
			push_text(a, &p->people, &p->people_count, &p->people_cap, names.p[i]);
		}
	}

	if (has_faces)
	{
		p->faces = faces.p;
		p->face_count = faces.count;
		p->face_cap = faces.count;
	}

	p->faces_width = width;
	p->faces_height = height;
	mark_stated(p, LF_PROPERTY_PEOPLE);
}

/* A packet's properties, read by the table in the order the table gives. */
static void draft_from_xmp(dd_arena* a, lf_xmp_meta* m, lf_properties_draft* p)
{
	const dd_string photoshop = LF_XMP_NS_PHOTOSHOP;
	const dd_string xmp = LF_XMP_NS_XMP;
	const dd_string exif = LF_XMP_NS_EXIF;
	const dd_string exif_aux = LF_XMP_NS_EXIF_AUX;
	const dd_string dc = LF_XMP_NS_DC;
	const dd_string dm = LF_XMP_NS_DM;
	const dd_string tiff = LF_XMP_NS_TIFF;
	const dd_string rights = LF_XMP_NS_XMP_RIGHTS;
	const dd_string camera_raw = LF_XMP_NS_CAMERA_RAW;
	const dd_string microsoft_photo = LF_XMP_NS_MICROSOFT_PHOTO;
	dd_string year_text = dd_string_make(NULL, 0);
	dd_string value = dd_string_make(NULL, 0);
	lf_text_list list = {NULL, 0, 0};

	xmp_date(a, m, p, photoshop, (dd_string)DD_STR("DateCreated"), LF_DATE_SOURCE_XMP_PHOTOSHOP_CREATED, NULL);
	if (xmp_date(a, m, p, xmp, (dd_string)DD_STR("CreateDate"), LF_DATE_SOURCE_XMP_CREATE, &year_text) &&
	    lf_photo_is_number(year_text))
	{
		p->year = lf_photo_leading_int(year_text);
		mark_stated(p, LF_PROPERTY_YEAR);
	}
	xmp_date(a, m, p, xmp, (dd_string)DD_STR("ModifyDate"), LF_DATE_SOURCE_XMP_MODIFY, NULL);
	xmp_date(a, m, p, exif, (dd_string)DD_STR("DateTimeDigitized"), LF_DATE_SOURCE_XMP_EXIF_DIGITIZED, NULL);
	xmp_date(a, m, p, exif, (dd_string)DD_STR("DateTimeOriginal"), LF_DATE_SOURCE_XMP_EXIF_ORIGINAL, NULL);

	/* A coordinate as a pair, or not at all: one half alone would pin the photo to a place neither block states. */
	{
		dd_string latitude = dd_string_make(NULL, 0);
		dd_string longitude = dd_string_make(NULL, 0);
		double lat = 0.0;
		double lon = 0.0;
		const bool has_lat = held(m, exif, (dd_string)DD_STR("GPSLatitude"), &latitude) &&
		                     lf_photo_parse_coordinate(latitude, true, &lat);
		const bool has_lon = held(m, exif, (dd_string)DD_STR("GPSLongitude"), &longitude) &&
		                     lf_photo_parse_coordinate(longitude, false, &lon);

		if (has_lat && has_lon)
		{
			p->location.latitude = lat;
			p->location.longitude = lon;
			p->has_location = true;
			mark_stated(p, LF_PROPERTY_LOCATION);
		}
	}

	xmp_text(m, p, &p->city, photoshop, (dd_string)DD_STR("City"), LF_PROPERTY_CITY);
	xmp_text(m, p, &p->state, photoshop, (dd_string)DD_STR("State"), LF_PROPERTY_STATE);
	xmp_text(m, p, &p->country, photoshop, (dd_string)DD_STR("Country"), LF_PROPERTY_COUNTRY);
	xmp_text(m, p, &p->credit, photoshop, (dd_string)DD_STR("Credit"), LF_PROPERTY_CREDIT);
	xmp_text(m, p, &p->copyright_url, rights, (dd_string)DD_STR("WebStatement"), LF_PROPERTY_COPYRIGHT_URL);
	xmp_text(m, p, &p->source, photoshop, (dd_string)DD_STR("Source"), LF_PROPERTY_SOURCE);

	if (items(a, m, dc, (dd_string)DD_STR("creator"), &list) && list.count != 0)
	{
		p->creators = list.p;
		p->creator_count = list.count;
		p->creator_cap = list.cap;
		mark_stated(p, LF_PROPERTY_CREATORS);
	}

	xmp_alt(m, p, &p->copyright, dc, (dd_string)DD_STR("rights"), LF_PROPERTY_COPYRIGHT);
	xmp_alt(m, p, &p->title, dc, (dd_string)DD_STR("title"), LF_PROPERTY_TITLE);

	/* exif:UserComment, or dm:logComment over it. */
	{
		dd_string comment = dd_string_make(NULL, 0);
		bool has_comment = localized(m, exif, (dd_string)DD_STR("UserComment"), &comment);

		if (held(m, dm, (dd_string)DD_STR("logComment"), &value))
		{
			comment = without_nuls(value);
			has_comment = true;
		}

		if (has_comment)
		{
			push_comment(a, &p->comments, &p->comment_count, &p->comment_cap, comment, dd_string_make(NULL, 0));
			mark_stated(p, LF_PROPERTY_COMMENTS);
		}
	}

	xmp_text(m, p, &p->synopsis, dm, (dd_string)DD_STR("synopsis"), LF_PROPERTY_SYNOPSIS);
	xmp_alt(m, p, &p->description, dc, (dd_string)DD_STR("description"), LF_PROPERTY_DESCRIPTION);

	/* xmp:Rating, -1 to 5; else Windows' MicrosoftPhoto:Rating, a percent read in fifths rounded up. */
	if (held(m, xmp, (dd_string)DD_STR("Rating"), &value))
	{
		p->rating = clamp_int(lf_photo_leading_int(value), -1, 5);
		p->has_rating = true;
		mark_stated(p, LF_PROPERTY_RATING);
	}
	else if (held(m, microsoft_photo, (dd_string)DD_STR("Rating"), &value))
	{
		const int32_t percent = lf_photo_leading_int(value);

		p->rating = clamp_int(percent % 20 != 0 ? percent / 20 + 1 : percent / 20, -1, 5);
		p->has_rating = true;
		mark_stated(p, LF_PROPERTY_RATING);
	}

	xmp_text(m, p, &p->label, xmp, (dd_string)DD_STR("Label"), LF_PROPERTY_LABEL);

	/* An empty dc:subject is the file stating it has no keywords, as a writer that clears them leaves it. */
	if (items(a, m, dc, (dd_string)DD_STR("subject"), &list))
	{
		p->keywords = list.p;
		p->keyword_count = list.count;
		p->keyword_cap = list.cap;
		mark_stated(p, LF_PROPERTY_KEYWORDS);
	}

	xmp_text(m, p, &p->camera_make, tiff, (dd_string)DD_STR("Make"), LF_PROPERTY_CAMERA_MAKE);
	xmp_text(m, p, &p->camera_model, tiff, (dd_string)DD_STR("Model"), LF_PROPERTY_CAMERA_MODEL);
	xmp_text(m, p, &p->album, dm, (dd_string)DD_STR("album"), LF_PROPERTY_ALBUM);
	xmp_text(m, p, &p->album_artist, dm, (dd_string)DD_STR("albumArtist"), LF_PROPERTY_ALBUM_ARTIST);
	xmp_text(m, p, &p->artist, dm, (dd_string)DD_STR("artist"), LF_PROPERTY_ARTIST);
	xmp_text(m, p, &p->genre, dm, (dd_string)DD_STR("genre"), LF_PROPERTY_GENRE);
	xmp_text(m, p, &p->show, dm, (dd_string)DD_STR("show"), LF_PROPERTY_SHOW);

	xmp_numbered(m, p, dm, (dd_string)DD_STR("trackNumber"), &p->track, &p->track_count, LF_PROPERTY_TRACK);
	xmp_numbered(m, p, dm, (dd_string)DD_STR("discNumber"), &p->disc, &p->disc_count, LF_PROPERTY_DISC);
	xmp_numbered(m, p, dm, (dd_string)DD_STR("episode"), &p->episode, &p->episode_count, LF_PROPERTY_EPISODE);

	if (held(m, dm, (dd_string)DD_STR("season"), &value))
	{
		p->season = lf_photo_leading_int(value);
		mark_stated(p, LF_PROPERTY_SEASON);
	}

	/* Whole millimetres, rounded half away from zero; none below zero. */
	{
		double focal35 = 0.0;

		if (rational(m, exif, (dd_string)DD_STR("FocalLengthIn35mmFilm"), &focal35))
		{
			const int32_t rounded = lf_photo_round_to_int(focal35);

			p->focal_length_35mm = rounded > 0 ? rounded : 0;
			mark_stated(p, LF_PROPERTY_FOCAL_LENGTH_35MM);
		}
	}

	xmp_rational(m, p, &p->f_number, exif, (dd_string)DD_STR("FNumber"), LF_PROPERTY_F_NUMBER);
	xmp_rational(m, p, &p->focal_length, exif, (dd_string)DD_STR("FocalLength"), LF_PROPERTY_FOCAL_LENGTH);
	xmp_rational(m, p, &p->exposure_time, exif, (dd_string)DD_STR("ExposureTime"), LF_PROPERTY_EXPOSURE_TIME);

	if (held(m, tiff, (dd_string)DD_STR("Orientation"), &value))
	{
		const int32_t orientation = lf_photo_leading_int(value);

		if (orientation >= 1 && orientation <= 8)
		{
			p->orientation = (uint32_t)orientation;
			p->has_orientation = true;
			mark_stated(p, LF_PROPERTY_ORIENTATION);
		}
	}

	xmp_text(m, p, &p->lens, exif_aux, (dd_string)DD_STR("Lens"), LF_PROPERTY_LENS);
	xmp_text(m, p, &p->raw_file_name, camera_raw, (dd_string)DD_STR("RawFileName"), LF_PROPERTY_RAW_FILE_NAME);

	{
		const uint32_t panorama = panorama_of(m);

		if (panorama != LF_PANORAMA_PROJECTION_NONE)
		{
			p->panorama = panorama;
			mark_stated(p, LF_PROPERTY_PANORAMA);
		}
	}

	read_people(a, m, p);
	settle(p);
}

/* ---- EXIF, IPTC and blocks already made ------------------------------------------------------------------------- */

/* An EXIF block's tags, read by the table. Its text is a view into the block b. */
static void draft_from_exif(dd_arena* a, const dd_block* b, const lf_exif_data* m, lf_properties_draft* p)
{
	if (m->has_orientation)
	{
		p->orientation = m->orientation;
		p->has_orientation = true;
		mark_stated(p, LF_PROPERTY_ORIENTATION);
	}

	set_text(p, &p->camera_make, dd_block_string(b, m->camera_make), LF_PROPERTY_CAMERA_MAKE);
	set_text(p, &p->camera_model, dd_block_string(b, m->camera_model), LF_PROPERTY_CAMERA_MODEL);
	set_text(p, &p->lens, dd_block_string(b, m->lens), LF_PROPERTY_LENS);
	set_text(p, &p->encoder, dd_block_string(b, m->software), LF_PROPERTY_ENCODER);
	set_text(p, &p->artist, dd_block_string(b, m->artist), LF_PROPERTY_ARTIST);
	set_text(p, &p->copyright, dd_block_string(b, m->copyright), LF_PROPERTY_COPYRIGHT);
	set_text(p, &p->description, dd_block_string(b, m->description), LF_PROPERTY_DESCRIPTION);
	set_text(p, &p->title, dd_block_string(b, m->title), LF_PROPERTY_TITLE);

	{
		const dd_string comment = dd_block_string(b, m->comment);

		if (comment.len != 0)
		{
			push_comment(a, &p->comments, &p->comment_count, &p->comment_cap, comment, dd_string_make(NULL, 0));
			mark_stated(p, LF_PROPERTY_COMMENTS);
		}
	}

	/* Windows' XPKeywords: keywords separated by semicolons. */
	{
		lf_text_list keywords = {NULL, 0, 0};

		names_in(a, dd_block_string(b, m->keywords), &keywords);
		if (keywords.count != 0)
		{
			p->keywords = keywords.p;
			p->keyword_count = keywords.count;
			p->keyword_cap = keywords.cap;
			mark_stated(p, LF_PROPERTY_KEYWORDS);
		}
	}

	set_real(p, &p->f_number, m->f_number, LF_PROPERTY_F_NUMBER);
	set_real(p, &p->exposure_time, m->exposure_time, LF_PROPERTY_EXPOSURE_TIME);
	set_real(p, &p->focal_length, m->focal_length, LF_PROPERTY_FOCAL_LENGTH);
	set_real(p, &p->speed, m->speed, LF_PROPERTY_SPEED);

	if (m->focal_length_35mm != 0)
	{
		p->focal_length_35mm = (int32_t)m->focal_length_35mm;
		mark_stated(p, LF_PROPERTY_FOCAL_LENGTH_35MM);
	}

	if (m->iso_speed != 0)
	{
		p->iso_speed = (int32_t)m->iso_speed;
		mark_stated(p, LF_PROPERTY_ISO_SPEED);
	}

	if (m->has_rating)
	{
		p->rating = m->rating;
		p->has_rating = true;
		mark_stated(p, LF_PROPERTY_RATING);
	}

	if (m->has_latitude && m->has_longitude)
	{
		p->location.latitude = m->latitude;
		p->location.longitude = m->longitude;
		p->has_location = true;
		mark_stated(p, LF_PROPERTY_LOCATION);
	}

	if (holds(m->altitude))
	{
		p->altitude = m->altitude;
		p->has_altitude = true;
		mark_stated(p, LF_PROPERTY_ALTITUDE);
	}

	add_exif_date(a, p, b, &m->original, LF_DATE_SOURCE_EXIF_ORIGINAL);
	add_exif_date(a, p, b, &m->digitized, LF_DATE_SOURCE_EXIF_DIGITIZED);
	add_exif_date(a, p, b, &m->modified, LF_DATE_SOURCE_EXIF_MODIFIED);
	add_gps_stamp(a, p, b, m);
	settle(p);
}

/* An IPTC block's datasets, read by the table. Its text is a view into the block. */
static void draft_from_iptc(dd_arena* a, const lf_iptc_fields* f, lf_properties_draft* p)
{
	const dd_block* b = &f->block;
	const lf_ref_list keywords = lf_iptc_keywords(f);
	const lf_ref_list bylines = lf_iptc_bylines(f);
	lf_text_list kept = {NULL, 0, 0};
	size_t i;

	set_text(p, &p->description, dd_block_string(b, f->caption), LF_PROPERTY_DESCRIPTION);
	set_text(p, &p->title, dd_block_string(b, f->object_name), LF_PROPERTY_TITLE);
	set_text(p, &p->city, dd_block_string(b, f->city), LF_PROPERTY_CITY);
	set_text(p, &p->state, dd_block_string(b, f->state), LF_PROPERTY_STATE);
	set_text(p, &p->country, dd_block_string(b, f->country), LF_PROPERTY_COUNTRY);
	set_text(p, &p->credit, dd_block_string(b, f->credit), LF_PROPERTY_CREDIT);
	set_text(p, &p->source, dd_block_string(b, f->source), LF_PROPERTY_SOURCE);
	set_text(p, &p->copyright, dd_block_string(b, f->copyright), LF_PROPERTY_COPYRIGHT);

	add_iptc_date(a, p, dd_block_string(b, f->date_created), dd_block_string(b, f->time_created),
	              LF_DATE_SOURCE_IPTC_CREATED);
	add_iptc_date(a, p, dd_block_string(b, f->digital_creation_date), dd_block_string(b, f->digital_creation_time),
	              LF_DATE_SOURCE_IPTC_DIGITIZED);

	for (i = 0; i < keywords.len; ++i)
	{
		const dd_string keyword = dd_block_string(b, keywords.p[i]);

		if (keyword.len != 0)
		{
			push_text(a, &kept.p, &kept.count, &kept.cap, keyword);
		}
	}

	if (kept.count != 0)
	{
		p->keywords = kept.p;
		p->keyword_count = sort_unique(kept.p, kept.count);
		p->keyword_cap = kept.cap;
		mark_joined(p, LF_PROPERTY_KEYWORDS);
	}

	{
		lf_text_list names = {NULL, 0, 0};

		for (i = 0; i < bylines.len; ++i)
		{
			const dd_string name = trimmed(dd_block_string(b, bylines.p[i]));

			if (name.len != 0)
			{
				push_text(a, &names.p, &names.count, &names.cap, name);
			}
		}

		if (names.count != 0)
		{
			p->artist = joined_names(a, &names);
			mark_joined(p, LF_PROPERTY_ARTIST);
		}
	}

	settle(p);
}

/* A block's properties record, read back into a draft, so that a block already made can be overlaid. */
static void draft_of_record(dd_arena* a, const dd_block* b, const lf_properties_data* r, lf_properties_draft* p)
{
	const lf_media_text_list comments = lf_block_media_texts(b, r->comments);
	const lf_ref_list keywords = lf_block_ref_list(b, r->keywords);
	const lf_ref_list creators = lf_block_ref_list(b, r->creators);
	const lf_ref_list people = lf_block_ref_list(b, r->people);
	const lf_face_region_list faces = lf_block_face_regions(b, r->faces);
	const lf_dated_list dates = lf_block_dates(b, r->dates);
	size_t i;

	p->location = r->location;
	p->altitude = r->altitude;
	p->speed = r->speed;
	p->f_number = r->f_number;
	p->exposure_time = r->exposure_time;
	p->focal_length = r->focal_length;
	p->stated = r->stated;
	p->joined = r->joined;
	p->created = r->created;
	p->original_release = r->original_release;
	p->digitized = r->digitized;
	p->modified = r->modified;

	p->title = dd_block_string(b, r->title);
	p->artist = dd_block_string(b, r->artist);
	p->album = dd_block_string(b, r->album);
	p->album_artist = dd_block_string(b, r->album_artist);
	p->composer = dd_block_string(b, r->composer);
	p->performer = dd_block_string(b, r->performer);
	p->genre = dd_block_string(b, r->genre);
	p->publisher = dd_block_string(b, r->publisher);
	p->copyright = dd_block_string(b, r->copyright);
	p->description = dd_block_string(b, r->description);
	p->synopsis = dd_block_string(b, r->synopsis);
	p->show = dd_block_string(b, r->show);
	p->encoder = dd_block_string(b, r->encoder);
	p->camera_make = dd_block_string(b, r->camera_make);
	p->camera_model = dd_block_string(b, r->camera_model);
	p->lens = dd_block_string(b, r->lens);
	p->city = dd_block_string(b, r->city);
	p->state = dd_block_string(b, r->state);
	p->country = dd_block_string(b, r->country);
	p->credit = dd_block_string(b, r->credit);
	p->source = dd_block_string(b, r->source);
	p->copyright_url = dd_block_string(b, r->copyright_url);
	p->label = dd_block_string(b, r->label);
	p->raw_file_name = dd_block_string(b, r->raw_file_name);

	for (i = 0; i < comments.len; ++i)
	{
		push_comment(a, &p->comments, &p->comment_count, &p->comment_cap, dd_block_string(b, comments.p[i].text),
		             dd_block_string(b, comments.p[i].language));
	}

	for (i = 0; i < keywords.len; ++i)
	{
		push_text(a, &p->keywords, &p->keyword_count, &p->keyword_cap, dd_block_string(b, keywords.p[i]));
	}

	for (i = 0; i < creators.len; ++i)
	{
		push_text(a, &p->creators, &p->creator_count, &p->creator_cap, dd_block_string(b, creators.p[i]));
	}

	for (i = 0; i < people.len; ++i)
	{
		push_text(a, &p->people, &p->people_count, &p->people_cap, dd_block_string(b, people.p[i]));
	}

	for (i = 0; i < faces.len; ++i)
	{
		push_face(a, &p->faces, &p->face_count, &p->face_cap, faces.p[i].area, dd_block_string(b, faces.p[i].name),
		          faces.p[i].has_area != 0);
	}

	for (i = 0; i < dates.len; ++i)
	{
		push_dated(a, &p->dates, &p->date_count, &p->date_cap, dates.p[i].when, dates.p[i].source);
	}

	p->rating = r->rating;
	p->year = r->year;
	p->track = r->track;
	p->track_count = r->track_count;
	p->disc = r->disc;
	p->disc_count = r->disc_count;
	p->season = r->season;
	p->episode = r->episode;
	p->episode_count = r->episode_count;
	p->media_kind = r->media_kind;
	p->focal_length_35mm = r->focal_length_35mm;
	p->iso_speed = r->iso_speed;
	p->faces_width = r->faces_width;
	p->faces_height = r->faces_height;
	p->has_rating = r->has_rating != 0;
	p->has_media_kind = r->has_media_kind != 0;
	p->has_location = r->has_location != 0;
	p->has_altitude = r->has_altitude != 0;
	p->has_orientation = r->has_orientation != 0;
	p->orientation = r->orientation;
	p->panorama = r->panorama;
}

/* ---- Packing ---------------------------------------------------------------------------------------------------- */

/* Each array below is reserved first, then its text is packed after it, in the same order in both passes; its records
   are written once there is a place for them - in the second pass only. */

static dd_span pack_comments(dd_packer* p, const lf_properties_draft* d)
{
	const dd_span array = dd_pack_array(p, d->comment_count, sizeof(lf_media_text), _Alignof(lf_media_text));
	lf_media_text* out = (lf_media_text*)dd_packer_records(p, array);
	size_t i;

	for (i = 0; i < d->comment_count; ++i)
	{
		lf_media_text t;

		t.text = dd_pack_string(p, d->comments[i].text);
		t.language = dd_pack_string(p, d->comments[i].language);
		if (out != NULL)
		{
			out[i] = t;
		}
	}

	return array;
}

static dd_span pack_strings(dd_packer* p, const dd_string* items, size_t count)
{
	const dd_span array = dd_pack_array(p, count, sizeof(dd_ref), _Alignof(dd_ref));
	dd_ref* out = (dd_ref*)dd_packer_records(p, array);
	size_t i;

	for (i = 0; i < count; ++i)
	{
		const dd_ref text = dd_pack_string(p, items[i]);
		if (out != NULL)
		{
			out[i] = text;
		}
	}

	return array;
}

static dd_span pack_faces(dd_packer* p, const lf_face_draft* items, size_t count)
{
	const dd_span array = dd_pack_array(p, count, sizeof(lf_face_region), _Alignof(lf_face_region));
	lf_face_region* out = (lf_face_region*)dd_packer_records(p, array);
	size_t i;

	for (i = 0; i < count; ++i)
	{
		lf_face_region f;

		f.area = items[i].area;
		f.name = dd_pack_string(p, items[i].name);
		f.has_area = items[i].has_area ? 1u : 0u;
		f.pad = 0;
		if (out != NULL)
		{
			out[i] = f;
		}
	}

	return array;
}

static dd_span pack_dates(dd_packer* p, const lf_dated_draft* items, size_t count)
{
	const dd_span array = dd_pack_array(p, count, sizeof(lf_dated), _Alignof(lf_dated));
	lf_dated* out = (lf_dated*)dd_packer_records(p, array);
	size_t i;

	for (i = 0; i < count; ++i)
	{
		lf_dated d;

		d.when = items[i].when;
		d.source = items[i].source;
		d.pad = 0;
		if (out != NULL)
		{
			out[i] = d;
		}
	}

	return array;
}

void lf_pack_properties_data(dd_packer* p, const lf_properties_draft* d, lf_properties_data* out)
{
	const dd_ref title = dd_pack_string(p, d->title);
	const dd_ref artist = dd_pack_string(p, d->artist);
	const dd_ref album = dd_pack_string(p, d->album);
	const dd_ref album_artist = dd_pack_string(p, d->album_artist);
	const dd_ref composer = dd_pack_string(p, d->composer);
	const dd_ref performer = dd_pack_string(p, d->performer);
	const dd_ref genre = dd_pack_string(p, d->genre);
	const dd_ref publisher = dd_pack_string(p, d->publisher);
	const dd_ref copyright = dd_pack_string(p, d->copyright);
	const dd_ref description = dd_pack_string(p, d->description);
	const dd_ref synopsis = dd_pack_string(p, d->synopsis);
	const dd_ref show = dd_pack_string(p, d->show);
	const dd_ref encoder = dd_pack_string(p, d->encoder);
	const dd_ref camera_make = dd_pack_string(p, d->camera_make);
	const dd_ref camera_model = dd_pack_string(p, d->camera_model);
	const dd_ref lens = dd_pack_string(p, d->lens);
	const dd_ref city = dd_pack_string(p, d->city);
	const dd_ref state = dd_pack_string(p, d->state);
	const dd_ref country = dd_pack_string(p, d->country);
	const dd_ref credit = dd_pack_string(p, d->credit);
	const dd_ref source = dd_pack_string(p, d->source);
	const dd_ref copyright_url = dd_pack_string(p, d->copyright_url);
	const dd_ref label = dd_pack_string(p, d->label);
	const dd_ref raw_file_name = dd_pack_string(p, d->raw_file_name);
	const dd_span comments = pack_comments(p, d);
	const dd_span keywords = pack_strings(p, d->keywords, d->keyword_count);
	const dd_span creators = pack_strings(p, d->creators, d->creator_count);
	const dd_span people = pack_strings(p, d->people, d->people_count);
	const dd_span faces = pack_faces(p, d->faces, d->face_count);
	const dd_span dates = pack_dates(p, d->dates, d->date_count);

	if (out == NULL)
	{
		return;
	}

	out->location = d->location;
	out->altitude = d->altitude;
	out->speed = d->speed;
	out->f_number = d->f_number;
	out->exposure_time = d->exposure_time;
	out->focal_length = d->focal_length;
	out->stated = d->stated;
	out->joined = d->joined;
	out->created = d->created;
	out->original_release = d->original_release;
	out->digitized = d->digitized;
	out->modified = d->modified;
	out->title = title;
	out->artist = artist;
	out->album = album;
	out->album_artist = album_artist;
	out->composer = composer;
	out->performer = performer;
	out->genre = genre;
	out->publisher = publisher;
	out->copyright = copyright;
	out->description = description;
	out->synopsis = synopsis;
	out->show = show;
	out->encoder = encoder;
	out->camera_make = camera_make;
	out->camera_model = camera_model;
	out->lens = lens;
	out->city = city;
	out->state = state;
	out->country = country;
	out->credit = credit;
	out->source = source;
	out->copyright_url = copyright_url;
	out->label = label;
	out->raw_file_name = raw_file_name;
	out->comments = comments;
	out->keywords = keywords;
	out->creators = creators;
	out->people = people;
	out->faces = faces;
	out->dates = dates;
	out->rating = d->rating;
	out->year = d->year;
	out->track = d->track;
	out->track_count = d->track_count;
	out->disc = d->disc;
	out->disc_count = d->disc_count;
	out->season = d->season;
	out->episode = d->episode;
	out->episode_count = d->episode_count;
	out->media_kind = d->media_kind;
	out->focal_length_35mm = d->focal_length_35mm;
	out->iso_speed = d->iso_speed;
	out->faces_width = d->faces_width;
	out->faces_height = d->faces_height;
	out->has_rating = d->has_rating ? 1u : 0u;
	out->has_media_kind = d->has_media_kind ? 1u : 0u;
	out->has_location = d->has_location ? 1u : 0u;
	out->has_altitude = d->has_altitude ? 1u : 0u;
	out->has_orientation = d->has_orientation ? 1u : 0u;
	out->orientation = d->orientation;
	out->panorama = d->panorama;
	out->pad = 0;
}

static void layout_properties_result(dd_packer* p, const void* draft)
{
	const lf_properties_outcome* o = (const lf_properties_outcome*)draft;
	const dd_ref root = dd_pack_space(p, sizeof(lf_properties_result), _Alignof(lf_properties_result));
	const dd_ref text = dd_pack_string(p, o->text);
	lf_properties_result* r = (lf_properties_result*)dd_packer_at(p, root);

	lf_pack_properties_data(p, &o->values, r != NULL ? &r->values : NULL);
	if (r == NULL)
	{
		return;
	}

	r->error.status = (uint32_t)o->status;
	r->error.text = text;
	r->pad = 0;
}

/* ---- Calls ------------------------------------------------------------------------------------------------------ */

static lf_properties_outcome* outcome_new(dd_arena* a)
{
	return (lf_properties_outcome*)dd_arena_alloc(a, sizeof(lf_properties_outcome), _Alignof(lf_properties_outcome));
}

/* Records a failure. Where the text is empty, the status's own name stands in for it. */
static void set_failure(lf_properties_outcome* o, dd_status status, dd_string text)
{
	o->status = status;
	o->text = text.len != 0 ? text : dd_status_name(status);
}

/* What a scan reports as its status: its own failure, or a malformed file, where it has text or did not read the
   picture's header. */
static void scan_status(lf_properties_outcome* o, dd_status code, dd_string text, bool success)
{
	if (code != DD_OK)
	{
		set_failure(o, code, text);
	}
	else if (!success || text.len != 0)
	{
		set_failure(o, DD_MALFORMED, text);
	}
}

/* Parses a packet, after the JPEG APP1 signature if one leads it. The signature ends in the NUL that ends the segment's
   header. */
static bool parse_packet(lf_xmp_meta* meta, dd_view_u8 packet)
{
	const dd_string signature = DD_STR("http://ns.adobe.com/xap/1.0/\0");
	dd_string text = dd_string_make(packet.p, packet.len);

	if (text.len > signature.len && memcmp(text.p, signature.p, signature.len) == 0)
	{
		text = piece(text, signature.len, text.len - signature.len);
	}

	return lf_xmp_meta_parse(meta, text);
}

/* A packet parsed in scratch: its nodes and namespaces come from the arena, and go when it is restored. Null, with the
   arena failed, when it refuses. */
static lf_xmp_meta* scratch_packet(dd_arena* arena)
{
	lf_xmp_meta* meta = lf_xmp_meta_in_scratch(arena);

	if (meta == NULL)
	{
		arena->failed = true;
	}
	return meta;
}

/* Overlays a packet's properties on the values. A packet the toolkit rejects whole fails the read, with the reason it
   gives. */
static void add_packet(dd_arena* arena, lf_properties_outcome* o, dd_view_u8 packet)
{
	lf_xmp_meta* meta;
	lf_properties_draft from;

	if (packet.len == 0)
	{
		return;
	}
	meta = scratch_packet(arena);
	if (meta == NULL)
	{
		return;
	}

	if (parse_packet(meta, packet))
	{
		memset(&from, 0, sizeof from);
		draft_from_xmp(arena, meta, &from);
		overlay_draft(arena, &o->values, &from);
	}
	else if (o->status == DD_OK)
	{
		const dd_error e = lf_xmp_meta_status(meta);

		o->status = e.status;
		o->text = dd_arena_string(arena, e.text[0] != '\0' ? dd_string_cstr(e.text) : dd_status_name(e.status));
	}
}

dd_status lf_properties_of_still(dd_arena* arena, const lf_still_parts* parts, lf_properties_outcome* o)
{
	lf_properties_draft from;

	/* Each block is read and packed in arena, where it stays until the caller restores it: the drafts point into it. */
	if (parts->tiff_metadata != NULL)
	{
		memset(&from, 0, sizeof from);
		draft_from_exif(arena, parts->tiff_block, parts->tiff_metadata, &from);
		overlay_draft(arena, &o->values, &from);
	}
	else if (parts->exif.len != 0)
	{
		const lf_exif_metadata* exif = lf_exif_read_in(arena, parts->exif);

		if (exif != NULL)
		{
			memset(&from, 0, sizeof from);
			draft_from_exif(arena, &exif->block, &exif->data, &from);
			overlay_draft(arena, &o->values, &from);
		}
	}

	if (parts->iptc.len != 0)
	{
		const lf_iptc_fields* iptc = lf_iptc_read_in(arena, parts->iptc);

		if (iptc != NULL)
		{
			memset(&from, 0, sizeof from);
			draft_from_iptc(arena, iptc, &from);
			overlay_draft(arena, &o->values, &from);
		}
	}

	add_packet(arena, o, parts->xmp);

	if (!o->values.has_orientation && parts->has_orientation)
	{
		o->values.has_orientation = true;
		o->values.orientation = parts->orientation;
	}

	return arena->failed ? lf_arena_status(arena) : DD_OK;
}

dd_status lf_properties_of_media(dd_arena* arena, const lf_properties_draft* tags, dd_view_u8 xmp,
                                 lf_properties_outcome* o)
{
	o->values = *tags;
	if (o->values.year != 0)
	{
		mark_stated(&o->values, LF_PROPERTY_YEAR);
	}
	add_packet(arena, o, xmp);
	return arena->failed ? lf_arena_status(arena) : DD_OK;
}

/* The parts a packed scan holds, as lf_properties_of_still reads them. */
static lf_still_parts parts_of_scan(const lf_scan_parts* scanned)
{
	lf_still_parts parts;

	memset(&parts, 0, sizeof parts);
	parts.exif = lf_scan_parts_bytes(scanned, LF_PART_EXIF);
	parts.iptc = lf_scan_parts_bytes(scanned, LF_PART_IPTC);
	parts.xmp = lf_scan_parts_bytes(scanned, LF_PART_XMP);
	if (lf_scan_has(&scanned->record, LF_SCAN_TIFF_METADATA))
	{
		parts.tiff_block = &scanned->block;
		parts.tiff_metadata = &scanned->tiff_metadata;
	}
	parts.has_orientation = lf_scan_has(&scanned->record, LF_SCAN_HAS_ORIENTATION);
	parts.orientation = scanned->record.orientation;
	return parts;
}

static dd_status values_of_scan(dd_arena* arena, const lf_scan_parts* scanned, lf_properties_outcome* o)
{
	const lf_still_parts parts = parts_of_scan(scanned);

	scan_status(o, lf_error_record_status(&scanned->error), dd_block_string(&scanned->block, scanned->error.text),
	            lf_scan_has(&scanned->record, LF_SCAN_SUCCESS));
	return lf_properties_of_still(arena, &parts, o);
}

static dd_status values_of_media(dd_arena* arena, const lf_media_scan_result* scanned, lf_properties_outcome* o)
{
	lf_properties_draft tags;

	memset(&tags, 0, sizeof tags);
	scan_status(o, lf_error_record_status(&scanned->error), dd_block_string(&scanned->block, scanned->error.text),
	            scanned->success != 0);
	draft_of_record(arena, &scanned->block, &scanned->properties, &tags);
	{
		const dd_status status = o->status;
		const dd_string text = o->text;
		const dd_status read = lf_properties_of_media(arena, &tags, dd_block_bytes(&scanned->block, scanned->xmp), o);
		if (status != DD_OK)
		{
			o->status = status;
			o->text = text;
		}
		return read;
	}
}

/* Identifies a file, scans it for the kind of file it is, and reads the values of its scan, all in arena. A file
   shorter than sixteen bytes, or one neither a scanner nor a media reader takes, reads as a failure in the result. */
static dd_status read_file_values(dd_arena* arena, const dd_file_reader* file, const lf_scan_limits* limits,
                                  lf_properties_outcome* o, dd_error* error)
{
	lf_scan_options options;
	lf_scan_run run;
	dd_status status;

	memset(&options, 0, sizeof options);
	options.intent = LF_SCAN_INTENT_INDEX;
	if (limits != NULL)
	{
		options.limits = *limits;
	}

	status = lf_scan_run_file(file, LF_FILE_BLOCK_SIZE, &options, arena, &run);
	if (status != DD_OK)
	{
		return lf_fail(error, status, "the scan's scratch ran out");
	}

	if (run.media)
	{
		const lf_media_draft* m = run.media_draft;
		dd_status kept;
		dd_string kept_text;

		scan_status(o, m->error_status, m->error_text, m->success);
		kept = o->status;
		kept_text = o->text;
		status = lf_properties_of_media(arena, &m->properties, m->xmp, o);
		if (kept != DD_OK)
		{
			o->status = kept;
			o->text = kept_text;
		}
	}
	else
	{
		const lf_scan_draft* d = run.still;
		lf_still_parts parts;

		scan_status(o, d->error_status, d->error_text, d->success);
		memset(&parts, 0, sizeof parts);
		parts.exif = d->exif;
		parts.iptc = d->iptc;
		parts.xmp = d->xmp;
		parts.has_orientation = d->has_orientation;
		parts.orientation = d->orientation;
		if (d->has_tiff_metadata)
		{
			const lf_exif_metadata* tiff = lf_exif_metadata_in(arena, &d->tiff_metadata);
			if (tiff != NULL)
			{
				parts.tiff_block = &tiff->block;
				parts.tiff_metadata = &tiff->data;
			}
		}
		status = lf_properties_of_still(arena, &parts, o);
	}
	return status != DD_OK ? lf_fail(error, status, "the properties' scratch ran out") : DD_OK;
}

/* Packs the outcome into the caller's block, or reports the call's own failure. */
static dd_status deliver(dd_arena* arena, const lf_properties_outcome* o, dd_pack* pack,
                         const lf_properties_result** out, dd_error* error)
{
	const dd_block* block = NULL;
	dd_status status;

	if (o == NULL || arena->failed)
	{
		return lf_fail(error, lf_arena_status(arena), "out of memory");
	}
	status = dd_pack_make(layout_properties_result, o, LF_PROPERTIES_RESULT_MAGIC, LF_PROPERTIES_RESULT_VERSION, pack,
	                      &block);
	if (status != DD_OK)
	{
		return lf_fail(error, status, "the properties could not be packed");
	}
	*out = (const lf_properties_result*)block;
	return DD_OK;
}

/* The checks every call makes before it starts: somewhere for the result, scratch to work in. */
static dd_status call_check(dd_arena* scratch, dd_pack* pack, const lf_properties_result** out, dd_error* error)
{
	if (out == NULL || pack == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the result is required");
	}
	if (scratch == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "scratch is required");
	}
	return DD_OK;
}

/* ---- The public functions --------------------------------------------------------------------------------------- */

dd_status lf_properties_from_exif_record(const dd_block* block, const lf_exif_data* data, dd_arena* scratch,
                                         dd_pack* pack, const lf_properties_result** out, dd_error* error)
{
	dd_arena_mark mark;
	lf_properties_outcome* o;
	dd_status status = call_check(scratch, pack, out, error);

	if (status != DD_OK)
	{
		return status;
	}
	if (block == NULL || data == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the EXIF record is required");
	}

	mark = dd_arena_save(scratch);
	o = outcome_new(scratch);
	if (o != NULL)
	{
		draft_from_exif(scratch, block, data, &o->values);
	}
	status = deliver(scratch, o, pack, out, error);
	dd_arena_restore(scratch, mark);
	return status;
}

dd_status lf_properties_from_exif(const lf_exif_metadata* exif, dd_arena* scratch, dd_pack* pack,
                                  const lf_properties_result** out, dd_error* error)
{
	if (exif == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the EXIF block is required");
	}
	return lf_properties_from_exif_record(&exif->block, &exif->data, scratch, pack, out, error);
}

dd_status lf_properties_from_scan_exif(const lf_scan_parts* scanned, dd_arena* scratch, dd_pack* pack,
                                       const lf_properties_result** out, dd_error* error)
{
	dd_arena_mark mark;
	lf_properties_outcome* o;
	dd_status status = call_check(scratch, pack, out, error);

	if (status != DD_OK)
	{
		return status;
	}
	if (scanned == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the scan is required");
	}

	mark = dd_arena_save(scratch);
	o = outcome_new(scratch);
	if (o != NULL && lf_scan_has(&scanned->record, LF_SCAN_TIFF_METADATA))
	{
		draft_from_exif(scratch, &scanned->block, &scanned->tiff_metadata, &o->values);
	}
	status = deliver(scratch, o, pack, out, error);
	dd_arena_restore(scratch, mark);
	return status;
}

dd_status lf_properties_from_iptc(const lf_iptc_fields* iptc, dd_arena* scratch, dd_pack* pack,
                                  const lf_properties_result** out, dd_error* error)
{
	dd_arena_mark mark;
	lf_properties_outcome* o;
	dd_status status = call_check(scratch, pack, out, error);

	if (status != DD_OK)
	{
		return status;
	}
	if (iptc == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the IPTC fields are required");
	}

	mark = dd_arena_save(scratch);
	o = outcome_new(scratch);
	if (o != NULL)
	{
		draft_from_iptc(scratch, iptc, &o->values);
	}
	status = deliver(scratch, o, pack, out, error);
	dd_arena_restore(scratch, mark);
	return status;
}

dd_status lf_properties_from_xmp_meta(lf_xmp_meta* packet, dd_arena* scratch, dd_pack* pack,
                                      const lf_properties_result** out, dd_error* error)
{
	dd_arena_mark mark;
	lf_properties_outcome* o;
	dd_status status = call_check(scratch, pack, out, error);

	if (status != DD_OK)
	{
		return status;
	}
	if (packet == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the packet is required");
	}

	mark = dd_arena_save(scratch);
	o = outcome_new(scratch);
	if (o != NULL)
	{
		draft_from_xmp(scratch, packet, &o->values);
	}
	status = deliver(scratch, o, pack, out, error);
	dd_arena_restore(scratch, mark);
	return status;
}

dd_status lf_properties_from_xmp_bytes(dd_view_u8 packet, dd_arena* scratch, dd_pack* pack,
                                       const lf_properties_result** out, dd_error* error)
{
	dd_arena_mark mark;
	lf_properties_outcome* o;
	dd_status status = call_check(scratch, pack, out, error);

	if (status != DD_OK)
	{
		return status;
	}

	mark = dd_arena_save(scratch);
	o = outcome_new(scratch);
	if (o != NULL && packet.len != 0)
	{
		lf_xmp_meta* meta = scratch_packet(scratch);

		if (meta != NULL && parse_packet(meta, packet))
		{
			draft_from_xmp(scratch, meta, &o->values);
		}
	}
	status = deliver(scratch, o, pack, out, error);
	dd_arena_restore(scratch, mark);
	return status;
}

dd_status lf_properties_overlay(const lf_properties_result* into, const lf_properties_result* from, dd_arena* scratch,
                                dd_pack* pack, const lf_properties_result** out, dd_error* error)
{
	dd_arena_mark mark;
	lf_properties_outcome* o;
	lf_properties_draft over;
	dd_status status = call_check(scratch, pack, out, error);

	if (status != DD_OK)
	{
		return status;
	}
	if (into == NULL || from == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "both results are required");
	}

	mark = dd_arena_save(scratch);
	o = outcome_new(scratch);
	if (o != NULL)
	{
		memset(&over, 0, sizeof over);
		draft_of_record(scratch, &into->block, &into->values, &o->values);
		draft_of_record(scratch, &from->block, &from->values, &over);
		overlay_draft(scratch, &o->values, &over);

		if (lf_error_record_status(&into->error) != DD_OK)
		{
			set_failure(o, lf_error_record_status(&into->error), dd_block_string(&into->block, into->error.text));
		}
		else if (lf_error_record_status(&from->error) != DD_OK)
		{
			set_failure(o, lf_error_record_status(&from->error), dd_block_string(&from->block, from->error.text));
		}
	}
	status = deliver(scratch, o, pack, out, error);
	dd_arena_restore(scratch, mark);
	return status;
}

dd_status lf_read_properties_scanned(const lf_scan_parts* scanned, dd_arena* scratch, dd_pack* pack,
                                     const lf_properties_result** out, dd_error* error)
{
	dd_arena_mark mark;
	lf_properties_outcome* o;
	dd_status status = call_check(scratch, pack, out, error);

	if (status != DD_OK)
	{
		return status;
	}
	if (scanned == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the scan is required");
	}

	mark = dd_arena_save(scratch);
	o = outcome_new(scratch);
	if (o != NULL)
	{
		status = values_of_scan(scratch, scanned, o);
	}
	if (status == DD_OK)
	{
		status = deliver(scratch, o, pack, out, error);
	}
	else
	{
		status = lf_fail(error, status, "out of memory");
	}
	dd_arena_restore(scratch, mark);
	return status;
}

dd_status lf_read_properties_media_scanned(const struct lf_media_scan_result* scanned, dd_arena* scratch, dd_pack* pack,
                                           const lf_properties_result** out, dd_error* error)
{
	dd_arena_mark mark;
	lf_properties_outcome* o;
	dd_status status = call_check(scratch, pack, out, error);

	if (status != DD_OK)
	{
		return status;
	}
	if (scanned == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the scan is required");
	}

	mark = dd_arena_save(scratch);
	o = outcome_new(scratch);
	if (o != NULL)
	{
		status = values_of_media(scratch, scanned, o);
	}
	if (status == DD_OK)
	{
		status = deliver(scratch, o, pack, out, error);
	}
	else
	{
		status = lf_fail(error, status, "out of memory");
	}
	dd_arena_restore(scratch, mark);
	return status;
}

dd_status lf_read_properties(const dd_file_reader* file, const lf_scan_limits* limits, dd_arena* scratch, dd_pack* pack,
                             const lf_properties_result** out, dd_error* error)
{
	dd_arena_mark mark;
	lf_properties_outcome* o;
	dd_status status = call_check(scratch, pack, out, error);

	if (status != DD_OK)
	{
		return status;
	}
	if (file == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the file is required");
	}

	mark = dd_arena_save(scratch);
	o = outcome_new(scratch);
	if (o != NULL)
	{
		status = read_file_values(scratch, file, limits, o, error);
	}
	if (status == DD_OK)
	{
		status = deliver(scratch, o, pack, out, error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}
