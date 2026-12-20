// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding JPEG XLs: losslessly, alpha and all, at any size, sixteen bits a channel; lossily, red and blue
// where they were and smaller at a lower quality; the EXIF and XMP in boxes of their own, the EXIF turned as the
// codestream is; an ICC profile kept, and sRGB written in place of one libjxl refuses; an HDR picture's colour encoding
// and peak, read back by the scan's listing and a decode that keeps HDR; and what the encoder refuses. Built only with
// libjxl.

#include "jxl_reference.h"
#include "lf_encode_support.h"
#include "lf_pixels_support.h"
#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"
#include "libfiles/hdr.h"

#include <math.h>
#include <string.h>

static void jxl_of(dd_test* t, const lfe_picture* p, dd_orientation orientation, const lf_embedded_metadata* metadata,
                   const lf_jxl_options* options, lfe_encoded* out)
{
	const dd_image_view view = lfe_view(p, orientation);

	lfe_encode_jxl(t, &view, metadata, options, out);
}

static lf_jxl_options lossless_options(void)
{
	lf_jxl_options options = lf_jxl_options_default();

	options.lossless = true;
	return options;
}

static void jxl_encodes_losslessly_alpha_and_all(dd_test* t)
{
	const lf_jxl_options options = lossless_options();
	lfe_picture p;
	lfe_encoded jxl;
	lfp_sink sink;
	lf_decode_outcome outcome;
	uint32_t alpha_differs = 0;
	uint32_t x;
	uint32_t y;

	lft_begin(t);
	p = lfe_gradient(24, 12, DD_PIXEL_BGRA8);
	jxl_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &options, &jxl);
	DD_EXPECT(t, jxl.data.len != 0);
	DD_EXPECT_EQ_U64(t, 0, jxl.notes.count);
	DD_EXPECT_OK(t, lfe_decode(t, jxl.data, NULL, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRA8, sink.frame.format);
	DD_EXPECT_EQ_U64(t, 0, lfe_largest_difference(&p, &sink));
	for (y = 0; y < p.height && sink.memory != NULL; ++y)
	{
		for (x = 0; x < p.width; ++x)
		{
			alpha_differs += p.pixels.p[(size_t)y * p.stride + (size_t)4 * x + 3] !=
			                         lfp_sink_row(&sink, y)[(size_t)4 * x + 3]
			                     ? 1u
			                     : 0u;
		}
	}
	DD_EXPECT_EQ_U64(t, 0, alpha_differs);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void jxl_encodes_a_single_pixel_and_an_odd_size_row_padding_and_all(dd_test* t)
{
	static const uint32_t sizes[2][2] = {{1, 1}, {7, 3}};
	const lf_jxl_options options = lossless_options();
	size_t k;

	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		const lfe_picture p = lfe_gradient(sizes[k][0], sizes[k][1], DD_PIXEL_BGRA8);
		lfe_encoded jxl;
		lfp_sink sink;
		lf_decode_outcome outcome;

		jxl_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &options, &jxl);
		DD_EXPECT(t, jxl.data.len != 0);
		DD_EXPECT_OK(t, lfe_decode(t, jxl.data, NULL, &sink, &outcome));
		DD_EXPECT_EQ_U64(t, p.width, sink.frame.width);
		DD_EXPECT_EQ_U64(t, p.height, sink.frame.height);
		DD_EXPECT_EQ_U64(t, 0, lfe_largest_difference(&p, &sink));
		lfp_sink_free(&sink);
	}
	lft_end(t);
}

static void jxl_encodes_lossily_red_and_blue_where_they_were_smaller_at_a_lower_quality(dd_test* t)
{
	lf_jxl_options fine_options = lf_jxl_options_default();
	lf_jxl_options coarse_options = lf_jxl_options_default();
	lf_jxl_options top = lf_jxl_options_default();
	lfe_picture p;
	lfe_encoded fine;
	lfe_encoded coarse;
	lfe_encoded highest;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	p = lfe_gradient(128, 96, DD_PIXEL_BGRX8);
	fine_options.quality = 95;
	coarse_options.quality = 30;
	jxl_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &fine_options, &fine);
	jxl_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &coarse_options, &coarse);
	DD_EXPECT_EQ_U64(t, 0, fine.notes.count);

	DD_EXPECT_OK(t, lfe_decode(t, fine.data, NULL, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, sink.frame.format);
	/* Red and blue swapped would differ by around fifty on average. */
	DD_EXPECT(t, lfe_mean_difference(&p, &sink) < 4.0);
	DD_EXPECT(t, coarse.data.len != 0);
	DD_EXPECT(t, coarse.data.len < fine.data.len);
	lfp_sink_free(&sink);

	/* Quality 100 stays lossy, where libjxl alone would read its distance of 0 as lossless and refuse it for an image
	   whose profile is not kept. */
	top.quality = 100;
	jxl_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &top, &highest);
	DD_EXPECT(t, highest.data.len != 0);
	lft_end(t);
}

