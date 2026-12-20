// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The JPEG XL scanner, for a bare codestream and the box container, the read of a JPEG XL file's
// XMP packet, and of where its boxes lie for its writer. The codestream's headers - its size header and
// image metadata - are read bit by bit as libjxl reads them, for the size, orientation, colour channels
// and alpha its basic info reports; the image data never is. The 'Exif' and 'xml ' boxes are taken as
// libjxl hands them to a caller that subscribes to its box events: a box counts once
// the decoder moves on past it, so a fault anywhere ends the boxes there, and the last of each kind wins.

#include "bmff_internal.h"
#include "hdr_internal.h"
#include "scan_internal.h"
#include "libfiles/version.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	LF_JXL_BOX_SIGNATURE = 0x4A584C20u, /* JXL  */
	LF_JXL_BOX_FTYP = 0x66747970u,      /* ftyp */
	LF_JXL_BOX_JXLC = 0x6A786C63u,      /* jxlc */
	LF_JXL_BOX_JXLP = 0x6A786C70u,      /* jxlp */
	LF_JXL_BOX_BROB = 0x62726F62u,      /* brob */
	LF_JXL_BOX_EXIF = 0x45786966u,      /* Exif */
	LF_JXL_BOX_XML = 0x786D6C20u,       /* xml  */
	LF_JXL_BOX_JXLL = 0x6A786C6Cu,      /* jxll */
	LF_JXL_BOX_JBRD = 0x6A627264u,      /* jbrd */
	LF_JXL_BOX_JXLI = 0x6A786C69u,      /* jxli */
	LF_JXL_BOX_JUMB = 0x6A756D62u,      /* jumb */
	LF_JXL_BRAND = 0x6A786C20u          /* jxl  */
};

/* A metadata box larger than this stops the scan of the boxes. */
enum
{
	LF_JXL_MAX_METADATA_BLOCK = 16u * 1024u * 1024u
};

/* The codestream bytes the headers are read from: a little first, more as they need it, and no more than 8 MiB, which
   no header that libjxl writes comes near. However the codestream is cut into parts, the reads of its headers together
   read no more than eight times that. */
enum
{
	LF_JXL_HEADER_READ_STEP = 4096u,
	LF_JXL_MAX_HEADER_BYTES = 8u * 1024u * 1024u,
	LF_JXL_MAX_HEADER_WORK = (UINT64_C(8) * LF_JXL_MAX_HEADER_BYTES)
};

/* Out-of-order 'jxlp' boxes libjxl will hold, and boxes a structure report lists. */
enum
{
	LF_JXL_MAX_BUFFERED_PARTS = 1024u,
	LF_JXL_MAX_LISTED_BOXES = 4096u
};

/* The ICC profile libjxl will decode. */
enum
{
	LF_JXL_MAX_ICC_SIZE = UINT64_C(268435456)
};

_Static_assert(LF_MAX_JXL_DECOMPRESSED == 2 * LF_JXL_MAX_METADATA_BLOCK,
               "the decompression budget is twice the largest metadata block");

/* How a header read ended: complete, out of bytes, or refused as libjxl refuses it. */
typedef enum jxl_parse
{
	JXL_PARSE_OK,
	JXL_PARSE_MORE,
	JXL_PARSE_INVALID,
} jxl_parse;

/* The colour spaces, white points, primaries, transfer functions and rendering intents libjxl's enums allow. */
enum
{
	LF_JXL_VALID_COLOUR_SPACES = ((UINT64_C(1) << 0) | (UINT64_C(1) << 1) | (UINT64_C(1) << 2) | (UINT64_C(1) << 3)),
	LF_JXL_VALID_WHITE_POINTS = ((UINT64_C(1) << 1) | (UINT64_C(1) << 2) | (UINT64_C(1) << 10) | (UINT64_C(1) << 11)),
	LF_JXL_VALID_PRIMARIES = ((UINT64_C(1) << 1) | (UINT64_C(1) << 2) | (UINT64_C(1) << 9) | (UINT64_C(1) << 11)),
	LF_JXL_VALID_TRANSFER_FUNCTIONS = ((UINT64_C(1) << 1) | (UINT64_C(1) << 2) | (UINT64_C(1) << 8) |
	                                   (UINT64_C(1) << 13) | (UINT64_C(1) << 16) | (UINT64_C(1) << 17) |
	                                   (UINT64_C(1) << 18)),
	LF_JXL_VALID_RENDERING_INTENTS = ((UINT64_C(1) << 0) | (UINT64_C(1) << 1) | (UINT64_C(1) << 2) |
	                                  (UINT64_C(1) << 3)),
	LF_JXL_VALID_EXTRA_CHANNELS = ((UINT64_C(1) << 0) | (UINT64_C(1) << 1) | (UINT64_C(1) << 2) | (UINT64_C(1) << 3) |
	                               (UINT64_C(1) << 4) | (UINT64_C(1) << 5) | (UINT64_C(1) << 6) | (UINT64_C(1) << 15) |
	                               (UINT64_C(1) << 16))
};

enum
{
	LF_JXL_COLOUR_SPACE_GREY = 1u,
	LF_JXL_COLOUR_SPACE_XYB = 2u,
	LF_JXL_COLOUR_SPACE_UNKNOWN = 3u,
	LF_JXL_EXTRA_CHANNEL_ALPHA = 0u,
	LF_JXL_EXTRA_CHANNEL_SPOT = 2u,
	LF_JXL_EXTRA_CHANNEL_CFA = 5u,
	LF_JXL_EXTRA_CHANNEL_UNKNOWN = 15u
};

/* What libjxl's JxlDecoderGetBasicInfo reports, and what reading the rest of the headers needs. */
typedef struct jxl_basic_info
{
	uint32_t width;
	uint32_t height;
	uint32_t orientation;
	uint32_t bits_per_sample;
	bool floating_point;
	bool grey;
	uint32_t alpha_bits;
	bool alpha_premultiplied;
	uint32_t extra_channels;
	bool xyb_encoded;
	bool want_icc;
	bool have_preview;
	bool have_animation;
	/* The colour the codestream describes, where it carries no ICC profile, by libjxl's enums: the white point and
	   primaries (2 for custom ones), and the transfer function - H.273's code points for both - or a gamma, when
	   transfer is 0. Defaults are sRGB's. */
	uint32_t white_point;
	uint32_t primaries;
	uint32_t transfer;
	double gamma;
	/* The tone mapping's intensity target: the nits the image's 1.0 stands for. */
	float intensity_target;
} jxl_basic_info;

static jxl_basic_info jxl_basic_info_default(void)
{
	jxl_basic_info info;

	memset(&info, 0, sizeof info);
	info.orientation = 1;
	info.bits_per_sample = 8;
	info.xyb_encoded = true;
	info.white_point = 1;
	info.primaries = 1;
	info.transfer = 13;
	info.intensity_target = 255.0f;
	return info;
}

/* libjxl's header bits read least significant first. A read past the end yields zero bits and is remembered, which is
   how a header too short to read tells itself from one that is wrong. */
typedef struct jxl_bit_reader
{
	const uint8_t* p;
	size_t len;
	uint64_t position;
} jxl_bit_reader;

static uint64_t jxl_bits_read(jxl_bit_reader* b, uint32_t count)
{
	uint64_t value = 0;
	uint32_t done = 0;

	while (done < count)
	{
		const uint64_t byte = b->position / 8;
		const uint32_t shift = (uint32_t)(b->position % 8);
		uint32_t take = count - done;

		if (take > 8u - shift)
		{
			take = 8u - shift;
		}

		if (byte < b->len)
		{
			value |= (uint64_t)((b->p[byte] >> shift) & ((1u << take) - 1u)) << done;
		}

		done += take;
		b->position += take;
	}

	return value;
}

static void jxl_bits_skip(jxl_bit_reader* b, uint64_t count)
{
	b->position = count > UINT64_MAX - b->position ? UINT64_MAX : b->position + count;
}

static bool jxl_bits_within(const jxl_bit_reader* b)
{
	return b->position <= (uint64_t)b->len * 8;
}

/* One of a U32 field's four distributions: a value, or a number of bits and an offset. */
typedef struct jxl_dist
{
	uint32_t value_or_offset;
	uint32_t bits;
	bool direct;
} jxl_dist;

static jxl_dist jxl_val(uint32_t value)
{
	jxl_dist d = {value, 0, true};
	return d;
}

static jxl_dist jxl_bits_offset(uint32_t bits, uint32_t offset)
{
	jxl_dist d = {offset, bits, false};
	return d;
}

static jxl_dist jxl_bits_only(uint32_t bits)
{
	jxl_dist d = {0, bits, false};
	return d;
}

/* The visitor libjxl's Bundle::Read applies, for the field encodings the headers use. A read that fails sets the state,
   and every later read is a no-op that yields zero: the position stays where the failure was, which is where the
   header's need is measured from. */
typedef struct jxl_fields
{
	jxl_bit_reader* bits;
	jxl_parse state;
	bool f16_failed;
} jxl_fields;

static void fields_invalid(jxl_fields* f)
{
	if (f->state == JXL_PARSE_OK)
	{
		f->state = JXL_PARSE_INVALID;
	}
}

static uint32_t fields_bits(jxl_fields* f, uint32_t count)
{
	uint32_t value;

	if (f->state != JXL_PARSE_OK)
	{
		return 0;
	}
	value = (uint32_t)jxl_bits_read(f->bits, count);
	if (!jxl_bits_within(f->bits))
	{
		f->state = JXL_PARSE_MORE;
	}
	return value;
}

