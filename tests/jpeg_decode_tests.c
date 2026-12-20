// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Decoding JPEG. Files are encoded here with libjpeg-turbo, through jpeg_reference.h, and what libfiles writes
// is held to libjpeg-turbo's own output for the same request, or to values worked from the conversion rules: so these
// test what libfiles adds - scaling, NV12, colour conversion, a profile's colours mapped to sRGB, high precision,
// orientation, cancellation and files cut short. Diffractor holds the decoder to the one it replaced, byte for byte,
// over real files. Built only with libjpeg-turbo.

#include "jpeg_reference.h"
#include "lf_pixels_support.h"
#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/document.h"
#include "libfiles/icc.h"

#include <string.h>

/* The spec encoded, in the test's arena. */
static dd_view_u8 encode_spec(dd_test* t, const lfj_spec* s)
{
	lft_buf b = lft_builder();

	DD_EXPECT(t, lfj_encode(s, &b));
	return lft_buf_view(&b);
}

/* libjpeg-turbo's own decode of the file, freed with lfj_reference_free. */
static bool reference_of(dd_test* t, dd_view_u8 file, lfj_space space, uint32_t scale, bool fancy, bool raw,
                         lfj_reference* out)
{
	return DD_EXPECT(t, lfj_decode_reference(file, space, scale, fancy, raw, t->alloc, out));
}

/* A sink for whatever the decoder asks, seven bytes of padding past each row. */
static void jpeg_sink_init(lfp_sink* s, dd_test* t)
{
	lfp_sink_init(s, t);
	s->padding = 7;
}

/* The whole of what the sink holds as BGRX equals libjpeg-turbo's EXT_BGRX rows. */
static bool same_as_reference(const lfp_sink* sink, const lfj_reference* ref)
{
	size_t y;
	size_t i;

	if (sink->memory == NULL || sink->frame.width != ref->width || sink->frame.height != ref->height ||
	    ref->components != 4)
	{
		return false;
	}
	for (y = 0; y < ref->height; ++y)
	{
		const uint8_t* row = lfp_sink_row(sink, y);
		for (i = 0; i < (size_t)4 * ref->width; ++i)
		{
			if (row[i] != lfj_reference_at(ref, y, i))
			{
				return false;
			}
		}
	}
	return true;
}

/* Decodes the file and compares it with libjpeg-turbo's BGRX decode at full size, fancy upsampling on. */
static bool decodes_as_reference(dd_test* t, dd_view_u8 file, const lfp_sink* sink)
{
	lfj_reference ref;
	bool same;

	if (!reference_of(t, file, LFJ_SPACE_BGRX, 1, true, false, &ref))
	{
		return false;
	}
	same = same_as_reference(sink, &ref);
	lfj_reference_free(&ref);
	return same;
}

/* An APP1 EXIF block: an orientation entry, or with 0 a Make entry and no orientation. */
static dd_view_u8 exif_block(uint32_t orientation)
{
	lft_buf b = lft_builder();

	lft_put(&b, lft_lit("Exif\0\0", 6));
	lft_put_text(&b, "II");
	lft_put_le16(&b, 42);
	lft_put_le32(&b, 8);
	lft_put_le16(&b, 1);
	if (orientation != 0)
	{
		lft_put_le16(&b, 0x0112);
		lft_put_le16(&b, 3);
		lft_put_le32(&b, 1);
		lft_put_le16(&b, orientation);
		lft_put_le16(&b, 0);
	}
	else
	{
		lft_put_le16(&b, 0x010F);
		lft_put_le16(&b, 2);
		lft_put_le32(&b, 4);
		lft_put_text(&b, "ACME");
	}
	lft_put_le32(&b, 0);
	return lft_buf_view(&b);
}

