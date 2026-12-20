// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The native document encoders, through what their own readers read back: packed, indexed and grey rows at odd
// widths, 555 and 565 bitfields, palettes with alpha and a transparent index, frames' offsets, delays and disposal,
// pages and resolution, and the metadata each format keeps - EXIF, GPS and interoperability directories, XMP, ICC,
// IPTC, comments and PNG text - with orientation reset after an upright edit; extents refused before allocation;
// JPEG's row encoder and its explicit coefficient transform; and metadata-only reads that decode no raster. A format's
// cases skip where this build does not encode and read it. libtiff's own error handlers are in
// document_encode_libtiff.c.

#include "legacy.h"
#include "lf_base.h"
#include "lf_encode_support.h"
#include "lf_file.h"
#include "lf_test_support.h"
#include "tiff_internal.h"

#include "libfiles/document.h"
#include "libfiles/encode.h"
#include "libfiles/exif.h"
#include "libfiles/scan.h"
#include "libfiles/xmp.h"

#include <stdint.h>
#include <string.h>

enum
{
	DOC_FRAMES = 4,
	DOC_METADATA = 12,
	DOC_PALETTE = 256,
	SMALL_BUDGET = 4096
};

/* What a keeper may hold: the default a display keeps. */
static const uint64_t keeper_budget = (uint64_t)256 * 1024 * 1024;

/* ---- Documents to encode
   ------------------------------------------------------------------------------------------ */

/* A document to encode, as a keeper holds one: its frames, metadata and palettes in arrays of its own, its rows in the
   test's arena. It must not move once made: the document points into it. */
typedef struct doc_model
{
	lf_decoded_document document;
	lf_decoded_frame frames[DOC_FRAMES];
	lf_decoded_metadata metadata[DOC_METADATA];
	uint32_t palettes[DOC_FRAMES][DOC_PALETTE];
} doc_model;

static void doc_init(doc_model* m)
{
	memset(m, 0, sizeof *m);
	m->document.frames.p = m->frames;
	m->document.metadata.p = m->metadata;
}

/* A new frame at the end of the document's, zeroed; the last again when there is no room. */
static lf_decoded_frame* doc_add_frame(doc_model* m)
{
	lf_decoded_frame* f;

	if (m->document.frames.len == DOC_FRAMES)
	{
		return &m->frames[DOC_FRAMES - 1];
	}
	f = &m->frames[m->document.frames.len];
	memset(f, 0, sizeof *f);
	m->document.frames.len += 1;
	return f;
}

static void doc_add_metadata(doc_model* m, lf_document_metadata kind, dd_view_u8 bytes)
{
	if (m->document.metadata.len < DOC_METADATA)
	{
		m->metadata[m->document.metadata.len].kind = kind;
		m->metadata[m->document.metadata.len].bytes = bytes;
		m->document.metadata.len += 1;
	}
}

/* Frame i's palette, held in the model. */
static void doc_set_palette(doc_model* m, size_t i, const uint32_t* palette, size_t n)
{
	const size_t count = n < DOC_PALETTE ? n : DOC_PALETTE;

	memcpy(m->palettes[i], palette, count * sizeof palette[0]);
	m->frames[i].palette.p = m->palettes[i];
	m->frames[i].palette.len = count;
}

static void doc_set_info(doc_model* m, uint32_t width, uint32_t height, lf_document_storage storage, uint32_t bits,
                         uint32_t ppm_x, uint32_t ppm_y)
{
	m->document.info.width = width;
	m->document.info.height = height;
	m->document.info.storage = (uint32_t)storage;
	m->document.info.bits_per_pixel = bits;
	m->document.info.frames = 1;
	m->document.info.has_resolution = 1;
	m->document.info.pixels_per_meter_x = ppm_x;
	m->document.info.pixels_per_meter_y = ppm_y;
}

/* One frame of indices in packed storage, each pixel (x + 2y) modulo the palette's length, at 3780 by 1890 pixels a
   metre. */
static void indexed_document(doc_model* m, lf_document_storage storage, uint32_t width, uint32_t height,
                             const uint32_t* palette, size_t n)
{
	lf_decoded_frame* f;
	dd_slice_u8 pixels;
	uint32_t x;
	uint32_t y;

	doc_init(m);
	doc_set_info(m, width, height, storage, lf_storage_bits(storage), 3780, 1890);
	f = doc_add_frame(m);
	f->width = width;
	f->height = height;
	f->storage = storage;
	f->stride = lf_document_row_bytes(width, storage);
	doc_set_palette(m, 0, palette, n);
	pixels = lft_dup(lft_zeros(f->stride * height));
	if (pixels.p == NULL)
	{
		return;
	}
	for (y = 0; y < height; ++y)
	{
		uint8_t* row = pixels.p + (size_t)y * f->stride;

		for (x = 0; x < width; ++x)
		{
			const uint32_t index = (x + 2 * y) % (uint32_t)n;

			if (storage == LF_DOCUMENT_STORAGE_INDEXED1)
			{
				row[x >> 3] = (uint8_t)(row[x >> 3] | (index & 1u) << (7u - (x & 7u)));
			}
			else if (storage == LF_DOCUMENT_STORAGE_INDEXED2)
			{
				row[x >> 2] = (uint8_t)(row[x >> 2] | (index & 3u) << (6u - 2u * (x & 3u)));
			}
			else if (storage == LF_DOCUMENT_STORAGE_INDEXED4)
			{
				row[x >> 1] = (uint8_t)(row[x >> 1] | (index & 15u) << ((x & 1u) != 0 ? 0u : 4u));
			}
			else
			{
				row[x] = (uint8_t)index;
			}
		}
	}
	f->pixels = lft_view(pixels);
}

/* One BGR24 frame, or BGRA32 with four channels, of a gradient, at 4000 by 3000 pixels a metre. */
static void rgb_document(doc_model* m, uint32_t width, uint32_t height, uint32_t channels)
{
	const lf_document_storage storage = channels == 4 ? LF_DOCUMENT_STORAGE_BGRA32 : LF_DOCUMENT_STORAGE_BGR24;
	lf_decoded_frame* f;
	dd_slice_u8 pixels;
	uint32_t x;
	uint32_t y;

	doc_init(m);
	doc_set_info(m, width, height, storage, channels * 8, 4000, 3000);
	f = doc_add_frame(m);
	f->width = width;
	f->height = height;
	f->storage = storage;
	f->stride = lf_document_row_bytes(width, storage);
	pixels = lft_dup(lft_zeros(f->stride * height));
	if (pixels.p == NULL)
	{
		return;
	}
	for (y = 0; y < height; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			uint8_t* pixel = pixels.p + (size_t)y * f->stride + (size_t)x * channels;

			pixel[0] = (uint8_t)(x * 17);
			pixel[1] = (uint8_t)(y * 29);
			pixel[2] = (uint8_t)(100 + x + y);
			if (channels == 4)
			{
				pixel[3] = (uint8_t)(32 + x * 7 + y);
			}
		}
	}
	f->pixels = lft_view(pixels);
}

/* A frame after the others, a copy of the first: its rows and palette shared with it. */
static lf_decoded_frame* doc_copy_frame(doc_model* m)
{
	const lf_decoded_frame first = m->frames[0];
	lf_decoded_frame* copy = doc_add_frame(m);

	*copy = first;
	return copy;
}

/* ---- Encoding, and reading back --------------------------------------------------------------------------------- */

/* What a document decode kept: its status, outcome and error, and the keeper, in the test's arena. It must not move
   once decoded into: the keeper's sink points at it. */
typedef struct kept_decode
{
	dd_status status;
	lf_document_outcome outcome;
	dd_error error;
	lf_document_keeper keeper;
} kept_decode;

static void decode_kept(dd_test* t, dd_view_u8 file, lf_image_format format, const lf_document_options* options,
                        uint64_t budget, kept_decode* out)
{
	memset(out, 0, sizeof *out);
	lf_document_keeper_init(&out->keeper, lft_arena(), budget, false);
	out->status = lf_decode_document(lft_reader(file), format, options, t->alloc, NULL, &out->keeper.sink,
	                                 &out->outcome, &out->error);
}