static bool fields_flag(jxl_fields* f)
{
	return fields_bits(f, 1) == 1;
}

static uint32_t fields_u32(jxl_fields* f, jxl_dist d0, jxl_dist d1, jxl_dist d2, jxl_dist d3)
{
	const jxl_dist d[4] = {d0, d1, d2, d3};
	const uint32_t selector = fields_bits(f, 2);
	jxl_dist chosen;
	uint32_t extra;

	if (f->state != JXL_PARSE_OK)
	{
		return 0;
	}
	chosen = d[selector];
	if (chosen.direct)
	{
		return chosen.value_or_offset;
	}
	extra = fields_bits(f, chosen.bits);
	if (f->state != JXL_PARSE_OK)
	{
		return 0;
	}
	return extra + chosen.value_or_offset;
}

static uint64_t fields_u64(jxl_fields* f)
{
	const uint32_t selector = fields_bits(f, 2);
	uint64_t value;
	uint32_t shift;

	if (f->state != JXL_PARSE_OK || selector == 0)
	{
		return 0;
	}
	if (selector == 1)
	{
		return 1 + fields_bits(f, 4);
	}
	if (selector == 2)
	{
		return 17 + fields_bits(f, 8);
	}

	value = fields_bits(f, 12);
	shift = 12;

	while (fields_bits(f, 1) != 0)
	{
		if (f->state != JXL_PARSE_OK)
		{
			break;
		}
		if (shift == 60)
		{
			value |= (uint64_t)fields_bits(f, 4) << shift;
			break;
		}

		value |= (uint64_t)fields_bits(f, 8) << shift;
		shift += 8;
	}

	return value;
}

/* A half float. libjxl refuses infinity and NaN only once the whole bundle is read, and leaves the field at its default
   meanwhile. */
static float fields_f16(jxl_fields* f, float default_value)
{
	const uint32_t word = fields_bits(f, 16);
	const uint32_t sign = word >> 15;
	const uint32_t exponent = (word >> 10) & 0x1Fu;
	const uint32_t mantissa = word & 0x3FFu;
	float value;

	if (f->state != JXL_PARSE_OK)
	{
		return default_value;
	}

	if (exponent == 31)
	{
		f->f16_failed = true;
		return default_value;
	}

	if (exponent == 0)
	{
		value = (1.0f / 16384) * ((float)mantissa * (1.0f / 1024));
		return sign ? -value : value;
	}

	{
		const uint32_t bits32 = sign << 31 | (exponent + 112) << 23 | mantissa << 13;
		memcpy(&value, &bits32, sizeof value);
		return value;
	}
}

/* An enum, with the values libjxl knows for it. */
static uint32_t fields_enumeration(jxl_fields* f, uint64_t valid)
{
	const uint32_t value = fields_u32(f, jxl_val(0), jxl_val(1), jxl_bits_offset(4, 2), jxl_bits_offset(6, 18));

	if (f->state != JXL_PARSE_OK)
	{
		return 0;
	}
	if (value >= 64 || !((valid >> value) & 1u))
	{
		fields_invalid(f);
		return 0;
	}
	return value;
}

/* Bits libjxl reads and libfiles has no use for, such as a channel's name. */
static void fields_skip(jxl_fields* f, uint64_t count)
{
	if (f->state != JXL_PARSE_OK)
	{
		return;
	}
	jxl_bits_skip(f->bits, count);
	if (!jxl_bits_within(f->bits))
	{
		f->state = JXL_PARSE_MORE;
	}
}

/* The extension fields a bundle ends with: libjxl skips the ones it does not know. */
static void fields_extensions(jxl_fields* f)
{
	const uint64_t present = fields_u64(f);
	uint64_t total = 0;
	uint64_t remaining;

	if (f->state != JXL_PARSE_OK || present == 0)
	{
		return;
	}

	for (remaining = present; remaining != 0; remaining &= remaining - 1)
	{
		const uint64_t size = fields_u64(f);

		if (f->state != JXL_PARSE_OK)
		{
			return;
		}
		if (size > UINT64_MAX - total)
		{
			fields_invalid(f);
			return;
		}
		total += size;
	}

	fields_skip(f, total);
}

static uint32_t jxl_aspect_width(uint32_t ratio, uint32_t height)
{
	static const uint32_t ratios[7][2] = {{1, 1}, {12, 10}, {4, 3}, {3, 2}, {16, 9}, {5, 4}, {2, 1}};
	return (uint32_t)((uint64_t)height * ratios[ratio - 1][0] / ratios[ratio - 1][1]);
}

static void read_size_header(jxl_fields* f, uint32_t* width, uint32_t* height)
{
	const bool small = fields_flag(f);
	uint32_t ratio;

	if (small)
	{
		*height = (fields_bits(f, 5) + 1) * 8;
	}
	else
	{
		*height = fields_u32(f, jxl_bits_offset(9, 1), jxl_bits_offset(13, 1), jxl_bits_offset(18, 1),
		                     jxl_bits_offset(30, 1));
	}

	ratio = fields_bits(f, 3);

	if (ratio != 0)
	{
		*width = jxl_aspect_width(ratio, *height);
	}
	else if (small)
	{
		*width = (fields_bits(f, 5) + 1) * 8;
	}
	else
	{
		*width = fields_u32(f, jxl_bits_offset(9, 1), jxl_bits_offset(13, 1), jxl_bits_offset(18, 1),
		                    jxl_bits_offset(30, 1));
	}
}

static void read_preview_header(jxl_fields* f)
{
	const bool div8 = fields_flag(f);

	if (div8)
	{
		fields_u32(f, jxl_val(16), jxl_val(32), jxl_bits_offset(5, 1), jxl_bits_offset(9, 33));
	}
	else
	{
		fields_u32(f, jxl_bits_offset(6, 1), jxl_bits_offset(8, 65), jxl_bits_offset(10, 321),
		           jxl_bits_offset(12, 1345));
	}

	if (fields_bits(f, 3) == 0)
	{
		if (div8)
		{
			fields_u32(f, jxl_val(16), jxl_val(32), jxl_bits_offset(5, 1), jxl_bits_offset(9, 33));
		}
		else
		{
			fields_u32(f, jxl_bits_offset(6, 1), jxl_bits_offset(8, 65), jxl_bits_offset(10, 321),
			           jxl_bits_offset(12, 1345));
		}
	}
}

static void read_animation_header(jxl_fields* f)
{
	fields_u32(f, jxl_val(100), jxl_val(1000), jxl_bits_offset(10, 1), jxl_bits_offset(30, 1));
	fields_u32(f, jxl_val(1), jxl_val(1001), jxl_bits_offset(8, 1), jxl_bits_offset(10, 1));
	fields_u32(f, jxl_val(0), jxl_bits_only(3), jxl_bits_only(16), jxl_bits_only(32));
	fields_flag(f);
}

static void read_bit_depth(jxl_fields* f, uint32_t* bits_per_sample, bool* floating_point)
{
	uint32_t exponent;
	int32_t mantissa;

	*floating_point = fields_flag(f);

	if (!*floating_point)
	{
		*bits_per_sample = fields_u32(f, jxl_val(8), jxl_val(10), jxl_val(12), jxl_bits_offset(6, 1));
		if (*bits_per_sample > 31)
		{
			fields_invalid(f);
		}
		return;
	}

	*bits_per_sample = fields_u32(f, jxl_val(32), jxl_val(16), jxl_val(24), jxl_bits_offset(6, 1));
	exponent = fields_bits(f, 4) + 1;
	mantissa = (int32_t)*bits_per_sample - (int32_t)exponent - 1;

	if (exponent < 2 || exponent > 8 || mantissa < 2 || mantissa > 23)
	{
		fields_invalid(f);
	}
}

static void read_extra_channel(jxl_fields* f, jxl_basic_info* info, bool first_alpha)
{
	uint32_t type = LF_JXL_EXTRA_CHANNEL_ALPHA;
	uint32_t bits = 8;
	bool floating = false;
	bool premultiplied = false;

	if (!fields_flag(f))
	{
		uint32_t dim_shift;
		uint32_t name_length;

		type = fields_enumeration(f, LF_JXL_VALID_EXTRA_CHANNELS);
		read_bit_depth(f, &bits, &floating);

		dim_shift = fields_u32(f, jxl_val(0), jxl_val(3), jxl_val(4), jxl_bits_offset(3, 1));
		if (f->state != JXL_PARSE_OK)
		{
			return;
		}
		if ((1u << dim_shift) > 8)
		{
			fields_invalid(f);
			return;
		}

		name_length = fields_u32(f, jxl_val(0), jxl_bits_only(4), jxl_bits_offset(5, 16), jxl_bits_offset(10, 48));
		fields_skip(f, UINT64_C(8) * name_length);

		if (type == LF_JXL_EXTRA_CHANNEL_ALPHA)
		{
			premultiplied = fields_flag(f);
		}

		if (type == LF_JXL_EXTRA_CHANNEL_SPOT)
		{
			uint32_t i;
			for (i = 0; i < 4; ++i)
			{
				fields_f16(f, 0);
			}
		}

		if (type == LF_JXL_EXTRA_CHANNEL_CFA)
		{
			fields_u32(f, jxl_val(1), jxl_bits_only(2), jxl_bits_offset(4, 3), jxl_bits_offset(8, 19));
		}
		if (type == LF_JXL_EXTRA_CHANNEL_UNKNOWN)
		{
			fields_invalid(f);
		}
	}

	if (type == LF_JXL_EXTRA_CHANNEL_ALPHA && first_alpha)
	{
		info->alpha_bits = bits;
		info->alpha_premultiplied = premultiplied;
	}
}

