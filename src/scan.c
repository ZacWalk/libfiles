// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Format detection, the scan run that identifies a file and dispatches to each format's scanner, the record
// and the locators it makes, the packed scan, the read by locator and the folder scan, and the structure-row helpers
// the scanners share.

#include "scan_internal.h"

#include "identify_internal.h"
#include "libfiles/identify.h"
#include "libfiles/scan.h"
#include "media_internal.h"
#include "properties_internal.h"
#include "result_internal.h"

#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(lf_locator) == 32, "lf_locator is 32 bytes");
_Static_assert(_Alignof(lf_locator) == 8, "lf_locator aligns to 8");
_Static_assert(sizeof(lf_short_text) == 64, "lf_short_text is 64 bytes");
_Static_assert(sizeof(lf_scan_record) == 1280,
               "lf_scan_record is 1280 bytes: its layout is part of the packed scan's version");
_Static_assert(_Alignof(lf_scan_record) == 8, "lf_scan_record aligns to 8");
_Static_assert(sizeof(lf_scan_parts) == 1672, "lf_scan_parts is 1672 bytes: the block's layout is part of its version");
_Static_assert(sizeof(lf_photoshop_blocks) == 64, "lf_photoshop_blocks is 64 bytes");
_Static_assert(sizeof(lf_embedded_image) == 48, "lf_embedded_image is 48 bytes");
_Static_assert(_Alignof(lf_embedded_image) == 8, "types.h reads embedded images at an alignment of 8");

/* ---- Format detection ------------------------------------------------------------------------------------------- */

static uint32_t head_le32(dd_view_u8 h, size_t offset)
{
	return lf_load_le32(h.p + offset);
}

static uint16_t head_le16(dd_view_u8 h)
{
	return lf_load_le16(h.p);
}

static bool has_heif_brand(dd_view_u8 h)
{
	static const char brands[12][5] = {"heic", "heix", "hevc", "hevx", "heim", "heis",
	                                   "hevm", "hevs", "mif1", "msf1", "avif", "avis"};
	size_t i;

	if (h.len < 12u)
	{
		return false;
	}
	if (!lf_starts_with(lf_view_u8_from(h, 4), (dd_string)DD_STR("ftyp")))
	{
		return false;
	}

	for (i = 0; i < sizeof brands / sizeof brands[0]; ++i)
	{
		if (memcmp(h.p + 8, brands[i], 4) == 0)
		{
			return true;
		}
	}
	return false;
}

lf_image_format lf_detect_image_format(dd_view_u8 h)
{
	uint16_t order;

	if (h.len < 4)
	{
		return LF_IMAGE_FORMAT_UNKNOWN;
	}

	if (head_le32(h, 0) == 0x53504238)
	{
		return LF_IMAGE_FORMAT_PSD; /* 8BPS */
	}
	if (head_le32(h, 0) == 0x38464947)
	{
		return LF_IMAGE_FORMAT_GIF; /* GIF8 */
	}

	/* A JPEG XL container (00 00 00 0C 'J' 'X' 'L' ' ') or a bare codestream (FF 0A). */
	if (head_le32(h, 0) == 0x0C000000 && h.len >= 8 && head_le32(h, 4) == 0x204C584A)
	{
		return LF_IMAGE_FORMAT_JXL;
	}
	if (head_le16(h) == 0x0AFF)
	{
		return LF_IMAGE_FORMAT_JXL;
	}

	/* The WEBP FourCC keeps other RIFF payloads, WAV and AVI, from being taken for WebP. */
	if (h.len >= 12 && head_le32(h, 0) == 0x46464952 && head_le32(h, 8) == 0x50424557)
	{
		return LF_IMAGE_FORMAT_WEBP;
	}

	if (head_le16(h) == 0xD8FF)
	{
		return LF_IMAGE_FORMAT_JPEG;
	}
	if (head_le16(h) == 0x4D42)
	{
		return LF_IMAGE_FORMAT_BMP;
	}
	if (head_le16(h) == 0x5089)
	{
		return LF_IMAGE_FORMAT_PNG;
	}

	/* The byte-order mark alone matches any file starting with II or MM, so the version must be 42 for classic TIFF or
	   43 for BigTIFF too. */
	order = head_le16(h);
	if (order == 0x4949 || order == 0x4D4D)
	{
		const uint16_t version = order == 0x4949 ? lf_load_le16(h.p + 2) : lf_load_be16(h.p + 2);
		if (version == 42u || version == 43u)
		{
			return LF_IMAGE_FORMAT_TIFF;
		}
	}

	if (has_heif_brand(h))
	{
		return LF_IMAGE_FORMAT_HEIF;
	}
	return LF_IMAGE_FORMAT_UNKNOWN;
}

bool lf_can_scan(lf_image_format format)
{
	switch (format)
	{
	case LF_IMAGE_FORMAT_JPEG:
	case LF_IMAGE_FORMAT_PNG:
	case LF_IMAGE_FORMAT_WEBP:
	case LF_IMAGE_FORMAT_GIF:
	case LF_IMAGE_FORMAT_PSD:
	case LF_IMAGE_FORMAT_BMP:
	case LF_IMAGE_FORMAT_TIFF:
	case LF_IMAGE_FORMAT_HEIF:
	case LF_IMAGE_FORMAT_JXL: return true;
	case LF_IMAGE_FORMAT_UNKNOWN:
	case LF_IMAGE_FORMAT_PCX:
	case LF_IMAGE_FORMAT_WPG: return false;
	}
	return false;
}

/* ---- The structure rows the scanners add ------------------------------------------------------------------------ */

