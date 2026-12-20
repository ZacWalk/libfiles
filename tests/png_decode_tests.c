// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Decoding PNGs: each colour type and bit depth brought to straight-alpha BGRA, tRNS, 16-bit scaling, gamma,
// an iCCP profile's colours mapped to sRGB, a cICP chunk making the picture HDR to the scan as to the decode,
// interlacing, the orientation from an eXIf before or after the image data, and what a decode reports for a file cut
// short, damaged or refused. The files are written by libpng, through png_reference.h, with the chunks it will not
// place spliced in. Built only with libpng.

#include "lf_pixels_support.h"
#include "lf_test_support.h"
#include "png_reference.h"

#include "libfiles/decode.h"
#include "libfiles/document.h"
#include "libfiles/hdr.h"
#include "libfiles/scan.h"

#include <string.h>

/* The PNG of the rows, as libpng writes one, in the test's arena. */
static dd_view_u8 write_png(dd_test* t, const lfpng_spec* s, const dd_view_u8* rows, size_t count)
{
	lft_buf b = lft_builder();

	DD_EXPECT(t, lfpng_write(s, rows, count, &b));
	return lft_buf_view(&b);
}

/* Where the first chunk of a type begins, or 0. */
static size_t find_chunk(dd_view_u8 file, const char* type)
{
	size_t at = 8;

	while (at + 12 <= file.len)
	{
		const uint32_t length = (uint32_t)file.p[at] << 24 | (uint32_t)file.p[at + 1] << 16 |
		                        (uint32_t)file.p[at + 2] << 8 | (uint32_t)file.p[at + 3];
		if (memcmp(file.p + at + 4, type, 4) == 0)
		{
			return at;
		}
		at += 12 + (size_t)length;
	}
	return 0;
}

/* The file with a chunk put in at a byte offset, its CRC damaged when asked. */
static dd_view_u8 splice(dd_view_u8 file, size_t at, const char* type, dd_view_u8 data, bool damage)
{
	return lft_cat(3, lft_cut(file, at), lft_png_chunk_of(type, data, damage), lft_from(file, at));
}

/* A little-endian TIFF stream with one entry: the orientation. */
static dd_view_u8 orientation_exif(uint32_t value)
{
	return lft_cat(9, lft_lit("II", 2), lft_le16(42), lft_le32(8), lft_le16(1), lft_le16(0x0112), lft_le16(3),
	               lft_le32(1), lft_cat(2, lft_le16(value), lft_le16(0)), lft_le32(0));
}

/* Row y of an RGB picture width pixels wide: red x * 80, green y * 100, blue 7. */
static dd_view_u8 rgb_row(uint32_t width, uint32_t y)
{
	lft_buf b = lft_builder();
	uint32_t x;

	for (x = 0; x < width; ++x)
	{
		lft_put_u8(&b, (x * 80) & 0xFF);
		lft_put_u8(&b, (y * 100) & 0xFF);
		lft_put_u8(&b, 7);
	}
	return lft_buf_view(&b);
}

enum
{
	MAX_ROWS = 64
};

/* The rows of an RGB picture, at most MAX_ROWS. */
static void rgb_rows(dd_view_u8* rows, uint32_t width, uint32_t height)
{
	uint32_t y;

	for (y = 0; y < height && y < MAX_ROWS; ++y)
	{
		rows[y] = rgb_row(width, y);
	}
}

/* An RGB PNG of the default spec's size and rows, or of width by height. */
static dd_view_u8 rgb_png(dd_test* t, const lfpng_spec* s)
{
	dd_view_u8 rows[MAX_ROWS];

	rgb_rows(rows, s->width, s->height);
	return write_png(t, s, rows, s->height);
}

/* A row of 16-bit samples as a PNG stores them, big-endian. */
static dd_view_u8 big_endian_row(size_t count, const uint16_t* samples)
{
	lft_buf b = lft_builder();
	size_t i;

	for (i = 0; i < count; ++i)
	{
		lft_put_be16(&b, samples[i]);
	}
	return lft_buf_view(&b);
}

/* A sink for whatever the decoder asks, twelve bytes of padding past each row. */
static void png_sink_init(lfp_sink* s, dd_test* t)
{
	lfp_sink_init(s, t);
	s->padding = 12;
}

static bool wide_is(const lfp_sink* s, size_t x, size_t y, uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
	uint16_t channels[4];

	lfp_sink_wide(s, x, y, channels);
	return channels[0] == r && channels[1] == g && channels[2] == b && channels[3] == a;
}

/* The channel c of pixel x of row y of an 8-bit frame. */
static int32_t channel(const lfp_sink* s, size_t x, size_t y, size_t c)
{
	if (s->memory == NULL || y >= s->rows || (x + 1) * 4 > s->stride)
	{
		return -1000;
	}
	return (int32_t)lfp_sink_row(s, y)[x * 4 + c];
}

static bool near(int32_t value, int32_t expected, int32_t tolerance)
{
	return value >= expected - tolerance && value <= expected + tolerance;
}

static bool same_chromaticities(const lf_chromaticities* a, const lf_chromaticities* b)
{
	return a->red_x == b->red_x && a->red_y == b->red_y && a->green_x == b->green_x && a->green_y == b->green_y &&
	       a->blue_x == b->blue_x && a->blue_y == b->blue_y && a->white_x == b->white_x && a->white_y == b->white_y;
}

