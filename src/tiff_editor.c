// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: TIFF directories. The reader half - the entries, text and directory walk every EXIF and TIFF reading shares,
// the rule that orients a picture and places its thumbnail, and the EXIF reading of a stream's directories - and the
// editor, which edits IFD0 and the Exif and GPS directories of a TIFF stream without moving a byte the stream already
// holds: maker notes keep the absolute offsets they rely on, and a thumbnail stays where IFD1 says it is.

#include "legacy.h"
#include "text_internal.h"
#include "tiff_internal.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The canon tags the reader takes from a maker note, beside the tags tiff_internal.h names. */
enum
{
	LF_TIFF_TAG_CANON_SETTINGS = 0x0001,
	LF_TIFF_TAG_CANON_LENS = 0x0095
};

/* How many directories one walk reads, whatever the block's pointers say. */
enum
{
	LF_TIFF_MAX_DIRECTORIES = 32
};

/* A thumbnail's length is an unvalidated 32-bit field; this caps what a scan may be asked to read. */
enum
{
	LF_TIFF_MAX_THUMBNAIL_BYTES = 8u * 1024u * 1024u
};

/* ---- Reading the stream
   ----------------------------------------------------------------------------------------------- */

uint16_t lf_tiff_u16(lf_tiff_bytes* data, uint64_t i)
{
	return data->little_endian ? lf_file_le16(data->file, i) : lf_file_be16(data->file, i);
}

uint32_t lf_tiff_u32(lf_tiff_bytes* data, uint64_t i)
{
	return data->little_endian ? lf_file_le32(data->file, i) : lf_file_be32(data->file, i);
}

int16_t lf_tiff_s16(lf_tiff_bytes* data, uint64_t i)
{
	return (int16_t)lf_tiff_u16(data, i);
}

/* Borrows [i, i + size) of the stream, valid until the next read; empty when that is not inside it. */
static dd_view_u8 tiff_view(lf_tiff_bytes* data, uint64_t i, uint32_t size)
{
	dd_view_u8 none = {NULL, 0};
	if (lf_tiff_overflows(data, i, size))
	{
		return none;
	}
	return lf_file_view(data->file, i, size);
}

static bool is_trim_byte(uint8_t c)
{
	return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\v' || c == 0;
}

/* Leading and trailing whitespace and NULs removed, as the EXIF text rule takes them. A view: nothing is copied. */
static dd_string trim_text(dd_string s)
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
	return lf_string_sub(s, start, end - start);
}

/* Leading and trailing NULs removed. A view. */
static dd_string strip_nul(dd_string s)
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
	return lf_string_sub(s, start, end - start);
}

/* Control characters other than tab, newline and return show a payload is not readable text. */
static bool is_binary_text(dd_string text)
{
	size_t i;
	for (i = 0; i < text.len; ++i)
	{
		const uint8_t u = text.p[i];
		if (u < 0x20 && u != '\t' && u != '\n' && u != '\r')
		{
			return true;
		}
		if (u == 0x7f)
		{
			return true;
		}
	}
	return false;
}

/* Padding goes before the binary test: trailing NULs and spaces are normal in EXIF text. */
static dd_string clean_text(dd_arena* arena, const uint8_t* p, size_t size)
{
	dd_string trimmed = trim_text(lf_string_make(p, size));
	dd_string none = {NULL, 0};
	if (trimmed.len == 0 || is_binary_text(trimmed))
	{
		return none;
	}
	return dd_arena_string(arena, strip_nul(trimmed));
}

/* Junk: the text tags a Samsung camera filled with its own binary records start with these bytes. */
static bool is_junk(const uint8_t* p, size_t size)
{
	static const uint8_t junk_marker[4] = {0x12, 0xf8, 0x0f, 0x3b};
	return size >= 4 && memcmp(p, junk_marker, 4) == 0;
}

/* Unmarked UTF-16 leaves every other byte of Latin text zero, and which side holds the zero says which way round it
   is. */
static bool is_utf16(const uint8_t* p, size_t size)
{
	if (size < 2)
	{
		return false;
	}
	if (p[0] == 0xff && p[1] == 0xfe)
	{
		return !(size >= 4 && p[2] == 0 && p[3] == 0);
	}
	if (p[0] == 0xfe && p[1] == 0xff)
	{
		return true;
	}
	if (size < 4)
	{
		return false;
	}
	return (p[0] == 0 && p[2] == 0) || (p[1] == 0 && p[3] == 0);
}

static dd_string trimmed_utf8(dd_arena* arena, const uint16_t* units, size_t count)
{
	return trim_text(lf_text_from_utf16_units(arena, units, count));
}

/* The UTF-16 text of bytes, byte-order mark first when there is one, as a trimmed UTF-8 string. */
static dd_string utf16_text(dd_arena* arena, const uint8_t* p, size_t size)
{
	dd_string none = {NULL, 0};
	uint16_t* units;
	size_t count;
	size_t i;
	bool big_endian = false;

	if (size < 2)
	{
		return none;
	}

	if (p[0] == 0xfe && p[1] == 0xff)
	{
		big_endian = true;
		p += 2;
		size -= 2;
	}
	else if (p[0] == 0xff && p[1] == 0xfe)
	{
		p += 2;
		size -= 2;
	}
	else
	{
		big_endian = size >= 4 && p[0] == 0 && p[2] == 0 && !(p[1] == 0 && p[3] == 0);
	}

	count = size / 2;
	if (count == 0)
	{
		return none;
	}
	units = (uint16_t*)dd_arena_array(arena, count, sizeof *units, _Alignof(uint16_t));
	if (units == NULL)
	{
		return none;
	}
	for (i = 0; i < count; ++i)
	{
		const uint8_t first = p[i * 2];
		const uint8_t second = p[i * 2 + 1];
		units[i] = (uint16_t)(big_endian ? first << 8 | second : second << 8 | first);
	}

	return trimmed_utf8(arena, units, count);
}

dd_string lf_tiff_text(lf_tiff_bytes* data, uint32_t i, uint32_t size, dd_arena* arena)
{
	dd_string none = {NULL, 0};
	const dd_view_u8 view = tiff_view(data, i, size);
	const uint8_t* p = view.p;

	if (p == NULL)
	{
		return none;
	}

	if (size > 7 && memcmp(p, "UNICODE", 7) == 0)
	{
		if (size > 9)
		{
			const uint8_t* bytes = p + 8;
			const size_t count = (size_t)(size - 8) / 2;
			uint16_t* units;
			size_t c;
			if (count == 0)
			{
				return none;
			}
			units = (uint16_t*)dd_arena_array(arena, count, sizeof *units, _Alignof(uint16_t));
			if (units == NULL)
			{
				return none;
			}
			for (c = 0; c < count; ++c)
			{
				units[c] = (uint16_t)(data->little_endian ? bytes[c * 2] | bytes[c * 2 + 1] << 8
				                                          : bytes[c * 2] << 8 | bytes[c * 2 + 1]);
			}
			return trimmed_utf8(arena, units, count);
		}
	}
	else if (size > 5 && memcmp(p, "ASCII", 5) == 0)
	{
		if (size > 8)
		{
			p += 8;
			return is_junk(p, size - 8u) ? none : clean_text(arena, p, size - 8u);
		}
	}
	else if (is_junk(p, size))
	{
		return none;
	}
	else if (is_utf16(p, size))
	{
		return utf16_text(arena, p, size);
	}
	else if (lf_text_is_utf8(p, size))
	{
		return clean_text(arena, p, size);
	}
	else
	{
		return dd_string_cstr("?");
	}

	return none;
}

/* ---- Entries
   ------------------------------------------------------------------------------------------------------- */

lf_tiff_dir_entry lf_tiff_entry_at(lf_tiff_directory_kind kind, lf_tiff_bytes* data, uint32_t offset)
{
	lf_tiff_dir_entry e;
	e.kind = kind;
	e.data = data;
	e.offset = offset;
	e.tag = lf_tiff_u16(data, offset);
	e.type = lf_tiff_u16(data, offset + 2u);
	e.count = lf_tiff_u32(data, offset + 4u);
	return e;
}

uint32_t lf_tiff_entry_size(const lf_tiff_dir_entry* e)
{
	if (e->type >= LF_TIFF_TYPE_LIMIT)
	{
		return 0;
	}
	/* A count too vast to size in 32 bits takes the largest size, which no stream holds, rather than wrapping to a
	   small one that would read the entry's own field as its values. */
	const uint64_t size = (uint64_t)e->count * lf_tiff_bytes_per_type[e->type];
	return size > UINT32_MAX ? UINT32_MAX : (uint32_t)size;
}

uint32_t lf_tiff_entry_value_offset(const lf_tiff_dir_entry* e)
{
	return lf_tiff_entry_size(e) <= 4 ? e->offset + 8u : lf_tiff_u32(e->data, e->offset + 8u);
}

bool lf_tiff_entry_well_formed(const lf_tiff_dir_entry* e)
{
	return e->type < LF_TIFF_TYPE_LIMIT && e->count > 0 &&
	       !lf_tiff_overflows(e->data, lf_tiff_entry_value_offset(e), lf_tiff_entry_size(e));
}

uint16_t lf_tiff_entry_field_u16(const lf_tiff_dir_entry* e)
{
	return lf_tiff_u16(e->data, e->offset + 8u);
}

int16_t lf_tiff_entry_field_s16(const lf_tiff_dir_entry* e)
{
	return lf_tiff_s16(e->data, e->offset + 8u);
}

uint32_t lf_tiff_entry_field_u32(const lf_tiff_dir_entry* e)
{
	return lf_tiff_u32(e->data, e->offset + 8u);
}

uint16_t lf_tiff_entry_first_u16(const lf_tiff_dir_entry* e)
{
	const uint32_t o = lf_tiff_entry_value_offset(e);
	if (e->type == LF_TIFF_TYPE_SHORT && !lf_tiff_overflows(e->data, o, 2u))
	{
		return lf_tiff_u16(e->data, o);
	}
	if (e->type == LF_TIFF_TYPE_LONG && !lf_tiff_overflows(e->data, o, 4u))
	{
		return (uint16_t)lf_tiff_u32(e->data, o);
	}
	return lf_tiff_entry_field_u16(e);
}

int16_t lf_tiff_entry_s16_at(const lf_tiff_dir_entry* e, uint32_t i)
{
	const uint64_t o = (uint64_t)lf_tiff_entry_value_offset(e) + (uint64_t)i * 2u;
	if (lf_tiff_overflows(e->data, o, 2u))
	{
		return 0;
	}
	return lf_tiff_s16(e->data, o);
}

double lf_tiff_entry_rational_at(const lf_tiff_dir_entry* e, uint32_t i)
{
	const uint64_t o = (uint64_t)lf_tiff_entry_value_offset(e) + (uint64_t)i * 8u;
	if (lf_tiff_overflows(e->data, o, 8u))
	{
		return 0.0;
	}
	{
		const uint32_t numerator = lf_tiff_u32(e->data, o);
		const uint32_t denominator = lf_tiff_u32(e->data, o + 4u);
		return denominator == 0 ? 0.0 : (double)numerator / (double)denominator;
	}
}

double lf_tiff_entry_signed_rational_at(const lf_tiff_dir_entry* e, uint32_t i)
{
	const uint64_t o = (uint64_t)lf_tiff_entry_value_offset(e) + (uint64_t)i * 8u;
	if (lf_tiff_overflows(e->data, o, 8u))
	{
		return 0.0;
	}
	{
		const int32_t numerator = (int32_t)lf_tiff_u32(e->data, o);
		const int32_t denominator = (int32_t)lf_tiff_u32(e->data, o + 4u);
		return denominator == 0 ? 0.0 : (double)numerator / (double)denominator;
	}
}

dd_view_u8 lf_tiff_entry_raw(const lf_tiff_dir_entry* e)
{
	const uint32_t o = lf_tiff_entry_value_offset(e);
	return tiff_view(e->data, o, lf_tiff_entry_size(e));
}

uint8_t lf_tiff_entry_first_byte(const lf_tiff_dir_entry* e)
{
	const dd_view_u8 raw = lf_tiff_entry_raw(e);
	return raw.len != 0 ? raw.p[0] : 0;
}

dd_string lf_tiff_entry_text(const lf_tiff_dir_entry* e, dd_arena* arena)
{
	if (e->type != LF_TIFF_TYPE_ASCII && e->type != LF_TIFF_TYPE_UNDEFINED)
	{
		return dd_string_cstr("?");
	}
	return lf_tiff_text(e->data, lf_tiff_entry_value_offset(e), lf_tiff_entry_size(e), arena);
}

dd_string lf_tiff_entry_ascii(const lf_tiff_dir_entry* e, dd_arena* arena)
{
	dd_string text = lf_string_make(NULL, 0);
	const dd_view_u8 raw = lf_tiff_entry_raw(e);
	size_t len = raw.len;
	while (len != 0 && (raw.p[len - 1] == 0 || raw.p[len - 1] == ' '))
	{
		--len;
	}
	if (len != 0)
	{
		text = lf_string_make(raw.p, len);
	}
	return dd_arena_string(arena, text);
}

