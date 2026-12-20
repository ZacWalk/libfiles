// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The PNG codec's entry points in a build without libpng (LIBFILES_PNG off): each answers DD_UNSUPPORTED.
// CMake builds this in place of decode_png.c, encode_png.c and encode_document_png.c.

#include "decode_internal.h"
#include "document_internal.h"
#include "encode_document_internal.h"

#include "libfiles/encode.h"

static const char png_none_text[] = "libfiles was built without PNG";

dd_status lf_decode_png(lf_decode_context* context)
{
	return lf_decode_fail(context, DD_UNSUPPORTED, png_none_text);
}

dd_status lf_document_png(lf_document_decode* d)
{
	return lf_document_fail(d, DD_UNSUPPORTED, png_none_text);
}

dd_status lf_encode_png(const dd_image_view* image, const lf_embedded_metadata* metadata, const dd_allocator* alloc,
                        dd_arena* scratch, const dd_file_writer* out, const lf_note_sink* notes, dd_error* error)
{
	(void)image;
	(void)metadata;
	(void)alloc;
	(void)scratch;
	(void)out;
	(void)notes;
	return lf_fail(error, DD_UNSUPPORTED, png_none_text);
}

lf_doc_result lf_doc_png_encode(lf_doc_job* j, const lf_decoded_document* document)
{
	(void)j;
	(void)document;
	return lf_doc_fail(DD_UNSUPPORTED, "libfiles was built without PNG encoding");
}