static void native_jpeg_preserves_grayscale_samples_and_the_native_thumbnail_rule(dd_test* t)
{
	static const uint8_t not_jpeg[] = {'R', 'I', 'F', 'F', 4, 0, 0, 0, 'W', 'E', 'B', 'P'};
	lfj_spec spec = lfj_spec_default();
	lf_document_options options = lf_document_options_default();
	lfp_capture sink;
	lfp_capture thumbnail;
	lfp_capture invalid;
	lf_document_outcome outcome;
	dd_error error;
	int32_t x;
	int32_t y;
	bool same = true;

	lft_begin(t);
	spec.components = 1;
	spec.predictor = 1;
	spec.width = 7;
	spec.height = 5;
	lfp_capture_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode_document(t, encode_spec(t, &spec), LF_IMAGE_FORMAT_JPEG, NULL, &sink, &outcome, &error));
	if (DD_EXPECT(t, sink.frame_count == 1))
	{
		const lfp_captured_frame* f = &sink.frames[0];
		DD_EXPECT(t, f->frame.storage == LF_DOCUMENT_STORAGE_GRAY8);
		DD_EXPECT_EQ_U64(t, 8, f->stride);
		for (y = 0; y < spec.height; ++y)
		{
			for (x = 0; x < spec.width; ++x)
			{
				same = same && f->pixels[(size_t)y * f->stride + (size_t)x] == lfj_sample_at(&spec, x, y, 0);
			}
		}
		DD_EXPECT(t, same);
	}
	lfp_capture_free(&sink);

	spec = lfj_spec_default();
	options.thumbnail_width = 8;
	options.thumbnail_height = 8;
	lfp_capture_init(&thumbnail, t);
	DD_EXPECT_OK(t, lfp_decode_document(t, encode_spec(t, &spec), LF_IMAGE_FORMAT_JPEG, &options, &thumbnail, &outcome,
	                                    &error));
	DD_EXPECT(t, outcome.info.width == 37 && outcome.info.height == 23);
	DD_EXPECT(t, thumbnail.frame_count == 1 && thumbnail.frames[0].frame.width == 19 &&
	                 thumbnail.frames[0].frame.height == 12);
	lfp_capture_free(&thumbnail);

	lfp_capture_init(&invalid, t);
	memset(&error, 0, sizeof error);
	DD_EXPECT(t, lfp_decode_document(t, dd_view_u8_make(not_jpeg, sizeof not_jpeg), LF_IMAGE_FORMAT_JPEG, NULL,
	                                 &invalid, &outcome, &error) != DD_OK);
	DD_EXPECT(t, error.text[0] != '\0');
	DD_EXPECT_EQ_U64(t, 0, invalid.frame_count);
	lfp_capture_free(&invalid);
	lft_end(t);
}

/* Sampling factors the cases go through: 4:2:0, 4:2:2 and 4:4:4. */
static const int32_t sampling[3][2] = {{2, 2}, {2, 1}, {1, 1}};

static void jpeg_decodes_to_bgrx_as_libjpeg_turbo_writes_it_at_every_reduction_and_both_chroma_filters(dd_test* t)
{
	static const uint32_t targets[5][3] = {{0, 0, 1}, {150, 78, 2}, {75, 39, 4}, {37, 19, 8}, {151, 1, 1}};
	size_t f;
	size_t k;
	uint32_t smooth;

	lft_begin(t);
	for (f = 0; f < 3; ++f)
	{
		lfj_spec s = lfj_spec_default();
		dd_view_u8 file;

		s.width = 301;
		s.height = 157;
		s.h_samp = sampling[f][0];
		s.v_samp = sampling[f][1];
		file = encode_spec(t, &s);

		for (k = 0; k < 5; ++k)
		{
			const uint32_t scale = targets[k][2];
			for (smooth = 0; smooth < 2; ++smooth)
			{
				lf_decode_options o = lf_decode_options_default();
				lfp_sink sink;
				lf_decode_outcome outcome;
				dd_error error;
				lfj_reference ref;

				o.target_width = targets[k][0];
				o.target_height = targets[k][1];
				o.smooth_chroma = smooth == 1;
				jpeg_sink_init(&sink, t);
				DD_EXPECT_OK(t, lfp_decode(t, file, &o, &sink, &outcome, &error));
				DD_EXPECT(t, !outcome.truncated);
				DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, outcome.frame.format);
				DD_EXPECT_EQ_U64(t, scale, outcome.frame.scale_denominator);
				DD_EXPECT_EQ_U64(t, 301, outcome.frame.source_width);
				DD_EXPECT_EQ_U64(t, (301u + scale - 1) / scale, outcome.frame.width);
				DD_EXPECT_EQ_U64(t, (157u + scale - 1) / scale, outcome.frame.height);
				DD_EXPECT_EQ_U64(t, 0, outcome.frame.working_bytes);
				DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT, outcome.frame.orientation);
				if (reference_of(t, file, LFJ_SPACE_BGRX, scale, smooth == 1, false, &ref))
				{
					DD_EXPECT(t, same_as_reference(&sink, &ref));
					lfj_reference_free(&ref);
				}
				DD_EXPECT(t, lfp_sink_padding_untouched(&sink));
				lfp_sink_free(&sink);
			}
		}
	}
	lft_end(t);
}

