// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Reading an ICC colour profile, for a person and for pixels. The listing reads the header and tag directory
// with every bound checked, and describes the tags a person asks about - the name, the colorants, the tone curves, the
// white point. The mapping takes the pixels an RGB profile of colorants and tone curves, or a grey one of a tone curve,
// describes into sRGB, and carries an edit made to that sRGB rendition back into them.

#include "libfiles/icc.h"

#include "draft_internal.h"
#include "hdr_internal.h"
#include "pixels_internal.h"
#include "result_internal.h"
#include "scan_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const uint32_t type_xyz = 0x58595A20u;           /* 'XYZ ' */
static const uint32_t type_para = 0x70617261u;          /* 'para' */
static const uint32_t type_desc = 0x64657363u;          /* 'desc', textDescriptionType */
static const uint32_t type_mluc = 0x6D6C7563u;          /* 'mluc', multiLocalizedUnicodeType */
static const uint32_t type_text = 0x74657874u;          /* 'text' */
static const uint32_t type_curv = 0x63757276u;          /* 'curv' */
static const uint32_t tag_desc = 0x64657363u;           /* 'desc' */
static const uint32_t tag_cprt = 0x63707274u;           /* 'cprt' */
static const uint32_t tag_dmnd = 0x646D6E64u;           /* 'dmnd' */
static const uint32_t tag_dmdd = 0x646D6464u;           /* 'dmdd' */
static const uint32_t tag_wtpt = 0x77747074u;           /* 'wtpt' */
static const uint32_t tag_red_colorant = 0x7258595Au;   /* 'rXYZ' */
static const uint32_t tag_green_colorant = 0x6758595Au; /* 'gXYZ' */
static const uint32_t tag_blue_colorant = 0x6258595Au;  /* 'bXYZ' */
static const uint32_t tag_red_curve = 0x72545243u;      /* 'rTRC' */
static const uint32_t tag_green_curve = 0x67545243u;    /* 'gTRC' */
static const uint32_t tag_blue_curve = 0x62545243u;     /* 'bTRC' */
static const uint32_t tag_grey_curve = 0x6B545243u;     /* 'kTRC' */
static const uint32_t space_rgb = 0x52474220u;          /* 'RGB ' */
static const uint32_t space_grey = 0x47524159u;         /* 'GRAY' */
static const uint32_t connection_xyz = 0x58595A20u;     /* 'XYZ ' */

enum
{
	/* The number of tags a profile may declare: more is not a profile this reader will list. */
	ICC_MAX_TAGS = 1000,
	/* A tag's payload larger than this is listed as too large to read. */
	ICC_MAX_TAG_BYTES = 1024 * 1024,
	/* The sRGB curve's encoded table: one entry for each step of the square root of linear light, near black finest. */
	ICC_ENCODE_SIZE = 4096,
	/* The 8-bit mapping's linear light, in units of 1/16384 of white. */
	ICC_BYTE_WHITE = 1 << 14
};

typedef struct date_time
{
	uint16_t year;
	uint16_t month;
	uint16_t day;
	uint16_t hour;
	uint16_t minute;
	uint16_t second;
} date_time;

typedef struct xyz
{
	double x;
	double y;
	double z;
} xyz;

/* One tag of the directory. Its payload is the view of the profile's own bytes after the type, so a region several tags
   name is one view of those bytes. */
typedef struct icc_tag
{
	uint32_t sig;
	uint32_t type;
	dd_view_u8 payload;
} icc_tag;

/* A tag that could not be read, and why. */
typedef struct icc_unread
{
	uint32_t sig;
	dd_string reason;
} icc_unread;

typedef struct icc_profile
{
	uint32_t size;
	uint32_t cmm;
	uint32_t version;
	uint32_t device_class;
	uint32_t colour_space;
	uint32_t connection_space;
	date_time created;
	uint32_t signature;
	uint32_t platform;
	uint32_t flags;
	uint32_t manufacturer;
	uint32_t model;
	uint64_t attributes;
	uint32_t intent;
	xyz illuminant;
	uint32_t creator;

	/* The tags by signature, ascending. A signature named twice keeps its last entry. */
	icc_tag* tags;
	size_t tag_count;
	size_t tag_cap;
	/* The tags that could not be read, in directory order. */
	icc_unread* unread;
	size_t unread_count;
	size_t unread_cap;
	uint32_t declared_tags;
} icc_profile;

/* A tone curve: a table over 0 to 1 when function is -1, else one of para's functions, a gamma being function 0. */
typedef struct icc_curve
{
	int32_t function;
	double p[7]; /* g, a, b, c, d, e and f */
	const double* table;
	size_t table_count;
} icc_curve;

/* What a profile's pixels are in sRGB's terms: a tone curve for each channel, one for all three of a grey's, and the
   matrix, row major, that takes their linear light into sRGB's. */
typedef struct icc_transform
{
	icc_curve curves[3];
	double to_srgb[9];
	bool grey;
} icc_transform;

typedef struct icc_summary
{
	dd_string name;
	dd_string device_model;
	dd_string device_manufacturer;
	dd_string copyright;
	dd_string colour_space;
	dd_string primaries;
	dd_string tone_response;
	dd_string white_point;
	dd_string rendering_intent;
} icc_summary;

typedef struct load_region
{
	uint32_t offset;
	uint32_t size;
	dd_view_u8 payload;
} load_region;

/* The colorants of sRGB as the IEC 61966-2.1 profile states them, adapted to the D50 connection space: the columns are
   red, green and blue, the rows X, Y and Z. Every RGB profile's colorants are adapted alike, so a profile's white lands
   on sRGB's. */
static const double srgb_colorants[9] = {0.436066, 0.385147, 0.143066, 0.222488, 0.716873,
                                         0.060608, 0.013916, 0.097076, 0.714096};

_Static_assert(sizeof(lf_icc_summary) == 16 + 9 * sizeof(dd_ref), "lf_icc_summary is a block header and nine refs");
_Static_assert(sizeof(lf_structure_listing) == 16 + sizeof(dd_ref),
               "lf_structure_listing is a block header and one ref");

/* ---- Text -------------------------------------------------------------------------------------------------------- */

static dd_string no_text(void)
{
	dd_string s;
	s.p = NULL;
	s.len = 0;
	return s;
}

static dd_string arena_text(dd_arena* arena, const char* text)
{
	return dd_arena_string(arena, dd_string_cstr(text));
}

static lf_string_buf text_buffer(uint8_t* storage, size_t size)
{
	dd_slice_u8 s;
	s.p = storage;
	s.len = size;
	return lf_string_buf_make(s);
}

static dd_string text_done(dd_arena* arena, const lf_string_buf* b)
{
	return dd_arena_string(arena, lf_string_buf_text(b));
}

static void add_text(lf_string_buf* b, const char* text)
{
	lf_string_buf_add(b, dd_string_cstr(text));
}

/* A decimal number, zero-padded to width digits, as "%0*u" wrote it. */
static void add_padded(lf_string_buf* b, uint64_t value, size_t width)
{
	uint8_t digits[24];
	size_t n = 0;
	size_t i;
	do
	{
		digits[sizeof digits - 1 - n] = (uint8_t)('0' + value % 10);
		value /= 10;
		++n;
	} while (value != 0);
	for (i = n; i < width; ++i)
	{
		add_text(b, "0");
	}
	lf_string_buf_add(b, lf_string_make(digits + sizeof digits - n, n));
}

/* A hexadecimal number in lower case, zero-padded to width digits, as "%0*x" wrote it. */
static void add_hex(lf_string_buf* b, uint64_t value, size_t width)
{
	static const char hex[] = "0123456789abcdef";
	uint8_t digits[16];
	size_t n = 0;
	size_t i;
	do
	{
		digits[sizeof digits - 1 - n] = (uint8_t)hex[value & 0xF];
		value >>= 4;
		++n;
	} while (value != 0);
	for (i = n; i < width; ++i)
	{
		add_text(b, "0");
	}
	lf_string_buf_add(b, lf_string_make(digits + sizeof digits - n, n));
}

/* printf's fixed notation, which the listing has always written its numbers in. A finite double takes at most 315
   characters at four places, so the buffer holds any of them. */
static void add_fixed(lf_string_buf* b, double value, uint32_t places)
{
	char text[400];
	const int n = snprintf(text, sizeof text, "%.*f", (int)places, value);
	if (n > 0 && (size_t)n < sizeof text)
	{
		lf_string_buf_add(b, lf_string_make((const uint8_t*)text, (size_t)n));
	}
}

static dd_string number_text(dd_arena* arena, uint64_t value, const char* suffix)
{
	uint8_t store[64];
	lf_string_buf b = text_buffer(store, sizeof store);
	lf_string_buf_add_u64(&b, value);
	add_text(&b, suffix);
	return text_done(arena, &b);
}

/* Without the zero bytes at either end, which is all a signature or fixed-length text pads with. */
static dd_string strip_nuls(dd_string s)
{
	size_t start = 0;
	size_t end = s.len;
	while (start < s.len && s.p[start] == 0)
	{
		++start;
	}
	if (start == s.len)
	{
		return no_text();
	}
	while (end > start && s.p[end - 1] == 0)
	{
		--end;
	}
	return lf_string_sub(s, start, end - start);
}

/* The text up to its first zero byte, within the bytes given. */
static dd_string text_to_nul(dd_view_u8 bytes)
{
	size_t n = 0;
	while (n < bytes.len && bytes.p[n] != 0)
	{
		++n;
	}
	return lf_string_make(bytes.p, n);
}