/* A custom white point must make an ICC profile; its x and y are millionths. */
static void check_white_point(jxl_fields* f, int64_t x, int64_t y)
{
	const double wx = (double)x / 1000000.0;
	const double wy = (double)y / 1000000.0;
	if (wx < 0 || wx > 1 || wy <= 0 || wy > 1)
	{
		fields_invalid(f);
	}
}

static int64_t custom_xy(jxl_fields* f)
{
	const uint32_t packed = fields_u32(f, jxl_bits_only(19), jxl_bits_offset(19, 524288), jxl_bits_offset(20, 1048576),
	                                   jxl_bits_offset(21, 2097152));
	return (packed & 1u) ? -(int64_t)((packed + 1u) / 2) : (int64_t)(packed / 2);
}

static void read_colour_encoding(jxl_fields* f, jxl_basic_info* info)
{
	uint32_t space;
	uint32_t white_point;
	uint32_t intent;
	bool transfer_unknown = false;
	uint32_t i;

	if (fields_flag(f))
	{
		return;
	}

	info->want_icc = fields_flag(f);
	space = fields_enumeration(f, LF_JXL_VALID_COLOUR_SPACES);
	info->grey = space == LF_JXL_COLOUR_SPACE_GREY;

	if (info->want_icc)
	{
		return;
	}

	if (space != LF_JXL_COLOUR_SPACE_XYB)
	{
		white_point = fields_enumeration(f, LF_JXL_VALID_WHITE_POINTS);
		info->white_point = white_point;

		if (white_point == 2)
		{
			const int64_t x = custom_xy(f);
			const int64_t y = custom_xy(f);
			check_white_point(f, x, y);
		}
	}

	if (space != LF_JXL_COLOUR_SPACE_GREY && space != LF_JXL_COLOUR_SPACE_XYB)
	{
		info->primaries = fields_enumeration(f, LF_JXL_VALID_PRIMARIES);

		if (info->primaries == 2)
		{
			for (i = 0; i < 6; ++i)
			{
				custom_xy(f);
			}
		}
	}

	if (space != LF_JXL_COLOUR_SPACE_XYB)
	{
		if (fields_flag(f))
		{
			/* The gamma, in ten-millionths: from 1/8192 to 1. */
			const uint32_t gamma = fields_bits(f, 24);
			if (gamma > 10000000u || (uint64_t)gamma * 8192 < 10000000u)
			{
				fields_invalid(f);
				return;
			}
			info->transfer = 0;
			info->gamma = (double)gamma / 10000000.0;
		}
		else
		{
			info->transfer = fields_enumeration(f, LF_JXL_VALID_TRANSFER_FUNCTIONS);
			transfer_unknown = info->transfer == 2;
		}
	}

	intent = fields_enumeration(f, LF_JXL_VALID_RENDERING_INTENTS);

	if (f->state != JXL_PARSE_OK)
	{
		return;
	}
	if (space == LF_JXL_COLOUR_SPACE_UNKNOWN || transfer_unknown)
	{
		fields_invalid(f);
		return;
	}

	/* libjxl builds an ICC profile from these fields, and has one only for a perceptual XYB. */
	if (space == LF_JXL_COLOUR_SPACE_XYB && intent != 0)
	{
		fields_invalid(f);
	}
}

static void read_tone_mapping(jxl_fields* f, jxl_basic_info* info)
{
	float intensity_target;
	float min_nits;
	float linear_below;
	bool relative;

	if (fields_flag(f))
	{
		return;
	}

	intensity_target = fields_f16(f, 255.0f);
	if (intensity_target <= 0.0f)
	{
		fields_invalid(f);
		return;
	}
	info->intensity_target = intensity_target;

	min_nits = fields_f16(f, 0.0f);
	if (min_nits < 0.0f || min_nits > intensity_target)
	{
		fields_invalid(f);
		return;
	}

	relative = fields_flag(f);
	linear_below = fields_f16(f, 0.0f);
	if (linear_below < 0.0f || (relative && linear_below > 1.0f))
	{
		fields_invalid(f);
	}
}

/* Where the fields an orientation edit rewrites lie: bit positions after the codestream's signature. */
typedef struct jxl_metadata_sites
{
	uint64_t all_default;
	bool defaulted;
	uint64_t extra_fields;
	bool extra;
	uint64_t orientation;
	/* After the colour encoding: where the tone mapping is, when there are extra fields. */
	uint64_t colour_end;
} jxl_metadata_sites;

static void read_image_metadata(jxl_fields* f, jxl_basic_info* info, jxl_metadata_sites* sites)
{
	bool extra_fields;
	uint32_t i;

	if (sites != NULL)
	{
		sites->all_default = f->bits->position;
	}

	if (fields_flag(f))
	{
		if (sites != NULL)
		{
			sites->defaulted = true;
		}
		return;
	}

	if (sites != NULL)
	{
		sites->extra_fields = f->bits->position;
	}
	extra_fields = fields_flag(f);

	if (extra_fields)
	{
		if (sites != NULL)
		{
			sites->extra = true;
			sites->orientation = f->bits->position;
		}

		info->orientation = fields_bits(f, 3) + 1;

		if (fields_flag(f))
		{
			uint32_t width = 0;
			uint32_t height = 0;
			read_size_header(f, &width, &height);
		}

		info->have_preview = fields_flag(f);
		if (info->have_preview)
		{
			read_preview_header(f);
		}

		info->have_animation = fields_flag(f);
		if (info->have_animation)
		{
			read_animation_header(f);
		}
	}

	read_bit_depth(f, &info->bits_per_sample, &info->floating_point);
	fields_flag(f);

	info->extra_channels = fields_u32(f, jxl_val(0), jxl_val(1), jxl_bits_offset(4, 2), jxl_bits_offset(12, 1));

	/* Every alpha channel has at least one bit, so a nonzero depth marks the first found. */
	for (i = 0; i < info->extra_channels; ++i)
	{
		read_extra_channel(f, info, info->alpha_bits == 0);
	}

	info->xyb_encoded = fields_flag(f);
	read_colour_encoding(f, info);
	if (sites != NULL)
	{
		sites->colour_end = f->bits->position;
	}
	if (extra_fields)
	{
		read_tone_mapping(f, info);
	}
	fields_extensions(f);
}

static void read_transform_data(jxl_fields* f, bool xyb_encoded)
{
	uint32_t weights;
	uint32_t i;

	if (fields_flag(f))
	{
		return;
	}

	if (xyb_encoded && !fields_flag(f))
	{
		for (i = 0; i < 16; ++i)
		{
			fields_f16(f, 0);
		}
	}

	weights = fields_bits(f, 3);
	if (weights & 1u)
	{
		for (i = 0; i < 15; ++i)
		{
			fields_f16(f, 0);
		}
	}
	if (weights & 2u)
	{
		for (i = 0; i < 55; ++i)
		{
			fields_f16(f, 0);
		}
	}
	if (weights & 4u)
	{
		for (i = 0; i < 210; ++i)
		{
			fields_f16(f, 0);
		}
	}
}

/* The codestream's headers as libjxl reads them, and how far each part got. */
typedef struct jxl_header_read
{
	/* Everything up to the image's basic info: the size and the image metadata. */
	jxl_parse basic;
	/* Everything libjxl reads before it calls the codestream done for a caller that wants no pixels: the transform
	   data, and the colour profile's start. */
	jxl_parse all;
	jxl_basic_info info;
	/* While a status is more: the codestream bytes the read ran out at, which it needs to get any further. */
	uint64_t needed;
} jxl_header_read;

static jxl_header_read jxl_header_read_default(void)
{
	jxl_header_read r;

	memset(&r, 0, sizeof r);
	r.basic = JXL_PARSE_MORE;
	r.all = JXL_PARSE_MORE;
	r.info = jxl_basic_info_default();
	r.needed = 2;
	return r;
}

/* The bytes a header read needs: the ones its position has reached, rounded up, and the signature's two. */
static uint64_t jxl_needed(const jxl_bit_reader* bits)
{
	const uint64_t position = bits->position;
	const uint64_t bytes = position / 8 + (position % 8 != 0 ? 1 : 0);
	return (bytes < LF_JXL_MAX_HEADER_BYTES ? bytes : LF_JXL_MAX_HEADER_BYTES) + 2;
}

/* The codestream's headers as libjxl reads them from the bytes it has so far, the FF 0A signature first. libjxl decodes
   an embedded ICC profile here too; libfiles reads only its size, and takes the rest of it to be sound. */