static void jpeg_fitted_within_a_target_is_reduced_as_far_as_its_fitted_size_allows(dd_test* t)
{
	/* Fitted within 150 by 150 the picture is 150 by 78, which half its size covers; covering 150 by 150 takes it
	   whole. A target with a zero edge reduces as it would unfitted. */
	static const uint32_t cases[4][4] = {{0, 150, 150, 1}, {1, 150, 150, 2}, {1, 400, 400, 1}, {1, 75, 0, 4}};
	lfj_spec s = lfj_spec_default();
	dd_view_u8 file;
	size_t k;

	lft_begin(t);
	s.width = 301;
	s.height = 157;
	file = encode_spec(t, &s);
	for (k = 0; k < 4; ++k)
	{
		lf_decode_options o = lf_decode_options_default();
		lfp_sink sink;
		lf_decode_outcome outcome;
		dd_error error;

		o.fit_within_target = cases[k][0] == 1;
		o.target_width = cases[k][1];
		o.target_height = cases[k][2];
		jpeg_sink_init(&sink, t);
		DD_EXPECT_OK(t, lfp_decode(t, file, &o, &sink, &outcome, &error));
		DD_EXPECT_EQ_U64(t, cases[k][3], outcome.frame.scale_denominator);
		DD_EXPECT_EQ_U64(t, (301u + cases[k][3] - 1) / cases[k][3], outcome.frame.width);
		lfp_sink_free(&sink);
	}
	lft_end(t);
}

/* What the sink's NV12 holds against libjpeg-turbo's raw planes: the luma the same, and each chroma pair the samples
   under its 2 by 2 luma block, averaged - as far as the raw read holding the block's first luma row reaches, since each
   read returns one iMCU row and the next may not exist yet. */
static void check_nv12_against_planes(dd_test* t, const lfp_sink* sink, const lfj_reference* ref, uint32_t width,
                                      uint32_t height)
{
	const uint32_t tx = 2 * ref->chroma_width / ref->width > 1 ? 2 * ref->chroma_width / ref->width : 1;
	const uint32_t ty = 2 * ref->chroma_height / ref->height > 1 ? 2 * ref->chroma_height / ref->height : 1;
	const uint32_t chroma_rows_per_read = ref->rows_per_read * ty / 2;
	bool luma_same = true;
	bool chroma_same = true;
	size_t y;
	size_t x;
	size_t c;

	for (y = 0; y < height; ++y)
	{
		luma_same = luma_same && memcmp(lfp_sink_row(sink, y), lfj_reference_plane_row(ref, 0, y), width) == 0;
	}
	DD_EXPECT(t, luma_same);
	if (!DD_EXPECT(t, chroma_rows_per_read != 0))
	{
		return;
	}

	for (y = 0; y < height / 2; ++y)
	{
		const uint8_t* pair = lfp_sink_row(sink, height + y);
		for (x = 0; x < width / 2; ++x)
		{
			for (c = 1; c <= 2; ++c)
			{
				const size_t first = y * ty;
				const size_t read_end = (first / chroma_rows_per_read + 1) * chroma_rows_per_read;
				const size_t rows = ty < read_end - first ? ty : read_end - first;
				uint32_t sum = 0;
				uint32_t n;
				size_t sy;
				size_t sx;

				for (sy = 0; sy < rows; ++sy)
				{
					for (sx = 0; sx < tx; ++sx)
					{
						sum += lfj_reference_plane_row(ref, c, first + sy)[x * tx + sx];
					}
				}
				n = tx * (uint32_t)rows;
				chroma_same = chroma_same && pair[x * 2 + (c - 1)] == (sum + n / 2) / n;
			}
		}
	}
	DD_EXPECT(t, chroma_same);
}

