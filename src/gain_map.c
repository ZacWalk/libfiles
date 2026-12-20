// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: A gain map's metadata and arithmetic: ISO 21496-1's GainMapMetadata read and written - the one syntax a
// JPEG's APP2 and a HEIF's tone map item both hold - the gain map made for an HDR picture and its SDR rendition, and
// Apple's HDR gain map said in ISO 21496-1's terms: its headroom, from its own XMP or the photo's maker note by
// Apple's formula, and its values.

#include "gain_map_internal.h"
#include "xmp_internal.h"
#include "hdr_internal.h"
#include "pixels_internal.h"
#include "photo_internal.h"
#include "result_internal.h"
#include "tiff_internal.h"

#include "libfiles/hdr.h"
#include "libfiles/xmp.h"

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ISO 21496-1's flags: three sets of channel values rather than one; the gain applied in the base
   rendition's colour space; the alternate rendition as the base, which libfiles does not read; and one
   denominator shared by every value, which a writer may use. */
enum
{
	LF_GAIN_FLAG_MULTICHANNEL = 0x80,
	LF_GAIN_FLAG_BASE_COLOUR_SPACE = 0x40,
	LF_GAIN_FLAG_BACKWARD = 0x04,
	LF_GAIN_FLAG_COMMON_DENOMINATOR = 0x08
};

/* The largest metadata: a 5-byte header, two headrooms of 8 bytes, and three channels of five 8-byte fractions. */
_Static_assert(LF_GAIN_MAP_METADATA_MAX == 5 + 2 * 8 + 3 * 5 * 8,
               "hdr.h's LF_GAIN_MAP_METADATA_MAX holds the largest metadata");

enum
{
	LF_APPLE_TAG_HEADROOM = 0x0021,
	LF_APPLE_TAG_GAIN = 0x0030
};

static const dd_string LF_GAIN_MAP_APPLE_NS = DD_STR("http://ns.apple.com/HDRGainMap/1.0/");

typedef struct gain_fraction
{
	int64_t numerator;
	uint32_t denominator;
} gain_fraction;

/* The value over the largest power of ten, up to 10^max_digits, that keeps the numerator in 32 bits, signed
   or not. */
static bool to_fraction(double value, bool is_signed, uint32_t max_digits, gain_fraction* out)
{
	const double limit = is_signed ? (double)INT32_MAX : (double)UINT32_MAX;
	uint32_t denominator = 1;
	uint32_t i;

	if (!isfinite(value) || (!is_signed && value < 0.0))
	{
		return false;
	}

	for (i = 0; i < max_digits; ++i)
	{
		denominator *= 10u;
	}

	for (;;)
	{
		const double scaled = round(value * denominator);
		if (fabs(scaled) <= limit)
		{
			out->numerator = (int64_t)scaled;
			out->denominator = denominator;
			return true;
		}
		if (denominator == 1)
		{
			return false;
		}
		denominator /= 10u;
	}
}

static bool put_fraction(dd_writer* w, double value, bool is_signed, uint32_t digits)
{
	gain_fraction f;
	if (!to_fraction(value, is_signed, digits, &f))
	{
		return false;
	}
	dd_write_u32be(w, (uint32_t)f.numerator);
	dd_write_u32be(w, f.denominator);
	return true;
}

/* A channel-aligned set of values: all three alike, so one value serves for a map that has one for all three. */
static bool alike(const double v[3])
{
	return v[0] == v[1] && v[1] == v[2];
}

/* BT.709's transfer, undone: its signal, 0 to 1, as the linear light Apple's gain map values stand for. */
static double rec709_decode(double v)
{
	return v < 0.081 ? v / 4.5 : pow((v + 0.099) / 1.099, 1.0 / 0.45);
}

/* A fraction, read as its numerator and then its denominator unless a denominator is shared; false when cut short or
   zero. */
static bool read_fraction(dd_reader* r, bool common_present, uint32_t common, bool is_signed, double* out)
{
	const uint32_t n = dd_read_u32be(r);
	const uint32_t d = common_present ? common : dd_read_u32be(r);
	double numerator;

	if (r->failed || d == 0)
	{
		return false;
	}
	numerator = is_signed ? (double)(int32_t)n : (double)n;
	*out = numerator / (double)d;
	return true;
}