/* UTF-8 for one code point, four bytes at most. */
static size_t put_utf8(uint8_t* out, uint32_t cp)
{
	if (cp < 0x80)
	{
		out[0] = (uint8_t)cp;
		return 1;
	}
	if (cp < 0x800)
	{
		out[0] = (uint8_t)(0xC0 | cp >> 6);
		out[1] = (uint8_t)(0x80 | (cp & 0x3F));
		return 2;
	}
	if (cp < 0x10000)
	{
		out[0] = (uint8_t)(0xE0 | cp >> 12);
		out[1] = (uint8_t)(0x80 | (cp >> 6 & 0x3F));
		out[2] = (uint8_t)(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = (uint8_t)(0xF0 | cp >> 18);
	out[1] = (uint8_t)(0x80 | (cp >> 12 & 0x3F));
	out[2] = (uint8_t)(0x80 | (cp >> 6 & 0x3F));
	out[3] = (uint8_t)(0x80 | (cp & 0x3F));
	return 4;
}

static uint32_t unit_at(dd_view_u8 bytes, size_t unit)
{
	return (uint32_t)bytes.p[2 * unit] << 8 | bytes.p[2 * unit + 1];
}

/* UTF-16BE to UTF-8, a surrogate without its partner read as U+FFFD. Three bytes a unit is the most it takes. */
static dd_string utf16_to_utf8(dd_arena* arena, dd_view_u8 bytes)
{
	const size_t units = bytes.len / 2;
	uint8_t* out = (uint8_t*)dd_arena_alloc_uninit(arena, units * 3, 1);
	size_t i = 0;
	size_t n = 0;
	if (out == NULL)
	{
		return no_text();
	}

	while (i < units)
	{
		uint32_t cp = unit_at(bytes, i);
		++i;

		if (cp >= 0xD800 && cp <= 0xDBFF)
		{
			if (i < units && unit_at(bytes, i) >= 0xDC00 && unit_at(bytes, i) <= 0xDFFF)
			{
				cp = 0x10000 + ((cp - 0xD800) << 10) + (unit_at(bytes, i) - 0xDC00);
				++i;
			}
			else
			{
				cp = 0xFFFD;
			}
		}
		else if (cp >= 0xDC00 && cp <= 0xDFFF)
		{
			cp = 0xFFFD;
		}

		n += put_utf8(out + n, cp);
	}

	return lf_string_make(out, n);
}

/* ---- Numbers, signatures and names
   ---------------------------------------------------------------------------------- */

static uint32_t be16_at(dd_view_u8 d, size_t i)
{
	return (uint32_t)d.p[i] << 8 | d.p[i + 1];
}

static size_t be32_at(dd_view_u8 d, size_t i)
{
	return (size_t)d.p[i] << 24 | (size_t)d.p[i + 1] << 16 | (size_t)d.p[i + 2] << 8 | d.p[i + 3];
}

/* s15Fixed16 at offset, 0 when the bytes end before it. */
static double s15_at(dd_view_u8 d, size_t offset)
{
	uint32_t raw;
	if (offset + 4 > d.len)
	{
		return 0.0;
	}
	raw = (uint32_t)d.p[offset] << 24 | (uint32_t)d.p[offset + 1] << 16 | (uint32_t)d.p[offset + 2] << 8 |
	      d.p[offset + 3];
	return (double)(int32_t)raw / 65536.0;
}

/* The four characters of a signature, zero bytes among them, as printf's "%c" of each byte wrote them. */
static void signature_bytes(uint32_t value, uint8_t out[4])
{
	out[0] = (uint8_t)(value >> 24 & 0xFF);
	out[1] = (uint8_t)(value >> 16 & 0xFF);
	out[2] = (uint8_t)(value >> 8 & 0xFF);
	out[3] = (uint8_t)(value & 0xFF);
}

/* The signature's code, with the meaning the listing gives it when there is one: "Name (code)". */
static dd_string signature_named(dd_arena* arena, uint32_t value, dd_string name)
{
	uint8_t bytes[4];
	uint8_t store[160];
	lf_string_buf b;
	dd_string code;

	signature_bytes(value, bytes);
	code = strip_nuls(lf_string_make(bytes, sizeof bytes));
	if (name.len == 0)
	{
		return code.len == 0 ? arena_text(arena, "(none)") : dd_arena_string(arena, code);
	}
	if (code.len == 0)
	{
		return dd_arena_string(arena, name);
	}

	b = text_buffer(store, sizeof store);
	lf_string_buf_add(&b, name);
	add_text(&b, " (");
	lf_string_buf_add(&b, code);
	add_text(&b, ")");
	return text_done(arena, &b);
}

static dd_string intent_name(uint32_t intent)
{
	switch (intent)
	{
	case 0: return dd_string_cstr("Perceptual");
	case 1: return dd_string_cstr("Relative colorimetric");
	case 2: return dd_string_cstr("Saturation");
	case 3: return dd_string_cstr("Absolute colorimetric");
	default: return no_text();
	}
}

static dd_string class_name(uint32_t value)
{
	switch (value)
	{
	case 0x73636E72: return dd_string_cstr("Input device");
	case 0x6D6E7472: return dd_string_cstr("Display device");
	case 0x70727472: return dd_string_cstr("Output device");
	case 0x6C696E6B: return dd_string_cstr("Device link");
	case 0x73706163: return dd_string_cstr("Colour space conversion");
	case 0x61627374: return dd_string_cstr("Abstract");
	case 0x6E6D636C: return dd_string_cstr("Named colour");
	default: return no_text();
	}
}

static dd_string platform_name(uint32_t value)
{
	switch (value)
	{
	case 0x4150504C: return dd_string_cstr("Apple");
	case 0x4D534654: return dd_string_cstr("Microsoft");
	case 0x53474920: return dd_string_cstr("Silicon Graphics");
	case 0x53554E57: return dd_string_cstr("Sun Microsystems");
	case 0: return dd_string_cstr("Not identified");
	default: return no_text();
	}
}

static dd_string space_name(uint32_t value)
{
	switch (value)
	{
	case 0x58595A20: return dd_string_cstr("CIEXYZ");
	case 0x4C616220: return dd_string_cstr("CIELAB");
	case 0x52474220: return dd_string_cstr("RGB");
	case 0x47524159: return dd_string_cstr("Greyscale");
	case 0x434D594B: return dd_string_cstr("CMYK");
	case 0x434D5920: return dd_string_cstr("CMY");
	case 0x59436272: return dd_string_cstr("YCbCr");
	case 0x48535620: return dd_string_cstr("HSV");
	case 0x484C5320: return dd_string_cstr("HLS");
	default: return no_text();
	}
}

/* ---- The profile's bytes ----------------------------------------------------------------------------------------- */

/* Big-endian values, each zero when the profile ends before it, without moving past the end. */
typedef struct profile_stream
{
	dd_view_u8 data;
	size_t index;
} profile_stream;

static bool stream_eof(const profile_stream* s)
{
	return s->index >= s->data.len;
}

static size_t stream_seek(profile_stream* s, size_t index)
{
	const size_t current = s->index;
	s->index = index < s->data.len ? index : s->data.len;
	return current;
}

static uint8_t stream_u8(profile_stream* s)
{
	if (s->index >= s->data.len)
	{
		return 0;
	}
	return s->data.p[s->index++];
}

static uint16_t stream_u16(profile_stream* s)
{
	uint32_t high;
	uint32_t low;
	if (s->index + 1 >= s->data.len)
	{
		return 0;
	}
	high = stream_u8(s);
	low = stream_u8(s);
	return (uint16_t)(high << 8 | low);
}

static uint32_t stream_u32(profile_stream* s)
{
	uint32_t high;
	uint32_t low;
	if (s->index + 3 >= s->data.len)
	{
		return 0;
	}
	high = stream_u16(s);
	low = stream_u16(s);
	return high << 16 | low;
}

static int32_t stream_i32(profile_stream* s)
{
	uint32_t high;
	uint32_t low;
	if (s->index + 3 >= s->data.len)
	{
		return 0;
	}
	high = (uint32_t)(int32_t)(int16_t)stream_u16(s);
	low = stream_u16(s);
	return (int32_t)(high << 16 | low);
}

static uint64_t stream_u64(profile_stream* s)
{
	uint64_t high;
	uint64_t low;
	if (s->index + 7 >= s->data.len)
	{
		return 0;
	}
	high = stream_u32(s);
	low = stream_u32(s);
	return high << 32 | low;
}

static double stream_s15(profile_stream* s)
{
	return (double)stream_i32(s) / 65536.0;
}

/* count bytes from the cursor, as a view of the profile; empty when they are not all there. */
static dd_view_u8 stream_bytes(profile_stream* s, size_t count)
{
	dd_view_u8 v;
	v.p = NULL;
	v.len = 0;
	if (count == 0 || s->index + count > s->data.len)
	{
		return v;
	}
	v = lf_view_u8_sub(s->data, s->index, count);
	s->index += count;
	return v;
}

static date_time stream_date(profile_stream* s)
{
	date_time d;
	d.year = stream_u16(s);
	d.month = stream_u16(s);
	d.day = stream_u16(s);
	d.hour = stream_u16(s);
	d.minute = stream_u16(s);
	d.second = stream_u16(s);
	return d;
}

static xyz stream_colour(profile_stream* s)
{
	xyz c;
	c.x = stream_s15(s);
	c.y = stream_s15(s);
	c.z = stream_s15(s);
	return c;
}

static const icc_tag* find_tag(const icc_profile* p, uint32_t sig)
{
	size_t i;
	for (i = 0; i < p->tag_count; ++i)
	{
		if (p->tags[i].sig == sig)
		{
			return &p->tags[i];
		}
	}
	return NULL;
}

/* Records a tag. A signature named twice keeps its last payload. */
static void set_tag(dd_arena* arena, icc_profile* p, uint32_t sig, uint32_t type, dd_view_u8 payload)
{
	void* grown;
	icc_tag* slot;
	size_t i;

	for (i = 0; i < p->tag_count; ++i)
	{
		if (p->tags[i].sig == sig)
		{
			p->tags[i].type = type;
			p->tags[i].payload = payload;
			return;
		}
	}

	grown = p->tags;
	slot = (icc_tag*)lf_draft_push(arena, &grown, &p->tag_count, &p->tag_cap, sizeof *slot, _Alignof(icc_tag));
	p->tags = (icc_tag*)grown;
	if (slot != NULL)
	{
		slot->sig = sig;
		slot->type = type;
		slot->payload = payload;
	}
}

/* Orders the tags by signature, insertion sort: a directory holds at most ICC_MAX_TAGS. */
static void sort_tags(icc_profile* p)
{
	size_t i;
	for (i = 1; i < p->tag_count; ++i)
	{
		const icc_tag t = p->tags[i];
		size_t j = i;
		while (j > 0 && p->tags[j - 1].sig > t.sig)
		{
			p->tags[j] = p->tags[j - 1];
			--j;
		}
		p->tags[j] = t;
	}
}

static void add_unread(dd_arena* arena, icc_profile* p, uint32_t sig, dd_string reason)
{
	void* grown = p->unread;
	icc_unread* slot = (icc_unread*)lf_draft_push(arena, &grown, &p->unread_count, &p->unread_cap, sizeof *slot,
	                                              _Alignof(icc_unread));
	p->unread = (icc_unread*)grown;
	if (slot != NULL)
	{
		slot->sig = sig;
		slot->reason = reason;
	}
}

static void add_region(dd_arena* arena, load_region** regions, size_t* count, size_t* cap, uint32_t offset,
                       uint32_t size, dd_view_u8 payload)
{
	void* grown = *regions;
	load_region* slot = (load_region*)lf_draft_push(arena, &grown, count, cap, sizeof *slot, _Alignof(load_region));
	*regions = (load_region*)grown;
	if (slot != NULL)
	{
		slot->offset = offset;
		slot->size = size;
		slot->payload = payload;
	}
}

/* The profile's header and tag directory, read with every bound checked. A block that is not a profile returns false;
   the arena's failed flag tells a refused allocation apart from one. */
static bool load(dd_arena* arena, dd_view_u8 data, icc_profile* p)
{
	profile_stream stream;
	uint32_t tag_count;
	uint32_t u;
	size_t total_tag_bytes = 0;
	load_region* regions = NULL;
	size_t region_count = 0;
	size_t region_cap = 0;

	memset(p, 0, sizeof *p);
	stream.data = data;
	stream.index = 0;
	if (data.len < 128)
	{
		return false;
	}

	p->size = stream_u32(&stream);
	if (p->size > data.len || p->size < 128)
	{
		return false;
	}

	p->cmm = stream_u32(&stream);
	p->version = stream_u32(&stream);
	p->device_class = stream_u32(&stream);
	p->colour_space = stream_u32(&stream);
	p->connection_space = stream_u32(&stream);
	p->created = stream_date(&stream);
	p->signature = stream_u32(&stream);
	p->platform = stream_u32(&stream);
	p->flags = stream_u32(&stream);
	p->manufacturer = stream_u32(&stream);
	p->model = stream_u32(&stream);
	p->attributes = stream_u64(&stream);
	p->intent = stream_u32(&stream);
	p->illuminant = stream_colour(&stream);
	p->creator = stream_u32(&stream);
	stream_seek(&stream, 128);

	if (p->signature != 0x61637370u)
	{
		return false; /* 'acsp' */
	}
	if (stream_eof(&stream))
	{
		return false;
	}

	tag_count = stream_u32(&stream);
	if (tag_count > ICC_MAX_TAGS)
	{
		return false;
	}
	p->declared_tags = tag_count;

	/* A tag's payload is a region of this profile, so the regions the tags name cannot amount to more than the profile
	   itself: the running total refuses the tags that would copy more than the file holds. A region several tags share
	   is charged once and its payload shared: the spec allows the sharing, and the sRGB profile most cameras embed
	   points all three tone curves at one curve, so charging each tag for it refused two of the three. */
	for (u = 0; u < tag_count; u++)
	{
		uint32_t sig;
		uint32_t offset;
		uint32_t size;
		uint32_t type;
		uint32_t remaining;
		size_t current;
		size_t k;
		const load_region* shared = NULL;
		dd_view_u8 payload;

		if (stream.index + 12 > data.len)
		{
			break;
		}

		sig = stream_u32(&stream);
		offset = stream_u32(&stream);
		size = stream_u32(&stream);

		/* A tag that cannot be read is still part of the profile, so it is recorded rather than silently dropped. */
		if (offset >= data.len || size == 0 || size > data.len - offset)
		{
			lf_string_buf b;
			uint8_t store[96];
			b = text_buffer(store, sizeof store);
			add_text(&b, "out of range (offset ");
			lf_string_buf_add_u64(&b, offset);
			add_text(&b, ", size ");
			lf_string_buf_add_u64(&b, size);
			add_text(&b, ")");
			add_unread(arena, p, sig, text_done(arena, &b));
			continue;
		}

		if (size > ICC_MAX_TAG_BYTES)
		{
			lf_string_buf b;
			uint8_t store[64];
			b = text_buffer(store, sizeof store);
			add_text(&b, "too large to read (");
			lf_string_buf_add_u64(&b, size);
			add_text(&b, " bytes)");
			add_unread(arena, p, sig, text_done(arena, &b));
			continue;
		}

		current = stream_seek(&stream, offset);
		if (stream.index + 4 > data.len)
		{
			stream_seek(&stream, current);
			add_unread(arena, p, sig, arena_text(arena, "truncated"));
			continue;
		}

		type = stream_u32(&stream);
		remaining = size >= 4 ? size - 4 : 0;

		for (k = 0; k < region_count; ++k)
		{
			if (regions[k].offset == offset && regions[k].size == size)
			{
				shared = &regions[k];
				break;
			}
		}
		if (shared != NULL)
		{
			stream_seek(&stream, current);
			set_tag(arena, p, sig, type, shared->payload);
			continue;
		}

		if (total_tag_bytes + remaining > data.len)
		{
			lf_string_buf b;
			uint8_t store[96];
			stream_seek(&stream, current);
			b = text_buffer(store, sizeof store);
			add_text(&b, "beyond the profile's own size (");
			lf_string_buf_add_u64(&b, size);
			add_text(&b, " bytes)");
			add_unread(arena, p, sig, text_done(arena, &b));
			continue;
		}

		total_tag_bytes += remaining;
		payload = stream_bytes(&stream, remaining);
		add_region(arena, &regions, &region_count, &region_cap, offset, size, payload);
		set_tag(arena, p, sig, type, payload);
		stream_seek(&stream, current);
	}

	sort_tags(p);
	return true;
}

/* ---- Decoding the tags a person reads ---------------------------------------------------------------------------- */

/* The profile name and the other text tags: a textDescriptionType's ASCII, a multiLocalizedUnicodeType's first record
   in UTF-16BE, or a textType's ASCII. Empty for anything else. */
static dd_string decode_text(dd_arena* arena, const icc_tag* t)
{
	const dd_view_u8 d = t->payload;

	if (t->type == type_desc)
	{
		size_t count;
		/* textDescriptionType: 4 byte reserved, ASCII count, then the ASCII string. */
		if (d.len < 8)
		{
			return no_text();
		}
		count = be32_at(d, 4);
		if (count == 0 || count > d.len - 8)
		{
			return no_text();
		}
		return text_to_nul(lf_view_u8_sub(d, 8, count));
	}

	if (t->type == type_mluc)
	{
		/* multiLocalizedUnicodeType: 4 byte reserved, record count, record size, then records of language, country,
		   length and tag-relative offset. */
		const size_t records_at = 12;
		const size_t minimum_record_size = 12;
		size_t count;
		size_t record_size;
		size_t record;

		if (d.len < 24)
		{
			return no_text();
		}
		count = be32_at(d, 4);
		record_size = be32_at(d, 8);
		if (count == 0 || record_size < minimum_record_size)
		{
			return no_text();
		}
		if (count > (d.len - records_at) / record_size)
		{
			return no_text();
		}

		for (record = 0; record < count; ++record)
		{
			const size_t record_at = records_at + record * record_size;
			const size_t length = be32_at(d, record_at + 4);
			size_t offset = be32_at(d, record_at + 8);

			/* Offsets are from the start of the tag, and the payload begins after the 4 byte signature. */
			if (offset < 4)
			{
				continue;
			}
			offset -= 4;
			if (length < 2 || (length & 1u) != 0 || offset > d.len || length > d.len - offset)
			{
				continue;
			}

			return utf16_to_utf8(arena, lf_view_u8_sub(d, offset, length));
		}
		return no_text();
	}

	if (t->type == type_text)
	{
		/* textType: 4 byte reserved then a NUL terminated ASCII string. */
		if (d.len < 5)
		{
			return no_text();
		}
		return text_to_nul(lf_view_u8_sub(d, 4, d.len - 4));
	}

	return no_text();
}

static bool tag_xyz(const icc_profile* p, uint32_t sig, xyz* out)
{
	const icc_tag* t = find_tag(p, sig);
	if (t == NULL || t->type != type_xyz || t->payload.len < 16)
	{
		return false;
	}
	out->x = s15_at(t->payload, 4);
	out->y = s15_at(t->payload, 8);
	out->z = s15_at(t->payload, 12);
	return true;
}

/* The colorants' name when they are one of the sets people recognise, or "custom". */
static dd_string primaries_name(dd_arena* arena, const icc_profile* p)
{
	/* D50 adapted colorants as written by the reference profiles for each space. */
	static const struct
	{
		const char* name;
		double v[9];
	} known[] = {
		{"sRGB", {0.4360, 0.2225, 0.0139, 0.3851, 0.7169, 0.0971, 0.1431, 0.0606, 0.7141}},
		{"Adobe RGB (1998)", {0.6097, 0.3111, 0.0195, 0.2052, 0.6257, 0.0609, 0.1492, 0.0632, 0.7448}},
		{"Display P3", {0.5151, 0.2412, -0.0011, 0.2920, 0.6922, 0.0419, 0.1571, 0.0666, 0.7841}},
		{"Rec. 2020", {0.6734, 0.2790, -0.0019, 0.1656, 0.6757, 0.0299, 0.1250, 0.0453, 0.7973}},
		{"ProPhoto RGB", {0.7977, 0.2880, 0.0000, 0.1352, 0.7119, 0.0000, 0.0313, 0.0001, 0.8249}},
	};
	xyz r;
	xyz g;
	xyz b;
	double actual[9];
	size_t k;

	if (!tag_xyz(p, tag_red_colorant, &r) || !tag_xyz(p, tag_green_colorant, &g) || !tag_xyz(p, tag_blue_colorant, &b))
	{
		return no_text();
	}

	actual[0] = r.x;
	actual[1] = r.y;
	actual[2] = r.z;
	actual[3] = g.x;
	actual[4] = g.y;
	actual[5] = g.z;
	actual[6] = b.x;
	actual[7] = b.y;
	actual[8] = b.z;

	for (k = 0; k < sizeof known / sizeof known[0]; ++k)
	{
		bool matches = true;
		size_t i;
		for (i = 0; i < 9 && matches; ++i)
		{
			matches = fabs(actual[i] - known[k].v[i]) < 0.02;
		}
		if (matches)
		{
			uint8_t store[64];
			lf_string_buf b2 = text_buffer(store, sizeof store);
			add_text(&b2, "approximately ");
			add_text(&b2, known[k].name);
			return text_done(arena, &b2);
		}
	}

	return arena_text(arena, "custom");
}

static dd_string illuminant_name(double x, double y)
{
	if (fabs(x - 0.3457) < 0.005 && fabs(y - 0.3585) < 0.005)
	{
		return dd_string_cstr("D50");
	}
	if (fabs(x - 0.3127) < 0.005 && fabs(y - 0.3290) < 0.005)
	{
		return dd_string_cstr("D65");
	}
	if (fabs(x - 0.3324) < 0.005 && fabs(y - 0.3474) < 0.005)
	{
		return dd_string_cstr("D55");
	}
	if (fabs(x - 0.2831) < 0.005 && fabs(y - 0.2971) < 0.005)
	{
		return dd_string_cstr("D93");
	}
	return no_text();
}

/* x, y and z to four places, as the listing wrote a colour. */
static dd_string format_xyz(dd_arena* arena, xyz v)
{
	uint8_t store[1024];
	lf_string_buf b = text_buffer(store, sizeof store);
	add_fixed(&b, v.x, 4);
	add_text(&b, ", ");
	add_fixed(&b, v.y, 4);
	add_text(&b, ", ");
	add_fixed(&b, v.z, 4);
	return text_done(arena, &b);
}

/* The chromaticity of a white point: its illuminant's name when it is one, then x and y. */
static dd_string describe_chromaticity(dd_arena* arena, xyz v)
{
	const double sum = v.x + v.y + v.z;
	double x;
	double y;
	dd_string name;
	uint8_t store[256];
	lf_string_buf b;

	if (sum <= 0.0)
	{
		return format_xyz(arena, v);
	}

	x = v.x / sum;
	y = v.y / sum;
	name = illuminant_name(x, y);
	b = text_buffer(store, sizeof store);
	if (name.len != 0)
	{
		lf_string_buf_add(&b, name);
		add_text(&b, " (");
	}
	add_text(&b, "x ");
	add_fixed(&b, x, 4);
	add_text(&b, ", y ");
	add_fixed(&b, y, 4);
	if (name.len != 0)
	{
		add_text(&b, ")");
	}
	return text_done(arena, &b);
}

/* A tone curve, as the listing describes it: linear, a gamma, a count of points, or para's function. */
static dd_string describe_curve(dd_arena* arena, const icc_tag* t)
{
	const dd_view_u8 d = t->payload;
	uint8_t store[160];
	lf_string_buf b;

	if (t->type == type_curv)
	{
		size_t count;
		if (d.len < 8)
		{
			return no_text();
		}
		count = (size_t)d.p[4] << 24 | (size_t)d.p[5] << 16 | (size_t)d.p[6] << 8 | d.p[7];
		if (count == 0)
		{
			return arena_text(arena, "linear");
		}
		if (count == 1 && d.len >= 10)
		{
			const double gamma = be16_at(d, 8) / 256.0;
			b = text_buffer(store, sizeof store);
			add_text(&b, "gamma ");
			add_fixed(&b, gamma, 2);
			return text_done(arena, &b);
		}
		b = text_buffer(store, sizeof store);
		add_text(&b, "curve, ");
		lf_string_buf_add_u64(&b, count);
		add_text(&b, " points");
		return text_done(arena, &b);
	}

	if (t->type == type_para)
	{
		uint32_t function;
		if (d.len < 6)
		{
			return no_text();
		}
		function = be16_at(d, 4);
		if (function == 0 && d.len >= 12)
		{
			b = text_buffer(store, sizeof store);
			add_text(&b, "gamma ");
			add_fixed(&b, s15_at(d, 8), 2);
			return text_done(arena, &b);
		}
		if (function == 3)
		{
			return arena_text(arena, "sRGB style curve");
		}
		b = text_buffer(store, sizeof store);
		add_text(&b, "parametric, type ");
		lf_string_buf_add_u64(&b, function);
		return text_done(arena, &b);
	}

	return no_text();
}

static dd_string describe_tag(dd_arena* arena, const icc_tag* t)
{
	const dd_string text = strip_nuls(decode_text(arena, t));
	dd_string curve;
	uint8_t store[64];
	lf_string_buf b;

	if (text.len != 0)
	{
		return dd_arena_string(arena, text);
	}

	if (t->type == type_xyz && t->payload.len >= 16)
	{
		xyz v;
		v.x = s15_at(t->payload, 4);
		v.y = s15_at(t->payload, 8);
		v.z = s15_at(t->payload, 12);
		return format_xyz(arena, v);
	}

	curve = describe_curve(arena, t);
	if (curve.len != 0)
	{
		return curve;
	}

	b = text_buffer(store, sizeof store);
	add_text(&b, "binary, ");
	lf_string_buf_add_u64(&b, (uint64_t)t->payload.len + 4);
	add_text(&b, " bytes");
	return text_done(arena, &b);
}

static void summarize(dd_arena* arena, const icc_profile* p, icc_summary* s)
{
	const icc_tag* t;
	xyz white;
	dd_string intent;

	memset(s, 0, sizeof *s);

	t = find_tag(p, tag_desc);
	if (t != NULL)
	{
		s->name = strip_nuls(decode_text(arena, t));
	}
	t = find_tag(p, tag_dmdd);
	if (t != NULL)
	{
		s->device_model = strip_nuls(decode_text(arena, t));
	}
	t = find_tag(p, tag_dmnd);
	if (t != NULL)
	{
		s->device_manufacturer = strip_nuls(decode_text(arena, t));
	}
	t = find_tag(p, tag_cprt);
	if (t != NULL)
	{
		s->copyright = strip_nuls(decode_text(arena, t));
	}

	s->colour_space = signature_named(arena, p->colour_space, space_name(p->colour_space));
	s->primaries = primaries_name(arena, p);

	t = find_tag(p, tag_red_curve);
	if (t != NULL)
	{
		s->tone_response = describe_curve(arena, t);
	}

	if (tag_xyz(p, tag_wtpt, &white))
	{
		s->white_point = describe_chromaticity(arena, white);
	}

	intent = intent_name(p->intent);
	s->rendering_intent = intent.len == 0 ? number_text(arena, p->intent, "") : dd_arena_string(arena, intent);
}

/* ---- The listing rows -------------------------------------------------------------------------------------------- */

static void add_row(dd_arena* arena, lf_rows_draft* rows, dd_string key, dd_string value)
{
	lf_row_draft* row = lf_rows_add(arena, rows, key, value);
	if (row != NULL)
	{
		row->depth = 1;
	}
}

static void add_container(dd_arena* arena, lf_rows_draft* rows, dd_string key, dd_string value, const char* id)
{
	lf_row_draft* row = lf_rows_add(arena, rows, key, value);
	if (row != NULL)
	{
		row->container = true;
		row->id = arena_text(arena, id);
	}
}

static void list_rows(dd_arena* arena, const icc_profile* p, lf_rows_draft* rows)
{
	icc_summary s;
	dd_string summary_values[9];
	static const char* const summary_names[9] = {"Profile",       "Device model", "Device manufacturer",
	                                             "Copyright",     "Colour space", "Primaries",
	                                             "Tone response", "White point",  "Rendering intent"};
	const dd_string intent = intent_name(p->intent);
	size_t i;
	uint8_t store[256];
	lf_string_buf b;

	summarize(arena, p, &s);
	summary_values[0] = s.name;
	summary_values[1] = s.device_model;
	summary_values[2] = s.device_manufacturer;
	summary_values[3] = s.copyright;
	summary_values[4] = s.colour_space;
	summary_values[5] = s.primaries;
	summary_values[6] = s.tone_response;
	summary_values[7] = s.white_point;
	summary_values[8] = s.rendering_intent;

	/* The profile identity is derived from the tags below it, so it is labelled as a summary rather than presented as
	   more of the file's own content. */
	add_container(arena, rows, arena_text(arena, "Summary"), no_text(), "icc.summary");
	for (i = 0; i < 9; ++i)
	{
		if (summary_values[i].len != 0)
		{
			add_row(arena, rows, dd_string_cstr(summary_names[i]), summary_values[i]);
		}
	}

	/* The header is fixed content the file really carries, so it is listed whole. */
	add_container(arena, rows, arena_text(arena, "Header"), no_text(), "icc.header");

	add_row(arena, rows, arena_text(arena, "Profile size"), number_text(arena, p->size, " bytes"));
	add_row(arena, rows, arena_text(arena, "Preferred CMM"), signature_named(arena, p->cmm, no_text()));

	b = text_buffer(store, sizeof store);
	lf_string_buf_add_u64(&b, p->version >> 24 & 0xFF);
	add_text(&b, ".");
	lf_string_buf_add_u64(&b, p->version >> 20 & 0x0F);
	add_text(&b, ".");
	lf_string_buf_add_u64(&b, p->version >> 16 & 0x0F);
	add_row(arena, rows, arena_text(arena, "Version"), text_done(arena, &b));

	add_row(arena, rows, arena_text(arena, "Class"),
	        signature_named(arena, p->device_class, class_name(p->device_class)));
	add_row(arena, rows, arena_text(arena, "Data colour space"),
	        signature_named(arena, p->colour_space, space_name(p->colour_space)));
	add_row(arena, rows, arena_text(arena, "Connection space"),
	        signature_named(arena, p->connection_space, space_name(p->connection_space)));

	if (p->created.year != 0)
	{
		b = text_buffer(store, sizeof store);
		add_padded(&b, p->created.year, 4);
		add_text(&b, "-");
		add_padded(&b, p->created.month, 2);
		add_text(&b, "-");
		add_padded(&b, p->created.day, 2);
		add_text(&b, " ");
		add_padded(&b, p->created.hour, 2);
		add_text(&b, ":");
		add_padded(&b, p->created.minute, 2);
		add_text(&b, ":");
		add_padded(&b, p->created.second, 2);
		add_row(arena, rows, arena_text(arena, "Created"), text_done(arena, &b));
	}

	{
		uint8_t bytes[4];
		signature_bytes(p->signature, bytes);
		add_row(arena, rows, arena_text(arena, "File signature"), lf_string_make(bytes, sizeof bytes));
	}
	add_row(arena, rows, arena_text(arena, "Primary platform"),
	        signature_named(arena, p->platform, platform_name(p->platform)));

	b = text_buffer(store, sizeof store);
	add_text(&b, "0x");
	add_hex(&b, p->flags, 8);
	add_row(arena, rows, arena_text(arena, "Profile flags"), text_done(arena, &b));

	add_row(arena, rows, arena_text(arena, "Device manufacturer"), signature_named(arena, p->manufacturer, no_text()));
	add_row(arena, rows, arena_text(arena, "Device model"), signature_named(arena, p->model, no_text()));

	b = text_buffer(store, sizeof store);
	add_text(&b, "0x");
	add_hex(&b, p->attributes, 16);
	add_row(arena, rows, arena_text(arena, "Device attributes"), text_done(arena, &b));

	b = text_buffer(store, sizeof store);
	if (intent.len == 0)
	{
		lf_string_buf_add_u64(&b, p->intent);
	}
	else
	{
		lf_string_buf_add(&b, intent);
		add_text(&b, " (");
		lf_string_buf_add_u64(&b, p->intent);
		add_text(&b, ")");
	}
	add_row(arena, rows, arena_text(arena, "Rendering intent"), text_done(arena, &b));

	add_row(arena, rows, arena_text(arena, "PCS illuminant"), format_xyz(arena, p->illuminant));
	add_row(arena, rows, arena_text(arena, "Creator"), signature_named(arena, p->creator, no_text()));

	/* The tag directory is the profile's actual contents, so every entry is listed with its type and extent, and its
	   bytes remain reachable. */
	{
		lf_string_buf tags_key;
		lf_string_buf tags_value;
		uint8_t key_store[64];
		uint8_t value_store[64];
		tags_key = text_buffer(key_store, sizeof key_store);
		add_text(&tags_key, "Tags (");
		lf_string_buf_add_u64(&tags_key, p->tag_count);
		add_text(&tags_key, ")");
		tags_value = text_buffer(value_store, sizeof value_store);
		lf_string_buf_add_u64(&tags_value, p->declared_tags);
		add_text(&tags_value, " declared");
		add_container(arena, rows, text_done(arena, &tags_key), text_done(arena, &tags_value), "icc.tags");
	}

	for (i = 0; i < p->tag_count; ++i)
	{
		const icc_tag* t = &p->tags[i];
		uint8_t sig_bytes[4];
		uint8_t type_bytes[4];
		dd_string sig_text;
		dd_string type_code;
		size_t kept;
		lf_row_draft* row;
		uint8_t shape_store[64];
		uint8_t id_store[64];
		lf_string_buf shape;
		lf_string_buf id;

		signature_bytes(t->sig, sig_bytes);
		signature_bytes(t->type, type_bytes);
		sig_text = strip_nuls(lf_string_make(sig_bytes, sizeof sig_bytes));
		type_code = strip_nuls(lf_string_make(type_bytes, sizeof type_bytes));
		kept = t->payload.len < LF_MAX_STRUCTURE_BYTES ? t->payload.len : LF_MAX_STRUCTURE_BYTES;

		shape = text_buffer(shape_store, sizeof shape_store);
		lf_string_buf_add(&shape, type_code);
		add_text(&shape, ", ");
		lf_string_buf_add_u64(&shape, (uint64_t)t->payload.len + 4);
		add_text(&shape, " bytes");

		id = text_buffer(id_store, sizeof id_store);
		add_text(&id, "icc.tag.");
		lf_string_buf_add(&id, sig_text);

		row = lf_rows_add(arena, rows, dd_arena_string(arena, sig_text), describe_tag(arena, t));
		if (row == NULL)
		{
			continue;
		}
		row->depth = 1;
		row->shape = text_done(arena, &shape);
		row->id = text_done(arena, &id);
		row->detail.kind = LF_STRUCTURE_DETAIL_KIND_BYTES;
		row->detail.bytes = lf_view_u8_sub(t->payload, 0, kept);
	}

	if (p->unread_count != 0)
	{
		lf_string_buf title;
		uint8_t title_store[64];
		title = text_buffer(title_store, sizeof title_store);
		add_text(&title, "Unread tags (");
		lf_string_buf_add_u64(&title, p->unread_count);
		add_text(&title, ")");
		add_container(arena, rows, text_done(arena, &title), no_text(), "icc.unread");

		for (i = 0; i < p->unread_count; ++i)
		{
			uint8_t sig_bytes[4];
			lf_string_buf line;
			uint8_t line_store[256];
			signature_bytes(p->unread[i].sig, sig_bytes);
			line = text_buffer(line_store, sizeof line_store);
			lf_string_buf_add(&line, strip_nuls(lf_string_make(sig_bytes, 4)));
			add_text(&line, ": ");
			lf_string_buf_add(&line, p->unread[i].reason);
			add_row(arena, rows, arena_text(arena, "Unread tag"), text_done(arena, &line));
		}
	}
}

static void layout_summary(dd_packer* p, const void* draft)
{
	const icc_summary* d = draft;
	const dd_ref root = dd_pack_space(p, sizeof(lf_icc_summary), _Alignof(lf_icc_summary));
	lf_icc_summary* r = (lf_icc_summary*)dd_packer_at(p, root);
	const dd_ref name = dd_pack_string(p, d->name);
	const dd_ref device_model = dd_pack_string(p, d->device_model);
	const dd_ref device_manufacturer = dd_pack_string(p, d->device_manufacturer);
	const dd_ref copyright = dd_pack_string(p, d->copyright);
	const dd_ref colour_space = dd_pack_string(p, d->colour_space);
	const dd_ref primaries = dd_pack_string(p, d->primaries);
	const dd_ref tone_response = dd_pack_string(p, d->tone_response);
	const dd_ref white_point = dd_pack_string(p, d->white_point);
	const dd_ref rendering_intent = dd_pack_string(p, d->rendering_intent);

	if (r == NULL)
	{
		return;
	}
	r->name = name;
	r->device_model = device_model;
	r->device_manufacturer = device_manufacturer;
	r->copyright = copyright;
	r->colour_space = colour_space;
	r->primaries = primaries;
	r->tone_response = tone_response;
	r->white_point = white_point;
	r->rendering_intent = rendering_intent;
}

static void layout_listing(dd_packer* p, const void* draft)
{
	const lf_rows_draft* rows = draft;
	const dd_ref root = dd_pack_space(p, sizeof(lf_structure_listing), _Alignof(lf_structure_listing));
	lf_structure_listing* r = (lf_structure_listing*)dd_packer_at(p, root);
	const dd_span packed = lf_pack_structure_rows(p, rows);

	if (r != NULL)
	{
		r->rows = packed;
	}
}

/* ---- The public reader ------------------------------------------------------------------------------------------- */

bool lf_icc_declares_rgb(dd_view_u8 profile)
{
	return profile.len >= 20 && memcmp(profile.p + 16, "RGB ", 4) == 0;
}

/* A call's checks of what it was given: a profile with bytes, scratch, a pack and out. */
static bool icc_call_valid(dd_view_u8 profile, const dd_arena* scratch, const dd_pack* pack, const void* out)
{
	return (profile.p != NULL || profile.len == 0) && scratch != NULL && pack != NULL && out != NULL;
}

dd_status lf_summarize_icc(dd_view_u8 profile, dd_arena* scratch, dd_pack* pack, const lf_icc_summary** out,
                           dd_error* error)
{
	dd_arena_mark mark;
	icc_profile p;
	icc_summary summary;
	const dd_block* result = NULL;
	dd_status status;

	if (!icc_call_valid(profile, scratch, pack, out))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the profile, scratch, pack and out must be given");
	}
	mark = dd_arena_save(scratch);
	if (!load(scratch, profile, &p))
	{
		status = scratch->failed ? lf_arena_status(scratch) : DD_MALFORMED;
		dd_arena_restore(scratch, mark);
		return lf_fail(error, status,
		               status == DD_MALFORMED ? "the block is not an ICC profile"
		                                      : "the ICC summary's scratch ran out");
	}

	summarize(scratch, &p, &summary);
	if (scratch->failed)
	{
		status = lf_arena_status(scratch);
		dd_arena_restore(scratch, mark);
		return lf_fail(error, status, "the ICC summary's scratch ran out");
	}
	status = dd_pack_make(layout_summary, &summary, LF_ICC_SUMMARY_MAGIC, LF_ICC_SUMMARY_VERSION, pack, &result);
	dd_arena_restore(scratch, mark);
	if (status != DD_OK)
	{
		return lf_fail(error, status, "the ICC summary could not be packed");
	}

	*out = (const lf_icc_summary*)result;
	return DD_OK;
}

dd_status lf_list_icc(dd_view_u8 profile, dd_arena* scratch, dd_pack* pack, const lf_structure_listing** out,
                      dd_error* error)
{
	dd_arena_mark mark;
	icc_profile p;
	lf_rows_draft rows;
	const dd_block* result = NULL;
	dd_status status;

	if (!icc_call_valid(profile, scratch, pack, out))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the profile, scratch, pack and out must be given");
	}
	mark = dd_arena_save(scratch);
	if (!load(scratch, profile, &p))
	{
		status = scratch->failed ? lf_arena_status(scratch) : DD_MALFORMED;
		dd_arena_restore(scratch, mark);
		return lf_fail(error, status,
		               status == DD_MALFORMED ? "the block is not an ICC profile"
		                                      : "the ICC listing's scratch ran out");
	}

	memset(&rows, 0, sizeof rows);
	list_rows(scratch, &p, &rows);
	if (scratch->failed)
	{
		status = lf_arena_status(scratch);
		dd_arena_restore(scratch, mark);
		return lf_fail(error, status, "the ICC listing's scratch ran out");
	}
	status = dd_pack_make(layout_listing, &rows, LF_STRUCTURE_LISTING_MAGIC, LF_STRUCTURE_LISTING_VERSION, pack,
	                      &result);
	dd_arena_restore(scratch, mark);
	if (status != DD_OK)
	{
		return lf_fail(error, status, "the ICC listing could not be packed");
	}

	*out = (const lf_structure_listing*)result;
	return DD_OK;
}

