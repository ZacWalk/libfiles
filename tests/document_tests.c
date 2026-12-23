// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Native documents, with BMP, which needs no codec: an image written as a document, decoded back whole by a
// keeper and written again from what it kept; a writer that is never touched by an encode that is stopped or refused; a
// document that does not hold what it describes; and each allocation a document encode and decode make refused in turn.
// Then the native readers: WPG, PCX and BMP rows in their own storage, every file cut short refused, and each
// allocation of a wide PCX refused in turn; a sink's refusal, its cancellation and the working budgets told apart;
// reads that run out of scratch saying so; GIF frames with their control extensions and TIFF strips, grey ones of every
// depth among them, where those readers are built; a document kept whole; and every storage read as BGRA.

#include "lf_pixels_support.h"
#include "lf_test_support.h"

#include "libfiles/document.h"
#include "libfiles/encode.h"
#include "libfiles/version.h"

#include <string.h>

/* What a keeper may hold: the default a display keeps. */
static const uint64_t keeper_budget = 256u * 1024u * 1024u;

enum
{
	/* A scratch that holds one 64 KB read window and a little more, but not a second window. */
	ONE_WINDOW_SCRATCH = 64 * 1024 + 4096,
	/* A PCX this wide has a row of true colour, three bytes a pixel, past a 64 KB chunk of scratch. */
	WIDE_PCX_WIDTH = 31500
};

typedef struct bgrx_picture
{
	uint8_t pixels[6 * 4 * 4];
	dd_image_view view;
} bgrx_picture;

static void bgrx_picture_init(bgrx_picture* p)
{
	size_t i;

	for (i = 0; i < sizeof p->pixels; ++i)
	{
		p->pixels[i] = (uint8_t)(i * 7 + 3);
	}
	memset(&p->view, 0, sizeof p->view);
	p->view.pixels = p->pixels;
	p->view.stride = 6 * 4;
	p->view.width = 6;
	p->view.height = 4;
	p->view.format = DD_PIXEL_BGRX8;
	p->view.orientation = DD_ORIENTATION_TOP_LEFT;
}

/* The picture as a BMP, in a memory file growing in files. */
static bool bmp_of(dd_test* t, const bgrx_picture* p, dd_arena* files, dd_memory_file* bmp)
{
	dd_file_writer w;
	dd_error error;

	dd_memory_file_growable(bmp, files);
	w = dd_memory_file_writer(bmp);
	memset(&error, 0, sizeof error);
	return DD_EXPECT_OK(t, lf_encode_document_image(&p->view, LF_IMAGE_FORMAT_BMP, NULL, NULL, NULL, t->alloc, NULL, &w,
	                                                NULL, &error));
}

static void bmp_image_round_trip(dd_test* t)
{
	bgrx_picture p;
	dd_arena files;
	dd_arena kept;
	dd_memory_file bmp;
	dd_memory_file again;
	dd_file_writer w;
	lft_file file;
	lf_document_keeper keeper;
	lf_document_outcome outcome;
	dd_error error;
	uint32_t y;

	bgrx_picture_init(&p);
	lft_scratch_init(&files, t);
	lft_scratch_init(&kept, t);
	if (bmp_of(t, &p, &files, &bmp))
	{
		DD_EXPECT(t, bmp.len == 54 + sizeof p.pixels);
		DD_EXPECT(t, bmp.p[0] == 'B' && bmp.p[1] == 'M');

		lft_file_init(&file, dd_memory_file_bytes(&bmp));
		lf_document_keeper_init(&keeper, &kept, keeper_budget, false);
		memset(&error, 0, sizeof error);
		if (DD_EXPECT_OK(t, lf_decode_document(&file.reader, LF_IMAGE_FORMAT_BMP, NULL, t->alloc, NULL, &keeper.sink,
		                                       &outcome, &error)) &&
		    DD_EXPECT_EQ_U64(t, 1, keeper.document.frames.len))
		{
			const lf_decoded_frame* frame = &keeper.document.frames.p[0];
			DD_EXPECT_EQ_U64(t, 6, frame->width);
			DD_EXPECT_EQ_U64(t, 4, frame->height);
			DD_EXPECT_EQ_U64(t, 6, outcome.info.width);
			/* The keeper holds the rows top-down, as the picture had them. */
			for (y = 0; y < 4; ++y)
			{
				DD_EXPECT_BYTES(t, dd_view_u8_make(p.pixels + y * 24, 24),
				                dd_view_u8_make(frame->pixels.p + (size_t)y * frame->stride, 24));
			}

			dd_memory_file_growable(&again, &files);
			w = dd_memory_file_writer(&again);
			DD_EXPECT_OK(t, lf_encode_document(&keeper.document, LF_IMAGE_FORMAT_BMP, NULL, t->alloc, NULL, &w, NULL,
			                                   &error));
			DD_EXPECT_EQ_U64(t, bmp.len, again.len);
			DD_EXPECT_BYTES(t, dd_view_u8_make(bmp.p + 54, sizeof p.pixels),
			                dd_view_u8_make(again.p + 54, again.len > 54 ? again.len - 54 : 0));
		}
	}
	dd_arena_free(&kept);
	dd_arena_free(&files);
}

/* Progress that asks to stop once it has heard of rows rows. */
typedef struct stopper
{
	uint64_t rows;
	uint32_t reports;
} stopper;

static bool stop_after(void* ctx, uint64_t done, uint64_t total)
{
	stopper* s = (stopper*)ctx;
	(void)total;
	s->reports += 1;
	return done < s->rows;
}

static void stopped_encode_never_writes(dd_test* t)
{
	bgrx_picture p;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	lf_document_encode_options options = lf_document_encode_options_default();
	stopper s;
	dd_progress progress;
	dd_error error;

	bgrx_picture_init(&p);
	lft_scratch_init(&files, t);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	s.rows = 2;
	s.reports = 0;
	progress.report = stop_after;
	progress.ctx = &s;
	options.progress = &progress;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_CANCELLED,
	                 lf_encode_document_image(&p.view, LF_IMAGE_FORMAT_BMP, NULL, NULL, &options, t->alloc, NULL, &w,
	                                          NULL, &error));
	DD_EXPECT(t, s.reports >= 2);
	DD_EXPECT_EQ_U64(t, 0, m.len);

	/* A budget the rows do not fit refuses the encode with DD_LIMIT, and writes nothing either. */
	options.progress = NULL;
	options.maximum_working_bytes = 0;
	DD_EXPECT_STATUS(t, LF_HAS_TIFF != 0 ? DD_LIMIT : DD_UNSUPPORTED,
	                 lf_encode_document_image(&p.view, LF_IMAGE_FORMAT_TIFF, NULL, NULL, &options, t->alloc, NULL, &w,
	                                          NULL, &error));
	DD_EXPECT_EQ_U64(t, 0, m.len);
	dd_arena_free(&files);
}

static void invalid_documents(dd_test* t)
{
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	lf_decoded_document document;
	lf_decoded_frame frame;
	uint8_t pixels[16];
	dd_error error;

	lft_scratch_init(&files, t);
	dd_memory_file_growable(&m, &files);
	w = dd_memory_file_writer(&m);
	memset(&error, 0, sizeof error);
	memset(&document, 0, sizeof document);
	document.info.width = 2;
	document.info.height = 2;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 lf_encode_document(&document, LF_IMAGE_FORMAT_BMP, NULL, t->alloc, NULL, &w, NULL, &error));

	/* A frame whose rows its pixels cannot hold. */
	memset(&frame, 0, sizeof frame);
	memset(pixels, 0, sizeof pixels);
	frame.width = 2;
	frame.height = 2;
	frame.storage = LF_DOCUMENT_STORAGE_BGRX32;
	frame.stride = 8;
	frame.pixels = dd_view_u8_make(pixels, 8);
	document.frames.p = &frame;
	document.frames.len = 1;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 lf_encode_document(&document, LF_IMAGE_FORMAT_BMP, NULL, t->alloc, NULL, &w, NULL, &error));

	frame.pixels = dd_view_u8_make(pixels, sizeof pixels);
	DD_EXPECT_OK(t, lf_encode_document(&document, LF_IMAGE_FORMAT_BMP, NULL, t->alloc, NULL, &w, NULL, &error));
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED,
	                 lf_encode_document(&document, LF_IMAGE_FORMAT_WEBP, NULL, t->alloc, NULL, &w, NULL, &error));
	DD_EXPECT(t, lf_can_encode_document(LF_IMAGE_FORMAT_BMP));
	DD_EXPECT(t, !lf_can_encode_document(LF_IMAGE_FORMAT_WEBP));
	dd_arena_free(&files);
}

