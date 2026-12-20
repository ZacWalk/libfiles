// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding JPEGs and turning them losslessly: what the encoder writes, read back by libfiles' own decoder and
// by walking the file's markers; the metadata it embeds and the order it writes it in, what it refuses, the notes it
// gives, the quantization tables it adopts from a source; and the transformer's header read, its turns, the budget it
// holds them to and what it says of a file it cannot turn. Built only with libjpeg-turbo.

#include "jpeg_reference.h"
#include "lf_encode_support.h"
#include "lf_pixels_support.h"
#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"
#include "libfiles/exif.h"

#include <string.h>

enum
{
	SEGMENTS_CAP = 64
};

/* The segments before a JPEG's first scan. */
typedef struct segment_list
{
	lft_segment p[SEGMENTS_CAP];
	size_t len;
} segment_list;

static void segments_of(dd_view_u8 jpeg, segment_list* out)
{
	const size_t count = lft_jpeg_segments(jpeg, out->p, SEGMENTS_CAP);
	out->len = count < SEGMENTS_CAP ? count : SEGMENTS_CAP;
}

/* The quantization tables a JPEG declares, as its DQT segments hold them, in the test's arena. */
static dd_view_u8 tables(dd_view_u8 jpeg)
{
	segment_list segments;
	lft_buf b = lft_builder();
	size_t i;

	segments_of(jpeg, &segments);
	for (i = 0; i < segments.len; ++i)
	{
		if (segments.p[i].marker == 0xDB)
		{
			lft_put(&b, segments.p[i].payload);
		}
	}
	return lft_buf_view(&b);
}

/* The EXIF block of a set of fields, as lf_make_exif writes it, in the test's arena. */
static dd_view_u8 make_exif(dd_test* t, const lf_exif_fields* fields)
{
	size_t size = 0;
	dd_slice_u8 out;

	DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_make_exif(fields, lft_scratch(), dd_slice_u8_make(NULL, 0), &size, NULL));
	out = lft_dup(lft_zeros(size));
	DD_EXPECT_OK(t, lf_make_exif(fields, lft_scratch(), out, &size, NULL));
	return lft_view(out);
}

static lf_jpeg_encoder* new_encoder(dd_test* t)
{
	lf_jpeg_encoder* encoder = NULL;

	DD_EXPECT_OK(t, lf_jpeg_encoder_create(t->alloc, &encoder));
	return encoder;
}

static lf_jpeg_transformer* new_transformer(dd_test* t)
{
	lf_jpeg_transformer* transformer = NULL;

	DD_EXPECT_OK(t, lf_jpeg_transformer_create(t->alloc, &transformer));
	return transformer;
}

/* What the encoder writes of the picture shown as the orientation says, with the notes it gave in out. */
static void encode_picture(dd_test* t, lf_jpeg_encoder* encoder, const lfe_picture* p, dd_orientation orientation,
                           const lf_embedded_metadata* metadata, const lf_jpeg_options* options, lfe_encoded* out)
{
	const dd_image_view view = lfe_view(p, orientation);

	lfe_encode_jpeg_with(t, encoder, &view, metadata, options, out);
}

/* A lossless turn of a JPEG: its status and record, and the turned JPEG in the test's arena, empty where it was not
   turned. */
typedef struct turned_jpeg
{
	dd_status status;
	lf_lossless_turn turn;
	dd_error error;
	dd_view_u8 data;
} turned_jpeg;

static turned_jpeg turn_jpeg(lf_jpeg_transformer* transformer, dd_view_u8 jpeg, lf_jpeg_encoder* encoder,
                             dd_orientation orientation, uint64_t budget)
{
	turned_jpeg out;
	dd_memory_file file;
	dd_file_writer writer;

	memset(&out, 0, sizeof out);
	dd_memory_file_growable(&file, lft_arena());
	writer = dd_memory_file_writer(&file);
	out.status = lf_jpeg_transformer_turn(transformer, jpeg, encoder, orientation, budget, &writer, &out.turn,
	                                      &out.error);
	out.data = out.status == DD_OK ? dd_memory_file_bytes(&file) : dd_view_u8_make(NULL, 0);
	return out;
}

static const uint64_t ample = (uint64_t)1 << 30;

static void jpeg_encodes_bgrx_rows_as_a_jpeg_that_decodes_to_them(dd_test* t)
{
	lfe_picture p;
	lf_jpeg_encoder* encoder;
	lfe_encoded jpeg;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	p = lfe_gradient(64, 48, DD_PIXEL_BGRX8);
	encoder = new_encoder(t);
	if (encoder != NULL)
	{
		encode_picture(t, encoder, &p, DD_ORIENTATION_TOP_LEFT, NULL, NULL, &jpeg);
		DD_EXPECT_OK(t, jpeg.status);
		DD_EXPECT(t, jpeg.data.len > 100);
		DD_EXPECT_EQ_U64(t, 64, lf_jpeg_encoder_width(encoder));
		DD_EXPECT_EQ_U64(t, 48, lf_jpeg_encoder_height(encoder));
		DD_EXPECT_EQ_U64(t, 0, jpeg.notes.count);

		DD_EXPECT_OK(t, lfe_decode(t, jpeg.data, NULL, &sink, &outcome));
		DD_EXPECT_EQ_U64(t, 64, sink.frame.width);
		DD_EXPECT_EQ_U64(t, 48, sink.frame.height);
		DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT, sink.frame.orientation);
		DD_EXPECT(t, lfe_mean_difference(&p, &sink) < 3.0);
		lfp_sink_free(&sink);
		lf_jpeg_encoder_destroy(encoder, t->alloc);
	}
	lft_end(t);
}

