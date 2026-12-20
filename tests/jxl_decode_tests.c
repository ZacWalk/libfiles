// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Decoding JPEG XL: images libjxl writes losslessly, through jxl_reference.h, whose every pixel is known -
// opaque, straight and premultiplied alpha, grey, turned by their codestream, animated, and in a container with an Exif
// box; sixteen bits kept, and PQ mapped to SDR; and what a decode reports for a file cut short, refused, or read
// through a reader that hands it over in blocks. Built only with libjxl.

#include "jxl_reference.h"
#include "lf_pixels_support.h"
#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/scan.h"

#include <string.h>

static dd_view_u8 write_jxl(dd_test* t, const lfx_spec* s)
{
	lft_buf b = lft_builder();

	DD_EXPECT(t, lfx_write(s, &b));
	return lft_buf_view(&b);
}

static dd_view_u8 write_jxl16(dd_test* t, const uint16_t* rgb, size_t count, bool pq)
{
	lft_buf b = lft_builder();

	DD_EXPECT(t, lfx_write16(rgb, count, pq, &b));
	return lft_buf_view(&b);
}

/* An Exif box's payload: the offset to its TIFF header, then a little-endian TIFF stream whose one entry is the
   orientation. */
static dd_view_u8 exif_box(uint32_t orientation)
{
	return lft_cat(10, lft_be32(0), lft_lit("II", 2), lft_le16(42), lft_le32(8), lft_le16(1), lft_le16(0x0112),
	               lft_le16(3), lft_le32(1), lft_cat(2, lft_le16(orientation), lft_le16(0)), lft_le32(0));
}

/* A sink for whatever the decoder asks, twelve bytes of padding past each row. */
static void jxl_sink_init(lfp_sink* s, dd_test* t)
{
	lfp_sink_init(s, t);
	s->padding = 12;
}

static uint32_t distance(uint32_t a, uint32_t b)
{
	return a > b ? a - b : b - a;
}

/* Every pixel of a decode is the written one, as BGRA, the colour within a level where it was premultiplied and is made
   straight again. */
static bool pixels_are(const lfp_sink* sink, const lfx_spec* s, uint32_t frame)
{
	const uint32_t tolerance = s->premultiplied ? 2 : 0;
	uint32_t x;
	uint32_t y;
	uint32_t c;

	if (sink->memory == NULL || sink->frame.width < s->width || sink->frame.height < s->height)
	{
		return false;
	}
	for (y = 0; y < s->height; ++y)
	{
		for (x = 0; x < s->width; ++x)
		{
			const uint8_t* p = lfp_sink_row(sink, y) + (size_t)x * 4;
			uint8_t expected[4];
			uint8_t colour[3];

			lfx_source_pixel(x, y, frame, s->alpha, expected);
			if (p[3] != expected[3])
			{
				return false;
			}
			if (s->premultiplied && expected[3] == 0)
			{
				continue;
			}
			colour[0] = s->grey ? expected[1] : expected[2];
			colour[1] = expected[1];
			colour[2] = s->grey ? expected[1] : expected[0];
			for (c = 0; c < 3; ++c)
			{
				if (distance(p[c], colour[c]) > tolerance)
				{
					return false;
				}
			}
		}
	}
	return true;
}

static void jxl_lossless_exact_pixels_decode_as_bgrx_and_as_bgra_where_it_has_alpha(dd_test* t)
{
	uint32_t pass;

	lft_begin(t);
	for (pass = 0; pass < 2; ++pass)
	{
		lfx_spec spec = lfx_spec_default();
		dd_view_u8 file;
		lfp_sink sink;
		lf_decode_outcome outcome;
		dd_error error;

		spec.width = 33;
		spec.height = 17;
		spec.alpha = pass == 1;
		file = write_jxl(t, &spec);
		DD_EXPECT(t, file.len != 0);
		jxl_sink_init(&sink, t);
		DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &sink, &outcome, &error));
		DD_EXPECT_EQ_U64(t, 1, sink.calls);
		DD_EXPECT_EQ_U64(t, 33, outcome.frame.width);
		DD_EXPECT_EQ_U64(t, 17, outcome.frame.height);
		DD_EXPECT_EQ_U64(t, 33, outcome.frame.source_width);
		DD_EXPECT_EQ_U64(t, spec.alpha ? DD_PIXEL_BGRA8 : DD_PIXEL_BGRX8, outcome.frame.format);
		DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT, outcome.frame.orientation);
		DD_EXPECT(t, pixels_are(&sink, &spec, 0));
		DD_EXPECT(t, lfp_sink_padding_untouched(&sink));
		lfp_sink_free(&sink);
	}
	lft_end(t);
}

