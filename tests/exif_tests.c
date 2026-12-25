// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: EXIF: reading a block's fields - text, numbers, dates and the GPS fix - packed into a buffer, too small for
// one, and from an allocator with each allocation refused; making a block from fields and reading it back; overwriting
// numbers in place; the summary scanners use; and the listing, directory by directory.

#include "lf_test_support.h"

#include "lf_file.h"
#include "libfiles/exif.h"
#include "libfiles/exif_listing.h"
#include "libfiles/properties.h"
#include "libfiles/scan.h"

#include <math.h>
#include <string.h>

/* Three rationals, little-endian: 51/1, 30/1, 0/1 for latitude, or what is given. */
static void put_rationals(uint8_t out[24], uint32_t a, uint32_t b, uint32_t c)
{
	const uint32_t values[6] = {a, 1, b, 1, c, 1};
	size_t i;
	for (i = 0; i < 6; ++i)
	{
		out[4 * i] = (uint8_t)(values[i] & 0xFFu);
		out[4 * i + 1] = (uint8_t)((values[i] >> 8) & 0xFFu);
		out[4 * i + 2] = (uint8_t)((values[i] >> 16) & 0xFFu);
		out[4 * i + 3] = (uint8_t)(values[i] >> 24);
	}
}

static lft_tiff_entry rationals(uint32_t tag, const uint8_t bytes[24])
{
	lft_tiff_entry e;
	memset(&e, 0, sizeof e);
	e.tag = tag;
	e.type = LFT_TIFF_RATIONAL;
	e.count = 3;
	e.long_value = dd_view_u8_make(bytes, 24);
	return e;
}

/* A block a camera might write: make, model, orientation 6, an original date, f/2.8 at ISO 400, and a fix at 51.5 N,
   7.5' W. */
static void build_block(lft_buf* tiff, uint8_t latitude[24], uint8_t longitude[24])
{
	lft_tiff_entry ifd0[3];
	lft_tiff_entry exif[3];
	lft_tiff_entry gps[4];
	lft_tiff_entries a;
	lft_tiff_entries e;
	lft_tiff_entries g;

	put_rationals(latitude, 51, 30, 0);
	put_rationals(longitude, 0, 7, 30);
	ifd0[0] = lft_tag_ascii(0x010F, "Canon");
	ifd0[1] = lft_tag_ascii(0x0110, "EOS R5");
	ifd0[2] = lft_tag_short(0x0112, 6);
	exif[0] = lft_tag_rational(0x829D, 28, 10);
	exif[1] = lft_tag_short(0x8827, 400);
	exif[2] = lft_tag_ascii(0x9003, "2024:05:06 07:08:09");
	gps[0] = lft_tag_ascii(0x0001, "N");
	gps[1] = rationals(0x0002, latitude);
	gps[2] = lft_tag_ascii(0x0003, "W");
	gps[3] = rationals(0x0004, longitude);
	a.p = ifd0;
	a.len = 3;
	e.p = exif;
	e.len = 3;
	g.p = gps;
	g.len = 4;
	lft_tiff(tiff, a, e, g);
}

static void expect_fields(dd_test* t, const lf_exif_metadata* m)
{
	const lf_exif_data* d = &m->data;
	DD_EXPECT_STR(t, "Canon", lft_block_text(&m->block, d->camera_make));
	DD_EXPECT_STR(t, "EOS R5", lft_block_text(&m->block, d->camera_model));
	DD_EXPECT_EQ_U64(t, 1, d->has_orientation);
	DD_EXPECT_EQ_U64(t, 6, d->orientation);
	DD_EXPECT_STR(t, "2024:05:06 07:08:09", lft_block_text(&m->block, d->original.text));
	DD_EXPECT_NEAR(t, 2.8, (double)d->f_number, 0.001);
	DD_EXPECT_EQ_U64(t, 400, d->iso_speed);
	DD_EXPECT_EQ_U64(t, 1, d->has_latitude);
	DD_EXPECT_EQ_U64(t, 1, d->has_longitude);
	DD_EXPECT_NEAR(t, 51.5, d->latitude, 1e-9);
	DD_EXPECT_NEAR(t, -0.125, d->longitude, 1e-9);
}

static void read_fields(dd_test* t)
{
	lft_buf tiff;
	uint8_t latitude[24];
	uint8_t longitude[24];
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_exif_metadata* m = NULL;

	lft_buf_init(&tiff, t->alloc);
	build_block(&tiff, latitude, longitude);
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &tiff) && DD_EXPECT_OK(t, lf_read_exif(lft_buf_view(&tiff), &scratch, &pack, &m, NULL)))
	{
		DD_EXPECT_EQ_U64(t, LF_EXIF_METADATA_MAGIC, m->block.magic);
		DD_EXPECT(t, pack.allocated);
		expect_fields(t, m);
		dd_block_free(&m->block, t->alloc);
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	lft_buf_free(&tiff);
}

static void read_into_buffer(dd_test* t)
{
	lft_buf tiff;
	uint8_t latitude[24];
	uint8_t longitude[24];
	dd_arena scratch;
	uint64_t small[4];
	uint64_t memory[256];
	dd_pack pack;
	const lf_exif_metadata* m = NULL;

	lft_buf_init(&tiff, t->alloc);
	build_block(&tiff, latitude, longitude);
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &tiff))
	{
		pack = dd_pack_into(dd_slice_u8_make((uint8_t*)small, sizeof small));
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_read_exif(lft_buf_view(&tiff), &scratch, &pack, &m, NULL));
		DD_EXPECT(t, m == NULL);
		DD_EXPECT(t, pack.needed > sizeof small && pack.needed <= sizeof memory);

		pack = dd_pack_into(dd_slice_u8_make((uint8_t*)memory, sizeof memory));
		if (DD_EXPECT_OK(t, lf_read_exif(lft_buf_view(&tiff), &scratch, &pack, &m, NULL)))
		{
			DD_EXPECT(t, !pack.allocated);
			DD_EXPECT(t, (const void*)m == (const void*)memory);
			expect_fields(t, m);
		}
	}
	dd_arena_free(&scratch);
	lft_buf_free(&tiff);
}

static dd_status read_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const lft_buf* tiff = (const lft_buf*)ctx;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(alloc);
	const lf_exif_metadata* m = NULL;
	dd_status status;

	(void)t;
	dd_arena_init_growable(&scratch, alloc, 1024);
	status = lf_read_exif(lft_buf_view(tiff), &scratch, &pack, &m, NULL);
	dd_arena_free(&scratch);
	if (status == DD_OK)
	{
		dd_block_free(&m->block, alloc);
	}
	return status;
}

static void read_refuse_each(dd_test* t)
{
	lft_buf tiff;
	uint8_t latitude[24];
	uint8_t longitude[24];

	lft_buf_init(&tiff, t->alloc);
	build_block(&tiff, latitude, longitude);
	if (lft_buf_ok(t, &tiff))
	{
		dd_test_refuse_each(t, read_with, &tiff);
	}
	lft_buf_free(&tiff);
}

static void not_tiff_reads_empty(dd_test* t)
{
	static const uint8_t bytes[] = {'n', 'o', 't', ' ', 'T', 'I', 'F', 'F'};
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_exif_metadata* m = NULL;

	lft_scratch_init(&scratch, t);
	if (DD_EXPECT_OK(t, lf_read_exif(dd_view_u8_make(bytes, sizeof bytes), &scratch, &pack, &m, NULL)))
	{
		DD_EXPECT_EQ_U64(t, 0, m->data.has_orientation);
		DD_EXPECT_EQ_U64(t, 0, lft_block_text(&m->block, m->data.camera_make).len);
		dd_block_free(&m->block, t->alloc);
	}
	dd_arena_free(&scratch);
}

static void make_round_trip(dd_test* t)
{
	lf_exif_fields fields;
	dd_arena scratch;
	size_t size = 0;
	uint8_t* block;

	memset(&fields, 0, sizeof fields);
	fields.has_orientation = true;
	fields.orientation = 3;
	fields.has_f_number = true;
	fields.f_number = 4.0;
	fields.has_iso_speed = true;
	fields.iso_speed = 200;
	fields.camera_make = dd_string_cstr("Nikon");
	fields.camera_model = dd_string_cstr("Z 8");
	fields.original = dd_string_cstr("2023:01:02 03:04:05");
	lft_scratch_init(&scratch, t);

	/* An empty buffer sizes the block. */
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_make_exif(&fields, &scratch, dd_slice_u8_make(NULL, 0), &size, NULL));
	DD_EXPECT(t, size > 8);
	block = (uint8_t*)dd_alloc(t->alloc, size);
	if (DD_EXPECT(t, block != NULL))
	{
		size_t written = 0;
		dd_pack pack = dd_pack_alloc(t->alloc);
		const lf_exif_metadata* m = NULL;

		if (DD_EXPECT_OK(t, lf_make_exif(&fields, &scratch, dd_slice_u8_make(block, size), &written, NULL)))
		{
			DD_EXPECT_EQ_U64(t, size, written);
			DD_EXPECT(t, block[0] == 'I' && block[1] == 'I');
			if (DD_EXPECT_OK(t, lf_read_exif(dd_view_u8_make(block, written), &scratch, &pack, &m, NULL)))
			{
				DD_EXPECT_STR(t, "Nikon", lft_block_text(&m->block, m->data.camera_make));
				DD_EXPECT_STR(t, "Z 8", lft_block_text(&m->block, m->data.camera_model));
				DD_EXPECT_EQ_U64(t, 3, m->data.orientation);
				DD_EXPECT_NEAR(t, 4.0, (double)m->data.f_number, 0.001);
				DD_EXPECT_EQ_U64(t, 200, m->data.iso_speed);
				DD_EXPECT_STR(t, "2023:01:02 03:04:05", lft_block_text(&m->block, m->data.original.text));
				dd_block_free(&m->block, t->alloc);
			}
		}
		dd_free(t->alloc, block, size);
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
}

static void set_numbers_in_place(dd_test* t)
{
	lft_buf tiff;
	uint8_t latitude[24];
	uint8_t longitude[24];
	lf_exif_number numbers[2];
	lf_exif_number_list list;
	lf_exif_summary summary;

	lft_buf_init(&tiff, t->alloc);
	build_block(&tiff, latitude, longitude);
	if (lft_buf_ok(t, &tiff))
	{
		const size_t length = tiff.len;
		numbers[0].directory = LF_EXIF_DIRECTORY_PRIMARY;
		numbers[0].tag = 0x0112;
		numbers[0].value = 8;
		/* A tag the block does not hold is not added. */
		numbers[1].directory = LF_EXIF_DIRECTORY_PRIMARY;
		numbers[1].tag = 0x0103;
		numbers[1].value = 6;
		list.p = numbers;
		list.len = 2;
		DD_EXPECT_EQ_U64(t, 1, lf_set_exif_numbers(dd_slice_u8_make(tiff.p, tiff.len), list));
		DD_EXPECT_EQ_U64(t, length, tiff.len);
		summary = lf_summarize_exif(lft_buf_view(&tiff));
		DD_EXPECT(t, summary.has_orientation);
		DD_EXPECT_EQ_U64(t, 8, summary.orientation);
	}
	lft_buf_free(&tiff);
}

static void summary_of_block(dd_test* t)
{
	lft_buf tiff;
	uint8_t latitude[24];
	uint8_t longitude[24];
	lf_exif_summary summary;

	lft_buf_init(&tiff, t->alloc);
	build_block(&tiff, latitude, longitude);
	if (lft_buf_ok(t, &tiff))
	{
		summary = lf_summarize_exif(lft_buf_view(&tiff));
		DD_EXPECT(t, summary.has_orientation);
		DD_EXPECT_EQ_U64(t, 6, summary.orientation);
		DD_EXPECT(t, lf_byte_range_empty(summary.thumbnail));
		summary = lf_summarize_exif(dd_view_u8_make(tiff.p, 6));
		DD_EXPECT(t, !summary.has_orientation);
	}
	lft_buf_free(&tiff);
}