typedef struct document_run
{
	dd_view_u8 bmp;
} document_run;

/* A decode into a keeper and the encode of what it kept, all from alloc. */
static dd_status decode_and_encode_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const document_run* run = (const document_run*)ctx;
	dd_arena kept;
	dd_arena files;
	dd_memory_file m;
	dd_file_writer w;
	lft_file file;
	lf_document_keeper keeper;
	lf_document_outcome outcome;
	dd_error error;
	dd_status status;

	(void)t;
	dd_arena_init_growable(&kept, alloc, 0);
	dd_arena_init_growable(&files, alloc, 0);
	lft_file_init(&file, run->bmp);
	lf_document_keeper_init(&keeper, &kept, keeper_budget, false);
	memset(&error, 0, sizeof error);
	status = lf_decode_document(&file.reader, LF_IMAGE_FORMAT_BMP, NULL, alloc, NULL, &keeper.sink, &outcome, &error);
	if (status == DD_OK)
	{
		dd_memory_file_growable(&m, &files);
		w = dd_memory_file_writer(&m);
		status = lf_encode_document(&keeper.document, LF_IMAGE_FORMAT_BMP, NULL, alloc, NULL, &w, NULL, &error);
	}
	dd_arena_free(&files);
	dd_arena_free(&kept);
	return status;
}

static void document_refuse_each(dd_test* t)
{
	bgrx_picture p;
	dd_arena files;
	dd_memory_file bmp;
	document_run run;

	bgrx_picture_init(&p);
	lft_scratch_init(&files, t);
	if (bmp_of(t, &p, &files, &bmp))
	{
		run.bmp = dd_memory_file_bytes(&bmp);
		dd_test_refuse_each(t, decode_and_encode_with, &run);
	}
	dd_arena_free(&files);
}

/* ---- Native readers
   ----------------------------------------------------------------------------------------------- */

/* What a decode into a capture did. */
typedef struct document_decode
{
	dd_status status;
	lf_document_outcome outcome;
	dd_error error;
} document_decode;

/* The decode of a file into a capture, with the test's allocator; its scratch the one given, or its own when null. */
static document_decode decode_into(dd_test* t, dd_view_u8 file, lf_image_format format, lfp_capture* c,
                                   const lf_document_options* options, dd_arena* scratch)
{
	const lf_document_sink sink = lfp_capture_sink(c);
	document_decode d;

	memset(&d, 0, sizeof d);
	d.status = lf_decode_document(lft_reader(file), format, options, t->alloc, scratch, &sink, &d.outcome, &d.error);
	return d;
}

/* Whether the file fails to decode, as every file cut short of a whole raster must. */
static bool fails_to_decode(dd_test* t, dd_view_u8 file, lf_image_format format)
{
	lfp_capture c;
	document_decode d;

	lfp_capture_init(&c, t);
	d = decode_into(t, file, format, &c, NULL, NULL);
	lfp_capture_free(&c);
	return d.status != DD_OK;
}

/* How many of the file's proper prefixes decode, which none should. */
static uint64_t prefixes_decoded(dd_test* t, dd_view_u8 file, lf_image_format format)
{
	uint64_t decoded = 0;
	size_t length;

	for (length = 0; length < file.len; ++length)
	{
		if (!fails_to_decode(t, lft_cut(file, length), format))
		{
			decoded += 1;
		}
	}
	return decoded;
}

static bool skip_unless_decoded(dd_test* t, lf_image_format format, const char* reason)
{
	if (!lf_can_decode_document(format))
	{
		dd_test_skip(t, reason);
		return true;
	}
	return false;
}

static dd_view_u8 wpg_of(uint32_t level, uint32_t compression)
{
	lft_buf raster = lft_builder();
	lft_buf file = lft_builder();
	uint32_t y;
	uint32_t i;

	for (y = 0; y < 2; ++y)
	{
		if (compression != 0)
		{
			lft_put_u8(&raster, level == 1 ? 9u : 8u);
		}
		for (i = 1; i <= 9; ++i)
		{
			lft_put_u8(&raster, i + y * 10);
		}
	}
	lft_put_le32(&file, 0x435057ff);
	lft_put_le32(&file, 18);
	lft_put_le16(&file, 0x1600);
	lft_put_le16(&file, level);
	lft_put(&file, lft_u8s(6, 1, 0, 0, 0, 0, 0));
	if (level == 1)
	{
		lft_put_u8(&file, 0x0b);
		lft_put_u8(&file, (uint32_t)(10 + raster.len));
	}
	else
	{
		lft_put(&file, lft_u8s(3, 0, 0x0e, 0));
		lft_put_u8(&file, (uint32_t)(6 + raster.len));
	}
	lft_put_le16(&file, 3);
	lft_put_le16(&file, 2);
	if (level == 1)
	{
		lft_put_le16(&file, 24);
		lft_put_le16(&file, 0);
		lft_put_le16(&file, 0);
	}
	else
	{
		lft_put_u8(&file, 8);
		lft_put_u8(&file, compression);
	}
	lft_put(&file, lft_buf_view(&raster));
	return lft_buf_view(&file);
}

static void native_wpg_levels_preserve_rgb_rows_and_reject_incomplete_rasters(dd_test* t)
{
	static const uint32_t levels[3] = {1, 2, 2};
	static const uint32_t compressions[3] = {1, 0, 1};
	size_t k;

	lft_begin(t);
	for (k = 0; k < 3; ++k)
	{
		const dd_view_u8 file = wpg_of(levels[k], compressions[k]);
		lfp_capture c;
		document_decode d;

		lfp_capture_init(&c, t);
		d = decode_into(t, file, LF_IMAGE_FORMAT_WPG, &c, NULL, NULL);
		DD_EXPECT_OK(t, d.status);
		DD_EXPECT_EQ_U64(t, 1, d.outcome.info.frames);
		if (DD_EXPECT_EQ_U64(t, 1, c.frame_count))
		{
			DD_EXPECT_BYTES(t,
			                lft_u8s(24, 3, 2, 1, 6, 5, 4, 9, 8, 7, 0, 0, 0, 13, 12, 11, 16, 15, 14, 19, 18, 17, 0, 0,
			                        0),
			                lfp_captured_pixels(&c, 0));
		}
		lfp_capture_free(&c);
		DD_EXPECT_EQ_U64(t, 0, prefixes_decoded(t, file, LF_IMAGE_FORMAT_WPG));
	}
	lft_end(t);
}

static dd_view_u8 monochrome_pcx(void)
{
	const dd_slice_u8 s = lft_dup(lft_cat(2, lft_zeros(128), lft_u8s(4, 0xa0, 0, 0x40, 0)));

	lft_poke(s, 0, 0x0a);
	lft_poke(s, 1, 5);
	lft_poke(s, 2, 1);
	lft_poke(s, 3, 1);
	lft_poke(s, 8, 2);
	lft_poke(s, 10, 1);
	lft_poke(s, 65, 1);
	lft_poke(s, 66, 2);
	return lft_view(s);
}