static void jxl_boxes_its_exif_and_xmp_the_exif_turned_as_the_codestream_is(dd_test* t)
{
	const lf_jxl_options options = lf_jxl_options_default();
	lf_embedded_metadata metadata;
	lfe_picture p;
	lfe_encoded jxl;
	lfe_encoded signed_file;
	lfe_encoded bare;
	const lf_scan_parts* scanned;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	memset(&metadata, 0, sizeof metadata);
	metadata.exif = lfe_tiff_with_orientation(1);
	metadata.xmp = lft_str("<x:xmpmeta/>");
	p = lfe_gradient(16, 16, DD_PIXEL_BGRX8);
	jxl_of(t, &p, DD_ORIENTATION_RIGHT_TOP, &metadata, &options, &jxl);
	DD_EXPECT(t, jxl.data.len != 0);
	DD_EXPECT(t, lfe_starts_with(jxl.data, "\0\0\0\x0CJXL \r\n\x87\n", 12));

	scanned = lft_scan_pack(t, jxl.data, NULL);
	if (DD_EXPECT(t, scanned != NULL))
	{
		DD_EXPECT(t, (scanned->record.flags & LF_SCAN_SUCCESS) != 0);
		DD_EXPECT(t, (scanned->record.flags & LF_SCAN_HAS_ORIENTATION) != 0 && scanned->record.orientation == 6);
		DD_EXPECT_BYTES(t, lfe_tiff_with_orientation(6), lf_scan_parts_bytes(scanned, LF_PART_EXIF));
		DD_EXPECT_BYTES(t, metadata.xmp, lf_scan_parts_bytes(scanned, LF_PART_XMP));
	}
	DD_EXPECT_OK(t, lfe_decode(t, jxl.data, NULL, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_RIGHT_TOP, sink.frame.orientation);
	lfp_sink_free(&sink);

	/* The signature a JPEG's APP1 begins with is not part of the box. */
	metadata.exif = lft_cat(2, lft_lit("Exif\0\0", 6), lfe_tiff_with_orientation(1));
	jxl_of(t, &p, DD_ORIENTATION_BOTTOM_RIGHT, &metadata, &options, &signed_file);
	scanned = lft_scan_pack(t, signed_file.data, NULL);
	if (DD_EXPECT(t, scanned != NULL))
	{
		DD_EXPECT_BYTES(t, lfe_tiff_with_orientation(3), lf_scan_parts_bytes(scanned, LF_PART_EXIF));
	}

	/* Nothing to box: a bare codestream. */
	jxl_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &options, &bare);
	DD_EXPECT(t, bare.data.len > 2 && bare.data.p[0] == 0xFF && bare.data.p[1] == 0x0A);
	lft_end(t);
}

