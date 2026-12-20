// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Decoding HEIF and AVIF: libheif's own HEVC and AV1 examples, as libheif decodes them; images libheif writes
// through its uncompressed codec, through heif_reference.h, whose every pixel is known - premultiplied alpha made
// straight, an EXIF orientation, an item's own rotation, a thumbnail item; steering HEVC to a named decoder; files from
// libheif's fuzzing corpus that declare no size, or the wrong one; and what a decode reports for a file cut short or
// refused. The examples and the corpus are read from libheif's source tree, which the run names as its --data folder:
// without it those cases skip. Built only with libheif.

#include "heif_reference.h"
#include "lf_pixels_support.h"
#include "lf_test_support.h"

#include "libfiles/decode.h"

#include <string.h>

static const char example_heic[] = "examples/example.heic";
static const char example_avif[] = "examples/example.avif";
static const char corpus_hevc32[] = "fuzzing/data/corpus/hevc32.heif";
static const char corpus_avif32[] = "fuzzing/data/corpus/avif32.heif";

static dd_view_u8 write_heif(dd_test* t, const lfh_spec* s)
{
	lft_buf b = lft_builder();

	DD_EXPECT(t, lfh_write(s, &b));
	return lft_buf_view(&b);
}

/* What libheif's own decode of the primary image is, as BGRA, in the test's arena. */
static dd_view_u8 libheif_bgra(dd_view_u8 file)
{
	lft_buf b = lft_builder();

	lfh_decode_bgra(file, &b);
	return lft_buf_view(&b);
}

/* Where the first box of a type starts, or 0. */
static size_t find_box(dd_view_u8 file, const char* type)
{
	size_t i;

	for (i = 4; i + 4 <= file.len; ++i)
	{
		if (memcmp(file.p + i, type, 4) == 0)
		{
			return i - 4;
		}
	}
	return 0;
}

/* A little-endian TIFF stream with one entry: the orientation. */
static dd_view_u8 orientation_exif(uint32_t value)
{
	return lft_cat(9, lft_lit("II", 2), lft_le16(42), lft_le32(8), lft_le16(1), lft_le16(0x0112), lft_le16(3),
	               lft_le32(1), lft_cat(2, lft_le16(value), lft_le16(0)), lft_le32(0));
}

/* A sink for whatever the decoder asks, twelve bytes of padding past each row. */
static void heif_sink_init(lfp_sink* s, dd_test* t)
{
	lfp_sink_init(s, t);
	s->padding = 12;
}

/* Every row's pixels of the frame the sink was given, without the padding, in the test's arena. */
static dd_view_u8 rows_of(const lfp_sink* s)
{
	lft_buf b = lft_builder();
	const size_t row_bytes = (size_t)4 * s->frame.width;
	size_t y;

	for (y = 0; y < s->frame.height && y < s->rows && s->memory != NULL; ++y)
	{
		lft_put(&b, dd_view_u8_make(lfp_sink_row(s, y), row_bytes));
	}
	return lft_buf_view(&b);
}

static bool padding_kept(const lfp_sink* s)
{
	const size_t row_bytes = (size_t)4 * s->frame.width;
	size_t y;
	size_t x;

	for (y = 0; y < s->frame.height && y < s->rows; ++y)
	{
		for (x = row_bytes; x < s->stride; ++x)
		{
			if (lfp_sink_row(s, y)[x] != LFP_UNTOUCHED)
			{
				return false;
			}
		}
	}
	return s->memory != NULL;
}

/* The rows a written image of width by height decodes to, as BGRX or BGRA. */
static dd_view_u8 written_rows(int32_t width, int32_t height, bool alpha)
{
	lft_buf b = lft_builder();
	int32_t x;
	int32_t y;

	for (y = 0; y < height; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			uint8_t p[4];
			lfh_source_pixel(x, y, alpha, p);
			lft_put_u8(&b, p[2]);
			lft_put_u8(&b, p[1]);
			lft_put_u8(&b, p[0]);
			lft_put_u8(&b, alpha ? p[3] : 255);
		}
	}
	return lft_buf_view(&b);
}