static void native_pcx_preserves_packed_rows_and_the_monochrome_palette(dd_test* t)
{
	lfp_capture c;
	document_decode d;

	lft_begin(t);
	lfp_capture_init(&c, t);
	d = decode_into(t, monochrome_pcx(), LF_IMAGE_FORMAT_PCX, &c, NULL, NULL);
	DD_EXPECT_OK(t, d.status);
	DD_EXPECT_EQ_U64(t, 1, d.outcome.info.frames);
	if (DD_EXPECT_EQ_U64(t, 1, c.frame_count))
	{
		const lfp_captured_frame* f = &c.frames[0];

		DD_EXPECT_EQ_U64(t, 3, f->frame.width);
		DD_EXPECT_EQ_U64(t, 2, f->frame.height);
		DD_EXPECT_EQ_U64(t, LF_DOCUMENT_STORAGE_INDEXED1, (uint64_t)f->frame.storage);
		DD_EXPECT(t, f->palette_len == 2 && f->palette[0] == 0xff000000u && f->palette[1] == 0xffffffffu);
		DD_EXPECT_BYTES(t, lft_u8s(8, 0xa0, 0, 0, 0, 0x40, 0, 0, 0), lfp_captured_pixels(&c, 0));
	}
	lfp_capture_free(&c);
	lft_end(t);
}

static void native_pcx_rejects_every_incomplete_raster_and_a_zero_length_run(dd_test* t)
{
	dd_view_u8 good;
	dd_slice_u8 broken;
	size_t length;

	lft_begin(t);
	good = monochrome_pcx();
	for (length = 0; length < good.len; ++length)
	{
		lfp_capture c;
		document_decode d;

		lfp_capture_init(&c, t);
		d = decode_into(t, lft_cut(good, length), LF_IMAGE_FORMAT_PCX, &c, NULL, NULL);
		DD_EXPECT(t, d.status != DD_OK);
		DD_EXPECT(t, d.error.text[0] != '\0');
		lfp_capture_free(&c);
	}
	broken = lft_dup(good);
	lft_poke(broken, 128, 0xc0);
	DD_EXPECT(t, fails_to_decode(t, lft_view(broken), LF_IMAGE_FORMAT_PCX));
	lft_end(t);
}

/* A row of true colour too wide for a chunk of scratch, its three planes runs of 63 bytes: the plane the runs unpack
   into and the row made of it are each an allocation of their own. */
static dd_view_u8 wide_true_colour_pcx(void)
{
	const size_t runs = (size_t)WIDE_PCX_WIDTH * 3 / 63;
	const dd_slice_u8 s = lft_dup(lft_zeros(128 + 2 * runs));
	size_t i;

	lft_poke(s, 0, 0x0a);
	lft_poke(s, 1, 5);
	lft_poke(s, 2, 1);
	lft_poke(s, 3, 8);
	lft_poke(s, 8, (WIDE_PCX_WIDTH - 1) & 0xff);
	lft_poke(s, 9, (WIDE_PCX_WIDTH - 1) >> 8);
	lft_poke(s, 65, 3);
	lft_poke(s, 66, WIDE_PCX_WIDTH & 0xff);
	lft_poke(s, 67, WIDE_PCX_WIDTH >> 8);
	for (i = 0; i < runs; ++i)
	{
		lft_poke(s, 128 + 2 * i, 0xff);
		lft_poke(s, 129 + 2 * i, 0x11);
	}
	return lft_view(s);
}

/* A decode of a PCX into a keeper, all from alloc. */
static dd_status decode_pcx_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const dd_view_u8* pcx = (const dd_view_u8*)ctx;
	dd_arena kept;
	lft_file file;
	lf_document_keeper keeper;
	lf_document_outcome outcome;
	dd_error error;
	dd_status status;

	(void)t;
	dd_arena_init_growable(&kept, alloc, 0);
	lft_file_init(&file, *pcx);
	lf_document_keeper_init(&keeper, &kept, keeper_budget, false);
	memset(&error, 0, sizeof error);
	status = lf_decode_document(&file.reader, LF_IMAGE_FORMAT_PCX, NULL, alloc, NULL, &keeper.sink, &outcome, &error);
	dd_arena_free(&kept);
	return status;
}

static void native_pcx_fails_with_each_allocation_refused(dd_test* t)
{
	dd_view_u8 pcx;

	lft_begin(t);
	pcx = wide_true_colour_pcx();
	dd_test_refuse_each(t, decode_pcx_with, &pcx);
	lft_end(t);
}

static void native_decoding_distinguishes_refusal_cancellation_and_working_memory_limits(dd_test* t)
{
	lf_document_options options = lf_document_options_default();
	lf_document_keeper retained;
	lf_document_outcome outcome;
	dd_error error;
	dd_view_u8 file;
	lfp_capture c;
	document_decode d;

	lft_begin(t);
	file = monochrome_pcx();

	/* The sink refuses the frame before any pixel memory is taken. */
	lfp_capture_init(&c, t);
	c.refuse_frame = 1;
	d = decode_into(t, file, LF_IMAGE_FORMAT_PCX, &c, NULL, NULL);
	DD_EXPECT_STATUS(t, DD_REFUSED, d.status);
	DD_EXPECT_EQ_U64(t, 0, c.frame_count);
	lfp_capture_free(&c);

	/* The sink stops the decode after its first row: polled as the frame begins and before each row. */
	lfp_capture_init(&c, t);
	c.cancel_after = 2;
	d = decode_into(t, file, LF_IMAGE_FORMAT_PCX, &c, NULL, NULL);
	DD_EXPECT_STATUS(t, DD_CANCELLED, d.status);
	lfp_capture_free(&c);

	/* A working budget the raster does not fit. */
	lfp_capture_init(&c, t);
	options.maximum_working_bytes = 1;
	d = decode_into(t, file, LF_IMAGE_FORMAT_PCX, &c, &options, NULL);
	DD_EXPECT_STATUS(t, DD_LIMIT, d.status);
	DD_EXPECT(t, d.error.text[0] != '\0');
	lfp_capture_free(&c);

	/* A kept document's budget is set when its keeper is made. */
	lf_document_keeper_init(&retained, lft_arena(), 1, true);
	options = lf_document_options_default();
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_LIMIT,
	                 lf_decode_document(lft_reader(file), LF_IMAGE_FORMAT_PCX, &options, t->alloc, NULL, &retained.sink,
	                                    &outcome, &error));
	DD_EXPECT_EQ_U64(t, 0, retained.document.frames.len);
	lft_end(t);
}

/* A decode whose scratch is ONE_WINDOW_SCRATCH bytes from the test's tally: one that needs a second window runs out. */
static document_decode decode_in_one_window(dd_test* t, dd_view_u8 file, lf_image_format format, lfp_capture* c)
{
	uint8_t* memory = (uint8_t*)dd_alloc(t->alloc, ONE_WINDOW_SCRATCH);
	document_decode d;

	memset(&d, 0, sizeof d);
	d.status = DD_NO_MEMORY;
	if (DD_EXPECT(t, memory != NULL))
	{
		dd_arena scratch;

		dd_arena_init(&scratch, dd_slice_u8_make(memory, ONE_WINDOW_SCRATCH));
		d = decode_into(t, file, format, c, NULL, &scratch);
		dd_free(t->alloc, memory, ONE_WINDOW_SCRATCH);
	}
	return d;
}

static void native_png_whose_read_runs_out_of_memory_says_so(dd_test* t)
{
	dd_view_u8 file;
	lfp_capture c;
	document_decode d;

	if (skip_unless_decoded(t, LF_IMAGE_FORMAT_PNG, "PNG documents are not built"))
	{
		return;
	}
	lft_begin(t);
	/* A text chunk whose data ends where the next chunk's header straddles the end of the first 64 KB window: reading
	   that header needs a second window, which the scratch cannot give. The refusal is the decode's, so the file is not
	   reported as cut short. */
	file = lft_cat(5, lft_png_signature(), lft_png_chunk_of("IHDR", lft_png_ihdr(1, 1, 6), false),
	               lft_png_chunk_of("tEXt", lft_cat(2, lft_lit("Comment\0", 8), lft_fill(65479, 'x')), false),
	               lft_png_chunk_of("IDAT", lft_zeros(8), false),
	               lft_png_chunk_of("IEND", dd_view_u8_make(NULL, 0), false));
	lfp_capture_init(&c, t);
	d = decode_in_one_window(t, file, LF_IMAGE_FORMAT_PNG, &c);
	DD_EXPECT_STATUS(t, DD_LIMIT, d.status);
	DD_EXPECT_STR(t, "not enough memory to read the PNG", dd_string_cstr(d.error.text));
	DD_EXPECT_EQ_U64(t, 0, c.frame_count);
	lfp_capture_free(&c);
	lft_end(t);
}

