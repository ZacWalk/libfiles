// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The HEIF and JPEG XL scanners and their packet reads. Each file is built here box by box and, for JPEG XL,
// header bit by header bit, so every field a scanner reports is one the test put there; every file a test scans is also
// cut short at every byte near its ends, which must never fault or read past the end.

#include "lf_test_support.h"

#include "lf_file.h"
#include "libfiles/media.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "media_internal.h"
#include "scan_internal.h"

#include <string.h>

static const lf_scan_parts no_parts = {0};

/* The file packed by lf_scan_pack, in the test's arena; never null. limits may be null for the defaults. */
static const lf_scan_parts* scan_over(dd_test* t, const dd_file_reader* file, lf_scan_intent intent,
                                      const lf_scan_limits* limits)
{
	lf_scan_options options;
	dd_pack pack = lft_pack();
	const lf_scan_parts* out = NULL;

	memset(&options, 0, sizeof options);
	options.intent = intent;
	options.limits = limits != NULL ? *limits : lf_scan_limits_default();
	return DD_EXPECT_OK(t, lf_scan_pack(file, &options, lft_scratch(), &pack, &out, NULL)) && out != NULL ? out
	                                                                                                      : &no_parts;
}

/* The bytes scanned as they are, without a sweep of their cuts. */
static const lf_scan_parts* scan_unswept(dd_test* t, dd_view_u8 file, lf_scan_intent intent,
                                         const lf_scan_limits* limits)
{
	return scan_over(t, lft_reader(file), intent, limits);
}

/* The error text: a scan that reads no picture has a malformed status but may have no text. */
static bool has_error_text(const lf_scan_parts* r)
{
	return lft_block_text(&r->block, r->error.text).len != 0;
}

static bool succeeded(const lf_scan_parts* r)
{
	return lf_scan_has(&r->record, LF_SCAN_SUCCESS);
}

static bool oriented(const lf_scan_parts* r, uint32_t orientation)
{
	return lf_scan_has(&r->record, LF_SCAN_HAS_ORIENTATION) && r->record.orientation == orientation;
}

static dd_string part_text(const lf_scan_parts* r, lf_part part)
{
	return dd_string_of_bytes(lf_scan_parts_bytes(r, part));
}

static const lf_packet_result no_packet = {0};

static const lf_packet_result* packet_of(dd_test* t, dd_view_u8 file)
{
	const lf_packet_result* p = lft_read_packet(t, file);
	return p != NULL ? p : &no_packet;
}

/* Every cut of a file must scan and read its packet without a fault, and a scan that fails must report nothing but the
   format. A large file is cut at every byte near either end, where its boxes are, and at a stride through the media
   data between. Each cut's results are given back to the arena before the next. */
static void sweep_truncations(dd_test* t, dd_view_u8 file, const lf_scan_limits* limits)
{
	const size_t ends = 4096;
	size_t cut;

	for (cut = 0; cut < file.len; cut += cut < ends || file.len - cut <= ends ? 1 : 4093)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const dd_view_u8 part = lft_cut(file, cut);
		const lf_scan_parts* index = scan_unswept(t, part, LF_SCAN_INTENT_INDEX, limits);
		const lf_scan_parts* inspect = scan_unswept(t, part, LF_SCAN_INTENT_INSPECT, limits);
		const lf_packet_result* packet = packet_of(t, part);

		if (has_error_text(index) &&
		    (succeeded(index) || index->record.width != 0 || lf_scan_parts_bytes(index, LF_PART_EXIF).len != 0))
		{
			(void)dd_test_failed_at(t, __FILE__, __LINE__, "a scan that failed reported more than its format");
		}
		if (succeeded(index) != succeeded(inspect) || index->record.width != inspect->record.width)
		{
			(void)dd_test_failed_at(t, __FILE__, __LINE__, "inspect and index disagree");
		}
		if (packet->readable != 0 && cut < 16)
		{
			(void)dd_test_failed_at(t, __FILE__, __LINE__, "a packet was read from a file too short to identify");
		}
		dd_arena_restore(lft_arena(), mark);
	}
}

/* The files swept so far, by a fingerprint of their bytes and whether a Brotli decompressor read them: each is swept
   once. */
typedef struct swept_file
{
	uint64_t hash;
	size_t len;
	bool brotli;
} swept_file;

static swept_file swept[512];
static size_t swept_count;

static bool first_sweep(dd_view_u8 file, bool brotli)
{
	uint64_t hash = UINT64_C(14695981039346656037);
	size_t i;

	for (i = 0; i < file.len; ++i)
	{
		hash = (hash ^ file.p[i]) * UINT64_C(1099511628211);
	}
	for (i = 0; i < swept_count; ++i)
	{
		if (swept[i].hash == hash && swept[i].len == file.len && swept[i].brotli == brotli)
		{
			return false;
		}
	}
	if (swept_count < sizeof swept / sizeof swept[0])
	{
		swept[swept_count].hash = hash;
		swept[swept_count].len = file.len;
		swept[swept_count].brotli = brotli;
		++swept_count;
	}
	return true;
}

/* Every file a test scans is also swept, once for each way its compressed boxes are read. */
static const lf_scan_parts* scan_bytes(dd_test* t, dd_view_u8 file, lf_scan_intent intent, const lf_scan_limits* limits)
{
	if (first_sweep(file, limits != NULL && limits->brotli.decompress != NULL))
	{
		sweep_truncations(t, file, limits);
	}
	return scan_unswept(t, file, intent, limits);
}

static const lf_scan_parts* scanned(dd_test* t, dd_view_u8 file)
{
	return scan_bytes(t, file, LF_SCAN_INTENT_INDEX, NULL);
}

static const lf_scan_parts* inspected(dd_test* t, dd_view_u8 file)
{
	return scan_bytes(t, file, LF_SCAN_INTENT_INSPECT, NULL);
}

/* The structure row with this key, or null. */
static const lf_structure_row* find_row(const lf_scan_parts* r, const char* key)
{
	const lf_structure_row_list rows = lf_scan_parts_structure(r);
	size_t i;
	for (i = 0; i < rows.len; ++i)
	{
		if (dd_string_eq(lft_block_text(&r->block, rows.p[i].key), dd_string_cstr(key)))
		{
			return &rows.p[i];
		}
	}
	return NULL;
}

static bool has_row_named(const lf_scan_parts* r, const char* key)
{
	return find_row(r, key) != NULL;
}

static dd_string row_value(const lf_scan_parts* r, const char* key)
{
	const lf_structure_row* row = find_row(r, key);
	return row != NULL ? lft_block_text(&r->block, row->value) : dd_string_cstr("(none)");
}

static dd_string pixel_format_of(const lf_scan_parts* r)
{
	return lf_short_text_string(&r->record.pixel_format);
}

static dd_string picture_name(const lf_picture_format* format)
{
	uint8_t name[LF_PICTURE_NAME_MAX];
	const size_t n = lf_picture_format_name(format, dd_slice_u8_make(name, sizeof name));
	return dd_string_of_bytes(lft_bytes(name, n <= sizeof name ? n : 0));
}

static bool same_picture(const lf_picture_format* a, const lf_picture_format* b)
{
	return a->chroma == b->chroma && a->bit_depth == b->bit_depth && a->alpha == b->alpha && a->palette == b->palette;
}

static lf_picture_format picture_of(uint32_t chroma, uint32_t bit_depth, uint32_t alpha, uint32_t palette)
{
	lf_picture_format p;
	p.chroma = chroma;
	p.bit_depth = bit_depth;
	p.alpha = alpha;
	p.palette = palette;
	return p;
}

/* ---- HEIF ------------------------------------------------------------------------------------------------------- */

static dd_view_u8 irot(uint32_t degrees)
{
	return lft_iso_box("irot", lft_u8s(1, (int)(degrees / 90)));
}

static dd_view_u8 imir(uint32_t axis)
{
	return lft_iso_box("imir", lft_u8s(1, (int)axis));
}

static dd_view_u8 clap(uint32_t width, uint32_t height)
{
	return lft_iso_box("clap", lft_cat(8, lft_be32(width), lft_be32(1), lft_be32(height), lft_be32(1), lft_be32(0),
	                                   lft_be32(1), lft_be32(0), lft_be32(1)));
}

static dd_view_u8 av1c(bool monochrome, uint32_t subsampling_x, uint32_t subsampling_y, uint32_t bits)
{
	const uint32_t high = bits > 8 ? 1u : 0u;
	const uint32_t twelve = bits == 12 ? 1u : 0u;
	const uint32_t third = (high << 6) | (twelve << 5) | ((monochrome ? 1u : 0u) << 4) | (subsampling_x << 3) |
	                       (subsampling_y << 2);
	return lft_iso_box("av1C", lft_u8s(4, 0x81, bits == 12 ? 0x40 : 0, (int)third, 0));
}

static dd_view_u8 colr_nclx(uint32_t primaries, uint32_t transfer, uint32_t matrix, bool full_range)
{
	return lft_iso_box("colr", lft_cat(5, lft_str("nclx"), lft_be16(primaries), lft_be16(transfer), lft_be16(matrix),
	                                   lft_u8s(1, full_range ? 0x80 : 0)));
}

static dd_view_u8 colr_icc(const char* type, const char* profile)
{
	return lft_iso_box("colr", lft_cat(2, lft_str(type), lft_str(profile)));
}

static dd_view_u8 pasp(uint32_t h, uint32_t v)
{
	return lft_iso_box("pasp", lft_cat(2, lft_be32(h), lft_be32(v)));
}

static dd_view_u8 auxc(const char* urn)
{
	return lft_iso_full_box("auxC", 0, 0, lft_cat(2, lft_str(urn), lft_u8s(1, 0)));
}

/* An uncompressed image's layout, version 0: components of 8 bits each, the i-th the i-th of cmpd, unsampled and
   interleaved by pixel, in one tile. */
static dd_view_u8 uncc(uint32_t components)
{
	lft_buf b = lft_builder();
	uint32_t i;
	lft_put_be32(&b, 0);
	lft_put_be32(&b, components);
	for (i = 0; i < components; ++i)
	{
		lft_put_be16(&b, i);
		lft_put(&b, lft_u8s(3, 7, 0, 0));
	}
	lft_put(&b, lft_u8s(4, 0, 1, 0, 0));
	lft_put_zeros(&b, 20);
	return lft_iso_full_box("uncC", 0, 0, lft_buf_view(&b));
}

