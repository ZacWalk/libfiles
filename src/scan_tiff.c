// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The TIFF scanner. A TIFF file is a TIFF stream as an EXIF block is, and is read with the
// same directory reader: IFD0 for the primary image's dimensions, XMP, IPTC and ICC profile, and - by the rules
// read_exif and summarize_exif keep - the camera, exposure, dates, orientation, thumbnail and GPS.

#include "scan_internal.h"
#include "tiff_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The only two TIFF byte-order marks. Each reads the same either way round. */
enum
{
	LF_TIFF_ORDER_INTEL = 0x4949u,
	LF_TIFF_ORDER_MOTOROLA = 0x4D4Du
};

/* An XMP packet's length is an unvalidated 32-bit field; this caps what a scan may be asked to read. */
enum
{
	LF_TIFF_MAX_XMP_BYTES = 8u * 1024u * 1024u,
	/* IPTC is capped as a JPEG's or a PSD's is. */
	LF_TIFF_MAX_IPTC_BYTES = 16u * 1024u * 1024u,
	/* An ICC profile is capped as a JPEG's APP2 chain can carry one. */
	LF_TIFF_MAX_ICC_BYTES = 16u * 1024u * 1024u
};

/* What IFD0 says of its picture's samples. Unstated, a sample has one bit and YCbCr is sampled 2 by 2. */
typedef struct sample_tags
{
	bool has_photometric;
	uint16_t photometric;
	uint16_t bits;
	uint16_t sampling_h;
	uint16_t sampling_v;
	bool alpha;
} sample_tags;

/* The state IFD0's entries are read into. */
typedef struct tiff_scan
{
	lf_scan_draft* out;
	lf_file* file;
	dd_arena* arena;
	sample_tags samples;
} tiff_scan;

/* YCbCrSubSampling as FFmpeg's TIFF decoder names it: 4:1:0 is a quarter of the chroma each way, and a
   quarter one way by a half the other has no name. */
static uint32_t ycbcr_chroma(uint16_t h, uint16_t v)
{
	switch ((h << 4) | v)
	{
	case 0x11: return LF_CHROMA_FORMAT_YUV444;
	case 0x21: return LF_CHROMA_FORMAT_YUV422;
	case 0x22: return LF_CHROMA_FORMAT_YUV420;
	case 0x12: return LF_CHROMA_FORMAT_YUV440;
	case 0x41: return LF_CHROMA_FORMAT_YUV411;
	case 0x44: return LF_CHROMA_FORMAT_YUV410;
	default: return LF_CHROMA_FORMAT_UNKNOWN;
	}
}

/* The picture a photometric interpretation names. Masks, a sensor's filter array and LogLuv name none. */
static lf_picture_format tiff_picture(const sample_tags* t)
{
	lf_picture_format p;
	memset(&p, 0, sizeof p);
	if (!t->has_photometric)
	{
		return p;
	}

	switch (t->photometric)
	{
	case 0: /* white is zero */
	case 1: p.chroma = LF_CHROMA_FORMAT_GRAY; break;
	case 2: p.chroma = LF_CHROMA_FORMAT_RGB; break;
	case 3:
		p.chroma = LF_CHROMA_FORMAT_RGB;
		p.palette = 1;
		break;
	case 5: p.chroma = LF_CHROMA_FORMAT_CMYK; break;
	case 6: p.chroma = ycbcr_chroma(t->sampling_h, t->sampling_v); break;
	case 8: /* CIE, ICC and ITU L*a*b* */
	case 9:
	case 10: p.chroma = LF_CHROMA_FORMAT_LAB; break;
	default: return p;
	}

	if (t->bits <= 255)
	{
		p.bit_depth = t->bits;
	}
	p.alpha = t->alpha ? 1u : 0u;
	return p;
}

/* The dimensions are SHORT or LONG. Reading a big-endian LONG as a SHORT picks up the high
   half, which is 0 for any realistic size. */
static uint32_t tiff_dimension(const lf_tiff_dir_entry* e)
{
	switch (e->type)
	{
	case LF_TIFF_TYPE_SHORT: return lf_tiff_entry_field_u16(e);
	case LF_TIFF_TYPE_LONG: return lf_tiff_entry_field_u32(e);
	default: return 0u;
	}
}