static void native_gif_whose_read_runs_out_of_memory_says_so(dd_test* t)
{
	lft_buf file;
	uint32_t block;
	lfp_capture c;
	document_decode d;

	if (skip_unless_decoded(t, LF_IMAGE_FORMAT_GIF, "GIF documents are not built"))
	{
		return;
	}
	lft_begin(t);
	/* An application extension of 256 blocks: the block at 65308 straddles the end of the first 64 KB window, so
	   reading it needs a second window, which the scratch cannot give. */
	file = lft_builder();
	lft_put_text(&file, "GIF89a");
	lft_put_le16(&file, 1);
	lft_put_le16(&file, 1);
	lft_put(&file, lft_u8s(6, 0, 0, 0, 0x21, 0xFF, 11));
	lft_put_text(&file, "NETSCAPE2.0");
	for (block = 0; block < 256; ++block)
	{
		lft_put_u8(&file, 255);
		lft_put(&file, lft_fill(255, block));
	}
	lft_put(&file, lft_u8s(2, 0, 0x3B));
	lfp_capture_init(&c, t);
	d = decode_in_one_window(t, lft_buf_view(&file), LF_IMAGE_FORMAT_GIF, &c);
	DD_EXPECT_STATUS(t, DD_LIMIT, d.status);
	DD_EXPECT_STR(t, "not enough memory to read the GIF", dd_string_cstr(d.error.text));
	DD_EXPECT_EQ_U64(t, 0, c.frame_count);
	lfp_capture_free(&c);
	lft_end(t);
}

/* A one-pixel RGB TIFF directory of nine entries, its strip at strip and the next directory at next. */
static void put_tiff_directory(lft_buf* b, uint32_t strip, uint32_t next)
{
	/* tag, type, count, value */
	const uint32_t entries[9][4] = {
		{256, 3, 1, 1},     /* ImageWidth */
		{257, 3, 1, 1},     /* ImageLength */
		{258, 3, 3, 122},   /* BitsPerSample: three shorts at 122 */
		{259, 3, 1, 1},     /* Compression: none */
		{262, 3, 1, 2},     /* Photometric: RGB */
		{273, 4, 1, strip}, /* StripOffsets */
		{277, 3, 1, 3},     /* SamplesPerPixel */
		{278, 4, 1, 1},     /* RowsPerStrip */
		{279, 4, 1, 3},     /* StripByteCounts */
	};
	size_t i;

	lft_put_le16(b, 9);
	for (i = 0; i < 9; ++i)
	{
		lft_put_le16(b, entries[i][0]);
		lft_put_le16(b, entries[i][1]);
		lft_put_le32(b, entries[i][2]);
		lft_put_le32(b, entries[i][3]);
	}
	lft_put_le32(b, next);
}

static void native_tiff_whose_next_directory_cannot_be_read_says_it_ran_out_of_memory(dd_test* t)
{
	lft_buf file;
	lfp_capture c;
	document_decode d;

	if (skip_unless_decoded(t, LF_IMAGE_FORMAT_TIFF, "TIFF documents are not built"))
	{
		return;
	}
	lft_begin(t);
	/* Page two's directory starts at 65530, so its entries straddle the end of the first 64 KB window: reading them
	   needs a second window, which the scratch cannot give. Page one, read before it, is kept. */
	file = lft_builder();
	lft_put_text(&file, "II");
	lft_put_le16(&file, 42);
	lft_put_le32(&file, 8);
	put_tiff_directory(&file, 128, 65530);
	lft_put_le16(&file, 8);
	lft_put_le16(&file, 8);
	lft_put_le16(&file, 8);
	lft_put(&file, lft_u8s(3, 1, 2, 3));
	lft_put_zeros(&file, 65530 - file.len);
	put_tiff_directory(&file, 65644, 0);
	lft_put(&file, lft_u8s(3, 4, 5, 6));
	lfp_capture_init(&c, t);
	d = decode_in_one_window(t, lft_buf_view(&file), LF_IMAGE_FORMAT_TIFF, &c);
	DD_EXPECT_STATUS(t, DD_LIMIT, d.status);
	DD_EXPECT_STR(t, "not enough memory to decode the TIFF image", dd_string_cstr(d.error.text));
	DD_EXPECT_EQ_U64(t, 1, c.frame_count);
	lfp_capture_free(&c);
	lft_end(t);
}

static void native_bmp_honours_row_order_zero_pixel_offsets_and_zero_resolution(dd_test* t)
{
	static const int32_t heights[2] = {2, -2};
	size_t k;

	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		const int32_t height = heights[k];
		lft_buf file = lft_builder();
		lfp_capture c;
		document_decode d;

		lft_put_text(&file, "BM");
		lft_put_le32(&file, 1);
		lft_put_le32(&file, 0);
		lft_put_le32(&file, 0);
		lft_put_le32(&file, 40);
		lft_put_le32(&file, 3);
		lft_put_le32(&file, (uint32_t)height);
		lft_put_le16(&file, 1);
		lft_put_le16(&file, 24);
		lft_put_le32(&file, 0);
		lft_put_le32(&file, 24);
		lft_put_le32(&file, 0);
		lft_put_le32(&file, 0);
		lft_put_le32(&file, 0);
		lft_put_le32(&file, 0);
		lft_put(&file, lft_u8s(24, 1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 0, 0, 10, 11, 12, 13, 14, 15, 16, 17, 18, 0, 0, 0));

		lfp_capture_init(&c, t);
		d = decode_into(t, lft_buf_view(&file), LF_IMAGE_FORMAT_BMP, &c, NULL, NULL);
		DD_EXPECT_OK(t, d.status);
		DD_EXPECT_EQ_U64(t, 1, d.outcome.info.frames);
		DD_EXPECT(t, d.outcome.info.has_resolution != 0 && d.outcome.info.pixels_per_meter_x == 0 &&
		                 d.outcome.info.pixels_per_meter_y == 0);
		if (DD_EXPECT_EQ_U64(t, 1, c.frame_count))
		{
			const dd_view_u8 pixels = lfp_captured_pixels(&c, 0);

			DD_EXPECT_EQ_U64(t, LF_DOCUMENT_STORAGE_BGR24, (uint64_t)c.frames[0].frame.storage);
			if (DD_EXPECT(t, pixels.len >= 13))
			{
				DD_EXPECT_EQ_U64(t, height < 0 ? 1u : 10u, pixels.p[0]);
				DD_EXPECT_EQ_U64(t, height < 0 ? 10u : 1u, pixels.p[12]);
			}
		}
		lfp_capture_free(&c);
		DD_EXPECT_EQ_U64(t, 0, prefixes_decoded(t, lft_buf_view(&file), LF_IMAGE_FORMAT_BMP));
	}
	lft_end(t);
}

/* A 3-bit LZW code, least significant bit first, at bit `bits` of the raster. */
static size_t put_code(uint8_t* raster, size_t bits, uint32_t code)
{
	uint32_t bit;

	for (bit = 0; bit < 3; ++bit, ++bits)
	{
		raster[bits / 8] = (uint8_t)(raster[bits / 8] | ((code >> bit) & 1u) << (bits % 8));
	}
	return bits;
}