/* What each component is: 4, 5, 6 and 7 are red, green, blue and alpha. */
static dd_view_u8 cmpd(const uint32_t* types, size_t n)
{
	lft_buf b = lft_builder();
	size_t i;
	lft_put_be32(&b, (uint32_t)n);
	for (i = 0; i < n; ++i)
	{
		lft_put_be16(&b, types[i]);
	}
	return lft_iso_box("cmpd", lft_buf_view(&b));
}

/* A spec in the test's arena, too large to keep many of on the stack; a spare when the arena refuses, the test
   failed. */
static lft_heif_spec spare_spec;

static lft_heif_spec* bare_spec(void)
{
	lft_heif_spec* s = (lft_heif_spec*)dd_arena_alloc(lft_arena(), sizeof(lft_heif_spec), _Alignof(lft_heif_spec));
	if (s == NULL)
	{
		s = &spare_spec;
	}
	lft_heif_spec_init(s);
	return s;
}

static lft_heif_spec* simple_heic(size_t n_extra, const dd_view_u8* extra)
{
	lft_heif_spec* s = bare_spec();
	lft_simple_heic(s, n_extra, extra);
	return s;
}

static lft_heif_spec* simple_heic_with(dd_view_u8 extra)
{
	return simple_heic(1, &extra);
}

static lft_heif_spec* copy_spec(const lft_heif_spec* from)
{
	lft_heif_spec* s = bare_spec();
	*s = *from;
	return s;
}

/* An image item with its properties, the essential ones true in essential. */
static lft_heif_item* add_image(lft_heif_spec* s, uint32_t id, const char* type, size_t n, const uint32_t* properties,
                                const bool* essential)
{
	lft_heif_item* item = lft_heif_add_item(s, lft_image_item(id, type));
	size_t i;
	for (i = 0; i < n; ++i)
	{
		lft_heif_item_property(item, properties[i], essential[i]);
	}
	return item;
}

/* The common case: ispe at 1, a configuration at 2 that is essential. */
static lft_heif_item* add_coded_image(lft_heif_spec* s, uint32_t id, const char* type)
{
	static const uint32_t properties[2] = {1, 2};
	static const bool essential[2] = {false, true};
	return add_image(s, id, type, 2, properties, essential);
}

static void heif_scan_reads_the_primary_image_s_size_pixel_format_and_metadata(dd_test* t)
{
	lft_heif_spec* s;
	dd_view_u8 file;
	const lf_scan_parts* result;
	const lf_packet_result* packet;

	lft_begin(t);
	s = simple_heic_with(colr_icc("prof", "an icc profile"));
	(void)lft_heif_add_item(s, lft_exif_item(2, 6));
	(void)lft_heif_add_item(s, lft_mime_item(3, "application/rdf+xml", "<x:xmpmeta/>"));
	(void)lft_heif_add_reference(s, "cdsc", 2, 1, 1);
	(void)lft_heif_add_reference(s, "cdsc", 3, 1, 1);
	file = lft_make_heif(s);

	result = scanned(t, file);
	DD_EXPECT(t, succeeded(result));
	DD_EXPECT(t, !has_error_text(result));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_HEIF, result->record.image_format);
	DD_EXPECT_EQ_U64(t, 640, result->record.width);
	DD_EXPECT_EQ_U64(t, 480, result->record.height);
	DD_EXPECT_STR(t, "yuv420", pixel_format_of(result));
	DD_EXPECT_BYTES(t, lft_big_endian_orientation_tiff(6), lf_scan_parts_bytes(result, LF_PART_EXIF));
	DD_EXPECT(t, oriented(result, 6));
	DD_EXPECT(t, !lf_scan_has(&result->record, LF_SCAN_CONTAINER_TRANSFORM));
	DD_EXPECT_STR(t, "<x:xmpmeta/>", part_text(result, LF_PART_XMP));
	DD_EXPECT_STR(t, "an icc profile", part_text(result, LF_PART_ICC));
	DD_EXPECT(t, !lf_locator_present(&result->record.parts[LF_PART_EXIF_THUMBNAIL]));
	DD_EXPECT_EQ_U64(t, 0, lf_scan_parts_structure(result).len);

	packet = packet_of(t, file);
	DD_EXPECT(t, packet->readable != 0);
	DD_EXPECT_STR(t, "<x:xmpmeta/>", lft_block_text(&packet->block, packet->packet));
	lft_end(t);
}

static void heif_rotation_and_mirroring_turn_the_size_and_mark_the_transform(dd_test* t)
{
	const lf_scan_parts* rotated;
	const lf_scan_parts* turned;
	const lf_scan_parts* upside_down;
	const lf_scan_parts* mirrored;
	const lf_scan_parts* both;
	lft_heif_spec* s;

	lft_begin(t);
	rotated = scanned(t, lft_make_heif(simple_heic_with(irot(90))));
	DD_EXPECT_EQ_U64(t, 480, rotated->record.width);
	DD_EXPECT_EQ_U64(t, 640, rotated->record.height);
	DD_EXPECT(t, lf_scan_has(&rotated->record, LF_SCAN_CONTAINER_TRANSFORM));

	turned = scanned(t, lft_make_heif(simple_heic_with(irot(270))));
	DD_EXPECT_EQ_U64(t, 480, turned->record.width);
	DD_EXPECT(t, lf_scan_has(&turned->record, LF_SCAN_CONTAINER_TRANSFORM));

	upside_down = scanned(t, lft_make_heif(simple_heic_with(irot(180))));
	DD_EXPECT_EQ_U64(t, 640, upside_down->record.width);
	DD_EXPECT(t, lf_scan_has(&upside_down->record, LF_SCAN_CONTAINER_TRANSFORM));

	mirrored = scanned(t, lft_make_heif(simple_heic_with(imir(1))));
	DD_EXPECT_EQ_U64(t, 640, mirrored->record.width);
	DD_EXPECT_EQ_U64(t, 480, mirrored->record.height);
	DD_EXPECT(t, lf_scan_has(&mirrored->record, LF_SCAN_CONTAINER_TRANSFORM));

	/* The EXIF orientation is still reported; the flag says it describes the turn already made. */
	s = simple_heic_with(irot(90));
	(void)lft_heif_add_item(s, lft_exif_item(2, 6));
	(void)lft_heif_add_reference(s, "cdsc", 2, 1, 1);
	both = scanned(t, lft_make_heif(s));
	DD_EXPECT(t, oriented(both, 6));
	DD_EXPECT(t, lf_scan_has(&both->record, LF_SCAN_CONTAINER_TRANSFORM));
	lft_end(t);
}

static void heif_clean_aperture_crops_before_the_rotation_turns_it(dd_test* t)
{
	dd_view_u8 crop_and_turn[2];
	const lf_scan_parts* cropped;
	const lf_scan_parts* both;

	lft_begin(t);
	cropped = inspected(t, lft_make_heif(simple_heic_with(clap(600, 400))));
	DD_EXPECT_EQ_U64(t, 600, cropped->record.width);
	DD_EXPECT_EQ_U64(t, 400, cropped->record.height);
	DD_EXPECT(t, !lf_scan_has(&cropped->record, LF_SCAN_CONTAINER_TRANSFORM));
	DD_EXPECT_STR(t, "640 x 480", row_value(cropped, "Stored size"));
	DD_EXPECT_STR(t, "600 x 400", row_value(cropped, "Displayed size"));

	crop_and_turn[0] = clap(600, 400);
	crop_and_turn[1] = irot(90);
	both = scanned(t, lft_make_heif(simple_heic(2, crop_and_turn)));
	DD_EXPECT_EQ_U64(t, 400, both->record.width);
	DD_EXPECT_EQ_U64(t, 600, both->record.height);

	/* A clean aperture that leaves nothing refuses the file, as libheif does. */
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(simple_heic_with(clap(0, 400))))));
	lft_end(t);
}

/* A grid's data: version 0, flags 0, one row and two columns, then its size. */
static dd_view_u8 grid_data(void)
{
	return lft_cat(3, lft_u8s(4, 0, 0, 0, 1), lft_be16(1024), lft_be16(256));
}

static lft_heif_item grid_item(uint32_t size_property)
{
	lft_heif_item grid;
	memset(&grid, 0, sizeof grid);
	grid.id = 10;
	grid.type = "grid";
	grid.data = grid_data();
	grid.in_idat = true;
	grid.extents = 1;
	lft_heif_item_property(&grid, size_property, false);
	return grid;
}

static void heif_grid_takes_its_tiles_format_and_colour_and_its_own_size(dd_test* t)
{
	static const uint32_t properties[3] = {1, 2, 3};
	static const bool essential[3] = {false, true, false};
	lft_heif_spec* s;
	dd_view_u8 file;
	const lf_scan_parts* result;
	uint32_t tile;

	lft_begin(t);
	s = bare_spec();
	s->primary = 10;
	(void)lft_heif_add_property(s, lft_ispe(512, 256));
	(void)lft_heif_add_property(s, lft_hvcc(2, 10, 10));
	(void)lft_heif_add_property(s, colr_nclx(9, 16, 9, false));
	(void)lft_heif_add_property(s, lft_ispe(1024, 256));
	for (tile = 1; tile <= 2; ++tile)
	{
		add_image(s, tile, "hvc1", 3, properties, essential)->hidden = true;
	}
	(void)lft_heif_add_item(s, grid_item(4));
	(void)lft_heif_add_reference(s, "dimg", 10, 2, 1, 2);

	file = lft_make_heif(s);
	result = inspected(t, file);
	DD_EXPECT(t, succeeded(result));
	DD_EXPECT_EQ_U64(t, 1024, result->record.width);
	DD_EXPECT_EQ_U64(t, 256, result->record.height);
	DD_EXPECT_STR(t, "yuv422", pixel_format_of(result));
	DD_EXPECT_STR(t, "1", row_value(result, "Top level images"));
	DD_EXPECT_STR(t, "10", row_value(result, "Primary item id"));
	DD_EXPECT_STR(t, "10 bits", row_value(result, "Luma depth"));
	DD_EXPECT_STR(t, "nclx (coded primaries and transfer)", row_value(result, "Colour profile"));

	/* A grid that names fewer tiles than its rows and columns hold cannot be decoded. */
	s->reference_count = 0;
	(void)lft_heif_add_reference(s, "dimg", 10, 1, 1);
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(s))));
	lft_end(t);
}

