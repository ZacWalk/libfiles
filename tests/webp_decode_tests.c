// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Decoding WebPs: lossy and lossless, with and without alpha, to NV12 with an odd edge cropped, reduced while
// decoding to lf_scaled_size_for's size, the orientation from an EXIF chunk, an animation's first frame, and what a
// decode reports for a file cut short or a refusal; and reading how a WebP was compressed. The files are libwebp's own,
// written by its encoder and mux through webp_reference.h, and the pixels expected are what libwebp's own decoders make
// of them. Built only with libwebp.

#include "lf_pixels_support.h"
#include "lf_test_support.h"
#include "webp_reference.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"
#include "libfiles/scan.h"

#include <string.h>

static dd_view_u8 encode(dd_test* t, int32_t width, int32_t height, bool alpha, bool lossless)
{
	lft_buf b = lft_builder();

	DD_EXPECT(t, lfw_encode(width, height, alpha, lossless, &b));
	return lft_buf_view(&b);
}

static dd_view_u8 with_exif(dd_test* t, dd_view_u8 file, dd_view_u8 exif)
{
	lft_buf b = lft_builder();

	DD_EXPECT(t, lfw_with_exif(file, exif, &b));
	return lft_buf_view(&b);
}

static dd_view_u8 animation(dd_test* t)
{
	lft_buf b = lft_builder();

	DD_EXPECT(t, lfw_animation(&b));
	return lft_buf_view(&b);
}

/* A little-endian TIFF stream with one entry: the orientation. */
static dd_view_u8 orientation_exif(uint32_t value)
{
	return lft_cat(9, lft_lit("II", 2), lft_le16(42), lft_le32(8), lft_le16(1), lft_le16(0x0112), lft_le16(3),
	               lft_le32(1), lft_cat(2, lft_le16(value), lft_le16(0)), lft_le32(0));
}

/* A sink for whatever the decoder asks, twelve bytes of padding past each row. */
static void webp_sink_init(lfp_sink* s, dd_test* t)
{
	lfp_sink_init(s, t);
	s->padding = 12;
}

/* Every row's pixels, without the padding, in the test's arena. */
static dd_view_u8 rows_of(const lfp_sink* s, size_t row_bytes, size_t count)
{
	lft_buf b = lft_builder();
	size_t y;

	for (y = 0; y < count && y < s->rows && s->memory != NULL; ++y)
	{
		lft_put(&b, dd_view_u8_make(lfp_sink_row(s, y), row_bytes));
	}
	return lft_buf_view(&b);
}

static bool padding_kept(const lfp_sink* s, size_t row_bytes, size_t count)
{
	size_t y;
	size_t x;

	if (s->memory == NULL || count > s->rows)
	{
		return false;
	}
	for (y = 0; y < count; ++y)
	{
		for (x = row_bytes; x < s->stride; ++x)
		{
			if (lfp_sink_row(s, y)[x] != LFP_UNTOUCHED)
			{
				return false;
			}
		}
	}
	return true;
}

static lf_decode_options targeted(uint32_t width, uint32_t height, bool nv12)
{
	lf_decode_options options = lf_decode_options_default();

	options.target_width = width;
	options.target_height = height;
	options.allow_nv12 = nv12;
	return options;
}

static void webp_header_probes_match_the_codec_without_reading_image_data(dd_test* t)
{
	uint32_t pass;

	lft_begin(t);
	for (pass = 0; pass < 4; ++pass)
	{
		const bool lossless = pass / 2 == 1;
		const bool alpha = pass % 2 == 1;
		const dd_view_u8 file = encode(t, 9, 8, alpha, lossless);
		size_t size;

		for (size = 0; size <= 64 && size <= file.len; ++size)
		{
			const dd_view_u8 part = lft_cut(file, size);
			lfw_features expected;
			lf_webp_header header;
			lft_file input;
			bool valid;
			bool probed;

			memset(&expected, 0, sizeof expected);
			memset(&header, 0, sizeof header);
			valid = lfw_features_of(part, &expected);
			lft_file_init(&input, part);
			probed = lf_probe_webp_header(&input.reader, &header);
			DD_EXPECT(t, probed == valid);
			if (probed && valid)
			{
				DD_EXPECT(t, header.width == expected.width && header.height == expected.height);
				DD_EXPECT(t, header.has_alpha == expected.has_alpha);
				DD_EXPECT(t, header.has_animation == expected.has_animation);
			}
		}
	}
	lft_end(t);
}