static void heif_libheifs_hevc_and_av1_examples_decode_as_libheif_decodes_them_as_bgrx(dd_test* t)
{
	const char* const names[2] = {example_heic, example_avif};
	size_t k;

	DD_EXPECT(t, lf_can_decode(LF_IMAGE_FORMAT_HEIF));
	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		dd_view_u8 file;
		lfp_sink sink;
		lf_decode_outcome outcome;
		dd_error error;

		if (!lft_fixture(t, names[k], &file))
		{
			break;
		}
		heif_sink_init(&sink, t);
		memset(&error, 0, sizeof error);
		DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &sink, &outcome, &error));
		DD_EXPECT(t, error.text[0] == '\0');
		DD_EXPECT_EQ_U64(t, 1, sink.calls);
		DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, outcome.frame.format);
		DD_EXPECT(t, outcome.frame.width > 100 && outcome.frame.height > 100);
		DD_EXPECT(t, outcome.frame.heif_decoder[0] == '\0');
		DD_EXPECT_BYTES(t, libheif_bgra(file), rows_of(&sink));
		DD_EXPECT(t, padding_kept(&sink));
		lfp_sink_free(&sink);
	}
	lft_end(t);
}

static void heif_exact_pixels_decode_their_alpha_made_straight(dd_test* t)
{
	lfh_spec opaque = lfh_spec_default();
	lfh_spec straight = lfh_spec_default();
	lfh_spec premultiplied;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	heif_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, write_heif(t, &opaque), NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, outcome.frame.format);
	DD_EXPECT_EQ_U64(t, 7, outcome.frame.width);
	DD_EXPECT_EQ_U64(t, 5, outcome.frame.height);
	DD_EXPECT_BYTES(t, written_rows(7, 5, false), rows_of(&sink));
	lfp_sink_free(&sink);

	/* Straight alpha stays as written. */
	straight.alpha = true;
	heif_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, write_heif(t, &straight), NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRA8, outcome.frame.format);
	DD_EXPECT_BYTES(t, written_rows(7, 5, true), rows_of(&sink));
	lfp_sink_free(&sink);

	/* libheif's uncompressed writer keeps alpha in the image and does not record it as premultiplied, which only an
	   alpha item of its own can be: Diffractor's associated-alpha fixture holds the rest. */
	premultiplied = straight;
	premultiplied.premultiplied = true;
	heif_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, write_heif(t, &premultiplied), NULL, &sink, &outcome, &error));
	DD_EXPECT_BYTES(t, written_rows(7, 5, true), rows_of(&sink));
	lfp_sink_free(&sink);
	lft_end(t);
}