static void heif_metadata_idat_several_extents_the_older_xmp_type_iptc_and_the_last_of_each(dd_test* t)
{
	lft_heif_spec* s;
	lft_heif_item exif;
	lft_heif_item first_xmp;
	lft_heif_item old_xmp;
	lft_heif_item iptc;
	lft_heif_item compressed;
	dd_view_u8 file;
	const lf_scan_parts* result;
	const lf_packet_result* packet;
	uint32_t id;

	lft_begin(t);
	s = simple_heic(0, NULL);

	exif = lft_exif_item(2, 3);
	exif.in_idat = true;
	(void)lft_heif_add_item(s, exif);

	first_xmp = lft_mime_item(3, "application/rdf+xml", "<first/>");
	first_xmp.extents = 3;
	(void)lft_heif_add_item(s, first_xmp);

	memset(&old_xmp, 0, sizeof old_xmp);
	old_xmp.id = 4;
	old_xmp.type = "XMP";
	old_xmp.data = lft_str("<older-xmp-type/>");
	old_xmp.extents = 2;
	(void)lft_heif_add_item(s, old_xmp);

	memset(&iptc, 0, sizeof iptc);
	iptc.id = 5;
	iptc.type = "iptc";
	iptc.data = lft_str("iptc records");
	iptc.extents = 1;
	(void)lft_heif_add_item(s, iptc);

	/* Neither of these is XMP: another MIME type, and a compressed packet libheif skips. */
	(void)lft_heif_add_item(s, lft_mime_item(6, "text/plain", "plain text"));
	compressed = lft_mime_item(7, "application/rdf+xml", "deflated");
	compressed.content_encoding = "deflate";
	(void)lft_heif_add_item(s, compressed);

	for (id = 2; id <= 7; ++id)
	{
		(void)lft_heif_add_reference(s, "cdsc", id, 1, 1);
	}

	file = lft_make_heif(s);
	result = inspected(t, file);
	DD_EXPECT(t, succeeded(result));
	DD_EXPECT_BYTES(t, lft_big_endian_orientation_tiff(3), lf_scan_parts_bytes(result, LF_PART_EXIF));
	DD_EXPECT(t, oriented(result, 3));
	DD_EXPECT_STR(t, "<older-xmp-type/>", part_text(result, LF_PART_XMP));
	DD_EXPECT_STR(t, "iptc records", part_text(result, LF_PART_IPTC));

	DD_EXPECT(t, has_row_named(result, "Metadata items (5)"));
	DD_EXPECT_BYTES(t, dd_string_bytes(lft_concat(2, lft_u64_text(exif.data.len), dd_string_cstr(" bytes, item 2"))),
	                dd_string_bytes(row_value(result, "Exif")));
	DD_EXPECT_STR(t, "17 bytes, item 4", row_value(result, "XMP"));
	DD_EXPECT_STR(t, "12 bytes, item 5", row_value(result, "iptc"));

	packet = packet_of(t, file);
	DD_EXPECT(t, packet->readable != 0);
	DD_EXPECT_STR(t, "<older-xmp-type/>", lft_block_text(&packet->block, packet->packet));
	lft_end(t);
}

static void heif_colour_profiles_prof_ricc_and_nclx_with_an_identity_matrix(dd_test* t)
{
	const lf_scan_parts* icc;
	const lf_scan_parts* rgb;
	const lf_scan_parts* none;
	const lf_scan_parts* pq;

	lft_begin(t);
	icc = inspected(t, lft_make_heif(simple_heic_with(colr_icc("rICC", "restricted"))));
	DD_EXPECT_STR(t, "restricted", part_text(icc, LF_PART_ICC));
	DD_EXPECT_STR(t, "ICC", row_value(icc, "Colour profile"));

	/* An identity matrix is decoded as RGB, which libheif names 4:4:4. */
	rgb = inspected(t, lft_make_heif(simple_heic_with(colr_nclx(1, 13, 0, true))));
	DD_EXPECT_STR(t, "yuv444", pixel_format_of(rgb));
	DD_EXPECT_EQ_U64(t, 0, lf_scan_parts_bytes(rgb, LF_PART_ICC).len);
	DD_EXPECT_STR(t, "nclx (coded primaries and transfer)", row_value(rgb, "Colour profile"));
	DD_EXPECT_STR(t, "BT.709 primaries, sRGB transfer, identity matrix (RGB), full range", row_value(rgb, "Colour"));

	/* Unspecified everything, full range, is libheif's own default: no profile at all. */
	none = inspected(t, lft_make_heif(simple_heic_with(colr_nclx(2, 2, 2, true))));
	DD_EXPECT_STR(t, "none", row_value(none, "Colour profile"));
	DD_EXPECT_STR(t, "(none)", row_value(none, "Colour"));

	/* The primaries and transfer an nclx names are reported, whatever the profile beside them; without one, none
	   are. */
	DD_EXPECT_EQ_U64(t, 1, rgb->record.colour_primaries);
	DD_EXPECT_EQ_U64(t, 13, rgb->record.colour_transfer);
	pq = scanned(t, lft_make_heif(simple_heic_with(colr_nclx(12, 16, 0, true))));
	DD_EXPECT_EQ_U64(t, 12, pq->record.colour_primaries);
	DD_EXPECT_EQ_U64(t, 16, pq->record.colour_transfer);
	DD_EXPECT(t, lf_scan_has(&pq->record, LF_SCAN_HDR));
	DD_EXPECT_EQ_U64(t, 2, none->record.colour_primaries);
	DD_EXPECT_EQ_U64(t, 2, icc->record.colour_primaries);

	/* A colour description of a type libheif does not know refuses the file. */
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(simple_heic_with(lft_iso_box("colr", lft_str("what")))))));
	lft_end(t);
}

/* A HEVC still with an auxiliary image of the type given, its data before the meta box. */
static dd_view_u8 with_aux(const char* type, size_t data_bytes)
{
	lft_heif_spec* s = simple_heic(0, NULL);
	lft_heif_item* aux;
	(void)lft_heif_add_property(s, auxc(type));
	aux = add_coded_image(s, 2, "hvc1");
	lft_heif_item_property(aux, 3, false);
	aux->data = lft_fill(data_bytes, 0x22);
	(void)lft_heif_add_reference(s, "auxl", 2, 1, 1);
	s->mdat_first = true;
	return lft_make_heif(s);
}

static void heif_scan_says_the_primary_carries_apple_s_gain_map_from_its_items_reading_none_of_them(dd_test* t)
{
	static const char apple_type[] = "urn:com:apple:photo:2020:aux:hdrgainmap";
	dd_view_u8 apple;
	dd_view_u8 large;
	lft_counting_file s;

	lft_begin(t);
	apple = with_aux(apple_type, 32);
	DD_EXPECT(t, succeeded(scanned(t, apple)));
	DD_EXPECT(t, lf_scan_has(&scanned(t, apple)->record, LF_SCAN_GAIN_MAP));
	DD_EXPECT(t, lf_scan_has(&inspected(t, apple)->record, LF_SCAN_GAIN_MAP));

	/* Over a stream, the gain map's own data is never read to say so. */
	large = with_aux(apple_type, 300000);
	lft_counting_file_init(&s, large);
	DD_EXPECT(t, lf_scan_has(&scan_over(t, &s.reader, LF_SCAN_INTENT_INDEX, NULL)->record, LF_SCAN_GAIN_MAP));
	DD_EXPECT(t, s.returned < large.len / 2);

	/* Another auxiliary image - a depth map - is no gain map, and nor is a picture without any. */
	DD_EXPECT(t, !lf_scan_has(&scanned(t, with_aux("urn:mpeg:hevc:2015:auxid:2", 32))->record, LF_SCAN_GAIN_MAP));
	DD_EXPECT(t, !lf_scan_has(&scanned(t, lft_make_heif(simple_heic(0, NULL)))->record, LF_SCAN_GAIN_MAP));
	lft_end(t);
}

static void heif_auxiliary_images_alpha_with_premultiplication_depth_and_thumbnails(dd_test* t)
{
	lft_heif_spec* s;
	lft_heif_spec* unnamed;
	uint32_t alpha_index;
	uint32_t depth_index;
	uint32_t mono_index;
	dd_view_u8 file;
	const lf_scan_parts* result;
	lft_heif_item* item;

	lft_begin(t);
	s = simple_heic_with(pasp(4, 3));
	alpha_index = lft_heif_add_property(s, auxc("urn:mpeg:hevc:2015:auxid:1"));
	depth_index = lft_heif_add_property(s, auxc("urn:mpeg:hevc:2015:auxid:2"));
	mono_index = lft_heif_add_property(s, lft_hvcc(0, 8, 8));

	item = lft_heif_add_item(s, lft_image_item(2, "hvc1"));
	lft_heif_item_property(item, 1, false);
	lft_heif_item_property(item, mono_index, true);
	lft_heif_item_property(item, alpha_index, false);
	item = lft_heif_add_item(s, lft_image_item(3, "hvc1"));
	lft_heif_item_property(item, 1, false);
	lft_heif_item_property(item, mono_index, true);
	lft_heif_item_property(item, depth_index, false);
	(void)add_coded_image(s, 4, "hvc1");
	(void)add_coded_image(s, 5, "hvc1");
	(void)lft_heif_add_reference(s, "auxl", 2, 1, 1);
	(void)lft_heif_add_reference(s, "auxl", 3, 1, 1);
	(void)lft_heif_add_reference(s, "thmb", 4, 1, 1);
	(void)lft_heif_add_reference(s, "thmb", 5, 1, 1);
	(void)lft_heif_add_reference(s, "prem", 1, 1, 2);

	file = lft_make_heif(s);
	result = inspected(t, file);
	DD_EXPECT(t, succeeded(result));
	DD_EXPECT_STR(t, "yuv420", pixel_format_of(result));
	/* The alpha image goes with the picture's samples, as the legacy name never said. */
	DD_EXPECT_STR(t, "yuva420", picture_name(&result->record.picture));
	DD_EXPECT_STR(t, "present, premultiplied", row_value(result, "Alpha channel"));
	DD_EXPECT_STR(t, "4:3", row_value(result, "Pixel aspect ratio"));
	DD_EXPECT_STR(t, "2", row_value(result, "Thumbnails"));
	DD_EXPECT_STR(t, "1", row_value(result, "Depth images"));
	DD_EXPECT_STR(t, "2", row_value(result, "Auxiliary images"));
	DD_EXPECT_STR(t, "1", row_value(result, "Top level images"));

	/* Thumbnails are counted, never located: libfiles does not decode HEVC. */
	DD_EXPECT(t, !lf_locator_present(&result->record.parts[LF_PART_JFIF_THUMBNAIL]) &&
	                 !lf_locator_present(&result->record.parts[LF_PART_EXIF_THUMBNAIL]) &&
	                 !lf_locator_present(&result->record.parts[LF_PART_TIFF_THUMBNAIL]));

	/* An auxiliary image that does not say what it is refuses the file. */
	unnamed = copy_spec(s);
	unnamed->items[1].property_count -= 1;
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(unnamed))));
	lft_end(t);
}

