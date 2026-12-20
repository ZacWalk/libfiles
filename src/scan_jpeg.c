// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The JPEG scanner. One pass over the marker segments up to the first scan: the frame
// header for dimensions and sampling, APP0/APP14 for the colour convention, the APP1, APP2 and
// APP13 metadata, and the multi-picture index, by which every scan says whether the photo carries a gain
// map. An inspect scan also reports the tables, comments and that index - naming a gain map among its
// images, from that image's own first segments - and what follows the end-of-image marker.

#include "scan_internal.h"
#include "gain_map_internal.h"
#include "hdr_internal.h"
#include "legacy.h"
#include "libfiles/encode.h"
#include "libfiles/hdr.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	LF_JPEG_SOF0 = 0xC0,
	LF_JPEG_SOF1 = 0xC1,
	LF_JPEG_SOF2 = 0xC2,
	LF_JPEG_SOF3 = 0xC3,
	LF_JPEG_DHT = 0xC4,
	LF_JPEG_SOF5 = 0xC5,
	LF_JPEG_SOF6 = 0xC6,
	LF_JPEG_SOF7 = 0xC7,
	LF_JPEG_SOF9 = 0xC9,
	LF_JPEG_SOF10 = 0xCA,
	LF_JPEG_SOF11 = 0xCB,
	LF_JPEG_SOF13 = 0xCD,
	LF_JPEG_SOF14 = 0xCE,
	LF_JPEG_SOF15 = 0xCF,
	LF_JPEG_SOI = 0xD8,
	LF_JPEG_EOI = 0xD9,
	LF_JPEG_SOS = 0xDA,
	LF_JPEG_DQT = 0xDB,
	LF_JPEG_DRI = 0xDD,
	LF_JPEG_COM = 0xFE,
	LF_JPEG_APP0 = 0xE0,
	LF_JPEG_APP1 = 0xE1,
	LF_JPEG_APP2 = 0xE2,
	LF_JPEG_APP13 = 0xED,
	LF_JPEG_APP14 = 0xEE,
	LF_JPEG_APP15 = 0xEF
};

/* The signatures the segments open with. The last byte of each is the NUL the signature ends in, where it has one. */
static const uint8_t jpeg_exif_signature[6] = {'E', 'x', 'i', 'f', 0, 0};
static const char jpeg_xmp_signature[] = "http://ns.adobe.com/xap/1.0/";
static const char jpeg_icc_signature[] = "ICC_PROFILE";
static const char jpeg_photoshop_signature[] = "Photoshop 3.0";
static const uint8_t jpeg_jfif_signature[5] = {'J', 'F', 'I', 'F', 0};
static const uint8_t jpeg_jfxx_signature[5] = {'J', 'F', 'X', 'X', 0};
static const uint8_t jpeg_mpf_signature[4] = {'M', 'P', 'F', 0};

/* The ICC segment's header: its signature, then the segment's sequence number and the count of segments. */
enum
{
	LF_JPEG_ICC_HEADER_LEN = 14u
};

/* Zig-zag scan order: DQT stores coefficients in this sequence, the reference tables below are in natural raster
   order. */