static void listing(dd_test* t)
{
	lft_buf tiff;
	uint8_t latitude[24];
	uint8_t longitude[24];
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_exif_listing* l = NULL;

	lft_buf_init(&tiff, t->alloc);
	build_block(&tiff, latitude, longitude);
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &tiff) && DD_EXPECT_OK(t, lf_list_exif(lft_buf_view(&tiff), NULL, &scratch, &pack, &l, NULL)))
	{
		const lf_exif_listing_directory_list dirs = lf_exif_listing_directories(l);
		DD_EXPECT_EQ_U64(t, 1, l->little_endian);
		if (DD_EXPECT_EQ_U64(t, 3, dirs.len))
		{
			const lf_exif_listing_entry_list ifd0 = lf_exif_directory_entries(l, &dirs.p[0]);
			DD_EXPECT_EQ_U64(t, LF_EXIF_DIRECTORY_PRIMARY, dirs.p[0].directory);
			DD_EXPECT_EQ_U64(t, LF_EXIF_DIRECTORY_EXIF, dirs.p[1].directory);
			DD_EXPECT_EQ_U64(t, LF_EXIF_DIRECTORY_GPS, dirs.p[2].directory);
			if (DD_EXPECT(t, ifd0.len >= 3))
			{
				DD_EXPECT_EQ_U64(t, 0x010F, ifd0.p[0].tag);
				DD_EXPECT_STR(t, "Make", lft_block_text(&l->block, ifd0.p[0].name));
				DD_EXPECT_STR(t, "Canon", lft_block_text(&l->block, ifd0.p[0].value));
				DD_EXPECT_EQ_U64(t, LFT_TIFF_ASCII, ifd0.p[0].type);
			}
		}
		dd_block_free(&l->block, t->alloc);
	}
	dd_arena_free(&scratch);
	lft_buf_free(&tiff);
}

static void type_names(dd_test* t)
{
	DD_EXPECT_STR(t, "Short", lf_exif_type_name(3));
	DD_EXPECT_STR(t, "Rational", lf_exif_type_name(5));
	DD_EXPECT_STR(t, "ASCII", lf_exif_type_name(2));
	DD_EXPECT_EQ_U64(t, 0, lf_exif_type_name(99).len);
}

/* ---- EXIF blocks laid out entry by entry, in both byte orders, so every value the reader reports is one a test put
   there.
   ---------------------------------------------------------------------------------------------- */

enum
{
	TYPE_BYTE = 1,
	TYPE_ASCII = 2,
	TYPE_SHORT = 3,
	TYPE_LONG = 4,
	TYPE_RATIONAL = 5,
	TYPE_UNDEFINED = 7,
	TYPE_SRATIONAL = 10
};

/* One directory entry: its value as bytes already in the block's byte order, or the index of another directory, whose
   offset becomes the value. */
typedef struct tb_field
{
	uint32_t tag;
	uint32_t type;
	uint32_t count;
	dd_view_u8 value;
	int32_t directory;
} tb_field;

typedef struct tb_dir
{
	const tb_field* p;
	size_t len;
} tb_dir;

static dd_view_u8 tb_u16(bool little, uint32_t v)
{
	return little ? lft_le16(v) : lft_be16(v);
}

static dd_view_u8 tb_u32(bool little, uint32_t v)
{
	return little ? lft_le32(v) : lft_be32(v);
}

/* n rationals, each a numerator then a denominator. */
static dd_view_u8 tb_rationals(bool little, const uint32_t* parts, size_t n)
{
	lft_buf out = lft_builder();
	size_t i;
	for (i = 0; i < n * 2; ++i)
	{
		lft_put(&out, tb_u32(little, parts[i]));
	}
	return lft_buf_view(&out);
}

static dd_view_u8 tb_shorts(bool little, const uint32_t* values, size_t n)
{
	lft_buf out = lft_builder();
	size_t i;
	for (i = 0; i < n; ++i)
	{
		lft_put(&out, tb_u16(little, values[i]));
	}
	return lft_buf_view(&out);
}

static tb_field tb_raw(uint32_t tag, uint32_t type, uint32_t count, dd_view_u8 value)
{
	tb_field f;
	f.tag = tag;
	f.type = type;
	f.count = count;
	f.value = value;
	f.directory = -1;
	return f;
}

/* The value padded to the four bytes an entry holds. */
static dd_view_u8 tb_padded(dd_view_u8 v)
{
	return v.len < 4 ? lft_cat(2, v, lft_zeros(4 - v.len)) : v;
}

static tb_field tb_short(bool little, uint32_t tag, uint32_t v)
{
	return tb_raw(tag, TYPE_SHORT, 1, tb_padded(tb_u16(little, v)));
}

static tb_field tb_rational(bool little, uint32_t tag, uint32_t n, uint32_t d, uint32_t type)
{
	const uint32_t parts[2] = {n, d};
	return tb_raw(tag, type, 1, tb_rationals(little, parts, 1));
}

static tb_field tb_ascii_of(uint32_t tag, dd_view_u8 text)
{
	const dd_view_u8 value = lft_cat(2, text, lft_zeros(1));
	return tb_raw(tag, TYPE_ASCII, (uint32_t)value.len, tb_padded(value));
}

static tb_field tb_ascii(uint32_t tag, const char* text)
{
	return tb_ascii_of(tag, lft_str(text));
}

static tb_field tb_bytes(uint32_t tag, uint32_t type, dd_view_u8 data)
{
	return tb_raw(tag, type, (uint32_t)data.len, tb_padded(data));
}

/* An entry whose value is the offset of another directory. */
static tb_field tb_link(uint32_t tag, uint32_t type, uint32_t count, int32_t directory)
{
	tb_field f = tb_raw(tag, type, count, dd_view_u8_make(NULL, 0));
	f.directory = directory;
	return f;
}

static tb_field tb_pointer(uint32_t tag, int32_t directory)
{
	return tb_link(tag, TYPE_LONG, 1, directory);
}

/* A TIFF stream: the header, then each directory followed by the values too large for its entries, and sixteen bytes of
   room past the last value, as a real block has. Directory 0 is IFD0; ifd1 names the directory IFD0 links to, or is
   -1. */
static dd_view_u8 tb_build(bool little, const tb_dir* dirs, size_t count, int32_t ifd1)
{
	uint32_t offsets[8] = {0};
	uint32_t pos = 8;
	lft_buf out = lft_builder();
	size_t i;
	size_t k;

	if (count > 8)
	{
		count = 8;
	}
	for (i = 0; i < count; ++i)
	{
		offsets[i] = pos;
		pos += (uint32_t)(2 + 12 * dirs[i].len + 4);
		for (k = 0; k < dirs[i].len; ++k)
		{
			const tb_field* f = &dirs[i].p[k];
			if (f->directory < 0 && f->value.len > 4)
			{
				pos += (uint32_t)((f->value.len + 1) & ~(size_t)1);
			}
		}
	}

	lft_put_text(&out, little ? "II" : "MM");
	lft_put(&out, tb_u16(little, 42));
	lft_put(&out, tb_u32(little, 8));
	for (i = 0; i < count; ++i)
	{
		uint32_t data = (uint32_t)(offsets[i] + 2 + 12 * dirs[i].len + 4);
		lft_buf tail = lft_builder();

		lft_put(&out, tb_u16(little, (uint32_t)dirs[i].len));
		for (k = 0; k < dirs[i].len; ++k)
		{
			const tb_field* f = &dirs[i].p[k];
			lft_put(&out, tb_u16(little, f->tag));
			lft_put(&out, tb_u16(little, f->type));
			lft_put(&out, tb_u32(little, f->count));
			if (f->directory >= 0)
			{
				lft_put(&out, tb_u32(little, (size_t)f->directory < count ? offsets[f->directory] : 0));
			}
			else if (f->value.len <= 4)
			{
				lft_put(&out, f->value);
			}
			else
			{
				lft_put(&out, tb_u32(little, data));
				lft_put(&tail, f->value);
				if ((f->value.len & 1) != 0)
				{
					lft_put_u8(&tail, 0);
				}
				data += (uint32_t)((f->value.len + 1) & ~(size_t)1);
			}
		}
		lft_put(&out, tb_u32(little, i == 0 && ifd1 > 0 && (size_t)ifd1 < count ? offsets[ifd1] : 0));
		lft_put(&out, lft_buf_view(&tail));
	}
	lft_put_zeros(&out, 16);
	return lft_buf_view(&out);
}

static dd_view_u8 tb_build1(bool little, const tb_field* a, size_t na)
{
	tb_dir dirs[1];
	dirs[0].p = a;
	dirs[0].len = na;
	return tb_build(little, dirs, 1, -1);
}

static dd_view_u8 tb_build2(bool little, const tb_field* a, size_t na, const tb_field* b, size_t nb, int32_t ifd1)
{
	tb_dir dirs[2];
	dirs[0].p = a;
	dirs[0].len = na;
	dirs[1].p = b;
	dirs[1].len = nb;
	return tb_build(little, dirs, 2, ifd1);
}

static dd_view_u8 tb_build3(bool little, const tb_field* a, size_t na, const tb_field* b, size_t nb, const tb_field* c,
                            size_t nc, int32_t ifd1)
{
	tb_dir dirs[3];
	dirs[0].p = a;
	dirs[0].len = na;
	dirs[1].p = b;
	dirs[1].len = nb;
	dirs[2].p = c;
	dirs[2].len = nc;
	return tb_build(little, dirs, 3, ifd1);
}

/* Text as UTF-16 in either byte order, by libfiles' own conversion, and its NUL when terminated. */
static dd_view_u8 tb_utf16(const char* text, bool little, bool terminated)
{
	const dd_view_u8 le = lft_cat(2, lft_utf16le(text), lft_zeros(terminated ? 2 : 0));
	dd_slice_u8 out;
	size_t i;

	if (little)
	{
		return le;
	}
	out = lft_dup(le);
	for (i = 0; i + 1 < out.len; i += 2)
	{
		const uint8_t low = out.p[i];
		out.p[i] = out.p[i + 1];
		out.p[i + 1] = low;
	}
	return lft_view(out);
}

static bool close_to(double a, double b)
{
	return fabs(a - b) < 1e-6;
}

/* What a call gives in place of a result it could not make, the test failed: nothing, never null. */
static const lf_exif_metadata no_exif = {0};
static const lf_exif_listing no_listing = {0};
static const lf_scan_parts no_scan = {0};
static const lf_properties_result no_properties = {0};

/* The EXIF block a TIFF stream reads as, packed into the test's arena. */
static const lf_exif_metadata* exif_of(dd_test* t, dd_view_u8 tiff)
{
	dd_pack pack = lft_pack();
	const lf_exif_metadata* out = NULL;
	return DD_EXPECT_OK(t, lf_read_exif(tiff, lft_scratch(), &pack, &out, NULL)) && out != NULL ? out : &no_exif;
}

static const lf_exif_listing* listing_of(dd_test* t, dd_view_u8 block, const lf_exif_listing_options* options)
{
	dd_pack pack = lft_pack();
	const lf_exif_listing* out = NULL;
	return DD_EXPECT_OK(t, lf_list_exif(block, options, lft_scratch(), &pack, &out, NULL)) && out != NULL ? out
	                                                                                                      : &no_listing;
}

static const lf_scan_parts* packed_scan(dd_test* t, const dd_file_reader* file)
{
	dd_pack pack = lft_pack();
	const lf_scan_parts* out = NULL;
	return DD_EXPECT_OK(t, lf_scan_pack(file, NULL, lft_scratch(), &pack, &out, NULL)) && out != NULL ? out : &no_scan;
}

static const lf_properties_result* properties_of_exif(dd_test* t, const lf_exif_metadata* exif)
{
	dd_pack pack = lft_pack();
	const lf_properties_result* out = NULL;
	return DD_EXPECT_OK(t, lf_properties_from_exif(exif, lft_scratch(), &pack, &out, NULL)) && out != NULL
	           ? out
	           : &no_properties;
}

static const lf_properties_result* properties_of_scan(dd_test* t, const lf_scan_parts* scanned)
{
	dd_pack pack = lft_pack();
	const lf_properties_result* out = NULL;
	return DD_EXPECT_OK(t, lf_properties_from_scan_exif(scanned, lft_scratch(), &pack, &out, NULL)) && out != NULL
	           ? out
	           : &no_properties;
}

/* The TIFF stream the library writes for these fields: sized, then written into the test's arena. */
static dd_view_u8 encoded(dd_test* t, const lf_exif_fields* fields)
{
	size_t size = 0;
	dd_slice_u8 out;
	(void)lf_make_exif(fields, lft_scratch(), dd_slice_u8_make(NULL, 0), &size, NULL);
	out = dd_arena_bytes(lft_arena(), size);
	if (!DD_EXPECT_OK(t, lf_make_exif(fields, lft_scratch(), out, &size, NULL)))
	{
		return dd_view_u8_make(NULL, 0);
	}
	return lft_view(out);
}

/* Whether an EXIF summary and a block's EXIF agree on the orientation: both absent, or both present and equal. */
static bool same_orientation(lf_exif_summary summary, const lf_exif_data* data)
{
	return summary.has_orientation ? data->has_orientation != 0 && summary.orientation == data->orientation
	                               : data->has_orientation == 0;
}

static bool text_is(const dd_block* b, dd_ref ref, const char* expected)
{
	return dd_string_eq(lft_block_text(b, ref), dd_string_cstr(expected));
}