static void jpeg_encodes_gray8_as_one_component_the_views_orientation_in_its_exif(dd_test* t)
{
	lfe_picture p;
	dd_image_view view;
	lf_jpeg_encoder* encoder;
	lfe_encoded jpeg;
	lfe_encoded refused;
	segment_list segments;
	lfp_sink sink;
	lf_decode_outcome outcome;
	bool frame_has_one = false;
	size_t i;

	lft_begin(t);
	p = lfe_gray_ramp(32, 16);
	view = lfe_view(&p, DD_ORIENTATION_RIGHT_TOP);
	encoder = new_encoder(t);
	if (encoder == NULL)
	{
		lft_end(t);
		return;
	}
	lfe_encode_jpeg_with(t, encoder, &view, NULL, NULL, &jpeg);
	if (DD_EXPECT_OK(t, jpeg.status))
	{
		segments_of(jpeg.data, &segments);
		for (i = 0; i < segments.len; ++i)
		{
			if (segments.p[i].marker == 0xC0)
			{
				frame_has_one = segments.p[i].payload.len > 5 && segments.p[i].payload.p[5] == 1;
			}
		}
		DD_EXPECT(t, frame_has_one);

		DD_EXPECT_OK(t, lfe_decode(t, jpeg.data, NULL, &sink, &outcome));
		DD_EXPECT_EQ_U64(t, DD_ORIENTATION_RIGHT_TOP, sink.frame.orientation);
		DD_EXPECT(t, lfe_largest_gray_difference(&p, &sink) <= 2);
		lfp_sink_free(&sink);
	}

	/* A view of a format a JPEG is not written from. */
	view.format = DD_PIXEL_RGBX16;
	lfe_encode_jpeg_with(t, encoder, &view, NULL, NULL, &refused);
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, refused.status);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	lft_end(t);
}

static void jpeg_writes_its_exif_photoshop_resources_xmp_and_icc_profile_in_that_order(dd_test* t)
{
	lf_embedded_metadata metadata;
	lfe_picture p;
	segment_list segments;
	lft_buf order;
	dd_view_u8 xmp;
	size_t i;

	lft_begin(t);
	memset(&metadata, 0, sizeof metadata);
	metadata.exif = lft_u8s(14, 'I', 'I', 0x2A, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	xmp = lft_str("<x/>");
	metadata.xmp = xmp;
	metadata.iptc = lft_u8s(8, 0x1C, 0x02, 0x05, 0x00, 0x03, 'c', 'a', 't');
	metadata.icc = lft_fill(300, 0x42);
	p = lfe_gradient(16, 16, DD_PIXEL_BGRX8);

	segments_of(lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata, NULL), &segments);
	order = lft_builder();
	for (i = 0; i < segments.len; ++i)
	{
		const lft_segment* s = &segments.p[i];
		if (s->marker == 0xE1 && lfe_starts_with(s->payload, "Exif\0\0", 6))
		{
			lft_put_text(&order, "exif,");
		}
		if (s->marker == 0xE1 && lfe_starts_with(s->payload, "http://ns.adobe.com/xap/1.0/\0", 29))
		{
			lft_put_text(&order, "xmp,");
			DD_EXPECT_BYTES(t, xmp, lft_from(s->payload, 29));
		}
		if (s->marker == 0xED)
		{
			lft_put_text(&order, "photoshop,");
			DD_EXPECT(t, lfe_starts_with(s->payload,
			                             "Photoshop 3.0\0"
			                             "8BIM\x04\x04\0\0\0\0\0\x08",
			                             26));
		}
		if (s->marker == 0xE2 && lfe_starts_with(s->payload, "ICC_PROFILE\0", 12))
		{
			lft_put_text(&order, "icc,");
			DD_EXPECT(t, s->payload.len > 13 && s->payload.p[12] == 1 && s->payload.p[13] == 1);
			DD_EXPECT_EQ_U64(t, 14 + 300, s->payload.len);
		}
	}
	DD_EXPECT_STR(t, "exif,photoshop,xmp,icc,", dd_string_make(order.p, order.len));
	lft_end(t);
}

static void jpeg_keeps_an_exif_that_already_carries_its_signature_as_it_is(dd_test* t)
{
	lf_embedded_metadata metadata;
	lfe_picture p;
	segment_list segments;
	bool found = false;
	size_t i;

	lft_begin(t);
	memset(&metadata, 0, sizeof metadata);
	metadata.exif = lft_u8s(20, 'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 0x2A, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	p = lfe_gradient(16, 16, DD_PIXEL_BGRX8);
	segments_of(lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata, NULL), &segments);
	for (i = 0; i < segments.len; ++i)
	{
		found = found || (segments.p[i].marker == 0xE1 && lft_same(segments.p[i].payload, metadata.exif));
	}
	DD_EXPECT(t, found);
	lft_end(t);
}

