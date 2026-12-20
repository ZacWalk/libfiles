// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The GIF codec's entry points in a build without giflib (LIBFILES_GIF off): native GIF documents are neither
// decoded nor encoded, with DD_UNSUPPORTED. CMake builds this in place of document_gif.c and encode_document_gif.c.

#include "document_internal.h"
#include "encode_document_internal.h"

dd_status lf_document_gif(lf_document_decode* d)
{
	return lf_document_fail(d, DD_UNSUPPORTED, "libfiles was built without GIF");
}

lf_doc_result lf_doc_gif_encode(lf_doc_job* j, const lf_decoded_document* document)
{
	(void)j;
	(void)document;
	return lf_doc_fail(DD_UNSUPPORTED, "libfiles was built without GIF encoding");
}