static jxl_header_read read_headers(const uint8_t* data, size_t len)
{
	jxl_header_read result = jxl_header_read_default();
	jxl_bit_reader bits;
	jxl_fields size;
	jxl_fields metadata;
	jxl_fields transform;
	jxl_fields icc;

	if (len < 2)
	{
		return result;
	}

	if (data[0] != 0xFF || data[1] != 0x0A)
	{
		result.basic = JXL_PARSE_INVALID;
		return result;
	}

	memset(&bits, 0, sizeof bits);
	bits.p = data + 2;
	bits.len = len - 2;

	size.bits = &bits;
	size.state = JXL_PARSE_OK;
	size.f16_failed = false;
	read_size_header(&size, &result.info.width, &result.info.height);
	if (size.state == JXL_PARSE_MORE)
	{
		result.needed = jxl_needed(&bits);
		return result;
	}
	if (size.state == JXL_PARSE_INVALID)
	{
		result.basic = JXL_PARSE_INVALID;
		return result;
	}

	metadata.bits = &bits;
	metadata.state = JXL_PARSE_OK;
	metadata.f16_failed = false;
	read_image_metadata(&metadata, &result.info, NULL);
	if (metadata.state == JXL_PARSE_MORE)
	{
		result.needed = jxl_needed(&bits);
		return result;
	}
	if (metadata.state == JXL_PARSE_INVALID || metadata.f16_failed)
	{
		result.basic = JXL_PARSE_INVALID;
		return result;
	}

	result.basic = JXL_PARSE_OK;

	transform.bits = &bits;
	transform.state = JXL_PARSE_OK;
	transform.f16_failed = false;
	read_transform_data(&transform, result.info.xyb_encoded);
	if (transform.state == JXL_PARSE_MORE)
	{
		result.needed = jxl_needed(&bits);
		return result;
	}
	if (transform.state == JXL_PARSE_INVALID || transform.f16_failed)
	{
		result.all = JXL_PARSE_INVALID;
		return result;
	}

	if (result.info.want_icc)
	{
		uint64_t icc_size;

		icc.bits = &bits;
		icc.state = JXL_PARSE_OK;
		icc.f16_failed = false;
		icc_size = fields_u64(&icc);
		if (icc.state == JXL_PARSE_MORE)
		{
			result.needed = jxl_needed(&bits);
			return result;
		}
		if (icc.state == JXL_PARSE_INVALID || icc_size > LF_JXL_MAX_ICC_SIZE)
		{
			result.all = JXL_PARSE_INVALID;
			return result;
		}
	}
	else
	{
		/* libjxl then moves to the next byte, whose padding must be zero; bits past the end read as zero to it. */
		const uint32_t padding = (uint32_t)((8 - bits.position % 8) % 8);
		if (padding != 0 && jxl_bits_read(&bits, padding) != 0)
		{
			result.all = JXL_PARSE_INVALID;
			return result;
		}
	}

	result.all = JXL_PARSE_OK;
	return result;
}

static bool jxl_settled(const jxl_header_read* h)
{
	return h->basic == JXL_PARSE_INVALID || (h->basic == JXL_PARSE_OK && h->all != JXL_PARSE_MORE);
}

/* A read that cannot get further is refused, as libjxl refuses a header it cannot read. */
static void jxl_give_up(jxl_header_read* h)
{
	if (h->basic == JXL_PARSE_MORE)
	{
		h->basic = JXL_PARSE_INVALID;
	}
	else
	{
		h->all = JXL_PARSE_INVALID;
	}
}

/* A growing run of bytes in the arena: the codestream bytes the headers are read from. */
typedef struct jxl_buffer
{
	uint8_t* p;
	size_t len;
	size_t cap;
} jxl_buffer;

/* Extends the buffer by count bytes and returns where the new ones begin, or null when the arena refuses. */
static uint8_t* jxl_buffer_extend(dd_arena* arena, jxl_buffer* b, size_t count)
{
	const size_t need = b->len + count;
	uint8_t* at;

	if (need > b->cap)
	{
		const size_t cap = b->cap * 2 > need ? b->cap * 2 : need;
		uint8_t* grown = (uint8_t*)dd_arena_grow(arena, b->p, b->cap, cap, 1);

		if (grown == NULL)
		{
			return NULL;
		}
		b->p = grown;
		b->cap = cap;
	}
	at = b->p + b->len;
	b->len = need;
	return at;
}

/* One codestream part: a run of the file, held until its bytes are read. */
typedef struct jxl_part
{
	uint64_t offset;
	uint64_t size;
} jxl_part;

/* The codestream as libjxl assembles it from 'jxlc' or 'jxlp' boxes, read only as far as its headers need. A part is
   kept only until its bytes are read, and one with none is not kept, so what this holds does not grow with the number
   of parts. The parts are a ring: the first is read first. */
typedef struct jxl_codestream
{
	jxl_part* parts;
	size_t parts_cap;
	size_t parts_head;
	size_t parts_count;
	/* The bytes of the first part already read. */
	uint64_t part_read;
	jxl_buffer bytes;
	jxl_header_read last;
	uint64_t work;
} jxl_codestream;

static dd_status jxl_codestream_add(dd_arena* arena, jxl_codestream* s, uint64_t offset, uint64_t size)
{
	jxl_part* parts;
	size_t cap;
	size_t i;

	if (size == 0)
	{
		return DD_OK;
	}

	if (s->parts_count == s->parts_cap)
	{
		cap = s->parts_cap == 0 ? 4 : s->parts_cap * 2;
		parts = (jxl_part*)dd_arena_alloc_uninit(arena, cap * sizeof *parts, _Alignof(jxl_part));
		if (parts == NULL)
		{
			return DD_LIMIT;
		}
		for (i = 0; i < s->parts_count; ++i)
		{
			parts[i] = s->parts[(s->parts_head + i) % s->parts_cap];
		}
		s->parts = parts;
		s->parts_cap = cap;
		s->parts_head = 0;
	}

	s->parts[(s->parts_head + s->parts_count) % s->parts_cap].offset = offset;
	s->parts[(s->parts_head + s->parts_count) % s->parts_cap].size = size;
	++s->parts_count;
	return DD_OK;
}

/* Reads more of the first parts into the bytes: count bytes at most, and no more than the header bound holds. */
static dd_status jxl_codestream_read_more(lf_file* f, dd_arena* arena, jxl_codestream* s, uint64_t count)
{
	if (count > LF_JXL_MAX_HEADER_BYTES - s->bytes.len)
	{
		count = LF_JXL_MAX_HEADER_BYTES - s->bytes.len;
	}

	while (count > 0 && s->parts_count > 0)
	{
		const jxl_part p = s->parts[s->parts_head];
		uint64_t take = p.size - s->part_read;
		uint8_t* dst;

		if (take > count)
		{
			take = count;
		}
		dst = jxl_buffer_extend(arena, &s->bytes, (size_t)take);
		if (dst == NULL)
		{
			return DD_LIMIT;
		}
		lf_file_read(f, p.offset + s->part_read, lf_slice_u8_make(dst, (size_t)take));
		if (!lf_file_ok(f))
		{
			return f->failed;
		}

		s->part_read += take;
		count -= take;

		if (s->part_read == p.size)
		{
			s->parts_head = (s->parts_head + 1) % s->parts_cap;
			--s->parts_count;
			s->part_read = 0;
		}
	}
	return DD_OK;
}

/* libjxl reads the headers again as each part arrives. A read here is repeated only once there are the bytes the last
   one ran out at, and the reads together are bounded, so a header cut into many small parts costs no more than reading
   it whole a few times. */
static dd_status jxl_codestream_headers(lf_file* f, dd_arena* arena, jxl_codestream* s, jxl_header_read* out)
{
	uint64_t more;

	for (;;)
	{
		if (jxl_settled(&s->last))
		{
			*out = s->last;
			return DD_OK;
		}

		if (s->bytes.len >= s->last.needed)
		{
			s->work += s->bytes.len;

			if (s->work > LF_JXL_MAX_HEADER_WORK)
			{
				jxl_give_up(&s->last);
				*out = s->last;
				return DD_OK;
			}

			s->last = read_headers(s->bytes.p, s->bytes.len);
			if (jxl_settled(&s->last))
			{
				*out = s->last;
				return DD_OK;
			}
		}

		if (s->parts_count == 0)
		{
			*out = s->last;
			return DD_OK;
		}

		if (s->bytes.len >= LF_JXL_MAX_HEADER_BYTES)
		{
			jxl_give_up(&s->last);
			*out = s->last;
			return DD_OK;
		}

		more = LF_JXL_HEADER_READ_STEP;
		if (s->bytes.len > more)
		{
			more = s->bytes.len;
		}
		if (s->last.needed > s->bytes.len && s->last.needed - s->bytes.len > more)
		{
			more = s->last.needed - s->bytes.len;
		}
		{
			const dd_status status = jxl_codestream_read_more(f, arena, s, more);
			if (status != DD_OK)
			{
				return status;
			}
		}
	}
}

/* A metadata box whose contents are read, waiting for the decoder to move past it. */
typedef struct jxl_metadata_box
{
	bool has;
	bool is_exif;
	dd_view_u8 data;
	/* Compressed, with no decompressor to hand: left out. */
	bool unknown;
	lf_jxl_box_place place;
} jxl_metadata_box;

/* A codestream part a 'jxlp' box holds out of order, until its turn. */
typedef struct jxl_buffered_part
{
	uint32_t index;
	uint64_t offset;
	uint64_t size;
	bool last;
} jxl_buffered_part;

typedef struct jxl_buffered
{
	jxl_buffered_part* items;
	size_t count;
	size_t cap;
} jxl_buffered;

/* What the walk of a JPEG XL file found: its basic info, its boxes and the codestream's place, as the writer and the
   scan read them. */