static void heif_orientation_is_its_exifs_unless_its_item_turns_itself(dd_test* t)
{
	lfh_spec with_exif = lfh_spec_default();
	lfh_spec rotated;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	with_exif.exif = orientation_exif(6);
	heif_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, write_heif(t, &with_exif), NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 6, outcome.frame.orientation);
	DD_EXPECT(t, !outcome.frame.transformed);
	if (DD_EXPECT(t, sink.exif_len != SIZE_MAX))
	{
		DD_EXPECT_BYTES(t, orientation_exif(6), dd_view_u8_make(sink.exif, sink.exif_len));
	}
	/* What the decode did is a record: it holds none of the file's EXIF bytes. */
	DD_EXPECT(t, !lft_contains(dd_view_u8_make((const uint8_t*)&outcome, sizeof outcome), orientation_exif(6)));
	lfp_sink_free(&sink);

	/* The item's own rotation is applied by libheif, which swaps the edges, and the EXIF is not. */
	rotated = with_exif;
	rotated.orientation = 6;
	heif_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, write_heif(t, &rotated), NULL, &sink, &outcome, &error));
	DD_EXPECT(t, outcome.frame.transformed);
	DD_EXPECT_EQ_U64(t, 1, outcome.frame.orientation);
	DD_EXPECT_EQ_U64(t, 5, outcome.frame.width);
	DD_EXPECT_EQ_U64(t, 7, outcome.frame.height);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void heif_thumbnail_item_decodes_when_asked(dd_test* t)
{
	lfh_spec spec = lfh_spec_default();
	const lfh_spec plain = lfh_spec_default();
	lf_decode_options options = lf_decode_options_default();
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	spec.width = 16;
	spec.height = 8;
	spec.thumbnail = true;
	spec.exif = orientation_exif(3);
	options.heif_thumbnail = true;
	heif_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, write_heif(t, &spec), &options, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 4, outcome.frame.width);
	DD_EXPECT_EQ_U64(t, 2, outcome.frame.height);
	DD_EXPECT(t, !outcome.frame.transformed);
	DD_EXPECT_EQ_U64(t, 1, outcome.frame.orientation);
	lfp_sink_free(&sink);

	/* None to decode. */
	heif_sink_init(&sink, t);
	memset(&error, 0, sizeof error);
	DD_EXPECT(t, lfp_decode(t, write_heif(t, &plain), &options, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT(t, error.text[0] != '\0');
	DD_EXPECT_EQ_U64(t, 0, sink.calls);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void heif_steers_hevc_and_only_hevc_to_a_decoder_the_caller_names_when_it_is_registered(dd_test* t)
{
	lf_decode_options options = lf_decode_options_default();
	dd_view_u8 heic;
	dd_view_u8 avif;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	if (!lft_fixture(t, example_heic, &heic) || !lft_fixture(t, example_avif, &avif))
	{
		lft_end(t);
		return;
	}
	options.heif_hevc_decoder = dd_string_cstr("libde265");
	heif_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, heic, &options, &sink, &outcome, &error));
	DD_EXPECT_STR(t, "libde265", dd_string_cstr(outcome.frame.heif_decoder));
	DD_EXPECT_STR(t, "libde265", dd_string_cstr(sink.frame.heif_decoder));
	lfp_sink_free(&sink);

	heif_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, avif, &options, &sink, &outcome, &error));
	DD_EXPECT(t, outcome.frame.heif_decoder[0] == '\0');
	lfp_sink_free(&sink);

	options.heif_hevc_decoder = dd_string_cstr("no-such-decoder");
	heif_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, heic, &options, &sink, &outcome, &error));
	DD_EXPECT(t, outcome.frame.heif_decoder[0] == '\0');
	lfp_sink_free(&sink);
	lft_end(t);
}