dd_status lf_write_gain_map_metadata(const lf_gain_map_metadata* metadata, dd_slice_u8 out, size_t* size,
                                     dd_error* error)
{
	uint8_t buf[LF_GAIN_MAP_METADATA_MAX];
	dd_writer w;
	size_t channels;
	size_t c;
	bool ok;

	if (metadata == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the metadata is required");
	}

	if (!(metadata->base_headroom >= 0.0) || !(metadata->alternate_headroom >= 0.0))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a gain map's headroom is below 0, and cannot be written");
	}
	for (c = 0; c < 3; ++c)
	{
		if (!(metadata->gamma[c] > 0.0))
		{
			return lf_fail(error, DD_INVALID_ARGUMENT, "a gain map's gamma is not above 0, and cannot be written");
		}
	}

	channels = alike(metadata->gain_min) && alike(metadata->gain_max) && alike(metadata->gamma) &&
	                   alike(metadata->base_offset) && alike(metadata->alternate_offset)
	               ? 1
	               : 3;

	w = dd_writer_make(lf_slice_u8_make(buf, sizeof buf));
	dd_write_u16be(&w, 0);
	dd_write_u16be(&w, 0);
	dd_write_u8(&w, (uint8_t)((channels == 3 ? (uint32_t)LF_GAIN_FLAG_MULTICHANNEL : 0u) |
	                          (metadata->use_base_colour_space ? (uint32_t)LF_GAIN_FLAG_BASE_COLOUR_SPACE : 0u)));

	ok = put_fraction(&w, metadata->base_headroom, false, 7) &&
	     put_fraction(&w, metadata->alternate_headroom, false, 7);

	for (c = 0; c < channels && ok; ++c)
	{
		ok = put_fraction(&w, metadata->gain_min[c], true, 6) && put_fraction(&w, metadata->gain_max[c], true, 6) &&
		     put_fraction(&w, metadata->gamma[c], false, 6) && put_fraction(&w, metadata->base_offset[c], true, 7) &&
		     put_fraction(&w, metadata->alternate_offset[c], true, 7);
	}

	if (!ok || w.failed)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a gain map's value is too large to be written");
	}

	if (size != NULL)
	{
		*size = w.pos;
	}
	if (out.len < w.pos)
	{
		return lf_fail(error, DD_TOO_SMALL, "the buffer is smaller than the metadata");
	}
	lf_slice_u8_copy(out, lf_view_u8_make(buf, w.pos));
	return DD_OK;
}

bool lf_read_gain_map_metadata(dd_view_u8 data, lf_gain_map_metadata* out)
{
	dd_reader r = dd_reader_make(data);
	lf_gain_map_metadata m;
	const uint16_t minimum = dd_read_u16be(&r);
	(void)dd_read_u16be(&r); /* the writer's version, which is not checked */
	const uint8_t flags = dd_read_u8(&r);
	uint32_t common = 0;
	bool common_present;
	size_t channels;
	size_t c;

	if (r.failed || minimum != 0 || (flags & LF_GAIN_FLAG_BACKWARD) != 0)
	{
		return false;
	}

	common_present = (flags & LF_GAIN_FLAG_COMMON_DENOMINATOR) != 0;
	if (common_present)
	{
		common = dd_read_u32be(&r);
		if (r.failed || common == 0)
		{
			return false;
		}
	}

	memset(&m, 0, sizeof m);
	m.use_base_colour_space = (flags & LF_GAIN_FLAG_BASE_COLOUR_SPACE) != 0;

	if (!read_fraction(&r, common_present, common, false, &m.base_headroom))
	{
		return false;
	}
	if (!read_fraction(&r, common_present, common, false, &m.alternate_headroom))
	{
		return false;
	}

	channels = (flags & LF_GAIN_FLAG_MULTICHANNEL) != 0 ? 3 : 1;

	for (c = 0; c < channels; ++c)
	{
		double gamma;
		if (!read_fraction(&r, common_present, common, true, &m.gain_min[c]))
		{
			return false;
		}
		if (!read_fraction(&r, common_present, common, true, &m.gain_max[c]))
		{
			return false;
		}
		if (!read_fraction(&r, common_present, common, false, &gamma))
		{
			return false;
		}
		if (!read_fraction(&r, common_present, common, true, &m.base_offset[c]))
		{
			return false;
		}
		if (!read_fraction(&r, common_present, common, true, &m.alternate_offset[c]))
		{
			return false;
		}
		if (gamma <= 0.0)
		{
			return false;
		}
		m.gamma[c] = gamma;
	}

	for (c = channels; c < 3; ++c)
	{
		m.gain_min[c] = m.gain_min[0];
		m.gain_max[c] = m.gain_max[0];
		m.gamma[c] = m.gamma[0];
		m.base_offset[c] = m.base_offset[0];
		m.alternate_offset[c] = m.alternate_offset[0];
	}

	*out = m;
	return true;
}

