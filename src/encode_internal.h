// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the encoders share: the signatures metadata blocks begin with, the EXIF block written when an image has
// no EXIF but an orientation, the notes an encode makes, and the one way an encoded file reaches the caller's writer.
// Failures are statuses with text (dd_error); no encoder jumps out of a public call. Everything here is inline or
// static, because encode_png.c is built alone into libfiles_png, which shares only this header with the other encoders.

#ifndef LF_ENCODE_INTERNAL_H
#define LF_ENCODE_INTERNAL_H

#include "codec_memory_internal.h"
#include "draft_internal.h"
#include "lf_base.h"
#include "libfiles/encode.h"
#include "result_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The signatures metadata blocks begin with in a JPEG or a PNG, each with the one zero byte that ends it. */
static const uint8_t lf_encode_xmp_signature[29] = "http://ns.adobe.com/xap/1.0/";
static const uint8_t lf_encode_icc_signature[12] = "ICC_PROFILE";
static const uint8_t lf_encode_photoshop_signature[14] = "Photoshop 3.0";
static const uint8_t lf_encode_exif_signature[6] = {0x45, 0x78, 0x69, 0x66, 0x00, 0x00};

/* Whether a block begins with the "Exif\0\0" signature. */
static inline bool lf_is_exif_signature(dd_view_u8 block)
{
	return block.len >= sizeof lf_encode_exif_signature &&
	       memcmp(block.p, lf_encode_exif_signature, sizeof lf_encode_exif_signature) == 0;
}

/* The notes an encode made, in order: each is given to the caller's sink as it is made, and its text copied into arena,
   where the encode reads them back - a failed encode's message is its notes joined. A note the arena refuses is not
   kept (the arena's failed flag says so), but the sink has it. The list lives as long as the arena it is made in. */
typedef struct lf_notes
{
	dd_arena* arena;
	dd_string* items;
	size_t count;
	size_t cap;
	const lf_note_sink* sink; /* may be null */
} lf_notes;

static inline void lf_notes_init(lf_notes* notes, dd_arena* arena, const lf_note_sink* sink)
{
	notes->arena = arena;
	notes->items = NULL;
	notes->count = 0;
	notes->cap = 0;
	notes->sink = sink;
}

static inline void lf_notes_add(lf_notes* notes, dd_string text)
{
	dd_string copy;
	dd_string* slot;

	if (notes->sink != NULL && notes->sink->note != NULL)
	{
		notes->sink->note(notes->sink->ctx, text);
	}
	copy = dd_arena_string(notes->arena, text);
	slot = (dd_string*)lf_draft_push(notes->arena, (void**)&notes->items, &notes->count, &notes->cap, sizeof(dd_string),
	                                 _Alignof(dd_string));
	if (slot != NULL)
	{
		*slot = copy;
	}
}

static inline dd_view_string lf_notes_list(const lf_notes* notes)
{
	dd_view_string list;
	list.p = notes->items;
	list.len = notes->count;
	return list;
}

/* The notes, one after another, joined by "; ", in arena: the message of an encode that failed, where the last note
   says why. NUL-terminated, so it can be given to lf_fail; empty when there is no text or the arena refuses. */
static inline dd_string lf_encode_join_notes(dd_arena* arena, dd_view_string notes)
{
	static const uint8_t empty[1] = {0};
	size_t length = 0;
	size_t at = 0;
	size_t i;
	uint8_t* text;

	for (i = 0; i < notes.len; ++i)
	{
		if ((length != 0 && !dd_add_size(length, 2, &length)) || !dd_add_size(length, notes.p[i].len, &length))
		{
			arena->failed = true;
			return dd_string_make(empty, 0);
		}
	}
	if (length == 0 || length == SIZE_MAX)
	{
		return dd_string_make(empty, 0);
	}
	text = (uint8_t*)dd_arena_alloc_uninit(arena, length + 1, 1);
	if (text == NULL)
	{
		return dd_string_make(empty, 0);
	}
	for (i = 0; i < notes.len; ++i)
	{
		if (at != 0)
		{
			memcpy(text + at, "; ", 2);
			at += 2;
		}
		if (notes.p[i].len != 0)
		{
			memcpy(text + at, notes.p[i].p, notes.p[i].len);
		}
		at += notes.p[i].len;
	}
	text[length] = 0;
	return dd_string_make(text, length);
}

/* One IFD holding the orientation and nothing after it, without the "Exif\0\0" signature, written into arena. Empty,
   with the arena failed, when it refuses. */
static inline dd_view_u8 lf_encode_orientation_exif(dd_arena* arena, uint16_t orientation)
{
	static const uint8_t ifd[26] = {0x49, 0x49, 0x2A, 0x00, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x12, 0x01, 0x03,
	                                0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
	dd_slice_u8 s = dd_arena_bytes(arena, sizeof ifd);

	if (s.p == NULL)
	{
		return dd_view_u8_make(NULL, 0);
	}
	memcpy(s.p, ifd, sizeof ifd);
	s.p[18] = (uint8_t)orientation;
	return dd_slice_u8_view(s);
}

/* Writes an encoded file whole to out, from offset 0, and cuts out to its length where it can be resized: the one way
   every encoder hands over what it made, once it has made all of it. The writer's own status where it fails. */
static inline dd_status lf_encode_write(const dd_file_writer* out, dd_view_u8 bytes, dd_error* error)
{
	dd_status status = out->write_at(out->ctx, 0, bytes);

	if (status == DD_OK && out->resize != NULL)
	{
		status = out->resize(out->ctx, (uint64_t)bytes.len);
	}
	if (status != DD_OK)
	{
		return lf_fail(error, status, "the encoded file could not be written");
	}
	return DD_OK;
}

#ifdef __cplusplus
}
#endif

#endif
