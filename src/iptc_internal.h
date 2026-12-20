// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: An IPTC-IIM dataset's header, read alike by the reader and the writer.

#ifndef LF_IPTC_INTERNAL_H
#define LF_IPTC_INTERNAL_H

#include "lf_base.h"
#include "libfiles/iptc.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct lf_iim_header
{
	uint8_t record;
	uint8_t number;
	/* Where the dataset's data starts in the block, and how many bytes it holds. */
	size_t data_offset;
	size_t length;
} lf_iim_header;

/* The header of the dataset at offset, when there is one to trust: the 0x1C marker, the record and dataset numbers, and
   a size whose data lies inside the block - two octets or, with the top bit set, IIM 4.1's count of the one to four
   octets that follow and hold it. False otherwise, and a walk stops there. */
bool lf_read_iim_header(dd_view_u8 block, size_t offset, lf_iim_header* out);

/* The fields of an IPTC-IIM block, read as lf_read_iptc reads them and packed in arena, to be read back where they are:
   for the reads inside libfiles that keep everything in a call's scratch. Null, with the arena failed, when it
   refuses. */
const lf_iptc_fields* lf_iptc_read_in(dd_arena* arena, dd_view_u8 block);

#ifdef __cplusplus
}
#endif

#endif