/* ---- Directories
   --------------------------------------------------------------------------------------------------- */

bool lf_tiff_first_directory(lf_tiff_bytes* data, uint32_t* out)
{
	if (lf_tiff_overflows(data, 0, 8) || lf_tiff_u16(data, 2) != 42u)
	{
		return false;
	}
	*out = lf_tiff_u32(data, 4);
	return true;
}

uint32_t lf_tiff_next_directory(lf_tiff_bytes* data, uint32_t offset)
{
	uint32_t link;
	if (lf_tiff_overflows(data, offset, 12))
	{
		return 0;
	}
	link = offset + 2u + 12u * lf_tiff_u16(data, offset);
	if (lf_tiff_overflows(data, link, 12))
	{
		return 0;
	}
	return lf_tiff_u32(data, link);
}

void lf_tiff_for_each_entry(lf_tiff_bytes* data, uint32_t offset, lf_tiff_directory_kind kind,
                            lf_tiff_entry_visitor visit, void* ctx)
{
	uint32_t count;
	uint32_t i;

	if (lf_tiff_overflows(data, offset, 2))
	{
		return;
	}

	count = lf_tiff_u16(data, offset);

	for (i = 0; i < count; ++i)
	{
		const uint64_t pos = offset + UINT64_C(2) + UINT64_C(12) * i;
		lf_tiff_dir_entry e;
		if (pos > UINT32_MAX || lf_tiff_overflows(data, pos, 12))
		{
			break;
		}
		e = lf_tiff_entry_at(kind, data, (uint32_t)pos);
		if (lf_tiff_entry_well_formed(&e))
		{
			visit(ctx, &e);
		}
	}
}

/* ---- The orientation and the thumbnail
   -------------------------------------------------------------------------------- */

typedef struct lf_tiff_thumbnail_scan
{
	bool has_orientation;
	uint16_t orientation;
	uint32_t offset;
	uint32_t size;
} lf_tiff_thumbnail_scan;

static void summary_ifd0_visit(void* ctx, const lf_tiff_dir_entry* e)
{
	lf_exif_summary* summary = (lf_exif_summary*)ctx;
	if (e->tag == LF_TIFF_TAG_ORIENTATION)
	{
		summary->has_orientation = true;
		summary->orientation = lf_tiff_entry_field_u16(e);
	}
}

/* One SHORT or LONG. Anything else read as one yields a plausible but fabricated place. */
static uint32_t thumbnail_scalar(const lf_tiff_dir_entry* e)
{
	if (e->count != 1)
	{
		return 0;
	}
	if (e->type == LF_TIFF_TYPE_SHORT)
	{
		return lf_tiff_entry_field_u16(e);
	}
	if (e->type == LF_TIFF_TYPE_LONG)
	{
		return lf_tiff_entry_field_u32(e);
	}
	return 0;
}

static void thumbnail_visit(void* ctx, const lf_tiff_dir_entry* e)
{
	lf_tiff_thumbnail_scan* t = (lf_tiff_thumbnail_scan*)ctx;
	switch (e->tag)
	{
	case LF_TIFF_TAG_ORIENTATION:
		t->has_orientation = true;
		t->orientation = lf_tiff_entry_field_u16(e);
		break;
	case LF_TIFF_TAG_JPEG_INTERCHANGE_FORMAT: t->offset = thumbnail_scalar(e); break;
	case LF_TIFF_TAG_JPEG_INTERCHANGE_FORMAT_LENGTH: t->size = thumbnail_scalar(e); break;
	default: break;
	}
}

lf_exif_summary lf_tiff_summarize(lf_tiff_bytes* data)
{
	lf_exif_summary summary;
	lf_tiff_thumbnail_scan thumbnail;
	uint32_t ifd0;
	uint32_t ifd1;

	memset(&summary, 0, sizeof summary);
	memset(&thumbnail, 0, sizeof thumbnail);

	if (!lf_tiff_first_directory(data, &ifd0))
	{
		return summary;
	}

	lf_tiff_for_each_entry(data, ifd0, LF_TIFF_KIND_EXIF, summary_ifd0_visit, &summary);

	ifd1 = lf_tiff_next_directory(data, ifd0);
	if (ifd1 == 0)
	{
		return summary;
	}

	lf_tiff_for_each_entry(data, ifd1, LF_TIFF_KIND_THUMBNAIL, thumbnail_visit, &thumbnail);

	/* IFD1 describes the thumbnail, which is often stored upright while the primary image is not, so its orientation
	   stands in only where IFD0 gives none. */
	if (!summary.has_orientation && thumbnail.has_orientation)
	{
		summary.has_orientation = true;
		summary.orientation = thumbnail.orientation;
	}

	if (thumbnail.offset != 0 && thumbnail.size != 0 && thumbnail.size <= LF_TIFF_MAX_THUMBNAIL_BYTES &&
	    !lf_tiff_overflows(data, thumbnail.offset, thumbnail.size))
	{
		summary.thumbnail.offset = thumbnail.offset;
		summary.thumbnail.size = thumbnail.size;
	}

	return summary;
}

/* ---- Reading the metadata
   ------------------------------------------------------------------------------------------------ */

/* A Canon lens id, its name as the table gives it. Where an id names more than one lens, the first row is the one
   given. */