static dd_string copy_text(dd_arena* arena, dd_string s)
{
	return dd_arena_string(arena, s);
}

static dd_view_u8 copy_bytes(dd_arena* arena, dd_view_u8 bytes)
{
	dd_view_u8 copy = {NULL, 0};
	dd_slice_u8 storage;
	if (bytes.len == 0)
	{
		return copy;
	}
	storage = dd_arena_bytes(arena, bytes.len);
	if (storage.p == NULL)
	{
		return copy;
	}
	memcpy(storage.p, bytes.p, bytes.len);
	return lf_slice_u8_view(storage);
}

lf_row_draft* lf_rows_add(dd_arena* arena, lf_rows_draft* rows, dd_string key, dd_string value)
{
	lf_row_draft* row = (lf_row_draft*)lf_draft_push(arena, (void**)&rows->rows, &rows->count, &rows->cap,
	                                                 sizeof *rows->rows, _Alignof(lf_row_draft));
	if (row == NULL)
	{
		return NULL;
	}
	row->key = copy_text(arena, key);
	row->value = copy_text(arena, value);
	return row;
}

void lf_rows_add_structure(dd_arena* arena, lf_rows_draft* rows, dd_string key, dd_string value, dd_string shape,
                           dd_string detail)
{
	lf_row_draft* row = lf_rows_add(arena, rows, key, value);
	if (row == NULL)
	{
		return;
	}
	row->depth = 1;
	if (shape.len != 0)
	{
		row->shape = copy_text(arena, shape);
	}
	if (detail.len != 0)
	{
		row->detail.kind = LF_STRUCTURE_DETAIL_KIND_TEXT;
		row->detail.text = copy_text(arena, detail);
	}
}

void lf_rows_add_bytes(dd_arena* arena, lf_rows_draft* rows, dd_string key, dd_string value, dd_string shape,
                       dd_view_u8 payload)
{
	lf_row_draft* row = lf_rows_add(arena, rows, key, value);
	if (row == NULL)
	{
		return;
	}
	row->depth = 1;
	if (shape.len != 0)
	{
		row->shape = copy_text(arena, shape);
	}
	if (payload.len != 0)
	{
		const size_t kept = payload.len < LF_MAX_STRUCTURE_BYTES ? payload.len : LF_MAX_STRUCTURE_BYTES;
		row->detail.kind = LF_STRUCTURE_DETAIL_KIND_BYTES;
		row->detail.bytes = copy_bytes(arena, lf_view_u8_sub(payload, 0, kept));
	}
}

void lf_rows_add_section(dd_arena* arena, lf_rows_draft* rows, dd_string key, dd_string id, bool open_by_default)
{
	lf_row_draft* row = lf_rows_add(arena, rows, key, dd_string_make(NULL, 0));
	if (row == NULL)
	{
		return;
	}
	row->container = true;
	row->id = copy_text(arena, id);
	row->open_by_default = open_by_default;
}

/* "Name (3)": a section's key with the number of rows it holds, in arena. */
static dd_string section_key(dd_arena* arena, dd_string key, size_t count)
{
	char digits[24];
	const int n = snprintf(digits, sizeof digits, "%zu", count);
	const size_t len = key.len + 2 + (size_t)n + 1;
	dd_slice_u8 out;
	dd_string named = {NULL, 0};

	LF_CHECK(n > 0);
	out = dd_arena_bytes(arena, len);
	if (out.p == NULL)
	{
		return named;
	}
	memcpy(out.p, key.p, key.len);
	out.p[key.len] = ' ';
	out.p[key.len + 1] = '(';
	memcpy(out.p + key.len + 2, digits, (size_t)n);
	out.p[len - 1] = ')';
	named.p = out.p;
	named.len = len;
	return named;
}

void lf_rows_finish_sections(dd_arena* arena, lf_rows_draft* rows)
{
	size_t i;
	size_t kept = 0;

	for (i = 0; i < rows->count; ++i)
	{
		lf_row_draft* row = &rows->rows[i];

		if (row->container)
		{
			size_t count = 0;
			while (i + 1 + count < rows->count && !rows->rows[i + 1 + count].container)
			{
				++count;
			}
			if (count == 0)
			{
				continue;
			}
			row->key = section_key(arena, row->key, count);
		}

		rows->rows[kept++] = *row;
	}

	rows->count = kept;
}

/* ---- A still's scan
   ------------------------------------------------------------------------------------------------ */

/* What a scan reports when its file states no colour: H.273's code point 2, unspecified, for both primaries and
   transfer. */
static void scan_set_colour_defaults(lf_scan_draft* d)
{
	d->colour_primaries = 2;
	d->colour_transfer = 2;
}

/* A scan that did not finish keeps what it says of the file's format, and why it stopped: nothing else is reported. */
static void scan_failed(lf_scan_draft* d, dd_status status, dd_string text)
{
	const uint32_t format = d->format;
	memset(d, 0, sizeof *d);
	d->format = format;
	scan_set_colour_defaults(d);
	d->error_status = status;
	d->error_text = text;
}

/* The reader's words for a file that failed to read, as the scan reports them: what the read ran into. */
static dd_string scan_read_text(dd_status failure)
{
	if (failure == DD_TRUNCATED)
	{
		return dd_string_cstr("read past the end of the file");
	}
	if (failure == DD_TOO_LARGE)
	{
		return dd_string_cstr("read too large to hold");
	}
	return dd_string_cstr("the file could not be read");
}