static const uint8_t zigzag_to_natural[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
                                              12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
                                              35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
                                              58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

/* The example tables from the JPEG specification, Annex K. Quality estimation scales these. */
static const uint16_t annex_k_luminance_quant[64] = {16,  11,  10,  16,  24, 40, 51,  61,  12,  12,  14,  19,  26,
                                                     58,  60,  55,  14,  13, 16, 24,  40,  57,  69,  56,  14,  17,
                                                     22,  29,  51,  87,  80, 62, 18,  22,  37,  56,  68,  109, 103,
                                                     77,  24,  35,  55,  64, 81, 104, 113, 92,  49,  64,  78,  87,
                                                     103, 121, 120, 101, 72, 92, 95,  98,  112, 100, 103, 99};

static const uint16_t annex_k_chrominance_quant[64] = {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99,
                                                       24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
                                                       99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
                                                       99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};

/* The code-length counts of the Annex K example Huffman tables. Camera firmware normally writes these unchanged;
   software encoders usually fit tables to the image instead. */
static const uint8_t annex_k_dc_luminance_bits[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
static const uint8_t annex_k_dc_chrominance_bits[16] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
static const uint8_t annex_k_ac_luminance_bits[16] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
static const uint8_t annex_k_ac_chrominance_bits[16] = {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};

/* A JPEG's multi-picture image, where it lies, its MP type code, and the row the listing gives it, so a gain map among
   them can be named once the walk is over. */
typedef struct jpeg_mpf_image
{
	size_t row;
	uint32_t index;
	uint64_t offset;
	uint32_t size;
	uint32_t type;
} jpeg_mpf_image;

typedef struct jpeg_mpf_list
{
	jpeg_mpf_image* items;
	size_t count;
	size_t cap;
} jpeg_mpf_list;

/* A growing run of bytes in the arena. */
typedef struct jpeg_bytes
{
	uint8_t* p;
	size_t len;
	size_t cap;
} jpeg_bytes;

/* The gain map a JPEG's own segments say an image is: its kind, and the reach its metadata gives, which may be none. */
typedef struct jpeg_gain_map_text
{
	const char* kind;
	size_t reach_len;
	char reach[LF_HDR_TEXT_MAX];
} jpeg_gain_map_text;

/* The most a gain map's head is read for. */
enum
{
	LF_JPEG_GAIN_MAP_HEAD = 64u * 1024u
};

/* The length of a snprintf result as the buffer holds it: a result cut short by the buffer's size is the buffer's
   text. */
static size_t fitted(int n, size_t capacity)
{
	if (n < 0)
	{
		return 0;
	}
	return (size_t)n < capacity ? (size_t)n : capacity - 1;
}

/* A copy of bytes in the arena, which the result keeps. Empty when there are none or the arena refuses. */
static dd_view_u8 keep_bytes(dd_arena* arena, dd_view_u8 bytes)
{
	dd_slice_u8 s;

	if (bytes.len == 0)
	{
		return lf_view_u8_make(NULL, 0);
	}
	s = dd_arena_bytes(arena, bytes.len);
	if (s.p == NULL)
	{
		return lf_view_u8_make(NULL, 0);
	}
	memcpy(s.p, bytes.p, bytes.len);
	return lf_view_u8_make(s.p, bytes.len);
}

/* Appends bytes to a growing run, which doubles as it grows. False when the arena refuses. */
static bool jpeg_bytes_append(dd_arena* arena, jpeg_bytes* list, dd_view_u8 bytes)
{
	const size_t need = list->len + bytes.len;

	if (need > list->cap)
	{
		const size_t cap = list->cap * 2 > need ? list->cap * 2 : need;
		uint8_t* grown = (uint8_t*)dd_arena_grow(arena, list->p, list->cap, cap, 1);

		if (grown == NULL)
		{
			return false;
		}
		list->p = grown;
		list->cap = cap;
	}
	if (bytes.len != 0)
	{
		memcpy(list->p + list->len, bytes.p, bytes.len);
	}
	list->len = need;
	return true;
}

static bool begins_with(dd_view_u8 bytes, const void* prefix, size_t len)
{
	return bytes.len >= len && memcmp(bytes.p, prefix, len) == 0;
}

/* Whether the bytes contain the text. */
static bool contains(dd_view_u8 bytes, const char* text)
{
	const size_t n = strlen(text);
	size_t i;

	for (i = 0; i + n <= bytes.len; ++i)
	{
		if (memcmp(bytes.p + i, text, n) == 0)
		{
			return true;
		}
	}
	return false;
}

static const char* marker_name(uint8_t marker)
{
	switch (marker)
	{
	case LF_JPEG_SOI: return "SOI (start of image)";
	case LF_JPEG_EOI: return "EOI (end of image)";
	case LF_JPEG_SOS: return "SOS (start of scan)";
	case LF_JPEG_SOF0: return "SOF0 (baseline DCT)";
	case LF_JPEG_SOF1: return "SOF1 (extended sequential DCT)";
	case LF_JPEG_SOF2: return "SOF2 (progressive DCT)";
	case LF_JPEG_SOF3: return "SOF3 (lossless)";
	case LF_JPEG_SOF5: return "SOF5 (differential sequential DCT)";
	case LF_JPEG_SOF6: return "SOF6 (differential progressive DCT)";
	case LF_JPEG_SOF7: return "SOF7 (differential lossless)";
	case LF_JPEG_SOF9: return "SOF9 (arithmetic sequential DCT)";
	case LF_JPEG_SOF10: return "SOF10 (arithmetic progressive DCT)";
	case LF_JPEG_SOF11: return "SOF11 (arithmetic lossless)";
	case LF_JPEG_SOF13: return "SOF13 (differential arithmetic sequential)";
	case LF_JPEG_SOF14: return "SOF14 (differential arithmetic progressive)";
	case LF_JPEG_SOF15: return "SOF15 (differential arithmetic lossless)";
	case 0xC4: return "DHT (Huffman tables)";
	case 0xCC: return "DAC (arithmetic conditioning)";
	case 0xDB: return "DQT (quantisation tables)";
	case 0xDC: return "DNL (define number of lines)";
	case 0xDD: return "DRI (restart interval)";
	case 0xDE: return "DHP (hierarchical progression)";
	case 0xDF: return "EXP (expand reference)";
	case 0xFE: return "COM (comment)";
	default: break;
	}

	if (marker >= LF_JPEG_APP0 && marker <= LF_JPEG_APP15)
	{
		return "APP";
	}
	return "unknown";
}

/* Copies the leading NUL-terminated identifier of an APPn segment into out, which is what tells an Exif APP1 from an
   XMP APP1 or an Adobe APP14. Printable characters only; the rest read as dots. */
static void app_identifier(dd_view_u8 data, char out[33])
{
	size_t i;
	size_t n = 0;

	for (i = 0; i < data.len && i < 32u; ++i)
	{
		if (data.p[i] == 0)
		{
			break;
		}
		out[n++] = (data.p[i] >= 0x20 && data.p[i] < 0x7f) ? (char)data.p[i] : '.';
	}
	out[n] = '\0';
}

/* Half away from zero, and zero for anything not a normal number. */
static int32_t round_quality(double d)
{
	if (!isnormal(d))
	{
		return 0;
	}
	return (int32_t)round(d);
}

/* Recovers the IJG quality setting that would produce this table, by averaging the scale each coefficient implies.
   Encoders that do not use the IJG scale still get a comparable number. */
static int32_t estimate_quality(const uint16_t* table, bool chrominance)
{
	const uint16_t* const reference = chrominance ? annex_k_chrominance_quant : annex_k_luminance_quant;
	double total = 0.0;
	uint32_t count = 0;
	size_t i;
	double scale;
	double quality;
	int32_t clamped;

	for (i = 0; i < 64; ++i)
	{
		if (reference[i] == 0)
		{
			continue;
		}
		total += (double)table[i] * 100.0 / reference[i];
		++count;
	}

	if (count == 0)
	{
		return 0;
	}

	scale = total / count;
	quality = scale <= 100.0 ? (200.0 - scale) / 2.0 : 5000.0 / scale;

	clamped = round_quality(quality);
	if (clamped < 1)
	{
		return 1;
	}
	if (clamped > 100)
	{
		return 100;
	}
	return clamped;
}

/* The sampling of a YCbCr frame, from its luma's factors. */
static uint32_t ycbcr_chroma(uint32_t luma_h, uint32_t luma_v)
{
	if (luma_h == 1 && luma_v == 1)
	{
		return LF_CHROMA_FORMAT_YUV444;
	}
	if (luma_h == 2 && luma_v == 1)
	{
		return LF_CHROMA_FORMAT_YUV422;
	}
	if (luma_h == 2 && luma_v == 2)
	{
		return LF_CHROMA_FORMAT_YUV420;
	}
	if (luma_h == 1 && luma_v == 2)
	{
		return LF_CHROMA_FORMAT_YUV440;
	}
	return LF_CHROMA_FORMAT_UNKNOWN;
}

/* The name of a chroma's picture: what libfiles calls the format, in the arena. */
static dd_string picture_name(dd_arena* arena, uint32_t chroma)
{
	lf_picture_format format;
	char name[LF_PICTURE_NAME_MAX];
	size_t n;

	memset(&format, 0, sizeof format);
	format.chroma = chroma;
	n = lf_picture_format_name(&format, lf_slice_u8_make((uint8_t*)name, sizeof name));
	return dd_arena_string(arena, lf_string_make((const uint8_t*)name, n < sizeof name ? n : sizeof name));
}

static bool is_mpf_thumbnail(const jpeg_mpf_image* image)
{
	return (image->type >> 16) == 0x01;
}

/* Reads an MPF index's integers in the byte order its TIFF header names. The bounds are checked by the caller. */
static uint32_t mpf_u16(const uint8_t* tiff, bool intel, uint64_t at)
{
	return intel ? lf_load_le16(tiff + at) : lf_load_be16(tiff + at);
}

static uint32_t mpf_u32(const uint8_t* tiff, bool intel, uint64_t at)
{
	return intel ? lf_load_le32(tiff + at) : lf_load_be32(tiff + at);
}

/* Whether [at, at + need) lies inside a segment of tiff_len bytes. Both come from the file, so the sum is formed in 64
   bits. */
static bool mpf_fits(uint64_t tiff_len, uint64_t at, uint64_t need)
{
	return at <= tiff_len && need <= tiff_len - at;
}

/* A Multi-Picture APP2 segment indexes further whole JPEGs stored in the same file: the second frame of a burst, a
   depth or gain map, or the full-size image behind a thumbnail. The index is a TIFF directory whose MPEntry tag holds
   one 16-byte record per image. Offsets are relative to this segment's TIFF header, except the first image, which is
   the file itself and stores zero. Rows are added only where the caller lists the structure. */
static dd_status parse_mpf_index(dd_arena* arena, lf_rows_draft* rows, dd_view_u8 block, uint64_t tiff_offset,
                                 jpeg_mpf_list* images)
{
	const uint32_t mpf_signature_len = 4u; /* "MPF\0" */
	const uint8_t* tiff;
	uint64_t tiff_len;
	bool intel;
	bool motorola;
	uint64_t ifd_offset;
	uint32_t entry_count;
	uint64_t entries_offset = 0;
	uint64_t image_count = 0;
	uint64_t available;
	char formatted[256];
	uint64_t reported;
	uint64_t i;

	if (block.len < mpf_signature_len + 8u)
	{
		return DD_OK;
	}

	tiff = block.p + mpf_signature_len;
	tiff_len = block.len - mpf_signature_len;

	intel = tiff[0] == 'I' && tiff[1] == 'I';
	motorola = tiff[0] == 'M' && tiff[1] == 'M';

	if (!intel && !motorola)
	{
		return DD_OK;
	}

	if (mpf_u16(tiff, intel, 2) != 0x002a)
	{
		return DD_OK;
	}

	ifd_offset = mpf_u32(tiff, intel, 4);

	if (!mpf_fits(tiff_len, ifd_offset, 2u))
	{
		return DD_OK;
	}

	entry_count = mpf_u16(tiff, intel, ifd_offset);

	for (i = 0; i < entry_count; ++i)
	{
		const uint64_t entry = ifd_offset + 2u + i * 12u;
		uint32_t tag;
		uint32_t count;
		uint32_t value;

		if (!mpf_fits(tiff_len, entry, 12u))
		{
			return DD_OK;
		}

		tag = mpf_u16(tiff, intel, entry);
		count = mpf_u32(tiff, intel, entry + 4);
		value = mpf_u32(tiff, intel, entry + 8);

		if (tag == 0xb001)
		{
			image_count = value;
		}
		/* MPEntry is 16 bytes per image, so it never fits the inline value field. */
		else if (tag == 0xb002)
		{
			entries_offset = count > 4u ? value : 0u;
		}
	}

	if (image_count == 0 || entries_offset == 0)
	{
		return DD_OK;
	}

	/* A malformed count must not be trusted into a read; the segment's own length bounds it. */
	available = entries_offset <= tiff_len ? (tiff_len - entries_offset) / 16u : 0u;
	reported = image_count;

	image_count = image_count < available ? image_count : available;

	for (i = 0; i < image_count; ++i)
	{
		const uint64_t at = entries_offset + i * 16u;
		const uint32_t attributes = mpf_u32(tiff, intel, at);
		const uint32_t size = mpf_u32(tiff, intel, at + 4);
		const uint32_t offset = mpf_u32(tiff, intel, at + 8);

		/* The low 24 bits of the attributes are the MP type code; the top byte holds the image's flags and its data
		   format. */
		const uint32_t type = attributes & 0x00FFFFFFu;
		const bool representative = (attributes & 0x20000000u) != 0;

		if (rows != NULL)
		{
			const char* role;
			lf_row_draft* row;
			dd_string label;

			switch (type)
			{
			case 0x010001: role = "large thumbnail, VGA"; break;
			case 0x010002: role = "large thumbnail, full HD"; break;
			case 0x020001: role = "multi-frame panorama"; break;
			case 0x020002: role = "multi-frame disparity"; break;
			case 0x020003: role = "multi-angle"; break;
			case 0x030000: role = "baseline primary image"; break;
			default: role = "undefined type"; break;
			}

			/* Only the first individual image stores zero, so a later entry claiming it is naming an offset it does not
			   have rather than pointing at this file. */
			snprintf(formatted, sizeof formatted, "Image %" PRIu64, i + 1);
			label = dd_arena_string(arena, dd_string_cstr(formatted));
			if (i == 0 && offset == 0)
			{
				snprintf(formatted, sizeof formatted, "%s, %" PRIu32 " bytes, this file", role, size);
			}
			else
			{
				snprintf(formatted, sizeof formatted, "%s, %" PRIu32 " bytes, offset %" PRIu64, role, size,
				         tiff_offset + offset);
			}
			row = lf_rows_add(arena, rows, label, dd_arena_string(arena, dd_string_cstr(formatted)));
			if (row != NULL)
			{
				row->depth = 1;
				if (representative)
				{
					snprintf(formatted, sizeof formatted, "0x%08" PRIx32 ", representative", attributes);
				}
				else
				{
					snprintf(formatted, sizeof formatted, "0x%08" PRIx32, attributes);
				}
				row->shape = dd_arena_string(arena, dd_string_cstr(formatted));
				snprintf(formatted, sizeof formatted, "jpeg.mpf.%" PRIu64, i);
				row->id = dd_arena_string(arena, dd_string_cstr(formatted));
			}
		}

		if (i != 0 && offset != 0)
		{
			jpeg_mpf_image* image = (jpeg_mpf_image*)lf_draft_push(arena, (void**)&images->items, &images->count,
			                                                       &images->cap, sizeof *images->items,
			                                                       _Alignof(jpeg_mpf_image));
			if (image == NULL)
			{
				return DD_LIMIT;
			}
			image->row = rows != NULL ? rows->count - 1 : 0;
			image->index = (uint32_t)(i + 1);
			image->offset = tiff_offset + offset;
			image->size = size;
			image->type = type;
		}
	}

	if (rows != NULL && reported > image_count)
	{
		lf_row_draft* row;
		snprintf(formatted, sizeof formatted, "%" PRIu64 " of %" PRIu64 " declared entries lie outside the segment",
		         reported - image_count, reported);
		row = lf_rows_add(arena, rows, (dd_string)DD_STR("Unread images"),
		                  dd_arena_string(arena, dd_string_cstr(formatted)));
		if (row != NULL)
		{
			row->depth = 1;
			row->id = (dd_string)DD_STR("jpeg.mpf.unread");
		}
	}

	return DD_OK;
}

/* The first XMP packet a JPEG's segments hold before its image data, as far as the bytes read of it reach. Empty when
   there is none. */
static dd_view_u8 leading_xmp(dd_view_u8 jpeg)
{
	size_t at = 2;

	if (jpeg.len < 4 || jpeg.p[0] != 0xFF || jpeg.p[1] != LF_JPEG_SOI)
	{
		return lf_view_u8_make(NULL, 0);
	}

	while (at + 4 <= jpeg.len && jpeg.p[at] == 0xFF)
	{
		const uint8_t marker = jpeg.p[at + 1];
		uint32_t length;
		dd_view_u8 block;

		if (marker == LF_JPEG_SOS || marker == LF_JPEG_EOI)
		{
			break;
		}

		length = lf_load_be16(jpeg.p + at + 2);
		if (length < 2 || at + 2u + length > jpeg.len)
		{
			break;
		}

		block = lf_view_u8_sub(jpeg, at + 4, length - 2u);
		if (marker == LF_JPEG_APP1 && begins_with(block, jpeg_xmp_signature, sizeof jpeg_xmp_signature))
		{
			return lf_view_u8_from(block, sizeof jpeg_xmp_signature);
		}
		at += 2u + length;
	}

	return lf_view_u8_make(NULL, 0);
}

/* Whether a gain map's own first segments say what it is - Apple's auxiliary type in its XMP, Adobe's hdrgm XMP, which
   Ultra HDR writes, or ISO 21496-1's APP2 - and what it says of its reach: the headroom Apple's metadata gives, the
   gain map's XMP or else the photo's maker note, or the ISO 21496-1 or hdrgm metadata's. */
static bool gain_map_text(dd_view_u8 head, dd_view_u8 exif, dd_arena* arena, jpeg_gain_map_text* out)
{
	const dd_view_u8 xmp = leading_xmp(head);

	out->reach_len = 0;

	if (contains(xmp, "urn:com:apple:photo:2020:aux:hdrgainmap"))
	{
		double headroom = 0.0;

		out->kind = "Apple";
		if (lf_apple_gain_map_headroom(xmp, exif, arena, &headroom))
		{
			const size_t n = lf_headroom_text(log2(headroom),
			                                  lf_slice_u8_make((uint8_t*)out->reach, sizeof out->reach));
			out->reach_len = n < sizeof out->reach ? n : sizeof out->reach;
		}
		return true;
	}

	{
		const bool adobe = contains(xmp, "http://ns.adobe.com/hdr-gain-map/1.0/");
		const bool iso = contains(head, "urn:iso:std:iso:ts:21496:-1");
		lf_gain_map_metadata metadata;

		if (!adobe && !iso)
		{
			return false;
		}

		out->kind = adobe ? "Ultra HDR" : "ISO 21496-1";
		metadata = lf_gain_map_metadata_default();
		if (lf_read_jpeg_gain_map_metadata(head, arena, &metadata))
		{
			const size_t n = lf_headroom_text(metadata.alternate_headroom,
			                                  lf_slice_u8_make((uint8_t*)out->reach, sizeof out->reach));
			out->reach_len = n < sizeof out->reach ? n : sizeof out->reach;
		}
		return true;
	}
}

/* Whether an image the MPF index lists is a gain map, by its own first segments: the rule the listing applies too. */
static bool listed_says_gain_map(const jpeg_mpf_image* image, dd_view_u8 head)
{
	return !is_mpf_thumbnail(image) && lf_gain_map_schemes_any(lf_read_gain_map_schemes(head));
}

/* The head of a listed image, borrowed rather than copied: the bytes are used before the next read of the file. */
static dd_view_u8 listed_head(lf_file* f, const jpeg_mpf_image* image, uint64_t file_len)
{
	uint64_t n = image->size;

	if (file_len - image->offset < n)
	{
		n = file_len - image->offset;
	}
	if (n > LF_JPEG_GAIN_MAP_HEAD)
	{
		n = LF_JPEG_GAIN_MAP_HEAD;
	}
	return lf_file_view(f, image->offset, (size_t)n);
}

/* Adds a leaf row's depth, shape and id once it is added. A row the arena refused is null, and the scan's final check
   reports it. */
static void set_leaf(lf_row_draft* row, dd_string shape, dd_string id)
{
	if (row == NULL)
	{
		return;
	}
	row->depth = 1;
	row->shape = shape;
	row->id = id;
}

/* Adds the rows of one list to the end of another, copying each row whole. */
static void append_rows(dd_arena* arena, lf_rows_draft* to, const lf_rows_draft* from)
{
	size_t i;

	for (i = 0; i < from->count; ++i)
	{
		lf_row_draft* row = lf_rows_add(arena, to, from->rows[i].key, from->rows[i].value);
		if (row != NULL)
		{
			*row = from->rows[i];
		}
	}
}

/* Adds one segment of the listing: its name, its offset and size, the identifier an APPn segment leads with, and its
   marker as its shape. */
static void add_segment(dd_arena* arena, lf_rows_draft* rows, uint8_t marker, uint64_t offset, uint64_t bytes,
                        const char* identifier)
{
	char formatted[256];
	dd_string name = dd_string_cstr(marker_name(marker));
	dd_string value;
	dd_string shape;
	lf_row_draft* row;

	if (marker >= LF_JPEG_APP0 && marker <= LF_JPEG_APP15)
	{
		snprintf(formatted, sizeof formatted, "APP%" PRIu32, (uint32_t)(marker - LF_JPEG_APP0));
		name = dd_arena_string(arena, dd_string_cstr(formatted));
	}

	if (identifier[0] != '\0')
	{
		snprintf(formatted, sizeof formatted, "%s, offset %" PRIu64 ", %" PRIu64 " bytes", identifier, offset, bytes);
	}
	else
	{
		snprintf(formatted, sizeof formatted, "offset %" PRIu64 ", %" PRIu64 " bytes", offset, bytes);
	}
	value = dd_arena_string(arena, dd_string_cstr(formatted));

	row = lf_rows_add(arena, rows, name, value);
	snprintf(formatted, sizeof formatted, "0xFF%02" PRIX8, marker);
	shape = dd_arena_string(arena, dd_string_cstr(formatted));
	snprintf(formatted, sizeof formatted, "jpeg.segment.%" PRIu64, offset);
	set_leaf(row, shape, dd_arena_string(arena, dd_string_cstr(formatted)));
}

/* The structure report's state, gathered as the markers go past. */
typedef struct jpeg_listing
{
	lf_rows_draft segments;
	lf_rows_draft quant;
	lf_rows_draft huffman;
	lf_rows_draft comments;
	lf_rows_draft embedded;
} jpeg_listing;

dd_status lf_scan_jpeg(lf_scan_context* context)
{
	lf_file* f = context->file;
	dd_arena* arena = context->scratch;
	lf_scan_draft* out = context->out;
	const uint64_t file_len = f->size;
	const bool want_structure = context->intent == LF_SCAN_INTENT_INSPECT;
	const size_t photoshop_resource_cap = context->limits->jpeg_photoshop_resources;
	const dd_string none = dd_string_make(NULL, 0);
	char formatted[256];
	dd_string label;
	dd_string codes;
	dd_string shape;
	dd_status status;
	jpeg_listing listing;
	jpeg_mpf_list mpf_images = {NULL, 0, 0};
	dd_view_u8 icc_segment[256];
	bool icc_present[256];
	jpeg_bytes photoshop_resources = {NULL, 0, 0};
	bool photoshop_resources_capped = false;
	uint32_t photoshop_segments = 0;    /* the APP13 segments the resources were joined from */
	uint64_t photoshop_body_offset = 0; /* where the first one's resources begin in the file */
	uint32_t icc_pieces = 0;            /* the ICC segments, and where the first in sequence lies */
	uint32_t icc_first_sequence = 256;
	uint64_t icc_first_offset = 0;
	uint64_t icc_first_length = 0;
	bool has_adobe_marker = false;
	bool has_jfif_marker = false;
	uint32_t adobe_transform = 0;
	uint32_t channels = 0;
	uint32_t luma_h = 0;
	uint32_t luma_v = 0;
	bool success = false;
	bool iso_gain_map_box = false;
	uint32_t sof_marker = 0;
	uint32_t sof_precision = 0;
	uint32_t restart_interval = 0;
	uint32_t huffman_tables = 0;
	uint32_t standard_huffman_tables = 0;
	int32_t luminance_quality = 0;
	bool has_exif = false;
	bool has_xmp = false;
	bool has_iptc = false;
	char components_text[4352];
	size_t components_len = 0;
	const char* subsampling_text = NULL;
	char subsampling_luma[40];
	uint64_t block_offset = 2u;
	uint64_t trailing_bytes = 0;
	bool eoi_found = false;
	bool photo_says_gain_map;
	bool listed_gain_map = false;
	size_t i;

	memset(&listing, 0, sizeof listing);
	memset(icc_present, 0, sizeof icc_present);
	memset(icc_segment, 0, sizeof icc_segment);
	components_text[0] = '\0';

	while (file_len >= block_offset + 2u)
	{
		uint8_t block_marker;
		uint32_t block_len;
		size_t block_data_len;
		uint64_t data_offset;
		char segment_identifier[33];

		if (lf_file_u8(f, block_offset) != 0xFF)
		{
			break;
		}

		block_marker = lf_file_u8(f, block_offset + 1);

		/* Any marker may be preceded by any number of 0xFF fill bytes. Reading one as a marker would take the following
		   image data for a segment length and abandon the scan. */
		while (block_marker == 0xFF && file_len >= block_offset + 3u)
		{
			++block_offset;
			block_marker = lf_file_u8(f, block_offset + 1);
		}

		if (block_marker == 0xFF)
		{
			break;
		}

		/* TEM and the restart markers stand alone: they carry no length field to skip. */
		if (block_marker == 0x01 || (block_marker >= 0xD0 && block_marker <= 0xD7))
		{
			block_offset += 2u;
			continue;
		}

		if (block_marker == LF_JPEG_SOS || block_marker == LF_JPEG_EOI)
		{
			/* The end of the metadata and the start of the image data. */
			if (want_structure)
			{
				add_segment(arena, &listing.segments, block_marker, block_offset, 2, "");
			}
			success = true;
			break;
		}

		/* Truncated: no room for the segment length. */
		if (file_len < block_offset + 4u)
		{
			break;
		}

		block_len = lf_file_be16(f, block_offset + 2);

		if (block_len < 2u || block_len > file_len - block_offset - 2u)
		{
			break;
		}

		block_data_len = block_len - 2u;
		data_offset = block_offset + 4u;

		/* APPn segments are told apart by their leading identifier, so it is read for every one of them and not only
		   for the few the scan needs. */
		segment_identifier[0] = '\0';
		if (want_structure && block_marker >= LF_JPEG_APP0 && block_marker <= LF_JPEG_APP15)
		{
			const size_t identifier_len = block_data_len < 32u ? block_data_len : 32u;
			if (identifier_len != 0)
			{
				const dd_view_u8 identifier = lf_file_view(f, data_offset, identifier_len);
				if (!lf_file_ok(f))
				{
					return f->failed;
				}
				app_identifier(identifier, segment_identifier);
			}
		}

		switch (block_marker)
		{
		case LF_JPEG_SOF0:
		case LF_JPEG_SOF1:
		case LF_JPEG_SOF2:
		case LF_JPEG_SOF3:
		case LF_JPEG_SOF5:
		case LF_JPEG_SOF6:
		case LF_JPEG_SOF7:
		case LF_JPEG_SOF9:
		case LF_JPEG_SOF10:
		case LF_JPEG_SOF11:
		case LF_JPEG_SOF13:
		case LF_JPEG_SOF14:
		case LF_JPEG_SOF15:
		{
			dd_view_u8 block;
			size_t c;

			if (block_data_len < 6u)
			{
				break;
			}

			block = lf_file_view(f, data_offset, block_data_len);
			if (!lf_file_ok(f))
			{
				return f->failed;
			}

			out->height = lf_load_be16(block.p + 1);
			out->width = lf_load_be16(block.p + 3);
			channels = block.p[5];

			sof_marker = block_marker;
			sof_precision = block.p[0];

			/* Each component contributes its identifier, sampling factors and quantisation table. The luma factors are
			   what chroma subsampling is read from, so they are collected whether or not the structure report was asked
			   for. */
			for (c = 0; c < (size_t)channels; ++c)
			{
				const size_t component_offset = 6u + c * 3u;
				uint8_t id;
				uint32_t h;
				uint32_t v;
				uint8_t tq;

				if (component_offset + 3u > block_data_len)
				{
					break;
				}

				id = block.p[component_offset];
				h = (uint32_t)block.p[component_offset + 1] >> 4;
				v = (uint32_t)block.p[component_offset + 1] & 0x0fu;
				tq = block.p[component_offset + 2];

				if (c == 0)
				{
					luma_h = h;
					luma_v = v;
				}

				if (want_structure)
				{
					const int n = snprintf(components_text + components_len, sizeof components_text - components_len,
					                       "%s%" PRIu8 ":%" PRIu32 "x%" PRIu32 " q%" PRIu8,
					                       components_len != 0 ? ", " : "", id, h, v, tq);
					components_len += fitted(n, sizeof components_text - components_len);
				}
			}

			if (!want_structure)
			{
				break;
			}

			if (channels >= 3 && luma_h > 0 && luma_v > 0)
			{
				if (luma_h == 1 && luma_v == 1)
				{
					subsampling_text = "4:4:4 (none)";
				}
				else if (luma_h == 2 && luma_v == 1)
				{
					subsampling_text = "4:2:2";
				}
				else if (luma_h == 2 && luma_v == 2)
				{
					subsampling_text = "4:2:0";
				}
				else if (luma_h == 1 && luma_v == 2)
				{
					subsampling_text = "4:4:0";
				}
				else
				{
					snprintf(subsampling_luma, sizeof subsampling_luma, "%" PRIu32 "x%" PRIu32 " luma sampling", luma_h,
					         luma_v);
					subsampling_text = subsampling_luma;
				}
			}
			else if (channels == 1)
			{
				subsampling_text = "single component";
			}
			break;
		}

		case LF_JPEG_DQT:
		{
			dd_view_u8 block;
			size_t p = 0;

			if (!want_structure)
			{
				break;
			}

			block = lf_file_view(f, data_offset, block_data_len);
			if (!lf_file_ok(f))
			{
				return f->failed;
			}

			while (p < block_data_len)
			{
				const uint8_t precision = (uint8_t)(block.p[p] >> 4);
				const uint8_t table_id = (uint8_t)(block.p[p] & 0x0f);
				const size_t entry_bytes = precision ? 2u : 1u;
				const size_t table_bytes = 64u * entry_bytes;
				uint16_t table[64];
				bool chrominance;
				int32_t quality;
				bool is_annex_k;
				const uint16_t* reference;
				uint8_t values[128];
				lf_row_draft* row;
				size_t k;

				++p;

				if (p + table_bytes > block_data_len)
				{
					break;
				}

				memset(table, 0, sizeof table);
				for (k = 0; k < 64; ++k)
				{
					table[zigzag_to_natural[k]] = (uint16_t)(precision ? lf_load_be16(block.p + p + k * 2)
					                                                   : block.p[p + k]);
				}

				p += table_bytes;

				chrominance = table_id != 0;
				quality = estimate_quality(table, chrominance);
				if (!chrominance && luminance_quality == 0)
				{
					luminance_quality = quality;
				}

				reference = chrominance ? annex_k_chrominance_quant : annex_k_luminance_quant;
				is_annex_k = memcmp(table, reference, sizeof table) == 0;

				snprintf(formatted, sizeof formatted, "Table %" PRIu8 " (%s)", table_id,
				         chrominance ? "chrominance" : "luminance");
				label = dd_arena_string(arena, dd_string_cstr(formatted));
				snprintf(formatted, sizeof formatted, "quality about %" PRId32 "%s", quality,
				         is_annex_k ? ", the Annex K example table unscaled" : "");
				row = lf_rows_add(arena, &listing.quant, label, dd_arena_string(arena, dd_string_cstr(formatted)));
				if (row != NULL)
				{
					/* The table's values as the listing holds them: two bytes a value, little-endian, in natural
					   order. */
					for (k = 0; k < 64; ++k)
					{
						values[2 * k] = (uint8_t)(table[k] & 0xff);
						values[2 * k + 1] = (uint8_t)(table[k] >> 8);
					}
					row->depth = 1;
					snprintf(formatted, sizeof formatted, "%" PRIu32 "-bit, %zu bytes", precision ? 16u : 8u,
					         table_bytes);
					row->shape = dd_arena_string(arena, dd_string_cstr(formatted));
					row->detail.kind = LF_STRUCTURE_DETAIL_KIND_TABLE;
					row->detail.columns = 8;
					row->detail.values = keep_bytes(arena, lf_view_u8_make(values, sizeof values));
				}
			}
			break;
		}

		case LF_JPEG_DHT:
		{
			dd_view_u8 block;
			size_t p = 0;

			if (!want_structure)
			{
				break;
			}

			block = lf_file_view(f, data_offset, block_data_len);
			if (!lf_file_ok(f))
			{
				return f->failed;
			}

			while (p + 17u <= block_data_len)
			{
				const uint8_t table_class = (uint8_t)(block.p[p] >> 4);
				const uint8_t table_id = (uint8_t)(block.p[p] & 0x0f);
				const uint8_t* const bits = block.p + p + 1;
				uint32_t code_count = 0;
				const uint8_t* reference;
				bool is_annex_k;
				size_t k;

				for (k = 0; k < 16; ++k)
				{
					code_count += bits[k];
				}

				if (p + 17u + code_count > block_data_len)
				{
					break;
				}

				if (table_class == 0)
				{
					reference = table_id == 0 ? annex_k_dc_luminance_bits : annex_k_dc_chrominance_bits;
				}
				else
				{
					reference = table_id == 0 ? annex_k_ac_luminance_bits : annex_k_ac_chrominance_bits;
				}

				is_annex_k = table_id < 2 && memcmp(bits, reference, 16) == 0;

				++huffman_tables;
				if (is_annex_k)
				{
					++standard_huffman_tables;
				}

				snprintf(formatted, sizeof formatted, "%s table %" PRIu8, table_class == 0 ? "DC" : "AC", table_id);
				label = dd_arena_string(arena, dd_string_cstr(formatted));
				if (is_annex_k)
				{
					snprintf(formatted, sizeof formatted, "standard (Annex K), %" PRIu32 " codes", code_count);
				}
				else
				{
					snprintf(formatted, sizeof formatted, "optimised, %" PRIu32 " codes", code_count);
				}
				codes = dd_arena_string(arena, dd_string_cstr(formatted));
				snprintf(formatted, sizeof formatted, "%" PRIu32 " bytes", 17u + code_count);
				lf_rows_add_bytes(arena, &listing.huffman, label, codes,
				                  dd_arena_string(arena, dd_string_cstr(formatted)),
				                  lf_view_u8_sub(block, p, 17u + code_count));

				p += 17u + code_count;
			}
			break;
		}

		case LF_JPEG_DRI:
			if (want_structure && block_data_len >= 2u)
			{
				restart_interval = lf_file_be16(f, data_offset);
			}
			break;

		case LF_JPEG_COM:
		{
			dd_view_u8 block;

			if (!want_structure)
			{
				break;
			}

			block = lf_file_view(f, data_offset, block_data_len);
			if (!lf_file_ok(f))
			{
				return f->failed;
			}

			{
				lf_row_draft* row = lf_rows_add(arena, &listing.comments, (dd_string)DD_STR("Comment"),
				                                dd_arena_string(arena, lf_string_make(block.p, block.len)));
				snprintf(formatted, sizeof formatted, "offset %" PRIu64 ", %zu bytes", block_offset, block_data_len);
				shape = dd_arena_string(arena, dd_string_cstr(formatted));
				snprintf(formatted, sizeof formatted, "jpeg.com.%" PRIu64, block_offset);
				set_leaf(row, shape, dd_arena_string(arena, dd_string_cstr(formatted)));
			}
			break;
		}

		case LF_JPEG_APP0:
		{
			const dd_view_u8 block = lf_file_view(f, data_offset, block_data_len);
			if (!lf_file_ok(f))
			{
				return f->failed;
			}

			/* JFIF declares the colour convention YCbCr. It lives here, in APP0: a baseline SOF0 frame says nothing
			   about it, and treating SOF0 as JFIF hid the Adobe APP14 transform that marks a 3-channel JPEG as RGB. */
			if (begins_with(block, jpeg_jfif_signature, sizeof jpeg_jfif_signature))
			{
				has_jfif_marker = true;
			}

			/* Extension codes 0x11 and 0x13 carry a raw palettised or RGB raster, not a JPEG stream, so only 0x10 is a
			   thumbnail an image loader can take. */
			if (block.len >= 6u && begins_with(block, jpeg_jfxx_signature, sizeof jpeg_jfxx_signature) &&
			    block.p[5] == 0x10)
			{
				out->jfif_thumbnail.offset = data_offset + 6u;
				out->jfif_thumbnail.size = block_data_len - 6u;
			}
			break;
		}

		case LF_JPEG_APP1:
		{
			const dd_view_u8 block = lf_file_view(f, data_offset, block_data_len);
			if (!lf_file_ok(f))
			{
				return f->failed;
			}

			if (begins_with(block, jpeg_exif_signature, sizeof jpeg_exif_signature))
			{
				out->exif = keep_bytes(arena, lf_view_u8_from(block, sizeof jpeg_exif_signature));
				lf_scan_locate_stored(out, LF_PART_EXIF, data_offset + sizeof jpeg_exif_signature,
				                      block_data_len - sizeof jpeg_exif_signature);
				has_exif = true;
			}
			else if (begins_with(block, jpeg_xmp_signature, sizeof jpeg_xmp_signature))
			{
				out->xmp = keep_bytes(arena, lf_view_u8_from(block, sizeof jpeg_xmp_signature));
				lf_scan_locate_stored(out, LF_PART_XMP, data_offset + sizeof jpeg_xmp_signature,
				                      block_data_len - sizeof jpeg_xmp_signature);
				has_xmp = true;
			}
			break;
		}

		case LF_JPEG_APP2:
		{
			const dd_view_u8 block = lf_file_view(f, data_offset, block_data_len);
			if (!lf_file_ok(f))
			{
				return f->failed;
			}

			if (begins_with(block, jpeg_icc_signature, sizeof jpeg_icc_signature) &&
			    block.len >= LF_JPEG_ICC_HEADER_LEN)
			{
				/* An ICC profile may span several APP2 segments; they are keyed by their 1-based sequence number so
				   they can be joined in order afterwards. */
				const uint8_t sequence = block.p[sizeof jpeg_icc_signature];
				icc_segment[sequence] = keep_bytes(arena, lf_view_u8_from(block, LF_JPEG_ICC_HEADER_LEN));
				if (!icc_present[sequence])
				{
					++icc_pieces;
				}
				icc_present[sequence] = true;
				if ((uint32_t)sequence <= icc_first_sequence)
				{
					icc_first_sequence = sequence;
					icc_first_offset = data_offset + LF_JPEG_ICC_HEADER_LEN;
					icc_first_length = block_data_len - LF_JPEG_ICC_HEADER_LEN;
				}
			}
			else if (block_data_len >= 4u && begins_with(block, jpeg_mpf_signature, sizeof jpeg_mpf_signature))
			{
				/* MPF offsets are measured from this segment's TIFF header, which follows the identifier. The index is
				   in the segment already read, so even an index scan learns what the file lists. */
				status = parse_mpf_index(arena, want_structure ? &listing.embedded : NULL, block, data_offset + 4u,
				                         &mpf_images);
				if (status != DD_OK)
				{
					return status;
				}
			}
			else if (lf_is_iso_version_segment(block))
			{
				/* ISO 21496-1's versions alone, in the primary: a gain map follows. */
				iso_gain_map_box = true;
			}
			break;
		}

		case LF_JPEG_APP13:
		{
			const dd_view_u8 block = lf_file_view(f, data_offset, block_data_len);
			if (!lf_file_ok(f))
			{
				return f->failed;
			}

			if (begins_with(block, jpeg_photoshop_signature, sizeof jpeg_photoshop_signature))
			{
				const dd_view_u8 body = lf_view_u8_from(block, sizeof jpeg_photoshop_signature);

				if (photoshop_segments == 0)
				{
					photoshop_body_offset = data_offset + sizeof jpeg_photoshop_signature;
				}
				++photoshop_segments;
				if (!photoshop_resources_capped)
				{
					const size_t remaining = photoshop_resources.len < photoshop_resource_cap
					                             ? photoshop_resource_cap - photoshop_resources.len
					                             : 0;
					const size_t to_copy = remaining < body.len ? remaining : body.len;

					if (!jpeg_bytes_append(arena, &photoshop_resources, lf_view_u8_sub(body, 0, to_copy)))
					{
						return DD_LIMIT;
					}
					if (to_copy < body.len)
					{
						photoshop_resources_capped = true;
					}
				}
			}
			break;
		}

		case LF_JPEG_APP14:
			if (block_data_len >= 12u)
			{
				const dd_view_u8 block = lf_file_view(f, data_offset, block_data_len);
				if (!lf_file_ok(f))
				{
					return f->failed;
				}

				if (begins_with(block, "Adobe", sizeof "Adobe" - 1))
				{
					has_adobe_marker = true;
					adobe_transform = block.p[11];
				}
			}
			break;

		default: break;
		}

		if (want_structure)
		{
			add_segment(arena, &listing.segments, block_marker, block_offset, block_len + 2u, segment_identifier);
		}

		block_offset += block_len + 2u;
	}

	if (!lf_file_ok(f))
	{
		return f->failed;
	}

	/* Join the ICC profile from its APP2 segments, in ascending sequence. */
	{
		size_t total = 0;
		size_t at = 0;
		size_t s;
		dd_slice_u8 joined;

		for (s = 0; s < 256; ++s)
		{
			if (icc_present[s])
			{
				total += icc_segment[s].len;
			}
		}
		if (total != 0)
		{
			joined = dd_arena_bytes(arena, total);
			if (joined.p == NULL)
			{
				return DD_LIMIT;
			}
			for (s = 0; s < 256; ++s)
			{
				if (!icc_present[s] || icc_segment[s].len == 0)
				{
					continue;
				}
				memcpy(joined.p + at, icc_segment[s].p, icc_segment[s].len);
				at += icc_segment[s].len;
			}
			out->icc = lf_view_u8_make(joined.p, total);
			/* One segment is the profile as the file stores it; more are pieces, joined in sequence. */
			if (icc_pieces == 1)
			{
				lf_scan_locate_stored(out, LF_PART_ICC, icc_first_offset, icc_first_length);
			}
			else
			{
				lf_scan_locate(out, LF_PART_ICC, icc_first_offset, icc_first_length, LF_PART_PIECES, icc_pieces);
			}
		}
	}

	if (photoshop_resources.len != 0)
	{
		const dd_view_u8 resources = lf_view_u8_make(photoshop_resources.p, photoshop_resources.len);
		lf_photoshop_parts parts;

		/* The split's views lie in the resources the scan joined in its arena; the rest it copies there too. */
		lf_split_photoshop_resources(resources, false, arena, &parts);
		if (arena->failed)
		{
			return DD_LIMIT;
		}

		has_iptc = parts.well_formed && parts.iptc.len != 0;
		if (parts.iptc.len != 0)
		{
			const uint64_t at = (uint64_t)(parts.iptc.p - resources.p);
			out->iptc = parts.iptc;
			/* The records lie where they are in the file when one segment held every resource read; resources joined
			   from more segments are the scan's. */
			if (photoshop_segments == 1)
			{
				lf_scan_locate_stored(out, LF_PART_IPTC, photoshop_body_offset + at, parts.iptc.len);
			}
			else
			{
				lf_scan_locate(out, LF_PART_IPTC, photoshop_body_offset, 0, LF_PART_DERIVED, photoshop_segments);
			}
		}
		if (parts.photoshop.len != 0)
		{
			out->photoshop = parts.photoshop;
			lf_scan_locate(out, LF_PART_PHOTOSHOP, photoshop_body_offset, 0, LF_PART_DERIVED, photoshop_segments);
		}
	}

	out->picture.bit_depth = sof_precision;

	switch (channels)
	{
	case 1:
		out->pixel_format = (dd_string)DD_STR("gray8");
		out->picture.chroma = LF_CHROMA_FORMAT_GRAY;
		break;

	case 3:
		if (has_jfif_marker || !has_adobe_marker || adobe_transform != 0)
		{
			/* Named as HEIF, WebP and video name their sampling, so one search for it reaches them all. */
			out->picture.chroma = ycbcr_chroma(luma_h, luma_v);
			out->pixel_format = out->picture.chroma == LF_CHROMA_FORMAT_UNKNOWN
			                        ? (dd_string)DD_STR("YCbCr")
			                        : picture_name(arena, out->picture.chroma);
		}
		else
		{
			out->pixel_format = (dd_string)DD_STR("rgb24");
			out->picture.chroma = LF_CHROMA_FORMAT_RGB;
		}
		break;

	case 4:
		out->pixel_format = has_adobe_marker && adobe_transform != 0 ? (dd_string)DD_STR("ycck")
		                                                             : (dd_string)DD_STR("cmyk");
		out->picture.chroma = has_adobe_marker && adobe_transform != 0 ? LF_CHROMA_FORMAT_YCCK : LF_CHROMA_FORMAT_CMYK;
		break;

	default: out->pixel_format = (dd_string)DD_STR("YCbCr"); break;
	}

	/* A gain map is said beside a multi-picture index that lists another image: by the photo's own segments, which are
	   believed without a further read, or else by the first segments of a listed image that is no thumbnail, the only
	   place Apple says it. The listing below reads every listed image's head anyway, and comes to the same answer by
	   the same rule. */
	photo_says_gain_map = mpf_images.count != 0 &&
	                      (iso_gain_map_box || lf_signals_adobe_gain_map(lf_string_make(out->xmp.p, out->xmp.len)));

	if (success && !want_structure && mpf_images.count != 0)
	{
		bool says = photo_says_gain_map;

		for (i = 0; !says && i < mpf_images.count; ++i)
		{
			const jpeg_mpf_image* image = &mpf_images.items[i];

			if (!is_mpf_thumbnail(image) && image->offset < file_len)
			{
				says = listed_says_gain_map(image, listed_head(f, image, file_len));
			}
		}
		out->gain_map = says;
		if (!lf_file_ok(f))
		{
			return f->failed;
		}
	}

	/* Report what the file says about its own construction. The scan data is not decoded, so only the trailer is
	   examined, which is where appended data would sit. */
	if (success && want_structure)
	{
		const size_t tail_len = (size_t)(file_len < 64u * 1024u ? file_len : 64u * 1024u);
		jpeg_gain_map_text text;
		bool has_gain_map = false;
		char gain_map_line[256];

		if (tail_len >= 2u)
		{
			const uint64_t tail_offset = file_len - tail_len;
			const dd_view_u8 tail = lf_file_view(f, tail_offset, tail_len);
			size_t at;

			if (!lf_file_ok(f))
			{
				return f->failed;
			}

			at = tail_len - 2u;
			for (;;)
			{
				if (tail.p[at] == 0xFF && tail.p[at + 1] == LF_JPEG_EOI)
				{
					eoi_found = true;
					trailing_bytes = file_len - (tail_offset + at + 2u);
					break;
				}
				if (at == 0)
				{
					break;
				}
				--at;
			}
		}

		lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Summary"), (dd_string)DD_STR("jpeg.summary"),
		                    true);
		snprintf(formatted, sizeof formatted, "%" PRIu64 " bytes", file_len);
		lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("File size"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);

		if (sof_marker != 0)
		{
			snprintf(formatted, sizeof formatted, "0xFF%02" PRIX32, sof_marker);
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Encoding"),
			                      dd_string_cstr(marker_name((uint8_t)sof_marker)),
			                      dd_arena_string(arena, dd_string_cstr(formatted)), none);
			snprintf(formatted, sizeof formatted, "%" PRIu32 " bits", sof_precision);
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Sample precision"),
			                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
		}

		snprintf(formatted, sizeof formatted, "%" PRIu32 " x %" PRIu32, out->width, out->height);
		lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Dimensions"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
		snprintf(formatted, sizeof formatted, "%" PRIu32, channels);
		lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Components"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);

		if (components_len != 0)
		{
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Component sampling"),
			                      dd_arena_string(arena,
			                                      lf_string_make((const uint8_t*)components_text, components_len)),
			                      (dd_string)DD_STR("id:HxV quant-table"), none);
		}
		if (subsampling_text != NULL)
		{
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Chroma subsampling"),
			                      dd_string_cstr(subsampling_text), none, none);
		}

		dd_string adobe_convention = dd_string_make(NULL, 0);
		if (!has_jfif_marker && has_adobe_marker)
		{
			snprintf(formatted, sizeof formatted, "Adobe APP14, transform %" PRIu32, adobe_transform);
			adobe_convention = dd_arena_string(arena, dd_string_cstr(formatted));
		}
		lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Colour convention"),
		                      has_jfif_marker    ? (dd_string)DD_STR("JFIF (APP0)")
		                      : has_adobe_marker ? adobe_convention
		                                         : (dd_string)DD_STR("not declared"),
		                      none, none);

		if (restart_interval != 0)
		{
			snprintf(formatted, sizeof formatted, "%" PRIu32 " MCU rows", restart_interval);
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Restart interval"),
			                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
		}

		if (luminance_quality != 0)
		{
			snprintf(formatted, sizeof formatted, "about %" PRId32, luminance_quality);
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Estimated quality"),
			                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
		}

		if (huffman_tables != 0)
		{
			/* Camera firmware writes the Annex K example tables; software encoders normally fit tables to the image, so
			   a mismatch marks a re-encode. */
			dd_string value;
			if (standard_huffman_tables == huffman_tables)
			{
				snprintf(formatted, sizeof formatted, "%" PRIu32 ", all standard (Annex K)", huffman_tables);
			}
			else if (standard_huffman_tables == 0)
			{
				snprintf(formatted, sizeof formatted, "%" PRIu32 ", all optimised", huffman_tables);
			}
			else
			{
				snprintf(formatted, sizeof formatted, "%" PRIu32 ", %" PRIu32 " standard and %" PRIu32 " optimised",
				         huffman_tables, standard_huffman_tables, huffman_tables - standard_huffman_tables);
			}
			value = dd_arena_string(arena, dd_string_cstr(formatted));
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Huffman tables"), value, none, none);
		}

		snprintf(formatted, sizeof formatted, "%s%s%s%s", has_exif ? "Exif " : "", has_xmp ? "XMP " : "",
		         has_iptc ? "IPTC " : "", out->icc.len == 0 ? "" : "ICC");
		lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Metadata carried"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);

		/* A gain map among the images the MPF index lists - what makes an Ultra HDR or iPhone HDR JPEG HDR - is named
		   in its row and in the summary, from its own first segments. */
		for (i = 0; i < mpf_images.count; ++i)
		{
			const jpeg_mpf_image* image = &mpf_images.items[i];
			dd_view_u8 head;

			if (image->offset >= file_len)
			{
				continue;
			}

			head = listed_head(f, image, file_len);
			if (listed_says_gain_map(image, head))
			{
				listed_gain_map = true;
			}

			if (!gain_map_text(head, out->exif, arena, &text))
			{
				continue;
			}

			if (listing.embedded.rows != NULL && image->row < listing.embedded.count)
			{
				snprintf(formatted, sizeof formatted, "gain map, %" PRIu32 " bytes, offset %" PRIu64, image->size,
				         image->offset);
				listing.embedded.rows[image->row].value = dd_arena_string(arena, dd_string_cstr(formatted));
			}
			if (!has_gain_map)
			{
				if (text.reach_len != 0)
				{
					snprintf(gain_map_line, sizeof gain_map_line, "%s, image %" PRIu32 ", %.*s", text.kind,
					         image->index, (int)text.reach_len, text.reach);
				}
				else
				{
					snprintf(gain_map_line, sizeof gain_map_line, "%s, image %" PRIu32, text.kind, image->index);
				}
				has_gain_map = true;
			}
		}
		if (!lf_file_ok(f))
		{
			return f->failed;
		}

		if (has_gain_map)
		{
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Gain map"), dd_string_cstr(gain_map_line),
			                      none, none);
		}
		out->gain_map = photo_says_gain_map || listed_gain_map;

		dd_string eoi_text = dd_string_make(NULL, 0);
		if (eoi_found && trailing_bytes != 0)
		{
			snprintf(formatted, sizeof formatted, "present, %" PRIu64 " bytes follow it", trailing_bytes);
			eoi_text = dd_arena_string(arena, dd_string_cstr(formatted));
		}
		lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("End of image marker"),
		                      eoi_found
		                          ? (trailing_bytes == 0 ? (dd_string)DD_STR("present, nothing follows it") : eoi_text)
		                          : (dd_string)DD_STR("not found in the last 64 KB"),
		                      none, none);

		lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Segments"), (dd_string)DD_STR("jpeg.segments"),
		                    false);
		append_rows(arena, &out->structure, &listing.segments);

		lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Quantisation tables"),
		                    (dd_string)DD_STR("jpeg.dqt"), false);
		append_rows(arena, &out->structure, &listing.quant);

		lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Huffman tables"), (dd_string)DD_STR("jpeg.dht"),
		                    false);
		append_rows(arena, &out->structure, &listing.huffman);

		lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Comments"), (dd_string)DD_STR("jpeg.com"),
		                    false);
		append_rows(arena, &out->structure, &listing.comments);

		lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Embedded images"),
		                    (dd_string)DD_STR("jpeg.embedded"), false);
		append_rows(arena, &out->structure, &listing.embedded);

		lf_rows_finish_sections(arena, &out->structure);
	}

	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	if (arena->failed)
	{
		return DD_LIMIT;
	}

	out->success = success;
	return DD_OK;
}
