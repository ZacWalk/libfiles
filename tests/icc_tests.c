// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: ICC profiles: what a profile declares, its summary and listing packed through the caller's pack, a block
// that is no profile, and the sRGB mapping's refusals - a profile it cannot map, memory that does not hold the picture.

#include "lf_test_support.h"

#include "libfiles/icc.h"
#include "libfiles/types.h"

#include <string.h>

static const char copyright_text[] = "Copyright 2026 Example. A profile for tests.";

static void declares_rgb(dd_test* t)
{
	lft_buf icc;
	lft_buf_init(&icc, t->alloc);
	lft_icc_rgb_profile(&icc);
	if (lft_buf_ok(t, &icc))
	{
		DD_EXPECT(t, lf_icc_declares_rgb(lft_buf_view(&icc)));
		DD_EXPECT(t, !lf_icc_declares_rgb(dd_view_u8_make(icc.p, 18)));
		icc.p[16] = 'G';
		icc.p[17] = 'R';
		icc.p[18] = 'A';
		icc.p[19] = 'Y';
		DD_EXPECT(t, !lf_icc_declares_rgb(lft_buf_view(&icc)));
	}
	lft_buf_free(&icc);
}

static void summary(dd_test* t)
{
	lft_buf icc;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_icc_summary* s = NULL;

	lft_buf_init(&icc, t->alloc);
	lft_icc_rgb_profile_with_copyright(&icc, copyright_text);
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &icc) && DD_EXPECT_OK(t, lf_summarize_icc(lft_buf_view(&icc), &scratch, &pack, &s, NULL)))
	{
		DD_EXPECT_STR(t, copyright_text, lft_block_text(&s->block, s->copyright));
		DD_EXPECT(t, lft_block_text(&s->block, s->colour_space).len != 0);
		DD_EXPECT_EQ_U64(t, 0, lft_block_text(&s->block, s->name).len);
		dd_block_free(&s->block, t->alloc);
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	lft_buf_free(&icc);
}

static void not_a_profile(dd_test* t)
{
	lft_buf icc;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_icc_summary* s = NULL;
	const lf_structure_listing* l = NULL;
	dd_error error;

	lft_buf_init(&icc, t->alloc);
	lft_icc_rgb_profile(&icc);
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &icc))
	{
		memcpy(icc.p + 36, "nope", 4);
		DD_EXPECT_STATUS(t, DD_MALFORMED, lf_summarize_icc(lft_buf_view(&icc), &scratch, &pack, &s, &error));
		DD_EXPECT_STATUS(t, DD_MALFORMED, error.status);
		DD_EXPECT(t, s == NULL);
		DD_EXPECT_STATUS(t, DD_MALFORMED, lf_list_icc(dd_view_u8_make(icc.p, 64), &scratch, &pack, &l, NULL));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_summarize_icc(lft_buf_view(&icc), NULL, &pack, &s, NULL));
	}
	dd_arena_free(&scratch);
	lft_buf_free(&icc);
}

static void listing(dd_test* t)
{
	lft_buf icc;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_structure_listing* l = NULL;

	lft_buf_init(&icc, t->alloc);
	lft_icc_rgb_profile_with_copyright(&icc, copyright_text);
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &icc) && DD_EXPECT_OK(t, lf_list_icc(lft_buf_view(&icc), &scratch, &pack, &l, NULL)))
	{
		const lf_structure_row_list rows = lf_structure_listing_rows(l);
		size_t i;
		bool cprt = false;
		DD_EXPECT(t, rows.len > 3);
		for (i = 0; i < rows.len; ++i)
		{
			const dd_string value = lft_block_text(&l->block, rows.p[i].value);
			const dd_string key = lft_block_text(&l->block, rows.p[i].key);
			if (dd_string_eq(value, dd_string_cstr(copyright_text)) || dd_string_eq(key, dd_string_cstr("cprt")))
			{
				cprt = true;
			}
		}
		DD_EXPECT(t, cprt);
		dd_block_free(&l->block, t->alloc);
	}
	dd_arena_free(&scratch);
	lft_buf_free(&icc);
}

static dd_status summarize_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const lft_buf* icc = (const lft_buf*)ctx;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(alloc);
	const lf_icc_summary* s = NULL;
	dd_status status;

	(void)t;
	dd_arena_init_growable(&scratch, alloc, 512);
	status = lf_summarize_icc(lft_buf_view(icc), &scratch, &pack, &s, NULL);
	dd_arena_free(&scratch);
	if (status == DD_OK)
	{
		dd_block_free(&s->block, alloc);
	}
	return status;
}

static void summary_refuse_each(dd_test* t)
{
	lft_buf icc;

	lft_buf_init(&icc, t->alloc);
	lft_icc_rgb_profile_with_copyright(&icc, copyright_text);
	if (lft_buf_ok(t, &icc))
	{
		dd_test_refuse_each(t, summarize_with, &icc);
	}
	lft_buf_free(&icc);
}

static void mapping_refusals(dd_test* t)
{
	lft_buf icc;
	dd_arena scratch;
	lf_srgb_mapping mapping = LF_SRGB_MAPPING_MAPPED;
	uint8_t pixels[4 * 4 * 2];
	uint8_t target[4 * 4 * 2];
	dd_image_view view;
	dd_image_slice out;

	memset(pixels, 0x80, sizeof pixels);
	memset(&view, 0, sizeof view);
	view.pixels = pixels;
	view.stride = 16;
	view.width = 4;
	view.height = 2;
	view.format = DD_PIXEL_BGRA8;
	memset(&out, 0, sizeof out);
	out.pixels = target;
	out.stride = 16;
	out.width = 4;
	out.height = 2;
	out.format = DD_PIXEL_BGRA8;

	lft_buf_init(&icc, t->alloc);
	lft_icc_rgb_profile(&icc);
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &icc))
	{
		/* No colorants and no curves: nothing libfiles maps. */
		DD_EXPECT_OK(t, lf_icc_srgb_mapping(lft_buf_view(&icc), &scratch, &mapping));
		DD_EXPECT_EQ_U64(t, LF_SRGB_MAPPING_UNMAPPED, mapping);
		DD_EXPECT(t, !lf_icc_maps_to_srgb(lft_buf_view(&icc), &scratch));
		DD_EXPECT_STATUS(t, DD_UNSUPPORTED, lf_map_icc_to_srgb(&view, lft_buf_view(&icc), &scratch, out, NULL));

		/* Memory of another format, or too narrow, does not hold the picture. */
		out.format = DD_PIXEL_RGBA16;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_map_icc_to_srgb(&view, lft_buf_view(&icc), &scratch, out, NULL));
		out.format = DD_PIXEL_BGRA8;
		out.stride = 8;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_map_icc_to_srgb(&view, lft_buf_view(&icc), &scratch, out, NULL));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_icc_srgb_mapping(lft_buf_view(&icc), NULL, &mapping));
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	lft_buf_free(&icc);
}

/* ---- The listing over the corpus, and mapping a profile's colours to sRGB ---------------------------------------- */

/* The corpus' profiles, by their place in lft_icc_profiles. */
enum
{
	ICC_SRGB,
	ICC_DISPLAY_P3,
	ICC_ADOBE_RGB,
	ICC_REC2020,
	ICC_PROPHOTO,
	ICC_UNRECOGNISED,
	ICC_GREYSCALE,
	ICC_PRESS,
	ICC_ODD_TEXT,
	ICC_LYING_DIRECTORY,
	ICC_OVERLAPPING_REGIONS,
	ICC_OVERCOUNTED_DIRECTORY,
	ICC_SHORT_BLOCK,
	ICC_SMALL_SIZE,
	ICC_LARGE_SIZE,
	ICC_UNSIGNED_HEADER,
	ICC_HEADER_ONLY,
	ICC_TOO_MANY_TAGS,
	ICC_A_THOUSAND_TAGS,
	ICC_NO_TAGS,
	ICC_CORPUS_SIZE
};

/* One profile of the corpus, made in the test's arena; empty, with the test failed, past its end. */
static dd_view_u8 corpus(dd_test* t, const lft_views* all, size_t which)
{
	if (!DD_EXPECT(t, which < all->len))
	{
		return dd_view_u8_make(NULL, 0);
	}
	return all->p[which];
}

