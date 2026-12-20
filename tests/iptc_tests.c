// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: IPTC-IIM: a block's fields - keywords and by-lines in order, captions, places and dates - and its listing,
// each packed through the caller's pack, with each allocation refused in turn; and the text of a dataset read without
// memory.

#include "lf_test_support.h"

#include "libfiles/iptc.h"

#include <string.h>

static void build_block(lft_buf* b)
{
	lft_iptc_dataset(b, 1, 90, "\x1B%G");
	/* The record version, a binary number: 4. */
	lft_put_u8(b, 0x1C);
	lft_put_u8(b, 2);
	lft_put_u8(b, 0);
	lft_put_be16(b, 2);
	lft_put_be16(b, 4);
	lft_iptc_dataset(b, 2, 5, "Regatta");
	lft_iptc_dataset(b, 2, 25, "boats");
	lft_iptc_dataset(b, 2, 25, "sea");
	lft_iptc_dataset(b, 2, 80, "Ann Lee");
	lft_iptc_dataset(b, 2, 90, "Brest");
	lft_iptc_dataset(b, 2, 101, "France");
	lft_iptc_dataset(b, 2, 120, "Boats\rat sea");
	lft_iptc_dataset(b, 2, 55, "20240506");
}

static void read_fields(dd_test* t)
{
	lft_buf block;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_iptc_fields* f = NULL;

	lft_buf_init(&block, t->alloc);
	build_block(&block);
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &block) && DD_EXPECT_OK(t, lf_read_iptc(lft_buf_view(&block), &scratch, &pack, &f, NULL)))
	{
		const lf_ref_list keywords = lf_iptc_keywords(f);
		const lf_ref_list bylines = lf_iptc_bylines(f);
		DD_EXPECT_STR(t, "Regatta", lft_block_text(&f->block, f->object_name));
		if (DD_EXPECT_EQ_U64(t, 2, keywords.len))
		{
			DD_EXPECT_STR(t, "boats", lf_block_string_at(&f->block, keywords, 0));
			DD_EXPECT_STR(t, "sea", lf_block_string_at(&f->block, keywords, 1));
		}
		if (DD_EXPECT_EQ_U64(t, 1, bylines.len))
		{
			DD_EXPECT_STR(t, "Ann Lee", lf_block_string_at(&f->block, bylines, 0));
		}
		DD_EXPECT_STR(t, "Brest", lft_block_text(&f->block, f->city));
		DD_EXPECT_STR(t, "France", lft_block_text(&f->block, f->country));
		DD_EXPECT_STR(t, "Boats\nat sea", lft_block_text(&f->block, f->caption));
		DD_EXPECT_STR(t, "20240506", lft_block_text(&f->block, f->date_created));
		DD_EXPECT_EQ_U64(t, 0, lft_block_text(&f->block, f->credit).len);
		dd_block_free(&f->block, t->alloc);
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	lft_buf_free(&block);
}

static void listing(dd_test* t)
{
	lft_buf block;
	dd_arena scratch;
	uint64_t small[2];
	dd_pack pack;
	const lf_iptc_listing* l = NULL;

	lft_buf_init(&block, t->alloc);
	build_block(&block);
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &block))
	{
		pack = dd_pack_into(dd_slice_u8_make((uint8_t*)small, sizeof small));
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_list_iptc(lft_buf_view(&block), &scratch, &pack, &l, NULL));
		pack = dd_pack_alloc(t->alloc);
		if (DD_EXPECT_OK(t, lf_list_iptc(lft_buf_view(&block), &scratch, &pack, &l, NULL)))
		{
			const lf_iptc_listing_entry_list entries = lf_iptc_listing_entries(l);
			size_t i;
			bool keywords = false;
			for (i = 0; i < entries.len; ++i)
			{
				if (entries.p[i].record == 2 && entries.p[i].dataset == 25)
				{
					keywords = dd_string_eq(lft_block_text(&l->block, entries.p[i].title), dd_string_cstr("Keywords"));
					break;
				}
			}
			/* The walk starts at the application record, so the character set escape before it is not listed. */
			DD_EXPECT_EQ_U64(t, 9, entries.len);
			DD_EXPECT(t, keywords);
			dd_block_free(&l->block, t->alloc);
		}
	}
	dd_arena_free(&scratch);
	lft_buf_free(&block);
}