/* Whether two HDR descriptions say the same, field by field: the padding after the last field is no part of either. */
static bool same_hdr(const lf_hdr_description* a, const lf_hdr_description* b)
{
	return a->max_cll == b->max_cll && a->max_fall == b->max_fall && a->intensity_target == b->intensity_target &&
	       same_chromaticities(&a->primaries, &b->primaries) && a->transfer == b->transfer &&
	       a->colour_primaries == b->colour_primaries && a->has_mastering == b->has_mastering &&
	       same_chromaticities(&a->mastering.primaries, &b->mastering.primaries) &&
	       a->mastering.max_luminance == b->mastering.max_luminance &&
	       a->mastering.min_luminance == b->mastering.min_luminance;
}

static void native_png_keeps_packed_palettes_alpha_and_interlaced_rows(dd_test* t)
{
	static const lfpng_colour palette[4] = {{17, 34, 51}, {68, 85, 102}, {119, 136, 153}, {170, 187, 204}};
	static const uint8_t alpha[2] = {0, 128};
	static const uint8_t expected[8] = {0x18, 0, 0, 0, 0x90, 0, 0, 0};
	static const uint32_t colours[4] = {0x00112233u, 0x80445566u, 0xff778899u, 0xffaabbccu};
	uint32_t pass;

	lft_begin(t);
	for (pass = 0; pass < 2; ++pass)
	{
		lfpng_spec spec = lfpng_spec_default();
		dd_view_u8 rows[2];
		lfp_capture sink;
		lf_document_outcome outcome;
		dd_error error;

		spec.bit_depth = 2;
		spec.colour_type = LFPNG_PALETTE;
		spec.interlaced = pass == 1;
		spec.palette = palette;
		spec.palette_count = 4;
		spec.palette_alpha = alpha;
		spec.palette_alpha_count = 2;
		spec.gamma = 0.2;
		rows[0] = lft_u8s(1, 0x18);
		rows[1] = lft_u8s(1, 0x90);
		lfp_capture_init(&sink, t);
		DD_EXPECT_OK(t, lfp_decode_document(t, write_png(t, &spec, rows, 2), LF_IMAGE_FORMAT_PNG, NULL, &sink, &outcome,
		                                    &error));
		DD_EXPECT_EQ_U64(t, spec.interlaced ? 7 : 1, outcome.info.interlace_passes);
		if (DD_EXPECT(t, sink.frame_count == 1))
		{
			DD_EXPECT(t, sink.frames[0].frame.storage == LF_DOCUMENT_STORAGE_INDEXED2);
			DD_EXPECT_BYTES(t, dd_view_u8_make(expected, sizeof expected), lfp_captured_pixels(&sink, 0));
			DD_EXPECT(t,
			          sink.frames[0].palette_len == 4 && memcmp(sink.frames[0].palette, colours, sizeof colours) == 0);
		}
		lfp_capture_free(&sink);
	}
	lft_end(t);
}

static void native_png_reports_a_damaged_ihdr_through_its_status(dd_test* t)
{
	lfpng_spec spec = lfpng_spec_default();
	dd_view_u8 rows[2];
	dd_slice_u8 file;
	lfp_capture sink;
	lf_document_outcome outcome;
	dd_error error;

	lft_begin(t);
	rows[0] = lft_u8s(9, 10, 20, 30, 40, 50, 60, 70, 80, 90);
	rows[1] = lft_u8s(9, 90, 80, 70, 60, 50, 40, 30, 20, 10);
	file = lft_dup(write_png(t, &spec, rows, 2));
	if (DD_EXPECT(t, file.len > 32))
	{
		file.p[29] ^= 1;
		lfp_capture_init(&sink, t);
		memset(&error, 0, sizeof error);
		DD_EXPECT(t,
		          lfp_decode_document(t, lft_view(file), LF_IMAGE_FORMAT_PNG, NULL, &sink, &outcome, &error) != DD_OK);
		DD_EXPECT(t, error.text[0] != '\0');
		/* Neither a frame nor a row reached the sink. */
		DD_EXPECT_EQ_U64(t, 0, sink.begun);
		DD_EXPECT(t, !sink.row_mismatch);
		lfp_capture_free(&sink);
	}
	lft_end(t);
}

static void png_rgb_decodes_to_opaque_bgra(dd_test* t)
{
	lfpng_spec spec = lfpng_spec_default();
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;
	uint32_t x;
	uint32_t y;
	bool exact = true;

	DD_EXPECT(t, lf_can_decode(LF_IMAGE_FORMAT_PNG));
	lft_begin(t);
	png_sink_init(&sink, t);
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, lfp_decode(t, rgb_png(t, &spec), NULL, &sink, &outcome, &error));
	DD_EXPECT(t, !outcome.truncated && error.text[0] == '\0');
	DD_EXPECT_EQ_U64(t, 0, outcome.warnings);
	DD_EXPECT_EQ_U64(t, 1, sink.calls);
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRA8, outcome.frame.format);
	DD_EXPECT_EQ_U64(t, 3, outcome.frame.width);
	DD_EXPECT_EQ_U64(t, 2, outcome.frame.height);
	DD_EXPECT_EQ_U64(t, 3, outcome.frame.source_width);
	DD_EXPECT_EQ_U64(t, 2, outcome.frame.source_height);
	DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT, outcome.frame.orientation);
	for (y = 0; y < 2; ++y)
	{
		for (x = 0; x < 3; ++x)
		{
			exact = exact && lfp_sink_pixel_is(&sink, x, y, 7, y * 100, x * 80, 0xFF);
		}
	}
	DD_EXPECT(t, exact);
	DD_EXPECT(t, lfp_sink_padding_untouched(&sink));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void png_alpha_stays_straight(dd_test* t)
{
	lfpng_spec spec = lfpng_spec_default();
	dd_view_u8 rows[1];
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	spec.colour_type = LFPNG_RGB_ALPHA;
	spec.width = 3;
	spec.height = 1;
	rows[0] = lft_u8s(12, 200, 100, 50, 0, 200, 100, 50, 128, 200, 100, 50, 255);
	png_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, write_png(t, &spec, rows, 1), NULL, &sink, &outcome, &error));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 50, 100, 200, 0));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 50, 100, 200, 128));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 2, 0, 50, 100, 200, 255));
	lfp_sink_free(&sink);
	lft_end(t);
}

