// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The scan: its fixed record - format, size, orientation, camera and rating, audio's streams - the locators of
// the parts it found, reading a stored part into the caller's buffer, and the packed scan, into a buffer, too small for
// one, and from an allocator, with every allocation refused in turn. Files are built byte by byte, so each expectation
// is the file's.

#include "lf_test_support.h"

#include "lf_file.h"
#include "libfiles/identify.h"
#include "libfiles/media.h"
#include "libfiles/scan.h"
#include "photoshop_internal.h"
#include "scan_internal.h"
#include "zlib_internal.h"

#include <string.h>

/* ---- Files ------------------------------------------------------------------------------------------------------- */

/* Where a built file's parts lie. */
typedef struct built_parts
{
	size_t tiff_at;
	size_t tiff_len;
	size_t xmp_at;
	size_t xmp_len;
	size_t icc_at;
	size_t icc_len;
} built_parts;

static void build_tiff(lft_buf* tiff)
{
	const lft_tiff_entry ifd0[] = {lft_tag_ascii(0x010F, "Canon"), lft_tag_ascii(0x0110, "EOS R5"),
	                               lft_tag_short(0x0112, 6)};
	const lft_tiff_entry exif[] = {lft_tag_ascii(0x9003, "2024:05:06 07:08:09")};
	const lft_tiff_entries primary = {ifd0, sizeof ifd0 / sizeof ifd0[0]};
	const lft_tiff_entries sub = {exif, sizeof exif / sizeof exif[0]};
	const lft_tiff_entries none = {NULL, 0};
	lft_tiff(tiff, primary, sub, none);
}

static void build_xmp(lft_buf* xmp)
{
	lft_xmp_packet(xmp, "xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmp:Rating=\"4\"", "");
}

/* A JPEG of 640 by 480 with EXIF, XMP and an ICC profile in one APP2, or in two when split. */
static void build_jpeg(dd_test* t, lft_buf* file, built_parts* at, bool split_icc)
{
	lft_buf tiff;
	lft_buf xmp;
	lft_buf icc;

	lft_buf_init(&tiff, t->alloc);
	lft_buf_init(&xmp, t->alloc);
	lft_buf_init(&icc, t->alloc);
	build_tiff(&tiff);
	build_xmp(&xmp);
	lft_icc_rgb_profile(&icc);

	lft_jpeg_begin(file);
	at->tiff_at = file->len + 4 + 6;
	at->tiff_len = tiff.len;
	lft_jpeg_exif(file, lft_buf_view(&tiff));
	at->xmp_at = file->len + 4 + 29;
	at->xmp_len = xmp.len;
	lft_jpeg_xmp(file, lft_buf_view(&xmp));
	at->icc_at = file->len + 4 + 14;
	at->icc_len = icc.len;
	if (split_icc)
	{
		const size_t half = icc.len / 2;
		lft_jpeg_icc(file, dd_view_u8_make(icc.p, half), 1, 2);
		lft_jpeg_icc(file, dd_view_u8_make(icc.p + half, icc.len - half), 2, 2);
	}
	else
	{
		lft_jpeg_icc(file, lft_buf_view(&icc), 1, 1);
	}
	lft_jpeg_end(file, 640, 480);
	if (tiff.failed || xmp.failed || icc.failed)
	{
		file->failed = true;
	}
	lft_buf_free(&tiff);
	lft_buf_free(&xmp);
	lft_buf_free(&icc);
}

/* A PNG of 32 by 16 with an eXIf chunk and an iTXt XMP packet, compressed or not. */
static void build_png(dd_test* t, lft_buf* file, built_parts* at, bool compress_xmp)
{
	static const char key[] = "XML:com.adobe.xmp";
	lft_buf tiff;
	lft_buf xmp;
	lft_buf itxt;

	lft_buf_init(&tiff, t->alloc);
	lft_buf_init(&xmp, t->alloc);
	lft_buf_init(&itxt, t->alloc);
	build_tiff(&tiff);
	build_xmp(&xmp);

	lft_put(&itxt, dd_view_u8_make((const uint8_t*)key, sizeof key));
	lft_put_u8(&itxt, compress_xmp ? 1u : 0u);
	lft_put_u8(&itxt, 0);
	lft_put_u8(&itxt, 0);
	lft_put_u8(&itxt, 0);
	if (compress_xmp)
	{
		lft_zlib_stored(&itxt, lft_buf_view(&xmp));
	}
	else
	{
		lft_put(&itxt, lft_buf_view(&xmp));
	}

	lft_png_begin(file, 32, 16, 6);
	at->tiff_at = file->len + 8;
	at->tiff_len = tiff.len;
	lft_png_chunk(file, "eXIf", lft_buf_view(&tiff));
	at->xmp_at = file->len + 8 + sizeof key + 4;
	at->xmp_len = xmp.len;
	lft_png_chunk(file, "iTXt", lft_buf_view(&itxt));
	lft_png_end(file);
	at->icc_at = 0;
	at->icc_len = 0;
	if (tiff.failed || xmp.failed || itxt.failed)
	{
		file->failed = true;
	}
	lft_buf_free(&tiff);
	lft_buf_free(&xmp);
	lft_buf_free(&itxt);
}

/* Scans bytes into *record, with scratch of the test's own. */
static dd_status scan_bytes(dd_test* t, dd_view_u8 bytes, lf_scan_record* record)
{
	lft_file f;
	dd_arena scratch;
	dd_status status;

	lft_file_init(&f, bytes);
	lft_scratch_init(&scratch, t);
	status = lf_scan(&f.reader, NULL, &scratch, record, NULL);
	dd_arena_free(&scratch);
	return status;
}

static bool expect_locator(dd_test* t, const lf_locator* part, lf_part_encoding encoding, size_t offset, size_t stored)
{
	bool ok = DD_EXPECT_EQ_U64(t, (uint64_t)encoding, part->encoding);
	if (encoding == LF_PART_STORED)
	{
		ok = DD_EXPECT_EQ_U64(t, offset, part->offset) && ok;
		ok = DD_EXPECT_EQ_U64(t, stored, part->stored) && ok;
		ok = DD_EXPECT_EQ_U64(t, stored, part->expanded) && ok;
		ok = DD_EXPECT_EQ_U64(t, 1, part->pieces) && ok;
	}
	return ok;
}

/* ---- The record -------------------------------------------------------------------------------------------------- */

static void jpeg_record(dd_test* t)
{
	lft_buf file;
	built_parts at;
	lf_scan_record r;

	lft_buf_init(&file, t->alloc);
	build_jpeg(t, &file, &at, false);
	if (lft_buf_ok(t, &file) && DD_EXPECT_OK(t, scan_bytes(t, lft_buf_view(&file), &r)))
	{
		DD_EXPECT_STATUS(t, DD_OK, dd_status_from_u32(r.status));
		DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_JPEG, r.type);
		DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_JPEG, r.image_format);
		DD_EXPECT_EQ_U64(t, file.len, r.file_size);
		DD_EXPECT_EQ_U64(t, 640, r.width);
		DD_EXPECT_EQ_U64(t, 480, r.height);
		DD_EXPECT(t, lf_scan_has(&r, LF_SCAN_SUCCESS));
		DD_EXPECT(t, lf_scan_has(&r, LF_SCAN_HAS_ORIENTATION));
		DD_EXPECT_EQ_U64(t, 6, r.orientation);
		DD_EXPECT(t, lf_scan_has(&r, LF_SCAN_HAS_RATING));
		DD_EXPECT_EQ_I64(t, 4, r.rating);
		DD_EXPECT_STR(t, "Canon", lf_short_text_string(&r.camera_make));
		DD_EXPECT_STR(t, "EOS R5", lf_short_text_string(&r.camera_model));
		DD_EXPECT_EQ_U64(t, 0, r.cut);
		DD_EXPECT_EQ_U64(t, 0, r.error.bytes[0]);
		expect_locator(t, &r.parts[LF_PART_EXIF], LF_PART_STORED, at.tiff_at, at.tiff_len);
		expect_locator(t, &r.parts[LF_PART_XMP], LF_PART_STORED, at.xmp_at, at.xmp_len);
		expect_locator(t, &r.parts[LF_PART_ICC], LF_PART_STORED, at.icc_at, at.icc_len);
		DD_EXPECT(t, !lf_locator_present(&r.parts[LF_PART_IPTC]));
		DD_EXPECT(t, !lf_locator_present(&r.parts[LF_PART_COVER_ART]));
	}
	lft_buf_free(&file);
}

static void jpeg_read_part(dd_test* t)
{
	lft_buf file;
	built_parts at;
	lf_scan_record r;
	lft_file f;
	uint8_t buffer[1024];
	size_t size = 0;

	lft_buf_init(&file, t->alloc);
	build_jpeg(t, &file, &at, false);
	if (!lft_buf_ok(t, &file) || !DD_EXPECT_OK(t, scan_bytes(t, lft_buf_view(&file), &r)))
	{
		lft_buf_free(&file);
		return;
	}
	lft_file_init(&f, lft_buf_view(&file));

	/* Exactly the TIFF block the APP1 holds. */
	if (DD_EXPECT_OK(t, lf_read_part(&f.reader, &r.parts[LF_PART_EXIF], dd_slice_u8_make(buffer, sizeof buffer), &size,
	                                 NULL)))
	{
		DD_EXPECT_EQ_U64(t, at.tiff_len, size);
		DD_EXPECT_BYTES(t, dd_view_u8_make(file.p + at.tiff_at, at.tiff_len), dd_view_u8_make(buffer, size));
	}

	/* One byte short: nothing written, and the size it needs. */
	size = 0;
	memset(buffer, 0xAB, sizeof buffer);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 lf_read_part(&f.reader, &r.parts[LF_PART_XMP], dd_slice_u8_make(buffer, at.xmp_len - 1), &size,
	                              NULL));
	DD_EXPECT_EQ_U64(t, at.xmp_len, size);
	DD_EXPECT_EQ_U64(t, 0xAB, buffer[0]);

	/* A part the file does not hold. */
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 lf_read_part(&f.reader, &r.parts[LF_PART_IPTC], dd_slice_u8_make(buffer, sizeof buffer), &size,
	                              NULL));

	/* A file shorter now than when it was scanned. */
	lft_file_init(&f, dd_view_u8_make(file.p, at.xmp_at));
	DD_EXPECT_STATUS(t, DD_CHANGED,
	                 lf_read_part(&f.reader, &r.parts[LF_PART_XMP], dd_slice_u8_make(buffer, sizeof buffer), &size,
	                              NULL));
	lft_buf_free(&file);
}

static void jpeg_icc_pieces(dd_test* t)
{
	lft_buf file;
	built_parts at;
	lf_scan_record r;
	lft_file f;
	uint8_t buffer[512];
	size_t size = 0;

	lft_buf_init(&file, t->alloc);
	build_jpeg(t, &file, &at, true);
	if (lft_buf_ok(t, &file) && DD_EXPECT_OK(t, scan_bytes(t, lft_buf_view(&file), &r)))
	{
		const lf_locator* icc = &r.parts[LF_PART_ICC];
		DD_EXPECT_EQ_U64(t, LF_PART_PIECES, icc->encoding);
		DD_EXPECT_EQ_U64(t, 2, icc->pieces);
		DD_EXPECT_EQ_U64(t, at.icc_at, icc->offset);
		DD_EXPECT_EQ_U64(t, at.icc_len, icc->expanded);
		lft_file_init(&f, lft_buf_view(&file));
		DD_EXPECT_STATUS(t, DD_UNSUPPORTED,
		                 lf_read_part(&f.reader, icc, dd_slice_u8_make(buffer, sizeof buffer), &size, NULL));
	}
	lft_buf_free(&file);
}

static void png_record(dd_test* t)
{
	lft_buf file;
	built_parts at;
	lf_scan_record r;

	lft_buf_init(&file, t->alloc);
	build_png(t, &file, &at, false);
	if (lft_buf_ok(t, &file) && DD_EXPECT_OK(t, scan_bytes(t, lft_buf_view(&file), &r)))
	{
		DD_EXPECT_STATUS(t, DD_OK, dd_status_from_u32(r.status));
		DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_PNG, r.image_format);
		DD_EXPECT_EQ_U64(t, 32, r.width);
		DD_EXPECT_EQ_U64(t, 16, r.height);
		DD_EXPECT_EQ_U64(t, 6, r.orientation);
		DD_EXPECT_EQ_I64(t, 4, r.rating);
		expect_locator(t, &r.parts[LF_PART_EXIF], LF_PART_STORED, at.tiff_at, at.tiff_len);
		expect_locator(t, &r.parts[LF_PART_XMP], LF_PART_STORED, at.xmp_at, at.xmp_len);
		DD_EXPECT(t, !lf_locator_present(&r.parts[LF_PART_ICC]));
	}
	lft_buf_free(&file);
}

static void png_compressed_xmp(dd_test* t)
{
	lft_buf file;
	built_parts at;
	lf_scan_record r;

	lft_buf_init(&file, t->alloc);
	build_png(t, &file, &at, true);
	if (lft_buf_ok(t, &file) && DD_EXPECT_OK(t, scan_bytes(t, lft_buf_view(&file), &r)))
	{
		const lf_locator* xmp = &r.parts[LF_PART_XMP];
		DD_EXPECT_EQ_U64(t, LF_PART_DEFLATE, xmp->encoding);
		DD_EXPECT_EQ_U64(t, at.xmp_len, xmp->expanded);
		DD_EXPECT(t, xmp->stored > at.xmp_len);
		DD_EXPECT_EQ_I64(t, 4, r.rating);
	}
	lft_buf_free(&file);
}

static void wav_record(dd_test* t)
{
	lft_buf file;
	lf_scan_record r;

	lft_buf_init(&file, t->alloc);
	lft_wav(&file, 44100, 2, 16, 44100 * 4);
	if (lft_buf_ok(t, &file) && DD_EXPECT_OK(t, scan_bytes(t, lft_buf_view(&file), &r)))
	{
		DD_EXPECT_STATUS(t, DD_OK, dd_status_from_u32(r.status));
		DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_WAV, r.type);
		DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_WAV, r.media_format);
		DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_UNKNOWN, r.image_format);
		DD_EXPECT(t, lf_scan_has(&r, LF_SCAN_HAS_AUDIO));
		DD_EXPECT(t, !lf_scan_has(&r, LF_SCAN_HAS_VIDEO));
		DD_EXPECT_EQ_U64(t, 44100, r.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, r.channels);
		DD_EXPECT_NEAR(t, 1.0, r.duration, 0.001);
		DD_EXPECT_EQ_U64(t, 1, r.streams);
	}
	lft_buf_free(&file);
}

