// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the shared values of types.h compute rather than hold: the one name a picture format has, and the
// default limits a scan takes.

#include "libfiles/types.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

lf_scan_limits lf_scan_limits_default(void)
{
	lf_scan_limits limits = {0};
	limits.jpeg_photoshop_resources = 16u * 1024u * 1024u;
	limits.media_inflated_bytes = 32u * 1024u * 1024u;
	return limits;
}

/* The base name of a chroma, with alpha marked as video names it; null for an unknown chroma. */
static const char* lf_chroma_name(uint32_t chroma, bool alpha)
{
	switch ((lf_chroma_format)chroma)
	{
	case LF_CHROMA_FORMAT_UNKNOWN: return NULL;
	case LF_CHROMA_FORMAT_GRAY: return alpha ? "graya" : "gray";
	case LF_CHROMA_FORMAT_YUV420: return alpha ? "yuva420" : "yuv420";
	case LF_CHROMA_FORMAT_YUV422: return alpha ? "yuva422" : "yuv422";
	case LF_CHROMA_FORMAT_YUV444: return alpha ? "yuva444" : "yuv444";
	case LF_CHROMA_FORMAT_YUV411: return "yuv411";
	case LF_CHROMA_FORMAT_YUV410: return "yuv410";
	case LF_CHROMA_FORMAT_YUV440: return "yuv440";
	case LF_CHROMA_FORMAT_RGB: return alpha ? "rgba" : "rgb";
	case LF_CHROMA_FORMAT_CMYK: return "cmyk";
	case LF_CHROMA_FORMAT_YCCK: return "ycck";
	case LF_CHROMA_FORMAT_LAB: return "lab";
	}
	return NULL;
}

size_t lf_picture_format_name(const lf_picture_format* format, dd_slice_u8 out)
{
	char text[LF_PICTURE_NAME_MAX];
	size_t len;
	const char* base;

	if (format->palette != 0)
	{
		memcpy(text, "palette", 7);
		len = 7;
	}
	else
	{
		base = lf_chroma_name(format->chroma, format->alpha != 0);
		if (base == NULL)
		{
			return 0;
		}
		if (format->bit_depth > 8)
		{
			len = (size_t)snprintf(text, sizeof text, "%s %" PRIu32 "bit", base, (uint32_t)format->bit_depth);
		}
		else
		{
			len = strlen(base);
			memcpy(text, base, len);
		}
	}
	if (out.p != NULL && out.len >= len)
	{
		memcpy(out.p, text, len);
	}
	return len;
}

size_t lf_structure_table_u16(const dd_block* block, const lf_structure_detail* detail, dd_slice_u16 out)
{
	dd_view_u8 bytes;
	size_t count, i;

	if (detail == NULL || detail->kind != LF_STRUCTURE_DETAIL_KIND_TABLE)
	{
		return 0;
	}
	bytes = dd_block_bytes(block, detail->values);
	count = bytes.len / 2;
	if (out.p != NULL && out.len >= count)
	{
		for (i = 0; i < count; ++i)
		{
			out.p[i] = (uint16_t)(bytes.p[2 * i] | (bytes.p[2 * i + 1] << 8));
		}
	}
	return count;
}