/* A listing's rows: none where the library lists nothing, as for a block that is not a profile. */
typedef struct icc_rows
{
	const dd_block* block;
	lf_structure_row_list rows;
} icc_rows;

static const dd_block no_block = {0};

static icc_rows list_icc(dd_view_u8 profile)
{
	dd_pack pack = lft_pack();
	const lf_structure_listing* out = NULL;
	icc_rows r;
	r.block = &no_block;
	r.rows.p = NULL;
	r.rows.len = 0;
	if (lf_list_icc(profile, lft_scratch(), &pack, &out, NULL) == DD_OK && out != NULL)
	{
		r.block = &out->block;
		r.rows = lf_structure_listing_rows(out);
	}
	return r;
}

static dd_status listing_status(dd_view_u8 profile)
{
	dd_pack pack = lft_pack();
	const lf_structure_listing* out = NULL;
	return lf_list_icc(profile, lft_scratch(), &pack, &out, NULL);
}

static dd_string row_text(const icc_rows* r, dd_ref ref)
{
	return lft_block_text(r->block, ref);
}

static bool row_has_bytes(const lf_structure_row* row)
{
	return row->detail.kind == (uint32_t)LF_STRUCTURE_DETAIL_KIND_BYTES;
}

/* The rows from the container with the given id to the next container. */
static icc_rows section(const icc_rows* r, const char* id)
{
	icc_rows out;
	size_t i;
	size_t start = r->rows.len;
	size_t end;

	for (i = 0; i < r->rows.len; ++i)
	{
		if (r->rows.p[i].container != 0 && dd_string_eq(row_text(r, r->rows.p[i].id), dd_string_cstr(id)))
		{
			start = i + 1;
			break;
		}
	}
	for (end = start; end < r->rows.len && r->rows.p[end].container == 0; ++end)
	{
	}
	out.block = r->block;
	out.rows.p = start < r->rows.len ? r->rows.p + start : NULL;
	out.rows.len = end - start;
	return out;
}

/* The value of the row with the key, or "(absent)". */
static dd_string value_of(const icc_rows* r, const char* key)
{
	size_t i;
	for (i = 0; i < r->rows.len; ++i)
	{
		if (dd_string_eq(row_text(r, r->rows.p[i].key), dd_string_cstr(key)))
		{
			return row_text(r, r->rows.p[i].value);
		}
	}
	return dd_string_cstr("(absent)");
}

static dd_string section_value(const icc_rows* r, const char* id, const char* key)
{
	const icc_rows s = section(r, id);
	return value_of(&s, key);
}

static const lf_structure_row* find_id(const icc_rows* r, const char* id)
{
	size_t i;
	for (i = 0; i < r->rows.len; ++i)
	{
		if (dd_string_eq(row_text(r, r->rows.p[i].id), dd_string_cstr(id)))
		{
			return &r->rows.p[i];
		}
	}
	return NULL;
}

static uint64_t count_ids(const icc_rows* r, const char* prefix)
{
	const size_t n = strlen(prefix);
	uint64_t count = 0;
	size_t i;
	for (i = 0; i < r->rows.len; ++i)
	{
		const dd_string id = row_text(r, r->rows.p[i].id);
		count += id.len >= n && (n == 0 || memcmp(id.p, prefix, n) == 0) ? 1u : 0u;
	}
	return count;
}

/* The summary the library gives a profile; null where it gives none. */
static const lf_icc_summary* summarize_icc(dd_view_u8 profile)
{
	dd_pack pack = lft_pack();
	const lf_icc_summary* out = NULL;
	return lf_summarize_icc(profile, lft_scratch(), &pack, &out, NULL) == DD_OK ? out : NULL;
}

/* A profile of one tag, the header lft_icc_header_default's. */
static dd_view_u8 one_tag_profile(uint32_t signature, dd_view_u8 payload)
{
	const lft_icc_header h = lft_icc_header_default();
	lft_icc_tag tag;
	tag.signature = signature;
	tag.payload = payload;
	tag.shares = -1;
	return lft_icc_profile(&h, &tag, 1);
}

/* An mluc tag of one text given as ASCII, each character a UTF-16 unit. */
static dd_view_u8 mluc_of(const char* const* texts, size_t count)
{
	uint16_t units[2][512];
	const uint16_t* pointers[2];
	size_t lengths[2];
	size_t i;
	size_t k;

	for (i = 0; i < count && i < 2; ++i)
	{
		lengths[i] = strlen(texts[i]) < 512 ? strlen(texts[i]) : 512;
		for (k = 0; k < lengths[i]; ++k)
		{
			units[i][k] = (uint16_t)(uint8_t)texts[i][k];
		}
		pointers[i] = units[i];
	}
	return lft_icc_mluc(pointers, lengths, count < 2 ? count : 2, 12);
}

static void icc_rgb_declaration_is_bounded_and_distinct_from_whole_profile_validation(dd_test* t)
{
	lft_views all;
	dd_view_u8 srgb;
	size_t length;

	lft_begin(t);
	all = lft_icc_profiles();
	srgb = corpus(t, &all, ICC_SRGB);
	DD_EXPECT(t, lf_icc_declares_rgb(srgb));
	DD_EXPECT(t, !lf_icc_declares_rgb(corpus(t, &all, ICC_PRESS)));
	DD_EXPECT(t, !lf_icc_declares_rgb(corpus(t, &all, ICC_GREYSCALE)));
	for (length = 0; length < 20; ++length)
	{
		DD_EXPECT(t, !lf_icc_declares_rgb(lft_cut(srgb, length)));
	}
	DD_EXPECT(t, lf_icc_declares_rgb(lft_cut(srgb, 20)));
	lft_end(t);
}

static void icc_summary_names_a_profile_its_space_and_primaries_tone_response_white_point_and_intent(dd_test* t)
{
	lft_views all;
	icc_rows rows;
	icc_rows summary;
	size_t i;

	lft_begin(t);
	all = lft_icc_profiles();
	rows = list_icc(corpus(t, &all, ICC_SRGB));
	if (DD_EXPECT(t, rows.rows.len != 0))
	{
		DD_EXPECT_STR(t, "Summary", row_text(&rows, rows.rows.p[0].key));
		DD_EXPECT(t, rows.rows.p[0].container != 0);
		DD_EXPECT_STR(t, "icc.summary", row_text(&rows, rows.rows.p[0].id));
	}

	summary = section(&rows, "icc.summary");
	DD_EXPECT_STR(t, "sRGB IEC61966-2.1", value_of(&summary, "Profile"));
	DD_EXPECT_STR(t, "IEC 61966-2.1 Default RGB colour space - sRGB", value_of(&summary, "Device model"));
	DD_EXPECT_STR(t, "IEC http://www.iec.ch", value_of(&summary, "Device manufacturer"));
	DD_EXPECT_STR(t, "Copyright (c) 1998 Hewlett-Packard Company", value_of(&summary, "Copyright"));
	DD_EXPECT_STR(t, "RGB (RGB )", value_of(&summary, "Colour space"));
	DD_EXPECT_STR(t, "approximately sRGB", value_of(&summary, "Primaries"));
	DD_EXPECT_STR(t, "curve, 1024 points", value_of(&summary, "Tone response"));
	DD_EXPECT_STR(t, "D50 (x 0.3457, y 0.3585)", value_of(&summary, "White point"));
	DD_EXPECT_STR(t, "Perceptual", value_of(&summary, "Rendering intent"));
	for (i = 0; i < summary.rows.len; ++i)
	{
		DD_EXPECT_EQ_I64(t, 1, summary.rows.p[i].depth);
	}
	lft_end(t);
}

/* The listing's summary value for the key, empty where the listing leaves it out. */
static dd_string listed_or_empty(const icc_rows* listed, const char* key)
{
	const dd_string v = value_of(listed, key);
	return dd_string_eq(v, dd_string_cstr("(absent)")) ? dd_string_make(NULL, 0) : v;
}