static void exif_reads_the_camera_the_exposure_and_the_dates_in_both_byte_orders(dd_test* t)
{
	int order;

	lft_begin(t);
	for (order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		const tb_field ifd0[] = {
			tb_ascii(0x010E, "  A harbour  "),
			tb_ascii(0x010F, "Canon"),
			tb_ascii(0x0110, "EOS R5"),
			tb_short(little, 0x0112, 6),
			tb_ascii(0x0131, "Firmware 1.8"),
			tb_ascii(0x0132, "2024:05:06 07:08:09"),
			tb_ascii(0x013B, "Ansel"),
			tb_ascii(0x8298, "(c) Ansel"),
			tb_pointer(0x8769, 1),
		};
		const tb_field exif[] = {
			tb_rational(little, 0x829A, 1, 250, TYPE_SRATIONAL),
			tb_rational(little, 0x829D, 28, 10, TYPE_RATIONAL),
			tb_short(little, 0x8827, 400),
			tb_ascii(0x9003, "2024:05:06 07:08:00 "),
			tb_ascii(0x9011, "+02:00"),
			tb_ascii(0x9291, "125"),
			tb_rational(little, 0x920A, 50, 1, TYPE_RATIONAL),
			tb_short(little, 0xA405, 75),
			tb_ascii(0xA434, "RF 50mm F1.8"),
		};
		const lf_exif_metadata* m = exif_of(t, tb_build2(little, ifd0, sizeof ifd0 / sizeof ifd0[0], exif,
		                                                 sizeof exif / sizeof exif[0], -1));
		const dd_block* b = &m->block;

		DD_EXPECT(t, m->data.has_orientation && m->data.orientation == 6);
		DD_EXPECT_STR(t, "Canon", lft_block_text(b, m->data.camera_make));
		DD_EXPECT_STR(t, "EOS R5", lft_block_text(b, m->data.camera_model));
		DD_EXPECT_STR(t, "A harbour", lft_block_text(b, m->data.description));
		DD_EXPECT_STR(t, "Firmware 1.8", lft_block_text(b, m->data.software));
		DD_EXPECT_STR(t, "Ansel", lft_block_text(b, m->data.artist));
		DD_EXPECT_STR(t, "(c) Ansel", lft_block_text(b, m->data.copyright));
		DD_EXPECT_STR(t, "RF 50mm F1.8", lft_block_text(b, m->data.lens));
		DD_EXPECT(t, close_to((double)m->data.exposure_time, 1.0 / 250));
		DD_EXPECT(t, close_to((double)m->data.f_number, 2.8));
		DD_EXPECT_EQ_U64(t, 400, m->data.iso_speed);
		DD_EXPECT(t, close_to((double)m->data.focal_length, 50.0));
		DD_EXPECT_EQ_U64(t, 75, m->data.focal_length_35mm);
		DD_EXPECT_STR(t, "2024:05:06 07:08:09", lft_block_text(b, m->data.modified.text));
		DD_EXPECT_STR(t, "2024:05:06 07:08:00", lft_block_text(b, m->data.original.text));
		DD_EXPECT_STR(t, "+02:00", lft_block_text(b, m->data.original.offset));
		DD_EXPECT_STR(t, "125", lft_block_text(b, m->data.original.sub_second));
		DD_EXPECT_EQ_U64(t, 0, lft_block_text(b, m->data.digitized.text).len);
		DD_EXPECT(t, !m->data.has_latitude);
	}
	lft_end(t);
}

static void tiff_scan_reads_camera_exposure_and_dates_without_reading_image_data(dd_test* t)
{
	int order;

	lft_begin(t);
	for (order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		const tb_field ifd0[] = {
			tb_short(little, 0x0100, 640), tb_short(little, 0x0101, 480), tb_ascii(0x010F, "Canon"),
			tb_ascii(0x0110, "EOS R5"),    tb_short(little, 0x0112, 6),   tb_ascii(0x0132, "2024:05:06 07:08:09"),
			tb_pointer(0x8769, 1),
		};
		const tb_field exif[] = {
			tb_rational(little, 0x829A, 1, 250, TYPE_RATIONAL),
			tb_rational(little, 0x829D, 28, 10, TYPE_RATIONAL),
			tb_short(little, 0x8827, 400),
			tb_ascii(0x9003, "2024:05:06 07:08:00"),
			tb_ascii(0x9004, "2024:05:06 07:08:01"),
			tb_ascii(0x9011, "+02:00"),
			tb_ascii(0x9291, "125"),
			tb_ascii(0xA434, "RF 50mm F1.8"),
		};
		const dd_view_u8 built = tb_build2(little, ifd0, sizeof ifd0 / sizeof ifd0[0], exif,
		                                   sizeof exif / sizeof exif[0], -1);
		const dd_view_u8 data = lft_cat(2, built, lft_fill(2u * 1024u * 1024u - built.len, 0xAA));
		lft_counting_file source;
		const lf_scan_parts* result;
		const lf_scan_parts* in_memory;
		const lf_exif_data* m;
		const dd_block* b;

		lft_counting_file_init(&source, data);
		result = packed_scan(t, &source.reader);
		m = &result->tiff_metadata;
		b = &result->block;
		DD_EXPECT(t, lf_scan_has(&result->record, LF_SCAN_SUCCESS));
		DD_EXPECT_EQ_U64(t, 640, result->record.width);
		DD_EXPECT_EQ_U64(t, 480, result->record.height);
		DD_EXPECT(t, lf_scan_has(&result->record, LF_SCAN_TIFF_METADATA));
		DD_EXPECT(t, m->has_orientation && m->orientation == 6);
		DD_EXPECT_STR(t, "Canon", lft_block_text(b, m->camera_make));
		DD_EXPECT_STR(t, "EOS R5", lft_block_text(b, m->camera_model));
		DD_EXPECT_STR(t, "RF 50mm F1.8", lft_block_text(b, m->lens));
		DD_EXPECT(t, close_to((double)m->exposure_time, 1.0 / 250));
		DD_EXPECT(t, close_to((double)m->f_number, 2.8));
		DD_EXPECT_EQ_U64(t, 400, m->iso_speed);
		DD_EXPECT_STR(t, "2024:05:06 07:08:00", lft_block_text(b, m->original.text));
		DD_EXPECT_STR(t, "+02:00", lft_block_text(b, m->original.offset));
		DD_EXPECT_STR(t, "125", lft_block_text(b, m->original.sub_second));
		DD_EXPECT_STR(t, "2024:05:06 07:08:01", lft_block_text(b, m->digitized.text));
		DD_EXPECT_STR(t, "2024:05:06 07:08:09", lft_block_text(b, m->modified.text));
		DD_EXPECT(t, !lf_locator_present(&result->record.parts[LF_PART_EXIF]));
		DD_EXPECT_EQ_U64(t, 1, source.reads);
		DD_EXPECT_EQ_U64(t, LF_FILE_BLOCK_SIZE, source.returned);

		in_memory = packed_scan(t, lft_reader(data));
		DD_EXPECT_BYTES(t, dd_string_bytes(lft_block_text(b, m->camera_model)),
		                dd_string_bytes(lft_block_text(&in_memory->block, in_memory->tiff_metadata.camera_model)));
		DD_EXPECT_BYTES(t, dd_string_bytes(lft_block_text(b, m->original.text)),
		                dd_string_bytes(lft_block_text(&in_memory->block, in_memory->tiff_metadata.original.text)));
	}
	lft_end(t);
}

static void
a_scan_s_tiff_directories_give_the_properties_their_exif_block_gives_and_a_jpeg_s_scan_reads_none_of_its_exif(
	dd_test* t)
{
	dd_pack pack;
	const lf_properties_result* refused = NULL;
	int order;

	lft_begin(t);
	for (order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		const tb_field ifd0[] = {
			tb_short(little, 0x0100, 640), tb_short(little, 0x0101, 480), tb_ascii(0x010F, "Canon"),
			tb_ascii(0x0110, "EOS R5"),    tb_short(little, 0x0112, 6),   tb_ascii(0x0132, "2024:05:06 07:08:09"),
			tb_pointer(0x8769, 1),
		};
		const tb_field exif[] = {
			tb_rational(little, 0x829A, 1, 250, TYPE_RATIONAL),
			tb_ascii(0x9003, "2024:05:06 07:08:00"),
			tb_ascii(0xA434, "RF 50mm F1.8"),
		};
		const dd_view_u8 data = tb_build2(little, ifd0, sizeof ifd0 / sizeof ifd0[0], exif,
		                                  sizeof exif / sizeof exif[0], -1);
		const lf_scan_parts* scanned = packed_scan(t, lft_reader(data));
		const lf_properties_result* props;
		const lf_properties_result* expected;
		lft_segment app1;
		const lf_scan_parts* jpeg_scan;
		const lf_properties_result* none;

		DD_EXPECT(t, lf_scan_has(&scanned->record, LF_SCAN_TIFF_METADATA));
		props = properties_of_scan(t, scanned);
		/* The same directories, read as an EXIF block of their own. */
		expected = properties_of_exif(t, exif_of(t, data));

		DD_EXPECT_STR(t, "Canon", lft_block_text(&props->block, props->values.camera_make));
		DD_EXPECT_STR(t, "EOS R5", lft_block_text(&props->block, props->values.camera_model));
		DD_EXPECT_STR(t, "RF 50mm F1.8", lft_block_text(&props->block, props->values.lens));
		DD_EXPECT(t, props->values.has_orientation != 0 && props->values.orientation == 6);
		DD_EXPECT_BYTES(t, dd_string_bytes(lft_block_text(&expected->block, expected->values.camera_model)),
		                dd_string_bytes(lft_block_text(&props->block, props->values.camera_model)));
		DD_EXPECT_EQ_U64(t, expected->values.stated, props->values.stated);
		DD_EXPECT_EQ_U64(t, expected->values.joined, props->values.joined);

		/* The same directories in a JPEG's EXIF segment: a scan of a JPEG holds that EXIF as a part, not as
		   directories. */
		app1.marker = 0xE1;
		app1.payload = lft_cat(2, lft_lit("Exif\0\0", 6), data);
		jpeg_scan = packed_scan(t, lft_reader(lft_jpeg_of(&app1, 1, 0x22)));
		DD_EXPECT(t, !lf_scan_has(&jpeg_scan->record, LF_SCAN_TIFF_METADATA));
		none = properties_of_scan(t, jpeg_scan);
		DD_EXPECT_EQ_U64(t, 0, none->values.stated);
		DD_EXPECT_EQ_U64(t, 0, lft_block_text(&none->block, none->values.camera_make).len);
		DD_EXPECT_EQ_U64(t, 0, none->values.has_orientation);
	}

	pack = lft_pack();
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_properties_from_scan_exif(NULL, lft_scratch(), &pack, &refused, NULL));
	DD_EXPECT(t, refused == NULL);
	lft_end(t);
}

static void tiff_scan_bounds_metadata_values_and_keeps_readable_fields(dd_test* t)
{
	lft_counting_file source;
	const lf_scan_parts* result;

	lft_begin(t);
	{
		const tb_field ifd0[] = {
			tb_short(true, 0x0100, 640), tb_short(true, 0x0101, 480),
			tb_ascii(0x010F, "Canon"),   tb_ascii_of(0x0110, lft_fill(64u * 1024u, 'x')),
			tb_short(true, 0x0112, 6),
		};
		lft_counting_file_init(&source, tb_build1(true, ifd0, sizeof ifd0 / sizeof ifd0[0]));
	}
	result = packed_scan(t, &source.reader);
	DD_EXPECT(t, lf_scan_has(&result->record, LF_SCAN_SUCCESS));
	DD_EXPECT_STATUS(t, DD_OK, dd_status_from_u32(result->record.status));
	DD_EXPECT_EQ_U64(t, 0, lf_short_text_string(&result->record.error).len);
	DD_EXPECT_STR(t, "Canon", lft_block_text(&result->block, result->tiff_metadata.camera_make));
	DD_EXPECT_EQ_U64(t, 0, lft_block_text(&result->block, result->tiff_metadata.camera_model).len);
	DD_EXPECT(t, lf_scan_has(&result->record, LF_SCAN_HAS_ORIENTATION) && result->record.orientation == 6);
	DD_EXPECT_EQ_U64(t, 1, source.reads);
	DD_EXPECT_EQ_U64(t, LF_FILE_BLOCK_SIZE, source.returned);
	lft_end(t);
}