/* ---- What the file holds is not the call's failure --------------------------------------------------------------- */

static void short_file(dd_test* t)
{
	static const uint8_t bytes[] = {0xFF, 0xD8, 0xFF, 0xE0, 0, 16, 'J', 'F', 'I', 'F'};
	lf_scan_record r;

	if (DD_EXPECT_OK(t, scan_bytes(t, dd_view_u8_make(bytes, sizeof bytes), &r)))
	{
		DD_EXPECT_STATUS(t, DD_TRUNCATED, dd_status_from_u32(r.status));
		DD_EXPECT(t, !lf_scan_has(&r, LF_SCAN_SUCCESS));
		DD_EXPECT_EQ_U64(t, sizeof bytes, r.file_size);
	}
}

static void unknown_file(dd_test* t)
{
	static const char text[] = "This is a text file, which no scanner takes, long enough to identify.";
	lf_scan_record r;

	if (DD_EXPECT_OK(t, scan_bytes(t, lft_text(text), &r)))
	{
		DD_EXPECT_STATUS(t, DD_UNSUPPORTED, dd_status_from_u32(r.status));
		DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_UNKNOWN, r.image_format);
		DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_UNKNOWN, r.media_format);
		DD_EXPECT(t, !lf_scan_has(&r, LF_SCAN_SUCCESS));
	}
}

static void reader_failure(dd_test* t)
{
	lft_buf file;
	built_parts at;
	lft_failing_file f;
	dd_arena scratch;
	lf_scan_record r;

	lft_buf_init(&file, t->alloc);
	build_jpeg(t, &file, &at, false);
	if (lft_buf_ok(t, &file))
	{
		lft_failing_file_init(&f, lft_buf_view(&file), 24);
		lft_scratch_init(&scratch, t);
		if (DD_EXPECT_OK(t, lf_scan(&f.reader, NULL, &scratch, &r, NULL)))
		{
			DD_EXPECT_STATUS(t, DD_IO, dd_status_from_u32(r.status));
			DD_EXPECT(t, !lf_scan_has(&r, LF_SCAN_SUCCESS));
			DD_EXPECT(t, r.error.bytes[0] != 0);
		}
		dd_arena_free(&scratch);
	}
	lft_buf_free(&file);
}

/* ---- The call's own failures ------------------------------------------------------------------------------------- */

static void needs_scratch(dd_test* t)
{
	static const uint8_t bytes[32] = {0};
	lft_file f;
	lf_scan_record r;
	dd_error error;

	lft_file_init(&f, dd_view_u8_make(bytes, sizeof bytes));
	memset(&r, 0x5A, sizeof r);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_scan(&f.reader, NULL, NULL, &r, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, error.status);
	DD_EXPECT_EQ_U64(t, 0x5A5A5A5Au, r.width);
}

static void fixed_scratch_refused(dd_test* t)
{
	lft_buf file;
	built_parts at;
	lft_file f;
	uint64_t memory[16];
	dd_arena scratch;
	lf_scan_record r;

	lft_buf_init(&file, t->alloc);
	build_jpeg(t, &file, &at, false);
	if (lft_buf_ok(t, &file))
	{
		lft_file_init(&f, lft_buf_view(&file));
		dd_arena_init(&scratch, dd_slice_u8_make((uint8_t*)memory, sizeof memory));
		DD_EXPECT_STATUS(t, DD_LIMIT, lf_scan(&f.reader, NULL, &scratch, &r, NULL));
		DD_EXPECT_EQ_U64(t, 0, scratch.used);
	}
	lft_buf_free(&file);
}

static dd_status scan_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const lft_buf* file = (const lft_buf*)ctx;
	lft_file f;
	dd_arena scratch;
	lf_scan_record r;
	dd_status status;

	(void)t;
	lft_file_init(&f, lft_buf_view(file));
	dd_arena_init_growable(&scratch, alloc, 4096);
	status = lf_scan(&f.reader, NULL, &scratch, &r, NULL);
	dd_arena_free(&scratch);
	return status;
}

static void refuse_each(dd_test* t)
{
	lft_buf file;
	built_parts at;

	lft_buf_init(&file, t->alloc);
	build_jpeg(t, &file, &at, false);
	if (lft_buf_ok(t, &file))
	{
		dd_test_refuse_each(t, scan_with, &file);
	}
	lft_buf_free(&file);
}

/* ---- The reader, the zlib pieces and the still-image scanners, each reading a file built here byte by byte, so every
   field it reports is one the test put there.
   ---------------------------------------------------- */

static const lf_scan_parts no_parts = {0};

/* The file packed by lf_scan_pack with the intent and limits given (null: the defaults), in the test's arena; never
   null. */