static void webp_native_thumbnails_round_down_and_bare_bitstreams_remain_decodable(dd_test* t)
{
	lf_decode_options options = lf_decode_options_default();
	dd_view_u8 file;
	lfp_sink sink;
	lfp_sink raw_sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	file = encode(t, 9, 8, false, true);
	options.target_width = 4;
	options.target_height = 4;
	options.round_webp_size_down = true;
	webp_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, &options, &sink, &outcome, &error));
	DD_EXPECT(t, outcome.frame.width == 4 && outcome.frame.height == 3);
	if (DD_EXPECT(t, file.len > 20))
	{
		options.source_format = LF_IMAGE_FORMAT_WEBP;
		webp_sink_init(&raw_sink, t);
		DD_EXPECT_OK(t, lfp_decode(t, lft_from(file, 20), &options, &raw_sink, &outcome, &error));
		DD_EXPECT_BYTES(t, lfp_sink_bytes(&sink), lfp_sink_bytes(&raw_sink));
		lfp_sink_free(&raw_sink);
	}
	lfp_sink_free(&sink);
	lft_end(t);
}

static bool scaled_is(uint32_t width, uint32_t height, uint32_t target_width, uint32_t target_height,
                      uint32_t expected_width, uint32_t expected_height)
{
	const lf_image_size scaled = lf_scaled_size_for(width, height, target_width, target_height);

	return scaled.width == expected_width && scaled.height == expected_height;
}

static void scaled_size_for_fits_a_source_within_a_target_as_diffractors_scale_dimensions_does(dd_test* t)
{
	DD_EXPECT(t, scaled_is(37, 23, 10, 10, 10, 6));
	DD_EXPECT(t, scaled_is(4000, 3000, 1920, 1080, 1440, 1080));
	DD_EXPECT(t, scaled_is(100, 50, 99, 1000, 99, 50));
	DD_EXPECT(t, scaled_is(3, 1, 1, 1, 1, 1));
	DD_EXPECT(t, scaled_is(16383, 1, 100, 100, 100, 1));

	/* Not smaller in either dimension, or no target: the source. */
	DD_EXPECT(t, scaled_is(100, 50, 200, 200, 100, 50));
	DD_EXPECT(t, scaled_is(100, 50, 100, 50, 100, 50));
	DD_EXPECT(t, scaled_is(1, 1, 1, 1, 1, 1));
	DD_EXPECT(t, scaled_is(100, 50, 0, 10, 100, 50));
	DD_EXPECT(t, scaled_is(100, 50, 10, 0, 100, 50));
}

