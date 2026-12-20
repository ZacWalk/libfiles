// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding WebPs: losslessly, alpha and all, and keeping the colour under transparent pixels when asked;
// lossily from packed pixels and from even NV12; the ICC profile, EXIF and XMP muxed in, and the orientation; and what
// the encoder refuses - a chunk that will not go in, an HDR picture's signal, a pixel format it does not encode. Read
// back by libfiles' own decoder and by walking the file's chunks. Built only with libwebp.

#include "lf_encode_support.h"
#include "lf_pixels_support.h"
#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"

#include <string.h>

static void webp_of(dd_test* t, const lfe_picture* p, dd_orientation orientation, const lf_embedded_metadata* metadata,
                    const lf_webp_options* options, lfe_encoded* out)
{
	const dd_image_view view = lfe_view(p, orientation);

	lfe_encode_webp(t, &view, metadata, options, out);
}

static void webp_encodes_losslessly_alpha_and_all(dd_test* t)
{
	lf_webp_options options = lf_webp_options_default();
	lfe_picture p;
	lfe_encoded webp;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	p = lfe_gradient(24, 12, DD_PIXEL_BGRA8);
	options.lossless = true;
	webp_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &options, &webp);
	DD_EXPECT_OK(t, webp.status);
	DD_EXPECT(t, webp.data.len != 0);
	DD_EXPECT_EQ_U64(t, 0, webp.notes.count);
	DD_EXPECT_OK(t, lfe_decode(t, webp.data, NULL, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, 0, lfe_largest_difference(&p, &sink));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void webp_keeps_the_colour_under_transparent_pixels_when_asked_to_at_the_effort_asked(dd_test* t)
{
	lf_webp_options options = lf_webp_options_default();
	lfe_picture p;
	lfe_encoded webp;
	lfp_sink sink;
	lf_decode_outcome outcome;
	uint32_t y;

	lft_begin(t);
	p = lfe_gradient(16, 8, DD_PIXEL_BGRA8);
	if (!DD_EXPECT(t, p.pixels.p != NULL))
	{
		lft_end(t);
		return;
	}
	for (y = 0; y < p.height; ++y)
	{
		p.pixels.p[(size_t)y * p.stride + 3] = 0;
	}
	options.lossless = true;
	options.exact = true;
	options.method = 4;
	options.quality = 100;
	webp_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &options, &webp);
	DD_EXPECT(t, webp.data.len != 0);
	DD_EXPECT_OK(t, lfe_decode(t, webp.data, NULL, &sink, &outcome));
	for (y = 0; y < p.height && sink.memory != NULL; ++y)
	{
		DD_EXPECT(t, memcmp(lfp_sink_row(&sink, y), p.pixels.p + (size_t)y * p.stride, 4) == 0);
	}
	lfp_sink_free(&sink);
	lft_end(t);
}

static void webp_encodes_lossily_from_packed_pixels_and_from_even_nv12(dd_test* t)
{
	lf_webp_options options = lf_webp_options_default();
	lfe_picture packed;
	lfe_picture odd;
	lfe_picture even;
	lfe_encoded webp;
	lfp_sink sink;
	lf_decode_outcome outcome;
	uint32_t pass;

	lft_begin(t);
	packed = lfe_gradient(32, 32, DD_PIXEL_BGRX8);
	options.quality = 90;
	webp_of(t, &packed, DD_ORIENTATION_TOP_LEFT, NULL, &options, &webp);
	DD_EXPECT_OK(t, lfe_decode(t, webp.data, NULL, &sink, &outcome));
	DD_EXPECT(t, lfe_largest_difference(&packed, &sink) < 40);
	lfp_sink_free(&sink);

	/* Mid-grey chroma: a ramp of greys, whatever the range. */
	for (pass = 0; pass < 2; ++pass)
	{
		const lfe_picture planes = lfe_nv12(32, 16, 128, 128);
		dd_image_view view = lfe_view(&planes, DD_ORIENTATION_TOP_LEFT);

		view.limited_range = pass == 1;
		lfe_encode_webp(t, &view, NULL, &options, &webp);
		DD_EXPECT_OK(t, lfe_decode(t, webp.data, NULL, &sink, &outcome));
		DD_EXPECT_EQ_U64(t, 32, sink.frame.width);
		if (sink.memory != NULL && sink.frame.height > 8)
		{
			const uint8_t* left = lfp_sink_row(&sink, 8);
			const uint8_t* right = lfp_sink_row(&sink, 8) + 31 * 4;
			const uint32_t spread = left[0] > left[2] ? (uint32_t)(left[0] - left[2]) : (uint32_t)(left[2] - left[0]);
			DD_EXPECT(t, right[1] > left[1] + 100);
			DD_EXPECT(t, spread < 12);
		}
		lfp_sink_free(&sink);
	}

	odd = lfe_nv12(31, 16, 128, 128);
	webp_of(t, &odd, DD_ORIENTATION_TOP_LEFT, NULL, &options, &webp);
	DD_EXPECT(t, webp.data.len == 0);

	options.lossless = true;
	even = lfe_nv12(32, 16, 128, 128);
	webp_of(t, &even, DD_ORIENTATION_TOP_LEFT, NULL, &options, &webp);
	DD_EXPECT(t, webp.data.len == 0);
	lft_end(t);
}