/* ---- The sRGB mapping -------------------------------------------------------------------------------------------- */

static double clamp_d(double v, double lo, double hi)
{
	return v < lo ? lo : (hi < v ? hi : v);
}

static float clamp_f(float v, float lo, float hi)
{
	return v < lo ? lo : (hi < v ? hi : v);
}

static int32_t clamp_i(int32_t v, int32_t lo, int32_t hi)
{
	return v < lo ? lo : (hi < v ? hi : v);
}

static float max_f(float a, float b)
{
	return a < b ? b : a;
}

static double power_of(double base, double g)
{
	return base > 0.0 ? pow(base, g) : 0.0;
}

static bool read_curve(dd_arena* arena, const icc_tag* t, icc_curve* out)
{
	const dd_view_u8 d = t->payload;
	memset(out, 0, sizeof *out);

	if (t->type == type_curv)
	{
		size_t count;
		if (d.len < 8)
		{
			return false;
		}
		count = (size_t)be16_at(d, 4) << 16 | be16_at(d, 6);

		/* No points is linear; one is a gamma, which must be above 0. */
		if (count <= 1)
		{
			out->function = 0;
			out->p[0] = count == 0 ? 1.0 : d.len >= 10 ? be16_at(d, 8) / 256.0 : 0.0;
			return out->p[0] > 0.0;
		}

		if (count > (d.len - 8) / 2)
		{
			return false;
		}
		{
			size_t i;
			double* table = (double*)dd_arena_array(arena, count, sizeof(double), _Alignof(double));
			if (table == NULL)
			{
				return false;
			}
			for (i = 0; i < count; ++i)
			{
				table[i] = be16_at(d, 8 + 2 * i) / 65535.0;
			}
			out->function = -1;
			out->table = table;
			out->table_count = count;
		}
		return true;
	}

	if (t->type == type_para)
	{
		static const size_t parameters[5] = {1, 3, 4, 5, 7};
		uint32_t function;
		size_t i;
		if (d.len < 8)
		{
			return false;
		}
		function = be16_at(d, 4);
		if (function > 4 || d.len < 8 + 4 * parameters[function])
		{
			return false;
		}

		out->function = (int32_t)function;
		for (i = 0; i < parameters[function]; ++i)
		{
			out->p[i] = s15_at(d, 8 + 4 * i);
		}
		return out->p[0] > 0.0;
	}

	return false;
}