static void jpeg_embeds_the_blocks_a_scan_read_as_they_are_and_the_scan_keeps_copies_of_them(dd_test* t)
{
	lf_embedded_metadata written;
	lfe_picture p;
	const lf_scan_parts* scanned;

	lft_begin(t);
	memset(&written, 0, sizeof written);
	written.exif = lft_u8s(14, 'I', 'I', 0x2A, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	written.xmp = lft_str("<x/>");
	written.iptc = lft_u8s(8, 0x1C, 0x02, 0x05, 0x00, 0x03, 'c', 'a', 't');
	written.icc = lft_fill(300, 0x42);
	p = lfe_gradient(16, 16, DD_PIXEL_BGRX8);

	scanned = lft_scan_pack(t, lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, &written, NULL), NULL);
	if (DD_EXPECT(t, scanned != NULL))
	{
		DD_EXPECT(t, (scanned->record.flags & LF_SCAN_SUCCESS) != 0);
		DD_EXPECT_BYTES(t, written.exif, lf_scan_parts_bytes(scanned, LF_PART_EXIF));
		DD_EXPECT_BYTES(t, written.xmp, lf_scan_parts_bytes(scanned, LF_PART_XMP));
		DD_EXPECT_BYTES(t, written.iptc, lf_scan_parts_bytes(scanned, LF_PART_IPTC));
		DD_EXPECT_BYTES(t, written.icc, lf_scan_parts_bytes(scanned, LF_PART_ICC));
		/* The block holds copies of its own: they lie in it, not in what was written. */
		DD_EXPECT(t, lf_scan_parts_bytes(scanned, LF_PART_ICC).p != written.icc.p);
	}
	lft_end(t);
}

static void jpeg_writes_an_exif_holding_only_the_orientation_when_it_has_no_other(dd_test* t)
{
	static const dd_orientation none[2] = {DD_ORIENTATION_NONE, DD_ORIENTATION_TOP_LEFT};
	lfe_picture p;
	lfp_sink sink;
	lf_decode_outcome outcome;
	size_t k;

	lft_begin(t);
	p = lfe_gradient(16, 16, DD_PIXEL_BGRX8);
	DD_EXPECT_OK(t, lfe_decode(t, lfe_jpeg_of(t, &p, DD_ORIENTATION_RIGHT_TOP, NULL, NULL), NULL, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_RIGHT_TOP, sink.frame.orientation);
	lfp_sink_free(&sink);

	for (k = 0; k < 2; ++k)
	{
		segment_list segments;
		uint32_t exif_segments = 0;
		size_t i;

		segments_of(lfe_jpeg_of(t, &p, none[k], NULL, NULL), &segments);
		for (i = 0; i < segments.len; ++i)
		{
			exif_segments += segments.p[i].marker == 0xE1 ? 1u : 0u;
		}
		DD_EXPECT_EQ_U64(t, 0, exif_segments);
	}
	lft_end(t);
}

static void jpeg_splits_a_large_icc_profile_across_numbered_app2_segments(dd_test* t)
{
	lf_embedded_metadata metadata;
	dd_slice_u8 icc;
	lfe_picture p;
	segment_list segments;
	lft_buf joined;
	lft_buf numbers;
	size_t i;

	lft_begin(t);
	icc = lft_dup(lft_zeros(100000));
	for (i = 0; i < icc.len; ++i)
	{
		icc.p[i] = (uint8_t)(i * 7);
	}
	memset(&metadata, 0, sizeof metadata);
	metadata.icc = lft_view(icc);
	p = lfe_gradient(16, 16, DD_PIXEL_BGRX8);

	joined = lft_builder();
	numbers = lft_builder();
	segments_of(lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata, NULL), &segments);
	for (i = 0; i < segments.len; ++i)
	{
		const lft_segment* s = &segments.p[i];
		if (s->marker != 0xE2 || s->payload.len < 14)
		{
			continue;
		}
		lft_put_u8(&numbers, s->payload.p[12]);
		lft_put_u8(&numbers, s->payload.p[13]);
		lft_put(&joined, lft_from(s->payload, 14));
	}
	DD_EXPECT_BYTES(t, lft_u8s(4, 1, 2, 2, 2), lft_buf_view(&numbers));
	DD_EXPECT_BYTES(t, lft_view(icc), lft_buf_view(&joined));
	lft_end(t);
}

static void jpeg_refuses_metadata_it_cannot_carry_and_stays_usable(dd_test* t)
{
	lf_embedded_metadata xmp;
	lf_embedded_metadata icc;
	lfe_picture p;
	lf_jpeg_encoder* encoder;
	lfe_encoded refused;
	lfe_encoded plain;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	encoder = new_encoder(t);
	if (encoder == NULL)
	{
		lft_end(t);
		return;
	}
	p = lfe_gradient(16, 16, DD_PIXEL_BGRX8);

	memset(&xmp, 0, sizeof xmp);
	xmp.xmp = lft_fill(70000, 'x');
	encode_picture(t, encoder, &p, DD_ORIENTATION_TOP_LEFT, &xmp, NULL, &refused);
	DD_EXPECT_STATUS(t, DD_TOO_LARGE, refused.status);
	DD_EXPECT_STR(t, "the xmp block is 70029 bytes, over the 65533 byte JPEG marker limit",
	              dd_string_cstr(refused.error.text));

	memset(&icc, 0, sizeof icc);
	icc.icc = lft_fill((size_t)255 * 65519 + 1, 1);
	encode_picture(t, encoder, &p, DD_ORIENTATION_TOP_LEFT, &icc, NULL, &refused);
	DD_EXPECT_STATUS(t, DD_TOO_LARGE, refused.status);

	encode_picture(t, encoder, &p, DD_ORIENTATION_TOP_LEFT, NULL, NULL, &plain);
	DD_EXPECT_OK(t, lfe_decode(t, plain.data, NULL, &sink, &outcome));
	lfp_sink_free(&sink);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	lft_end(t);
}