/* The document a decode kept, as a document to encode. */
static void document_of(dd_test* t, doc_model* m, const kept_decode* kept)
{
	const lf_decoded_document* d = &kept->keeper.document;
	size_t i;

	doc_init(m);
	m->document.info = kept->outcome.info;
	DD_EXPECT(t, d->frames.len <= DOC_FRAMES && d->metadata.len <= DOC_METADATA);
	for (i = 0; i < d->frames.len && i < DOC_FRAMES; ++i)
	{
		*doc_add_frame(m) = d->frames.p[i];
	}
	for (i = 0; i < d->metadata.len; ++i)
	{
		doc_add_metadata(m, d->metadata.p[i].kind, d->metadata.p[i].bytes);
	}
}

static void encode_doc(dd_test* t, const doc_model* m, lf_image_format format,
                       const lf_document_encode_options* options, lfe_encoded* out)
{
	dd_file_writer writer;

	lfe_encoded_init(out);
	writer = lfe_writer(out);
	lfe_encoded_end(out, lf_encode_document(&m->document, format, options, t->alloc, NULL, &writer, &out->notes.sink,
	                                        &out->error));
}

static void encode_image(dd_test* t, const dd_image_view* image, lf_image_format format, const lf_document_info* info,
                         const lf_embedded_metadata* metadata, const lf_document_encode_options* options,
                         lfe_encoded* out)
{
	dd_file_writer writer;

	lfe_encoded_init(out);
	writer = lfe_writer(out);
	lfe_encoded_end(out, lf_encode_document_image(image, format, info, metadata, options, t->alloc, NULL, &writer,
	                                              &out->notes.sink, &out->error));
}

/* The encode succeeded, with nothing to note; what it said, where it did not. */
static bool encoded_cleanly(dd_test* t, const lfe_encoded* e)
{
	if (e->status != DD_OK)
	{
		dd_test_note(t, e->error.text);
	}
	if (e->notes.count != 0)
	{
		dd_test_note(t, e->notes.all);
	}
	return DD_EXPECT_OK(t, e->status) && DD_EXPECT_EQ_U64(t, 0, e->notes.count);
}

static bool skip_unless_built(dd_test* t, lf_image_format format, const char* reason)
{
	if (!lf_can_encode_document(format) || !lf_can_decode_document(format))
	{
		dd_test_skip(t, reason);
		return true;
	}
	return false;
}

static bool has_block(const lf_decoded_document* d, lf_document_metadata kind, dd_view_u8 expected)
{
	size_t i;

	for (i = 0; i < d->metadata.len; ++i)
	{
		if (d->metadata.p[i].kind == kind && lft_same(d->metadata.p[i].bytes, expected))
		{
			return true;
		}
	}
	return false;
}

/* The first block of a kind the document holds; empty when none. */
static dd_view_u8 first_block(const lf_decoded_document* d, lf_document_metadata kind)
{
	size_t i;

	for (i = 0; i < d->metadata.len; ++i)
	{
		if (d->metadata.p[i].kind == kind)
		{
			return d->metadata.p[i].bytes;
		}
	}
	return dd_view_u8_make(NULL, 0);
}

/* The EXIF block of a set of fields, as lf_make_exif writes it, in the test's arena. */
static dd_view_u8 make_exif(dd_test* t, const lf_exif_fields* fields)
{
	size_t size = 0;
	dd_slice_u8 out;

	if (!DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_make_exif(fields, lft_scratch(), dd_slice_u8_make(NULL, 0), &size, NULL)))
	{
		return dd_view_u8_make(NULL, 0);
	}
	out = lft_dup(lft_zeros(size));
	if (out.p == NULL || !DD_EXPECT_OK(t, lf_make_exif(fields, lft_scratch(), out, &size, NULL)))
	{
		return dd_view_u8_make(NULL, 0);
	}
	return dd_view_u8_make(out.p, size);
}

static dd_view_u8 exif_with_orientation(dd_test* t, uint16_t orientation)
{
	lf_exif_fields fields;

	memset(&fields, 0, sizeof fields);
	fields.has_orientation = true;
	fields.orientation = orientation;
	return make_exif(t, &fields);
}

/* The EXIF a block reads as, packed in the test's arena; null, with the test failed, where it cannot be read. */
static const lf_exif_metadata* read_exif(dd_test* t, dd_view_u8 tiff)
{
	dd_pack pack = lft_pack();
	const lf_exif_metadata* out = NULL;

	return DD_EXPECT_OK(t, lf_read_exif(tiff, lft_scratch(), &pack, &out, NULL)) ? out : NULL;
}

/* An XMP packet saying the TIFF orientation. */
static dd_view_u8 xmp_with_orientation(dd_test* t, int32_t orientation)
{
	lf_xmp_meta* meta = lft_xmp(t);

	if (meta == NULL)
	{
		return dd_view_u8_make(NULL, 0);
	}
	(void)lf_xmp_set_property_int(meta, LF_XMP_NS_TIFF, (dd_string)DD_STR("Orientation"), orientation, 0);
	return dd_string_bytes(lft_serialized(meta, NULL));
}

/* Whether a packet says the TIFF orientation expected. */
static bool xmp_says_orientation(dd_test* t, dd_view_u8 packet, int32_t expected)
{
	lf_xmp_meta* meta = lft_xmp_parsed(t, dd_string_of_bytes(packet));
	int32_t orientation = 0;

	return meta != NULL &&
	       lf_xmp_get_property_int(meta, LF_XMP_NS_TIFF, (dd_string)DD_STR("Orientation"), &orientation, NULL) &&
	       orientation == expected;
}

/* A frame's rows as BGRA, stride pixels to a row. */
static bool copy_bgra(const lf_decoded_frame* frame, uint32_t* pixels, size_t len, size_t stride)
{
	const lf_pixel_rows rows = lf_decoded_frame_rows(frame);
	dd_slice_u32 out;

	out.p = pixels;
	out.len = len;
	return lf_copy_bgra(&rows, out, stride, false, NULL) == DD_OK;
}

/* ---- A TIFF stream opened for editing
   ----------------------------------------------------------------------------- */

typedef struct tiff_edit
{
	dd_view_u8 data;
	lf_file file;
	lf_tiff_editor editor;
	bool opened;
} tiff_edit;

static void tiff_edit_open(tiff_edit* e, dd_view_u8 stream)
{
	memset(e, 0, sizeof *e);
	e->data = stream;
	lf_file_init_memory(&e->file, stream);
	e->opened = lf_tiff_editor_open(&e->editor, &e->file, lft_arena());
}

/* The bytes of a range of the stream, as read. */
static dd_view_u8 tiff_edit_read(tiff_edit* e, uint64_t offset, uint64_t length)
{
	return lf_file_view(&e->file, offset, (size_t)length);
}

/* The value of a tag as stored: its bytes, empty where the directory has none. */
static dd_view_u8 tiff_edit_value(tiff_edit* e, lf_tiff_directory directory, uint16_t tag)
{
	lf_byte_range range;

	memset(&range, 0, sizeof range);
	if (!lf_tiff_editor_value_range(&e->editor, directory, tag, &range))
	{
		return dd_view_u8_make(NULL, 0);
	}
	return tiff_edit_read(e, range.offset, range.size);
}

/* The stream with the edits made. */
static dd_view_u8 tiff_edit_applied(tiff_edit* e)
{
	const lf_replacement_list changes = lf_tiff_editor_changes(&e->editor, e->data.len, lft_arena());

	return lf_apply_changes(e->data, changes, lft_arena());
}

static void tiff_set_ascii(tiff_edit* e, lf_tiff_directory directory, uint16_t tag, const char* text)
{
	lf_tiff_editor_set_ascii(&e->editor, directory, tag, dd_string_cstr(text));
}

static uint32_t tiff_edit_u32(const tiff_edit* e, dd_view_u8 value)
{
	return value.len < 4 ? 0 : e->editor.little_endian ? lf_load_le32(value.p) : lf_load_be32(value.p);
}

/* ---- BMP
   ---------------------------------------------------------------------------------------------------------- */

static void native_bmp_encoder_keeps_packed_indexed_rows_at_odd_widths(dd_test* t)
{
	static const uint32_t palette[16] = {0xff000000u, 0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffff00u, 0xffff00ffu,
	                                     0xff00ffffu, 0xffffffffu, 0xff202020u, 0xff404040u, 0xff606060u, 0xff808080u,
	                                     0xffa0a0a0u, 0xffc0c0c0u, 0xffe0e0e0u, 0xffffffffu};
	doc_model source;
	lfe_encoded encoded;
	kept_decode kept;

	lft_begin(t);
	indexed_document(&source, LF_DOCUMENT_STORAGE_INDEXED4, 5, 3, palette, 16);
	encode_doc(t, &source, LF_IMAGE_FORMAT_BMP, NULL, &encoded);
	DD_EXPECT_OK(t, encoded.status);
	decode_kept(t, encoded.data, LF_IMAGE_FORMAT_BMP, NULL, keeper_budget, &kept);
	DD_EXPECT_OK(t, kept.status);
	if (DD_EXPECT_EQ_U64(t, 1, kept.keeper.document.frames.len))
	{
		DD_EXPECT_EQ_U64(t, LF_DOCUMENT_STORAGE_INDEXED4, (uint64_t)kept.keeper.document.frames.p[0].storage);
		DD_EXPECT_BYTES(t, source.frames[0].pixels, kept.keeper.document.frames.p[0].pixels);
	}
	lft_end(t);
}

