// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The AVIF encoder's entry point in a build without AVIF encoding.

#include "libfiles/encode.h"

#include "encode_internal.h"

dd_status lf_encode_avif(const dd_image_view* image, const lf_embedded_metadata* metadata,
                         const lf_avif_options* options, const dd_allocator* alloc, dd_arena* scratch,
                         const dd_file_writer* out, const lf_note_sink* notes, dd_error* error)
{
	(void)image;
	(void)metadata;
	(void)options;
	(void)alloc;
	(void)scratch;
	(void)out;
	(void)notes;
	return lf_fail(error, DD_UNSUPPORTED, "libfiles was built without AVIF encoding");
}