static void heif_picture_has_the_alpha_libheif_finds_an_uncompressed_image_s_own_and_a_grid_s_tiles(dd_test* t)
{
	static const uint32_t rgba_types[4] = {4, 5, 6, 7};
	static const uint32_t unci_properties[3] = {1, 2, 3};
	static const bool unci_essential[3] = {false, true, true};
	static const uint32_t alpha_properties[3] = {1, 5, 4};
	static const bool alpha_essential[3] = {false, true, false};
	lft_heif_spec* unci;
	lft_heif_spec* s;
	const lf_scan_parts* uncompressed;
	dd_view_u8 file;
	const lf_scan_parts* tiled;
	uint32_t tile;

	lft_begin(t);
	/* Red, green, blue and alpha, uncompressed: the alpha is a component, not an image. */
	unci = bare_spec();
	(void)lft_heif_add_property(unci, lft_ispe(64, 32));
	(void)lft_heif_add_property(unci, uncc(4));
	(void)lft_heif_add_property(unci, cmpd(rgba_types, 4));
	(void)add_image(unci, 1, "unci", 3, unci_properties, unci_essential);

	uncompressed = inspected(t, lft_make_heif(unci));
	DD_EXPECT(t, succeeded(uncompressed));
	DD_EXPECT_STR(t, "present", row_value(uncompressed, "Alpha channel"));
	DD_EXPECT_STR(t, "rgba", picture_name(&uncompressed->record.picture));

	/* A grid with no alpha image of its own, whose tiles each have one. */
	s = bare_spec();
	s->primary = 10;
	(void)lft_heif_add_property(s, lft_ispe(512, 256));
	(void)lft_heif_add_property(s, lft_hvcc(2, 10, 10));
	(void)lft_heif_add_property(s, lft_ispe(1024, 256));
	(void)lft_heif_add_property(s, auxc("urn:mpeg:hevc:2015:auxid:1"));
	(void)lft_heif_add_property(s, lft_hvcc(0, 8, 8));
	for (tile = 1; tile <= 2; ++tile)
	{
		add_coded_image(s, tile, "hvc1")->hidden = true;
		(void)add_image(s, tile + 2, "hvc1", 3, alpha_properties, alpha_essential);
		(void)lft_heif_add_reference(s, "auxl", tile + 2, 1, tile);
	}
	(void)lft_heif_add_item(s, grid_item(3));
	(void)lft_heif_add_reference(s, "dimg", 10, 2, 1, 2);

	file = lft_make_heif(s);
	tiled = inspected(t, file);
	DD_EXPECT(t, succeeded(tiled));
	DD_EXPECT_STR(t, "present", row_value(tiled, "Alpha channel"));
	DD_EXPECT_STR(t, "yuva422 10bit", picture_name(&tiled->record.picture));
	DD_EXPECT(t, same_picture(&scanned(t, file)->record.picture, &tiled->record.picture));
	lft_end(t);
}

/* An AVIF of one 300 x 200 image of the configuration given. */
static dd_view_u8 avif_of(dd_view_u8 config)
{
	lft_heif_spec* s = bare_spec();
	s->major = "avif";
	s->brands[0] = "avif";
	s->brands[1] = "mif1";
	s->brands[2] = "miaf";
	s->brand_count = 3;
	(void)lft_heif_add_property(s, lft_ispe(300, 200));
	(void)lft_heif_add_property(s, config);
	(void)add_coded_image(s, 1, "av01");
	return lft_make_heif(s);
}

static void avif_scan_reads_the_av1_configuration_s_chroma_and_depth(dd_test* t)
{
	const lf_scan_parts* mono;
	lf_picture_format gray;

	lft_begin(t);
	mono = inspected(t, avif_of(av1c(true, 1, 1, 8)));
	DD_EXPECT_STR(t, "grayscale", pixel_format_of(mono));
	DD_EXPECT_STR(t, "8 bits", row_value(mono, "Luma depth"));
	gray = picture_of(LF_CHROMA_FORMAT_GRAY, 8, 0, 0);
	DD_EXPECT(t, same_picture(&mono->record.picture, &gray));

	DD_EXPECT_STR(t, "yuv420", pixel_format_of(scanned(t, avif_of(av1c(false, 1, 1, 10)))));
	DD_EXPECT_STR(t, "yuv422", pixel_format_of(scanned(t, avif_of(av1c(false, 1, 0, 8)))));
	DD_EXPECT_STR(t, "yuv444", pixel_format_of(scanned(t, avif_of(av1c(false, 0, 0, 12)))));
	DD_EXPECT_STR(t, "12 bits", row_value(inspected(t, avif_of(av1c(false, 0, 0, 12))), "Luma depth"));

	/* The picture names the depth the configuration states, as a video stream's does. */
	DD_EXPECT_STR(t, "yuv420 10bit", picture_name(&scanned(t, avif_of(av1c(false, 1, 1, 10)))->record.picture));
	DD_EXPECT_STR(t, "yuv422", picture_name(&scanned(t, avif_of(av1c(false, 1, 0, 8)))->record.picture));
	DD_EXPECT_STR(t, "yuv444 12bit", picture_name(&scanned(t, avif_of(av1c(false, 0, 0, 12)))->record.picture));

	/* Subsampled vertically alone is no chroma format libheif knows, so its pixel format is named rgb; the picture's
	   chroma is unknown, for that is what it is. */
	DD_EXPECT_STR(t, "rgb", pixel_format_of(scanned(t, avif_of(av1c(false, 0, 1, 8)))));
	DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_UNKNOWN, scanned(t, avif_of(av1c(false, 0, 1, 8)))->record.picture.chroma);
	lft_end(t);
}

/* A still of one 300 x 200 image of the configuration and item type given, as a scan reads its picture. */
static lf_picture_format still_picture(dd_test* t, dd_view_u8 config, const char* item_type)
{
	lft_heif_spec* s = bare_spec();
	if (strcmp(item_type, "av01") == 0)
	{
		s->major = "avif";
		s->brands[0] = "avif";
		s->brands[1] = "mif1";
		s->brands[2] = "miaf";
		s->brand_count = 3;
	}
	(void)lft_heif_add_property(s, lft_ispe(300, 200));
	(void)lft_heif_add_property(s, config);
	(void)add_coded_image(s, 1, item_type);
	return scanned(t, lft_make_heif(s))->record.picture;
}

/* The same record as a video stream's sample entry reads it. */
static lf_picture_format video_picture(dd_test* t, bool av1, dd_view_u8 config)
{
	lf_video_header h;
	lf_video_draft draft;
	const dd_view_u8 record = lft_from(config, 8);

	lf_video_header_reset(&h);
	DD_EXPECT(t, av1 ? lf_parse_av1_config(record, lft_arena(), &h) : lf_parse_hevc_config(record, lft_arena(), &h));
	memset(&draft, 0, sizeof draft);
	lf_apply_video_header(&h, &draft);
	return picture_of(draft.chroma, draft.bit_depth, draft.alpha ? 1u : 0u, 0u);
}

static void a_heif_still_and_a_video_read_the_same_hvcc_and_av1c_records_as_the_same_picture(dd_test* t)
{
	/* libheif and FFmpeg part ways only over records that are malformed: a well-formed one reads as the same chroma and
	   depth in each, so the two readers share this test rather than their code. */
	static const uint32_t hevc[5][2] = {{0, 8}, {1, 8}, {1, 10}, {2, 10}, {3, 12}};
	static const uint32_t av1[4][4] = {{1, 1, 1, 8}, {0, 1, 1, 10}, {0, 1, 0, 8}, {0, 0, 0, 12}};
	size_t i;

	lft_begin(t);
	for (i = 0; i < 5; ++i)
	{
		const dd_view_u8 config = lft_hvcc(hevc[i][0], hevc[i][1], hevc[i][1]);
		const lf_picture_format still = still_picture(t, config, "hvc1");
		const lf_picture_format video = video_picture(t, false, config);
		DD_EXPECT(t, still.chroma != (uint32_t)LF_CHROMA_FORMAT_UNKNOWN);
		DD_EXPECT(t, same_picture(&still, &video));
	}
	for (i = 0; i < 4; ++i)
	{
		const dd_view_u8 config = av1c(av1[i][0] != 0, av1[i][1], av1[i][2], av1[i][3]);
		const lf_picture_format still = still_picture(t, config, "av01");
		const lf_picture_format video = video_picture(t, true, config);
		DD_EXPECT(t, still.chroma != (uint32_t)LF_CHROMA_FORMAT_UNKNOWN);
		DD_EXPECT(t, same_picture(&still, &video));
	}
	lft_end(t);
}