static void jpeg_refuses_an_hdr_pictures_signal_and_stays_usable(dd_test* t)
{
	lf_embedded_metadata hdr;
	lfe_picture p;
	lf_jpeg_encoder* encoder;
	lfe_encoded refused;
	lfe_encoded plain;

	lft_begin(t);
	encoder = new_encoder(t);
	if (encoder == NULL)
	{
		lft_end(t);
		return;
	}
	p = lfe_gradient(8, 8, DD_PIXEL_BGRX8);
	memset(&hdr, 0, sizeof hdr);
	hdr.has_hdr = true;
	encode_picture(t, encoder, &p, DD_ORIENTATION_TOP_LEFT, &hdr, NULL, &refused);
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, refused.status);
	encode_picture(t, encoder, &p, DD_ORIENTATION_TOP_LEFT, NULL, NULL, &plain);
	DD_EXPECT(t, plain.data.len != 0);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	lft_end(t);
}

static void jpeg_drops_a_photoshop_resource_too_large_for_any_marker_and_notes_it(dd_test* t)
{
	lf_embedded_metadata metadata;
	dd_view_u8 kept;
	lfe_picture p;
	lfe_encoded jpeg;
	segment_list segments;
	uint32_t photoshop = 0;
	size_t i;

	/* One record of 70000 bytes, and one small one the JPEG keeps. */
	lft_begin(t);
	kept = lft_u8s(14, '8', 'B', 'I', 'M', 0x03, 0xED, 0, 0, 0, 0, 0, 2, 0xAB, 0xCD);
	memset(&metadata, 0, sizeof metadata);
	metadata.photoshop = lft_cat(3, lft_u8s(12, '8', 'B', 'I', 'M', 0x04, 0x0C, 0, 0, 0x00, 0x01, 0x11, 0x70),
	                             lft_fill(70000, 0x33), kept);
	p = lfe_gradient(16, 16, DD_PIXEL_BGRX8);
	{
		const dd_image_view view = lfe_view(&p, DD_ORIENTATION_TOP_LEFT);
		lfe_encode_jpeg(t, &view, &metadata, NULL, &jpeg);
	}
	DD_EXPECT_OK(t, jpeg.status);
	DD_EXPECT(t, jpeg.notes.count != 0);
	DD_EXPECT_STR(t, "dropping oversized Photoshop resource (70012 bytes)", dd_string_cstr(jpeg.notes.first));

	segments_of(jpeg.data, &segments);
	for (i = 0; i < segments.len; ++i)
	{
		if (segments.p[i].marker != 0xED)
		{
			continue;
		}
		photoshop += 1;
		DD_EXPECT_EQ_U64(t, 14 + kept.len, segments.p[i].payload.len);
		DD_EXPECT(t, lft_contains(segments.p[i].payload, kept));
	}
	DD_EXPECT_EQ_U64(t, 1, photoshop);
	lft_end(t);
}

static void jpeg_ends_the_photoshop_resources_at_one_whose_length_reaches_4_gib_on_every_target(dd_test* t)
{
	/* Its padded length passes 32 bits, which on x86 once wrapped to a 12-byte record and walked on. */
	lf_embedded_metadata metadata;
	lfe_picture p;
	segment_list segments;
	bool any = false;
	size_t i;

	lft_begin(t);
	memset(&metadata, 0, sizeof metadata);
	metadata.photoshop = lft_cat(2, lft_u8s(12, '8', 'B', 'I', 'M', 0x03, 0xED, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF),
	                             lft_u8s(14, '8', 'B', 'I', 'M', 0x03, 0xED, 0, 0, 0, 0, 0, 2, 0xAB, 0xCD));
	p = lfe_gradient(16, 16, DD_PIXEL_BGRX8);
	segments_of(lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata, NULL), &segments);
	for (i = 0; i < segments.len; ++i)
	{
		any = any || segments.p[i].marker == 0xED;
	}
	DD_EXPECT(t, !any);
	lft_end(t);
}

static void jpeg_writes_a_last_photoshop_resource_that_lacks_its_pad_byte_with_it(dd_test* t)
{
	lf_embedded_metadata metadata;
	dd_view_u8 resources;
	dd_view_u8 expected;
	lfe_picture p;
	segment_list segments;
	uint32_t photoshop = 0;
	size_t i;

	lft_begin(t);
	resources = lft_u8s(15, '8', 'B', 'I', 'M', 0x03, 0xED, 0, 0, 0, 0, 0, 3, 'r', 'e', 's');
	memset(&metadata, 0, sizeof metadata);
	metadata.photoshop = resources;
	expected = lft_cat(3, lft_lit("Photoshop 3.0\0", 14), resources, lft_u8s(1, 0));
	p = lfe_gradient(16, 16, DD_PIXEL_BGRX8);
	segments_of(lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata, NULL), &segments);
	for (i = 0; i < segments.len; ++i)
	{
		if (segments.p[i].marker != 0xED)
		{
			continue;
		}
		photoshop += 1;
		DD_EXPECT_BYTES(t, expected, segments.p[i].payload);
	}
	DD_EXPECT_EQ_U64(t, 1, photoshop);
	lft_end(t);
}

/* An 8-bit lossless JPEG of YCbCr samples: its header reads as plain YCbCr, and libjpeg refuses to copy its tables only
   when asked to, through the encoder taking them. */