static const struct lf_canon_lens_row
{
	int32_t id;
	const char* name;
} lf_canon_lens_table[] = {
	{1, "Canon EF 50mm f/1.8"},
	{2, "Canon EF 28mm f/2.8"},
	{3, "Canon EF 135mm f/2.8 Soft"},
	{4, "Canon EF 35-105mm f/3.5-4.5"},    /* 0 */
	{4, "Sigma UC Zoom 35-135mm f/4-5.6"}, /* 1 */
	{5, "Canon EF 35-70mm f/3.5-4.5"},
	{6, "Canon EF 28-70mm f/3.5-4.5"},         /* 0 */
	{6, "Sigma 18-50mm f/3.5-5.6 DC"},         /* 1 */
	{6, "Sigma 18-125mm f/3.5-5.6 DC IF ASP"}, /* 2 */
	{6, "Tokina AF193-2 19-35mm f/3.5-4.5"},   /* 3 */
	{6, "Sigma 28-80mm f/3.5-5.6 II Macro"},   /* 4 */
	{7, "Canon EF 100-300mm f/5.6L"},
	{8, "Canon EF 100-300mm f/5.6"},              /* 0 */
	{8, "Sigma 70-300mm f/4-5.6 [APO] DG Macro"}, /* 1 */
	{8, "Tokina AT-X 242 AF 24-200mm f/3.5-5.6"}, /* 2 */
	{9, "Canon EF 70-210mm f/4"},                 /* 0 */
	{9, "Sigma 55-200mm f/4-5.6 DC"},             /* 1 */
	{10, "Canon EF 50mm f/2.5 Macro"},            /* 0 */
	{10, "Sigma 50mm f/2.8 EX"},                  /* 1 */
	{10, "Sigma 28mm f/1.8"},                     /* 2 */
	{10, "Sigma 105mm f/2.8 Macro EX"},           /* 3 */
	{10, "Sigma 70mm f/2.8 EX DG Macro EF"},      /* 4 */
	{11, "Canon EF 35mm f/2"},
	{13, "Canon EF 15mm f/2.8 Fisheye"},
	{14, "Canon EF 50-200mm f/3.5-4.5L"},
	{15, "Canon EF 50-200mm f/3.5-4.5"},
	{16, "Canon EF 35-135mm f/3.5-4.5"},
	{17, "Canon EF 35-70mm f/3.5-4.5A"},
	{18, "Canon EF 28-70mm f/3.5-4.5"},
	{20, "Canon EF 100-200mm f/4.5A"},
	{21, "Canon EF 80-200mm f/2.8L"},
	{22, "Canon EF 20-35mm f/2.8L"},                         /* 0 */
	{22, "Tokina AT-X 280 AF PRO 28-80mm f/2.8 Aspherical"}, /* 1 */
	{23, "Canon EF 35-105mm f/3.5-4.5"},
	{24, "Canon EF 35-80mm f/4-5.6 Power Zoom"},
	{25, "Canon EF 35-80mm f/4-5.6 Power Zoom"},
	{26, "Canon EF 100mm f/2.8 Macro"},        /* 0 */
	{26, "Cosina 100mm f/3.5 Macro AF"},       /* 1 */
	{26, "Tamron SP AF 90mm f/2.8 Di Macro"},  /* 2 */
	{26, "Tamron SP AF 180mm f/3.5 Di Macro"}, /* 3 */
	{26, "Carl Zeiss Planar T* 50mm f/1.4"},   /* 4 */
	{27, "Canon EF 35-80mm f/4-5.6"},
	{28, "Canon EF 80-200mm f/4.5-5.6"},                               /* 0 */
	{28, "Tamron SP AF 28-105mm f/2.8 LD Aspherical IF"},              /* 1 */
	{28, "Tamron SP AF 28-75mm f/2.8 XR Di LD Aspherical [IF] Macro"}, /* 2 */
	{28, "Tamron AF 70-300mm f/4.5-5.6 Di LD 1:2 Macro Zoom"},         /* 3 */
	{28, "Tamron AF Aspherical 28-200mm f/3.8-5.6"},                   /* 4 */
	{29, "Canon EF 50mm f/1.8 MkII"},
	{30, "Canon EF 35-105mm f/4.5-5.6"},
	{31, "Canon EF 75-300mm f/4-5.6"},                   /* 0 */
	{31, "Tamron SP AF 300mm f/2.8 LD IF"},              /* 1 */
	{32, "Canon EF 24mm f/2.8"},                         /* 0 */
	{32, "Sigma 15mm f/2.8 EX Fisheye"},                 /* 1 */
	{33, "Voigtlander or Carl Zeiss Lens"},              /* 0 */
	{33, "Voigtlander Ultron 40mm f/2 SLII Aspherical"}, /* 1 */
	{33, "Carl Zeiss Distagon 15mm T* f/2.8 ZE"},        /* 2 */
	{33, "Carl Zeiss Distagon 18mm T* f/3.5 ZE"},        /* 3 */
	{33, "Carl Zeiss Distagon 21mm T* f/2.8 ZE"},        /* 4 */
	{33, "Carl Zeiss Distagon 28mm T* f/2 ZE"},          /* 5 */
	{33, "Carl Zeiss Distagon 35mm T* f/2 ZE"},          /* 6 */
	{33, "Carl Zeiss Planar 50mm T* f/1.4 ZE"},          /* 7 */
	{35, "Canon EF 35-80mm f/4-5.6"},
	{36, "Canon EF 38-76mm f/4.5-5.6"},
	{37, "Canon EF 35-80mm f/4-5.6"},                                                 /* 0 */
	{37, "Tamron 70-200mm f/2.8 Di LD IF Macro"},                                     /* 1 */
	{37, "Tamron AF 28-300mm f/3.5-6.3 XR Di VC LD Aspherical [IF] Macro Model A20"}, /* 2 */
	{37, "Tamron SP AF 17-50mm f/2.8 XR Di II VC LD Aspherical [IF] "},               /* 3 */
	{37, "Tamron AF 18-270mm f/3.5-6.3 Di II VC LD Aspherical [IF] Macro"},           /* 4 */
	{38, "Canon EF 80-200mm f/4.5-5.6"},
	{39, "Canon EF 75-300mm f/4-5.6"},
	{40, "Canon EF 28-80mm f/3.5-5.6"},
	{41, "Canon EF 28-90mm f/4-5.6"},
	{42, "Canon EF 28-200mm f/3.5-5.6"},                                              /* 0 */
	{42, "Tamron AF 28-300mm f/3.5-6.3 XR Di VC LD Aspherical [IF] Macro Model A20"}, /* 1 */
	{43, "Canon EF 28-105mm f/4-5.6"},
	{44, "Canon EF 90-300mm f/4.5-5.6"},
	{45, "Canon EF-S 18-55mm f/3.5-5.6"},
	{46, "Canon EF 28-90mm f/4-5.6"},
	{48, "Canon EF-S 18-55mm f/3.5-5.6 IS"},
	{49, "Canon EF-S 55-250mm f/4-5.6 IS"},
	{50, "Canon EF-S 18-200mm f/3.5-5.6 IS"},
	{51, "Canon EF-S 18-135mm f/3.5-5.6 IS"},
	{52, "Canon EF-S 18-55mm f/3.5-5.6 IS II"},
	{53, "Canon EF-S 18-55mm f/3.5-5.6 III"},
	{54, "Canon EF-S 55-250mm f/4-5.6 IS II"},
	{94, "Canon TS-E 17mm f/4L"},
	{95, "Canon TS-E 24.0mm f/3.5 L II"},
	{124, "Canon MP-E 65mm f/2.8 1-5x Macro Photo"},
	{125, "Canon TS-E 24mm f/3.5L"},
	{126, "Canon TS-E 45mm f/2.8"},
	{127, "Canon TS-E 90mm f/2.8"},
	{129, "Canon EF 300mm f/2.8L"},
	{130, "Canon EF 50mm f/1.0L"},
	{131, "Canon EF 28-80mm f/2.8-4L"},                   /* 0 */
	{131, "Sigma 8mm f/3.5 EX DG Circular Fisheye"},      /* 1 */
	{131, "Sigma 17-35mm f/2.8-4 EX DG Aspherical HSM"},  /* 2 */
	{131, "Sigma 17-70mm f/2.8-4.5 DC Macro"},            /* 3 */
	{131, "Sigma APO 50-150mm f/2.8 EX DC HSM"},          /* 4 */
	{131, "Sigma APO 120-300mm f/2.8 EX DG HSM"},         /* 5 */
	{131, "Sigma 4.5mm F2.8 EX DC HSM Circular Fisheye"}, /* 6 */
	{131, "Sigma 70-200mm f/2.8 APO EX HSM"},             /* 7 */
	{132, "Canon EF 1200mm f/5.6L"},
	{134, "Canon EF 600mm f/4L IS"},
	{135, "Canon EF 200mm f/1.8L"},
	{136, "Canon EF 300mm f/2.8L"},
	{137, "Canon EF 85mm f/1.2L"},                      /* 0 */
	{137, "Sigma 18-50mm f/2.8-4.5 DC OS HSM"},         /* 1 */
	{137, "Sigma 50-200mm f/4-5.6 DC OS HSM"},          /* 2 */
	{137, "Sigma 18-250mm f/3.5-6.3 DC OS HSM"},        /* 3 */
	{137, "Sigma 24-70mm f/2.8 IF EX DG HSM"},          /* 4 */
	{137, "Sigma 18-125mm f/3.8-5.6 DC OS HSM"},        /* 5 */
	{137, "Sigma 17-70mm f/2.8-4 DC Macro OS HSM"},     /* 6 */
	{137, "Sigma 17-50mm f/2.8 OS HSM"},                /* 7 */
	{137, "Sigma 18-200mm f/3.5-6.3 II DC OS HSM"},     /* 8 */
	{137, "Tamron AF 18-270mm f/3.5-6.3 Di II VC PZD"}, /* 9 */
	{137, "Sigma 8-16mm f/4.5-5.6 DC HSM"},             /* 10 */
	{137, "Tamron SP 17-50mm f/2.8 XR Di II VC"},       /* 11 */
	{137, "Tamron SP 60mm f/2 Macro Di II"},            /* 12 */
	{137, "Sigma 10-20mm f/3.5 EX DC HSM"},             /* 13 */
	{137, "Tamron SP 24-70mm f/2.8 Di VC USD"},         /* 14 */
	{137, "Sigma 18-35mm f/1.8 DC HSM"},                /* 15 */
	{137, "Sigma 12-24mm f/4.5-5.6 DG HSM II"},         /* 16 */
	{138, "Canon EF 28-80mm f/2.8-4L"},
	{139, "Canon EF 400mm f/2.8L"},
	{140, "Canon EF 500mm f/4.5L"},
	{141, "Canon EF 500mm f/4.5L"},
	{142, "Canon EF 300mm f/2.8L IS"},
	{143, "Canon EF 500mm f/4L IS"},
	{144, "Canon EF 35-135mm f/4-5.6 USM"},
	{145, "Canon EF 100-300mm f/4.5-5.6 USM"},
	{146, "Canon EF 70-210mm f/3.5-4.5 USM"},
	{147, "Canon EF 35-135mm f/4-5.6 USM"},
	{148, "Canon EF 28-80mm f/3.5-5.6 USM"},
	{149, "Canon EF 100mm f/2 USM"},
	{150, "Canon EF 14mm f/2.8L"},         /* 0 */
	{150, "Sigma 20mm EX f/1.8"},          /* 1 */
	{150, "Sigma 30mm f/1.4 DC HSM"},      /* 2 */
	{150, "Sigma 24mm f/1.8 DG Macro EX"}, /* 3 */
	{151, "Canon EF 200mm f/2.8L"},
	{152, "Canon EF 300mm f/4L"},                                                      /* 0 */
	{152, "Sigma 12-24mm f/4.5-5.6 EX DG ASPHERICAL HSM"},                             /* 1 */
	{152, "Sigma 14mm f/2.8 EX Aspherical HSM"},                                       /* 2 */
	{152, "Sigma 10-20mm f/4-5.6"},                                                    /* 3 */
	{152, "Sigma 100-300mm f/4"},                                                      /* 4 */
	{153, "Canon EF 35-350mm f/3.5-5.6L"},                                             /* 0 */
	{153, "Sigma 50-500mm f/4-6.3 APO HSM EX"},                                        /* 1 */
	{153, "Tamron AF 28-300mm f/3.5-6.3 XR LD Aspherical [IF] Macro"},                 /* 2 */
	{153, "Tamron AF 18-200mm f/3.5-6.3 XR Di II LD Aspherical [IF] Macro Model A14"}, /* 3 */
	{153, "Tamron 18-250mm f/3.5-6.3 Di II LD Aspherical [IF] Macro"},                 /* 4 */
	{154, "Canon EF 20mm f/2.8 USM"},
	{155, "Canon EF 85mm f/1.8 USM"},
	{156, "Canon EF 28-105mm f/3.5-4.5 USM"},                  /* 0 */
	{156, "Tamron SP AF 70-300mm f/4-5.6 Di VC USD"},          /* 1 */
	{160, "Canon EF 20-35mm f/3.5-4.5 USM"},                   /* 0 */
	{160, "Tamron AF 19-35mm f/3.5-4.5"},                      /* 1 */
	{160, "Tokina AT-X 124 AF 12-24mm f/4 DX"},                /* 2 */
	{160, "Tokina AT-X 107 AF DX Fish-eye 10-17mm f/3.5-4.5"}, /* 3 */
	{160, "Tokina AT-X 116 PRO DX AF 11-16mm f/2.8"},          /* 4 */
	{161, "Canon EF 28-70mm f/2.8L"},                          /* 0 */
	{161, "Sigma 24-70mm EX f/2.8"},                           /* 1 */
	{161, "Sigma 28-70mm f/2.8 EX"},                           /* 2 */
	{161, "Tamron AF 17-50mm f/2.8 Di-II LD Aspherical"},      /* 3 */
	{161, "Tamron 90mm f/2.8"},                                /* 4 */
	{161, "Sigma 24-60mm f/2.8 EX DG"},                        /* 5 */
	{162, "Canon EF 200mm f/2.8L"},
	{163, "Canon EF 300mm f/4L"},
	{164, "Canon EF 400mm f/5.6L"},
	{165, "Canon EF 70-200mm f/2.8 L"},
	{166, "Canon EF 70-200mm f/2.8 L + 1.4x"},
	{167, "Canon EF 70-200mm f/2.8 L + 2x"},
	{168, "Canon EF 28mm f/1.8 USM"},
	{169, "Canon EF 17-35mm f/2.8L"},                  /* 0 */
	{169, "Sigma 18-200mm f/3.5-6.3 DC OS"},           /* 1 */
	{169, "Sigma 15-30mm f/3.5-4.5 EX DG Aspherical"}, /* 2 */
	{169, "Sigma 18-50mm f/2.8 Macro"},                /* 3 */
	{169, "Sigma 50mm f/1.4 EX DG HSM"},               /* 4 */
	{169, "Sigma 85mm f/1.4 EX DG HSM"},               /* 5 */
	{169, "Sigma 30mm f/1.4 EX DC HSM"},               /* 6 */
	{169, "Sigma 35mm f/1.4 DG HSM"},                  /* 7 */
	{170, "Canon EF 200mm f/2.8L II"},
	{171, "Canon EF 300mm f/4L"},
	{172, "Canon EF 400mm f/5.6L"},
	{173, "Canon EF 180mm Macro f/3.5L"},              /* 0 */
	{173, "Sigma 180mm EX HSM Macro f/3.5"},           /* 1 */
	{173, "Sigma APO Macro 150mm f/3.5 EX DG IF HSM"}, /* 2 */
	{174, "Canon EF 135mm f/2L"},                      /* 0 */
	{174, "Sigma 70-200mm f/2.8 EX DG APO OS HSM"},    /* 1 */
	{174, "Sigma 50-500mm f/4.5-6.3 APO DG OS HSM"},   /* 2 */
	{174, "Sigma 150-500mm f/5-6.3 APO DG OS HSM"},    /* 3 */
	{175, "Canon EF 400mm f/2.8L"},
	{176, "Canon EF 24-85mm f/3.5-4.5 USM"},
	{177, "Canon EF 300mm f/4L IS"},
	{178, "Canon EF 28-135mm f/3.5-5.6 IS"},
	{179, "Canon EF 24mm f/1.4L"},
	{180, "Canon EF 35mm f/1.4L"},
	{181, "Canon EF 100-400mm f/4.5-5.6L IS + 1.4x"},
	{182, "Canon EF 100-400mm f/4.5-5.6L IS + 2x"},
	{183, "Canon EF 100-400mm f/4.5-5.6L IS"},         /* 0 */
	{183, "Sigma 150mm f/2.8 EX DG OS HSM APO Macro"}, /* 1 */
	{183, "Sigma 105mm f/2.8 EX DG OS HSM Macro"},     /* 2 */
	{184, "Canon EF 400mm f/2.8L + 2x"},
	{185, "Canon EF 600mm f/4L IS"},
	{186, "Canon EF 70-200mm f/4L"},
	{187, "Canon EF 70-200mm f/4L + 1.4x"},
	{188, "Canon EF 70-200mm f/4L + 2x"},
	{189, "Canon EF 70-200mm f/4L + 2.8x"},
	{190, "Canon EF 100mm f/2.8 Macro"},
	{191, "Canon EF 400mm f/4 DO IS"},
	{193, "Canon EF 35-80mm f/4-5.6 USM"},
	{194, "Canon EF 80-200mm f/4.5-5.6 USM"},
	{195, "Canon EF 35-105mm f/4.5-5.6 USM"},
	{196, "Canon EF 75-300mm f/4-5.6 USM"},
	{197, "Canon EF 75-300mm f/4-5.6 IS USM"},
	{198, "Canon EF 50mm f/1.4 USM"},  /* 0 */
	{198, "Zeiss Otus 55mm f/1.4 ZE"}, /* 1 */
	{199, "Canon EF 28-80mm f/3.5-5.6 USM"},
	{200, "Canon EF 75-300mm f/4-5.6 USM"},
	{201, "Canon EF 28-80mm f/3.5-5.6 USM"},
	{202, "Canon EF 28-80mm f/3.5-5.6 USM IV"},
	{208, "Canon EF 22-55mm f/4-5.6 USM"},
	{209, "Canon EF 55-200mm f/4.5-5.6"},
	{210, "Canon EF 28-90mm f/4-5.6 USM"},
	{211, "Canon EF 28-200mm f/3.5-5.6 USM"},
	{212, "Canon EF 28-105mm f/4-5.6 USM"},
	{213, "Canon EF 90-300mm f/4.5-5.6 USM"},
	{214, "Canon EF-S 18-55mm f/3.5-5.6 USM"},
	{215, "Canon EF 55-200mm f/4.5-5.6 II USM"},
	{224, "Canon EF 70-200mm f/2.8L IS"},
	{225, "Canon EF 70-200mm f/2.8L IS + 1.4x"},
	{226, "Canon EF 70-200mm f/2.8L IS + 2x"},
	{227, "Canon EF 70-200mm f/2.8L IS + 2.8x"},
	{228, "Canon EF 28-105mm f/3.5-4.5 USM"},
	{229, "Canon EF 16-35mm f/2.8L"},
	{230, "Canon EF 24-70mm f/2.8L"},
	{231, "Canon EF 17-40mm f/4L"},
	{232, "Canon EF 70-300mm f/4.5-5.6 DO IS USM"},
	{233, "Canon EF 28-300mm f/3.5-5.6L IS"},
	{234, "Canon EF-S 17-85mm f4-5.6 IS USM"},
	{235, "Canon EF-S 10-22mm f/3.5-4.5 USM"},
	{236, "Canon EF-S 60mm f/2.8 Macro USM"},
	{237, "Canon EF 24-105mm f/4L IS"},
	{238, "Canon EF 70-300mm f/4-5.6 IS USM"},
	{239, "Canon EF 85mm f/1.2L II"},
	{240, "Canon EF-S 17-55mm f/2.8 IS USM"},
	{241, "Canon EF 50mm f/1.2L"},
	{242, "Canon EF 70-200mm f/4L IS"},
	{243, "Canon EF 70-200mm f/4L IS + 1.4x"},
	{244, "Canon EF 70-200mm f/4L IS + 2x"},
	{245, "Canon EF 70-200mm f/4L IS + 2.8x"},
	{246, "Canon EF 16-35mm f/2.8L II"},
	{247, "Canon EF 14mm f/2.8L II USM"},
	{248, "Canon EF 200mm f/2L IS"},
	{249, "Canon EF 800mm f/5.6L IS"},
	{250, "Canon EF 24 f/1.4L II"},
	{251, "Canon EF 70-200mm f/2.8L IS II USM"},
	{252, "Canon EF 70-200mm f/2.8L IS II USM + 1.4x"},
	{253, "Canon EF 70-200mm f/2.8L IS II USM + 2x"},
	{254, "Canon EF 100mm f/2.8L Macro IS USM"},
	{488, "Canon EF-S 15-85mm f/3.5-5.6 IS USM"},
	{489, "Canon EF 70-300mm f/4-5.6L IS USM"},
	{490, "Canon EF 8-15mm f/4L USM"},
	{491, "Canon EF 300mm f/2.8L IS II USM"},
	{492, "Canon EF 400mm f/2.8L IS II USM"},
	{493, "Canon EF 24-105mm f/4L IS USM"},
	{494, "Canon EF 600mm f/4.0L IS II USM"},
	{495, "Canon EF 24-70mm f/2.8L II USM"},
	{496, "Canon EF 200-400mm f/4L IS USM"},
	{502, "Canon EF 28mm f/2.8 IS USM"},
	{503, "Canon EF 24mm f/2.8 IS USM"},
	{504, "Canon EF 24-70mm f/4L IS USM"},
	{505, "Canon EF 35mm f/2 IS USM"},
	{4142, "Canon EF-S 18-135mm f/3.5-5.6 IS STM"},
	{4143, "Canon EF-M 18-55mm f/3.5-5.6 IS STM"},
	{4144, "Canon EF 40mm f/2.8 STM"},
	{4145, "Canon EF-M 22mm f/2 STM"},
	{4146, "Canon EF-S 18-55mm f/3.5-5.6 IS STM"},
	{4147, "Canon EF-M 11-22mm f/4-5.6 IS STM"},
};