lf_scan_limits lf_scan_limits_of(const lf_scan_options* options)
{
	const lf_scan_limits fallback = lf_scan_limits_default();
	lf_scan_limits limits = fallback;

	/* A zero limit is the default for it; the brotli decompressor's null is the built-in decoder, as it always is. */
	if (options != NULL)
	{
		limits = options->limits;
		if (limits.jpeg_photoshop_resources == 0)
		{
			limits.jpeg_photoshop_resources = fallback.jpeg_photoshop_resources;
		}
		if (limits.media_inflated_bytes == 0)
		{
			limits.media_inflated_bytes = fallback.media_inflated_bytes;
		}
	}
	return limits;
}

/* Interprets a still the signature names into the draft: the format's scanner, then the summary of what the EXIF block
   says. */
static void scan_frame(lf_file* f, lf_image_format format, lf_scan_intent intent, const lf_scan_limits* limits,
                       dd_arena* arena, lf_scan_draft* out)
{
	lf_scan_context context;
	dd_status status = DD_UNSUPPORTED;

	out->format = (uint32_t)format;
	context.file = f;
	context.intent = intent;
	context.limits = limits;
	context.scratch = arena;
	context.out = out;

	switch (format)
	{
	case LF_IMAGE_FORMAT_JPEG: status = lf_scan_jpeg(&context); break;
	case LF_IMAGE_FORMAT_PNG: status = lf_scan_png(&context); break;
	case LF_IMAGE_FORMAT_WEBP: status = lf_scan_webp(&context); break;
	case LF_IMAGE_FORMAT_GIF: status = lf_scan_gif(&context); break;
	case LF_IMAGE_FORMAT_PSD: status = lf_scan_psd(&context); break;
	case LF_IMAGE_FORMAT_BMP: status = lf_scan_bmp(&context); break;
	case LF_IMAGE_FORMAT_TIFF: status = lf_scan_tiff(&context); break;
	case LF_IMAGE_FORMAT_HEIF: status = lf_scan_heif(&context); break;
	case LF_IMAGE_FORMAT_JXL: status = lf_scan_jxl(&context); break;
	case LF_IMAGE_FORMAT_UNKNOWN:
	case LF_IMAGE_FORMAT_PCX:
	case LF_IMAGE_FORMAT_WPG: break;
	}

	if (!lf_file_ok(f))
	{
		scan_failed(out, f->failed, scan_read_text(f->failed));
		return;
	}

	if (status != DD_OK)
	{
		const dd_string text = out->error_text;
		scan_failed(out, status, text);
		out->format = (uint32_t)format;
		return;
	}

	/* A scan that found no image keeps what it read: only its status says why it is not a success. */
	if (!out->success)
	{
		out->error_status = lf_can_scan(format) ? DD_MALFORMED : DD_UNSUPPORTED;
	}

	if (out->exif.len != 0)
	{
		const lf_exif_summary summary = lf_summarize_exif(out->exif);
		if (summary.has_orientation)
		{
			out->has_orientation = true;
			out->orientation = summary.orientation;
		}
		out->exif_thumbnail = summary.thumbnail;
	}
}

/* ---- Locators --------------------------------------------------------------------------------------------------- */

/* A part as the draft holds it, located: a part a scanner did not locate is derived, and a stored run that does not
   hold the bytes the scan kept is too. */
static void finish_part(lf_locator* l, dd_view_u8 bytes)
{
	if (bytes.len == 0)
	{
		memset(l, 0, sizeof *l);
		return;
	}
	if (l->encoding == (uint32_t)LF_PART_NONE)
	{
		l->encoding = (uint32_t)LF_PART_DERIVED;
		l->pieces = 0;
	}
	if (l->encoding == (uint32_t)LF_PART_STORED && l->stored != (uint64_t)bytes.len)
	{
		l->encoding = (uint32_t)LF_PART_DERIVED;
	}
	l->expanded = (uint64_t)bytes.len;
}

static void locate_range(lf_locator* l, lf_byte_range range)
{
	memset(l, 0, sizeof *l);
	if (range.size != 0)
	{
		l->offset = range.offset;
		l->stored = range.size;
		l->expanded = range.size;
		l->encoding = (uint32_t)LF_PART_STORED;
		l->pieces = 1;
	}
}

/* Where the thumbnails lie: the EXIF one inside the EXIF block, stored where that block is; the TIFF and JFIF ones in
   the file. */
static void finish_locators(lf_scan_draft* d)
{
	const lf_byte_range in_exif = d->exif_thumbnail;
	lf_locator* t = &d->located[LF_PART_EXIF_THUMBNAIL];

	finish_part(&d->located[LF_PART_EXIF], d->exif);
	finish_part(&d->located[LF_PART_XMP], d->xmp);
	finish_part(&d->located[LF_PART_IPTC], d->iptc);
	finish_part(&d->located[LF_PART_ICC], d->icc);
	finish_part(&d->located[LF_PART_PHOTOSHOP], d->photoshop);

	memset(t, 0, sizeof *t);
	if (in_exif.size != 0 && in_exif.offset <= (uint64_t)d->exif.len &&
	    in_exif.size <= (uint64_t)d->exif.len - in_exif.offset)
	{
		const lf_locator* e = &d->located[LF_PART_EXIF];
		if (e->encoding == (uint32_t)LF_PART_STORED)
		{
			t->offset = e->offset + in_exif.offset;
			t->stored = in_exif.size;
			t->encoding = (uint32_t)LF_PART_STORED;
			t->pieces = 1;
		}
		else
		{
			t->encoding = (uint32_t)LF_PART_DERIVED;
		}
		t->expanded = in_exif.size;
	}
	locate_range(&d->located[LF_PART_TIFF_THUMBNAIL], d->tiff_thumbnail);
	locate_range(&d->located[LF_PART_JFIF_THUMBNAIL], d->jfif_thumbnail);
	memset(&d->located[LF_PART_COVER_ART], 0, sizeof d->located[LF_PART_COVER_ART]);
}