static uint32_t lossless_ycbcr_sample(const void* ctx, int32_t x, int32_t y, int32_t c)
{
	(void)ctx;
	return (uint32_t)((x * 3 + c) * 7 + y * 3) & 0xFFu;
}

static dd_view_u8 lossless_ycbcr_jpeg(dd_test* t, int32_t width, int32_t height)
{
	lfj_spec s = lfj_spec_default();
	lft_buf b = lft_builder();

	s.width = width;
	s.height = height;
	s.components = 3;
	s.h_samp = 1;
	s.v_samp = 1;
	s.adobe = false;
	s.predictor = 1;
	s.ycbcr = true;
	s.sample = lossless_ycbcr_sample;
	DD_EXPECT(t, lfj_encode(&s, &b));
	return lft_buf_view(&b);
}

static void jpeg_adopts_a_source_jpegs_quantization_tables_and_falls_back_to_the_quality(dd_test* t)
{
	lf_jpeg_options coarse = lf_jpeg_options_default();
	lf_jpeg_options adopting = lf_jpeg_options_default();
	lf_jpeg_options plain = lf_jpeg_options_default();
	lfe_picture p;
	dd_view_u8 source;
	lf_jpeg_encoder* encoder;
	lfe_encoded fallback;

	lft_begin(t);
	p = lfe_gradient(32, 32, DD_PIXEL_BGRX8);
	coarse.quality = 20;
	source = lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &coarse);

	adopting.quality = 95;
	adopting.source = source;
	DD_EXPECT_BYTES(t, tables(source), tables(lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &adopting)));

	/* A source whose header ends after its SOI: libjpeg suspends rather than fails, and the quality stands. */
	encoder = new_encoder(t);
	if (encoder != NULL)
	{
		adopting.source = lft_cut(source, 2);
		encode_picture(t, encoder, &p, DD_ORIENTATION_TOP_LEFT, NULL, &adopting, &fallback);
		plain.quality = 95;
		DD_EXPECT_BYTES(t, tables(lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &plain)), tables(fallback.data));
		DD_EXPECT_EQ_U64(t, 0, fallback.notes.count);
		lf_jpeg_encoder_destroy(encoder, t->alloc);
	}
	lft_end(t);
}

static void jpeg_falls_back_to_the_quality_from_a_source_libjpeg_fails_on_and_notes_why(dd_test* t)
{
	lf_jpeg_options plain = lf_jpeg_options_default();
	lf_jpeg_options adopting;
	lf_embedded_metadata none;
	lfe_picture p;
	dd_view_u8 expected;
	lf_jpeg_encoder* encoder;
	lfe_encoded jpeg;
	lfe_encoded nothing_written;
	dd_image_view nothing;
	dd_memory_file file;
	dd_file_writer writer;
	dd_error error;

	lft_begin(t);
	p = lfe_gradient(32, 32, DD_PIXEL_BGRX8);
	plain.quality = 95;
	expected = tables(lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &plain));
	encoder = new_encoder(t);
	if (encoder == NULL)
	{
		lft_end(t);
		return;
	}
	adopting = plain;

	/* Not a JPEG: libjpeg fails reading the source's header. */
	adopting.source = lft_u8s(12, 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 0);
	encode_picture(t, encoder, &p, DD_ORIENTATION_TOP_LEFT, NULL, &adopting, &jpeg);
	DD_EXPECT_BYTES(t, expected, tables(jpeg.data));
	DD_EXPECT_EQ_U64(t, 1, jpeg.notes.count);
	DD_EXPECT(t, strncmp(jpeg.notes.first, "Not a JPEG file", 15) == 0);

	/* Lossless: libjpeg fails as the encoder takes the source's tables. */
	adopting.source = lossless_ycbcr_jpeg(t, 16, 16);
	encode_picture(t, encoder, &p, DD_ORIENTATION_TOP_LEFT, NULL, &adopting, &jpeg);
	DD_EXPECT_BYTES(t, expected, tables(jpeg.data));
	DD_EXPECT_EQ_U64(t, 1, jpeg.notes.count);

	/* The encoder's own errors still reach its caller, and it still encodes. */
	memset(&none, 0, sizeof none);
	dd_memory_file_growable(&file, lft_arena());
	writer = dd_memory_file_writer(&file);
	memset(&error, 0, sizeof error);
	DD_EXPECT(t, lf_jpeg_encoder_start(encoder, 0, 0, DD_ORIENTATION_TOP_LEFT, &none, &plain, &writer, NULL, &error) !=
	                 DD_OK);
	nothing = lfe_view(&p, DD_ORIENTATION_TOP_LEFT);
	nothing.width = 0;
	lfe_encode_jpeg_with(t, encoder, &nothing, NULL, &plain, &nothing_written);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, nothing_written.status);
	encode_picture(t, encoder, &p, DD_ORIENTATION_TOP_LEFT, NULL, &plain, &jpeg);
	DD_EXPECT_BYTES(t, expected, tables(jpeg.data));
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	lft_end(t);
}

