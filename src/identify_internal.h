// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The identification the scans make through a reader they already hold, so identifying a file issues no read
// of its own, and the file type an image format is.

#ifndef LF_IDENTIFY_INTERNAL_H
#define LF_IDENTIFY_INTERNAL_H

#include "lf_file.h"
#include "libfiles/identify.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* What the file f reads is, as lf_identify_file names it, read through f. Unknown when f cannot be read. */
lf_file_type lf_identify_read(lf_file* f);

/* The file type a still image format is; unknown for unknown. */
lf_file_type lf_file_type_of_image(lf_image_format format);

#ifdef __cplusplus
}
#endif

#endif