typedef struct jxl_read
{
	bool container;
	bool has_info;
	jxl_basic_info info;
	bool has_exif;
	dd_view_u8 exif;
	bool has_xmp;
	dd_view_u8 xmp;
	/* The last packet box read was compressed, and could not be. */
	bool xmp_unknown;
	/* The decoder reached the end of the file without a fault. */
	bool complete;
	/* The most codestream parts held at once, waiting to be read or held out of order, which the tests check stays
	   small. */
	size_t peak_parts;
	/* Where the boxes the writer changes lie. */
	bool has_xmp_box;
	lf_jxl_box_place xmp_box;
	bool has_exif_box;
	lf_jxl_box_place exif_box;
	/* The last Exif box was compressed, and could not be read. */
	bool exif_unread;
	bool has_first_xmp_box;
	uint64_t first_xmp_box;
	bool has_first_exif_box;
	uint64_t first_exif_box;
	bool jpeg_reconstruction;
	bool has_codestream_box;
	uint64_t codestream_box;
	uint64_t codestream_data;
	uint64_t codestream_part;
	bool codestream_first;
	bool frame_index;
} jxl_read;

/* The box event: the pending metadata box is done, and what it holds is kept as the last of its kind. */
static void jxl_finish_box(jxl_read* out, jxl_metadata_box* pending)
{
	if (!pending->has)
	{
		return;
	}

	if (pending->is_exif)
	{
		if (!pending->unknown)
		{
			out->has_exif = true;
			out->exif = pending->data;
			out->has_exif_box = true;
			out->exif_box = pending->place;
		}
		out->exif_unread = pending->unknown;
	}
	else if (pending->unknown)
	{
		out->xmp_unknown = true;
		out->has_xmp_box = true;
		out->xmp_box = pending->place;
	}
	else
	{
		out->has_xmp = true;
		out->xmp = pending->data;
		out->xmp_unknown = false;
		out->has_xmp_box = true;
		out->xmp_box = pending->place;
	}

	pending->has = false;
}

static size_t jxl_buffered_find(const jxl_buffered* b, uint32_t index)
{
	size_t i;

	for (i = 0; i < b->count; ++i)
	{
		if (b->items[i].index == index)
		{
			return i;
		}
	}
	return b->count;
}

/* A copy of a run of the file in the arena, which the result keeps. */
static dd_view_u8 jxl_copy_bytes(lf_file* f, uint64_t offset, uint64_t length, dd_arena* arena)
{
	return lf_file_copy(f, offset, (size_t)length, arena);
}

static void jxl_buffered_remove(jxl_buffered* b, size_t i)
{
	b->items[i] = b->items[b->count - 1];
	--b->count;
}

static dd_status jxl_buffered_add(dd_arena* arena, jxl_buffered* b, uint32_t index, uint64_t offset, uint64_t size,
                                  bool last)
{
	if (b->count == b->cap)
	{
		const size_t cap = b->cap == 0 ? 4 : b->cap * 2;
		jxl_buffered_part* items = (jxl_buffered_part*)dd_arena_alloc_uninit(arena, cap * sizeof *items,
		                                                                     _Alignof(jxl_buffered_part));

		if (items == NULL)
		{
			return DD_LIMIT;
		}
		if (b->count != 0)
		{
			memcpy(items, b->items, b->count * sizeof *items);
		}
		b->items = items;
		b->cap = cap;
	}
	b->items[b->count].index = index;
	b->items[b->count].offset = offset;
	b->items[b->count].size = size;
	b->items[b->count].last = last;
	++b->count;
	return DD_OK;
}

/* Reads the file as libjxl decodes it for a caller that wants its basic info and every box, with the input closed at
   the end of the file. A box's contents count once the decoder moves past it: to the next box's header, or to the end
   with nothing wrong. Returns the failure of the file, or the malformed status of a signature that is not JPEG XL's,
   with its text in error_text. Otherwise what was read is in out, however far the walk got. */