static void jpeg_encoder_is_reused_after_an_image_it_abandoned(dd_test* t)
{
	const lf_jpeg_options options = lf_jpeg_options_default();
	lf_embedded_metadata none;
	lfe_picture p;
	lf_jpeg_encoder* encoder;
	lfe_encoded jpeg;
	dd_memory_file file;
	dd_file_writer writer;
	dd_error error;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	encoder = new_encoder(t);
	if (encoder == NULL)
	{
		lft_end(t);
		return;
	}
	p = lfe_gradient(32, 32, DD_PIXEL_BGRX8);

	/* Started and left mid-compress, as an image a caller gave up on would be. */
	memset(&none, 0, sizeof none);
	dd_memory_file_growable(&file, lft_arena());
	writer = dd_memory_file_writer(&file);
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, lf_jpeg_encoder_start(encoder, p.width, p.height, DD_ORIENTATION_TOP_LEFT, &none, &options, &writer,
	                                      NULL, &error));
	DD_EXPECT_EQ_U64(t, 0, lf_jpeg_encoder_next_row(encoder));

	encode_picture(t, encoder, &p, DD_ORIENTATION_TOP_LEFT, NULL, &options, &jpeg);
	DD_EXPECT_OK(t, lfe_decode(t, jpeg.data, NULL, &sink, &outcome));
	lfp_sink_free(&sink);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	lft_end(t);
}

static void jpeg_header_is_read_with_the_coefficients_it_holds(dd_test* t)
{
	lf_jpeg_transformer* transformer;
	lfe_picture p;
	lfe_picture small_picture;
	dd_view_u8 source;
	dd_view_u8 small;
	dd_error garbage;
	dd_error cut_error;

	lft_begin(t);
	transformer = new_transformer(t);
	if (transformer == NULL)
	{
		lft_end(t);
		return;
	}
	p = lfe_gradient(64, 32, DD_PIXEL_BGRX8);
	source = lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, NULL);
	DD_EXPECT_OK(t, lf_jpeg_transformer_read_header(transformer, source, NULL));
	DD_EXPECT_EQ_U64(t, 64, lf_jpeg_transformer_width(transformer));
	DD_EXPECT_EQ_U64(t, 32, lf_jpeg_transformer_height(transformer));
	/* 4:2:0: 8 by 4 luma blocks and 4 by 2 of each chroma, 128 bytes a block. */
	DD_EXPECT_EQ_I64(t, (32 + 8 + 8) * 128, lf_jpeg_transformer_coefficient_bytes(transformer));

	/* Not a JPEG, or one cut short in its header: libjpeg's reason, as a status. */
	memset(&garbage, 0, sizeof garbage);
	DD_EXPECT_STATUS(t, DD_MALFORMED, lf_jpeg_transformer_read_header(transformer, lft_u8s(4, 0, 1, 2, 3), &garbage));
	DD_EXPECT(t, strncmp(garbage.text, "Not a JPEG file", 15) == 0);
	small_picture = lfe_gradient(16, 8, DD_PIXEL_BGRX8);
	small = lfe_jpeg_of(t, &small_picture, DD_ORIENTATION_TOP_LEFT, NULL, NULL);
	memset(&cut_error, 0, sizeof cut_error);
	DD_EXPECT_STATUS(t, DD_TRUNCATED, lf_jpeg_transformer_read_header(transformer, lft_cut(small, 40), &cut_error));
	DD_EXPECT_OK(t, lf_jpeg_transformer_read_header(transformer, small, NULL));
	DD_EXPECT_EQ_U64(t, 16, lf_jpeg_transformer_width(transformer));
	lf_jpeg_transformer_destroy(transformer, t->alloc);
	lft_end(t);
}

static void jpeg_turns_losslessly_its_exif_brought_up_to_date(dd_test* t)
{
	lf_exif_fields fields;
	lf_embedded_metadata metadata;
	lfe_picture p;
	dd_view_u8 source;
	lf_jpeg_transformer* transformer;
	lf_jpeg_encoder* encoder;
	turned_jpeg turned;
	lfp_sink before;
	lfp_sink after;
	lf_decode_outcome outcome;
	uint32_t largest = 0;
	uint32_t x;
	uint32_t y;
	uint32_t c;

	lft_begin(t);
	p = lfe_gradient(64, 32, DD_PIXEL_BGRX8);
	memset(&fields, 0, sizeof fields);
	fields.has_orientation = true;
	fields.orientation = 6;
	memset(&metadata, 0, sizeof metadata);
	metadata.exif = make_exif(t, &fields);
	source = lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata, NULL);
	transformer = new_transformer(t);
	encoder = new_encoder(t);
	if (transformer == NULL || encoder == NULL)
	{
		lf_jpeg_transformer_destroy(transformer, t->alloc);
		lf_jpeg_encoder_destroy(encoder, t->alloc);
		lft_end(t);
		return;
	}

	turned = turn_jpeg(transformer, source, encoder, DD_ORIENTATION_RIGHT_TOP, ample);
	DD_EXPECT_OK(t, turned.status);
	DD_EXPECT(t, turned.data.len != 0);
	DD_EXPECT(t, !turned.turn.over_budget);
	DD_EXPECT_EQ_U64(t, 64, turned.turn.width);
	DD_EXPECT_EQ_U64(t, 32, turned.turn.height);

	DD_EXPECT_OK(t, lfe_decode(t, source, NULL, &before, &outcome));
	DD_EXPECT_OK(t, lfe_decode(t, turned.data, NULL, &after, &outcome));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_RIGHT_TOP, before.frame.orientation);
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT, after.frame.orientation);
	DD_EXPECT_EQ_U64(t, 32, after.frame.width);
	DD_EXPECT_EQ_U64(t, 64, after.frame.height);

	/* A quarter turn clockwise: the source's bottom-left pixel is the result's top-left. */
	for (y = 0; after.memory != NULL && before.memory != NULL && after.frame.height == 64 && y < 64; ++y)
	{
		for (x = 0; x < 32; ++x)
		{
			for (c = 0; c < 3; ++c)
			{
				const uint8_t a = lfp_sink_row(&after, y)[(size_t)x * 4 + c];
				const uint8_t b = lfp_sink_row(&before, 31 - x)[(size_t)y * 4 + c];
				const uint32_t d = a > b ? (uint32_t)(a - b) : (uint32_t)(b - a);
				largest = d > largest ? d : largest;
			}
		}
	}
	/* libjpeg's integer IDCT and its chroma upsampling round differently once turned. */
	DD_EXPECT(t, largest <= 4);
	lfp_sink_free(&after);
	lfp_sink_free(&before);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	lf_jpeg_transformer_destroy(transformer, t->alloc);
	lft_end(t);
}