static void icc_summary_reads_as_the_listing_s_summary_field_by_field(dd_test* t)
{
	static const size_t which[] = {ICC_SRGB, ICC_DISPLAY_P3, ICC_ADOBE_RGB, ICC_GREYSCALE, ICC_PRESS, ICC_ODD_TEXT};
	lft_views all;
	const lf_icc_summary* srgb_summary;
	size_t i;

	lft_begin(t);
	all = lft_icc_profiles();
	for (i = 0; i < sizeof which / sizeof which[0]; ++i)
	{
		const dd_view_u8 profile = corpus(t, &all, which[i]);
		const lf_icc_summary* s = summarize_icc(profile);
		const icc_rows rows = list_icc(profile);
		const icc_rows listed = section(&rows, "icc.summary");
		const dd_block* b;

		if (!DD_EXPECT(t, s != NULL))
		{
			continue;
		}
		b = &s->block;
		/* The listing leaves out what the summary leaves empty. */
		DD_EXPECT_BYTES(t, dd_string_bytes(listed_or_empty(&listed, "Profile")),
		                dd_string_bytes(lft_block_text(b, s->name)));
		DD_EXPECT_BYTES(t, dd_string_bytes(listed_or_empty(&listed, "Device model")),
		                dd_string_bytes(lft_block_text(b, s->device_model)));
		DD_EXPECT_BYTES(t, dd_string_bytes(listed_or_empty(&listed, "Device manufacturer")),
		                dd_string_bytes(lft_block_text(b, s->device_manufacturer)));
		DD_EXPECT_BYTES(t, dd_string_bytes(listed_or_empty(&listed, "Copyright")),
		                dd_string_bytes(lft_block_text(b, s->copyright)));
		DD_EXPECT_BYTES(t, dd_string_bytes(listed_or_empty(&listed, "Colour space")),
		                dd_string_bytes(lft_block_text(b, s->colour_space)));
		DD_EXPECT_BYTES(t, dd_string_bytes(listed_or_empty(&listed, "Primaries")),
		                dd_string_bytes(lft_block_text(b, s->primaries)));
		DD_EXPECT_BYTES(t, dd_string_bytes(listed_or_empty(&listed, "Tone response")),
		                dd_string_bytes(lft_block_text(b, s->tone_response)));
		DD_EXPECT_BYTES(t, dd_string_bytes(listed_or_empty(&listed, "White point")),
		                dd_string_bytes(lft_block_text(b, s->white_point)));
		DD_EXPECT_BYTES(t, dd_string_bytes(listed_or_empty(&listed, "Rendering intent")),
		                dd_string_bytes(lft_block_text(b, s->rendering_intent)));
	}

	srgb_summary = summarize_icc(corpus(t, &all, ICC_SRGB));
	DD_EXPECT(t, srgb_summary != NULL);
	if (srgb_summary != NULL)
	{
		DD_EXPECT_STR(t, "sRGB IEC61966-2.1", lft_block_text(&srgb_summary->block, srgb_summary->name));
		DD_EXPECT_STR(t, "approximately sRGB", lft_block_text(&srgb_summary->block, srgb_summary->primaries));
	}
	DD_EXPECT(t, summarize_icc(dd_view_u8_make(NULL, 0)) == NULL);
	DD_EXPECT(t, summarize_icc(corpus(t, &all, ICC_SHORT_BLOCK)) == NULL);
	DD_EXPECT(t, summarize_icc(corpus(t, &all, ICC_UNSIGNED_HEADER)) == NULL);
	lft_end(t);
}

static void icc_header_is_listed_whole_each_signature_with_its_meaning(dd_test* t)
{
	lft_views all;
	icc_rows srgb;
	icc_rows header;
	icc_rows rows;
	icc_rows odd;
	icc_rows greyscale;
	icc_rows press;

	lft_begin(t);
	all = lft_icc_profiles();
	srgb = list_icc(corpus(t, &all, ICC_SRGB));
	header = section(&srgb, "icc.header");
	DD_EXPECT_STR(t, "2688 bytes", value_of(&header, "Profile size"));
	DD_EXPECT_STR(t, "lcms", value_of(&header, "Preferred CMM"));
	DD_EXPECT_STR(t, "2.1.0", value_of(&header, "Version"));
	DD_EXPECT_STR(t, "Display device (mntr)", value_of(&header, "Class"));
	DD_EXPECT_STR(t, "RGB (RGB )", value_of(&header, "Data colour space"));
	DD_EXPECT_STR(t, "CIEXYZ (XYZ )", value_of(&header, "Connection space"));
	DD_EXPECT_STR(t, "2026-10-31 12:30:15", value_of(&header, "Created"));
	DD_EXPECT_STR(t, "acsp", value_of(&header, "File signature"));
	DD_EXPECT_STR(t, "Microsoft (MSFT)", value_of(&header, "Primary platform"));
	DD_EXPECT_STR(t, "0x00000000", value_of(&header, "Profile flags"));
	DD_EXPECT_STR(t, "IEC ", value_of(&header, "Device manufacturer"));
	DD_EXPECT_STR(t, "sRGB", value_of(&header, "Device model"));
	DD_EXPECT_STR(t, "0x0000000000000000", value_of(&header, "Device attributes"));
	DD_EXPECT_STR(t, "Perceptual (0)", value_of(&header, "Rendering intent"));
	DD_EXPECT_STR(t, "0.9642, 1.0000, 0.8249", value_of(&header, "PCS illuminant"));
	DD_EXPECT_STR(t, "HP  ", value_of(&header, "Creator"));

	/* Signatures nothing names are shown as their code, or as "(none)" when they are zero. */
	rows = list_icc(corpus(t, &all, ICC_UNRECOGNISED));
	odd = section(&rows, "icc.header");
	DD_EXPECT_STR(t, "(none)", value_of(&odd, "Preferred CMM"));
	DD_EXPECT_STR(t, "Colour space conversion (spac)", value_of(&odd, "Class"));
	DD_EXPECT_STR(t, "YCbCr (YCbr)", value_of(&odd, "Data colour space"));
	DD_EXPECT_STR(t, "CIELAB (Lab )", value_of(&odd, "Connection space"));
	DD_EXPECT_STR(t, "(absent)", value_of(&odd, "Created"));
	DD_EXPECT_STR(t, "ZZZZ", value_of(&odd, "Primary platform"));
	DD_EXPECT_STR(t, "0x80000001", value_of(&odd, "Profile flags"));
	DD_EXPECT_STR(t, "0xfedcba9876543210", value_of(&odd, "Device attributes"));
	DD_EXPECT_STR(t, "7", value_of(&odd, "Rendering intent"));
	DD_EXPECT_STR(t, "(none)", value_of(&odd, "Creator"));
	DD_EXPECT_STR(t, "7", section_value(&rows, "icc.summary", "Rendering intent"));
	greyscale = list_icc(corpus(t, &all, ICC_GREYSCALE));
	DD_EXPECT_STR(t, "Not identified", section_value(&greyscale, "icc.header", "Primary platform"));
	press = list_icc(corpus(t, &all, ICC_PRESS));
	DD_EXPECT_STR(t, "2001-01-01 00:00:00", section_value(&press, "icc.header", "Created"));
	lft_end(t);
}

static void icc_summary_names_the_colorant_sets_tone_curves_and_white_points_people_recognise(dd_test* t)
{
	typedef struct expected
	{
		size_t profile;
		const char* primaries;
		const char* curve;
		const char* white;
		const char* intent;
	} expected;
	static const expected cases[] = {
		{ICC_SRGB, "approximately sRGB", "curve, 1024 points", "D50 (x 0.3457, y 0.3585)", "Perceptual"},
		{ICC_DISPLAY_P3, "approximately Display P3", "sRGB style curve", "D50 (x 0.3457, y 0.3585)", "Perceptual"},
		{ICC_ADOBE_RGB, "approximately Adobe RGB (1998)", "gamma 2.20", "D65 (x 0.3127, y 0.3290)", "Perceptual"},
		{ICC_REC2020, "approximately Rec. 2020", "gamma 2.40", "D55 (x 0.3324, y 0.3474)", "Relative colorimetric"},
		{ICC_PROPHOTO, "approximately ProPhoto RGB", "linear", "D93 (x 0.2831, y 0.2971)", "Saturation"},
		{ICC_UNRECOGNISED, "custom", "parametric, type 4", "x 0.3878, y 0.4082", "7"},
		{ICC_GREYSCALE, "(absent)", "(absent)", "0.0000, 0.0000, 0.0000", "Perceptual"},
		{ICC_PRESS, "(absent)", "(absent)", "D50 (x 0.3457, y 0.3585)", "Absolute colorimetric"},
	};
	lft_views all;
	icc_rows greyscale;
	icc_rows press;
	size_t i;

	lft_begin(t);
	all = lft_icc_profiles();
	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		const icc_rows rows = list_icc(corpus(t, &all, cases[i].profile));
		const icc_rows summary = section(&rows, "icc.summary");
		DD_EXPECT_STR(t, cases[i].primaries, value_of(&summary, "Primaries"));
		DD_EXPECT_STR(t, cases[i].curve, value_of(&summary, "Tone response"));
		DD_EXPECT_STR(t, cases[i].white, value_of(&summary, "White point"));
		DD_EXPECT_STR(t, cases[i].intent, value_of(&summary, "Rendering intent"));
	}

	greyscale = list_icc(corpus(t, &all, ICC_GREYSCALE));
	DD_EXPECT_STR(t, "Greyscale (GRAY)", section_value(&greyscale, "icc.summary", "Colour space"));
	press = list_icc(corpus(t, &all, ICC_PRESS));
	DD_EXPECT_STR(t, "CMYK (CMYK)", section_value(&press, "icc.summary", "Colour space"));
	lft_end(t);
}

