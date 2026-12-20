// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Tests of the video codec header parsers the media scanners share. Each header is built field by field with a
// bit writer and read back, then cut short at every byte and damaged; the configuration records of Diffractor's test
// files are read as FFmpeg reads them.

#include "lf_test_support.h"

#include "media_internal.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static dd_string str(const char* s)
{
	return dd_string_cstr(s);
}

static dd_view_u8 nothing(void)
{
	return lft_zeros(0);
}

/* A video codec header, given the colour defaults the readers start from. */
static lf_video_header video_header(void)
{
	lf_video_header h;
	lf_video_header_reset(&h);
	return h;
}

/* A stream as read_bitmap_info fills it: the colour defaults lf_media_stream_push gives, and the data kind that a
   stream no reader names keeps. */
static lf_media_stream_draft stream_draft(void)
{
	lf_media_stream_draft s;
	memset(&s, 0, sizeof s);
	s.kind = LF_MEDIA_STREAM_KIND_DATA;
	s.video.color_primaries = 2;
	s.video.transfer = 2;
	s.video.matrix = 2;
	return s;
}

/* A parser as media_internal.h declares them all: the data, the arena its text is made in, and the header it fills. */
typedef bool (*parser)(dd_view_u8 data, dd_arena* arena, lf_video_header* out);

static bool parse(parser p, dd_view_u8 data, lf_video_header* h)
{
	return p(data, lft_arena(), h);
}

/* ---- Writing headers
   ----------------------------------------------------------------------------------------------- */

static void flag(lft_msb* w, bool set)
{
	lft_msb_put(w, set ? 1 : 0, 1);
}

static void u(lft_msb* w, uint64_t value, uint32_t n)
{
	lft_msb_put(w, value, n);
}

/* ue(v), for values past 32 bits too. */
static void ue(lft_msb* w, uint64_t value)
{
	const uint64_t code = value + 1;
	uint32_t length = 0;
	while (code >> (length + 1) != 0)
	{
		++length;
	}
	u(w, 0, length);
	u(w, code, length + 1);
}

static void se(lft_msb* w, int64_t value)
{
	ue(w, value > 0 ? 2 * (uint64_t)value - 1 : 2 * (uint64_t)(-value));
}

static void zeros(lft_msb* w)
{
	lft_msb_align(w);
}

/* rbsp_trailing_bits. */
static void trailing(lft_msb* w)
{
	lft_msb_trailing(w);
}

/* MPEG-4's next_start_code(): a zero, then ones to the byte. */
static void stuffing(lft_msb* w)
{
	u(w, 0, 1);
	while (w->count % 8 != 0)
	{
		u(w, 1, 1);
	}
}

static dd_view_u8 bits(const lft_msb* w)
{
	return lft_msb_view(w);
}

static uint32_t hex_digit(char c)
{
	return (uint32_t)(c <= '9' ? c - '0' : c - 'a' + 10);
}

static dd_view_u8 hex(const char* digits)
{
	const size_t n = strlen(digits) / 2;
	lft_buf out = lft_builder();
	size_t i;
	for (i = 0; i < n; ++i)
	{
		lft_put_u8(&out, hex_digit(digits[2 * i]) << 4 | hex_digit(digits[2 * i + 1]));
	}
	return lft_buf_view(&out);
}

/* A NAL unit's payload as an encoder writes it, with emulation prevention bytes put in. */
static dd_view_u8 escape(dd_view_u8 rbsp)
{
	lft_buf out = lft_builder();
	uint32_t zero_run = 0;
	size_t i;
	for (i = 0; i < rbsp.len; ++i)
	{
		const uint8_t c = rbsp.p[i];
		if (zero_run >= 2 && c <= 3)
		{
			lft_put_u8(&out, 3);
			zero_run = 0;
		}
		lft_put_u8(&out, c);
		zero_run = c == 0 ? zero_run + 1 : 0;
	}
	return lft_buf_view(&out);
}

static bool contains(dd_view_u8 data, dd_view_u8 run)
{
	return lft_contains(data, run);
}

static dd_view_u8 first(dd_view_u8 data, size_t n)
{
	return lft_cut(data, n);
}

/* ---- Reading them back
   --------------------------------------------------------------------------------------------- */

static lf_video_header picture(uint32_t width, uint32_t height, uint32_t chroma, uint32_t depth, const char* profile)
{
	lf_video_header h = video_header();
	h.width = width;
	h.height = height;
	h.chroma = chroma;
	h.bit_depth = (uint8_t)depth;
	h.profile = str(profile);
	return h;
}

static lf_video_header* aspect(lf_video_header* h, uint32_t width, uint32_t height)
{
	h->pixel_aspect_width = width;
	h->pixel_aspect_height = height;
	return h;
}

static lf_video_header* colour(lf_video_header* h, uint32_t primaries, uint32_t transfer, uint32_t matrix)
{
	h->color_primaries = (uint8_t)primaries;
	h->transfer = (uint8_t)transfer;
	h->matrix = (uint8_t)matrix;
	return h;
}

/* What a parser that refuses must leave alone. */
static lf_video_header untouched(void)
{
	lf_video_header h = picture(4321, 1234, LF_CHROMA_FORMAT_YUV410, 3, "untouched");
	(void)aspect(&h, 7, 5);
	(void)colour(&h, 77, 78, 79);
	h.alpha = true;
	h.interlaced = true;
	h.full_range = true;
	h.frame_rate = 12.5;
	return h;
}

/* Appends "name a not w; " to out when a and w differ. */
static void number(char* out, size_t cap, const char* name, uint64_t a, uint64_t w)
{
	const size_t used = strlen(out);
	if (a != w && used < cap)
	{
		(void)snprintf(out + used, cap - used, "%s %" PRIu64 " not %" PRIu64 "; ", name, (uint64_t)a, (uint64_t)w);
	}
}

/* How actual differs from wanted, written into out: empty when they agree. */
static void differences(const lf_video_header* actual, const lf_video_header* wanted, char* out, size_t cap)
{
	size_t used;

	out[0] = 0;
	number(out, cap, "width", actual->width, wanted->width);
	number(out, cap, "height", actual->height, wanted->height);
	number(out, cap, "pixel aspect width", actual->pixel_aspect_width, wanted->pixel_aspect_width);
	number(out, cap, "pixel aspect height", actual->pixel_aspect_height, wanted->pixel_aspect_height);
	number(out, cap, "chroma", actual->chroma, wanted->chroma);
	number(out, cap, "bit depth", actual->bit_depth, wanted->bit_depth);
	number(out, cap, "alpha", actual->alpha, wanted->alpha);
	number(out, cap, "interlaced", actual->interlaced, wanted->interlaced);
	number(out, cap, "full range", actual->full_range, wanted->full_range);
	number(out, cap, "primaries", actual->color_primaries, wanted->color_primaries);
	number(out, cap, "transfer", actual->transfer, wanted->transfer);
	number(out, cap, "matrix", actual->matrix, wanted->matrix);
	used = strlen(out);
	if (fabs(actual->frame_rate - wanted->frame_rate) > 1e-9 * (wanted->frame_rate > 1.0 ? wanted->frame_rate : 1.0) &&
	    used < cap)
	{
		(void)snprintf(out + used, cap - used, "frame rate %f not %f; ", actual->frame_rate, wanted->frame_rate);
	}
	used = strlen(out);
	if (!dd_string_eq(actual->profile, wanted->profile) && used < cap)
	{
		(void)snprintf(out + used, cap - used, "profile '%.*s' not '%.*s'; ", (int)actual->profile.len,
		               actual->profile.len != 0 ? (const char*)actual->profile.p : "", (int)wanted->profile.len,
		               wanted->profile.len != 0 ? (const char*)wanted->profile.p : "");
	}
}

static bool same(const lf_video_header* actual, const lf_video_header* wanted)
{
	char text[512];
	differences(actual, wanted, text, sizeof text);
	return text[0] == 0;
}

/* How what the parser reads from data differs from what is wanted, in the test's arena: empty when it is the same. */
static dd_string read_as(parser p, dd_view_u8 data, lf_video_header wanted)
{
	char text[512];
	lf_video_header h = video_header();
	if (!parse(p, data, &h))
	{
		return str("refused");
	}
	differences(&h, &wanted, text, sizeof text);
	return dd_string_of_bytes(lft_str(text));
}

static lf_video_header read(dd_test* t, parser p, dd_view_u8 data)
{
	lf_video_header h = video_header();
	DD_EXPECT(t, parse(p, data, &h));
	return h;
}

/* Refused, with the output left as it was. */
static bool refuses(parser p, dd_view_u8 data)
{
	const lf_video_header before = untouched();
	lf_video_header h = untouched();
	return !parse(p, data, &h) && same(&h, &before);
}

/* Each field read from a header cut short is the whole header's, or one not read: a stated identity matrix is what
   makes 4:4:4 RGB, and it may be cut off. */
static bool agrees(const lf_video_header* part, const lf_video_header* whole)
{
	return (part->width == whole->width || part->width == 0) && (part->height == whole->height || part->height == 0) &&
	       ((part->pixel_aspect_width == whole->pixel_aspect_width &&
	         part->pixel_aspect_height == whole->pixel_aspect_height) ||
	        (part->pixel_aspect_width == 0 && part->pixel_aspect_height == 0)) &&
	       (part->chroma == whole->chroma || part->chroma == LF_CHROMA_FORMAT_UNKNOWN ||
	        (part->chroma == LF_CHROMA_FORMAT_YUV444 && whole->chroma == LF_CHROMA_FORMAT_RGB)) &&
	       (part->bit_depth == whole->bit_depth || part->bit_depth == 0) &&
	       (part->alpha == whole->alpha || !part->alpha) &&
	       (part->interlaced == whole->interlaced || !part->interlaced) &&
	       (part->full_range == whole->full_range || !part->full_range) &&
	       (part->color_primaries == whole->color_primaries || part->color_primaries == 2) &&
	       (part->transfer == whole->transfer || part->transfer == 2) &&
	       (part->matrix == whole->matrix || part->matrix == 2) &&
	       (part->frame_rate == whole->frame_rate || part->frame_rate == 0.0) &&
	       (dd_string_eq(part->profile, whole->profile) || part->profile.len == 0);
}

/* How a header cut short must stand to the whole: agrees, or another rule a test gives with what it needs. */
typedef bool (*agreement)(const lf_video_header* part, const lf_video_header* whole, const void* ctx);

static bool plain_agreement(const lf_video_header* part, const lf_video_header* whole, const void* ctx)
{
	(void)ctx;
	return agrees(part, whole);
}

/* The data in a block of exactly its size from the test's allocator, so a read past its end is a read out of bounds;
   null for none. */
static uint8_t* exact_copy(dd_test* t, dd_view_u8 data)
{
	uint8_t* copy = data.len != 0 ? (uint8_t*)dd_alloc(t->alloc, data.len) : NULL;
	if (copy != NULL)
	{
		memcpy(copy, data.p, data.len);
	}
	return copy;
}

/* Every prefix of a header is refused, the output left alone, or read as one that agrees with the whole header. Each
   prefix is a copy of its own, so a read past its end is a read out of bounds. */
static void check_cut_short_by(dd_test* t, parser p, dd_view_u8 whole, agreement agree, const void* ctx)
{
	const lf_video_header before = untouched();
	lf_video_header full = video_header();
	size_t n;

	DD_EXPECT(t, parse(p, whole, &full));
	for (n = 0; n < whole.len; ++n)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		uint8_t* copy = exact_copy(t, first(whole, n));
		lf_video_header h = untouched();
		const bool ok = parse(p, dd_view_u8_make(copy, copy != NULL ? n : 0), &h) ? agree(&h, &full, ctx)
		                                                                          : same(&h, &before);
		if (!ok)
		{
			char what[640];
			char diff[512];
			differences(&h, &full, diff, sizeof diff);
			(void)snprintf(what, sizeof what, "cut short at %" PRIu64 " of %" PRIu64 " bytes: %s", (uint64_t)n,
			               (uint64_t)whole.len, diff);
			(void)dd_test_failed_at(t, __FILE__, __LINE__, what);
		}
		if (copy != NULL)
		{
			dd_free(t->alloc, copy, n);
		}
		dd_arena_restore(lft_arena(), mark);
	}
}

static void check_cut_short(dd_test* t, parser p, dd_view_u8 whole)
{
	check_cut_short_by(t, p, whole, plain_agreement, NULL);
}

/* One damaged copy read: sane when read, or the output left alone when refused. */
static bool attempt(dd_test* t, parser p, dd_view_u8 damaged)
{
	const lf_video_header before = untouched();
	const dd_arena_mark mark = dd_arena_save(lft_arena());
	uint8_t* copy = exact_copy(t, damaged);
	lf_video_header h = untouched();
	bool sane;

	if (parse(p, dd_view_u8_make(copy, copy != NULL ? damaged.len : 0), &h))
	{
		sane = h.width <= 65535 && h.height <= 65535 && h.frame_rate >= 0 && isfinite(h.frame_rate);
	}
	else
	{
		sane = same(&h, &before);
	}
	if (copy != NULL)
	{
		dd_free(t->alloc, copy, damaged.len);
	}
	dd_arena_restore(lft_arena(), mark);
	return sane;
}

/* A damaged header may read as anything sane, but never out of bounds, and a refusal leaves the output alone: each byte
   flipped in turn, then runs of random bytes written over it. */
static void check_damaged(dd_test* t, parser p, dd_view_u8 whole)
{
	static const uint32_t masks[] = {0x01, 0x10, 0x80, 0xFF};
	dd_slice_u8 damaged = lft_dup(whole);
	uint32_t seed = 0x2545F491u;
	bool sane = true;
	size_t i;
	size_t m;
	int round;
	int j;

	if (damaged.p == NULL || whole.len == 0)
	{
		DD_EXPECT(t, whole.len == 0);
		return;
	}
	for (i = 0; i < whole.len; ++i)
	{
		for (m = 0; m < sizeof masks / sizeof masks[0]; ++m)
		{
			damaged.p[i] = (uint8_t)(whole.p[i] ^ masks[m]);
			sane = attempt(t, p, lft_view(damaged)) && sane;
		}
		damaged.p[i] = whole.p[i];
	}
	for (round = 0; round < 300; ++round)
	{
		memcpy(damaged.p, whole.p, whole.len);
		for (j = 0; j < 1 + round % 6; ++j)
		{
			seed = seed * 1664525u + 1013904223u;
			damaged.p[seed % damaged.len] = (uint8_t)(seed >> 24);
		}
		sane = attempt(t, p, lft_view(damaged)) && sane;
		sane = attempt(t, p, first(lft_view(damaged), seed % damaged.len)) && sane;
	}
	DD_EXPECT(t, sane);
}

/* ---- H.264
   --------------------------------------------------------------------------------------------------------- */

/* The VUI's start, as H.264 and HEVC share it. */
typedef struct vui_fields
{
	int aspect_idc;
	uint32_t sar_width;
	uint32_t sar_height;
	bool signal;
	bool full_range;
	bool colour;
	uint32_t primaries;
	uint32_t transfer;
	uint32_t matrix;
} vui_fields;

static vui_fields vui_default(void)
{
	vui_fields v;
	memset(&v, 0, sizeof v);
	v.aspect_idc = -1;
	v.primaries = 2;
	v.transfer = 2;
	v.matrix = 2;
	return v;
}

static void vui_start(lft_msb* w, const vui_fields* f)
{
	flag(w, f->aspect_idc >= 0);
	if (f->aspect_idc >= 0)
	{
		u(w, (uint32_t)f->aspect_idc, 8);
		if (f->aspect_idc == 255)
		{
			u(w, f->sar_width, 16);
			u(w, f->sar_height, 16);
		}
	}

	/* Overscan information, then the video signal type: PAL, its range and colour. */
	flag(w, true);
	flag(w, false);
	flag(w, f->signal);
	if (f->signal)
	{
		u(w, 1, 3);
		flag(w, f->full_range);
		flag(w, f->colour);
	}
	if (f->signal && f->colour)
	{
		u(w, f->primaries, 8);
		u(w, f->transfer, 8);
		u(w, f->matrix, 8);
	}

	/* The chroma location in each field. */
	flag(w, true);
	ue(w, 1);
	ue(w, 1);
}

typedef struct h264_sps
{
	uint32_t profile_idc;
	uint32_t constraints;
	uint32_t chroma_format_idc;
	bool separate_planes;
	uint32_t luma_depth;
	uint32_t chroma_depth;
	bool scaling_lists;
	uint32_t poc_type;
	uint32_t width_in_mbs;
	uint32_t height_in_map_units;
	bool frame_mbs_only;
	/* Left, right, top and bottom. */
	uint32_t crop[4];
	bool vui;
	vui_fields v;
	bool timing;
	uint32_t units;
	uint32_t scale;
} h264_sps;

static h264_sps h264_default(void)
{
	h264_sps s;
	memset(&s, 0, sizeof s);
	s.profile_idc = 100;
	s.chroma_format_idc = 1;
	s.luma_depth = 8;
	s.chroma_depth = 8;
	s.width_in_mbs = 40;
	s.height_in_map_units = 30;
	s.frame_mbs_only = true;
	s.v = vui_default();
	return s;
}

static bool h264_chroma_profile(uint32_t idc)
{
	static const uint32_t profiles[] = {100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135, 144};
	size_t i;
	for (i = 0; i < sizeof profiles / sizeof profiles[0]; ++i)
	{
		if (profiles[i] == idc)
		{
			return true;
		}
	}
	return false;
}

static dd_view_u8 h264_nal(const h264_sps* s)
{
	lft_msb w = lft_msb_begin();
	bool cropped;
	uint32_t i;
	int j;

	u(&w, s->profile_idc, 8);
	u(&w, s->constraints, 8);
	u(&w, 40, 8);
	ue(&w, 0);
	if (h264_chroma_profile(s->profile_idc))
	{
		ue(&w, s->chroma_format_idc);
		if (s->chroma_format_idc == 3)
		{
			flag(&w, s->separate_planes);
		}
		ue(&w, s->luma_depth - 8);
		ue(&w, s->chroma_depth - 8);
		flag(&w, false);
		flag(&w, s->scaling_lists);

		/* Lists in full, ended early by a zero scale, taken as the default at once, and left out. */
		for (i = 0; s->scaling_lists && i < (s->chroma_format_idc != 3 ? 8u : 12u); ++i)
		{
			const int size = i < 6 ? 16 : 64;
			switch (i % 4)
			{
			case 0:
				flag(&w, true);
				for (j = 0; j < size; ++j)
				{
					se(&w, j % 2 == 0 ? -2 : 3);
				}
				break;
			case 1:
				flag(&w, true);
				se(&w, -8);
				break;
			case 2:
				flag(&w, true);
				se(&w, 5);
				se(&w, 10);
				se(&w, -23);
				break;
			default: flag(&w, false); break;
			}
		}
	}

	ue(&w, 4);
	ue(&w, s->poc_type);
	if (s->poc_type == 0)
	{
		ue(&w, 4);
	}
	if (s->poc_type == 1)
	{
		flag(&w, false);
		se(&w, -1);
		se(&w, 2);
		ue(&w, 3);
		se(&w, 1);
		se(&w, -5);
		se(&w, 100000);
	}

	ue(&w, 4);
	flag(&w, false);
	ue(&w, s->width_in_mbs - 1);
	ue(&w, s->height_in_map_units - 1);
	flag(&w, s->frame_mbs_only);
	if (!s->frame_mbs_only)
	{
		flag(&w, true);
	}
	flag(&w, true);

	cropped = s->crop[0] != 0 || s->crop[1] != 0 || s->crop[2] != 0 || s->crop[3] != 0;
	flag(&w, cropped);
	if (cropped)
	{
		for (i = 0; i < 4; ++i)
		{
			ue(&w, s->crop[i]);
		}
	}
	flag(&w, s->vui);

	if (s->vui)
	{
		vui_start(&w, &s->v);
		flag(&w, s->timing);
		if (s->timing)
		{
			u(&w, s->units, 32);
			u(&w, s->scale, 32);
			flag(&w, true);
		}

		/* NAL HRD parameters for two CPBs, then no VCL HRD, low_delay_hrd_flag, pic_struct_present_flag and the
		   bitstream restriction. */
		flag(&w, true);
		ue(&w, 1);
		u(&w, 4, 4);
		u(&w, 6, 4);
		for (i = 0; i < 2; ++i)
		{
			ue(&w, 10000u * (i + 1));
			ue(&w, 30000);
			flag(&w, i == 1);
		}
		u(&w, 23, 5);
		u(&w, 23, 5);
		u(&w, 23, 5);
		u(&w, 24, 5);
		flag(&w, false);
		flag(&w, false);
		flag(&w, false);
		flag(&w, true);
		flag(&w, true);
		ue(&w, 2);
		ue(&w, 1);
		ue(&w, 16);
		ue(&w, 16);
		ue(&w, 2);
		ue(&w, 4);
	}

	trailing(&w);
	return lft_cat(2, lft_u8s(1, 0x67), escape(bits(&w)));
}

static dd_view_u8 avc_config(const dd_view_u8* sets, size_t count)
{
	lft_buf o = lft_builder();
	size_t i;

	lft_put_u8(&o, 1);
	lft_put_u8(&o, count == 0 || sets[0].len < 2 ? 100u : sets[0].p[1]);
	lft_put(&o, lft_u8s(4, 0, 40, 0xFF, (int)(0xE0 | count)));
	for (i = 0; i < count; ++i)
	{
		lft_put_be16(&o, (uint32_t)sets[i].len);
		lft_put(&o, sets[i]);
	}
	/* One PPS, then the high profiles' extension. */
	lft_put(&o, lft_cat(4, lft_u8s(1, 1), lft_be16(4), lft_u8s(4, 0x68, 0xEB, 0xE3, 0xCB),
	                    lft_u8s(4, 0xFD, 0xF8, 0xF8, 0)));
	return lft_buf_view(&o);
}

/* ---- HEVC
   ---------------------------------------------------------------------------------------------------------- */

typedef struct hevc_sps
{
	uint32_t nal_type;
	uint32_t layer;
	uint32_t profile_idc;
	uint32_t compatibility;
	bool progressive_source;
	bool interlaced_source;
	uint32_t sub_layers;
	uint32_t chroma_format_idc;
	bool separate_planes;
	uint32_t width;
	uint32_t height;
	/* Left, right, top and bottom. */
	uint32_t window[4];
	uint32_t luma_depth;
	uint32_t chroma_depth;
	bool every_sub_layer;
	bool scaling_lists;
	bool pcm;
	bool ref_pic_sets;
	/* When set, the number of short-term sets, and nothing after it. */
	int sets_instead;
	bool long_term;
	bool vui;
	vui_fields v;
	bool field_seq;
	bool display_window;
	bool timing;
	uint32_t units;
	uint32_t scale;
} hevc_sps;

static hevc_sps hevc_default(void)
{
	hevc_sps s;
	memset(&s, 0, sizeof s);
	s.nal_type = 33;
	s.profile_idc = 1;
	s.compatibility = 0x60000000u;
	s.progressive_source = true;
	s.chroma_format_idc = 1;
	s.width = 1920;
	s.height = 1080;
	s.luma_depth = 8;
	s.chroma_depth = 8;
	s.sets_instead = -1;
	s.v = vui_default();
	return s;
}

static void hevc_scaling_lists(lft_msb* w)
{
	uint32_t size;
	uint32_t matrix;
	uint32_t i;

	/* Lists copied from the one before or the default, and lists coded in full. */
	flag(w, true);
	for (size = 0; size < 4; ++size)
	{
		for (matrix = 0; matrix < 6; matrix += size == 3 ? 3 : 1)
		{
			if ((size + matrix) % 2 == 0)
			{
				flag(w, false);
				ue(w, matrix == 0 ? 0 : 1);
			}
			else
			{
				const uint32_t coded = 16u << (2 * size);
				flag(w, true);
				if (size > 1)
				{
					se(w, 4);
				}
				for (i = 0; i < (coded < 64 ? coded : 64); ++i)
				{
					se(w, (int64_t)(i % 3) - 1);
				}
			}
		}
	}
}

static void hevc_ref_pic_sets(lft_msb* w)
{
	int j;

	/* Set 0: pictures 1 and 3 before this one, and 1 after. */
	ue(w, 5);
	ue(w, 2);
	ue(w, 1);
	ue(w, 0);
	flag(w, true);
	ue(w, 1);
	flag(w, true);
	ue(w, 0);
	flag(w, true);
	/* Set 1, from set 0 moved one picture on: -1 lands on this picture, and is dropped though its flag is set; -3 and
	   the move itself are kept, as -2 and +1. */
	flag(w, true);
	flag(w, false);
	ue(w, 0);
	flag(w, true);
	flag(w, false);
	flag(w, true);
	flag(w, false);
	flag(w, false);
	flag(w, true);
	/* Set 2, from set 1's two pictures and its move: none kept. Set 3, from set 2's none and its move of two: that one
	   kept. Set 4, coded empty. */
	flag(w, true);
	flag(w, true);
	ue(w, 3);
	for (j = 0; j < 3; ++j)
	{
		flag(w, false);
		flag(w, false);
	}
	flag(w, true);
	flag(w, false);
	ue(w, 1);
	flag(w, true);
	flag(w, false);
	ue(w, 0);
	ue(w, 0);
}

