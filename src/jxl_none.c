// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The JPEG XL codec's entry points in a build without libjxl (LIBFILES_JXL off): each answers DD_UNSUPPORTED,
// or false. CMake builds this in place of decode_jxl.c, encode_jxl.c and jxl_runner.c.

#include "decode_internal.h"
#include "encode_internal.h"

#include "libfiles/encode.h"

static const char jxl_none_text[] = "libfiles was built without JPEG XL";

dd_status lf_decode_jxl(lf_decode_context* context)
{
	return lf_decode_fail(context, DD_UNSUPPORTED, jxl_none_text);
}

dd_status lf_encode_jxl(const dd_image_view* image, const lf_embedded_metadata* metadata, const lf_jxl_options* options,
                        const dd_allocator* alloc, dd_arena* scratch, const dd_file_writer* out,
                        const lf_note_sink* notes, dd_error* error)
{
	(void)image;
	(void)metadata;
	(void)options;
	(void)alloc;
	(void)scratch;
	(void)out;
	(void)notes;
	return lf_fail(error, DD_UNSUPPORTED, jxl_none_text);
}

dd_status lf_transcode_jpeg_to_jxl(dd_view_u8 jpeg, int32_t effort, const dd_dispatch* dispatch,
                                   const dd_allocator* alloc, dd_arena* scratch, const dd_file_writer* out,
                                   const lf_note_sink* notes, dd_error* error)
{
	(void)jpeg;
	(void)effort;
	(void)dispatch;
	(void)alloc;
	(void)scratch;
	(void)out;
	(void)notes;
	return lf_fail(error, DD_UNSUPPORTED, jxl_none_text);
}

dd_status lf_reconstruct_jpeg(dd_view_u8 jxl, const dd_allocator* alloc, dd_arena* scratch, const dd_file_writer* out,
                              dd_error* error)
{
	(void)jxl;
	(void)alloc;
	(void)scratch;
	(void)out;
	return lf_fail(error, DD_UNSUPPORTED, jxl_none_text);
}

bool lf_read_jxl_compression(dd_view_u8 jxl, const dd_allocator* alloc, lf_jxl_compression* out)
{
	(void)jxl;
	(void)alloc;
	(void)out;
	return false;
}