static void icc_lists_every_tag_by_signature_with_its_type_size_and_leading_bytes(dd_test* t)
{
	lft_views all;
	icc_rows rows;
	icc_rows tags;
	icc_rows big;
	const lf_structure_row* title;
	const lf_structure_row* desc;
	const lf_structure_row* tech;
	const lf_structure_row* large;

	lft_begin(t);
	all = lft_icc_profiles();
	rows = list_icc(corpus(t, &all, ICC_SRGB));
	title = find_id(&rows, "icc.tags");
	if (DD_EXPECT(t, title != NULL && title->container != 0))
	{
		DD_EXPECT_STR(t, "Tags (14)", row_text(&rows, title->key));
		DD_EXPECT_STR(t, "14 declared", row_text(&rows, title->value));
	}

	tags = section(&rows, "icc.tags");
	if (DD_EXPECT_EQ_U64(t, 14, tags.rows.len))
	{
		DD_EXPECT_STR(t, "bTRC", row_text(&tags, tags.rows.p[0].key));
		DD_EXPECT_STR(t, "wtpt", row_text(&tags, tags.rows.p[13].key));
	}

	desc = find_id(&rows, "icc.tag.desc");
	if (DD_EXPECT(t, desc != NULL))
	{
		const dd_view_u8 payload = dd_block_bytes(rows.block, desc->detail.bytes);
		DD_EXPECT_STR(t, "desc", row_text(&rows, desc->key));
		DD_EXPECT_STR(t, "sRGB IEC61966-2.1", row_text(&rows, desc->value));
		DD_EXPECT_STR(t, "desc, 30 bytes", row_text(&rows, desc->shape));
		DD_EXPECT_EQ_I64(t, 1, desc->depth);
		if (DD_EXPECT(t, row_has_bytes(desc) && payload.len == 26))
		{
			DD_EXPECT_EQ_U64(t, 's', payload.p[8]);
		}
	}

	DD_EXPECT_STR(t, "76.0365, 80.0000, 87.1246", value_of(&tags, "lumi"));
	DD_EXPECT_STR(t, "0.4360, 0.2225, 0.0139", value_of(&tags, "rXYZ"));
	DD_EXPECT_STR(t, "binary, 12 bytes", value_of(&tags, "tech"));
	tech = find_id(&rows, "icc.tag.tech");
	if (tech != NULL)
	{
		DD_EXPECT_STR(t, "sig , 12 bytes", row_text(&rows, tech->shape));
	}

	/* An inspector is shown a tag's first 4,096 bytes, whatever its size. */
	big = list_icc(one_tag_profile(0x6269676Eu, lft_icc_opaque(0x62696E79u, 5000, 4)));
	large = find_id(&big, "icc.tag.bign");
	if (DD_EXPECT(t, large != NULL))
	{
		DD_EXPECT_STR(t, "binary, 5008 bytes", row_text(&big, large->value));
		DD_EXPECT(t, row_has_bytes(large) && dd_block_bytes(big.block, large->detail.bytes).len == 4096);
	}
	lft_end(t);
}

static void icc_decodes_text_tags_exactly_whatever_their_length(dd_test* t)
{
	char long_profile[513];
	char long_copyright[513];
	lft_icc_header h;
	lft_icc_tag tags[2];
	icc_rows rows;
	icc_rows summary;
	icc_rows listed;

	lft_begin(t);
	memset(long_profile, 'P', 512);
	long_profile[512] = 0;
	memset(long_copyright, 'C', 512);
	long_copyright[512] = 0;
	h = lft_icc_header_default();
	tags[0].signature = 0x64657363u;
	tags[0].payload = lft_icc_desc(long_profile, 512, 0xFFFFFFFFu);
	tags[0].shares = -1;
	tags[1].signature = 0x63707274u;
	tags[1].payload = lft_icc_text(long_copyright, 512, true);
	tags[1].shares = -1;
	rows = list_icc(lft_icc_profile(&h, tags, 2));

	summary = section(&rows, "icc.summary");
	DD_EXPECT_STR(t, long_profile, value_of(&summary, "Profile"));
	DD_EXPECT_STR(t, long_copyright, value_of(&summary, "Copyright"));
	listed = section(&rows, "icc.tags");
	DD_EXPECT_STR(t, long_profile, value_of(&listed, "desc"));
	DD_EXPECT_STR(t, long_copyright, value_of(&listed, "cprt"));
	lft_end(t);
}

static void icc_text_tags_read_to_their_first_nul_and_a_tag_without_text_lists_by_its_size(dd_test* t)
{
	lft_views all;
	icc_rows rows;
	icc_rows summary;
	icc_rows tags;

	lft_begin(t);
	all = lft_icc_profiles();
	rows = list_icc(corpus(t, &all, ICC_ODD_TEXT));
	summary = section(&rows, "icc.summary");
	DD_EXPECT_STR(t, "(absent)", value_of(&summary, "Profile"));
	DD_EXPECT_STR(t, "(absent)", value_of(&summary, "Copyright"));
	DD_EXPECT_STR(t, "(absent)", value_of(&summary, "Device manufacturer"));
	DD_EXPECT_STR(t, "Model", value_of(&summary, "Device model"));

	tags = section(&rows, "icc.tags");
	DD_EXPECT_STR(t, "binary, 17 bytes", value_of(&tags, "desc")); /* a count of nothing */
	DD_EXPECT_STR(t, "binary, 22 bytes", value_of(&tags, "cprt")); /* a count beyond the tag */
	DD_EXPECT_STR(t, "binary, 21 bytes", value_of(&tags, "dmnd")); /* a NUL first */
	DD_EXPECT_STR(t, "Model", value_of(&tags, "dmdd"));            /* no NUL at all */
	DD_EXPECT_STR(t, "binary, 12 bytes", value_of(&tags, "tst1")); /* nothing but NULs */
	DD_EXPECT_STR(t, "Inner", value_of(&tags, "tst7"));            /* a NUL inside */
	DD_EXPECT_STR(t, "binary, 8 bytes", value_of(&tags, "tst<"));  /* a desc too short for its count */
	DD_EXPECT_STR(t, "binary, 8 bytes", value_of(&tags, "tst="));  /* an mluc too short for its records */
	lft_end(t);
}