static void heif_cut_short_decodes_as_libheif_does_and_what_the_sink_refuses_is_refused(dd_test* t)
{
	dd_view_u8 file;
	dd_view_u8 cut;
	lfp_sink sink;
	lfp_sink refusing;
	lfp_sink refusing_declared;
	lf_decode_outcome outcome;
	lf_decode_outcome declared_outcome;
	dd_error error;

	lft_begin(t);
	if (!lft_fixture(t, example_heic, &file))
	{
		lft_end(t);
		return;
	}

	/* libheif decodes what is there of a file cut inside its image data, and so does this. */
	cut = lft_cut(file, file.len / 2);
	heif_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, cut, NULL, &sink, &outcome, &error));
	DD_EXPECT_BYTES(t, libheif_bgra(cut), rows_of(&sink));
	lfp_sink_free(&sink);

	heif_sink_init(&sink, t);
	memset(&error, 0, sizeof error);
	DD_EXPECT(t, lfp_decode(t, lft_cut(file, 40), NULL, &sink, &outcome, &error) != DD_OK);
	DD_EXPECT(t, error.text[0] != '\0');
	DD_EXPECT_EQ_U64(t, 0, sink.accepts);
	DD_EXPECT_EQ_U64(t, 0, sink.calls);
	lfp_sink_free(&sink);

	heif_sink_init(&refusing, t);
	refusing.refuse = true;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_REFUSED, lfp_decode(t, file, NULL, &refusing, &outcome, &error));
	DD_EXPECT(t, error.text[0] == '\0');
	DD_EXPECT_EQ_U64(t, 1, refusing.accepts);
	DD_EXPECT_EQ_U64(t, 1, refusing.calls);

	/* Refused at its declared size, it is never decoded, so allocate is never asked. */
	heif_sink_init(&refusing_declared, t);
	refusing_declared.refuse_declared = true;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_REFUSED, lfp_decode(t, file, NULL, &refusing_declared, &declared_outcome, &error));
	DD_EXPECT(t, error.text[0] == '\0');
	DD_EXPECT_EQ_U64(t, 1, refusing_declared.accepts);
	DD_EXPECT_EQ_U64(t, 0, refusing_declared.calls);
	DD_EXPECT(t, refusing.frame.width > 0);
	DD_EXPECT_EQ_U64(t, refusing.frame.source_width, declared_outcome.frame.source_width);
	DD_EXPECT_EQ_U64(t, refusing.frame.width, declared_outcome.frame.width);
	DD_EXPECT_EQ_U64(t, refusing.frame.height, declared_outcome.frame.height);
	lfp_sink_free(&refusing_declared);
	lfp_sink_free(&refusing);
	lft_end(t);
}

static void heif_accepts_the_size_it_declares_before_decoding_and_allocates_the_size_it_decodes(dd_test* t)
{
	dd_view_u8 example;
	dd_view_u8 hevc32;
	dd_view_u8 avif32;
	dd_slice_u8 uncropped;
	dd_slice_u8 undeclared;
	size_t clap;
	size_t ispe;
	lfp_sink sink;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	if (!lft_fixture(t, example_avif, &example) || !lft_fixture(t, corpus_hevc32, &hevc32) ||
	    !lft_fixture(t, corpus_avif32, &avif32))
	{
		lft_end(t);
		return;
	}

	/* A well-formed file declares what it decodes to. */
	heif_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, example, NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 1, sink.accepts);
	DD_EXPECT(t, sink.declared.width > 0 && sink.declared.height > 0);
	DD_EXPECT_EQ_U64(t, sink.frame.width, sink.declared.width);
	DD_EXPECT_EQ_U64(t, sink.frame.height, sink.declared.height);
	lfp_sink_free(&sink);

	/* Coded 64 by 64, its 'clap' cropping that to 32 by 32 about the centre. With the crop's vertical offset made
	   absurd, libheif crops the width alone: accepted as declared, written as decoded. */
	uncropped = lft_dup(hevc32);
	clap = find_box(lft_view(uncropped), "clap");
	DD_EXPECT(t, clap > 0);
	lft_poke(uncropped, clap + 33, 0);
	heif_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, lft_view(uncropped), NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 32, sink.declared.width);
	DD_EXPECT_EQ_U64(t, 32, sink.declared.height);
	DD_EXPECT_EQ_U64(t, 32, outcome.frame.source_width);
	DD_EXPECT_EQ_U64(t, 32, outcome.frame.source_height);
	DD_EXPECT_EQ_U64(t, 32, outcome.frame.width);
	DD_EXPECT_EQ_U64(t, 64, outcome.frame.height);
	DD_EXPECT_BYTES(t, libheif_bgra(lft_view(uncropped)), rows_of(&sink));
	DD_EXPECT(t, padding_kept(&sink));
	lfp_sink_free(&sink);

	/* With its 'ispe' renamed, the item declares no size, and libheif decodes it without checking one: the sink is told
	   0 by 0, and decides. */
	undeclared = lft_dup(avif32);
	ispe = find_box(lft_view(undeclared), "ispe");
	DD_EXPECT(t, ispe > 0);
	lft_poke(undeclared, ispe + 5, 0xFF);
	heif_sink_init(&sink, t);
	DD_EXPECT_OK(t, lfp_decode(t, lft_view(undeclared), NULL, &sink, &outcome, &error));
	DD_EXPECT_EQ_U64(t, 0, sink.declared.width);
	DD_EXPECT_EQ_U64(t, 0, sink.declared.height);
	DD_EXPECT_EQ_U64(t, 32, outcome.frame.width);
	DD_EXPECT_EQ_U64(t, 32, outcome.frame.height);
	DD_EXPECT_BYTES(t, libheif_bgra(lft_view(undeclared)), rows_of(&sink));
	lfp_sink_free(&sink);

	heif_sink_init(&sink, t);
	sink.refuse_declared = true;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_REFUSED, lfp_decode(t, lft_view(undeclared), NULL, &sink, &outcome, &error));
	DD_EXPECT(t, error.text[0] == '\0');
	DD_EXPECT_EQ_U64(t, 0, sink.calls);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void heif_from_a_stream_decodes_as_from_memory(dd_test* t)
{
	dd_view_u8 file;
	lft_file source;
	lfp_blocked_reader blocked;
	lfp_sink from_memory;
	lfp_sink from_stream;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	if (!lft_fixture(t, example_avif, &file))
	{
		lft_end(t);
		return;
	}
	heif_sink_init(&from_memory, t);
	DD_EXPECT_OK(t, lfp_decode(t, file, NULL, &from_memory, &outcome, &error));

	/* The same file handed over at most 4096 bytes a read, as a reader over a stream hands it. */
	lft_file_init(&source, file);
	lfp_blocked_reader_init(&blocked, &source.reader, 4096);
	heif_sink_init(&from_stream, t);
	DD_EXPECT_OK(t, lfp_decode_reader(t, &blocked.reader, NULL, &from_stream, &outcome, &error));
	DD_EXPECT_BYTES(t, lfp_sink_bytes(&from_memory), lfp_sink_bytes(&from_stream));
	lfp_sink_free(&from_stream);
	lfp_sink_free(&from_memory);
	lft_end(t);
}