static void jpeg_decodes_to_nv12_from_libjpeg_turbos_own_planes_averaging_chroma_it_holds_at_full_size(dd_test* t)
{
	static const uint32_t scales[3] = {1, 2, 8};
	lfj_spec gray = lfj_spec_default();
	lf_decode_options o = lf_decode_options_default();
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;
	size_t f;
	size_t k;

	lft_begin(t);
	for (f = 0; f < 3; ++f)
	{
		lfj_spec s = lfj_spec_default();
		dd_view_u8 file;

		s.width = 41;
		s.height = 27;
		s.h_samp = sampling[f][0];
		s.v_samp = sampling[f][1];
		file = encode_spec(t, &s);

		for (k = 0; k < 3; ++k)
		{
			const uint32_t scale = scales[k];
			lfj_reference ref;

			o = lf_decode_options_default();
			o.allow_nv12 = true;
			o.target_width = scale == 1 ? 0 : 41 / scale;
			o.target_height = scale == 1 ? 0 : 27 / scale;
			jpeg_sink_init(&sink, t);
			DD_EXPECT_OK(t, lfp_decode(t, file, &o, &sink, &outcome, &error));
			DD_EXPECT_EQ_U64(t, DD_PIXEL_NV12, outcome.frame.format);
			DD_EXPECT_EQ_U64(t, scale, outcome.frame.scale_denominator);

			if (reference_of(t, file, LFJ_SPACE_YCBCR, scale, false, true, &ref))
			{
				const uint32_t width = ref.width & ~1u;
				const uint32_t height = ref.height & ~1u;

				DD_EXPECT_EQ_U64(t, width, outcome.frame.width);
				DD_EXPECT_EQ_U64(t, height, outcome.frame.height);
				if (sink.memory != NULL && outcome.frame.width == width && outcome.frame.height == height)
				{
					check_nv12_against_planes(t, &sink, &ref, width, height);
				}
				lfj_reference_free(&ref);
			}
			DD_EXPECT(t, lfp_sink_padding_untouched(&sink));
			lfp_sink_free(&sink);
		}
	}

	/* Gray has no chroma to hand over: it decodes as BGRX. */
	gray.components = 1;
	o = lf_decode_options_default();
	o.allow_nv12 = true;
	jpeg_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, encode_spec(t, &gray), &o, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, outcome.frame.format);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void jpeg_whose_profile_is_not_srgbs_comes_mapped_to_srgb_as_bgrx_when_asked(dd_test* t)
{
	lfj_spec s = lfj_spec_default();
	lf_decode_options mapping = lf_decode_options_default();
	lf_decode_options nv12 = lf_decode_options_default();
	dd_view_u8 file;
	lfp_sink mapped;
	lfp_sink plain;
	lfp_sink unmapped;
	lfp_sink srgb;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	s.icc = lft_icc_display_p3();
	file = encode_spec(t, &s);

	mapping.allow_nv12 = true;
	mapping.map_to_srgb = true;
	jpeg_sink_init(&mapped, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, &mapping, &mapped, &outcome, &error));
	DD_EXPECT(t, outcome.frame.profile_mapped);
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, outcome.frame.format);

	/* libjpeg-turbo's own decode, mapped. */
	jpeg_sink_init(&plain, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &plain, &outcome, &error));
	if (plain.memory != NULL)
	{
		const dd_image_view written = lf_frame_info_view(&plain.frame, lfp_sink_slice(&plain));
		DD_EXPECT_OK(t, lf_map_icc_to_srgb(&written, s.icc, lft_scratch(), lfp_sink_slice(&plain), NULL));
	}
	DD_EXPECT_BYTES(t, lfp_sink_bytes(&mapped), lfp_sink_bytes(&plain));

	/* NV12 as before without the option, or for a profile that is sRGB's. */
	nv12.allow_nv12 = true;
	jpeg_sink_init(&unmapped, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, &nv12, &unmapped, &outcome, &error));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_NV12, outcome.frame.format);

	s.icc = lft_icc_srgb_parametric();
	jpeg_sink_init(&srgb, t);
	DD_EXPECT_OK(t, lfp_decode(t, encode_spec(t, &s), &mapping, &srgb, &outcome, &error));
	DD_EXPECT(t, outcome.frame.format == DD_PIXEL_NV12 && !outcome.frame.profile_mapped);

	lfp_sink_free(&srgb);
	lfp_sink_free(&unmapped);
	lfp_sink_free(&plain);
	lfp_sink_free(&mapped);
	lft_end(t);
}

/* A CMYK sample as ink: Adobe's files store it inverted. */
static uint32_t ink(bool adobe, uint32_t value)
{
	return adobe ? value : 255 - value;
}