/* A 3 by 2 GIF of two frames, each filled with one colour of a four-colour palette: red, then green. */
static dd_view_u8 native_gif(void)
{
	lft_buf b = lft_builder();
	uint32_t index;

	lft_put(&b, lft_u8s(25, 'G', 'I', 'F', '8', '9', 'a', 3, 0, 2, 0, 0x81, 0, 0, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0,
	                    255));
	for (index = 1; index <= 2; ++index)
	{
		uint8_t raster[8];
		size_t bits = 0;
		int i;

		memset(raster, 0, sizeof raster);
		lft_put(&b, lft_u8s(11, 0x2c, 0, 0, 0, 0, 3, 0, 2, 0, 0, 2));
		for (i = 0; i < 6; ++i)
		{
			bits = put_code(raster, bits, 4);
			bits = put_code(raster, bits, index);
		}
		bits = put_code(raster, bits, 5);
		lft_put_u8(&b, (uint32_t)((bits + 7) / 8));
		lft_put(&b, dd_view_u8_make(raster, (bits + 7) / 8));
		lft_put_u8(&b, 0);
	}
	lft_put_u8(&b, 0x3b);
	return lft_buf_view(&b);
}

static void native_gif_preserves_complete_frames_palettes_and_control_extensions(dd_test* t)
{
	static const size_t lengths_cut[2] = {0, 25 + 18 + 14};
	dd_view_u8 good;
	dd_view_u8 file;
	lfp_capture c;
	document_decode d;
	size_t k;

	if (skip_unless_decoded(t, LF_IMAGE_FORMAT_GIF, "GIF documents are not built"))
	{
		return;
	}
	lft_begin(t);
	good = native_gif();
	/* A graphic control extension before the first frame: disposal 2, 50 ms, index 1 transparent. */
	file = lft_cat(3, lft_cut(good, 25), lft_u8s(8, 0x21, 0xf9, 4, 9, 5, 0, 1, 0), lft_from(good, 25));
	lfp_capture_init(&c, t);
	d = decode_into(t, file, LF_IMAGE_FORMAT_GIF, &c, NULL, NULL);
	DD_EXPECT_OK(t, d.status);
	DD_EXPECT_EQ_U64(t, 2, d.outcome.info.frames);
	if (DD_EXPECT_EQ_U64(t, 2, c.frame_count))
	{
		DD_EXPECT_EQ_U64(t, 0xffff0000u, c.frames[0].palette[1]);
		DD_EXPECT_EQ_U64(t, 0xff00ff00u, c.frames[1].palette[2]);
		DD_EXPECT(t, c.frames[0].frame.has_transparent && c.frames[0].frame.transparent == 1);
		DD_EXPECT(t, c.frames[0].frame.has_delay_ms && c.frames[0].frame.delay_ms == 50);
		DD_EXPECT(t, c.frames[0].frame.has_disposal && c.frames[0].frame.disposal == 2);
		DD_EXPECT(t, !c.frames[1].frame.has_transparent);
	}
	lfp_capture_free(&c);

	/* Cut before its trailer, both frames are kept, without a warning; cut in the second frame, the first is kept and
	   the cut is warned of. */
	for (k = 0; k < 2; ++k)
	{
		const size_t length = k == 0 ? good.len - 1 : lengths_cut[k];
		const bool whole = k == 0;

		lfp_capture_init(&c, t);
		d = decode_into(t, lft_cut(good, length), LF_IMAGE_FORMAT_GIF, &c, NULL, NULL);
		DD_EXPECT_OK(t, d.status);
		DD_EXPECT_EQ_U64(t, whole ? 2u : 1u, d.outcome.info.frames);
		DD_EXPECT_EQ_U64(t, d.outcome.info.frames, c.frame_count);
		DD_EXPECT(t, (d.outcome.warnings == 0) == whole);
		lfp_capture_free(&c);
	}
	DD_EXPECT(t, fails_to_decode(t, lft_cut(good, 25 + 14), LF_IMAGE_FORMAT_GIF));
	lft_end(t);
}

static void native_tiff_decodes_strips_and_keeps_complete_pages_before_a_damaged_directory(dd_test* t)
{
	/* tag, type, count, value */
	static const uint32_t entries[13][4] = {
		{256, 4, 1, 3},   {257, 4, 1, 2}, {258, 3, 3, 170}, {259, 3, 1, 1},  {262, 3, 1, 2},
		{273, 4, 1, 192}, {277, 3, 1, 3}, {278, 4, 1, 2},   {279, 4, 1, 18}, {282, 5, 1, 176},
		{283, 5, 1, 184}, {284, 3, 1, 1}, {296, 3, 1, 2},
	};
	lft_buf file;
	dd_slice_u8 huge;
	lfp_capture c;
	document_decode d;
	size_t i;
	size_t k;

	if (skip_unless_decoded(t, LF_IMAGE_FORMAT_TIFF, "TIFF documents are not built"))
	{
		return;
	}
	lft_begin(t);
	file = lft_builder();
	lft_put_text(&file, "II");
	lft_put_le16(&file, 42);
	lft_put_le32(&file, 8);
	lft_put_le16(&file, 13);
	for (i = 0; i < 13; ++i)
	{
		lft_put_le16(&file, entries[i][0]);
		lft_put_le16(&file, entries[i][1]);
		lft_put_le32(&file, entries[i][2]);
		lft_put_le32(&file, entries[i][3]);
	}
	lft_put_le32(&file, 0);
	lft_put_le16(&file, 8);
	lft_put_le16(&file, 8);
	lft_put_le16(&file, 8);
	lft_put_le32(&file, 72);
	lft_put_le32(&file, 1);
	lft_put_le32(&file, 72);
	lft_put_le32(&file, 1);
	for (i = 0; i < 6; ++i)
	{
		lft_put(&file, lft_u8s(3, 31, 61, 101));
	}

	/* Whole, and with its next directory's offset damaged: the page is kept either way, the damage warned of. */
	for (k = 0; k < 2; ++k)
	{
		const bool damaged = k == 1;
		const dd_slice_u8 bytes = lft_dup(lft_buf_view(&file));

		if (damaged)
		{
			memset(bytes.p + 166, 0xff, 4);
		}
		lfp_capture_init(&c, t);
		d = decode_into(t, lft_view(bytes), LF_IMAGE_FORMAT_TIFF, &c, NULL, NULL);
		DD_EXPECT_OK(t, d.status);
		DD_EXPECT_EQ_U64(t, 1, d.outcome.info.frames);
		DD_EXPECT(t, d.outcome.info.has_resolution != 0 && d.outcome.info.pixels_per_meter_x == 2834);
		DD_EXPECT(t, (d.outcome.warnings == 0) == !damaged);
		if (DD_EXPECT_EQ_U64(t, 1, c.frame_count))
		{
			const dd_view_u8 pixels = lfp_captured_pixels(&c, 0);

			DD_EXPECT_EQ_U64(t, LF_DOCUMENT_STORAGE_BGR24, (uint64_t)c.frames[0].frame.storage);
			DD_EXPECT(t, pixels.len >= 3 && pixels.p[0] == 101 && pixels.p[1] == 61 && pixels.p[2] == 31);
		}
		lfp_capture_free(&c);
	}

	/* A resolution too large to count in pixels a metre is held at the largest, and warned of. */
	huge = lft_dup(lft_buf_view(&file));
	memset(huge.p + 176, 0xff, 4);
	lfp_capture_init(&c, t);
	d = decode_into(t, lft_view(huge), LF_IMAGE_FORMAT_TIFF, &c, NULL, NULL);
	DD_EXPECT_OK(t, d.status);
	DD_EXPECT_EQ_U64(t, 0x80000000u, d.outcome.info.pixels_per_meter_x);
	DD_EXPECT(t, d.outcome.warnings != 0);
	lfp_capture_free(&c);

	/* A strip cut short fails, and says why. */
	lfp_capture_init(&c, t);
	d = decode_into(t, lft_cut(lft_buf_view(&file), file.len - 1), LF_IMAGE_FORMAT_TIFF, &c, NULL, NULL);
	DD_EXPECT(t, d.status != DD_OK);
	DD_EXPECT(t, d.error.text[0] != '\0');
	lfp_capture_free(&c);
	lft_end(t);
}