/* A recording's cover art: its front cover, else the first picture that can be cover art. Null when it has none. */
static const lf_media_picture_draft* cover_art_of(const lf_media_draft* m)
{
	size_t i;

	for (i = 0; i < m->picture_count; ++i)
	{
		if (m->pictures[i].type == 3)
		{
			return &m->pictures[i];
		}
	}
	for (i = 0; i < m->picture_count; ++i)
	{
		const int32_t type = m->pictures[i].type;
		if (type != 1 && type != 2 && type != 17)
		{
			return &m->pictures[i];
		}
	}
	return NULL;
}

static void locate_cover_art(lf_locator* l, const lf_media_picture_draft* picture)
{
	memset(l, 0, sizeof *l);
	if (picture == NULL)
	{
		return;
	}
	if (picture->data.len == 0)
	{
		locate_range(l, picture->location);
		return;
	}
	l->offset = picture->location.offset;
	l->stored = picture->location.size;
	l->expanded = (uint64_t)picture->data.len;
	l->encoding = (uint32_t)LF_PART_DERIVED;
}

/* ---- The record ------------------------------------------------------------------------------------------------- */

/* text in a record's field, cut at a character's boundary to fit, with cut marked where it was. */
static void put_text(lf_short_text* field, dd_string text, uint32_t* cut, lf_scan_cut flag)
{
	size_t n = text.len;

	memset(field->bytes, 0, sizeof field->bytes);
	if (n > sizeof field->bytes - 1)
	{
		n = sizeof field->bytes - 1;
		while (n > 0 && (text.p[n] & 0xC0u) == 0x80u)
		{
			--n;
		}
		*cut |= (uint32_t)flag;
	}
	if (n != 0)
	{
		memcpy(field->bytes, text.p, n);
	}
}

static void set_flag(lf_scan_record* r, lf_scan_flag flag, bool on)
{
	if (on)
	{
		r->flags |= (uint32_t)flag;
	}
}

static void record_of_still(const lf_scan_draft* d, uint64_t file_size, lf_scan_record* r)
{
	memset(r, 0, sizeof *r);
	r->file_size = file_size;
	r->type = (uint32_t)lf_file_type_of_image((lf_image_format)d->format);
	r->image_format = d->format;
	r->media_format = (uint32_t)LF_MEDIA_FORMAT_UNKNOWN;
	r->status = (uint32_t)d->error_status;
	set_flag(r, LF_SCAN_SUCCESS, d->success);
	set_flag(r, LF_SCAN_HAS_ORIENTATION, d->has_orientation);
	set_flag(r, LF_SCAN_CONTAINER_TRANSFORM, d->container_transform);
	set_flag(r, LF_SCAN_ANIMATED, d->animated);
	set_flag(r, LF_SCAN_HDR, d->hdr);
	set_flag(r, LF_SCAN_GAIN_MAP, d->gain_map);
	set_flag(r, LF_SCAN_TIFF_METADATA, d->has_tiff_metadata);
	r->width = d->width;
	r->height = d->height;
	r->orientation = d->has_orientation ? (uint32_t)d->orientation : 0;
	r->picture = d->picture;
	r->colour_primaries = d->colour_primaries;
	r->colour_transfer = d->colour_transfer;
	put_text(&r->pixel_format, d->pixel_format, &r->cut, LF_SCAN_CUT_PIXEL_FORMAT);
	put_text(&r->error, d->error_text, &r->cut, LF_SCAN_CUT_ERROR);
	memcpy(r->parts, d->located, sizeof r->parts);
}

static void record_of_media(const lf_media_draft* m, lf_file_type type, uint64_t file_size, lf_scan_record* r)
{
	const lf_media_stream_draft* video = NULL;
	const lf_media_stream_draft* audio = NULL;
	size_t i;

	memset(r, 0, sizeof *r);
	r->file_size = file_size;
	r->type = (uint32_t)type;
	r->image_format = (uint32_t)LF_IMAGE_FORMAT_UNKNOWN;
	r->media_format = m->format;
	r->status = (uint32_t)m->error_status;
	set_flag(r, LF_SCAN_SUCCESS, m->success);
	set_flag(r, LF_SCAN_COMPLETE, m->complete);
	r->duration = m->duration;
	r->bit_rate = m->bit_rate;
	r->streams = m->stream_count < UINT32_MAX ? (uint32_t)m->stream_count : UINT32_MAX;
	r->colour_primaries = 2;
	r->colour_transfer = 2;

	for (i = 0; i < m->stream_count; ++i)
	{
		const lf_media_stream_draft* s = &m->streams[i];
		if (s->kind == (uint32_t)LF_MEDIA_STREAM_KIND_VIDEO && video == NULL)
		{
			video = s;
		}
		else if (s->kind == (uint32_t)LF_MEDIA_STREAM_KIND_AUDIO && audio == NULL)
		{
			audio = s;
		}
	}

	if (video != NULL)
	{
		uint8_t name[LF_PICTURE_NAME_MAX];
		size_t named;

		set_flag(r, LF_SCAN_HAS_VIDEO, true);
		r->width = video->video.width;
		r->height = video->video.height;
		r->frame_rate = video->video.frame_rate;
		r->picture.chroma = video->video.chroma;
		r->picture.bit_depth = video->video.bit_depth;
		r->picture.alpha = video->video.alpha ? 1u : 0u;
		r->colour_primaries = video->video.color_primaries;
		r->colour_transfer = video->video.transfer;
		set_flag(r, LF_SCAN_HDR, video->video.transfer == 16 || video->video.transfer == 18);
		set_flag(r, LF_SCAN_HAS_ORIENTATION, true);
		r->orientation = (uint32_t)lf_orientation_from_turn(video->video.rotation, video->video.mirrored);
		named = lf_picture_format_name(&r->picture, lf_slice_u8_make(name, sizeof name));
		put_text(&r->pixel_format, lf_string_make(name, named <= sizeof name ? named : 0), &r->cut,
		         LF_SCAN_CUT_PIXEL_FORMAT);
		put_text(&r->video_codec, video->codec, &r->cut, LF_SCAN_CUT_VIDEO_CODEC);
	}
	if (audio != NULL)
	{
		set_flag(r, LF_SCAN_HAS_AUDIO, true);
		r->sample_rate = audio->audio.sample_rate;
		r->channels = audio->audio.channels;
		put_text(&r->audio_codec, audio->codec, &r->cut, LF_SCAN_CUT_AUDIO_CODEC);
	}

	put_text(&r->brand, m->brand, &r->cut, LF_SCAN_CUT_BRAND);
	put_text(&r->error, m->error_text, &r->cut, LF_SCAN_CUT_ERROR);

	r->parts[LF_PART_XMP] = m->xmp_located;
	finish_part(&r->parts[LF_PART_XMP], m->xmp);
	locate_cover_art(&r->parts[LF_PART_COVER_ART], cover_art_of(m));
}

