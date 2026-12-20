// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The sinks and readers lf_pixels_support.h describes.

#include "lf_pixels_support.h"

#include <string.h>

/* A warning's words and a newline, appended to what the sink keeps as far as they fit. */
static void keep_words(char* out, size_t cap, dd_string text)
{
	const size_t used = strlen(out);
	size_t n = text.len;

	if (used + 1 >= cap)
	{
		return;
	}
	if (n > cap - used - 2)
	{
		n = cap - used - 2;
	}
	if (n != 0)
	{
		memcpy(out + used, text.p, n);
	}
	out[used + n] = '\n';
	out[used + n + 1] = '\0';
}

/* Whether the kept warnings hold the words. */
static bool words_kept(const char* kept, const char* words)
{
	return words[0] != '\0' && strstr(kept, words) != NULL;
}

/* ---- Image sinks
   ---------------------------------------------------------------------------------------------------- */

void lfp_sink_init(lfp_sink* s, dd_test* t)
{
	memset(s, 0, sizeof *s);
	s->t = t;
	s->cancel_after = UINT32_MAX;
}

void lfp_sink_free(lfp_sink* s)
{
	if (s->memory != NULL)
	{
		dd_free(s->t->alloc, s->memory, s->size);
	}
	s->memory = NULL;
	s->size = 0;
	s->stride = 0;
	s->rows = 0;
}

/* The bytes a row of the frame's pixels takes, as dd_image_layout gives them; 0 for a frame of no size. */
static size_t frame_row_bytes(const lf_frame_info* frame)
{
	size_t stride = 0;
	size_t size = 0;

	if (frame->width > INT32_MAX || frame->height > INT32_MAX ||
	    !dd_image_layout(frame->format, (int32_t)frame->width, (int32_t)frame->height, &stride, &size))
	{
		return 0;
	}
	return stride;
}

static dd_image_slice sink_allocate(void* ctx, const lf_frame_info* frame)
{
	lfp_sink* s = (lfp_sink*)ctx;
	const size_t row = frame_row_bytes(frame);
	dd_image_slice slice;

	memset(&slice, 0, sizeof slice);
	s->calls += 1;
	s->frame = *frame;
	s->frame.exif = dd_view_u8_make(NULL, 0);
	if (frame->exif.len <= LFP_EXIF_CAP)
	{
		if (frame->exif.len != 0)
		{
			memcpy(s->exif, frame->exif.p, frame->exif.len);
		}
		s->exif_len = frame->exif.len;
	}
	else
	{
		s->exif_len = SIZE_MAX;
	}
	if (s->refuse || (s->only_bgrx && frame->format != DD_PIXEL_BGRX8) || row == 0)
	{
		return slice;
	}

	lfp_sink_free(s);
	s->stride = row + s->padding;
	s->rows = frame->format == DD_PIXEL_NV12 ? (size_t)frame->height + ((size_t)frame->height + 1) / 2
	                                         : (size_t)frame->height;
	s->size = s->stride * s->rows;
	s->memory = (uint8_t*)dd_alloc(s->t->alloc, s->size);
	if (s->memory == NULL)
	{
		s->size = 0;
		return slice;
	}
	memset(s->memory, LFP_UNTOUCHED, s->size);
	slice.pixels = s->memory;
	slice.stride = (ptrdiff_t)s->stride;
	slice.width = (int32_t)frame->width;
	slice.height = (int32_t)frame->height;
	slice.format = frame->format;
	return slice;
}

static bool sink_accept(void* ctx, const lf_frame_info* frame)
{
	lfp_sink* s = (lfp_sink*)ctx;

	s->accepts += 1;
	s->declared = *frame;
	s->declared.exif = dd_view_u8_make(NULL, 0);
	return !s->refuse_declared;
}

static bool sink_cancelled(void* ctx)
{
	lfp_sink* s = (lfp_sink*)ctx;

	s->polls += 1;
	return s->polls > s->cancel_after;
}