/* The linear light, 0 to 1, that a tone curve gives for an encoded value, 0 to 1. */
static double curve_linear(const icc_curve* curve, double encoded)
{
	const double x = clamp_d(encoded, 0.0, 1.0);

	if (curve->function < 0)
	{
		const double at = x * (double)(curve->table_count - 1);
		size_t i = (size_t)at;
		if (i > curve->table_count - 2)
		{
			i = curve->table_count - 2;
		}
		return curve->table[i] + (curve->table[i + 1] - curve->table[i]) * (at - (double)i);
	}

	{
		const double g = curve->p[0];
		const double a = curve->p[1];
		const double b = curve->p[2];
		const double c = curve->p[3];
		const double d = curve->p[4];
		const double e = curve->p[5];
		const double f = curve->p[6];

		switch (curve->function)
		{
		case 0: return power_of(x, g);
		case 1: return power_of(a * x + b, g);
		case 2: return power_of(a * x + b, g) + c;
		case 3: return x >= d ? power_of(a * x + b, g) : c * x;
		default: return x >= d ? power_of(a * x + b, g) + e : c * x + f;
		}
	}
}

/* The encoded value, 0 to 1, that a monotonic curve takes to this linear light: found by halving. */
static double invert_curve(const icc_curve* curve, double light)
{
	double low = 0.0;
	double high = 1.0;
	uint32_t i;

	for (i = 0; i < 40; ++i)
	{
		const double middle = (low + high) / 2.0;
		if (curve_linear(curve, middle) < light)
		{
			low = middle;
		}
		else
		{
			high = middle;
		}
	}

	return (low + high) / 2.0;
}