static dd_status read_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const lft_buf* block = (const lft_buf*)ctx;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(alloc);
	const lf_iptc_fields* f = NULL;
	dd_status status;

	(void)t;
	dd_arena_init_growable(&scratch, alloc, 512);
	status = lf_read_iptc(lft_buf_view(block), &scratch, &pack, &f, NULL);
	dd_arena_free(&scratch);
	if (status == DD_OK)
	{
		dd_block_free(&f->block, alloc);
	}
	return status;
}

static void read_refuse_each(dd_test* t)
{
	lft_buf block;

	lft_buf_init(&block, t->alloc);
	build_block(&block);
	if (lft_buf_ok(t, &block))
	{
		dd_test_refuse_each(t, read_with, &block);
	}
	lft_buf_free(&block);
}

static void text_without_memory(dd_test* t)
{
	static const uint8_t latin1[] = {'C', 'a', 'f', 0xE9};
	uint8_t out[16];
	const size_t n = lf_iptc_text(dd_view_u8_make(latin1, sizeof latin1), dd_slice_u8_make(out, sizeof out));
	DD_EXPECT_EQ_U64(t, 5, n);
	DD_EXPECT_BYTES(t, lft_text("Caf\xC3\xA9"), dd_view_u8_make(out, n < sizeof out ? n : sizeof out));
}

/* ---- Datasets built byte by byte --------------------------------------------------------------------------------- */

/* A dataset of any bytes, NULs and all. */
static void dataset(lft_buf* b, uint32_t record, uint32_t number, dd_view_u8 text)
{
	lft_put_u8(b, 0x1C);
	lft_put_u8(b, record);
	lft_put_u8(b, number);
	lft_put_be16(b, (uint32_t)text.len);
	lft_put(b, text);
}

static void dataset_text(lft_buf* b, uint32_t record, uint32_t number, const char* text)
{
	dataset(b, record, number, lft_str(text));
}

/* The fields of a block, packed into the test's arena; null, with the test failed, when the read fails. */
static const lf_iptc_fields* fields_of(dd_test* t, dd_view_u8 block)
{
	dd_pack pack = lft_pack();
	const lf_iptc_fields* out = NULL;
	if (!DD_EXPECT_OK(t, lf_read_iptc(block, lft_scratch(), &pack, &out, NULL)))
	{
		return NULL;
	}
	return out;
}

static const lf_iptc_listing* listing_of(dd_test* t, dd_view_u8 block)
{
	dd_pack pack = lft_pack();
	const lf_iptc_listing* out = NULL;
	if (!DD_EXPECT_OK(t, lf_list_iptc(block, lft_scratch(), &pack, &out, NULL)))
	{
		return NULL;
	}
	return out;
}

/* The text the library reads from IPTC bytes: sized first, then written. */
static dd_string iptc_text_of(dd_view_u8 text)
{
	const size_t n = lf_iptc_text(text, dd_slice_u8_make(NULL, 0));
	const dd_slice_u8 out = lft_dup(lft_zeros(n));
	(void)lf_iptc_text(text, out);
	return dd_string_of_bytes(lft_view(out));
}

static const lf_iptc_listing_entry* listed(lf_iptc_listing_entry_list l, uint32_t record, uint32_t number)
{
	size_t i;
	for (i = 0; i < l.len; ++i)
	{
		if (l.p[i].record == record && l.p[i].dataset == number)
		{
			return &l.p[i];
		}
	}
	return NULL;
}

/* Whether a listed entry has the title and value given. */
static bool entry_is(const lf_iptc_listing* l, const lf_iptc_listing_entry* e, const char* title, const char* value)
{
	return e != NULL && dd_string_eq(lft_block_text(&l->block, e->title), dd_string_cstr(title)) &&
	       dd_string_eq(lft_block_text(&l->block, e->value), dd_string_cstr(value));
}