static void gray_adobe_cmyk_and_plain_cmyk_jpegs_convert_to_bgrx(dd_test* t)
{
	lfj_spec gray = lfj_spec_default();
	dd_view_u8 gray_file;
	lfp_sink g;
	lf_decode_outcome outcome;
	dd_error error;
	lfj_reference ref;
	uint32_t pass;
	size_t y;
	size_t x;

	lft_begin(t);
	gray.components = 1;
	gray_file = encode_spec(t, &gray);
	jpeg_sink_init(&g, t);
	DD_EXPECT_OK(t, lfp_decode(t, gray_file, NULL, &g, &outcome, &error));
	if (g.memory != NULL && reference_of(t, gray_file, LFJ_SPACE_GRAY, 1, true, false, &ref))
	{
		bool same = true;
		for (y = 0; y < ref.height; ++y)
		{
			for (x = 0; x < ref.width; ++x)
			{
				const uint32_t v = lfj_reference_at(&ref, y, x);
				const uint8_t* p = lfp_sink_row(&g, y) + x * 4;
				same = same && p[0] == v && p[1] == v && p[2] == v && p[3] == 0xFF;
			}
		}
		DD_EXPECT(t, same);
		lfj_reference_free(&ref);
	}
	lfp_sink_free(&g);

	for (pass = 0; pass < 2; ++pass)
	{
		const bool adobe = pass == 0;
		lfj_spec cmyk = lfj_spec_default();
		dd_view_u8 file;
		lfp_sink sink;

		cmyk.components = 4;
		cmyk.adobe = adobe;
		file = encode_spec(t, &cmyk);
		jpeg_sink_init(&sink, t);
		DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &sink, &outcome, &error));
		if (sink.memory != NULL && reference_of(t, file, LFJ_SPACE_CMYK, 1, true, false, &ref))
		{
			bool same = true;
			DD_EXPECT(t, ref.adobe == adobe);
			for (y = 0; y < ref.height; ++y)
			{
				for (x = 0; x < ref.width; ++x)
				{
					const uint32_t c = ink(adobe, lfj_reference_at(&ref, y, x * 4));
					const uint32_t m = ink(adobe, lfj_reference_at(&ref, y, x * 4 + 1));
					const uint32_t ye = ink(adobe, lfj_reference_at(&ref, y, x * 4 + 2));
					const uint32_t k = ink(adobe, lfj_reference_at(&ref, y, x * 4 + 3));
					const uint8_t* p = lfp_sink_row(&sink, y) + x * 4;
					same = same && p[2] == (c * k + 127) / 255 && p[1] == (m * k + 127) / 255 &&
					       p[0] == (ye * k + 127) / 255 && p[3] == 0;
				}
			}
			DD_EXPECT(t, same);
			lfj_reference_free(&ref);
		}
		lfp_sink_free(&sink);
	}
	lft_end(t);
}

static void jpeg_12_and_16_bit_scale_to_8_bits_and_a_progressive_one_reports_what_it_buffers(dd_test* t)
{
	static const int32_t cases[4][3] = {{12, 0, 3}, {12, 1, 1}, {16, 1, 3}, {16, 1, 1}};
	lfj_spec progressive = lfj_spec_default();
	dd_view_u8 file;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;
	size_t k;

	lft_begin(t);
	for (k = 0; k < 4; ++k)
	{
		lfj_spec s = lfj_spec_default();
		const int32_t components = cases[k][2];
		lfj_reference ref;

		s.precision = cases[k][0];
		s.predictor = cases[k][1];
		s.components = components;
		file = encode_spec(t, &s);
		jpeg_sink_init(&sink, t);
		DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &sink, &outcome, &error));
		if (sink.memory != NULL &&
		    reference_of(t, file, components == 1 ? LFJ_SPACE_GRAY : LFJ_SPACE_BGRX, 1, true, false, &ref))
		{
			const uint32_t top = (1u << (uint32_t)s.precision) - 1u;
			bool same = true;
			size_t y;
			size_t x;
			size_t i;

			for (y = 0; y < ref.height; ++y)
			{
				for (x = 0; x < ref.width; ++x)
				{
					const uint8_t* p = lfp_sink_row(&sink, y) + x * 4;
					if (components == 1)
					{
						const uint32_t v = (lfj_reference_at(&ref, y, x) * 255u + top / 2u) / top;
						same = same && p[0] == v && p[1] == v && p[2] == v && p[3] == 0xFF;
					}
					else
					{
						for (i = 0; i < 4; ++i)
						{
							same = same && p[i] == (lfj_reference_at(&ref, y, x * 4 + i) * 255u + top / 2u) / top;
						}
					}
				}
			}
			DD_EXPECT(t, same);
			lfj_reference_free(&ref);
		}
		lfp_sink_free(&sink);
	}

	progressive.progressive = true;
	file = encode_spec(t, &progressive);
	jpeg_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &sink, &outcome, &error));
	DD_EXPECT(t, outcome.frame.working_bytes > 0);
	DD_EXPECT(t, decodes_as_reference(t, file, &sink));
	lfp_sink_free(&sink);
	lft_end(t);
}

/* The orientation a decode of the spec reports. */
static uint32_t orientation_of(dd_test* t, const lfj_spec* s)
{
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	jpeg_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, encode_spec(t, s), NULL, &sink, &outcome, &error));
	lfp_sink_free(&sink);
	return (uint32_t)outcome.frame.orientation;
}