static void hevc_vui(lft_msb* w, const hevc_sps* s)
{
	uint32_t i;

	vui_start(w, &s->v);
	flag(w, false);
	flag(w, s->field_seq);
	flag(w, s->field_seq);
	flag(w, s->display_window);
	if (s->display_window)
	{
		ue(w, 8);
		ue(w, 8);
		ue(w, 4);
		ue(w, 4);
	}
	flag(w, s->timing);
	if (s->timing)
	{
		/* POC proportional to timing, and HRD parameters: NAL HRD, a CPB for each sub-layer. */
		u(w, s->units, 32);
		u(w, s->scale, 32);
		flag(w, true);
		ue(w, 0);
		flag(w, true);
		flag(w, true);
		flag(w, false);
		flag(w, false);
		u(w, 4, 4);
		u(w, 6, 4);
		u(w, 23, 5);
		u(w, 23, 5);
		u(w, 23, 5);
		for (i = 0; i <= s->sub_layers; ++i)
		{
			flag(w, true);
			ue(w, 0);
			ue(w, 0);
			ue(w, 20000);
			ue(w, 40000);
			flag(w, false);
		}
	}
	flag(w, true);
	flag(w, false);
	flag(w, true);
	flag(w, true);
	ue(w, 0);
	ue(w, 2);
	ue(w, 1);
	ue(w, 15);
	ue(w, 15);
}

static dd_view_u8 hevc_nal(const hevc_sps* s)
{
	lft_msb w = lft_msb_begin();
	bool windowed;
	uint32_t i;
	int j;

	u(&w, 0, 4);
	u(&w, s->sub_layers, 3);
	flag(&w, true);

	/* profile_tier_level, with each sub-layer's level and every other one's profile. */
	u(&w, 0, 2);
	u(&w, 0, 1);
	u(&w, s->profile_idc, 5);
	u(&w, s->compatibility, 32);
	flag(&w, s->progressive_source);
	flag(&w, s->interlaced_source);
	flag(&w, false);
	flag(&w, true);
	u(&w, 0, 43);
	u(&w, 0, 1);
	u(&w, 93, 8);
	for (i = 0; i < s->sub_layers; ++i)
	{
		flag(&w, i % 2 == 0);
		flag(&w, true);
	}
	for (i = s->sub_layers; s->sub_layers > 0 && i < 8; ++i)
	{
		u(&w, 0, 2);
	}
	for (i = 0; i < s->sub_layers; ++i)
	{
		if (i % 2 == 0)
		{
			u(&w, 0, 2);
			u(&w, 0, 1);
			u(&w, s->profile_idc, 5);
			u(&w, s->compatibility, 32);
			u(&w, UINT64_C(0x800000000000), 48);
		}
		u(&w, 90, 8);
	}

	ue(&w, 0);
	ue(&w, s->chroma_format_idc);
	if (s->chroma_format_idc == 3)
	{
		flag(&w, s->separate_planes);
	}
	ue(&w, s->width);
	ue(&w, s->height);

	windowed = s->window[0] != 0 || s->window[1] != 0 || s->window[2] != 0 || s->window[3] != 0;
	flag(&w, windowed);
	if (windowed)
	{
		for (i = 0; i < 4; ++i)
		{
			ue(&w, s->window[i]);
		}
	}

	/* The depths, an 8-bit picture order count, and the buffering of each sub-layer or the last. */
	ue(&w, s->luma_depth - 8);
	ue(&w, s->chroma_depth - 8);
	ue(&w, 4);
	flag(&w, s->every_sub_layer);
	for (i = s->every_sub_layer ? 0u : s->sub_layers; i <= s->sub_layers; ++i)
	{
		ue(&w, 4);
		ue(&w, 2);
		ue(&w, 0);
	}

	/* Block sizes from 8 to 64 and 4 to 32, two transform levels each way. */
	ue(&w, 0);
	ue(&w, 3);
	ue(&w, 0);
	ue(&w, 3);
	ue(&w, 2);
	ue(&w, 2);
	flag(&w, s->scaling_lists);
	if (s->scaling_lists)
	{
		hevc_scaling_lists(&w);
	}

	flag(&w, true);
	flag(&w, true);
	flag(&w, s->pcm);
	if (s->pcm)
	{
		u(&w, 7, 4);
		u(&w, 7, 4);
		ue(&w, 0);
		ue(&w, 1);
		flag(&w, false);
	}

	if (s->sets_instead >= 0)
	{
		ue(&w, (uint32_t)s->sets_instead);
		for (j = 0; j < 40; ++j)
		{
			flag(&w, true);
		}
		trailing(&w);
	}
	else
	{
		if (!s->ref_pic_sets)
		{
			ue(&w, 0);
		}
		else
		{
			hevc_ref_pic_sets(&w);
		}
		flag(&w, s->long_term);
		if (s->long_term)
		{
			ue(&w, 2);
			u(&w, 5, 8);
			flag(&w, true);
			u(&w, 200, 8);
			flag(&w, false);
		}
		flag(&w, true);
		flag(&w, true);
		flag(&w, s->vui);
		if (s->vui)
		{
			hevc_vui(&w, s);
		}
		flag(&w, false);
		trailing(&w);
	}

	return lft_cat(2,
	               lft_u8s(2, (int)((s->nal_type << 1 | s->layer >> 5) & 0xFF),
	                       (int)(((s->layer & 31) << 3 | 1) & 0xFF)),
	               escape(bits(&w)));
}

typedef struct hevc_record
{
	uint32_t profile_idc;
	uint32_t compatibility;
	bool progressive_source;
	bool interlaced_source;
	uint32_t chroma_format_idc;
	uint32_t luma_depth;
} hevc_record;

static hevc_record hevc_record_default(void)
{
	hevc_record r;
	r.profile_idc = 1;
	r.compatibility = 0x60000000u;
	r.progressive_source = true;
	r.interlaced_source = false;
	r.chroma_format_idc = 1;
	r.luma_depth = 8;
	return r;
}

/* An array of an hvcC: its NAL unit type and units. */
typedef struct nal_array
{
	uint32_t type;
	const dd_view_u8* units;
	size_t count;
} nal_array;

static nal_array nal_array_of(uint32_t type, const dd_view_u8* units, size_t count)
{
	nal_array a;
	a.type = type;
	a.units = units;
	a.count = count;
	return a;
}

static dd_view_u8 hevc_config(const hevc_record* r, const nal_array* arrays, size_t count)
{
	lft_buf o = lft_builder();
	size_t i;
	size_t k;

	lft_put_u8(&o, 1);
	lft_put_u8(&o, r->profile_idc);
	lft_put_be32(&o, r->compatibility);
	lft_put_u8(&o, (r->progressive_source ? 0x80u : 0) | (r->interlaced_source ? 0x40u : 0));
	lft_put_u8(&o, 0);
	lft_put_be32(&o, 0);
	lft_put_u8(&o, 93);
	lft_put_be16(&o, 0xF000);
	lft_put_u8(&o, 0xFC);
	lft_put_u8(&o, 0xFC | r->chroma_format_idc);
	lft_put_u8(&o, 0xF8 | (r->luma_depth - 8));
	lft_put_u8(&o, 0xF8 | (r->luma_depth - 8));
	lft_put_be16(&o, 0);
	lft_put_u8(&o, 0x0F);
	lft_put_u8(&o, (uint32_t)count);
	for (i = 0; i < count; ++i)
	{
		lft_put_u8(&o, 0x80 | arrays[i].type);
		lft_put_be16(&o, (uint32_t)arrays[i].count);
		for (k = 0; k < arrays[i].count; ++k)
		{
			lft_put_be16(&o, (uint32_t)arrays[i].units[k].len);
			lft_put(&o, arrays[i].units[k]);
		}
	}
	return lft_buf_view(&o);
}

/* ---- AV1
   ----------------------------------------------------------------------------------------------------------- */

typedef struct av1_sequence
{
	uint32_t profile;
	bool reduced;
	bool timing;
	uint32_t units;
	uint32_t scale;
	bool equal_interval;
	uint32_t ticks_minus_1;
	bool decoder_model;
	bool display_delay;
	uint32_t operating_points;
	uint32_t width;
	uint32_t height;
	bool frame_ids;
	bool order_hint;
	/* 2 when chosen frame by frame, else forced off or on. */
	int screen_content;
	int integer_mv;
	uint32_t depth;
	bool mono;
	bool colour;
	uint32_t primaries;
	uint32_t transfer;
	uint32_t matrix;
	bool full_range;
	/* Profile 2 at 12 bits states its subsampling. */
	bool subsampling_x;
	bool subsampling_y;
} av1_sequence;

static av1_sequence av1_default(void)
{
	av1_sequence s;
	memset(&s, 0, sizeof s);
	s.operating_points = 1;
	s.width = 1920;
	s.height = 1080;
	s.order_hint = true;
	s.screen_content = 2;
	s.integer_mv = 2;
	s.depth = 8;
	s.primaries = 2;
	s.transfer = 2;
	s.matrix = 2;
	s.subsampling_x = true;
	s.subsampling_y = true;
	return s;
}

static uint32_t bits_for(uint32_t value)
{
	uint32_t n = 1;
	while (n < 32 && value >> n != 0)
	{
		++n;
	}
	return n;
}

static void av1_operating_points(lft_msb* w, const av1_sequence* s)
{
	uint32_t i;
	for (i = 0; i < s->operating_points; ++i)
	{
		const uint32_t level = i % 2 == 0 ? 8u : 5u;
		u(w, i == 0 ? 0x10F : 0x103, 12);
		u(w, level, 5);
		if (level > 7)
		{
			flag(w, i == 2);
		}
		if (s->decoder_model)
		{
			flag(w, i != 1);
			if (i != 1)
			{
				u(w, 500, 10);
				u(w, 300, 10);
				flag(w, false);
			}
		}
		if (s->display_delay)
		{
			flag(w, i != 2);
			if (i != 2)
			{
				u(w, 9, 4);
			}
		}
	}
}

static void av1_color_config(lft_msb* w, const av1_sequence* s)
{
	flag(w, s->depth > 8);
	if (s->profile == 2 && s->depth > 8)
	{
		flag(w, s->depth == 12);
	}
	if (s->profile != 1)
	{
		flag(w, s->mono);
	}
	flag(w, s->colour);
	if (s->colour)
	{
		u(w, s->primaries, 8);
		u(w, s->transfer, 8);
		u(w, s->matrix, 8);
	}
	if (s->mono)
	{
		flag(w, s->full_range);
		return;
	}
	if (!(s->colour && s->primaries == 1 && s->transfer == 13 && s->matrix == 0))
	{
		const bool stated = s->profile == 2 && s->depth == 12;
		const bool x = s->profile == 0 || (s->profile == 2 && (!stated || s->subsampling_x));
		const bool y = s->profile == 0 || (stated && x && s->subsampling_y);

		flag(w, s->full_range);
		if (stated)
		{
			flag(w, x);
			if (x)
			{
				flag(w, y);
			}
		}
		if (x && y)
		{
			u(w, 1, 2);
		}
	}
	flag(w, false);
}

static dd_view_u8 av1_payload(const av1_sequence* s)
{
	lft_msb w = lft_msb_begin();
	const uint32_t width_bits = bits_for(s->width - 1);
	const uint32_t height_bits = bits_for(s->height - 1);

	u(&w, s->profile, 3);
	flag(&w, false);
	flag(&w, s->reduced);
	if (s->reduced)
	{
		u(&w, 8, 5);
	}
	else
	{
		flag(&w, s->timing);
		if (s->timing)
		{
			/* uvlc() is ue(v)'s code. */
			u(&w, s->units, 32);
			u(&w, s->scale, 32);
			flag(&w, s->equal_interval);
			if (s->equal_interval)
			{
				ue(&w, s->ticks_minus_1);
			}
			flag(&w, s->decoder_model);
			if (s->decoder_model)
			{
				u(&w, 9, 5);
				u(&w, 1001, 32);
				u(&w, 15, 5);
				u(&w, 20, 5);
			}
		}
		flag(&w, s->display_delay);
		u(&w, s->operating_points - 1, 5);
		av1_operating_points(&w, s);
	}

	u(&w, width_bits - 1, 4);
	u(&w, height_bits - 1, 4);
	u(&w, s->width - 1, width_bits);
	u(&w, s->height - 1, height_bits);
	if (!s->reduced)
	{
		flag(&w, s->frame_ids);
		if (s->frame_ids)
		{
			u(&w, 5, 4);
			u(&w, 2, 3);
		}
	}
	flag(&w, false);
	flag(&w, true);
	flag(&w, true);
	if (!s->reduced)
	{
		flag(&w, true);
		flag(&w, true);
		flag(&w, true);
		flag(&w, true);
		flag(&w, s->order_hint);
		if (s->order_hint)
		{
			flag(&w, true);
			flag(&w, true);
		}
		flag(&w, s->screen_content == 2);
		if (s->screen_content != 2)
		{
			flag(&w, s->screen_content == 1);
		}
		if (s->screen_content != 0)
		{
			flag(&w, s->integer_mv == 2);
			if (s->integer_mv != 2)
			{
				flag(&w, s->integer_mv == 1);
			}
		}
		if (s->order_hint)
		{
			u(&w, 6, 3);
		}
	}
	flag(&w, false);
	flag(&w, true);
	flag(&w, true);
	av1_color_config(&w, s);
	flag(&w, false);
	trailing(&w);
	return bits(&w);
}

/* An OBU, its size in size_bytes bytes of leb128 when it has a size field. */
static dd_view_u8 obu_of(uint32_t type, dd_view_u8 payload, bool size_field, bool extension, uint32_t size_bytes)
{
	lft_buf o = lft_builder();

	lft_put_u8(&o, type << 3 | (extension ? 4u : 0) | (size_field ? 2u : 0));
	if (extension)
	{
		lft_put_u8(&o, 0x28);
	}
	if (size_field)
	{
		size_t v = payload.len;
		uint32_t i;
		for (i = 0;; ++i)
		{
			const uint32_t low = (uint32_t)(v & 0x7F);
			v >>= 7;
			if (v == 0 && i + 1 >= size_bytes)
			{
				lft_put_u8(&o, low);
				break;
			}
			lft_put_u8(&o, 0x80 | low);
		}
	}
	lft_put(&o, payload);
	return lft_buf_view(&o);
}

static dd_view_u8 obu(uint32_t type, dd_view_u8 payload)
{
	return obu_of(type, payload, true, false, 1);
}

static dd_view_u8 av1_config(uint32_t profile, uint32_t flags, dd_view_u8 obus)
{
	return lft_cat(2, lft_u8s(4, 0x81, (int)(profile << 5 | 8), (int)flags, 0), obus);
}

/* ---- VP9
   ----------------------------------------------------------------------------------------------------------- */

typedef struct vp9_header
{
	uint32_t marker;
	uint32_t profile;
	bool reserved;
	bool existing;
	bool key;
	bool show;
	bool error_resilient;
	bool intra_only;
	uint32_t sync;
	uint32_t depth;
	uint32_t space;
	bool full_range;
	bool x;
	bool y;
	bool colour_reserved;
	/* An inter frame's reference whose size it takes, or -1 for a size of its own. */
	int found_ref;
	uint32_t width;
	uint32_t height;
} vp9_header;

static vp9_header vp9_default(void)
{
	vp9_header f;
	memset(&f, 0, sizeof f);
	f.marker = 2;
	f.key = true;
	f.show = true;
	f.sync = 0x498342;
	f.depth = 8;
	f.space = 2;
	f.x = true;
	f.y = true;
	f.found_ref = -1;
	f.width = 352;
	f.height = 288;
	return f;
}

static void vp9_color_config(lft_msb* w, const vp9_header* f)
{
	if (f->profile >= 2)
	{
		flag(w, f->depth == 12);
	}
	u(w, f->space, 3);
	if (f->space != 7)
	{
		flag(w, f->full_range);
		if (f->profile == 1 || f->profile == 3)
		{
			flag(w, f->x);
			flag(w, f->y);
			flag(w, f->colour_reserved);
		}
	}
	else if (f->profile == 1 || f->profile == 3)
	{
		flag(w, f->colour_reserved);
	}
}

static dd_view_u8 vp9_frame(const vp9_header* f)
{
	lft_msb w = lft_msb_begin();
	bool sized = true;
	uint32_t i;
	int r;

	u(&w, f->marker, 2);
	u(&w, f->profile & 1, 1);
	u(&w, f->profile >> 1, 1);
	if (f->profile == 3)
	{
		flag(&w, f->reserved);
	}
	flag(&w, f->existing);
	if (f->existing)
	{
		u(&w, 3, 3);
		zeros(&w);
		return bits(&w);
	}
	flag(&w, !f->key);
	flag(&w, f->show);
	flag(&w, f->error_resilient);

	if (f->key)
	{
		u(&w, f->sync, 24);
		vp9_color_config(&w, f);
	}
	else
	{
		if (!f->show)
		{
			flag(&w, f->intra_only);
		}
		if (!f->error_resilient)
		{
			u(&w, 0, 2);
		}
		if (f->intra_only)
		{
			u(&w, f->sync, 24);
			if (f->profile > 0)
			{
				vp9_color_config(&w, f);
			}
			u(&w, 0xFF, 8);
		}
		else
		{
			u(&w, 1, 8);
			for (i = 0; i < 3; ++i)
			{
				u(&w, i, 3);
				flag(&w, false);
			}
			for (r = 0; r < 3; ++r)
			{
				flag(&w, r == f->found_ref);
				if (r == f->found_ref)
				{
					break;
				}
			}
			sized = f->found_ref < 0;
		}
	}

	if (sized)
	{
		u(&w, f->width - 1, 16);
		u(&w, f->height - 1, 16);
	}
	/* Render size, then what the header holds after it. */
	flag(&w, false);
	u(&w, 0x5A5A, 16);
	zeros(&w);
	return bits(&w);
}

/* ---- MPEG-4 Part 2
   ------------------------------------------------------------------------------------------------- */

typedef struct mpeg4_stream
{
	bool sequence;
	uint32_t profile_level;
	bool object;
	uint32_t object_verid;
	bool signal;
	bool full_range;
	bool colour;
	uint32_t primaries;
	uint32_t transfer;
	uint32_t matrix;
	uint32_t type;
	uint32_t layer_verid;
	uint32_t aspect;
	uint32_t par_width;
	uint32_t par_height;
	bool control;
	bool vbv;
	uint32_t shape;
	uint32_t resolution;
	bool fixed_rate;
	uint32_t increment;
	uint32_t width;
	uint32_t height;
	bool interlaced;
	uint32_t sprite;
	bool not_8_bit;
	uint32_t depth;
} mpeg4_stream;

static mpeg4_stream mpeg4_default(void)
{
	mpeg4_stream s;
	memset(&s, 0, sizeof s);
	s.sequence = true;
	s.profile_level = 0xF5;
	s.object = true;
	s.primaries = 2;
	s.transfer = 2;
	s.matrix = 2;
	s.type = 17;
	s.aspect = 1;
	s.resolution = 30000;
	s.increment = 1001;
	s.width = 720;
	s.height = 480;
	s.depth = 8;
	return s;
}

static void mpeg4_layer(lft_msb* w, const mpeg4_stream* s, uint32_t verid)
{
	flag(w, false);
	u(w, s->type, 8);
	flag(w, s->layer_verid != 0);
	if (s->layer_verid != 0)
	{
		u(w, s->layer_verid, 4);
		u(w, 1, 3);
	}
	u(w, s->aspect, 4);
	if (s->aspect == 15)
	{
		u(w, s->par_width, 8);
		u(w, s->par_height, 8);
	}
	flag(w, s->control);
	if (s->control)
	{
		u(w, 1, 2);
		flag(w, true);
		flag(w, s->vbv);
		if (s->vbv)
		{
			u(w, 0x1234, 15);
			flag(w, true);
			u(w, 0x22, 15);
			flag(w, true);
			u(w, 0x111, 15);
			flag(w, true);
			u(w, 3, 3);
			u(w, 0x400, 11);
			flag(w, true);
			u(w, 0x7FFF, 15);
			flag(w, true);
		}
	}

	u(w, s->shape, 2);
	if (s->shape == 3 && verid != 1)
	{
		u(w, 0, 4);
	}
	flag(w, true);
	u(w, s->resolution, 16);
	flag(w, true);
	flag(w, s->fixed_rate);
	if (s->fixed_rate)
	{
		u(w, s->increment, bits_for(s->resolution - 1));
	}

	if (s->shape != 2)
	{
		if (s->shape == 0)
		{
			flag(w, true);
			u(w, s->width, 13);
			flag(w, true);
			u(w, s->height, 13);
			flag(w, true);
		}
		flag(w, s->interlaced);
		flag(w, true);
		u(w, s->sprite, verid == 1 ? 1 : 2);
		if (s->sprite == 1 || s->sprite == 2)
		{
			if (s->sprite == 1)
			{
				u(w, 800, 13);
				flag(w, true);
				u(w, 600, 13);
				flag(w, true);
				u(w, 16, 13);
				flag(w, true);
				u(w, 16, 13);
				flag(w, true);
			}
			u(w, 2, 6);
			u(w, 1, 2);
			flag(w, false);
			if (s->sprite == 1)
			{
				flag(w, false);
			}
		}
		if (verid != 1 && s->shape != 0)
		{
			flag(w, true);
		}
		flag(w, s->not_8_bit);
		if (s->not_8_bit)
		{
			u(w, 4, 4);
			u(w, s->depth, 4);
		}
		/* quant_type, then complexity estimation, resync markers and data partitioning, and no scalability. */
		flag(w, false);
		if (verid != 1)
		{
			flag(w, false);
		}
		flag(w, true);
		flag(w, true);
		flag(w, false);
		if (verid != 1)
		{
			flag(w, false);
			flag(w, false);
		}
		flag(w, false);
	}
	stuffing(w);
}

static dd_view_u8 mpeg4_headers(const mpeg4_stream* s)
{
	const uint32_t verid = s->layer_verid != 0 ? s->layer_verid : s->object_verid != 0 ? s->object_verid : 1;
	lft_buf o = lft_builder();
	lft_msb w = lft_msb_begin();

	if (s->sequence)
	{
		lft_put_be32(&o, 0x1B0);
		lft_put_u8(&o, s->profile_level);
	}
	if (s->object)
	{
		lft_msb v = lft_msb_begin();
		flag(&v, s->object_verid != 0);
		if (s->object_verid != 0)
		{
			u(&v, s->object_verid, 4);
			u(&v, 1, 3);
		}
		u(&v, 1, 4);
		flag(&v, s->signal);
		if (s->signal)
		{
			u(&v, 5, 3);
			flag(&v, s->full_range);
			flag(&v, s->colour);
		}
		if (s->signal && s->colour)
		{
			u(&v, s->primaries, 8);
			u(&v, s->transfer, 8);
			u(&v, s->matrix, 8);
		}
		stuffing(&v);
		lft_put_be32(&o, 0x1B5);
		lft_put(&o, bits(&v));
	}

	/* A video object, then user data, before the layer. */
	lft_put_be32(&o, 0x100);
	lft_put_be32(&o, 0x1B2);
	lft_put_text(&o, "encoder");
	mpeg4_layer(&w, s, verid);
	lft_put_be32(&o, 0x120);
	lft_put(&o, bits(&w));
	/* The first VOP's start. */
	lft_put_be32(&o, 0x1B6);
	lft_put(&o, lft_u8s(3, 0x10, 0x00, 0x31));
	return lft_buf_view(&o);
}

/* ---- MPEG-1 and MPEG-2
   --------------------------------------------------------------------------------------------- */

typedef struct mpeg12_stream
{
	uint32_t width;
	uint32_t height;
	uint32_t aspect;
	uint32_t rate;
	bool marker;
	bool intra_matrix;
	bool non_intra_matrix;
	bool extension;
	uint32_t indication;
	bool progressive;
	uint32_t chroma;
	uint32_t rate_n;
	uint32_t rate_d;
	bool user_data;
	bool display;
	bool colour;
	uint32_t primaries;
	uint32_t transfer;
	uint32_t matrix;
} mpeg12_stream;

static mpeg12_stream mpeg12_default(void)
{
	mpeg12_stream s;
	memset(&s, 0, sizeof s);
	s.width = 720;
	s.height = 480;
	s.aspect = 3;
	s.rate = 4;
	s.marker = true;
	s.extension = true;
	s.indication = 0x48;
	s.chroma = 1;
	s.primaries = 2;
	s.transfer = 2;
	s.matrix = 2;
	return s;
}

static dd_view_u8 mpeg12_headers(const mpeg12_stream* s)
{
	lft_msb w = lft_msb_begin();
	lft_buf o = lft_builder();
	uint32_t i;

	u(&w, s->width & 0xFFF, 12);
	u(&w, s->height & 0xFFF, 12);
	u(&w, s->aspect, 4);
	u(&w, s->rate, 4);
	u(&w, 0x3FFFF, 18);
	flag(&w, s->marker);
	u(&w, 112, 10);
	flag(&w, false);
	flag(&w, s->intra_matrix);
	for (i = 0; s->intra_matrix && i < 64; ++i)
	{
		u(&w, 8u + i, 8);
	}
	flag(&w, s->non_intra_matrix);
	for (i = 0; s->non_intra_matrix && i < 64; ++i)
	{
		u(&w, 16, 8);
	}
	lft_put_be32(&o, 0x1B3);
	lft_put(&o, bits(&w));

	if (s->extension)
	{
		lft_msb e = lft_msb_begin();
		u(&e, 1, 4);
		u(&e, s->indication, 8);
		flag(&e, s->progressive);
		u(&e, s->chroma, 2);
		u(&e, s->width >> 12, 2);
		u(&e, s->height >> 12, 2);
		u(&e, 0, 12);
		flag(&e, true);
		u(&e, 0, 8);
		flag(&e, false);
		u(&e, s->rate_n, 2);
		u(&e, s->rate_d, 5);
		lft_put_be32(&o, 0x1B5);
		lft_put(&o, bits(&e));
	}
	if (s->user_data)
	{
		lft_put_be32(&o, 0x1B2);
		lft_put_text(&o, "user data");
	}
	if (s->display)
	{
		lft_msb d = lft_msb_begin();
		u(&d, 2, 4);
		u(&d, 1, 3);
		flag(&d, s->colour);
		if (s->colour)
		{
			u(&d, s->primaries, 8);
			u(&d, s->transfer, 8);
			u(&d, s->matrix, 8);
		}
		u(&d, s->width, 14);
		flag(&d, true);
		u(&d, s->height, 14);
		zeros(&d);
		lft_put_be32(&o, 0x1B5);
		lft_put(&o, bits(&d));
	}

	/* A GOP header follows. */
	lft_put_be32(&o, 0x1B8);
	lft_put(&o, lft_u8s(4, 0x00, 0x08, 0x00, 0x40));
	return lft_buf_view(&o);
}