/* One uncompressed strip, as a TIFF declares it, and the pixels it reads as. */
typedef struct tiff_strip
{
	const char* label;
	uint32_t width;
	uint32_t height;
	uint32_t bits;
	uint32_t samples;
	/* 0 where zero is white, 1 where zero is black, 2 RGB. */
	uint32_t photometric;
	/* What ExtraSamples says the last sample is: 0 when it says nothing, 1 associated alpha, 2 unassociated. */
	uint32_t extra;
	/* Whether the decode asks for legacy TIFF storage. */
	bool legacy;
	uint8_t bytes[24];
	uint32_t len;
	lf_document_storage storage;
	/* BGRA, row after row. */
	uint32_t bgra[10];
} tiff_strip;

/* A little-endian TIFF of the strip, which follows its one directory. */
static dd_view_u8 tiff_of_strip(const tiff_strip* s)
{
	const bool doubles = s->bits == 64;
	const uint32_t count = s->extra != 0 || doubles ? 10 : 9;
	const uint32_t directory_end = 14 + count * 12;
	const uint32_t strip_offset = directory_end + (s->samples > 2 ? s->samples * 2 : 0) + (doubles ? 6 : 0);
	const uint32_t sample_bits = s->samples > 2 ? directory_end : s->samples == 2 ? s->bits | (s->bits << 16) : s->bits;
	/* tag, type, count, value */
	const uint32_t entries[10][4] = {
		{256, 4, 1, s->width},             /* ImageWidth */
		{257, 4, 1, s->height},            /* ImageLength */
		{258, 3, s->samples, sample_bits}, /* BitsPerSample */
		{259, 3, 1, 1},                    /* Compression: none */
		{262, 3, 1, s->photometric},       /* Photometric */
		{273, 4, 1, strip_offset},         /* StripOffsets */
		{277, 3, 1, s->samples},           /* SamplesPerPixel */
		{278, 4, 1, s->height},            /* RowsPerStrip */
		{279, 4, 1, s->len},               /* StripByteCounts */
		{doubles ? 339u : 338u, 3, doubles ? 3u : 1u, doubles ? directory_end + 6 : s->extra},
	};
	lft_buf file = lft_builder();
	uint32_t i;

	lft_put_text(&file, "II");
	lft_put_le16(&file, 42);
	lft_put_le32(&file, 8);
	lft_put_le16(&file, count);
	for (i = 0; i < count; ++i)
	{
		lft_put_le16(&file, entries[i][0]);
		lft_put_le16(&file, entries[i][1]);
		lft_put_le32(&file, entries[i][2]);
		lft_put_le32(&file, entries[i][3]);
	}
	lft_put_le32(&file, 0);
	if (s->samples > 2)
	{
		for (i = 0; i < s->samples; ++i)
		{
			lft_put_le16(&file, s->bits);
		}
	}
	if (doubles)
	{
		for (i = 0; i < 3; ++i)
		{
			lft_put_le16(&file, 3);
		}
	}
	lft_put(&file, lft_bytes(s->bytes, s->len));
	return lft_buf_view(&file);
}

static void native_tiff_decodes_grey_strips_of_every_depth_either_way_up_with_or_without_alpha(dd_test* t)
{
	/* ImageWalker #177: grey in strips failed as a palette that could not be read. Below 8 bits grey is indexed
	   through a ramp of levels, at 8 it is GRAY8, and wider or with alpha it is BGRA, or BGRX in legacy storage; every
	   row, colour's too, is the frame's length. */
	/* clang-format off */
	static const tiff_strip strips[] = {
		{"double RGB, normalized and NaN", 1, 1, 64, 3, 2, 0, false,
		 {0,0,0,0,0,0,0xf0,0x3f, 0,0,0,0,0,0,0xe0,0x3f, 0,0,0,0,0,0,0xf8,0x7f},
		 24, LF_DOCUMENT_STORAGE_BGRA32, {0xffff8000u}},
		{"6-bit row padding", 2, 2, 6, 1, 1, 0, false, {0x03, 0xf0, 0xfc, 0}, 4, LF_DOCUMENT_STORAGE_BGRA32,
		 {0xff000000u, 0xffffffffu, 0xffffffffu, 0xff000000u}},
		{"4-bit RGB", 2, 1, 4, 3, 2, 0, false, {0xf0, 0x00, 0x0f}, 3, LF_DOCUMENT_STORAGE_BGRA32,
		 {0xffff0000u, 0xff0000ffu}},
		{"1-bit, zero black", 5, 2, 1, 1, 1, 0, false, {0xb0, 0x48}, 2, LF_DOCUMENT_STORAGE_INDEXED1,
		 {0xffffffffu, 0xff000000u, 0xffffffffu, 0xffffffffu, 0xff000000u, 0xff000000u, 0xffffffffu, 0xff000000u,
		  0xff000000u, 0xffffffffu}},
		{"1-bit, zero white", 5, 2, 1, 1, 0, 0, false, {0xb0, 0x48}, 2, LF_DOCUMENT_STORAGE_INDEXED1,
		 {0xff000000u, 0xffffffffu, 0xff000000u, 0xff000000u, 0xffffffffu, 0xffffffffu, 0xff000000u, 0xffffffffu,
		  0xffffffffu, 0xff000000u}},
		{"2-bit, zero black", 5, 1, 2, 1, 1, 0, false, {0x1b, 0x80}, 2, LF_DOCUMENT_STORAGE_INDEXED2,
		 {0xff000000u, 0xff555555u, 0xffaaaaaau, 0xffffffffu, 0xffaaaaaau}},
		{"4-bit, zero white", 3, 1, 4, 1, 0, 0, false, {0x01, 0xf0}, 2, LF_DOCUMENT_STORAGE_INDEXED4,
		 {0xffffffffu, 0xffeeeeeeu, 0xff000000u}},
		{"4-bit, zero white, legacy storage", 3, 1, 4, 1, 0, 0, true, {0x01, 0xf0}, 2, LF_DOCUMENT_STORAGE_INDEXED4,
		 {0xffffffffu, 0xffeeeeeeu, 0xff000000u}},
		{"8-bit, zero black", 5, 2, 8, 1, 1, 0, false, {0, 64, 128, 200, 255, 10, 20, 30, 40, 50}, 10,
		 LF_DOCUMENT_STORAGE_GRAY8,
		 {0xff000000u, 0xff404040u, 0xff808080u, 0xffc8c8c8u, 0xffffffffu, 0xff0a0a0au, 0xff141414u, 0xff1e1e1eu,
		  0xff282828u, 0xff323232u}},
		{"8-bit, zero white", 5, 2, 8, 1, 0, 0, false, {0, 64, 128, 200, 255, 10, 20, 30, 40, 50}, 10,
		 LF_DOCUMENT_STORAGE_GRAY8,
		 {0xffffffffu, 0xffbfbfbfu, 0xff7f7f7fu, 0xff373737u, 0xff000000u, 0xfff5f5f5u, 0xffebebebu, 0xffe1e1e1u,
		  0xffd7d7d7u, 0xffcdcdcdu}},
		/* Wider than 8 bits, a level's high byte. */
		{"16-bit, zero white", 2, 1, 16, 1, 0, 0, false, {0x34, 0x12, 0x00, 0xff}, 4, LF_DOCUMENT_STORAGE_BGRA32,
		 {0xffedededu, 0xff000000u}},
		/* Unassociated alpha leaves grey as it is; associated alpha is taken back out of it. */
		{"8-bit and unassociated alpha, zero black", 2, 1, 8, 2, 1, 2, false, {100, 128, 200, 255}, 4,
		 LF_DOCUMENT_STORAGE_BGRA32, {0x80646464u, 0xffc8c8c8u}},
		{"8-bit and unassociated alpha, zero white", 2, 1, 8, 2, 0, 2, false, {100, 128, 0, 255}, 4,
		 LF_DOCUMENT_STORAGE_BGRA32, {0x809b9b9bu, 0xffffffffu}},
		{"8-bit and unassociated alpha, legacy storage", 2, 1, 8, 2, 1, 2, true, {100, 128, 200, 255}, 4,
		 LF_DOCUMENT_STORAGE_BGRX32, {0xff646464u, 0xffc8c8c8u}},
		{"8-bit and associated alpha", 3, 1, 8, 2, 1, 1, false, {50, 128, 0, 0, 255, 255}, 6,
		 LF_DOCUMENT_STORAGE_BGRA32, {0x80646464u, 0x00000000u, 0xffffffffu}},
		{"RGB", 5, 1, 8, 3, 2, 0, false, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, 15,
		 LF_DOCUMENT_STORAGE_BGR24, {0xff010203u, 0xff040506u, 0xff070809u, 0xff0a0b0cu, 0xff0d0e0fu}},
	};
	/* clang-format on */
	size_t k;

	if (skip_unless_decoded(t, LF_IMAGE_FORMAT_TIFF, "TIFF documents are not built"))
	{
		return;
	}
	lft_begin(t);
	for (k = 0; k < sizeof strips / sizeof strips[0]; ++k)
	{
		const tiff_strip* s = &strips[k];
		const uint32_t failures = t->failures;
		lf_document_options options = lf_document_options_default();
		lfp_capture c;
		document_decode d;

		options.legacy_tiff_storage = s->legacy;
		lfp_capture_init(&c, t);
		d = decode_into(t, tiff_of_strip(s), LF_IMAGE_FORMAT_TIFF, &c, &options, NULL);
		DD_EXPECT_OK(t, d.status);
		DD_EXPECT_EQ_U64(t, 0, d.outcome.warnings);
		DD_EXPECT(t, !c.row_mismatch);
		if (DD_EXPECT_EQ_U64(t, 1, c.frame_count))
		{
			const lfp_captured_frame* f = &c.frames[0];
			uint32_t out[10];
			lf_pixel_rows rows;
			dd_slice_u32 destination;
			dd_error error;
			size_t i;

			DD_EXPECT_EQ_U64(t, s->storage, f->frame.storage);
			DD_EXPECT_EQ_U64(t, s->height, f->rows);
			memset(out, 0, sizeof out);
			memset(&rows, 0, sizeof rows);
			rows.width = s->width;
			rows.height = s->height;
			rows.storage = f->frame.storage;
			rows.stride = f->stride;
			rows.pixels = lfp_captured_pixels(&c, 0);
			rows.palette.p = f->palette;
			rows.palette.len = f->palette_len;
			destination.p = out;
			destination.len = sizeof out / sizeof out[0];
			memset(&error, 0, sizeof error);
			if (DD_EXPECT_OK(t, lf_copy_bgra(&rows, destination, s->width, false, &error)))
			{
				for (i = 0; i < (size_t)s->width * s->height; ++i)
				{
					DD_EXPECT_EQ_U64(t, s->bgra[i], out[i]);
				}
			}
		}
		if (t->failures != failures)
		{
			dd_test_note(t, s->label);
		}
		lfp_capture_free(&c);
	}
	lft_end(t);
}