static void jpeg_orientation_is_its_last_exif_blocks_as_stored(dd_test* t)
{
	lfj_spec s = lfj_spec_default();
	dd_view_u8 blocks[2];

	lft_begin(t);
	blocks[0] = exif_block(6);
	s.app1 = blocks;
	s.app1_count = 1;
	DD_EXPECT_EQ_U64(t, 6, orientation_of(t, &s));

	blocks[1] = exif_block(3);
	s.app1_count = 2;
	DD_EXPECT_EQ_U64(t, 3, orientation_of(t, &s));

	/* A later block without the tag sets the orientation back to 1. */
	blocks[0] = exif_block(8);
	blocks[1] = exif_block(0);
	DD_EXPECT_EQ_U64(t, 1, orientation_of(t, &s));
	lft_end(t);
}

static void jpeg_sink_is_shown_the_exif_block_its_orientation_comes_from_and_only_the_sink(dd_test* t)
{
	lfj_spec s = lfj_spec_default();
	dd_view_u8 blocks[3];
	dd_view_u8 last;
	lfp_sink sink;
	lfp_sink none;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	blocks[0] = exif_block(6);
	blocks[1] = exif_block(3);
	blocks[2] = lft_lit("http://ns.adobe.com/xap/1.0/\0<x:xmpmeta/>", 41);
	s.app1 = blocks;
	s.app1_count = 3;
	last = blocks[1];
	jpeg_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, encode_spec(t, &s), NULL, &sink, &outcome, &error));
	DD_EXPECT(t, sink.exif_len != SIZE_MAX);
	if (sink.exif_len != SIZE_MAX)
	{
		DD_EXPECT_BYTES(t, lft_from(last, 6), dd_view_u8_make(sink.exif, sink.exif_len));
	}
	/* What the decode did is a record: it holds no EXIF. */
	DD_EXPECT(t, outcome.frame.exif.len == 0);
	DD_EXPECT(t, !lft_contains(dd_view_u8_make((const uint8_t*)&outcome, sizeof outcome), lft_from(last, 6)));
	lfp_sink_free(&sink);

	s.app1_count = 0;
	jpeg_sink_init(&none, t);
	DD_EXPECT_OK(t, lfp_decode(t, encode_spec(t, &s), NULL, &none, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 0, none.exif_len);
	lfp_sink_free(&none);
	lft_end(t);
}

static void jpeg_cut_short_decodes_as_far_as_its_data_goes_or_says_why_not(dd_test* t)
{
	lfj_spec s = lfj_spec_default();
	lfj_spec p = lfj_spec_default();
	dd_view_u8 file;
	dd_view_u8 progressive;
	dd_slice_u8 corrupt;
	lfj_reference whole;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;
	size_t i;

	lft_begin(t);
	s.width = 64;
	s.height = 64;
	file = encode_spec(t, &s);

	/* Cut in the scan: the rows before the cut are as they were. */
	jpeg_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, lft_cut(file, file.len * 2 / 3), NULL, &sink, &outcome, &error));
	DD_EXPECT(t, outcome.truncated);
	if (sink.memory != NULL && reference_of(t, file, LFJ_SPACE_BGRX, 1, true, false, &whole))
	{
		bool same = true;
		for (i = 0; i < (size_t)4 * whole.width; ++i)
		{
			same = same && lfp_sink_row(&sink, 0)[i] == lfj_reference_at(&whole, 0, i);
		}
		DD_EXPECT(t, same);
		lfj_reference_free(&whole);
	}
	lfp_sink_free(&sink);

	/* Cut in the header. */
	jpeg_sink_init(&sink, t);
	memset(&error, 0, sizeof error);
	DD_EXPECT(t, lfp_decode(t, lft_cut(file, 30), NULL, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT(t, outcome.truncated);
	DD_EXPECT(t, error.text[0] != '\0');
	DD_EXPECT_EQ_U64(t, 0, sink.calls);
	lfp_sink_free(&sink);

	/* A progressive file buffers every scan before its first row, so cut short it has none. */
	p.progressive = true;
	progressive = encode_spec(t, &p);
	jpeg_sink_init(&sink, t);
	DD_EXPECT(t, lfp_decode(t, lft_cut(progressive, progressive.len / 2), NULL, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT(t, outcome.truncated);
	lfp_sink_free(&sink);

	/* Corrupt data is an error, which comes back as a status. */
	corrupt = lft_dup(file);
	for (i = 2; i < 40 && i < corrupt.len; ++i)
	{
		corrupt.p[i] = 0xFF;
	}
	jpeg_sink_init(&sink, t);
	DD_EXPECT(t, lfp_decode(t, lft_view(corrupt), NULL, &sink, &outcome, &error) != DD_OK);
	lfp_sink_free(&sink);
	lft_end(t);
}

/* libjpeg meets a marker it does not expect after the last row only when the decompression is finished, and its error
   leaves libjpeg there: the rows decoded before it are kept, and the decoder is whole for the next file. */
static void jpeg_with_a_stray_marker_after_its_last_row_keeps_every_row_and_the_decoder_carries_on(dd_test* t)
{
	lfj_spec s = lfj_spec_default();
	dd_view_u8 file;
	dd_view_u8 stray;
	lfp_sink sink;
	lfp_sink next;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	s.width = 64;
	s.height = 64;
	file = encode_spec(t, &s);
	DD_EXPECT(t, file.len > 2);
	stray = lft_cat(3, lft_cut(file, file.len - 2), lft_u8s(2, 0xFF, 0x02), lft_from(file, file.len - 2));

	jpeg_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, stray, NULL, &sink, &outcome, &error));
	DD_EXPECT(t, decodes_as_reference(t, file, &sink));
	lfp_sink_free(&sink);

	jpeg_sink_init(&next, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &next, &outcome, &error));
	DD_EXPECT(t, decodes_as_reference(t, file, &next));
	lfp_sink_free(&next);
	lft_end(t);
}

