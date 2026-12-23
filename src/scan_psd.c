// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The PSD scanner, and the Photoshop image resources that PSD stores in its header and
// JPEG in APP13. The resources carry IPTC, XMP, EXIF and the colour profile.

#include "scan_internal.h"
#include "photoshop_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum
{
	LF_PSD_MAX_METADATA_BYTES = 16u * 1024u * 1024u
};

enum
{
	LF_PSD_MAX_DIMENSION = 30000u,
	LF_PSD_MAX_PIXELS = (UINT64_C(256) * 1024 * 1024)
};

enum
{
	LF_PSD_MODE_BITMAP = 0u,
	LF_PSD_MODE_GRAYSCALE = 1u,
	LF_PSD_MODE_INDEXED = 2u,
	LF_PSD_MODE_RGB = 3u,
	LF_PSD_MODE_CMYK = 4u,
	LF_PSD_MODE_MULTICHANNEL = 7u,
	LF_PSD_MODE_DUOTONE = 8u,
	LF_PSD_MODE_LAB = 9u
};

/* The blocks Photoshop resources fill - IPTC, XMP, EXIF and the colour profile - each from the first
   resource of its kind that holds anything, which is the one an edit changes, within the 16 MiB
   they share. */
typedef struct psd_metadata_budget
{
	bool taken[4];
	size_t accepted;
} psd_metadata_budget;

bool lf_psd_valid_header(uint32_t columns, uint32_t rows, uint16_t channels, uint16_t depth, uint16_t mode)
{
	const bool wide = depth == 16 && ((mode == LF_PSD_MODE_GRAYSCALE && channels >= 1) ||
	                                  ((mode == LF_PSD_MODE_RGB || mode == LF_PSD_MODE_LAB) && channels >= 3) ||
	                                  (mode == LF_PSD_MODE_CMYK && channels >= 4));
	const bool depth_ok = wide || depth == 8 || (depth == 1 && mode == LF_PSD_MODE_BITMAP && channels == 1);

	return columns != 0 && rows != 0 && columns <= LF_PSD_MAX_DIMENSION && rows <= LF_PSD_MAX_DIMENSION &&
	       (uint64_t)columns * rows <= LF_PSD_MAX_PIXELS && channels != 0 && channels <= 56 && depth_ok;
}

static bool holds_metadata(uint16_t id)
{
	return id == 0x0404 || id == 0x0424 || id == 0x0422 || id == 0x040f;
}

/* The block a resource is read into: nothing when it is empty, an earlier one of its kind was
   taken, or it would pass the cap. */
static dd_view_u8* psd_take(psd_metadata_budget* budget, lf_scan_draft* out, uint16_t id, uint64_t length)
{
	const size_t kind = id == 0x0404 ? 0 : id == 0x0424 ? 1 : id == 0x0422 ? 2 : 3;
	if (length == 0 || budget->taken[kind])
	{
		return NULL;
	}
	budget->taken[kind] = true;

	if (length > LF_PSD_MAX_METADATA_BYTES || budget->accepted > LF_PSD_MAX_METADATA_BYTES - length)
	{
		return NULL;
	}
	budget->accepted += (size_t)length;
	return kind == 0 ? &out->iptc : kind == 1 ? &out->xmp : kind == 2 ? &out->exif : &out->icc;
}

static lf_picture_format picture_of(uint32_t chroma, uint32_t bit_depth, uint32_t alpha, uint32_t palette)
{
	lf_picture_format p;
	memset(&p, 0, sizeof p);
	p.chroma = chroma;
	p.bit_depth = bit_depth;
	p.alpha = alpha;
	p.palette = palette;
	return p;
}

/* The colour map runs past the end: the scan stops there, with the reader's own words for it. */
static dd_status psd_truncated(lf_scan_draft* out)
{
	out->error_text = (dd_string)DD_STR("read past the end of the file");
	return DD_TRUNCATED;
}

