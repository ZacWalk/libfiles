// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing EXIF. make_exif lays out a fresh block as libexif lays one out, so that the block an application
// wrote through libexif comes out byte for byte the same. set_exif_numbers overwrites the numbers a turned picture
// changes where they stand, finding each directory as libexif's loader does.

#include "libfiles/exif.h"
#include "result_internal.h"
#include "tiff_internal.h"
#include "write_internal.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* libexif writes no entry whose count passes this; it stops halfway through the entry instead. */
enum
{
	LF_EXIF_MAX_ENTRY_COUNT = 65536u
};

enum
{
	LF_EXIF_TYPE_SLONG = 9
};

/* One entry of a block being written: its value already in little-endian order, as the writer always writes. */
typedef struct lf_new_entry
{
	uint16_t tag;
	uint16_t type;
	uint32_t count;
	dd_view_u8 value;
} lf_new_entry;

typedef struct lf_new_directory
{
	lf_new_entry* p;
	size_t len;
	size_t cap;
} lf_new_directory;

static void put16_le(uint8_t* p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put32_le(uint8_t* p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

/* Zeros appended to a byte list. */
static bool append_zeros(dd_arena* arena, lf_byte_list* list, size_t n)
{
	static const uint8_t zeros[64] = {0};
	while (n != 0)
	{
		const size_t take = n < sizeof zeros ? n : sizeof zeros;
		if (!lf_byte_list_append(arena, list, lf_view_u8_make(zeros, take)))
		{
			return false;
		}
		n -= take;
	}
	return true;
}

/* A copy of len bytes in arena, empty when there are none. */
static dd_view_u8 value_copy(dd_arena* arena, const uint8_t* p, size_t len)
{
	dd_view_u8 none = {NULL, 0};
	dd_slice_u8 s;
	if (len == 0)
	{
		return none;
	}
	s = dd_arena_bytes(arena, len);
	if (s.p == NULL)
	{
		return none;
	}
	memcpy(s.p, p, len);
	return lf_slice_u8_view(s);
}

static lf_new_entry new_short(dd_arena* arena, uint16_t tag, uint16_t value)
{
	const uint8_t b[2] = {(uint8_t)value, (uint8_t)(value >> 8)};
	lf_new_entry e;
	e.tag = tag;
	e.type = LF_TIFF_TYPE_SHORT;
	e.count = 1;
	e.value = value_copy(arena, b, sizeof b);
	return e;
}

static lf_new_entry new_long(dd_arena* arena, uint16_t tag, uint32_t value)
{
	uint8_t b[4];
	lf_new_entry e;
	put32_le(b, value);
	e.tag = tag;
	e.type = LF_TIFF_TYPE_LONG;
	e.count = 1;
	e.value = value_copy(arena, b, sizeof b);
	return e;
}

static lf_new_entry new_rational(dd_arena* arena, uint16_t tag, uint32_t numerator, uint32_t denominator)
{
	uint8_t b[8];
	lf_new_entry e;
	put32_le(b, numerator);
	put32_le(b + 4, denominator);
	e.tag = tag;
	e.type = LF_TIFF_TYPE_RATIONAL;
	e.count = 1;
	e.value = value_copy(arena, b, sizeof b);
	return e;
}

static lf_new_entry new_undefined(dd_arena* arena, uint16_t tag, const uint8_t* bytes, size_t len)
{
	lf_new_entry e;
	e.tag = tag;
	e.type = LF_TIFF_TYPE_UNDEFINED;
	e.count = (uint32_t)len;
	e.value = value_copy(arena, bytes, len);
	return e;
}

static bool directory_push(dd_arena* arena, lf_new_directory* d, lf_new_entry e)
{
	void* grown = d->p;
	lf_new_entry* slot = (lf_new_entry*)lf_draft_push(arena, &grown, &d->len, &d->cap, sizeof(lf_new_entry),
	                                                  _Alignof(lf_new_entry));
	d->p = (lf_new_entry*)grown;
	if (slot == NULL)
	{
		return false;
	}
	*slot = e;
	return true;
}

/* A text as an ASCII entry with its NUL; an empty one, or one that would pass the count, is not written. */
static void add_ascii(dd_arena* arena, lf_new_directory* d, uint16_t tag, dd_string text)
{
	dd_slice_u8 s;
	lf_new_entry e;

	if (text.len == 0 || text.len + 1 > LF_EXIF_MAX_ENTRY_COUNT)
	{
		return;
	}

	s = dd_arena_bytes(arena, text.len + 1);
	if (s.p == NULL)
	{
		return;
	}
	memcpy(s.p, text.p, text.len);
	s.p[text.len] = 0;

	e.tag = tag;
	e.type = LF_TIFF_TYPE_ASCII;
	e.count = (uint32_t)(text.len + 1);
	e.value = lf_slice_u8_view(s);
	directory_push(arena, d, e);
}

static uint32_t gcd_u32(uint32_t a, uint32_t b)
{
	while (b != 0)
	{
		const uint32_t t = b;
		b = a % b;
		a = t;
	}
	return a;
}

/* A real as a rational: scaled by a fixed denominator and reduced, not searched for the closest fraction. */
static void add_real(dd_arena* arena, lf_new_directory* d, uint16_t tag, double value)
{
	const uint32_t scale = 10000u;
	uint32_t numerator;
	uint32_t denominator = scale;
	uint32_t divisor;

	if (value <= 0.0 || value > (double)UINT32_MAX / scale)
	{
		return;
	}

	numerator = (uint32_t)llround(value * scale);
	divisor = gcd_u32(numerator, denominator);

	if (divisor > 1)
	{
		numerator /= divisor;
		denominator /= divisor;
	}

	directory_push(arena, d, new_rational(arena, tag, numerator, denominator));
}

/* A sub-second exposure is conventionally recorded as 1/n. */
static void add_exposure_time(dd_arena* arena, lf_new_directory* d, double seconds)
{
	if (seconds <= 0.0)
	{
		return;
	}

	if (seconds < 1.0)
	{
		const int64_t denominator = (int64_t)llround(1.0 / seconds);

		if (denominator > 0 && denominator <= (int64_t)UINT32_MAX)
		{
			directory_push(arena, d, new_rational(arena, LF_TIFF_TAG_EXPOSURE_TIME, 1u, (uint32_t)denominator));
			return;
		}
	}

	add_real(arena, d, LF_TIFF_TAG_EXPOSURE_TIME, seconds);
}

/* Writes a directory where out ends, as libexif's exif_data_save_data_content does: the count, the entries, and the
   next-directory link, which is always 0 here; each value longer than four bytes after them in the order the entries
   were made, padded to an even length; then the Exif directory, where its pointer is; and last the entries sorted by
   tag. */
static bool write_directory(dd_arena* arena, lf_byte_list* out, const lf_new_entry* entries, size_t entry_count,
                            const lf_new_entry* exif, size_t exif_count)
{
	const size_t pointers = exif != NULL && exif_count != 0 ? 1 : 0;
	const size_t count = entry_count + pointers;
	const size_t start = out->len;
	size_t at;
	size_t i;

	if (!append_zeros(arena, out, 2 + count * 12 + 4))
	{
		return false;
	}
	put16_le(out->p + start, (uint16_t)count);

	at = start + 2;
	for (i = 0; i < entry_count; ++i)
	{
		const lf_new_entry* e = &entries[i];

		put16_le(out->p + at, e->tag);
		put16_le(out->p + at + 2, e->type);
		put32_le(out->p + at + 4, e->count);

		if (e->value.len > 4)
		{
			put32_le(out->p + at + 8, (uint32_t)out->len);
			if (!lf_byte_list_append(arena, out, e->value))
			{
				return false;
			}
			if ((e->value.len & 1u) != 0 && !append_zeros(arena, out, 1))
			{
				return false;
			}
		}
		else if (e->value.len != 0)
		{
			memcpy(out->p + at + 8, e->value.p, e->value.len);
		}

		at += 12;
	}

	if (pointers != 0)
	{
		put16_le(out->p + at, LF_TIFF_TAG_EXIF_IFD);
		put16_le(out->p + at + 2, LF_TIFF_TYPE_LONG);
		put32_le(out->p + at + 4, 1);
		put32_le(out->p + at + 8, (uint32_t)out->len);
		if (!write_directory(arena, out, exif, exif_count, NULL, 0))
		{
			return false;
		}
		at += 12;
	}

	{
		/* Insertion sort of the twelve-byte entries by tag; the tags of one directory are distinct, so the order is the
		   one libexif gives. */
		uint8_t* base = out->p + start + 2;
		size_t k;
		for (k = 1; k < count; ++k)
		{
			uint8_t tmp[12];
			size_t j = k;
			const uint16_t tag = (uint16_t)(base[12 * k] | base[12 * k + 1] << 8);
			memcpy(tmp, base + 12 * k, sizeof tmp);
			while (j > 0 && (uint16_t)(base[12 * (j - 1)] | base[12 * (j - 1) + 1] << 8) > tag)
			{
				memcpy(base + 12 * j, base + 12 * (j - 1), sizeof tmp);
				--j;
			}
			memcpy(base + 12 * j, tmp, sizeof tmp);
		}
	}

	put32_le(out->p + at, 0);
	return true;
}

dd_status lf_make_exif(const lf_exif_fields* fields, dd_arena* scratch, dd_slice_u8 out, size_t* size, dd_error* error)
{
	dd_arena_mark mark;
	dd_arena* arena = scratch;
	lf_new_directory ifd0 = {NULL, 0, 0};
	lf_new_directory exif = {NULL, 0, 0};
	lf_byte_list bytes = {NULL, 0, 0};
	const uint8_t header[8] = {'I', 'I', 42, 0, 8, 0, 0, 0};

	if (fields == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the fields are required");
	}
	if (scratch == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "scratch is required");
	}
	mark = dd_arena_save(arena);

	/* The fixed entries libexif makes mandatory for a compressed image, then the fields, in the order the writer made
	   them. */
	directory_push(arena, &ifd0, new_rational(arena, 0x011a, 72, 1)); /* XResolution */
	directory_push(arena, &ifd0, new_rational(arena, 0x011b, 72, 1)); /* YResolution */
	directory_push(arena, &ifd0, new_short(arena, 0x0128, 2));        /* ResolutionUnit: inches */
	directory_push(arena, &ifd0, new_short(arena, 0x0213, 1));        /* YCbCrPositioning: centred */

	{
		static const uint8_t version[4] = {'0', '2', '1', '0'};
		static const uint8_t flashpix[4] = {'0', '1', '0', '0'};
		static const uint8_t components[4] = {0x01, 0x02, 0x03, 0x00};
		directory_push(arena, &exif, new_undefined(arena, 0x9000, version, sizeof version)); /* ExifVersion */
		directory_push(arena, &exif,
		               new_undefined(arena, 0x9101, components, sizeof components)); /* ComponentsConfiguration */
		directory_push(arena, &exif, new_undefined(arena, 0xa000, flashpix, sizeof flashpix)); /* FlashpixVersion */
	}
	directory_push(arena, &exif, new_short(arena, 0xa001, 0xffff)); /* ColorSpace: uncalibrated */
	directory_push(arena, &exif, new_long(arena, 0xa002, 0));       /* PixelXDimension */
	directory_push(arena, &exif, new_long(arena, 0xa003, 0));       /* PixelYDimension */

	/* The order these are pushed in decides where each long value lies. */
	if (fields->has_orientation)
	{
		directory_push(arena, &ifd0, new_short(arena, LF_TIFF_TAG_ORIENTATION, fields->orientation));
	}
	if (fields->has_f_number)
	{
		add_real(arena, &exif, 0x829d, fields->f_number);
	}
	if (fields->has_exposure_time)
	{
		add_exposure_time(arena, &exif, fields->exposure_time);
	}
	if (fields->has_iso_speed)
	{
		directory_push(arena, &exif, new_short(arena, 0x8827, fields->iso_speed));
	}
	if (fields->has_focal_length)
	{
		add_real(arena, &exif, 0x920a, fields->focal_length);
	}
	if (fields->has_focal_length_35mm)
	{
		directory_push(arena, &exif, new_short(arena, 0xa405, fields->focal_length_35mm));
	}
	add_ascii(arena, &ifd0, 0x010f, fields->camera_make);
	add_ascii(arena, &ifd0, 0x0110, fields->camera_model);
	add_ascii(arena, &ifd0, 0x013b, fields->artist);
	add_ascii(arena, &exif, 0xa434, fields->lens);
	add_ascii(arena, &ifd0, 0x8298, fields->copyright);
	add_ascii(arena, &ifd0, 0x010e, fields->description);

	if (fields->comment.len != 0 && fields->comment.len + 8 <= LF_EXIF_MAX_ENTRY_COUNT)
	{
		/* UserComment, behind its eight-byte ASCII mark. */
		const dd_slice_u8 value = dd_arena_bytes(arena, fields->comment.len + 8);
		if (value.p != NULL)
		{
			memcpy(value.p, "ASCII\0\0\0", 8);
			memcpy(value.p + 8, fields->comment.p, fields->comment.len);
			directory_push(arena, &exif, new_undefined(arena, 0x9286, value.p, value.len));
		}
	}

	add_ascii(arena, &exif, 0x9003, fields->original);
	add_ascii(arena, &ifd0, 0x0132, fields->modified);
	add_ascii(arena, &exif, 0x9004, fields->digitized);

	if (!lf_byte_list_append(arena, &bytes, lf_view_u8_make(header, sizeof header)) ||
	    !write_directory(arena, &bytes, ifd0.p, ifd0.len, exif.p, exif.len) || arena->failed)
	{
		const dd_status refused = lf_arena_status(arena);
		dd_arena_restore(scratch, mark);
		return lf_fail(error, refused, "the EXIF block would not fit in scratch");
	}

	if (size != NULL)
	{
		*size = bytes.len;
	}
	if (out.len < bytes.len)
	{
		dd_arena_restore(scratch, mark);
		return lf_fail(error, DD_TOO_SMALL, "the buffer is smaller than the EXIF block");
	}
	lf_slice_u8_copy(out, lf_view_u8_make(bytes.p, bytes.len));
	dd_arena_restore(scratch, mark);
	return DD_OK;
}

/* Where each directory of a block is, 0 for none, indexed by lf_exif_directory. */
typedef struct lf_exif_found
{
	uint32_t offsets[5];
} lf_exif_found;

typedef struct lf_exif_locate
{
	lf_tiff_bytes* data;
	lf_exif_found* found;
	uint32_t depth;
} lf_exif_locate;

static void locate_directories(lf_tiff_bytes* data, uint32_t offset, lf_exif_found* found, uint32_t depth);

/* libexif loads a sub-directory from the first pointer to it it meets, reading IFD0's entries in order and each
   directory as it is pointed to. */
static void locate_visit(void* ctx, const lf_tiff_dir_entry* e)
{
	lf_exif_locate* c = (lf_exif_locate*)ctx;
	lf_exif_directory role;
	uint32_t target;
	size_t k;

	switch (e->tag)
	{
	case LF_TIFF_TAG_EXIF_IFD: role = LF_EXIF_DIRECTORY_EXIF; break;
	case LF_TIFF_TAG_GPS_IFD: role = LF_EXIF_DIRECTORY_GPS; break;
	case LF_TIFF_TAG_INTEROP_IFD: role = LF_EXIF_DIRECTORY_INTEROPERABILITY; break;
	default: return;
	}

	target = lf_tiff_entry_field_u32(e);
	if (c->found->offsets[role] != 0 || target == 0 || lf_tiff_overflows(c->data, target, 2))
	{
		return;
	}

	for (k = 0; k < 5; ++k)
	{
		if (c->found->offsets[k] == target)
		{
			return;
		}
	}

	c->found->offsets[role] = target;
	locate_directories(c->data, target, c->found, c->depth + 1);
}

static void locate_directories(lf_tiff_bytes* data, uint32_t offset, lf_exif_found* found, uint32_t depth)
{
	lf_exif_locate c;
	if (depth > 4)
	{
		return;
	}
	c.data = data;
	c.found = found;
	c.depth = depth;
	lf_tiff_for_each_entry(data, offset, LF_TIFF_KIND_EXIF, locate_visit, &c);
}

typedef struct lf_exif_patch
{
	uint32_t at;
	uint32_t size;
	uint32_t value;
} lf_exif_patch;

/* The most entries one call overwrites: every one is found before any is written, as a reader sees the block the call
   was given. */
enum
{
	LF_EXIF_PATCHES_MAX = 256
};

typedef struct lf_exif_patch_list
{
	lf_exif_patch p[LF_EXIF_PATCHES_MAX];
	size_t len;
} lf_exif_patch_list;

typedef struct lf_exif_patch_context
{
	const lf_exif_number* number;
	lf_exif_patch_list* patches;
} lf_exif_patch_context;

static void patch_visit(void* ctx, const lf_tiff_dir_entry* e)
{
	lf_exif_patch_context* c = (lf_exif_patch_context*)ctx;
	lf_exif_patch p;

	if (e->tag != c->number->tag || c->patches->len == LF_EXIF_PATCHES_MAX)
	{
		return;
	}

	if (e->type == LF_TIFF_TYPE_SHORT)
	{
		p.at = lf_tiff_entry_value_offset(e);
		p.size = 2;
	}
	else if (e->type == LF_TIFF_TYPE_LONG || e->type == LF_EXIF_TYPE_SLONG)
	{
		p.at = lf_tiff_entry_value_offset(e);
		p.size = 4;
	}
	else
	{
		return;
	}

	p.value = c->number->value;
	c->patches->p[c->patches->len++] = p;
}

size_t lf_set_exif_numbers(dd_slice_u8 tiff, lf_exif_number_list numbers)
{
	lf_file file;
	lf_tiff_bytes data;
	bool little_endian;
	uint32_t ifd0;
	lf_exif_found found;
	lf_exif_patch_list patches;
	size_t i;
	size_t k;

	if (tiff.len < 8)
	{
		return 0;
	}

	little_endian = tiff.p[0] == 0x49 && tiff.p[1] == 0x49;
	if (!little_endian && !(tiff.p[0] == 0x4d && tiff.p[1] == 0x4d))
	{
		return 0;
	}

	lf_file_init_memory(&file, lf_slice_u8_view(tiff));
	data.file = &file;
	data.little_endian = little_endian;

	if (!lf_tiff_first_directory(&data, &ifd0) || lf_tiff_overflows(&data, ifd0, 2))
	{
		return 0;
	}

	memset(&found, 0, sizeof found);
	found.offsets[LF_EXIF_DIRECTORY_PRIMARY] = ifd0;
	locate_directories(&data, ifd0, &found, 0);
	found.offsets[LF_EXIF_DIRECTORY_THUMBNAIL] = lf_tiff_next_directory(&data, ifd0);

	/* Every number is found before any is written, as a reader sees the block the call was given. */
	patches.len = 0;
	for (i = 0; i < numbers.len; ++i)
	{
		const lf_exif_number* n = &numbers.p[i];
		lf_exif_patch_context context;
		uint32_t offset;

		if ((size_t)n->directory >= 5)
		{
			continue;
		}
		offset = found.offsets[n->directory];
		if (offset == 0)
		{
			continue;
		}

		context.number = n;
		context.patches = &patches;
		lf_tiff_for_each_entry(&data, offset, LF_TIFF_KIND_EXIF, patch_visit, &context);
	}

	for (i = 0; i < patches.len; ++i)
	{
		const lf_exif_patch* p = &patches.p[i];
		for (k = 0; k < p->size; ++k)
		{
			const uint32_t shift = 8u * (uint32_t)(little_endian ? k : p->size - 1 - k);
			tiff.p[p->at + k] = (uint8_t)(p->value >> shift);
		}
	}

	return patches.len;
}

bool lf_unlink_exif_thumbnail(dd_slice_u8 tiff)
{
	lf_file file;
	lf_tiff_bytes data;
	bool little_endian;
	uint32_t ifd0;
	uint64_t link;

	if (tiff.len < 8)
	{
		return false;
	}

	little_endian = tiff.p[0] == 0x49 && tiff.p[1] == 0x49;
	if (!little_endian && !(tiff.p[0] == 0x4d && tiff.p[1] == 0x4d))
	{
		return false;
	}

	lf_file_init_memory(&file, lf_slice_u8_view(tiff));
	data.file = &file;
	data.little_endian = little_endian;

	/* IFD0 follows the header, and its link follows its entries. */
	if (!lf_tiff_first_directory(&data, &ifd0) || ifd0 < 8 || lf_tiff_overflows(&data, ifd0, 2))
	{
		return false;
	}

	link = (uint64_t)ifd0 + 2 + UINT64_C(12) * lf_tiff_u16(&data, ifd0);
	if (link > tiff.len || tiff.len - link < 4)
	{
		return false;
	}

	memset(tiff.p + (size_t)link, 0, 4);
	return true;
}