static void native_document_encoders_reject_overflowing_row_extents_before_allocation(dd_test* t)
{
	static const uint8_t one[1] = {0};
	doc_model document;
	lf_decoded_frame* frame;
	dd_image_view rows;
	lfe_encoded encoded;

	lft_begin(t);
	doc_init(&document);
	document.document.info.width = 1;
	document.document.info.height = 4;
	document.document.info.frames = 1;
	frame = doc_add_frame(&document);
	frame->width = 1;
	frame->height = 4;
	frame->storage = LF_DOCUMENT_STORAGE_BGR24;
	frame->stride = SIZE_MAX / 2;
	encode_doc(t, &document, LF_IMAGE_FORMAT_BMP, NULL, &encoded);
	DD_EXPECT(t, encoded.status != DD_OK);

	/* A view whose rows reach past what memory can address is refused before a pixel is read. */
	memset(&rows, 0, sizeof rows);
	rows.pixels = one;
	rows.width = INT32_MAX;
	rows.height = 2;
	rows.stride = PTRDIFF_MAX;
	rows.format = DD_PIXEL_BGRX8;
	encode_image(t, &rows, LF_IMAGE_FORMAT_BMP, NULL, NULL, NULL, &encoded);
	DD_EXPECT(t, encoded.status != DD_OK);
	lft_end(t);
}

static void native_bmp_encoder_keeps_legacy_555_and_565_bitfield_headers(dd_test* t)
{
	static const lf_document_storage storages[2] = {LF_DOCUMENT_STORAGE_BGR555, LF_DOCUMENT_STORAGE_BGR565};
	size_t k;

	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		const lf_document_storage storage = storages[k];
		doc_model source;
		lf_decoded_frame* frame;
		dd_slice_u8 pixels;
		lfe_encoded encoded;
		kept_decode kept;
		uint32_t x;
		uint32_t y;

		doc_init(&source);
		doc_set_info(&source, 5, 3, storage, lf_storage_bits(storage), 4000, 3000);
		frame = doc_add_frame(&source);
		frame->width = 5;
		frame->height = 3;
		frame->storage = storage;
		frame->stride = lf_document_row_bytes(5, storage);
		pixels = lft_dup(lft_zeros(frame->stride * 3));
		if (!DD_EXPECT(t, pixels.p != NULL))
		{
			continue;
		}
		for (y = 0; y < 3; ++y)
		{
			for (x = 0; x < 5; ++x)
			{
				const uint32_t value = storage == LF_DOCUMENT_STORAGE_BGR565
				                           ? ((x + 1) & 31u) | ((y + 2) & 63u) << 5 | ((x + y + 3) & 31u) << 11
				                           : ((x + 1) & 31u) | ((y + 2) & 31u) << 5 | ((x + y + 3) & 31u) << 10;
				uint8_t* at = pixels.p + (size_t)y * frame->stride + (size_t)x * 2;

				at[0] = (uint8_t)value;
				at[1] = (uint8_t)(value >> 8);
			}
		}
		frame->pixels = lft_view(pixels);

		encode_doc(t, &source, LF_IMAGE_FORMAT_BMP, NULL, &encoded);
		if (!DD_EXPECT_OK(t, encoded.status) || !DD_EXPECT(t, encoded.data.len > 34))
		{
			continue;
		}
		/* BI_BITFIELDS, and the pixels after the three masks. */
		DD_EXPECT_EQ_U64(t, 3, lf_load_le32(encoded.data.p + 30));
		DD_EXPECT_EQ_U64(t, 66, lf_load_le16(encoded.data.p + 10));
		decode_kept(t, encoded.data, LF_IMAGE_FORMAT_BMP, NULL, keeper_budget, &kept);
		DD_EXPECT_OK(t, kept.status);
		DD_EXPECT(t, kept.keeper.document.frames.len != 0 && kept.keeper.document.frames.p[0].storage == storage);
	}
	lft_end(t);
}

/* ---- PNG
   ---------------------------------------------------------------------------------------------------------- */

static void native_png_encoder_keeps_indexed_palette_alpha_and_metadata(dd_test* t)
{
	static const uint32_t palette[16] = {0x00000000u, 0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffffffu, 0xff101010u,
	                                     0xff202020u, 0xff303030u, 0xff404040u, 0xff505050u, 0xff606060u, 0xff707070u,
	                                     0xff808080u, 0xff909090u, 0xffa0a0a0u, 0xffb0b0b0u};
	doc_model source;
	lfe_encoded encoded;
	kept_decode kept;

	if (skip_unless_built(t, LF_IMAGE_FORMAT_PNG, "PNG documents are not built"))
	{
		return;
	}
	lft_begin(t);
	indexed_document(&source, LF_DOCUMENT_STORAGE_INDEXED4, 5, 3, palette, 16);
	source.frames[0].has_transparent = true;
	source.frames[0].transparent = 0;
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_COMMENT, lft_str("cmt"));
	encode_doc(t, &source, LF_IMAGE_FORMAT_PNG, NULL, &encoded);
	if (encoded_cleanly(t, &encoded))
	{
		decode_kept(t, encoded.data, LF_IMAGE_FORMAT_PNG, NULL, keeper_budget, &kept);
		if (DD_EXPECT_OK(t, kept.status))
		{
			DD_EXPECT_EQ_U64(t, 3780, kept.outcome.info.pixels_per_meter_x);
			DD_EXPECT_EQ_U64(t, 1890, kept.outcome.info.pixels_per_meter_y);
			if (DD_EXPECT_EQ_U64(t, 1, kept.keeper.document.frames.len))
			{
				const lf_decoded_frame* frame = &kept.keeper.document.frames.p[0];

				DD_EXPECT(t, frame->palette.len != 0 && frame->palette.p[0] >> 24 == 0);
				DD_EXPECT(t, frame->has_transparent && frame->transparent == 0);
			}
		}
		else
		{
			dd_test_note(t, kept.error.text);
		}
	}
	lft_end(t);
}