static void webp_decodes_to_bgrx_or_bgra_with_straight_alpha_as_libwebp_decodes_it(dd_test* t)
{
	dd_view_u8 lossless;
	lft_buf expected;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;
	uint32_t pass;

	DD_EXPECT(t, lf_can_decode(LF_IMAGE_FORMAT_WEBP));
	lft_begin(t);
	for (pass = 0; pass < 4; ++pass)
	{
		const bool is_lossless = pass / 2 == 1;
		const bool alpha = pass % 2 == 1;
		const dd_view_u8 file = encode(t, 37, 23, alpha, is_lossless);
		lft_buf simple = lft_builder();
		int32_t width = 0;
		int32_t height = 0;

		webp_sink_init(&sink, t);
		memset(&error, 0, sizeof error);
		DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &sink, &outcome, &error));
		DD_EXPECT(t, !outcome.truncated && error.text[0] == '\0');
		DD_EXPECT_EQ_U64(t, 1, sink.calls);
		DD_EXPECT_EQ_U64(t, alpha ? DD_PIXEL_BGRA8 : DD_PIXEL_BGRX8, outcome.frame.format);
		DD_EXPECT(t, !outcome.frame.limited_range);
		DD_EXPECT_EQ_U64(t, 37, outcome.frame.width);
		DD_EXPECT_EQ_U64(t, 23, outcome.frame.height);
		DD_EXPECT_EQ_U64(t, 37, outcome.frame.source_width);
		DD_EXPECT_EQ_U64(t, DD_ORIENTATION_TOP_LEFT, outcome.frame.orientation);
		DD_EXPECT(t, lfw_decode_bgra(file, &simple, &width, &height));
		DD_EXPECT_BYTES(t, lft_buf_view(&simple), rows_of(&sink, 37 * 4, 23));
		DD_EXPECT(t, padding_kept(&sink, 37 * 4, 23));
		lfp_sink_free(&sink);
	}

	/* Lossless keeps every byte it was given, alpha included. */
	lossless = encode(t, 37, 23, true, true);
	webp_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, lossless, NULL, &sink, &outcome, &error));
	expected = lft_builder();
	lfw_make_bgra(37, 23, true, &expected);
	DD_EXPECT_BYTES(t, lft_buf_view(&expected), rows_of(&sink, 37 * 4, 23));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void webp_opaque_lossy_decodes_to_limited_range_nv12_when_asked_an_odd_edge_cropped(dd_test* t)
{
	const lf_decode_options options = targeted(0, 0, true);
	dd_view_u8 file;
	lft_buf expected;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	file = encode(t, 37, 23, false, false);
	webp_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, &options, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_NV12, outcome.frame.format);
	DD_EXPECT(t, outcome.frame.limited_range);
	DD_EXPECT_EQ_U64(t, 36, outcome.frame.width);
	DD_EXPECT_EQ_U64(t, 22, outcome.frame.height);
	DD_EXPECT_EQ_U64(t, 37, outcome.frame.source_width);
	DD_EXPECT_EQ_U64(t, 23, outcome.frame.source_height);

	/* libwebp's own planes, cropped to the even size, and the chroma interleaved. */
	expected = lft_builder();
	DD_EXPECT(t, lfw_decode_nv12(file, 36, 22, &expected));
	DD_EXPECT_BYTES(t, lft_buf_view(&expected), rows_of(&sink, 36, 33));
	DD_EXPECT(t, padding_kept(&sink, 36, 33));
	lfp_sink_free(&sink);
	lft_end(t);
}

/* The format a decode of the file writes; NV12 where the decode fails, which no case expects of a failure. */
static dd_pixel_format format_for(dd_test* t, dd_view_u8 file, lf_decode_options options)
{
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;
	dd_status status;

	webp_sink_init(&sink, t);
	status = lfp_decode(t, file, &options, &sink, &outcome, &error);
	lfp_sink_free(&sink);
	return status == DD_OK ? outcome.frame.format : DD_PIXEL_NV12;
}

static void webp_is_not_decoded_to_nv12_with_alpha_lossless_reduced_too_small_or_unasked(dd_test* t)
{
	lft_begin(t);
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRA8, format_for(t, encode(t, 37, 23, true, false), targeted(0, 0, true)));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, format_for(t, encode(t, 37, 23, false, true), targeted(0, 0, true)));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, format_for(t, encode(t, 37, 23, false, false), targeted(10, 10, true)));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, format_for(t, encode(t, 1, 23, false, false), targeted(0, 0, true)));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, format_for(t, encode(t, 37, 23, false, false), targeted(0, 0, false)));

	/* A target the image already fits does not reduce it, so NV12 stays. */
	DD_EXPECT_EQ_U64(t, DD_PIXEL_NV12, format_for(t, encode(t, 37, 23, false, false), targeted(500, 500, true)));
	lft_end(t);
}

