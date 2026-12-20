// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The TIFF codec's entry points in a build without libtiff (LIBFILES_TIFF off): native TIFF documents are
// neither decoded nor encoded, with DD_UNSUPPORTED. CMake builds this in place of document_tiff.c and
// encode_document_tiff.c.

#include "document_internal.h"
#include "encode_document_internal.h"

dd_status lf_document_tiff(lf_document_decode* d)
{
	return lf_document_fail(d, DD_UNSUPPORTED, "libfiles was built without TIFF");
}

lf_doc_result lf_doc_tiff_encode(lf_doc_job* j, const lf_decoded_document* document)
{
	(void)j;
	(void)document;
	return lf_doc_fail(DD_UNSUPPORTED, "libfiles was built without TIFF encoding");
}

lf_doc_result lf_doc_tiff_encode_image(lf_doc_job* j, const dd_image_view* view, const lf_document_info* info,
                                       const lf_embedded_metadata* metadata)
{
	(void)j;
	(void)view;
	(void)info;
	(void)metadata;
	return lf_doc_fail(DD_UNSUPPORTED, "libfiles was built without TIFF encoding");
}