static void webp_muxes_its_icc_profile_exif_and_xmp(dd_test* t)
{
	const lf_webp_options options = lf_webp_options_default();
	lf_embedded_metadata metadata;
	lfe_picture p;
	lfe_encoded webp;
	dd_string chunks;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	memset(&metadata, 0, sizeof metadata);
	metadata.icc = lft_fill(64, 0x42);
	metadata.xmp = lft_str("<x/>");
	metadata.exif = lft_u8s(14, 'I', 'I', 0x2A, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	p = lfe_gradient(16, 16, DD_PIXEL_BGRX8);
	webp_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata, &options, &webp);
	chunks = lfe_webp_chunk_types(webp.data);
	DD_EXPECT(t, chunks.len >= 4 && memcmp(chunks.p, "VP8X", 4) == 0);
	DD_EXPECT(t, lfe_webp_chunk(webp.data, "ICCP").len != 0);
	DD_EXPECT(t, lfe_webp_chunk(webp.data, "EXIF").len != 0);
	DD_EXPECT(t, lfe_webp_chunk(webp.data, "XMP ").len != 0);

	webp_of(t, &p, DD_ORIENTATION_BOTTOM_RIGHT, NULL, &options, &webp);
	DD_EXPECT_OK(t, lfe_decode(t, webp.data, NULL, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_BOTTOM_RIGHT, sink.frame.orientation);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void webp_whose_metadata_chunk_will_not_go_in_fails(dd_test* t)
{
	lf_webp_options refusing = lf_webp_options_default();
	const lf_webp_options plain = lf_webp_options_default();
	lf_embedded_metadata metadata;
	lfe_picture p;
	lfe_encoded failed;
	lfe_encoded written;

	lft_begin(t);
	memset(&metadata, 0, sizeof metadata);
	metadata.xmp = lft_str("<x/>");
	p = lfe_gradient(16, 16, DD_PIXEL_BGRX8);
	refusing.refuse_chunk = (dd_string)DD_STR("XMP ");
	webp_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata, &refusing, &failed);
	DD_EXPECT(t, failed.status != DD_OK && failed.data.len == 0);
	DD_EXPECT(t, failed.error.text[0] != '\0');

	/* The refusal is the call's alone. */
	webp_of(t, &p, DD_ORIENTATION_TOP_LEFT, &metadata, &plain, &written);
	DD_EXPECT(t, written.data.len != 0);
	lft_end(t);
}

static void webp_refuses_an_hdr_pictures_signal(dd_test* t)
{
	const lf_webp_options options = lf_webp_options_default();
	lf_embedded_metadata hdr;
	lfe_picture p;
	lfe_encoded refused;

	lft_begin(t);
	memset(&hdr, 0, sizeof hdr);
	hdr.has_hdr = true;
	p = lfe_gradient(8, 8, DD_PIXEL_BGRX8);
	webp_of(t, &p, DD_ORIENTATION_TOP_LEFT, &hdr, &options, &refused);
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, refused.status);
	DD_EXPECT(t, refused.data.len == 0 && refused.error.text[0] != '\0');
	lft_end(t);
}

static void webp_refuses_a_pixel_format_it_does_not_encode(dd_test* t)
{
	const lf_webp_options options = lf_webp_options_default();
	lfe_picture p;
	dd_image_view view;
	lfe_encoded refused;

	lft_begin(t);
	p = lfe_gradient(8, 8, DD_PIXEL_BGRA8);
	view = lfe_view(&p, DD_ORIENTATION_TOP_LEFT);
	view.format = (dd_pixel_format)0x7F;
	lfe_encode_webp(t, &view, NULL, &options, &refused);
	DD_EXPECT(t, refused.status != DD_OK && refused.data.len == 0);
	lft_end(t);
}

static const dd_test_case encode_webp_cases[] = {
	{"webp_encodes_losslessly_alpha_and_all", webp_encodes_losslessly_alpha_and_all},
	{"webp_keeps_the_colour_under_transparent_pixels_when_asked_to_at_the_effort_asked",
     webp_keeps_the_colour_under_transparent_pixels_when_asked_to_at_the_effort_asked},
	{"webp_encodes_lossily_from_packed_pixels_and_from_even_nv12",
     webp_encodes_lossily_from_packed_pixels_and_from_even_nv12},
	{"webp_muxes_its_icc_profile_exif_and_xmp", webp_muxes_its_icc_profile_exif_and_xmp},
	{"webp_whose_metadata_chunk_will_not_go_in_fails", webp_whose_metadata_chunk_will_not_go_in_fails},
	{"webp_refuses_an_hdr_pictures_signal", webp_refuses_an_hdr_pictures_signal},
	{"webp_refuses_a_pixel_format_it_does_not_encode", webp_refuses_a_pixel_format_it_does_not_encode},
};

const dd_test_suite lf_encode_webp_suite = {"encode_webp", encode_webp_cases,
                                            sizeof encode_webp_cases / sizeof encode_webp_cases[0]};