static void jxl_premultiplied_alpha_is_made_straight(dd_test* t)
{
	lfx_spec spec = lfx_spec_default();
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	spec.width = 9;
	spec.height = 6;
	spec.alpha = true;
	spec.premultiplied = true;
	jxl_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, write_jxl(t, &spec), NULL, &sink, &outcome, &error));
	DD_EXPECT(t, pixels_are(&sink, &spec, 0));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void jxl_orientation_is_reported_from_its_codestream_and_its_pixels_left_unturned(dd_test* t)
{
	lfx_spec spec = lfx_spec_default();
	dd_view_u8 file;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	spec.orientation = 6;
	spec.exif = exif_box(3);
	file = write_jxl(t, &spec);
	DD_EXPECT(t, file.len > 12 && file.p[4] == 'J' && file.p[5] == 'X' && file.p[6] == 'L');
	jxl_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 6, outcome.frame.orientation);
	DD_EXPECT_EQ_U64(t, 7, outcome.frame.width);
	DD_EXPECT_EQ_U64(t, 5, outcome.frame.height);
	DD_EXPECT(t, pixels_are(&sink, &spec, 0));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void jxl_grey_decodes_as_bgrx_and_an_animated_ones_first_frame_which_a_scan_calls_an_animation(dd_test* t)
{
	lfx_spec grey = lfx_spec_default();
	lfx_spec animated = lfx_spec_default();
	dd_view_u8 grey_file;
	dd_view_u8 animated_file;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	grey.grey = true;
	grey_file = write_jxl(t, &grey);
	jxl_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, grey_file, NULL, &sink, &outcome, &error));
	DD_EXPECT(t, pixels_are(&sink, &grey, 0));
	lfp_sink_free(&sink);

	animated.frames = 2;
	animated_file = write_jxl(t, &animated);
	jxl_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, animated_file, NULL, &sink, &outcome, &error));
	DD_EXPECT(t, pixels_are(&sink, &animated, 0));
	DD_EXPECT(t, !pixels_are(&sink, &animated, 1));
	lfp_sink_free(&sink);

	DD_EXPECT(t, (lft_scan(t, grey_file, NULL).flags & LF_SCAN_ANIMATED) == 0);
	DD_EXPECT(t, (lft_scan(t, animated_file, NULL).flags & LF_SCAN_ANIMATED) != 0);
	lft_end(t);
}

