// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The box header every ISO base media file shares - MP4 and QuickTime, HEIF and AVIF, and the JPEG XL
// container - decoded once, in its 32-bit and 64-bit forms, and the four-character codes boxes and sample entries are
// named by. What a size means once read - one that runs to the end, one smaller than its header or larger than what
// holds it - stays each reader's rule, since each follows its own reference.

#ifndef LF_BMFF_INTERNAL_H
#define LF_BMFF_INTERNAL_H

#include "lf_base.h"
#include "lf_file.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Four-character codes are written as the number a big-endian read of their bytes gives, the code beside it. RIFF reads
   its codes little-endian, and keeps its own. */

typedef struct lf_box_header
{
	uint32_t type;
	/* The size as written: the 32-bit field, or the 64-bit one after it when the 32-bit field is one. */
	uint64_t size;
	/* Eight bytes, or sixteen with a 64-bit size. */
	uint32_t header;
} lf_box_header;

static inline bool lf_box_large(const lf_box_header* h)
{
	return h->header == 16;
}

typedef enum lf_header_status
{
	LF_HEADER_BOX,
	/* Fewer than eight bytes: no box starts here. */
	LF_HEADER_NONE,
	/* A 64-bit size the bytes left cannot hold. */
	LF_HEADER_CUT,
} lf_header_status;

/* The header at the start of bytes. */
static inline lf_header_status lf_read_box_header_bytes(dd_view_u8 bytes, lf_box_header* out)
{
	out->size = 0;
	out->type = 0;
	out->header = 8;
	if (bytes.len < 8)
	{
		return LF_HEADER_NONE;
	}

	out->size = lf_load_be32(bytes.p);
	out->type = lf_load_be32(bytes.p + 4);
	if (out->size != 1)
	{
		return LF_HEADER_BOX;
	}
	if (bytes.len < 16)
	{
		return LF_HEADER_CUT;
	}

	out->size = (uint64_t)lf_load_be32(bytes.p + 8) << 32 | lf_load_be32(bytes.p + 12);
	out->header = 16;
	return LF_HEADER_BOX;
}

/* The header at pos, where left bytes remain of what holds it. Each field is read only once it is needed, so a header
   costs a reader over a stream no more than its fields do. A failed read is recorded in the file. */
static inline lf_header_status lf_read_box_header(lf_file* f, uint64_t pos, uint64_t left, lf_box_header* out)
{
	out->size = 0;
	out->type = 0;
	out->header = 8;
	if (left < 8)
	{
		return LF_HEADER_NONE;
	}

	out->size = lf_file_be32(f, pos);
	out->type = lf_file_be32(f, pos + 4);
	if (out->size != 1)
	{
		return LF_HEADER_BOX;
	}
	if (left < 16)
	{
		return LF_HEADER_CUT;
	}

	out->size = lf_file_be64(f, pos + 8);
	out->header = 16;
	return LF_HEADER_BOX;
}

/* A code's four characters as they stand, as libheif and libjxl hand one to a caller: written into out (four bytes). */
static inline void lf_fourcc_text(uint32_t code, uint8_t* out)
{
	out[0] = (uint8_t)(code >> 24);
	out[1] = (uint8_t)(code >> 16);
	out[2] = (uint8_t)(code >> 8);
	out[3] = (uint8_t)code;
}

#ifdef __cplusplus
}
#endif

#endif