static void icc_decodes_utf_16_text_by_each_record_s_offset(dd_test* t)
{
	static const char* const ab[] = {"AB"};
	static const char* const two[] = {"First", "Second"};
	static const char* const odd_text[] = {"Odd"};
	static const char* const bad_text[] = {"Bad"};
	char long_l[301];
	const char* long_text[1];
	lft_views all;
	icc_rows rows;
	icc_rows long_rows;
	icc_rows two_rows;
	icc_rows odd_rows;
	icc_rows beyond_rows;
	icc_rows corpus_rows;
	icc_rows tags;
	dd_slice_u8 odd;
	dd_slice_u8 beyond;

	lft_begin(t);
	rows = list_icc(one_tag_profile(0x64657363u, mluc_of(ab, 1)));
	DD_EXPECT_STR(t, "AB", section_value(&rows, "icc.summary", "Profile"));
	DD_EXPECT_STR(t, "AB", section_value(&rows, "icc.tags", "desc"));

	memset(long_l, 'L', 300);
	long_l[300] = 0;
	long_text[0] = long_l;
	long_rows = list_icc(one_tag_profile(0x64657363u, mluc_of(long_text, 1)));
	DD_EXPECT_STR(t, long_l, section_value(&long_rows, "icc.summary", "Profile"));
	two_rows = list_icc(one_tag_profile(0x64657363u, mluc_of(two, 2)));
	DD_EXPECT_STR(t, "First", section_value(&two_rows, "icc.summary", "Profile"));

	odd = lft_dup(mluc_of(odd_text, 1));
	lft_poke_be32(odd, 20, 5);
	odd_rows = list_icc(one_tag_profile(0x64657363u, lft_view(odd)));
	DD_EXPECT_STR(t, "binary, 34 bytes", section_value(&odd_rows, "icc.tags", "desc"));

	beyond = lft_dup(mluc_of(bad_text, 1));
	lft_poke_be32(beyond, 24, 0xFFFFFFFFu);
	beyond_rows = list_icc(one_tag_profile(0x64657363u, lft_view(beyond)));
	DD_EXPECT_STR(t, "binary, 34 bytes", section_value(&beyond_rows, "icc.tags", "desc"));

	all = lft_icc_profiles();
	corpus_rows = list_icc(corpus(t, &all, ICC_ODD_TEXT));
	tags = section(&corpus_rows, "icc.tags");
	DD_EXPECT_STR(t,
	              "A\xEF\xBF\xBD"
	              "B",
	              value_of(&tags, "tst2"));                              /* a lead surrogate alone */
	DD_EXPECT_STR(t, "\xEF\xBF\xBDx", value_of(&tags, "tst3"));          /* a trail surrogate alone */
	DD_EXPECT_STR(t, "\xF0\x9F\x98\x80 smile", value_of(&tags, "tst4")); /* a pair */
	DD_EXPECT_STR(t, "Wide", value_of(&tags, "tst5"));                   /* records larger than the minimum */
	DD_EXPECT_STR(t, "binary, 24 bytes", value_of(&tags, "tst6"));       /* records smaller than it */
	DD_EXPECT_STR(t, "Later", value_of(&tags, "tst9"));            /* the first record's offset inside its header */
	DD_EXPECT_STR(t, "binary, 36 bytes", value_of(&tags, "tst;")); /* more records than the tag holds */
	lft_end(t);
}

/* A profile of tag_count entries over payload_bytes of zeros, its size and signature set. */
static dd_slice_u8 bare_profile(size_t tag_count, size_t payload_bytes)
{
	const dd_slice_u8 profile = dd_arena_bytes(lft_arena(), 128 + 4 + tag_count * 12 + payload_bytes);
	lft_poke_be32(profile, 0, (uint32_t)profile.len);
	lft_poke_be32(profile, 36, 0x61637370u);
	lft_poke_be32(profile, 128, (uint32_t)tag_count);
	return profile;
}

/* A tag names a region of the profile, and several tags may name the same one: the sRGB profile most cameras embed
   points all three tone curves at a single curve. A budget charging every tag for its region refused two of the three
   as though the profile claimed more bytes than it holds. Regions that overlap without being the same are each charged,
   so a directory cannot copy many times the profile's own size. */
static void icc_reads_tags_that_share_a_region_and_charges_regions_that_only_overlap(dd_test* t)
{
	static const uint32_t curves[3] = {0x72545243u, 0x67545243u, 0x62545243u};
	const size_t curve_bytes = 12 + 1000 * 2;
	const uint32_t curve_at = 128 + 4 + 3 * 12;
	const size_t tag_count = 100;
	const size_t payload_bytes = 4000;
	const size_t payload_at = 128 + 4 + tag_count * 12;
	const uint32_t region_bytes = (uint32_t)(payload_bytes - (tag_count - 1));
	dd_slice_u8 shared;
	dd_slice_u8 overlapping;
	icc_rows rows;
	uint64_t read;
	size_t i;

	lft_begin(t);
	shared = bare_profile(3, curve_bytes);
	lft_poke_be32(shared, curve_at, 0x63757276u);
	lft_poke_be32(shared, (size_t)curve_at + 8, 1000);
	for (i = 0; i < 3; ++i)
	{
		lft_poke_be32(shared, lft_icc_entry(i), curves[i]);
		lft_poke_be32(shared, lft_icc_entry(i) + 4, curve_at);
		lft_poke_be32(shared, lft_icc_entry(i) + 8, (uint32_t)curve_bytes);
	}
	rows = list_icc(lft_view(shared));
	DD_EXPECT_EQ_U64(t, 3, count_ids(&rows, "icc.tag."));
	DD_EXPECT_EQ_U64(t, 0, count_ids(&rows, "icc.unread"));

	overlapping = bare_profile(tag_count, payload_bytes);
	for (i = 0; i < tag_count; ++i)
	{
		lft_poke_be32(overlapping, lft_icc_entry(i), 0x74000000u + (uint32_t)i);
		lft_poke_be32(overlapping, lft_icc_entry(i) + 4, (uint32_t)(payload_at + i));
		lft_poke_be32(overlapping, lft_icc_entry(i) + 8, region_bytes);
	}
	rows = list_icc(lft_view(overlapping));
	read = count_ids(&rows, "icc.tag.");
	DD_EXPECT(t, read >= 1);
	DD_EXPECT(t, read * region_bytes <= overlapping.len);
	lft_end(t);
}

static void icc_lists_the_tags_it_cannot_read_with_the_reason(dd_test* t)
{
	lft_views all;
	icc_rows rows;
	icc_rows unread;
	icc_rows overlapping;
	icc_rows overlapping_unread;
	icc_rows oversized;
	icc_rows oversized_unread;
	const lf_structure_row* title;
	const lf_structure_row* unread_title;
	size_t i;

	lft_begin(t);
	all = lft_icc_profiles();
	rows = list_icc(corpus(t, &all, ICC_LYING_DIRECTORY));
	title = find_id(&rows, "icc.tags");
	if (DD_EXPECT(t, title != NULL))
	{
		DD_EXPECT_STR(t, "Tags (3)", row_text(&rows, title->key));
		DD_EXPECT_STR(t, "8 declared", row_text(&rows, title->value));
	}

	/* Of two tags with one signature, the later is the profile's. */
	DD_EXPECT_STR(t, "Directory again", section_value(&rows, "icc.summary", "Profile"));

	unread_title = find_id(&rows, "icc.unread");
	if (DD_EXPECT(t, unread_title != NULL))
	{
		DD_EXPECT_STR(t, "Unread tags (4)", row_text(&rows, unread_title->key));
	}

	unread = section(&rows, "icc.unread");
	if (DD_EXPECT_EQ_U64(t, 4, unread.rows.len))
	{
		DD_EXPECT_STR(t, "dir0: out of range (offset 602, size 48)", row_text(&unread, unread.rows.p[0].value));
		DD_EXPECT_STR(t, "dir1: out of range (offset 300, size 0)", row_text(&unread, unread.rows.p[1].value));
		DD_EXPECT_STR(t, "dir2: out of range (offset 352, size 592)", row_text(&unread, unread.rows.p[2].value));
		DD_EXPECT_STR(t, "dir3: truncated", row_text(&unread, unread.rows.p[3].value));
		for (i = 0; i < 4; ++i)
		{
			DD_EXPECT_STR(t, "Unread tag", row_text(&unread, unread.rows.p[i].key));
		}
	}

	overlapping = list_icc(corpus(t, &all, ICC_OVERLAPPING_REGIONS));
	DD_EXPECT_EQ_U64(t, 1, count_ids(&overlapping, "icc.tag."));
	overlapping_unread = section(&overlapping, "icc.unread");
	DD_EXPECT_EQ_U64(t, 12, overlapping_unread.rows.len);
	if (overlapping_unread.rows.len != 0)
	{
		DD_EXPECT_STR(t, "ovl1: beyond the profile's own size (1000 bytes)",
		              row_text(&overlapping_unread, overlapping_unread.rows.p[0].value));
		DD_EXPECT_STR(t, "pad1: beyond the profile's own size (1208 bytes)",
		              row_text(&overlapping_unread, overlapping_unread.rows.p[overlapping_unread.rows.len - 1].value));
	}

	oversized = list_icc(lft_icc_oversized());
	oversized_unread = section(&oversized, "icc.unread");
	DD_EXPECT_EQ_U64(t, 1, oversized_unread.rows.len);
	if (oversized_unread.rows.len != 0)
	{
		DD_EXPECT_STR(t, "bigo: too large to read (1048600 bytes)",
		              row_text(&oversized_unread, oversized_unread.rows.p[0].value));
	}
	lft_end(t);
}