static void native_png_metadata_retains_short_text_xmp_exif_profile_and_arbitrary_keywords_together(dd_test* t)
{
	static const char title_text[] = "tEXtTitle\0an arbitrary title";
	static const char international_text[] = "iTXtDescription\0\0\0en\0Description\0UTF-8 \xc3\xa9";
	lf_document_encode_options options = lf_document_encode_options_default();
	lf_document_options metadata_only = lf_document_options_default();
	dd_view_u8 title;
	dd_view_u8 international;
	dd_view_u8 profile;
	doc_model source;
	doc_model large;
	lfe_encoded encoded;
	kept_decode kept;
	int pass;

	if (skip_unless_built(t, LF_IMAGE_FORMAT_PNG, "PNG documents are not built"))
	{
		return;
	}
	lft_begin(t);
	title = lft_lit(title_text, sizeof title_text - 1);
	international = lft_lit(international_text, sizeof international_text - 1);
	profile = lft_icc_rgb_with_copyright();
	rgb_document(&source, 9, 5, 3);
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_EXIF, exif_with_orientation(t, 6));
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_XMP, xmp_with_orientation(t, 6));
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_COMMENT, lft_str("c"));
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_AUTHOR, lft_str("a"));
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_ICC, profile);
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_PNG_TEXT, title);
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_PNG_TEXT, international);
	options.reset_orientation_metadata = true;

	/* Encoded, read back, and encoded again from what was read: each block kept whole, orientation upright. */
	for (pass = 0; pass < 2; ++pass)
	{
		const lf_scan_parts* scanned;
		const lf_decoded_document* d;

		encode_doc(t, &source, LF_IMAGE_FORMAT_PNG, &options, &encoded);
		if (!encoded_cleanly(t, &encoded))
		{
			break;
		}
		scanned = lft_scan_pack(t, encoded.data, NULL);
		if (scanned != NULL)
		{
			DD_EXPECT(t, (scanned->record.flags & LF_SCAN_SUCCESS) != 0);
			DD_EXPECT(t, (scanned->record.flags & LF_SCAN_HAS_ORIENTATION) != 0 && scanned->record.orientation == 1);
			DD_EXPECT_BYTES(t, profile, lf_scan_parts_bytes(scanned, LF_PART_ICC));
		}
		decode_kept(t, encoded.data, LF_IMAGE_FORMAT_PNG, NULL, keeper_budget, &kept);
		DD_EXPECT_OK(t, kept.status);
		DD_EXPECT_EQ_U64(t, 0, kept.outcome.warnings);
		d = &kept.keeper.document;
		DD_EXPECT(t, has_block(d, LF_DOCUMENT_METADATA_COMMENT, lft_str("c")));
		DD_EXPECT(t, has_block(d, LF_DOCUMENT_METADATA_AUTHOR, lft_str("a")));
		DD_EXPECT(t, has_block(d, LF_DOCUMENT_METADATA_ICC, profile));
		DD_EXPECT(t, has_block(d, LF_DOCUMENT_METADATA_PNG_TEXT, title));
		DD_EXPECT(t, has_block(d, LF_DOCUMENT_METADATA_PNG_TEXT, international));
		DD_EXPECT(t, xmp_says_orientation(t, first_block(d, LF_DOCUMENT_METADATA_XMP), 1));
		document_of(t, &source, &kept);
	}

	/* A large picture's metadata is read without its pixels within a small budget; its pixels are not. */
	rgb_document(&large, 2048, 1024, 3);
	memcpy(large.metadata, source.metadata, sizeof large.metadata);
	large.document.metadata.len = source.document.metadata.len;
	encode_doc(t, &large, LF_IMAGE_FORMAT_PNG, NULL, &encoded);
	if (DD_EXPECT_OK(t, encoded.status))
	{
		const dd_view_u8 large_bytes = encoded.data;

		metadata_only.pixels = false;
		metadata_only.maximum_working_bytes = SMALL_BUDGET;
		decode_kept(t, large_bytes, LF_IMAGE_FORMAT_PNG, &metadata_only, SMALL_BUDGET, &kept);
		DD_EXPECT_OK(t, kept.status);
		DD_EXPECT_EQ_U64(t, 2048, kept.outcome.info.width);
		DD_EXPECT_EQ_U64(t, 1024, kept.outcome.info.height);
		DD_EXPECT_EQ_U64(t, 1, kept.outcome.info.frames);
		DD_EXPECT_EQ_U64(t, large.document.info.pixels_per_meter_x, kept.outcome.info.pixels_per_meter_x);
		DD_EXPECT_EQ_U64(t, 0, kept.keeper.document.frames.len);
		DD_EXPECT_EQ_U64(t, source.document.metadata.len, kept.keeper.document.metadata.len);

		metadata_only.pixels = true;
		decode_kept(t, large_bytes, LF_IMAGE_FORMAT_PNG, &metadata_only, SMALL_BUDGET, &kept);
		DD_EXPECT_STATUS(t, DD_LIMIT, kept.status);
	}

	/* PNG text that is not a chunk's name and payload is refused, and says why. */
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_PNG_TEXT, lft_str("bad"));
	encode_doc(t, &source, LF_IMAGE_FORMAT_PNG, NULL, &encoded);
	DD_EXPECT(t, encoded.status != DD_OK);
	DD_EXPECT(t, encoded.error.text[0] != '\0');
	lft_end(t);
}

/* ---- GIF
   ---------------------------------------------------------------------------------------------------------- */

static void native_gif_encoder_keeps_indexed_frames_offsets_delay_disposal_and_transparency(dd_test* t)
{
	static const uint32_t palette[4] = {0x00000000u, 0xffff0000u, 0xff00ff00u, 0xff0000ffu};
	doc_model source;
	lf_decoded_frame* second;
	lfe_encoded encoded;
	kept_decode kept;

	if (skip_unless_built(t, LF_IMAGE_FORMAT_GIF, "GIF documents are not built"))
	{
		return;
	}
	lft_begin(t);
	indexed_document(&source, LF_DOCUMENT_STORAGE_INDEXED2, 6, 4, palette, 4);
	source.frames[0].has_transparent = true;
	source.frames[0].transparent = 0;
	source.frames[0].has_delay_ms = true;
	source.frames[0].delay_ms = 120;
	source.frames[0].has_disposal = true;
	source.frames[0].disposal = 2;
	second = doc_copy_frame(&source);
	second->left = 1;
	second->top = 1;
	second->width = 3;
	second->height = 3;
	second->delay_ms = 240;
	second->disposal = 3;
	source.document.info.frames = 2;
	encode_doc(t, &source, LF_IMAGE_FORMAT_GIF, NULL, &encoded);
	if (encoded_cleanly(t, &encoded))
	{
		decode_kept(t, encoded.data, LF_IMAGE_FORMAT_GIF, NULL, keeper_budget, &kept);
		DD_EXPECT_OK(t, kept.status);
		if (DD_EXPECT_EQ_U64(t, 2, kept.keeper.document.frames.len))
		{
			const lf_decoded_frame* frames = kept.keeper.document.frames.p;

			DD_EXPECT_EQ_I64(t, 0, frames[0].left);
			DD_EXPECT_EQ_I64(t, 1, frames[1].left);
			DD_EXPECT(t, frames[0].has_delay_ms && frames[0].delay_ms == 120);
			DD_EXPECT(t, frames[1].has_delay_ms && frames[1].delay_ms == 240);
			DD_EXPECT(t, frames[1].has_disposal && frames[1].disposal == 3);
			DD_EXPECT(t, frames[0].has_transparent && frames[0].transparent == 0);
		}
	}
	lft_end(t);
}

/* ---- TIFF
   --------------------------------------------------------------------------------------------------------- */

static void native_tiff_encoder_keeps_rgb_pages_and_resolution(dd_test* t)
{
	static const char photoshop_text[] = "Photoshop 3.0\0"
										 "8BIM\x04\x04\0\0\0\0\0\x03"
										 "abc";
	lf_document_encode_options legacy = lf_document_encode_options_default();
	doc_model source;
	lf_decoded_frame* second;
	dd_slice_u8 changed;
	lfe_encoded encoded;
	kept_decode kept;
	bool found_iptc = false;
	bool found_exif = false;
	size_t i;

	if (skip_unless_built(t, LF_IMAGE_FORMAT_TIFF, "TIFF documents are not built"))
	{
		return;
	}
	lft_begin(t);
	rgb_document(&source, 5, 3, 3);
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_PHOTOSHOP, lft_lit(photoshop_text, sizeof photoshop_text));
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_EXIF, exif_with_orientation(t, 6));
	second = doc_copy_frame(&source);
	changed = lft_dup(second->pixels);
	if (changed.p != NULL)
	{
		changed.p[0] = (uint8_t)(changed.p[0] ^ 0x33u);
	}
	second->pixels = lft_view(changed);
	source.document.info.frames = 2;
	encode_doc(t, &source, LF_IMAGE_FORMAT_TIFF, NULL, &encoded);
	if (!encoded_cleanly(t, &encoded))
	{
		lft_end(t);
		return;
	}
	decode_kept(t, encoded.data, LF_IMAGE_FORMAT_TIFF, NULL, keeper_budget, &kept);
	DD_EXPECT_OK(t, kept.status);
	DD_EXPECT_EQ_U64(t, 2, kept.keeper.document.frames.len);
	DD_EXPECT(t, kept.outcome.info.has_resolution != 0);
	DD_EXPECT_EQ_U64(t, 4000, kept.outcome.info.pixels_per_meter_x);
	DD_EXPECT_EQ_U64(t, 3000, kept.outcome.info.pixels_per_meter_y);
	if (kept.keeper.document.frames.len != 0)
	{
		DD_EXPECT_BYTES(t, source.frames[0].pixels, kept.keeper.document.frames.p[0].pixels);
	}
	for (i = 0; i < kept.keeper.document.metadata.len; ++i)
	{
		const lf_decoded_metadata* block = &kept.keeper.document.metadata.p[i];

		if (block->kind == LF_DOCUMENT_METADATA_IPTC && lft_same(block->bytes, lft_str("abc")))
		{
			found_iptc = true;
		}
		if (block->kind == LF_DOCUMENT_METADATA_EXIF)
		{
			const lf_exif_metadata* info = read_exif(t, block->bytes);
			found_exif = found_exif || (info != NULL && info->data.has_orientation != 0 && info->data.orientation == 1);
		}
	}
	DD_EXPECT(t, found_iptc);
	DD_EXPECT(t, found_exif);

	/* Legacy conventions: no NewSubfileType, and a page number of two shorts. */
	legacy.legacy_compatibility = true;
	encode_doc(t, &source, LF_IMAGE_FORMAT_TIFF, &legacy, &encoded);
	if (DD_EXPECT_OK(t, encoded.status))
	{
		tiff_edit fields;
		dd_view_u8 page;

		tiff_edit_open(&fields, encoded.data);
		DD_EXPECT(t, fields.opened);
		DD_EXPECT(t, !lf_tiff_editor_has(&fields.editor, LF_TIFF_DIRECTORY_IFD0, 255));
		page = tiff_edit_value(&fields, LF_TIFF_DIRECTORY_IFD0, 297);
		if (DD_EXPECT_EQ_U64(t, 4, page.len))
		{
			DD_EXPECT_EQ_U64(t, 2, lf_load_le16(page.p));
		}
	}
	lft_end(t);
}