static void exif_decodes_text_however_a_camera_or_windows_wrote_it(dd_test* t)
{
	int order;

	lft_begin(t);
	for (order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		const dd_view_u8 ascii_comment = lft_cat(2, lft_lit("ASCII\0\0\0", 8), lft_lit("  shot at dawn\0\0", 16));
		const dd_view_u8 unicode_comment = lft_cat(2, lft_lit("UNICODE\0", 8),
		                                           tb_utf16("caf\xC3\xA9 \xF0\x9F\x98\x80", little, false));
		/* XP tags are UTF-16LE whatever the block's order: an UNDEFINED one is recognised from its zero bytes, and a
		   BYTE one - as Windows writes them - is read as UTF-16LE to its NUL. */
		const tb_field ifd0[] = {
			tb_bytes(0x9C9B, TYPE_UNDEFINED, tb_utf16("Title", true, true)),
			tb_bytes(0x9C9E, TYPE_BYTE, tb_utf16("Keywords", true, true)),
			tb_pointer(0x8769, 1),
		};
		const tb_field exif[] = {tb_bytes(0x9286, TYPE_UNDEFINED, ascii_comment)};
		const tb_field pointer_only[] = {tb_pointer(0x8769, 1)};
		const tb_field unicode_exif[] = {tb_bytes(0x9286, TYPE_UNDEFINED, unicode_comment)};
		const lf_exif_metadata* m = exif_of(t, tb_build2(little, ifd0, 3, exif, 1, -1));
		const lf_exif_metadata* u = exif_of(t, tb_build2(little, pointer_only, 1, unicode_exif, 1, -1));

		DD_EXPECT_STR(t, "shot at dawn", lft_block_text(&m->block, m->data.comment));
		DD_EXPECT_STR(t, "Title", lft_block_text(&m->block, m->data.title));
		DD_EXPECT_STR(t, "Keywords", lft_block_text(&m->block, m->data.keywords));
		DD_EXPECT_STR(t, "caf\xC3\xA9 \xF0\x9F\x98\x80", lft_block_text(&u->block, u->data.comment));
	}

	/* Samsung's binary records and control characters read as empty; bytes that are neither UTF-8 nor UTF-16 read as
	   "?"; a number where text belongs reads as "?". */
	{
		const tb_field junk[] = {
			tb_bytes(0x010F, TYPE_ASCII, lft_u8s(8, 0x12, 0xF8, 0x0F, 0x3B, 1, 2, 3, 4)),
			tb_bytes(0x0110, TYPE_ASCII, lft_u8s(4, 'a', 1, 'b', 0)),
			tb_bytes(0x0131, TYPE_ASCII, lft_u8s(6, 0xC0, 0x80, 0xC1, 0x81, 0xF8, 0x41)),
			tb_short(true, 0x013B, 5),
		};
		const lf_exif_metadata* j = exif_of(t, tb_build1(true, junk, 4));
		DD_EXPECT_EQ_U64(t, 0, lft_block_text(&j->block, j->data.camera_make).len);
		DD_EXPECT_EQ_U64(t, 0, lft_block_text(&j->block, j->data.camera_model).len);
		DD_EXPECT_STR(t, "?", lft_block_text(&j->block, j->data.software));
		DD_EXPECT_STR(t, "?", lft_block_text(&j->block, j->data.artist));
	}
	lft_end(t);
}

static void exif_takes_a_tag_s_fallbacks_only_when_the_tag_itself_is_missing(dd_test* t)
{
	lft_begin(t);
	{
		/* APEX aperture 5 is f/5.66 and shutter speed 8 is 1/256 s; XPAuthor, XPSubject and XPComment stand in for the
		   tags Windows did not write. */
		const tb_field ifd0[] = {
			tb_bytes(0x9C9C, TYPE_UNDEFINED, tb_utf16("xp comment", true, true)),
			tb_bytes(0x9C9D, TYPE_UNDEFINED, tb_utf16("xp author", true, true)),
			tb_bytes(0x9C9F, TYPE_UNDEFINED, tb_utf16("xp subject", true, true)),
			tb_pointer(0x8769, 1),
		};
		const tb_field exif[] = {
			tb_rational(true, 0x9201, 8, 1, TYPE_SRATIONAL),
			tb_rational(true, 0x9202, 5, 1, TYPE_RATIONAL),
		};
		const lf_exif_metadata* m = exif_of(t, tb_build2(true, ifd0, 4, exif, 2, -1));
		DD_EXPECT(t, close_to((double)m->data.f_number, exp(log(2.0) * 5 / 2)));
		DD_EXPECT(t, close_to((double)m->data.exposure_time, 1.0 / 256));
		DD_EXPECT_STR(t, "xp author", lft_block_text(&m->block, m->data.artist));
		DD_EXPECT_STR(t, "xp subject", lft_block_text(&m->block, m->data.description));
		DD_EXPECT_STR(t, "xp comment", lft_block_text(&m->block, m->data.comment));
		DD_EXPECT_STR(t, "xp subject", lft_block_text(&m->block, m->data.windows_subject));
		DD_EXPECT_STR(t, "xp comment", lft_block_text(&m->block, m->data.windows_comment));
	}
	{
		/* With the tags themselves, the fallbacks are not taken, and Windows' own, which Explorer shows first, are kept
		   apart. */
		const dd_view_u8 user_comment = lft_cat(2, lft_lit("UNICODE\0", 8), tb_utf16("user comment", true, false));
		const tb_field both[] = {
			tb_ascii(0x010E, "description"),
			tb_ascii(0x013B, "artist"),
			tb_pointer(0x8769, 1),
			tb_bytes(0x9C9C, TYPE_UNDEFINED, tb_utf16("xp comment", true, true)),
			tb_bytes(0x9C9D, TYPE_UNDEFINED, tb_utf16("xp author", true, true)),
			tb_bytes(0x9C9F, TYPE_UNDEFINED, tb_utf16("xp subject", true, true)),
		};
		const tb_field exposure[] = {
			tb_rational(true, 0x829A, 1, 60, TYPE_SRATIONAL),
			tb_rational(true, 0x829D, 4, 1, TYPE_RATIONAL),
			tb_rational(true, 0x9201, 8, 1, TYPE_SRATIONAL),
			tb_rational(true, 0x9202, 5, 1, TYPE_RATIONAL),
		};
		const tb_field commented[] = {tb_bytes(0x9286, TYPE_UNDEFINED, user_comment)};
		const lf_exif_metadata* n = exif_of(t, tb_build2(true, both, 6, exposure, 4, -1));
		const lf_exif_metadata* c = exif_of(t, tb_build2(true, both, 6, commented, 1, -1));

		DD_EXPECT(t, close_to((double)n->data.f_number, 4.0));
		DD_EXPECT(t, close_to((double)n->data.exposure_time, 1.0 / 60));
		DD_EXPECT_STR(t, "artist", lft_block_text(&n->block, n->data.artist));
		DD_EXPECT_STR(t, "description", lft_block_text(&n->block, n->data.description));
		DD_EXPECT_STR(t, "xp subject", lft_block_text(&n->block, n->data.windows_subject));
		DD_EXPECT_STR(t, "user comment", lft_block_text(&c->block, c->data.comment));
		DD_EXPECT_STR(t, "xp comment", lft_block_text(&c->block, c->data.windows_comment));
	}
	lft_end(t);
}

static void exif_reads_windows_rating_as_stars_or_as_a_percentage(dd_test* t)
{
	lft_begin(t);
	{
		const tb_field stars_ifd[] = {tb_short(true, 0x4746, 4)};
		const tb_field rejected_ifd[] = {tb_short(true, 0x4746, 0xFFFF)};
		const tb_field percent_ifd[] = {tb_short(true, 0x4749, 50)};
		const tb_field none_ifd[] = {tb_short(true, 0x0112, 1)};
		const lf_exif_metadata* stars = exif_of(t, tb_build1(true, stars_ifd, 1));
		const lf_exif_metadata* rejected = exif_of(t, tb_build1(true, rejected_ifd, 1));
		const lf_exif_metadata* percent = exif_of(t, tb_build1(true, percent_ifd, 1));
		const lf_exif_metadata* none = exif_of(t, tb_build1(true, none_ifd, 1));
		DD_EXPECT(t, stars->data.has_rating && stars->data.rating == 4);
		DD_EXPECT(t, rejected->data.has_rating && rejected->data.rating == -1);
		DD_EXPECT(t, percent->data.has_rating && percent->data.rating == 3);
		DD_EXPECT(t, !none->data.has_rating);
	}
	lft_end(t);
}

static void exif_reads_where_a_photograph_was_taken_and_how_high_and_fast(dd_test* t)
{
	static const uint32_t south[] = {33, 1, 51, 1, 3540, 100};
	static const uint32_t west[] = {151, 1, 12, 1, 0, 1};
	static const uint32_t when[] = {14, 1, 30, 1, 15, 1};
	static const uint32_t zero[] = {0, 1, 0, 1, 0, 1};
	static const uint32_t east[] = {36, 1, 49, 1, 0, 1};
	static const uint32_t ten[] = {10, 1, 0, 1, 0, 1};
	const tb_field gps_pointer[] = {tb_pointer(0x8825, 1)};
	int order;

	lft_begin(t);
	for (order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		const tb_field gps[] = {
			tb_ascii(0x0001, "S"),
			tb_raw(0x0002, TYPE_RATIONAL, 3, tb_rationals(little, south, 3)),
			tb_ascii(0x0003, "W"),
			tb_raw(0x0004, TYPE_RATIONAL, 3, tb_rationals(little, west, 3)),
			tb_bytes(0x0005, TYPE_BYTE, lft_u8s(1, 1)),
			tb_rational(little, 0x0006, 105, 10, TYPE_RATIONAL),
			tb_raw(0x0007, TYPE_RATIONAL, 3, tb_rationals(little, when, 3)),
			tb_ascii(0x000C, "N"),
			tb_rational(little, 0x000D, 10, 1, TYPE_RATIONAL),
			tb_ascii(0x001D, "2024:05:06"),
		};
		const tb_field pointer[] = {tb_pointer(0x8825, 1)};
		const lf_exif_metadata* m = exif_of(t, tb_build2(little, pointer, 1, gps, sizeof gps / sizeof gps[0], -1));

		DD_EXPECT(t, m->data.has_latitude && close_to(m->data.latitude, -(33 + 51 / 60.0 + 35.4 / 3600.0)));
		DD_EXPECT(t, m->data.has_longitude && close_to(m->data.longitude, -(151 + 12 / 60.0)));
		DD_EXPECT(t, close_to((double)m->data.altitude, -10.5));
		DD_EXPECT(t, close_to((double)m->data.speed, 18.52));
		DD_EXPECT_STR(t, "2024:05:06", lft_block_text(&m->block, m->data.gps_date));
		DD_EXPECT(t, m->data.has_gps_time && close_to(m->data.gps_time[0], 14) && close_to(m->data.gps_time[1], 30) &&
		                 close_to(m->data.gps_time[2], 15));
	}

	{
		/* The equator is a place; exactly 0, 0 is a receiver with no fix; one coordinate alone is none. */
		const tb_field equator_gps[] = {
			tb_raw(0x0002, TYPE_RATIONAL, 3, tb_rationals(true, zero, 3)),
			tb_raw(0x0004, TYPE_RATIONAL, 3, tb_rationals(true, east, 3)),
		};
		const tb_field no_fix_gps[] = {
			tb_raw(0x0002, TYPE_RATIONAL, 3, tb_rationals(true, zero, 3)),
			tb_raw(0x0004, TYPE_RATIONAL, 3, tb_rationals(true, zero, 3)),
		};
		const tb_field alone_gps[] = {tb_raw(0x0002, TYPE_RATIONAL, 3, tb_rationals(true, ten, 3))};
		/* A time stamp of fewer than three rationals is not a time. */
		const tb_field short_time_gps[] = {tb_raw(0x0007, TYPE_RATIONAL, 2, tb_rationals(true, when, 2))};
		const lf_exif_metadata* equator = exif_of(t, tb_build2(true, gps_pointer, 1, equator_gps, 2, -1));
		const lf_exif_metadata* no_fix = exif_of(t, tb_build2(true, gps_pointer, 1, no_fix_gps, 2, -1));
		const lf_exif_metadata* alone = exif_of(t, tb_build2(true, gps_pointer, 1, alone_gps, 1, -1));
		const lf_exif_metadata* short_time = exif_of(t, tb_build2(true, gps_pointer, 1, short_time_gps, 1, -1));

		DD_EXPECT(t, equator->data.has_latitude && equator->data.latitude == 0.0);
		DD_EXPECT(t, equator->data.has_longitude && close_to(equator->data.longitude, 36 + 49 / 60.0));
		DD_EXPECT(t, !no_fix->data.has_latitude && !no_fix->data.has_longitude);
		DD_EXPECT(t, !alone->data.has_latitude && !alone->data.has_longitude);
		DD_EXPECT(t, !short_time->data.has_gps_time);
	}
	lft_end(t);
}