static void icc_lists_nothing_for_a_block_that_is_not_a_profile(dd_test* t)
{
	static const size_t refused[] = {ICC_SHORT_BLOCK,     ICC_SMALL_SIZE,  ICC_LARGE_SIZE,
	                                 ICC_UNSIGNED_HEADER, ICC_HEADER_ONLY, ICC_TOO_MANY_TAGS};
	lft_views all;
	icc_rows thousand_rows;
	icc_rows none;
	const lf_structure_row* thousand;
	const lf_structure_row* title;
	size_t i;

	lft_begin(t);
	all = lft_icc_profiles();
	DD_EXPECT_EQ_U64(t, 0, list_icc(dd_view_u8_make(NULL, 0)).rows.len);
	/* The library refuses each of them with DD_MALFORMED, and no listing. */
	DD_EXPECT_STATUS(t, DD_MALFORMED, listing_status(dd_view_u8_make(NULL, 0)));
	for (i = 0; i < sizeof refused / sizeof refused[0]; ++i)
	{
		DD_EXPECT_EQ_U64(t, 0, list_icc(corpus(t, &all, refused[i])).rows.len);
		DD_EXPECT_STATUS(t, DD_MALFORMED, listing_status(corpus(t, &all, refused[i])));
	}

	thousand_rows = list_icc(corpus(t, &all, ICC_A_THOUSAND_TAGS));
	thousand = find_id(&thousand_rows, "icc.tags");
	if (DD_EXPECT(t, thousand != NULL))
	{
		DD_EXPECT_STR(t, "1000 declared", row_text(&thousand_rows, thousand->value));
	}

	none = list_icc(corpus(t, &all, ICC_NO_TAGS));
	title = find_id(&none, "icc.tags");
	if (DD_EXPECT(t, title != NULL))
	{
		DD_EXPECT_STR(t, "Tags (0)", row_text(&none, title->key));
		DD_EXPECT_STR(t, "0 declared", row_text(&none, title->value));
	}
	DD_EXPECT(t, find_id(&none, "icc.unread") == NULL);
	lft_end(t);
}

/* FNV-1a over every field of every row of every listing, in order. */
typedef struct icc_print
{
	uint64_t hash;
	uint64_t listings;
	uint64_t rows;
} icc_print;

static void print_data(icc_print* p, const uint8_t* b, size_t n)
{
	size_t i;
	for (i = 0; i < n; ++i)
	{
		p->hash ^= b[i];
		p->hash *= UINT64_C(1099511628211);
	}
}

static void print_number(icc_print* p, uint64_t v)
{
	uint8_t b[8];
	size_t i;
	for (i = 0; i < 8; ++i)
	{
		b[i] = (uint8_t)(v >> (i * 8));
	}
	print_data(p, b, sizeof b);
}

static void print_text(icc_print* p, dd_string s)
{
	print_number(p, s.len);
	print_data(p, s.p, s.len);
}

static void print_add(icc_print* p, const icc_rows* r)
{
	size_t i;
	print_number(p, r->rows.len);
	for (i = 0; i < r->rows.len; ++i)
	{
		const lf_structure_row* row = &r->rows.p[i];
		print_text(p, row_text(r, row->key));
		print_text(p, row_text(r, row->value));
		print_text(p, row_text(r, row->shape));
		print_text(p, row_text(r, row->id));
		print_number(p, (uint64_t)(int64_t)row->depth);
		print_number(p, row->container != 0 ? 1u : 0u);
		print_number(p, row->open_by_default != 0 ? 1u : 0u);
		print_number(p, row_has_bytes(row) ? 1u : 0u);
		if (row_has_bytes(row))
		{
			const dd_view_u8 payload = dd_block_bytes(r->block, row->detail.bytes);
			print_number(p, payload.len);
			print_data(p, payload.p, payload.len);
		}
	}
	p->listings += 1;
	p->rows += r->rows.len;
}

/* Each variant listed and fingerprinted, its listing given back to the arena before the next. */
static void print_variants(icc_print* p, lft_views variants)
{
	size_t i;
	for (i = 0; i < variants.len; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const icc_rows rows = list_icc(variants.p[i]);
		print_add(p, &rows);
		dd_arena_restore(lft_arena(), mark);
	}
}

/* The listing over this corpus - 7,480 profiles whole, cut short and corrupted - holds to the listings, rows and hash
   recorded here. */
static void icc_listing_holds_to_diffractor_s_record_whole_cut_short_and_corrupted(dd_test* t)
{
	icc_print print;
	lft_views all;
	size_t i;

	lft_begin(t);
	print.hash = UINT64_C(14695981039346656037);
	print.listings = 0;
	print.rows = 0;
	all = lft_icc_profiles();
	for (i = 0; i < all.len; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		print_variants(&print, lft_icc_variants(all.p[i], 40));
		dd_arena_restore(lft_arena(), mark);
	}
	print_variants(&print, lft_icc_variants(lft_icc_oversized(), 4));

	DD_EXPECT_EQ_U64(t, 7480, print.listings);
	DD_EXPECT_EQ_U64(t, 94993, print.rows);
	DD_EXPECT_EQ_U64(t, UINT64_C(4300244743721149556), print.hash);
	lft_end(t);
}

/* A colour, red first. */
typedef struct icc_rgb
{
	uint32_t r;
	uint32_t g;
	uint32_t b;
} icc_rgb;

/* One row of BGRX8 pixels, with a fourth byte a mapping must leave as it is. */
static dd_slice_u8 bgrx_row(const icc_rgb* colours, size_t n)
{
	const dd_slice_u8 row = dd_arena_bytes(lft_arena(), n * 4);
	size_t i;
	for (i = 0; i < n; ++i)
	{
		lft_poke(row, i * 4, colours[i].b);
		lft_poke(row, i * 4 + 1, colours[i].g);
		lft_poke(row, i * 4 + 2, colours[i].r);
		lft_poke(row, i * 4 + 3, 0x11);
	}
	return row;
}

static dd_image_view row_view(dd_slice_u8 row)
{
	return lft_view_of(row.p, row.len, (uint32_t)(row.len / 4), 1, DD_PIXEL_BGRX8, DD_ORIENTATION_TOP_LEFT);
}

static dd_image_slice pixels_slice(uint8_t* pixels, uint32_t width, size_t stride, dd_pixel_format format)
{
	dd_image_slice s;
	memset(&s, 0, sizeof s);
	s.pixels = pixels;
	s.stride = (ptrdiff_t)stride;
	s.width = (int32_t)width;
	s.height = 1;
	s.format = format;
	return s;
}

static dd_image_slice row_slice(dd_slice_u8 row)
{
	return pixels_slice(row.p, (uint32_t)(row.len / 4), row.len, DD_PIXEL_BGRX8);
}

static dd_status map_icc(const dd_image_view* pixels, dd_view_u8 profile, dd_image_slice out)
{
	return lf_map_icc_to_srgb(pixels, profile, lft_scratch(), out, NULL);
}

static icc_rgb colour_at(dd_slice_u8 row, size_t x)
{
	icc_rgb c;
	c.r = x * 4 + 2 < row.len ? row.p[x * 4 + 2] : 0u;
	c.g = x * 4 + 1 < row.len ? row.p[x * 4 + 1] : 0u;
	c.b = x * 4 < row.len ? row.p[x * 4] : 0u;
	return c;
}

static icc_rgb rgb_of(uint32_t r, uint32_t g, uint32_t b)
{
	icc_rgb c;
	c.r = r;
	c.g = g;
	c.b = b;
	return c;
}

static uint32_t level_gap(uint32_t a, uint32_t b)
{
	return a > b ? a - b : b - a;
}