static const lf_scan_parts* packed_over(dd_test* t, const dd_file_reader* file, lf_scan_intent intent,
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

static const lf_scan_parts* packed(dd_test* t, dd_view_u8 file)
{
	return packed_over(t, lft_reader(file), LF_SCAN_INTENT_INDEX, NULL);
}

static const lf_scan_parts* packed_inspect(dd_test* t, dd_view_u8 file)
{
	return packed_over(t, lft_reader(file), LF_SCAN_INTENT_INSPECT, NULL);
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

static bool has_row(const lf_scan_parts* r, const char* key)
{
	return find_row(r, key) != NULL;
}

/* A scan failed when its error says why. */
static bool errored(const lf_scan_parts* r)
{
	return lft_block_text(&r->block, r->error.text).len != 0;
}

static bool succeeded(const lf_scan_parts* r)
{
	return lf_scan_has(&r->record, LF_SCAN_SUCCESS);
}

static dd_string part_text(const lf_scan_parts* r, lf_part part)
{
	return dd_string_of_bytes(lf_scan_parts_bytes(r, part));
}

static dd_string pixel_format_of(const lf_scan_parts* r)
{
	return lf_short_text_string(&r->record.pixel_format);
}

static bool oriented(const lf_scan_parts* r, uint32_t orientation)
{
	return lf_scan_has(&r->record, LF_SCAN_HAS_ORIENTATION) && r->record.orientation == orientation;
}

/* A little-endian TIFF with one orientation in IFD0, and an IFD1 with its own orientation and a thumbnail pointer when
   asked. */
static dd_view_u8 make_exif(uint32_t ifd0_orientation, uint32_t ifd1_orientation, bool thumbnail)
{
	const uint32_t entries = 1u + (thumbnail ? 2u : 0u);
	lft_buf t = lft_builder();
	uint32_t thumb_offset;

	lft_put_text(&t, "II");
	lft_put_le16(&t, 42);
	lft_put_le32(&t, 8);

	/* IFD0 at 8: one entry, then the IFD1 offset. */
	lft_put_le16(&t, ifd0_orientation != 0 ? 1u : 0u);
	if (ifd0_orientation != 0)
	{
		lft_put_le16(&t, 0x0112);
		lft_put_le16(&t, 3);
		lft_put_le32(&t, 1);
		lft_put_le16(&t, ifd0_orientation);
		lft_put_le16(&t, 0);
	}
	lft_put_le32(&t, (uint32_t)t.len + 4);

	/* IFD1: orientation and, optionally, the thumbnail's offset and length. */
	lft_put_le16(&t, entries);
	lft_put_le16(&t, 0x0112);
	lft_put_le16(&t, 3);
	lft_put_le32(&t, 1);
	lft_put_le16(&t, ifd1_orientation);
	lft_put_le16(&t, 0);
	thumb_offset = (uint32_t)(t.len + 12u * (entries - 1) + 4);
	if (thumbnail)
	{
		lft_put_le16(&t, 0x0201);
		lft_put_le16(&t, 4);
		lft_put_le32(&t, 1);
		lft_put_le32(&t, thumb_offset);
		lft_put_le16(&t, 0x0202);
		lft_put_le16(&t, 4);
		lft_put_le32(&t, 1);
		lft_put_le32(&t, 20);
	}
	lft_put_le32(&t, 0);
	if (thumbnail)
	{
		lft_put_u8(&t, 0xFF);
		lft_put_u8(&t, 0xD8);
		lft_put_zeros(&t, 18);
	}
	lft_put_zeros(&t, 16);
	return lft_buf_view(&t);
}

static dd_view_u8 make_jpeg(bool truncate_before_sos)
{
	lft_buf j = lft_builder();
	lft_buf resources = lft_builder();

	lft_put_u8(&j, 0xFF);
	lft_put_u8(&j, 0xD8);
	lft_jpeg_segment(&j, 0xE0, lft_cat(2, lft_lit("JFIF\0", 5), lft_zeros(9)));
	lft_jpeg_segment(&j, 0xE0, lft_cat(3, lft_lit("JFXX\0", 5), lft_u8s(3, 0x10, 0xFF, 0xD8), lft_zeros(14)));
	lft_jpeg_segment(&j, 0xE1, lft_cat(2, lft_lit("Exif\0\0", 6), make_exif(6, 1, false)));
	lft_jpeg_segment(&j, 0xE1, lft_cat(2, lft_lit("http://ns.adobe.com/xap/1.0/\0", 29), lft_str("<x:xmpmeta/>")));

	/* The ICC profile in two segments, stored out of order. */
	lft_jpeg_segment(&j, 0xE2, lft_cat(3, lft_lit("ICC_PROFILE\0", 12), lft_u8s(2, 2, 2), lft_str("second")));
	lft_jpeg_segment(&j, 0xE2, lft_cat(3, lft_lit("ICC_PROFILE\0", 12), lft_u8s(2, 1, 2), lft_str("first-")));

	/* APP13: an IPTC resource and one other resource. */
	lft_put_text(&resources, "8BIM");
	lft_put_be16(&resources, 0x0404);
	lft_put_be16(&resources, 0);
	lft_put_be32(&resources, 4);
	lft_put_text(&resources, "iptc");
	lft_put_text(&resources, "8BIM");
	lft_put_be16(&resources, 0x03ED);
	lft_put_be16(&resources, 0);
	lft_put_be32(&resources, 2);
	lft_put_text(&resources, "rs");
	lft_jpeg_segment(&j, 0xED, lft_cat(2, lft_lit("Photoshop 3.0\0", 14), lft_buf_view(&resources)));

	lft_jpeg_segment(&j, 0xFE, lft_str("a comment"));

	/* SOF0: 8 bits, 480 high, 640 wide, three components with 2x2 luma sampling. */
	lft_jpeg_segment(&j, 0xC0, lft_u8s(15, 8, 0x01, 0xE0, 0x02, 0x80, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1));

	if (!truncate_before_sos)
	{
		lft_jpeg_segment(&j, 0xDA, lft_cat(2, lft_u8s(1, 3), lft_zeros(9)));
		lft_put_zeros(&j, 32);
		lft_put_u8(&j, 0xFF);
		lft_put_u8(&j, 0xD9);
	}
	return lft_buf_view(&j);
}

static const uint8_t fixed_stream[] = {0x78, 0xda, 0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57,
                                       0xc8, 0x40, 0x27, 0x01, 0x68, 0x03, 0x08, 0xb1};

static const uint8_t stored_stream[] = {0x78, 0x01, 0x01, 0x0c, 0x00, 0xf3, 0xff, 0x73, 0x74, 0x6f, 0x72, 0x65,
                                        0x64, 0x20, 0x62, 0x6c, 0x6f, 0x63, 0x6b, 0x1f, 0x80, 0x04, 0xbd};

// clang-format off
static const uint8_t dynamic_stream[] = {
	0x78, 0xda, 0x5d, 0x90, 0x41, 0x8b, 0x83, 0x30, 0x10, 0x85, 0xff, 0x4a, 0x60, 0x0f,
	0x39, 0xe9, 0x54, 0x7b, 0x32, 0xa8, 0xb0, 0x20, 0xcb, 0x9e, 0xf7, 0x1f, 0xa4, 0xc9,
	0xd8, 0x86, 0x26, 0x31, 0x98, 0x11, 0xd3, 0x7f, 0xdf, 0x58, 0xa5, 0x0b, 0xbd, 0xbd,
	0xf7, 0x78, 0xf3, 0xf1, 0x98, 0x36, 0x89, 0xe4, 0x82, 0x43, 0x92, 0x2c, 0x39, 0xeb,
	0xa3, 0x48, 0x1d, 0x97, 0x7a, 0xba, 0xa0, 0xc8, 0x7a, 0x8b, 0x81, 0xf7, 0xed, 0xac,
	0x47, 0xf1, 0x37, 0xfc, 0x1c, 0x8d, 0xec, 0x3a, 0x7e, 0x23, 0x0a, 0x02, 0x60, 0x5d,
	0xd7, 0x72, 0x3d, 0x97, 0xd3, 0x7c, 0x85, 0xaa, 0x69, 0x1a, 0x38, 0xd5, 0x50, 0xd7,
	0x45, 0x6e, 0x14, 0xf1, 0xe1, 0x49, 0xa6, 0xc2, 0xc7, 0xaf, 0x03, 0x30, 0x60, 0x54,
	0xb3, 0x09, 0x64, 0x26, 0xcf, 0x36, 0x2f, 0x2f, 0xd3, 0x42, 0x1d, 0xe7, 0x07, 0x55,
	0xab, 0x37, 0x34, 0x2c, 0xb3, 0x7d, 0x21, 0xb5, 0x02, 0xb4, 0xe8, 0xd0, 0x53, 0x84,
	0xaa, 0xac, 0xb6, 0x29, 0x5a, 0x09, 0x32, 0x64, 0x71, 0x67, 0x7e, 0x5b, 0xda, 0x85,
	0x35, 0x1b, 0x46, 0x58, 0xe9, 0xaf, 0x1d, 0x4f, 0x85, 0xc6, 0x51, 0x2e, 0x96, 0x78,
	0x3f, 0x3c, 0xbc, 0x74, 0x46, 0xb1, 0xdf, 0x65, 0x1c, 0x9d, 0xf4, 0x8c, 0x30, 0x12,
	0x0b, 0x52, 0xdd, 0x91, 0x5a, 0xd8, 0x0f, 0xfb, 0x5d, 0xbc, 0x50, 0xf0, 0x8f, 0x87,
	0x8f, 0xcd, 0x47, 0x92, 0xdf, 0x90, 0xd5, 0xfb, 0x69, 0xfd, 0x13, 0xb8, 0xa2, 0x6e,
	0x20,
};
// clang-format on

static const char dynamic_source[] =
	"<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
	"<rdf:Description rdf:about='' xmlns:dc='http://purl.org/dc/elements/1.1/'><dc:title><rdf:Alt>"
	"<rdf:li xml:lang='x-default'>Dynamic Huffman test packet</rdf:li></rdf:Alt></dc:title>"
	"</rdf:Description></rdf:RDF></x:xmpmeta>";

static dd_view_u8 bytes_of_array(const uint8_t* p, size_t n)
{
	return dd_view_u8_make(p, n);
}

/* A reader that hands back half of what each read asks for, as no reader may. */
typedef struct halving_file
{
	dd_view_u8 bytes;
	dd_file_reader reader;
} halving_file;

static uint64_t halving_size(void* ctx)
{
	return ((const halving_file*)ctx)->bytes.len;
}

static dd_status halving_read_at(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	const halving_file* f = (const halving_file*)ctx;
	size_t n = 0;
	if (offset < f->bytes.len)
	{
		n = f->bytes.len - (size_t)offset < out.len ? f->bytes.len - (size_t)offset : out.len;
		memcpy(out.p, f->bytes.p + (size_t)offset, n);
	}
	*got = n / 2;
	return DD_OK;
}

static void reader_borrows_memory_and_refuses_reads_past_the_end(dd_test* t)
{
	static const uint8_t data[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	const dd_view_u8 whole = dd_view_u8_make(data, sizeof data);
	lf_file f;
	lf_file past;
	lf_file view_past;
	lf_file read_past;
	uint8_t out[2] = {9, 9};

	lf_file_init_memory(&f, whole);
	DD_EXPECT_EQ_U64(t, 8, f.size);
	DD_EXPECT(t, lf_file_resident(&f).p == data);
	DD_EXPECT(t, lf_file_contains(&f, 8, 0));
	DD_EXPECT(t, !lf_file_contains(&f, 7, 2));
	DD_EXPECT(t, !lf_file_contains(&f, 9, 0));
	DD_EXPECT(t, !lf_file_contains(&f, 1, UINT64_MAX));
	DD_EXPECT_EQ_U64(t, 8, lf_file_u8(&f, 7));
	DD_EXPECT_EQ_U64(t, 0x0102, lf_file_be16(&f, 0));
	DD_EXPECT_EQ_U64(t, 0x0201, lf_file_le16(&f, 0));
	DD_EXPECT_EQ_U64(t, 0x05060708u, lf_file_be32(&f, 4));
	DD_EXPECT_EQ_U64(t, 0x08070605u, lf_file_le32(&f, 4));
	DD_EXPECT_EQ_U64(t, UINT64_C(0x0102030405060708), lf_file_be64(&f, 0));
	DD_EXPECT_EQ_U64(t, UINT64_C(0x0807060504030201), lf_file_le64(&f, 0));
	DD_EXPECT(t, lf_file_view(&f, 2, 3).p == data + 2);
	DD_EXPECT(t, lf_file_ok(&f));

	/* A failure stays set, so each refused read has a reader of its own. */
	lf_file_init_memory(&past, whole);
	DD_EXPECT_EQ_U64(t, 0, lf_file_u8(&past, 8));
	DD_EXPECT_STATUS(t, DD_TRUNCATED, past.failed);

	lf_file_init_memory(&view_past, whole);
	DD_EXPECT_EQ_U64(t, 0, lf_file_view(&view_past, 6, 3).len);
	DD_EXPECT(t, !lf_file_ok(&view_past));

	lf_file_init_memory(&read_past, whole);
	lf_file_read(&read_past, UINT64_MAX, dd_slice_u8_make(out, sizeof out));
	DD_EXPECT(t, !lf_file_ok(&read_past));
	DD_EXPECT(t, out[0] == 0 && out[1] == 0);
}

static void reader_reads_a_stream_a_block_at_a_time(dd_test* t)
{
	dd_slice_u8 data;
	lft_counting_file s;
	lf_file f;
	dd_slice_u8 out;
	size_t i;

	lft_begin(t);
	data = dd_arena_bytes(lft_arena(), 1000);
	for (i = 0; i < data.len; ++i)
	{
		data.p[i] = (uint8_t)i;
	}
	lft_counting_file_init(&s, lft_view(data));
	lf_file_init_reader(&f, &s.reader, lft_arena(), 256);

	DD_EXPECT_EQ_U64(t, 0, lf_file_resident(&f).len);
	DD_EXPECT_EQ_U64(t, 10, lf_file_u8(&f, 10));
	DD_EXPECT_EQ_U64(t, 255, lf_file_u8(&f, 255));
	DD_EXPECT_EQ_U64(t, 1, s.reads);

	/* Crossing into the next block keeps the first and reads only the second. */
	DD_EXPECT_EQ_U64(t, 0xFF00, lf_file_be16(&f, 255));
	DD_EXPECT_EQ_U64(t, 2, s.reads);
	DD_EXPECT_EQ_U64(t, 300 % 256, lf_file_u8(&f, 300));
	DD_EXPECT_EQ_U64(t, 2, s.reads);

	/* The last block is cut at the end of the file. */
	DD_EXPECT_EQ_U64(t, 999 % 256, lf_file_u8(&f, 999));
	DD_EXPECT_EQ_U64(t, 3, s.reads);

	/* A read of a block or more goes straight to the caller's buffer. */
	out = dd_arena_bytes(lft_arena(), 512);
	lf_file_read(&f, 100, out);
	DD_EXPECT_EQ_U64(t, 4, s.reads);
	DD_EXPECT(t, out.len == 512 && out.p[0] == 100);
	DD_EXPECT_EQ_U64(t, 4, f.source_reads);
	DD_EXPECT(t, lf_file_ok(&f));

	DD_EXPECT_EQ_U64(t, 0, lf_file_u8(&f, 1000));
	DD_EXPECT(t, !lf_file_ok(&f));
	lft_end(t);
}

static void reader_reports_a_stream_that_returns_less_than_it_holds(dd_test* t)
{
	halving_file s;
	lf_file f;

	lft_begin(t);
	s.bytes = lft_fill(100, 7);
	s.reader.size = halving_size;
	s.reader.read_at = halving_read_at;
	s.reader.ctx = &s;
	lf_file_init_reader(&f, &s.reader, lft_arena(), LF_FILE_BLOCK_SIZE);

	DD_EXPECT_EQ_U64(t, 0, lf_file_u8(&f, 0));
	DD_EXPECT(t, !lf_file_ok(&f));
	lft_end(t);
}

/* A file in memory, as libfiles writes through dd.h's: written, grown and cut short through its writer, read through
   its reader. */
static void memory_stream_writes_grows_and_shrinks(dd_test* t)
{
	dd_memory_file m;
	dd_file_reader r;
	dd_file_writer w;
	uint8_t out[8];
	size_t got = 99;

	lft_begin(t);
	dd_memory_file_growable(&m, lft_arena());
	DD_EXPECT_OK(t, dd_memory_file_write_at(&m, 0, lft_text("abcdef")));
	r = dd_memory_file_reader(&m);
	w = dd_memory_file_writer(&m);

	DD_EXPECT_OK(t, w.write_at(w.ctx, 4, lft_text("XYZ")));
	DD_EXPECT_STR(t, "abcdXYZ", dd_string_of_bytes(dd_memory_file_bytes(&m)));
	DD_EXPECT(t, w.resize != NULL && w.resize(w.ctx, 3) == DD_OK);
	DD_EXPECT_STR(t, "abc", dd_string_of_bytes(dd_memory_file_bytes(&m)));

	DD_EXPECT_OK(t, r.read_at(r.ctx, 1, dd_slice_u8_make(out, sizeof out), &got));
	DD_EXPECT_EQ_U64(t, 2, got);
	DD_EXPECT_OK(t, r.read_at(r.ctx, 5, dd_slice_u8_make(out, sizeof out), &got));
	DD_EXPECT_EQ_U64(t, 0, got);
	DD_EXPECT(t, w.flush == NULL || w.flush(w.ctx) == DD_OK);
	lft_end(t);
}

/* A view file reads its bytes in place; it has a reader and no writer, so nothing can write through it. */
static void view_stream_reads_its_bytes_in_place_and_refuses_every_write(dd_test* t)
{
	dd_view_file v;
	dd_view_file empty;
	dd_file_reader r;
	dd_file_reader none;
	uint8_t out[4];
	size_t got = 99;

	v.bytes = lft_text("abcdef");
	r = dd_view_file_reader(&v);
	DD_EXPECT_EQ_U64(t, 6, r.size(r.ctx));

	DD_EXPECT(t, r.read_at(r.ctx, 1, dd_slice_u8_make(out, sizeof out), &got) == DD_OK && got == 4);
	DD_EXPECT_BYTES(t, lft_text("bcde"), dd_view_u8_make(out, 4));
	DD_EXPECT(t, r.read_at(r.ctx, 4, dd_slice_u8_make(out, sizeof out), &got) == DD_OK && got == 2);
	DD_EXPECT_BYTES(t, lft_text("ef"), dd_view_u8_make(out, 2));
	DD_EXPECT(t, r.read_at(r.ctx, 6, dd_slice_u8_make(out, sizeof out), &got) == DD_OK && got == 0);
	DD_EXPECT(t, r.read_at(r.ctx, 1000, dd_slice_u8_make(out, sizeof out), &got) == DD_OK && got == 0);

	empty.bytes = dd_view_u8_make(NULL, 0);
	none = dd_view_file_reader(&empty);
	DD_EXPECT_EQ_U64(t, 0, none.size(none.ctx));
	DD_EXPECT(t, none.read_at(none.ctx, 0, dd_slice_u8_make(out, sizeof out), &got) == DD_OK && got == 0);
}

static void a_scan_reads_a_view_stream_as_it_reads_the_file_the_stream_views(dd_test* t)
{
	dd_view_u8 jpeg;
	dd_view_file v;
	dd_file_reader r;
	const lf_scan_parts* through_view;
	const lf_scan_parts* in_memory;

	lft_begin(t);
	jpeg = make_jpeg(false);
	v.bytes = jpeg;
	r = dd_view_file_reader(&v);
	through_view = packed_over(t, &r, LF_SCAN_INTENT_INDEX, NULL);
	in_memory = packed(t, jpeg);

	DD_EXPECT(t, succeeded(through_view));
	DD_EXPECT_EQ_U64(t, 640, through_view->record.width);
	DD_EXPECT_EQ_U64(t, 480, through_view->record.height);
	DD_EXPECT_EQ_U64(t, in_memory->record.width, through_view->record.width);
	DD_EXPECT_EQ_U64(t, in_memory->record.height, through_view->record.height);
	DD_EXPECT_EQ_U64(t, in_memory->record.image_format, through_view->record.image_format);
	DD_EXPECT_BYTES(t, dd_string_bytes(pixel_format_of(in_memory)), dd_string_bytes(pixel_format_of(through_view)));
	lft_end(t);
}

static void a_structure_table_s_values_read_as_two_byte_little_endian_numbers_in_the_table_s_order(dd_test* t)
{
	lft_buf table;
	lft_buf j;
	const lf_scan_parts* scanned;
	lf_structure_row_list rows;
	const lf_structure_row* table_row = NULL;
	const lf_structure_row* other_row = NULL;
	uint16_t values[64];
	uint16_t two[2] = {0xFFFF, 0xFFFF};
	dd_slice_u16 none;
	dd_slice_u16 all;
	dd_slice_u16 few;
	uint32_t k;
	size_t i;

	lft_begin(t);
	/* A JPEG whose one quantisation table has 16-bit values, as the file holds them in zigzag order: 0x0102, then 1001
	   to 1063. */
	table = lft_builder();
	lft_put_u8(&table, 0x10);
	lft_put_be16(&table, 0x0102);
	for (k = 1; k < 64; ++k)
	{
		lft_put_be16(&table, 1000 + k);
	}
	j = lft_builder();
	lft_put_u8(&j, 0xFF);
	lft_put_u8(&j, 0xD8);
	lft_jpeg_segment(&j, 0xDB, lft_buf_view(&table));
	lft_jpeg_segment(&j, 0xC0, lft_u8s(9, 8, 0, 16, 0, 16, 1, 1, 0x11, 0));
	lft_jpeg_segment(&j, 0xDA, lft_u8s(6, 1, 1, 0, 0, 63, 0));
	lft_put_zeros(&j, 16);
	lft_put_u8(&j, 0xFF);
	lft_put_u8(&j, 0xD9);

	scanned = packed_inspect(t, lft_buf_view(&j));
	DD_EXPECT(t, succeeded(scanned));
	rows = lf_scan_parts_structure(scanned);
	for (i = 0; i < rows.len; ++i)
	{
		const bool is_table = rows.p[i].detail.kind == (uint32_t)LF_STRUCTURE_DETAIL_KIND_TABLE;
		if (is_table && table_row == NULL)
		{
			table_row = &rows.p[i];
		}
		if (!is_table && other_row == NULL)
		{
			other_row = &rows.p[i];
		}
	}
	if (DD_EXPECT(t, table_row != NULL && other_row != NULL))
	{
		const dd_block* block = &scanned->block;
		none.p = NULL;
		none.len = 0;
		all.p = values;
		all.len = 64;
		few.p = two;
		few.len = 2;
		DD_EXPECT_EQ_I64(t, 8, table_row->detail.columns);
		DD_EXPECT_EQ_U64(t, 64, lf_structure_table_u16(block, &table_row->detail, none));
		DD_EXPECT_EQ_U64(t, 64, lf_structure_table_u16(block, &table_row->detail, all));
		/* Natural order: index 0 holds zigzag 0, index 1 zigzag 1, index 8 zigzag 2 and index 63 zigzag 63. */
		DD_EXPECT_EQ_U64(t, 0x0102, values[0]);
		DD_EXPECT_EQ_U64(t, 1001, values[1]);
		DD_EXPECT_EQ_U64(t, 1002, values[8]);
		DD_EXPECT_EQ_U64(t, 1063, values[63]);

		/* An out that holds too few writes nothing, and the count still says how many the table holds. */
		DD_EXPECT_EQ_U64(t, 64, lf_structure_table_u16(block, &table_row->detail, few));
		DD_EXPECT(t, two[0] == 0xFFFF && two[1] == 0xFFFF);

		/* A row that is not a table, or no detail at all, holds no values. */
		DD_EXPECT_EQ_U64(t, 0, lf_structure_table_u16(block, &other_row->detail, none));
		DD_EXPECT_EQ_U64(t, 0, lf_structure_table_u16(block, NULL, none));
	}
	lft_end(t);
}

static void zlib_streams_inflate_stored_fixed_and_dynamic_blocks(dd_test* t)
{
	dd_view_u8 out = dd_view_u8_make(NULL, 0);

	lft_begin(t);
	DD_EXPECT(t, lf_zlib_inflate(bytes_of_array(stored_stream, sizeof stored_stream), lft_arena(), 1024, &out));
	DD_EXPECT_STR(t, "stored block", dd_string_of_bytes(out));
	DD_EXPECT(t, lf_zlib_inflate(bytes_of_array(fixed_stream, sizeof fixed_stream), lft_arena(), 1024, &out));
	DD_EXPECT_STR(t, "hello hello hello hello", dd_string_of_bytes(out));
	DD_EXPECT(t, lf_zlib_inflate(bytes_of_array(dynamic_stream, sizeof dynamic_stream), lft_arena(), 1024, &out));
	DD_EXPECT_STR(t, dynamic_source, dd_string_of_bytes(out));
	lft_end(t);
}

static void zlib_streams_that_zlib_would_refuse_are_refused(dd_test* t)
{
	const dd_view_u8 dynamic = bytes_of_array(dynamic_stream, sizeof dynamic_stream);
	dd_view_u8 out = dd_view_u8_make(NULL, 0);

	lft_begin(t);
	DD_EXPECT(t, !lf_zlib_inflate(lft_with_byte(dynamic, dynamic.len - 1, (uint32_t)dynamic.p[dynamic.len - 1] ^ 1u),
	                              lft_arena(), 1024, &out));
	DD_EXPECT(t, !lf_zlib_inflate(lft_cut(dynamic, dynamic.len - 10), lft_arena(), 1024, &out));
	DD_EXPECT(t, !lf_zlib_inflate(lft_cut(bytes_of_array(fixed_stream, sizeof fixed_stream), sizeof fixed_stream - 4),
	                              lft_arena(), 1024, &out));

	/* A preset dictionary, and a header whose check bits do not divide by 31. */
	DD_EXPECT(t, !lf_zlib_inflate(lft_u8s(6, 0x78, 0xBB, 0, 0, 0, 0), lft_arena(), 1024, &out));
	DD_EXPECT(t, !lf_zlib_inflate(lft_u8s(4, 0x78, 0xDB, 0, 0), lft_arena(), 1024, &out));

	/* Output beyond the caller's limit. */
	DD_EXPECT(t, !lf_zlib_inflate(dynamic, lft_arena(), 100, &out));

	/* A reserved block type. */
	DD_EXPECT(t, !lf_zlib_inflate(lft_u8s(7, 0x78, 0x01, 0x07, 0, 0, 0, 0), lft_arena(), 1024, &out));
	lft_end(t);
}

static void crc32_matches_the_published_check_value(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, 0xCBF43926u, lf_crc32(0, lft_text("123456789")));
}

static void formats_are_told_apart_by_their_first_bytes(dd_test* t)
{
	lft_begin(t);
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_PSD, (uint32_t)lf_detect_image_format(lft_text("8BPS")));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_GIF, (uint32_t)lf_detect_image_format(lft_text("GIF89a")));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_JXL,
	                 (uint32_t)lf_detect_image_format(lft_u8s(8, 0, 0, 0, 0x0C, 'J', 'X', 'L', ' ')));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_JXL, (uint32_t)lf_detect_image_format(lft_u8s(4, 0xFF, 0x0A, 0, 0)));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_WEBP, (uint32_t)lf_detect_image_format(lft_lit("RIFF\0\0\0\0WEBP", 12)));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_UNKNOWN, (uint32_t)lf_detect_image_format(lft_lit("RIFF\0\0\0\0WAVE", 12)));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_JPEG, (uint32_t)lf_detect_image_format(lft_u8s(4, 0xFF, 0xD8, 0xFF, 0xE0)));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_BMP, (uint32_t)lf_detect_image_format(lft_lit("BM\0\0", 4)));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_PNG, (uint32_t)lf_detect_image_format(lft_u8s(4, 0x89, 'P', 'N', 'G')));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_TIFF, (uint32_t)lf_detect_image_format(lft_u8s(4, 'I', 'I', 42, 0)));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_TIFF, (uint32_t)lf_detect_image_format(lft_u8s(4, 'M', 'M', 0, 43)));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_UNKNOWN, (uint32_t)lf_detect_image_format(lft_u8s(4, 'I', 'I', 41, 0)));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_HEIF,
	                 (uint32_t)lf_detect_image_format(lft_lit("\0\0\0\x18"
	                                                          "ftypheic",
	                                                          12)));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_UNKNOWN,
	                 (uint32_t)lf_detect_image_format(lft_lit("\0\0\0\x18"
	                                                          "ftypmp42",
	                                                          12)));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_UNKNOWN, (uint32_t)lf_detect_image_format(lft_u8s(2, 0xFF, 0xD8)));
	lft_end(t);
}