static void sink_warning(void* ctx, dd_string text)
{
	lfp_sink* s = (lfp_sink*)ctx;

	s->warnings += 1;
	keep_words(s->warning_text, sizeof s->warning_text, text);
}

lf_image_sink lfp_sink_table(lfp_sink* s)
{
	lf_image_sink table;

	memset(&table, 0, sizeof table);
	table.ctx = s;
	table.accept = sink_accept;
	table.allocate = sink_allocate;
	table.cancelled = sink_cancelled;
	table.warning = sink_warning;
	return table;
}

const uint8_t* lfp_sink_row(const lfp_sink* s, size_t y)
{
	return s->memory + y * s->stride;
}

bool lfp_sink_pixel_is(const lfp_sink* s, size_t x, size_t y, uint32_t b0, uint32_t b1, uint32_t b2, uint32_t b3)
{
	const uint8_t* p;

	if (s->memory == NULL || y >= s->rows || (x + 1) * 4 > s->stride)
	{
		return false;
	}
	p = lfp_sink_row(s, y) + x * 4;
	return (uint32_t)p[0] == b0 && (uint32_t)p[1] == b1 && (uint32_t)p[2] == b2 && (uint32_t)p[3] == b3;
}

bool lfp_sink_padding_untouched(const lfp_sink* s)
{
	const size_t row = frame_row_bytes(&s->frame);
	size_t y;
	size_t x;

	for (y = 0; y < s->rows; ++y)
	{
		for (x = row; x < s->stride; ++x)
		{
			if (lfp_sink_row(s, y)[x] != LFP_UNTOUCHED)
			{
				return false;
			}
		}
	}
	return true;
}

bool lfp_sink_warned(const lfp_sink* s, const char* words)
{
	return words_kept(s->warning_text, words);
}

dd_image_slice lfp_sink_slice(const lfp_sink* s)
{
	dd_image_slice slice;

	memset(&slice, 0, sizeof slice);
	slice.pixels = s->memory;
	slice.stride = (ptrdiff_t)s->stride;
	slice.width = (int32_t)s->frame.width;
	slice.height = (int32_t)s->frame.height;
	slice.format = s->frame.format;
	return slice;
}

dd_view_u8 lfp_sink_bytes(const lfp_sink* s)
{
	return dd_view_u8_make(s->memory, s->size);
}

void lfp_sink_wide(const lfp_sink* s, size_t x, size_t y, uint16_t out[4])
{
	memset(out, 0, 4 * sizeof out[0]);
	if (s->memory == NULL || y >= s->rows || (x + 1) * 8 > s->stride)
	{
		return;
	}
	memcpy(out, lfp_sink_row(s, y) + x * 8, 4 * sizeof out[0]);
}

dd_status lfp_decode_reader(dd_test* t, const dd_file_reader* file, const lf_decode_options* options, lfp_sink* sink,
                            lf_decode_outcome* out, dd_error* error)
{
	const lf_image_sink table = lfp_sink_table(sink);

	return lf_decode(file, options, t->alloc, NULL, &table, out, error);
}

dd_status lfp_decode(dd_test* t, dd_view_u8 bytes, const lf_decode_options* options, lfp_sink* sink,
                     lf_decode_outcome* out, dd_error* error)
{
	lft_file file;

	lft_file_init(&file, bytes);
	return lfp_decode_reader(t, &file.reader, options, sink, out, error);
}

/* ---- Document sinks
   ------------------------------------------------------------------------------------------------- */

void lfp_capture_init(lfp_capture* c, dd_test* t)
{
	memset(c, 0, sizeof *c);
	c->t = t;
	c->cancel_after = UINT32_MAX;
}