static void iptc_reads_the_fields_an_organizer_files(dd_test* t)
{
	lft_buf block;
	const lf_iptc_fields* f;
	const lf_iptc_fields* none;

	lft_begin(t);
	block = lft_builder();
	dataset_text(&block, 2, 25, "tower");
	dataset_text(&block, 2, 25, "iron");
	dataset_text(&block, 2, 80, "Ann");
	dataset_text(&block, 2, 5, "Eiffel");
	dataset(&block, 2, 120, lft_lit("Line one\rLine two\0\0", 19));
	dataset_text(&block, 2, 90, "Paris");
	/* A later dataset with nothing but padding leaves the field as it was. */
	dataset(&block, 2, 90, lft_lit("\0\0", 2));
	dataset_text(&block, 2, 101,
	             "Fran\xE7"
	             "ais");
	dataset_text(&block, 2, 116, "\xC2\xA9 Ann");
	dataset_text(&block, 2, 55, " 20240506 ");
	dataset_text(&block, 2, 60, "143015+0200");
	/* Record 3 is not the application record. */
	dataset_text(&block, 3, 5, "Not a title");

	f = fields_of(t, lft_buf_view(&block));
	if (f != NULL)
	{
		(void)lft_texts_are(t, &f->block, f->keywords, 2, "tower", "iron");
		(void)lft_texts_are(t, &f->block, f->bylines, 1, "Ann");
		DD_EXPECT_STR(t, "Eiffel", lft_block_text(&f->block, f->object_name));
		DD_EXPECT_STR(t, "Line one\nLine two", lft_block_text(&f->block, f->caption));
		DD_EXPECT_STR(t, "Paris", lft_block_text(&f->block, f->city));
		DD_EXPECT_STR(t,
		              "Fran\xC3\xA7"
		              "ais",
		              lft_block_text(&f->block, f->country));
		DD_EXPECT_STR(t, "\xC2\xA9 Ann", lft_block_text(&f->block, f->copyright));
		DD_EXPECT_STR(t, "20240506", lft_block_text(&f->block, f->date_created));
		DD_EXPECT_STR(t, "143015+0200", lft_block_text(&f->block, f->time_created));
		DD_EXPECT(t, lft_block_text(&f->block, f->digital_creation_date).len == 0 &&
		                 lft_block_text(&f->block, f->state).len == 0 && lft_block_text(&f->block, f->credit).len == 0);
	}

	none = fields_of(t, dd_view_u8_make(NULL, 0));
	if (none != NULL)
	{
		(void)lft_texts_are(t, &none->block, none->keywords, 0);
	}
	lft_end(t);
}

static void iptc_lists_every_dataset_but_the_binary_ones_by_its_title(dd_test* t)
{
	lft_buf block;
	const lf_iptc_listing* l;

	lft_begin(t);
	block = lft_builder();
	dataset(&block, 2, 0, lft_lit("\0\x04", 2));
	dataset_text(&block, 2, 25, "tower");
	dataset_text(&block, 2, 80, "Ann ");
	dataset(&block, 2, 202, lft_u8s(4, 0xFF, 0xD8, 0xFF, 0xD9));
	dataset_text(&block, 2, 250, "mystery");
	dataset(&block, 2, 120, lft_lit("\0\0", 2));

	l = listing_of(t, lft_buf_view(&block));
	if (l != NULL)
	{
		const lf_iptc_listing_entry_list entries = lf_iptc_listing_entries(l);
		DD_EXPECT_EQ_U64(t, 4, entries.len);
		DD_EXPECT(t, entry_is(l, listed(entries, 2, 0), "Record Version", "4"));
		DD_EXPECT(t, entry_is(l, listed(entries, 2, 25), "Keywords", "tower"));
		DD_EXPECT(t, entry_is(l, listed(entries, 2, 80), "By-line", "Ann "));
		DD_EXPECT(t, entry_is(l, listed(entries, 2, 250), "?", "mystery"));
		/* The preview is binary, and a caption of nothing but padding has no text to show. */
		DD_EXPECT(t, listed(entries, 2, 202) == NULL);
		DD_EXPECT(t, listed(entries, 2, 120) == NULL);
	}
	lft_end(t);
}