static void jpeg_turn_is_refused_where_it_would_not_be_lossless_or_is_over_the_budget(dd_test* t)
{
	lfe_picture partial_picture;
	lfe_picture p;
	lfe_picture small;
	dd_view_u8 source;
	lf_jpeg_transformer* transformer;
	lf_jpeg_encoder* encoder;
	turned_jpeg partial;
	turned_jpeg refused;
	lfe_encoded plain;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	transformer = new_transformer(t);
	encoder = new_encoder(t);
	if (transformer == NULL || encoder == NULL)
	{
		lf_jpeg_transformer_destroy(transformer, t->alloc);
		lf_jpeg_encoder_destroy(encoder, t->alloc);
		lft_end(t);
		return;
	}

	partial_picture = lfe_gradient(60, 30, DD_PIXEL_BGRX8);
	partial = turn_jpeg(transformer, lfe_jpeg_of(t, &partial_picture, DD_ORIENTATION_TOP_LEFT, NULL, NULL), encoder,
	                    DD_ORIENTATION_RIGHT_TOP, ample);
	DD_EXPECT(t, partial.data.len == 0);
	DD_EXPECT(t, !partial.turn.over_budget);

	p = lfe_gradient(64, 32, DD_PIXEL_BGRX8);
	source = lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, NULL);
	refused = turn_jpeg(transformer, source, encoder, DD_ORIENTATION_BOTTOM_RIGHT, 1000);
	DD_EXPECT(t, refused.data.len == 0);
	DD_EXPECT(t, refused.turn.over_budget);
	DD_EXPECT_EQ_I64(t, 2 * 48 * 128, refused.turn.workspace_bytes);

	/* Neither left the codecs part way through. */
	DD_EXPECT(t, turn_jpeg(transformer, source, encoder, DD_ORIENTATION_BOTTOM_RIGHT, ample).data.len != 0);
	small = lfe_gradient(16, 16, DD_PIXEL_BGRX8);
	encode_picture(t, encoder, &small, DD_ORIENTATION_TOP_LEFT, NULL, NULL, &plain);
	DD_EXPECT_OK(t, lfe_decode(t, plain.data, NULL, &sink, &outcome));
	lfp_sink_free(&sink);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	lf_jpeg_transformer_destroy(transformer, t->alloc);
	lft_end(t);
}

static void jpeg_is_left_unturned_for_orientation_1_and_anything_past_8(dd_test* t)
{
	const dd_orientation none[3] = {DD_ORIENTATION_NONE, DD_ORIENTATION_TOP_LEFT, (dd_orientation)9};
	lfe_picture p;
	dd_view_u8 source;
	lf_jpeg_transformer* transformer;
	lf_jpeg_encoder* encoder;
	size_t k;

	lft_begin(t);
	transformer = new_transformer(t);
	encoder = new_encoder(t);
	if (transformer != NULL && encoder != NULL)
	{
		p = lfe_gradient(64, 32, DD_PIXEL_BGRX8);
		source = lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, NULL);
		for (k = 0; k < 3; ++k)
		{
			const turned_jpeg unturned = turn_jpeg(transformer, source, encoder, none[k], ample);
			lfp_sink sink;
			lf_decode_outcome outcome;

			DD_EXPECT_OK(t, lfe_decode(t, unturned.data, NULL, &sink, &outcome));
			DD_EXPECT_EQ_U64(t, 64, sink.frame.width);
			DD_EXPECT_EQ_U64(t, 32, sink.frame.height);
			lfp_sink_free(&sink);
		}
	}
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	lf_jpeg_transformer_destroy(transformer, t->alloc);
	lft_end(t);
}