/* A HEVC image whose only properties are a configuration and the property given, with a size or not. */
static dd_view_u8 camera_heif(dd_view_u8 cmin)
{
	static const uint32_t properties[2] = {1, 2};
	static const bool essential[2] = {true, false};
	lft_heif_spec* s = bare_spec();
	(void)lft_heif_add_property(s, lft_hvcc(1, 8, 8));
	(void)lft_heif_add_property(s, cmin);
	(void)add_image(s, 1, "hvc1", 2, properties, essential);
	return lft_make_heif(s);
}

/* An rref of the reference types given, four characters each. */
static dd_view_u8 required(const char* const* types, size_t n)
{
	lft_buf b = lft_builder();
	size_t i;
	lft_put_u8(&b, (uint32_t)n);
	for (i = 0; i < n; ++i)
	{
		lft_put_text(&b, types[i]);
	}
	return lft_iso_full_box("rref", 0, 0, lft_buf_view(&b));
}

static void heif_files_libheif_refuses_are_refused(dd_test* t)
{
	static const char* const dimg_cdsc[2] = {"dimg", "cdsc"};
	static const char* const dimg_tbas[2] = {"dimg", "tbas"};
	static const uint32_t ispe_only[1] = {1};
	static const bool not_essential[1] = {false};
	static const uint32_t size_config[2] = {1, 2};
	static const bool config_essential[2] = {false, true};
	static const uint32_t config_only[1] = {1};
	static const bool essential_one[1] = {true};
	lft_heif_spec* hidden;
	lft_heif_spec* missing;
	lft_heif_spec* no_config;
	lft_heif_spec* essential;
	lft_heif_spec* zero;
	lft_heif_spec* orphan;
	lft_heif_spec* brands;
	lft_heif_spec* sizeless;
	const lf_scan_parts* unread;
	const lf_scan_parts* no_size;
	lft_heif_item* primary;

	lft_begin(t);
	/* The primary item hidden, missing, or not an image. */
	hidden = simple_heic(0, NULL);
	hidden->items[0].hidden = true;
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(hidden))));

	missing = simple_heic(0, NULL);
	missing->primary = 9;
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(missing))));

	/* A HEVC image without its configuration cannot be decoded. */
	no_config = bare_spec();
	(void)lft_heif_add_property(no_config, lft_ispe(64, 64));
	(void)add_image(no_config, 1, "hvc1", 1, ispe_only, not_essential);
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(no_config))));

	/* An essential property libheif cannot read. */
	essential = simple_heic_with(lft_iso_box("zzzz", lft_str("unknown")));
	primary = &essential->items[0];
	primary->property_essential[primary->property_count - 1] = true;
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(essential))));
	DD_EXPECT(t, succeeded(scanned(t, lft_make_heif(simple_heic_with(lft_iso_box("zzzz", lft_str("unknown")))))));

	/* A zero image size, a thumbnail of nothing, and no brand libheif reads. */
	zero = bare_spec();
	(void)lft_heif_add_property(zero, lft_ispe(0, 64));
	(void)lft_heif_add_property(zero, lft_hvcc(1, 8, 8));
	(void)add_image(zero, 1, "hvc1", 2, size_config, config_essential);
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(zero))));

	orphan = simple_heic(0, NULL);
	(void)add_coded_image(orphan, 2, "hvc1");
	(void)lft_heif_add_reference(orphan, "thmb", 2, 1, 7);
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(orphan))));

	brands = simple_heic(0, NULL);
	brands->brands[0] = "abcd";
	brands->brand_count = 1;
	unread = scanned(t, lft_make_heif(brands));
	DD_EXPECT(t, has_error_text(unread));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_HEIF, unread->record.image_format);
	DD_EXPECT(t, !succeeded(unread));
	DD_EXPECT_EQ_U64(t, 0, packet_of(t, lft_make_heif(brands))->readable);

	/* An image without a size reads, but not as a success. */
	sizeless = bare_spec();
	(void)lft_heif_add_property(sizeless, lft_hvcc(1, 8, 8));
	(void)add_image(sizeless, 1, "hvc1", 1, config_only, essential_one);
	no_size = scanned(t, lft_make_heif(sizeless));
	DD_EXPECT(t, !has_error_text(no_size));
	DD_EXPECT(t, !succeeded(no_size));
	DD_EXPECT_STR(t, "yuv420", pixel_format_of(no_size));

	/* Unless it has a camera model, which needs one; a model libheif cannot parse is passed over. */
	DD_EXPECT(t, has_error_text(
					 scanned(t, camera_heif(lft_iso_full_box("cmin", 0, 0,
	                                                         lft_cat(3, lft_be32(1), lft_be32(2), lft_be32(3)))))));
	DD_EXPECT(t, !has_error_text(scanned(t, camera_heif(lft_iso_full_box("cmin", 0, 0, lft_be32(1))))));

	/* An image that requires a reference type libheif does not process cannot be decoded. */
	DD_EXPECT(t, succeeded(scanned(t, lft_make_heif(simple_heic_with(required(dimg_cdsc, 2))))));
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(simple_heic_with(required(dimg_tbas, 2))))));

	/* A scaling with a zero term, and a property cut short that libheif parses only to keep. */
	DD_EXPECT(t, has_error_text(
					 scanned(t, lft_make_heif(simple_heic_with(lft_iso_full_box("iscl", 0, 0,
	                                                                            lft_cat(4, lft_be16(1), lft_be16(0),
	                                                                                    lft_be16(1), lft_be16(1))))))));
	DD_EXPECT(t, succeeded(scanned(t, lft_make_heif(simple_heic_with(lft_iso_box("a1op", lft_u8s(1, 0)))))));
	DD_EXPECT(t, has_error_text(
					 scanned(t, lft_make_heif(simple_heic_with(lft_iso_box("a1op", dd_view_u8_make(NULL, 0)))))));
	lft_end(t);
}

static void heif_boxes_a_64_bit_meta_size_a_media_box_to_the_end_the_meta_box_last(dd_test* t)
{
	lft_heif_spec* large;
	lft_heif_spec* to_end;
	lft_heif_spec* last;
	const lf_scan_parts* open_ended;
	const lf_scan_parts* meta_last;

	lft_begin(t);
	large = simple_heic(0, NULL);
	large->large_meta_header = true;
	DD_EXPECT(t, succeeded(scanned(t, lft_make_heif(large))));

	to_end = simple_heic(0, NULL);
	(void)lft_heif_add_item(to_end, lft_exif_item(2, 8));
	(void)lft_heif_add_reference(to_end, "cdsc", 2, 1, 1);
	to_end->mdat_to_end = true;
	open_ended = scanned(t, lft_make_heif(to_end));
	DD_EXPECT(t, succeeded(open_ended));
	DD_EXPECT(t, oriented(open_ended, 8));

	last = simple_heic(0, NULL);
	(void)lft_heif_add_item(last, lft_exif_item(2, 5));
	(void)lft_heif_add_reference(last, "cdsc", 2, 1, 1);
	last->mdat_first = true;
	meta_last = scanned(t, lft_make_heif(last));
	DD_EXPECT(t, succeeded(meta_last));
	DD_EXPECT(t, oriented(meta_last, 5));
	lft_end(t);
}

/* An entity group of the entities given. */
static dd_view_u8 entity_group(const char* type, const uint32_t* entities, size_t n)
{
	lft_buf b = lft_builder();
	size_t i;
	lft_put_be32(&b, 1);
	lft_put_be32(&b, (uint32_t)n);
	for (i = 0; i < n; ++i)
	{
		lft_put_be32(&b, entities[i]);
	}
	return lft_iso_full_box(type, 0, 0, lft_buf_view(&b));
}

static dd_view_u8 dref(uint32_t count)
{
	return lft_iso_box("dinf", lft_iso_full_box("dref", 0, 0,
	                                            lft_cat(2, lft_be32(count),
	                                                    lft_iso_full_box("url ", 0, 1, dd_view_u8_make(NULL, 0)))));
}

static lft_heif_spec* with_meta_box(dd_view_u8 box)
{
	lft_heif_spec* s = simple_heic(0, NULL);
	s->meta_boxes[0] = box;
	s->meta_box_count = 1;
	return s;
}

/* Boxes nested depth deep from the meta box. */
static dd_view_u8 nested_heif(int depth)
{
	dd_view_u8 box = lft_iso_box("free", dd_view_u8_make(NULL, 0));
	int i;
	for (i = 1; i < depth; ++i)
	{
		box = lft_iso_box("dinf", box);
	}
	return lft_make_heif(with_meta_box(box));
}

static dd_view_u8 with_box(dd_view_u8 file, uint32_t high)
{
	return lft_cat(6, file, lft_be32(1), lft_str("free"), lft_be32(high), lft_be32(0), lft_zeros(16));
}