static void document_decoded_whole_keeps_each_frames_rows_and_palette_and_a_copy_stands_apart(dd_test* t)
{
	const lf_document_options options = lf_document_options_default();
	lf_document_keeper keeper;
	lf_document_outcome outcome;
	dd_error error;

	lft_begin(t);
	lf_document_keeper_init(&keeper, lft_arena(), keeper_budget, true);
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, lf_decode_document(lft_reader(monochrome_pcx()), LF_IMAGE_FORMAT_PCX, &options, t->alloc, NULL,
	                                   &keeper.sink, &outcome, &error));
	DD_EXPECT(t, memcmp(&keeper.document.info, &outcome.info, sizeof outcome.info) == 0);
	DD_EXPECT_EQ_U64(t, 1, keeper.document.info.frames);
	if (DD_EXPECT_EQ_U64(t, 1, keeper.document.frames.len))
	{
		const lf_decoded_frame* frame = &keeper.document.frames.p[0];
		const lf_pixel_rows rows = lf_decoded_frame_rows(frame);
		static const uint32_t expected[6] = {0xffffffffu, 0xff000000u, 0xffffffffu,
		                                     0xff000000u, 0xffffffffu, 0xff000000u};
		uint32_t bgra[6];
		dd_slice_u32 out;
		dd_slice_u8 copy;

		DD_EXPECT(t, frame->width == 3 && frame->height == 2 && frame->stride == 4);
		DD_EXPECT_EQ_U64(t, LF_DOCUMENT_STORAGE_INDEXED1, (uint64_t)frame->storage);
		DD_EXPECT(t,
		          frame->palette.len == 2 && frame->palette.p[0] == 0xff000000u && frame->palette.p[1] == 0xffffffffu);
		DD_EXPECT_BYTES(t, lft_u8s(8, 0xa0, 0, 0, 0, 0x40, 0, 0, 0), frame->pixels);

		memset(bgra, 0, sizeof bgra);
		out.p = bgra;
		out.len = 6;
		DD_EXPECT_OK(t, lf_copy_bgra(&rows, out, 3, false, &error));
		DD_EXPECT(t, memcmp(bgra, expected, sizeof bgra) == 0);

		/* A copy of the frame's pixels stands apart from the kept document. */
		copy = lft_dup(frame->pixels);
		DD_EXPECT_BYTES(t, frame->pixels, lft_view(copy));
		copy.p[0] = 0;
		DD_EXPECT_EQ_U64(t, 0xa0, frame->pixels.p[0]);
	}
	lft_end(t);
}

/* One row of a storage, padded to four bytes, as lf_copy_bgra reads it into out: its status. */
static dd_status read_row(lf_document_storage storage, dd_view_u8 row, uint32_t width, const uint32_t* palette,
                          size_t palette_len, bool has_transparent, uint32_t transparent, uint32_t* out)
{
	uint8_t padded[16];
	lf_pixel_rows rows;
	dd_slice_u32 destination;
	dd_error error;

	memset(padded, 0, sizeof padded);
	memcpy(padded, row.p, row.len < sizeof padded ? row.len : sizeof padded);
	memset(&rows, 0, sizeof rows);
	rows.width = width;
	rows.height = 1;
	rows.storage = storage;
	rows.stride = (row.len + 3) / 4 * 4;
	rows.pixels = dd_view_u8_make(padded, rows.stride);
	rows.palette.p = palette;
	rows.palette.len = palette_len;
	rows.has_transparent = has_transparent;
	rows.transparent = transparent;
	destination.p = out;
	destination.len = width;
	memset(&error, 0, sizeof error);
	return lf_copy_bgra(&rows, destination, width, false, &error);
}

/* The row of a storage reads as the BGRA words expected. */
static void expect_row(dd_test* t, lf_document_storage storage, dd_view_u8 row, uint32_t width, const uint32_t* palette,
                       size_t palette_len, const uint32_t* expected)
{
	uint32_t out[4];
	uint32_t i;

	memset(out, 0, sizeof out);
	if (DD_EXPECT_OK(t, read_row(storage, row, width, palette, palette_len, false, 0, out)))
	{
		for (i = 0; i < width; ++i)
		{
			DD_EXPECT_EQ_U64(t, expected[i], out[i]);
		}
	}
}

static dd_status copy_rows(const lf_pixel_rows* rows, uint32_t* out, size_t len, size_t stride, bool bottom_up)
{
	dd_slice_u32 destination;
	dd_error error;

	destination.p = out;
	destination.len = len;
	memset(&error, 0, sizeof error);
	return lf_copy_bgra(rows, destination, stride, bottom_up, &error);
}