static void native_tiff_scan_reads_the_icc_profile_its_writer_keeps(dd_test* t)
{
	doc_model source;
	dd_slice_u8 profile;
	lfe_encoded encoded;
	const lf_scan_parts* scanned;
	size_t i;

	if (skip_unless_built(t, LF_IMAGE_FORMAT_TIFF, "TIFF documents are not built"))
	{
		return;
	}
	lft_begin(t);
	rgb_document(&source, 5, 3, 3);
	profile = lft_dup(lft_zeros(300));
	for (i = 0; i < profile.len; ++i)
	{
		profile.p[i] = (uint8_t)(i * 7u + 1u);
	}
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_ICC, lft_view(profile));
	encode_doc(t, &source, LF_IMAGE_FORMAT_TIFF, NULL, &encoded);
	if (DD_EXPECT_OK(t, encoded.status))
	{
		scanned = lft_scan_pack(t, encoded.data, NULL);
		if (scanned != NULL)
		{
			DD_EXPECT(t, (scanned->record.flags & LF_SCAN_SUCCESS) != 0);
			DD_EXPECT_BYTES(t, lft_view(profile), lf_scan_parts_bytes(scanned, LF_PART_ICC));
		}
	}
	lft_end(t);
}

static void native_tiff_metadata_does_not_invent_identity_only_exif(dd_test* t)
{
	doc_model source;
	lfe_encoded encoded;
	int variant;

	if (skip_unless_built(t, LF_IMAGE_FORMAT_TIFF, "TIFF documents are not built"))
	{
		return;
	}
	lft_begin(t);
	rgb_document(&source, 5, 3, 3);
	encode_doc(t, &source, LF_IMAGE_FORMAT_TIFF, NULL, &encoded);
	if (!DD_EXPECT_OK(t, encoded.status))
	{
		lft_end(t);
		return;
	}

	/* As written; with an orientation; with a camera's make: only the last two have EXIF to tell. */
	for (variant = 0; variant < 3; ++variant)
	{
		lf_document_options options = lf_document_options_default();
		tiff_edit original;
		kept_decode kept;
		dd_view_u8 exif;

		tiff_edit_open(&original, encoded.data);
		DD_EXPECT(t, original.opened);
		if (variant == 1)
		{
			lf_tiff_editor_set_short(&original.editor, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_ORIENTATION, 6);
		}
		if (variant == 2)
		{
			tiff_set_ascii(&original, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_MAKE, "recorded camera");
		}
		options.pixels = false;
		decode_kept(t, tiff_edit_applied(&original), LF_IMAGE_FORMAT_TIFF, &options, keeper_budget, &kept);
		DD_EXPECT_OK(t, kept.status);
		exif = first_block(&kept.keeper.document, LF_DOCUMENT_METADATA_EXIF);
		DD_EXPECT(t, (exif.len != 0) == (variant != 0));
		if (exif.len != 0)
		{
			const lf_exif_metadata* info = read_exif(t, exif);

			if (info != NULL)
			{
				DD_EXPECT(t, info->data.has_orientation != 0);
				DD_EXPECT_EQ_U64(t, variant == 1 ? 6u : 1u, info->data.orientation);
				if (variant == 2)
				{
					DD_EXPECT_STR(t, "recorded camera", lft_block_text(&info->block, info->data.camera_make));
				}
			}
		}
	}
	lft_end(t);
}

static void native_tiff_unassociated_alpha_and_legacy_opaque_storage_are_explicit_reader_policies(dd_test* t)
{
	lf_document_options options = lf_document_options_default();
	doc_model source;
	lfe_encoded encoded;
	kept_decode alpha;
	kept_decode opaque;

	if (skip_unless_built(t, LF_IMAGE_FORMAT_TIFF, "TIFF documents are not built"))
	{
		return;
	}
	lft_begin(t);
	rgb_document(&source, 5, 3, 4);
	encode_doc(t, &source, LF_IMAGE_FORMAT_TIFF, NULL, &encoded);
	DD_EXPECT_OK(t, encoded.status);
	decode_kept(t, encoded.data, LF_IMAGE_FORMAT_TIFF, NULL, keeper_budget, &alpha);
	DD_EXPECT_OK(t, alpha.status);
	DD_EXPECT(t, alpha.keeper.document.frames.len == 1 &&
	                 alpha.keeper.document.frames.p[0].storage == LF_DOCUMENT_STORAGE_BGRA32);
	options.legacy_tiff_storage = true;
	decode_kept(t, encoded.data, LF_IMAGE_FORMAT_TIFF, &options, keeper_budget, &opaque);
	DD_EXPECT_OK(t, opaque.status);
	DD_EXPECT(t, opaque.keeper.document.frames.len == 1 &&
	                 opaque.keeper.document.frames.p[0].storage == LF_DOCUMENT_STORAGE_BGRX32);
	if (alpha.keeper.document.frames.len == 1 && opaque.keeper.document.frames.len == 1)
	{
		uint32_t pixels[15];
		size_t i;
		bool all_opaque = true;

		DD_EXPECT_BYTES(t, alpha.keeper.document.frames.p[0].pixels, opaque.keeper.document.frames.p[0].pixels);
		DD_EXPECT(t, copy_bgra(&opaque.keeper.document.frames.p[0], pixels, 15, 5));
		for (i = 0; i < 15; ++i)
		{
			all_opaque = all_opaque && pixels[i] >> 24 == 255;
		}
		DD_EXPECT(t, all_opaque);
	}
	lft_end(t);
}

/* A TIFF stream holding a camera's EXIF, its GPS position and an interoperability index, of either byte order. */
static dd_view_u8 camera_exif(bool big_endian, dd_view_u8 note)
{
	static const lf_rational latitude[3] = {{37, 1}, {30, 1}, {0, 1}};
	static const lf_rational longitude[3] = {{122, 1}, {15, 1}, {0, 1}};
	tiff_edit metadata;

	tiff_edit_open(&metadata, big_endian ? lft_u8s(26, 'M', 'M', 0, 42, 0, 0, 0, 8, 0, 1, 1, 18, 0, 3, 0, 0, 0, 1, 0, 6,
	                                               0, 0, 0, 0, 0, 0)
	                                     : lf_tiff_editor_empty_stream(lft_arena()));
	if (!metadata.opened)
	{
		return dd_view_u8_make(NULL, 0);
	}
	lf_tiff_editor_set_short(&metadata.editor, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_ORIENTATION, 6);
	tiff_set_ascii(&metadata, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_MAKE, "TestCam");
	tiff_set_ascii(&metadata, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_MODEL, "QA-9000");
	tiff_set_ascii(&metadata, LF_TIFF_DIRECTORY_EXIF, LF_TIFF_TAG_DATE_TIME_ORIGINAL, "2025:07:14 10:20:30");
	lf_tiff_editor_set_short(&metadata.editor, LF_TIFF_DIRECTORY_EXIF, LF_TIFF_TAG_PIXEL_X_DIMENSION, 7);
	lf_tiff_editor_set_short(&metadata.editor, LF_TIFF_DIRECTORY_EXIF, LF_TIFF_TAG_PIXEL_Y_DIMENSION, 11);
	lf_tiff_editor_set(&metadata.editor, LF_TIFF_DIRECTORY_EXIF, LF_TIFF_TAG_MAKER_NOTE, LF_TIFF_TYPE_UNDEFINED,
	                   (uint32_t)note.len, note);
	tiff_set_ascii(&metadata, LF_TIFF_DIRECTORY_GPS, LF_TIFF_TAG_GPS_LATITUDE_REF, "N");
	lf_tiff_editor_set_rationals(&metadata.editor, LF_TIFF_DIRECTORY_GPS, LF_TIFF_TAG_GPS_LATITUDE, latitude, 3);
	tiff_set_ascii(&metadata, LF_TIFF_DIRECTORY_GPS, LF_TIFF_TAG_GPS_LONGITUDE_REF, "W");
	lf_tiff_editor_set_rationals(&metadata.editor, LF_TIFF_DIRECTORY_GPS, LF_TIFF_TAG_GPS_LONGITUDE, longitude, 3);
	tiff_set_ascii(&metadata, LF_TIFF_DIRECTORY_INTEROPERABILITY, 1, "R98");
	return tiff_edit_applied(&metadata);
}