/* What the file's metadata says, reconciled as lf_read_properties reconciles it, in the record. */
static void record_properties(const lf_properties_draft* p, lf_scan_record* r)
{
	r->created = p->created;
	r->digitized = p->digitized;
	r->modified = p->modified;
	if (p->has_rating)
	{
		set_flag(r, LF_SCAN_HAS_RATING, true);
		r->rating = p->rating;
	}
	if (p->has_location)
	{
		set_flag(r, LF_SCAN_HAS_LOCATION, true);
		r->location = p->location;
	}
	if (p->has_altitude)
	{
		set_flag(r, LF_SCAN_HAS_ALTITUDE, true);
		r->altitude = p->altitude;
	}
	r->f_number = p->f_number;
	r->exposure_time = p->exposure_time;
	r->focal_length = p->focal_length;
	r->iso_speed = p->iso_speed > 0 ? (uint32_t)p->iso_speed : 0;
	r->focal_length_35mm = p->focal_length_35mm > 0 ? (uint32_t)p->focal_length_35mm : 0;
	put_text(&r->camera_make, p->camera_make, &r->cut, LF_SCAN_CUT_CAMERA_MAKE);
	put_text(&r->camera_model, p->camera_model, &r->cut, LF_SCAN_CUT_CAMERA_MODEL);
	put_text(&r->lens, p->lens, &r->cut, LF_SCAN_CUT_LENS);
	put_text(&r->title, p->title, &r->cut, LF_SCAN_CUT_TITLE);
	put_text(&r->artist, p->artist, &r->cut, LF_SCAN_CUT_ARTIST);
	put_text(&r->album, p->album, &r->cut, LF_SCAN_CUT_ALBUM);
}

/* ---- The scan run ----------------------------------------------------------------------------------------------- */

dd_status lf_scan_run_file(const dd_file_reader* file, size_t block_size, const lf_scan_options* options,
                           dd_arena* arena, lf_scan_run* run)
{
	const lf_scan_limits limits = lf_scan_limits_of(options);
	const lf_scan_intent intent = options != NULL ? options->intent : LF_SCAN_INTENT_INDEX;
	uint8_t head[16];
	lf_image_format image;
	lf_file* f = &run->file;

	memset(run, 0, sizeof *run);
	run->still = (lf_scan_draft*)dd_arena_alloc(arena, sizeof(lf_scan_draft), _Alignof(lf_scan_draft));
	if (run->still == NULL)
	{
		return lf_arena_status(arena);
	}
	scan_set_colour_defaults(run->still);

	lf_file_init_reader(f, file, arena, block_size);
	if (arena->failed)
	{
		return lf_arena_status(arena);
	}
	if (f->size < sizeof head)
	{
		scan_failed(run->still, DD_TRUNCATED, dd_string_make(NULL, 0));
		return DD_OK;
	}

	memset(head, 0, sizeof head);
	lf_file_read(f, 0, lf_slice_u8_make(head, sizeof head));
	if (!lf_file_ok(f))
	{
		scan_failed(run->still, f->failed, scan_read_text(f->failed));
		return arena->failed ? lf_arena_status(arena) : DD_OK;
	}

	image = lf_detect_image_format(lf_view_u8_make(head, sizeof head));
	if (image == LF_IMAGE_FORMAT_UNKNOWN)
	{
		const lf_file_type type = lf_identify_read(f);
		const lf_file_type_info* info = lf_file_type_info_of(type);

		if (!lf_file_ok(f))
		{
			scan_failed(run->still, f->failed, scan_read_text(f->failed));
			return arena->failed ? lf_arena_status(arena) : DD_OK;
		}
		if (info->media != LF_MEDIA_FORMAT_UNKNOWN)
		{
			run->type = type;
			run->media = true;
			run->media_draft = (lf_media_draft*)dd_arena_alloc(arena, sizeof(lf_media_draft), _Alignof(lf_media_draft));
			if (run->media_draft == NULL)
			{
				return lf_arena_status(arena);
			}
			lf_media_scan_file(f, info->media, intent, &limits, arena, run->media_draft);
			return arena->failed ? lf_arena_status(arena) : DD_OK;
		}
	}

	run->type = lf_file_type_of_image(image);
	scan_frame(f, image, intent, &limits, arena, run->still);
	finish_locators(run->still);
	return arena->failed ? lf_arena_status(arena) : DD_OK;
}