static bool mpeg2_agreement(const lf_video_header* part, const lf_video_header* whole, const void* ctx)
{
	return agrees(part, whole) || same(part, (const lf_video_header*)ctx);
}

/* A header cut short where its sequence header ends is MPEG-1's: there is no extension to say otherwise. */
static void check_mpeg2_cut_short(dd_test* t, dd_view_u8 headers, size_t header_end)
{
	const lf_video_header mpeg1 = read(t, lf_parse_mpeg12_video, first(headers, header_end));
	DD_EXPECT_EQ_U64(t, 0, mpeg1.profile.len);
	check_cut_short_by(t, lf_parse_mpeg12_video, headers, mpeg2_agreement, &mpeg1);
}

/* ---- Motion JPEG
   --------------------------------------------------------------------------------------------------- */

/* A component: its ID and its sampling factors. */
typedef struct jpeg_component
{
	uint8_t id;
	uint8_t sampling;
} jpeg_component;

static const jpeg_component ycbcr420[] = {{1, 0x22}, {2, 0x11}, {3, 0x11}};

static dd_view_u8 jpeg_frame_with(uint32_t sof, uint32_t precision, uint32_t width, uint32_t height,
                                  const jpeg_component* components, size_t count, dd_view_u8 markers)
{
	const uint32_t n = (uint32_t)count;
	lft_buf o = lft_builder();
	uint32_t i;

	lft_put(&o, lft_u8s(2, 0xFF, 0xD8));
	lft_put(&o, markers);
	lft_put(&o, lft_cat(3, lft_u8s(2, 0xFF, 0xDB), lft_be16(67), lft_u8s(1, 0)));
	for (i = 0; i < 64; ++i)
	{
		lft_put_u8(&o, 1 + i % 7);
	}
	lft_put(&o, lft_cat(6, lft_u8s(2, 0xFF, (int)sof), lft_be16(8 + 3 * n), lft_u8s(1, (int)precision),
	                    lft_be16(height), lft_be16(width), lft_u8s(1, (int)n)));
	for (i = 0; i < n; ++i)
	{
		lft_put(&o, lft_u8s(3, components[i].id, components[i].sampling, 0));
	}

	/* A Huffman table, the scan with a stuffed byte, and the end. */
	lft_put(&o, lft_cat(5, lft_u8s(2, 0xFF, 0xC4), lft_be16(20), lft_u8s(2, 0, 1), lft_zeros(15), lft_u8s(1, 0)));
	lft_put(&o, lft_cat(3, lft_u8s(2, 0xFF, 0xDA), lft_be16(6 + 2 * n), lft_u8s(1, (int)n)));
	for (i = 0; i < n; ++i)
	{
		lft_put(&o, lft_u8s(2, components[i].id, 0));
	}
	lft_put(&o, lft_u8s(9, 0, 63, 0, 0x12, 0xFF, 0x00, 0x34, 0xFF, 0xD9));
	return lft_buf_view(&o);
}

static dd_view_u8 jpeg_frame(uint32_t sof, uint32_t precision, uint32_t width, uint32_t height,
                             const jpeg_component* components, size_t count)
{
	return jpeg_frame_with(sof, precision, width, height, components, count, nothing());
}

static dd_view_u8 avi1(uint32_t polarity)
{
	return lft_cat(6, lft_u8s(2, 0xFF, 0xE0), lft_be16(16), lft_str("AVI1"), lft_u8s(2, (int)polarity, 0),
	               lft_be32(4000), lft_be32(3990));
}

static dd_view_u8 adobe(uint32_t transform)
{
	return lft_cat(7, lft_u8s(2, 0xFF, 0xEE), lft_be16(14), lft_str("Adobe"), lft_be16(100), lft_be16(0), lft_be16(0),
	               lft_u8s(1, (int)transform));
}

static dd_view_u8 jpeg_comment(const char* comment)
{
	return lft_cat(3, lft_u8s(2, 0xFF, 0xFE), lft_be16((uint32_t)strlen(comment) + 2), lft_str(comment));
}

/* ---- Theora
   -------------------------------------------------------------------------------------------------------- */

typedef struct theora_info
{
	uint32_t major;
	uint32_t minor;
	uint32_t frame_width;
	uint32_t frame_height;
	uint32_t width;
	uint32_t height;
	uint32_t x;
	uint32_t y;
	uint32_t rate_numerator;
	uint32_t rate_denominator;
	uint32_t aspect_numerator;
	uint32_t aspect_denominator;
	uint32_t colour_space;
	uint32_t pixel_format;
} theora_info;

static theora_info theora_default(void)
{
	theora_info i;
	i.major = 3;
	i.minor = 2;
	i.frame_width = 1920;
	i.frame_height = 1088;
	i.width = 1920;
	i.height = 1080;
	i.x = 0;
	i.y = 8;
	i.rate_numerator = 30000;
	i.rate_denominator = 1001;
	i.aspect_numerator = 1;
	i.aspect_denominator = 1;
	i.colour_space = 2;
	i.pixel_format = 0;
	return i;
}

static dd_view_u8 theora_header(const theora_info* info)
{
	lft_msb w = lft_msb_begin();
	u(&w, info->frame_width / 16, 16);
	u(&w, info->frame_height / 16, 16);
	u(&w, info->width, 24);
	u(&w, info->height, 24);
	u(&w, info->x, 8);
	u(&w, info->y, 8);
	u(&w, info->rate_numerator, 32);
	u(&w, info->rate_denominator, 32);
	u(&w, info->aspect_numerator, 24);
	u(&w, info->aspect_denominator, 24);
	u(&w, info->colour_space, 8);
	u(&w, 500000, 24);
	u(&w, 48, 6);
	u(&w, 6, 5);
	u(&w, info->pixel_format, 2);
	u(&w, 0, 3);
	return lft_cat(3, lft_u8s(1, 0x80), lft_str("theora"),
	               lft_cat(2, lft_u8s(3, (int)info->major, (int)info->minor, 1), bits(&w)));
}

/* ---- DV
   ------------------------------------------------------------------------------------------------------------ */

typedef struct dv_info
{
	bool fifty;
	uint32_t apt;
	/* The VAUX source pack's signal type, or -1 for none. */
	int signal_type;
	/* The source control pack's DISP, or -1 for none. */
	int display;
	bool interlaced;
	size_t blocks;
} dv_info;

static dv_info dv_default(void)
{
	dv_info d;
	d.fifty = false;
	d.apt = 0;
	d.signal_type = -1;
	d.display = -1;
	d.interlaced = true;
	d.blocks = 6;
	return d;
}

static void dv_block_id(dd_slice_u8 f, size_t block, uint8_t id, uint8_t block_number)
{
	if (block * 80 + 3 <= f.len)
	{
		f.p[block * 80] = id;
		f.p[block * 80 + 1] = 0x07;
		f.p[block * 80 + 2] = block_number;
	}
}

static dd_view_u8 dv_frame(const dv_info* d)
{
	const dd_slice_u8 f = lft_dup(lft_fill(d->blocks * 80, 0xFF));
	uint8_t k;

	if (f.p == NULL || f.len < 5)
	{
		return lft_view(f);
	}
	/* The header block, two subcode blocks and three VAUX blocks. */
	dv_block_id(f, 0, 0x1F, 0);
	f.p[3] = d->fifty ? 0xBF : 0x3F;
	f.p[4] = (uint8_t)(0xF8 | d->apt);
	dv_block_id(f, 1, 0x3F, 0);
	dv_block_id(f, 2, 0x3F, 1);
	for (k = 0; k < 3; ++k)
	{
		dv_block_id(f, 3u + k, 0x5F, k);
	}
	if (d->signal_type >= 0 && f.len > 457)
	{
		f.p[448] = 0x60;
		f.p[451] = (uint8_t)((d->fifty ? 0xE0 : 0xC0) | d->signal_type);
	}
	if (d->display >= 0 && f.len > 457)
	{
		f.p[453] = 0x61;
		f.p[454] = 0x3F;
		f.p[455] = (uint8_t)(0xC8 | d->display);
		f.p[456] = d->interlaced ? 0xD0 : 0xC0;
	}
	return lft_view(f);
}

/* ---- VC-1
   ---------------------------------------------------------------------------------------------------------- */

/* STRUCT_C, the sequence layer of the Simple, Main and Complex profiles. */
typedef struct vc1_struct_c
{
	uint32_t profile;
	bool y411;
	bool sprite;
	bool fast_transform;
	bool fast_chroma;
	bool extended_mv;
	bool transtab;
	uint32_t sprite_width;
	uint32_t sprite_height;
	/* The bit after a sprite's RES_X8, which FFmpeg cannot decode when set. */
	bool sprite_feature;
} vc1_struct_c;

static vc1_struct_c struct_c_default(void)
{
	vc1_struct_c c;
	memset(&c, 0, sizeof c);
	c.profile = 1;
	c.fast_transform = true;
	c.fast_chroma = true;
	c.sprite_width = 320;
	c.sprite_height = 240;
	return c;
}

static dd_view_u8 struct_c(const vc1_struct_c* c)
{
	lft_msb w = lft_msb_begin();

	u(&w, c->profile, 2);
	flag(&w, c->y411);
	flag(&w, c->sprite);
	u(&w, 4, 3);
	u(&w, 23, 5);
	/* LOOPFILTER, RES_X8, MULTIRES and RES_FASTTX; FASTUVMC, EXTENDED_MV, DQUANT, VSTRANSFORM and RES_TRANSTAB;
	   OVERLAP, RESYNCMARKER, RANGERED, MAXBFRAMES, QUANTIZER and FINTERPFLAG. */
	flag(&w, c->profile != 0);
	flag(&w, false);
	flag(&w, false);
	flag(&w, c->fast_transform);
	flag(&w, c->fast_chroma);
	flag(&w, c->extended_mv);
	u(&w, 1, 2);
	flag(&w, true);
	flag(&w, c->transtab);
	flag(&w, true);
	flag(&w, false);
	flag(&w, false);
	u(&w, 1, 3);
	u(&w, 2, 2);
	flag(&w, false);

	/* A sprite's size, frame rate, RES_X8, the bit after it and the slice code; else RES_RTM_FLAG. */
	if (c->sprite)
	{
		u(&w, c->sprite_width, 11);
		u(&w, c->sprite_height, 11);
		u(&w, 15, 5);
		flag(&w, false);
		flag(&w, c->sprite_feature);
		u(&w, 0, 3);
	}
	else
	{
		flag(&w, true);
	}
	zeros(&w);
	return bits(&w);
}

/* The Advanced profile's sequence header, from PROFILE on. */
typedef struct vc1_header
{
	uint32_t level;
	uint32_t chroma;
	uint32_t coded_width;
	uint32_t coded_height;
	bool pulldown;
	bool interlace;
	bool psf;
	bool display;
	uint32_t display_width;
	uint32_t display_height;
	/* ASPECT_RATIO, -1 for none; at 15, the shape it states. */
	int ratio;
	uint32_t ratio_width;
	uint32_t ratio_height;
	/* FRAMERATENR and FRAMERATEDR, or FRAMERATEEXP; -1 for none. */
	int rate_nr;
	uint32_t rate_dr;
	int rate_exp;
	bool colour;
	uint32_t primaries;
	uint32_t transfer;
	uint32_t matrix;
	/* HRD_NUM_LEAKY_BUCKETS, -1 for no HRD parameters. */
	int buckets;
} vc1_header;

static vc1_header vc1_default(void)
{
	vc1_header a;
	memset(&a, 0, sizeof a);
	a.level = 3;
	a.chroma = 1;
	a.coded_width = 1920;
	a.coded_height = 1080;
	a.display_width = 1920;
	a.display_height = 1080;
	a.ratio = -1;
	a.ratio_width = 1;
	a.ratio_height = 1;
	a.rate_nr = -1;
	a.rate_dr = 1;
	a.rate_exp = -1;
	a.primaries = 1;
	a.transfer = 1;
	a.matrix = 1;
	a.buckets = -1;
	return a;
}

static dd_view_u8 vc1_header_bits(const vc1_header* a)
{
	lft_msb w = lft_msb_begin();
	int i;

	u(&w, 3, 2);
	u(&w, a->level, 3);
	u(&w, a->chroma, 2);
	u(&w, 7, 3);
	u(&w, 31, 5);
	flag(&w, true);
	u(&w, a->coded_width / 2 - 1, 12);
	u(&w, a->coded_height / 2 - 1, 12);
	/* PULLDOWN, INTERLACE, TFCNTRFLAG, FINTERPFLAG, a reserved bit, PSF and DISPLAY_EXT. */
	flag(&w, a->pulldown);
	flag(&w, a->interlace);
	flag(&w, false);
	flag(&w, false);
	flag(&w, true);
	flag(&w, a->psf);
	flag(&w, a->display);

	if (a->display)
	{
		u(&w, a->display_width - 1, 14);
		u(&w, a->display_height - 1, 14);
		flag(&w, a->ratio >= 0);
		if (a->ratio >= 0)
		{
			u(&w, (uint32_t)a->ratio, 4);
		}
		if (a->ratio == 15)
		{
			u(&w, a->ratio_width - 1, 8);
			u(&w, a->ratio_height - 1, 8);
		}
		flag(&w, a->rate_nr >= 0 || a->rate_exp >= 0);
		if (a->rate_exp >= 0)
		{
			flag(&w, true);
			u(&w, (uint32_t)a->rate_exp, 16);
		}
		else if (a->rate_nr >= 0)
		{
			flag(&w, false);
			u(&w, (uint32_t)a->rate_nr, 8);
			u(&w, a->rate_dr, 4);
		}
		flag(&w, a->colour);
		if (a->colour)
		{
			u(&w, a->primaries, 8);
			u(&w, a->transfer, 8);
			u(&w, a->matrix, 8);
		}
	}

	flag(&w, a->buckets >= 0);
	if (a->buckets >= 0)
	{
		/* BIT_RATE_EXPONENT and BUFFER_SIZE_EXPONENT, then each bucket's HRD_RATE and HRD_BUFFER. */
		u(&w, (uint32_t)a->buckets, 5);
		u(&w, 9, 4);
		u(&w, 11, 4);
		for (i = 0; i < a->buckets; ++i)
		{
			u(&w, 0x1234, 16);
			u(&w, 0x0567, 16);
		}
	}
	trailing(&w);
	return bits(&w);
}

/* An entry point. Its quantiser fields are clear, so that HRD_FULL values can make runs of zero bytes. */
typedef struct vc1_entry
{
	const uint32_t* fullness;
	size_t fullness_count;
	uint32_t coded_width;
	uint32_t coded_height;
	bool extended_mv;
} vc1_entry;

static vc1_entry vc1_entry_default(void)
{
	vc1_entry e;
	memset(&e, 0, sizeof e);
	return e;
}

static dd_view_u8 vc1_entry_bits(const vc1_entry* e)
{
	lft_msb w = lft_msb_begin();
	size_t i;

	/* BROKEN_LINK, CLOSED_ENTRY, PANSCAN_FLAG, REFDIST_FLAG, LOOPFILTER, FASTUVMC, EXTENDED_MV, DQUANT, VSTRANSFORM,
	   OVERLAP and QUANTIZER; then HRD_FULL for each leaky bucket, and CODED_SIZE_FLAG. */
	flag(&w, false);
	flag(&w, true);
	flag(&w, false);
	flag(&w, true);
	flag(&w, true);
	flag(&w, true);
	flag(&w, e->extended_mv);
	u(&w, 0, 2);
	flag(&w, false);
	flag(&w, false);
	u(&w, 0, 2);
	for (i = 0; i < e->fullness_count; ++i)
	{
		u(&w, e->fullness[i], 8);
	}
	flag(&w, e->coded_width != 0);
	if (e->coded_width != 0)
	{
		u(&w, e->coded_width / 2 - 1, 12);
		u(&w, e->coded_height / 2 - 1, 12);
	}
	/* EXTENDED_DMV, RANGE_MAPY_FLAG and RANGE_MAPUV_FLAG. */
	if (e->extended_mv)
	{
		flag(&w, true);
	}
	flag(&w, false);
	flag(&w, false);
	trailing(&w);
	return bits(&w);
}

/* A start code, then a unit with emulation prevention put in. */
static void vc1_unit(lft_buf* b, uint32_t code, dd_view_u8 unit)
{
	lft_put(b, lft_u8s(4, 0, 0, 1, (int)code));
	lft_put(b, escape(unit));
}

/* The Advanced profile's record: a sequence header and an entry point. */
static dd_view_u8 vc1_units_with(const vc1_header* a, const vc1_entry* e)
{
	lft_buf b = lft_builder();
	vc1_unit(&b, 0x0F, vc1_header_bits(a));
	vc1_unit(&b, 0x0E, vc1_entry_bits(e));
	return lft_buf_view(&b);
}

static dd_view_u8 vc1_units(const vc1_header* a)
{
	const vc1_entry e = vc1_entry_default();
	return vc1_units_with(a, &e);
}

/* As ASF keeps them, after a byte that FFmpeg takes for their size. */
static dd_view_u8 vc1_record_with(const vc1_header* a, const vc1_entry* e)
{
	const dd_view_u8 units = vc1_units_with(a, e);
	return lft_cat(2, lft_u8s(1, (int)(units.len & 0xFF)), units);
}

static dd_view_u8 vc1_record(const vc1_header* a)
{
	const vc1_entry e = vc1_entry_default();
	return vc1_record_with(a, &e);
}

/* A BITMAPINFOHEADER whose size counts the codec's data after it, as AVI, ASF and Matroska write one. */
static dd_view_u8 bitmap_info(uint32_t width, uint32_t height, const char* fourcc, dd_view_u8 data)
{
	return lft_cat(12, lft_le32((uint32_t)(40 + data.len)), lft_le32(width), lft_le32(height), lft_le16(1),
	               lft_le16(24), lft_lit(fourcc, 4), lft_le32(width * height * 3), lft_le32(0), lft_le32(0),
	               lft_le32(0), lft_le32(0), data);
}

static lf_media_stream_draft bitmap_stream(dd_test* t, dd_view_u8 data)
{
	lf_media_stream_draft s = stream_draft();
	DD_EXPECT(t, lf_read_bitmap_info(data, lft_arena(), &s));
	return s;
}

/* How a stream's video differs from a header's fields, as read_bitmap_info applies them, in the test's arena. */
static dd_string stream_differences(const lf_media_stream_draft* s, lf_video_header wanted)
{
	char text[512];
	lf_video_header h = video_header();
	h.width = s->video.width;
	h.height = s->video.height;
	h.pixel_aspect_width = s->video.pixel_aspect_width;
	h.pixel_aspect_height = s->video.pixel_aspect_height;
	h.chroma = s->video.chroma;
	h.bit_depth = (uint8_t)s->video.bit_depth;
	h.alpha = s->video.alpha;
	h.interlaced = s->video.interlaced;
	h.full_range = s->video.full_range;
	h.color_primaries = (uint8_t)s->video.color_primaries;
	h.transfer = (uint8_t)s->video.transfer;
	h.matrix = (uint8_t)s->video.matrix;
	h.frame_rate = s->video.frame_rate;
	h.profile = s->video.profile;
	differences(&h, &wanted, text, sizeof text);
	return dd_string_of_bytes(lft_str(text));
}

/* The NAL units an Annex B stream is split into, as views of it, up to the number asked for. */
typedef struct visit_list
{
	dd_view_u8 units[64];
	size_t count;
	size_t stop_after;
} visit_list;

static bool visit_unit(void* ctx, dd_view_u8 nal)
{
	visit_list* list = (visit_list*)ctx;
	if (list->count < sizeof list->units / sizeof list->units[0])
	{
		list->units[list->count] = nal;
	}
	list->count += 1;
	return list->count < list->stop_after;
}

static visit_list visited_up_to(dd_view_u8 data, size_t stop_after)
{
	visit_list list;
	list.count = 0;
	list.stop_after = stop_after;
	lf_for_each_annexb_nal(data, visit_unit, &list);
	return list;
}

static visit_list visited(dd_view_u8 data)
{
	return visited_up_to(data, 1000);
}

/* ---- H.264 tests
   --------------------------------------------------------------------------------------------------- */

static void set4(uint32_t* a, uint32_t w, uint32_t x, uint32_t y, uint32_t z)
{
	a[0] = w;
	a[1] = x;
	a[2] = y;
	a[3] = z;
}

static void media_video_h_264_sps_reads_a_constrained_baseline_picture_without_a_vui(dd_test* t)
{
	h264_sps s;
	dd_view_u8 nal;

	lft_begin(t);
	s = h264_default();
	s.profile_idc = 66;
	s.constraints = 0xC0;
	s.poc_type = 2;
	nal = h264_nal(&s);
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_h264_sps, nal,
	                      picture(640, 480, LF_CHROMA_FORMAT_YUV420, 8, "Constrained Baseline")));
	check_cut_short(t, lf_parse_h264_sps, nal);
	check_damaged(t, lf_parse_h264_sps, nal);
	lft_end(t);
}

static void media_video_h_264_sps_crops_a_main_1080p_picture_and_reads_its_vui(dd_test* t)
{
	h264_sps s;
	lf_video_header want;
	dd_view_u8 nal;

	lft_begin(t);
	s = h264_default();
	s.profile_idc = 77;
	s.constraints = 0x40;
	s.poc_type = 1;
	s.width_in_mbs = 120;
	s.height_in_map_units = 68;
	set4(s.crop, 0, 0, 0, 4);
	s.vui = true;
	s.v.aspect_idc = 1;
	s.v.signal = true;
	s.v.full_range = true;
	s.v.colour = true;
	s.v.primaries = 1;
	s.v.transfer = 1;
	s.v.matrix = 1;
	s.timing = true;
	s.units = 1001;
	s.scale = 60000;

	want = picture(1920, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Main");
	(void)aspect(&want, 1, 1);
	(void)colour(&want, 1, 1, 1);
	want.full_range = true;
	want.frame_rate = 60000.0 / 2002;

	nal = h264_nal(&s);
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, nal, want));
	check_cut_short(t, lf_parse_h264_sps, nal);
	check_damaged(t, lf_parse_h264_sps, nal);
	lft_end(t);
}

static void media_video_h_264_sps_reads_high_10_past_its_scaling_lists_and_removes_emulation_prevention(dd_test* t)
{
	h264_sps s;
	lf_video_header want;
	dd_view_u8 nal;

	lft_begin(t);
	s = h264_default();
	s.profile_idc = 110;
	s.luma_depth = 10;
	s.chroma_depth = 10;
	s.scaling_lists = true;
	s.vui = true;
	s.v.aspect_idc = 255;
	s.v.sar_width = 32;
	s.v.sar_height = 24;
	s.v.signal = true;
	s.v.colour = true;
	s.v.primaries = 9;
	s.v.transfer = 16;
	s.v.matrix = 9;
	s.timing = true;
	s.units = 1;
	s.scale = 50;

	want = picture(640, 480, LF_CHROMA_FORMAT_YUV420, 10, "High 10");
	(void)aspect(&want, 4, 3);
	(void)colour(&want, 9, 16, 9);
	want.frame_rate = 25;

	/* A tick of 1 is 31 zero bits, so the NAL unit must carry an emulation prevention byte. */
	nal = h264_nal(&s);
	DD_EXPECT(t, contains(nal, lft_u8s(3, 0, 0, 3)));
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, nal, want));
	check_cut_short(t, lf_parse_h264_sps, nal);
	check_damaged(t, lf_parse_h264_sps, nal);
	lft_end(t);
}