/* The name of a Canon lens id, or none: the first row for it. */
static dd_string canon_lens_name(int32_t id)
{
	size_t i;
	for (i = 0; i < sizeof lf_canon_lens_table / sizeof lf_canon_lens_table[0]; ++i)
	{
		if (lf_canon_lens_table[i].id == id)
		{
			return dd_string_cstr(lf_canon_lens_table[i].name);
		}
	}
	return lf_string_make(NULL, 0);
}

/* What snprintf wrote into buffer, copied into arena: n is its return. */
static dd_string formatted_text(dd_arena* arena, const char* buffer, size_t size, int n)
{
	if (n < 0)
	{
		return lf_string_make(NULL, 0);
	}
	if ((size_t)n >= size)
	{
		n = (int)(size - 1);
	}
	return dd_arena_string(arena, lf_string_make((const uint8_t*)buffer, (size_t)n));
}

/* A Canon lens's focal length, and its range, as libexif prints them. */
static dd_string lens_length_text(dd_arena* arena, double mm)
{
	char buffer[96];
	const int n = snprintf(buffer, sizeof buffer, "%.1gmm", mm);
	return formatted_text(arena, buffer, sizeof buffer, n);
}

static dd_string lens_range_text(dd_arena* arena, double low_mm, double high_mm)
{
	char buffer[96];
	const int n = snprintf(buffer, sizeof buffer, "%.1gf-%.1gmm", low_mm, high_mm);
	return formatted_text(arena, buffer, sizeof buffer, n);
}

static bool is_zero_float(float x)
{
	return fabsf(x) <= FLT_EPSILON;
}

/* A rating of -1 is "rejected"; above 5 it is Windows' percent, read as every scale libfiles reads is. */
static int32_t safe_rating(int32_t r)
{
	if (r < 0)
	{
		return -1;
	}
	if (r > 5)
	{
		return lf_stars_from_percent(r);
	}
	return r;
}

static double aperture_to_f_number(double apex)
{
	return exp(0.693147180559945309417232121458176568 * apex / 2.0);
}

/* Windows writes its XP tags - XPTitle, XPComment, XPAuthor, XPKeywords and XPSubject - as BYTE arrays of UTF-16LE text
   ending in a NUL, whatever the block's byte order. A writer that stores one as text is read as any text tag is. */
static dd_string xp_text(dd_arena* arena, const lf_tiff_dir_entry* e)
{
	dd_string none = {NULL, 0};
	dd_view_u8 bytes;
	uint16_t* units;
	size_t count = 0;
	size_t i;

	if (e->type != LF_TIFF_TYPE_BYTE)
	{
		return lf_tiff_entry_text(e, arena);
	}

	bytes = lf_tiff_entry_raw(e);
	if (bytes.len < 2)
	{
		return none;
	}
	units = (uint16_t*)dd_arena_array(arena, bytes.len / 2, sizeof *units, _Alignof(uint16_t));
	if (units == NULL)
	{
		return none;
	}

	for (i = 0; i + 1 < bytes.len; i += 2)
	{
		const uint16_t unit = (uint16_t)(bytes.p[i] | bytes.p[i + 1] << 8);
		if (unit == 0)
		{
			break;
		}
		units[count++] = unit;
	}

	return trimmed_utf8(arena, units, count);
}

typedef struct lf_tiff_reading
{
	lf_exif_draft* m;
	dd_arena* arena;
	bool south;
	bool west;
	double latitude;
	double longitude;
	bool below_sea_level;
	float speed;
	float speed_to_kmh;
} lf_tiff_reading;

static void reading_init(lf_tiff_reading* r, lf_exif_draft* m, dd_arena* arena)
{
	memset(r, 0, sizeof *r);
	r->m = m;
	r->arena = arena;
	r->latitude = 180.0;
	r->longitude = 180.0;
	r->speed = 0.0f;
	r->speed_to_kmh = 1.0f;
}

/* 180 marks a coordinate not read. Only the exact pair 0, 0 is refused besides, which is what a receiver with no fix
   writes: the equator and the Greenwich meridian are places. */
static void reading_finish(lf_tiff_reading* r)
{
	if (fabs(r->latitude) < 180.0 && fabs(r->longitude) < 180.0 && !(r->latitude == 0.0 && r->longitude == 0.0))
	{
		double latitude = fabs(r->latitude);
		double longitude = fabs(r->longitude);
		if (r->south)
		{
			latitude = 0.0 - latitude;
		}
		if (r->west)
		{
			longitude = 0.0 - longitude;
		}
		r->m->latitude = latitude;
		r->m->has_latitude = true;
		r->m->longitude = longitude;
		r->m->has_longitude = true;
	}

	if (r->below_sea_level)
	{
		r->m->altitude = -r->m->altitude;
	}
	r->m->speed = r->speed * r->speed_to_kmh;
}

static void reading_exif_tag(lf_tiff_reading* r, const lf_tiff_dir_entry* e)
{
	lf_exif_draft* m = r->m;

	switch (e->tag)
	{
	case LF_TIFF_TAG_APERTURE:
		if (is_zero_float(m->f_number))
		{
			m->f_number = (float)aperture_to_f_number(lf_tiff_entry_rational_at(e, 0));
		}
		break;
	case LF_TIFF_TAG_F_NUMBER: m->f_number = (float)lf_tiff_entry_rational_at(e, 0); break;
	case LF_TIFF_TAG_MAX_APERTURE:
		if (is_zero_float(m->f_number))
		{
			m->f_number = (float)aperture_to_f_number(lf_tiff_entry_rational_at(e, 0));
		}
		break;
	case LF_TIFF_TAG_EXPOSURE_TIME: m->exposure_time = (float)lf_tiff_entry_signed_rational_at(e, 0); break;
	case LF_TIFF_TAG_SHUTTER_SPEED:
		if (is_zero_float(m->exposure_time))
		{
			m->exposure_time = (float)pow(2.0, -lf_tiff_entry_signed_rational_at(e, 0));
		}
		break;
	case LF_TIFF_TAG_ISO_SPEED: m->iso_speed = lf_tiff_entry_first_u16(e); break;
	case LF_TIFF_TAG_FOCAL_LENGTH: m->focal_length = (float)lf_tiff_entry_rational_at(e, 0); break;
	case LF_TIFF_TAG_FOCAL_LENGTH_35MM: m->focal_length_35mm = lf_tiff_entry_first_u16(e); break;
	case LF_TIFF_TAG_MAKE: m->camera_make = lf_tiff_entry_text(e, r->arena); break;
	case LF_TIFF_TAG_MODEL: m->camera_model = lf_tiff_entry_text(e, r->arena); break;
	case LF_TIFF_TAG_SOFTWARE:
		if (m->software.len == 0)
		{
			m->software = lf_tiff_entry_text(e, r->arena);
		}
		break;
	case LF_TIFF_TAG_ARTIST:
		if (m->artist.len == 0)
		{
			m->artist = lf_tiff_entry_text(e, r->arena);
		}
		break;
	case LF_TIFF_TAG_LENS_MODEL: m->lens = lf_tiff_entry_text(e, r->arena); break;
	case LF_TIFF_TAG_COPYRIGHT: m->copyright = lf_tiff_entry_text(e, r->arena); break;
	case LF_TIFF_TAG_IMAGE_DESCRIPTION: m->description = lf_tiff_entry_text(e, r->arena); break;
	case LF_TIFF_TAG_USER_COMMENT: m->comment = lf_tiff_entry_text(e, r->arena); break;
	case LF_TIFF_TAG_XP_COMMENT:
		m->windows_comment = xp_text(r->arena, e);
		if (m->comment.len == 0)
		{
			m->comment = m->windows_comment;
		}
		break;
	case LF_TIFF_TAG_XP_TITLE:
		if (m->title.len == 0)
		{
			m->title = xp_text(r->arena, e);
		}
		break;
	case LF_TIFF_TAG_XP_AUTHOR:
		if (m->artist.len == 0)
		{
			m->artist = xp_text(r->arena, e);
		}
		break;
	case LF_TIFF_TAG_XP_KEYWORDS:
		if (m->keywords.len == 0)
		{
			m->keywords = xp_text(r->arena, e);
		}
		break;
	case LF_TIFF_TAG_XP_SUBJECT:
		m->windows_subject = xp_text(r->arena, e);
		if (m->description.len == 0)
		{
			m->description = m->windows_subject;
		}
		break;
	case LF_TIFF_TAG_RATING:
		m->rating = safe_rating(lf_tiff_entry_field_s16(e));
		m->has_rating = true;
		break;
	case LF_TIFF_TAG_RATING_PERCENT:
		m->rating = lf_tiff_entry_field_s16(e) < 0 ? -1 : lf_stars_from_percent(lf_tiff_entry_field_s16(e));
		m->has_rating = true;
		break;
	case LF_TIFF_TAG_DATE_TIME: m->modified.text = lf_tiff_entry_ascii(e, r->arena); break;
	case LF_TIFF_TAG_DATE_TIME_ORIGINAL: m->original.text = lf_tiff_entry_ascii(e, r->arena); break;
	case LF_TIFF_TAG_DATE_TIME_DIGITIZED: m->digitized.text = lf_tiff_entry_ascii(e, r->arena); break;
	case LF_TIFF_TAG_OFFSET_TIME: m->modified.offset = lf_tiff_entry_ascii(e, r->arena); break;
	case LF_TIFF_TAG_OFFSET_TIME_ORIGINAL: m->original.offset = lf_tiff_entry_ascii(e, r->arena); break;
	case LF_TIFF_TAG_OFFSET_TIME_DIGITIZED: m->digitized.offset = lf_tiff_entry_ascii(e, r->arena); break;
	case LF_TIFF_TAG_SUB_SEC_TIME: m->modified.sub_second = lf_tiff_entry_ascii(e, r->arena); break;
	case LF_TIFF_TAG_SUB_SEC_TIME_ORIGINAL: m->original.sub_second = lf_tiff_entry_ascii(e, r->arena); break;
	case LF_TIFF_TAG_SUB_SEC_TIME_DIGITIZED: m->digitized.sub_second = lf_tiff_entry_ascii(e, r->arena); break;
	default: break;
	}
}