static void jxl_cut_short_is_not_decoded_and_what_the_sink_refuses_is_refused(dd_test* t)
{
	lfx_spec spec = lfx_spec_default();
	dd_view_u8 file;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	spec.width = 64;
	spec.height = 48;
	file = write_jxl(t, &spec);

	jxl_sink_init(&sink, t);
	memset(&error, 0, sizeof error);
	DD_EXPECT(t, lfp_decode(t, lft_cut(file, file.len * 3 / 4), NULL, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT(t, error.text[0] != '\0');
	DD_EXPECT_EQ_U64(t, 1, sink.calls);
	lfp_sink_free(&sink);

	jxl_sink_init(&sink, t);
	DD_EXPECT(t, lfp_decode(t, lft_cut(file, 4), NULL, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT_EQ_U64(t, 0, sink.calls);
	lfp_sink_free(&sink);

	jxl_sink_init(&sink, t);
	sink.refuse = true;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_REFUSED, lfp_decode(t, file, NULL, &sink, &outcome, &error));
	DD_EXPECT(t, error.text[0] == '\0');
	DD_EXPECT_EQ_U64(t, 1, sink.calls);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void jxl_from_a_stream_decodes_as_from_memory(dd_test* t)
{
	lfx_spec spec = lfx_spec_default();
	dd_view_u8 file;
	lft_file source;
	lfp_blocked_reader blocked;
	lfp_sink from_memory;
	lfp_sink from_stream;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	spec.width = 40;
	spec.height = 30;
	spec.alpha = true;
	file = write_jxl(t, &spec);
	jxl_sink_init(&from_memory, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &from_memory, &outcome, &error));

	/* The same file handed over at most 4096 bytes a read, as a reader over a stream hands it. */
	lft_file_init(&source, file);
	lfp_blocked_reader_init(&blocked, &source.reader, 4096);
	jxl_sink_init(&from_stream, t);
	DD_EXPECT_OK(t, lfp_decode_reader(t, &blocked.reader, NULL, &from_stream, &outcome, &error));
	DD_EXPECT_BYTES(t, lfp_sink_bytes(&from_memory), lfp_sink_bytes(&from_stream));
	lfp_sink_free(&from_stream);
	lfp_sink_free(&from_memory);
	lft_end(t);
}

static bool wide_is(const lfp_sink* s, size_t x, uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
	uint16_t channels[4];

	lfp_sink_wide(s, x, 0, channels);
	return channels[0] == r && channels[1] == g && channels[2] == b && channels[3] == a;
}

static void jxl_sixteen_bits_are_kept_for_a_caller_that_takes_them(dd_test* t)
{
	static const uint16_t samples[6] = {0x1234, 0xABCD, 0x0102, 0xFFFF, 0x0000, 0x8000};
	lf_decode_options options = lf_decode_options_default();
	dd_view_u8 file;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	file = write_jxl16(t, samples, 6, false);
	DD_EXPECT(t, file.len != 0);
	options.allow_16bit = true;
	jxl_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, &options, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_RGBX16, sink.frame.format);
	DD_EXPECT(t, wide_is(&sink, 0, 0x1234, 0xABCD, 0x0102, 0xFFFF));
	DD_EXPECT(t, wide_is(&sink, 1, 0xFFFF, 0x0000, 0x8000, 0xFFFF));
	DD_EXPECT(t, lfp_sink_padding_untouched(&sink));
	lfp_sink_free(&sink);

	/* Without the option, bytes, as before. */
	jxl_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, sink.frame.format);
	DD_EXPECT(t, sink.memory != NULL && distance(lfp_sink_row(&sink, 0)[2], 18) <= 1);
	lfp_sink_free(&sink);
	lft_end(t);
}

/* A neutral at 50 nits of PQ comes out at 50 / 203 of SDR white, sRGB-encoded, as a PQ PNG's does. */
static void jxl_whose_colour_encoding_is_pq_maps_to_sdr(dd_test* t)
{
	static const uint16_t samples[6] = {28854, 28854, 28854, 65535, 65535, 65535};
	dd_view_u8 file;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	file = write_jxl16(t, samples, 6, true);
	DD_EXPECT(t, file.len != 0);
	jxl_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &sink, &outcome, &error));
	DD_EXPECT(t, outcome.frame.tone_mapped);
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, sink.frame.format);
	if (sink.memory != NULL)
	{
		const uint8_t* grey = lfp_sink_row(&sink, 0);
		DD_EXPECT(t, distance(grey[0], 136) <= 1 && distance(grey[1], 136) <= 1 && distance(grey[2], 136) <= 1);
		DD_EXPECT_EQ_U64(t, 255, lfp_sink_row(&sink, 0)[4 + 1]);
	}
	DD_EXPECT(t, lfp_sink_padding_untouched(&sink));
	lfp_sink_free(&sink);
	lft_end(t);
}

static const dd_test_case jxl_decode_cases[] = {
	{"jxl_lossless_exact_pixels_decode_as_bgrx_and_as_bgra_where_it_has_alpha",
     jxl_lossless_exact_pixels_decode_as_bgrx_and_as_bgra_where_it_has_alpha},
	{"jxl_premultiplied_alpha_is_made_straight", jxl_premultiplied_alpha_is_made_straight},
	{"jxl_orientation_is_reported_from_its_codestream_and_its_pixels_left_unturned",
     jxl_orientation_is_reported_from_its_codestream_and_its_pixels_left_unturned},
	{"jxl_grey_decodes_as_bgrx_and_an_animated_ones_first_frame_which_a_scan_calls_an_animation",
     jxl_grey_decodes_as_bgrx_and_an_animated_ones_first_frame_which_a_scan_calls_an_animation},
	{"jxl_cut_short_is_not_decoded_and_what_the_sink_refuses_is_refused",
     jxl_cut_short_is_not_decoded_and_what_the_sink_refuses_is_refused},
	{"jxl_from_a_stream_decodes_as_from_memory", jxl_from_a_stream_decodes_as_from_memory},
	{"jxl_sixteen_bits_are_kept_for_a_caller_that_takes_them", jxl_sixteen_bits_are_kept_for_a_caller_that_takes_them},
	{"jxl_whose_colour_encoding_is_pq_maps_to_sdr", jxl_whose_colour_encoding_is_pq_maps_to_sdr},
};

const dd_test_suite lf_jxl_decode_suite = {"jxl_decode", jxl_decode_cases,
                                           sizeof jxl_decode_cases / sizeof jxl_decode_cases[0]};