/* Whether an EXIF block is the camera's: its make, and unless make_only its date, upright. */
static bool is_camera_exif(dd_test* t, dd_view_u8 block, bool make_only)
{
	const lf_exif_metadata* info = read_exif(t, block);
	dd_string make;
	dd_string original;

	if (info == NULL)
	{
		return false;
	}
	make = lft_block_text(&info->block, info->data.camera_make);
	original = lft_block_text(&info->block, info->data.original.text);
	if (!dd_string_eq(make, dd_string_cstr("TestCam")))
	{
		return false;
	}
	return make_only || (dd_string_eq(original, dd_string_cstr("2025:07:14 10:20:30")) &&
	                     info->data.has_orientation != 0 && info->data.orientation == 1);
}

/* Whether a document holds the camera's EXIF block. */
static bool holds_camera_exif(dd_test* t, const lf_decoded_document* d, bool make_only)
{
	size_t i;

	for (i = 0; i < d->metadata.len; ++i)
	{
		if (d->metadata.p[i].kind == LF_DOCUMENT_METADATA_EXIF && is_camera_exif(t, d->metadata.p[i].bytes, make_only))
		{
			return true;
		}
	}
	return false;
}

static void native_tiff_metadata_uses_standard_exif_gps_and_interoperability_directories_in_either_byte_order(
	dd_test* t)
{
	static const uint8_t note_bytes[9] = {'o', 'p', 'a', 'q', 'u', 'e', 0, 1, 255};
	int k;

	if (skip_unless_built(t, LF_IMAGE_FORMAT_TIFF, "TIFF documents are not built"))
	{
		return;
	}
	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		const dd_view_u8 note = lft_bytes(note_bytes, sizeof note_bytes);
		lf_document_encode_options options = lf_document_encode_options_default();
		lf_document_options metadata_only = lf_document_options_default();
		const lf_scan_parts* scanned;
		doc_model source;
		lfe_encoded encoded;
		tiff_edit written;
		kept_decode kept;

		rgb_document(&source, 9, 5, 3);
		doc_add_metadata(&source, LF_DOCUMENT_METADATA_EXIF, camera_exif(k == 1, note));
		options.reset_orientation_metadata = true;
		encode_doc(t, &source, LF_IMAGE_FORMAT_TIFF, &options, &encoded);
		if (!encoded_cleanly(t, &encoded))
		{
			continue;
		}

		/* The scan reads the file's own directories as EXIF: upright now, the camera, the date and the place. */
		scanned = lft_scan_pack(t, encoded.data, NULL);
		if (scanned != NULL)
		{
			const lf_exif_data* m = &scanned->tiff_metadata;

			DD_EXPECT(t, (scanned->record.flags & LF_SCAN_SUCCESS) != 0);
			DD_EXPECT_EQ_U64(t, 9, scanned->record.width);
			DD_EXPECT_EQ_U64(t, 5, scanned->record.height);
			DD_EXPECT(t, (scanned->record.flags & LF_SCAN_HAS_ORIENTATION) != 0 && scanned->record.orientation == 1);
			if (DD_EXPECT(t, (scanned->record.flags & LF_SCAN_TIFF_METADATA) != 0))
			{
				DD_EXPECT_STR(t, "TestCam", lft_block_text(&scanned->block, m->camera_make));
				DD_EXPECT_STR(t, "2025:07:14 10:20:30", lft_block_text(&scanned->block, m->original.text));
				DD_EXPECT(t, m->has_latitude != 0 && m->latitude == 37.5);
				DD_EXPECT(t, m->has_longitude != 0 && m->longitude == -122.25);
			}
		}

		/* The directories are the standard ones: the maker note byte for byte, the new dimensions, the index. */
		tiff_edit_open(&written, encoded.data);
		DD_EXPECT(t, written.opened);
		DD_EXPECT(t, !lf_tiff_editor_has(&written.editor, LF_TIFF_DIRECTORY_IFD0, 65000));
		DD_EXPECT_BYTES(t, note, tiff_edit_value(&written, LF_TIFF_DIRECTORY_EXIF, LF_TIFF_TAG_MAKER_NOTE));
		DD_EXPECT_EQ_U64(t, 9,
		                 tiff_edit_u32(&written, tiff_edit_value(&written, LF_TIFF_DIRECTORY_EXIF,
		                                                         LF_TIFF_TAG_PIXEL_X_DIMENSION)));
		DD_EXPECT_EQ_U64(t, 5,
		                 tiff_edit_u32(&written, tiff_edit_value(&written, LF_TIFF_DIRECTORY_EXIF,
		                                                         LF_TIFF_TAG_PIXEL_Y_DIMENSION)));
		DD_EXPECT_BYTES(t, lft_lit("R98\0", 4), tiff_edit_value(&written, LF_TIFF_DIRECTORY_INTEROPERABILITY, 1));

		/* Read back, the pixels and the EXIF are the source's, upright. */
		decode_kept(t, encoded.data, LF_IMAGE_FORMAT_TIFF, NULL, keeper_budget, &kept);
		DD_EXPECT_OK(t, kept.status);
		DD_EXPECT(t, kept.keeper.document.frames.len != 0 &&
		                 lft_same(kept.keeper.document.frames.p[0].pixels, source.frames[0].pixels));
		DD_EXPECT(t, holds_camera_exif(t, &kept.keeper.document, false));

		/* And without the pixels, within a small budget. */
		metadata_only.pixels = false;
		metadata_only.maximum_working_bytes = SMALL_BUDGET;
		decode_kept(t, encoded.data, LF_IMAGE_FORMAT_TIFF, &metadata_only, SMALL_BUDGET, &kept);
		if (!DD_EXPECT_OK(t, kept.status))
		{
			dd_test_note(t, kept.error.text);
		}
		DD_EXPECT_EQ_U64(t, 0, kept.outcome.warnings);
		DD_EXPECT_EQ_U64(t, 0, kept.keeper.document.frames.len);
		DD_EXPECT(t, holds_camera_exif(t, &kept.keeper.document, true));
	}
	lft_end(t);
}