/* A gain map is made from a signal of 16-bit pixels and a base of the same size, in a four-byte format; scale is not
   0. */
static bool gain_map_fits(const dd_image_view* signal, const dd_image_view* base, uint32_t scale)
{
	return scale != 0 && lf_hdr_is_wide(signal->format) && lf_image_view_valid(signal) && lf_image_view_valid(base) &&
	       base->width == signal->width && base->height == signal->height &&
	       (lf_hdr_is_wide(base->format) || lf_hdr_is_packed(base->format));
}

static uint32_t gain_map_extent(uint32_t pixels, uint32_t scale)
{
	return 1 + (pixels - 1) / scale;
}

dd_status lf_make_gain_map_size(const dd_image_view* signal, const dd_image_view* base, uint32_t scale, uint32_t* width,
                                uint32_t* height)
{
	if (signal == NULL || base == NULL || width == NULL || height == NULL || !gain_map_fits(signal, base, scale))
	{
		return DD_INVALID_ARGUMENT;
	}

	*width = gain_map_extent((uint32_t)signal->width, scale);
	*height = gain_map_extent((uint32_t)signal->height, scale);
	return DD_OK;
}

dd_status lf_make_gain_map(const dd_image_view* signal, const lf_hdr_description* hdr, const dd_image_view* base,
                           uint32_t scale, dd_arena* scratch, dd_image_slice out, lf_gain_map_metadata* metadata,
                           dd_error* error)
{
	dd_arena_mark mark;
	lf_hdr_light light;
	lf_gain_map_metadata m;
	double to_709[9];
	double decode_8[256];
	double* sums;
	uint32_t* counts;
	const double offset = 1.0 / 64.0;
	double brightest = 1.0;
	double low;
	double high;
	double range;
	uint32_t width;
	uint32_t height;
	uint32_t map_w;
	uint32_t map_h;
	uint32_t y;
	uint32_t x;
	size_t cells;
	size_t i;
	size_t c;

	if (signal == NULL || hdr == NULL || base == NULL || scratch == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the signal, its base, its description and scratch are required");
	}
	if (!gain_map_fits(signal, base, scale))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the signal, its base and the gain map do not fit");
	}

	width = (uint32_t)signal->width;
	height = (uint32_t)signal->height;
	map_w = gain_map_extent(width, scale);
	map_h = gain_map_extent(height, scale);
	if (out.pixels == NULL || out.format != DD_PIXEL_BGRX8 || out.width < 0 || out.height < 0 ||
	    (uint32_t)out.width < map_w || (uint32_t)out.height < map_h || out.stride <= 0 ||
	    (size_t)out.stride / 4u < (size_t)map_w)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the memory for the gain map does not hold it");
	}

	if (!dd_mul_size(map_w, map_h, &cells))
	{
		return lf_fail(error, DD_LIMIT, "the gain map's tables would not fit in scratch");
	}
	mark = dd_arena_save(scratch);
	sums = (double*)dd_arena_array(scratch, cells, sizeof(double), _Alignof(double));
	counts = (uint32_t*)dd_arena_array(scratch, cells, sizeof(uint32_t), _Alignof(uint32_t));
	if (sums == NULL || counts == NULL || !lf_hdr_light_init(&light, (lf_hdr_transfer)hdr->transfer, scratch))
	{
		const dd_status refused = lf_arena_status(scratch);
		dd_arena_restore(scratch, mark);
		return lf_fail(error, refused, "the gain map's tables would not fit in scratch");
	}

	lf_to_bt709(&hdr->primaries, to_709);
	for (i = 0; i < 256; ++i)
	{
		decode_8[i] = lf_srgb_decode((double)i / 255.0);
	}

	for (y = 0; y < height; ++y)
	{
		const uint16_t* const s = (const uint16_t*)lf_row_of(signal, y);
		const uint8_t* const b = lf_row_of(base, y);

		for (x = 0; x < width; ++x)
		{
			const uint16_t* const p = s + (size_t)x * 4;
			const double l[3] = {lf_hdr_light_at(&light, p[0]), lf_hdr_light_at(&light, p[1]),
			                     lf_hdr_light_at(&light, p[2])};
			const double r = to_709[0] * l[0] + to_709[1] * l[1] + to_709[2] * l[2];
			const double g = to_709[3] * l[0] + to_709[4] * l[1] + to_709[5] * l[2];
			const double bl = to_709[6] * l[0] + to_709[7] * l[1] + to_709[8] * l[2];
			const double hdr_luminance = lf_max_d(0.2126 * r + 0.7152 * g + 0.0722 * bl, 0.0);
			double sdr[3];
			double sdr_luminance;
			size_t at;

			brightest = lf_max_d(brightest, hdr_luminance);

			if (lf_hdr_is_wide(base->format))
			{
				const uint16_t* const q = (const uint16_t*)b + (size_t)x * 4;
				for (c = 0; c < 3; ++c)
				{
					sdr[c] = lf_srgb_decode(q[c] / 65535.0);
				}
			}
			else
			{
				const uint8_t* const q = b + (size_t)x * 4;
				sdr[0] = decode_8[q[2]];
				sdr[1] = decode_8[q[1]];
				sdr[2] = decode_8[q[0]];
			}

			sdr_luminance = 0.2126 * sdr[0] + 0.7152 * sdr[1] + 0.0722 * sdr[2];
			at = (size_t)(y / scale) * map_w + x / scale;
			sums[at] += log2((hdr_luminance + offset) / (sdr_luminance + offset));
			++counts[at];
		}
	}

	low = DBL_MAX;
	high = -DBL_MAX;
	for (i = 0; i < cells; ++i)
	{
		sums[i] /= counts[i];
		low = lf_min_d(low, sums[i]);
		high = lf_max_d(high, sums[i]);
	}

	memset(&m, 0, sizeof m);
	m.base_headroom = 0.0;
	for (c = 0; c < 3; ++c)
	{
		m.gain_min[c] = low;
		m.gain_max[c] = high;
		m.gamma[c] = 1.0;
		m.base_offset[c] = offset;
		m.alternate_offset[c] = offset;
	}
	m.alternate_headroom = lf_max_d(lf_max_d(log2(brightest), high), 0.0);
	m.use_base_colour_space = true;

	range = high - low;
	for (y = 0; y < map_h; ++y)
	{
		uint8_t* const row = out.pixels + (size_t)out.stride * (size_t)y;
		for (x = 0; x < map_w; ++x)
		{
			const double v = range > 0.0 ? (sums[(size_t)y * map_w + x] - low) / range : 0.0;
			const uint8_t byte = (uint8_t)(lf_clamp_d(v, 0.0, 1.0) * 255.0 + 0.5);
			uint8_t* const px = row + (size_t)x * 4;
			px[0] = byte;
			px[1] = byte;
			px[2] = byte;
			px[3] = 255;
		}
	}

	if (metadata != NULL)
	{
		*metadata = m;
	}
	dd_arena_restore(scratch, mark);
	return DD_OK;
}