static void heif_boxes_the_scan_has_no_use_for_are_checked_as_libheif_checks_them(dd_test* t)
{
	static const uint32_t pair[2] = {1, 2};
	static const uint32_t one[1] = {1};
	lft_heif_spec* well_formed;
	lft_heif_spec* earlier;
	dd_view_u8 file;

	lft_begin(t);
	well_formed = simple_heic(0, NULL);
	well_formed->meta_boxes[0] = lft_iso_box("grpl",
	                                         lft_cat(2, entity_group("altr", pair, 2), entity_group("ster", pair, 2)));
	well_formed->meta_boxes[1] = dref(1);
	well_formed->meta_box_count = 2;
	file = lft_make_heif(well_formed);
	DD_EXPECT(t, succeeded(scanned(t, file)));

	/* An entity group that claims more entities than it holds, a stereo pair of one image, and a data reference box
	   declaring more boxes than it holds each refuse the file. */
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(with_meta_box(
											   lft_iso_box("grpl", lft_iso_full_box("altr", 0, 0,
	                                                                                lft_cat(3, lft_be32(1), lft_be32(5),
	                                                                                        lft_be32(1)))))))));
	DD_EXPECT(t, has_error_text(
					 scanned(t, lft_make_heif(with_meta_box(lft_iso_box("grpl", entity_group("ster", one, 1)))))));

	/* Though a pyramid group libheif cannot parse is passed over. */
	DD_EXPECT(t, succeeded(scanned(t, lft_make_heif(with_meta_box(
										  lft_iso_box("grpl", lft_iso_full_box("pymd", 0, 0,
	                                                                           lft_cat(3, lft_be32(1), lft_be32(5),
	                                                                                   lft_be32(1)))))))));
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(with_meta_box(dref(2))))));

	/* libheif follows boxes twenty deep from the meta box, and no deeper. */
	DD_EXPECT(t, succeeded(scanned(t, nested_heif(20))));
	DD_EXPECT(t, has_error_text(scanned(t, nested_heif(21))));

	/* Every meta box is parsed, and the last one read: an earlier one libheif cannot parse refuses the file, and one it
	   can is passed over. */
	earlier = simple_heic(0, NULL);
	earlier->before_meta = lft_iso_full_box("meta", 0, 0,
	                                        lft_iso_full_box("hdlr", 0, 0,
	                                                         lft_cat(4, lft_be32(0), lft_str("none"), lft_zeros(12),
	                                                                 lft_u8s(1, 0))));
	DD_EXPECT(t, succeeded(scanned(t, lft_make_heif(earlier))));
	earlier->before_meta = lft_iso_full_box("meta", 1, 0, dd_view_u8_make(NULL, 0));
	DD_EXPECT(t, has_error_text(scanned(t, lft_make_heif(earlier))));

	/* A top-level box's 64-bit size past libheif's limit refuses the file, even after the meta box. */
	DD_EXPECT(t, succeeded(scanned(t, with_box(file, 0x0FFFFFFF))));
	DD_EXPECT(t, has_error_text(scanned(t, with_box(file, 0x10000000))));
	lft_end(t);
}

static void heif_over_a_stream_reads_the_boxes_and_the_metadata_never_the_image_data(dd_test* t)
{
	lft_heif_spec* s;
	dd_view_u8 file;
	lft_counting_file stream;
	const lf_scan_parts* result;
	const lf_scan_parts* memory;

	lft_begin(t);
	s = simple_heic(0, NULL);
	s->items[0].data = lft_fill(300000, 0x11);
	(void)lft_heif_add_item(s, lft_mime_item(2, "application/rdf+xml", "<x/>"));
	(void)lft_heif_add_reference(s, "cdsc", 2, 1, 1);
	s->mdat_first = true;
	file = lft_make_heif(s);

	lft_counting_file_init(&stream, file);
	result = scan_over(t, &stream.reader, LF_SCAN_INTENT_INDEX, NULL);
	DD_EXPECT(t, succeeded(result));
	DD_EXPECT_STR(t, "<x/>", part_text(result, LF_PART_XMP));
	DD_EXPECT(t, stream.returned < file.len / 2);
	DD_EXPECT(t, stream.reads <= 3);

	/* The same from memory, which also cuts the file short. */
	memory = scanned(t, file);
	DD_EXPECT_STR(t, "<x/>", part_text(memory, LF_PART_XMP));
	lft_end(t);
}

/* ---- JPEG XL ---------------------------------------------------------------------------------------------------- */

static dd_view_u8 exif_box(uint32_t orientation)
{
	return lft_iso_box("Exif", lft_cat(2, lft_be32(0), lft_big_endian_orientation_tiff(orientation)));
}

/* The JPEG XL parts a scan holds at once, as the bytes are read from memory. */
static size_t jxl_parts_held(dd_view_u8 file)
{
	lf_file f;
	lf_file_init_memory(&f, file);
	return lf_jxl_parts_held(&f, lft_scratch());
}

/* A Brotli decompressor for a test: each box is offered what the scan allows it, expand says how much it would
   decompress to, and the sizes offered and the total returned are kept. Each output is made in the arena the scan gives
   it. */
typedef struct expanding_decompressor
{
	size_t (*expand)(size_t max_size);
	size_t asked[16];
	size_t asked_count;
	uint64_t returned;
} expanding_decompressor;

static bool expanding_decompress(void* ctx, dd_view_u8 compressed, dd_string box_type, size_t max_size, dd_arena* arena,
                                 dd_view_u8* out)
{
	expanding_decompressor* self = (expanding_decompressor*)ctx;
	const size_t size = self->expand(max_size);
	dd_slice_u8 bytes;

	(void)compressed;
	(void)box_type;
	if (self->asked_count < sizeof self->asked / sizeof self->asked[0])
	{
		self->asked[self->asked_count] = max_size;
	}
	++self->asked_count;
	if (size > max_size)
	{
		return false;
	}
	bytes = dd_arena_bytes(arena, size);
	if (bytes.p == NULL && size != 0)
	{
		return false;
	}
	self->returned += size;
	*out = lft_view(bytes);
	return true;
}

static size_t expand_fully(size_t max_size)
{
	return max_size;
}

static size_t expand_to_ten_mib(size_t max_size)
{
	const size_t ten = 10u * 1024u * 1024u;
	return max_size < ten ? max_size : ten;
}

static dd_view_u8 jxl_sized(uint32_t width, uint32_t height, uint32_t orientation)
{
	lft_jxl_header h = lft_jxl_header_default();
	h.width = width;
	h.height = height;
	h.orientation = orientation;
	return lft_codestream(&h);
}

static dd_view_u8 jxl_default(void)
{
	const lft_jxl_header h = lft_jxl_header_default();
	return lft_codestream(&h);
}

static dd_view_u8 jxl_channels(bool grey, bool alpha, bool premultiplied)
{
	lft_jxl_header h = lft_jxl_header_default();
	h.grey = grey;
	h.alpha = alpha;
	h.premultiplied = premultiplied;
	return lft_codestream(&h);
}

static void jxl_bare_codestream_gives_its_size_orientation_and_channels(dd_test* t)
{
	const lf_scan_parts* rgb;
	const lf_scan_parts* small;
	const lf_packet_result* packet;
	lf_picture_format expected;
	lft_jxl_header h;

	lft_begin(t);
	rgb = scanned(t, jxl_sized(640, 480, 6));
	DD_EXPECT(t, succeeded(rgb));
	DD_EXPECT(t, !has_error_text(rgb));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_JXL, rgb->record.image_format);
	DD_EXPECT_EQ_U64(t, 640, rgb->record.width);
	DD_EXPECT_EQ_U64(t, 480, rgb->record.height);
	DD_EXPECT(t, oriented(rgb, 6));
	DD_EXPECT(t, !lf_scan_has(&rgb->record, LF_SCAN_CONTAINER_TRANSFORM));
	DD_EXPECT_STR(t, "rgb", pixel_format_of(rgb));

	DD_EXPECT_STR(t, "grayscale", pixel_format_of(scanned(t, jxl_channels(true, false, false))));
	DD_EXPECT_STR(t, "grayscale", pixel_format_of(scanned(t, jxl_channels(true, true, false))));
	DD_EXPECT_STR(t, "rgba", pixel_format_of(scanned(t, jxl_channels(false, true, false))));
	DD_EXPECT_STR(t, "rgba", pixel_format_of(scanned(t, jxl_channels(false, true, true))));

	/* The picture keeps the alpha a gray image's legacy name drops. */
	expected = picture_of(LF_CHROMA_FORMAT_RGB, 8, 0, 0);
	DD_EXPECT(t, same_picture(&rgb->record.picture, &expected));
	DD_EXPECT_STR(t, "gray", picture_name(&scanned(t, jxl_channels(true, false, false))->record.picture));
	DD_EXPECT_STR(t, "graya", picture_name(&scanned(t, jxl_channels(true, true, false))->record.picture));
	DD_EXPECT_STR(t, "rgba", picture_name(&scanned(t, jxl_channels(false, true, false))->record.picture));

	h = lft_jxl_header_default();
	h.width = 256;
	h.height = 128;
	h.small = true;
	small = scanned(t, lft_codestream(&h));
	DD_EXPECT_EQ_U64(t, 256, small->record.width);
	DD_EXPECT_EQ_U64(t, 128, small->record.height);

	/* A bare codestream has nowhere to keep a packet, so it has none. */
	packet = packet_of(t, jxl_default());
	DD_EXPECT(t, packet->readable != 0);
	DD_EXPECT_EQ_U64(t, 0, lft_block_text(&packet->block, packet->packet).len);
	lft_end(t);
}

static void jxl_container_gives_its_metadata_boxes_and_the_exif_orientation_wins(dd_test* t)
{
	dd_view_u8 file;
	const lf_scan_parts* result;
	const lf_packet_result* packet;

	lft_begin(t);
	file = lft_container(3, exif_box(8), lft_iso_box("xml ", lft_str("<x:xmpmeta/>")),
	                     lft_iso_box("jxlc", jxl_sized(64, 48, 3)));
	result = inspected(t, file);
	DD_EXPECT(t, succeeded(result));
	DD_EXPECT_EQ_U64(t, 64, result->record.width);
	DD_EXPECT_BYTES(t, lft_big_endian_orientation_tiff(8), lf_scan_parts_bytes(result, LF_PART_EXIF));
	DD_EXPECT(t, oriented(result, 8));
	DD_EXPECT_STR(t, "<x:xmpmeta/>", part_text(result, LF_PART_XMP));
	DD_EXPECT(t, has_row_named(result, "Boxes (5)"));
	DD_EXPECT_STR(t, "3", row_value(result, "Orientation"));

	packet = packet_of(t, file);
	DD_EXPECT(t, packet->readable != 0);
	DD_EXPECT_STR(t, "<x:xmpmeta/>", lft_block_text(&packet->block, packet->packet));
	lft_end(t);
}