/* A one-row picture of the spec decoded into a fresh sink, which the caller frees. */
static dd_status decode_row(dd_test* t, const lfpng_spec* spec, dd_view_u8 row, const lf_decode_options* options,
                            lfp_sink* sink, lf_decode_outcome* outcome)
{
	dd_error error;

	png_sink_init(sink, t);
	return lfp_decode(t, write_png(t, spec, &row, 1), options, sink, outcome, &error);
}

static void png_gray_gray_alpha_and_low_bit_depths_expand_to_bgra(dd_test* t)
{
	lfpng_spec spec = lfpng_spec_default();
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	spec.colour_type = LFPNG_GRAY;
	spec.bit_depth = 1;
	spec.width = 8;
	spec.height = 1;
	DD_EXPECT_OK(t, decode_row(t, &spec, lft_u8s(1, 0xA0), NULL, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 255, 255, 255, 255));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 0, 0, 0, 255));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 2, 0, 255, 255, 255, 255));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 7, 0, 0, 0, 0, 255));
	lfp_sink_free(&sink);

	spec.bit_depth = 4;
	spec.width = 4;
	DD_EXPECT_OK(t, decode_row(t, &spec, lft_u8s(2, 0x05, 0xAF), NULL, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 0, 0, 0, 255));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 85, 85, 85, 255));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 2, 0, 170, 170, 170, 255));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 3, 0, 255, 255, 255, 255));
	lfp_sink_free(&sink);

	spec.colour_type = LFPNG_GRAY_ALPHA;
	spec.bit_depth = 8;
	spec.width = 2;
	DD_EXPECT_OK(t, decode_row(t, &spec, lft_u8s(4, 90, 0, 60, 200), NULL, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 90, 90, 90, 0));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 60, 60, 60, 200));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void png_takes_a_palettes_colours_and_transparency_from_trns(dd_test* t)
{
	static const lfpng_colour palette[3] = {{10, 20, 30}, {40, 50, 60}, {70, 80, 90}};
	static const uint8_t alpha[2] = {0, 128};
	lfpng_spec spec = lfpng_spec_default();
	lfpng_spec rgb = lfpng_spec_default();
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	spec.colour_type = LFPNG_PALETTE;
	spec.width = 3;
	spec.height = 1;
	spec.palette = palette;
	spec.palette_count = 3;
	spec.palette_alpha = alpha;
	spec.palette_alpha_count = 2;
	DD_EXPECT_OK(t, decode_row(t, &spec, lft_u8s(3, 2, 1, 0), NULL, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 90, 80, 70, 255));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 60, 50, 40, 128));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 2, 0, 30, 20, 10, 0));
	lfp_sink_free(&sink);

	/* An RGB tRNS names one colour transparent. */
	rgb.width = 2;
	rgb.height = 1;
	rgb.has_transparent = true;
	rgb.transparent_red = 10;
	rgb.transparent_green = 20;
	rgb.transparent_blue = 30;
	DD_EXPECT_OK(t, decode_row(t, &rgb, lft_u8s(6, 10, 20, 30, 11, 20, 30), NULL, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 30, 20, 10, 0));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 30, 20, 11, 255));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void png_scales_16_bits_a_channel_to_8(dd_test* t)
{
	lfpng_spec spec = lfpng_spec_default();
	lfp_sink sink;
	lf_decode_outcome outcome;

	/* Each sample v * 257, which scales to v exactly. */
	lft_begin(t);
	spec.bit_depth = 16;
	spec.width = 2;
	spec.height = 1;
	DD_EXPECT_OK(t, decode_row(t, &spec, lft_u8s(12, 1, 1, 128, 128, 255, 255, 0, 0, 77, 77, 200, 200), NULL, &sink,
	                           &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 255, 128, 1, 255));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 200, 77, 0, 255));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void png_keeps_sixteen_bits_a_channel_for_a_caller_that_takes_them(dd_test* t)
{
	static const uint16_t two[6] = {0x1234, 0xABCD, 0x0102, 0xFFFF, 0x0000, 0x8000};
	static const uint16_t one[4] = {0x1234, 0xABCD, 0x0102, 0x4001};
	lfpng_spec spec = lfpng_spec_default();
	lfpng_spec alpha;
	lfpng_spec eight = lfpng_spec_default();
	lf_decode_options options = lf_decode_options_default();
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	spec.bit_depth = 16;
	spec.width = 2;
	spec.height = 1;
	options.allow_16bit = true;
	DD_EXPECT_OK(t, decode_row(t, &spec, big_endian_row(6, two), &options, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_RGBX16, sink.frame.format);
	DD_EXPECT(t, wide_is(&sink, 0, 0, 0x1234, 0xABCD, 0x0102, 0xFFFF));
	DD_EXPECT(t, wide_is(&sink, 1, 0, 0xFFFF, 0x0000, 0x8000, 0xFFFF));
	DD_EXPECT(t, lfp_sink_padding_untouched(&sink));
	lfp_sink_free(&sink);

	alpha = spec;
	alpha.colour_type = LFPNG_RGB_ALPHA;
	alpha.width = 1;
	DD_EXPECT_OK(t, decode_row(t, &alpha, big_endian_row(4, one), &options, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_RGBA16, sink.frame.format);
	DD_EXPECT(t, wide_is(&sink, 0, 0, 0x1234, 0xABCD, 0x0102, 0x4001));
	lfp_sink_free(&sink);

	/* Eight bits stay eight, whatever the caller takes. */
	eight.width = 1;
	eight.height = 1;
	DD_EXPECT_OK(t, decode_row(t, &eight, lft_u8s(3, 10, 20, 30), &options, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRA8, sink.frame.format);
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 30, 20, 10, 255));
	lfp_sink_free(&sink);
	lft_end(t);
}

/* The PNG with a cICP chunk before its image data: BT.2020's primaries, the transfer given, RGB, full range. */
static dd_view_u8 with_cicp(dd_view_u8 file, uint32_t transfer)
{
	return splice(file, find_chunk(file, "IDAT"), "cICP", lft_u8s(4, 9, (int)transfer, 0, 1), false);
}

/* A 16-bit RGB PNG of two pixels. */
static dd_view_u8 wide_pair(dd_test* t, const uint16_t samples[6])
{
	lfpng_spec spec = lfpng_spec_default();
	const dd_view_u8 row = big_endian_row(6, samples);

	spec.bit_depth = 16;
	spec.width = 2;
	spec.height = 1;
	return write_png(t, &spec, &row, 1);
}

/* An HDR still shown as an SDR display shows it: a neutral at 50 nits of PQ - below where BT.2390 rolls highlights off
   - comes out at 50 / 203 of SDR white, sRGB-encoded, and HLG's reference white at a quarter of white's light. Drawn as
   it is, the signal would be read as sRGB and show dim and washed out. */
static void png_cicp_marking_pq_or_hlg_maps_to_sdr(dd_test* t)
{
	/* The neutral, and BT.2020's red, which lies outside BT.709 and is fitted rather than clipped. */
	static const uint16_t pq_samples[6] = {28854, 28854, 28854, 32768, 0, 0};
	static const uint16_t hlg_samples[6] = {49151, 49151, 49151, 65535, 65535, 65535};
	static const uint16_t sdr_samples[6] = {28854, 28854, 28854, 0, 0, 0};
	lf_decode_options options = lf_decode_options_default();
	dd_view_u8 pq;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;
	uint16_t channels[4];

	lft_begin(t);
	pq = with_cicp(wide_pair(t, pq_samples), 16);
	png_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, pq, NULL, &sink, &outcome, &error));
	DD_EXPECT(t, outcome.frame.tone_mapped);
	DD_EXPECT(t, near(channel(&sink, 0, 0, 2), 136, 1) && near(channel(&sink, 0, 0, 1), 136, 1) &&
	                 near(channel(&sink, 0, 0, 0), 136, 1));
	DD_EXPECT(t, channel(&sink, 1, 0, 2) > channel(&sink, 1, 0, 1) + 100 &&
	                 channel(&sink, 1, 0, 2) > channel(&sink, 1, 0, 0) + 100);
	lfp_sink_free(&sink);

	options.allow_16bit = true;
	png_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, pq, &options, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_RGBX16, sink.frame.format);
	lfp_sink_wide(&sink, 0, 0, channels);
	DD_EXPECT(t, near((int32_t)channels[1], 34959, 200));
	lfp_sink_free(&sink);

	png_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, with_cicp(wide_pair(t, hlg_samples), 18), NULL, &sink, &outcome, &error));
	DD_EXPECT(t, outcome.frame.tone_mapped);
	DD_EXPECT(t, near(channel(&sink, 0, 0, 1), 141, 1));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 1, 0, 255, 255, 255, 255));
	lfp_sink_free(&sink);

	/* A cICP chunk naming an SDR transfer changes nothing. */
	png_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, with_cicp(wide_pair(t, sdr_samples), 13), NULL, &sink, &outcome, &error));
	DD_EXPECT(t, !outcome.frame.tone_mapped);
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 112, 112, 112, 255));
	lfp_sink_free(&sink);
	lft_end(t);
}