static void reading_gps_tag(lf_tiff_reading* r, const lf_tiff_dir_entry* e)
{
	lf_exif_draft* m = r->m;

	switch (e->tag)
	{
	case LF_TIFF_TAG_GPS_LATITUDE:
		r->latitude = lf_tiff_entry_rational_at(e, 0) + lf_tiff_entry_rational_at(e, 1) / 60.0 +
		              lf_tiff_entry_rational_at(e, 2) / 3600.0;
		break;
	case LF_TIFF_TAG_GPS_LATITUDE_REF:
	{
		const dd_view_u8 raw = lf_tiff_entry_raw(e);
		r->south = raw.len != 0 && raw.p[0] == 'S';
	}
	break;
	case LF_TIFF_TAG_GPS_LONGITUDE:
		r->longitude = lf_tiff_entry_rational_at(e, 0) + lf_tiff_entry_rational_at(e, 1) / 60.0 +
		               lf_tiff_entry_rational_at(e, 2) / 3600.0;
		break;
	case LF_TIFF_TAG_GPS_LONGITUDE_REF:
	{
		const dd_view_u8 raw = lf_tiff_entry_raw(e);
		r->west = raw.len != 0 && raw.p[0] == 'W';
	}
	break;
	case LF_TIFF_TAG_GPS_ALTITUDE: m->altitude = (float)lf_tiff_entry_rational_at(e, 0); break;
	case LF_TIFF_TAG_GPS_ALTITUDE_REF:
		/* A byte, not text: 1 means below sea level. The sign is applied once the walk is over, because the reference
		   may come either side of the value. */
		r->below_sea_level = lf_tiff_entry_first_byte(e) == 1;
		break;
	case LF_TIFF_TAG_GPS_SPEED: r->speed = (float)lf_tiff_entry_rational_at(e, 0); break;
	case LF_TIFF_TAG_GPS_SPEED_REF:
	{
		const dd_view_u8 unit = lf_tiff_entry_raw(e);
		const uint8_t first = unit.len == 0 ? 0 : unit.p[0];
		/* 'K' kilometres an hour, the default; 'M' miles an hour; 'N' knots. */
		r->speed_to_kmh = first == 'M' ? 1.609344f : first == 'N' ? 1.852f : 1.0f;
	}
	break;
	case LF_TIFF_TAG_GPS_DATE_STAMP: m->gps_date = lf_tiff_entry_ascii(e, r->arena); break;
	case LF_TIFF_TAG_GPS_TIME_STAMP:
		/* Three rationals, or it is not a time: one that reads short would record midnight. */
		if (e->count >= 3 && e->type == LF_TIFF_TYPE_RATIONAL)
		{
			m->gps_time[0] = lf_tiff_entry_rational_at(e, 0);
			m->gps_time[1] = lf_tiff_entry_rational_at(e, 1);
			m->gps_time[2] = lf_tiff_entry_rational_at(e, 2);
			m->has_gps_time = true;
		}
		break;
	default: break;
	}
}

static void reading_canon_tag(lf_tiff_reading* r, const lf_tiff_dir_entry* e)
{
	lf_exif_draft* m = r->m;

	switch (e->tag)
	{
	case LF_TIFF_TAG_CANON_SETTINGS:
		/* Windows often corrupted this array. */
		if (e->count > 27 && e->count < 1000)
		{
			const int32_t id = lf_tiff_entry_s16_at(e, 22);
			const int32_t high = lf_tiff_entry_s16_at(e, 23);
			const int32_t low = lf_tiff_entry_s16_at(e, 24);
			const int32_t units = lf_tiff_entry_s16_at(e, 25);
			dd_string name = {NULL, 0};

			if (id > 0)
			{
				name = canon_lens_name(id);
			}

			if (name.len == 0 && (low >= 0 || high >= 0) && units > 0)
			{
				const double low_mm = low / (double)units;
				const double high_mm = high / (double)units;

				if (fabs(low_mm - high_mm) < 0.1 || low_mm < 0.1)
				{
					name = lens_length_text(r->arena, high_mm);
				}
				else if (low_mm >= 0.1 && high_mm >= 0.1)
				{
					name = lens_range_text(r->arena, low_mm, high_mm);
				}
			}

			if (name.len != 0)
			{
				m->lens = name;
			}
		}
		break;
	case LF_TIFF_TAG_CANON_LENS:
	{
		const dd_view_u8 text = lf_tiff_entry_raw(e);
		if (text.len != 0 && text.p[0] != 0)
		{
			const dd_string trimmed = strip_nul(lf_string_make(text.p, text.len));
			m->lens = dd_arena_string(r->arena, trimmed);
		}
	}
	break;
	default: break;
	}
}

static void reading_read(lf_tiff_reading* r, const lf_tiff_dir_entry* e)
{
	switch (e->kind)
	{
	case LF_TIFF_KIND_EXIF: reading_exif_tag(r, e); break;
	case LF_TIFF_KIND_GPS: reading_gps_tag(r, e); break;
	case LF_TIFF_KIND_CANON: reading_canon_tag(r, e); break;
	case LF_TIFF_KIND_THUMBNAIL:
		/* IFD1 is the summary's, not the reading's. */
		break;
	}
}

/* The walk: IFD0 depth first through every directory it points to. A directory is read once however many pointers lead
   to it, and no more than LF_TIFF_MAX_DIRECTORIES in all. The depth-first order is kept with an explicit stack, one
   frame per directory being read. */
typedef struct lf_tiff_walk_frame
{
	uint32_t offset;
	lf_tiff_directory_kind kind;
	uint32_t count;
	uint32_t index;
} lf_tiff_walk_frame;

typedef struct lf_tiff_walk
{
	lf_tiff_bytes* data;
	lf_tiff_reading* reading;
	uint32_t value_limit;
	dd_arena* arena;
	uint32_t visited[LF_TIFF_MAX_DIRECTORIES];
	uint32_t visited_count;
	lf_tiff_walk_frame stack[LF_TIFF_MAX_DIRECTORIES];
	uint32_t depth;
	dd_string make;
} lf_tiff_walk;

/* Whether the text is "canon", ignoring ASCII case. */
static bool equals_canon_ignoring_case(dd_string text)
{
	static const char lower[] = "canon";
	size_t i;
	if (text.len != 5)
	{
		return false;
	}
	for (i = 0; i < 5; ++i)
	{
		uint8_t c = text.p[i];
		if (c >= 'A' && c <= 'Z')
		{
			c = (uint8_t)(c - 'A' + 'a');
		}
		if (c != (uint8_t)lower[i])
		{
			return false;
		}
	}
	return true;
}

/* A maker note is Canon's when the camera says it is, and it is not one of the formats that open with their own
   vendor's name. */
static bool is_canon_maker_note(const lf_tiff_walk* w, const lf_tiff_dir_entry* e)
{
	const uint32_t size = lf_tiff_entry_size(e);
	const dd_view_u8 p = tiff_view(w->data, lf_tiff_entry_field_u32(e), size >= 8 ? 8u : 4u);

	if (p.p == NULL)
	{
		return false;
	}

	if (size >= 8 && (memcmp(p.p, "OLYMP", 6) == 0 || memcmp(p.p, "OLYMPUS", 8) == 0 || memcmp(p.p, "SANYO", 6) == 0 ||
	                  memcmp(p.p, "EPSON", 6) == 0 || memcmp(p.p, "Nikon", 6) == 0))
	{
		return false;
	}

	return equals_canon_ignoring_case(w->make);
}

static void walk_directory(lf_tiff_walk* w, uint32_t offset, lf_tiff_directory_kind kind)
{
	uint32_t i;

	if (lf_tiff_overflows(w->data, offset, 2))
	{
		return;
	}

	for (i = 0; i < w->visited_count; ++i)
	{
		if (w->visited[i] == offset)
		{
			return;
		}
	}

	if (w->visited_count >= LF_TIFF_MAX_DIRECTORIES)
	{
		return;
	}
	w->visited[w->visited_count++] = offset;

	w->stack[w->depth].offset = offset;
	w->stack[w->depth].kind = kind;
	w->stack[w->depth].count = lf_tiff_u16(w->data, offset);
	w->stack[w->depth].index = 0;
	++w->depth;
}

static void walk_visit(lf_tiff_walk* w, const lf_tiff_dir_entry* e)
{
	switch (e->tag)
	{
	case LF_TIFF_TAG_EXIF_IFD: walk_directory(w, lf_tiff_entry_field_u32(e), LF_TIFF_KIND_EXIF); break;
	case LF_TIFF_TAG_GPS_IFD: walk_directory(w, lf_tiff_entry_field_u32(e), LF_TIFF_KIND_GPS); break;
	case LF_TIFF_TAG_INTEROP_IFD: walk_directory(w, lf_tiff_entry_field_u32(e), LF_TIFF_KIND_EXIF); break;
	case LF_TIFF_TAG_MAKER_NOTE:
		if (is_canon_maker_note(w, e))
		{
			walk_directory(w, lf_tiff_entry_field_u32(e), LF_TIFF_KIND_CANON);
		}
		break;
	/* The orientation and the thumbnail are the summary's: IFD0's and IFD1's, and no others. */
	case LF_TIFF_TAG_ORIENTATION:
	case LF_TIFF_TAG_JPEG_INTERCHANGE_FORMAT:
	case LF_TIFF_TAG_JPEG_INTERCHANGE_FORMAT_LENGTH: break;
	default:
		/* A TIFF file can point a text tag at gigabytes of image data. EXIF blocks are already bounded by their
		   container; the TIFF scanner supplies a per-value cap. */
		if (w->value_limit != UINT32_MAX && (uint64_t)e->count * lf_tiff_bytes_per_type[e->type] > w->value_limit)
		{
			break;
		}
		if (e->tag == LF_TIFF_TAG_MAKE)
		{
			w->make = lf_tiff_entry_text(e, w->arena);
		}
		reading_read(w->reading, e);
		break;
	}
}

/* Reads the entries of the directory on top of the stack, and of each directory they lead to, in order. */
static void walk_run(lf_tiff_walk* w)
{
	while (w->depth != 0)
	{
		lf_tiff_walk_frame* f = &w->stack[w->depth - 1];
		uint64_t pos;
		lf_tiff_dir_entry e;

		if (f->index >= f->count)
		{
			--w->depth;
			continue;
		}

		pos = f->offset + UINT64_C(2) + UINT64_C(12) * f->index;
		if (pos > UINT32_MAX || lf_tiff_overflows(w->data, pos, 12))
		{
			f->index = f->count;
			continue;
		}

		e = lf_tiff_entry_at(f->kind, w->data, (uint32_t)pos);
		f->index++;
		if (lf_tiff_entry_well_formed(&e))
		{
			walk_visit(w, &e);
		}
	}
}

bool lf_tiff_read_metadata(lf_tiff_bytes* data, uint32_t value_limit, dd_arena* arena, lf_exif_draft* out)
{
	lf_tiff_reading reading;
	lf_tiff_walk walk;
	lf_exif_summary summary;
	uint32_t ifd0;

	memset(out, 0, sizeof *out);
	reading_init(&reading, out, arena);

	memset(&walk, 0, sizeof walk);
	walk.data = data;
	walk.reading = &reading;
	walk.value_limit = value_limit;
	walk.arena = arena;

	if (lf_tiff_first_directory(data, &ifd0))
	{
		walk_directory(&walk, ifd0, LF_TIFF_KIND_EXIF);
		walk_run(&walk);
	}

	reading_finish(&reading);

	summary = lf_tiff_summarize(data);
	out->has_orientation = summary.has_orientation;
	out->orientation = summary.orientation;

	return lf_file_ok(data->file);
}

/* ---- The directory editor
   ------------------------------------------------------------------------------------------------ */

/* The bytes one value of a type takes, up to FLOAT; zero for a type past it. */
static uint64_t editor_type_size(uint16_t type)
{
	switch (type)
	{
	case 1:
	case 2:
	case 6:
	case 7: return 1;
	case 3:
	case 8: return 2;
	case 4:
	case 9:
	case 11:
	case 13: return 4;
	case 5:
	case 10:
	case 12: return 8;
	default: return 0;
	}
}

static uint32_t editor_u32(const lf_tiff_editor* e, const uint8_t* p)
{
	return e->little_endian ? lf_load_le32(p) : lf_load_be32(p);
}

static void put16_at(bool little_endian, uint8_t* to, uint16_t v)
{
	if (little_endian)
	{
		to[0] = (uint8_t)v;
		to[1] = (uint8_t)(v >> 8);
	}
	else
	{
		to[0] = (uint8_t)(v >> 8);
		to[1] = (uint8_t)v;
	}
}

static void put32_at(bool little_endian, uint8_t* to, uint32_t v)
{
	if (little_endian)
	{
		to[0] = (uint8_t)v;
		to[1] = (uint8_t)(v >> 8);
		to[2] = (uint8_t)(v >> 16);
		to[3] = (uint8_t)(v >> 24);
	}
	else
	{
		to[0] = (uint8_t)(v >> 24);
		to[1] = (uint8_t)(v >> 16);
		to[2] = (uint8_t)(v >> 8);
		to[3] = (uint8_t)v;
	}
}

/* An IFD entry as the editor writes it: a tag, a type, a count and the four bytes of its value field. */
static void encode_entry(bool little_endian, uint16_t tag, uint16_t type, uint32_t count, const uint8_t field[4],
                         uint8_t out[12])
{
	put16_at(little_endian, out, tag);
	put16_at(little_endian, out + 2, type);
	put32_at(little_endian, out + 4, count);
	memcpy(out + 8, field, 4);
}