dd_status lf_scan_run_record(lf_scan_run* run, dd_arena* arena, lf_scan_record* out)
{
	lf_properties_outcome* o = (lf_properties_outcome*)dd_arena_alloc(arena, sizeof(lf_properties_outcome),
	                                                                  _Alignof(lf_properties_outcome));
	dd_status status;

	if (o == NULL)
	{
		return lf_arena_status(arena);
	}

	if (run->media)
	{
		const lf_media_draft* m = run->media_draft;
		record_of_media(m, run->type, run->file.size, out);
		status = lf_properties_of_media(arena, &m->properties, m->xmp, o);
	}
	else
	{
		const lf_scan_draft* d = run->still;
		lf_still_parts parts;

		record_of_still(d, run->file.size, out);
		memset(&parts, 0, sizeof parts);
		parts.exif = d->exif;
		parts.iptc = d->iptc;
		parts.xmp = d->xmp;
		parts.has_orientation = d->has_orientation;
		parts.orientation = d->orientation;
		if (d->has_tiff_metadata)
		{
			const lf_exif_metadata* tiff = lf_exif_metadata_in(arena, &d->tiff_metadata);
			if (tiff == NULL)
			{
				return lf_arena_status(arena);
			}
			parts.tiff_block = &tiff->block;
			parts.tiff_metadata = &tiff->data;
		}
		status = lf_properties_of_still(arena, &parts, o);
	}
	if (status != DD_OK)
	{
		return status;
	}
	record_properties(&o->values, out);
	return DD_OK;
}

/* ---- The public scans ------------------------------------------------------------------------------------------- */

dd_status lf_scan(const dd_file_reader* file, const lf_scan_options* options, dd_arena* scratch, lf_scan_record* out,
                  dd_error* error)
{
	return lf_scan_with_block_size(file, LF_FILE_BLOCK_SIZE, options, scratch, out, error);
}

dd_status lf_scan_with_block_size(const dd_file_reader* file, size_t block_size, const lf_scan_options* options,
                                  dd_arena* scratch, lf_scan_record* out, dd_error* error)
{
	dd_arena_mark mark;
	lf_scan_run run;
	lf_scan_record record;
	dd_status status;

	if (out == NULL || file == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the file and the record are required");
	}
	if (scratch == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "scratch is required");
	}

	mark = dd_arena_save(scratch);
	memset(&record, 0, sizeof record);
	status = lf_scan_run_file(file, block_size, options, scratch, &run);
	if (status == DD_OK)
	{
		status = lf_scan_run_record(&run, scratch, &record);
	}
	dd_arena_restore(scratch, mark);
	if (status != DD_OK)
	{
		return lf_fail(error, status, "the scan's scratch ran out");
	}
	*out = record;
	return DD_OK;
}

dd_status lf_scan_draft_file(lf_file* f, const lf_scan_options* options, dd_arena* scratch, lf_scan_draft* out)
{
	const lf_scan_limits limits = lf_scan_limits_of(options);
	const lf_scan_intent intent = options != NULL ? options->intent : LF_SCAN_INTENT_INDEX;
	uint8_t head[16];

	memset(out, 0, sizeof *out);
	scan_set_colour_defaults(out);
	if (f->size < sizeof head)
	{
		scan_failed(out, DD_TRUNCATED, dd_string_make(NULL, 0));
		return DD_OK;
	}

	memset(head, 0, sizeof head);
	lf_file_read(f, 0, lf_slice_u8_make(head, sizeof head));
	if (!lf_file_ok(f))
	{
		scan_failed(out, f->failed, scan_read_text(f->failed));
	}
	else
	{
		scan_frame(f, lf_detect_image_format(lf_view_u8_make(head, sizeof head)), intent, &limits, scratch, out);
		finish_locators(out);
	}
	return scratch->failed ? lf_arena_status(scratch) : DD_OK;
}

dd_status lf_read_part(const dd_file_reader* file, const lf_locator* part, dd_slice_u8 out, size_t* size,
                       dd_error* error)
{
	uint64_t file_size;
	size_t n;
	dd_status status;

	if (file == NULL || part == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the file and the part are required");
	}
	if (part->encoding == (uint32_t)LF_PART_NONE)
	{
		return lf_fail(error, DD_NOT_FOUND, "the file holds no such part");
	}
	if (part->encoding != (uint32_t)LF_PART_STORED)
	{
		return lf_fail(error, DD_UNSUPPORTED, "the part is not stored as it is: lf_scan_pack gives it");
	}
	if (part->stored > (uint64_t)SIZE_MAX)
	{
		return lf_fail(error, DD_TOO_LARGE, "the part is larger than memory holds");
	}
	n = (size_t)part->stored;
	if (size != NULL)
	{
		*size = n;
	}
	if (out.len < n)
	{
		return lf_fail(error, DD_TOO_SMALL, "the buffer is smaller than the part");
	}
	file_size = file->size(file->ctx);
	if (part->offset > file_size || part->stored > file_size - part->offset)
	{
		return lf_fail(error, DD_CHANGED, "the file no longer holds the part where its scan found it");
	}
	status = dd_file_read_exact(file, part->offset, lf_slice_u8_sub(out, 0, n));
	if (status == DD_TRUNCATED)
	{
		return lf_fail(error, DD_CHANGED, "the file ended before the part did");
	}
	if (status != DD_OK)
	{
		return lf_fail(error, status, "the part could not be read");
	}
	return DD_OK;
}