/* Kept for a caller that keeps HDR, the picture is its signal as the file stores it, at sixteen bits whatever else the
   caller takes, described by its cICP, cLLI and mDCV chunks; and lf_map_hdr_to_sdr maps it as the decode itself
   would. */
static void png_keeps_its_hdr_signal_and_what_its_chunks_say_of_it_for_a_caller_that_keeps_hdr(dd_test* t)
{
	static const uint16_t samples[6] = {28854, 28854, 28854, 32768, 0, 0};
	lf_decode_options keep = lf_decode_options_default();
	lfpng_spec eight = lfpng_spec_default();
	lf_chromaticities bt2020;
	lf_hdr_description hdr;
	dd_view_u8 pq;
	dd_view_u8 narrow;
	dd_view_u8 row;
	lfp_sink kept;
	lfp_sink mapped;
	lfp_sink widened;
	lf_decode_outcome outcome;
	dd_error error;
	uint8_t sdr[8];
	size_t x;
	size_t c;

	lft_begin(t);
	pq = with_cicp(wide_pair(t, samples), 16);
	pq = splice(pq, find_chunk(pq, "IDAT"), "cLLI", lft_cat(2, lft_be32(10000000), lft_be32(4000000)), false);
	pq = splice(pq, find_chunk(pq, "IDAT"), "mDCV",
	            lft_cat(10, lft_be16(34000), lft_be16(16000), lft_be16(13250), lft_be16(34500), lft_be16(7500),
	                    lft_be16(3000), lft_be16(15635), lft_be16(16450), lft_be32(10000000), lft_be32(50)),
	            false);

	keep.keep_hdr = true;
	png_sink_init(&kept, t);
	DD_EXPECT_OK(t, lfp_decode(t, pq, &keep, &kept, &outcome, &error));
	DD_EXPECT(t, !outcome.frame.tone_mapped);
	DD_EXPECT_EQ_U64(t, DD_PIXEL_RGBX16, kept.frame.format);
	DD_EXPECT(t, wide_is(&kept, 0, 0, 28854, 28854, 28854, 0xFFFF));
	DD_EXPECT(t, wide_is(&kept, 1, 0, 32768, 0, 0, 0xFFFF));

	DD_EXPECT(t, outcome.frame.has_hdr);
	hdr = outcome.frame.hdr;
	DD_EXPECT_EQ_U64(t, LF_HDR_TRANSFER_PQ, hdr.transfer);
	DD_EXPECT_EQ_U64(t, 9, hdr.colour_primaries);
	memset(&bt2020, 0, sizeof bt2020);
	DD_EXPECT(t, lf_chromaticities_of(9, &bt2020));
	DD_EXPECT(t, same_chromaticities(&hdr.primaries, &bt2020));
	DD_EXPECT_NEAR(t, 1000.0, hdr.max_cll, 1e-6);
	DD_EXPECT_NEAR(t, 400.0, hdr.max_fall, 1e-6);
	DD_EXPECT(t, hdr.has_mastering != 0);
	DD_EXPECT_NEAR(t, 0.68, hdr.mastering.primaries.red_x, 1e-6);
	DD_EXPECT_NEAR(t, 0.329, hdr.mastering.primaries.white_y, 1e-6);
	DD_EXPECT_NEAR(t, 1000.0, hdr.mastering.max_luminance, 1e-6);
	DD_EXPECT_NEAR(t, 0.005, hdr.mastering.min_luminance, 1e-6);
	DD_EXPECT_NEAR(t, 1000.0, lf_hdr_description_peak_nits(&hdr), 1e-6);

	/* Mapped, it says the same of itself. */
	png_sink_init(&mapped, t);
	DD_EXPECT_OK(t, lfp_decode(t, pq, NULL, &mapped, &outcome, &error));
	DD_EXPECT(t, outcome.frame.tone_mapped && same_hdr(&outcome.frame.hdr, &hdr));

	if (kept.memory != NULL)
	{
		const dd_image_view view = lft_view_of(kept.memory, kept.stride, 2, 1, DD_PIXEL_RGBX16,
		                                       DD_ORIENTATION_TOP_LEFT);
		dd_image_slice out;

		memset(sdr, 0, sizeof sdr);
		memset(&out, 0, sizeof out);
		out.pixels = sdr;
		out.stride = 8;
		out.width = 2;
		out.height = 1;
		out.format = DD_PIXEL_BGRX8;
		DD_EXPECT_OK(t, lf_map_hdr_to_sdr(&view, &hdr, lft_scratch(), out, NULL));
		for (x = 0; x < 2; ++x)
		{
			for (c = 0; c < 3; ++c)
			{
				DD_EXPECT_EQ_I64(t, channel(&mapped, x, 0, c), (int64_t)sdr[x * 4 + c]);
			}
		}
	}
	lfp_sink_free(&mapped);
	lfp_sink_free(&kept);

	/* An eight-bit HDR PNG is widened to the signal its bytes stand for. */
	eight.width = 1;
	eight.height = 1;
	row = lft_u8s(3, 128, 64, 255);
	narrow = with_cicp(write_png(t, &eight, &row, 1), 18);
	png_sink_init(&widened, t);
	DD_EXPECT_OK(t, lfp_decode(t, narrow, &keep, &widened, &outcome, &error));
	DD_EXPECT(t, outcome.frame.has_hdr && outcome.frame.hdr.transfer == LF_HDR_TRANSFER_HLG);
	DD_EXPECT(t, wide_is(&widened, 0, 0, 128 * 257, 64 * 257, 255 * 257, 0xFFFF));
	lfp_sink_free(&widened);
	lft_end(t);
}