static void jxl_headers_split_across_partial_codestream_boxes_read_whole(dd_test* t)
{
	dd_view_u8 all;
	const lf_scan_parts* result;
	const lf_scan_parts* disordered;
	lft_jxl_header h;

	lft_begin(t);
	h = lft_jxl_header_default();
	h.width = 320;
	h.height = 200;
	h.alpha = true;
	all = lft_codestream(&h);

	/* The headers cut after five bytes, with the metadata boxes between the two parts. */
	result = scanned(t, lft_container(4, lft_jxlp(0, false, lft_cut(all, 5)), exif_box(1),
	                                  lft_iso_box("xml ", lft_str("<p/>")), lft_jxlp(1, true, lft_from(all, 5))));
	DD_EXPECT(t, succeeded(result));
	DD_EXPECT_EQ_U64(t, 320, result->record.width);
	DD_EXPECT_EQ_U64(t, 200, result->record.height);
	DD_EXPECT_STR(t, "rgba", pixel_format_of(result));
	DD_EXPECT(t, oriented(result, 1));
	DD_EXPECT_STR(t, "<p/>", part_text(result, LF_PART_XMP));

	/* A part out of order is a fault in a version 0 file: the boxes before it stand. */
	disordered = scanned(t, lft_container(3, exif_box(2), lft_jxlp(1, true, lft_from(all, 5)),
	                                      lft_jxlp(0, false, lft_cut(all, 5))));
	DD_EXPECT(t, !succeeded(disordered));
	DD_EXPECT(t, oriented(disordered, 2));
	lft_end(t);
}

static void jxl_headers_cut_into_a_part_for_every_byte_read_as_they_do_whole(dd_test* t)
{
	lft_jxl_header h;
	dd_view_u8 all;
	lft_buf file;
	const lf_scan_parts* split;
	uint32_t index = 0;
	size_t i;

	lft_begin(t);
	/* Named channels make headers of more than a kilobyte, which libjxl reads again as each part arrives. */
	h = lft_jxl_header_default();
	h.width = 200;
	h.height = 100;
	h.named_channels = 8;
	h.name_length = 160;
	all = lft_codestream(&h);
	DD_EXPECT_STR(t, "rgba", pixel_format_of(scanned(t, all)));

	/* Each byte in a part of its own, and an empty part before each, which gives the headers nothing new to read. The
	   file is too large to cut at every byte. */
	file = lft_builder();
	lft_put(&file, lft_jxl_signature());
	lft_put(&file, lft_jxl_ftyp());
	for (i = 0; i < all.len; ++i)
	{
		lft_put(&file, lft_jxlp(index++, false, dd_view_u8_make(NULL, 0)));
		lft_put(&file, lft_jxlp(index++, i + 1 == all.len, dd_view_u8_make(all.p + i, 1)));
	}
	lft_put(&file, lft_iso_box("xml ", lft_str("<after/>")));

	split = scan_unswept(t, lft_buf_view(&file), LF_SCAN_INTENT_INDEX, NULL);
	DD_EXPECT(t, succeeded(split));
	DD_EXPECT_EQ_U64(t, 200, split->record.width);
	DD_EXPECT_EQ_U64(t, 100, split->record.height);
	DD_EXPECT_STR(t, "rgba", pixel_format_of(split));
	DD_EXPECT_STR(t, "<after/>", part_text(split, LF_PART_XMP));
	lft_end(t);
}

static void jxl_compressed_boxes_need_a_decompressor_and_one_that_fails_stops_the_boxes(dd_test* t)
{
	dd_view_u8 file;
	dd_view_u8 broken;
	lf_scan_limits brotli;
	const lf_scan_parts* plain;
	const lf_scan_parts* decompressed;
	const lf_scan_parts* stopped;

	lft_begin(t);
	brotli = lft_with_brotli();
	file = lft_container(3, lft_iso_box("jxlc", jxl_default()),
	                     lft_brob("Exif", lft_cat(2, lft_be32(0), lft_big_endian_orientation_tiff(5))),
	                     lft_brob("xml ", lft_str("<compressed/>")));

	/* Without one, the compressed boxes are left out. */
	plain = scanned(t, file);
	DD_EXPECT(t, succeeded(plain));
	DD_EXPECT_EQ_U64(t, 0, lf_scan_parts_bytes(plain, LF_PART_EXIF).len);
	DD_EXPECT_EQ_U64(t, 0, lf_scan_parts_bytes(plain, LF_PART_XMP).len);

	decompressed = scan_bytes(t, file, LF_SCAN_INTENT_INDEX, &brotli);
	DD_EXPECT(t, oriented(decompressed, 5));
	DD_EXPECT_STR(t, "<compressed/>", part_text(decompressed, LF_PART_XMP));

	/* A compressed packet is not one read_packet can read. */
	DD_EXPECT_EQ_U64(t, 0, packet_of(t, file)->readable);

	/* A box the decompressor refuses ends the boxes, as libjxl ends at it. */
	broken = lft_container(4, lft_iso_box("jxlc", jxl_default()), lft_iso_box("xml ", lft_str("<before/>")),
	                       lft_iso_box("brob", lft_cat(2, lft_str("Exif"), lft_str("not brotli"))),
	                       lft_iso_box("xml ", lft_str("<after/>")));
	stopped = scan_bytes(t, broken, LF_SCAN_INTENT_INDEX, &brotli);
	DD_EXPECT(t, succeeded(stopped));
	DD_EXPECT_STR(t, "<before/>", part_text(stopped, LF_PART_XMP));
	lft_end(t);
}

static const lf_scan_parts* scan_expanding(dd_test* t, dd_view_u8 file, expanding_decompressor* probe,
                                           size_t (*expand)(size_t max_size))
{
	lf_scan_limits limits = lf_scan_limits_default();

	probe->expand = expand;
	probe->asked_count = 0;
	probe->returned = 0;
	limits.brotli.ctx = probe;
	limits.brotli.decompress = expanding_decompress;
	/* Too costly a file to cut at every byte, so it is scanned once. */
	return scan_unswept(t, file, LF_SCAN_INTENT_INDEX, &limits);
}

static void jxl_compressed_boxes_decompress_to_a_bounded_total_however_many_there_are(dd_test* t)
{
	const size_t mib = 1024u * 1024u;
	lft_buf file;
	expanding_decompressor probe;
	const lf_scan_parts* full;
	const lf_scan_parts* partial;
	int i;

	lft_begin(t);
	/* A thousand tiny boxes, each of which the decompressor below expands to all it is allowed, as a stream of a few
	   bytes can: what a hostile file's boxes cost at most. A late plain packet is never reached. */
	file = lft_builder();
	lft_put(&file, lft_jxl_signature());
	lft_put(&file, lft_jxl_ftyp());
	lft_put(&file, lft_iso_box("jxlc", jxl_sized(120, 90, 1)));
	for (i = 0; i < 1000; ++i)
	{
		lft_put(&file, lft_brob(i % 2 != 0 ? "xml " : "Exif", lft_str("tiny")));
	}
	lft_put(&file, lft_iso_box("xml ", lft_str("<late/>")));
	memset(&probe, 0, sizeof probe);

	/* Boxes that fill all they are allowed spend the scan's decompression in two, and the boxes stop at the third as at
	   one too large to keep. The codestream before them is read all the same. */
	full = scan_expanding(t, lft_buf_view(&file), &probe, expand_fully);
	DD_EXPECT(t, succeeded(full));
	DD_EXPECT_EQ_U64(t, 120, full->record.width);
	DD_EXPECT_EQ_U64(t, 90, full->record.height);
	DD_EXPECT_EQ_U64(t, 2, probe.asked_count);
	DD_EXPECT_EQ_U64(t, LF_MAX_JXL_DECOMPRESSED, probe.returned);
	DD_EXPECT_EQ_U64(t, 16 * mib, lf_scan_parts_bytes(full, LF_PART_XMP).len);

	/* Each box is offered what is left, a block at most: here 16, 16, 12 and then 2 MiB. */
	partial = scan_expanding(t, lft_buf_view(&file), &probe, expand_to_ten_mib);
	DD_EXPECT(t, succeeded(partial));
	DD_EXPECT(t, probe.asked_count == 4 && probe.asked[0] == 16 * mib && probe.asked[1] == 16 * mib &&
	                 probe.asked[2] == 12 * mib && probe.asked[3] == 2 * mib);
	DD_EXPECT_EQ_U64(t, LF_MAX_JXL_DECOMPRESSED, probe.returned);
	DD_EXPECT_EQ_U64(t, 2 * mib, lf_scan_parts_bytes(partial, LF_PART_XMP).len);
	lft_end(t);
}

static void jxl_partial_codestream_boxes_are_not_kept_however_many_there_are(dd_test* t)
{
	const uint32_t empty_parts = 100000;
	dd_view_u8 all;
	lft_buf file;
	dd_view_u8 unfinished;
	dd_view_u8 whole;
	lft_counting_file source;
	const lf_scan_parts* result;
	uint32_t i;

	lft_begin(t);
	/* The signature in the first part, a hundred thousand empty parts, and then the rest of the codestream: every empty
	   part is a box the read passes without keeping anything of it. The file is too large to cut at every byte. */
	all = jxl_sized(150, 75, 1);
	file = lft_builder();
	lft_put(&file, lft_jxl_signature());
	lft_put(&file, lft_jxl_ftyp());
	lft_put(&file, lft_jxlp(0, false, lft_cut(all, 2)));
	for (i = 1; i <= empty_parts; ++i)
	{
		lft_put_be32(&file, 12);
		lft_put_text(&file, "jxlp");
		lft_put_be32(&file, i);
	}
	unfinished = lft_bytes(file.p, file.len);
	lft_put(&file, lft_jxlp(empty_parts + 1, true, lft_from(all, 2)));
	whole = lft_buf_view(&file);

	lft_counting_file_init(&source, whole);
	result = scan_over(t, &source.reader, LF_SCAN_INTENT_INDEX, NULL);
	DD_EXPECT(t, succeeded(result));
	DD_EXPECT_EQ_U64(t, 150, result->record.width);
	DD_EXPECT_EQ_U64(t, 75, result->record.height);

	/* One pass over the file, a read for each block, and never more than one part held at once. */
	DD_EXPECT(t, source.reads <= whole.len / LF_FILE_BLOCK_SIZE + 4);
	DD_EXPECT(t, jxl_parts_held(whole) <= 1);

	/* Without the rest the codestream never finishes, and nothing piles up while it waits. */
	DD_EXPECT(t, !succeeded(scan_unswept(t, unfinished, LF_SCAN_INTENT_INDEX, NULL)));
	DD_EXPECT(t, jxl_parts_held(unfinished) <= 1);
	lft_end(t);
}