static void multiply(const double a[9], const double b[9], double out[9])
{
	double r[9];
	size_t i;
	size_t j;
	size_t k;

	memset(r, 0, sizeof r);
	for (i = 0; i < 3; ++i)
	{
		for (j = 0; j < 3; ++j)
		{
			for (k = 0; k < 3; ++k)
			{
				r[i * 3 + j] += a[i * 3 + k] * b[k * 3 + j];
			}
		}
	}
	memcpy(out, r, sizeof r);
}

static double determinant(const double m[9])
{
	return m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
}

static bool curve_of(dd_arena* arena, const icc_profile* p, uint32_t sig, icc_curve* out)
{
	const icc_tag* t = find_tag(p, sig);
	return t != NULL && read_curve(arena, t, out);
}

static bool transform_of(dd_arena* arena, dd_view_u8 data, icc_transform* t)
{
	icc_profile p;
	size_t i;

	memset(t, 0, sizeof *t);
	t->to_srgb[0] = 1.0;
	t->to_srgb[4] = 1.0;
	t->to_srgb[8] = 1.0;

	if (!load(arena, data, &p) || p.connection_space != connection_xyz)
	{
		return false;
	}

	if (p.colour_space == space_grey)
	{
		icc_curve grey;
		if (!curve_of(arena, &p, tag_grey_curve, &grey))
		{
			return false;
		}
		t->grey = true;
		for (i = 0; i < 3; ++i)
		{
			t->curves[i] = grey;
		}
		return true;
	}

	if (p.colour_space != space_rgb)
	{
		return false;
	}

	{
		xyz r;
		xyz g;
		xyz b;
		icc_curve red;
		icc_curve green;
		icc_curve blue;
		double colorants[9];
		double inverse[9];
		const bool have_red = curve_of(arena, &p, tag_red_curve, &red);
		const bool have_green = curve_of(arena, &p, tag_green_curve, &green);
		const bool have_blue = curve_of(arena, &p, tag_blue_curve, &blue);

		if (!tag_xyz(&p, tag_red_colorant, &r) || !tag_xyz(&p, tag_green_colorant, &g) ||
		    !tag_xyz(&p, tag_blue_colorant, &b) || !have_red || !have_green || !have_blue)
		{
			return false;
		}

		colorants[0] = r.x;
		colorants[1] = g.x;
		colorants[2] = b.x;
		colorants[3] = r.y;
		colorants[4] = g.y;
		colorants[5] = b.y;
		colorants[6] = r.z;
		colorants[7] = g.z;
		colorants[8] = b.z;

		/* Colorants that leave white far from a luminance of 1, or that a matrix cannot invert, describe no display. */
		if (fabs(r.y + g.y + b.y - 1.0) > 0.25 || fabs(determinant(colorants)) < 1e-6)
		{
			return false;
		}

		t->curves[0] = red;
		t->curves[1] = green;
		t->curves[2] = blue;
		lf_invert3(srgb_colorants, inverse);
		multiply(inverse, colorants, t->to_srgb);
	}

	/* White - the colorants' sum - lands on sRGB's exactly, and every grey stays grey, as lcms fixes white: what lies
	   between the two whites is the rounding of the profiles' fixed-point values, or a white an old profile left
	   unadapted. */
	for (i = 0; i < 3; ++i)
	{
		const double sum = t->to_srgb[i * 3] + t->to_srgb[i * 3 + 1] + t->to_srgb[i * 3 + 2];
		size_t column;
		if (!(sum > 0.5 && sum < 2.0))
		{
			return false;
		}
		for (column = 0; column < 3; ++column)
		{
			t->to_srgb[i * 3 + column] /= sum;
		}
	}

	return true;
}