/* ---- The packed scan -------------------------------------------------------------------------------------------- */

/* What a packed scan is made from: the record, each part's bytes, and where the EXIF thumbnail lies inside the EXIF
   bytes. */
typedef struct lf_scan_parts_draft
{
	const lf_scan_record* record;
	dd_view_u8 parts[LF_PART_COUNT];
	lf_byte_range exif_thumbnail; /* inside parts[LF_PART_EXIF]; empty where the thumbnail is not there */
	const lf_exif_draft* tiff_metadata;
	const lf_rows_draft* structure;
	dd_status status;
	dd_string error_text;
} lf_scan_parts_draft;

static void layout_scan_parts(dd_packer* p, const void* draft_ptr)
{
	const lf_scan_parts_draft* d = (const lf_scan_parts_draft*)draft_ptr;
	const dd_ref root = dd_pack_space(p, sizeof(lf_scan_parts), _Alignof(lf_scan_parts));
	lf_scan_parts* r = (lf_scan_parts*)dd_packer_at(p, root);
	dd_ref parts[LF_PART_COUNT];
	dd_span structure;
	dd_ref error_text;
	size_t i;

	for (i = 0; i < LF_PART_COUNT; ++i)
	{
		parts[i].off = 0;
		parts[i].len = 0;
		if (i != (size_t)LF_PART_EXIF_THUMBNAIL)
		{
			parts[i] = dd_pack_bytes(p, d->parts[i]);
		}
	}
	/* The EXIF thumbnail is the bytes it is inside the EXIF block, not a copy of them. */
	if (d->exif_thumbnail.size != 0 && parts[LF_PART_EXIF].len != 0)
	{
		parts[LF_PART_EXIF_THUMBNAIL].off = parts[LF_PART_EXIF].off + (uint32_t)d->exif_thumbnail.offset;
		parts[LF_PART_EXIF_THUMBNAIL].len = (uint32_t)d->exif_thumbnail.size;
	}
	else
	{
		parts[LF_PART_EXIF_THUMBNAIL] = dd_pack_bytes(p, d->parts[LF_PART_EXIF_THUMBNAIL]);
	}
	structure = d->structure != NULL ? lf_pack_structure_rows(p, d->structure) : dd_pack_array(p, 0, 80, 4);
	error_text = dd_pack_string(p, d->error_text);

	if (d->tiff_metadata != NULL)
	{
		lf_pack_exif_data(p, d->tiff_metadata, r != NULL ? &r->tiff_metadata : NULL);
	}
	if (r == NULL)
	{
		return;
	}
	r->record = *d->record;
	if (d->tiff_metadata == NULL)
	{
		memset(&r->tiff_metadata, 0, sizeof r->tiff_metadata);
	}
	for (i = 0; i < LF_PART_COUNT; ++i)
	{
		r->parts[i] = parts[i];
	}
	r->structure = structure;
	r->error.status = (uint32_t)d->status;
	r->error.text = error_text;
	r->pad = 0;
}

/* A stored part read from the file for the pack; empty where it cannot be, which leaves the scan as it was. */
static dd_view_u8 read_stored(lf_file* f, dd_arena* arena, const lf_locator* l)
{
	dd_view_u8 bytes = dd_view_u8_make(NULL, 0);
	lf_optional_mark mark;

	if (l->encoding != (uint32_t)LF_PART_STORED || l->stored > (uint64_t)SIZE_MAX)
	{
		return bytes;
	}
	mark = lf_optional_begin(f, arena);
	bytes = lf_file_copy(f, l->offset, (size_t)l->stored, arena);
	if (lf_optional_discard(f, arena, mark))
	{
		bytes = dd_view_u8_make(NULL, 0);
	}
	return bytes;
}

dd_status lf_scan_pack(const dd_file_reader* file, const lf_scan_options* options, dd_arena* scratch, dd_pack* pack,
                       const lf_scan_parts** out, dd_error* error)
{
	dd_arena_mark mark;
	lf_scan_run run;
	lf_scan_record record;
	lf_scan_parts_draft d;
	const dd_block* block = NULL;
	dd_status status;

	if (out == NULL || file == NULL || pack == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the file and somewhere for the result are required");
	}
	if (scratch == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "scratch is required");
	}

	mark = dd_arena_save(scratch);
	status = lf_scan_run_file(file, LF_FILE_BLOCK_SIZE, options, scratch, &run);
	if (status == DD_OK)
	{
		status = lf_scan_run_record(&run, scratch, &record);
	}
	if (status == DD_OK)
	{
		memset(&d, 0, sizeof d);
		d.record = &record;
		if (run.media)
		{
			const lf_media_draft* m = run.media_draft;
			const lf_media_picture_draft* cover = cover_art_of(m);

			d.parts[LF_PART_XMP] = m->xmp;
			if (cover != NULL)
			{
				d.parts[LF_PART_COVER_ART] = cover->data.len != 0
				                                 ? cover->data
				                                 : read_stored(&run.file, scratch, &record.parts[LF_PART_COVER_ART]);
			}
			d.structure = &m->structure;
			d.status = m->error_status;
			d.error_text = m->error_text;
		}
		else
		{
			const lf_scan_draft* s = run.still;

			d.parts[LF_PART_EXIF] = s->exif;
			d.parts[LF_PART_XMP] = s->xmp;
			d.parts[LF_PART_IPTC] = s->iptc;
			d.parts[LF_PART_ICC] = s->icc;
			d.parts[LF_PART_PHOTOSHOP] = s->photoshop;
			if (record.parts[LF_PART_EXIF_THUMBNAIL].encoding != (uint32_t)LF_PART_NONE)
			{
				d.exif_thumbnail = s->exif_thumbnail;
			}
			d.parts[LF_PART_TIFF_THUMBNAIL] = read_stored(&run.file, scratch, &record.parts[LF_PART_TIFF_THUMBNAIL]);
			d.parts[LF_PART_JFIF_THUMBNAIL] = read_stored(&run.file, scratch, &record.parts[LF_PART_JFIF_THUMBNAIL]);
			d.tiff_metadata = s->has_tiff_metadata ? &s->tiff_metadata : NULL;
			d.structure = &s->structure;
			d.status = s->error_status;
			d.error_text = s->error_text;
		}
		if (scratch->failed)
		{
			status = lf_arena_status(scratch);
		}
		else
		{
			status = dd_pack_make(layout_scan_parts, &d, LF_SCAN_PARTS_MAGIC, LF_SCAN_PARTS_VERSION, pack, &block);
		}
	}
	dd_arena_restore(scratch, mark);
	if (status != DD_OK)
	{
		return lf_fail(error, status,
		               status == DD_TOO_SMALL ? "the buffer is smaller than the scan" : "the scan could not be packed");
	}
	*out = (const lf_scan_parts*)block;
	return DD_OK;
}

