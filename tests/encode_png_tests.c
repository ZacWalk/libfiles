// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding PNGs: each pixel format a PNG takes written losslessly - BGRX and BGRA as RGB and RGBA, sixteen
// bits a channel, gray - read back by libfiles' own decoder and by walking the file's chunks; the ICC profile, XMP and
// EXIF it embeds, the orientation as an eXIf; and an HDR picture's cICP, cLLI and mDCV in place of its profile, which
// the scan's listing and a decode that keeps HDR read back. Built only with libpng.

#include "lf_encode_support.h"
#include "lf_pixels_support.h"
#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"

#include <string.h>

static dd_view_u8 png_of(dd_test* t, const lfe_picture* p, dd_orientation orientation,
                         const lf_embedded_metadata* metadata)
{
	const dd_image_view view = lfe_view(p, orientation);
	lfe_encoded out;

	lfe_encode_png(t, &view, metadata, &out);
	DD_EXPECT_OK(t, out.status);
	return out.data;
}

static void png_encodes_bgrx_as_rgb_and_bgra_as_rgba_losslessly(dd_test* t)
{
	static const dd_pixel_format formats[2] = {DD_PIXEL_BGRX8, DD_PIXEL_BGRA8};
	size_t k;

	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		const lfe_picture p = lfe_gradient(20, 10, formats[k]);
		const dd_view_u8 png = png_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL);
		const dd_view_u8 ihdr = lfe_png_chunk(png, "IHDR", 0);
		lfp_sink sink;
		lf_decode_outcome outcome;

		DD_EXPECT(t, lfe_starts_with(lft_from(png, 12), "IHDR", 4));
		DD_EXPECT(t, ihdr.len == 13 && ihdr.p[9] == (formats[k] == DD_PIXEL_BGRX8 ? 2 : 6));
		DD_EXPECT_OK(t, lfe_decode(t, png, NULL, &sink, &outcome));
		DD_EXPECT_EQ_U64(t, 0, lfe_largest_difference(&p, &sink));
		if (formats[k] == DD_PIXEL_BGRA8 && sink.memory != NULL)
		{
			bool alpha_kept = true;
			uint32_t x;
			uint32_t y;
			for (y = 0; y < p.height; ++y)
			{
				for (x = 0; x < p.width; ++x)
				{
					alpha_kept = alpha_kept && lfp_sink_row(&sink, y)[(size_t)4 * x + 3] ==
					                               p.pixels.p[(size_t)y * p.stride + (size_t)4 * x + 3];
				}
			}
			DD_EXPECT(t, alpha_kept);
		}
		lfp_sink_free(&sink);
	}
	lft_end(t);
}

static void png_encodes_sixteen_bits_a_channel_as_a_16_bit_png_losslessly(dd_test* t)
{
	static const dd_pixel_format formats[2] = {DD_PIXEL_RGBX16, DD_PIXEL_RGBA16};
	lf_decode_options options = lf_decode_options_default();
	size_t k;

	lft_begin(t);
	options.allow_16bit = true;
	for (k = 0; k < 2; ++k)
	{
		const lfe_picture p = lfe_wide_gradient(20, 10, formats[k]);
		const dd_view_u8 png = png_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL);
		const dd_view_u8 ihdr = lfe_png_chunk(png, "IHDR", 0);
		lfp_sink sink;
		lf_decode_outcome outcome;

		DD_EXPECT(t, ihdr.len == 13 && ihdr.p[8] == 16 && ihdr.p[9] == (formats[k] == DD_PIXEL_RGBX16 ? 2 : 6));
		DD_EXPECT_OK(t, lfe_decode(t, png, &options, &sink, &outcome));
		DD_EXPECT_EQ_U64(t, formats[k], sink.frame.format);
		DD_EXPECT_BYTES(t, lft_view(p.pixels), lfp_sink_bytes(&sink));
		lfp_sink_free(&sink);
	}
	lft_end(t);
}