/* Every entry, as stored: the editor keeps what it does not change, well formed or not. */
static bool editor_read_ifd(lf_tiff_editor* e, lf_tiff_bytes* data, uint64_t offset, lf_tiff_ifd* out)
{
	uint32_t count;
	lf_tiff_entry* entries;
	uint32_t i;

	if (offset < 8 || lf_tiff_overflows(data, offset, 2))
	{
		return false;
	}

	count = lf_tiff_u16(data, offset);
	if (count == 0 || lf_tiff_overflows(data, offset + 2, UINT64_C(12) * count + 4))
	{
		return false;
	}

	entries = (lf_tiff_entry*)dd_arena_array(e->arena, count, sizeof *entries, _Alignof(lf_tiff_entry));
	if (entries == NULL)
	{
		return false;
	}

	out->present = true;
	out->offset = offset;
	out->entries = entries;
	out->count = count;

	for (i = 0; i < count; ++i)
	{
		const uint64_t at = offset + 2 + UINT64_C(12) * i;
		const dd_view_u8 value = lf_file_view(data->file, at + 8, 4);
		lf_tiff_entry* en = &entries[i];

		en->tag = lf_tiff_u16(data, at);
		en->type = lf_tiff_u16(data, at + 2);
		en->count = lf_tiff_u32(data, at + 4);
		if (value.p != NULL)
		{
			memcpy(en->value, value.p, 4);
		}
		en->at = at;
	}

	out->next = lf_tiff_u32(data, offset + 2 + UINT64_C(12) * count);
	return true;
}

/* The edits are kept sorted by directory and then tag, as the map they stand for was. */
static int32_t edit_compare(uint32_t directory_a, uint16_t tag_a, uint32_t directory_b, uint16_t tag_b)
{
	if (directory_a != directory_b)
	{
		return directory_a < directory_b ? -1 : 1;
	}
	if (tag_a != tag_b)
	{
		return tag_a < tag_b ? -1 : 1;
	}
	return 0;
}

/* The edit for (directory, tag) in items, which holds count of them sorted: the one there, or a new zeroed one in its
   place, grown in the arena. Null when the arena refuses. */
static lf_tiff_edit* edit_slot(dd_arena* arena, lf_tiff_edit** items, size_t* count, size_t* cap, uint32_t directory,
                               uint16_t tag)
{
	size_t at = *count;
	size_t i;
	void* grown;
	lf_tiff_edit* slot;

	for (i = 0; i < *count; ++i)
	{
		const int32_t order = edit_compare((*items)[i].directory, (*items)[i].tag, directory, tag);
		if (order == 0)
		{
			return &(*items)[i];
		}
		if (order > 0)
		{
			at = i;
			break;
		}
	}

	grown = *items;
	slot = (lf_tiff_edit*)lf_draft_push(arena, &grown, count, cap, sizeof(lf_tiff_edit), _Alignof(lf_tiff_edit));
	*items = (lf_tiff_edit*)grown;
	if (slot == NULL)
	{
		return NULL;
	}

	if (at < *count - 1)
	{
		memmove(*items + at + 1, *items + at, (*count - 1 - at) * sizeof(lf_tiff_edit));
	}
	memset(*items + at, 0, sizeof(lf_tiff_edit));
	(*items)[at].directory = directory;
	(*items)[at].tag = tag;
	return &(*items)[at];
}

static void edit_store(lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag, bool remove, uint16_t type, uint32_t count,
                       dd_view_u8 value)
{
	lf_tiff_edit* slot = edit_slot(e->arena, &e->edits, &e->edit_count, &e->edit_cap, (uint32_t)d, tag);
	if (slot == NULL)
	{
		return;
	}
	slot->remove = remove;
	slot->type = type;
	slot->count = count;
	slot->value = value;
}

/* Bytes copied into the editor's arena: the value a caller passes may be temporary. */
static dd_view_u8 editor_copy(dd_arena* arena, dd_view_u8 value)
{
	dd_view_u8 none = {NULL, 0};
	dd_slice_u8 copy;
	if (value.len == 0)
	{
		return none;
	}
	copy = dd_arena_bytes(arena, value.len);
	if (copy.p == NULL)
	{
		return none;
	}
	memcpy(copy.p, value.p, value.len);
	return lf_slice_u8_view(copy);
}

bool lf_tiff_editor_open(lf_tiff_editor* e, lf_file* f, dd_arena* arena)
{
	lf_tiff_bytes data;
	dd_view_u8 header;
	size_t i;

	memset(e, 0, sizeof *e);
	e->arena = arena;
	e->little_endian = true;
	e->size = f->size;

	if (e->size < 8)
	{
		return false;
	}

	header = lf_file_view(f, 0, 8);
	if (header.p == NULL)
	{
		return false;
	}
	if (header.p[0] == 'I' && header.p[1] == 'I')
	{
		e->little_endian = true;
	}
	else if (header.p[0] == 'M' && header.p[1] == 'M')
	{
		e->little_endian = false;
	}
	else
	{
		return false;
	}

	data.file = f;
	data.little_endian = e->little_endian;

	if (lf_tiff_u16(&data, 2) != 42)
	{
		return false;
	}
	if (!editor_read_ifd(e, &data, lf_tiff_u32(&data, 4), &e->ifds[LF_TIFF_DIRECTORY_IFD0]))
	{
		return false;
	}

	/* A sub-directory that cannot be read is treated as absent: an edit to it creates a new one. */
	for (i = 0; i < e->ifds[LF_TIFF_DIRECTORY_IFD0].count; ++i)
	{
		const lf_tiff_entry* en = &e->ifds[LF_TIFF_DIRECTORY_IFD0].entries[i];
		if (en->count != 1 || (en->type != 4 && en->type != 13))
		{
			continue;
		}

		if (en->tag == LF_TIFF_TAG_EXIF_IFD)
		{
			editor_read_ifd(e, &data, editor_u32(e, en->value), &e->ifds[LF_TIFF_DIRECTORY_EXIF]);
		}
		else if (en->tag == LF_TIFF_TAG_GPS_IFD)
		{
			editor_read_ifd(e, &data, editor_u32(e, en->value), &e->ifds[LF_TIFF_DIRECTORY_GPS]);
		}
	}

	for (i = 0; i < e->ifds[LF_TIFF_DIRECTORY_EXIF].count; ++i)
	{
		const lf_tiff_entry* en = &e->ifds[LF_TIFF_DIRECTORY_EXIF].entries[i];
		if (en->tag == LF_TIFF_TAG_INTEROP_IFD && en->count == 1 && (en->type == 4 || en->type == 13))
		{
			editor_read_ifd(e, &data, editor_u32(e, en->value), &e->ifds[LF_TIFF_DIRECTORY_INTEROPERABILITY]);
		}
	}

	return true;
}

dd_view_u8 lf_tiff_editor_empty_stream(dd_arena* arena)
{
	/* Little-endian, IFD0 at 8 holding one entry, since an empty directory is not valid TIFF: the orientation,
	   top-left. An edit replaces or adds to it. */
	static const uint8_t empty[26] = {'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0, 0x12, 0x01, 3,
	                                  0,   1,   0,  0, 0, 1, 0, 0, 0, 0, 0,    0,    0};
	dd_view_u8 none = {NULL, 0};
	dd_slice_u8 s = dd_arena_bytes(arena, sizeof empty);
	if (s.p == NULL)
	{
		return none;
	}
	memcpy(s.p, empty, sizeof empty);
	return lf_slice_u8_view(s);
}

bool lf_tiff_editor_has(const lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag)
{
	size_t i;
	for (i = 0; i < e->edit_count; ++i)
	{
		if (e->edits[i].directory == (uint32_t)d && e->edits[i].tag == tag)
		{
			return !e->edits[i].remove;
		}
	}

	for (i = 0; i < e->ifds[d].count; ++i)
	{
		if (e->ifds[d].entries[i].tag == tag)
		{
			return true;
		}
	}

	return false;
}

/* Whether a range holds a byte of the header or of a directory the editor read. A damaged entry can name either as
   where its value lies, and a value written there destroys what the file is read by, so such a value is never rewritten
   where it lies. */
static bool overlaps_structure(const lf_tiff_editor* e, uint64_t offset, uint64_t size)
{
	size_t d;

	if (offset < 8 && 0 < offset + size)
	{
		return true;
	}

	for (d = 0; d < LF_TIFF_DIRECTORY_COUNT; ++d)
	{
		const lf_tiff_ifd* ifd = &e->ifds[d];
		if (ifd->present && offset < ifd->offset + (2 + UINT64_C(12) * ifd->count + 4) && ifd->offset < offset + size)
		{
			return true;
		}
	}

	return false;
}

bool lf_tiff_editor_value_range(const lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag, lf_byte_range* out)
{
	size_t i;
	for (i = 0; i < e->ifds[d].count; ++i)
	{
		const lf_tiff_entry* en = &e->ifds[d].entries[i];
		uint64_t size;
		uint64_t offset;

		if (en->tag != tag)
		{
			continue;
		}

		size = editor_type_size(en->type) * en->count;
		if (size <= 4)
		{
			out->offset = en->at + 8;
			out->size = size;
			return true;
		}

		offset = editor_u32(e, en->value);
		if (offset > e->size || size > e->size - offset || overlaps_structure(e, offset, size))
		{
			return false;
		}
		out->offset = offset;
		out->size = size;
		return true;
	}

	return false;
}

void lf_tiff_editor_set(lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag, uint16_t type, uint32_t count,
                        dd_view_u8 value)
{
	edit_store(e, d, tag, false, type, count, editor_copy(e->arena, value));
}

void lf_tiff_editor_set_ascii(lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag, dd_string text)
{
	dd_slice_u8 bytes = dd_arena_bytes(e->arena, text.len + 1);
	if (bytes.p == NULL)
	{
		return;
	}
	if (text.len != 0)
	{
		memcpy(bytes.p, text.p, text.len);
	}
	bytes.p[text.len] = 0;
	edit_store(e, d, tag, false, LF_TIFF_TYPE_ASCII, (uint32_t)(text.len + 1), lf_slice_u8_view(bytes));
}

void lf_tiff_editor_set_short(lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag, uint16_t value)
{
	uint8_t encoded[2];
	put16_at(e->little_endian, encoded, value);
	lf_tiff_editor_set(e, d, tag, LF_TIFF_TYPE_SHORT, 1, lf_view_u8_make(encoded, 2));
}

void lf_tiff_editor_set_long(lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag, uint32_t value)
{
	uint8_t encoded[4];
	put32_at(e->little_endian, encoded, value);
	lf_tiff_editor_set(e, d, tag, LF_TIFF_TYPE_LONG, 1, lf_view_u8_make(encoded, 4));
}

void lf_tiff_editor_set_rationals(lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag, const lf_rational* values,
                                  size_t count)
{
	dd_slice_u8 bytes;
	size_t i;
	size_t size;

	if (!dd_mul_size(count, 8, &size))
	{
		return;
	}
	bytes = dd_arena_bytes(e->arena, size);
	if (bytes.p == NULL && size != 0)
	{
		return;
	}
	for (i = 0; i < count; ++i)
	{
		put32_at(e->little_endian, bytes.p + i * 8, values[i].numerator);
		put32_at(e->little_endian, bytes.p + i * 8 + 4, values[i].denominator);
	}
	edit_store(e, d, tag, false, LF_TIFF_TYPE_RATIONAL, (uint32_t)count, lf_slice_u8_view(bytes));
}

void lf_tiff_editor_remove(lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag)
{
	edit_store(e, d, tag, true, 0, 0, lf_view_u8_make(NULL, 0));
}

bool lf_tiff_editor_changed(const lf_tiff_editor* e)
{
	return e->edit_count != 0;
}

/* The TIFF tags that describe encoded samples or separate metadata blocks, not EXIF fields. */
static const uint16_t import_layout_tags[] = {254,
                                              255,
                                              256,
                                              257,
                                              258,
                                              259,
                                              262,
                                              263,
                                              264,
                                              265,
                                              266,
                                              273,
                                              277,
                                              278,
                                              279,
                                              280,
                                              281,
                                              282,
                                              283,
                                              284,
                                              286,
                                              287,
                                              288,
                                              289,
                                              290,
                                              291,
                                              292,
                                              293,
                                              296,
                                              297,
                                              300,
                                              301,
                                              318,
                                              319,
                                              320,
                                              321,
                                              322,
                                              323,
                                              324,
                                              325,
                                              330,
                                              332,
                                              333,
                                              334,
                                              336,
                                              337,
                                              338,
                                              339,
                                              340,
                                              341,
                                              342,
                                              347,
                                              512,
                                              513,
                                              514,
                                              515,
                                              517,
                                              518,
                                              519,
                                              520,
                                              521,
                                              530,
                                              531,
                                              532,
                                              LF_TIFF_TAG_XMP,
                                              LF_TIFF_TAG_IPTC,
                                              LF_TIFF_TAG_PHOTOSHOP,
                                              34675};