void lfp_capture_free(lfp_capture* c)
{
	uint32_t i;

	for (i = 0; i < c->frame_count; ++i)
	{
		lfp_captured_frame* f = &c->frames[i];
		if (f->pixels != NULL)
		{
			dd_free(c->t->alloc, f->pixels, f->size);
		}
		f->pixels = NULL;
	}
	for (i = 0; i < c->metadata_count; ++i)
	{
		lfp_captured_metadata* m = &c->metadata[i];
		if (m->bytes != NULL)
		{
			dd_free(c->t->alloc, m->bytes, m->len);
		}
		m->bytes = NULL;
	}
	if (c->frames != NULL)
	{
		dd_free(c->t->alloc, c->frames, LFP_CAPTURE_FRAMES * sizeof *c->frames);
		c->frames = NULL;
	}
	c->frame_count = 0;
	c->metadata_count = 0;
}

/* The frame the sink is writing: the newest it began and kept; null when it kept none, or the newest was past what it
   keeps. */
static lfp_captured_frame* writing_frame(lfp_capture* c)
{
	if (c->frame_count == 0 || c->begun > c->frame_count)
	{
		return NULL;
	}
	return &c->frames[c->frame_count - 1];
}

static bool capture_begin(void* ctx, const lf_document_frame* frame)
{
	lfp_capture* c = (lfp_capture*)ctx;
	lfp_captured_frame* f;
	size_t n;

	c->begun += 1;
	if (c->refuse_frame != 0 && c->begun == c->refuse_frame)
	{
		return false;
	}
	if (c->frame_count == LFP_CAPTURE_FRAMES)
	{
		return true;
	}
	if (c->frames == NULL)
	{
		c->frames = (lfp_captured_frame*)dd_alloc(c->t->alloc, LFP_CAPTURE_FRAMES * sizeof *c->frames);
		if (c->frames == NULL)
		{
			return false;
		}
	}

	f = &c->frames[c->frame_count];
	memset(f, 0, sizeof *f);
	f->frame = *frame;
	f->frame.palette.p = NULL;
	f->frame.palette.len = 0;
	n = frame->palette.len < 256 ? frame->palette.len : 256;
	if (n != 0)
	{
		memcpy(f->palette, frame->palette.p, n * sizeof f->palette[0]);
	}
	f->palette_len = n;
	f->stride = lf_document_row_bytes(frame->width, frame->storage);
	f->size = f->stride * frame->height;
	if (f->size != 0)
	{
		f->pixels = (uint8_t*)dd_alloc(c->t->alloc, f->size);
		if (f->pixels == NULL)
		{
			return false;
		}
		memset(f->pixels, LFP_UNTOUCHED, f->size);
	}
	c->frame_count += 1;
	return true;
}

static void capture_row(void* ctx, uint32_t y, dd_view_u8 bytes)
{
	lfp_capture* c = (lfp_capture*)ctx;
	lfp_captured_frame* f = writing_frame(c);

	if (f == NULL)
	{
		if (c->begun <= c->frame_count)
		{
			c->row_mismatch = true;
		}
		return;
	}
	if (y >= f->frame.height || bytes.len != f->stride || f->pixels == NULL)
	{
		c->row_mismatch = true;
		return;
	}
	memcpy(f->pixels + (size_t)y * f->stride, bytes.p, f->stride);
	f->rows += 1;
}

static void capture_end(void* ctx, const lf_document_frame* frame)
{
	lfp_capture* c = (lfp_capture*)ctx;
	lfp_captured_frame* f = writing_frame(c);

	(void)frame;
	if (f != NULL)
	{
		f->ended = true;
	}
}

static void capture_metadata(void* ctx, lf_document_metadata kind, dd_view_u8 bytes)
{
	lfp_capture* c = (lfp_capture*)ctx;
	lfp_captured_metadata* m;

	if (c->metadata_count == LFP_CAPTURE_METADATA)
	{
		return;
	}
	m = &c->metadata[c->metadata_count];
	m->kind = kind;
	m->bytes = NULL;
	m->len = 0;
	if (bytes.len != 0)
	{
		m->bytes = (uint8_t*)dd_alloc(c->t->alloc, bytes.len);
		if (m->bytes == NULL)
		{
			return;
		}
		memcpy(m->bytes, bytes.p, bytes.len);
		m->len = bytes.len;
	}
	c->metadata_count += 1;
}