dd_status lf_scan_psd(lf_scan_context* context)
{
	lf_file* f = context->file;
	lf_scan_draft* out = context->out;
	psd_metadata_budget budget;
	uint64_t pos;
	uint64_t after;
	uint32_t signature;
	uint16_t version;
	uint16_t channels;
	uint32_t rows;
	uint32_t columns;
	uint16_t depth;
	uint16_t mode;
	uint32_t colormap_len;
	uint32_t resources_len;
	uint8_t bits;

	memset(&budget, 0, sizeof budget);

	signature = lf_file_be32(f, 0);
	version = lf_file_be16(f, 4);
	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	if (signature != 0x38425053u || version != 1)
	{
		return DD_OK;
	}

	/* Reserved bytes follow the version, six of them. */
	channels = lf_file_be16(f, 12);
	rows = lf_file_be32(f, 14);
	columns = lf_file_be32(f, 18);
	depth = lf_file_be16(f, 22);
	mode = lf_file_be16(f, 24);
	if (!lf_file_ok(f))
	{
		return f->failed;
	}

	if (!lf_psd_valid_header(columns, rows, channels, depth, mode))
	{
		return DD_OK;
	}

	bits = (uint8_t)depth;

	switch (mode)
	{
	case LF_PSD_MODE_BITMAP:
		out->pixel_format = (dd_string)DD_STR("mono");
		out->picture = picture_of(LF_CHROMA_FORMAT_GRAY, 1, 0, 0);
		break;
	case LF_PSD_MODE_RGB:
		out->pixel_format = dd_string_cstr(depth == 16 ? (channels >= 4 ? "rgba64" : "rgb48")
		                                               : (channels >= 4 ? "argb32" : "rgb32"));
		out->picture = picture_of(LF_CHROMA_FORMAT_RGB, bits, channels >= 4, 0);
		break;
	case LF_PSD_MODE_LAB:
		out->pixel_format = (dd_string)DD_STR("lab");
		out->picture = picture_of(LF_CHROMA_FORMAT_LAB, bits, 0, 0);
		break;
	case LF_PSD_MODE_CMYK:
		out->pixel_format = (dd_string)DD_STR("cmyk");
		out->picture = picture_of(LF_CHROMA_FORMAT_CMYK, bits, 0, 0);
		break;
	case LF_PSD_MODE_GRAYSCALE:
		out->pixel_format = dd_string_cstr(depth == 16 ? "gray16" : "gray8");
		out->picture = picture_of(LF_CHROMA_FORMAT_GRAY, bits, 0, 0);
		break;
	case LF_PSD_MODE_INDEXED:
		out->pixel_format = (dd_string)DD_STR("pal8");
		out->picture = picture_of(LF_CHROMA_FORMAT_RGB, 8, 0, 1);
		break;
	case LF_PSD_MODE_MULTICHANNEL:
		out->pixel_format = (dd_string)DD_STR("multichannel");
		out->picture.bit_depth = bits;
		break;
	case LF_PSD_MODE_DUOTONE:
		out->pixel_format = (dd_string)DD_STR("duotone");
		/* One channel of gray, printed in inks the colour data names. */
		out->picture = picture_of(LF_CHROMA_FORMAT_GRAY, bits, 0, 0);
		break;
	default: break;
	}

	out->width = columns;
	out->height = rows;

	/* The colour map, present only for indexed and duotone images. */
	pos = 30;
	colormap_len = lf_file_be32(f, 26);
	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	if (colormap_len != 0)
	{
		if (colormap_len > f->size - pos)
		{
			return psd_truncated(out);
		}
		pos += colormap_len;
	}

	resources_len = lf_file_be32(f, pos);
	pos += 4;
	if (!lf_file_ok(f))
	{
		return f->failed;
	}

	/* A truncated file keeps the dimensions already read: the resources that run past the end
	   are not walked. */
	if (resources_len > f->size - pos)
	{
		out->success = true;
		return DD_OK;
	}

	after = pos + resources_len;

	if (resources_len > 0)
	{
		while (pos < after)
		{
			const uint64_t start = pos;
			const uint64_t available = after - start;
			lf_photoshop_resource_header resource;
			const size_t head_len = (size_t)(available < LF_MAX_PHOTOSHOP_RESOURCE_HEADER
			                                     ? available
			                                     : LF_MAX_PHOTOSHOP_RESOURCE_HEADER);
			const dd_view_u8 head = lf_file_view(f, start, head_len);

			if (!lf_file_ok(f))
			{
				return f->failed;
			}
			if (!lf_read_photoshop_resource(head, available, &resource))
			{
				break;
			}

			if (holds_metadata(resource.id))
			{
				dd_view_u8* block = psd_take(&budget, out, resource.id, resource.length);
				if (block != NULL)
				{
					const lf_part part = resource.id == 0x0404   ? LF_PART_IPTC
					                     : resource.id == 0x0424 ? LF_PART_XMP
					                     : resource.id == 0x0422 ? LF_PART_EXIF
					                                             : LF_PART_ICC;
					*block = lf_file_copy(f, start + resource.data_offset, resource.length, context->scratch);
					if (!lf_file_ok(f))
					{
						return f->failed;
					}
					lf_scan_locate_stored(out, part, start + resource.data_offset, resource.length);
				}
			}

			pos = start + resource.size;
		}
	}

	out->success = true;
	return DD_OK;
}