static dd_status read_jxl(lf_file* f, dd_arena* arena, const lf_brotli_decompressor* brotli, jxl_read* out,
                          const char** error_text)
{
	const uint64_t file_size = f->size;
	jxl_metadata_box pending;
	jxl_codestream stream;
	jxl_buffered buffered;
	uint64_t pos = 0;
	uint64_t box_count = 0;
	uint32_t version = 0;
	uint32_t next_index = 0;
	bool last_codestream_seen = false;
	bool finished = false;
	size_t decompression_left = LF_MAX_JXL_DECOMPRESSED;
	dd_status status;

	memset(out, 0, sizeof *out);
	memset(&pending, 0, sizeof pending);
	memset(&stream, 0, sizeof stream);
	memset(&buffered, 0, sizeof buffered);
	stream.last = jxl_header_read_default();

	if (lf_file_u8(f, 0) == 0xFF && lf_file_u8(f, 1) == 0x0A)
	{
		jxl_codestream bare;
		jxl_header_read h;

		memset(&bare, 0, sizeof bare);
		bare.last = jxl_header_read_default();
		status = jxl_codestream_add(arena, &bare, 0, file_size);
		if (status != DD_OK)
		{
			return status;
		}
		status = jxl_codestream_headers(f, arena, &bare, &h);
		if (status != DD_OK)
		{
			return status;
		}
		if (h.basic == JXL_PARSE_OK)
		{
			out->has_info = true;
			out->info = h.info;
		}
		out->codestream_part = file_size;
		out->codestream_first = true;
		out->complete = true;
		return lf_file_ok(f) ? DD_OK : f->failed;
	}

	out->container = true;
	if (file_size < sizeof lf_jxl_container_signature)
	{
		*error_text = "invalid JPEG XL signature";
		return DD_MALFORMED;
	}
	{
		const dd_view_u8 head = lf_file_view(f, 0, sizeof lf_jxl_container_signature);
		if (!lf_file_ok(f))
		{
			return f->failed;
		}
		if (memcmp(head.p, lf_jxl_container_signature, sizeof lf_jxl_container_signature) != 0)
		{
			*error_text = "invalid JPEG XL signature";
			return DD_MALFORMED;
		}
	}

	for (;;)
	{
		uint64_t remaining;
		bool codestream_done;
		lf_box_header head;
		uint64_t box_size;
		uint32_t type;
		uint64_t header;
		uint32_t inner;
		bool unbounded;
		bool truncated;
		uint64_t end;
		uint64_t contents;
		uint64_t contents_size;
		uint64_t available;
		lf_jxl_box_place place;

		if (!lf_file_ok(f))
		{
			return f->failed;
		}

		if (pos == file_size)
		{
			/* libjxl stops at the end of the input; it fails there when the codestream is not done. */
			if (finished)
			{
				jxl_finish_box(out, &pending);
				out->complete = true;
			}
			return DD_OK;
		}

		remaining = file_size - pos;
		codestream_done = finished && last_codestream_seen;

		/* A second codestream or container after the first ends this one. */
		if (codestream_done && remaining >= 2 && lf_file_u8(f, pos) == 0xFF && lf_file_u8(f, pos + 1) == 0x0A)
		{
			jxl_finish_box(out, &pending);
			out->complete = true;
			return lf_file_ok(f) ? DD_OK : f->failed;
		}

		if (lf_read_box_header(f, pos, remaining, &head) != LF_HEADER_BOX)
		{
			return lf_file_ok(f) ? DD_OK : f->failed;
		}
		box_size = head.size;
		type = head.type;
		header = head.header;

		if (box_size > 0 && box_size < header)
		{
			return DD_OK;
		}
		if (box_size > UINT64_MAX - pos)
		{
			return DD_OK;
		}

		inner = type;

		if (type == LF_JXL_BOX_BROB)
		{
			if (remaining < header + 4)
			{
				return DD_OK;
			}
			inner = lf_file_be32(f, pos + header);
		}

		++box_count;

		if (codestream_done && type == LF_JXL_BOX_SIGNATURE)
		{
			jxl_finish_box(out, &pending);
			out->complete = true;
			return lf_file_ok(f) ? DD_OK : f->failed;
		}

		if ((box_count == 2) != (type == LF_JXL_BOX_FTYP))
		{
			return DD_OK;
		}
		if (type == LF_JXL_BOX_JXLC && last_codestream_seen)
		{
			return DD_OK;
		}

		/* The box event: the box before this one is done. */
		jxl_finish_box(out, &pending);

		unbounded = box_size == 0;
		truncated = !unbounded && box_size > remaining;
		end = unbounded || truncated ? file_size : pos + box_size;
		contents = pos + header;
		contents_size = unbounded ? 0 : box_size - header;
		available = end - contents;
		place.offset = pos;
		place.size = end - pos;
		place.header = (uint32_t)header;
		place.compressed = type == LF_JXL_BOX_BROB;

		/* libjxl gives back a JPEG from a 'jbrd' box as written, never from a compressed one. */
		if (type == LF_JXL_BOX_JBRD)
		{
			out->jpeg_reconstruction = true;
		}
		if (type == LF_JXL_BOX_JXLI)
		{
			out->frame_index = true;
		}

		if (type == LF_JXL_BOX_FTYP)
		{
			if (contents_size < 12 || available < 8)
			{
				return DD_OK;
			}
			if (lf_file_be32(f, contents) != LF_JXL_BRAND)
			{
				return DD_OK;
			}

			version = lf_file_be32(f, contents + 4);
			if (version > 1 || truncated)
			{
				return DD_OK;
			}

			pos = end;
			continue;
		}

		if (type == LF_JXL_BOX_JXLC || type == LF_JXL_BOX_JXLP)
		{
			const bool first_box = !out->has_codestream_box;
			uint64_t data = contents;

			if (first_box)
			{
				out->has_codestream_box = true;
				out->codestream_box = pos;
			}

			if (type == LF_JXL_BOX_JXLP)
			{
				uint32_t index;
				uint32_t counter;
				bool last;

				if (last_codestream_seen || available < 4)
				{
					return DD_OK;
				}
				if (!unbounded && contents_size < 4)
				{
					return DD_OK;
				}

				index = lf_file_be32(f, contents);
				counter = index & 0x7FFFFFFFu;
				last = (index & 0x80000000u) != 0;
				data = contents + 4;

				if (first_box)
				{
					out->codestream_data = data;
					out->codestream_part = end - data;
					out->codestream_first = counter == 0;
				}

				if (counter < next_index)
				{
					return DD_OK;
				}

				if (counter != next_index)
				{
					/* Out of order: version 1 files may, and libjxl holds the part until its turn. */
					if (version < 1 || buffered.count >= LF_JXL_MAX_BUFFERED_PARTS ||
					    jxl_buffered_find(&buffered, counter) != buffered.count)
					{
						return DD_OK;
					}
					if (unbounded || truncated)
					{
						return DD_OK;
					}

					status = jxl_buffered_add(arena, &buffered, counter, data, end - data, last);
					if (status != DD_OK)
					{
						return status;
					}
					if (stream.parts_count + buffered.count > out->peak_parts)
					{
						out->peak_parts = stream.parts_count + buffered.count;
					}

					pos = end;
					continue;
				}

				++next_index;
				if (last)
				{
					last_codestream_seen = true;
				}
			}
			else
			{
				last_codestream_seen = true;

				if (first_box)
				{
					out->codestream_data = data;
					out->codestream_part = end - data;
					out->codestream_first = true;
				}
			}

			if (!finished)
			{
				status = jxl_codestream_add(arena, &stream, data, end - data);
				if (status != DD_OK)
				{
					return status;
				}
				if (stream.parts_count + buffered.count > out->peak_parts)
				{
					out->peak_parts = stream.parts_count + buffered.count;
				}

				for (;;)
				{
					jxl_header_read h;
					size_t held;

					status = jxl_codestream_headers(f, arena, &stream, &h);
					if (status != DD_OK)
					{
						return status;
					}
					if (h.basic == JXL_PARSE_OK && !out->has_info)
					{
						out->has_info = true;
						out->info = h.info;
					}
					if (h.basic == JXL_PARSE_INVALID || h.all == JXL_PARSE_INVALID)
					{
						return DD_OK;
					}
					if (h.all == JXL_PARSE_OK)
					{
						finished = true;
						break;
					}

					/* The box is spent: the next part is one held back, or in the boxes to come. */
					if (unbounded || truncated)
					{
						return DD_OK;
					}

					held = jxl_buffered_find(&buffered, next_index);
					if (held == buffered.count)
					{
						break;
					}

					status = jxl_codestream_add(arena, &stream, buffered.items[held].offset, buffered.items[held].size);
					if (status != DD_OK)
					{
						return status;
					}
					if (buffered.items[held].last)
					{
						last_codestream_seen = true;
					}
					jxl_buffered_remove(&buffered, held);
					if (stream.parts_count + buffered.count > out->peak_parts)
					{
						out->peak_parts = stream.parts_count + buffered.count;
					}
					++next_index;
				}
			}

			if (finished && unbounded)
			{
				jxl_finish_box(out, &pending);
				out->complete = true;
				return lf_file_ok(f) ? DD_OK : f->failed;
			}

			if (truncated)
			{
				return DD_OK;
			}

			pos = end;
			continue;
		}

		/* Any other box is skipped; an Exif or XMP box is read as it goes past. */
		if (inner == LF_JXL_BOX_EXIF || inner == LF_JXL_BOX_XML)
		{
			const bool compressed = type == LF_JXL_BOX_BROB;
			uint64_t data;
			uint64_t data_size;
			dd_view_u8 bytes;

			if (truncated)
			{
				return DD_OK;
			}

			memset(&pending, 0, sizeof pending);
			pending.has = true;
			pending.is_exif = inner == LF_JXL_BOX_EXIF;
			pending.place = place;

			if (inner == LF_JXL_BOX_EXIF)
			{
				if (!out->has_first_exif_box)
				{
					out->has_first_exif_box = true;
					out->first_exif_box = pos;
				}
			}
			else if (!out->has_first_xmp_box)
			{
				out->has_first_xmp_box = true;
				out->first_xmp_box = pos;
			}

			if (compressed && !unbounded && contents_size < 4)
			{
				return DD_OK;
			}

			data = contents + (compressed ? 4 : 0);
			data_size = end - data;

			/* A box is given at most 16 MiB, and the boxes are read no further than one larger. */
			if (data_size > LF_JXL_MAX_METADATA_BLOCK)
			{
				return DD_OK;
			}

			if (!compressed)
			{
				pending.data = jxl_copy_bytes(f, data, data_size, arena);
				if (!lf_file_ok(f))
				{
					return f->failed;
				}
			}
			else if (brotli == NULL || brotli->decompress == NULL)
			{
				pending.unknown = true;
			}
			else
			{
				uint8_t box_type[4];
				const size_t limit = LF_JXL_MAX_METADATA_BLOCK < decompression_left ? LF_JXL_MAX_METADATA_BLOCK
				                                                                    : decompression_left;
				dd_view_u8 decompressed = {NULL, 0};
				bool ok;

				/* The scan's decompression spent, the boxes stop as at one too large to keep. */
				if (decompression_left == 0)
				{
					return DD_OK;
				}

				bytes = jxl_copy_bytes(f, data, data_size, arena);
				if (!lf_file_ok(f))
				{
					return f->failed;
				}

				lf_fourcc_text(inner, box_type);
				ok = brotli->decompress(brotli->ctx, bytes, lf_string_make(box_type, sizeof box_type), limit, arena,
				                        &decompressed);

				/* libjxl stops at a box it cannot decompress; libfiles stops too at one that would overspend the scan's
				   decompression. */
				if (!ok || decompressed.len > limit)
				{
					return DD_OK;
				}

				decompression_left -= decompressed.len;
				pending.data = decompressed;
			}
		}

		/* libjxl skips an unbounded box to the end of the input, and fails there when the codestream is not done. */
		if (unbounded)
		{
			if (finished)
			{
				jxl_finish_box(out, &pending);
				out->complete = true;
			}
			return lf_file_ok(f) ? DD_OK : f->failed;
		}

		if (truncated)
		{
			return DD_OK;
		}
		pos = end;
	}
}

/*@@JXL_PART_4@@*/

static const char* jxl_box_description(uint32_t type)
{
	switch (type)
	{
	case LF_JXL_BOX_SIGNATURE: return "JPEG XL signature";
	case LF_JXL_BOX_FTYP: return "file type";
	case LF_JXL_BOX_JXLL: return "codestream level";
	case LF_JXL_BOX_JXLC: return "codestream";
	case LF_JXL_BOX_JXLP: return "partial codestream";
	case LF_JXL_BOX_EXIF: return "Exif metadata";
	case LF_JXL_BOX_XML: return "XMP metadata";
	case LF_JXL_BOX_BROB: return "Brotli-compressed box";
	case LF_JXL_BOX_JUMB: return "JUMBF metadata";
	case LF_JXL_BOX_JBRD: return "JPEG reconstruction data";
	case LF_JXL_BOX_JXLI: return "frame index";
	default: break;
	}
	return "";
}

/* The colour a codestream describes, in the words the other formats' listings use. */
static dd_string jxl_colour_text(dd_arena* arena, const jxl_basic_info* info)
{
	char formatted[2 * LF_HDR_TEXT_MAX + 32];
	char primaries[LF_HDR_TEXT_MAX];
	char transfer[LF_HDR_TEXT_MAX];
	char gamma_text[64];
	const char* primaries_text = primaries;
	const char* transfer_text = transfer;
	const char* white = "";
	size_t n;

	/* libjxl's P3 primaries are Display P3's with a D65 white, DCI-P3's with DCI's. */
	if (info->grey)
	{
		primaries_text = "grey";
	}
	else if (info->primaries == 2)
	{
		primaries_text = "custom primaries";
	}
	else
	{
		n = lf_colour_primaries_text(info->primaries == 11 ? (info->white_point == 1 ? 12 : 11)
		                                                   : (uint32_t)info->primaries,
		                             lf_slice_u8_make((uint8_t*)primaries, sizeof primaries));
		primaries[n < sizeof primaries ? n : sizeof primaries - 1] = '\0';
	}

	if (info->transfer == 0)
	{
		snprintf(gamma_text, sizeof gamma_text, "gamma %.2f transfer", 1.0 / info->gamma);
		transfer_text = gamma_text;
	}
	else
	{
		n = lf_transfer_text((uint32_t)info->transfer, lf_slice_u8_make((uint8_t*)transfer, sizeof transfer));
		transfer[n < sizeof transfer ? n : sizeof transfer - 1] = '\0';
	}

	if (info->white_point == 2)
	{
		white = ", custom white point";
	}
	else if (info->white_point == 10)
	{
		white = ", white point E";
	}
	else if (info->white_point == 11 && info->primaries != 11)
	{
		white = ", DCI white point";
	}

	snprintf(formatted, sizeof formatted, "%s, %s%s", primaries_text, transfer_text, white);
	return dd_arena_string(arena, dd_string_cstr(formatted));
}