static void capture_metadata_complete(void* ctx)
{
	((lfp_capture*)ctx)->metadata_complete = true;
}

static bool capture_cancelled(void* ctx)
{
	lfp_capture* c = (lfp_capture*)ctx;

	c->polls += 1;
	return c->polls > c->cancel_after;
}

static void capture_progress(void* ctx, uint32_t current, uint32_t total)
{
	lfp_capture* c = (lfp_capture*)ctx;

	c->progress_calls += 1;
	c->progress_current = current;
	c->progress_total = total;
}

static void capture_warning(void* ctx, dd_string text)
{
	lfp_capture* c = (lfp_capture*)ctx;

	c->warnings += 1;
	keep_words(c->warning_text, sizeof c->warning_text, text);
}

bool lfp_capture_warned(const lfp_capture* c, const char* words)
{
	return words_kept(c->warning_text, words);
}

lf_document_sink lfp_capture_sink(lfp_capture* c)
{
	lf_document_sink sink;

	memset(&sink, 0, sizeof sink);
	sink.ctx = c;
	sink.begin_frame = capture_begin;
	sink.row = capture_row;
	sink.end_frame = capture_end;
	sink.metadata = capture_metadata;
	sink.metadata_complete = capture_metadata_complete;
	sink.cancelled = capture_cancelled;
	sink.progress = capture_progress;
	sink.warning = capture_warning;
	return sink;
}

dd_view_u8 lfp_capture_metadata(const lfp_capture* c, lf_document_metadata kind)
{
	uint32_t i;

	for (i = 0; i < c->metadata_count; ++i)
	{
		if (c->metadata[i].kind == kind)
		{
			return dd_view_u8_make(c->metadata[i].bytes, c->metadata[i].len);
		}
	}
	return dd_view_u8_make(NULL, 0);
}

dd_view_u8 lfp_captured_pixels(const lfp_capture* c, uint32_t i)
{
	if (i >= c->frame_count)
	{
		return dd_view_u8_make(NULL, 0);
	}
	return dd_view_u8_make(c->frames[i].pixels, c->frames[i].size);
}

dd_status lfp_decode_document(dd_test* t, dd_view_u8 bytes, lf_image_format format, const lf_document_options* options,
                              lfp_capture* c, lf_document_outcome* out, dd_error* error)
{
	const lf_document_sink sink = lfp_capture_sink(c);
	lft_file file;

	lft_file_init(&file, bytes);
	return lf_decode_document(&file.reader, format, options, t->alloc, NULL, &sink, out, error);
}

/* ---- Readers
   -------------------------------------------------------------------------------------------------------- */

static uint64_t blocked_size(void* ctx)
{
	const lfp_blocked_reader* b = (const lfp_blocked_reader*)ctx;

	return b->inner->size(b->inner->ctx);
}

static dd_status blocked_read(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	lfp_blocked_reader* b = (lfp_blocked_reader*)ctx;
	size_t done = 0;

	b->reads += 1;
	while (done < out.len)
	{
		const size_t want = out.len - done < b->block ? out.len - done : b->block;
		size_t n = 0;
		const dd_status status = b->inner->read_at(b->inner->ctx, offset + done, dd_slice_u8_make(out.p + done, want),
		                                           &n);

		done += n;
		if (status != DD_OK)
		{
			*got = done;
			return status;
		}
		if (n < want)
		{
			break;
		}
	}
	*got = done;
	return DD_OK;
}

void lfp_blocked_reader_init(lfp_blocked_reader* b, const dd_file_reader* inner, size_t block)
{
	b->inner = inner;
	b->block = block != 0 ? block : 1;
	b->reads = 0;
	b->reader.size = blocked_size;
	b->reader.read_at = blocked_read;
	b->reader.ctx = b;
}