static void jpeg_scan_reads_the_frame_and_every_metadata_block(dd_test* t)
{
	dd_view_u8 file;
	const lf_scan_parts* r;
	const lf_locator* jfif;

	lft_begin(t);
	file = make_jpeg(false);
	r = packed(t, file);
	jfif = &r->record.parts[LF_PART_JFIF_THUMBNAIL];

	DD_EXPECT(t, succeeded(r));
	DD_EXPECT(t, !errored(r));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_JPEG, r->record.image_format);
	DD_EXPECT_EQ_U64(t, 640, r->record.width);
	DD_EXPECT_EQ_U64(t, 480, r->record.height);
	DD_EXPECT_STR(t, "yuv420", pixel_format_of(r));
	DD_EXPECT(t, oriented(r, 6));
	DD_EXPECT_STR(t, "<x:xmpmeta/>", part_text(r, LF_PART_XMP));
	DD_EXPECT_STR(t, "first-second", part_text(r, LF_PART_ICC));
	DD_EXPECT_STR(t, "iptc", part_text(r, LF_PART_IPTC));
	DD_EXPECT_EQ_U64(t, 14, lf_scan_parts_bytes(r, LF_PART_PHOTOSHOP).len);
	DD_EXPECT_BYTES(t, make_exif(6, 1, false), lf_scan_parts_bytes(r, LF_PART_EXIF));
	DD_EXPECT_EQ_U64(t, 16, jfif->stored);
	DD_EXPECT(t, jfif->offset < file.len && file.p[jfif->offset] == 0xFF);
	DD_EXPECT_EQ_U64(t, 0, lf_scan_parts_structure(r).len);
	lft_end(t);
}

static void jpeg_inspect_scan_reports_its_structure(dd_test* t)
{
	const lf_scan_parts* r;
	const lf_structure_row* metadata;

	lft_begin(t);
	r = packed_inspect(t, make_jpeg(false));
	DD_EXPECT(t, has_row(r, "Summary (10)"));
	DD_EXPECT(t, has_row(r, "Segments (10)"));
	DD_EXPECT(t, has_row(r, "Comments (1)"));
	DD_EXPECT(t, has_row(r, "Chroma subsampling"));
	DD_EXPECT(t, !has_row(r, "Huffman tables (0)"));

	metadata = find_row(r, "Metadata carried");
	DD_EXPECT(t, metadata != NULL &&
	                 dd_string_eq(lft_block_text(&r->block, metadata->value), dd_string_cstr("Exif XMP IPTC ICC")));
	lft_end(t);
}

static void jpeg_cut_short_before_its_scan_keeps_what_it_read(dd_test* t)
{
	const lf_scan_parts* r;

	lft_begin(t);
	r = packed(t, make_jpeg(true));
	DD_EXPECT(t, !succeeded(r));
	DD_EXPECT(t, !errored(r));
	DD_EXPECT_EQ_U64(t, 640, r->record.width);
	DD_EXPECT(t, oriented(r, 6));
	DD_EXPECT(t, lf_scan_parts_bytes(r, LF_PART_XMP).len != 0);
	lft_end(t);
}

static void jpeg_photoshop_resources_stop_at_the_limit_on_a_whole_resource(dd_test* t)
{
	lft_buf resources;
	lft_buf j;
	lf_scan_limits limits;

	lft_begin(t);
	resources = lft_builder();
	lft_put_text(&resources, "8BIM");
	lft_put_be16(&resources, 0x03ED);
	lft_put_be16(&resources, 0);
	lft_put_be32(&resources, 100);
	lft_put_zeros(&resources, 100);
	lft_put_text(&resources, "8BIM");
	lft_put_be16(&resources, 0x03EE);
	lft_put_be16(&resources, 0);
	lft_put_be32(&resources, 100);
	lft_put_zeros(&resources, 100);

	j = lft_builder();
	lft_put_u8(&j, 0xFF);
	lft_put_u8(&j, 0xD8);
	lft_jpeg_segment(&j, 0xED, lft_cat(2, lft_lit("Photoshop 3.0\0", 14), lft_buf_view(&resources)));
	lft_put_u8(&j, 0xFF);
	lft_put_u8(&j, 0xDA);
	lft_put_zeros(&j, 16);

	limits = lf_scan_limits_default();
	limits.jpeg_photoshop_resources = 150;
	DD_EXPECT_EQ_U64(t, 112,
	                 lf_scan_parts_bytes(packed_over(t, lft_reader(lft_buf_view(&j)), LF_SCAN_INTENT_INDEX, &limits),
	                                     LF_PART_PHOTOSHOP)
	                     .len);
	lft_end(t);
}

static void exif_summary_prefers_the_primary_orientation_and_finds_the_thumbnail(dd_test* t)
{
	lf_exif_summary both;
	lf_exif_summary thumbnail_only;

	lft_begin(t);
	both = lf_summarize_exif(make_exif(6, 1, true));
	DD_EXPECT(t, both.has_orientation && both.orientation == 6);
	DD_EXPECT_EQ_U64(t, 20, both.thumbnail.size);

	thumbnail_only = lf_summarize_exif(make_exif(0, 8, false));
	DD_EXPECT(t, thumbnail_only.has_orientation && thumbnail_only.orientation == 8);
	DD_EXPECT(t, lf_byte_range_empty(thumbnail_only.thumbnail));

	DD_EXPECT(t, !lf_summarize_exif(lft_text("not a tiff at all, really")).has_orientation);
	lft_end(t);
}

static void png_scan_reads_the_header_and_metadata_on_both_sides_of_the_image_data(dd_test* t)
{
	lft_buf p;
	const lf_scan_parts* r;

	lft_begin(t);
	p = lft_builder();
	lft_put(&p, lft_png_signature());
	lft_png_chunk(&p, "IHDR", lft_png_ihdr(320, 200, 6));
	lft_png_chunk(&p, "eXIf", lft_cat(2, lft_lit("Exif\0\0", 6), make_exif(3, 1, false)));
	lft_png_chunk(&p, "zTXt",
	              lft_cat(2, lft_lit("XML:com.adobe.xmp\0\0", 19),
	                      bytes_of_array(dynamic_stream, sizeof dynamic_stream)));
	lft_png_chunk(&p, "IDAT", lft_zeros(64));
	lft_png_chunk(&p, "iTXt", lft_cat(2, lft_lit("XML:com.adobe.xmp\0\0\0\0\0", 22), lft_str("<later/>")));
	lft_png_chunk(&p, "IEND", dd_view_u8_make(NULL, 0));

	r = packed(t, lft_buf_view(&p));
	DD_EXPECT(t, succeeded(r));
	DD_EXPECT_EQ_U64(t, 320, r->record.width);
	DD_EXPECT_EQ_U64(t, 200, r->record.height);
	DD_EXPECT_STR(t, "rgba", pixel_format_of(r));
	DD_EXPECT_BYTES(t, make_exif(3, 1, false), lf_scan_parts_bytes(r, LF_PART_EXIF));
	DD_EXPECT(t, oriented(r, 3));
	DD_EXPECT_STR(t, "<later/>", part_text(r, LF_PART_XMP));
	lft_end(t);
}

static void png_compressed_xmp_inflates(dd_test* t)
{
	lft_buf p;
	const lf_scan_parts* r;

	lft_begin(t);
	p = lft_builder();
	lft_put(&p, lft_png_signature());
	lft_png_chunk(&p, "IHDR", lft_png_ihdr(1, 1, 0));
	lft_png_chunk(&p, "iTXt",
	              lft_cat(2, lft_lit("XML:com.adobe.xmp\0\1\0\0\0", 22),
	                      bytes_of_array(dynamic_stream, sizeof dynamic_stream)));
	lft_png_chunk(&p, "IDAT", lft_zeros(8));
	lft_png_chunk(&p, "IEND", dd_view_u8_make(NULL, 0));

	r = packed(t, lft_buf_view(&p));
	DD_EXPECT(t, succeeded(r));
	DD_EXPECT_STR(t, "gray", pixel_format_of(r));
	DD_EXPECT_STR(t, dynamic_source, part_text(r, LF_PART_XMP));
	lft_end(t);
}

/* A PNG whose first chunk is the one given, then its image data and its end. */
static const lf_scan_parts* png_header_only(dd_test* t, const char* first_chunk, dd_view_u8 data)
{
	lft_buf p = lft_builder();
	lft_put(&p, lft_png_signature());
	lft_png_chunk(&p, first_chunk, data);
	lft_png_chunk(&p, "IDAT", lft_zeros(8));
	lft_png_chunk(&p, "IEND", dd_view_u8_make(NULL, 0));
	return packed(t, lft_buf_view(&p));
}

static void png_that_libpng_would_refuse_is_not_scanned(dd_test* t)
{
	lft_buf damaged;
	lft_buf no_image;
	const lf_scan_parts* result;

	lft_begin(t);
	DD_EXPECT(t, errored(png_header_only(t, "tEXt", lft_str("a"))));
	DD_EXPECT(t, errored(png_header_only(t, "IHDR", lft_png_ihdr(0, 10, 2))));
	DD_EXPECT(t, errored(png_header_only(t, "IHDR", lft_png_ihdr(10, 10, 5))));
	DD_EXPECT(t, errored(png_header_only(t, "IHDR", lft_png_ihdr(10, 10, 3))));
	DD_EXPECT(t, !errored(png_header_only(t, "IHDR", lft_png_ihdr(10, 10, 2))));

	damaged = lft_builder();
	lft_put(&damaged, lft_png_signature());
	lft_put(&damaged, lft_png_chunk_of("IHDR", lft_png_ihdr(10, 10, 2), true));
	lft_png_chunk(&damaged, "IDAT", lft_zeros(8));
	DD_EXPECT(t, errored(packed(t, lft_buf_view(&damaged))));

	no_image = lft_builder();
	lft_put(&no_image, lft_png_signature());
	lft_png_chunk(&no_image, "IHDR", lft_png_ihdr(10, 10, 2));
	lft_png_chunk(&no_image, "IEND", dd_view_u8_make(NULL, 0));
	result = packed(t, lft_buf_view(&no_image));
	DD_EXPECT(t, errored(result));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_PNG, result->record.image_format);
	DD_EXPECT(t, !succeeded(result));
	DD_EXPECT_EQ_U64(t, 0, result->record.width);
	lft_end(t);
}