/* Canon's CameraSettings: 28 or more SHORTs, the lens id at 22, the focal range at 23 and 24, its unit at 25. */
static tb_field canon_settings(uint32_t id, uint32_t high, uint32_t low, uint32_t units)
{
	uint32_t values[30];
	size_t i;
	for (i = 0; i < 30; ++i)
	{
		values[i] = i == 22 ? id : i == 23 ? high : i == 24 ? low : i == 25 ? units : 0;
	}
	return tb_raw(0x0001, TYPE_SHORT, 30, tb_shorts(true, values, 30));
}

/* A Canon's block whose maker note is the directory of camera_settings alone, and LensModel after it when asked. */
static const lf_exif_metadata* canon_read(dd_test* t, const char* make, tb_field camera_settings, bool lens_model)
{
	const tb_field ifd0[] = {tb_ascii(0x010F, make), tb_pointer(0x8769, 1)};
	const tb_field exif[] = {tb_link(0x927C, TYPE_UNDEFINED, 4, 2), tb_ascii(0xA434, "RF 24-105mm")};
	const tb_field note[] = {camera_settings};
	return exif_of(t, tb_build3(true, ifd0, 2, exif, lens_model ? 2u : 1u, note, 1, -1));
}

static void exif_names_a_canon_lens_from_its_maker_note_unless_lensmodel_follows(dd_test* t)
{
	const lf_exif_metadata* first;
	const lf_exif_metadata* ranged;
	const lf_exif_metadata* fixed;
	const lf_exif_metadata* named;
	const lf_exif_metadata* other;

	lft_begin(t);
	/* Id 4 names two lenses; the first is taken. */
	first = canon_read(t, "CANON", canon_settings(4, 0, 0, 0), false);
	DD_EXPECT_STR(t, "Canon EF 35-105mm f/3.5-4.5", lft_block_text(&first->block, first->data.lens));
	/* A range, and a fixed length, as libexif printed them: "%.1g". */
	ranged = canon_read(t, "CANON", canon_settings(0, 200, 70, 1), false);
	DD_EXPECT_STR(t, "7e+01f-2e+02mm", lft_block_text(&ranged->block, ranged->data.lens));
	fixed = canon_read(t, "CANON", canon_settings(0, 50, 50, 1), false);
	DD_EXPECT_STR(t, "5e+01mm", lft_block_text(&fixed->block, fixed->data.lens));
	named = canon_read(t, "CANON", canon_settings(4, 0, 0, 0), true);
	DD_EXPECT_STR(t, "RF 24-105mm", lft_block_text(&named->block, named->data.lens));

	/* Not Canon's camera, so not Canon's maker note. */
	other = canon_read(t, "Nikon", canon_settings(4, 0, 0, 0), false);
	DD_EXPECT_EQ_U64(t, 0, lft_block_text(&other->block, other->data.lens).len);
	lft_end(t);
}

static void exif_reads_orientation_from_ifd0_else_ifd1_and_nowhere_else(dd_test* t)
{
	dd_view_u8 blocks[5];
	size_t i;

	lft_begin(t);
	{
		const tb_field o3[] = {tb_short(true, 0x0112, 3)};
		const tb_field o8[] = {tb_short(true, 0x0112, 8)};
		const tb_field o5[] = {tb_short(true, 0x0112, 5)};
		const tb_field make[] = {tb_ascii(0x010F, "x")};
		const tb_field o3_pointer[] = {tb_short(true, 0x0112, 3), tb_pointer(0x8769, 1)};
		const tb_field make_pointer[] = {tb_ascii(0x010F, "x"), tb_pointer(0x8769, 1)};
		blocks[0] = tb_build2(true, o3, 1, o8, 1, 1);
		blocks[1] = tb_build2(true, make, 1, o8, 1, 1);
		blocks[2] = tb_build2(true, o3_pointer, 2, o5, 1, -1);
		blocks[3] = tb_build2(true, make_pointer, 2, o5, 1, -1);
		blocks[4] = tb_build1(true, make, 1);
	}

	DD_EXPECT(t, exif_of(t, blocks[0])->data.has_orientation && exif_of(t, blocks[0])->data.orientation == 3);
	DD_EXPECT(t, exif_of(t, blocks[1])->data.has_orientation && exif_of(t, blocks[1])->data.orientation == 8);
	/* The tag belongs to IFD0: a copy in a directory IFD0 points to is not the image's. */
	DD_EXPECT(t, exif_of(t, blocks[2])->data.has_orientation && exif_of(t, blocks[2])->data.orientation == 3);
	DD_EXPECT(t, !exif_of(t, blocks[3])->data.has_orientation);
	DD_EXPECT(t, !exif_of(t, blocks[4])->data.has_orientation);

	/* A scan and the JPEG decoder take the orientation lf_summarize_exif reads, which is this one. */
	for (i = 0; i < 5; ++i)
	{
		DD_EXPECT(t, same_orientation(lf_summarize_exif(blocks[i]), &exif_of(t, blocks[i])->data));
	}
	lft_end(t);
}

static void exif_summary_and_reading_agree_on_the_orientation_of_a_damaged_block(dd_test* t)
{
	static const uint32_t values[6] = {0, 1, 3, 8, 12, 0xFF};
	int order;

	lft_begin(t);
	for (order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		const tb_field ifd0[] = {tb_ascii(0x010F, "Canon"), tb_short(little, 0x0112, 6), tb_pointer(0x8769, 1)};
		const tb_field exif[] = {tb_short(little, 0x0112, 3), tb_rational(little, 0x829D, 28, 10, TYPE_RATIONAL)};
		const tb_field ifd1[] = {tb_short(little, 0x0112, 8)};
		const dd_slice_u8 block = lft_dup(tb_build3(little, ifd0, 3, exif, 2, ifd1, 1, 2));
		uint64_t readings = 0;
		uint64_t disagreements = 0;
		size_t at;
		size_t k;

		for (at = 0; at < block.len; ++at)
		{
			const uint8_t original = block.p[at];
			for (k = 0; k < 7; ++k)
			{
				block.p[at] = (uint8_t)(k < 6 ? values[k] : (uint32_t)original ^ 0xFFu);
				if (!same_orientation(lf_summarize_exif(lft_view(block)), &exif_of(t, lft_view(block))->data))
				{
					++disagreements;
				}
				++readings;
			}
			block.p[at] = original;
		}

		DD_EXPECT(t, readings > 500);
		DD_EXPECT_EQ_U64(t, 0, disagreements);
	}
	lft_end(t);
}

static void exif_counts_only_well_formed_entries_and_reads_a_damaged_block_as_far_as_it_can(dd_test* t)
{
	static const uint32_t one_one[2] = {1, 1};
	dd_view_u8 built;
	dd_view_u8 whole;
	const lf_exif_metadata* m;
	const lf_exif_metadata* loop;
	size_t cut;

	lft_begin(t);
	{
		/* An unknown type, DOUBLE, no values, or values past the end are not counted. */
		const tb_field ifd0[] = {
			tb_raw(0x010F, 0xFC, 2, lft_u8s(4, 'a', 0, 0, 0)),
			tb_raw(0x0110, 12, 1, tb_rationals(true, one_one, 1)),
			tb_raw(0x0112, TYPE_SHORT, 0, lft_u8s(4, 6, 0, 0, 0)),
			tb_raw(0x0131, TYPE_ASCII, 0x100000, lft_u8s(4, 8, 0, 0, 0)),
			tb_ascii(0x013B, "ok"),
		};
		built = tb_build1(true, ifd0, 5);
	}
	m = exif_of(t, built);
	DD_EXPECT_EQ_U64(t, 0, lft_block_text(&m->block, m->data.camera_make).len);
	DD_EXPECT_EQ_U64(t, 0, lft_block_text(&m->block, m->data.camera_model).len);
	DD_EXPECT(t, !m->data.has_orientation);
	DD_EXPECT(t, !lf_summarize_exif(built).has_orientation);
	DD_EXPECT_EQ_U64(t, 0, lft_block_text(&m->block, m->data.software).len);
	DD_EXPECT_STR(t, "ok", lft_block_text(&m->block, m->data.artist));

	{
		/* A directory that points back at itself, or at IFD0, is read once. */
		const tb_field ifd0[] = {tb_ascii(0x010F, "make"), tb_pointer(0x8769, 1)};
		const tb_field exif[] = {tb_pointer(0x8769, 1), tb_pointer(0xA005, 0), tb_short(true, 0x8827, 200)};
		loop = exif_of(t, tb_build2(true, ifd0, 2, exif, 3, -1));
	}
	DD_EXPECT_STR(t, "make", lft_block_text(&loop->block, loop->data.camera_make));
	DD_EXPECT_EQ_U64(t, 200, loop->data.iso_speed);

	/* Not TIFF, or too short to be: nothing. */
	{
		const lf_exif_metadata* plain = exif_of(t, lft_str("not a tiff at all, really"));
		DD_EXPECT_EQ_U64(t, 0, lft_block_text(&plain->block, plain->data.camera_make).len);
	}
	DD_EXPECT(t, !exif_of(t, lft_u8s(4, 'I', 'I', 42, 0))->data.has_orientation);

	{
		/* Cut anywhere, a block reads without fault, and keeps what lies before the cut. */
		const tb_field ifd0[] = {tb_ascii(0x010F, "Canon"), tb_short(true, 0x0112, 6), tb_pointer(0x8769, 1)};
		const tb_field exif[] = {
			tb_rational(true, 0x829D, 28, 10, TYPE_RATIONAL),
			tb_ascii(0x9003, "2024:05:06 07:08:09"),
		};
		whole = tb_build2(true, ifd0, 3, exif, 2, -1);
	}
	for (cut = 0; cut <= whole.len; ++cut)
	{
		const lf_exif_metadata* part = exif_of(t, lft_cut(whole, cut));
		const dd_string make = lft_block_text(&part->block, part->data.camera_make);
		if (make.len != 0)
		{
			DD_EXPECT_STR(t, "Canon", make);
		}
	}
	DD_EXPECT(t, close_to((double)exif_of(t, whole)->data.f_number, 2.8));
	lft_end(t);
}

static void exif_written_fresh_reads_back_as_written(dd_test* t)
{
	lf_exif_fields f;
	lf_exif_fields slow;
	lf_exif_fields none;
	const lf_exif_metadata* m;
	const lf_exif_metadata* s;
	const lf_exif_metadata* empty;

	lft_begin(t);
	memset(&f, 0, sizeof f);
	f.has_orientation = true;
	f.orientation = 6;
	f.has_f_number = true;
	f.f_number = 2.8;
	f.has_exposure_time = true;
	f.exposure_time = 1.0 / 60.0;
	f.has_iso_speed = true;
	f.iso_speed = 400;
	f.has_focal_length = true;
	f.focal_length = 50.0;
	f.has_focal_length_35mm = true;
	f.focal_length_35mm = 75;
	f.camera_make = dd_string_cstr("Canon");
	f.camera_model = dd_string_cstr("EOS R5");
	f.artist = dd_string_cstr("AB");
	f.lens = dd_string_cstr("RF 50mm F1.2L");
	f.copyright = dd_string_cstr("(c) 2026");
	f.description = dd_string_cstr("A test");
	f.comment = dd_string_cstr("a comment");
	f.original = dd_string_cstr("2024:05:06 07:08:09");
	f.modified = dd_string_cstr("2024:05:07 07:08:09");
	f.digitized = dd_string_cstr("2024:05:06 07:08:10");

	m = exif_of(t, encoded(t, &f));
	DD_EXPECT(t, m->data.has_orientation && m->data.orientation == 6);
	DD_EXPECT(t, close_to((double)m->data.f_number, 2.8));
	DD_EXPECT(t, close_to((double)m->data.exposure_time, 1.0 / 60.0));
	DD_EXPECT_EQ_U64(t, 400, m->data.iso_speed);
	DD_EXPECT(t, close_to((double)m->data.focal_length, 50.0));
	DD_EXPECT_EQ_U64(t, 75, m->data.focal_length_35mm);
	DD_EXPECT_STR(t, "Canon", lft_block_text(&m->block, m->data.camera_make));
	DD_EXPECT_STR(t, "EOS R5", lft_block_text(&m->block, m->data.camera_model));
	DD_EXPECT_STR(t, "AB", lft_block_text(&m->block, m->data.artist));
	DD_EXPECT_STR(t, "RF 50mm F1.2L", lft_block_text(&m->block, m->data.lens));
	DD_EXPECT_STR(t, "(c) 2026", lft_block_text(&m->block, m->data.copyright));
	DD_EXPECT_STR(t, "A test", lft_block_text(&m->block, m->data.description));
	DD_EXPECT_STR(t, "a comment", lft_block_text(&m->block, m->data.comment));
	DD_EXPECT_STR(t, "2024:05:06 07:08:09", lft_block_text(&m->block, m->data.original.text));
	DD_EXPECT_STR(t, "2024:05:07 07:08:09", lft_block_text(&m->block, m->data.modified.text));
	DD_EXPECT_STR(t, "2024:05:06 07:08:10", lft_block_text(&m->block, m->data.digitized.text));

	/* A long exposure is a rational to four places; one too long for a rational is not written. */
	memset(&slow, 0, sizeof slow);
	slow.has_exposure_time = true;
	slow.exposure_time = 2.5;
	slow.has_f_number = true;
	slow.f_number = 1e9;
	s = exif_of(t, encoded(t, &slow));
	DD_EXPECT(t, close_to((double)s->data.exposure_time, 2.5));
	DD_EXPECT(t, close_to((double)s->data.f_number, 0.0));

	/* Nothing set: only the entries every block carries. */
	memset(&none, 0, sizeof none);
	empty = exif_of(t, encoded(t, &none));
	DD_EXPECT(t, !empty->data.has_orientation);
	DD_EXPECT_EQ_U64(t, 0, lft_block_text(&empty->block, empty->data.camera_make).len);
	DD_EXPECT(t, close_to((double)empty->data.f_number, 0.0));
	lft_end(t);
}

