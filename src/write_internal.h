// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the format writers share and do not export: the plan a planner builds and the context it is called
// with, the packet readers, the byte lists a planner writes into, and the patch helpers every planner uses. Each
// format's planner adds replacements to the plan it is given, or fails it with a reason; the framework in write.c
// checks the plan and applies it.

#ifndef LF_WRITE_INTERNAL_H
#define LF_WRITE_INTERNAL_H

#include "lf_base.h"
#include "lf_file.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A plan under construction. Its replacements' data is copied into arena, where the plan lives; error says why the plan
   fails, and stays DD_OK while the plan is sound. A planner that fails the plan returns at once: the framework refuses
   what it made. */
typedef struct lf_plan_builder
{
	dd_arena* arena;
	uint64_t source_size;
	lf_replacement* items;
	size_t count;
	size_t cap;
	dd_error error;
} lf_plan_builder;

/* Adds a replacement of the bytes [offset, offset + length) by data, which is copied. When the arena refuses, the plan
   fails. */
void lf_plan_add(lf_plan_builder* plan, uint64_t offset, uint64_t length, dd_view_u8 data, uint8_t step);

/* Fails the plan with status and text. The first failure stays. */
void lf_plan_fail(lf_plan_builder* plan, dd_status status, const char* text);

/* What a planner is called with: the source read through its window, the update, the plan, and the scratch its drafts
   live in. */
typedef struct lf_plan_context
{
	lf_file* file;
	const lf_metadata_update* update;
	lf_plan_builder* plan;
	dd_arena* scratch;
} lf_plan_context;

/* Fails the plan, and reports true, when the scratch arena refused an allocation: the bytes built since are then
   partial. */
static inline bool lf_plan_refused(lf_plan_context* context)
{
	if (!context->scratch->failed)
	{
		return false;
	}
	lf_plan_fail(context->plan, lf_arena_status(context->scratch), "out of memory");
	return true;
}

/* Each planner adds the replacements that bring its format's metadata to the update, or fails the plan. The framework
   has already checked that the file is long enough and that the packet is writable. */
void lf_plan_png(lf_plan_context* context);
void lf_plan_gif(lf_plan_context* context);
void lf_plan_webp(lf_plan_context* context);
void lf_plan_jxl(lf_plan_context* context);
void lf_plan_heif(lf_plan_context* context);
void lf_plan_jpeg(lf_plan_context* context);
void lf_plan_tiff(lf_plan_context* context);
void lf_plan_psd(lf_plan_context* context);
void lf_plan_mp4(lf_plan_context* context);
void lf_plan_asf(lf_plan_context* context);
void lf_plan_riff(lf_plan_context* context);
void lf_plan_mp3(lf_plan_context* context);
void lf_plan_flv(lf_plan_context* context);

/* What a format's packet reader finds: the packet, copied into the arena it was read in, and whether the file's
   structure could be read. A reader that cannot read the structure - or a file read that failed - leaves readable
   false, so the packet is unknown, not absent. */
typedef struct lf_packet_reading
{
	dd_view_u8 packet;
	bool readable;
} lf_packet_reading;

/* The format tests for a file's first bytes, which lf_detect_file_format applies after the image formats. */
bool lf_is_iso_media(dd_view_u8 head);
bool lf_is_asf(dd_view_u8 head);
bool lf_is_riff_media(dd_view_u8 head);
bool lf_is_mpeg_audio(dd_view_u8 head);
bool lf_is_flv(dd_view_u8 head);

/* The packet readers: the file's packet, read as its scan reads it, copied into arena. */
void lf_read_mp4_packet(lf_file* f, dd_arena* arena, lf_packet_reading* out);
void lf_read_asf_packet(lf_file* f, dd_arena* arena, lf_packet_reading* out);
void lf_read_riff_packet(lf_file* f, dd_arena* arena, lf_packet_reading* out);
/* The ID3v2 tag that leads an MPEG audio file - or a FLAC file, which some taggers lead with one - by id3's rule, which
   the scan keeps too. */
void lf_read_mp3_packet(lf_file* f, dd_arena* arena, lf_packet_reading* out);
void lf_read_flv_packet(lf_file* f, dd_arena* arena, lf_packet_reading* out);
/* An AIFF's packet: its last APPL chunk signed "XMP ", as its scan finds it. */
void lf_read_aiff_packet(lf_file* f, dd_arena* arena, lf_packet_reading* out);

/* The packet as a planner writes it: padded to the old packet's exact length when it fits there, so the file can be
   patched where it lies; else compact with the default padding. Made in arena. False, with error set, where the packet
   cannot be serialized: its status is a failure, RDF cannot say its tree, or the arena refused. */
bool lf_serialize_packet(const lf_xmp_meta* meta, uint64_t old_length, dd_arena* arena, dd_view_u8* out,
                         dd_error* error);

/* The packet a planner writes, serialized into the scratch arena. False, with the plan failed, where it cannot be
   serialized or the arena refused. */