/* A transform that moves no colour as much as half a level: sRGB's own, or as near it as its profile can say. */
static bool is_identity(const icc_transform* t)
{
	static const double identity[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
	size_t i;
	size_t c;
	size_t k;

	for (i = 0; i < 9; ++i)
	{
		if (fabs(t->to_srgb[i] - identity[i]) > 0.0015)
		{
			return false;
		}
	}

	for (c = 0; c < 3; ++c)
	{
		for (k = 0; k <= 64; ++k)
		{
			const double encoded = (double)k / 64.0;
			if (fabs(lf_srgb_encode(curve_linear(&t->curves[c], encoded)) - encoded) > 0.5 / 255.0)
			{
				return false;
			}
		}
	}

	return true;
}

static bool is_wide(dd_pixel_format format)
{
	return format == DD_PIXEL_RGBX16 || format == DD_PIXEL_RGBA16;
}

static bool is_mappable(dd_pixel_format format)
{
	return format == DD_PIXEL_BGRX8 || format == DD_PIXEL_BGRA8 || is_wide(format);
}

/* The largest level of a format's channels: 255 for 8-bit, 65535 for 16-bit. */
static uint32_t top_level(dd_pixel_format format)
{
	return is_wide(format) ? 65535u : 255u;
}

/* A pixel's red, green, blue and fourth channel, as levels 0 to the format's top: BGRX or BGRA bytes, or RGBX or RGBA
   16-bit samples, which are read in host order. */
static void read_pixel(dd_pixel_format format, const uint8_t* row, uint32_t x, uint32_t out[4])
{
	if (is_wide(format))
	{
		uint32_t c;
		for (c = 0; c < 4; ++c)
		{
			uint16_t sample;
			memcpy(&sample, row + (size_t)8 * x + (size_t)2 * c, sizeof sample);
			out[c] = sample;
		}
		return;
	}

	{
		const uint8_t* p = row + (size_t)4 * x;
		out[0] = p[2];
		out[1] = p[1];
		out[2] = p[0];
		out[3] = p[3];
	}
}

static void write_pixel(dd_pixel_format format, uint8_t* row, uint32_t x, const uint32_t v[4])
{
	if (is_wide(format))
	{
		uint32_t c;
		for (c = 0; c < 4; ++c)
		{
			const uint16_t sample = (uint16_t)v[c];
			memcpy(row + (size_t)8 * x + (size_t)2 * c, &sample, sizeof sample);
		}
		return;
	}

	{
		uint8_t* p = row + (size_t)4 * x;
		p[0] = (uint8_t)v[2];
		p[1] = (uint8_t)v[1];
		p[2] = (uint8_t)v[0];
		p[3] = (uint8_t)v[3];
	}
}

static bool fits(const dd_image_view* view, int32_t width, int32_t height)
{
	return lf_image_view_valid(view) && view->width == width && view->height == height && is_mappable(view->format);
}

/* The row y of memory a mapping writes, which lf_image_slice_fits checked holds the picture. */
static uint8_t* slice_row(dd_image_slice out, uint32_t y)
{
	return out.pixels + (size_t)out.stride * (size_t)y;
}

/* A curve tabulated for each level of a format: top + 1 entries. */
static float* linear_levels(dd_arena* arena, uint32_t top, const icc_curve* curve)
{
	uint32_t i;
	float* table = (float*)dd_arena_array(arena, (size_t)top + 1, sizeof(float), _Alignof(float));
	if (table == NULL)
	{
		return NULL;
	}
	for (i = 0; i <= top; ++i)
	{
		table[i] = (float)curve_linear(curve, (double)i / (double)top);
	}
	return table;
}

static float* srgb_decode_levels(dd_arena* arena, uint32_t top)
{
	uint32_t i;
	float* table = (float*)dd_arena_array(arena, (size_t)top + 1, sizeof(float), _Alignof(float));
	if (table == NULL)
	{
		return NULL;
	}
	for (i = 0; i <= top; ++i)
	{
		table[i] = (float)lf_srgb_decode((double)i / (double)top);
	}
	return table;
}

/* The sRGB encoding of the square root of linear light, which spends its entries where the eye sees steps: near
   black. */
static float* srgb_encode_table(dd_arena* arena)
{
	size_t i;
	float* table = (float*)dd_arena_array(arena, ICC_ENCODE_SIZE, sizeof(float), _Alignof(float));
	if (table == NULL)
	{
		return NULL;
	}
	for (i = 0; i < ICC_ENCODE_SIZE; ++i)
	{
		const double root = (double)i / (ICC_ENCODE_SIZE - 1.0);
		table[i] = (float)lf_srgb_encode(root * root);
	}
	return table;
}

/* The encoding that carries a channel's edit: the inverse of its own tone curve, by the same square root. */
static float* inverse_encode_table(dd_arena* arena, const icc_curve* curve)
{
	size_t i;
	float* table = (float*)dd_arena_array(arena, ICC_ENCODE_SIZE, sizeof(float), _Alignof(float));
	if (table == NULL)
	{
		return NULL;
	}
	for (i = 0; i < ICC_ENCODE_SIZE; ++i)
	{
		const double root = (double)i / (ICC_ENCODE_SIZE - 1.0);
		table[i] = (float)invert_curve(curve, root * root);
	}
	return table;
}

/* A value from a table over 0 to 1, read between its entries. NaN - from a curve that overflowed - reads as 0. */
static float read_table(const float* table, size_t n, float position)
{
	const float scaled = position > 0.0f ? (1.0f < position ? 1.0f : position) : 0.0f;
	const float at = scaled * (float)(n - 1);
	size_t index = (size_t)at;
	if (index > n - 2)
	{
		index = n - 2;
	}
	return table[index] + (table[index + 1] - table[index]) * (at - (float)index);
}

static uint32_t quantize(float v, uint32_t top)
{
	return v > 0.0f ? (uint32_t)(clamp_f(v, 0.0f, 1.0f) * (float)top + 0.5f) : 0u;
}

/* Linear light in sRGB's primaries brought inside the cube sRGB can show by clipping each channel, as a colour-managed
   viewer shows a matrix profile's colours (relative colorimetric). Desaturating towards luminance instead, as
   hdr_mapping fits a colour, would keep hue but wash out the saturated colours a wide gamut is for: Display P3's red
   would come out pink. */
static void fit_to_srgb(const float in[3], float out[3])
{
	out[0] = clamp_f(in[0], 0.0f, 1.0f);
	out[1] = clamp_f(in[1], 0.0f, 1.0f);
	out[2] = clamp_f(in[2], 0.0f, 1.0f);
}

static void times(const float m[9], const float v[3], float out[3])
{
	const float x = m[0] * v[0] + m[1] * v[1] + m[2] * v[2];
	const float y = m[3] * v[0] + m[4] * v[1] + m[5] * v[2];
	const float z = m[6] * v[0] + m[7] * v[1] + m[8] * v[2];
	out[0] = x;
	out[1] = y;
	out[2] = z;
}

static void to_float(const double m[9], float out[9])
{
	size_t i;
	for (i = 0; i < 9; ++i)
	{
		out[i] = (float)m[i];
	}
}

/* The 8-bit mapping: each output channel is the sum of each input channel's linear light times its matrix entry, in
   units of 1/16384 of white, clipped, and encoded by a table of sRGB's curve whose step, at its steepest near black, is
   a fifth of a level. */
static bool map_bytes(dd_arena* arena, const dd_image_view* pixels, const icc_transform* t, dd_image_slice out)
{
	uint8_t* encode = (uint8_t*)dd_arena_alloc_uninit(arena, ICC_BYTE_WHITE + 1, 1);
	int32_t products[9][256];
	size_t output;
	size_t input;
	size_t level;
	size_t i;
	uint32_t y;
	uint32_t x;

	if (encode == NULL)
	{
		return false;
	}
	for (i = 0; i <= ICC_BYTE_WHITE; ++i)
	{
		encode[i] = (uint8_t)lround(lf_srgb_encode((double)i / (double)ICC_BYTE_WHITE) * 255.0);
	}

	/* products[output * 3 + input][level] */
	for (output = 0; output < 3; ++output)
	{
		for (input = 0; input < 3; ++input)
		{
			const double m = t->grey ? (output == input ? 1.0 : 0.0) : t->to_srgb[output * 3 + input];

			for (level = 0; level < 256; ++level)
			{
				const double light = curve_linear(&t->curves[input], (double)level / 255.0) * m * ICC_BYTE_WHITE;
				/* Bounded well past white, and NaN - from a curve that overflowed - taken as black. */
				const double bounded = isnan(light) ? 0.0 : clamp_d(light, -4.0 * ICC_BYTE_WHITE, 4.0 * ICC_BYTE_WHITE);
				products[output * 3 + input][level] = (int32_t)lround(bounded);
			}
		}
	}

	for (y = 0; y < (uint32_t)pixels->height; ++y)
	{
		const uint8_t* source = lf_row_of(pixels, y);
		uint8_t* target = slice_row(out, y);

		for (x = 0; x < (uint32_t)pixels->width; ++x, source += 4, target += 4)
		{
			const uint8_t b = source[0];
			const uint8_t g = source[1];
			const uint8_t r = source[2];
			const uint8_t fourth = source[3];
			size_t channel;
			for (channel = 0; channel < 3; ++channel)
			{
				const int32_t sum = products[channel * 3][r] + products[channel * 3 + 1][g] +
				                    products[channel * 3 + 2][b];
				target[2 - channel] = encode[clamp_i(sum, 0, ICC_BYTE_WHITE)];
			}
			target[3] = fourth;
		}
	}

	return true;
}

/* The 16-bit mapping: each pixel's levels made linear by its own tone curve, taken into sRGB's primaries, and
   encoded. */
static bool map_wide(dd_arena* arena, const dd_image_view* pixels, const icc_transform* t, dd_image_slice out)
{
	const uint32_t top = 65535u;
	float* linear[3];
	float* encode;
	float to_srgb[9];
	uint32_t c;
	uint32_t y;
	uint32_t x;

	for (c = 0; c < 3; ++c)
	{
		linear[c] = linear_levels(arena, top, &t->curves[c]);
		if (linear[c] == NULL)
		{
			return false;
		}
	}
	encode = srgb_encode_table(arena);
	if (encode == NULL)
	{
		return false;
	}
	to_float(t->to_srgb, to_srgb);

	for (y = 0; y < (uint32_t)pixels->height; ++y)
	{
		const uint8_t* source = lf_row_of(pixels, y);
		uint8_t* target = slice_row(out, y);

		for (x = 0; x < (uint32_t)pixels->width; ++x)
		{
			uint32_t v[4];
			uint32_t result[4];
			float light[3];
			float mapped[3];
			float rgb[3];
			uint32_t k;

			read_pixel(pixels->format, source, x, v);
			light[0] = linear[0][v[0]];
			light[1] = linear[1][v[1]];
			light[2] = linear[2][v[2]];

			if (t->grey)
			{
				rgb[0] = light[0];
				rgb[1] = light[1];
				rgb[2] = light[2];
			}
			else
			{
				times(to_srgb, light, mapped);
				fit_to_srgb(mapped, rgb);
			}

			for (k = 0; k < 3; ++k)
			{
				result[k] = quantize(read_table(encode, ICC_ENCODE_SIZE, sqrtf(rgb[k])), top);
			}
			result[3] = v[3];
			write_pixel(pixels->format, target, x, result);
		}
	}

	return true;
}

/* An edit made to the sRGB rendition, carried into the pixels in the profile's own colours. ISO 21496-1's offset: near
   black the edit's change is added rather than multiplied, and a zero is no pole. */
static bool carry_edit(dd_arena* arena, const dd_image_view* pixels, const dd_image_view* before,
                       const dd_image_view* after, dd_image_slice out, const icc_transform* t)
{
	const uint32_t top = top_level(pixels->format);
	const uint32_t before_top = top_level(before->format);
	const uint32_t after_top = top_level(after->format);
	const float offset = 1.0f / 64.0f;
	float* linear[3];
	float* encode[3];
	float* before_light;
	float* after_light;
	float from_srgb[9];
	uint32_t c;
	uint32_t y;
	uint32_t x;

	for (c = 0; c < 3; ++c)
	{
		linear[c] = linear_levels(arena, top, &t->curves[c]);
		encode[c] = inverse_encode_table(arena, &t->curves[c]);
		if (linear[c] == NULL || encode[c] == NULL)
		{
			return false;
		}
	}

	before_light = srgb_decode_levels(arena, before_top);
	if (before_light == NULL)
	{
		return false;
	}
	after_light = before_top == after_top ? before_light : srgb_decode_levels(arena, after_top);
	if (after_light == NULL)
	{
		return false;
	}

	if (t->grey)
	{
		static const double identity[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
		to_float(identity, from_srgb);
	}
	else
	{
		double inverse[9];
		lf_invert3(t->to_srgb, inverse);
		to_float(inverse, from_srgb);
	}

	for (y = 0; y < (uint32_t)pixels->height; ++y)
	{
		const uint8_t* source = lf_row_of(pixels, y);
		const uint8_t* was = lf_row_of(before, y);
		const uint8_t* now = lf_row_of(after, y);
		uint8_t* target = slice_row(out, y);

		for (x = 0; x < (uint32_t)pixels->width; ++x)
		{
			uint32_t v[4];
			uint32_t b[4];
			uint32_t a[4];
			float was_rgb[3];
			float now_rgb[3];
			float was_light[3];
			float now_light[3];
			uint32_t result[4];
			uint32_t k;

			read_pixel(pixels->format, source, x, v);
			read_pixel(before->format, was, x, b);
			read_pixel(after->format, now, x, a);

			if (b[0] == a[0] && b[1] == a[1] && b[2] == a[2] && before_top == after_top)
			{
				write_pixel(pixels->format, target, x, v);
				continue;
			}

			was_rgb[0] = before_light[b[0]];
			was_rgb[1] = before_light[b[1]];
			was_rgb[2] = before_light[b[2]];
			now_rgb[0] = after_light[a[0]];
			now_rgb[1] = after_light[a[1]];
			now_rgb[2] = after_light[a[2]];
			times(from_srgb, was_rgb, was_light);
			times(from_srgb, now_rgb, now_light);

			result[3] = v[3];
			for (k = 0; k < 3; ++k)
			{
				const float scale = (max_f(now_light[k], 0.0f) + offset) / (max_f(was_light[k], 0.0f) + offset);
				const float light = clamp_f((linear[k][v[k]] + offset) * scale - offset, 0.0f, 1.0f);
				result[k] = quantize(read_table(encode[k], ICC_ENCODE_SIZE, sqrtf(light)), top);
			}

			write_pixel(pixels->format, target, x, result);
		}
	}

	return true;
}

/* Gives the scratch's refusal, or the mapping's own failure, as the call's status, once the scratch is restored. */
static dd_status mapping_failed(dd_arena* scratch, dd_arena_mark mark, dd_error* error, const char* text)
{
	const bool refused = scratch->failed;
	const dd_status status = refused ? lf_arena_status(scratch) : DD_UNSUPPORTED;
	dd_arena_restore(scratch, mark);
	return lf_fail(error, status, refused ? "the mapping's scratch ran out" : text);
}

dd_status lf_icc_srgb_mapping(dd_view_u8 profile, dd_arena* scratch, lf_srgb_mapping* out)
{
	dd_arena_mark mark;
	icc_transform t;
	lf_srgb_mapping mapping;
	dd_status status = DD_OK;

	if (scratch == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	mark = dd_arena_save(scratch);
	if (!transform_of(scratch, profile, &t))
	{
		mapping = LF_SRGB_MAPPING_UNMAPPED;
		if (scratch->failed)
		{
			status = lf_arena_status(scratch);
		}
	}
	else
	{
		mapping = is_identity(&t) ? LF_SRGB_MAPPING_SRGB : LF_SRGB_MAPPING_MAPPED;
	}
	dd_arena_restore(scratch, mark);
	if (status == DD_OK)
	{
		*out = mapping;
	}
	return status;
}

bool lf_icc_maps_to_srgb(dd_view_u8 profile, dd_arena* scratch)
{
	lf_srgb_mapping mapping = LF_SRGB_MAPPING_UNMAPPED;
	return lf_icc_srgb_mapping(profile, scratch, &mapping) == DD_OK && mapping == LF_SRGB_MAPPING_MAPPED;
}

dd_status lf_map_icc_to_srgb(const dd_image_view* pixels, dd_view_u8 profile, dd_arena* scratch, dd_image_slice out,
                             dd_error* error)
{
	dd_arena_mark mark;
	icc_transform t;
	bool ok;

	if (pixels == NULL || scratch == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the pixels and scratch must be given");
	}
	if (!is_mappable(pixels->format))
	{
		return lf_fail(error, DD_UNSUPPORTED, "the pixels are not bgrx8, bgra8, rgbx16 or rgba16");
	}
	if (!fits(pixels, pixels->width, pixels->height) ||
	    !lf_image_slice_fits(&out, pixels->format, (uint32_t)pixels->width, (uint32_t)pixels->height))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT,
		               "the pixels or the memory for their mapping do not hold the picture");
	}

	mark = dd_arena_save(scratch);
	ok = transform_of(scratch, profile, &t);
	if (!ok)
	{
		return mapping_failed(scratch, mark, error, "the profile is not one libfiles maps to sRGB");
	}
	if (is_identity(&t))
	{
		return mapping_failed(scratch, mark, error, "the profile is sRGB's own: there is nothing to map");
	}

	ok = is_wide(pixels->format) ? map_wide(scratch, pixels, &t, out) : map_bytes(scratch, pixels, &t, out);
	if (!ok)
	{
		return mapping_failed(scratch, mark, error, "the mapping's tables");
	}
	dd_arena_restore(scratch, mark);
	return DD_OK;
}

dd_status lf_carry_srgb_edit(const dd_image_view* pixels, dd_view_u8 profile, const dd_image_view* before,
                             const dd_image_view* after, dd_arena* scratch, dd_image_slice out, dd_error* error)
{
	dd_arena_mark mark;
	icc_transform t;
	bool ok;

	if (pixels == NULL || before == NULL || after == NULL || scratch == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the pixels, their renditions and scratch must be given");
	}
	if (!is_mappable(pixels->format) || !is_mappable(before->format) || !is_mappable(after->format))
	{
		return lf_fail(error, DD_UNSUPPORTED, "the pixels are not bgrx8, bgra8, rgbx16 or rgba16");
	}
	if (!fits(pixels, pixels->width, pixels->height) || !fits(before, pixels->width, pixels->height) ||
	    !fits(after, pixels->width, pixels->height) ||
	    !lf_image_slice_fits(&out, pixels->format, (uint32_t)pixels->width, (uint32_t)pixels->height))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT,
		               "the pixels, their renditions and the memory for the edit are not one size");
	}

	mark = dd_arena_save(scratch);
	ok = transform_of(scratch, profile, &t);
	if (!ok)
	{
		return mapping_failed(scratch, mark, error, "the profile is not one libfiles maps to sRGB");
	}
	if (is_identity(&t))
	{
		return mapping_failed(scratch, mark, error, "the profile is sRGB's own: there is nothing to carry");
	}

	ok = carry_edit(scratch, pixels, before, after, out, &t);
	if (!ok)
	{
		return mapping_failed(scratch, mark, error, "the edit's tables");
	}
	dd_arena_restore(scratch, mark);
	return DD_OK;
}