static uint32_t read_number(dd_view_u8 b, bool little, size_t at, size_t size)
{
	uint32_t v = 0;
	size_t i;
	for (i = 0; i < size; ++i)
	{
		const size_t k = at + (little ? size - 1 - i : i);
		v = (v << 8) | (k < b.len ? (uint32_t)b.p[k] : 0u);
	}
	return v;
}

/* The value field of the entry with the tag in the directory at offset, read as a number; false where there is none. */
static bool field_value(dd_view_u8 b, bool little, uint32_t directory, uint32_t tag, size_t size, uint32_t* out)
{
	const uint32_t count = read_number(b, little, directory, 2);
	uint32_t i;
	for (i = 0; i < count; ++i)
	{
		const size_t at = (size_t)directory + 2 + 12 * (size_t)i;
		if (read_number(b, little, at, 2) == tag)
		{
			*out = read_number(b, little, at + 8, size);
			return true;
		}
	}
	return false;
}

static bool field_is(dd_view_u8 b, bool little, uint32_t directory, uint32_t tag, size_t size, uint32_t expected)
{
	uint32_t v = 0;
	return field_value(b, little, directory, tag, size, &v) && v == expected;
}

static size_t bytes_changed(dd_view_u8 a, dd_view_u8 b)
{
	size_t changed = 0;
	size_t i;
	for (i = 0; i < a.len && i < b.len; ++i)
	{
		changed += a.p[i] != b.p[i] ? 1u : 0u;
	}
	return changed;
}