static void native_tiff_encoder_keeps_every_packed_grey_and_alpha_storages_displayed_pixels(dd_test* t)
{
	static const uint32_t palette[16] = {0xff102030u, 0xff405060u, 0xff708090u, 0xffa0b0c0u, 0xffd0e0f0u, 0xff203040u,
	                                     0xff506070u, 0xff8090a0u, 0xffb0c0d0u, 0xffe0f000u, 0xff304050u, 0xff607080u,
	                                     0xff90a0b0u, 0xffc0d0e0u, 0xfff01020u, 0xff506070u};
	static const lf_document_storage storages[6] = {LF_DOCUMENT_STORAGE_INDEXED1,       LF_DOCUMENT_STORAGE_INDEXED2,
	                                                LF_DOCUMENT_STORAGE_INDEXED4,       LF_DOCUMENT_STORAGE_INDEXED8,
	                                                LF_DOCUMENT_STORAGE_INDEXED8_ALPHA, LF_DOCUMENT_STORAGE_GRAY8};
	size_t k;

	if (skip_unless_built(t, LF_IMAGE_FORMAT_TIFF, "TIFF documents are not built"))
	{
		return;
	}
	lft_begin(t);
	for (k = 0; k < 6; ++k)
	{
		const lf_document_storage storage = storages[k];
		const bool eight = storage == LF_DOCUMENT_STORAGE_INDEXED8 || storage == LF_DOCUMENT_STORAGE_INDEXED8_ALPHA ||
		                   storage == LF_DOCUMENT_STORAGE_GRAY8;
		uint32_t colours[DOC_PALETTE];
		uint32_t expected[45];
		uint32_t actual[45];
		doc_model source;
		lfe_encoded encoded;
		kept_decode kept;
		size_t i;

		/* The eight-bit storages index a full palette: the sixteen colours, then the first again. Grey's levels are the
		   indices themselves, which the reader of its strips (ImageWalker #177) reads back. */
		for (i = 0; i < DOC_PALETTE; ++i)
		{
			colours[i] = i < 16 ? palette[i] : palette[0];
		}
		indexed_document(&source, storage, 9, 5, colours, eight ? DOC_PALETTE : 16);
		/* Half the eight-bit alpha storage's colours are half transparent. */
		if (storage == LF_DOCUMENT_STORAGE_INDEXED8_ALPHA)
		{
			for (i = 0; i < source.frames[0].palette.len; ++i)
			{
				const uint32_t alpha = (i & 1u) != 0 ? 0x80000000u : 0xff000000u;
				source.palettes[0][i] = (source.palettes[0][i] & 0x00ffffffu) | alpha;
			}
		}
		encode_doc(t, &source, LF_IMAGE_FORMAT_TIFF, NULL, &encoded);
		if (!DD_EXPECT_OK(t, encoded.status))
		{
			continue;
		}
		decode_kept(t, encoded.data, LF_IMAGE_FORMAT_TIFF, NULL, keeper_budget, &kept);
		DD_EXPECT_OK(t, kept.status);
		if (kept.keeper.document.frames.len == 0)
		{
			continue;
		}
		memset(expected, 0, sizeof expected);
		memset(actual, 0, sizeof actual);
		DD_EXPECT(t, copy_bgra(&source.frames[0], expected, 45, 9));
		DD_EXPECT(t, copy_bgra(&kept.keeper.document.frames.p[0], actual, 45, 9));
		DD_EXPECT(t, memcmp(expected, actual, sizeof expected) == 0);
	}
	lft_end(t);
}

/* ---- JPEG
   --------------------------------------------------------------------------------------------------------- */

/* A transform of a JPEG into a file in the test's arena: what it wrote, empty where it failed. */
static dd_view_u8 transform_jpeg(lf_jpeg_transformer* transformer, dd_view_u8 jpeg, lf_jpeg_encoder* encoder,
                                 const lf_jpeg_transform_options* options, lf_lossless_turn* turn)
{
	dd_memory_file file;
	dd_file_writer writer;
	dd_status status;

	dd_memory_file_growable(&file, lft_arena());
	writer = dd_memory_file_writer(&file);
	status = lf_jpeg_transformer_transform(transformer, jpeg, encoder, options, &writer, turn, NULL);
	return status == DD_OK ? dd_memory_file_bytes(&file) : dd_view_u8_make(NULL, 0);
}

/* A JFIF header's density: its unit, at byte 13, and its two values after it. */
static bool density_is(dd_view_u8 jpeg, uint32_t unit, uint32_t x, uint32_t y)
{
	return jpeg.len >= 18 && jpeg.p[13] == unit && ((uint32_t)jpeg.p[14] << 8 | jpeg.p[15]) == x &&
	       ((uint32_t)jpeg.p[16] << 8 | jpeg.p[17]) == y;
}

static bool stop_at_once(void* ctx, uint64_t done, uint64_t total)
{
	(void)ctx;
	(void)done;
	(void)total;
	return false;
}

/* What native_jpeg_row_encoder_and_explicit_coefficient_transform_report_distinct_outcomes keeps. */
typedef struct row_encoder_locals
{
	doc_model source;
	doc_model density_source;
	doc_model partial_source;
	lfe_encoded encoded;
	lfe_encoded density_encoded;
} row_encoder_locals;

static void native_jpeg_row_encoder_and_explicit_coefficient_transform_report_distinct_outcomes(dd_test* t)
{
	row_encoder_locals* locals;
	doc_model* source;
	doc_model* density_source;
	doc_model* partial_source;
	lfe_encoded* encoded;
	lfe_encoded* density_encoded;
	lf_document_encode_options legacy_options = lf_document_encode_options_default();
	lf_jpeg_transform_options density_options = lf_jpeg_transform_options_default();
	lf_jpeg_transform_options options = lf_jpeg_transform_options_default();
	lf_jpeg_transformer* transformer = NULL;
	lf_jpeg_encoder* encoder = NULL;
	lf_lossless_turn turn;
	dd_progress stop;
	dd_slice_u8 bgrx;
	dd_image_view view;
	dd_view_u8 encoded_data;
	dd_view_u8 turned;
	uint32_t x;
	uint32_t y;

	if (skip_unless_built(t, LF_IMAGE_FORMAT_JPEG, "JPEG documents are not built"))
	{
		return;
	}
	lft_begin(t);
	/* The sinks and files the test keeps, in its arena: on the stack they would make this frame larger than dd's
	   docs/c.md allows. */
	locals = (row_encoder_locals*)dd_arena_alloc(lft_arena(), sizeof *locals, _Alignof(row_encoder_locals));
	if (!DD_EXPECT(t, locals != NULL))
	{
		lft_end(t);
		return;
	}
	source = &locals->source;
	density_source = &locals->density_source;
	partial_source = &locals->partial_source;
	encoded = &locals->encoded;
	density_encoded = &locals->density_encoded;
	/* The row form takes four-byte pixels: the document's rows, made BGRX. */
	rgb_document(source, 64, 32, 3);
	bgrx = lft_dup(lft_zeros((size_t)64 * 32 * 4));
	if (!DD_EXPECT(t, bgrx.p != NULL) || !DD_EXPECT_OK(t, lf_jpeg_transformer_create(t->alloc, &transformer)) ||
	    !DD_EXPECT_OK(t, lf_jpeg_encoder_create(t->alloc, &encoder)))
	{
		lf_jpeg_encoder_destroy(encoder, t->alloc);
		lf_jpeg_transformer_destroy(transformer, t->alloc);
		lft_end(t);
		return;
	}
	for (y = 0; y < 32; ++y)
	{
		for (x = 0; x < 64; ++x)
		{
			memcpy(bgrx.p + ((size_t)y * 64 + x) * 4, source->frames[0].pixels.p + y * source->frames[0].stride + x * 3,
			       3);
		}
	}
	view = lft_view_of(bgrx.p, 64 * 4, 64, 32, DD_PIXEL_BGRX8, DD_ORIENTATION_TOP_LEFT);
	encode_image(t, &view, LF_IMAGE_FORMAT_JPEG, NULL, NULL, NULL, encoded);
	DD_EXPECT_OK(t, encoded->status);
	encoded_data = encoded->data;

	/* The JFIF density is kept, or replaced where asked; a density of nothing is refused. */
	turned = transform_jpeg(transformer, encoded_data, encoder, &density_options, &turn);
	DD_EXPECT(t, turned.len >= 18 && encoded_data.len >= 18 && turned.p[13] == encoded_data.p[13]);
	density_options.has_density = true;
	density_options.density.unit = LF_JPEG_DENSITY_UNIT_CENTIMETRES;
	density_options.density.x = 65535;
	density_options.density.y = 1;
	DD_EXPECT(t, density_is(transform_jpeg(transformer, encoded_data, encoder, &density_options, &turn), 2, 65535, 1));
	density_options.density.x = 0;
	(void)transform_jpeg(transformer, encoded_data, encoder, &density_options, &turn);
	DD_EXPECT(t, turn.invalid);

	/* A resolution JFIF cannot hold is written as an aspect ratio of one, or, for legacy compatibility, held at its
	   largest. */
	rgb_document(density_source, 9, 5, 3);
	density_source->document.info.has_resolution = 1;
	density_source->document.info.pixels_per_meter_x = 0xffffffffu;
	density_source->document.info.pixels_per_meter_y = 0;
	encode_doc(t, density_source, LF_IMAGE_FORMAT_JPEG, NULL, density_encoded);
	DD_EXPECT_OK(t, density_encoded->status);
	DD_EXPECT(t, density_is(density_encoded->data, 0, 1, 1));
	legacy_options.legacy_compatibility = true;
	encode_doc(t, density_source, LF_IMAGE_FORMAT_JPEG, &legacy_options, density_encoded);
	DD_EXPECT_OK(t, density_encoded->status);
	DD_EXPECT(t, density_is(density_encoded->data, 1, 65535, 1));

	/* A turn, one over its budget, one stopped, and one with its partial edge blocks kept. */
	options.transform = LF_JPEG_TRANSFORM_ROTATE90;
	DD_EXPECT(t, transform_jpeg(transformer, encoded_data, encoder, &options, &turn).len != 0);
	options.maximum_bytes = 1;
	DD_EXPECT_EQ_U64(t, 0, transform_jpeg(transformer, encoded_data, encoder, &options, &turn).len);
	DD_EXPECT(t, turn.over_budget);
	options.maximum_bytes = (uint64_t)256 * 1024 * 1024;
	stop.report = stop_at_once;
	stop.ctx = NULL;
	options.progress = &stop;
	(void)transform_jpeg(transformer, encoded_data, encoder, &options, &turn);
	DD_EXPECT(t, turn.cancelled);
	rgb_document(partial_source, 60, 30, 3);
	encode_doc(t, partial_source, LF_IMAGE_FORMAT_JPEG, NULL, encoded);
	options.progress = NULL;
	options.policy = LF_JPEG_TRANSFORM_POLICY_PARTIAL_BLOCKS;
	DD_EXPECT(t, transform_jpeg(transformer, encoded->data, encoder, &options, &turn).len != 0);

	lf_jpeg_encoder_destroy(encoder, t->alloc);
	lf_jpeg_transformer_destroy(transformer, t->alloc);
	lft_end(t);
}