/* A box inventory and the codestream's header fields. The boxes are walked by their headers alone, to the first that
   does not fit the file. */
static dd_status jxl_structure(lf_file* f, dd_arena* arena, const jxl_read* read, lf_rows_draft* rows)
{
	const uint64_t file_size = f->size;
	const dd_string none = dd_string_make(NULL, 0);
	char formatted[256];
	uint64_t offset = 0;
	size_t listed;

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Summary"), (dd_string)DD_STR("jxl.summary"), true);
	snprintf(formatted, sizeof formatted, "%" PRIu64 " bytes", file_size);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("File size"),
	                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Container"),
	                      read->container ? (dd_string)DD_STR("ISO base media boxes")
	                                      : (dd_string)DD_STR("none, a bare codestream"),
	                      none, none);

	if (read->has_info)
	{
		const jxl_basic_info* info = &read->info;
		lf_hdr_transfer transfer_class;

		snprintf(formatted, sizeof formatted, "%" PRIu32 " x %" PRIu32, info->width, info->height);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Dimensions"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
		snprintf(formatted, sizeof formatted, "%" PRIu32, info->orientation);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Orientation"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
		if (info->floating_point)
		{
			snprintf(formatted, sizeof formatted, "%" PRIu32 ", floating point", info->bits_per_sample);
		}
		else
		{
			snprintf(formatted, sizeof formatted, "%" PRIu32, info->bits_per_sample);
		}
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Bits per sample"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Colour channels"),
		                      info->grey ? (dd_string)DD_STR("1, grey") : (dd_string)DD_STR("3"), none, none);
		if (info->alpha_bits != 0)
		{
			snprintf(formatted, sizeof formatted, "%" PRIu32 " bits%s", info->alpha_bits,
			         info->alpha_premultiplied ? ", premultiplied" : "");
		}
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Alpha channel"),
		                      info->alpha_bits == 0 ? (dd_string)DD_STR("none")
		                                            : dd_arena_string(arena, dd_string_cstr(formatted)),
		                      none, none);

		if (info->extra_channels > 0)
		{
			snprintf(formatted, sizeof formatted, "%" PRIu32, info->extra_channels);
			lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Extra channels"),
			                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
		}

		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Colour profile"),
		                      info->want_icc ? (dd_string)DD_STR("ICC, in the codestream")
		                                     : (dd_string)DD_STR("described by the codestream"),
		                      none, none);
		if (!info->want_icc)
		{
			lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Colour"), jxl_colour_text(arena, info), none, none);
		}

		if (info->intensity_target != 255.0f || lf_hdr_transfer_of((uint32_t)info->transfer, &transfer_class))
		{
			char nits[LF_HDR_TEXT_MAX];
			const size_t n = lf_nits_text((double)info->intensity_target,
			                              lf_slice_u8_make((uint8_t*)nits, sizeof nits));
			lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Intensity target"),
			                      dd_arena_string(arena, lf_string_make((const uint8_t*)nits,
			                                                            n < sizeof nits ? n : sizeof nits)),
			                      none, none);
		}

		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Coding"),
		                      info->xyb_encoded ? (dd_string)DD_STR("XYB (lossy)")
		                                        : (dd_string)DD_STR("original colour space"),
		                      none, none);
		if (info->have_preview)
		{
			lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Preview"), (dd_string)DD_STR("present"), none, none);
		}
		if (info->have_animation)
		{
			lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Animation"), (dd_string)DD_STR("present"), none,
			                      none);
		}
	}

	if (!read->container)
	{
		lf_rows_finish_sections(arena, rows);
		return lf_file_ok(f) ? DD_OK : f->failed;
	}

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Boxes"), (dd_string)DD_STR("jxl.boxes"), false);

	for (listed = 0; listed < LF_JXL_MAX_LISTED_BOXES && file_size - offset >= 8; ++listed)
	{
		lf_box_header head;
		uint64_t size;
		uint32_t type;
		uint64_t header;
		uint8_t name_bytes[4];
		uint8_t inner_bytes[4];
		size_t name_len;
		const char* description;
		dd_string description_text = dd_string_make(NULL, 0);
		lf_row_draft* row;

		if (lf_read_box_header(f, offset, file_size - offset, &head) != LF_HEADER_BOX)
		{
			break;
		}
		size = head.size;
		type = head.type;
		header = head.header;

		if (size == 0)
		{
			size = file_size - offset;
		}
		if (size < header || size > file_size - offset)
		{
			break;
		}

		lf_fourcc_text(type, name_bytes);
		for (name_len = 0; name_len < 4 && name_bytes[name_len] != 0; ++name_len)
		{
		}
		description = jxl_box_description(type);

		if (type == LF_JXL_BOX_BROB && size >= header + 4)
		{
			const uint32_t inner = lf_file_be32(f, offset + header);
			size_t inner_len;
			lf_fourcc_text(inner, inner_bytes);
			for (inner_len = 0; inner_len < 4 && inner_bytes[inner_len] != 0; ++inner_len)
			{
			}
			snprintf(formatted, sizeof formatted, "Brotli-compressed %.*s", (int)inner_len, (const char*)inner_bytes);
			description_text = dd_arena_string(arena, dd_string_cstr(formatted));
		}
		else if (type == LF_JXL_BOX_JXLL && size > header)
		{
			snprintf(formatted, sizeof formatted, "codestream level %" PRIu8, lf_file_u8(f, offset + header));
			description_text = dd_arena_string(arena, dd_string_cstr(formatted));
		}
		else if (type == LF_JXL_BOX_JXLP && size >= header + 4)
		{
			const uint32_t index = lf_file_be32(f, offset + header);
			snprintf(formatted, sizeof formatted, "partial codestream %" PRIu32 "%s", index & 0x7FFFFFFFu,
			         (index & 0x80000000u) ? ", the last" : "");
			description_text = dd_arena_string(arena, dd_string_cstr(formatted));
		}

		if (description_text.len == 0 && description[0] != '\0')
		{
			description_text = dd_string_cstr(description);
		}

		{
			snprintf(formatted, sizeof formatted, "offset %" PRIu64 ", %" PRIu64 " bytes", offset, size);
			dd_string value = dd_arena_string(arena, dd_string_cstr(formatted));
			if (description_text.len != 0)
			{
				snprintf(formatted, sizeof formatted, "%.*s, %.*s", (int)description_text.len,
				         (const char*)description_text.p, (int)value.len, (const char*)value.p);
				value = dd_arena_string(arena, dd_string_cstr(formatted));
			}
			row = lf_rows_add(arena, rows, lf_string_make(name_bytes, name_len), value);
			if (row != NULL)
			{
				row->depth = 1;
				snprintf(formatted, sizeof formatted, "jxl.box.%" PRIu64, offset);
				row->id = dd_arena_string(arena, dd_string_cstr(formatted));
			}
		}

		if (!lf_file_ok(f))
		{
			return f->failed;
		}
		offset += size;
	}

	lf_rows_finish_sections(arena, rows);
	return lf_file_ok(f) ? DD_OK : f->failed;
}

/* Where a metadata box's part lies: in its payload as stored, or Brotli-compressed in a 'brob' box. bytes lies inside
   data, the box's content as the read gives it. */
static void jxl_locate(lf_scan_draft* out, lf_part part, const lf_jxl_box_place* box, dd_view_u8 data, dd_view_u8 bytes)
{
	const uint64_t payload = box->offset + box->header;
	const uint64_t skip = bytes.p != NULL && data.p != NULL ? (uint64_t)((uintptr_t)bytes.p - (uintptr_t)data.p) : 0;

	if (box->compressed)
	{
		lf_scan_locate(out, part, payload, box->size > box->header ? box->size - box->header : 0, LF_PART_BROTLI, 1);
	}
	else
	{
		lf_scan_locate_stored(out, part, payload + skip, bytes.len);
	}
}

dd_status lf_scan_jxl(lf_scan_context* context)
{
	lf_file* f = context->file;
	dd_arena* arena = context->scratch;
	lf_scan_draft* out = context->out;
	const lf_brotli_decompressor* brotli = context->limits->brotli.decompress != NULL
	                                           ? &context->limits->brotli
	                                           : lf_default_brotli_decompressor();
	jxl_read read;
	const char* error_text = NULL;
	dd_status status;

	status = read_jxl(f, arena, brotli, &read, &error_text);
	if (status != DD_OK)
	{
		if (status == DD_MALFORMED)
		{
			out->error_text = dd_string_cstr(error_text);
		}
		return status;
	}

	if (read.has_info)
	{
		/* The size as stored and the orientation apart, as libjxl reports them when told to keep the orientation. */
		out->width = read.info.width;
		out->height = read.info.height;
		out->has_orientation = true;
		out->orientation = (uint16_t)read.info.orientation;
		out->pixel_format = read.info.grey             ? (dd_string)DD_STR("grayscale")
		                    : read.info.alpha_bits > 0 ? (dd_string)DD_STR("rgba")
		                                               : (dd_string)DD_STR("rgb");
		out->picture.chroma = read.info.grey ? LF_CHROMA_FORMAT_GRAY : LF_CHROMA_FORMAT_RGB;
		out->picture.bit_depth = read.info.bits_per_sample;
		out->picture.alpha = read.info.alpha_bits > 0 ? 1u : 0u;
		out->animated = read.info.have_animation;
	}

	if (read.has_exif)
	{
		out->exif = lf_strip_exif_offset(read.exif);
		jxl_locate(out, LF_PART_EXIF, &read.exif_box, read.exif, out->exif);
	}

	if (read.has_xmp)
	{
		out->xmp = read.xmp;
		jxl_locate(out, LF_PART_XMP, &read.xmp_box, read.xmp, read.xmp);
	}
	if (context->intent == LF_SCAN_INTENT_INSPECT)
	{
		status = jxl_structure(f, arena, &read, &out->structure);
		if (status != DD_OK)
		{
			return status;
		}
	}

	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	if (arena->failed)
	{
		return DD_LIMIT;
	}
	out->success = read.has_info;
	return DD_OK;
}