lf_gain_map_metadata lf_convert_apple_gain_map(dd_image_slice pixels, double headroom)
{
	const uint32_t width = pixels.format == DD_PIXEL_BGRX8 && pixels.width > 0 && pixels.stride > 0
	                           ? (uint32_t)pixels.width
	                           : 0;
	const uint32_t height = pixels.format == DD_PIXEL_BGRX8 && pixels.height > 0 ? (uint32_t)pixels.height : 0;
	const double stops = headroom > 1.0 ? log2(headroom) : 0.0;
	uint8_t rewritten[256];
	uint32_t y;
	uint32_t x;
	uint32_t i;
	size_t c;

	for (i = 0; i < 256; ++i)
	{
		const double factor = 1.0 + (headroom - 1.0) * rec709_decode(i / 255.0);
		const double v = stops > 0.0 ? log2(factor) / stops : 0.0;
		rewritten[i] = (uint8_t)(lf_clamp_d(v, 0.0, 1.0) * 255.0 + 0.5);
	}

	for (y = 0; y < height && pixels.pixels != NULL; ++y)
	{
		uint8_t* p = pixels.pixels + (size_t)pixels.stride * (size_t)y;
		for (x = 0; x < width; ++x, p += 4)
		{
			for (c = 0; c < 3; ++c)
			{
				p[c] = rewritten[p[c]];
			}
		}
	}

	return lf_apple_gain_map_metadata(headroom);
}

