// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the format decoders share and do not export: the decode context and its outcome draft, the cursor they
// read headers with, the memory the sink gives them as rows, and the decoder's state (libjpeg's decompressor, kept
// between images). Each decoder returns DD_OK when it wrote the image; any other status says why it did not, with its
// text in the draft.

#ifndef LF_DECODE_INTERNAL_H
#define LF_DECODE_INTERNAL_H

#include "codec_memory_internal.h"
#include "lf_base.h"
#include "lf_file.h"
#include "libfiles/decode.h"
#include "result_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A position in a file, read forward. A read or skip past the end sets the file's failed status, which the decoder
   reports as a file cut short; the cursor's accessors then yield zero. */
typedef struct lf_cursor
{
	lf_file* file;
	uint64_t pos;
} lf_cursor;

static inline uint64_t lf_cursor_remaining(const lf_cursor* c)
{
	return c->pos <= c->file->size ? c->file->size - c->pos : 0;
}

static inline uint8_t lf_cursor_u8(lf_cursor* c)
{
	const uint8_t v = lf_file_u8(c->file, c->pos);
	c->pos += 1;
	return v;
}

static inline uint16_t lf_cursor_be16(lf_cursor* c)
{
	const uint16_t v = lf_file_be16(c->file, c->pos);
	c->pos += 2;
	return v;
}

static inline uint32_t lf_cursor_be32(lf_cursor* c)
{
	const uint32_t v = lf_file_be32(c->file, c->pos);
	c->pos += 4;
	return v;
}

static inline uint16_t lf_cursor_le16(lf_cursor* c)
{
	const uint16_t v = lf_file_le16(c->file, c->pos);
	c->pos += 2;
	return v;
}

static inline uint32_t lf_cursor_le32(lf_cursor* c)
{
	const uint32_t v = lf_file_le32(c->file, c->pos);
	c->pos += 4;
	return v;
}

/* Reads dst.len bytes at the cursor into dst, and moves past them. */
static inline void lf_cursor_read(lf_cursor* c, dd_slice_u8 dst)
{
	lf_file_read(c->file, c->pos, dst);
	c->pos += dst.len;
}

/* Moves past size bytes; a skip past the end is the file cut short. */
static inline void lf_cursor_skip(lf_cursor* c, uint64_t size)
{
	if (size > lf_cursor_remaining(c))
	{
		lf_file_fail_text(c->file, DD_TRUNCATED, "a skip runs past the end of the file");
		return;
	}
	c->pos += size;
}

/* Moves to an absolute position; past the end is the file cut short. */
static inline void lf_cursor_seek(lf_cursor* c, uint64_t to)
{
	if (to > c->file->size)
	{
		lf_file_fail_text(c->file, DD_TRUNCATED, "a seek runs past the end of the file");
		return;
	}
	c->pos = to;
}

/* The memory a decoder writes a frame into, as the sink gave it: rows stride bytes apart, and for NV12 the chroma plane
   - the slice's own, or the rows that follow its luma. */
typedef struct lf_frame_memory
{
	uint8_t* pixels;
	size_t stride;
	uint8_t* chroma;
	size_t chroma_stride;
	dd_image_slice slice;
} lf_frame_memory;

/* Row y of the memory's pixels. */
static inline uint8_t* lf_frame_row(const lf_frame_memory* memory, uint32_t y)
{
	return memory->pixels + (size_t)y * memory->stride;
}

/* Row y of its chroma plane. */
static inline uint8_t* lf_frame_chroma_row(const lf_frame_memory* memory, uint32_t y)
{
	return memory->chroma + (size_t)y * memory->chroma_stride;
}

/* The decode's outcome as a draft: what the decoder did, and the frame it wrote. */
typedef struct lf_decode_draft
{
	lf_frame_info frame;
	dd_image_slice memory; /* what the sink gave, once it gave it */
	dd_string error_text;
	uint32_t warnings;
	bool truncated;
	bool refused;
	bool cancelled;
} lf_decode_draft;

/* What a decoder is called with: its file, the sink, the options, the memory it works in, the decoder's state, and the
   outcome it fills in. */
typedef struct lf_decode_context
{
	lf_file* file;
	const lf_image_sink* sink;
	const lf_decode_options* options;
	const dd_allocator* alloc; /* what libpng and libjxl allocate through */
	dd_arena* scratch;
	struct lf_decoder* decoder;
	lf_decode_draft* out;
} lf_decode_context;

/* A decoder's status, and the text the outcome keeps when it fails. Use it for every failure a decoder reports. */
dd_status lf_decode_fail(lf_decode_context* context, dd_status status, const char* text);

/* A warning, given to the sink and counted: what a decoder skipped or could not read but went on past. */
void lf_decode_warn(lf_decode_context* context, dd_string text);

/* Whether the sink accepts frame before anything is decoded: false, recorded as refused, when it does not. */
bool lf_decode_accept(lf_decode_context* context, const lf_frame_info* frame);

/* Asks the sink for memory for frame, as soon as the size is known and before a pixel is written. DD_OK with *out the
   memory; DD_REFUSED, recorded, when the sink refuses; DD_TOO_SMALL or DD_INVALID_ARGUMENT when what it gives cannot
   hold the frame. The frame is recorded in the outcome, its EXIF view dropped. */
dd_status lf_decode_allocate(lf_decode_context* context, const lf_frame_info* frame, lf_frame_memory* out);

/* Whether the sink asks the decode to stop: true, recorded as cancelled, when it does. */
bool lf_decode_cancelled(lf_decode_context* context);

/* Each format's decoder: DD_OK once the image is written (its frame in the outcome), otherwise the status it stopped
   with. A build without the format's codec has a decoder that answers DD_UNSUPPORTED. */
dd_status lf_decode_psd(lf_decode_context* context);
dd_status lf_decode_png(lf_decode_context* context);
dd_status lf_decode_webp(lf_decode_context* context);
dd_status lf_decode_heif(lf_decode_context* context);
dd_status lf_decode_jxl(lf_decode_context* context);
dd_status lf_decode_jpeg(lf_decode_context* context);

/* libjpeg's decompressor, kept by a decoder between images. Opaque here; the JPEG adapter defines it, and a build
   without libjpeg-turbo has one of no size. */
typedef struct lf_jpeg_state lf_jpeg_state;

/* The bytes a state takes, aligned to 8. */
size_t lf_jpeg_state_size(void);

/* Gives back what libjpeg holds for a state (null is ignored). The state's own bytes are its holder's. */
void lf_jpeg_state_close(lf_jpeg_state* state);

/* The decoder's state: one block, made by lf_decoder_init or lf_decoder_create, with libjpeg's state after it. */
struct lf_decoder
{
	size_t size;         /* the block's bytes, as lf_decoder_size gave them */
	lf_jpeg_state* jpeg; /* in the block, past this struct; null where the build has no JPEG */
	bool jpeg_ready;     /* libjpeg's decompressor was made in it, and is closed with it */
};

#ifdef __cplusplus
}
#endif

#endif