static const lf_scan_parts* png_animated_or_not(dd_test* t, bool animated)
{
	lft_buf p = lft_builder();
	lft_put(&p, lft_png_signature());
	lft_png_chunk(&p, "IHDR", lft_png_ihdr(4, 4, 2));
	if (animated)
	{
		lft_png_chunk(&p, "acTL", lft_cat(2, lft_be32(2), lft_be32(0)));
	}
	lft_png_chunk(&p, "IDAT", lft_zeros(8));
	lft_png_chunk(&p, "IEND", dd_view_u8_make(NULL, 0));
	return packed(t, lft_buf_view(&p));
}

static void png_with_an_animation_control_chunk_scans_as_an_animation(dd_test* t)
{
	const lf_scan_parts* animated;

	lft_begin(t);
	animated = png_animated_or_not(t, true);
	DD_EXPECT(t, succeeded(animated));
	DD_EXPECT(t, lf_scan_has(&animated->record, LF_SCAN_ANIMATED));
	DD_EXPECT(t, !lf_scan_has(&png_animated_or_not(t, false)->record, LF_SCAN_ANIMATED));
	lft_end(t);
}

static const lf_scan_parts* png_described_or_not(dd_test* t, bool with_cicp)
{
	lft_buf p = lft_builder();
	lft_put(&p, lft_png_signature());
	lft_png_chunk(&p, "IHDR", lft_png_ihdr(4, 4, 2));
	/* Display P3's primaries, PQ, an RGB matrix and full range. */
	if (with_cicp)
	{
		lft_png_chunk(&p, "cICP", lft_u8s(4, 12, 16, 0, 1));
	}
	lft_png_chunk(&p, "IDAT", lft_zeros(8));
	lft_png_chunk(&p, "IEND", dd_view_u8_make(NULL, 0));
	return packed(t, lft_buf_view(&p));
}

static void png_reports_the_primaries_its_cicp_chunk_names_and_none_without_one(dd_test* t)
{
	const lf_scan_parts* described;
	const lf_scan_parts* plain;

	lft_begin(t);
	described = png_described_or_not(t, true);
	plain = png_described_or_not(t, false);
	DD_EXPECT(t, succeeded(described));
	DD_EXPECT(t, lf_scan_has(&described->record, LF_SCAN_HDR));
	DD_EXPECT_EQ_U64(t, 12, described->record.colour_primaries);
	DD_EXPECT_EQ_U64(t, 16, described->record.colour_transfer);
	DD_EXPECT_EQ_U64(t, 2, plain->record.colour_primaries);
	DD_EXPECT_EQ_U64(t, 2, plain->record.colour_transfer);
	lft_end(t);
}

static void png_metadata_search_ends_at_a_damaged_metadata_chunk(dd_test* t)
{
	lft_buf p;
	const lf_scan_parts* result;

	lft_begin(t);
	p = lft_builder();
	lft_put(&p, lft_png_signature());
	lft_png_chunk(&p, "IHDR", lft_png_ihdr(4, 4, 2));
	lft_png_chunk(&p, "tEXt", lft_cat(2, lft_lit("XML:com.adobe.xmp\0", 18), lft_str("<first/>")));
	lft_png_chunk(&p, "IDAT", lft_zeros(8));
	lft_put(&p, lft_png_chunk_of("tEXt", lft_cat(2, lft_lit("XML:com.adobe.xmp\0", 18), lft_str("<damaged/>")), true));
	lft_png_chunk(&p, "tEXt", lft_cat(2, lft_lit("XML:com.adobe.xmp\0", 18), lft_str("<after/>")));
	lft_png_chunk(&p, "IEND", dd_view_u8_make(NULL, 0));

	result = packed(t, lft_buf_view(&p));
	DD_EXPECT(t, succeeded(result));
	DD_EXPECT_STR(t, "<first/>", part_text(result, LF_PART_XMP));
	lft_end(t);
}

/* The window a PNG colour profile is first read through: scan_png's largest metadata chunk. */
static const size_t png_profile_window = 16u * 1024u * 1024u;

/* An iCCP chunk whose stream holds the profile in one final stored block, after empty stored blocks that inflate to
   nothing, and followed by bytes no inflate reaches. Made in one piece of the test's arena. */
static dd_view_u8 padded_icc_chunk(dd_view_u8 profile, size_t empty_blocks, size_t tail)
{
	static const uint8_t head[7] = {'i', 'c', 'c', 0, 0, 0x78, 0x01};
	static const uint8_t empty_block[5] = {0x00, 0x00, 0x00, 0xFF, 0xFF};
	const size_t total = sizeof head + 5 * empty_blocks + 5 + profile.len + 4 + tail;
	const dd_slice_u8 chunk = dd_arena_bytes(lft_arena(), total);
	const uint32_t length = (uint32_t)profile.len & 0xFFFFu;
	size_t at = 0;
	size_t i;

	if (chunk.p == NULL)
	{
		return dd_view_u8_make(NULL, 0);
	}
	memcpy(chunk.p, head, sizeof head);
	at = sizeof head;
	for (i = 0; i < empty_blocks; ++i)
	{
		memcpy(chunk.p + at, empty_block, sizeof empty_block);
		at += sizeof empty_block;
	}
	chunk.p[at] = 0x01;
	chunk.p[at + 1] = (uint8_t)(length & 0xFFu);
	chunk.p[at + 2] = (uint8_t)(length >> 8);
	chunk.p[at + 3] = (uint8_t)(~length & 0xFFu);
	chunk.p[at + 4] = (uint8_t)((~length >> 8) & 0xFFu);
	at += 5;
	if (profile.len != 0)
	{
		memcpy(chunk.p + at, profile.p, profile.len);
	}
	at += profile.len + 4;
	memset(chunk.p + at, 0xFF, tail);
	return lft_view(chunk);
}

static dd_view_u8 png_with_chunk(const char* type, dd_view_u8 data)
{
	lft_buf p = lft_builder();
	lft_put(&p, lft_png_signature());
	lft_png_chunk(&p, "IHDR", lft_png_ihdr(4, 4, 2));
	lft_png_chunk(&p, type, data);
	lft_png_chunk(&p, "IDAT", lft_zeros(8));
	lft_png_chunk(&p, "IEND", dd_view_u8_make(NULL, 0));
	return lft_buf_view(&p);
}

static void png_colour_profile_is_read_without_the_rest_of_a_chunk_that_outlasts_it(dd_test* t)
{
	dd_view_u8 profile;
	dd_view_u8 chunk;
	lft_counting_file s;
	const lf_scan_parts* result;

	lft_begin(t);
	/* libpng reads no more of an iCCP chunk than the profile takes, so neither does the scan: a chunk claiming far more
	   than any profile needs is not read, or held, whole. */
	profile = lft_icc_rgb();
	chunk = padded_icc_chunk(profile, 0, png_profile_window + 1024u * 1024u);
	lft_counting_file_init(&s, png_with_chunk("iCCP", chunk));
	result = packed_over(t, &s.reader, LF_SCAN_INTENT_INDEX, NULL);

	DD_EXPECT(t, succeeded(result));
	DD_EXPECT_BYTES(t, profile, lf_scan_parts_bytes(result, LF_PART_ICC));
	DD_EXPECT(t, s.returned < chunk.len);
	lft_end(t);
}

static void png_colour_profile_padded_past_the_first_window_is_still_read_as_libpng_reads_it(dd_test* t)
{
	dd_view_u8 profile;
	const lf_scan_parts* result;

	lft_begin(t);
	profile = lft_icc_rgb();
	result = packed(t, png_with_chunk("iCCP", padded_icc_chunk(profile, png_profile_window / 5 + 1024, 0)));
	DD_EXPECT(t, succeeded(result));
	DD_EXPECT_BYTES(t, profile, lf_scan_parts_bytes(result, LF_PART_ICC));
	lft_end(t);
}

static void png_text_before_the_image_data_that_libpng_would_not_read_is_not_read(dd_test* t)
{
	const lf_scan_parts* result;

	lft_begin(t);
	/* libpng skips a text chunk it cannot read into one buffer within its allocation limit, and the walk stops at one
	   larger than its own; such a packet is no packet, and is never held whole. */
	result = packed(t, png_with_chunk("tEXt", lft_cat(2, lft_lit("XML:com.adobe.xmp\0", 18),
	                                                  lft_fill(png_profile_window + 64, 'x'))));
	DD_EXPECT(t, succeeded(result));
	DD_EXPECT_EQ_U64(t, 0, lf_scan_parts_bytes(result, LF_PART_XMP).len);
	lft_end(t);
}

static void webp_scan_reads_simple_lossy_and_lossless_files(dd_test* t)
{
	const lf_scan_parts* a;
	const lf_scan_parts* b;

	lft_begin(t);
	a = packed(t, lft_finish_riff(lft_riff_chunk_of("VP8 ", lft_vp8_frame(300, 200))));
	DD_EXPECT(t, succeeded(a));
	DD_EXPECT_EQ_U64(t, 300, a->record.width);
	DD_EXPECT_EQ_U64(t, 200, a->record.height);
	DD_EXPECT_STR(t, "yuv420", pixel_format_of(a));

	b = packed(t, lft_finish_riff(lft_riff_chunk_of("VP8L", lft_vp8l_frame(17, 9, true))));
	DD_EXPECT(t, succeeded(b));
	DD_EXPECT_EQ_U64(t, 17, b->record.width);
	DD_EXPECT_EQ_U64(t, 9, b->record.height);
	DD_EXPECT_STR(t, "rgba", pixel_format_of(b));
	lft_end(t);
}

static void webp_extended_file_gives_its_metadata_chunks_which_follow_the_image(dd_test* t)
{
	dd_view_u8 file;
	const lf_scan_parts* r;
	lft_counting_file s;
	lf_file f;
	lf_scan_limits limits;
	lf_scan_draft* streamed;
	lf_scan_context context;

	lft_begin(t);
	file = lft_finish_riff(
		lft_cat(6, lft_riff_chunk_of("VP8X", lft_vp8x(0x20 | 0x08 | 0x04, 300, 200)),
	            lft_riff_chunk_of("ICCP", lft_str("profile")), lft_riff_chunk_of("ALPH", lft_zeros(4)),
	            lft_riff_chunk_of("VP8 ", lft_vp8_frame(300, 200)),
	            lft_riff_chunk_of("EXIF", lft_cat(2, lft_lit("Exif\0\0", 6), make_exif(8, 1, false))),
	            lft_riff_chunk_of("XMP ", lft_str("<x/>"))));

	r = packed_inspect(t, file);
	DD_EXPECT(t, succeeded(r));
	DD_EXPECT_STR(t, "yuva420", pixel_format_of(r));
	DD_EXPECT_STR(t, "profile", part_text(r, LF_PART_ICC));
	DD_EXPECT_BYTES(t, make_exif(8, 1, false), lf_scan_parts_bytes(r, LF_PART_EXIF));
	DD_EXPECT(t, oriented(r, 8));
	DD_EXPECT_STR(t, "<x/>", part_text(r, LF_PART_XMP));
	DD_EXPECT(t, has_row(r, "Chunks (6)"));
	DD_EXPECT(t, has_row(r, "Compression"));

	/* Over a reader, with a 16-byte window, the image data between the chunk headers is never read. The WebP scanner
	   runs over the reader directly, as the scan runs it for a WebP file. */
	lft_counting_file_init(&s, file);
	lf_file_init_reader(&f, &s.reader, lft_arena(), 16);
	limits = lf_scan_limits_default();
	streamed = (lf_scan_draft*)dd_arena_alloc(lft_arena(), sizeof(lf_scan_draft), _Alignof(lf_scan_draft));
	if (DD_EXPECT(t, streamed != NULL))
	{
		memset(&context, 0, sizeof context);
		context.file = &f;
		context.intent = LF_SCAN_INTENT_INDEX;
		context.limits = &limits;
		context.scratch = lft_scratch();
		context.out = streamed;
		DD_EXPECT_OK(t, lf_scan_webp(&context));
		DD_EXPECT_BYTES(t, lf_scan_parts_bytes(r, LF_PART_XMP), streamed->xmp);
		DD_EXPECT(t, f.source_bytes < file.len);
	}
	lft_end(t);
}

static void webp_canvas_that_disagrees_with_its_image_is_not_read(dd_test* t)
{
	const lf_scan_parts* result;
	const lf_scan_parts* anim;

	lft_begin(t);
	result = packed(t, lft_finish_riff(lft_cat(3, lft_riff_chunk_of("VP8X", lft_vp8x(0, 301, 200)),
	                                           lft_riff_chunk_of("VP8 ", lft_vp8_frame(300, 200)),
	                                           lft_riff_chunk_of("XMP ", lft_str("<x/>")))));
	DD_EXPECT(t, !succeeded(result));
	DD_EXPECT_EQ_U64(t, 0, lf_scan_parts_bytes(result, LF_PART_XMP).len);

	anim = packed(t, lft_finish_riff(lft_cat(2, lft_riff_chunk_of("VP8X", lft_vp8x(0x02, 64, 48)),
	                                         lft_riff_chunk_of("ANIM", lft_zeros(6)))));
	DD_EXPECT(t, succeeded(anim));
	DD_EXPECT_EQ_U64(t, 64, anim->record.width);
	DD_EXPECT_STR(t, "yuv420", pixel_format_of(anim));
	lft_end(t);
}

static void webp_canvas_distinguishes_a_failed_read_from_a_short_file(dd_test* t)
{
	dd_view_u8 file;
	lft_failing_file source;
	lf_file f;
	uint32_t width = 0;
	uint32_t height = 0;
	bool has_alpha = false;

	lft_begin(t);
	file = lft_finish_riff(
		lft_cat(2, lft_riff_chunk_of("VP8X", lft_vp8x(0, 64, 48)), lft_riff_chunk_of("VP8 ", lft_vp8_frame(64, 48))));
	/* A short file can still give a canvas; a failure reading the same position cannot. */
	lf_file_init_memory(&f, lft_cut(file, 30));
	DD_EXPECT(t, lf_webp_canvas(&f, &width, &height, &has_alpha));
	DD_EXPECT_EQ_U64(t, 64, width);
	DD_EXPECT_EQ_U64(t, 48, height);
	lft_failing_file_init(&source, file, 30);
	lf_file_init_reader(&f, &source.reader, lft_scratch(), 8);
	DD_EXPECT(t, !lf_webp_canvas(&f, &width, &height, &has_alpha));
	DD_EXPECT_STATUS(t, DD_IO, f.failed);
	lft_end(t);
}