static bool import_is_layout_tag(uint16_t tag)
{
	size_t i;
	for (i = 0; i < sizeof import_layout_tags / sizeof import_layout_tags[0]; ++i)
	{
		if (import_layout_tags[i] == tag)
		{
			return true;
		}
	}
	return false;
}

bool lf_tiff_editor_import_metadata(lf_tiff_editor* e, lf_file* source, bool include_orientation)
{
	static const lf_tiff_directory order[4] = {LF_TIFF_DIRECTORY_IFD0, LF_TIFF_DIRECTORY_EXIF, LF_TIFF_DIRECTORY_GPS,
	                                           LF_TIFF_DIRECTORY_INTEROPERABILITY};
	lf_tiff_editor from;
	uint64_t total = 0;
	size_t k;

	if (!lf_tiff_editor_open(&from, source, e->arena))
	{
		e->refusal = "the TIFF metadata directory cannot be read";
		return false;
	}

	for (k = 0; k < 4; ++k)
	{
		const lf_tiff_directory d = order[k];
		size_t i;

		for (i = 0; i < from.ifds[d].count; ++i)
		{
			const lf_tiff_entry field = from.ifds[d].entries[i];
			lf_byte_range range;
			dd_slice_u8 value;
			uint32_t unit;

			if ((d == LF_TIFF_DIRECTORY_IFD0 &&
			     (import_is_layout_tag(field.tag) || (!include_orientation && field.tag == LF_TIFF_TAG_ORIENTATION))) ||
			    (d == LF_TIFF_DIRECTORY_IFD0 &&
			     (field.tag == LF_TIFF_TAG_EXIF_IFD || field.tag == LF_TIFF_TAG_GPS_IFD)) ||
			    (d == LF_TIFF_DIRECTORY_EXIF && field.tag == LF_TIFF_TAG_INTEROP_IFD))
			{
				continue;
			}

			/* A value outside its stream, or past the limits a metadata block has, refuses the import, with its
			   reason. */
			if (!lf_tiff_editor_value_range(&from, d, field.tag, &range) || range.size == 0)
			{
				e->refusal = "a TIFF metadata value is outside its stream";
				return false;
			}
			if (range.size > 65536 || range.size > 16u * 1024u * 1024u - total)
			{
				e->refusal = "TIFF metadata exceeds its value or block limit";
				return false;
			}
			total += range.size;

			value = dd_arena_bytes(e->arena, (size_t)range.size);
			if (value.p == NULL && range.size != 0)
			{
				return false;
			}
			lf_file_read(source, range.offset, value);
			if (!lf_file_ok(source))
			{
				return false;
			}

			if (from.little_endian != e->little_endian)
			{
				/* The unit a value's type is made of, reversed to the editor's byte order. */
				unit = field.type == 3 || field.type == 8 ? 2u
				       : field.type == 4 || field.type == 5 || field.type == 9 || field.type == 10 || field.type == 11
				           ? 4u
				       : field.type == 12 ? 8u
				                          : 1u;
				{
					size_t at;
					for (at = 0; unit > 1 && at + unit <= value.len; at += unit)
					{
						size_t a = at;
						size_t b = at + unit - 1;
						while (a < b)
						{
							const uint8_t t = value.p[a];
							value.p[a] = value.p[b];
							value.p[b] = t;
							++a;
							--b;
						}
					}
				}
			}

			edit_store(e, d, field.tag, false, field.type, field.count, lf_slice_u8_view(value));
		}
	}

	return true;
}

/* Replacements in the order the editor makes them, kept sorted by offset. A stable insertion keeps the order of those
   that share one. */
typedef struct lf_tiff_replacements
{
	lf_replacement* p;
	size_t len;
	size_t cap;
} lf_tiff_replacements;

static bool replacements_add(dd_arena* arena, lf_tiff_replacements* list, uint64_t offset, uint64_t length,
                             dd_view_u8 data, uint8_t step)
{
	lf_replacement r;
	size_t at;
	void* grown = list->p;
	lf_replacement* slot;

	r.offset = offset;
	r.length = length;
	r.data = data;
	r.step = step;

	slot = (lf_replacement*)lf_draft_push(arena, &grown, &list->len, &list->cap, sizeof(lf_replacement),
	                                      _Alignof(lf_replacement));
	list->p = (lf_replacement*)grown;
	if (slot == NULL)
	{
		return false;
	}

	at = list->len - 1;
	while (at > 0 && list->p[at - 1].offset > r.offset)
	{
		list->p[at] = list->p[at - 1];
		--at;
	}
	list->p[at] = r;
	return true;
}

/* The bytes of a fresh arena copy of value, with zeros after it up to size. */
static dd_view_u8 padded_copy(dd_arena* arena, dd_view_u8 value, uint64_t size)
{
	dd_view_u8 none = {NULL, 0};
	dd_slice_u8 copy;
	if (size > SIZE_MAX)
	{
		return none;
	}
	copy = dd_arena_bytes(arena, (size_t)size);
	if (copy.p == NULL && size != 0)
	{
		return none;
	}
	if (value.len != 0)
	{
		memcpy(copy.p, value.p, value.len);
	}
	return lf_slice_u8_view(copy);
}

/* The working copy of the editor's edits, sorted, with room for the entries the changes add. */
static bool copy_edits(const lf_tiff_editor* e, dd_arena* arena, lf_tiff_edit** items, size_t* count, size_t* cap)
{
	const size_t room = e->edit_count + 8;
	*items = (lf_tiff_edit*)dd_arena_array(arena, room, sizeof(lf_tiff_edit), _Alignof(lf_tiff_edit));
	if (*items == NULL)
	{
		return false;
	}
	if (e->edit_count != 0)
	{
		memcpy(*items, e->edits, e->edit_count * sizeof(lf_tiff_edit));
	}
	*count = e->edit_count;
	*cap = room;
	return true;
}

/* Whether [offset, offset + size) overlaps a range already claimed; claims it when it does not. */
typedef struct lf_tiff_claim
{
	uint64_t offset;
	uint64_t size;
} lf_tiff_claim;

typedef struct lf_tiff_claims
{
	lf_tiff_claim* p;
	size_t len;
	size_t cap;
} lf_tiff_claims;

static bool claim_range(dd_arena* arena, lf_tiff_claims* claimed, uint64_t offset, uint64_t size)
{
	size_t i;
	void* grown;
	lf_tiff_claim* slot;

	for (i = 0; i < claimed->len; ++i)
	{
		const lf_tiff_claim* c = &claimed->p[i];
		if (offset < c->offset + c->size && c->offset < offset + size)
		{
			return false;
		}
	}

	grown = claimed->p;
	slot = (lf_tiff_claim*)lf_draft_push(arena, &grown, &claimed->len, &claimed->cap, sizeof(lf_tiff_claim),
	                                     _Alignof(lf_tiff_claim));
	claimed->p = (lf_tiff_claim*)grown;
	if (slot == NULL)
	{
		return false;
	}
	slot->offset = offset;
	slot->size = size;
	return true;
}

/* A replacement list that could not be made because the arena refused: the arena is marked failed, as an allocation it
   refused is, so the planner that asked fails the update with its resource limit. */
static lf_replacement_list changes_failed(dd_arena* arena)
{
	lf_replacement_list none = {NULL, 0};
	arena->failed = true;
	return none;
}

/* A replacement list the editor refuses: the stream would pass what a 32-bit offset holds, or a directory would hold
   too many entries. */
static lf_replacement_list changes_refused(lf_tiff_editor* e, const char* reason)
{
	lf_replacement_list none = {NULL, 0};
	e->refusal = reason;
	return none;
}

/* Appends bytes to what the changes add to the end of the stream, word aligned as TIFF requires; returns where they
   go. */
static bool append_aligned(dd_arena* arena, lf_byte_list* appended, uint64_t stream_size, dd_view_u8 data, uint64_t* at)
{
	if ((stream_size + appended->len) & 1u)
	{
		const uint8_t pad = 0;
		if (!lf_byte_list_append(arena, appended, lf_view_u8_make(&pad, 1)))
		{
			return false;
		}
	}
	*at = stream_size + appended->len;
	return lf_byte_list_append(arena, appended, data);
}

/* The lists a directory's table is built from, each sorted by tag, which is the first member of every element. */
typedef struct lf_tiff_table_entry
{
	uint16_t tag;
	uint8_t bytes[12];
} lf_tiff_table_entry;

typedef struct lf_tiff_table_field
{
	uint16_t tag;
	uint8_t field[4];
} lf_tiff_table_field;

typedef struct lf_tiff_table_removed
{
	uint16_t tag;
} lf_tiff_table_removed;

/* The element of a list sorted by tag: the one there, or a new zeroed one with that tag put in its place. Null when the
   arena refuses. */
static uint8_t* sorted_put(dd_arena* arena, uint8_t** items, size_t* count, size_t* cap, size_t size, size_t align,
                           uint16_t tag)
{
	size_t at = *count;
	size_t i;
	void* grown;
	uint8_t* slot;

	for (i = 0; i < *count; ++i)
	{
		uint16_t key;
		memcpy(&key, *items + i * size, sizeof key);
		if (key == tag)
		{
			return *items + i * size;
		}
		if (key > tag)
		{
			at = i;
			break;
		}
	}

	grown = *items;
	slot = (uint8_t*)lf_draft_push(arena, &grown, count, cap, size, align);
	*items = (uint8_t*)grown;
	if (slot == NULL)
	{
		return NULL;
	}

	if (at < *count - 1)
	{
		memmove(*items + (at + 1) * size, *items + at * size, (*count - 1 - at) * size);
	}
	memset(*items + at * size, 0, size);
	memcpy(*items + at * size, &tag, sizeof tag);
	return *items + at * size;
}

static lf_tiff_table_field* field_put(dd_arena* arena, lf_tiff_table_field** items, size_t* count, size_t* cap,
                                      uint16_t tag)
{
	uint8_t* raw = (uint8_t*)*items;
	uint8_t* slot = sorted_put(arena, &raw, count, cap, sizeof(lf_tiff_table_field), _Alignof(lf_tiff_table_field),
	                           tag);
	*items = (lf_tiff_table_field*)raw;
	return (lf_tiff_table_field*)slot;
}

static lf_tiff_table_entry* table_put(dd_arena* arena, lf_tiff_table_entry** items, size_t* count, size_t* cap,
                                      uint16_t tag)
{
	uint8_t* raw = (uint8_t*)*items;
	uint8_t* slot = sorted_put(arena, &raw, count, cap, sizeof(lf_tiff_table_entry), _Alignof(lf_tiff_table_entry),
	                           tag);
	*items = (lf_tiff_table_entry*)raw;
	return (lf_tiff_table_entry*)slot;
}

static lf_tiff_table_removed* removed_put(dd_arena* arena, lf_tiff_table_removed** items, size_t* count, size_t* cap,
                                          uint16_t tag)
{
	uint8_t* raw = (uint8_t*)*items;
	uint8_t* slot = sorted_put(arena, &raw, count, cap, sizeof(lf_tiff_table_removed), _Alignof(lf_tiff_table_removed),
	                           tag);
	*items = (lf_tiff_table_removed*)raw;
	return (lf_tiff_table_removed*)slot;
}

static const lf_tiff_table_field* field_find(const lf_tiff_table_field* items, size_t count, uint16_t tag)
{
	size_t i;
	for (i = 0; i < count; ++i)
	{
		if (items[i].tag == tag)
		{
			return &items[i];
		}
	}
	return NULL;
}

static bool removed_has(const lf_tiff_table_removed* items, size_t count, uint16_t tag)
{
	size_t i;
	for (i = 0; i < count; ++i)
	{
		if (items[i].tag == tag)
		{
			return true;
		}
	}
	return false;
}

static bool ifd_has_tag(const lf_tiff_ifd* ifd, uint16_t tag)
{
	size_t i;
	for (i = 0; i < ifd->count; ++i)
	{
		if (ifd->entries[i].tag == tag)
		{
			return true;
		}
	}
	return false;
}

static const lf_tiff_edit* edit_find(const lf_tiff_edit* edits, size_t count, uint32_t directory, uint16_t tag)
{
	size_t i;
	for (i = 0; i < count; ++i)
	{
		if (edits[i].directory == directory && edits[i].tag == tag)
		{
			return &edits[i];
		}
	}
	return NULL;
}

/* The edit that points a parent directory at a directory the editor wrote: a LONG holding its offset. */
static void set_pointer_edit(dd_arena* arena, const lf_tiff_editor* e, lf_tiff_edit* slot, uint64_t offset)
{
	uint8_t pointer[4];
	put32_at(e->little_endian, pointer, (uint32_t)offset);
	slot->remove = false;
	slot->type = LF_TIFF_TYPE_LONG;
	slot->count = 1;
	slot->value = padded_copy(arena, lf_view_u8_make(pointer, 4), 4);
}