static bool rgb_near(icc_rgb a, icc_rgb b, uint32_t levels)
{
	return level_gap(a.r, b.r) <= levels && level_gap(a.g, b.g) <= levels && level_gap(a.b, b.b) <= levels;
}

static bool rgb_is(icc_rgb a, uint32_t r, uint32_t g, uint32_t b)
{
	return rgb_near(a, rgb_of(r, g, b), 0);
}

static void icc_mapping_to_srgb_is_for_colours_other_than_srgb_s_of_a_profile_of_colorants_and_curves_or_a_grey_curve(
	dd_test* t)
{
	static const icc_rgb one[1] = {{187, 105, 62}};
	static const icc_rgb three[3] = {{0, 0, 0}, {128, 64, 200}, {255, 255, 255}};
	lft_views all;
	dd_view_u8 srgb;
	dd_slice_u8 row;
	dd_slice_u8 out;
	dd_image_view view;
	lf_srgb_mapping mapping = LF_SRGB_MAPPING_UNMAPPED;
	bool mapped_all = true;
	size_t i;
	size_t k;

	lft_begin(t);
	all = lft_icc_profiles();
	srgb = lft_icc_srgb_parametric();
	DD_EXPECT(t, !lf_icc_maps_to_srgb(srgb, lft_scratch()));
	DD_EXPECT(t, lf_icc_maps_to_srgb(corpus(t, &all, ICC_DISPLAY_P3), lft_scratch()));
	DD_EXPECT(t, lf_icc_maps_to_srgb(corpus(t, &all, ICC_ADOBE_RGB), lft_scratch()));
	DD_EXPECT(t, lf_icc_maps_to_srgb(corpus(t, &all, ICC_REC2020), lft_scratch()));
	DD_EXPECT(t, lf_icc_maps_to_srgb(corpus(t, &all, ICC_PROPHOTO), lft_scratch()));
	DD_EXPECT(t, lf_icc_maps_to_srgb(corpus(t, &all, ICC_GREYSCALE), lft_scratch()));

	/* A press's CMYK tables, a Lab connection space, and what is no profile. */
	DD_EXPECT(t, !lf_icc_maps_to_srgb(corpus(t, &all, ICC_PRESS), lft_scratch()));
	DD_EXPECT(t, !lf_icc_maps_to_srgb(corpus(t, &all, ICC_UNRECOGNISED), lft_scratch()));
	DD_EXPECT(t, !lf_icc_maps_to_srgb(corpus(t, &all, ICC_HEADER_ONLY), lft_scratch()));
	DD_EXPECT(t, !lf_icc_maps_to_srgb(dd_view_u8_make(NULL, 0), lft_scratch()));

	/* sRGB's own colours need no mapping, which is not the same as a profile that cannot be mapped. */
	DD_EXPECT(t, lf_icc_srgb_mapping(srgb, lft_scratch(), &mapping) == DD_OK && mapping == LF_SRGB_MAPPING_SRGB);
	DD_EXPECT(t, lf_icc_srgb_mapping(corpus(t, &all, ICC_DISPLAY_P3), lft_scratch(), &mapping) == DD_OK &&
	                 mapping == LF_SRGB_MAPPING_MAPPED);
	DD_EXPECT(t, lf_icc_srgb_mapping(corpus(t, &all, ICC_PRESS), lft_scratch(), &mapping) == DD_OK &&
	                 mapping == LF_SRGB_MAPPING_UNMAPPED);
	DD_EXPECT(t, lf_icc_srgb_mapping(dd_view_u8_make(NULL, 0), lft_scratch(), &mapping) == DD_OK &&
	                 mapping == LF_SRGB_MAPPING_UNMAPPED);

	/* What needs no mapping is refused, and nothing written. */
	row = bgrx_row(one, 1);
	view = row_view(row);
	out = lft_dup(lft_fill(row.len, 0xAB));
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, map_icc(&view, srgb, row_slice(out)));
	DD_EXPECT_BYTES(t, lft_fill(row.len, 0xAB), lft_view(out));
	/* As is memory too narrow for the row. */
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 map_icc(&view, corpus(t, &all, ICC_DISPLAY_P3), pixels_slice(out.p, 1, 2, DD_PIXEL_BGRX8)));
	DD_EXPECT_BYTES(t, lft_fill(row.len, 0xAB), lft_view(out));

	/* Every profile of the corpus, whole, cut short and corrupted, is answered without a fault, and mapped where it
	   says it can be. */
	for (i = 0; i < all.len; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const lft_views variants = lft_icc_variants(all.p[i], 8);
		for (k = 0; k < variants.len; ++k)
		{
			dd_slice_u8 pixels;
			dd_image_view pixels_view;
			if (!lf_icc_maps_to_srgb(variants.p[k], lft_scratch()))
			{
				continue;
			}
			pixels = bgrx_row(three, 3);
			pixels_view = row_view(pixels);
			mapped_all = mapped_all && map_icc(&pixels_view, variants.p[k], row_slice(pixels)) == DD_OK;
		}
		dd_arena_restore(lft_arena(), mark);
	}
	DD_EXPECT(t, mapped_all);
	lft_end(t);
}

static void icc_mapping_takes_display_p3_s_colours_to_srgb_s_white_to_white_and_clips_what_srgb_cannot_show(dd_test* t)
{
	/* P3's (187, 105, 62) is sRGB's (200, 100, 50). P3's red is past sRGB's, which it clips to, as colour-managed
	   viewers show it, rather than paling towards grey. */
	static const icc_rgb colours[5] = {{255, 255, 255}, {0, 0, 0}, {128, 128, 128}, {187, 105, 62}, {255, 0, 0}};
	lft_views all;
	dd_view_u8 p3;
	dd_slice_u8 row;
	dd_slice_u8 out;
	dd_image_view view;

	lft_begin(t);
	all = lft_icc_profiles();
	p3 = corpus(t, &all, ICC_DISPLAY_P3);
	row = bgrx_row(colours, 5);
	view = row_view(row);
	out = lft_dup(lft_fill(row.len, 0xAB));
	DD_EXPECT_OK(t, map_icc(&view, p3, row_slice(out)));

	DD_EXPECT(t, rgb_is(colour_at(out, 0), 255, 255, 255));
	DD_EXPECT(t, rgb_is(colour_at(out, 1), 0, 0, 0));
	DD_EXPECT(t, rgb_near(colour_at(out, 2), rgb_of(128, 128, 128), 1));
	DD_EXPECT(t, rgb_near(colour_at(out, 3), rgb_of(200, 100, 50), 2));
	DD_EXPECT(t, rgb_is(colour_at(out, 4), 255, 0, 0));
	DD_EXPECT(t, out.len == 20 && out.p[3] == 0x11 && out.p[19] == 0x11);

	/* In place, to the same. */
	DD_EXPECT_OK(t, map_icc(&view, p3, row_slice(row)));
	DD_EXPECT_BYTES(t, lft_view(out), lft_view(row));
	lft_end(t);
}

static void icc_mapping_keeps_sixteen_bits_a_channel_and_takes_a_grey_profile_s_curve_to_srgb_s(dd_test* t)
{
	static const icc_rgb shades[4] = {{0, 0, 0}, {10, 10, 10}, {128, 128, 128}, {255, 255, 255}};
	uint16_t wide[8] = {65535, 65535, 65535, 7, 187 * 257, 105 * 257, 62 * 257, 9};
	lft_views all;
	dd_image_view view;
	dd_slice_u8 grey;
	dd_image_view grey_view;

	lft_begin(t);
	all = lft_icc_profiles();
	view = lft_view_of(wide, 16, 2, 1, DD_PIXEL_RGBX16, DD_ORIENTATION_TOP_LEFT);
	DD_EXPECT_OK(t,
	             map_icc(&view, corpus(t, &all, ICC_DISPLAY_P3), pixels_slice((uint8_t*)wide, 2, 16, DD_PIXEL_RGBX16)));

	DD_EXPECT(t, wide[0] == 65535 && wide[1] == 65535 && wide[2] == 65535 && wide[3] == 7 && wide[7] == 9);
	DD_EXPECT(t, rgb_near(rgb_of(wide[4] / 257u, wide[5] / 257u, wide[6] / 257u), rgb_of(200, 100, 50), 2));
	/* Sixteen bits are kept: not every channel lands on a multiple of 257. */
	DD_EXPECT(t, wide[4] % 257 != 0 || wide[5] % 257 != 0 || wide[6] % 257 != 0);

	/* Gray Gamma 2.2 is darker than sRGB in the shadows, and as light at white. */
	grey = bgrx_row(shades, 4);
	grey_view = row_view(grey);
	DD_EXPECT_OK(t, map_icc(&grey_view, corpus(t, &all, ICC_GREYSCALE), row_slice(grey)));
	DD_EXPECT(t, rgb_is(colour_at(grey, 0), 0, 0, 0));
	DD_EXPECT(t, rgb_is(colour_at(grey, 1), 3, 3, 3));
	DD_EXPECT(t, rgb_is(colour_at(grey, 2), 129, 129, 129));
	DD_EXPECT(t, rgb_is(colour_at(grey, 3), 255, 255, 255));
	lft_end(t);
}