lf_gain_map_metadata lf_apple_gain_map_metadata(double headroom)
{
	const double stops = headroom > 1.0 ? log2(headroom) : 0.0;
	lf_gain_map_metadata m;
	size_t c;

	memset(&m, 0, sizeof m);
	m.base_headroom = 0.0;
	m.alternate_headroom = stops;
	for (c = 0; c < 3; ++c)
	{
		m.gain_min[c] = 0.0;
		m.gain_max[c] = stops;
		m.gamma[c] = 1.0;
		m.base_offset[c] = 0.0;
		m.alternate_offset[c] = 0.0;
	}
	m.use_base_colour_space = true;
	return m;
}

/* A number of a maker note's value of any numeric type, as a number; false when it is none. */
static bool apple_number(const lf_tiff_dir_entry* e, double* out)
{
	switch (e->type)
	{
	case LF_TIFF_TYPE_SHORT: *out = lf_tiff_entry_first_u16(e); return true;
	case LF_TIFF_TYPE_LONG: *out = (double)lf_tiff_u32(e->data, lf_tiff_entry_value_offset(e)); return true;
	case LF_TIFF_TYPE_RATIONAL: *out = lf_tiff_entry_rational_at(e, 0); return true;
	case 9: *out = (double)(int32_t)lf_tiff_u32(e->data, lf_tiff_entry_value_offset(e)); return true;
	case 10: *out = lf_tiff_entry_signed_rational_at(e, 0); return true;
	case 11:
	{
		const uint32_t bits = lf_tiff_u32(e->data, lf_tiff_entry_value_offset(e));
		float f;
		memcpy(&f, &bits, sizeof f);
		if (!isfinite(f))
		{
			return false;
		}
		*out = f;
		return true;
	}
	default: return false;
	}
}

/* The Exif directory's offset, from the last Exif pointer in IFD0. */
typedef struct apple_exif_pointer
{
	bool found;
	uint32_t offset;
} apple_exif_pointer;

static void visit_exif_pointer(void* ctx, const lf_tiff_dir_entry* e)
{
	apple_exif_pointer* s = (apple_exif_pointer*)ctx;
	if (e->tag == LF_TIFF_TAG_EXIF_IFD && (e->type == LF_TIFF_TYPE_LONG || e->type == 13))
	{
		s->found = true;
		s->offset = lf_tiff_entry_field_u32(e);
	}
}

/* The maker note's bytes, from the last MakerNote entry in the Exif directory. */
typedef struct apple_maker_note
{
	dd_view_u8 bytes;
} apple_maker_note;

static void visit_maker_note(void* ctx, const lf_tiff_dir_entry* e)
{
	apple_maker_note* s = (apple_maker_note*)ctx;
	if (e->tag != LF_TIFF_TAG_MAKER_NOTE)
	{
		return;
	}
	s->bytes = lf_tiff_entry_raw(e);
}

/* Apple's tags 33 and 48 as the maker note's own directory gives them; the last entry of each tag wins, and a value
   that is no number leaves the tag without one. */
typedef struct apple_values
{
	bool has_headroom;
	double headroom;
	bool has_gain;
	double gain;
} apple_values;

static void visit_apple_value(void* ctx, const lf_tiff_dir_entry* e)
{
	apple_values* s = (apple_values*)ctx;
	double value = 0;
	const bool ok = apple_number(e, &value);

	if (e->tag == LF_APPLE_TAG_HEADROOM)
	{
		s->has_headroom = ok;
		s->headroom = value;
	}
	else if (e->tag == LF_APPLE_TAG_GAIN)
	{
		s->has_gain = ok;
		s->gain = value;
	}
}

/* Apple's maker note tags 33 and 48, in the EXIF block's Exif directory: "Apple iOS", two bytes, its byte
   order, and then its directory, whose offsets count from the note's start. The note borrows from exif,
   which the caller keeps for the whole call. */