static const dd_test_case heif_decode_cases[] = {
	{"heif_libheifs_hevc_and_av1_examples_decode_as_libheif_decodes_them_as_bgrx",
     heif_libheifs_hevc_and_av1_examples_decode_as_libheif_decodes_them_as_bgrx},
	{"heif_exact_pixels_decode_their_alpha_made_straight", heif_exact_pixels_decode_their_alpha_made_straight},
	{"heif_orientation_is_its_exifs_unless_its_item_turns_itself",
     heif_orientation_is_its_exifs_unless_its_item_turns_itself},
	{"heif_thumbnail_item_decodes_when_asked", heif_thumbnail_item_decodes_when_asked},
	{"heif_steers_hevc_and_only_hevc_to_a_decoder_the_caller_names_when_it_is_registered",
     heif_steers_hevc_and_only_hevc_to_a_decoder_the_caller_names_when_it_is_registered},
	{"heif_cut_short_decodes_as_libheif_does_and_what_the_sink_refuses_is_refused",
     heif_cut_short_decodes_as_libheif_does_and_what_the_sink_refuses_is_refused},
	{"heif_accepts_the_size_it_declares_before_decoding_and_allocates_the_size_it_decodes",
     heif_accepts_the_size_it_declares_before_decoding_and_allocates_the_size_it_decodes},
	{"heif_from_a_stream_decodes_as_from_memory", heif_from_a_stream_decodes_as_from_memory},
};

const dd_test_suite lf_heif_decode_suite = {"heif_decode", heif_decode_cases,
                                            sizeof heif_decode_cases / sizeof heif_decode_cases[0]};