static void media_video_h_264_sps_counts_crop_units_in_chroma_samples_and_field_lines(dd_test* t)
{
	h264_sps s;
	lf_video_header want;

	lft_begin(t);
	/* 4:2:2 coded as fields: two samples across, two lines down. */
	s = h264_default();
	s.profile_idc = 122;
	s.constraints = 0x10;
	s.chroma_format_idc = 2;
	s.luma_depth = 10;
	s.chroma_depth = 10;
	s.width_in_mbs = 120;
	s.height_in_map_units = 34;
	s.frame_mbs_only = false;
	set4(s.crop, 1, 1, 0, 4);
	want = picture(1916, 1080, LF_CHROMA_FORMAT_YUV422, 10, "High 4:2:2 Intra");
	want.interlaced = true;
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, h264_nal(&s), want));

	/* 4:2:0 coded as fields: two across, four down. */
	s = h264_default();
	s.height_in_map_units = 17;
	s.frame_mbs_only = false;
	set4(s.crop, 3, 0, 0, 2);
	want = picture(634, 536, LF_CHROMA_FORMAT_YUV420, 8, "High");
	want.interlaced = true;
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, h264_nal(&s), want));

	/* 4:4:4 with its twelve scaling lists: one each way. */
	s = h264_default();
	s.profile_idc = 244;
	s.chroma_format_idc = 3;
	s.scaling_lists = true;
	set4(s.crop, 0, 3, 1, 0);
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_h264_sps, h264_nal(&s),
	                      picture(637, 479, LF_CHROMA_FORMAT_YUV444, 8, "High 4:4:4 Predictive")));
	check_cut_short(t, lf_parse_h264_sps, h264_nal(&s));

	/* Separate colour planes crop as monochrome does, and are still 4:4:4. */
	s = h264_default();
	s.profile_idc = 244;
	s.constraints = 0x10;
	s.chroma_format_idc = 3;
	s.separate_planes = true;
	s.frame_mbs_only = false;
	s.height_in_map_units = 15;
	set4(s.crop, 1, 0, 0, 1);
	want = picture(639, 478, LF_CHROMA_FORMAT_YUV444, 8, "High 4:4:4 Intra");
	want.interlaced = true;
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, h264_nal(&s), want));

	s = h264_default();
	s.chroma_format_idc = 0;
	s.luma_depth = 12;
	s.chroma_depth = 12;
	set4(s.crop, 1, 0, 0, 1);
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_h264_sps, h264_nal(&s), picture(639, 479, LF_CHROMA_FORMAT_GRAY, 12, "High")));
	lft_end(t);
}

static void media_video_h_264_sps_reads_4_4_4_with_the_identity_matrix_as_rgb(dd_test* t)
{
	h264_sps s;
	lf_video_header want;

	lft_begin(t);
	s = h264_default();
	s.profile_idc = 244;
	s.chroma_format_idc = 3;
	s.vui = true;
	s.v.signal = true;
	s.v.full_range = true;
	s.v.colour = true;
	s.v.primaries = 1;
	s.v.transfer = 13;
	s.v.matrix = 0;

	want = picture(640, 480, LF_CHROMA_FORMAT_RGB, 8, "High 4:4:4 Predictive");
	(void)colour(&want, 1, 13, 0);
	want.full_range = true;
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, h264_nal(&s), want));
	check_cut_short(t, lf_parse_h264_sps, h264_nal(&s));

	s.v.matrix = 1;
	want.chroma = LF_CHROMA_FORMAT_YUV444;
	want.matrix = 1;
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, h264_nal(&s), want));
	lft_end(t);
}

static void media_video_h_264_sps_keeps_only_the_colour_code_points_h_273_assigns(dd_test* t)
{
	h264_sps s;
	lf_video_header want;

	lft_begin(t);
	s = h264_default();
	s.vui = true;
	s.v.signal = true;
	s.v.colour = true;
	s.v.primaries = 3;
	s.v.transfer = 0;
	s.v.matrix = 3;
	want = picture(640, 480, LF_CHROMA_FORMAT_YUV420, 8, "High");
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, h264_nal(&s), want));

	s.v.primaries = 22;
	s.v.transfer = 18;
	s.v.matrix = 14;
	(void)colour(&want, 22, 18, 14);
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, h264_nal(&s), want));

	s.v.primaries = 13;
	s.v.transfer = 19;
	s.v.matrix = 18;
	(void)colour(&want, 2, 2, 2);
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, h264_nal(&s), want));

	/* An aspect_ratio_idc past the table, and an extended one with a zero term, state no shape. */
	s.v.aspect_idc = 17;
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, h264_nal(&s), want));
	s.v.aspect_idc = 255;
	s.v.sar_width = 0;
	s.v.sar_height = 11;
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, h264_nal(&s), want));
	s.v.aspect_idc = 13;
	(void)aspect(&want, 160, 99);
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, h264_nal(&s), want));
	lft_end(t);
}

typedef struct profile_case
{
	uint32_t idc;
	uint32_t constraints;
	const char* name;
} profile_case;

static void media_video_h_264_profiles_are_named_as_ffmpeg_names_them(dd_test* t)
{
	static const profile_case cases[] = {
		{66, 0x00, "Baseline"},
		{66, 0x40, "Constrained Baseline"},
		{77, 0x00, "Main"},
		{77, 0x40, "Main"},
		{88, 0x00, "Extended"},
		{100, 0x00, "High"},
		{100, 0x0C, "High"},
		{110, 0x00, "High 10"},
		{110, 0x10, "High 10 Intra"},
		{122, 0x00, "High 4:2:2"},
		{122, 0x10, "High 4:2:2 Intra"},
		{244, 0x00, "High 4:4:4 Predictive"},
		{244, 0x10, "High 4:4:4 Intra"},
		{44, 0x00, "CAVLC 4:4:4"},
		{118, 0x00, "Multiview High"},
		{128, 0x00, "Stereo High"},
		{144, 0x00, "High 4:4:4"},
		{83, 0x00, ""},
		{139, 0x00, ""},
	};
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		h264_sps s = h264_default();
		lf_video_header h;
		s.profile_idc = cases[i].idc;
		s.constraints = cases[i].constraints;
		h = read(t, lf_parse_h264_sps, h264_nal(&s));
		DD_EXPECT_STR(t, cases[i].name, h.profile);
		DD_EXPECT_EQ_U64(t, 640, h.width);
	}
	lft_end(t);
}

static void media_video_h_264_sps_refuses_what_is_not_one(dd_test* t)
{
	h264_sps s;
	dd_view_u8 good;

	lft_begin(t);
	s = h264_default();
	good = h264_nal(&s);
	DD_EXPECT(t, refuses(lf_parse_h264_sps, lft_with_byte(good, 0, 0x68)));
	DD_EXPECT(t, refuses(lf_parse_h264_sps, lft_with_byte(good, 0, 0xE7)));
	DD_EXPECT(t, refuses(lf_parse_h264_sps, nothing()));
	DD_EXPECT(t, refuses(lf_parse_h264_sps, lft_u8s(1, 0x67)));

	s = h264_default();
	s.chroma_format_idc = 4;
	DD_EXPECT(t, refuses(lf_parse_h264_sps, h264_nal(&s)));
	s = h264_default();
	s.luma_depth = 15;
	DD_EXPECT(t, refuses(lf_parse_h264_sps, h264_nal(&s)));
	s = h264_default();
	s.poc_type = 3;
	DD_EXPECT(t, refuses(lf_parse_h264_sps, h264_nal(&s)));

	/* Cropping that leaves nothing, and a picture wider than a scan reports. */
	s = h264_default();
	set4(s.crop, 160, 160, 0, 0);
	DD_EXPECT(t, refuses(lf_parse_h264_sps, h264_nal(&s)));
	set4(s.crop, 159, 160, 0, 0);
	DD_EXPECT_STR(t, "", read_as(lf_parse_h264_sps, h264_nal(&s), picture(2, 480, LF_CHROMA_FORMAT_YUV420, 8, "High")));

	s = h264_default();
	s.width_in_mbs = 4097;
	DD_EXPECT(t, refuses(lf_parse_h264_sps, h264_nal(&s)));
	s.width_in_mbs = 4096;
	set4(s.crop, 0, 1, 0, 0);
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_h264_sps, h264_nal(&s), picture(65534, 480, LF_CHROMA_FORMAT_YUV420, 8, "High")));
	lft_end(t);
}

static void media_video_avcc_reads_its_first_sequence_parameter_set_that_parses(dd_test* t)
{
	h264_sps main_sps;
	h264_sps bad;
	lf_video_header want;
	dd_view_u8 sets[2];
	dd_view_u8 record;
	dd_view_u8 broken;

	lft_begin(t);
	main_sps = h264_default();
	main_sps.profile_idc = 77;
	main_sps.width_in_mbs = 80;
	main_sps.height_in_map_units = 45;
	main_sps.vui = true;
	main_sps.timing = true;
	main_sps.units = 1;
	main_sps.scale = 48;
	want = picture(1280, 720, LF_CHROMA_FORMAT_YUV420, 8, "Main");
	want.frame_rate = 24;

	sets[0] = h264_nal(&main_sps);
	record = avc_config(sets, 1);
	DD_EXPECT_STR(t, "", read_as(lf_parse_avc_config, record, want));
	check_cut_short(t, lf_parse_avc_config, record);
	check_damaged(t, lf_parse_avc_config, record);

	/* A first set that does not parse is passed over. */
	bad = h264_default();
	bad.chroma_format_idc = 4;
	broken = h264_nal(&bad);
	DD_EXPECT(t, refuses(lf_parse_h264_sps, broken));
	sets[0] = broken;
	sets[1] = h264_nal(&main_sps);
	DD_EXPECT_STR(t, "", read_as(lf_parse_avc_config, avc_config(sets, 2), want));

	DD_EXPECT(t, refuses(lf_parse_avc_config, avc_config(NULL, 0)));
	DD_EXPECT(t, refuses(lf_parse_avc_config, avc_config(&broken, 1)));
	DD_EXPECT(t, refuses(lf_parse_avc_config, lft_with_byte(record, 0, 0)));
	DD_EXPECT(t, refuses(lf_parse_avc_config, first(record, 6)));
	lft_end(t);
}

static void media_video_avcc_records_from_real_files_read_as_ffmpeg_reads_them(dd_test* t)
{
	lf_video_header want;
	dd_view_u8 anamorphic_record;
	dd_view_u8 ten_record;

	lft_begin(t);
	/* gizmo.mp4: HandBrake's Constrained Baseline, BT.709 at video levels, 30 fps. */
	want = picture(560, 320, LF_CHROMA_FORMAT_YUV420, 8, "Constrained Baseline");
	(void)colour(&want, 1, 1, 1);
	want.frame_rate = 30;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_avc_config,
	                      hex("0142c01effe1001b6742c01e9e218118534d40404050000003001000000303c8f162ee01000568ce06cb20"),
	                      want));

	/* StPauls.MOV: an iPhone's Baseline, SMPTE 170M, no timing. */
	want = picture(640, 480, LF_CHROMA_FORMAT_YUV420, 8, "Baseline");
	(void)colour(&want, 6, 1, 6);
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_avc_config, hex("0142001effe1000e6742001e8d680a03da6a0c020c0401000468ce09c8"),
	                      want));

	/* tvp.mp4: High at FFmpeg's 50058/1001. */
	want = picture(528, 560, LF_CHROMA_FORMAT_YUV420, 8, "High");
	want.frame_rate = 50058.0 / 1001;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_avc_config,
	                      hex("0164001fffe100176764001facd9808411e8400000fa400061c523c60c668001000568e97b3c8f"), want));

	/* anamorphic.mp4 states 4:3 pixels in its SPS; anamorphic-pasp.mp4 square ones, and 4:3 in its pasp box. */
	want = picture(640, 480, LF_CHROMA_FORMAT_YUV420, 8, "High");
	(void)aspect(&want, 4, 3);
	want.frame_rate = 15;
	anamorphic_record = hex(
		"01640016ffe1001967640016acd940a03db0e10000030001000003001e0f162d9601000668ebe3cb22c0fdf8f800");
	DD_EXPECT_STR(t, "", read_as(lf_parse_avc_config, anamorphic_record, want));
	(void)aspect(&want, 1, 1);
	DD_EXPECT_STR(
		t, "",
		read_as(lf_parse_avc_config,
	            hex("01640016ffe1001967640016acd940a03db0110000030001000003001e0f162d9601000668ebe3cb22c0fdf8f800"),
	            want));
	check_cut_short(t, lf_parse_avc_config, anamorphic_record);

	want = picture(128, 72, LF_CHROMA_FORMAT_YUV420, 10, "High 10");
	(void)aspect(&want, 1, 1);
	want.frame_rate = 25;
	ten_record = hex("016e000affe10018676e000aa6cb4105fcb8088000000300800000190789135001000468ce0fc8fdfafa00");
	DD_EXPECT_STR(t, "", read_as(lf_parse_avc_config, ten_record, want));
	check_damaged(t, lf_parse_avc_config, ten_record);

	want = picture(128, 72, LF_CHROMA_FORMAT_YUV420, 8, "High");
	(void)aspect(&want, 1, 1);
	want.frame_rate = 25;
	DD_EXPECT_STR(
		t, "",
		read_as(lf_parse_avc_config,
	            hex("0164000affe100196764000aacd9420bf97011000003000100000300320f12259601000668ebe3cb22c0fdf8f800"),
	            want));

	/* indy.mp4: High at level 4, which FFmpeg's probe leaves unnamed until it decodes a frame. */
	want = picture(1920, 816, LF_CHROMA_FORMAT_YUV420, 8, "High");
	(void)aspect(&want, 1, 1);
	want.frame_rate = 24000.0 / 1001;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_avc_config,
	                      hex("01640028ffe1001867640028acc8601e019ec04400000fa40002ee023c60c66801000568e97b2c8b"),
	                      want));
	lft_end(t);
}

/* ---- HEVC tests
   ---------------------------------------------------------------------------------------------------- */

/* How a header differs from what is wanted, in the test's arena: empty when it is the same. */
static dd_string header_differences(const lf_video_header* actual, lf_video_header wanted)
{
	char text[512];
	differences(actual, &wanted, text, sizeof text);
	return dd_string_of_bytes(lft_str(text));
}

static void media_video_hevc_sps_reads_a_main_picture_through_every_structure_before_its_vui(dd_test* t)
{
	hevc_sps s;
	lf_video_header want;
	dd_view_u8 nal;

	lft_begin(t);
	s = hevc_default();
	s.sub_layers = 2;
	s.height = 1088;
	set4(s.window, 0, 0, 0, 4);
	s.every_sub_layer = true;
	s.scaling_lists = true;
	s.pcm = true;
	s.ref_pic_sets = true;
	s.long_term = true;
	s.vui = true;
	s.v.aspect_idc = 2;
	s.v.signal = true;
	s.v.full_range = true;
	s.v.colour = true;
	s.v.primaries = 9;
	s.v.transfer = 16;
	s.v.matrix = 9;
	s.field_seq = true;
	s.display_window = true;
	s.timing = true;
	s.units = 1001;
	s.scale = 24000;

	want = picture(1920, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Main");
	(void)aspect(&want, 12, 11);
	(void)colour(&want, 9, 16, 9);
	want.full_range = true;
	want.interlaced = true;
	want.frame_rate = 24000.0 / 1001;

	nal = hevc_nal(&s);
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_sps, nal, want));
	check_cut_short(t, lf_parse_hevc_sps, nal);
	check_damaged(t, lf_parse_hevc_sps, nal);

	/* The sub-layer ordering of the highest alone, and one sub-layer. */
	s.every_sub_layer = false;
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_sps, hevc_nal(&s), want));
	s.sub_layers = 1;
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_sps, hevc_nal(&s), want));
	s.sub_layers = 6;
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_sps, hevc_nal(&s), want));
	lft_end(t);
}

static void media_video_hevc_sps_reads_main_10_without_a_vui(dd_test* t)
{
	hevc_sps s;
	dd_view_u8 nal;

	lft_begin(t);
	s = hevc_default();
	s.profile_idc = 2;
	s.compatibility = 0x20000000;
	s.width = 3840;
	s.height = 2160;
	s.luma_depth = 10;
	s.chroma_depth = 10;
	nal = hevc_nal(&s);
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_sps, nal, picture(3840, 2160, LF_CHROMA_FORMAT_YUV420, 10, "Main 10")));
	check_cut_short(t, lf_parse_hevc_sps, nal);
	lft_end(t);
}

static void media_video_hevc_conformance_windows_count_chroma_samples(dd_test* t)
{
	hevc_sps s;
	lf_video_header want;

	lft_begin(t);
	s = hevc_default();
	s.profile_idc = 4;
	s.compatibility = 0x08000000;
	s.chroma_format_idc = 2;
	s.luma_depth = 10;
	s.chroma_depth = 10;
	set4(s.window, 1, 1, 1, 1);
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_hevc_sps, hevc_nal(&s), picture(1916, 1078, LF_CHROMA_FORMAT_YUV422, 10, "Rext")));

	/* 4:4:4 with the identity matrix is RGB. */
	s.chroma_format_idc = 3;
	s.luma_depth = 12;
	s.chroma_depth = 12;
	set4(s.window, 1, 0, 0, 1);
	s.vui = true;
	s.v.signal = true;
	s.v.full_range = true;
	s.v.colour = true;
	s.v.primaries = 1;
	s.v.transfer = 13;
	s.v.matrix = 0;
	want = picture(1919, 1079, LF_CHROMA_FORMAT_RGB, 12, "Rext");
	(void)colour(&want, 1, 13, 0);
	want.full_range = true;
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_sps, hevc_nal(&s), want));
	check_cut_short(t, lf_parse_hevc_sps, hevc_nal(&s));

	s.vui = false;
	s.chroma_format_idc = 0;
	set4(s.window, 2, 0, 0, 2);
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_hevc_sps, hevc_nal(&s), picture(1918, 1078, LF_CHROMA_FORMAT_GRAY, 12, "Rext")));

	s.chroma_format_idc = 3;
	s.separate_planes = true;
	set4(s.window, 0, 1, 1, 0);
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_hevc_sps, hevc_nal(&s), picture(1919, 1079, LF_CHROMA_FORMAT_YUV444, 12, "Rext")));
	lft_end(t);
}

static void media_video_hevc_profiles_are_named_as_ffmpeg_names_them(dd_test* t)
{
	/* The profile, its compatibility flags in the field the idc's case uses, and the name. */
	static const profile_case cases[] = {
		{1, 0, "Main"},
		{2, 0, "Main 10"},
		{3, 0, "Main Still Picture"},
		{4, 0, "Rext"},
		{6, 0, "Multiview Main"},
		{9, 0, "Scc"},
		{5, 0, ""},
		{0, 0x20000000u, "Main 10"},
		{0, 0x40000000u, "Main"},
		{0, 0x60000000u, "Main"},
		{0, 0x08000000u, "Rext"},
		{0, 0x80000000u, ""},
		{0, 0, ""},
	};
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		hevc_sps s = hevc_default();
		lf_video_header h;
		s.profile_idc = cases[i].idc;
		s.compatibility = cases[i].constraints;
		h = read(t, lf_parse_hevc_sps, hevc_nal(&s));
		DD_EXPECT_STR(t, cases[i].name, h.profile);
		DD_EXPECT_EQ_U64(t, 1920, h.width);
	}
	lft_end(t);
}

static void media_video_hevc_sps_takes_an_interlaced_source_from_its_profile(dd_test* t)
{
	hevc_sps s;
	lf_video_header want;

	lft_begin(t);
	s = hevc_default();
	s.progressive_source = false;
	s.interlaced_source = true;
	want = picture(1920, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Main");
	want.interlaced = true;
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_sps, hevc_nal(&s), want));

	/* Both flags say each picture states its own scan. */
	s.progressive_source = true;
	want.interlaced = false;
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_sps, hevc_nal(&s), want));
	lft_end(t);
}

static void media_video_hevc_sps_keeps_its_picture_when_what_follows_it_is_damaged(dd_test* t)
{
	hevc_sps s;
	hevc_sps v;
	dd_view_u8 nal;
	lf_video_header whole;
	bool found = false;
	size_t n;

	lft_begin(t);
	s = hevc_default();
	s.sets_instead = 65;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_hevc_sps, hevc_nal(&s), picture(1920, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Main")));

	/* A VUI cut short keeps what it had read whole: the shape and colour, not the timing. */
	v = hevc_default();
	v.vui = true;
	v.v.aspect_idc = 14;
	v.v.signal = true;
	v.v.colour = true;
	v.v.primaries = 1;
	v.v.transfer = 1;
	v.v.matrix = 1;
	v.timing = true;
	v.units = 1;
	v.scale = 60;
	nal = hevc_nal(&v);
	whole = read(t, lf_parse_hevc_sps, nal);
	DD_EXPECT_NEAR(t, 60.0, whole.frame_rate, 1e-9);

	/* Cut where the timing begins: everything before it is kept. */
	for (n = nal.len; n > 0 && !found; --n)
	{
		const lf_video_header h = read(t, lf_parse_hevc_sps, first(nal, n));
		if (h.frame_rate <= 0)
		{
			lf_video_header want = picture(1920, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Main");
			(void)aspect(&want, 4, 3);
			(void)colour(&want, 1, 1, 1);
			DD_EXPECT_STR(t, "", header_differences(&h, want));
			found = true;
		}
	}
	lft_end(t);
}

static void media_video_hevc_sps_refuses_what_is_not_one(dd_test* t)
{
	hevc_sps s;
	dd_view_u8 nal;

	lft_begin(t);
	s = hevc_default();
	s.nal_type = 32;
	DD_EXPECT(t, refuses(lf_parse_hevc_sps, hevc_nal(&s)));

	s = hevc_default();
	nal = hevc_nal(&s);
	DD_EXPECT(t, refuses(lf_parse_hevc_sps, lft_with_byte(nal, 0, nal.p[0] | 0x80u)));
	DD_EXPECT(t, refuses(lf_parse_hevc_sps, lft_with_byte(nal, 1, nal.p[1] & 0xF8u)));
	DD_EXPECT(t, refuses(lf_parse_hevc_sps, first(nal, 2)));

	s = hevc_default();
	s.sub_layers = 7;
	DD_EXPECT(t, refuses(lf_parse_hevc_sps, hevc_nal(&s)));
	s = hevc_default();
	s.chroma_format_idc = 4;
	DD_EXPECT(t, refuses(lf_parse_hevc_sps, hevc_nal(&s)));
	s = hevc_default();
	s.width = 0;
	DD_EXPECT(t, refuses(lf_parse_hevc_sps, hevc_nal(&s)));
	s.width = 70000;
	DD_EXPECT(t, refuses(lf_parse_hevc_sps, hevc_nal(&s)));

	s = hevc_default();
	set4(s.window, 0, 0, 0, 540);
	DD_EXPECT(t, refuses(lf_parse_hevc_sps, hevc_nal(&s)));
	set4(s.window, 0, 0, 0, 539);
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_hevc_sps, hevc_nal(&s), picture(1920, 2, LF_CHROMA_FORMAT_YUV420, 8, "Main")));

	s = hevc_default();
	s.luma_depth = 17;
	DD_EXPECT(t, refuses(lf_parse_hevc_sps, hevc_nal(&s)));

	/* Another layer's SPS in the ordinary syntax reads as one. */
	s = hevc_default();
	s.layer = 1;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_hevc_sps, hevc_nal(&s), picture(1920, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Main")));
	lft_end(t);
}

static void media_video_hvcc_reads_its_base_layer_s_first_sps_else_its_own_fields(dd_test* t)
{
	hevc_sps s;
	hevc_sps other;
	hevc_record r;
	dd_view_u8 vps;
	dd_view_u8 pps;
	dd_view_u8 sps;
	dd_view_u8 broken_sps;
	dd_view_u8 layered[2];
	nal_array arrays[3];
	lf_video_header want;
	lf_video_header own;
	dd_view_u8 record;

	lft_begin(t);
	s = hevc_default();
	s.profile_idc = 2;
	s.compatibility = 0x20000000;
	s.chroma_format_idc = 2;
	s.luma_depth = 10;
	s.chroma_depth = 10;
	s.vui = true;
	s.v.aspect_idc = 1;
	s.timing = true;
	s.units = 1;
	s.scale = 50;

	r = hevc_record_default();
	r.profile_idc = 2;
	r.compatibility = 0x20000000;
	r.chroma_format_idc = 2;
	r.luma_depth = 10;

	vps = lft_u8s(6, 0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF);
	pps = lft_u8s(5, 0x44, 0x01, 0xC1, 0x72, 0xB4);
	sps = hevc_nal(&s);

	want = picture(1920, 1080, LF_CHROMA_FORMAT_YUV422, 10, "Main 10");
	(void)aspect(&want, 1, 1);
	want.frame_rate = 50;

	arrays[0] = nal_array_of(32, &vps, 1);
	arrays[1] = nal_array_of(33, &sps, 1);
	arrays[2] = nal_array_of(34, &pps, 1);
	record = hevc_config(&r, arrays, 3);
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_config, record, want));
	check_cut_short(t, lf_parse_hevc_config, record);
	check_damaged(t, lf_parse_hevc_config, record);

	/* Without a usable SPS: the record's own profile, sampling, depth and source scan. */
	r.progressive_source = false;
	r.interlaced_source = true;
	own = picture(0, 0, LF_CHROMA_FORMAT_YUV422, 10, "Main 10");
	own.interlaced = true;
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_config, hevc_config(&r, NULL, 0), own));
	broken_sps = lft_u8s(3, 0x42, 0x01, 0xFF);
	arrays[0] = nal_array_of(33, &broken_sps, 1);
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_config, hevc_config(&r, arrays, 1), own));
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_hevc_config, first(record, 30),
	                      picture(0, 0, LF_CHROMA_FORMAT_YUV422, 10, "Main 10")));

	/* Another layer's SPS is passed over for the base layer's. */
	other = s;
	other.layer = 1;
	other.width = 960;
	layered[0] = hevc_nal(&other);
	layered[1] = sps;
	arrays[0] = nal_array_of(33, layered, 2);
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_config, hevc_config(&r, arrays, 1), want));

	/* An Annex B stream in the record's place, a version past 1 and a record cut short. */
	DD_EXPECT(t, refuses(lf_parse_hevc_config, lft_u8s(24, 0, 0, 0, 1, 0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF, 0x02, 0x20,
	                                                   0, 0, 0, 0x90, 0, 0, 0, 0, 0, 0, 0, 0x5D)));
	DD_EXPECT(t, refuses(lf_parse_hevc_config, lft_with_byte(record, 0, 2)));
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_config, lft_with_byte(record, 0, 0), want));
	DD_EXPECT(t, refuses(lf_parse_hevc_config, first(record, 22)));
	lft_end(t);
}

