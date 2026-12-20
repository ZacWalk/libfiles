// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The WebP codec's entry points in a build without libwebp (LIBFILES_WEBP off): each answers DD_UNSUPPORTED,
// or false. CMake builds this in place of decode_webp.c and encode_webp.c.

#include "decode_internal.h"
#include "encode_internal.h"

#include "libfiles/encode.h"

static const char webp_none_text[] = "libfiles was built without WebP";

dd_status lf_decode_webp(lf_decode_context* context)
{
	return lf_decode_fail(context, DD_UNSUPPORTED, webp_none_text);
}

dd_status lf_encode_webp(const dd_image_view* image, const lf_embedded_metadata* metadata,
                         const lf_webp_options* options, const dd_allocator* alloc, dd_arena* scratch,
                         const dd_file_writer* out, const lf_note_sink* notes, dd_error* error)
{
	(void)image;
	(void)metadata;
	(void)options;
	(void)alloc;
	(void)scratch;
	(void)out;
	(void)notes;
	return lf_fail(error, DD_UNSUPPORTED, webp_none_text);
}

bool lf_read_webp_compression(dd_view_u8 webp, lf_webp_compression* out)
{
	(void)webp;
	(void)out;
	return false;
}