static inline bool lf_plan_packet(lf_plan_context* context, const lf_xmp_meta* meta, uint64_t old_length,
                                  dd_view_u8* out)
{
	dd_error error = {DD_OK, ""};
	if (!lf_serialize_packet(meta, old_length, context->scratch, out, &error))
	{
		lf_plan_fail(context->plan, error.status != DD_OK ? error.status : DD_MALFORMED, error.text);
		return false;
	}
	return !lf_plan_refused(context);
}

/* Same-length replacements for the bytes of updated that differ from original, which starts at offset in the file. Runs
   closer than a few bytes are joined. */
void lf_plan_diff_patches(lf_plan_builder* plan, uint64_t offset, dd_view_u8 original, dd_view_u8 updated);

/* One replacement from the first byte that differs to the last, for a structure whose parts may have moved, so it is
   written at once rather than as patches that each depend on the others. Nothing is added when the bytes are equal. */
void lf_plan_changed_span(lf_plan_builder* plan, uint64_t offset, dd_view_u8 original, dd_view_u8 updated,
                          uint8_t step);

/* A same-length rewrite of what lies at offset in f, as the one span of it that changes, or nothing when nothing does.
   Patched where the file lies, an edit then writes only what it changed: a rating in a padded packet is a byte or two,
   not the packet. */
void lf_plan_push_changed(lf_file* f, lf_plan_builder* plan, uint64_t offset, dd_view_u8 updated, uint8_t step);

/* Bytes a planner writes, grown in an arena. The bytes live until the arena is freed or restored. */
typedef struct lf_byte_list
{
	uint8_t* p;
	size_t len;
	size_t cap;
} lf_byte_list;

/* Appends bytes. False when the arena refuses, which the planner reports as a failed plan. */
bool lf_byte_list_append(dd_arena* arena, lf_byte_list* list, dd_view_u8 bytes);
bool lf_byte_list_append_be32(dd_arena* arena, lf_byte_list* list, uint32_t value);
bool lf_byte_list_append_le32(dd_arena* arena, lf_byte_list* list, uint32_t value);

static inline dd_view_u8 lf_byte_list_view(const lf_byte_list* list)
{
	dd_view_u8 v;
	v.p = list->p;
	v.len = list->len;
	return v;
}

/* The planners build their bytes with these puts, which do not check each append. A refused append leaves the scratch
   arena failed, and it stays failed until a restore, so a planner checks lf_plan_refused before it uses what it
   built. */
static inline void lf_byte_list_put(dd_arena* arena, lf_byte_list* list, dd_view_u8 bytes)
{
	(void)lf_byte_list_append(arena, list, bytes);
}

static inline void lf_byte_list_put_u8(dd_arena* arena, lf_byte_list* list, uint8_t value)
{
	lf_byte_list_put(arena, list, lf_view_u8_make(&value, 1));
}

static inline void lf_byte_list_put_be16(dd_arena* arena, lf_byte_list* list, uint16_t value)
{
	uint8_t b[2] = {(uint8_t)(value >> 8), (uint8_t)value};
	lf_byte_list_put(arena, list, lf_view_u8_make(b, 2));
}

static inline void lf_byte_list_put_le16(dd_arena* arena, lf_byte_list* list, uint16_t value)
{
	uint8_t b[2] = {(uint8_t)value, (uint8_t)(value >> 8)};
	lf_byte_list_put(arena, list, lf_view_u8_make(b, 2));
}

static inline void lf_byte_list_put_be32(dd_arena* arena, lf_byte_list* list, uint32_t value)
{
	uint8_t b[4] = {(uint8_t)(value >> 24), (uint8_t)(value >> 16), (uint8_t)(value >> 8), (uint8_t)value};
	lf_byte_list_put(arena, list, lf_view_u8_make(b, 4));
}

static inline void lf_byte_list_put_le32(dd_arena* arena, lf_byte_list* list, uint32_t value)
{
	uint8_t b[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
	lf_byte_list_put(arena, list, lf_view_u8_make(b, 4));
}

static inline void lf_byte_list_put_be64(dd_arena* arena, lf_byte_list* list, uint64_t value)
{
	lf_byte_list_put_be32(arena, list, (uint32_t)(value >> 32));
	lf_byte_list_put_be32(arena, list, (uint32_t)value);
}

static inline void lf_byte_list_put_le64(dd_arena* arena, lf_byte_list* list, uint64_t value)
{
	lf_byte_list_put_le32(arena, list, (uint32_t)value);
	lf_byte_list_put_le32(arena, list, (uint32_t)(value >> 32));
}

static inline void lf_byte_list_put_zeros(dd_arena* arena, lf_byte_list* list, size_t count)
{
	static const uint8_t zeros[256] = {0};
	while (count != 0)
	{
		const size_t n = count < sizeof zeros ? count : sizeof zeros;
		lf_byte_list_put(arena, list, lf_view_u8_make(zeros, n));
		count -= n;
	}
}

#ifdef __cplusplus
}
#endif

#endif