static void media_video_hvcc_records_from_real_files_read_as_ffmpeg_reads_them(dd_test* t)
{
	lf_video_header hlg;
	lf_video_header pq;
	lf_video_header rext;
	dd_view_u8 hlg_record;

	lft_begin(t);
	/* x265's records, trimmed to their VPS, SPS and PPS. */
	hlg = picture(128, 72, LF_CHROMA_FORMAT_YUV420, 10, "Main 10");
	(void)aspect(&hlg, 1, 1);
	(void)colour(&hlg, 9, 18, 9);
	hlg.frame_rate = 25;
	hlg_record = hex(
		"0102200000009000000000001ef000fcfdfafa00000f03200001001840010c01ffff02200000030090000003000003001e959409210001"
		"0"
		"02e42010102200000030090000003000003001ea0102051f2b6595952930bc05a84890482000003000200000300321022000100064401c"
		"073c189");
	DD_EXPECT_STR(t, "", read_as(lf_parse_hevc_config, hlg_record, hlg));
	check_cut_short(t, lf_parse_hevc_config, hlg_record);
	check_damaged(t, lf_parse_hevc_config, hlg_record);

	pq = hlg;
	pq.transfer = 16;
	DD_EXPECT_STR(
		t, "",
		read_as(
			lf_parse_hevc_config,
			hex("0102200000009000000000001ef000fcfdfafa00000f03200001001840010c01ffff02200000030090000003000003001e9594"
	            "092100010"
	            "02e42010102200000030090000003000003001ea0102051f2b6595952930bc05a8488048200000300020000030032102200010"
	            "0064401c073c189"),
			pq));

	rext = picture(128, 72, LF_CHROMA_FORMAT_YUV422, 10, "Rext");
	(void)aspect(&rext, 1, 1);
	rext.frame_rate = 25;
	DD_EXPECT_STR(
		t, "",
		read_as(
			lf_parse_hevc_config,
			hex("0104080000009d08000000001ef000fcfefafa00000f03200001001740010c01ffff0408000003009d0800000300001e959409"
	            "210001002"
	            "94201010408000003009d0800000300001eb0102051f12d965654a4c2f0168080000003008000000c8422000100064401c073c"
	            "189"),
			rext));
	lft_end(t);
}

/* ---- AV1 tests
   ----------------------------------------------------------------------------------------------------- */

static void media_video_av1_sequence_header_reads_through_its_timing_and_operating_points(dd_test* t)
{
	static const int modes[][2] = {{0, 2}, {1, 0}, {1, 2}, {2, 1}};
	av1_sequence s;
	lf_video_header want;
	dd_view_u8 stream;
	size_t i;

	lft_begin(t);
	s = av1_default();
	s.timing = true;
	s.units = 1001;
	s.scale = 60000;
	s.equal_interval = true;
	s.ticks_minus_1 = 1;
	s.decoder_model = true;
	s.display_delay = true;
	s.operating_points = 3;
	s.frame_ids = true;
	s.colour = true;
	s.primaries = 1;
	s.transfer = 1;
	s.matrix = 1;

	want = picture(1920, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Main");
	(void)colour(&want, 1, 1, 1);
	want.frame_rate = 60000.0 / 2002;

	/* After a temporal delimiter, with an extension byte and a padded size. */
	stream = lft_cat(3, obu(2, nothing()), obu_of(1, av1_payload(&s), true, true, 3), obu(6, lft_fill(40, 0x55)));
	DD_EXPECT_STR(t, "", read_as(lf_parse_av1_sequence, stream, want));
	check_cut_short(t, lf_parse_av1_sequence, stream);
	check_damaged(t, lf_parse_av1_sequence, stream);

	/* Timing without an equal interval states no rate. */
	s.equal_interval = false;
	want.frame_rate = 0;
	DD_EXPECT_STR(t, "", read_as(lf_parse_av1_sequence, obu(1, av1_payload(&s)), want));

	/* Screen content tools forced off leave the integer motion vector bits out; forced on keep them. */
	for (i = 0; i < sizeof modes / sizeof modes[0]; ++i)
	{
		s.screen_content = modes[i][0];
		s.integer_mv = modes[i][1];
		s.order_hint = modes[i][0] != 1;
		DD_EXPECT_STR(t, "", read_as(lf_parse_av1_sequence, obu(1, av1_payload(&s)), want));
	}
	lft_end(t);
}

static void media_video_av1_colour_configurations_by_profile_and_depth(dd_test* t)
{
	av1_sequence s;
	lf_video_header want;

	lft_begin(t);
	s = av1_default();
	s.profile = 1;
	s.depth = 10;
	s.full_range = true;
	s.colour = true;
	s.primaries = 9;
	s.transfer = 16;
	s.matrix = 9;
	want = picture(1920, 1080, LF_CHROMA_FORMAT_YUV444, 10, "High");
	(void)colour(&want, 9, 16, 9);
	want.full_range = true;
	DD_EXPECT_STR(t, "", read_as(lf_parse_av1_sequence, obu(1, av1_payload(&s)), want));

	/* sRGB says nothing of its range and sampling: full, and 4:4:4 as RGB. */
	s = av1_default();
	s.profile = 1;
	s.colour = true;
	s.primaries = 1;
	s.transfer = 13;
	s.matrix = 0;
	want = picture(1920, 1080, LF_CHROMA_FORMAT_RGB, 8, "High");
	(void)colour(&want, 1, 13, 0);
	want.full_range = true;
	DD_EXPECT_STR(t, "", read_as(lf_parse_av1_sequence, obu(1, av1_payload(&s)), want));
	check_cut_short(t, lf_parse_av1_sequence, obu(1, av1_payload(&s)));

	s = av1_default();
	s.profile = 2;
	s.depth = 12;
	s.subsampling_y = false;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_sequence, obu(1, av1_payload(&s)),
	                      picture(1920, 1080, LF_CHROMA_FORMAT_YUV422, 12, "Professional")));
	s.subsampling_y = true;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_sequence, obu(1, av1_payload(&s)),
	                      picture(1920, 1080, LF_CHROMA_FORMAT_YUV420, 12, "Professional")));
	s.subsampling_x = false;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_sequence, obu(1, av1_payload(&s)),
	                      picture(1920, 1080, LF_CHROMA_FORMAT_YUV444, 12, "Professional")));
	s.depth = 10;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_sequence, obu(1, av1_payload(&s)),
	                      picture(1920, 1080, LF_CHROMA_FORMAT_YUV422, 10, "Professional")));
	s.depth = 8;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_sequence, obu(1, av1_payload(&s)),
	                      picture(1920, 1080, LF_CHROMA_FORMAT_YUV422, 8, "Professional")));

	s = av1_default();
	s.depth = 10;
	s.mono = true;
	s.full_range = true;
	want = picture(1920, 1080, LF_CHROMA_FORMAT_GRAY, 10, "Main");
	want.full_range = true;
	DD_EXPECT_STR(t, "", read_as(lf_parse_av1_sequence, obu(1, av1_payload(&s)), want));

	/* A reduced still picture header, and the largest size a scan reports. */
	s = av1_default();
	s.reduced = true;
	s.width = 4000;
	s.height = 3000;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_sequence, obu(1, av1_payload(&s)),
	                      picture(4000, 3000, LF_CHROMA_FORMAT_YUV420, 8, "Main")));
	s.width = 65535;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_sequence, obu(1, av1_payload(&s)),
	                      picture(65535, 3000, LF_CHROMA_FORMAT_YUV420, 8, "Main")));
	s.width = 65536;
	DD_EXPECT(t, refuses(lf_parse_av1_sequence, obu(1, av1_payload(&s))));
	lft_end(t);
}

static void media_video_av1_obus_are_walked_by_their_sizes(dd_test* t)
{
	av1_sequence s;
	dd_view_u8 payload;
	dd_view_u8 overlong;
	dd_view_u8 sequence;
	lf_video_header want;

	lft_begin(t);
	s = av1_default();
	payload = av1_payload(&s);
	want = picture(1920, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Main");

	/* The last OBU may go without a size, as a sample's does. */
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_sequence, lft_cat(2, obu(2, nothing()), obu_of(1, payload, false, false, 1)),
	                      want));
	DD_EXPECT_STR(t, "", read_as(lf_parse_av1_sequence, lft_cat(2, obu(5, lft_zeros(200)), obu(1, payload)), want));

	DD_EXPECT(t, refuses(lf_parse_av1_sequence, obu(2, nothing())));
	DD_EXPECT(t, refuses(lf_parse_av1_sequence, nothing()));
	sequence = obu(1, payload);
	DD_EXPECT(t, refuses(lf_parse_av1_sequence, lft_with_byte(sequence, 0, sequence.p[0] | 0x80u)));

	/* A size past the data before the sequence header, and a leb128 longer than 32 bits. */
	overlong = lft_cat(2, obu(5, lft_zeros(10)), obu(1, payload));
	DD_EXPECT(t, refuses(lf_parse_av1_sequence, lft_with_byte(overlong, 1, 100)));
	DD_EXPECT(t, refuses(lf_parse_av1_sequence,
	                     lft_cat(2, lft_u8s(6, 0x2A, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F), obu(1, payload))));

	DD_EXPECT(t, refuses(lf_parse_av1_sequence, obu(1, lft_with_byte(payload, 0, payload.p[0] | 0x60u))));
	lft_end(t);
}

static void media_video_av1c_reads_its_own_fields_then_a_sequence_header_among_its_obus(dd_test* t)
{
	av1_sequence s;
	lf_video_header want;
	dd_view_u8 record;

	lft_begin(t);
	/* high_bitdepth, twelve_bit, then chroma_subsampling_x without y: Professional 12-bit 4:2:2. */
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_config, av1_config(2, 0x68, nothing()),
	                      picture(0, 0, LF_CHROMA_FORMAT_YUV422, 12, "Professional")));
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_config, av1_config(0, 0x0C, nothing()),
	                      picture(0, 0, LF_CHROMA_FORMAT_YUV420, 8, "Main")));
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_config, av1_config(1, 0x40, nothing()),
	                      picture(0, 0, LF_CHROMA_FORMAT_YUV444, 10, "High")));
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_config, av1_config(0, 0x1C, nothing()),
	                      picture(0, 0, LF_CHROMA_FORMAT_GRAY, 8, "Main")));
	/* twelve_bit means 12 bits only in the professional profile. */
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_config, av1_config(0, 0x6C, nothing()),
	                      picture(0, 0, LF_CHROMA_FORMAT_YUV420, 10, "Main")));

	s = av1_default();
	s.depth = 10;
	s.colour = true;
	s.primaries = 9;
	s.transfer = 18;
	s.matrix = 9;
	want = picture(1920, 1080, LF_CHROMA_FORMAT_YUV420, 10, "Main");
	(void)colour(&want, 9, 18, 9);

	record = av1_config(0, 0x4C, obu(1, av1_payload(&s)));
	DD_EXPECT_STR(t, "", read_as(lf_parse_av1_config, record, want));
	check_cut_short(t, lf_parse_av1_config, record);
	check_damaged(t, lf_parse_av1_config, record);

	/* OBUs that hold no sequence header leave the record's fields. */
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_av1_config, av1_config(0, 0x4C, obu(5, lft_fill(8, 1))),
	                      picture(0, 0, LF_CHROMA_FORMAT_YUV420, 10, "Main")));

	DD_EXPECT(t, refuses(lf_parse_av1_config, first(record, 3)));
	DD_EXPECT(t, refuses(lf_parse_av1_config, lft_with_byte(record, 0, 0x01)));
	DD_EXPECT(t, refuses(lf_parse_av1_config, lft_with_byte(record, 0, 0x82)));
	DD_EXPECT(t, refuses(lf_parse_av1_config, av1_config(3, 0x0C, nothing())));
	lft_end(t);
}

static void media_video_av1c_from_a_real_file_reads_as_ffmpeg_reads_it(dd_test* t)
{
	dd_view_u8 record;

	lft_begin(t);
	/* av1.mp4: libaom's Main 4:2:0 at video levels, with no timing. */
	record = hex("81000c000a0a0000000337f8e6d7c802");
	DD_EXPECT_STR(t, "", read_as(lf_parse_av1_config, record, picture(128, 72, LF_CHROMA_FORMAT_YUV420, 8, "Main")));
	check_cut_short(t, lf_parse_av1_config, record);
	lft_end(t);
}

/* ---- VP9, VP8 and the VP codec record tests
   ------------------------------------------------------------------------ */

static void media_video_vp9_key_frames_give_their_profile_depth_colour_and_size(dd_test* t)
{
	vp9_header f;
	lf_video_header want;
	dd_view_u8 frame;

	lft_begin(t);
	f = vp9_default();
	want = picture(352, 288, LF_CHROMA_FORMAT_YUV420, 8, "Profile 0");
	want.matrix = 1;
	frame = vp9_frame(&f);
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp9_frame, frame, want));
	check_cut_short(t, lf_parse_vp9_frame, frame);
	check_damaged(t, lf_parse_vp9_frame, frame);

	/* Profile 1: 8 bits at 4:4:4, 4:2:2 or 4:4:0, and sRGB as RGB at full range. */
	f.profile = 1;
	f.space = 1;
	f.full_range = true;
	f.x = false;
	f.y = false;
	want = picture(352, 288, LF_CHROMA_FORMAT_YUV444, 8, "Profile 1");
	want.matrix = 5;
	want.full_range = true;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp9_frame, vp9_frame(&f), want));
	f.x = true;
	want.chroma = LF_CHROMA_FORMAT_YUV422;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp9_frame, vp9_frame(&f), want));
	f.x = false;
	f.y = true;
	want.chroma = LF_CHROMA_FORMAT_YUV440;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp9_frame, vp9_frame(&f), want));
	f.space = 7;
	want.chroma = LF_CHROMA_FORMAT_RGB;
	want.matrix = 0;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp9_frame, vp9_frame(&f), want));

	/* Profiles 2 and 3: 10 or 12 bits. */
	f = vp9_default();
	f.profile = 2;
	f.depth = 10;
	f.space = 5;
	f.width = 3840;
	f.height = 2160;
	want = picture(3840, 2160, LF_CHROMA_FORMAT_YUV420, 10, "Profile 2");
	want.matrix = 9;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp9_frame, vp9_frame(&f), want));
	f.depth = 12;
	want.bit_depth = 12;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp9_frame, vp9_frame(&f), want));

	f.profile = 3;
	f.space = 3;
	f.y = false;
	want = picture(3840, 2160, LF_CHROMA_FORMAT_YUV422, 12, "Profile 3");
	want.matrix = 6;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp9_frame, vp9_frame(&f), want));
	check_cut_short(t, lf_parse_vp9_frame, vp9_frame(&f));

	/* color_space 6 is reserved. */
	f.space = 6;
	want.matrix = 2;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp9_frame, vp9_frame(&f), want));
	lft_end(t);
}

static void media_video_vp9_frames_that_are_not_key_frames(dd_test* t)
{
	vp9_header f;
	vp9_header inter;
	vp9_header existing;
	lf_video_header want;

	lft_begin(t);
	/* Intra-only frames: profile 0 implies BT.601 4:2:0 at 8 bits, the others state theirs. */
	f = vp9_default();
	f.key = false;
	f.show = false;
	f.intra_only = true;
	want = picture(352, 288, LF_CHROMA_FORMAT_YUV420, 8, "Profile 0");
	want.matrix = 5;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp9_frame, vp9_frame(&f), want));
	check_cut_short(t, lf_parse_vp9_frame, vp9_frame(&f));

	f.profile = 2;
	f.depth = 10;
	f.error_resilient = true;
	want = picture(352, 288, LF_CHROMA_FORMAT_YUV420, 10, "Profile 2");
	want.matrix = 1;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp9_frame, vp9_frame(&f), want));

	/* An inter frame with a size of its own gives that and its profile. */
	inter = vp9_default();
	inter.key = false;
	inter.width = 640;
	inter.height = 360;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vp9_frame, vp9_frame(&inter),
	                      picture(640, 360, LF_CHROMA_FORMAT_UNKNOWN, 0, "Profile 0")));
	inter.show = false;
	inter.error_resilient = true;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vp9_frame, vp9_frame(&inter),
	                      picture(640, 360, LF_CHROMA_FORMAT_UNKNOWN, 0, "Profile 0")));

	/* One that takes a reference's size, and one that shows a frame decoded before, give none. */
	inter.found_ref = 1;
	DD_EXPECT(t, refuses(lf_parse_vp9_frame, vp9_frame(&inter)));
	existing = vp9_default();
	existing.existing = true;
	DD_EXPECT(t, refuses(lf_parse_vp9_frame, vp9_frame(&existing)));
	lft_end(t);
}

static void media_video_vp9_frames_refused_for_their_marker_sync_code_or_reserved_bits(dd_test* t)
{
	vp9_header f;

	lft_begin(t);
	f = vp9_default();
	f.marker = 3;
	DD_EXPECT(t, refuses(lf_parse_vp9_frame, vp9_frame(&f)));

	f = vp9_default();
	f.sync = 0x498343;
	DD_EXPECT(t, refuses(lf_parse_vp9_frame, vp9_frame(&f)));

	f = vp9_default();
	f.profile = 3;
	f.depth = 10;
	f.y = false;
	f.reserved = true;
	DD_EXPECT(t, refuses(lf_parse_vp9_frame, vp9_frame(&f)));

	/* 4:2:0 in profile 1, RGB in profile 0, and the colour configuration's reserved bit. */
	f = vp9_default();
	f.profile = 1;
	DD_EXPECT(t, refuses(lf_parse_vp9_frame, vp9_frame(&f)));
	f = vp9_default();
	f.space = 7;
	DD_EXPECT(t, refuses(lf_parse_vp9_frame, vp9_frame(&f)));
	f = vp9_default();
	f.profile = 1;
	f.y = false;
	f.colour_reserved = true;
	DD_EXPECT(t, refuses(lf_parse_vp9_frame, vp9_frame(&f)));

	f = vp9_default();
	f.width = 65536;
	DD_EXPECT(t, refuses(lf_parse_vp9_frame, vp9_frame(&f)));
	DD_EXPECT(t, refuses(lf_parse_vp9_frame, nothing()));
	lft_end(t);
}

static void media_video_vp8_key_frames_give_their_size(dd_test* t)
{
	dd_view_u8 frame;
	dd_slice_u8 scaled;

	lft_begin(t);
	frame = lft_vp8_frame(640, 480);
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vp8_frame, frame, picture(640, 480, LF_CHROMA_FORMAT_YUV420, 8, "Profile 0")));
	check_cut_short(t, lf_parse_vp8_frame, first(frame, 16));
	check_damaged(t, lf_parse_vp8_frame, first(frame, 16));

	/* The version names the profile; the size's top two bits are an upscaling. */
	scaled = lft_dup(frame);
	if (scaled.p != NULL && scaled.len > 9)
	{
		scaled.p[0] = (uint8_t)(scaled.p[0] | 3u << 1);
		scaled.p[7] = (uint8_t)(scaled.p[7] | 0xC0u);
		scaled.p[9] = (uint8_t)(scaled.p[9] | 0x40u);
		DD_EXPECT_STR(t, "",
		              read_as(lf_parse_vp8_frame, lft_view(scaled),
		                      picture(640, 480, LF_CHROMA_FORMAT_YUV420, 8, "Profile 3")));
		scaled.p[0] = (uint8_t)(scaled.p[0] | 4u << 1);
		DD_EXPECT_STR(t, "",
		              read_as(lf_parse_vp8_frame, lft_view(scaled), picture(640, 480, LF_CHROMA_FORMAT_YUV420, 8, "")));
	}

	DD_EXPECT(t, refuses(lf_parse_vp8_frame, lft_with_byte(frame, 0, frame.p[0] | 1u)));
	DD_EXPECT(t, refuses(lf_parse_vp8_frame, lft_with_byte(frame, 4, 0x02)));
	DD_EXPECT(t, refuses(lf_parse_vp8_frame, lft_vp8_frame(0, 480)));

	/* tagged.webm's frame. */
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vp8_frame, hex("3000009d012a100010000000000000000000"),
	                      picture(16, 16, LF_CHROMA_FORMAT_YUV420, 8, "Profile 0")));
	lft_end(t);
}

static dd_view_u8 vp_record(uint32_t profile, uint32_t depth, uint32_t subsampling, bool full, uint32_t primaries,
                            uint32_t transfer, uint32_t matrix)
{
	return lft_cat(2,
	               lft_u8s(6, (int)profile, 31, (int)(depth << 4 | subsampling << 1 | (full ? 1u : 0)), (int)primaries,
	                       (int)transfer, (int)matrix),
	               lft_be16(0));
}

static void media_video_vpcc_gives_the_profile_depth_sampling_range_and_colour(dd_test* t)
{
	lf_video_header want;
	dd_view_u8 hdr;

	lft_begin(t);
	want = picture(0, 0, LF_CHROMA_FORMAT_YUV420, 10, "Profile 2");
	(void)colour(&want, 9, 16, 9);
	want.full_range = true;
	hdr = vp_record(2, 10, 1, true, 9, 16, 9);
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp_config, hdr, want));
	check_cut_short(t, lf_parse_vp_config, hdr);
	check_damaged(t, lf_parse_vp_config, hdr);

	want = picture(0, 0, LF_CHROMA_FORMAT_YUV420, 8, "Profile 0");
	(void)colour(&want, 1, 1, 1);
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp_config, vp_record(0, 8, 0, false, 1, 1, 1), want));
	want = picture(0, 0, LF_CHROMA_FORMAT_YUV422, 8, "Profile 1");
	(void)colour(&want, 1, 1, 1);
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp_config, vp_record(1, 8, 2, false, 1, 1, 1), want));
	want.chroma = LF_CHROMA_FORMAT_YUV444;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp_config, vp_record(1, 8, 3, false, 1, 1, 1), want));

	/* The identity matrix at 4:4:4 is RGB; reserved code points say nothing. */
	want = picture(0, 0, LF_CHROMA_FORMAT_RGB, 12, "Profile 3");
	(void)colour(&want, 1, 13, 0);
	want.full_range = true;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vp_config, vp_record(3, 12, 3, true, 1, 13, 0), want));
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vp_config, vp_record(0, 8, 1, false, 3, 0, 3),
	                      picture(0, 0, LF_CHROMA_FORMAT_YUV420, 8, "Profile 0")));

	DD_EXPECT(t, refuses(lf_parse_vp_config, vp_record(0, 9, 1, false, 1, 1, 1)));
	DD_EXPECT(t, refuses(lf_parse_vp_config, vp_record(0, 8, 4, false, 1, 1, 1)));
	DD_EXPECT(t, refuses(lf_parse_vp_config, vp_record(4, 8, 1, false, 1, 1, 1)));
	lft_end(t);
}

/* ---- MPEG-4 Part 2 tests
   ------------------------------------------------------------------------------------------- */

static void media_video_mpeg_4_part_2_reads_its_visual_object_sequence_down_to_the_layer(dd_test* t)
{
	mpeg4_stream s;
	lf_video_header want;
	dd_view_u8 headers;

	lft_begin(t);
	s = mpeg4_default();
	s.object_verid = 2;
	s.signal = true;
	s.full_range = true;
	s.colour = true;
	s.primaries = 1;
	s.transfer = 1;
	s.matrix = 1;
	s.aspect = 3;
	s.control = true;
	s.vbv = true;
	s.fixed_rate = true;
	s.interlaced = true;

	want = picture(720, 480, LF_CHROMA_FORMAT_YUV420, 8, "Advanced Simple Profile");
	(void)aspect(&want, 10, 11);
	(void)colour(&want, 1, 1, 1);
	want.full_range = true;
	want.interlaced = true;
	want.frame_rate = 30000.0 / 1001;

	headers = mpeg4_headers(&s);
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg4_video, headers, want));
	check_cut_short(t, lf_parse_mpeg4_video, headers);
	check_damaged(t, lf_parse_mpeg4_video, headers);
	lft_end(t);
}

static void media_video_mpeg_4_part_2_reads_a_layer_alone(dd_test* t)
{
	/* The shapes of a pixel by aspect_ratio_info, which reserves 6 to 14. */
	static const uint32_t shapes[][3] = {{1, 1, 1}, {2, 12, 11}, {4, 16, 11}, {5, 40, 33}, {9, 0, 0}};
	mpeg4_stream s;
	lf_video_header want;
	size_t i;

	lft_begin(t);
	s = mpeg4_default();
	s.sequence = false;
	s.object = false;
	s.type = 1;
	s.aspect = 15;
	s.par_width = 64;
	s.par_height = 45;
	s.resolution = 25;
	s.width = 352;
	s.height = 288;
	want = picture(352, 288, LF_CHROMA_FORMAT_YUV420, 8, "");
	(void)aspect(&want, 64, 45);
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg4_video, mpeg4_headers(&s), want));

	/* A fixed rate of one tick in 25. */
	s.fixed_rate = true;
	s.increment = 1;
	want.frame_rate = 25;
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg4_video, mpeg4_headers(&s), want));

	for (i = 0; i < sizeof shapes / sizeof shapes[0]; ++i)
	{
		s.aspect = shapes[i][0];
		(void)aspect(&want, shapes[i][1], shapes[i][2]);
		DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg4_video, mpeg4_headers(&s), want));
	}
	lft_end(t);
}