static void copy_bgra_reads_every_storage_as_bgra_indexed_through_its_palette_and_the_rest_opaque_but_bgra32(dd_test* t)
{
	static const uint32_t four[4] = {0xff000001u, 0xff000002u, 0xff000003u, 0x80000004u};
	static const uint32_t indexed2[4] = {0x80000004u, 0xff000003u, 0xff000002u, 0xff000001u};
	static const uint32_t indexed4[2] = {0xff111111u, 0xffffffffu};
	static const uint32_t gray[1] = {0xff808080u};
	static const uint32_t bgr555[2] = {0xfff8f8f8u, 0xff0000f8u};
	static const uint32_t bgr565[2] = {0xfff80000u, 0xff00fc00u};
	static const uint32_t opaque[1] = {0xff030201u};
	static const uint32_t bgra32[1] = {0x04030201u};
	static const uint8_t two_rows[8] = {1, 0, 0, 0, 2, 0, 0, 0};
	static const uint8_t indices[8] = {1, 0, 0, 0, 9, 0, 0, 0};
	uint32_t sixteen[16];
	uint32_t out[4];
	uint32_t small[1];
	lf_pixel_rows rows;
	lf_pixel_rows past;
	lf_pixel_rows unnamed;
	size_t i;

	lft_begin(t);
	for (i = 0; i < 16; ++i)
	{
		sixteen[i] = 0xff000000u;
	}
	sixteen[1] = 0xff111111u;
	sixteen[15] = 0xffffffffu;
	expect_row(t, LF_DOCUMENT_STORAGE_INDEXED2, lft_u8s(1, 0xe4), 4, four, 4, indexed2);
	expect_row(t, LF_DOCUMENT_STORAGE_INDEXED4, lft_u8s(1, 0x1f), 2, sixteen, 16, indexed4);
	/* Index 2 is the transparent one: its alpha is cleared. */
	memset(out, 0, sizeof out);
	if (DD_EXPECT_OK(t, read_row(LF_DOCUMENT_STORAGE_INDEXED8, lft_u8s(2, 1, 2), 2, four, 4, true, 2, out)))
	{
		DD_EXPECT_EQ_U64(t, 0xff000002u, out[0]);
		DD_EXPECT_EQ_U64(t, 0x00000003u, out[1]);
	}
	expect_row(t, LF_DOCUMENT_STORAGE_GRAY8, lft_u8s(1, 0x80), 1, NULL, 0, gray);
	expect_row(t, LF_DOCUMENT_STORAGE_BGR555, lft_u8s(4, 0xff, 0x7f, 0x1f, 0x00), 2, NULL, 0, bgr555);
	expect_row(t, LF_DOCUMENT_STORAGE_BGR565, lft_u8s(4, 0x00, 0xf8, 0xe0, 0x07), 2, NULL, 0, bgr565);
	expect_row(t, LF_DOCUMENT_STORAGE_BGR24, lft_u8s(3, 1, 2, 3), 1, NULL, 0, opaque);
	expect_row(t, LF_DOCUMENT_STORAGE_BGRX32, lft_u8s(4, 1, 2, 3, 0), 1, NULL, 0, opaque);
	expect_row(t, LF_DOCUMENT_STORAGE_BGRA32, lft_u8s(4, 1, 2, 3, 4), 1, NULL, 0, bgra32);

	/* Rows bottom-up, as a Windows bitmap holds them, come out top-down; and either way about. */
	memset(&rows, 0, sizeof rows);
	rows.width = 1;
	rows.height = 2;
	rows.storage = LF_DOCUMENT_STORAGE_GRAY8;
	rows.stride = 4;
	rows.bottom_up = true;
	rows.pixels = dd_view_u8_make(two_rows, sizeof two_rows);
	DD_EXPECT_OK(t, copy_rows(&rows, out, 2, 1, false));
	DD_EXPECT(t, out[0] == 0xff020202u && out[1] == 0xff010101u);
	DD_EXPECT_OK(t, copy_rows(&rows, out, 2, 1, true));
	DD_EXPECT(t, out[0] == 0xff010101u && out[1] == 0xff020202u);

	/* An index past the palette, a destination too small, rows that do not hold what they describe, and a storage
	   libfiles does not name. */
	DD_EXPECT_STATUS(t, DD_MALFORMED, read_row(LF_DOCUMENT_STORAGE_INDEXED8, lft_u8s(1, 4), 1, four, 4, false, 0, out));
	past = rows;
	past.storage = LF_DOCUMENT_STORAGE_INDEXED8;
	past.bottom_up = false;
	past.pixels = dd_view_u8_make(indices, sizeof indices);
	past.palette.p = four;
	past.palette.len = 4;
	DD_EXPECT_STATUS(t, DD_MALFORMED, copy_rows(&past, out, 2, 1, false));
	DD_EXPECT_EQ_U64(t, four[1], out[0]);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, copy_rows(&rows, small, 1, 1, false));
	unnamed = rows;
	unnamed.storage = (lf_document_storage)200;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, copy_rows(&unnamed, out, 2, 1, false));
	rows.stride = 2;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, copy_rows(&rows, out, 2, 1, false));
	lft_end(t);
}

static const dd_test_case document_cases[] = {
	{"bmp_image_round_trip", bmp_image_round_trip},
	{"stopped_encode_never_writes", stopped_encode_never_writes},
	{"invalid_documents", invalid_documents},
	{"document_refuse_each", document_refuse_each},
	{"native_wpg_levels_preserve_rgb_rows_and_reject_incomplete_rasters",
     native_wpg_levels_preserve_rgb_rows_and_reject_incomplete_rasters},
	{"native_pcx_preserves_packed_rows_and_the_monochrome_palette",
     native_pcx_preserves_packed_rows_and_the_monochrome_palette},
	{"native_pcx_rejects_every_incomplete_raster_and_a_zero_length_run",
     native_pcx_rejects_every_incomplete_raster_and_a_zero_length_run},
	{"native_pcx_fails_with_each_allocation_refused", native_pcx_fails_with_each_allocation_refused},
	{"native_decoding_distinguishes_refusal_cancellation_and_working_memory_limits",
     native_decoding_distinguishes_refusal_cancellation_and_working_memory_limits},
	{"native_png_whose_read_runs_out_of_memory_says_so", native_png_whose_read_runs_out_of_memory_says_so},
	{"native_gif_whose_read_runs_out_of_memory_says_so", native_gif_whose_read_runs_out_of_memory_says_so},
	{"native_tiff_whose_next_directory_cannot_be_read_says_it_ran_out_of_memory",
     native_tiff_whose_next_directory_cannot_be_read_says_it_ran_out_of_memory},
	{"native_bmp_honours_row_order_zero_pixel_offsets_and_zero_resolution",
     native_bmp_honours_row_order_zero_pixel_offsets_and_zero_resolution},
	{"native_gif_preserves_complete_frames_palettes_and_control_extensions",
     native_gif_preserves_complete_frames_palettes_and_control_extensions},
	{"native_tiff_decodes_strips_and_keeps_complete_pages_before_a_damaged_directory",
     native_tiff_decodes_strips_and_keeps_complete_pages_before_a_damaged_directory},
	{"native_tiff_decodes_grey_strips_of_every_depth_either_way_up_with_or_without_alpha",
     native_tiff_decodes_grey_strips_of_every_depth_either_way_up_with_or_without_alpha},
	{"document_decoded_whole_keeps_each_frames_rows_and_palette_and_a_copy_stands_apart",
     document_decoded_whole_keeps_each_frames_rows_and_palette_and_a_copy_stands_apart},
	{"copy_bgra_reads_every_storage_as_bgra_indexed_through_its_palette_and_the_rest_opaque_but_bgra32",
     copy_bgra_reads_every_storage_as_bgra_indexed_through_its_palette_and_the_rest_opaque_but_bgra32},
};

const dd_test_suite lf_document_suite = {"document", document_cases, sizeof document_cases / sizeof document_cases[0]};