static void jxl_keeps_its_icc_profile_and_writes_srgb_in_place_of_one_libjxl_refuses(dd_test* t)
{
	const lf_jxl_options plain_options = lf_jxl_options_default();
	lfe_picture p;
	lfe_encoded plain;
	lft_buf srgb;
	uint32_t pass;

	lft_begin(t);
	p = lfe_gradient(16, 16, DD_PIXEL_BGRX8);

	/* The profile libjxl itself describes sRGB with, read from a JPEG XL encoded without one. */
	jxl_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &plain_options, &plain);
	srgb = lft_builder();
	DD_EXPECT(t, lfx_icc_of(plain.data, &srgb) && srgb.len != 0);

	for (pass = 0; pass < 2; ++pass)
	{
		lf_jxl_options options = lf_jxl_options_default();
		lf_embedded_metadata metadata;
		lfe_encoded kept;
		dd_view_u8 refused[2];
		size_t k;

		options.lossless = pass == 1;
		memset(&metadata, 0, sizeof metadata);
		metadata.icc = lft_buf_view(&srgb);
		jxl_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata, &options, &kept);
		DD_EXPECT(t, kept.data.len != 0);
		DD_EXPECT_EQ_U64(t, 0, kept.notes.count);

		/* A CMYK profile cannot describe RGB pixels, and these bytes are no profile at all. */
		refused[0] = lft_icc_rgb();
		refused[1] = lft_fill(64, 0x42);
		for (k = 0; k < 2; ++k)
		{
			const dd_slice_u8 cmyk = lft_dup(refused[k]);
			lfe_encoded written;
			lfp_sink sink;
			lf_decode_outcome outcome;

			if (cmyk.len >= 20)
			{
				memcpy(cmyk.p + 16, "CMYK", 4);
			}
			metadata.icc = lft_view(cmyk);
			jxl_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata, &options, &written);
			DD_EXPECT(t, written.data.len != 0);
			DD_EXPECT(t, written.notes.count != 0);
			DD_EXPECT_OK(t, lfe_decode(t, written.data, NULL, &sink, &outcome));
			lfp_sink_free(&sink);
		}
	}
	lft_end(t);
}

static void jxl_refuses_a_pixel_format_it_does_not_encode_or_no_pixels(dd_test* t)
{
	const lf_jxl_options options = lf_jxl_options_default();
	lfe_picture planes;
	lfe_picture empty;
	dd_image_view view;
	lfe_encoded refused;

	lft_begin(t);
	planes = lfe_nv12(16, 16, 128, 128);
	jxl_of(t, &planes, DD_ORIENTATION_TOP_LEFT, NULL, &options, &refused);
	DD_EXPECT(t, refused.data.len == 0);
	DD_EXPECT(t, refused.error.text[0] != '\0');

	empty = lfe_gradient(8, 8, DD_PIXEL_BGRX8);
	view = lfe_view(&empty, DD_ORIENTATION_TOP_LEFT);
	view.width = 0;
	lfe_encode_jxl(t, &view, NULL, &options, &refused);
	DD_EXPECT(t, refused.data.len == 0);
	lft_end(t);
}

static void jxl_encodes_sixteen_bits_a_channel_as_a_16_bit_jpeg_xl_losslessly(dd_test* t)
{
	static const dd_pixel_format formats[2] = {DD_PIXEL_RGBX16, DD_PIXEL_RGBA16};
	const lf_jxl_options options = lossless_options();
	lf_decode_options wide = lf_decode_options_default();
	size_t k;

	lft_begin(t);
	wide.allow_16bit = true;
	for (k = 0; k < 2; ++k)
	{
		const lfe_picture p = lfe_wide_gradient(20, 10, formats[k]);
		lfe_encoded written;
		lfp_sink sink;
		lf_decode_outcome outcome;

		jxl_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &options, &written);
		DD_EXPECT(t, written.data.len != 0);
		DD_EXPECT_OK(t, lfe_decode(t, written.data, &wide, &sink, &outcome));
		DD_EXPECT_EQ_U64(t, formats[k], sink.frame.format);
		DD_EXPECT_BYTES(t, lft_view(p.pixels), lfp_sink_bytes(&sink));
		lfp_sink_free(&sink);
	}
	lft_end(t);
}