static void jpeg_cut_short_is_left_unturned_and_one_that_is_not_a_jpeg_is_said_to_be_invalid(dd_test* t)
{
	lfe_picture p;
	lfe_picture large;
	dd_view_u8 source;
	dd_view_u8 inside;
	lf_jpeg_transformer* transformer;
	lf_jpeg_encoder* encoder;
	turned_jpeg cut;
	turned_jpeg partial;
	turned_jpeg refused;

	lft_begin(t);
	transformer = new_transformer(t);
	encoder = new_encoder(t);
	if (transformer == NULL || encoder == NULL)
	{
		lf_jpeg_transformer_destroy(transformer, t->alloc);
		lf_jpeg_encoder_destroy(encoder, t->alloc);
		lft_end(t);
		return;
	}
	p = lfe_gradient(64, 32, DD_PIXEL_BGRX8);
	source = lfe_jpeg_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, NULL);

	/* The source manager has nothing more to give, so libjpeg suspends rather than fails. */
	cut = turn_jpeg(transformer, lft_cut(source, source.len / 2), encoder, DD_ORIENTATION_RIGHT_TOP, ample);
	DD_EXPECT(t, cut.data.len == 0);
	DD_EXPECT(t, !cut.turn.over_budget);

	/* Cut inside its entropy data, its coefficients end early: a file cut short, not one libjpeg cannot read. */
	large = lfe_gradient(256, 256, DD_PIXEL_BGRX8);
	inside = lfe_jpeg_of(t, &large, DD_ORIENTATION_TOP_LEFT, NULL, NULL);
	partial = turn_jpeg(transformer, lft_cut(inside, inside.len * 3 / 4), encoder, DD_ORIENTATION_RIGHT_TOP, ample);
	DD_EXPECT(t, partial.data.len == 0);
	DD_EXPECT(t, partial.turn.invalid && partial.turn.truncated);

	refused = turn_jpeg(transformer, lft_u8s(4, 0, 1, 2, 3), encoder, DD_ORIENTATION_RIGHT_TOP, ample);
	DD_EXPECT(t, refused.data.len == 0);
	DD_EXPECT(t, refused.turn.invalid && !refused.turn.truncated);
	DD_EXPECT(t, strncmp(refused.error.text, "Not a JPEG file", 15) == 0);

	/* The codecs are left ready for the next. */
	DD_EXPECT(t, turn_jpeg(transformer, source, encoder, DD_ORIENTATION_RIGHT_TOP, ample).data.len != 0);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
	lf_jpeg_transformer_destroy(transformer, t->alloc);
	lft_end(t);
}

static const dd_test_case encode_jpeg_cases[] = {
	{"jpeg_encodes_bgrx_rows_as_a_jpeg_that_decodes_to_them", jpeg_encodes_bgrx_rows_as_a_jpeg_that_decodes_to_them},
	{"jpeg_encodes_gray8_as_one_component_the_views_orientation_in_its_exif",
     jpeg_encodes_gray8_as_one_component_the_views_orientation_in_its_exif},
	{"jpeg_writes_its_exif_photoshop_resources_xmp_and_icc_profile_in_that_order",
     jpeg_writes_its_exif_photoshop_resources_xmp_and_icc_profile_in_that_order},
	{"jpeg_keeps_an_exif_that_already_carries_its_signature_as_it_is",
     jpeg_keeps_an_exif_that_already_carries_its_signature_as_it_is},
	{"jpeg_embeds_the_blocks_a_scan_read_as_they_are_and_the_scan_keeps_copies_of_them",
     jpeg_embeds_the_blocks_a_scan_read_as_they_are_and_the_scan_keeps_copies_of_them},
	{"jpeg_writes_an_exif_holding_only_the_orientation_when_it_has_no_other",
     jpeg_writes_an_exif_holding_only_the_orientation_when_it_has_no_other},
	{"jpeg_splits_a_large_icc_profile_across_numbered_app2_segments",
     jpeg_splits_a_large_icc_profile_across_numbered_app2_segments},
	{"jpeg_refuses_metadata_it_cannot_carry_and_stays_usable", jpeg_refuses_metadata_it_cannot_carry_and_stays_usable},
	{"jpeg_refuses_an_hdr_pictures_signal_and_stays_usable", jpeg_refuses_an_hdr_pictures_signal_and_stays_usable},
	{"jpeg_drops_a_photoshop_resource_too_large_for_any_marker_and_notes_it",
     jpeg_drops_a_photoshop_resource_too_large_for_any_marker_and_notes_it},
	{"jpeg_ends_the_photoshop_resources_at_one_whose_length_reaches_4_gib_on_every_target",
     jpeg_ends_the_photoshop_resources_at_one_whose_length_reaches_4_gib_on_every_target},
	{"jpeg_writes_a_last_photoshop_resource_that_lacks_its_pad_byte_with_it",
     jpeg_writes_a_last_photoshop_resource_that_lacks_its_pad_byte_with_it},
	{"jpeg_adopts_a_source_jpegs_quantization_tables_and_falls_back_to_the_quality",
     jpeg_adopts_a_source_jpegs_quantization_tables_and_falls_back_to_the_quality},
	{"jpeg_falls_back_to_the_quality_from_a_source_libjpeg_fails_on_and_notes_why",
     jpeg_falls_back_to_the_quality_from_a_source_libjpeg_fails_on_and_notes_why},
	{"jpeg_encoder_is_reused_after_an_image_it_abandoned", jpeg_encoder_is_reused_after_an_image_it_abandoned},
	{"jpeg_header_is_read_with_the_coefficients_it_holds", jpeg_header_is_read_with_the_coefficients_it_holds},
	{"jpeg_turns_losslessly_its_exif_brought_up_to_date", jpeg_turns_losslessly_its_exif_brought_up_to_date},
	{"jpeg_turn_is_refused_where_it_would_not_be_lossless_or_is_over_the_budget",
     jpeg_turn_is_refused_where_it_would_not_be_lossless_or_is_over_the_budget},
	{"jpeg_is_left_unturned_for_orientation_1_and_anything_past_8",
     jpeg_is_left_unturned_for_orientation_1_and_anything_past_8},
	{"jpeg_cut_short_is_left_unturned_and_one_that_is_not_a_jpeg_is_said_to_be_invalid",
     jpeg_cut_short_is_left_unturned_and_one_that_is_not_a_jpeg_is_said_to_be_invalid},
};

const dd_test_suite lf_encode_jpeg_suite = {"encode_jpeg", encode_jpeg_cases,
                                            sizeof encode_jpeg_cases / sizeof encode_jpeg_cases[0]};