/* A GIF of a 120 by 80 screen with a global table, the extension given, and one image. */
static dd_view_u8 gif_with(dd_view_u8 extension)
{
	lft_buf g = lft_builder();
	lft_put_text(&g, "GIF89a");
	lft_put_le16(&g, 120);
	lft_put_le16(&g, 80);
	lft_put(&g, lft_u8s(3, 0x80, 0, 0));
	lft_put_zeros(&g, 6);
	lft_put(&g, extension);
	lft_put_u8(&g, 0x2C);
	lft_put_zeros(&g, 8);
	lft_put(&g, lft_u8s(6, 0, 2, 1, 0, 0, 0x3B));
	return lft_buf_view(&g);
}

static void gif_scan_reads_the_screen_and_both_forms_of_xmp_extension(dd_test* t)
{
	const lf_scan_parts* a;
	const lf_scan_parts* joined;

	lft_begin(t);
	a = packed(t, gif_with(lft_cat(6, lft_u8s(3, 0x21, 0xFF, 11), lft_str("XMP DataXMP"),
	                               lft_str("<x:xmpmeta></x:xmpmeta>tail"), lft_u8s(2, 1, 0xFF), lft_zeros(4),
	                               dd_view_u8_make(NULL, 0))));
	DD_EXPECT(t, succeeded(a));
	DD_EXPECT_EQ_U64(t, 120, a->record.width);
	DD_EXPECT_EQ_U64(t, 80, a->record.height);
	DD_EXPECT_STR(t, "pal8", pixel_format_of(a));
	DD_EXPECT_STR(t, "<x:xmpmeta></x:xmpmeta>", part_text(a, LF_PART_XMP));

	joined = packed(t, gif_with(lft_cat(6, lft_u8s(3, 0x21, 0xFF, 11), lft_str("XMP DataXMP"), lft_u8s(1, 3),
	                                    lft_str("abc"), lft_cat(2, lft_u8s(1, 2), lft_str("de")), lft_u8s(1, 0))));
	DD_EXPECT_STR(t, "abcde", part_text(joined, LF_PART_XMP));

	DD_EXPECT(t, errored(packed(t, lft_str("GIF87b0123456789"))));
	DD_EXPECT(t, !lf_scan_has(&a->record, LF_SCAN_ANIMATED));
	lft_end(t);
}

static void gif_scan_keeps_its_screen_and_frame_when_its_xmp_packet_runs_out_of_memory_as_head_s_catch_did(dd_test* t)
{
	lft_buf g;
	lf_scan_options options;
	dd_arena fixed;
	lf_scan_record record;

	lft_begin(t);
	/* A packet of 40000 bytes: the arena holds the 64 KB window the scan reads through, but not the copy of the packet
	   beside it. */
	g = lft_builder();
	lft_put_text(&g, "GIF89a");
	lft_put_le16(&g, 120);
	lft_put_le16(&g, 80);
	lft_put(&g, lft_u8s(3, 0x80, 0, 0));
	lft_put_zeros(&g, 6);
	lft_put(&g, lft_u8s(3, 0x21, 0xFF, 11));
	lft_put_text(&g, "XMP DataXMP");
	lft_put_text(&g, "<x:xmpmeta>");
	lft_put(&g, lft_fill(40000, 'p'));
	lft_put_text(&g, "</x:xmpmeta>");
	lft_put(&g, lft_u8s(2, 1, 0xFF));
	lft_put_zeros(&g, 4);
	lft_put_u8(&g, 0x2C);
	lft_put_zeros(&g, 8);
	lft_put(&g, lft_u8s(6, 0, 2, 1, 0, 0, 0x3B));

	memset(&options, 0, sizeof options);
	options.intent = LF_SCAN_INTENT_INDEX;
	options.limits = lf_scan_limits_default();
	dd_arena_init(&fixed, dd_arena_bytes(lft_arena(), 64 * 1024 + 16 * 1024));
	memset(&record, 0, sizeof record);
	DD_EXPECT_OK(t, lf_scan(lft_reader(lft_buf_view(&g)), &options, &fixed, &record, NULL));
	DD_EXPECT(t, lf_scan_has(&record, LF_SCAN_SUCCESS));
	DD_EXPECT_EQ_U64(t, 120, record.width);
	DD_EXPECT_EQ_U64(t, 80, record.height);
	DD_EXPECT(t, !lf_locator_present(&record.parts[LF_PART_XMP]));
	lft_end(t);
}

/* A GIF of images frames, each with its graphic control extension - a tenth of a second - then its image: the
   descriptor, the LZW code size, one sub-block and the end of its data. */
static dd_view_u8 gif_of_frames(uint32_t images)
{
	lft_buf g = lft_builder();
	uint32_t i;

	lft_put_text(&g, "GIF89a");
	lft_put_le16(&g, 16);
	lft_put_le16(&g, 8);
	lft_put(&g, lft_u8s(3, 0x80, 0, 0));
	lft_put_zeros(&g, 6);
	for (i = 0; i < images; ++i)
	{
		lft_put(&g, lft_u8s(4, 0x21, 0xF9, 4, 0));
		lft_put_le16(&g, 10);
		lft_put(&g, lft_u8s(2, 0, 0));
		lft_put_u8(&g, 0x2C);
		lft_put_zeros(&g, 8);
		lft_put(&g, lft_u8s(5, 0, 2, 1, 0, 0));
	}
	lft_put_u8(&g, 0x3B);
	return lft_buf_view(&g);
}

static void gif_holding_a_second_image_scans_as_an_animation(dd_test* t)
{
	const lf_scan_parts* still;
	const lf_scan_parts* animation;
	const lf_scan_parts* described;
	lft_buf xmp_first;
	dd_view_u8 two;
	uint32_t b;
	int i;

	lft_begin(t);
	still = packed(t, gif_of_frames(1));
	DD_EXPECT(t, succeeded(still));
	DD_EXPECT(t, !lf_scan_has(&still->record, LF_SCAN_ANIMATED));

	animation = packed(t, gif_of_frames(3));
	DD_EXPECT(t, succeeded(animation));
	DD_EXPECT(t, lf_scan_has(&animation->record, LF_SCAN_ANIMATED));
	DD_EXPECT_EQ_U64(t, 16, animation->record.width);
	DD_EXPECT_EQ_U64(t, 8, animation->record.height);

	/* A raw XMP packet ahead of the frames, as Photoshop writes an animation: its magic trailer steps a GIF reader over
	   it, and the scan steps over it the same way, to the frames after it. */
	xmp_first = lft_builder();
	lft_put_text(&xmp_first, "GIF89a");
	lft_put_le16(&xmp_first, 16);
	lft_put_le16(&xmp_first, 8);
	lft_put(&xmp_first, lft_u8s(3, 0x80, 0, 0));
	lft_put_zeros(&xmp_first, 6);
	lft_put(&xmp_first, lft_u8s(3, 0x21, 0xFF, 11));
	lft_put_text(&xmp_first, "XMP DataXMP");
	lft_put_text(&xmp_first, "<x:xmpmeta></x:xmpmeta>");
	lft_put_u8(&xmp_first, 0x01);
	for (b = 0xFF; b > 0; --b)
	{
		lft_put_u8(&xmp_first, b);
	}
	lft_put(&xmp_first, lft_u8s(2, 0, 0));
	for (i = 0; i < 2; ++i)
	{
		lft_put_u8(&xmp_first, 0x2C);
		lft_put_zeros(&xmp_first, 8);
		lft_put(&xmp_first, lft_u8s(5, 0, 2, 1, 0, 0));
	}
	lft_put_u8(&xmp_first, 0x3B);

	described = packed(t, lft_buf_view(&xmp_first));
	DD_EXPECT(t, lf_scan_has(&described->record, LF_SCAN_ANIMATED));
	DD_EXPECT_STR(t, "<x:xmpmeta></x:xmpmeta>", part_text(described, LF_PART_XMP));

	/* Cut inside its second image, it is still known for one. */
	two = gif_of_frames(2);
	DD_EXPECT(t, lf_scan_has(&packed(t, lft_cut(two, two.len - 4))->record, LF_SCAN_ANIMATED));
	lft_end(t);
}

/* A big-endian TIFF: IFD0 with the dimensions, orientation 5, XMP and a GPS directory - south latitude 10 30' 0", west
   longitude 20 0' 36" - and IFD1 with a 32-byte thumbnail. */
typedef struct tiff_file
{
	dd_view_u8 b;
	uint32_t gps_offset;
	uint32_t ifd1_offset;
} tiff_file;

static tiff_file make_tiff(void)
{
	const uint32_t xmp_offset = 8u + 2u + 5u * 12u + 4u;
	const uint32_t gps_offset = xmp_offset + 8u;
	const uint32_t ifd1_offset = gps_offset + 2u + 4u * 12u + 4u + 48u;
	const uint32_t rationals = gps_offset + 2u + 4u * 12u + 4u;
	lft_buf t = lft_builder();
	tiff_file out;

	lft_put_text(&t, "MM");
	lft_put_be16(&t, 42);
	lft_put_be32(&t, 8);

	lft_put_be16(&t, 5);
	lft_put(&t, lft_cat(4, lft_be16(0x0100), lft_be16(4), lft_be32(1), lft_be32(4000)));
	lft_put(&t, lft_cat(5, lft_be16(0x0101), lft_be16(3), lft_be32(1), lft_be16(3000), lft_be16(0)));
	lft_put(&t, lft_cat(5, lft_be16(0x0112), lft_be16(3), lft_be32(1), lft_be16(5), lft_be16(0)));
	lft_put(&t, lft_cat(4, lft_be16(700), lft_be16(1), lft_be32(8), lft_be32(xmp_offset)));
	lft_put(&t, lft_cat(4, lft_be16(0x8825), lft_be16(4), lft_be32(1), lft_be32(gps_offset)));
	lft_put_be32(&t, ifd1_offset);
	lft_put_text(&t, "<x:xmp/>");

	lft_put_be16(&t, 4);
	lft_put(&t, lft_cat(4, lft_be16(1), lft_be16(2), lft_be32(2), lft_lit("S\0\0\0", 4)));
	lft_put(&t, lft_cat(4, lft_be16(2), lft_be16(5), lft_be32(3), lft_be32(rationals)));
	lft_put(&t, lft_cat(4, lft_be16(3), lft_be16(2), lft_be32(2), lft_lit("W\0\0\0", 4)));
	lft_put(&t, lft_cat(4, lft_be16(4), lft_be16(5), lft_be32(3), lft_be32(rationals + 24u)));
	lft_put_be32(&t, 0);
	lft_put(&t, lft_cat(6, lft_be32(10), lft_be32(1), lft_be32(30), lft_be32(1), lft_be32(0), lft_be32(1)));
	lft_put(&t, lft_cat(6, lft_be32(20), lft_be32(1), lft_be32(0), lft_be32(1), lft_be32(36), lft_be32(1)));

	lft_put_be16(&t, 2);
	lft_put(&t, lft_cat(4, lft_be16(0x0201), lft_be16(4), lft_be32(1), lft_be32(ifd1_offset + 2u + 24u + 4u)));
	lft_put(&t, lft_cat(4, lft_be16(0x0202), lft_be16(4), lft_be32(1), lft_be32(32)));
	lft_put_be32(&t, 0);
	lft_put_zeros(&t, 64);

	out.b = lft_buf_view(&t);
	out.gps_offset = gps_offset;
	out.ifd1_offset = ifd1_offset;
	return out;
}

static void tiff_scan_reads_its_own_directories(dd_test* t)
{
	tiff_file tiff;
	const lf_scan_parts* r;
	const lf_locator* thumbnail;
	lf_exif_summary summary;

	lft_begin(t);
	tiff = make_tiff();
	r = packed(t, tiff.b);
	thumbnail = &r->record.parts[LF_PART_TIFF_THUMBNAIL];

	DD_EXPECT(t, succeeded(r));
	DD_EXPECT_EQ_U64(t, 4000, r->record.width);
	DD_EXPECT_EQ_U64(t, 3000, r->record.height);
	DD_EXPECT(t, oriented(r, 5));
	DD_EXPECT_STR(t, "<x:xmp/>", part_text(r, LF_PART_XMP));
	DD_EXPECT(t, lf_scan_has(&r->record, LF_SCAN_HAS_LOCATION));
	DD_EXPECT(t, r->record.location.latitude == -10.5);
	DD_EXPECT_NEAR(t, -20.01, r->record.location.longitude, 1e-9);
	DD_EXPECT_EQ_U64(t, 32, thumbnail->stored);
	DD_EXPECT_EQ_U64(t, tiff.ifd1_offset + 30u, thumbnail->offset);

	/* The rules are an EXIF block's: the same directories as a block read the same. */
	summary = lf_summarize_exif(tiff.b);
	DD_EXPECT_EQ_U64(t, r->record.orientation, summary.orientation);
	DD_EXPECT(t, summary.thumbnail.offset == thumbnail->offset && summary.thumbnail.size == thumbnail->stored);
	lft_end(t);
}

static void tiff_scan_keeps_an_image_whose_gps_directory_is_damaged(dd_test* t)
{
	tiff_file tiff;
	const lf_scan_parts* r;

	lft_begin(t);
	/* The latitude's values point past the end of the file: the position goes, and the image stays. */
	tiff = make_tiff();
	r = packed(t, lft_with_byte(tiff.b, tiff.gps_offset + 2u + 12u + 8u, 0x7F));

	DD_EXPECT(t, succeeded(r));
	DD_EXPECT(t, !errored(r));
	DD_EXPECT_EQ_U64(t, 4000, r->record.width);
	DD_EXPECT(t, !lf_scan_has(&r->record, LF_SCAN_HAS_LOCATION));
	DD_EXPECT(t, oriented(r, 5));
	lft_end(t);
}

static const lf_photoshop_blocks no_blocks = {0};

/* Splits the Photoshop resources in data, packed into the test's arena; never null. */
static const lf_photoshop_blocks* split(dd_test* t, dd_view_u8 data, bool has_signature)
{
	dd_pack pack = lft_pack();
	const lf_photoshop_blocks* out = NULL;
	return DD_EXPECT_OK(t, lf_parse_photoshop_resources(data, has_signature, lft_scratch(), &pack, &out, NULL)) &&
	               out != NULL
	           ? out
	           : &no_blocks;
}

/* A resource: its signature, id, an empty name and the data, padded to an even size when pad is true. */
static dd_view_u8 resource(uint32_t id, dd_view_u8 data, bool pad)
{
	return lft_cat(5, lft_str("8BIM"), lft_be16(id), lft_u8s(2, 0, 0), lft_be32((uint32_t)data.len),
	               lft_cat(2, data, lft_zeros(pad && (data.len & 1) != 0 ? 1u : 0u)));
}

/* A PSD's header, an empty colour mode section, and these resources. */
static dd_view_u8 psd_of(dd_view_u8 resources, size_t trailing)
{
	return lft_cat(5, lft_str("8BPS"),
	               lft_cat(7, lft_be16(1), lft_zeros(6), lft_be16(3), lft_be32(50), lft_be32(70), lft_be16(8),
	                       lft_be16(3)),
	               lft_be32(0), lft_cat(2, lft_be32((uint32_t)resources.len), resources), lft_zeros(trailing));
}