dd_status lf_jxl_packet(lf_file* f, dd_arena* scratch, const lf_brotli_decompressor* brotli, dd_view_u8* packet,
                        bool* readable)
{
	jxl_read read;
	const char* error_text = NULL;
	dd_status status;

	*packet = lf_view_u8_make(NULL, 0);
	*readable = false;

	status = read_jxl(f, scratch, brotli, &read, &error_text);
	if (status != DD_OK)
	{
		return status;
	}
	if (!read.complete || read.xmp_unknown)
	{
		return DD_OK;
	}

	if (read.has_xmp)
	{
		*packet = read.xmp;
	}
	*readable = true;
	return DD_OK;
}

dd_status lf_read_jxl_layout(lf_file* f, dd_arena* scratch, const lf_brotli_decompressor* brotli, lf_jxl_layout* out)
{
	jxl_read read;
	const char* error_text = NULL;
	dd_status status;

	memset(out, 0, sizeof *out);
	status = read_jxl(f, scratch, brotli, &read, &error_text);
	if (status != DD_OK)
	{
		return status;
	}

	out->whole = read.complete && read.has_info;
	out->container = read.container;
	out->has_xmp_box = read.has_xmp_box;
	out->xmp_box = read.xmp_box;
	if (!read.xmp_unknown)
	{
		out->has_xmp = read.has_xmp;
		out->xmp = read.xmp;
	}
	out->has_exif_box = read.has_exif_box;
	out->exif_box = read.exif_box;
	out->exif = read.has_exif ? read.exif : lf_view_u8_make(NULL, 0);
	out->exif_unread = read.exif_unread;
	out->has_first_xmp_box = read.has_first_xmp_box;
	out->first_xmp_box = read.first_xmp_box;
	out->has_first_exif_box = read.has_first_exif_box;
	out->first_exif_box = read.first_exif_box;
	out->jpeg_reconstruction = read.jpeg_reconstruction;
	out->codestream_box = read.has_codestream_box ? read.codestream_box : 0;
	out->codestream_data = read.codestream_data;
	out->codestream_part = read.codestream_part;
	out->codestream_first = read.codestream_first;
	out->frame_index = read.frame_index;
	return DD_OK;
}

size_t lf_jxl_parts_held(lf_file* f, dd_arena* scratch)
{
	jxl_read read;
	const char* error_text = NULL;

	if (read_jxl(f, scratch, NULL, &read, &error_text) != DD_OK)
	{
		return 0;
	}
	return read.peak_parts;
}

/* The bits of the codestream's header writes, least significant first, for an orientation edit. */
typedef struct jxl_bit_writer
{
	dd_arena* arena;
	jxl_buffer out;
	uint64_t written;
	bool failed;
} jxl_bit_writer;

static void jxl_put_bits(jxl_bit_writer* w, uint64_t value, uint32_t count)
{
	uint32_t i;

	for (i = 0; i < count; ++i)
	{
		if (w->written % 8 == 0)
		{
			uint8_t* at = jxl_buffer_extend(w->arena, &w->out, 1);
			if (at == NULL)
			{
				w->failed = true;
				return;
			}
			*at = 0;
		}
		w->out.p[w->out.len - 1] = (uint8_t)(w->out.p[w->out.len - 1] | ((value >> i) & 1u) << (w->written % 8));
		++w->written;
	}
}

/* The bit at index i of the codestream's body, which begins after its two signature bytes. */
static uint64_t jxl_body_bit(dd_view_u8 codestream, uint64_t i)
{
	return (uint64_t)(((uint32_t)codestream.p[2 + i / 8] >> (uint32_t)(i % 8)) & 1u);
}

bool lf_jxl_orientation_edit(dd_view_u8 codestream, uint32_t orientation, dd_arena* arena, lf_jxl_header_edit* out)
{
	jxl_bit_reader bits;
	jxl_fields size;
	jxl_fields metadata;
	jxl_metadata_sites at;
	jxl_basic_info info;
	uint32_t value;
	uint64_t resume = 0;
	jxl_bit_writer w;
	uint64_t i;

	memset(out, 0, sizeof *out);
	if (orientation < 1 || orientation > 8)
	{
		return false;
	}
	if (codestream.len < 2 || codestream.p[0] != 0xFF || codestream.p[1] != 0x0A)
	{
		return false;
	}

	memset(&bits, 0, sizeof bits);
	bits.p = codestream.p + 2;
	bits.len = codestream.len - 2;
	memset(&at, 0, sizeof at);
	info = jxl_basic_info_default();

	size.bits = &bits;
	size.state = JXL_PARSE_OK;
	size.f16_failed = false;
	read_size_header(&size, &info.width, &info.height);
	if (size.state != JXL_PARSE_OK)
	{
		return false;
	}

	metadata.bits = &bits;
	metadata.state = JXL_PARSE_OK;
	metadata.f16_failed = false;
	read_image_metadata(&metadata, &info, &at);
	if (metadata.state != JXL_PARSE_OK || metadata.f16_failed)
	{
		return false;
	}

	value = orientation - 1;
	/* A header without the extra fields has the default orientation, 1, already. */
	if (!at.extra && value == 0)
	{
		return true;
	}

	memset(&w, 0, sizeof w);
	w.arena = arena;
	{
		uint8_t* head = jxl_buffer_extend(arena, &w.out, 2);
		if (head == NULL)
		{
			return false;
		}
		head[0] = codestream.p[0];
		head[1] = codestream.p[1];
	}

	/* Where the bits after the edit resume. */
	if (at.extra)
	{
		for (i = 0; i < at.orientation; ++i)
		{
			jxl_put_bits(&w, jxl_body_bit(codestream, i), 1);
		}
		jxl_put_bits(&w, value, 3);
		resume = at.orientation + 3;
	}
	else if (!at.defaulted)
	{
		/* The extra fields: the orientation, and no intrinsic size, preview or animation. With them comes the tone
		   mapping, written out at its defaults - 255 nits, 0, not relative, 0 - which makes 56 bits added. */
		for (i = 0; i < at.extra_fields; ++i)
		{
			jxl_put_bits(&w, jxl_body_bit(codestream, i), 1);
		}
		jxl_put_bits(&w, 1, 1);
		jxl_put_bits(&w, value, 3);
		jxl_put_bits(&w, 0, 3);
		for (i = at.extra_fields + 1; i < at.colour_end; ++i)
		{
			jxl_put_bits(&w, jxl_body_bit(codestream, i), 1);
		}
		jxl_put_bits(&w, 0, 1);
		jxl_put_bits(&w, 0x5BF8, 16);
		jxl_put_bits(&w, 0, 16);
		jxl_put_bits(&w, 0, 1);
		jxl_put_bits(&w, 0, 16);
		resume = at.colour_end;
	}
	else
	{
		/* What all_default stood for, written out with the extra fields: 8 bits a sample - in the field's widest form -
		   16-bit buffers, no extra channels, XYB, sRGB, the default tone mapping and no extensions, which makes 24 bits
		   added. */
		for (i = 0; i < at.all_default; ++i)
		{
			jxl_put_bits(&w, jxl_body_bit(codestream, i), 1);
		}
		jxl_put_bits(&w, 0, 1);
		jxl_put_bits(&w, 1, 1);
		jxl_put_bits(&w, value, 3);
		jxl_put_bits(&w, 0, 3);
		jxl_put_bits(&w, 0, 1);
		jxl_put_bits(&w, 3, 2);
		jxl_put_bits(&w, 7, 6);
		jxl_put_bits(&w, 1, 1);
		jxl_put_bits(&w, 0, 2);
		jxl_put_bits(&w, 1, 1);
		jxl_put_bits(&w, 1, 1);
		jxl_put_bits(&w, 1, 1);
		jxl_put_bits(&w, 0, 2);
		resume = at.all_default + 1;
	}

	if (w.failed)
	{
		return false;
	}

	/* What is added is whole bytes, so the original's bits run on until both reach a byte boundary. */
	while (w.written % 8 != 0)
	{
		if (resume >= (uint64_t)bits.len * 8)
		{
			return false;
		}
		jxl_put_bits(&w, jxl_body_bit(codestream, resume), 1);
		++resume;
		if (w.failed)
		{
			return false;
		}
	}

	if (resume % 8 != 0)
	{
		return false;
	}

	out->replaced = 2 + (size_t)(resume / 8);
	out->bytes = lf_view_u8_make(w.out.p, w.out.len);
	return true;
}