static void iptc_walk_follows_an_extended_length_and_stops_at_a_header_it_cannot_trust(dd_test* t)
{
	lft_buf block;
	lft_buf prefixed;
	lft_buf overlong;
	const lf_iptc_fields* f;
	const lf_iptc_fields* p;
	const lf_iptc_fields* o;
	dd_view_u8 whole;
	size_t cut;

	lft_begin(t);
	/* IIM 4.1: with the size field's top bit set, its low bits count the octets that hold the size. */
	block = lft_builder();
	lft_put(&block, lft_u8s(12, 0x1C, 2, 120, 0x80, 0x02, 0x00, 0x05, 'H', 'e', 'l', 'l', 'o'));
	dataset_text(&block, 2, 5, "After");
	f = fields_of(t, lft_buf_view(&block));
	if (f != NULL)
	{
		DD_EXPECT_STR(t, "Hello", lft_block_text(&f->block, f->caption));
		DD_EXPECT_STR(t, "After", lft_block_text(&f->block, f->object_name));
	}

	/* What precedes the application record is passed over; what follows a byte that is not a dataset's marker is not
	   read. */
	prefixed = lft_builder();
	lft_put_text(&prefixed, "8BIM");
	dataset_text(&prefixed, 2, 5, "Title");
	lft_put_u8(&prefixed, 0x00);
	dataset_text(&prefixed, 2, 90, "Lost");
	p = fields_of(t, lft_buf_view(&prefixed));
	if (p != NULL)
	{
		DD_EXPECT_STR(t, "Title", lft_block_text(&p->block, p->object_name));
		DD_EXPECT_EQ_U64(t, 0, lft_block_text(&p->block, p->city).len);
	}

	/* A dataset longer than its block is not read, and nothing after it. */
	overlong = lft_builder();
	dataset_text(&overlong, 2, 5, "Kept");
	lft_put(&overlong, lft_u8s(6, 0x1C, 2, 90, 0x10, 0x00, 'x'));
	o = fields_of(t, lft_buf_view(&overlong));
	if (o != NULL)
	{
		DD_EXPECT_STR(t, "Kept", lft_block_text(&o->block, o->object_name));
		DD_EXPECT_EQ_U64(t, 0, lft_block_text(&o->block, o->city).len);
	}

	/* Every cut of a block reads without fault. */
	whole = lft_buf_view(&block);
	for (cut = 0; cut <= whole.len; ++cut)
	{
		(void)listing_of(t, lft_cut(whole, cut));
	}
	lft_end(t);
}

static void iptc_text_is_utf_8_where_it_is_valid_and_windows_1252_where_it_is_not(dd_test* t)
{
	lft_buf block;
	const lf_iptc_fields* f;

	lft_begin(t);
	DD_EXPECT_STR(t, "caf\xC3\xA9", iptc_text_of(lft_u8s(5, 'c', 'a', 'f', 0xC3, 0xA9)));
	DD_EXPECT_STR(t, "caf\xC3\xA9", iptc_text_of(lft_u8s(4, 'c', 'a', 'f', 0xE9)));
	/* Windows' punctuation, where Latin-1 has controls; a byte Windows-1252 leaves undefined stays one. */
	DD_EXPECT_STR(t,
	              "O\xE2\x80\x99"
	              "B \xE2\x80\x9Cx\xE2\x80\x9D \xE2\x80\x93 \xE2\x82\xAC \xC2\x81",
	              iptc_text_of(lft_u8s(13, 'O', 0x92, 'B', ' ', 0x93, 'x', 0x94, ' ', 0x96, ' ', 0x80, ' ', 0x81)));
	/* An overlong form is not UTF-8. */
	DD_EXPECT_STR(t, "\xC3\x80\xC2\xAF", iptc_text_of(lft_u8s(2, 0xC0, 0xAF)));
	DD_EXPECT_EQ_U64(t, 0, iptc_text_of(dd_view_u8_make(NULL, 0)).len);

	block = lft_builder();
	lft_put(&block, lft_u8s(5, 0x1C, 2, 80, 0x00, 0x0A));
	lft_put(&block, lft_u8s(10, 'P', 'h', 'o', 't', 'o', 'g', 0x92, 's', ' ', 'X'));
	f = fields_of(t, lft_buf_view(&block));
	if (f != NULL)
	{
		(void)lft_texts_are(t, &f->block, f->bylines, 1, "Photog\xE2\x80\x99s X");
	}
	lft_end(t);
}

static const dd_test_case iptc_cases[] = {
	{"read_fields", read_fields},
	{"listing", listing},
	{"read_refuse_each", read_refuse_each},
	{"text_without_memory", text_without_memory},
	{"iptc_reads_the_fields_an_organizer_files", iptc_reads_the_fields_an_organizer_files},
	{"iptc_lists_every_dataset_but_the_binary_ones_by_its_title",
     iptc_lists_every_dataset_but_the_binary_ones_by_its_title},
	{"iptc_walk_follows_an_extended_length_and_stops_at_a_header_it_cannot_trust",
     iptc_walk_follows_an_extended_length_and_stops_at_a_header_it_cannot_trust},
	{"iptc_text_is_utf_8_where_it_is_valid_and_windows_1252_where_it_is_not",
     iptc_text_is_utf_8_where_it_is_valid_and_windows_1252_where_it_is_not},
};

const dd_test_suite lf_iptc_suite = {"iptc", iptc_cases, sizeof iptc_cases / sizeof iptc_cases[0]};