static void psd_scan_reads_the_header_and_its_image_resources(dd_test* t)
{
	dd_view_u8 resources;
	const lf_scan_parts* r;

	lft_begin(t);
	resources = lft_cat(2,
	                    lft_cat(5, lft_str("8BIM"), lft_be16(0x0424), lft_u8s(2, 0, 0), lft_be32(5),
	                            lft_lit("<xmp>\0", 6)),
	                    lft_cat(5, lft_str("8BIM"), lft_be16(0x0404), lft_cat(2, lft_u8s(1, 3), lft_str("abc")),
	                            lft_be32(4), lft_str("iptc")));
	r = packed(t, psd_of(resources, 16));

	DD_EXPECT(t, succeeded(r));
	DD_EXPECT_EQ_U64(t, 70, r->record.width);
	DD_EXPECT_EQ_U64(t, 50, r->record.height);
	DD_EXPECT_STR(t, "rgb32", pixel_format_of(r));
	DD_EXPECT_STR(t, "<xmp>", part_text(r, LF_PART_XMP));
	DD_EXPECT_STR(t, "iptc", part_text(r, LF_PART_IPTC));
	dd_slice_u8 wide = lft_dup(psd_of(resources, 16));
	lft_poke(wide, 23, 16);
	r = packed(t, lft_view(wide));
	DD_EXPECT(t, succeeded(r));
	DD_EXPECT_STR(t, "rgb48", pixel_format_of(r));
	DD_EXPECT_EQ_U64(t, 16, r->record.picture.bit_depth);
	lft_poke(wide, 25, 2);
	DD_EXPECT(t, !succeeded(packed(t, lft_view(wide))));
	lft_end(t);
}

static void bmp_scan_reads_the_info_header(dd_test* t)
{
	lft_buf b;
	const lf_scan_parts* r;

	lft_begin(t);
	b = lft_builder();
	lft_put_text(&b, "BM");
	lft_put_zeros(&b, 12);
	lft_put_le32(&b, 40);
	lft_put_le32(&b, 64);
	lft_put_le32(&b, 0xFFFFFFE0u);
	lft_put_le16(&b, 1);
	lft_put_le16(&b, 24);
	lft_put_zeros(&b, 24);

	r = packed(t, lft_buf_view(&b));
	DD_EXPECT(t, succeeded(r));
	DD_EXPECT_EQ_U64(t, 64, r->record.width);
	DD_EXPECT_EQ_U64(t, 32, r->record.height);
	DD_EXPECT_STR(t, "RGB24", pixel_format_of(r));
	lft_end(t);
}

static void photoshop_resources_sort_into_blocks_and_drop_the_iptc_digest(dd_test* t)
{
	dd_view_u8 r;
	const lf_photoshop_blocks* blocks;

	lft_begin(t);
	r = lft_cat(4, lft_lit("Photoshop 3.0\0", 14), resource(0x0404, lft_str("abc"), true),
	            resource(0x0425, lft_str("dg"), true), resource(0x03ED, lft_str("rs"), true));
	blocks = split(t, r, true);
	DD_EXPECT_EQ_U64(t, 1, blocks->well_formed);
	DD_EXPECT_STR(t, "abc", lft_block_text(&blocks->block, blocks->iptc));
	DD_EXPECT_EQ_U64(t, 14, dd_block_bytes(&blocks->block, blocks->photoshop).len);

	DD_EXPECT_EQ_U64(t, 0, split(t, r, false)->well_formed);
	lft_end(t);
}

static void photoshop_resources_end_at_one_whose_length_reaches_4_gib_on_every_target(dd_test* t)
{
	dd_view_u8 r;
	const lf_photoshop_blocks* blocks;

	lft_begin(t);
	/* Its padded length passes 32 bits, which on x86 once wrapped to 0 and walked on into its data. */
	r = lft_cat(2, lft_cat(4, lft_str("8BIM"), lft_be16(0x03ED), lft_u8s(2, 0, 0), lft_be32(0xFFFFFFFFu)),
	            resource(0x0404, lft_str("abc"), true));
	blocks = split(t, r, false);
	DD_EXPECT_EQ_U64(t, 0, blocks->well_formed);
	DD_EXPECT_EQ_U64(t, 0, dd_block_bytes(&blocks->block, blocks->iptc).len);
	DD_EXPECT_EQ_U64(t, 0, dd_block_bytes(&blocks->block, blocks->photoshop).len);
	lft_end(t);
}

static bool resource_at(dd_view_u8 data, size_t len, uint64_t available, lf_photoshop_resource_header* out)
{
	memset(out, 0, sizeof *out);
	return lf_read_photoshop_resource(lft_cut(data, len), available, out);
}

static void photoshop_resources_are_read_by_one_rule_the_name_padded_to_an_even_size_and_the_last_pad_byte_optional(
	dd_test* t)
{
	dd_view_u8 odd;
	dd_view_u8 even;
	dd_view_u8 longest;
	dd_view_u8 huge;
	lf_photoshop_resource_header h;

	lft_begin(t);
	/* Three letters and their length byte fill four bytes; two take a pad byte to fill four. */
	odd = lft_cat(6, lft_str("8BIM"), lft_be16(0x0404), lft_cat(2, lft_u8s(1, 3), lft_str("abc")), lft_be32(5),
	              lft_str("hello"), lft_u8s(1, 0));
	DD_EXPECT(t, resource_at(odd, odd.len, odd.len, &h));
	DD_EXPECT_EQ_U64(t, 0x0404, h.id);
	DD_EXPECT_EQ_U64(t, 4, h.name_size);
	DD_EXPECT_EQ_U64(t, 14, h.data_offset);
	DD_EXPECT_EQ_U64(t, 5, h.length);
	DD_EXPECT_EQ_U64(t, 20, h.size);
	DD_EXPECT(t, !lf_photoshop_lacks_pad(&h));

	even = lft_cat(4, lft_str("8BIM"), lft_be16(0x0424), lft_cat(3, lft_u8s(1, 2), lft_str("ab"), lft_u8s(1, 0)),
	               lft_be32(0));
	DD_EXPECT(t, resource_at(even, even.len, even.len, &h));
	DD_EXPECT(t, h.name_size == 4 && h.data_offset == 14 && h.size == 14);

	longest = lft_cat(4, lft_str("8BIM"), lft_be16(0x0BB7), lft_cat(2, lft_u8s(1, 255), lft_fill(255, 'n')),
	                  lft_be32(0));
	DD_EXPECT(t, resource_at(longest, longest.len, longest.len, &h));
	DD_EXPECT_EQ_U64(t, LF_MAX_PHOTOSHOP_RESOURCE_HEADER, h.data_offset);

	/* The last resource may lack the pad byte after its data, but not its data. */
	DD_EXPECT(t, resource_at(odd, 19, 19, &h));
	DD_EXPECT(t, h.size == 19 && lf_photoshop_lacks_pad(&h) && lf_photoshop_padded_size(&h) == 20);
	DD_EXPECT(t, !resource_at(odd, 18, 18, &h));

	/* A 4 GiB resource is measured past 32 bits on every target: its data does not fit 4 GiB. */
	huge = lft_cat(4, lft_str("8BIM"), lft_be16(0x03ED), lft_u8s(2, 0, 0), lft_be32(0xFFFFFFFFu));
	DD_EXPECT(t, !resource_at(huge, huge.len, 0xFFFFFFFFu, &h));

	/* Nothing is read from bytes that end inside the header or do not start with the signature. */
	DD_EXPECT(t, !resource_at(odd, 13, odd.len, &h));
	DD_EXPECT(t, !resource_at(even, 11, even.len, &h));
	DD_EXPECT(t, !resource_at(lft_with_byte(odd, 3, 'X'), odd.len, odd.len, &h));
	lft_end(t);
}

static void the_scans_read_a_last_photoshop_resource_that_lacks_its_pad_byte_and_keep_it_padded(dd_test* t)
{
	dd_view_u8 r;
	const lf_photoshop_blocks* blocks;
	const lf_scan_parts* result;

	lft_begin(t);
	r = lft_cat(2, resource(0x0404, lft_str("abc"), true), resource(0x03ED, lft_str("res"), false));
	blocks = split(t, r, false);
	DD_EXPECT_EQ_U64(t, 1, blocks->well_formed);
	DD_EXPECT_STR(t, "abc", lft_block_text(&blocks->block, blocks->iptc));
	DD_EXPECT_BYTES(t, resource(0x03ED, lft_str("res"), true), dd_block_bytes(&blocks->block, blocks->photoshop));

	/* A PSD's resources end where their length says: the last one's pad byte is missing though the file goes on. */
	result = packed(t,
	                psd_of(lft_cat(2, resource(0x03ED, lft_str("rs"), true), resource(0x0424, lft_str("<xmp>"), false)),
	                       16));
	DD_EXPECT(t, succeeded(result));
	DD_EXPECT_STR(t, "<xmp>", part_text(result, LF_PART_XMP));
	lft_end(t);
}

static void a_psd_whose_last_resource_header_runs_past_the_end_of_the_file_keeps_what_was_read_before_it(dd_test* t)
{
	dd_view_u8 resources;
	const lf_scan_parts* r;

	lft_begin(t);
	/* The second resource's 20-byte name runs past the resources and the file. */
	resources = lft_cat(2, resource(0x0424, lft_str("<xmp>"), true),
	                    lft_cat(4, lft_str("8BIM"), lft_be16(0x0404), lft_u8s(1, 20), lft_str("abcdef")));
	r = packed(t, psd_of(resources, 0));

	DD_EXPECT(t, succeeded(r));
	DD_EXPECT(t, !errored(r));
	DD_EXPECT_EQ_U64(t, 70, r->record.width);
	DD_EXPECT_STR(t, "<xmp>", part_text(r, LF_PART_XMP));
	DD_EXPECT_EQ_U64(t, 0, lf_scan_parts_bytes(r, LF_PART_IPTC).len);
	lft_end(t);
}

static void the_first_photoshop_resource_of_each_kind_that_holds_anything_is_the_one_read(dd_test* t)
{
	dd_view_u8 r;
	const lf_photoshop_blocks* blocks;
	const lf_scan_parts* result;

	lft_begin(t);
	/* An empty IPTC resource, then two holding records, and two XMP resources. */
	r = lft_cat(5, resource(0x0404, dd_view_u8_make(NULL, 0), true), resource(0x0424, lft_str("<a/>"), true),
	            resource(0x0404, lft_str("first"), true), resource(0x0404, lft_str("last"), true),
	            resource(0x0424, lft_str("<b/>"), true));
	blocks = split(t, r, false);
	DD_EXPECT_EQ_U64(t, 1, blocks->well_formed);
	DD_EXPECT_STR(t, "first", lft_block_text(&blocks->block, blocks->iptc));
	DD_EXPECT_STR(t, "<a/>", lft_block_text(&blocks->block, blocks->xmp));
	DD_EXPECT_EQ_U64(t, 0, dd_block_bytes(&blocks->block, blocks->photoshop).len);

	result = packed(t, psd_of(r, 16));
	DD_EXPECT(t, succeeded(result));
	DD_EXPECT_STR(t, "first", part_text(result, LF_PART_IPTC));
	DD_EXPECT_STR(t, "<a/>", part_text(result, LF_PART_XMP));
	lft_end(t);
}

static void files_too_short_to_identify_are_not_scanned(dd_test* t)
{
	const lf_scan_parts* result;

	lft_begin(t);
	result = packed(t, lft_u8s(4, 0xFF, 0xD8, 0xFF, 0xD9));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_UNKNOWN, result->record.image_format);
	DD_EXPECT(t, !succeeded(result));
	DD_EXPECT(t, lf_can_scan(LF_IMAGE_FORMAT_JPEG));
	DD_EXPECT(t, lf_can_scan(LF_IMAGE_FORMAT_HEIF));
	DD_EXPECT(t, lf_can_scan(LF_IMAGE_FORMAT_JXL));
	DD_EXPECT(t, !lf_can_scan(LF_IMAGE_FORMAT_UNKNOWN));
	lft_end(t);
}

/* A record is the scan a stream is charged for: one read of a small file. */
static void a_small_jpeg_over_a_stream_costs_one_read(dd_test* t)
{
	lft_counting_file s;
	lf_scan_record record;

	lft_begin(t);
	lft_counting_file_init(&s, make_jpeg(false));
	memset(&record, 0, sizeof record);
	DD_EXPECT_OK(t, lf_scan(&s.reader, NULL, lft_scratch(), &record, NULL));
	DD_EXPECT(t, lf_scan_has(&record, LF_SCAN_SUCCESS));
	DD_EXPECT_EQ_U64(t, 1, s.reads);
	lft_end(t);
}