static void png_encodes_gray8_as_a_grayscale_png_losslessly(dd_test* t)
{
	lfe_picture p;
	dd_view_u8 png;
	dd_view_u8 ihdr;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	p = lfe_gray_ramp(20, 10);
	png = png_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL);
	ihdr = lfe_png_chunk(png, "IHDR", 0);
	DD_EXPECT(t, ihdr.len == 13 && ihdr.p[8] == 8 && ihdr.p[9] == 0);
	DD_EXPECT_OK(t, lfe_decode(t, png, NULL, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, 0, lfe_largest_gray_difference(&p, &sink));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void png_embeds_its_icc_profile_xmp_and_exif(dd_test* t)
{
	lf_embedded_metadata metadata;
	lfe_picture p;
	dd_view_u8 png;

	lft_begin(t);
	memset(&metadata, 0, sizeof metadata);
	metadata.icc = lft_icc_rgb();
	metadata.xmp = lft_str("<x/>");
	metadata.exif = lft_u8s(20, 'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 0x2A, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	p = lfe_gradient(8, 8, DD_PIXEL_BGRX8);
	png = png_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata);

	DD_EXPECT_EQ_U64(t, 1, lfe_png_chunk_count(png, "eXIf"));
	DD_EXPECT_BYTES(t, lft_from(metadata.exif, 6), lfe_png_chunk(png, "eXIf", 0));
	DD_EXPECT(t, lfe_png_chunk_count(png, "iTXt") != 0 &&
	                 lfe_starts_with(lfe_png_chunk(png, "iTXt", 0), "XML:com.adobe.xmp\0", 18));
	DD_EXPECT(t, lfe_png_chunk_count(png, "iCCP") != 0 && lfe_starts_with(lfe_png_chunk(png, "iCCP", 0), "icc\0", 4));
	lft_end(t);
}

static void png_writes_its_orientation_as_an_exif_and_none_for_orientation_1(dd_test* t)
{
	lfe_picture p;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	p = lfe_gradient(8, 8, DD_PIXEL_BGRX8);
	DD_EXPECT_OK(t, lfe_decode(t, png_of(t, &p, DD_ORIENTATION_LEFT_BOTTOM, NULL), NULL, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_LEFT_BOTTOM, sink.frame.orientation);
	lfp_sink_free(&sink);
	DD_EXPECT_EQ_U64(t, 0, lfe_png_chunk_count(png_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL), "eXIf"));
	lft_end(t);
}

static void png_writes_an_hdr_pictures_cicp_clli_and_mdcv_in_place_of_its_profile_and_reads_them_back(dd_test* t)
{
	const lf_hdr_description hlg = lfe_hlg_p3();
	lf_decode_options keep = lf_decode_options_default();
	lf_embedded_metadata metadata;
	lfe_picture wide;
	dd_view_u8 png;
	lfp_sink signal;
	lf_decode_outcome outcome;

	lft_begin(t);
	wide = lfe_wide_gradient(6, 4, DD_PIXEL_RGBX16);
	memset(&metadata, 0, sizeof metadata);
	metadata.icc = lft_icc_rgb();
	metadata.has_hdr = true;
	metadata.hdr = hlg;
	png = png_of(t, &wide, DD_ORIENTATION_TOP_LEFT, &metadata);

	DD_EXPECT(t, lfe_png_chunk_count(png, "iCCP") == 0 && lfe_png_chunk_count(png, "cLLI") != 0 &&
	                 lfe_png_chunk_count(png, "mDCV") != 0);
	DD_EXPECT_BYTES(t, lft_u8s(4, 12, 18, 0, 1), lfe_png_chunk(png, "cICP", 0));

	/* The listing says what the chunks say, as a HEIF's and a JPEG XL's do. */
	DD_EXPECT_STR(t, "Display P3 primaries, HLG transfer (HDR), full range", lfe_listed(t, png, "Colour"));
	DD_EXPECT_STR(t, "brightest pixel 1200 nits, brightest frame average 300 nits",
	              lfe_listed(t, png, "Content light level"));
	DD_EXPECT_STR(t, "0.005 nits to 1000 nits", lfe_listed(t, png, "Mastering display"));
	DD_EXPECT_STR(t, "cICP (coded primaries and transfer)", lfe_listed(t, png, "Colour profile"));
	DD_EXPECT_STR(t, "16 bits a sample", lfe_listed(t, png, "Bit depth"));
	DD_EXPECT_STR(t, "RGB", lfe_listed(t, png, "Colour type"));
	DD_EXPECT_STR(t, "4 bytes", lfe_listed(t, png, "cICP"));

	keep.keep_hdr = true;
	DD_EXPECT_OK(t, lfe_decode(t, png, &keep, &signal, &outcome));
	DD_EXPECT(t, outcome.frame.has_hdr);
	DD_EXPECT_BYTES(t, lft_view(wide.pixels), lfp_sink_bytes(&signal));
	if (outcome.frame.has_hdr)
	{
		DD_EXPECT(t, outcome.frame.hdr.transfer == LF_HDR_TRANSFER_HLG && outcome.frame.hdr.colour_primaries == 12);
		DD_EXPECT(t, lfe_same_light(&outcome.frame.hdr, &hlg));
	}
	lfp_sink_free(&signal);
	lft_end(t);
}

static const dd_test_case encode_png_cases[] = {
	{"png_encodes_bgrx_as_rgb_and_bgra_as_rgba_losslessly", png_encodes_bgrx_as_rgb_and_bgra_as_rgba_losslessly},
	{"png_encodes_sixteen_bits_a_channel_as_a_16_bit_png_losslessly",
     png_encodes_sixteen_bits_a_channel_as_a_16_bit_png_losslessly},
	{"png_encodes_gray8_as_a_grayscale_png_losslessly", png_encodes_gray8_as_a_grayscale_png_losslessly},
	{"png_embeds_its_icc_profile_xmp_and_exif", png_embeds_its_icc_profile_xmp_and_exif},
	{"png_writes_its_orientation_as_an_exif_and_none_for_orientation_1",
     png_writes_its_orientation_as_an_exif_and_none_for_orientation_1},
	{"png_writes_an_hdr_pictures_cicp_clli_and_mdcv_in_place_of_its_profile_and_reads_them_back",
     png_writes_an_hdr_pictures_cicp_clli_and_mdcv_in_place_of_its_profile_and_reads_them_back},
};

const dd_test_suite lf_encode_png_suite = {"encode_png", encode_png_cases,
                                           sizeof encode_png_cases / sizeof encode_png_cases[0]};