static void icc_carrying_an_srgb_edit_into_a_profile_s_colours_keeps_what_it_left_and_shows_what_it_made(dd_test* t)
{
	icc_rgb colours[16];
	uint16_t wide[64];
	uint16_t wide_carried[64];
	lft_views all;
	dd_view_u8 p3;
	dd_slice_u8 original;
	dd_slice_u8 before;
	dd_slice_u8 after;
	dd_slice_u8 carried;
	dd_slice_u8 shown;
	dd_image_view original_view;
	dd_image_view before_view;
	dd_image_view after_view;
	dd_image_view carried_view;
	dd_image_view wide_view;
	bool as_edited = true;
	size_t i;

	lft_begin(t);
	all = lft_icc_profiles();
	p3 = corpus(t, &all, ICC_DISPLAY_P3);
	/* Colours of modest saturation, inside sRGB once mapped, so the rendition loses nothing of them. */
	for (i = 0; i < 16; ++i)
	{
		colours[i] = rgb_of(100 + (uint32_t)i * 5, 90 + (uint32_t)i * 4, 120 - (uint32_t)i * 3);
	}

	original = bgrx_row(colours, 16);
	original_view = row_view(original);
	before = lft_dup(lft_view(original));
	DD_EXPECT_OK(t, map_icc(&original_view, p3, row_slice(before)));
	before_view = row_view(before);

	/* The edit darkens the first eight pixels of the rendition and leaves the rest. */
	after = lft_dup(lft_view(before));
	for (i = 0; i < 8 * 4 && i < after.len; ++i)
	{
		if (i % 4 != 3)
		{
			after.p[i] = (uint8_t)(after.p[i] * 3 / 4);
		}
	}
	after_view = row_view(after);

	carried = lft_dup(lft_view(original));
	DD_EXPECT_OK(t, lf_carry_srgb_edit(&original_view, p3, &before_view, &after_view, lft_scratch(), row_slice(carried),
	                                   NULL));
	DD_EXPECT_BYTES(t, lft_from(lft_view(original), 32), lft_from(lft_view(carried), 32));
	DD_EXPECT(t, colour_at(carried, 0).r < colour_at(original, 0).r);

	carried_view = row_view(carried);
	shown = lft_dup(lft_view(carried));
	DD_EXPECT_OK(t, map_icc(&carried_view, p3, row_slice(shown)));
	for (i = 0; i < 8; ++i)
	{
		as_edited = as_edited && rgb_near(colour_at(shown, i), colour_at(after, i), 2);
	}
	DD_EXPECT(t, as_edited);

	/* Sixteen-bit pixels take an edit of an 8-bit rendition alike. */
	for (i = 0; i < 16; ++i)
	{
		wide[i * 4] = (uint16_t)(colours[i].r * 257 + 3);
		wide[i * 4 + 1] = (uint16_t)(colours[i].g * 257);
		wide[i * 4 + 2] = (uint16_t)(colours[i].b * 257);
		wide[i * 4 + 3] = 0xFFFF;
	}
	memcpy(wide_carried, wide, sizeof wide);
	wide_view = lft_view_of(wide, sizeof wide, 16, 1, DD_PIXEL_RGBX16, DD_ORIENTATION_TOP_LEFT);
	DD_EXPECT_OK(t, lf_carry_srgb_edit(&wide_view, p3, &before_view, &after_view, lft_scratch(),
	                                   pixels_slice((uint8_t*)wide_carried, 16, sizeof wide_carried, DD_PIXEL_RGBX16),
	                                   NULL));
	DD_EXPECT(t, memcmp(wide_carried + 32, wide + 32, 32 * sizeof wide[0]) == 0);
	DD_EXPECT(t, wide_carried[0] < wide[0]);
	lft_end(t);
}

static const dd_test_case icc_cases[] = {
	{"declares_rgb", declares_rgb},
	{"summary", summary},
	{"not_a_profile", not_a_profile},
	{"listing", listing},
	{"summary_refuse_each", summary_refuse_each},
	{"mapping_refusals", mapping_refusals},
	{"icc_rgb_declaration_is_bounded_and_distinct_from_whole_profile_validation",
     icc_rgb_declaration_is_bounded_and_distinct_from_whole_profile_validation},
	{"icc_summary_names_a_profile_its_space_and_primaries_tone_response_white_point_and_intent",
     icc_summary_names_a_profile_its_space_and_primaries_tone_response_white_point_and_intent},
	{"icc_summary_reads_as_the_listing_s_summary_field_by_field",
     icc_summary_reads_as_the_listing_s_summary_field_by_field},
	{"icc_header_is_listed_whole_each_signature_with_its_meaning",
     icc_header_is_listed_whole_each_signature_with_its_meaning},
	{"icc_summary_names_the_colorant_sets_tone_curves_and_white_points_people_recognise",
     icc_summary_names_the_colorant_sets_tone_curves_and_white_points_people_recognise},
	{"icc_lists_every_tag_by_signature_with_its_type_size_and_leading_bytes",
     icc_lists_every_tag_by_signature_with_its_type_size_and_leading_bytes},
	{"icc_decodes_text_tags_exactly_whatever_their_length", icc_decodes_text_tags_exactly_whatever_their_length},
	{"icc_text_tags_read_to_their_first_nul_and_a_tag_without_text_lists_by_its_size",
     icc_text_tags_read_to_their_first_nul_and_a_tag_without_text_lists_by_its_size},
	{"icc_decodes_utf_16_text_by_each_record_s_offset", icc_decodes_utf_16_text_by_each_record_s_offset},
	{"icc_reads_tags_that_share_a_region_and_charges_regions_that_only_overlap",
     icc_reads_tags_that_share_a_region_and_charges_regions_that_only_overlap},
	{"icc_lists_the_tags_it_cannot_read_with_the_reason", icc_lists_the_tags_it_cannot_read_with_the_reason},
	{"icc_lists_nothing_for_a_block_that_is_not_a_profile", icc_lists_nothing_for_a_block_that_is_not_a_profile},
	{"icc_listing_holds_to_diffractor_s_record_whole_cut_short_and_corrupted",
     icc_listing_holds_to_diffractor_s_record_whole_cut_short_and_corrupted},
	{"icc_mapping_to_srgb_is_for_colours_other_than_srgb_s_of_a_profile_of_colorants_and_curves_or_a_grey_curve",
     icc_mapping_to_srgb_is_for_colours_other_than_srgb_s_of_a_profile_of_colorants_and_curves_or_a_grey_curve},
	{"icc_mapping_takes_display_p3_s_colours_to_srgb_s_white_to_white_and_clips_what_srgb_cannot_show",
     icc_mapping_takes_display_p3_s_colours_to_srgb_s_white_to_white_and_clips_what_srgb_cannot_show},
	{"icc_mapping_keeps_sixteen_bits_a_channel_and_takes_a_grey_profile_s_curve_to_srgb_s",
     icc_mapping_keeps_sixteen_bits_a_channel_and_takes_a_grey_profile_s_curve_to_srgb_s},
	{"icc_carrying_an_srgb_edit_into_a_profile_s_colours_keeps_what_it_left_and_shows_what_it_made",
     icc_carrying_an_srgb_edit_into_a_profile_s_colours_keeps_what_it_left_and_shows_what_it_made},
};

const dd_test_suite lf_icc_suite = {"icc", icc_cases, sizeof icc_cases / sizeof icc_cases[0]};