/* ---- A folder at a time ------------------------------------------------------------------------------------------ */

/* The most files a batch holds, so that the flags saying which of them stopped the call can be on the stack. */
enum
{
	FOLDER_BATCH_MOST = 1024
};

/* One batch of a folder scan: the files [first, first + count) of out, each scanned by a task. */
typedef struct lf_folder_batch
{
	const lf_scan_source* source;
	const lf_scan_options* options;
	lf_arena_slice scratch;
	lf_scan_record_slice out;
	size_t first;
	bool* stopped; /* stopped[i]: file first + i's scan failed the call itself; each task writes only its own */
} lf_folder_batch;

/* A record that says only why its file was not scanned. */
static void record_failed(lf_scan_record* r, dd_status status, dd_string text)
{
	memset(r, 0, sizeof *r);
	r->status = (uint32_t)status;
	r->colour_primaries = 2;
	r->colour_transfer = 2;
	put_text(&r->error, text, &r->cut, LF_SCAN_CUT_ERROR);
}

static void folder_task(void* ctx, size_t index, uint32_t worker)
{
	const lf_folder_batch* b = (const lf_folder_batch*)ctx;
	const size_t at = b->first + index;
	lf_scan_record* record = &b->out.p[at];
	dd_file_reader reader;
	dd_error error;
	dd_status status;

	memset(&reader, 0, sizeof reader);
	status = b->source->open(b->source->ctx, at, &reader);
	if (status != DD_OK)
	{
		record_failed(record, status, dd_string_cstr("the file could not be opened"));
		return;
	}
	error.status = DD_OK;
	error.text[0] = '\0';
	status = lf_scan(&reader, b->options, &b->scratch.p[worker], record, &error);
	if (status != DD_OK)
	{
		/* lf_scan fails only for the call's own reasons, where an open's failure is the file's alone. */
		b->stopped[index] = true;
		record_failed(record, status, dd_string_cstr(error.text));
	}
	b->source->close(b->source->ctx, at, &reader);
}

dd_status lf_scan_folder(const lf_scan_source* source, const lf_scan_options* options, const dd_dispatch* dispatch,
                         const dd_progress* progress, lf_arena_slice scratch, lf_scan_record_slice out, dd_error* error)
{
	const uint32_t width = dd_dispatch_width(dispatch);
	const size_t batch_size = width < FOLDER_BATCH_MOST / 4 ? (size_t)width * 4u : (size_t)FOLDER_BATCH_MOST;
	bool stopped[FOLDER_BATCH_MOST];
	lf_folder_batch batch;
	size_t done = 0;
	size_t i;

	if (source == NULL || source->open == NULL || source->close == NULL || (out.p == NULL && out.len != 0))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the source and the records are required");
	}
	if (scratch.p == NULL || scratch.len < (size_t)width)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a folder scan needs an arena for each of its workers");
	}

	batch.source = source;
	batch.options = options;
	batch.scratch = scratch;
	batch.out = out;
	batch.stopped = stopped;

	while (done < out.len)
	{
		const size_t count = out.len - done < batch_size ? out.len - done : batch_size;

		if (!dd_progress_report(progress, (uint64_t)done, (uint64_t)out.len))
		{
			for (i = done; i < out.len; ++i)
			{
				record_failed(&out.p[i], DD_CANCELLED, dd_string_cstr("the scan was stopped"));
			}
			return lf_fail(error, DD_CANCELLED, "the scan was stopped");
		}

		batch.first = done;
		memset(stopped, 0, count * sizeof stopped[0]);
		dd_dispatch_run(dispatch, count, folder_task, &batch);

		for (i = 0; i < count; ++i)
		{
			if (stopped[i])
			{
				const dd_status status = dd_status_from_u32(out.p[done + i].status);
				size_t j;
				for (j = done + count; j < out.len; ++j)
				{
					record_failed(&out.p[j], status, dd_string_cstr("the scan stopped before this file"));
				}
				return lf_fail(error, status, "a folder scan's scratch ran out");
			}
		}
		done += count;
	}

	(void)dd_progress_report(progress, (uint64_t)done, (uint64_t)out.len);
	return DD_OK;
}
