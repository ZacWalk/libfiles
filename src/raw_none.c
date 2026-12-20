// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Camera raw in a build without LibRaw and the DNG SDK (LIBFILES_RAW off): a load and a scan answer
// DD_UNSUPPORTED. CMake builds this in place of raw.c, raw_listing.c and the C++ adapters; raw_rules.c is built either
// way.

#include "draft_internal.h"
#include "result_internal.h"

#include "libfiles/raw.h"

#include <string.h>

static const char raw_none_text[] = "libfiles was built without camera raw";

dd_status lf_load_raw(const dd_file_reader* file, dd_string name, bool prefer_preview, bool allow_16bit,
                      const dd_allocator* alloc, dd_arena* scratch, const lf_image_sink* sink,
                      const dd_file_writer* preview, lf_raw_load_outcome* out, dd_error* error)
{
	(void)file;
	(void)name;
	(void)prefer_preview;
	(void)allow_16bit;
	(void)alloc;
	(void)scratch;
	(void)sink;
	(void)preview;
	memset(out, 0, sizeof *out);
	out->orientation = DD_ORIENTATION_TOP_LEFT;
	return lf_fail(error, DD_UNSUPPORTED, raw_none_text);
}

dd_status lf_scan_raw(const dd_file_reader* file, dd_string name, lf_scan_intent intent, const dd_allocator* alloc,
                      dd_arena* scratch, const lf_image_sink* thumbnail_sink, dd_pack* pack,
                      const lf_raw_scan_result** out, dd_error* error)
{
	(void)file;
	(void)name;
	(void)intent;
	(void)alloc;
	(void)scratch;
	(void)thumbnail_sink;
	(void)pack;
	(void)out;
	return lf_fail(error, DD_UNSUPPORTED, raw_none_text);
}