/* A decode of the file by a decoder that keeps its state between images. */
static dd_status decode_with(dd_test* t, lf_decoder* decoder, dd_view_u8 file, lfp_sink* sink,
                             lf_decode_outcome* outcome)
{
	const lf_image_sink table = lfp_sink_table(sink);
	lft_file input;
	dd_error error;

	lft_file_init(&input, file);
	return lf_decoder_decode(decoder, &input.reader, NULL, t->alloc, NULL, &table, outcome, &error);
}

static void jpeg_decode_refused_or_cancelled_when_the_sink_says_so_and_a_decoder_carries_on_after(dd_test* t)
{
	lfj_spec s = lfj_spec_default();
	lfj_spec plain = lfj_spec_default();
	dd_view_u8 blocks[1];
	dd_view_u8 file;
	dd_view_u8 plain_file;
	lf_decoder* decoder = NULL;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	s.width = 64;
	s.height = 64;
	blocks[0] = exif_block(6);
	s.app1 = blocks;
	s.app1_count = 1;
	file = encode_spec(t, &s);

	jpeg_sink_init(&sink, t);
	sink.refuse = true;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_REFUSED, lfp_decode(t, file, NULL, &sink, &outcome, &error));
	DD_EXPECT(t, error.text[0] == '\0');
	lfp_sink_free(&sink);

	jpeg_sink_init(&sink, t);
	sink.cancel_after = 1;
	DD_EXPECT_STATUS(t, DD_CANCELLED, lfp_decode(t, file, NULL, &sink, &outcome, &error));
	lfp_sink_free(&sink);

	/* One decoder through a refusal, a corrupt file and a file without EXIF: each as if alone. */
	if (DD_EXPECT_OK(t, lf_decoder_create(t->alloc, &decoder)))
	{
		jpeg_sink_init(&sink, t);
		sink.refuse = true;
		DD_EXPECT_STATUS(t, DD_REFUSED, decode_with(t, decoder, file, &sink, &outcome));
		lfp_sink_free(&sink);

		jpeg_sink_init(&sink, t);
		DD_EXPECT(t, decode_with(t, decoder, lft_cut(file, 25), &sink, &outcome) != DD_OK);
		lfp_sink_free(&sink);

		plain_file = encode_spec(t, &plain);
		jpeg_sink_init(&sink, t);
		DD_EXPECT_OK(t, decode_with(t, decoder, plain_file, &sink, &outcome));
		DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT, outcome.frame.orientation);
		DD_EXPECT(t, decodes_as_reference(t, plain_file, &sink));
		lfp_sink_free(&sink);
		lf_decoder_destroy(decoder, t->alloc);
	}
	lft_end(t);
}