static void png_own_gamma_is_corrected_for_an_srgb_display_unless_it_says_it_is_srgb(dd_test* t)
{
	lfpng_spec spec = lfpng_spec_default();
	lfp_sink sink;
	lf_decode_outcome outcome;

	/* Linear, so mid-grey shows lighter: 255 * (128 / 255) ^ (1 / 2.2), rounded. */
	lft_begin(t);
	spec.colour_type = LFPNG_GRAY;
	spec.width = 1;
	spec.height = 1;
	spec.gamma = 1.0;
	DD_EXPECT_OK(t, decode_row(t, &spec, lft_u8s(1, 128), NULL, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 186, 186, 186, 255));
	lfp_sink_free(&sink);

	spec.srgb = true;
	DD_EXPECT_OK(t, decode_row(t, &spec, lft_u8s(1, 128), NULL, &sink, &outcome));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 0, 0, 128, 128, 128, 255));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void png_colours_are_mapped_to_srgb_by_its_iccp_profile_when_asked_in_place_of_its_gamma(dd_test* t)
{
	lfpng_spec spec = lfpng_spec_default();
	lf_decode_options options = lf_decode_options_default();
	dd_view_u8 row;
	lfp_sink mapped;
	lfp_sink plain;
	lfp_sink gamma_alone;
	lf_decode_outcome outcome;

	lft_begin(t);
	spec.width = 2;
	spec.height = 1;
	spec.icc = lft_icc_display_p3();
	/* Linear, so the gamma alone would lighten the picture: the profile's own curve takes its place. */
	spec.gamma = 1.0;
	/* Display P3's (187, 105, 62) is sRGB's (200, 100, 50); P3's red is past sRGB's, and clips to it. */
	row = lft_u8s(6, 187, 105, 62, 255, 0, 0);

	options.map_to_srgb = true;
	DD_EXPECT_OK(t, decode_row(t, &spec, row, &options, &mapped, &outcome));
	DD_EXPECT(t, outcome.frame.profile_mapped);
	DD_EXPECT(t, near(channel(&mapped, 0, 0, 0), 50, 2) && near(channel(&mapped, 0, 0, 1), 100, 2) &&
	                 near(channel(&mapped, 0, 0, 2), 200, 2));
	DD_EXPECT(t, lfp_sink_pixel_is(&mapped, 1, 0, 0, 0, 255, 255));
	DD_EXPECT(t, lfp_sink_padding_untouched(&mapped));

	/* Without the option the profile changes nothing: the gamma corrects the picture as it would without it. */
	DD_EXPECT_OK(t, decode_row(t, &spec, row, NULL, &plain, &outcome));
	DD_EXPECT(t, !outcome.frame.profile_mapped);
	spec.icc = dd_view_u8_make(NULL, 0);
	DD_EXPECT_OK(t, decode_row(t, &spec, row, NULL, &gamma_alone, &outcome));
	DD_EXPECT_BYTES(t, lfp_sink_bytes(&gamma_alone), lfp_sink_bytes(&plain));
	DD_EXPECT(t,
	          !lfp_sink_pixel_is(&plain, 0, 0, (uint32_t)channel(&mapped, 0, 0, 0), (uint32_t)channel(&mapped, 0, 0, 1),
	                             (uint32_t)channel(&mapped, 0, 0, 2), (uint32_t)channel(&mapped, 0, 0, 3)));
	lfp_sink_free(&gamma_alone);
	lfp_sink_free(&plain);
	lfp_sink_free(&mapped);
	lft_end(t);
}