static const dd_test_case scan_cases[] = {
	{"jpeg_record", jpeg_record},
	{"jpeg_read_part", jpeg_read_part},
	{"jpeg_icc_pieces", jpeg_icc_pieces},
	{"png_record", png_record},
	{"png_compressed_xmp", png_compressed_xmp},
	{"wav_record", wav_record},
	{"short_file", short_file},
	{"unknown_file", unknown_file},
	{"reader_failure", reader_failure},
	{"needs_scratch", needs_scratch},
	{"fixed_scratch_refused", fixed_scratch_refused},
	{"refuse_each", refuse_each},
	{"reader_borrows_memory_and_refuses_reads_past_the_end", reader_borrows_memory_and_refuses_reads_past_the_end},
	{"reader_reads_a_stream_a_block_at_a_time", reader_reads_a_stream_a_block_at_a_time},
	{"reader_reports_a_stream_that_returns_less_than_it_holds",
     reader_reports_a_stream_that_returns_less_than_it_holds},
	{"memory_stream_writes_grows_and_shrinks", memory_stream_writes_grows_and_shrinks},
	{"view_stream_reads_its_bytes_in_place_and_refuses_every_write",
     view_stream_reads_its_bytes_in_place_and_refuses_every_write},
	{"a_scan_reads_a_view_stream_as_it_reads_the_file_the_stream_views",
     a_scan_reads_a_view_stream_as_it_reads_the_file_the_stream_views},
	{"a_structure_table_s_values_read_as_two_byte_little_endian_numbers_in_the_table_s_order",
     a_structure_table_s_values_read_as_two_byte_little_endian_numbers_in_the_table_s_order},
	{"zlib_streams_inflate_stored_fixed_and_dynamic_blocks", zlib_streams_inflate_stored_fixed_and_dynamic_blocks},
	{"zlib_streams_that_zlib_would_refuse_are_refused", zlib_streams_that_zlib_would_refuse_are_refused},
	{"crc32_matches_the_published_check_value", crc32_matches_the_published_check_value},
	{"formats_are_told_apart_by_their_first_bytes", formats_are_told_apart_by_their_first_bytes},
	{"jpeg_scan_reads_the_frame_and_every_metadata_block", jpeg_scan_reads_the_frame_and_every_metadata_block},
	{"jpeg_inspect_scan_reports_its_structure", jpeg_inspect_scan_reports_its_structure},
	{"jpeg_cut_short_before_its_scan_keeps_what_it_read", jpeg_cut_short_before_its_scan_keeps_what_it_read},
	{"jpeg_photoshop_resources_stop_at_the_limit_on_a_whole_resource",
     jpeg_photoshop_resources_stop_at_the_limit_on_a_whole_resource},
	{"exif_summary_prefers_the_primary_orientation_and_finds_the_thumbnail",
     exif_summary_prefers_the_primary_orientation_and_finds_the_thumbnail},
	{"png_scan_reads_the_header_and_metadata_on_both_sides_of_the_image_data",
     png_scan_reads_the_header_and_metadata_on_both_sides_of_the_image_data},
	{"png_compressed_xmp_inflates", png_compressed_xmp_inflates},
	{"png_that_libpng_would_refuse_is_not_scanned", png_that_libpng_would_refuse_is_not_scanned},
	{"png_with_an_animation_control_chunk_scans_as_an_animation",
     png_with_an_animation_control_chunk_scans_as_an_animation},
	{"png_reports_the_primaries_its_cicp_chunk_names_and_none_without_one",
     png_reports_the_primaries_its_cicp_chunk_names_and_none_without_one},
	{"png_metadata_search_ends_at_a_damaged_metadata_chunk", png_metadata_search_ends_at_a_damaged_metadata_chunk},
	{"png_colour_profile_is_read_without_the_rest_of_a_chunk_that_outlasts_it",
     png_colour_profile_is_read_without_the_rest_of_a_chunk_that_outlasts_it},
	{"png_colour_profile_padded_past_the_first_window_is_still_read_as_libpng_reads_it",
     png_colour_profile_padded_past_the_first_window_is_still_read_as_libpng_reads_it},
	{"png_text_before_the_image_data_that_libpng_would_not_read_is_not_read",
     png_text_before_the_image_data_that_libpng_would_not_read_is_not_read},
	{"webp_scan_reads_simple_lossy_and_lossless_files", webp_scan_reads_simple_lossy_and_lossless_files},
	{"webp_extended_file_gives_its_metadata_chunks_which_follow_the_image",
     webp_extended_file_gives_its_metadata_chunks_which_follow_the_image},
	{"webp_canvas_that_disagrees_with_its_image_is_not_read", webp_canvas_that_disagrees_with_its_image_is_not_read},
	{"webp_canvas_distinguishes_a_failed_read_from_a_short_file",
     webp_canvas_distinguishes_a_failed_read_from_a_short_file},
	{"gif_scan_reads_the_screen_and_both_forms_of_xmp_extension",
     gif_scan_reads_the_screen_and_both_forms_of_xmp_extension},
	{"gif_scan_keeps_its_screen_and_frame_when_its_xmp_packet_runs_out_of_memory_as_head_s_catch_did",
     gif_scan_keeps_its_screen_and_frame_when_its_xmp_packet_runs_out_of_memory_as_head_s_catch_did},
	{"gif_holding_a_second_image_scans_as_an_animation", gif_holding_a_second_image_scans_as_an_animation},
	{"tiff_scan_reads_its_own_directories", tiff_scan_reads_its_own_directories},
	{"tiff_scan_keeps_an_image_whose_gps_directory_is_damaged",
     tiff_scan_keeps_an_image_whose_gps_directory_is_damaged},
	{"psd_scan_reads_the_header_and_its_image_resources", psd_scan_reads_the_header_and_its_image_resources},
	{"bmp_scan_reads_the_info_header", bmp_scan_reads_the_info_header},
	{"photoshop_resources_sort_into_blocks_and_drop_the_iptc_digest",
     photoshop_resources_sort_into_blocks_and_drop_the_iptc_digest},
	{"photoshop_resources_end_at_one_whose_length_reaches_4_gib_on_every_target",
     photoshop_resources_end_at_one_whose_length_reaches_4_gib_on_every_target},
	{"photoshop_resources_are_read_by_one_rule_the_name_padded_to_an_even_size_and_the_last_pad_byte_optional",
     photoshop_resources_are_read_by_one_rule_the_name_padded_to_an_even_size_and_the_last_pad_byte_optional},
	{"the_scans_read_a_last_photoshop_resource_that_lacks_its_pad_byte_and_keep_it_padded",
     the_scans_read_a_last_photoshop_resource_that_lacks_its_pad_byte_and_keep_it_padded},
	{"a_psd_whose_last_resource_header_runs_past_the_end_of_the_file_keeps_what_was_read_before_it",
     a_psd_whose_last_resource_header_runs_past_the_end_of_the_file_keeps_what_was_read_before_it},
	{"the_first_photoshop_resource_of_each_kind_that_holds_anything_is_the_one_read",
     the_first_photoshop_resource_of_each_kind_that_holds_anything_is_the_one_read},
	{"files_too_short_to_identify_are_not_scanned", files_too_short_to_identify_are_not_scanned},
	{"a_small_jpeg_over_a_stream_costs_one_read", a_small_jpeg_over_a_stream_costs_one_read},
};

const dd_test_suite lf_scan_suite = {"scan", scan_cases, sizeof scan_cases / sizeof scan_cases[0]};

/* ---- The packed scan --------------------------------------------------------------------------------------------- */

static void expect_same_record(dd_test* t, const lf_scan_record* a, const lf_scan_record* b)
{
	DD_EXPECT(t, memcmp(a, b, sizeof *a) == 0);
}

static void pack_into_buffer(dd_test* t)
{
	lft_buf file;
	built_parts at;
	lft_file f;
	dd_arena scratch;
	lf_scan_record r;
	uint64_t memory[1024];
	dd_pack pack;
	const lf_scan_parts* parts = NULL;

	lft_buf_init(&file, t->alloc);
	build_jpeg(t, &file, &at, true);
	if (!lft_buf_ok(t, &file) || !DD_EXPECT_OK(t, scan_bytes(t, lft_buf_view(&file), &r)))
	{
		lft_buf_free(&file);
		return;
	}
	lft_file_init(&f, lft_buf_view(&file));
	lft_scratch_init(&scratch, t);
	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)memory, sizeof memory));
	if (DD_EXPECT_OK(t, lf_scan_pack(&f.reader, NULL, &scratch, &pack, &parts, NULL)))
	{
		lft_buf icc;

		DD_EXPECT(t, !pack.allocated);
		DD_EXPECT(t, (const void*)parts == (const void*)memory);
		DD_EXPECT_EQ_U64(t, LF_SCAN_PARTS_MAGIC, parts->block.magic);
		DD_EXPECT_EQ_U64(t, pack.needed, parts->block.size);
		expect_same_record(t, &r, &parts->record);
		DD_EXPECT_BYTES(t, dd_view_u8_make(file.p + at.tiff_at, at.tiff_len), lf_scan_parts_bytes(parts, LF_PART_EXIF));
		DD_EXPECT_BYTES(t, dd_view_u8_make(file.p + at.xmp_at, at.xmp_len), lf_scan_parts_bytes(parts, LF_PART_XMP));

		/* The two pieces of the profile, joined. */
		lft_buf_init(&icc, t->alloc);
		lft_icc_rgb_profile(&icc);
		DD_EXPECT_BYTES(t, lft_buf_view(&icc), lf_scan_parts_bytes(parts, LF_PART_ICC));
		lft_buf_free(&icc);
		DD_EXPECT_EQ_U64(t, 0, lf_scan_parts_bytes(parts, LF_PART_IPTC).len);
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	lft_buf_free(&file);
}

static void pack_too_small(dd_test* t)
{
	lft_buf file;
	built_parts at;
	lft_file f;
	dd_arena scratch;
	uint64_t small[8];
	dd_pack pack;
	const lf_scan_parts* parts = NULL;
	dd_error error;

	lft_buf_init(&file, t->alloc);
	build_png(t, &file, &at, true);
	if (lft_buf_ok(t, &file))
	{
		lft_file_init(&f, lft_buf_view(&file));
		lft_scratch_init(&scratch, t);
		pack = dd_pack_into(dd_slice_u8_make((uint8_t*)small, sizeof small));
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_scan_pack(&f.reader, NULL, &scratch, &pack, &parts, &error));
		DD_EXPECT(t, parts == NULL);
		DD_EXPECT(t, pack.needed > sizeof small);
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, error.status);
		DD_EXPECT_EQ_U64(t, 0, scratch.used);

		/* A buffer of the size it said is enough, and the packed XMP is the packet the zlib stream holds. */
		{
			const size_t needed = pack.needed;
			uint8_t* memory = (uint8_t*)dd_alloc(t->alloc, needed + 8);
			if (DD_EXPECT(t, memory != NULL))
			{
				lft_buf xmp;
				uint8_t* aligned = memory + ((8u - ((uintptr_t)memory & 7u)) & 7u);
				pack = dd_pack_into(dd_slice_u8_make(aligned, needed));
				if (DD_EXPECT_OK(t, lf_scan_pack(&f.reader, NULL, &scratch, &pack, &parts, NULL)))
				{
					lft_buf_init(&xmp, t->alloc);
					build_xmp(&xmp);
					DD_EXPECT_BYTES(t, lft_buf_view(&xmp), lf_scan_parts_bytes(parts, LF_PART_XMP));
					lft_buf_free(&xmp);
				}
				dd_free(t->alloc, memory, needed + 8);
			}
		}
		dd_arena_free(&scratch);
	}
	lft_buf_free(&file);
}

static void pack_from_allocator(dd_test* t)
{
	lft_buf file;
	built_parts at;
	lft_file f;
	dd_arena scratch;
	dd_pack pack;
	const lf_scan_parts* parts = NULL;

	lft_buf_init(&file, t->alloc);
	build_jpeg(t, &file, &at, false);
	if (lft_buf_ok(t, &file))
	{
		lft_file_init(&f, lft_buf_view(&file));
		lft_scratch_init(&scratch, t);
		pack = dd_pack_alloc(t->alloc);
		if (DD_EXPECT_OK(t, lf_scan_pack(&f.reader, NULL, &scratch, &pack, &parts, NULL)))
		{
			DD_EXPECT(t, pack.allocated);
			DD_EXPECT_EQ_U64(t, 640, parts->record.width);
			DD_EXPECT_EQ_U64(t, DD_OK, parts->error.status);
			DD_EXPECT_BYTES(t, dd_view_u8_make(file.p + at.icc_at, at.icc_len),
			                lf_scan_parts_bytes(parts, LF_PART_ICC));
			dd_block_free(&parts->block, t->alloc);
		}
		dd_arena_free(&scratch);
	}
	lft_buf_free(&file);
}

static dd_status pack_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const lft_buf* file = (const lft_buf*)ctx;
	lft_file f;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(alloc);
	const lf_scan_parts* parts = NULL;
	dd_status status;

	(void)t;
	lft_file_init(&f, lft_buf_view(file));
	dd_arena_init_growable(&scratch, alloc, 4096);
	status = lf_scan_pack(&f.reader, NULL, &scratch, &pack, &parts, NULL);
	dd_arena_free(&scratch);
	if (status == DD_OK)
	{
		dd_block_free(&parts->block, alloc);
	}
	return status;
}

static void pack_refuse_each(dd_test* t)
{
	lft_buf file;
	built_parts at;

	lft_buf_init(&file, t->alloc);
	build_png(t, &file, &at, true);
	if (lft_buf_ok(t, &file))
	{
		dd_test_refuse_each(t, pack_with, &file);
	}
	lft_buf_free(&file);
}

static void index_after_read_failure(dd_test* t)
{
	lft_buf jpeg, wav;
	built_parts at;
	lft_failing_file failed;
	lft_file photo, audio;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_scan_parts* parts = NULL;
	const lf_media_scan_result* media = NULL;

	lft_buf_init(&jpeg, t->alloc);
	lft_buf_init(&wav, t->alloc);
	build_jpeg(t, &jpeg, &at, false);
	lft_wav(&wav, 44100, 2, 16, 44100 * 4);
	if (lft_buf_ok(t, &jpeg) && lft_buf_ok(t, &wav))
	{
		lft_scratch_init(&scratch, t);
		lft_failing_file_init(&failed, lft_buf_view(&jpeg), 24);
		if (DD_EXPECT_OK(t, lf_scan_pack(&failed.reader, NULL, &scratch, &pack, &parts, NULL)))
		{
			DD_EXPECT_STATUS(t, DD_IO, lf_error_record_status(&parts->error));
			DD_EXPECT(t, !lf_scan_has(&parts->record, LF_SCAN_SUCCESS));
			dd_block_free(&parts->block, t->alloc);
		}
		lft_file_init(&photo, lft_buf_view(&jpeg));
		if (DD_EXPECT_OK(t, lf_scan_pack(&photo.reader, NULL, &scratch, &pack, &parts, NULL)))
		{
			DD_EXPECT_STATUS(t, DD_OK, lf_error_record_status(&parts->error));
			DD_EXPECT(t, lf_scan_has(&parts->record, LF_SCAN_SUCCESS));
			DD_EXPECT_EQ_U64(t, at.tiff_len, lf_scan_parts_bytes(parts, LF_PART_EXIF).len);
			dd_block_free(&parts->block, t->alloc);
		}
		lft_file_init(&audio, lft_buf_view(&wav));
		if (DD_EXPECT_OK(t, lf_scan_media(&audio.reader, NULL, &scratch, &pack, &media, NULL)))
		{
			DD_EXPECT_STATUS(t, DD_OK, lf_error_record_status(&media->error));
			DD_EXPECT(t, media->success != 0 && media->format == LF_MEDIA_FORMAT_WAV);
			dd_block_free(&media->block, t->alloc);
		}
		dd_arena_free(&scratch);
	}
	lft_buf_free(&wav);
	lft_buf_free(&jpeg);
}

static const dd_test_case scan_pack_cases[] = {
	{"index_after_read_failure", index_after_read_failure},
	{"into_buffer", pack_into_buffer},
	{"too_small", pack_too_small},
	{"from_allocator", pack_from_allocator},
	{"refuse_each", pack_refuse_each},
};

const dd_test_suite lf_scan_pack_suite = {"scan_pack", scan_pack_cases,
                                          sizeof scan_pack_cases / sizeof scan_pack_cases[0]};