static void media_video_mpeg_4_part_2_layers_with_sprites_depth_and_shapes(dd_test* t)
{
	mpeg4_stream s;
	lf_video_header want;

	lft_begin(t);
	/* Version 2: two bits of sprite_enable, here global motion compensation, and a 10-bit picture. */
	s = mpeg4_default();
	s.layer_verid = 2;
	s.sprite = 2;
	s.not_8_bit = true;
	s.depth = 10;
	s.width = 640;
	s.height = 360;
	want = picture(640, 360, LF_CHROMA_FORMAT_YUV420, 10, "Advanced Simple Profile");
	(void)aspect(&want, 1, 1);
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg4_video, mpeg4_headers(&s), want));
	check_cut_short(t, lf_parse_mpeg4_video, mpeg4_headers(&s));

	/* Version 1: a static sprite's size and place, and 12 bits. */
	s.layer_verid = 1;
	s.sprite = 1;
	s.depth = 12;
	want.bit_depth = 12;
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg4_video, mpeg4_headers(&s), want));

	/* Shapes other than a rectangle have no size; a grayscale one in version 2 has an extension. */
	s = mpeg4_default();
	s.shape = 2;
	want = picture(0, 0, LF_CHROMA_FORMAT_YUV420, 8, "Advanced Simple Profile");
	(void)aspect(&want, 1, 1);
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg4_video, mpeg4_headers(&s), want));
	s.shape = 3;
	s.layer_verid = 2;
	s.interlaced = true;
	want.interlaced = true;
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg4_video, mpeg4_headers(&s), want));
	s.shape = 1;
	s.layer_verid = 1;
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg4_video, mpeg4_headers(&s), want));
	lft_end(t);
}

typedef struct indication_case
{
	uint32_t indication;
	const char* name;
} indication_case;

static void media_video_mpeg_4_part_2_profiles_are_named_by_their_high_bits_as_ffmpeg_names_them(dd_test* t)
{
	static const indication_case cases[] = {
		{0x01, "Simple Profile"},
		{0x08, "Simple Profile"},
		{0x11, "Simple Scalable Profile"},
		{0x21, "Core Profile"},
		{0x32, "Main Profile"},
		{0x42, "N-bit Profile"},
		{0x51, "Scalable Texture Profile"},
		{0x61, "Simple Face Animation Profile"},
		{0x71, "Basic Animated Texture Profile"},
		{0x81, "Hybrid Profile"},
		{0x91, "Advanced Real Time Simple Profile"},
		{0xA1, "Core Scalable Profile"},
		{0xB1, "Advanced Coding Profile"},
		{0xC1, "Advanced Core Profile"},
		{0xD1, "Advanced Scalable Texture Profile"},
		{0xE1, "Simple Studio Profile"},
		{0xF3, "Advanced Simple Profile"},
	};
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		mpeg4_stream s = mpeg4_default();
		s.profile_level = cases[i].indication;
		DD_EXPECT_STR(t, cases[i].name, read(t, lf_parse_mpeg4_video, mpeg4_headers(&s)).profile);
	}
	lft_end(t);
}

static void media_video_mpeg_4_part_2_refuses_streams_it_cannot_read(dd_test* t)
{
	mpeg4_stream s;

	lft_begin(t);
	s = mpeg4_default();
	s.resolution = 0;
	DD_EXPECT(t, refuses(lf_parse_mpeg4_video, mpeg4_headers(&s)));
	s = mpeg4_default();
	s.type = 15;
	DD_EXPECT(t, refuses(lf_parse_mpeg4_video, mpeg4_headers(&s)));
	s.type = 14;
	DD_EXPECT(t, refuses(lf_parse_mpeg4_video, mpeg4_headers(&s)));
	s = mpeg4_default();
	s.width = 0;
	DD_EXPECT(t, refuses(lf_parse_mpeg4_video, mpeg4_headers(&s)));

	/* Start codes without a layer. */
	DD_EXPECT(t, refuses(lf_parse_mpeg4_video, lft_cat(5, lft_be32(0x1B0), lft_u8s(1, 0xF5), lft_be32(0x100),
	                                                   lft_be32(0x1B6), lft_u8s(1, 0x12))));
	DD_EXPECT(t, refuses(lf_parse_mpeg4_video, nothing()));
	lft_end(t);
}

static void media_video_mpeg_4_part_2_from_a_real_file_reads_as_ffmpeg_reads_it(dd_test* t)
{
	dd_view_u8 info;
	lf_video_header want;

	lft_begin(t);
	/* ipod.mov's esds: 3ivx's Simple Profile, which fixes 25 frames a second though the file plays 10. */
	info = hex("000001b001000001b58913000001000000012000c488800ce18a021e0a31000001b23369767840a7");
	want = picture(640, 480, LF_CHROMA_FORMAT_YUV420, 8, "Simple Profile");
	(void)aspect(&want, 1, 1);
	want.frame_rate = 25;
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg4_video, info, want));
	check_cut_short(t, lf_parse_mpeg4_video, info);
	lft_end(t);
}

/* ---- MPEG-1 and MPEG-2 tests
   --------------------------------------------------------------------------------------- */

static void media_video_mpeg_1_sequence_headers_give_pixel_shapes_from_their_own_table(dd_test* t)
{
	mpeg12_stream s;
	lf_video_header want;
	dd_view_u8 headers;

	lft_begin(t);
	s = mpeg12_default();
	s.width = 352;
	s.height = 240;
	s.aspect = 12;
	s.extension = false;
	want = picture(352, 240, LF_CHROMA_FORMAT_YUV420, 8, "");
	(void)aspect(&want, 200, 219);
	want.frame_rate = 30000.0 / 1001;
	headers = mpeg12_headers(&s);
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg12_video, headers, want));
	check_cut_short(t, lf_parse_mpeg12_video, headers);
	check_damaged(t, lf_parse_mpeg12_video, headers);

	/* A header that ends the data is MPEG-1's, quantiser matrices and all. */
	s.intra_matrix = true;
	s.non_intra_matrix = true;
	s.aspect = 8;
	s.rate = 3;
	(void)aspect(&want, 178, 163);
	want.frame_rate = 25;
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg12_video, first(mpeg12_headers(&s), 4 + 8 + 128), want));

	/* Xing's 15 frames a second, and the reserved codes. */
	s.rate = 9;
	want.frame_rate = 15;
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg12_video, mpeg12_headers(&s), want));
	s.rate = 14;
	s.aspect = 15;
	want.frame_rate = 0;
	(void)aspect(&want, 0, 0);
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg12_video, mpeg12_headers(&s), want));
	lft_end(t);
}

static void media_video_mpeg_2_sequence_extensions_give_the_profile_sampling_scan_and_rate(dd_test* t)
{
	mpeg12_stream s;
	lf_video_header want;
	lf_video_header mpeg1;
	dd_view_u8 headers;

	lft_begin(t);
	/* Main at Main level, 16:9 on 720 by 480 pixels, interlaced. */
	s = mpeg12_default();
	want = picture(720, 480, LF_CHROMA_FORMAT_YUV420, 8, "Main");
	(void)aspect(&want, 32, 27);
	want.interlaced = true;
	want.frame_rate = 30000.0 / 1001;
	headers = mpeg12_headers(&s);
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg12_video, headers, want));

	/* Cut where the sequence header ends, it is MPEG-1's: code 3 is a 0.7031 pixel there. */
	mpeg1 = picture(720, 480, LF_CHROMA_FORMAT_YUV420, 8, "");
	(void)aspect(&mpeg1, 64, 45);
	mpeg1.frame_rate = 30000.0 / 1001;
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg12_video, first(headers, 12), mpeg1));
	check_mpeg2_cut_short(t, headers, 12);
	check_damaged(t, lf_parse_mpeg12_video, headers);

	/* The 4:2:2 profile past both matrices, 4:3 pixels, and twice the rate. */
	s.intra_matrix = true;
	s.non_intra_matrix = true;
	s.indication = 0x85;
	s.chroma = 2;
	s.aspect = 2;
	s.rate = 3;
	s.rate_n = 1;
	s.progressive = true;
	want = picture(720, 480, LF_CHROMA_FORMAT_YUV422, 8, "4:2:2");
	(void)aspect(&want, 8, 9);
	want.frame_rate = 50;
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg12_video, mpeg12_headers(&s), want));

	/* Sizes past 12 bits, 4:4:4, a 2.21:1 display and High profile. */
	s = mpeg12_default();
	s.width = 5000;
	s.height = 3000;
	s.aspect = 4;
	s.indication = 0x14;
	s.chroma = 3;
	s.progressive = true;
	s.rate = 8;
	want = picture(5000, 3000, LF_CHROMA_FORMAT_YUV444, 8, "High");
	(void)aspect(&want, 663, 500);
	want.frame_rate = 60;
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg12_video, mpeg12_headers(&s), want));
	lft_end(t);
}

static void media_video_mpeg_2_sequence_display_extensions_give_the_colour(dd_test* t)
{
	mpeg12_stream s;
	lf_video_header want;
	dd_view_u8 headers;

	lft_begin(t);
	s = mpeg12_default();
	s.aspect = 1;
	s.rate = 3;
	s.rate_n = 2;
	s.rate_d = 4;
	s.progressive = true;
	s.user_data = true;
	s.display = true;
	s.colour = true;
	s.primaries = 5;
	s.transfer = 6;
	s.matrix = 5;
	want = picture(720, 480, LF_CHROMA_FORMAT_YUV420, 8, "Main");
	(void)aspect(&want, 1, 1);
	(void)colour(&want, 5, 6, 5);
	want.frame_rate = 15;
	headers = mpeg12_headers(&s);
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg12_video, headers, want));
	check_mpeg2_cut_short(t, headers, 12);

	s.colour = false;
	(void)colour(&want, 2, 2, 2);
	DD_EXPECT_STR(t, "", read_as(lf_parse_mpeg12_video, mpeg12_headers(&s), want));
	lft_end(t);
}

static void media_video_mpeg_2_profiles_are_named_as_ffmpeg_names_them(dd_test* t)
{
	static const indication_case cases[] = {
		{0x14, "High"},
		{0x24, "Spatially Scalable"},
		{0x34, "SNR Scalable"},
		{0x48, "Main"},
		{0x58, "Simple"},
		{0x82, "4:2:2"},
		{0x85, "4:2:2"},
		{0x8A, "Multi-view"},
		{0x8E, "Multi-view"},
		{0x64, ""},
		{0x04, ""},
		{0x80, ""},
	};
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		mpeg12_stream s = mpeg12_default();
		s.indication = cases[i].indication;
		DD_EXPECT_STR(t, cases[i].name, read(t, lf_parse_mpeg12_video, mpeg12_headers(&s)).profile);
	}
	lft_end(t);
}

static void media_video_mpeg_1_and_mpeg_2_refuse_damaged_sequence_headers(dd_test* t)
{
	mpeg12_stream s;
	dd_view_u8 headers;
	lf_video_header want;

	lft_begin(t);
	s = mpeg12_default();
	s.marker = false;
	DD_EXPECT(t, refuses(lf_parse_mpeg12_video, mpeg12_headers(&s)));
	s = mpeg12_default();
	s.width = 0;
	DD_EXPECT(t, refuses(lf_parse_mpeg12_video, mpeg12_headers(&s)));

	/* After the header: a byte that starts no start code, and zeros that end the data. */
	s = mpeg12_default();
	headers = mpeg12_headers(&s);
	DD_EXPECT(t, refuses(lf_parse_mpeg12_video, lft_with_byte(headers, 12, 0x47)));
	DD_EXPECT(t, refuses(lf_parse_mpeg12_video, first(headers, 14)));

	/* Other start codes before the header are passed over; none at all is refused. */
	want = picture(720, 480, LF_CHROMA_FORMAT_YUV420, 8, "Main");
	(void)aspect(&want, 32, 27);
	want.interlaced = true;
	want.frame_rate = 30000.0 / 1001;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_mpeg12_video,
	                      lft_cat(5, lft_u8s(1, 0), lft_be32(0x1B8), lft_u8s(1, 0x10), lft_be32(0x100), headers),
	                      want));
	DD_EXPECT(t, refuses(lf_parse_mpeg12_video, lft_cat(3, lft_be32(0x1B8), lft_be32(0x100), lft_be32(0x1B7))));
	DD_EXPECT(t, refuses(lf_parse_mpeg12_video, nothing()));

	/* An extension other than the sequence extension makes it MPEG-1. */
	DD_EXPECT_EQ_U64(
		t, 0, read(t, lf_parse_mpeg12_video, lft_with_byte(headers, 16, (headers.p[16] & 0x0Fu) | 0x20u)).profile.len);
	lft_end(t);
}

static void media_video_mpeg_2_from_a_real_file_reads_as_ffmpeg_reads_it(dd_test* t)
{
	lf_video_header want;

	lft_begin(t);
	/* gen.mpg: FFmpeg's encoder writes 15 frames a second as 25 times 3/5, and 4:3 on 160 by 120 pixels. */
	want = picture(160, 120, LF_CHROMA_FORMAT_YUV420, 8, "Main");
	(void)aspect(&want, 1, 1);
	want.frame_rate = 15;
	DD_EXPECT_STR(
		t, "",
		read_as(lf_parse_mpeg12_video,
	            hex("000001b30a007823ffffe000000001b5148a00010044000001b80008004000000100000ffff8000001b58ffff3418000"),
	            want));
	lft_end(t);
}

/* ---- Motion JPEG tests
   --------------------------------------------------------------------------------------------- */

static lf_video_header jpeg_picture(uint32_t width, uint32_t height, uint32_t chroma, uint32_t depth,
                                    const char* profile)
{
	lf_video_header h = picture(width, height, chroma, depth, profile);
	h.matrix = 5;
	h.full_range = true;
	return h;
}

static void media_video_jpeg_frames_give_their_size_depth_and_sampling(dd_test* t)
{
	static const struct
	{
		uint8_t luma;
		uint32_t chroma;
	} samplings[] = {
		{0x21, LF_CHROMA_FORMAT_YUV422}, {0x11, LF_CHROMA_FORMAT_YUV444},  {0x41, LF_CHROMA_FORMAT_YUV411},
		{0x12, LF_CHROMA_FORMAT_YUV440}, {0x42, LF_CHROMA_FORMAT_UNKNOWN},
	};
	static const jpeg_component finer[] = {{1, 0x11}, {2, 0x22}, {3, 0x22}};
	static const jpeg_component apart[] = {{1, 0x22}, {2, 0x11}, {3, 0x21}};
	static const jpeg_component gray[] = {{1, 0x11}};
	static const jpeg_component cmyk[] = {{1, 0x11}, {2, 0x11}, {3, 0x11}, {4, 0x11}};
	lf_video_header want;
	dd_view_u8 frame;
	size_t i;

	lft_begin(t);
	want = jpeg_picture(640, 480, LF_CHROMA_FORMAT_YUV420, 8, "Baseline");
	frame = jpeg_frame(0xC0, 8, 640, 480, ycbcr420, 3);
	DD_EXPECT_STR(t, "", read_as(lf_parse_jpeg_frame, frame, want));
	check_cut_short(t, lf_parse_jpeg_frame, frame);
	check_damaged(t, lf_parse_jpeg_frame, frame);

	for (i = 0; i < sizeof samplings / sizeof samplings[0]; ++i)
	{
		jpeg_component components[3] = {{1, 0}, {2, 0x11}, {3, 0x11}};
		components[0].sampling = samplings[i].luma;
		want.chroma = samplings[i].chroma;
		DD_EXPECT_STR(t, "", read_as(lf_parse_jpeg_frame, jpeg_frame(0xC0, 8, 640, 480, components, 3), want));
	}

	/* Chroma sampled finer than luma, or its two components sampled apart, names nothing. */
	want.chroma = LF_CHROMA_FORMAT_UNKNOWN;
	DD_EXPECT_STR(t, "", read_as(lf_parse_jpeg_frame, jpeg_frame(0xC0, 8, 640, 480, finer, 3), want));
	DD_EXPECT_STR(t, "", read_as(lf_parse_jpeg_frame, jpeg_frame(0xC0, 8, 640, 480, apart, 3), want));

	/* Gray and CMYK state no colour. */
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_jpeg_frame, jpeg_frame(0xC0, 8, 640, 480, gray, 1),
	                      picture(640, 480, LF_CHROMA_FORMAT_GRAY, 8, "Baseline")));
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_jpeg_frame, jpeg_frame(0xC0, 8, 640, 480, cmyk, 4),
	                      picture(640, 480, LF_CHROMA_FORMAT_UNKNOWN, 8, "Baseline")));
	lft_end(t);
}

static void media_video_jpeg_frame_headers_name_their_process(dd_test* t)
{
	static const struct
	{
		uint32_t marker;
		uint32_t precision;
		const char* name;
	} cases[] = {
		{0xC1, 12, "Sequential"},
		{0xC2, 8, "Progressive"},
		{0xC3, 16, "Lossless"},
		{0xC5, 8, ""},
		{0xC7, 8, ""},
		{0xC9, 8, ""},
		{0xCB, 8, ""},
		{0xCD, 12, ""},
		{0xCF, 8, ""},
	};
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		const lf_video_header want = jpeg_picture(320, 240, LF_CHROMA_FORMAT_YUV420, cases[i].precision, cases[i].name);
		DD_EXPECT_STR(t, "",
		              read_as(lf_parse_jpeg_frame,
		                      jpeg_frame(cases[i].marker, cases[i].precision, 320, 240, ycbcr420, 3), want));
	}
	lft_end(t);
}

static void media_video_jpeg_markers_before_the_frame_header_avi1_fields_adobe_rgb_and_video_levels(dd_test* t)
{
	static const jpeg_component full[] = {{1, 0x11}, {2, 0x11}, {3, 0x11}};
	static const jpeg_component rgb[] = {{'R', 0x11}, {'G', 0x11}, {'B', 0x11}};
	lf_video_header want;
	dd_view_u8 fields;

	lft_begin(t);
	/* Each image of the frame is one field of two. */
	want = jpeg_picture(720, 480, LF_CHROMA_FORMAT_YUV420, 8, "Baseline");
	want.interlaced = true;
	fields = jpeg_frame_with(0xC0, 8, 720, 240, ycbcr420, 3, avi1(1));
	DD_EXPECT_STR(t, "", read_as(lf_parse_jpeg_frame, fields, want));
	check_cut_short(t, lf_parse_jpeg_frame, fields);
	DD_EXPECT_STR(t, "", read_as(lf_parse_jpeg_frame, jpeg_frame_with(0xC0, 8, 720, 240, ycbcr420, 3, avi1(2)), want));
	DD_EXPECT(t, refuses(lf_parse_jpeg_frame, jpeg_frame_with(0xC0, 8, 720, 40000, ycbcr420, 3, avi1(2))));

	want.height = 240;
	want.interlaced = false;
	DD_EXPECT_STR(t, "", read_as(lf_parse_jpeg_frame, jpeg_frame_with(0xC0, 8, 720, 240, ycbcr420, 3, avi1(0)), want));

	/* FFmpeg's comment for a frame it coded at video levels. */
	want.full_range = false;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_jpeg_frame,
	                      jpeg_frame_with(0xC0, 8, 720, 240, ycbcr420, 3, jpeg_comment("CS=ITU601")), want));

	/* RGB by Adobe's transform 0, or by component IDs R, G and B. */
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_jpeg_frame, jpeg_frame_with(0xC0, 8, 720, 240, full, 3, adobe(0)),
	                      picture(720, 240, LF_CHROMA_FORMAT_RGB, 8, "Baseline")));
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_jpeg_frame, jpeg_frame(0xC0, 8, 720, 240, rgb, 3),
	                      picture(720, 240, LF_CHROMA_FORMAT_RGB, 8, "Baseline")));

	want = jpeg_picture(720, 240, LF_CHROMA_FORMAT_YUV444, 8, "Baseline");
	DD_EXPECT_STR(t, "", read_as(lf_parse_jpeg_frame, jpeg_frame_with(0xC0, 8, 720, 240, full, 3, adobe(1)), want));
	lft_end(t);
}

static void media_video_jpeg_frames_refused_for_what_comes_before_their_frame_header(dd_test* t)
{
	dd_view_u8 frame;

	lft_begin(t);
	frame = jpeg_frame(0xC0, 8, 640, 480, ycbcr420, 3);
	DD_EXPECT(t, refuses(lf_parse_jpeg_frame, lft_with_byte(frame, 1, 0xD9)));
	DD_EXPECT(t, refuses(lf_parse_jpeg_frame, lft_u8s(1, 0xFF)));

	/* A scan or the end before any frame header. */
	DD_EXPECT(t, refuses(lf_parse_jpeg_frame, lft_cat(4, lft_u8s(4, 0xFF, 0xD8, 0xFF, 0xDA), lft_be16(8), lft_zeros(6),
	                                                  lft_u8s(2, 0xFF, 0xD9))));
	DD_EXPECT(t, refuses(lf_parse_jpeg_frame, lft_u8s(4, 0xFF, 0xD8, 0xFF, 0xD9)));

	/* A segment whose length runs past the data, or is too short to be one. */
	DD_EXPECT(t, refuses(lf_parse_jpeg_frame,
	                     lft_cat(3, lft_u8s(4, 0xFF, 0xD8, 0xFF, 0xE1), lft_be16(1000), lft_zeros(20))));
	DD_EXPECT(t, refuses(lf_parse_jpeg_frame,
	                     lft_cat(3, lft_u8s(4, 0xFF, 0xD8, 0xFF, 0xE1), lft_be16(1), first(frame, 50))));

	DD_EXPECT(t, refuses(lf_parse_jpeg_frame, jpeg_frame(0xC0, 8, 0, 480, ycbcr420, 3)));
	DD_EXPECT(t, refuses(lf_parse_jpeg_frame, jpeg_frame(0xC0, 8, 640, 0, ycbcr420, 3)));
	DD_EXPECT(t, refuses(lf_parse_jpeg_frame, jpeg_frame(0xC0, 0, 640, 480, ycbcr420, 3)));
	DD_EXPECT(t, refuses(lf_parse_jpeg_frame, jpeg_frame(0xC0, 8, 640, 480, NULL, 0)));

	/* Fill bytes before a marker, and bytes that are no marker, are passed over. */
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_jpeg_frame,
	                      jpeg_frame_with(0xC0, 8, 640, 480, ycbcr420, 3,
	                                      lft_u8s(8, 0xFF, 0xFF, 0xFF, 0x01, 0x12, 0x34, 0xFF, 0xD0)),
	                      jpeg_picture(640, 480, LF_CHROMA_FORMAT_YUV420, 8, "Baseline")));
	lft_end(t);
}

static void media_video_jpeg_frames_from_real_files_read_as_ffmpeg_reads_them(dd_test* t)
{
	dd_view_u8 progressive;

	lft_begin(t);
	/* deep16.jpg: lossless 16-bit RGB, by Adobe's marker and its components' IDs. */
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_jpeg_frame,
	                      hex("ffd8ffee000e41646f626500640000000000ffc30011100040004003521100471100421100"),
	                      picture(64, 64, LF_CHROMA_FORMAT_RGB, 16, "Lossless")));

	/* deep12gray.jpg: 12-bit extended sequential gray. */
	DD_EXPECT_STR(
		t, "",
		read_as(
			lf_parse_jpeg_frame,
			hex("ffd8ffe000104a46494600010100000100010000ffdb0043000101010101010101010101010101010101010101010101010101"
	            "0101010101"
	            "010101010101010101010101010101010101010101010101010101010101010101ffc1000b0c0040004001011100"),
			picture(64, 64, LF_CHROMA_FORMAT_GRAY, 12, "Sequential")));

	/* Progressive.jpg: JFIF 4:2:0. */
	progressive = hex(
		"ffd8ffe000104a46494600010100000100010000ffdb00430006040506050406060506070706080a100a0a09090a140e0f0c1017141818"
		"17"
		"1416161a1d251f1a1b231c1616202c20232627292a29191f2d302d283025282928ffdb0043010707070a080a130a0a13281a161a282828"
		"28"
		"28282828282828282828282828282828282828282828282828282828282828282828282828282828282828282828ffc200110801000100"
		"03"
		"012200021101031101");
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_jpeg_frame, progressive,
	                      jpeg_picture(256, 256, LF_CHROMA_FORMAT_YUV420, 8, "Progressive")));
	check_cut_short(t, lf_parse_jpeg_frame, progressive);
	lft_end(t);
}

/* ---- Theora tests
   -------------------------------------------------------------------------------------------------- */