static void jpeg_read_through_a_stream_decodes_as_one_read_from_memory(dd_test* t)
{
	lfj_spec s = lfj_spec_default();
	dd_view_u8 file;
	size_t sizes[2];
	size_t k;

	lft_begin(t);
	s.width = 333;
	s.height = 211;
	s.progressive = true;
	file = encode_spec(t, &s);
	sizes[0] = file.len;
	sizes[1] = file.len * 3 / 4;
	for (k = 0; k < 2; ++k)
	{
		const dd_view_u8 part = lft_cut(file, sizes[k]);
		lfp_sink from_memory;
		lfp_sink from_stream;
		lf_decode_outcome memory_outcome;
		lf_decode_outcome stream_outcome;
		lft_file source;
		lfp_blocked_reader blocked;
		dd_error error;
		dd_status memory_status;
		dd_status stream_status;

		jpeg_sink_init(&from_memory, t);
		memory_status = lfp_decode(t, part, NULL, &from_memory, &memory_outcome, &error);

		/* The reader hands the file over at most 4096 bytes at a time, as a reader over a stream does. */
		lft_file_init(&source, part);
		lfp_blocked_reader_init(&blocked, &source.reader, 4096);
		jpeg_sink_init(&from_stream, t);
		stream_status = lfp_decode_reader(t, &blocked.reader, NULL, &from_stream, &stream_outcome, &error);

		DD_EXPECT_STATUS(t, memory_status, stream_status);
		DD_EXPECT(t, memory_outcome.truncated == stream_outcome.truncated);
		DD_EXPECT_BYTES(t, lfp_sink_bytes(&from_memory), lfp_sink_bytes(&from_stream));
		lfp_sink_free(&from_stream);
		lfp_sink_free(&from_memory);
	}
	lft_end(t);
}

static const dd_test_case jpeg_decode_cases[] = {
	{"native_jpeg_preserves_grayscale_samples_and_the_native_thumbnail_rule",
     native_jpeg_preserves_grayscale_samples_and_the_native_thumbnail_rule},
	{"jpeg_decodes_to_bgrx_as_libjpeg_turbo_writes_it_at_every_reduction_and_both_chroma_filters",
     jpeg_decodes_to_bgrx_as_libjpeg_turbo_writes_it_at_every_reduction_and_both_chroma_filters},
	{"jpeg_fitted_within_a_target_is_reduced_as_far_as_its_fitted_size_allows",
     jpeg_fitted_within_a_target_is_reduced_as_far_as_its_fitted_size_allows},
	{"jpeg_decodes_to_nv12_from_libjpeg_turbos_own_planes_averaging_chroma_it_holds_at_full_size",
     jpeg_decodes_to_nv12_from_libjpeg_turbos_own_planes_averaging_chroma_it_holds_at_full_size},
	{"jpeg_whose_profile_is_not_srgbs_comes_mapped_to_srgb_as_bgrx_when_asked",
     jpeg_whose_profile_is_not_srgbs_comes_mapped_to_srgb_as_bgrx_when_asked},
	{"gray_adobe_cmyk_and_plain_cmyk_jpegs_convert_to_bgrx", gray_adobe_cmyk_and_plain_cmyk_jpegs_convert_to_bgrx},
	{"jpeg_12_and_16_bit_scale_to_8_bits_and_a_progressive_one_reports_what_it_buffers",
     jpeg_12_and_16_bit_scale_to_8_bits_and_a_progressive_one_reports_what_it_buffers},
	{"jpeg_orientation_is_its_last_exif_blocks_as_stored", jpeg_orientation_is_its_last_exif_blocks_as_stored},
	{"jpeg_sink_is_shown_the_exif_block_its_orientation_comes_from_and_only_the_sink",
     jpeg_sink_is_shown_the_exif_block_its_orientation_comes_from_and_only_the_sink},
	{"jpeg_cut_short_decodes_as_far_as_its_data_goes_or_says_why_not",
     jpeg_cut_short_decodes_as_far_as_its_data_goes_or_says_why_not},
	{"jpeg_with_a_stray_marker_after_its_last_row_keeps_every_row_and_the_decoder_carries_on",
     jpeg_with_a_stray_marker_after_its_last_row_keeps_every_row_and_the_decoder_carries_on},
	{"jpeg_decode_refused_or_cancelled_when_the_sink_says_so_and_a_decoder_carries_on_after",
     jpeg_decode_refused_or_cancelled_when_the_sink_says_so_and_a_decoder_carries_on_after},
	{"jpeg_read_through_a_stream_decodes_as_one_read_from_memory",
     jpeg_read_through_a_stream_decodes_as_one_read_from_memory},
};

const dd_test_suite lf_jpeg_decode_suite = {"jpeg_decode", jpeg_decode_cases,
                                            sizeof jpeg_decode_cases / sizeof jpeg_decode_cases[0]};
