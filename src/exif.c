// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Reading an EXIF block's picture metadata, and the summary a scan takes from one. The walk covers IFD0 and
// the Exif, GPS and Interoperability directories it points to - and any they point to in turn - with a Canon maker
// note's lens; tiff_editor.c holds the walk, what it takes for a well-formed entry, how it decodes text, and which of
// two tags that record the same thing wins. The orientation and IFD1's thumbnail are the summary's, by the one rule the
// scan, the TIFF scanner and the JPEG decoder share.

#include "libfiles/exif.h"
#include "libfiles/scan.h"
#include "result_internal.h"
#include "tiff_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

_Static_assert(sizeof(lf_exif_metadata) == 296, "lf_exif_metadata is 296 bytes: a block's record depends on it");

/* The byte order a TIFF stream opens with, or false for a stream too short to hold any of it. */
static bool tiff_byte_order(dd_view_u8 tiff, bool* little_endian)
{
	if (tiff.len <= 16)
	{
		return false;
	}
	if (tiff.p[0] == 0x49 && tiff.p[1] == 0x49)
	{
		*little_endian = true;
		return true;
	}
	if (tiff.p[0] == 0x4d && tiff.p[1] == 0x4d)
	{
		*little_endian = false;
		return true;
	}
	return false;
}

static void layout_exif_metadata(dd_packer* p, const void* draft)
{
	const lf_exif_draft* d = (const lf_exif_draft*)draft;
	const dd_ref root = dd_pack_space(p, sizeof(lf_exif_metadata), _Alignof(lf_exif_metadata));
	lf_exif_metadata* r = (lf_exif_metadata*)dd_packer_at(p, root);
	lf_pack_exif_data(p, d, r != NULL ? &r->data : NULL);
}

const lf_exif_metadata* lf_exif_metadata_in(dd_arena* arena, const lf_exif_draft* d)
{
	dd_allocator alloc = lf_arena_allocator(arena);
	dd_pack pack = dd_pack_alloc(&alloc);
	const dd_block* block = NULL;

	if (dd_pack_make(layout_exif_metadata, d, LF_EXIF_METADATA_MAGIC, LF_EXIF_METADATA_VERSION, &pack, &block) != DD_OK)
	{
		arena->failed = true;
		return NULL;
	}
	return (const lf_exif_metadata*)block;
}

const lf_exif_metadata* lf_exif_read_in(dd_arena* arena, dd_view_u8 tiff)
{
	lf_exif_draft draft;
	bool little_endian = true;

	memset(&draft, 0, sizeof draft);
	if (tiff_byte_order(tiff, &little_endian))
	{
		lf_file file;
		lf_tiff_bytes data;

		lf_file_init_memory(&file, tiff);
		data.file = &file;
		data.little_endian = little_endian;
		lf_tiff_read_metadata(&data, UINT32_MAX, arena, &draft);
	}
	return arena->failed ? NULL : lf_exif_metadata_in(arena, &draft);
}

dd_status lf_read_exif(dd_view_u8 tiff, dd_arena* scratch, dd_pack* pack, const lf_exif_metadata** out, dd_error* error)
{
	dd_arena_mark mark;
	lf_exif_draft draft;
	bool little_endian = true;
	const dd_block* block = NULL;
	dd_status status;

	if (out == NULL || pack == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the result is required");
	}
	if (scratch == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "scratch is required");
	}

	mark = dd_arena_save(scratch);
	memset(&draft, 0, sizeof draft);
	if (tiff_byte_order(tiff, &little_endian))
	{
		lf_file file;
		lf_tiff_bytes data;

		lf_file_init_memory(&file, tiff);
		data.file = &file;
		data.little_endian = little_endian;
		lf_tiff_read_metadata(&data, UINT32_MAX, scratch, &draft);
	}

	if (scratch->failed)
	{
		status = lf_fail(error, lf_arena_status(scratch), "the EXIF block would not fit in scratch");
	}
	else
	{
		status = dd_pack_make(layout_exif_metadata, &draft, LF_EXIF_METADATA_MAGIC, LF_EXIF_METADATA_VERSION, pack,
		                      &block);
		if (status != DD_OK)
		{
			(void)lf_fail(error, status, "the EXIF block could not be packed");
		}
	}
	dd_arena_restore(scratch, mark);
	if (status == DD_OK)
	{
		*out = (const lf_exif_metadata*)block;
	}
	return status;
}

lf_exif_summary lf_summarize_exif(dd_view_u8 tiff)
{
	lf_exif_summary none;
	bool little_endian = true;
	lf_file file;
	lf_tiff_bytes data;

	memset(&none, 0, sizeof none);
	if (!tiff_byte_order(tiff, &little_endian))
	{
		return none;
	}

	lf_file_init_memory(&file, tiff);
	data.file = &file;
	data.little_endian = little_endian;
	return lf_tiff_summarize(&data);
}