static void media_video_theora_identification_headers_give_the_picture_within_the_frame(dd_test* t)
{
	theora_info info;
	lf_video_header want;
	dd_view_u8 header;

	lft_begin(t);
	info = theora_default();
	want = picture(1920, 1080, LF_CHROMA_FORMAT_YUV420, 8, "");
	(void)aspect(&want, 1, 1);
	(void)colour(&want, 5, 1, 5);
	want.frame_rate = 30000.0 / 1001;
	header = theora_header(&info);
	DD_EXPECT_STR(t, "", read_as(lf_parse_theora_header, header, want));
	check_cut_short(t, lf_parse_theora_header, header);
	check_damaged(t, lf_parse_theora_header, header);

	/* Rec. 470M, 4:2:2 and 4:4:4; no shape or rate stated. */
	info.colour_space = 1;
	info.pixel_format = 2;
	info.aspect_numerator = 0;
	info.rate_denominator = 0;
	want.chroma = LF_CHROMA_FORMAT_YUV422;
	(void)aspect(&want, 0, 0);
	(void)colour(&want, 4, 1, 5);
	want.frame_rate = 0;
	DD_EXPECT_STR(t, "", read_as(lf_parse_theora_header, theora_header(&info), want));
	info.pixel_format = 3;
	info.colour_space = 0;
	want.chroma = LF_CHROMA_FORMAT_YUV444;
	(void)colour(&want, 2, 2, 2);
	DD_EXPECT_STR(t, "", read_as(lf_parse_theora_header, theora_header(&info), want));

	/* A picture offset within its frame of macroblocks, and anamorphic pixels. */
	info = theora_default();
	info.frame_width = 720;
	info.frame_height = 576;
	info.width = 704;
	info.height = 570;
	info.x = 16;
	info.y = 6;
	info.aspect_numerator = 128;
	info.aspect_denominator = 117;
	info.rate_numerator = 25;
	info.rate_denominator = 1;
	want = picture(704, 570, LF_CHROMA_FORMAT_YUV420, 8, "");
	(void)aspect(&want, 128, 117);
	(void)colour(&want, 5, 1, 5);
	want.frame_rate = 25;
	DD_EXPECT_STR(t, "", read_as(lf_parse_theora_header, theora_header(&info), want));
	lft_end(t);
}

static void media_video_theora_identification_headers_refused(dd_test* t)
{
	theora_info info;

	lft_begin(t);
	info = theora_default();
	info.pixel_format = 1;
	DD_EXPECT(t, refuses(lf_parse_theora_header, theora_header(&info)));
	info = theora_default();
	info.major = 4;
	DD_EXPECT(t, refuses(lf_parse_theora_header, theora_header(&info)));
	info = theora_default();
	info.minor = 1;
	DD_EXPECT(t, refuses(lf_parse_theora_header, theora_header(&info)));

	/* A picture larger than its frame, or offset out of it. */
	info = theora_default();
	info.width = 1936;
	DD_EXPECT(t, refuses(lf_parse_theora_header, theora_header(&info)));
	info = theora_default();
	info.x = 1;
	DD_EXPECT(t, refuses(lf_parse_theora_header, theora_header(&info)));
	info.x = 0;
	info.y = 9;
	DD_EXPECT(t, refuses(lf_parse_theora_header, theora_header(&info)));
	info = theora_default();
	info.width = 0;
	DD_EXPECT(t, refuses(lf_parse_theora_header, theora_header(&info)));

	info = theora_default();
	DD_EXPECT(t, refuses(lf_parse_theora_header, lft_with_byte(theora_header(&info), 0, 0x01)));
	lft_end(t);
}

/* ---- DV tests
   ------------------------------------------------------------------------------------------------------ */

static void media_video_dv_header_blocks_give_the_system_and_its_sampling(dd_test* t)
{
	dv_info d;
	lf_video_header want;

	lft_begin(t);
	d = dv_default();
	d.blocks = 1;
	want = picture(720, 480, LF_CHROMA_FORMAT_YUV411, 8, "");
	want.frame_rate = 30000.0 / 1001;
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, dv_frame(&d), want));
	check_cut_short(t, lf_parse_dv_frame, dv_frame(&d));
	check_damaged(t, lf_parse_dv_frame, dv_frame(&d));

	/* 625/50: IEC 61834 at 4:2:0, SMPTE 314M at 4:1:1. */
	d.fifty = true;
	want = picture(720, 576, LF_CHROMA_FORMAT_YUV420, 8, "");
	want.frame_rate = 25;
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, dv_frame(&d), want));
	d.apt = 1;
	want.chroma = LF_CHROMA_FORMAT_YUV411;
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, dv_frame(&d), want));
	lft_end(t);
}

/* A DV frame cut before its VAUX blocks reads as its header block alone. */
static bool dv_agreement(const lf_video_header* part, const lf_video_header* whole, const void* ctx)
{
	return same(part, whole) || same(part, (const lf_video_header*)ctx);
}

static void media_video_dv_source_packs_give_the_format_the_display_s_shape_and_the_scan(dd_test* t)
{
	dv_info d;
	lf_video_header want;
	lf_video_header header_only;
	dd_view_u8 frame;

	lft_begin(t);
	/* 25 Mbps 525/60, 4:3 and interlaced. */
	d = dv_default();
	d.signal_type = 0;
	d.display = 0;
	want = picture(720, 480, LF_CHROMA_FORMAT_YUV411, 8, "");
	(void)aspect(&want, 8, 9);
	want.interlaced = true;
	want.frame_rate = 30000.0 / 1001;
	frame = dv_frame(&d);
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, frame, want));
	check_damaged(t, lf_parse_dv_frame, frame);

	header_only = picture(720, 480, LF_CHROMA_FORMAT_YUV411, 8, "");
	header_only.frame_rate = 30000.0 / 1001;
	check_cut_short_by(t, lf_parse_dv_frame, frame, dv_agreement, &header_only);

	/* 625/50, 16:9 by DISP 2, and by 7 in the consumer format alone; progressive by IL. */
	d.fifty = true;
	d.display = 2;
	d.interlaced = false;
	want = picture(720, 576, LF_CHROMA_FORMAT_YUV420, 8, "");
	(void)aspect(&want, 64, 45);
	want.frame_rate = 25;
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, dv_frame(&d), want));
	d.display = 7;
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, dv_frame(&d), want));
	d.apt = 1;
	want.chroma = LF_CHROMA_FORMAT_YUV411;
	(void)aspect(&want, 16, 15);
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, dv_frame(&d), want));

	/* DVCPRO50. */
	d = dv_default();
	d.apt = 1;
	d.signal_type = 4;
	want = picture(720, 480, LF_CHROMA_FORMAT_YUV422, 8, "");
	want.frame_rate = 30000.0 / 1001;
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, dv_frame(&d), want));
	d.fifty = true;
	want.height = 576;
	want.frame_rate = 25;
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, dv_frame(&d), want));

	/* IEC 61883-5's type, for 625/50 alone. */
	d = dv_default();
	d.fifty = true;
	d.apt = 1;
	d.signal_type = 1;
	want.chroma = LF_CHROMA_FORMAT_YUV420;
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, dv_frame(&d), want));
	d.fifty = false;
	DD_EXPECT(t, refuses(lf_parse_dv_frame, dv_frame(&d)));
	lft_end(t);
}

static void media_video_dv_source_packs_give_dvcpro_hd_s_sizes(dd_test* t)
{
	dv_info d;
	lf_video_header want;

	lft_begin(t);
	d = dv_default();
	d.apt = 1;
	d.signal_type = 0x14;
	d.display = 2;
	d.interlaced = false;

	/* 1080i: interlaced by its size, whatever IL says. */
	want = picture(1280, 1080, LF_CHROMA_FORMAT_YUV422, 8, "");
	(void)aspect(&want, 3, 2);
	want.interlaced = true;
	want.frame_rate = 30000.0 / 1001;
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, dv_frame(&d), want));
	d.fifty = true;
	want.width = 1440;
	(void)aspect(&want, 4, 3);
	want.frame_rate = 25;
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, dv_frame(&d), want));

	/* 720p, progressive whatever IL says. */
	d.signal_type = 0x18;
	d.interlaced = true;
	want = picture(960, 720, LF_CHROMA_FORMAT_YUV422, 8, "");
	(void)aspect(&want, 4, 3);
	want.frame_rate = 50;
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, dv_frame(&d), want));
	d.fifty = false;
	d.display = 0;
	(void)aspect(&want, 1, 1);
	want.frame_rate = 60000.0 / 1001;
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, dv_frame(&d), want));

	d.signal_type = 0x02;
	DD_EXPECT(t, refuses(lf_parse_dv_frame, dv_frame(&d)));
	lft_end(t);
}

static void media_video_dv_refuses_what_is_not_a_frame_s_first_block(dd_test* t)
{
	/* A subcode block, the second DIF sequence, the second block, and the bit after DSF set. */
	static const uint32_t damage[][2] = {{0, 0x3F}, {1, 0x17}, {2, 0x01}, {3, 0x7F}};
	dv_info d;
	dd_view_u8 frame;
	lf_video_header want;
	size_t i;

	lft_begin(t);
	d = dv_default();
	frame = dv_frame(&d);
	DD_EXPECT(t, refuses(lf_parse_dv_frame, first(frame, 4)));
	for (i = 0; i < sizeof damage / sizeof damage[0]; ++i)
	{
		DD_EXPECT(t, refuses(lf_parse_dv_frame, lft_with_byte(frame, damage[i][0], damage[i][1])));
	}

	/* Packs where no VAUX block is are not read. */
	d.signal_type = 4;
	d.display = 2;
	want = picture(720, 480, LF_CHROMA_FORMAT_YUV411, 8, "");
	want.frame_rate = 30000.0 / 1001;
	DD_EXPECT_STR(t, "", read_as(lf_parse_dv_frame, lft_with_byte(dv_frame(&d), 400, 0x9F), want));
	lft_end(t);
}

/* ---- VC-1 tests
   ---------------------------------------------------------------------------------------------------- */

static void media_video_vc_1_struct_c_names_the_simple_main_and_complex_profiles(dd_test* t)
{
	vc1_struct_c c;
	dd_view_u8 versioned;

	lft_begin(t);
	/* The picture's size is the container's. */
	c = struct_c_default();
	c.profile = 0;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vc1_sequence, struct_c(&c), picture(0, 0, LF_CHROMA_FORMAT_YUV420, 8, "Simple")));
	c.profile = 1;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vc1_sequence, struct_c(&c), picture(0, 0, LF_CHROMA_FORMAT_YUV420, 8, "Main")));
	check_cut_short(t, lf_parse_vc1_sequence, struct_c(&c));
	check_damaged(t, lf_parse_vc1_sequence, struct_c(&c));
	c.profile = 2;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vc1_sequence, struct_c(&c), picture(0, 0, LF_CHROMA_FORMAT_YUV420, 8, "Complex")));

	/* Past the Simple profile, FASTUVMC may be clear and EXTENDED_MV set. A clear RES_FASTTX has FFmpeg pass over 16
	   bits more, which need not be there, and a version byte may follow. */
	c.fast_chroma = false;
	c.extended_mv = true;
	c.fast_transform = false;
	versioned = lft_cat(2, struct_c(&c), lft_u8s(1, 1));
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vc1_sequence, versioned, picture(0, 0, LF_CHROMA_FORMAT_YUV420, 8, "Complex")));
	check_cut_short(t, lf_parse_vc1_sequence, versioned);
	lft_end(t);
}

static bool struct_c_refused(const vc1_struct_c* c)
{
	return refuses(lf_parse_vc1_sequence, struct_c(c));
}

static void media_video_vc_1_struct_c_refuses_what_ffmpeg_will_not_decode(dd_test* t)
{
	vc1_struct_c c;

	lft_begin(t);
	/* The old interlaced mode, RES_TRANSTAB, and the Simple profile without FASTUVMC or with EXTENDED_MV. */
	c = struct_c_default();
	c.y411 = true;
	DD_EXPECT(t, struct_c_refused(&c));
	c = struct_c_default();
	c.transtab = true;
	DD_EXPECT(t, struct_c_refused(&c));
	c = struct_c_default();
	c.profile = 0;
	c.fast_chroma = false;
	DD_EXPECT(t, struct_c_refused(&c));
	c = struct_c_default();
	c.profile = 0;
	c.extended_mv = true;
	DD_EXPECT(t, struct_c_refused(&c));

	/* A sprite with the feature FFmpeg lacks, or without a size. */
	c = struct_c_default();
	c.sprite = true;
	c.sprite_feature = true;
	DD_EXPECT(t, struct_c_refused(&c));
	c = struct_c_default();
	c.sprite = true;
	c.sprite_width = 0;
	DD_EXPECT(t, struct_c_refused(&c));
	c = struct_c_default();
	c.sprite = true;
	c.sprite_height = 0;
	DD_EXPECT(t, struct_c_refused(&c));

	DD_EXPECT(t, refuses(lf_parse_vc1_sequence, nothing()));
	c = struct_c_default();
	DD_EXPECT(t, refuses(lf_parse_vc1_sequence, first(struct_c(&c), 3)));
	lft_end(t);
}

static void media_video_vc_1_struct_c_with_a_sprite_gives_the_sprite_s_size(dd_test* t)
{
	vc1_struct_c c;

	lft_begin(t);
	/* As FFmpeg's WMV3 decoder reports it, odd or even. */
	c = struct_c_default();
	c.sprite = true;
	DD_EXPECT_EQ_U64(t, 8, struct_c(&c).len);
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vc1_sequence, struct_c(&c), picture(320, 240, LF_CHROMA_FORMAT_YUV420, 8, "Main")));
	check_cut_short(t, lf_parse_vc1_sequence, struct_c(&c));
	check_damaged(t, lf_parse_vc1_sequence, struct_c(&c));

	c.sprite_width = 2047;
	c.sprite_height = 1;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vc1_sequence, struct_c(&c), picture(2047, 1, LF_CHROMA_FORMAT_YUV420, 8, "Main")));
	lft_end(t);
}

static void media_video_vc_1_struct_c_may_hold_the_advanced_profile_s_sequence_header(dd_test* t)
{
	vc1_header a;
	lf_video_header want;
	dd_view_u8 header;

	lft_begin(t);
	/* FFmpeg's WMV3 decoder reads it without a start code or an entry point: the size is the container's, and the
	   display's shape is measured against the largest coded size. */
	a = vc1_default();
	a.coded_width = 1440;
	a.interlace = true;
	a.display = true;
	a.rate_nr = 3;
	a.rate_dr = 2;
	want = picture(0, 0, LF_CHROMA_FORMAT_YUV420, 8, "Advanced");
	want.interlaced = true;
	(void)aspect(&want, 4, 3);
	want.frame_rate = 30000.0 / 1001;
	header = vc1_header_bits(&a);
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, header, want));
	check_cut_short(t, lf_parse_vc1_sequence, header);
	check_damaged(t, lf_parse_vc1_sequence, header);

	/* FFmpeg decodes 4:2:0 alone, and no progressive segmented frames. */
	a.chroma = 2;
	DD_EXPECT(t, refuses(lf_parse_vc1_sequence, vc1_header_bits(&a)));
	a.chroma = 1;
	a.psf = true;
	DD_EXPECT(t, refuses(lf_parse_vc1_sequence, vc1_header_bits(&a)));
	lft_end(t);
}

static void media_video_vc_1_advanced_records_give_the_coded_size_scan_and_profile(dd_test* t)
{
	const vc1_entry none = vc1_entry_default();
	vc1_header a;
	vc1_header sd;
	vc1_entry e;
	lf_video_header want;
	dd_view_u8 record;
	lft_buf b;

	lft_begin(t);
	/* After ASF's leading byte, Matroska's zero, or none: the entry point leaves the size at the largest. */
	a = vc1_default();
	want = picture(1920, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Advanced");
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record(&a), want));
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, lft_cat(2, lft_u8s(1, 0), vc1_units(&a)), want));
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_units(&a), want));
	check_cut_short(t, lf_parse_vc1_sequence, vc1_record(&a));
	check_cut_short(t, lf_parse_vc1_sequence, vc1_units(&a));

	/* Interlaced, and coded at a size of the entry point's own. */
	a.pulldown = true;
	a.interlace = true;
	e = vc1_entry_default();
	e.coded_width = 1440;
	e.coded_height = 1080;
	e.extended_mv = true;
	want = picture(1440, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Advanced");
	want.interlaced = true;
	record = vc1_record_with(&a, &e);
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, record, want));
	check_cut_short(t, lf_parse_vc1_sequence, record);
	check_damaged(t, lf_parse_vc1_sequence, record);

	/* FFmpeg finds the first start code wherever it is, passes over units of other kinds, and reads each sequence
	   header and entry point in turn: a later one's fields replace an earlier one's, and those it lacks - here the
	   display extension's pixel shape - stand. */
	sd = vc1_default();
	sd.coded_width = 720;
	sd.coded_height = 576;
	sd.display = true;
	sd.ratio = 2;
	b = lft_builder();
	lft_put(&b, lft_str("WVC1"));
	vc1_unit(&b, 0x1F, lft_u8s(2, 0x12, 0x34));
	vc1_unit(&b, 0x0F, vc1_header_bits(&sd));
	vc1_unit(&b, 0x0E, vc1_entry_bits(&none));
	vc1_unit(&b, 0x0F, vc1_header_bits(&a));
	vc1_unit(&b, 0x0E, vc1_entry_bits(&e));
	lft_put(&b, lft_u8s(4, 0, 0, 1, 0x0A));
	(void)aspect(&want, 12, 11);
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, lft_buf_view(&b), want));
	lft_end(t);
}

static void media_video_vc_1_advanced_display_extensions_give_the_pixel_shape(dd_test* t)
{
	/* The shapes ASPECT_RATIO names, H.264's first thirteen, and one it states at 15. */
	static const uint32_t shapes[14][2] = {
		{0, 0},   {1, 1},   {12, 11}, {10, 11}, {16, 11}, {40, 33}, {24, 11},
		{20, 11}, {32, 11}, {80, 33}, {18, 11}, {15, 11}, {64, 33}, {160, 99},
	};
	static const int unstated[] = {-1, 0, 14};
	vc1_header a;
	vc1_entry e;
	lf_video_header want;
	int ratio;
	size_t i;

	lft_begin(t);
	a = vc1_default();
	a.coded_width = 720;
	a.coded_height = 480;
	a.display = true;
	want = picture(720, 480, LF_CHROMA_FORMAT_YUV420, 8, "Advanced");
	for (ratio = 1; ratio < 14; ++ratio)
	{
		a.ratio = ratio;
		(void)aspect(&want, shapes[ratio][0], shapes[ratio][1]);
		DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record(&a), want));
	}

	a.ratio = 15;
	a.ratio_width = 200;
	a.ratio_height = 100;
	(void)aspect(&want, 2, 1);
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record(&a), want));

	/* Without one, or at 0 or 14, the display's shape over the picture's: 1920x1080 shown from 1440x1080. */
	a.coded_width = 1440;
	a.coded_height = 1080;
	want = picture(1440, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Advanced");
	(void)aspect(&want, 4, 3);
	for (i = 0; i < sizeof unstated / sizeof unstated[0]; ++i)
	{
		a.ratio = unstated[i];
		DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record(&a), want));
	}

	/* The picture is measured as FFmpeg measures the container's: by the entry point's coded size. */
	e = vc1_entry_default();
	e.coded_width = 1280;
	e.coded_height = 1080;
	want.width = 1280;
	(void)aspect(&want, 3, 2);
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record_with(&a, &e), want));

	/* One larger than the largest coded size has no shape from the display's. */
	a.coded_width = 1280;
	e.coded_width = 1440;
	want.width = 1440;
	(void)aspect(&want, 0, 0);
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record_with(&a, &e), want));

	/* A shape that would leave the picture no pixel wide or high is dropped. */
	a = vc1_default();
	a.coded_width = 2;
	a.coded_height = 2;
	a.display = true;
	a.ratio = 15;
	a.ratio_width = 1;
	a.ratio_height = 256;
	want = picture(2, 2, LF_CHROMA_FORMAT_YUV420, 8, "Advanced");
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record(&a), want));
	a.ratio_width = 256;
	a.ratio_height = 1;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record(&a), want));
	a.ratio_height = 128;
	(void)aspect(&want, 2, 1);
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record(&a), want));
	lft_end(t);
}

static void media_video_vc_1_advanced_display_extensions_give_the_frame_rate_and_colour(dd_test* t)
{
	/* FRAMERATENR's rates over FRAMERATEDR's 1000 or 1001, or FRAMERATEEXP's 32nds. */
	static const struct
	{
		int nr;
		uint32_t dr;
		double rate;
	} rates[] = {
		{1, 1, 24.0},           {2, 1, 25.0}, {3, 2, 30000.0 / 1001}, {4, 1, 50.0},
		{5, 2, 60000.0 / 1001}, {6, 1, 48.0}, {7, 2, 72000.0 / 1001},
	};
	/* Codes outside FFmpeg's tables state no rate. */
	static const struct
	{
		int nr;
		uint32_t dr;
	} outside[] = {{0, 1}, {8, 1}, {255, 2}, {2, 0}, {2, 3}, {2, 15}};
	/* Colour: only the code points FFmpeg maps, BT.709, BT.470 System B and G, SMPTE 170M and 240M. */
	static const uint32_t colours[][6] = {
		{1, 1, 1, 1, 1, 1},  {5, 7, 6, 5, 7, 6}, {6, 1, 7, 6, 1, 7}, {4, 4, 4, 2, 2, 2},
		{9, 16, 9, 2, 2, 2}, {7, 6, 5, 2, 2, 2}, {0, 0, 0, 2, 2, 2}, {1, 255, 6, 1, 2, 6},
	};
	const vc1_entry none = vc1_entry_default();
	vc1_header a;
	vc1_header plain;
	lf_video_header want;
	lft_buf b;
	size_t i;

	lft_begin(t);
	/* A display as large as the picture: its pixels are square. */
	a = vc1_default();
	a.display = true;
	want = picture(1920, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Advanced");
	(void)aspect(&want, 1, 1);
	for (i = 0; i < sizeof rates / sizeof rates[0]; ++i)
	{
		a.rate_nr = rates[i].nr;
		a.rate_dr = rates[i].dr;
		want.frame_rate = rates[i].rate;
		DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record(&a), want));
	}

	a.rate_nr = -1;
	a.rate_exp = 959;
	want.frame_rate = 30;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record(&a), want));
	a.rate_exp = 0;
	want.frame_rate = 1.0 / 32;
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record(&a), want));

	a.rate_exp = -1;
	want.frame_rate = 0;
	for (i = 0; i < sizeof outside / sizeof outside[0]; ++i)
	{
		a.rate_nr = outside[i].nr;
		a.rate_dr = outside[i].dr;
		DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record(&a), want));
	}

	a.rate_nr = -1;
	a.colour = true;
	for (i = 0; i < sizeof colours / sizeof colours[0]; ++i)
	{
		a.primaries = colours[i][0];
		a.transfer = colours[i][1];
		a.matrix = colours[i][2];
		(void)colour(&want, colours[i][3], colours[i][4], colours[i][5]);
		DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, vc1_record(&a), want));
	}

	/* A later sequence header without a display extension leaves the earlier one's shape and colour. */
	plain = vc1_default();
	b = lft_builder();
	vc1_unit(&b, 0x0F, vc1_header_bits(&a));
	vc1_unit(&b, 0x0F, vc1_header_bits(&plain));
	vc1_unit(&b, 0x0E, vc1_entry_bits(&none));
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, lft_buf_view(&b), want));
	lft_end(t);
}

static void media_video_vc_1_advanced_records_with_leaky_buckets_and_emulation_prevention(dd_test* t)
{
	static const uint32_t three[] = {0, 0, 0x2A};
	uint32_t many[31];
	vc1_header a;
	vc1_header tiny;
	vc1_entry e;
	lf_video_header want;
	dd_view_u8 record;
	dd_view_u8 escaped;
	size_t i;

	lft_begin(t);
	/* Each leaky bucket of the sequence header puts a byte in the entry point before its coded size. Fullness of 0, 0
	   and 0x2A makes 00 00 01 there, which the encoder escapes. */
	a = vc1_default();
	a.buckets = 3;
	e = vc1_entry_default();
	e.fullness = three;
	e.fullness_count = 3;
	e.coded_width = 1280;
	e.coded_height = 720;
	record = vc1_record_with(&a, &e);
	DD_EXPECT(t, contains(record, lft_u8s(4, 0, 0, 3, 1)));
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vc1_sequence, record, picture(1280, 720, LF_CHROMA_FORMAT_YUV420, 8, "Advanced")));
	check_cut_short(t, lf_parse_vc1_sequence, record);
	check_damaged(t, lf_parse_vc1_sequence, record);

	/* As many buckets as HRD_NUM_LEAKY_BUCKETS counts, and none. */
	for (i = 0; i < 31; ++i)
	{
		many[i] = 0x80;
	}
	a.buckets = 31;
	e.fullness = many;
	e.fullness_count = 31;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vc1_sequence, vc1_record_with(&a, &e),
	                      picture(1280, 720, LF_CHROMA_FORMAT_YUV420, 8, "Advanced")));
	a.buckets = 0;
	e.fullness = NULL;
	e.fullness_count = 0;
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vc1_sequence, vc1_record_with(&a, &e),
	                      picture(1280, 720, LF_CHROMA_FORMAT_YUV420, 8, "Advanced")));

	/* A display of one pixel puts runs of zeros before the colour: 1x1 shown from 1440x1080 is 3:4. */
	tiny = vc1_default();
	tiny.coded_width = 1440;
	tiny.display = true;
	tiny.display_width = 1;
	tiny.display_height = 1;
	tiny.colour = true;
	tiny.primaries = 6;
	tiny.transfer = 1;
	tiny.matrix = 6;
	escaped = vc1_record(&tiny);
	DD_EXPECT(t, contains(escaped, lft_u8s(3, 0, 0, 3)));
	want = picture(1440, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Advanced");
	(void)aspect(&want, 3, 4);
	(void)colour(&want, 6, 1, 6);
	DD_EXPECT_STR(t, "", read_as(lf_parse_vc1_sequence, escaped, want));
	check_cut_short(t, lf_parse_vc1_sequence, escaped);
	lft_end(t);
}