static void jxl_boxes_count_only_once_the_decoder_moves_past_them(dd_test* t)
{
	dd_view_u8 open_box;
	dd_view_u8 stream;
	const lf_scan_parts* both;
	const lf_scan_parts* trailed;
	const lf_scan_parts* no_codestream;
	const lf_scan_parts* opened;
	const lf_scan_parts* unfinished;
	const lf_scan_parts* open_stream;

	lft_begin(t);
	/* The last packet wins, but only a box followed by a whole box or the end of the file counts. */
	both = scanned(t, lft_container(3, lft_iso_box("jxlc", jxl_default()), lft_iso_box("xml ", lft_str("<one/>")),
	                                lft_iso_box("xml ", lft_str("<two/>"))));
	DD_EXPECT_STR(t, "<two/>", part_text(both, LF_PART_XMP));

	trailed = scanned(t, lft_cat(2,
	                             lft_container(3, lft_iso_box("jxlc", jxl_default()),
	                                           lft_iso_box("xml ", lft_str("<one/>")),
	                                           lft_iso_box("xml ", lft_str("<two/>"))),
	                             lft_u8s(3, 1, 2, 3)));
	DD_EXPECT_STR(t, "<one/>", part_text(trailed, LF_PART_XMP));

	/* A container whose codestream never comes keeps nothing of its last box. */
	no_codestream = scanned(t, lft_container(2, lft_iso_box("xml ", lft_str("<one/>")),
	                                         lft_iso_box("xml ", lft_str("<two/>"))));
	DD_EXPECT(t, !succeeded(no_codestream));
	DD_EXPECT(t, !has_error_text(no_codestream));
	DD_EXPECT_STR(t, "<one/>", part_text(no_codestream, LF_PART_XMP));

	/* A box of size zero runs to the end of the file. */
	open_box = lft_cat(3, lft_be32(0), lft_str("xml "), lft_str("<open/>"));
	opened = scanned(t, lft_cat(2, lft_container(1, lft_iso_box("jxlc", jxl_default())), open_box));
	DD_EXPECT_STR(t, "<open/>", part_text(opened, LF_PART_XMP));

	/* Unless the codestream never came: libjxl fails at the end of the file, and the box is lost. */
	unfinished = scanned(t, lft_cat(2, lft_container(1, lft_iso_box("xml ", lft_str("<one/>"))), open_box));
	DD_EXPECT(t, !succeeded(unfinished));
	DD_EXPECT_STR(t, "<one/>", part_text(unfinished, LF_PART_XMP));

	/* So does a codestream box: nothing after it is a box. */
	open_stream = scanned(t, lft_container(2, lft_iso_box("xml ", lft_str("<x/>")),
	                                       lft_cat(3, lft_be32(0), lft_str("jxlc"), jxl_default())));
	DD_EXPECT(t, succeeded(open_stream));
	DD_EXPECT_STR(t, "<x/>", part_text(open_stream, LF_PART_XMP));

	/* A 64-bit box size reads as any other. */
	stream = jxl_sized(96, 48, 1);
	DD_EXPECT_EQ_U64(t, 96,
	                 scanned(t, lft_container(1, lft_cat(5, lft_be32(1), lft_str("jxlc"), lft_be32(0),
	                                                     lft_be32((uint32_t)stream.len + 16), stream)))
	                     ->record.width);
	lft_end(t);
}

static void jxl_files_libjxl_refuses_are_refused(dd_test* t)
{
	const lf_scan_parts* refused;
	const lf_scan_parts* rejected;
	lft_bits reserved;

	lft_begin(t);
	refused = scanned(t, lft_with_byte(lft_container(1, lft_iso_box("jxlc", jxl_default())), 10, 0));
	DD_EXPECT(t, has_error_text(refused));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_JXL, refused->record.image_format);

	/* A file type box anywhere but second ends the boxes, and a container without one has none. */
	DD_EXPECT(t, !succeeded(scanned(t, lft_container(2, lft_jxl_ftyp(), lft_iso_box("jxlc", jxl_default())))));
	DD_EXPECT(t, !succeeded(scanned(t, lft_cat(2, lft_jxl_signature(), lft_iso_box("jxlc", jxl_default())))));

	/* A header field libjxl rejects: an extra channel of a reserved type. */
	lft_bits_init(&reserved);
	lft_bits_put(&reserved, 0xFF, 8);
	lft_bits_put(&reserved, 0x0A, 8);
	lft_bits_put(&reserved, 0, 1);
	lft_bits_put(&reserved, 1, 2);
	lft_bits_put(&reserved, 47, 13);
	lft_bits_put(&reserved, 0, 3);
	lft_bits_put(&reserved, 1, 2);
	lft_bits_put(&reserved, 63, 13);
	lft_bits_put(&reserved, 0, 1);
	lft_bits_put(&reserved, 1, 1);
	lft_bits_put(&reserved, 0, 3);
	lft_bits_put(&reserved, 0, 1);
	lft_bits_put(&reserved, 0, 1);
	lft_bits_put(&reserved, 0, 1);
	lft_bits_put(&reserved, 0, 1);
	lft_bits_put(&reserved, 0, 2);
	lft_bits_put(&reserved, 1, 1);
	lft_bits_put(&reserved, 1, 2);
	lft_bits_put(&reserved, 0, 1);
	lft_bits_put(&reserved, 2, 2);
	lft_bits_put(&reserved, 7 - 2, 4);
	lft_bits_pad(&reserved);
	rejected = scanned(t, lft_cat(2, lft_bits_view(&reserved), lft_zeros(32)));
	DD_EXPECT(t, !has_error_text(rejected));
	DD_EXPECT(t, !succeeded(rejected));
	DD_EXPECT_EQ_U64(t, 0, rejected->record.width);
	lft_end(t);
}

static const dd_test_case heif_jxl_scan_cases[] = {
	{"heif_scan_reads_the_primary_image_s_size_pixel_format_and_metadata",
     heif_scan_reads_the_primary_image_s_size_pixel_format_and_metadata},
	{"heif_rotation_and_mirroring_turn_the_size_and_mark_the_transform",
     heif_rotation_and_mirroring_turn_the_size_and_mark_the_transform},
	{"heif_clean_aperture_crops_before_the_rotation_turns_it", heif_clean_aperture_crops_before_the_rotation_turns_it},
	{"heif_grid_takes_its_tiles_format_and_colour_and_its_own_size",
     heif_grid_takes_its_tiles_format_and_colour_and_its_own_size},
	{"heif_metadata_idat_several_extents_the_older_xmp_type_iptc_and_the_last_of_each",
     heif_metadata_idat_several_extents_the_older_xmp_type_iptc_and_the_last_of_each},
	{"heif_colour_profiles_prof_ricc_and_nclx_with_an_identity_matrix",
     heif_colour_profiles_prof_ricc_and_nclx_with_an_identity_matrix},
	{"heif_scan_says_the_primary_carries_apple_s_gain_map_from_its_items_reading_none_of_them",
     heif_scan_says_the_primary_carries_apple_s_gain_map_from_its_items_reading_none_of_them},
	{"heif_auxiliary_images_alpha_with_premultiplication_depth_and_thumbnails",
     heif_auxiliary_images_alpha_with_premultiplication_depth_and_thumbnails},
	{"heif_picture_has_the_alpha_libheif_finds_an_uncompressed_image_s_own_and_a_grid_s_tiles",
     heif_picture_has_the_alpha_libheif_finds_an_uncompressed_image_s_own_and_a_grid_s_tiles},
	{"avif_scan_reads_the_av1_configuration_s_chroma_and_depth",
     avif_scan_reads_the_av1_configuration_s_chroma_and_depth},
	{"a_heif_still_and_a_video_read_the_same_hvcc_and_av1c_records_as_the_same_picture",
     a_heif_still_and_a_video_read_the_same_hvcc_and_av1c_records_as_the_same_picture},
	{"heif_files_libheif_refuses_are_refused", heif_files_libheif_refuses_are_refused},
	{"heif_boxes_a_64_bit_meta_size_a_media_box_to_the_end_the_meta_box_last",
     heif_boxes_a_64_bit_meta_size_a_media_box_to_the_end_the_meta_box_last},
	{"heif_boxes_the_scan_has_no_use_for_are_checked_as_libheif_checks_them",
     heif_boxes_the_scan_has_no_use_for_are_checked_as_libheif_checks_them},
	{"heif_over_a_stream_reads_the_boxes_and_the_metadata_never_the_image_data",
     heif_over_a_stream_reads_the_boxes_and_the_metadata_never_the_image_data},
	{"jxl_bare_codestream_gives_its_size_orientation_and_channels",
     jxl_bare_codestream_gives_its_size_orientation_and_channels},
	{"jxl_container_gives_its_metadata_boxes_and_the_exif_orientation_wins",
     jxl_container_gives_its_metadata_boxes_and_the_exif_orientation_wins},
	{"jxl_headers_split_across_partial_codestream_boxes_read_whole",
     jxl_headers_split_across_partial_codestream_boxes_read_whole},
	{"jxl_headers_cut_into_a_part_for_every_byte_read_as_they_do_whole",
     jxl_headers_cut_into_a_part_for_every_byte_read_as_they_do_whole},
	{"jxl_compressed_boxes_need_a_decompressor_and_one_that_fails_stops_the_boxes",
     jxl_compressed_boxes_need_a_decompressor_and_one_that_fails_stops_the_boxes},
	{"jxl_compressed_boxes_decompress_to_a_bounded_total_however_many_there_are",
     jxl_compressed_boxes_decompress_to_a_bounded_total_however_many_there_are},
	{"jxl_partial_codestream_boxes_are_not_kept_however_many_there_are",
     jxl_partial_codestream_boxes_are_not_kept_however_many_there_are},
	{"jxl_boxes_count_only_once_the_decoder_moves_past_them", jxl_boxes_count_only_once_the_decoder_moves_past_them},
	{"jxl_files_libjxl_refuses_are_refused", jxl_files_libjxl_refuses_are_refused},
};

const dd_test_suite lf_heif_jxl_scan_suite = {"heif_jxl_scan", heif_jxl_scan_cases,
                                              sizeof heif_jxl_scan_cases / sizeof heif_jxl_scan_cases[0]};