static void webp_is_reduced_while_it_decodes_to_scaled_size_fors_size(dd_test* t)
{
	static const uint32_t whole[4][2] = {{0, 10}, {10, 0}, {37, 23}, {100, 100}};
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;
	uint32_t pass;
	size_t k;

	lft_begin(t);
	for (pass = 0; pass < 2; ++pass)
	{
		const dd_view_u8 file = encode(t, 37, 23, pass == 1, false);
		const lf_decode_options options = targeted(10, 10, false);
		lft_buf expected = lft_builder();

		webp_sink_init(&sink, t);
		DD_EXPECT_OK(t, lfp_decode(t, file, &options, &sink, &outcome, &error));
		DD_EXPECT_EQ_U64(t, 10, outcome.frame.width);
		DD_EXPECT_EQ_U64(t, 6, outcome.frame.height);
		DD_EXPECT_EQ_U64(t, 37, outcome.frame.source_width);
		DD_EXPECT_EQ_U64(t, 1, outcome.frame.scale_denominator);

		/* libwebp's scaler, asked directly for the same size. */
		DD_EXPECT(t, lfw_decode_scaled_bgra(file, 10, 6, &expected));
		DD_EXPECT_BYTES(t, lft_buf_view(&expected), rows_of(&sink, 10 * 4, 6));
		DD_EXPECT(t, padding_kept(&sink, 10 * 4, 6));
		lfp_sink_free(&sink);
	}

	/* A target with a zero edge, or one the image already fits, decodes it whole. */
	for (k = 0; k < 4; ++k)
	{
		const lf_decode_options options = targeted(whole[k][0], whole[k][1], false);

		webp_sink_init(&sink, t);
		DD_EXPECT_OK(t, lfp_decode(t, encode(t, 37, 23, false, false), &options, &sink, &outcome, &error));
		DD_EXPECT(t, outcome.frame.width == 37 && outcome.frame.height == 23);
		lfp_sink_free(&sink);
	}
	lft_end(t);
}