static void media_video_vc_1_advanced_records_refused_as_ffmpeg_s_decoder_refuses_them(dd_test* t)
{
	const vc1_entry none = vc1_entry_default();
	const vc1_struct_c c = struct_c_default();
	vc1_header a;
	vc1_entry e;
	lft_buf no_entry;
	lft_buf no_sequence;
	lft_buf cut;
	lft_buf within;
	lft_buf older;
	lft_buf sized;

	lft_begin(t);
	/* Without an entry point, or without a sequence header. */
	a = vc1_default();
	no_entry = lft_builder();
	lft_put_u8(&no_entry, 0);
	vc1_unit(&no_entry, 0x0F, vc1_header_bits(&a));
	vc1_unit(&no_entry, 0x1F, lft_fill(8, 0x55));
	DD_EXPECT(t, refuses(lf_parse_vc1_sequence, lft_buf_view(&no_entry)));

	no_sequence = lft_builder();
	lft_put_u8(&no_sequence, 0);
	vc1_unit(&no_sequence, 0x0E, vc1_entry_bits(&none));
	vc1_unit(&no_sequence, 0x1F, lft_fill(16, 0x55));
	DD_EXPECT(t, refuses(lf_parse_vc1_sequence, lft_buf_view(&no_sequence)));

	/* Chroma other than 4:2:0, and progressive segmented frames. */
	a.chroma = 0;
	DD_EXPECT(t, refuses(lf_parse_vc1_sequence, vc1_record(&a)));
	a.chroma = 1;
	a.psf = true;
	DD_EXPECT(t, refuses(lf_parse_vc1_sequence, vc1_record(&a)));
	a.psf = false;

	/* An entry point cut before its coded size, or within it. */
	cut = lft_builder();
	vc1_unit(&cut, 0x0F, vc1_header_bits(&a));
	vc1_unit(&cut, 0x0E, lft_u8s(1, 0x5C));
	vc1_unit(&cut, 0x1F, lft_fill(8, 0x55));
	DD_EXPECT(t, refuses(lf_parse_vc1_sequence, lft_buf_view(&cut)));

	e = vc1_entry_default();
	e.coded_width = 1280;
	e.coded_height = 720;
	within = lft_builder();
	vc1_unit(&within, 0x0F, vc1_header_bits(&a));
	vc1_unit(&within, 0x0E, first(vc1_entry_bits(&e), 3));
	vc1_unit(&within, 0x1F, lft_fill(8, 0x55));
	DD_EXPECT(t, refuses(lf_parse_vc1_sequence, lft_buf_view(&within)));

	/* FFmpeg reads a sequence header of whichever profile it names. STRUCT_C's bits give no largest size, so the entry
	   point must state one. */
	older = lft_builder();
	lft_put_u8(&older, 0);
	vc1_unit(&older, 0x0F, struct_c(&c));
	vc1_unit(&older, 0x0E, vc1_entry_bits(&none));
	DD_EXPECT_EQ_U64(t, 16, lft_buf_view(&older).len);
	DD_EXPECT(t, refuses(lf_parse_vc1_sequence, lft_buf_view(&older)));

	sized = lft_builder();
	lft_put_u8(&sized, 0);
	vc1_unit(&sized, 0x0F, struct_c(&c));
	vc1_unit(&sized, 0x0E, vc1_entry_bits(&e));
	DD_EXPECT_STR(t, "",
	              read_as(lf_parse_vc1_sequence, lft_buf_view(&sized),
	                      picture(1280, 720, LF_CHROMA_FORMAT_YUV420, 8, "Main")));

	/* Fewer than FFmpeg's 16 bytes, opening with a sequence header's start code: not a STRUCT_C. */
	DD_EXPECT(t, refuses(lf_parse_vc1_sequence, first(vc1_units(&a), 15)));
	DD_EXPECT(t, refuses(lf_parse_vc1_sequence, lft_u8s(6, 0x40, 0, 0, 1, 0x0F, 0xDB)));
	lft_end(t);
}

static void media_video_vc_1_from_a_real_file_reads_as_ffmpeg_reads_it(dd_test* t)
{
	dd_view_u8 strf;
	lf_media_stream_draft s;

	lft_begin(t);
	/* Byzantium.avi's strf: a BITMAPINFOHEADER of 45 bytes for WMV3 at 854x480, padded to 46. FFmpeg takes the 5 after
	   the first 40 as the codec's, and reports Main, 854x480, yuv420p. */
	strf = hex("2d00000056030000e001000001001800574d563300000000000000000000000000000000000000004ff100010000");
	DD_EXPECT_EQ_U64(t, 46, strf.len);
	if (strf.len == 46)
	{
		DD_EXPECT_STR(t, "",
		              read_as(lf_parse_vc1_sequence, dd_view_u8_make(strf.p + 40, strf.len - 41),
		                      picture(0, 0, LF_CHROMA_FORMAT_YUV420, 8, "Main")));
	}

	s = bitmap_stream(t, strf);
	DD_EXPECT_STR(t, "wmv3", s.codec);
	DD_EXPECT_STR(t, "", stream_differences(&s, picture(854, 480, LF_CHROMA_FORMAT_YUV420, 8, "Main")));
	lft_end(t);
}

static void media_video_vc_1_through_a_bitmapinfoheader_wmv3_wvc1_and_wmva(dd_test* t)
{
	vc1_header a;
	vc1_struct_c c;
	lf_video_header want;
	lf_media_stream_draft s;

	lft_begin(t);
	/* WVC1 as ASF keeps it. Its display's shape, rate and colour fill what the container leaves unknown. */
	a = vc1_default();
	a.coded_width = 1440;
	a.interlace = true;
	a.display = true;
	a.rate_nr = 3;
	a.rate_dr = 2;
	a.colour = true;
	want = picture(1440, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Advanced");
	want.interlaced = true;
	(void)aspect(&want, 4, 3);
	want.frame_rate = 30000.0 / 1001;
	(void)colour(&want, 1, 1, 1);
	s = bitmap_stream(t, bitmap_info(1440, 1080, "WVC1", vc1_record(&a)));
	DD_EXPECT_STR(t, "vc1", s.codec);
	DD_EXPECT_STR(t, "", stream_differences(&s, want));

	/* WMVA, without the leading byte; the record's size replaces the container's. */
	a.display = false;
	want = picture(1440, 1080, LF_CHROMA_FORMAT_YUV420, 8, "Advanced");
	want.interlaced = true;
	s = bitmap_stream(t, bitmap_info(1440, 1088, "WMVA", vc1_units(&a)));
	DD_EXPECT_STR(t, "vc1", s.codec);
	DD_EXPECT_STR(t, "", stream_differences(&s, want));

	/* WMVP's sprites are not read: FFmpeg names no profile for WMV9 Image, and takes the container's size. */
	c = struct_c_default();
	c.sprite = true;
	s = bitmap_stream(t, bitmap_info(640, 480, "WMVP", struct_c(&c)));
	DD_EXPECT_STR(t, "wmv3image", s.codec);
	DD_EXPECT_STR(t, "", stream_differences(&s, picture(640, 480, LF_CHROMA_FORMAT_YUV420, 8, "")));

	/* A record refused leaves the container's description, as does a WMV3 without one; another codec's data is not read
	   as VC-1. */
	a.psf = true;
	s = bitmap_stream(t, bitmap_info(1440, 1080, "WVC1", vc1_record(&a)));
	DD_EXPECT_STR(t, "", stream_differences(&s, picture(1440, 1080, LF_CHROMA_FORMAT_YUV420, 8, "")));
	s = bitmap_stream(t, bitmap_info(854, 480, "WMV3", nothing()));
	DD_EXPECT_STR(t, "", stream_differences(&s, picture(854, 480, LF_CHROMA_FORMAT_YUV420, 8, "")));
	c = struct_c_default();
	s = bitmap_stream(t, bitmap_info(854, 480, "WMV2", struct_c(&c)));
	DD_EXPECT_STR(t, "wmv2", s.codec);
	DD_EXPECT_STR(t, "", stream_differences(&s, picture(854, 480, LF_CHROMA_FORMAT_YUV420, 8, "")));
	lft_end(t);
}

/* ---- Annex B tests
   ------------------------------------------------------------------------------------------------- */

static void media_video_annex_b_byte_streams_are_split_into_nal_units(dd_test* t)
{
	dd_view_u8 stream;
	visit_list units;
	size_t n;

	lft_begin(t);
	/* Bytes before the first start code, three- and four-byte start codes, zeros at the ends of units, an empty unit,
	   and 00 00 02 inside one. */
	stream = lft_cat(7, lft_u8s(2, 0xAB, 0xCD), lft_u8s(8, 0, 0, 0, 1, 0x67, 0x42, 0x00, 0x1E),
	                 lft_u8s(9, 0, 0, 1, 0x68, 0xCE, 0x3C, 0x80, 0, 0), lft_u8s(3, 0, 0, 1),
	                 lft_u8s(12, 0, 0, 1, 0x65, 0x88, 0x80, 0x00, 0x03, 0, 0, 0, 0),
	                 lft_u8s(8, 0, 0, 1, 0x41, 0x00, 0x00, 0x02, 0x55), lft_u8s(3, 0, 0, 1));

	units = visited(stream);
	DD_EXPECT_EQ_U64(t, 4, units.count);
	if (units.count == 4)
	{
		DD_EXPECT_BYTES(t, lft_u8s(4, 0x67, 0x42, 0x00, 0x1E), units.units[0]);
		DD_EXPECT_BYTES(t, lft_u8s(4, 0x68, 0xCE, 0x3C, 0x80), units.units[1]);
		DD_EXPECT_BYTES(t, lft_u8s(5, 0x65, 0x88, 0x80, 0x00, 0x03), units.units[2]);
		DD_EXPECT_BYTES(t, lft_u8s(5, 0x41, 0x00, 0x00, 0x02, 0x55), units.units[3]);
	}

	/* Stopping when the visitor says so. */
	DD_EXPECT_EQ_U64(t, 2, visited_up_to(stream, 2).count);

	DD_EXPECT_EQ_U64(t, 0, visited(nothing()).count);
	DD_EXPECT_EQ_U64(t, 0, visited(lft_zeros(1000)).count);
	DD_EXPECT_EQ_U64(t, 0, visited(lft_u8s(4, 0x67, 0x42, 0x00, 0x1E)).count);
	DD_EXPECT_EQ_U64(t, 0, visited(lft_u8s(3, 0, 0, 1)).count);
	DD_EXPECT_EQ_U64(t, 1, visited(lft_u8s(4, 0, 0, 1, 0x09)).count);

	/* Every prefix splits without reading past its end: each a copy of its own size. */
	for (n = 0; n <= stream.len; ++n)
	{
		uint8_t* copy = exact_copy(t, first(stream, n));
		const visit_list part = visited(dd_view_u8_make(copy, copy != NULL ? n : 0));
		DD_EXPECT(t, part.count <= 4);
		if (copy != NULL)
		{
			dd_free(t->alloc, copy, n);
		}
	}
	lft_end(t);
}

typedef struct sps_search
{
	lf_video_header h;
	bool found;
} sps_search;

static bool find_sps(void* ctx, dd_view_u8 nal)
{
	sps_search* search = (sps_search*)ctx;
	search->found = lf_parse_h264_sps(nal, lft_arena(), &search->h);
	return !search->found;
}

static void media_video_annex_b_units_read_as_the_parameter_sets_they_carry(dd_test* t)
{
	h264_sps s;
	sps_search search;
	lf_video_header want;
	dd_view_u8 stream;

	lft_begin(t);
	s = h264_default();
	s.vui = true;
	s.timing = true;
	s.units = 1;
	s.scale = 50;
	stream = lft_cat(4, lft_u8s(6, 0, 0, 0, 1, 0x09, 0xF0), lft_u8s(4, 0, 0, 0, 1), h264_nal(&s),
	                 lft_u8s(7, 0, 0, 1, 0x68, 0xEB, 0xE3, 0xCB));

	search.h = video_header();
	search.found = false;
	lf_for_each_annexb_nal(stream, find_sps, &search);
	DD_EXPECT(t, search.found);
	want = picture(640, 480, LF_CHROMA_FORMAT_YUV420, 8, "High");
	want.frame_rate = 25;
	DD_EXPECT_STR(t, "", header_differences(&search.h, want));
	lft_end(t);
}

/* ---- Every parser
   -------------------------------------------------------------------------------------------------- */

static void media_video_parsers_stop_within_whatever_they_are_handed(dd_test* t)
{
	static const parser parsers[] = {
		lf_parse_h264_sps,     lf_parse_avc_config, lf_parse_hevc_sps,      lf_parse_hevc_config, lf_parse_av1_sequence,
		lf_parse_av1_config,   lf_parse_vp_config,  lf_parse_vp9_frame,     lf_parse_vp8_frame,   lf_parse_mpeg4_video,
		lf_parse_mpeg12_video, lf_parse_jpeg_frame, lf_parse_theora_header, lf_parse_dv_frame,    lf_parse_vc1_sequence,
	};
	const lf_video_header before = untouched();
	dd_view_u8 inputs[5];
	dd_slice_u8 pattern;
	dd_slice_u8 codes;
	lf_video_header h;
	uint32_t seed = 7;
	bool sane = true;
	size_t i;
	size_t j;

	lft_begin(t);
	pattern = lft_dup(lft_zeros((size_t)1 << 20));
	for (i = 0; i < pattern.len; ++i)
	{
		seed = seed * 1103515245u + 12345u;
		pattern.p[i] = (uint8_t)(seed >> 16);
	}
	inputs[0] = lft_zeros((size_t)1 << 20);
	inputs[1] = lft_fill((size_t)1 << 20, 0xFF);
	inputs[2] = lft_view(pattern);
	inputs[3] = lft_u8s(1, 0x67);
	inputs[4] = lft_u8s(2, 0x42, 0x01);

	for (i = 0; i < sizeof parsers / sizeof parsers[0]; ++i)
	{
		for (j = 0; j < sizeof inputs / sizeof inputs[0]; ++j)
		{
			bool ok;
			h = untouched();
			ok = parse(parsers[i], inputs[j], &h);
			sane = sane && (ok ? h.width <= 65535 && h.height <= 65535 : same(&h, &before));
		}
	}
	DD_EXPECT(t, sane);

	/* Start codes and nothing else. */
	codes = lft_dup(lft_zeros(3 * 100000));
	for (i = 0; i + 2 < codes.len; i += 3)
	{
		codes.p[i + 2] = 1;
	}
	DD_EXPECT_EQ_U64(t, 0, visited(lft_view(codes)).count);
	h = video_header();
	DD_EXPECT(t, !parse(lf_parse_mpeg4_video, lft_view(codes), &h));
	lft_end(t);
}

static const dd_test_case media_video_cases[] = {
	{"media_video_h_264_sps_reads_a_constrained_baseline_picture_without_a_vui",
     media_video_h_264_sps_reads_a_constrained_baseline_picture_without_a_vui},
	{"media_video_h_264_sps_crops_a_main_1080p_picture_and_reads_its_vui",
     media_video_h_264_sps_crops_a_main_1080p_picture_and_reads_its_vui},
	{"media_video_h_264_sps_reads_high_10_past_its_scaling_lists_and_removes_emulation_prevention",
     media_video_h_264_sps_reads_high_10_past_its_scaling_lists_and_removes_emulation_prevention},
	{"media_video_h_264_sps_counts_crop_units_in_chroma_samples_and_field_lines",
     media_video_h_264_sps_counts_crop_units_in_chroma_samples_and_field_lines},
	{"media_video_h_264_sps_reads_4_4_4_with_the_identity_matrix_as_rgb",
     media_video_h_264_sps_reads_4_4_4_with_the_identity_matrix_as_rgb},
	{"media_video_h_264_sps_keeps_only_the_colour_code_points_h_273_assigns",
     media_video_h_264_sps_keeps_only_the_colour_code_points_h_273_assigns},
	{"media_video_h_264_profiles_are_named_as_ffmpeg_names_them",
     media_video_h_264_profiles_are_named_as_ffmpeg_names_them},
	{"media_video_h_264_sps_refuses_what_is_not_one", media_video_h_264_sps_refuses_what_is_not_one},
	{"media_video_avcc_reads_its_first_sequence_parameter_set_that_parses",
     media_video_avcc_reads_its_first_sequence_parameter_set_that_parses},
	{"media_video_avcc_records_from_real_files_read_as_ffmpeg_reads_them",
     media_video_avcc_records_from_real_files_read_as_ffmpeg_reads_them},
	{"media_video_hevc_sps_reads_a_main_picture_through_every_structure_before_its_vui",
     media_video_hevc_sps_reads_a_main_picture_through_every_structure_before_its_vui},
	{"media_video_hevc_sps_reads_main_10_without_a_vui", media_video_hevc_sps_reads_main_10_without_a_vui},
	{"media_video_hevc_conformance_windows_count_chroma_samples",
     media_video_hevc_conformance_windows_count_chroma_samples},
	{"media_video_hevc_profiles_are_named_as_ffmpeg_names_them",
     media_video_hevc_profiles_are_named_as_ffmpeg_names_them},
	{"media_video_hevc_sps_takes_an_interlaced_source_from_its_profile",
     media_video_hevc_sps_takes_an_interlaced_source_from_its_profile},
	{"media_video_hevc_sps_keeps_its_picture_when_what_follows_it_is_damaged",
     media_video_hevc_sps_keeps_its_picture_when_what_follows_it_is_damaged},
	{"media_video_hevc_sps_refuses_what_is_not_one", media_video_hevc_sps_refuses_what_is_not_one},
	{"media_video_hvcc_reads_its_base_layer_s_first_sps_else_its_own_fields",
     media_video_hvcc_reads_its_base_layer_s_first_sps_else_its_own_fields},
	{"media_video_hvcc_records_from_real_files_read_as_ffmpeg_reads_them",
     media_video_hvcc_records_from_real_files_read_as_ffmpeg_reads_them},
	{"media_video_av1_sequence_header_reads_through_its_timing_and_operating_points",
     media_video_av1_sequence_header_reads_through_its_timing_and_operating_points},
	{"media_video_av1_colour_configurations_by_profile_and_depth",
     media_video_av1_colour_configurations_by_profile_and_depth},
	{"media_video_av1_obus_are_walked_by_their_sizes", media_video_av1_obus_are_walked_by_their_sizes},
	{"media_video_av1c_reads_its_own_fields_then_a_sequence_header_among_its_obus",
     media_video_av1c_reads_its_own_fields_then_a_sequence_header_among_its_obus},
	{"media_video_av1c_from_a_real_file_reads_as_ffmpeg_reads_it",
     media_video_av1c_from_a_real_file_reads_as_ffmpeg_reads_it},
	{"media_video_vp9_key_frames_give_their_profile_depth_colour_and_size",
     media_video_vp9_key_frames_give_their_profile_depth_colour_and_size},
	{"media_video_vp9_frames_that_are_not_key_frames", media_video_vp9_frames_that_are_not_key_frames},
	{"media_video_vp9_frames_refused_for_their_marker_sync_code_or_reserved_bits",
     media_video_vp9_frames_refused_for_their_marker_sync_code_or_reserved_bits},
	{"media_video_vp8_key_frames_give_their_size", media_video_vp8_key_frames_give_their_size},
	{"media_video_vpcc_gives_the_profile_depth_sampling_range_and_colour",
     media_video_vpcc_gives_the_profile_depth_sampling_range_and_colour},
	{"media_video_mpeg_4_part_2_reads_its_visual_object_sequence_down_to_the_layer",
     media_video_mpeg_4_part_2_reads_its_visual_object_sequence_down_to_the_layer},
	{"media_video_mpeg_4_part_2_reads_a_layer_alone", media_video_mpeg_4_part_2_reads_a_layer_alone},
	{"media_video_mpeg_4_part_2_layers_with_sprites_depth_and_shapes",
     media_video_mpeg_4_part_2_layers_with_sprites_depth_and_shapes},
	{"media_video_mpeg_4_part_2_profiles_are_named_by_their_high_bits_as_ffmpeg_names_them",
     media_video_mpeg_4_part_2_profiles_are_named_by_their_high_bits_as_ffmpeg_names_them},
	{"media_video_mpeg_4_part_2_refuses_streams_it_cannot_read",
     media_video_mpeg_4_part_2_refuses_streams_it_cannot_read},
	{"media_video_mpeg_4_part_2_from_a_real_file_reads_as_ffmpeg_reads_it",
     media_video_mpeg_4_part_2_from_a_real_file_reads_as_ffmpeg_reads_it},
	{"media_video_mpeg_1_sequence_headers_give_pixel_shapes_from_their_own_table",
     media_video_mpeg_1_sequence_headers_give_pixel_shapes_from_their_own_table},
	{"media_video_mpeg_2_sequence_extensions_give_the_profile_sampling_scan_and_rate",
     media_video_mpeg_2_sequence_extensions_give_the_profile_sampling_scan_and_rate},
	{"media_video_mpeg_2_sequence_display_extensions_give_the_colour",
     media_video_mpeg_2_sequence_display_extensions_give_the_colour},
	{"media_video_mpeg_2_profiles_are_named_as_ffmpeg_names_them",
     media_video_mpeg_2_profiles_are_named_as_ffmpeg_names_them},
	{"media_video_mpeg_1_and_mpeg_2_refuse_damaged_sequence_headers",
     media_video_mpeg_1_and_mpeg_2_refuse_damaged_sequence_headers},
	{"media_video_mpeg_2_from_a_real_file_reads_as_ffmpeg_reads_it",
     media_video_mpeg_2_from_a_real_file_reads_as_ffmpeg_reads_it},
	{"media_video_jpeg_frames_give_their_size_depth_and_sampling",
     media_video_jpeg_frames_give_their_size_depth_and_sampling},
	{"media_video_jpeg_frame_headers_name_their_process", media_video_jpeg_frame_headers_name_their_process},
	{"media_video_jpeg_markers_before_the_frame_header_avi1_fields_adobe_rgb_and_video_levels",
     media_video_jpeg_markers_before_the_frame_header_avi1_fields_adobe_rgb_and_video_levels},
	{"media_video_jpeg_frames_refused_for_what_comes_before_their_frame_header",
     media_video_jpeg_frames_refused_for_what_comes_before_their_frame_header},
	{"media_video_jpeg_frames_from_real_files_read_as_ffmpeg_reads_them",
     media_video_jpeg_frames_from_real_files_read_as_ffmpeg_reads_them},
	{"media_video_theora_identification_headers_give_the_picture_within_the_frame",
     media_video_theora_identification_headers_give_the_picture_within_the_frame},
	{"media_video_theora_identification_headers_refused", media_video_theora_identification_headers_refused},
	{"media_video_dv_header_blocks_give_the_system_and_its_sampling",
     media_video_dv_header_blocks_give_the_system_and_its_sampling},
	{"media_video_dv_source_packs_give_the_format_the_display_s_shape_and_the_scan",
     media_video_dv_source_packs_give_the_format_the_display_s_shape_and_the_scan},
	{"media_video_dv_source_packs_give_dvcpro_hd_s_sizes", media_video_dv_source_packs_give_dvcpro_hd_s_sizes},
	{"media_video_dv_refuses_what_is_not_a_frame_s_first_block",
     media_video_dv_refuses_what_is_not_a_frame_s_first_block},
	{"media_video_vc_1_struct_c_names_the_simple_main_and_complex_profiles",
     media_video_vc_1_struct_c_names_the_simple_main_and_complex_profiles},
	{"media_video_vc_1_struct_c_refuses_what_ffmpeg_will_not_decode",
     media_video_vc_1_struct_c_refuses_what_ffmpeg_will_not_decode},
	{"media_video_vc_1_struct_c_with_a_sprite_gives_the_sprite_s_size",
     media_video_vc_1_struct_c_with_a_sprite_gives_the_sprite_s_size},
	{"media_video_vc_1_struct_c_may_hold_the_advanced_profile_s_sequence_header",
     media_video_vc_1_struct_c_may_hold_the_advanced_profile_s_sequence_header},
	{"media_video_vc_1_advanced_records_give_the_coded_size_scan_and_profile",
     media_video_vc_1_advanced_records_give_the_coded_size_scan_and_profile},
	{"media_video_vc_1_advanced_display_extensions_give_the_pixel_shape",
     media_video_vc_1_advanced_display_extensions_give_the_pixel_shape},
	{"media_video_vc_1_advanced_display_extensions_give_the_frame_rate_and_colour",
     media_video_vc_1_advanced_display_extensions_give_the_frame_rate_and_colour},
	{"media_video_vc_1_advanced_records_with_leaky_buckets_and_emulation_prevention",
     media_video_vc_1_advanced_records_with_leaky_buckets_and_emulation_prevention},
	{"media_video_vc_1_advanced_records_refused_as_ffmpeg_s_decoder_refuses_them",
     media_video_vc_1_advanced_records_refused_as_ffmpeg_s_decoder_refuses_them},
	{"media_video_vc_1_from_a_real_file_reads_as_ffmpeg_reads_it",
     media_video_vc_1_from_a_real_file_reads_as_ffmpeg_reads_it},
	{"media_video_vc_1_through_a_bitmapinfoheader_wmv3_wvc1_and_wmva",
     media_video_vc_1_through_a_bitmapinfoheader_wmv3_wvc1_and_wmva},
	{"media_video_annex_b_byte_streams_are_split_into_nal_units",
     media_video_annex_b_byte_streams_are_split_into_nal_units},
	{"media_video_annex_b_units_read_as_the_parameter_sets_they_carry",
     media_video_annex_b_units_read_as_the_parameter_sets_they_carry},
	{"media_video_parsers_stop_within_whatever_they_are_handed",
     media_video_parsers_stop_within_whatever_they_are_handed},
};

const dd_test_suite lf_media_video_suite = {"media_video", media_video_cases,
                                            sizeof media_video_cases / sizeof media_video_cases[0]};