lf_replacement_list lf_tiff_editor_changes(lf_tiff_editor* e, uint64_t stream_size, dd_arena* arena)
{
	/* The directories in the order their edits are made: a sub-directory before the directory that points to it. */
	static const lf_tiff_directory order[4] = {LF_TIFF_DIRECTORY_GPS, LF_TIFF_DIRECTORY_INTEROPERABILITY,
	                                           LF_TIFF_DIRECTORY_EXIF, LF_TIFF_DIRECTORY_IFD0};
	lf_tiff_edit* edits = NULL;
	size_t edit_count = 0;
	size_t edit_cap = 0;
	lf_tiff_replacements out = {NULL, 0, 0};
	lf_byte_list appended = {NULL, 0, 0};
	lf_tiff_claims claimed = {NULL, 0, 0};
	bool moved_set[LF_TIFF_DIRECTORY_COUNT] = {false, false, false, false};
	uint64_t moved[LF_TIFF_DIRECTORY_COUNT] = {0, 0, 0, 0};
	size_t k;

	if (!copy_edits(e, arena, &edits, &edit_count, &edit_cap))
	{
		return changes_failed(arena);
	}

	for (k = 0; k < 4; ++k)
	{
		const lf_tiff_directory d = order[k];
		const lf_tiff_ifd* old = &e->ifds[d];
		lf_tiff_table_field* fields = NULL;
		size_t field_count = 0;
		size_t field_cap = 0;
		lf_tiff_table_removed* removed = NULL;
		size_t removed_count = 0;
		size_t removed_cap = 0;
		size_t i;

		/* A directory the editor wrote is pointed to by its parent: that pointer is an edit of the parent, made before
		   the parent's own. */
		if (d == LF_TIFF_DIRECTORY_EXIF && moved_set[LF_TIFF_DIRECTORY_INTEROPERABILITY])
		{
			lf_tiff_edit* slot = edit_slot(arena, &edits, &edit_count, &edit_cap, LF_TIFF_DIRECTORY_EXIF,
			                               LF_TIFF_TAG_INTEROP_IFD);
			if (slot == NULL)
			{
				return changes_failed(arena);
			}
			set_pointer_edit(arena, e, slot, moved[LF_TIFF_DIRECTORY_INTEROPERABILITY]);
		}
		if (d == LF_TIFF_DIRECTORY_IFD0)
		{
			const lf_tiff_directory subs[2] = {LF_TIFF_DIRECTORY_EXIF, LF_TIFF_DIRECTORY_GPS};
			const uint16_t tags[2] = {LF_TIFF_TAG_EXIF_IFD, LF_TIFF_TAG_GPS_IFD};
			size_t s;
			for (s = 0; s < 2; ++s)
			{
				lf_tiff_edit* slot;
				if (!moved_set[subs[s]])
				{
					continue;
				}
				slot = edit_slot(arena, &edits, &edit_count, &edit_cap, LF_TIFF_DIRECTORY_IFD0, tags[s]);
				if (slot == NULL)
				{
					return changes_failed(arena);
				}
				set_pointer_edit(arena, e, slot, moved[subs[s]]);
			}
		}

		/* The edits of this directory, by tag: a value to write where the old one lies or in the appended bytes, or a
		   removal. */
		for (i = 0; i < edit_count; ++i)
		{
			const lf_tiff_edit* ed = &edits[i];
			uint8_t field[4];

			if (ed->directory != (uint32_t)d)
			{
				continue;
			}

			if (ed->remove)
			{
				if (removed_put(arena, &removed, &removed_count, &removed_cap, ed->tag) == NULL)
				{
					return changes_failed(arena);
				}
				continue;
			}

			memset(field, 0, sizeof field);

			if (ed->value.len <= 4)
			{
				if (ed->value.len != 0)
				{
					memcpy(field, ed->value.p, ed->value.len);
				}
			}
			else
			{
				/* Where the old value lay out of line with room for the new one, it is written there: one the same
				   size, or shorter text, which the zeros after it end however many the old entry counts. A shorter
				   value of any other type is appended, since the old count would read the zeros as part of it. */
				bool placed = false;
				uint64_t at = 0;
				const bool zeros_end = ed->type == LF_TIFF_TYPE_ASCII || ed->type == LF_TIFF_TYPE_BYTE;
				size_t oi;

				for (oi = 0; oi < old->count; ++oi)
				{
					const lf_tiff_entry* oe = &old->entries[oi];
					uint64_t old_size;
					uint64_t old_offset;
					bool fits;

					if (oe->tag != ed->tag)
					{
						continue;
					}

					old_size = editor_type_size(oe->type) * oe->count;
					old_offset = editor_u32(e, oe->value);
					fits = old_size == ed->value.len || (zeros_end && old_size > ed->value.len);

					if (old_size > 4 && fits && old_offset <= stream_size && old_size <= stream_size - old_offset &&
					    !overlaps_structure(e, old_offset, old_size) &&
					    claim_range(arena, &claimed, old_offset, old_size))
					{
						const dd_view_u8 data = padded_copy(arena, ed->value, old_size);
						if (data.p == NULL)
						{
							return changes_failed(arena);
						}
						if (!replacements_add(arena, &out, old_offset, old_size, data, 0))
						{
							return changes_failed(arena);
						}
						placed = true;
						at = old_offset;
					}

					break;
				}

				if (!placed && !append_aligned(arena, &appended, stream_size, ed->value, &at))
				{
					return changes_failed(arena);
				}
				if (at > 0xFFFFFFFFu)
				{
					return changes_refused(e, "the TIFF stream would exceed 4 GB");
				}
				put32_at(e->little_endian, field, (uint32_t)at);
			}

			{
				lf_tiff_table_field* f = field_put(arena, &fields, &field_count, &field_cap, ed->tag);
				if (f == NULL)
				{
					return changes_failed(arena);
				}
				memcpy(f->field, field, sizeof field);
			}
		}

		if (field_count == 0 && removed_count == 0)
		{
			continue;
		}

		/* The same tags as before: each changed entry is rewritten where it lies. */
		{
			bool same_tags = old->present;
			size_t r;

			if (same_tags)
			{
				for (r = 0; r < removed_count; ++r)
				{
					if (ifd_has_tag(old, removed[r].tag))
					{
						same_tags = false;
					}
				}
				for (r = 0; r < field_count; ++r)
				{
					if (!ifd_has_tag(old, fields[r].tag))
					{
						same_tags = false;
					}
				}
			}

			if (same_tags)
			{
				for (i = 0; i < old->count; ++i)
				{
					const lf_tiff_entry* oe = &old->entries[i];
					const lf_tiff_table_field* f = field_find(fields, field_count, oe->tag);
					const lf_tiff_edit* ed;
					uint8_t rewritten[12];
					uint8_t original[12];

					if (f == NULL)
					{
						continue;
					}
					ed = edit_find(edits, edit_count, (uint32_t)d, oe->tag);
					if (ed == NULL)
					{
						continue;
					}

					encode_entry(e->little_endian, oe->tag, ed->type, ed->count, f->field, rewritten);
					encode_entry(e->little_endian, oe->tag, oe->type, oe->count, oe->value, original);
					if (memcmp(rewritten, original, sizeof rewritten) != 0)
					{
						const dd_slice_u8 copy = dd_arena_bytes(arena, sizeof rewritten);
						if (copy.p == NULL)
						{
							return changes_failed(arena);
						}
						memcpy(copy.p, rewritten, sizeof rewritten);
						if (!replacements_add(arena, &out, oe->at, sizeof rewritten, lf_slice_u8_view(copy), 1))
						{
							return changes_failed(arena);
						}
					}
				}

				continue;
			}
		}

		/* Otherwise a new directory, sorted by tag, is appended and its parent repointed. Entries that did not change
		   keep their values where they are. */
		{
			lf_tiff_table_entry* table = NULL;
			size_t table_count = 0;
			size_t table_cap = 0;
			size_t oi;
			size_t fi;

			for (oi = 0; oi < old->count; ++oi)
			{
				const lf_tiff_entry* oe = &old->entries[oi];
				lf_tiff_table_entry* t;
				if (removed_has(removed, removed_count, oe->tag) || field_find(fields, field_count, oe->tag) != NULL)
				{
					continue;
				}
				t = table_put(arena, &table, &table_count, &table_cap, oe->tag);
				if (t == NULL)
				{
					return changes_failed(arena);
				}
				encode_entry(e->little_endian, oe->tag, oe->type, oe->count, oe->value, t->bytes);
			}

			for (fi = 0; fi < field_count; ++fi)
			{
				const lf_tiff_edit* ed = edit_find(edits, edit_count, (uint32_t)d, fields[fi].tag);
				lf_tiff_table_entry* t;
				if (ed == NULL)
				{
					continue;
				}
				t = table_put(arena, &table, &table_count, &table_cap, fields[fi].tag);
				if (t == NULL)
				{
					return changes_failed(arena);
				}
				encode_entry(e->little_endian, fields[fi].tag, ed->type, ed->count, fields[fi].field, t->bytes);
			}

			if (table_count == 0 && d != LF_TIFF_DIRECTORY_IFD0)
			{
				/* A sub-directory left with nothing is dropped, with its pointer. */
				const lf_tiff_directory parent = d == LF_TIFF_DIRECTORY_INTEROPERABILITY ? LF_TIFF_DIRECTORY_EXIF
				                                                                         : LF_TIFF_DIRECTORY_IFD0;
				const uint16_t tag = d == LF_TIFF_DIRECTORY_INTEROPERABILITY ? LF_TIFF_TAG_INTEROP_IFD
				                     : d == LF_TIFF_DIRECTORY_EXIF           ? LF_TIFF_TAG_EXIF_IFD
				                                                             : LF_TIFF_TAG_GPS_IFD;
				lf_tiff_edit* slot = edit_slot(arena, &edits, &edit_count, &edit_cap, (uint32_t)parent, tag);
				if (slot == NULL)
				{
					return changes_failed(arena);
				}
				slot->remove = true;
				slot->type = 0;
				slot->count = 0;
				slot->value = lf_view_u8_make(NULL, 0);
				continue;
			}

			if (table_count > 0xFFFF)
			{
				return changes_refused(e, "a TIFF directory would hold too many entries");
			}

			{
				const size_t total = 2 + 12 * table_count + 4;
				const dd_slice_u8 bytes = dd_arena_bytes(arena, total);
				uint64_t offset;
				size_t t;

				if (bytes.p == NULL)
				{
					return changes_failed(arena);
				}

				put16_at(e->little_endian, bytes.p, (uint16_t)table_count);
				for (t = 0; t < table_count; ++t)
				{
					memcpy(bytes.p + 2 + 12 * t, table[t].bytes, 12);
				}
				put32_at(e->little_endian, bytes.p + 2 + 12 * table_count, old->present ? old->next : 0);

				if (!append_aligned(arena, &appended, stream_size, lf_slice_u8_view(bytes), &offset))
				{
					return changes_failed(arena);
				}
				if (offset > 0xFFFFFFFFu)
				{
					return changes_refused(e, "the TIFF stream would exceed 4 GB");
				}

				moved_set[d] = true;
				moved[d] = offset;

				if (d == LF_TIFF_DIRECTORY_IFD0)
				{
					/* The header's pointer to IFD0, written where it lies. */
					const dd_slice_u8 header = dd_arena_bytes(arena, 4);
					if (header.p == NULL)
					{
						return changes_failed(arena);
					}
					put32_at(e->little_endian, header.p, (uint32_t)offset);
					if (!replacements_add(arena, &out, 4, 4, lf_slice_u8_view(header), 1))
					{
						return changes_failed(arena);
					}
				}
			}
		}
	}

	if (appended.len != 0 &&
	    !replacements_add(arena, &out, stream_size, 0, lf_view_u8_make(appended.p, appended.len), 0))
	{
		return changes_failed(arena);
	}

	{
		lf_replacement_list list;
		list.p = out.p;
		list.len = out.len;
		return list;
	}
}

dd_view_u8 lf_apply_changes(dd_view_u8 block, lf_replacement_list changes, dd_arena* arena)
{
	dd_view_u8 none = {NULL, 0};
	lf_byte_list result = {NULL, 0, 0};
	uint64_t in = 0;
	size_t i;

	for (i = 0; i < changes.len; ++i)
	{
		const lf_replacement* c = &changes.p[i];
		const uint64_t end = c->offset < block.len ? c->offset : block.len;

		if (end > in && !lf_byte_list_append(arena, &result, lf_view_u8_sub(block, (size_t)in, (size_t)(end - in))))
		{
			return none;
		}
		if (!lf_byte_list_append(arena, &result, c->data))
		{
			return none;
		}
		in = c->offset + c->length;
	}

	if (in < block.len && !lf_byte_list_append(arena, &result, lf_view_u8_from(block, (size_t)in)))
	{
		return none;
	}
	return lf_view_u8_make(result.p, result.len);
}