static void native_encoders_can_reset_exif_and_xmp_orientation_after_an_upright_edit(dd_test* t)
{
	lf_document_encode_options options = lf_document_encode_options_default();
	lf_embedded_metadata bad;
	const lf_scan_parts* scanned;
	doc_model source;
	doc_model rgba;
	dd_view_u8 exif;
	dd_view_u8 exif_copy;
	dd_image_view rows;
	lfe_encoded encoded;

	if (skip_unless_built(t, LF_IMAGE_FORMAT_JPEG, "JPEG documents are not built"))
	{
		return;
	}
	lft_begin(t);
	rgb_document(&source, 9, 5, 3);
	exif = exif_with_orientation(t, 6);
	exif_copy = lft_view(lft_dup(exif));
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_EXIF, exif);
	doc_add_metadata(&source, LF_DOCUMENT_METADATA_XMP, xmp_with_orientation(t, 6));
	options.reset_orientation_metadata = true;
	encode_doc(t, &source, LF_IMAGE_FORMAT_JPEG, &options, &encoded);
	if (!DD_EXPECT_OK(t, encoded.status))
	{
		lft_end(t);
		return;
	}
	scanned = lft_scan_pack(t, encoded.data, NULL);
	if (scanned != NULL)
	{
		DD_EXPECT(t, (scanned->record.flags & LF_SCAN_SUCCESS) != 0);
		DD_EXPECT(t, (scanned->record.flags & LF_SCAN_HAS_ORIENTATION) != 0 && scanned->record.orientation == 1);
		DD_EXPECT(t, xmp_says_orientation(t, lf_scan_parts_bytes(scanned, LF_PART_XMP), 1));
	}

	/* EXIF that is not EXIF is refused, and says why; the block the document gave the upright encode is as it was. */
	source.metadata[0].bytes = lft_str("bad");
	encode_doc(t, &source, LF_IMAGE_FORMAT_JPEG, &options, &encoded);
	DD_EXPECT(t, encoded.status != DD_OK && encoded.error.text[0] != '\0');
	DD_EXPECT_BYTES(t, exif_copy, exif);

	/* And the row form too. */
	rgb_document(&rgba, 9, 5, 4);
	rows = lft_view_of(rgba.frames[0].pixels.p, rgba.frames[0].stride, 9, 5, DD_PIXEL_BGRX8, DD_ORIENTATION_TOP_LEFT);
	memset(&bad, 0, sizeof bad);
	bad.exif = lft_str("bad");
	encode_image(t, &rows, LF_IMAGE_FORMAT_JPEG, NULL, &bad, &options, &encoded);
	DD_EXPECT(t, encoded.status != DD_OK && encoded.error.text[0] != '\0');
	lft_end(t);
}

static void native_jpeg_metadata_only_reads_do_not_decode_progressive_coefficient_rasters(dd_test* t)
{
	lf_document_encode_options encode_options = lf_document_encode_options_default();
	lf_document_options options = lf_document_options_default();
	doc_model source;
	lfe_encoded encoded;
	kept_decode kept;

	if (skip_unless_built(t, LF_IMAGE_FORMAT_JPEG, "JPEG documents are not built"))
	{
		return;
	}
	lft_begin(t);
	rgb_document(&source, 128, 128, 3);
	encode_options.progressive = true;
	encode_doc(t, &source, LF_IMAGE_FORMAT_JPEG, &encode_options, &encoded);
	if (DD_EXPECT_OK(t, encoded.status))
	{
		options.pixels = false;
		options.maximum_working_bytes = SMALL_BUDGET;
		decode_kept(t, encoded.data, LF_IMAGE_FORMAT_JPEG, &options, SMALL_BUDGET, &kept);
		DD_EXPECT_OK(t, kept.status);
		DD_EXPECT_EQ_U64(t, 128, kept.outcome.info.width);
		DD_EXPECT_EQ_U64(t, 128, kept.outcome.info.height);
		DD_EXPECT_EQ_U64(t, 1, kept.outcome.info.frames);
		DD_EXPECT_EQ_U64(t, 0, kept.keeper.document.frames.len);

		options.pixels = true;
		decode_kept(t, encoded.data, LF_IMAGE_FORMAT_JPEG, &options, SMALL_BUDGET, &kept);
		DD_EXPECT_STATUS(t, DD_LIMIT, kept.status);
	}
	lft_end(t);
}

static const dd_test_case document_encode_cases[] = {
	{"native_bmp_encoder_keeps_packed_indexed_rows_at_odd_widths",
     native_bmp_encoder_keeps_packed_indexed_rows_at_odd_widths},
	{"native_document_encoders_reject_overflowing_row_extents_before_allocation",
     native_document_encoders_reject_overflowing_row_extents_before_allocation},
	{"native_bmp_encoder_keeps_legacy_555_and_565_bitfield_headers",
     native_bmp_encoder_keeps_legacy_555_and_565_bitfield_headers},
	{"native_png_encoder_keeps_indexed_palette_alpha_and_metadata",
     native_png_encoder_keeps_indexed_palette_alpha_and_metadata},
	{"native_png_metadata_retains_short_text_xmp_exif_profile_and_arbitrary_keywords_together",
     native_png_metadata_retains_short_text_xmp_exif_profile_and_arbitrary_keywords_together},
	{"native_gif_encoder_keeps_indexed_frames_offsets_delay_disposal_and_transparency",
     native_gif_encoder_keeps_indexed_frames_offsets_delay_disposal_and_transparency},
	{"native_tiff_encoder_keeps_rgb_pages_and_resolution", native_tiff_encoder_keeps_rgb_pages_and_resolution},
	{"native_tiff_scan_reads_the_icc_profile_its_writer_keeps",
     native_tiff_scan_reads_the_icc_profile_its_writer_keeps},
	{"native_tiff_metadata_does_not_invent_identity_only_exif",
     native_tiff_metadata_does_not_invent_identity_only_exif},
	{"native_tiff_unassociated_alpha_and_legacy_opaque_storage_are_explicit_reader_policies",
     native_tiff_unassociated_alpha_and_legacy_opaque_storage_are_explicit_reader_policies},
	{"native_tiff_metadata_uses_standard_exif_gps_and_interoperability_directories_in_either_byte_order",
     native_tiff_metadata_uses_standard_exif_gps_and_interoperability_directories_in_either_byte_order},
	{"native_tiff_encoder_keeps_every_packed_grey_and_alpha_storages_displayed_pixels",
     native_tiff_encoder_keeps_every_packed_grey_and_alpha_storages_displayed_pixels},
	{"native_jpeg_row_encoder_and_explicit_coefficient_transform_report_distinct_outcomes",
     native_jpeg_row_encoder_and_explicit_coefficient_transform_report_distinct_outcomes},
	{"native_encoders_can_reset_exif_and_xmp_orientation_after_an_upright_edit",
     native_encoders_can_reset_exif_and_xmp_orientation_after_an_upright_edit},
	{"native_jpeg_metadata_only_reads_do_not_decode_progressive_coefficient_rasters",
     native_jpeg_metadata_only_reads_do_not_decode_progressive_coefficient_rasters},
};

const dd_test_suite lf_document_encode_suite = {"document_encode", document_encode_cases,
                                                sizeof document_encode_cases / sizeof document_encode_cases[0]};
