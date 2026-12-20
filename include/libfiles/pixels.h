// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Pixels in memory, as dd.h holds them - dd_image_view, what an encoder and a colour conversion read, and
// dd_image_slice, the caller's memory a decoder writes - and which of them libfiles can read and write. dd.h's
// dd_image_layout says how large a picture is; lf_frame_layout, in decode.h, says it for the frame a decode will write.

#ifndef LF_PIXELS_H
#define LF_PIXELS_H

#include "dd.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Whether libfiles reads and writes pixels of this format: every one dd.h names but P010, which is for video. */
bool lf_pixel_format_known(dd_pixel_format format);

/* Pixels an encoder or a colour conversion can read: a format libfiles knows, a size above zero, a stride that holds a
   row, and for NV12 a chroma plane - its own, or the rows that follow the luma - whose stride holds a row of pairs.
   Reads view; keeps nothing. */
bool lf_image_view_valid(const dd_image_view* view);

/* Memory a decoder can write a picture of width by height in format into: pixels that are not null, the slice's own
   format equal to format, its width and height at least the picture's, a stride that holds a row, and for NV12 a
   chroma plane - its own, or (height + 1) / 2 rows after the luma at the same stride. Reads slice; keeps nothing. */
bool lf_image_slice_fits(const dd_image_slice* slice, dd_pixel_format format, uint32_t width, uint32_t height);

#ifdef __cplusplus
}
#endif

#endif