/* BT.2020 primaries, full range, and the transfer and matrix given. */
static dd_view_u8 cicp(uint32_t transfer, uint32_t matrix)
{
	return lft_u8s(4, 9, (int)transfer, (int)matrix, 1);
}

static void png_is_hdr_by_the_cicp_chunk_libpng_keeps_as_its_decode_finds_it(dd_test* t)
{
	static const lfpng_colour colours[2] = {{10, 20, 30}, {40, 50, 60}};
	static const char* const names[9] = {"no cICP",
	                                     "PQ",
	                                     "HLG",
	                                     "sRGB's transfer",
	                                     "a matrix other than RGB's",
	                                     "a damaged CRC",
	                                     "a damaged one, then a whole one",
	                                     "after PLTE",
	                                     "before PLTE"};
	static const bool hdr[9] = {false, true, true, false, false, false, true, false, true};
	lfpng_spec plain_spec = lfpng_spec_default();
	lfpng_spec palette_spec = lfpng_spec_default();
	dd_view_u8 plain;
	dd_view_u8 palette;
	dd_view_u8 whole_then;
	dd_view_u8 row;
	dd_view_u8 files[9];
	size_t at_idat;
	size_t i;

	lft_begin(t);
	plain = rgb_png(t, &plain_spec);
	at_idat = find_chunk(plain, "IDAT");
	palette_spec.colour_type = LFPNG_PALETTE;
	palette_spec.width = 3;
	palette_spec.height = 1;
	palette_spec.palette = colours;
	palette_spec.palette_count = 2;
	row = lft_u8s(3, 1, 0, 1);
	palette = write_png(t, &palette_spec, &row, 1);
	whole_then = splice(plain, at_idat, "cICP", cicp(16, 0), false);

	files[0] = plain;
	files[1] = splice(plain, at_idat, "cICP", cicp(16, 0), false);
	files[2] = splice(plain, at_idat, "cICP", cicp(18, 0), false);
	files[3] = splice(plain, at_idat, "cICP", cicp(13, 0), false);
	files[4] = splice(plain, at_idat, "cICP", cicp(16, 1), false);
	files[5] = splice(plain, at_idat, "cICP", cicp(16, 0), true);
	files[6] = splice(whole_then, at_idat, "cICP", cicp(16, 0), true);
	files[7] = splice(palette, find_chunk(palette, "IDAT"), "cICP", cicp(16, 0), false);
	files[8] = splice(palette, find_chunk(palette, "PLTE"), "cICP", cicp(16, 0), false);

	for (i = 0; i < 9; ++i)
	{
		const lf_scan_record scanned = lft_scan(t, files[i], NULL);
		const bool scanned_hdr = (scanned.flags & LF_SCAN_HDR) != 0;
		lfp_sink sink;
		lf_decode_outcome outcome;
		dd_error error;
		dd_status status;

		png_sink_init(&sink, t);
		status = lfp_decode(t, files[i], NULL, &sink, &outcome, &error);
		if ((scanned.flags & LF_SCAN_SUCCESS) == 0 || status != DD_OK || scanned_hdr != hdr[i] ||
		    outcome.frame.has_hdr != hdr[i])
		{
			dd_test_note(t, names[i]);
		}
		DD_EXPECT(t, (scanned.flags & LF_SCAN_SUCCESS) != 0 && status == DD_OK);
		DD_EXPECT(t, scanned_hdr == hdr[i]);
		DD_EXPECT(t, outcome.frame.has_hdr == hdr[i]);
		lfp_sink_free(&sink);
	}
	lft_end(t);
}