static void visit_ifd0_entry(void* ctx, const lf_tiff_dir_entry* e)
{
	tiff_scan* s = (tiff_scan*)ctx;
	lf_scan_draft* out = s->out;

	switch (e->tag)
	{
	case LF_TIFF_TAG_IMAGE_WIDTH: out->width = tiff_dimension(e); break;
	case LF_TIFF_TAG_IMAGE_LENGTH: out->height = tiff_dimension(e); break;
	case LF_TIFF_TAG_BITS_PER_SAMPLE: s->samples.bits = lf_tiff_entry_first_u16(e); break;
	case LF_TIFF_TAG_PHOTOMETRIC:
		s->samples.has_photometric = true;
		s->samples.photometric = lf_tiff_entry_first_u16(e);
		break;
	case LF_TIFF_TAG_EXTRA_SAMPLES:
	{
		/* 1 and 2 are alpha, associated with the colour or not; 0 is a sample of no stated use. */
		const uint16_t use = lf_tiff_entry_first_u16(e);
		s->samples.alpha = use == 1 || use == 2;
	}
	break;
	case LF_TIFF_TAG_YCBCR_SUBSAMPLING:
		if (e->type == LF_TIFF_TYPE_SHORT && e->count >= 2)
		{
			s->samples.sampling_h = (uint16_t)lf_tiff_entry_s16_at(e, 0);
			s->samples.sampling_v = (uint16_t)lf_tiff_entry_s16_at(e, 1);
		}
		break;
	case LF_TIFF_TAG_XMP:
		/* The packet's bytes, however its type is stated. Four or fewer are stored in the entry
		   itself; only more put an offset there. */
		if (e->count <= LF_TIFF_MAX_XMP_BYTES)
		{
			const uint64_t at = e->count <= 4u ? e->offset + 8u : lf_tiff_entry_field_u32(e);
			if (lf_file_contains(s->file, at, e->count))
			{
				out->xmp = lf_file_copy(s->file, at, e->count, s->arena);
				lf_scan_locate_stored(out, LF_PART_XMP, at, e->count);
			}
		}
		break;
	case LF_TIFF_TAG_IPTC:
	{
		/* The block the writer keeps here, as Photoshop does: bytes, or the LONGs Photoshop counts it in. */
		const uint32_t size = lf_tiff_entry_size(e);
		if (size != 0 && size <= LF_TIFF_MAX_IPTC_BYTES)
		{
			const uint64_t at = size <= 4u ? e->offset + 8u : lf_tiff_entry_field_u32(e);
			if (lf_file_contains(s->file, at, size))
			{
				out->iptc = lf_file_copy(s->file, at, size, s->arena);
				lf_scan_locate_stored(out, LF_PART_IPTC, at, size);
			}
		}
	}
	break;
	case LF_TIFF_TAG_ICC_PROFILE:
	{
		/* The colours' profile, UNDEFINED bytes, so a viewer can show them as sRGB's and an edit keep it. */
		const uint32_t size = lf_tiff_entry_size(e);
		if (size > 4u && size <= LF_TIFF_MAX_ICC_BYTES)
		{
			const uint64_t at = lf_tiff_entry_field_u32(e);
			if (lf_file_contains(s->file, at, size))
			{
				out->icc = lf_file_copy(s->file, at, size, s->arena);
				lf_scan_locate_stored(out, LF_PART_ICC, at, size);
			}
		}
	}
	break;
	default: break;
	}
}

dd_status lf_scan_tiff(lf_scan_context* context)
{
	lf_file* f = context->file;
	lf_scan_draft* out = context->out;
	lf_tiff_bytes data;
	tiff_scan s;
	lf_exif_summary summary;
	uint32_t ifd0;
	uint16_t order;
	dd_view_u8 head;

	head = lf_file_view(f, 0, 8);
	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	order = lf_load_le16(head.p);

	if (f->size < 12u || (order != LF_TIFF_ORDER_INTEL && order != LF_TIFF_ORDER_MOTOROLA))
	{
		return DD_OK;
	}

	data.file = f;
	data.little_endian = order == LF_TIFF_ORDER_INTEL;
	memset(&s, 0, sizeof s);
	s.out = out;
	s.file = f;
	s.arena = context->scratch;
	s.samples.bits = 1;
	s.samples.sampling_h = 2;
	s.samples.sampling_v = 2;

	/* Only classic TIFF; a BigTIFF reads as unscanned. */
	if (lf_tiff_first_directory(&data, &ifd0))
	{
		lf_tiff_for_each_entry(&data, ifd0, LF_TIFF_KIND_EXIF, visit_ifd0_entry, &s);

		summary = lf_tiff_summarize(&data);
		out->has_orientation = summary.has_orientation;
		out->orientation = summary.orientation;
		out->tiff_thumbnail = summary.thumbnail;
		out->has_tiff_metadata = lf_tiff_read_metadata(&data, 64u * 1024u, context->scratch, &out->tiff_metadata);
		if (out->has_tiff_metadata && out->tiff_metadata.has_latitude && out->tiff_metadata.has_longitude)
		{
			out->gps.latitude = out->tiff_metadata.latitude;
			out->gps.longitude = out->tiff_metadata.longitude;
			out->has_gps = true;
		}
	}
	if (!lf_file_ok(f))
	{
		return f->failed;
	}

	/* A recognised byte order with an unusable magic, truncated or corrupt, must not read as a
	   successful 0x0 image. The dimensions are unvalidated 32-bit fields, so a nonsense one is
	   refused here rather than reaching a decoder's budget as a negative size. */
	out->success = out->width != 0 && out->height != 0 && out->width <= LF_MAX_IMAGE_DIMENSION &&
	               out->height <= LF_MAX_IMAGE_DIMENSION;

	if (out->success)
	{
		out->picture = tiff_picture(&s.samples);
	}
	else
	{
		out->width = 0;
		out->height = 0;
	}

	return DD_OK;
}