static void jxl_writes_an_hdr_pictures_colour_encoding_and_peak_and_reads_them_back(dd_test* t)
{
	const lf_jxl_options options = lossless_options();
	const lf_chromaticities own = {0.69, 0.30, 0.20, 0.75, 0.14, 0.05, 0.3127, 0.3290};
	lf_decode_options keep = lf_decode_options_default();
	lf_hdr_description pq;
	lf_hdr_description custom;
	lf_embedded_metadata metadata;
	lfe_picture p;
	lfe_encoded written;
	lfe_encoded other;
	lfp_sink signal;
	lf_decode_outcome outcome;

	lft_begin(t);
	keep.keep_hdr = true;
	p = lfe_wide_gradient(20, 10, DD_PIXEL_RGBX16);
	memset(&pq, 0, sizeof pq);
	pq.colour_primaries = 9;
	(void)lf_chromaticities_of(9, &pq.primaries);
	pq.max_cll = 1000;
	memset(&metadata, 0, sizeof metadata);
	metadata.icc = lft_icc_rgb();
	metadata.has_hdr = true;
	metadata.hdr = pq;
	jxl_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata, &options, &written);
	DD_EXPECT(t, written.data.len != 0 && written.notes.count == 0);
	DD_EXPECT_STR(t, "BT.2020 primaries, PQ transfer (HDR)", lfe_listed(t, written.data, "Colour"));
	DD_EXPECT_STR(t, "1000 nits", lfe_listed(t, written.data, "Intensity target"));

	DD_EXPECT_OK(t, lfe_decode(t, written.data, &keep, &signal, &outcome));
	DD_EXPECT(t, !outcome.frame.tone_mapped && outcome.frame.has_hdr);
	DD_EXPECT_BYTES(t, lft_view(p.pixels), lfp_sink_bytes(&signal));
	if (outcome.frame.has_hdr)
	{
		const lf_hdr_description* hdr = &outcome.frame.hdr;
		lf_chromaticities bt2020;

		memset(&bt2020, 0, sizeof bt2020);
		DD_EXPECT(t, lf_chromaticities_of(9, &bt2020));
		DD_EXPECT(t, hdr->transfer == LF_HDR_TRANSFER_PQ && hdr->colour_primaries == 9 &&
		                 lfe_same_primaries(&hdr->primaries, &bt2020));
		/* Its peak is written as the intensity target, which the mapping takes it from. */
		DD_EXPECT(t, hdr->intensity_target == 1000.0 && lf_hdr_description_peak_nits(hdr) == 1000.0);
	}
	lfp_sink_free(&signal);

	/* HLG in Display P3, and primaries of its own. */
	custom = lfe_hlg_p3();
	custom.colour_primaries = 2;
	custom.primaries = own;
	metadata.hdr = custom;
	jxl_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata, &options, &other);
	DD_EXPECT_OK(t, lfe_decode(t, other.data, &keep, &signal, &outcome));
	DD_EXPECT(t, outcome.frame.has_hdr && outcome.frame.hdr.transfer == LF_HDR_TRANSFER_HLG);
	DD_EXPECT(t, outcome.frame.has_hdr && outcome.frame.hdr.colour_primaries == 2 &&
	                 fabs(outcome.frame.hdr.primaries.green_y - 0.75) < 1e-6);
	lfp_sink_free(&signal);
	lft_end(t);
}

static const dd_test_case encode_jxl_cases[] = {
	{"jxl_encodes_losslessly_alpha_and_all", jxl_encodes_losslessly_alpha_and_all},
	{"jxl_encodes_a_single_pixel_and_an_odd_size_row_padding_and_all",
     jxl_encodes_a_single_pixel_and_an_odd_size_row_padding_and_all},
	{"jxl_encodes_lossily_red_and_blue_where_they_were_smaller_at_a_lower_quality",
     jxl_encodes_lossily_red_and_blue_where_they_were_smaller_at_a_lower_quality},
	{"jxl_boxes_its_exif_and_xmp_the_exif_turned_as_the_codestream_is",
     jxl_boxes_its_exif_and_xmp_the_exif_turned_as_the_codestream_is},
	{"jxl_keeps_its_icc_profile_and_writes_srgb_in_place_of_one_libjxl_refuses",
     jxl_keeps_its_icc_profile_and_writes_srgb_in_place_of_one_libjxl_refuses},
	{"jxl_refuses_a_pixel_format_it_does_not_encode_or_no_pixels",
     jxl_refuses_a_pixel_format_it_does_not_encode_or_no_pixels},
	{"jxl_encodes_sixteen_bits_a_channel_as_a_16_bit_jpeg_xl_losslessly",
     jxl_encodes_sixteen_bits_a_channel_as_a_16_bit_jpeg_xl_losslessly},
	{"jxl_writes_an_hdr_pictures_colour_encoding_and_peak_and_reads_them_back",
     jxl_writes_an_hdr_pictures_colour_encoding_and_peak_and_reads_them_back},
};

const dd_test_suite lf_encode_jxl_suite = {"encode_jxl", encode_jxl_cases,
                                           sizeof encode_jxl_cases / sizeof encode_jxl_cases[0]};