static void png_interlaced_decodes_whole_saying_libpng_warned(dd_test* t)
{
	lfpng_spec spec = lfpng_spec_default();
	lfp_sink plain;
	lfp_sink interlaced;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	spec.width = 9;
	spec.height = 9;
	png_sink_init(&plain, t);
	DD_EXPECT_OK(t, lfp_decode(t, rgb_png(t, &spec), NULL, &plain, &outcome, &error));

	spec.interlaced = true;
	png_sink_init(&interlaced, t);
	DD_EXPECT_OK(t, lfp_decode(t, rgb_png(t, &spec), NULL, &interlaced, &outcome, &error));
	DD_EXPECT_BYTES(t, lfp_sink_bytes(&plain), lfp_sink_bytes(&interlaced));
	DD_EXPECT(t, lfp_sink_warned(&interlaced, "Interlace handling should be turned on"));
	lfp_sink_free(&interlaced);
	lfp_sink_free(&plain);
	lft_end(t);
}

static void png_orientation_is_the_last_exifs_after_the_image_data_too(dd_test* t)
{
	lfpng_spec spec = lfpng_spec_default();
	dd_view_u8 file;
	dd_view_u8 before;
	dd_view_u8 after;
	dd_view_u8 both;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	file = rgb_png(t, &spec);
	before = splice(file, find_chunk(file, "IDAT"), "eXIf", orientation_exif(6), false);
	after = splice(file, find_chunk(file, "IEND"), "eXIf", orientation_exif(3), false);
	both = splice(before, find_chunk(before, "IEND"), "eXIf", orientation_exif(8), false);

	png_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, before, NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 6, outcome.frame.orientation);
	DD_EXPECT(t, sink.frame.orientation == DD_ORIENTATION_RIGHT_TOP && sink.exif_len > 0);
	DD_EXPECT(t, !lft_contains(dd_view_u8_make((const uint8_t*)&outcome, sizeof outcome), orientation_exif(6)));
	lfp_sink_free(&sink);

	png_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, after, NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 3, outcome.frame.orientation);
	lfp_sink_free(&sink);

	png_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, both, NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 8, outcome.frame.orientation);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void png_cut_short_is_reported_keeping_the_warnings_given_before(dd_test* t)
{
	lfpng_spec spec = lfpng_spec_default();
	dd_view_u8 file;
	dd_view_u8 damaged;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;
	dd_status status;

	lft_begin(t);
	spec.width = 64;
	spec.height = 64;
	file = rgb_png(t, &spec);

	/* A damaged tEXt before the image data gives a warning, then the file ends inside it. */
	damaged = splice(file, find_chunk(file, "IDAT"), "tEXt", lft_lit("Comment\0x", 9), true);
	damaged = lft_cut(damaged, find_chunk(damaged, "IDAT") + 8 + 20);
	png_sink_init(&sink, t);
	memset(&error, 0, sizeof error);
	status = lfp_decode(t, damaged, NULL, &sink, &outcome, &error);
	DD_EXPECT(t, status != DD_OK && status != DD_REFUSED);
	DD_EXPECT(t, outcome.truncated);
	DD_EXPECT(t, error.text[0] != '\0');
	DD_EXPECT(t, lfp_sink_warned(&sink, "CRC"));
	DD_EXPECT_EQ_U64(t, 1, sink.calls);
	lfp_sink_free(&sink);

	/* Cut before the header ends. */
	png_sink_init(&sink, t);
	DD_EXPECT(t, lfp_decode(t, lft_cut(file, 20), NULL, &sink, &outcome, &error) != DD_OK && outcome.truncated);
	DD_EXPECT_EQ_U64(t, 0, sink.calls);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void png_damaged_is_reported_and_a_damaged_ancillary_chunk_skipped(dd_test* t)
{
	lfpng_spec spec = lfpng_spec_default();
	dd_view_u8 file;
	dd_slice_u8 signature;
	dd_slice_u8 header;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	file = rgb_png(t, &spec);

	/* Starts as a PNG does, but the rest of the signature is wrong. */
	signature = lft_dup(file);
	lft_poke(signature, 4, 'X');
	png_sink_init(&sink, t);
	memset(&error, 0, sizeof error);
	DD_EXPECT(t, lfp_decode(t, lft_view(signature), NULL, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT(t, !outcome.truncated && error.text[0] != '\0');
	DD_EXPECT_EQ_U64(t, 0, sink.calls);
	lfp_sink_free(&sink);

	/* The header's CRC is wrong: libpng will not go on. */
	header = lft_dup(file);
	if (header.len > 29)
	{
		header.p[29] ^= 0xFF;
	}
	png_sink_init(&sink, t);
	memset(&error, 0, sizeof error);
	DD_EXPECT(t, lfp_decode(t, lft_view(header), NULL, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT(t, !outcome.truncated && error.text[0] != '\0');
	lfp_sink_free(&sink);

	/* A tEXt whose CRC is wrong is skipped with a warning, and the image decodes. */
	png_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, splice(file, find_chunk(file, "IDAT"), "tEXt", lft_lit("Comment\0x", 9), true), NULL,
	                           &sink, &outcome, &error));
	DD_EXPECT(t, lfp_sink_warned(&sink, "CRC"));
	DD_EXPECT(t, lfp_sink_pixel_is(&sink, 2, 1, 7, 100, 160, 255));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void png_sink_is_asked_once_from_the_header_alone_and_the_decode_stops_if_it_refuses(dd_test* t)
{
	lfpng_spec spec = lfpng_spec_default();
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	spec.width = 5;
	spec.height = 4;
	png_sink_init(&sink, t);
	sink.refuse = true;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_REFUSED, lfp_decode(t, rgb_png(t, &spec), NULL, &sink, &outcome, &error));
	DD_EXPECT(t, error.text[0] == '\0');
	DD_EXPECT_EQ_U64(t, 1, sink.calls);
	DD_EXPECT_EQ_U64(t, 5, sink.frame.width);
	DD_EXPECT_EQ_U64(t, 4, sink.frame.height);
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRA8, sink.frame.format);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void png_says_out_of_memory_when_its_row_table_cannot_be_allocated(dd_test* t)
{
	/* A tall one-pixel column: its row table is larger than the scratch keeps once the 64 KB window is taken. */
	const size_t size = (size_t)64 * 1024 + 4096;
	uint8_t* memory;
	dd_view_u8 file;
	dd_arena scratch;
	lft_file input;
	lfp_sink sink;
	lf_image_sink table;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	file = lft_cat(4, lft_png_signature(), lft_png_chunk_of("IHDR", lft_png_ihdr(1, 1024, 6), false),
	               lft_png_chunk_of("IDAT", lft_zeros(8), false), lft_png_chunk_of("IEND", lft_zeros(0), false));
	memory = (uint8_t*)dd_alloc(t->alloc, size);
	if (DD_EXPECT(t, memory != NULL))
	{
		dd_arena_init(&scratch, dd_slice_u8_make(memory, size));
		lft_file_init(&input, file);
		png_sink_init(&sink, t);
		table = lfp_sink_table(&sink);
		memset(&error, 0, sizeof error);
		DD_EXPECT_STATUS(t, DD_LIMIT, lf_decode(&input.reader, NULL, t->alloc, &scratch, &table, &outcome, &error));
		DD_EXPECT_STR(t, "out of memory", dd_string_cstr(error.text));
		lfp_sink_free(&sink);
		dd_free(t->alloc, memory, size);
	}
	lft_end(t);
}

static const dd_test_case png_decode_cases[] = {
	{"native_png_keeps_packed_palettes_alpha_and_interlaced_rows",
     native_png_keeps_packed_palettes_alpha_and_interlaced_rows},
	{"native_png_reports_a_damaged_ihdr_through_its_status", native_png_reports_a_damaged_ihdr_through_its_status},
	{"png_rgb_decodes_to_opaque_bgra", png_rgb_decodes_to_opaque_bgra},
	{"png_alpha_stays_straight", png_alpha_stays_straight},
	{"png_gray_gray_alpha_and_low_bit_depths_expand_to_bgra", png_gray_gray_alpha_and_low_bit_depths_expand_to_bgra},
	{"png_takes_a_palettes_colours_and_transparency_from_trns",
     png_takes_a_palettes_colours_and_transparency_from_trns},
	{"png_scales_16_bits_a_channel_to_8", png_scales_16_bits_a_channel_to_8},
	{"png_keeps_sixteen_bits_a_channel_for_a_caller_that_takes_them",
     png_keeps_sixteen_bits_a_channel_for_a_caller_that_takes_them},
	{"png_cicp_marking_pq_or_hlg_maps_to_sdr", png_cicp_marking_pq_or_hlg_maps_to_sdr},
	{"png_keeps_its_hdr_signal_and_what_its_chunks_say_of_it_for_a_caller_that_keeps_hdr",
     png_keeps_its_hdr_signal_and_what_its_chunks_say_of_it_for_a_caller_that_keeps_hdr},
	{"png_own_gamma_is_corrected_for_an_srgb_display_unless_it_says_it_is_srgb",
     png_own_gamma_is_corrected_for_an_srgb_display_unless_it_says_it_is_srgb},
	{"png_colours_are_mapped_to_srgb_by_its_iccp_profile_when_asked_in_place_of_its_gamma",
     png_colours_are_mapped_to_srgb_by_its_iccp_profile_when_asked_in_place_of_its_gamma},
	{"png_is_hdr_by_the_cicp_chunk_libpng_keeps_as_its_decode_finds_it",
     png_is_hdr_by_the_cicp_chunk_libpng_keeps_as_its_decode_finds_it},
	{"png_interlaced_decodes_whole_saying_libpng_warned", png_interlaced_decodes_whole_saying_libpng_warned},
	{"png_orientation_is_the_last_exifs_after_the_image_data_too",
     png_orientation_is_the_last_exifs_after_the_image_data_too},
	{"png_cut_short_is_reported_keeping_the_warnings_given_before",
     png_cut_short_is_reported_keeping_the_warnings_given_before},
	{"png_damaged_is_reported_and_a_damaged_ancillary_chunk_skipped",
     png_damaged_is_reported_and_a_damaged_ancillary_chunk_skipped},
	{"png_sink_is_asked_once_from_the_header_alone_and_the_decode_stops_if_it_refuses",
     png_sink_is_asked_once_from_the_header_alone_and_the_decode_stops_if_it_refuses},
	{"png_says_out_of_memory_when_its_row_table_cannot_be_allocated",
     png_says_out_of_memory_when_its_row_table_cannot_be_allocated},
};

const dd_test_suite lf_png_decode_suite = {"png_decode", png_decode_cases,
                                           sizeof png_decode_cases / sizeof png_decode_cases[0]};