static size_t find_bytes(dd_view_u8 hay, dd_view_u8 needle)
{
	size_t i;
	for (i = 0; needle.len != 0 && i + needle.len <= hay.len; ++i)
	{
		if (memcmp(hay.p + i, needle.p, needle.len) == 0)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static void exif_reads_a_number_s_first_value_where_it_lies_at_its_type_s_width(dd_test* t)
{
	static const uint32_t isos[4] = {100, 200, 300, 400};
	static const uint32_t lengths[2] = {35, 70};
	int order;

	lft_begin(t);
	for (order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		const tb_field pointer[] = {tb_pointer(0x8769, 1)};
		/* ISOSpeedRatings may hold several values; four lie beyond the entry, whose field says where. */
		const tb_field several[] = {
			tb_raw(0x8827, TYPE_SHORT, 4, tb_shorts(little, isos, 4)),
			tb_raw(0xA405, TYPE_SHORT, 2, tb_shorts(little, lengths, 2)),
		};
		/* A LONG, whose value in big-endian order lies in the field's last two bytes. */
		const tb_field longs[] = {
			tb_raw(0x8827, TYPE_LONG, 1, tb_u32(little, 400)),
			tb_raw(0xA405, TYPE_LONG, 1, tb_u32(little, 50)),
		};
		const lf_exif_metadata* s = exif_of(t, tb_build2(little, pointer, 1, several, 2, -1));
		const lf_exif_metadata* l = exif_of(t, tb_build2(little, pointer, 1, longs, 2, -1));

		DD_EXPECT_EQ_U64(t, 100, s->data.iso_speed);
		DD_EXPECT_EQ_U64(t, 35, s->data.focal_length_35mm);
		DD_EXPECT_EQ_U64(t, 400, l->data.iso_speed);
		DD_EXPECT_EQ_U64(t, 50, l->data.focal_length_35mm);
	}
	lft_end(t);
}

/* A count whose size wraps 32 bits, 0x80000002 SHORTs, would size to four bytes held in the entry's own field. */
static void exif_reads_no_value_from_an_entry_whose_size_wraps(dd_test* t)
{
	lft_begin(t);
	for (int order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		const tb_field pointer[] = {tb_pointer(0x8769, 1)};
		const tb_field vast[] = {tb_raw(0x8827, TYPE_SHORT, 0x80000002u, tb_padded(tb_u16(little, 400)))};
		const lf_exif_metadata* m = exif_of(t, tb_build2(little, pointer, 1, vast, 1, -1));

		DD_EXPECT_EQ_U64(t, 0, m->data.iso_speed);
	}
	lft_end(t);
}

static void exif_numbers_are_overwritten_where_they_stand_and_nothing_else_changes(dd_test* t)
{
	static const lf_exif_number numbers[] = {
		{LF_EXIF_DIRECTORY_PRIMARY, 0x0112, 1},
		{LF_EXIF_DIRECTORY_THUMBNAIL, 0x0112, 1},
		{LF_EXIF_DIRECTORY_EXIF, 0xA002, 300},
		{LF_EXIF_DIRECTORY_EXIF, 0xA003, 70000},
		{LF_EXIF_DIRECTORY_INTEROPERABILITY, 0x1001, 300},
		{LF_EXIF_DIRECTORY_INTEROPERABILITY, 0x1002, 200},
		/* A rational is not a number this writes, a directory the block lacks has nothing to write, and an entry the
	       block lacks is not added. */
		{LF_EXIF_DIRECTORY_EXIF, 0x829D, 5},
		{LF_EXIF_DIRECTORY_GPS, 0x0001, 1},
		{LF_EXIF_DIRECTORY_PRIMARY, 0x0100, 7},
	};
	static const lf_exif_number orientation[] = {{LF_EXIF_DIRECTORY_PRIMARY, 0x0112, 1}};
	lf_exif_number_list list;
	dd_slice_u8 not_tiff;
	dd_view_u8 before;
	int order;

	lft_begin(t);
	for (order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		const tb_field ifd0[] = {tb_short(little, 0x0112, 6), tb_pointer(0x8769, 1)};
		const tb_field exif[] = {
			tb_raw(0xA002, TYPE_LONG, 1, tb_u32(little, 4000)),
			tb_short(little, 0xA003, 3000),
			tb_pointer(0xA005, 2),
			tb_bytes(0x927C, TYPE_UNDEFINED, lft_str("maker note, offsets inside")),
			tb_rational(little, 0x829D, 28, 10, TYPE_RATIONAL),
		};
		const tb_field interop[] = {tb_short(little, 0x1001, 4000), tb_raw(0x1002, TYPE_LONG, 1, tb_u32(little, 3000))};
		const tb_field ifd1[] = {tb_short(little, 0x0112, 8)};
		const tb_dir dirs[4] = {{ifd0, 2}, {exif, 5}, {interop, 2}, {ifd1, 1}};
		const dd_view_u8 original = tb_build(little, dirs, 4, 3);
		const dd_slice_u8 block = lft_dup(original);
		const dd_view_u8 view = lft_view(block);
		uint32_t exif_at = 0;
		uint32_t interop_at = 0;
		uint32_t ifd1_at;
		size_t changed;

		list.p = numbers;
		list.len = sizeof numbers / sizeof numbers[0];
		DD_EXPECT_EQ_U64(t, 6, lf_set_exif_numbers(block, list));
		DD_EXPECT_EQ_U64(t, original.len, block.len);

		DD_EXPECT(t, field_value(view, little, 8, 0x8769, 4, &exif_at));
		DD_EXPECT(t, field_value(view, little, exif_at, 0xA005, 4, &interop_at));
		ifd1_at = read_number(view, little, 8 + 2 + 12 * 2, 4);

		DD_EXPECT(t, field_is(view, little, 8, 0x0112, 2, 1));
		DD_EXPECT(t, field_is(view, little, ifd1_at, 0x0112, 2, 1));
		DD_EXPECT(t, field_is(view, little, exif_at, 0xA002, 4, 300));
		/* Cut to sixteen bits for a SHORT, as libexif cut it. */
		DD_EXPECT(t, field_is(view, little, exif_at, 0xA003, 2, 70000u % 65536u));
		DD_EXPECT(t, field_is(view, little, interop_at, 0x1001, 2, 300));
		DD_EXPECT(t, field_is(view, little, interop_at, 0x1002, 4, 200));
		DD_EXPECT(t, !field_is(view, little, 8, 0x0100, 2, 7));
		DD_EXPECT(t, close_to((double)exif_of(t, view)->data.f_number, 2.8));

		/* Only the six values' bytes changed: the maker note and everything else are as they were. */
		changed = bytes_changed(original, view);
		DD_EXPECT(t, changed > 0 && changed <= 2 + 2 + 4 + 2 + 2 + 4);
	}

	/* Not TIFF: nothing to find, and nothing written. */
	not_tiff = lft_dup(lft_str("not a tiff at all, really"));
	before = lft_bytes(not_tiff.p, not_tiff.len);
	list.p = orientation;
	list.len = 1;
	DD_EXPECT_EQ_U64(t, 0, lf_set_exif_numbers(not_tiff, list));
	DD_EXPECT_BYTES(t, before, lft_view(not_tiff));
	lft_end(t);
}

static void exif_numbers_overwrite_every_entry_with_their_tag_so_the_block_reads_back_as_written(dd_test* t)
{
	static const lf_exif_number numbers[] = {
		{LF_EXIF_DIRECTORY_PRIMARY, 0x0112, 1},
		{LF_EXIF_DIRECTORY_EXIF, 0xA003, 400},
	};
	int order;

	lft_begin(t);
	for (order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		/* A block that repeats its Orientation, and its Exif directory its PixelYDimension. */
		const tb_field ifd0[] = {tb_short(little, 0x0112, 6), tb_short(little, 0x0112, 6), tb_pointer(0x8769, 1)};
		const tb_field exif[] = {tb_short(little, 0xA003, 3000), tb_raw(0xA003, TYPE_LONG, 1, tb_u32(little, 3000))};
		const dd_slice_u8 block = lft_dup(tb_build2(little, ifd0, 3, exif, 2, -1));
		const dd_view_u8 view = lft_view(block);
		lf_exif_number_list list;
		uint32_t exif_at = 0;

		DD_EXPECT(t, exif_of(t, view)->data.has_orientation && exif_of(t, view)->data.orientation == 6);
		list.p = numbers;
		list.len = 2;
		DD_EXPECT_EQ_U64(t, 4, lf_set_exif_numbers(block, list));
		/* The reader takes the last Orientation in IFD0, so the writer has to reach it. */
		DD_EXPECT(t, exif_of(t, view)->data.has_orientation && exif_of(t, view)->data.orientation == 1);
		DD_EXPECT(t, field_value(view, little, 8, 0x8769, 4, &exif_at));
		DD_EXPECT_EQ_U64(t, 400, read_number(view, little, (size_t)exif_at + 2 + 8, 2));
		DD_EXPECT_EQ_U64(t, 400, read_number(view, little, (size_t)exif_at + 2 + 12 + 8, 4));
	}
	lft_end(t);
}

static void exif_s_thumbnail_directory_is_unlinked_where_it_stands_and_nothing_else_changes(dd_test* t)
{
	const size_t link = 8 + 2 + 12 * 2;
	int order;

	lft_begin(t);
	for (order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		const tb_field ifd0[] = {tb_short(little, 0x0112, 1), tb_pointer(0x8769, 1)};
		const tb_field exif[] = {tb_short(little, 0xA002, 4000)};
		const tb_field ifd1[] = {tb_short(little, 0x0112, 8)};
		const tb_field pointer[] = {tb_pointer(0x8769, 1)};
		const dd_view_u8 original = tb_build3(little, ifd0, 2, exif, 1, ifd1, 1, 2);
		const dd_slice_u8 block = lft_dup(original);
		const dd_slice_u8 unlinked = lft_dup(tb_build3(little, pointer, 1, exif, 1, ifd1, 1, 2));
		const dd_slice_u8 cut = lft_dup(lft_cut(original, link + 3));
		const dd_view_u8 cut_before = lft_bytes(cut.p, cut.len);
		const dd_slice_u8 inside = lft_dup(original);
		size_t changed;

		/* IFD0's Orientation is the picture's, whatever IFD1 says of the thumbnail. */
		DD_EXPECT(t, exif_of(t, lft_view(block))->data.has_orientation &&
		                 exif_of(t, lft_view(block))->data.orientation == 1);
		DD_EXPECT(t, lf_unlink_exif_thumbnail(block));
		DD_EXPECT_EQ_U64(t, 0, read_number(lft_view(block), little, link, 4));
		changed = bytes_changed(original, lft_view(block));
		DD_EXPECT(t, changed > 0 && changed <= 4);
		DD_EXPECT(t, exif_of(t, lft_view(block))->data.has_orientation &&
		                 exif_of(t, lft_view(block))->data.orientation == 1);

		/* With none in IFD0, IFD1's is read - until IFD1 is unlinked. */
		DD_EXPECT(t, exif_of(t, lft_view(unlinked))->data.has_orientation &&
		                 exif_of(t, lft_view(unlinked))->data.orientation == 8);
		DD_EXPECT(t, lf_unlink_exif_thumbnail(unlinked));
		DD_EXPECT(t, !exif_of(t, lft_view(unlinked))->data.has_orientation);

		/* IFD0 cut short of its link, and IFD0 inside the header, are refused, and nothing is written. */
		DD_EXPECT(t, !lf_unlink_exif_thumbnail(cut));
		DD_EXPECT_BYTES(t, cut_before, lft_view(cut));
		lft_poke(inside, (size_t)(little ? 4 : 7), 4);
		DD_EXPECT(t, !lf_unlink_exif_thumbnail(inside));
	}

	DD_EXPECT(t, !lf_unlink_exif_thumbnail(lft_dup(lft_str("not a tiff at all, really"))));
	lft_end(t);
}

static void exif_written_fresh_is_laid_out_as_libexif_lays_out_a_new_block(dd_test* t)
{
	/* IFD0 at 8 with the four entries libexif makes mandatory for a compressed image and the Exif pointer, sorted by
	   tag, its two resolutions after it; then the Exif directory with its six. */
	// clang-format off
	static const uint8_t expected[] = {
		'I',  'I',  42,   0,    8, 0,  0, 0,  5,   0,   0x1a, 0x01, 5,    0,    1,    0,    0, 0, 74, 0, 0,  0,    0x1b,
		0x01, 5,    0,    1,    0, 0,  0, 82, 0,   0,   0,    0x28, 0x01, 3,    0,    1,    0, 0, 0,  2, 0,  0,    0,
		0x13, 0x02, 3,    0,    1, 0,  0, 0,  1,   0,   0,    0,    0x69, 0x87, 4,    0,    1, 0, 0,  0, 90, 0,    0,
		0,    0,    0,    0,    0, 72, 0, 0,  0,   1,   0,    0,    0,    72,   0,    0,    0, 1, 0,  0, 0,  6,    0,
		0x00, 0x90, 7,    0,    4, 0,  0, 0,  '0', '2', '1',  '0',  0x01, 0x91, 7,    0,    4, 0, 0,  0, 1,  2,    3,
		0,    0x00, 0xa0, 7,    0, 4,  0, 0,  0,   '0', '1',  '0',  '0',  0x01, 0xa0, 3,    0, 1, 0,  0, 0,  0xff, 0xff,
		0,    0,    0x02, 0xa0, 4, 0,  1, 0,  0,   0,   0,    0,    0,    0,    0x03, 0xa0, 4, 0, 1,  0, 0,  0,    0,
		0,    0,    0,    0,    0, 0,  0,
	};
	// clang-format on
	lf_exif_fields none;
	lf_exif_fields f;
	dd_view_u8 b;
	size_t make;

	lft_begin(t);
	memset(&none, 0, sizeof none);
	DD_EXPECT_BYTES(t, dd_view_u8_make(expected, sizeof expected), encoded(t, &none));

	/* A short text lies in its entry; a longer one after the directory, padded to an even length. */
	memset(&f, 0, sizeof f);
	f.camera_make = dd_string_cstr("LG");
	f.camera_model = dd_string_cstr("abcd");
	b = encoded(t, &f);
	DD_EXPECT_EQ_U64(t, sizeof expected + 24 + 6, b.len);
	DD_EXPECT(t, b.len > 8 && b.p[8] == 7);
	make = find_bytes(b, lft_u8s(2, 0x0F, 0x01));
	DD_EXPECT(t, make != SIZE_MAX && make + 12 <= b.len &&
	                 lft_same(dd_view_u8_make(b.p + make + 8, 4), lft_u8s(4, 'L', 'G', 0, 0)));
	lft_end(t);
}

static dd_view_u8 listed_block_of(bool little, uint32_t thumbnail)
{
	lft_buf note = lft_builder();

	lft_put(&note, tb_u16(little, 1));
	lft_put(&note, tb_u16(little, 6));
	lft_put(&note, tb_u16(little, 2));
	lft_put(&note, tb_u32(little, 4));
	lft_put(&note, lft_u8s(4, 'I', 'M', 'G', 0));
	lft_put(&note, tb_u32(little, 0));
	{
		const tb_field ifd0[] = {tb_ascii(0x010F, "Canon"), tb_short(little, 0x0112, 6), tb_pointer(0x8769, 1)};
		const tb_field exif[] = {
			tb_rational(little, 0x829A, 1, 60, TYPE_RATIONAL),
			tb_rational(little, 0x829D, 28, 10, TYPE_RATIONAL),
			tb_short(little, 0x8827, 400),
			tb_short(little, 0xFDE8, 0x1234),
			tb_raw(0xFDE9, 12, 1, lft_zeros(8)),
			tb_bytes(0x927C, TYPE_UNDEFINED, lft_buf_view(&note)),
		};
		const tb_field ifd1[] = {
			tb_short(little, 0x0103, 6),
			tb_raw(0x0201, TYPE_LONG, 1, tb_u32(little, thumbnail)),
			tb_raw(0x0202, TYPE_LONG, 1, tb_u32(little, 4)),
		};
		return tb_build3(little, ifd0, 3, exif, 6, ifd1, 3, 2);
	}
}

/* IFD0 with the make and orientation; the Exif directory with an exposure, an unknown tag, a DOUBLE and a Canon maker
   note of one entry; IFD1 with a compression and a four-byte thumbnail, which lies in the room the builder leaves after
   the last value. */
static dd_view_u8 listed_block(bool little)
{
	const dd_view_u8 first = listed_block_of(little, 0);
	const uint32_t at = (uint32_t)(first.len - 16);
	const dd_slice_u8 b = lft_dup(listed_block_of(little, at));
	lft_poke(b, at, 0xFF);
	lft_poke(b, (size_t)at + 1, 0xD8);
	lft_poke(b, (size_t)at + 2, 0xFF);
	lft_poke(b, (size_t)at + 3, 0xD9);
	return lft_view(b);
}

/* The entry with the tag in the directory, from a listing, or none. */
static const lf_exif_listing_entry* listed(const lf_exif_listing* l, lf_exif_directory d, uint32_t tag)
{
	const lf_exif_listing_directory_list directories = lf_exif_listing_directories(l);
	size_t i;
	size_t k;
	for (i = 0; i < directories.len; ++i)
	{
		const lf_exif_listing_entry_list entries = lf_exif_directory_entries(l, &directories.p[i]);
		if (directories.p[i].directory != (uint32_t)d)
		{
			continue;
		}
		for (k = 0; k < entries.len; ++k)
		{
			if (entries.p[k].tag == tag)
			{
				return &entries.p[k];
			}
		}
	}
	return NULL;
}

/* A Canon maker note whose first settings array has five parts libexif's table names - the first, its macro mode, set
   to normal - and a sixth it does not; the array lies at `at`, counted from the TIFF header. */
static dd_view_u8 canon_settings_block_at(bool little, uint32_t at)
{
	static const uint32_t parts[7] = {14, 2, 0, 0, 0, 0, 7};
	lft_buf note = lft_builder();
	size_t i;

	lft_put(&note, tb_u16(little, 1));
	lft_put(&note, tb_u16(little, 1));
	lft_put(&note, tb_u16(little, 3));
	lft_put(&note, tb_u32(little, 7));
	lft_put(&note, tb_u32(little, at));
	lft_put(&note, tb_u32(little, 0));
	/* The array's size in bytes, then its six parts. */
	for (i = 0; i < 7; ++i)
	{
		lft_put(&note, tb_u16(little, parts[i]));
	}
	{
		const tb_field ifd0[] = {tb_ascii(0x010F, "Canon"), tb_pointer(0x8769, 1)};
		const tb_field exif[] = {tb_bytes(0x927C, TYPE_UNDEFINED, lft_buf_view(&note)), tb_short(little, 0xFDE8, 1)};
		return tb_build2(little, ifd0, 2, exif, 2, -1);
	}
}

/* The array lies 18 bytes into the note, wherever the builder put the note. */
static dd_view_u8 canon_settings_block(bool little)
{
	const dd_view_u8 first = canon_settings_block_at(little, 0);
	const dd_view_u8 pattern = lft_cat(4, tb_u16(little, 1), tb_u16(little, 1), tb_u16(little, 3), tb_u32(little, 7));
	return canon_settings_block_at(little, (uint32_t)find_bytes(first, pattern) + 18);
}

static void exif_listing_names_and_renders_every_entry_and_decodes_the_maker_note(dd_test* t)
{
	int order;

	lft_begin(t);
	for (order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		const dd_view_u8 block = listed_block(little);
		const lf_exif_listing* l = listing_of(t, block, NULL);
		const dd_block* b = &l->block;
		const lf_exif_listing_directory_list directories = lf_exif_listing_directories(l);
		const lf_exif_listing_entry* make = listed(l, LF_EXIF_DIRECTORY_PRIMARY, 0x010F);
		const lf_exif_listing_entry* orientation = listed(l, LF_EXIF_DIRECTORY_PRIMARY, 0x0112);
		const lf_exif_listing_entry* exposure = listed(l, LF_EXIF_DIRECTORY_EXIF, 0x829A);
		const lf_exif_listing_entry* f_number = listed(l, LF_EXIF_DIRECTORY_EXIF, 0x829D);
		const lf_exif_listing_entry* iso = listed(l, LF_EXIF_DIRECTORY_EXIF, 0x8827);
		const lf_exif_listing_entry* unknown = listed(l, LF_EXIF_DIRECTORY_EXIF, 0xFDE8);
		const lf_exif_listing_entry* real = listed(l, LF_EXIF_DIRECTORY_EXIF, 0xFDE9);
		const lf_exif_maker_note_value_list notes = lf_exif_listing_maker_notes(l);
		const lf_exif_listing* s = listing_of(t, lft_cat(2, lft_lit("Exif\0\0", 6), block), NULL);

		DD_EXPECT(t, (l->little_endian != 0) == little);
		DD_EXPECT_EQ_U64(t, 3, directories.len);
		DD_EXPECT(t, directories.len == 3 && directories.p[0].directory == LF_EXIF_DIRECTORY_PRIMARY &&
		                 directories.p[1].directory == LF_EXIF_DIRECTORY_THUMBNAIL &&
		                 directories.p[2].directory == LF_EXIF_DIRECTORY_EXIF);

		DD_EXPECT(t, make != NULL && text_is(b, make->name, "Make") && text_is(b, make->value, "Canon") &&
		                 make->type == 2 && make->count == 6);
		DD_EXPECT(t, orientation != NULL && text_is(b, orientation->name, "Orientation") &&
		                 text_is(b, orientation->value, "Right-top"));
		DD_EXPECT(t, exposure != NULL && text_is(b, exposure->name, "ExposureTime") &&
		                 text_is(b, exposure->value, "1/60 sec."));
		DD_EXPECT(t, f_number != NULL && text_is(b, f_number->value, "f/2.8"));
		DD_EXPECT(t, iso != NULL && text_is(b, iso->name, "ISOSpeedRatings") && text_is(b, iso->value, "400"));
		DD_EXPECT(t, unknown != NULL && !unknown->has_name && text_is(b, unknown->value, "4660"));
		DD_EXPECT(t, real != NULL && real->type == 12 && text_is(b, real->value, "8 bytes unsupported data type") &&
		                 dd_block_bytes(b, real->bytes).len == 8);

		/* The pointers are structure, not entries. */
		DD_EXPECT(t, listed(l, LF_EXIF_DIRECTORY_PRIMARY, 0x8769) == NULL);
		DD_EXPECT(t, listed(l, LF_EXIF_DIRECTORY_THUMBNAIL, 0x0201) == NULL);

		DD_EXPECT_EQ_U64(t, 1, notes.len);
		DD_EXPECT(t, notes.len != 0 && notes.p[0].id == 6 && text_is(b, notes.p[0].name, "ImageType") &&
		                 text_is(b, notes.p[0].value, "IMG"));

		DD_EXPECT_BYTES(t, lft_u8s(4, 0xFF, 0xD8, 0xFF, 0xD9), dd_block_bytes(b, l->thumbnail));

		/* The same block behind its signature lists the same. */
		DD_EXPECT(t, lf_exif_listing_directories(s).len == directories.len &&
		                 lf_exif_listing_maker_notes(s).len == notes.len &&
		                 lft_same(dd_block_bytes(&s->block, s->thumbnail), dd_block_bytes(b, l->thumbnail)));
	}

	DD_EXPECT_STR(t, "Short", lf_exif_type_name(3));
	DD_EXPECT_STR(t, "Rational", lf_exif_type_name(5));
	DD_EXPECT_STR(t, "ASCII", lf_exif_type_name(2));
	DD_EXPECT_STR(t, "Double", lf_exif_type_name(12));
	DD_EXPECT_EQ_U64(t, 0, lf_exif_type_name(13).len);
	lft_end(t);
}

static void exif_listing_gives_libexif_s_titles_and_descriptions_by_the_entry_s_directory(dd_test* t)
{
	int order;

	lft_begin(t);
	for (order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		const lf_exif_listing* l = listing_of(t, listed_block(little), NULL);
		const dd_block* b = &l->block;
		const lf_exif_listing_entry* make = listed(l, LF_EXIF_DIRECTORY_PRIMARY, 0x010F);
		const lf_exif_listing_entry* exposure = listed(l, LF_EXIF_DIRECTORY_EXIF, 0x829A);
		const lf_exif_listing_entry* unknown = listed(l, LF_EXIF_DIRECTORY_EXIF, 0xFDE8);
		const lf_exif_maker_note_value_list notes = lf_exif_listing_maker_notes(l);
		/* 0x0001 is the latitude's hemisphere in the GPS directory and the rule in the Interoperability one; an entry
		   is titled for the directory it is in. */
		const tb_field ifd0[] = {tb_pointer(0x8825, 1), tb_pointer(0x8769, 2)};
		const tb_field gps[] = {tb_ascii(0x0001, "N")};
		const tb_field exif[] = {tb_pointer(0xA005, 3)};
		const tb_field interop[] = {tb_ascii(0x0001, "R98"), tb_ascii(0x0002, "0100")};
		const tb_dir dirs[4] = {{ifd0, 2}, {gps, 1}, {exif, 1}, {interop, 2}};
		const lf_exif_listing* g = listing_of(t, tb_build(little, dirs, 4, -1), NULL);
		const dd_block* gb = &g->block;
		const lf_exif_listing_entry* hemisphere = listed(g, LF_EXIF_DIRECTORY_GPS, 0x0001);
		const lf_exif_listing_entry* rule = listed(g, LF_EXIF_DIRECTORY_INTEROPERABILITY, 0x0001);
		const lf_exif_listing_entry* version = listed(g, LF_EXIF_DIRECTORY_INTEROPERABILITY, 0x0002);

		DD_EXPECT(t, make != NULL && text_is(b, make->title, "Manufacturer"));
		DD_EXPECT(
			t,
			make != NULL &&
				text_is(
					b, make->description,
					"The manufacturer of the recording equipment. This is the manufacturer of the DSC, scanner, video "
					"digitizer or other equipment that generated the image. When the field is left blank, it is "
					"treated as unknown."));
		DD_EXPECT(t, exposure != NULL && text_is(b, exposure->title, "Exposure Time") &&
		                 text_is(b, exposure->description, "Exposure time, given in seconds (sec)."));
		DD_EXPECT(t, unknown != NULL && !unknown->has_title && !unknown->has_description);
		DD_EXPECT(t, notes.len != 0 && text_is(b, notes.p[0].title, "Image Type") &&
		                 text_is(b, notes.p[0].description, ""));

		DD_EXPECT(t, hemisphere != NULL && text_is(gb, hemisphere->name, "GPSLatitudeRef") &&
		                 text_is(gb, hemisphere->title, "North or South Latitude"));
		DD_EXPECT(t, rule != NULL && text_is(gb, rule->name, "InteroperabilityIndex") &&
		                 text_is(gb, rule->title, "Interoperability Index"));
		DD_EXPECT(t, version != NULL && text_is(gb, version->title, "Interoperability Version") &&
		                 text_is(gb, version->description, ""));
	}
	lft_end(t);
}

static void exif_listing_leaves_out_what_libexif_s_defaults_ignored_when_asked_to(dd_test* t)
{
	lf_exif_listing_options ignore_unknown;
	int order;

	lft_begin(t);
	memset(&ignore_unknown, 0, sizeof ignore_unknown);
	ignore_unknown.ignore_unknown_tags = true;
	for (order = 0; order < 2; ++order)
	{
		const bool little = order == 0;
		const dd_view_u8 block = canon_settings_block(little);
		const lf_exif_listing* all = listing_of(t, block, NULL);
		const lf_exif_listing* known = listing_of(t, block, &ignore_unknown);
		const lf_exif_listing_entry* unknown = listed(all, LF_EXIF_DIRECTORY_EXIF, 0xFDE8);
		const lf_exif_maker_note_value_list all_notes = lf_exif_listing_maker_notes(all);
		const lf_exif_maker_note_value_list known_notes = lf_exif_listing_maker_notes(known);
		const dd_block* a = &all->block;
		const dd_block* k = &known->block;

		/* The unknown entry is listed, without a name, unless unknown tags are ignored. */
		DD_EXPECT(t, unknown != NULL && !unknown->has_name);
		DD_EXPECT(t, listed(known, LF_EXIF_DIRECTORY_EXIF, 0xFDE8) == NULL);
		DD_EXPECT(t, listed(known, LF_EXIF_DIRECTORY_EXIF, 0x927C) != NULL);

		/* Every part of the settings is listed either way; the part Canon's table does not know is named for its array
		   only while unknown tags are not ignored. */
		DD_EXPECT_EQ_U64(t, 6, all_notes.len);
		DD_EXPECT_EQ_U64(t, 6, known_notes.len);
		if (all_notes.len == 6 && known_notes.len == 6)
		{
			DD_EXPECT(t, text_is(a, all_notes.p[0].name, "Macro Mode") && text_is(a, all_notes.p[0].value, "Normal"));
			DD_EXPECT(t, text_is(k, known_notes.p[0].name, "Macro Mode") &&
			                 text_is(k, known_notes.p[0].title, "Macro Mode"));
			DD_EXPECT(t, text_is(a, all_notes.p[5].name, "Settings1") &&
			                 text_is(a, all_notes.p[5].title, "Settings (First Part)") &&
			                 text_is(a, all_notes.p[5].value, "0x0007"));
			DD_EXPECT(t, !known_notes.p[5].has_name && !known_notes.p[5].has_title &&
			                 text_is(k, known_notes.p[5].value, "0x0007"));
		}
	}

	{
		/* A directory with nothing left in it is not listed. */
		const tb_field only[] = {tb_short(true, 0xFDE8, 1)};
		const dd_view_u8 only_unknown = tb_build1(true, only, 1);
		DD_EXPECT_EQ_U64(t, 1, lf_exif_listing_directories(listing_of(t, only_unknown, NULL)).len);
		DD_EXPECT_EQ_U64(t, 0, lf_exif_listing_directories(listing_of(t, only_unknown, &ignore_unknown)).len);
	}
	lft_end(t);
}

static void exif_listing_reads_a_damaged_block_as_far_as_libexif_read_it(dd_test* t)
{
	dd_view_u8 block;
	size_t cut;
	size_t i;

	lft_begin(t);
	block = listed_block(true);
	for (cut = 0; cut <= block.len; ++cut)
	{
		const lf_exif_listing* part = listing_of(t, lft_cut(block, cut), NULL);
		const lf_exif_listing_directory_list directories = lf_exif_listing_directories(part);
		for (i = 0; i < directories.len; ++i)
		{
			DD_EXPECT(t, lf_exif_directory_entries(part, &directories.p[i]).len != 0);
		}
	}

	DD_EXPECT_EQ_U64(t, 0, lf_exif_listing_directories(listing_of(t, lft_str("not a tiff at all, really"), NULL)).len);
	DD_EXPECT_EQ_U64(t, 0, lf_exif_listing_directories(listing_of(t, dd_view_u8_make(NULL, 0), NULL)).len);
	lft_end(t);
}

static const dd_test_case exif_cases[] = {
	{"read_fields", read_fields},
	{"read_into_buffer", read_into_buffer},
	{"read_refuse_each", read_refuse_each},
	{"not_tiff_reads_empty", not_tiff_reads_empty},
	{"make_round_trip", make_round_trip},
	{"set_numbers_in_place", set_numbers_in_place},
	{"summary_of_block", summary_of_block},
	{"listing", listing},
	{"type_names", type_names},
	{"exif_reads_the_camera_the_exposure_and_the_dates_in_both_byte_orders",
     exif_reads_the_camera_the_exposure_and_the_dates_in_both_byte_orders},
	{"tiff_scan_reads_camera_exposure_and_dates_without_reading_image_data",
     tiff_scan_reads_camera_exposure_and_dates_without_reading_image_data},
	{"a_scan_s_tiff_directories_give_the_properties_their_exif_block_gives_and_a_jpeg_s_scan_reads_none_of_its_exif",
     a_scan_s_tiff_directories_give_the_properties_their_exif_block_gives_and_a_jpeg_s_scan_reads_none_of_its_exif},
	{"tiff_scan_bounds_metadata_values_and_keeps_readable_fields",
     tiff_scan_bounds_metadata_values_and_keeps_readable_fields},
	{"exif_decodes_text_however_a_camera_or_windows_wrote_it", exif_decodes_text_however_a_camera_or_windows_wrote_it},
	{"exif_takes_a_tag_s_fallbacks_only_when_the_tag_itself_is_missing",
     exif_takes_a_tag_s_fallbacks_only_when_the_tag_itself_is_missing},
	{"exif_reads_windows_rating_as_stars_or_as_a_percentage", exif_reads_windows_rating_as_stars_or_as_a_percentage},
	{"exif_reads_where_a_photograph_was_taken_and_how_high_and_fast",
     exif_reads_where_a_photograph_was_taken_and_how_high_and_fast},
	{"exif_names_a_canon_lens_from_its_maker_note_unless_lensmodel_follows",
     exif_names_a_canon_lens_from_its_maker_note_unless_lensmodel_follows},
	{"exif_reads_orientation_from_ifd0_else_ifd1_and_nowhere_else",
     exif_reads_orientation_from_ifd0_else_ifd1_and_nowhere_else},
	{"exif_summary_and_reading_agree_on_the_orientation_of_a_damaged_block",
     exif_summary_and_reading_agree_on_the_orientation_of_a_damaged_block},
	{"exif_counts_only_well_formed_entries_and_reads_a_damaged_block_as_far_as_it_can",
     exif_counts_only_well_formed_entries_and_reads_a_damaged_block_as_far_as_it_can},
	{"exif_written_fresh_reads_back_as_written", exif_written_fresh_reads_back_as_written},
	{"exif_reads_a_number_s_first_value_where_it_lies_at_its_type_s_width",
     exif_reads_a_number_s_first_value_where_it_lies_at_its_type_s_width},
	{"exif_reads_no_value_from_an_entry_whose_size_wraps", exif_reads_no_value_from_an_entry_whose_size_wraps},
	{"exif_numbers_are_overwritten_where_they_stand_and_nothing_else_changes",
     exif_numbers_are_overwritten_where_they_stand_and_nothing_else_changes},
	{"exif_numbers_overwrite_every_entry_with_their_tag_so_the_block_reads_back_as_written",
     exif_numbers_overwrite_every_entry_with_their_tag_so_the_block_reads_back_as_written},
	{"exif_s_thumbnail_directory_is_unlinked_where_it_stands_and_nothing_else_changes",
     exif_s_thumbnail_directory_is_unlinked_where_it_stands_and_nothing_else_changes},
	{"exif_written_fresh_is_laid_out_as_libexif_lays_out_a_new_block",
     exif_written_fresh_is_laid_out_as_libexif_lays_out_a_new_block},
	{"exif_listing_names_and_renders_every_entry_and_decodes_the_maker_note",
     exif_listing_names_and_renders_every_entry_and_decodes_the_maker_note},
	{"exif_listing_gives_libexif_s_titles_and_descriptions_by_the_entry_s_directory",
     exif_listing_gives_libexif_s_titles_and_descriptions_by_the_entry_s_directory},
	{"exif_listing_leaves_out_what_libexif_s_defaults_ignored_when_asked_to",
     exif_listing_leaves_out_what_libexif_s_defaults_ignored_when_asked_to},
	{"exif_listing_reads_a_damaged_block_as_far_as_libexif_read_it",
     exif_listing_reads_a_damaged_block_as_far_as_libexif_read_it},
};

const dd_test_suite lf_exif_suite = {"exif", exif_cases, sizeof exif_cases / sizeof exif_cases[0]};
