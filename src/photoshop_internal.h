// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: How a Photoshop image resource is read, by every walker of a block of them: the PSD scan, the JPEG APP13
// split, the writers and the JPEG encoder. Its data must lie inside the block; the pad byte after the last resource's
// data may be missing, as some writers leave it, and every writer here puts it back.

#ifndef LF_PHOTOSHOP_INTERNAL_H
#define LF_PHOTOSHOP_INTERNAL_H

#include "lf_base.h"
#include "scan_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C"
{
#endif

bool lf_psd_valid_header(uint32_t columns, uint32_t rows, uint16_t channels, uint16_t depth, uint16_t mode);

/* The longest header a resource has: the '8BIM' signature, its id, a Pascal name of 255 bytes with its length byte, and
   the length of its data. */
enum
{
	LF_MAX_PHOTOSHOP_RESOURCE_HEADER = 4u + 2u + 256u + 4u
};

/* A resource, its offsets counted from the signature. */
typedef struct lf_photoshop_resource_header
{
	uint16_t id;
	/* The Pascal name: its length byte and the name, padded to an even size. */
	size_t name_size;
	size_t data_offset;
	/* The data's length, not counting the pad byte that follows odd data. */
	uint32_t length;
	/* Where the next resource starts: past the data's pad byte, or at the end of the block when the last resource lacks
	   it. */
	size_t size;
} lf_photoshop_resource_header;

/* Its size with the pad byte, as it is written. Counted in 64 bits, so a 4 GiB resource cannot wrap on x86. */
static inline uint64_t lf_photoshop_padded_size(const lf_photoshop_resource_header* r)
{
	return (uint64_t)r->data_offset + r->length + (r->length & 1u);
}

static inline bool lf_photoshop_lacks_pad(const lf_photoshop_resource_header* r)
{
	return lf_photoshop_padded_size(r) > r->size;
}

/* The resource at the start of a block with available bytes from there, of which head holds the first: all of them, or
   at least LF_MAX_PHOTOSHOP_RESOURCE_HEADER. False when the block does not start with '8BIM', or the header or the data
   runs past its end. */
static inline bool lf_read_photoshop_resource(dd_view_u8 head, uint64_t available, lf_photoshop_resource_header* out)
{
	size_t name_length;
	size_t padded_name;
	uint64_t data_end;

	if (head.len < 12u || memcmp(head.p, "8BIM", 4) != 0)
	{
		return false;
	}

	out->id = lf_load_be16(head.p + 4);
	name_length = head.p[6];
	padded_name = (name_length & 1u) ? 0u : 1u;
	out->name_size = 1u + name_length + padded_name;
	out->data_offset = 4u + 2u + out->name_size + 4u;
	if (out->data_offset > head.len)
	{
		return false;
	}

	out->length = lf_load_be32(head.p + out->data_offset - 4u);
	data_end = (uint64_t)out->data_offset + out->length;
	if (data_end > available)
	{
		return false;
	}

	{
		uint64_t padded = lf_photoshop_padded_size(out);
		out->size = (size_t)(padded < available ? padded : available);
	}
	return true;
}

#ifdef __cplusplus
}
#endif

#endif