static bool apple_maker_note_values(dd_view_u8 exif, double* maker33, double* maker48)
{
	lf_file block;
	lf_tiff_bytes tiff;
	lf_file note_file;
	lf_tiff_bytes values;
	apple_exif_pointer pointer;
	apple_maker_note note;
	apple_values found;
	uint32_t ifd0;

	if (exif.len >= 6 && memcmp(exif.p, "Exif\0\0", 6) == 0)
	{
		exif = lf_view_u8_from(exif, 6);
	}
	if (exif.len < 8 || exif.p[0] != exif.p[1] || (exif.p[0] != 'I' && exif.p[0] != 'M'))
	{
		return false;
	}

	lf_file_init_memory(&block, exif);
	tiff.file = &block;
	tiff.little_endian = exif.p[0] == 'I';
	if (!lf_tiff_first_directory(&tiff, &ifd0))
	{
		return false;
	}

	memset(&pointer, 0, sizeof pointer);
	lf_tiff_for_each_entry(&tiff, ifd0, LF_TIFF_KIND_EXIF, visit_exif_pointer, &pointer);
	if (!pointer.found)
	{
		return false;
	}

	memset(&note, 0, sizeof note);
	lf_tiff_for_each_entry(&tiff, pointer.offset, LF_TIFF_KIND_EXIF, visit_maker_note, &note);

	if (note.bytes.len < 16 || memcmp(note.bytes.p, "Apple iOS\0", 10) != 0)
	{
		return false;
	}
	if (note.bytes.p[12] != note.bytes.p[13] || (note.bytes.p[12] != 'M' && note.bytes.p[12] != 'I'))
	{
		return false;
	}

	lf_file_init_memory(&note_file, note.bytes);
	values.file = &note_file;
	values.little_endian = note.bytes.p[12] == 'I';

	memset(&found, 0, sizeof found);
	lf_tiff_for_each_entry(&values, 14, LF_TIFF_KIND_EXIF, visit_apple_value, &found);

	if (!found.has_headroom || !found.has_gain)
	{
		return false;
	}
	*maker33 = found.headroom;
	*maker48 = found.gain;
	return true;
}

/* A decimal real from XMP text, with any leading spaces skipped, as lf_photo_parse_real reads it; finite only. */
static bool parse_number(dd_string text, double* out)
{
	while (text.len != 0 && text.p[0] == ' ')
	{
		text = lf_string_sub(text, 1, text.len - 1);
	}
	return lf_photo_parse_real(text, out) && isfinite(*out);
}

bool lf_apple_gain_map_headroom(dd_view_u8 gain_map_xmp, dd_view_u8 exif, dd_arena* scratch, double* out)
{
	double maker33 = 0;
	double maker48 = 0;
	double stops;
	double headroom;

	if (gain_map_xmp.len != 0 && scratch != NULL)
	{
		const dd_arena_mark mark = dd_arena_save(scratch);
		lf_xmp_meta* meta = lf_xmp_meta_in_scratch(scratch);
		bool found = false;
		double value = 0;

		if (meta != NULL)
		{
			dd_string text = dd_string_make(NULL, 0);

			/* The packet has no prefix of its own for Apple's namespace: the one Apple writes is registered first. */
			(void)lf_xmp_register_namespace(meta, LF_GAIN_MAP_APPLE_NS, (dd_string)DD_STR("HDRGainMap"));
			(void)lf_xmp_meta_parse(meta, dd_string_make(gain_map_xmp.p, gain_map_xmp.len));
			found = lf_xmp_get_property(meta, LF_GAIN_MAP_APPLE_NS, (dd_string)DD_STR("HDRGainMapHeadroom"), &text,
			                            NULL) &&
			        parse_number(text, &value) && value > 1.0;
		}
		lf_arena_restore_keeping(scratch, mark);
		if (found)
		{
			*out = value;
			return true;
		}
	}

	if (!apple_maker_note_values(exif, &maker33, &maker48))
	{
		return false;
	}

	/* Apple's formula, from "Applying Apple HDR effect to your photos": the stops the gain map brightens by. */
	stops = maker33 < 1.0 ? (maker48 <= 0.01 ? -20.0 * maker48 + 1.8 : -0.101 * maker48 + 1.601)
	                      : (maker48 <= 0.01 ? -70.0 * maker48 + 3.0 : -0.303 * maker48 + 2.303);
	headroom = pow(2.0, lf_max_d(stops, 0.0));
	if (!(headroom > 1.0) || !isfinite(headroom))
	{
		return false;
	}
	*out = headroom;
	return true;
}