static void webp_orientation_is_its_first_exif_chunks_with_or_without_a_jpeg_signature(dd_test* t)
{
	dd_view_u8 plain;
	dd_view_u8 tiff;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	plain = with_exif(t, encode(t, 37, 23, false, false), orientation_exif(6));
	webp_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, plain, NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 6, outcome.frame.orientation);
	DD_EXPECT_EQ_U64(t, 6, sink.frame.orientation);
	DD_EXPECT(t, sink.exif_len != SIZE_MAX);
	if (sink.exif_len != SIZE_MAX)
	{
		DD_EXPECT_BYTES(t, orientation_exif(6), dd_view_u8_make(sink.exif, sink.exif_len));
	}
	/* What the decode did is a record: it holds none of the file's EXIF bytes. */
	DD_EXPECT(t, !lft_contains(dd_view_u8_make((const uint8_t*)&outcome, sizeof outcome), orientation_exif(6)));
	lfp_sink_free(&sink);

	tiff = orientation_exif(3);
	webp_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, with_exif(t, encode(t, 37, 23, true, true), lft_cat(2, lft_lit("Exif\0\0", 6), tiff)),
	                           NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 3, outcome.frame.orientation);
	if (sink.exif_len != SIZE_MAX)
	{
		DD_EXPECT_BYTES(t, tiff, dd_view_u8_make(sink.exif, sink.exif_len));
	}
	lfp_sink_free(&sink);

	/* A chunk with no orientation, and none at all, leave the image as stored. */
	webp_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, with_exif(t, encode(t, 37, 23, false, false), lft_lit("II*\0\x08\0\0\0\0\0", 10)),
	                           NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 1, outcome.frame.orientation);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void webp_cut_short_or_damaged_is_reported_and_refused_when_the_sink_refuses(dd_test* t)
{
	const lf_decode_options nv12 = targeted(0, 0, true);
	dd_view_u8 file;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	file = encode(t, 64, 48, false, false);

	webp_sink_init(&sink, t);
	memset(&error, 0, sizeof error);
	DD_EXPECT(t, lfp_decode(t, lft_cut(file, file.len / 2), NULL, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT(t, outcome.truncated);
	DD_EXPECT(t, error.text[0] != '\0');
	DD_EXPECT_EQ_U64(t, 1, sink.calls);
	lfp_sink_free(&sink);

	/* Too short for its header: not asked for memory at all. */
	webp_sink_init(&sink, t);
	memset(&error, 0, sizeof error);
	DD_EXPECT(t, lfp_decode(t, lft_cut(file, 20), NULL, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT(t, error.text[0] != '\0');
	DD_EXPECT_EQ_U64(t, 0, sink.calls);
	lfp_sink_free(&sink);

	webp_sink_init(&sink, t);
	sink.refuse = true;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_REFUSED, lfp_decode(t, file, &nv12, &sink, &outcome, &error));
	DD_EXPECT(t, error.text[0] == '\0');
	DD_EXPECT_EQ_U64(t, 1, sink.calls);
	DD_EXPECT_EQ_U64(t, DD_PIXEL_NV12, sink.frame.format);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void webp_animated_first_frame_decodes_at_its_canvas_size_and_scans_as_an_animation(dd_test* t)
{
	lf_decode_options options = lf_decode_options_default();
	dd_view_u8 file;
	dd_view_u8 rows;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;
	size_t i;
	bool black = true;

	lft_begin(t);
	file = animation(t);
	DD_EXPECT(t, file.len != 0);

	/* Asked for less, as a thumbnail asks: the animation decoder does not scale. */
	options.target_width = 8;
	options.target_height = 8;
	webp_sink_init(&sink, t);
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, lfp_decode(t, file, &options, &sink, &outcome, &error));
	DD_EXPECT(t, error.text[0] == '\0');
	DD_EXPECT_EQ_U64(t, 1, sink.calls);
	DD_EXPECT_EQ_U64(t, 16, sink.frame.width);
	DD_EXPECT_EQ_U64(t, 16, sink.frame.height);

	/* The first frame's black, opaque, in every pixel. */
	rows = rows_of(&sink, 16 * 4, 16);
	DD_EXPECT_EQ_U64(t, 16 * 16 * 4, rows.len);
	for (i = 0; i + 3 < rows.len; i += 4)
	{
		black = black && rows.p[i] == 0 && rows.p[i + 1] == 0 && rows.p[i + 2] == 0 && rows.p[i + 3] == 0xFF;
	}
	DD_EXPECT(t, black);
	lfp_sink_free(&sink);

	DD_EXPECT(t, (lft_scan(t, file, NULL).flags & LF_SCAN_ANIMATED) != 0);
	DD_EXPECT(t, (lft_scan(t, encode(t, 16, 16, false, true), NULL).flags & LF_SCAN_ANIMATED) == 0);

	/* The demuxer reads only a whole file: one cut short says so. */
	webp_sink_init(&sink, t);
	DD_EXPECT(t, lfp_decode(t, lft_cut(file, file.len - 10), NULL, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT(t, outcome.truncated);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void webp_compression_is_read_so_it_can_be_written_again_as_it_was(dd_test* t)
{
	static const float qualities[3] = {20.0f, 60.0f, 95.0f};
	static const uint8_t not_webp[8] = {'R', 'I', 'F', 'F', 0, 0, 0, 0};
	lf_webp_compression read;
	int32_t previous = -1;
	size_t k;

	lft_begin(t);
	memset(&read, 0, sizeof read);
	DD_EXPECT(t, lf_read_webp_compression(encode(t, 64, 48, true, true), &read) && read.lossless);

	/* libwebp's own estimate, from the quantizers: near the quality asked, and higher for a higher one. */
	for (k = 0; k < 3; ++k)
	{
		lft_buf file = lft_builder();
		const int32_t quality = (int32_t)qualities[k];
		int32_t off;

		DD_EXPECT(t, lfw_encode_quality(64, 48, qualities[k], &file));
		memset(&read, 0, sizeof read);
		if (!DD_EXPECT(t, lf_read_webp_compression(lft_buf_view(&file), &read)))
		{
			continue;
		}
		DD_EXPECT(t, !read.lossless);
		off = read.quality - quality;
		DD_EXPECT(t, off >= -20 && off <= 20);
		DD_EXPECT(t, read.quality > previous);
		previous = read.quality;
	}

	/* Lossy with alpha, in the extended format, reads the same way. */
	memset(&read, 0, sizeof read);
	DD_EXPECT(t, lf_read_webp_compression(encode(t, 64, 48, true, false), &read) && !read.lossless && read.quality > 0);

	DD_EXPECT(t, !lf_read_webp_compression(animation(t), &read));
	DD_EXPECT(t, !lf_read_webp_compression(dd_view_u8_make(not_webp, sizeof not_webp), &read));
	lft_end(t);
}

static void webp_from_a_stream_decodes_as_from_memory(dd_test* t)
{
	dd_view_u8 file;
	lft_file source;
	lfp_blocked_reader blocked;
	lfp_sink from_memory;
	lfp_sink from_stream;
	lf_decode_outcome memory_outcome;
	lf_decode_outcome stream_outcome;
	dd_error error;

	lft_begin(t);
	file = with_exif(t, encode(t, 37, 23, true, false), orientation_exif(8));
	webp_sink_init(&from_memory, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &from_memory, &memory_outcome, &error));

	/* The same file handed over at most 4096 bytes a read, as a reader over a stream hands it. */
	lft_file_init(&source, file);
	lfp_blocked_reader_init(&blocked, &source.reader, 4096);
	webp_sink_init(&from_stream, t);
	DD_EXPECT_OK(t, lfp_decode_reader(t, &blocked.reader, NULL, &from_stream, &stream_outcome, &error));
	DD_EXPECT_EQ_U64(t, 8, stream_outcome.frame.orientation);
	DD_EXPECT_BYTES(t, lfp_sink_bytes(&from_memory), lfp_sink_bytes(&from_stream));
	lfp_sink_free(&from_stream);
	lfp_sink_free(&from_memory);
	lft_end(t);
}

static const dd_test_case webp_decode_cases[] = {
	{"webp_header_probes_match_the_codec_without_reading_image_data",
     webp_header_probes_match_the_codec_without_reading_image_data},
	{"webp_native_thumbnails_round_down_and_bare_bitstreams_remain_decodable",
     webp_native_thumbnails_round_down_and_bare_bitstreams_remain_decodable},
	{"scaled_size_for_fits_a_source_within_a_target_as_diffractors_scale_dimensions_does",
     scaled_size_for_fits_a_source_within_a_target_as_diffractors_scale_dimensions_does},
	{"webp_decodes_to_bgrx_or_bgra_with_straight_alpha_as_libwebp_decodes_it",
     webp_decodes_to_bgrx_or_bgra_with_straight_alpha_as_libwebp_decodes_it},
	{"webp_opaque_lossy_decodes_to_limited_range_nv12_when_asked_an_odd_edge_cropped",
     webp_opaque_lossy_decodes_to_limited_range_nv12_when_asked_an_odd_edge_cropped},
	{"webp_is_not_decoded_to_nv12_with_alpha_lossless_reduced_too_small_or_unasked",
     webp_is_not_decoded_to_nv12_with_alpha_lossless_reduced_too_small_or_unasked},
	{"webp_is_reduced_while_it_decodes_to_scaled_size_fors_size",
     webp_is_reduced_while_it_decodes_to_scaled_size_fors_size},
	{"webp_orientation_is_its_first_exif_chunks_with_or_without_a_jpeg_signature",
     webp_orientation_is_its_first_exif_chunks_with_or_without_a_jpeg_signature},
	{"webp_cut_short_or_damaged_is_reported_and_refused_when_the_sink_refuses",
     webp_cut_short_or_damaged_is_reported_and_refused_when_the_sink_refuses},
	{"webp_animated_first_frame_decodes_at_its_canvas_size_and_scans_as_an_animation",
     webp_animated_first_frame_decodes_at_its_canvas_size_and_scans_as_an_animation},
	{"webp_compression_is_read_so_it_can_be_written_again_as_it_was",
     webp_compression_is_read_so_it_can_be_written_again_as_it_was},
	{"webp_from_a_stream_decodes_as_from_memory", webp_from_a_stream_decodes_as_from_memory},
};

const dd_test_suite lf_webp_decode_suite = {"webp_decode", webp_decode_cases,
                                            sizeof webp_decode_cases / sizeof webp_decode_cases[0]};
