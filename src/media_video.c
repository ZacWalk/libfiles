// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The video codec headers the media scanners read - H.264 and HEVC parameter sets and the
// records MP4 keeps them in, AV1 sequence headers, VP8 and VP9 frame headers and the VP codec record,
// MPEG-4 Part 2, MPEG-1, MPEG-2 and VC-1 sequence headers, Motion JPEG frames, Theora and DV - and the
// Annex B byte stream H.264 and HEVC travel in. Each is read as its specification lays it out, for
// what it says of the picture: size, sampling, depth, colour, pixel shape, rate and profile. Profile
// names, and the few values a header implies rather than states, are FFmpeg's.

#include "media_internal.h"
#include "scan_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* A parameter set is a few hundred bytes; this bounds only the copy that removes emulation prevention from what a
   caller hands over. */
static const size_t max_parameter_set = (size_t)64 * 1024;

static const uint64_t max_edge = LF_MAX_IMAGE_DIMENSION;

static bool valid_size(uint64_t width, uint64_t height)
{
	return width > 0 && height > 0 && width <= max_edge && height <= max_edge;
}

static void set_size(lf_video_header* h, uint64_t width, uint64_t height)
{
	h->width = (uint32_t)width;
	h->height = (uint32_t)height;
}

static uint32_t gcd_u32(uint32_t a, uint32_t b)
{
	while (b != 0)
	{
		const uint32_t t = a % b;
		a = b;
		b = t;
	}
	return a;
}

/* Kept only when both terms are stated. */
static void set_pixel_aspect(lf_video_header* h, uint32_t width, uint32_t height)
{
	uint32_t divisor;

	if (width == 0 || height == 0)
	{
		return;
	}

	divisor = gcd_u32(width, height);
	h->pixel_aspect_width = width / divisor;
	h->pixel_aspect_height = height / divisor;
}

/* H.273 code points as FFmpeg keeps them: a reserved or unassigned value says nothing. */
static void set_colour(lf_video_header* h, uint32_t primaries, uint32_t transfer, uint32_t matrix)
{
	h->color_primaries = (uint8_t)(primaries == 1 || (primaries >= 4 && primaries <= 12) || primaries == 22 ? primaries
	                                                                                                        : 2);
	h->transfer = (uint8_t)(transfer == 1 || (transfer >= 4 && transfer <= 18) ? transfer : 2);
	h->matrix = (uint8_t)(matrix <= 17 && matrix != 3 ? matrix : 2);
}

/* 4:4:4 coded with the identity matrix is G, B and R planes, and decoders deliver it as RGB. */
static void rgb_if_identity(lf_video_header* h)
{
	if (h->chroma == LF_CHROMA_FORMAT_YUV444 && h->matrix == 0)
	{
		h->chroma = LF_CHROMA_FORMAT_RGB;
	}
}

/* chroma_format_idc of H.264 and HEVC. Separate colour planes are 4:4:4 too. */
static uint32_t chroma_from_idc(uint32_t idc)
{
	switch (idc)
	{
	case 0: return LF_CHROMA_FORMAT_GRAY;
	case 1: return LF_CHROMA_FORMAT_YUV420;
	case 2: return LF_CHROMA_FORMAT_YUV422;
	default: return LF_CHROMA_FORMAT_YUV444;
	}
}

/* A profile as the codec's specification names it, in the arena the header's text lives in. An empty name is none. */
static void set_profile(dd_arena* arena, dd_string* profile, const char* name)
{
	if (name != NULL && name[0] != '\0')
	{
		*profile = dd_arena_string(arena, dd_string_cstr(name));
	}
}

/* "Profile 2": a profile the specification gives only a number. */
static void set_numbered_profile(dd_arena* arena, dd_string* profile, uint32_t number)
{
	char text[32];
	const int n = snprintf(text, sizeof text, "Profile %" PRIu32, number);
	*profile = dd_arena_string(arena, dd_string_make((const uint8_t*)text, n < 0 ? 0 : (size_t)n));
}

static lf_bit_reader bits_of(dd_view_u8 data)
{
	lf_bit_reader b;
	b.data = data;
	b.position = 0;
	b.overrun = false;
	return b;
}

/* Where the next 00 00 01 prefix starts, at or after from; the size when none does. */
static size_t find_start_code(dd_view_u8 data, size_t from)
{
	for (; from + 3 <= data.len; ++from)
	{
		if (data.p[from] == 0 && data.p[from + 1] == 0 && data.p[from + 2] == 1)
		{
			return from;
		}
	}

	return data.len;
}

/* The payload of a NAL unit with the emulation prevention bytes taken out, in arena. */
static dd_view_u8 unescape(dd_arena* arena, dd_view_u8 payload)
{
	dd_view_u8 out = {NULL, 0};
	const size_t n = payload.len < max_parameter_set ? payload.len : max_parameter_set;
	uint8_t* bytes;
	size_t len = 0;
	uint32_t zeros = 0;
	size_t i;

	bytes = (uint8_t*)dd_arena_alloc_uninit(arena, n, 1);
	if (bytes == NULL)
	{
		return out;
	}

	for (i = 0; i < n; ++i)
	{
		const uint8_t c = payload.p[i];

		if (zeros >= 2 && c == 3)
		{
			zeros = 0;
			continue;
		}

		bytes[len++] = c;
		zeros = c == 0 ? zeros + 1 : 0;
	}

	out.p = bytes;
	out.len = len;
	return out;
}

/* Table E-1, which both codecs share: the pixel shapes aspect_ratio_idc names. */
static const uint8_t sample_aspects[17][2] = {
	{0, 0},   {1, 1},   {12, 11}, {10, 11}, {16, 11},  {40, 33}, {24, 11}, {20, 11}, {32, 11},
	{80, 33}, {18, 11}, {15, 11}, {64, 33}, {160, 99}, {4, 3},   {3, 2},   {2, 1},
};

static const uint32_t extended_sar = 255;

/* The start of the VUI both codecs share: the pixel shape, the video signal type and the chroma location. Each part is
   kept only when it is read whole. */
static void read_vui_start(lf_bit_reader* b, lf_video_header* h)
{
	if (lf_bits_flag(b))
	{
		const uint32_t idc = lf_bits_u(b, 8);
		uint32_t width = 0;
		uint32_t height = 0;

		if (idc == extended_sar)
		{
			width = lf_bits_u(b, 16);
			height = lf_bits_u(b, 16);
		}
		else if (idc < sizeof sample_aspects / sizeof sample_aspects[0])
		{
			width = sample_aspects[idc][0];
			height = sample_aspects[idc][1];
		}

		if (!b->overrun)
		{
			set_pixel_aspect(h, width, height);
		}
	}

	/* overscan_info_present_flag, and overscan_appropriate_flag. */
	if (lf_bits_flag(b))
	{
		lf_bits_skip(b, 1);
	}

	/* video_signal_type_present_flag: video_format, the range, then the colour description. */
	if (lf_bits_flag(b))
	{
		bool full_range;
		uint32_t primaries = 2;
		uint32_t transfer = 2;
		uint32_t matrix = 2;

		lf_bits_skip(b, 3);
		full_range = lf_bits_flag(b);

		if (lf_bits_flag(b))
		{
			primaries = lf_bits_u(b, 8);
			transfer = lf_bits_u(b, 8);
			matrix = lf_bits_u(b, 8);
		}

		if (!b->overrun)
		{
			h->full_range = full_range;
			set_colour(h, primaries, transfer, matrix);
		}
	}

	/* chroma_loc_info_present_flag, and the location in each field. */
	if (lf_bits_flag(b))
	{
		lf_bits_ue(b);
		lf_bits_ue(b);
	}
}

/* The profiles whose SPS states its chroma format, depths and scaling matrices; 144 is the High 4:4:4 profile the 2007
   edition replaced with 244. */
static const uint32_t h264_high_profiles[] = {100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135, 144};

static const char* h264_profile(uint32_t idc, uint32_t constraints)
{
	/* constraint_set1_flag makes Baseline Constrained Baseline; constraint_set3_flag makes the high profiles
	   intra-only. */
	const bool set1 = (constraints & 0x40) != 0;
	const bool set3 = (constraints & 0x10) != 0;

	switch (idc)
	{
	case 66: return set1 ? "Constrained Baseline" : "Baseline";
	case 77: return "Main";
	case 88: return "Extended";
	case 100: return "High";
	case 110: return set3 ? "High 10 Intra" : "High 10";
	case 122: return set3 ? "High 4:2:2 Intra" : "High 4:2:2";
	case 244: return set3 ? "High 4:4:4 Intra" : "High 4:4:4 Predictive";
	case 44: return "CAVLC 4:4:4";
	case 118: return "Multiview High";
	case 128: return "Stereo High";
	case 144: return "High 4:4:4";
	default: return NULL;
	}
}

/* A scaling list's deltas, which end once one makes the next scale zero. */
static void skip_scaling_list(lf_bit_reader* b, uint32_t size)
{
	int64_t last = 8;
	uint32_t j;

	for (j = 0; j < size; ++j)
	{
		const int64_t next = ((last + lf_bits_se(b)) % 256 + 256) % 256;
		if (next == 0)
		{
			return;
		}
		last = next;
	}
}

typedef struct hevc_profile_tier_level
{
	uint32_t profile_idc;
	uint32_t compatibility;
	bool progressive_source;
	bool interlaced_source;
} hevc_profile_tier_level;

static hevc_profile_tier_level read_profile_tier_level(lf_bit_reader* b, uint32_t sub_layers)
{
	hevc_profile_tier_level ptl;
	uint32_t profile_present = 0;
	uint32_t level_present = 0;
	uint32_t i;

	memset(&ptl, 0, sizeof ptl);

	lf_bits_skip(b, 3);
	ptl.profile_idc = lf_bits_u(b, 5);
	ptl.compatibility = lf_bits_u(b, 32);
	ptl.progressive_source = lf_bits_flag(b);
	ptl.interlaced_source = lf_bits_flag(b);
	/* The rest of the 48 constraint bits, and general_level_idc. */
	lf_bits_skip(b, 46 + 8);

	for (i = 0; i < sub_layers; ++i)
	{
		profile_present |= lf_bits_u(b, 1) << i;
		level_present |= lf_bits_u(b, 1) << i;
	}

	/* The flags are padded to eight sub-layers. */
	if (sub_layers > 0)
	{
		lf_bits_skip(b, 2 * (8 - sub_layers));
	}

	for (i = 0; i < sub_layers; ++i)
	{
		if ((profile_present >> i) & 1)
		{
			lf_bits_skip(b, 88);
		}
		if ((level_present >> i) & 1)
		{
			lf_bits_skip(b, 8);
		}
	}

	return ptl;
}

/* general_profile_idc; when that is 0, the first profile the compatibility flags claim, as FFmpeg takes it. */
static const char* hevc_profile(uint32_t idc, uint32_t compatibility)
{
	uint32_t j;

	for (j = 1; idc == 0 && j < 32; ++j)
	{
		if ((compatibility >> (31 - j)) & 1)
		{
			idc = j;
		}
	}

	switch (idc)
	{
	case 1: return "Main";
	case 2: return "Main 10";
	case 3: return "Main Still Picture";
	case 4: return "Rext";
	case 6: return "Multiview Main";
	case 9: return "Scc";
	default: return NULL;
	}
}

static void skip_scaling_list_data(lf_bit_reader* b)
{
	uint32_t size;

	for (size = 0; size < 4; ++size)
	{
		uint32_t matrix;

		for (matrix = 0; matrix < 6; matrix += size == 3 ? 3 : 1)
		{
			uint32_t i;
			uint32_t count;

			/* scaling_list_pred_mode_flag clear: a list copied from another, by its distance. */
			if (!lf_bits_flag(b))
			{
				lf_bits_ue(b);
				continue;
			}

			if (size > 1)
			{
				lf_bits_se(b);
			}
			count = 16u << (2 * size);
			if (count > 64)
			{
				count = 64;
			}
			for (i = 0; i < count; ++i)
			{
				lf_bits_se(b);
			}
		}
	}
}

/* A short-term reference picture set: how far before and after the current picture in output order each of its pictures
   lies. */
typedef struct short_term_set
{
	uint32_t before;
	uint32_t after;
	int32_t before_deltas[32];
	int32_t after_deltas[32];
} short_term_set;

/* One st_ref_pic_set of an SPS. A set predicted from the one before it codes a flag or two for each of that set's
   pictures and for the distance between the sets, and how many flags the next set codes is how many pictures this one
   holds - which 7.4.8 derives from the distances, since a picture predicted onto the current one is dropped, so the
   distances are kept too. */
static bool read_short_term_set(lf_bit_reader* b, size_t index, const short_term_set* reference, short_term_set* set)
{

	if (index == 0 || !lf_bits_flag(b))
	{
		uint32_t i;
		int32_t distance = 0;

		set->before = lf_bits_ue(b);
		set->after = lf_bits_ue(b);
		if (set->before > 15 || set->after > 15)
		{
			return false;
		}

		for (i = 0; i < set->before; ++i)
		{
			const uint32_t step = lf_bits_ue(b);
			if (step > 32767)
			{
				return false;
			}
			distance -= (int32_t)step + 1;
			set->before_deltas[i] = distance;
			lf_bits_skip(b, 1);
		}

		distance = 0;

		for (i = 0; i < set->after; ++i)
		{
			const uint32_t step = lf_bits_ue(b);
			if (step > 32767)
			{
				return false;
			}
			distance += (int32_t)step + 1;
			set->after_deltas[i] = distance;
			lf_bits_skip(b, 1);
		}

		return !b->overrun;
	}
	else
	{
		const bool earlier = lf_bits_flag(b);
		const uint32_t magnitude = lf_bits_ue(b);
		int32_t delta;
		uint32_t count;
		bool kept[32];
		uint32_t j;
		uint32_t n;

		if (magnitude > 32767)
		{
			return false;
		}
		delta = (earlier ? -1 : 1) * ((int32_t)magnitude + 1);

		/* used_by_curr_pic_flag, and when it is clear use_delta_flag: the reference's pictures, then the distance
		   itself. */
		count = reference->before + reference->after;
		memset(kept, 0, sizeof kept);
		for (j = 0; j <= count; ++j)
		{
			kept[j] = lf_bits_flag(b) || lf_bits_flag(b);
		}

		/* Equations 7-61 and 7-62, in their order. */
		n = 0;

		for (j = reference->after; j-- > 0;)
		{
			const int32_t distance = reference->after_deltas[j] + delta;
			if (distance < 0 && kept[reference->before + j])
			{
				set->before_deltas[n++] = distance;
			}
		}

		if (delta < 0 && kept[count])
		{
			set->before_deltas[n++] = delta;
		}

		for (j = 0; j < reference->before; ++j)
		{
			const int32_t distance = reference->before_deltas[j] + delta;
			if (distance < 0 && kept[j])
			{
				set->before_deltas[n++] = distance;
			}
		}

		set->before = n;
		n = 0;

		for (j = reference->before; j-- > 0;)
		{
			const int32_t distance = reference->before_deltas[j] + delta;
			if (distance > 0 && kept[j])
			{
				set->after_deltas[n++] = distance;
			}
		}

		if (delta > 0 && kept[count])
		{
			set->after_deltas[n++] = delta;
		}

		for (j = 0; j < reference->after; ++j)
		{
			const int32_t distance = reference->after_deltas[j] + delta;
			if (distance > 0 && kept[reference->before + j])
			{
				set->after_deltas[n++] = distance;
			}
		}

		set->after = n;
		return set->before + set->after < 32 && !b->overrun;
	}
}

/* What lies between an SPS's bit depths and its VUI. False when it is cut short or damaged. */
static bool skip_to_hevc_vui(lf_bit_reader* b, uint32_t sub_layers)
{
	const uint32_t poc_lsb_bits_minus4 = lf_bits_ue(b);
	bool every_sub_layer;
	uint32_t i;
	uint32_t count;
	uint32_t long_term;
	/* A set is predicted from the one before it alone, so the set read and the one before it are all that are kept. */
	short_term_set sets[2];

	if (poc_lsb_bits_minus4 > 12)
	{
		return false;
	}

	/* The buffering of every sub-layer, or of the highest alone. */
	every_sub_layer = lf_bits_flag(b);

	for (i = every_sub_layer ? 0u : sub_layers; i <= sub_layers; ++i)
	{
		lf_bits_ue(b);
		lf_bits_ue(b);
		lf_bits_ue(b);
	}

	/* The coding and transform block sizes and the transform hierarchy depths. */
	for (i = 0; i < 6; ++i)
	{
		lf_bits_ue(b);
	}

	/* scaling_list_enabled_flag, then sps_scaling_list_data_present_flag. */
	if (lf_bits_flag(b) && lf_bits_flag(b))
	{
		skip_scaling_list_data(b);
	}

	/* amp_enabled_flag and sample_adaptive_offset_enabled_flag; then PCM's depths, sizes and flag. */
	lf_bits_skip(b, 2);

	if (lf_bits_flag(b))
	{
		lf_bits_skip(b, 8);
		lf_bits_ue(b);
		lf_bits_ue(b);
		lf_bits_skip(b, 1);
	}

	count = lf_bits_ue(b);
	if (count > 64)
	{
		return false;
	}

	memset(sets, 0, sizeof sets);
	for (i = 0; i < count; ++i)
	{
		if (!read_short_term_set(b, i, &sets[(i + 1) % 2], &sets[i % 2]))
		{
			return false;
		}
	}

	if (lf_bits_flag(b))
	{
		long_term = lf_bits_ue(b);
		if (long_term > 32)
		{
			return false;
		}

		for (i = 0; i < long_term; ++i)
		{
			lf_bits_skip(b, (uint64_t)poc_lsb_bits_minus4 + 4 + 1);
		}
	}

	/* sps_temporal_mvp_enabled_flag and strong_intra_smoothing_enabled_flag. */
	lf_bits_skip(b, 2);
	return !b->overrun;
}

static void read_hevc_vui(lf_bit_reader* b, lf_video_header* h)
{
	bool fields;

	read_vui_start(b, h);

	/* neutral_chroma_indication_flag, field_seq_flag and frame_field_info_present_flag. */
	lf_bits_skip(b, 1);
	fields = lf_bits_flag(b);
	lf_bits_skip(b, 1);
	if (b->overrun)
	{
		return;
	}
	if (fields)
	{
		h->interlaced = true;
	}

	/* The default display window is a suggestion players are free to ignore, and FFmpeg does. */
	if (lf_bits_flag(b))
	{
		uint32_t i;
		for (i = 0; i < 4; ++i)
		{
			lf_bits_ue(b);
		}
	}

	if (lf_bits_flag(b))
	{
		const uint32_t units = lf_bits_u(b, 32);
		const uint32_t scale = lf_bits_u(b, 32);
		if (!b->overrun && units != 0 && scale != 0)
		{
			h->frame_rate = (double)scale / units;
		}
	}
}

/* ---- AV1
   ---------------------------------------------------------------------------------------------------------- */

static bool read_leb128(dd_view_u8 data, size_t* at, uint64_t* value)
{
	uint32_t i;

	*value = 0;

	for (i = 0; i < 8; ++i)
	{
		uint8_t byte;

		if (*at >= data.len)
		{
			return false;
		}

		byte = data.p[(*at)++];
		*value |= (uint64_t)(byte & 0x7F) << (7 * i);
		if ((byte & 0x80) == 0)
		{
			break;
		}
	}

	return *value <= 0xFFFFFFFFu;
}

/* uvlc(), in which 32 leading zeros or more stand for the largest value. */
static uint32_t uvlc(lf_bit_reader* b)
{
	uint32_t zeros = 0;

	while (!lf_bits_flag(b))
	{
		if (b->overrun)
		{
			return 0;
		}
		++zeros;
	}

	if (zeros >= 32)
	{
		return 0xFFFFFFFFu;
	}
	return (uint32_t)((UINT64_C(1) << zeros) - 1 + lf_bits_u(b, zeros));
}

static const char* av1_profile(uint32_t profile)
{
	switch (profile)
	{
	case 0: return "Main";
	case 1: return "High";
	default: return "Professional";
	}
}

/* A sequence header OBU's payload, read into out when it is one this build reads. The profile is kept in arena. */
static bool read_sequence_header_obu(dd_arena* arena, dd_view_u8 payload, lf_video_header* out)
{
	lf_bit_reader b = bits_of(payload);
	lf_video_header h;
	uint32_t profile;
	bool reduced;
	uint32_t width_bits;
	uint32_t height_bits;
	uint64_t width;
	uint64_t height;
	bool high_bitdepth;
	uint32_t depth;
	bool mono;
	uint32_t primaries = 2;
	uint32_t transfer = 2;
	uint32_t matrix = 2;

	lf_video_header_reset(&h);

	profile = lf_bits_u(&b, 3);
	if (profile > 2)
	{
		return false;
	}

	lf_bits_skip(&b, 1);
	reduced = lf_bits_flag(&b);

	if (reduced)
	{
		lf_bits_skip(&b, 5);
	}
	else
	{
		bool decoder_model = false;
		uint32_t buffer_delay_bits = 0;

		if (lf_bits_flag(&b))
		{
			const uint32_t units = lf_bits_u(&b, 32);
			const uint32_t scale = lf_bits_u(&b, 32);

			/* equal_picture_interval, and the ticks each picture lasts. */
			if (lf_bits_flag(&b))
			{
				const double ticks = (double)uvlc(&b) + 1;
				if (units != 0 && scale != 0)
				{
					h.frame_rate = scale / (units * ticks);
				}
			}

			decoder_model = lf_bits_flag(&b);

			if (decoder_model)
			{
				buffer_delay_bits = lf_bits_u(&b, 5) + 1;
				lf_bits_skip(&b, 32 + 5 + 5);
			}
		}

		{
			const bool display_delay = lf_bits_flag(&b);
			const uint32_t operating_points = lf_bits_u(&b, 5) + 1;
			uint32_t i;

			for (i = 0; i < operating_points; ++i)
			{
				/* operating_point_idc, then seq_level_idx with a tier above level 3.3. */
				lf_bits_skip(&b, 12);
				if (lf_bits_u(&b, 5) > 7)
				{
					lf_bits_skip(&b, 1);
				}
				/* The decoder model's two buffer delays and low_delay_mode_flag. */
				if (decoder_model && lf_bits_flag(&b))
				{
					lf_bits_skip(&b, 2 * (uint64_t)buffer_delay_bits + 1);
				}
				if (display_delay && lf_bits_flag(&b))
				{
					lf_bits_skip(&b, 4);
				}
			}
		}
	}

	width_bits = lf_bits_u(&b, 4) + 1;
	height_bits = lf_bits_u(&b, 4) + 1;
	width = (uint64_t)lf_bits_u(&b, width_bits) + 1;
	height = (uint64_t)lf_bits_u(&b, height_bits) + 1;

	/* The frame ID lengths, then the superblock size and two intra tools. */
	if (!reduced && lf_bits_flag(&b))
	{
		lf_bits_skip(&b, 4 + 3);
	}
	lf_bits_skip(&b, 3);

	if (!reduced)
	{
		/* Four inter tools, then the order hint and the two tools that need it. */
		bool order_hint;
		bool screen_content;

		lf_bits_skip(&b, 4);
		order_hint = lf_bits_flag(&b);
		if (order_hint)
		{
			lf_bits_skip(&b, 2);
		}

		/* Screen content tools are chosen per frame, or forced on or off. Unless they are off, integer motion vectors
		   are chosen per frame or forced. */
		screen_content = lf_bits_flag(&b) || lf_bits_flag(&b);
		if (screen_content && !lf_bits_flag(&b))
		{
			lf_bits_skip(&b, 1);
		}
		if (order_hint)
		{
			lf_bits_skip(&b, 3);
		}
	}

	/* Superres, CDEF and loop restoration, then the colour configuration. */
	lf_bits_skip(&b, 3);

	high_bitdepth = lf_bits_flag(&b);
	depth = high_bitdepth ? 10u : 8u;
	if (profile == 2 && high_bitdepth && lf_bits_flag(&b))
	{
		depth = 12;
	}

	mono = profile != 1 && lf_bits_flag(&b);

	if (lf_bits_flag(&b))
	{
		primaries = lf_bits_u(&b, 8);
		transfer = lf_bits_u(&b, 8);
		matrix = lf_bits_u(&b, 8);
	}

	if (mono)
	{
		h.full_range = lf_bits_flag(&b);
		h.chroma = LF_CHROMA_FORMAT_GRAY;
	}
	else if (primaries == 1 && transfer == 13 && matrix == 0)
	{
		/* sRGB, whose sampling and range go without saying. */
		h.full_range = true;
		h.chroma = LF_CHROMA_FORMAT_YUV444;
	}
	else
	{
		h.full_range = lf_bits_flag(&b);

		if (profile == 0)
		{
			h.chroma = LF_CHROMA_FORMAT_YUV420;
		}
		else if (profile == 1)
		{
			h.chroma = LF_CHROMA_FORMAT_YUV444;
		}
		else if (depth == 12)
		{
			const bool x = lf_bits_flag(&b);
			const bool y = x && lf_bits_flag(&b);
			h.chroma = x ? (y ? LF_CHROMA_FORMAT_YUV420 : LF_CHROMA_FORMAT_YUV422) : LF_CHROMA_FORMAT_YUV444;
		}
		else
		{
			h.chroma = LF_CHROMA_FORMAT_YUV422;
		}
	}

	if (b.overrun || !valid_size(width, height))
	{
		return false;
	}

	set_size(&h, width, height);
	h.bit_depth = (uint8_t)depth;
	set_colour(&h, primaries, transfer, matrix);
	set_profile(arena, &h.profile, av1_profile(profile));
	rgb_if_identity(&h);
	*out = h;
	return true;
}

/* ---- VP9
   ---------------------------------------------------------------------------------------------------------- */

static const uint32_t vp9_sync_code = 0x498342;

static bool read_vp9_color_config(lf_bit_reader* b, uint32_t profile, lf_video_header* h)
{
	/* color_space as matrix coefficients: unknown, BT.601, BT.709, SMPTE 170M, SMPTE 240M, BT.2020, reserved and
	   sRGB. */
	static const uint8_t matrices[8] = {2, 5, 1, 6, 7, 9, 2, 0};
	bool subsampled_profile;
	uint32_t space;
	bool x;
	bool y;

	h->bit_depth = (uint8_t)(profile >= 2 ? (lf_bits_flag(b) ? 12 : 10) : 8);

	space = lf_bits_u(b, 3);
	h->matrix = matrices[space];

	subsampled_profile = profile == 0 || profile == 2;

	if (space == 7)
	{
		/* RGB, which only profiles 1 and 3 carry; then a reserved bit. */
		if (subsampled_profile || lf_bits_flag(b))
		{
			return false;
		}
		h->full_range = true;
		h->chroma = LF_CHROMA_FORMAT_RGB;
		return true;
	}

	h->full_range = lf_bits_flag(b);

	if (subsampled_profile)
	{
		h->chroma = LF_CHROMA_FORMAT_YUV420;
		return true;
	}

	/* Profiles 1 and 3 are the ones without 4:2:0. A reserved bit follows. */
	x = lf_bits_flag(b);
	y = lf_bits_flag(b);
	if ((x && y) || lf_bits_flag(b))
	{
		return false;
	}

	h->chroma = x ? LF_CHROMA_FORMAT_YUV422 : y ? LF_CHROMA_FORMAT_YUV440 : LF_CHROMA_FORMAT_YUV444;
	return true;
}

/* ---- MPEG-4 Part 2
   ------------------------------------------------------------------------------------------------ */

/* profile_and_level_indication's profile, by its high four bits, as FFmpeg names them. */
static const char* const mpeg4_profiles[16] = {
	"Simple Profile",
	"Simple Scalable Profile",
	"Core Profile",
	"Main Profile",
	"N-bit Profile",
	"Scalable Texture Profile",
	"Simple Face Animation Profile",
	"Basic Animated Texture Profile",
	"Hybrid Profile",
	"Advanced Real Time Simple Profile",
	"Core Scalable Profile",
	"Advanced Coding Profile",
	"Advanced Core Profile",
	"Advanced Scalable Texture Profile",
	"Simple Studio Profile",
	"Advanced Simple Profile",
};

/* aspect_ratio_info's pixel shapes, 1 to 5; 15 is a stated pair. */
static const uint8_t mpeg4_aspects[6][2] = {{0, 0}, {1, 1}, {12, 11}, {10, 11}, {16, 11}, {40, 33}};

static const uint32_t rectangular = 0;
static const uint32_t binary_only = 2;
static const uint32_t grayscale = 3;

/* A visual object's header: its version, and a video object's signal type. */
static void read_visual_object(dd_view_u8 body, uint32_t* verid, lf_video_header* h)
{
	lf_bit_reader b = bits_of(body);
	uint32_t version = 1u;
	uint32_t type;
	bool full_range = false;
	uint32_t primaries = 2;
	uint32_t transfer = 2;
	uint32_t matrix = 2;

	if (lf_bits_flag(&b))
	{
		version = lf_bits_u(&b, 4);
		lf_bits_skip(&b, 3);
	}

	type = lf_bits_u(&b, 4);

	/* A video or still texture object, and its video_signal_type. */
	if ((type == 1 || type == 2) && lf_bits_flag(&b))
	{
		lf_bits_skip(&b, 3);
		full_range = lf_bits_flag(&b);

		if (lf_bits_flag(&b))
		{
			primaries = lf_bits_u(&b, 8);
			transfer = lf_bits_u(&b, 8);
			matrix = lf_bits_u(&b, 8);
		}
	}

	if (b.overrun)
	{
		return;
	}

	*verid = version;
	h->full_range = full_range;
	set_colour(h, primaries, transfer, matrix);
}

static bool read_video_object_layer(dd_view_u8 body, uint32_t object_verid, lf_video_header h, lf_video_header* out)
{
	lf_bit_reader b = bits_of(body);
	uint32_t type;
	uint32_t verid;
	uint32_t aspect;
	uint32_t aspect_width = 0;
	uint32_t aspect_height = 0;
	uint32_t shape;
	uint32_t resolution;
	uint32_t increment = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	bool interlaced = false;
	uint32_t depth = 8;
	uint32_t bits;

	lf_bits_skip(&b, 1);

	/* Studio objects lay the layer out differently. FFmpeg takes them to be types 14 and 15, the standard 15 and 16; 14
	   is otherwise face and body animation, which has no picture. */
	type = lf_bits_u(&b, 8);
	if (type >= 14 && type <= 16)
	{
		return false;
	}

	verid = object_verid;

	if (lf_bits_flag(&b))
	{
		verid = lf_bits_u(&b, 4);
		lf_bits_skip(&b, 3);
	}

	aspect = lf_bits_u(&b, 4);

	if (aspect == 15)
	{
		aspect_width = lf_bits_u(&b, 8);
		aspect_height = lf_bits_u(&b, 8);
	}
	else if (aspect < sizeof mpeg4_aspects / sizeof mpeg4_aspects[0])
	{
		aspect_width = mpeg4_aspects[aspect][0];
		aspect_height = mpeg4_aspects[aspect][1];
	}

	/* vol_control_parameters: chroma_format, which can only be 4:2:0, low_delay, and the VBV parameters with their
	   markers. */
	if (lf_bits_flag(&b))
	{
		lf_bits_skip(&b, 3);
		if (lf_bits_flag(&b))
		{
			lf_bits_skip(&b, 79);
		}
	}

	shape = lf_bits_u(&b, 2);
	if (shape == grayscale && verid != 1)
	{
		lf_bits_skip(&b, 4);
	}
	lf_bits_skip(&b, 1);

	resolution = lf_bits_u(&b, 16);
	if (resolution == 0)
	{
		return false;
	}
	lf_bits_skip(&b, 1);

	/* fixed_vop_time_increment takes the bits a count below the resolution needs. */
	if (lf_bits_flag(&b))
	{
		bits = 1u;
		while ((1u << bits) < resolution)
		{
			++bits;
		}
		increment = lf_bits_u(&b, bits);
	}

	if (shape != binary_only)
	{
		uint32_t sprite;

		if (shape == rectangular)
		{
			lf_bits_skip(&b, 1);
			width = lf_bits_u(&b, 13);
			lf_bits_skip(&b, 1);
			height = lf_bits_u(&b, 13);
			lf_bits_skip(&b, 1);
		}

		interlaced = lf_bits_flag(&b);
		lf_bits_skip(&b, 1);

		/* sprite_enable: a static sprite states its size and place, then it and global motion compensation their
		   warping points, accuracy and brightness change. */
		sprite = lf_bits_u(&b, verid == 1 ? 1u : 2u);

		if (sprite == 1 || sprite == 2)
		{
			if (sprite == 1)
			{
				lf_bits_skip(&b, 4 * 14);
			}
			lf_bits_skip(&b, 6 + 2 + 1);
			if (sprite == 1)
			{
				lf_bits_skip(&b, 1);
			}
		}

		if (verid != 1 && shape != rectangular)
		{
			lf_bits_skip(&b, 1);
		}

		/* not_8_bit: the quantiser's precision and the bits a pixel takes. */
		if (lf_bits_flag(&b))
		{
			lf_bits_skip(&b, 4);
			depth = lf_bits_u(&b, 4);
		}
	}

	if (b.overrun || (shape == rectangular && (width == 0 || height == 0)))
	{
		return false;
	}

	h.width = width;
	h.height = height;
	set_pixel_aspect(&h, aspect_width, aspect_height);
	h.chroma = LF_CHROMA_FORMAT_YUV420;
	h.bit_depth = (uint8_t)depth;
	h.interlaced = interlaced;
	if (increment != 0)
	{
		h.frame_rate = (double)resolution / increment;
	}
	*out = h;
	return true;
}

/* ---- MPEG-1 and MPEG-2
   -------------------------------------------------------------------------------------------- */

/* frame_rate_code's eight rates, then the five FFmpeg also reads for Xing's and libmpeg3's streams. */
static const uint32_t mpeg_frame_rates[14][2] = {
	{0, 0},        {24000, 1001}, {24, 1}, {25, 1}, {30000, 1001}, {30, 1}, {50, 1},
	{60000, 1001}, {60, 1},       {15, 1}, {5, 1},  {10, 1},       {12, 1}, {15, 1},
};

/* MPEG-1 states a pixel's height over its width to four places; these are FFmpeg's fractions of them, width to
   height. */
static const uint16_t mpeg1_pixel_aspects[15][2] = {
	{0, 0},     {1, 1},   {49, 33},   {64, 45},   {239, 182}, {36, 29},   {32, 27},   {169, 151},
	{178, 163}, {54, 53}, {196, 201}, {187, 200}, {200, 219}, {127, 147}, {134, 161},
};

/* MPEG-2 states the display's shape instead: square pixels, 4:3, 16:9 and 2.21:1. */
static const uint16_t mpeg2_display_aspects[5][2] = {{0, 0}, {0, 0}, {4, 3}, {16, 9}, {221, 100}};

static const uint8_t sequence_header_code = 0xB3;
static const uint8_t extension_start_code = 0xB5;
static const uint8_t user_data_start_code = 0xB2;

static const char* mpeg2_profile(uint32_t indication)
{
	/* The escape bit marks the 4:2:2 and multi-view profiles, each at its levels. */
	if ((indication & 0x80) != 0)
	{
		switch (indication)
		{
		case 0x82:
		case 0x85: return "4:2:2";
		case 0x8A:
		case 0x8B:
		case 0x8D:
		case 0x8E: return "Multi-view";
		default: return NULL;
		}
	}

	switch ((indication >> 4) & 7)
	{
	case 1: return "High";
	case 2: return "Spatially Scalable";
	case 3: return "SNR Scalable";
	case 4: return "Main";
	case 5: return "Simple";
	default: return NULL;
	}
}

static void set_mpeg_frame_rate(lf_video_header* h, uint32_t code, uint32_t numerator, uint32_t denominator)
{
	if (code == 0 || code >= sizeof mpeg_frame_rates / sizeof mpeg_frame_rates[0])
	{
		return;
	}
	h->frame_rate = (double)mpeg_frame_rates[code][0] * numerator / ((double)mpeg_frame_rates[code][1] * denominator);
}

/* Where the next start code - 00 00 01 and its code - begins, at or after from; the size when none does. */
static size_t find_vc1_start_code(dd_view_u8 data, size_t from)
{
	for (; from + 4 <= data.len; ++from)
	{
		if (data.p[from] == 0 && data.p[from + 1] == 0 && data.p[from + 2] == 1)
		{
			return from;
		}
	}

	return data.len;
}

/* The colour a sequence display extension describes, when one follows the sequence extension among its extensions and
   user data. */
static void read_sequence_display_extension(dd_view_u8 data, size_t from, lf_video_header* h)
{
	size_t at;

	for (at = find_start_code(data, from); at + 4 <= data.len; at = find_start_code(data, at + 4))
	{
		uint8_t code;
		size_t end;
		dd_view_u8 body;
		lf_bit_reader b;
		uint32_t primaries;
		uint32_t transfer;
		uint32_t matrix;

		code = data.p[at + 3];
		if (code == user_data_start_code)
		{
			continue;
		}
		if (code != extension_start_code)
		{
			return;
		}

		end = find_start_code(data, at + 4);
		body = lf_view_u8_sub(data, at + 4, end - (at + 4));
		if (body.len == 0 || (body.p[0] >> 4) != 2)
		{
			continue;
		}

		b = bits_of(body);

		/* The identifier, then video_format. */
		lf_bits_skip(&b, 4 + 3);

		if (lf_bits_flag(&b))
		{
			primaries = lf_bits_u(&b, 8);
			transfer = lf_bits_u(&b, 8);
			matrix = lf_bits_u(&b, 8);
			if (!b.overrun)
			{
				set_colour(h, primaries, transfer, matrix);
			}
		}

		return;
	}
}

/* ---- Motion JPEG
   -------------------------------------------------------------------------------------------------- */

static bool is_frame_header(uint8_t marker)
{
	/* SOF0 to SOF15, which share their codes with DHT, JPG and DAC. */
	return marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
}

/* The luma's sampling factors over the chroma's, which must agree. */
static uint32_t jpeg_subsampling(uint8_t luma, uint8_t blue, uint8_t red)
{
	const uint8_t h = luma >> 4;
	const uint8_t v = luma & 15;
	const uint8_t chroma_h = blue >> 4;
	const uint8_t chroma_v = blue & 15;

	if (blue != red || chroma_h == 0 || chroma_v == 0 || h % chroma_h != 0 || v % chroma_v != 0)
	{
		return LF_CHROMA_FORMAT_UNKNOWN;
	}

	switch (((h / chroma_h) << 4) | (v / chroma_v))
	{
	case 0x11: return LF_CHROMA_FORMAT_YUV444;
	case 0x21: return LF_CHROMA_FORMAT_YUV422;
	case 0x22: return LF_CHROMA_FORMAT_YUV420;
	case 0x12: return LF_CHROMA_FORMAT_YUV440;
	case 0x41: return LF_CHROMA_FORMAT_YUV411;
	default: return LF_CHROMA_FORMAT_UNKNOWN;
	}
}

/* What the frame's markers said before its frame header. */
typedef struct jpeg_markers
{
	/* AVI1's polarity: 1 or 2 when the image is one field, its other field the next image. */
	uint32_t polarity;
	/* The Adobe marker's transform; 0 is RGB. */
	int32_t adobe_transform;
	/* FFmpeg's comment for a frame it coded at video levels. */
	bool itu601;
} jpeg_markers;

static bool read_jpeg_frame_header(dd_arena* arena, uint8_t marker, dd_view_u8 frame, const jpeg_markers* markers,
                                   lf_video_header* out)
{
	uint8_t precision;
	uint64_t height;
	uint64_t width;
	uint8_t components;
	lf_video_header h;

	if (frame.len < 6)
	{
		return false;
	}

	precision = frame.p[0];
	height = lf_load_be16(frame.p + 1);
	width = lf_load_be16(frame.p + 3);
	components = frame.p[5];
	if (precision == 0 || precision > 16 || components == 0 || frame.len < 6 + 3u * components)
	{
		return false;
	}

	lf_video_header_reset(&h);

	if (markers->polarity == 1 || markers->polarity == 2)
	{
		h.interlaced = true;
		height *= 2;
	}

	if (!valid_size(width, height))
	{
		return false;
	}

	set_size(&h, width, height);
	h.bit_depth = precision;

	if (components == 1)
	{
		h.chroma = LF_CHROMA_FORMAT_GRAY;
	}
	else if (components == 3)
	{
		/* Each component: its ID, its sampling factors and its quantisation table. */
		if ((frame.p[6] == 'R' && frame.p[9] == 'G' && frame.p[12] == 'B') || markers->adobe_transform == 0)
		{
			h.chroma = LF_CHROMA_FORMAT_RGB;
		}
		else
		{
			h.chroma = jpeg_subsampling(frame.p[7], frame.p[10], frame.p[13]);
			/* JFIF's YCbCr is BT.601's at full range. */
			h.matrix = 5;
			h.full_range = !markers->itu601;
		}
	}

	switch (marker)
	{
	case 0xC0: set_profile(arena, &h.profile, "Baseline"); break;
	case 0xC1: set_profile(arena, &h.profile, "Sequential"); break;
	case 0xC2: set_profile(arena, &h.profile, "Progressive"); break;
	case 0xC3: set_profile(arena, &h.profile, "Lossless"); break;
	default: break;
	}

	*out = h;
	return true;
}

/* ---- DV
   ----------------------------------------------------------------------------------------------------------- */

static const size_t dif_block = 80;
/* The VAUX source and source control packs, where the third VAUX block of a frame's first DIF sequence keeps them:
   packs 9 and 10 of its 15, after the block's ID. */
static const size_t source_pack = 5 * 80 + 3 + 9 * 5;
static const size_t control_pack = 5 * 80 + 3 + 9 * 5 + 5;

/* ---- VC-1
   --------------------------------------------------------------------------------------------------------- */

static const char* const vc1_profiles[4] = {"Simple", "Main", "Complex", "Advanced"};
static const uint32_t vc1_simple = 0;
static const uint32_t vc1_advanced = 3;
static const uint8_t vc1_sequence_header_code = 0x0F;
static const uint8_t vc1_entry_point_code = 0x0E;
/* The least of the Advanced profile's record FFmpeg's decoder takes. */
static const size_t vc1_least_record = 16;

/* FRAMERATENR's rates, and FRAMERATEDR's divisors. */
static const uint32_t vc1_rates[7] = {24, 25, 30, 50, 60, 48, 72};
static const uint32_t vc1_divisors[2] = {1000, 1001};

/* What a record's headers leave for those after them, as FFmpeg's decoder keeps it: a sequence header without a display
   extension leaves an earlier one's pixel shape and colour standing. */
typedef struct vc1_state
{
	/* The Advanced profile's largest coded size, and the leaky buckets its entry points repeat. */
	uint32_t coded_width;
	uint32_t coded_height;
	uint32_t leaky_buckets;
	/* The pixel shape the display extension states, or its display size when it leaves the pixel's to follow from the
	   picture's. */
	uint32_t aspect_width;
	uint32_t aspect_height;
	bool aspect_from_display;
	uint32_t primaries;
	uint32_t transfer;
	uint32_t matrix;
} vc1_state;

/* VC-1's emulation prevention, as FFmpeg removes it: a 03 after two zeros and before a byte below 4, in a unit of four
   bytes or more. */
static dd_view_u8 vc1_unescape(dd_arena* arena, dd_view_u8 unit)
{
	dd_view_u8 out = {NULL, 0};
	uint8_t* bytes;
	size_t len = 0;
	size_t i;

	if (unit.len > max_parameter_set)
	{
		unit.len = max_parameter_set;
	}

	bytes = (uint8_t*)dd_arena_alloc_uninit(arena, unit.len, 1);
	if (bytes == NULL)
	{
		return out;
	}

	for (i = 0; i < unit.len; ++i)
	{
		if (unit.len >= 4 && i >= 2 && unit.p[i] == 3 && unit.p[i - 1] == 0 && unit.p[i - 2] == 0 && i + 1 < unit.len &&
		    unit.p[i + 1] < 4)
		{
			bytes[len++] = unit.p[i + 1];
			++i;
		}
		else
		{
			bytes[len++] = unit.p[i];
		}
	}

	out.p = bytes;
	out.len = len;
	return out;
}

/* The Advanced profile's sequence header after PROFILE, as FFmpeg's decoder reads it. FFmpeg refuses chroma other than
   4:2:0, and progressive segmented frames. */
static bool read_vc1_advanced(lf_bit_reader* b, lf_video_header* h, vc1_state* s)
{
	/* LEVEL, which FFmpeg reports and a video_header has no place for, then COLORDIFF_FORMAT. */
	lf_bits_skip(b, 3);
	if (lf_bits_u(b, 2) != 1)
	{
		return false;
	}

	/* FRMRTQ_POSTPROC, BITRTQ_POSTPROC and POSTPROCFLAG, then the largest coded size. */
	lf_bits_skip(b, 3 + 5 + 1);
	s->coded_width = (lf_bits_u(b, 12) + 1) * 2;
	s->coded_height = (lf_bits_u(b, 12) + 1) * 2;

	/* PULLDOWN, INTERLACE, TFCNTRFLAG, FINTERPFLAG, a reserved bit, and PSF. */
	lf_bits_skip(b, 1);
	h->interlaced = lf_bits_flag(b);
	lf_bits_skip(b, 3);
	if (lf_bits_flag(b) || b->overrun)
	{
		return false;
	}

	/* DISPLAY_EXT, which decoding ignores. Each part of it is kept when read whole. */
	if (lf_bits_flag(b))
	{
		const uint32_t display_width = lf_bits_u(b, 14) + 1;
		const uint32_t display_height = lf_bits_u(b, 14) + 1;
		const uint32_t ratio = lf_bits_flag(b) ? lf_bits_u(b, 4) : 0u;
		uint32_t width = display_width;
		uint32_t height = display_height;

		/* ASPECT_RATIO names a pixel shape, or at 15 states one; otherwise the display's shape gives it. */
		if (ratio > 0 && ratio < 14)
		{
			width = sample_aspects[ratio][0];
			height = sample_aspects[ratio][1];
		}
		else if (ratio == 15)
		{
			width = lf_bits_u(b, 8) + 1;
			height = lf_bits_u(b, 8) + 1;
		}

		if (!b->overrun)
		{
			s->aspect_width = width;
			s->aspect_height = height;
			s->aspect_from_display = ratio == 0 || ratio == 14;
		}

		/* FRAMERATE_FLAG: then a rate in 32nds, or one of FRAMERATENR's rates over 1000 or 1001. */
		if (lf_bits_flag(b))
		{
			double rate = 0.0;

			if (lf_bits_flag(b))
			{
				rate = (lf_bits_u(b, 16) + 1) / 32.0;
			}
			else
			{
				const uint32_t numerator = lf_bits_u(b, 8);
				const uint32_t divisor = lf_bits_u(b, 4);
				if (numerator > 0 && numerator < 8 && divisor > 0 && divisor < 3)
				{
					rate = vc1_rates[numerator - 1] * 1000.0 / vc1_divisors[divisor - 1];
				}
			}

			if (!b->overrun && rate > 0)
			{
				h->frame_rate = rate;
			}
		}

		/* COLOR_FORMAT_FLAG. */
		if (lf_bits_flag(b))
		{
			const uint32_t primaries = lf_bits_u(b, 8);
			const uint32_t transfer = lf_bits_u(b, 8);
			const uint32_t matrix = lf_bits_u(b, 8);

			if (!b->overrun)
			{
				s->primaries = primaries;
				s->transfer = transfer;
				s->matrix = matrix;
			}
		}
	}

	/* HRD_PARAM_FLAG, then the number of leaky buckets, for each of which an entry point has a byte. */
	s->leaky_buckets = lf_bits_flag(b) ? lf_bits_u(b, 5) : 0u;
	return true;
}

/* A sequence header as FFmpeg's decoder reads one: STRUCT_C for the profiles before Advanced, whose own header follows
   PROFILE in its place. What FFmpeg will not decode is refused. */
static bool read_vc1_sequence_header(dd_arena* arena, lf_bit_reader* b, lf_video_header* h, vc1_state* s)
{
	const uint32_t profile = lf_bits_u(b, 2);
	bool sprite;
	bool fast_chroma;
	bool extended_mv;

	set_profile(arena, &h->profile, vc1_profiles[profile]);
	h->chroma = LF_CHROMA_FORMAT_YUV420;
	h->bit_depth = 8;
	if (profile == vc1_advanced)
	{
		return read_vc1_advanced(b, h, s);
	}

	/* RES_Y411, the old interlaced mode, then RES_SPRITE. */
	if (lf_bits_flag(b))
	{
		return false;
	}
	sprite = lf_bits_flag(b);

	/* FRMRTQ_POSTPROC, BITRTQ_POSTPROC, LOOPFILTER, RES_X8, MULTIRES and RES_FASTTX; then FASTUVMC and EXTENDED_MV,
	   which the Simple profile must have on and off. */
	lf_bits_skip(b, 3 + 5 + 4);
	fast_chroma = lf_bits_flag(b);
	extended_mv = lf_bits_flag(b);
	if (profile == vc1_simple && (!fast_chroma || extended_mv))
	{
		return false;
	}

	/* DQUANT and VSTRANSFORM, then RES_TRANSTAB, which must be clear. */
	lf_bits_skip(b, 3);
	if (lf_bits_flag(b))
	{
		return false;
	}

	/* OVERLAP, RESYNCMARKER, RANGERED, MAXBFRAMES, QUANTIZER and FINTERPFLAG. */
	lf_bits_skip(b, 1 + 1 + 1 + 3 + 2 + 1);

	if (sprite)
	{
		/* The sprite's size, which FFmpeg's WMV3 decoder reports as the picture's; then its frame rate, RES_X8, a bit
		   FFmpeg cannot decode when set, and the slice code. */
		const uint32_t width = lf_bits_u(b, 11);
		const uint32_t height = lf_bits_u(b, 11);
		lf_bits_skip(b, 5 + 1);
		if (lf_bits_flag(b) || width == 0 || height == 0)
		{
			return false;
		}
		lf_bits_skip(b, 3);
		set_size(h, width, height);
	}
	else
	{
		/* RES_RTM_FLAG. */
		lf_bits_skip(b, 1);
	}

	return !b->overrun;
}

/* An entry point as FFmpeg's decoder reads one, for the coded size it states or leaves at the sequence header's
   largest. */
static bool read_vc1_entry_point(lf_bit_reader* b, const vc1_state* s, lf_video_header* h)
{
	uint32_t width;
	uint32_t height;

	/* BROKEN_LINK, CLOSED_ENTRY, PANSCAN_FLAG, REFDIST_FLAG, LOOPFILTER, FASTUVMC, EXTENDED_MV, DQUANT, VSTRANSFORM,
	   OVERLAP and QUANTIZER, then HRD_FULL for each leaky bucket. */
	lf_bits_skip(b, 13 + 8 * (uint64_t)s->leaky_buckets);

	width = s->coded_width;
	height = s->coded_height;

	if (lf_bits_flag(b))
	{
		width = (lf_bits_u(b, 12) + 1) * 2;
		height = (lf_bits_u(b, 12) + 1) * 2;
	}

	if (b->overrun || !valid_size(width, height))
	{
		return false;
	}

	set_size(h, width, height);
	return true;
}

/* What FFmpeg's decoder makes of the headers once it has read them all: the pixel shape for the picture it decodes, and
   only the colour code points it maps, which H.273 shares. */
static void finish_vc1(lf_video_header* h, const vc1_state* s)
{
	if (s->aspect_width != 0)
	{
		/* FFmpeg measures the picture by the container's size, which the record gives as the coded size: the entry
		   point's, or without one the largest. Measured larger than the largest, the picture has no shape from the
		   display's. */
		const uint32_t width = h->width != 0 ? h->width : s->coded_width;
		const uint32_t height = h->width != 0 ? h->height : s->coded_height;
		uint32_t aspect_width = s->aspect_width;
		uint32_t aspect_height = s->aspect_height;
		uint64_t scaled;
		bool measured;

		if (s->aspect_from_display)
		{
			aspect_width = height * s->aspect_width;
			aspect_height = width * s->aspect_height;
		}

		/* FFmpeg also drops a shape that would leave the picture no pixel wide or high. */
		scaled = aspect_width < aspect_height ? (uint64_t)width * aspect_width / aspect_height
		                                      : (uint64_t)height * aspect_height / aspect_width;
		measured = !s->aspect_from_display || (width <= s->coded_width && height <= s->coded_height);
		if (measured && (aspect_width == aspect_height || scaled > 0))
		{
			set_pixel_aspect(h, aspect_width, aspect_height);
		}
	}

	if (s->primaries == 1 || s->primaries == 5 || s->primaries == 6)
	{
		h->color_primaries = (uint8_t)s->primaries;
	}
	if (s->transfer == 1 || s->transfer == 7)
	{
		h->transfer = (uint8_t)s->transfer;
	}
	if (s->matrix == 1 || s->matrix == 6 || s->matrix == 7)
	{
		h->matrix = (uint8_t)s->matrix;
	}
}

/* Whether the bytes begin with the text. */
static bool bytes_start_with(dd_view_u8 bytes, const char* prefix)
{
	const size_t n = strlen(prefix);
	return bytes.len >= n && memcmp(bytes.p, prefix, n) == 0;
}

static bool is_h264_high_profile(uint32_t idc)
{
	size_t i;

	for (i = 0; i < sizeof h264_high_profiles / sizeof h264_high_profiles[0]; ++i)
	{
		if (h264_high_profiles[i] == idc)
		{
			return true;
		}
	}

	return false;
}

static bool parse_h264_sps(dd_view_u8 nal, dd_arena* temp, dd_arena* arena, lf_video_header* out);

/* The unescaped bytes are read in a temporary arena, given back once the SPS is read: the header keeps only what was
   parsed from them. */
bool lf_parse_h264_sps(dd_view_u8 nal, dd_arena* arena, lf_video_header* out)
{
	dd_arena temp;
	dd_allocator temp_alloc;
	bool ok;

	lf_temp_arena_init(&temp, arena, &temp_alloc, 0);
	ok = parse_h264_sps(nal, &temp, arena, out);
	lf_media_free_temp(arena, &temp);
	return ok;
}

static bool parse_h264_sps(dd_view_u8 nal, dd_arena* temp, dd_arena* arena, lf_video_header* out)
{
	lf_video_header h;
	dd_view_u8 rbsp;
	lf_bit_reader b;
	uint32_t profile_idc;
	uint32_t constraints;
	uint32_t chroma_format_idc = 1;
	bool separate_planes = false;
	uint32_t depth = 8;
	uint64_t width_in_mbs;
	uint64_t height_in_map_units;
	bool frame_mbs_only;
	uint64_t crop_left = 0;
	uint64_t crop_right = 0;
	uint64_t crop_top = 0;
	uint64_t crop_bottom = 0;
	uint32_t array_type;
	uint64_t field_lines;
	uint64_t unit_x;
	uint64_t unit_y;
	uint64_t coded_width;
	uint64_t coded_height;
	uint64_t crop_x;
	uint64_t crop_y;
	uint32_t poc_type;

	/* forbidden_zero_bit clear, and nal_unit_type 7. */
	if (nal.len < 2 || (nal.p[0] & 0x9F) != 7)
	{
		return false;
	}

	rbsp = unescape(temp, lf_view_u8_from(nal, 1));
	b = bits_of(rbsp);
	lf_video_header_reset(&h);

	profile_idc = lf_bits_u(&b, 8);
	constraints = lf_bits_u(&b, 8);
	/* level_idc, then seq_parameter_set_id. */
	lf_bits_skip(&b, 8);
	if (lf_bits_ue(&b) > 31)
	{
		return false;
	}

	if (is_h264_high_profile(profile_idc))
	{
		uint32_t luma_depth;
		uint32_t chroma_depth;

		chroma_format_idc = lf_bits_ue(&b);
		if (chroma_format_idc > 3)
		{
			return false;
		}
		if (chroma_format_idc == 3)
		{
			separate_planes = lf_bits_flag(&b);
		}

		luma_depth = lf_bits_ue(&b);
		chroma_depth = lf_bits_ue(&b);
		if (luma_depth > 6 || chroma_depth > 6)
		{
			return false;
		}
		depth = 8 + luma_depth;

		/* qpprime_y_zero_transform_bypass_flag, then seq_scaling_matrix_present_flag. */
		lf_bits_skip(&b, 1);

		if (lf_bits_flag(&b))
		{
			const uint32_t lists = chroma_format_idc != 3 ? 8u : 12u;
			uint32_t i;

			for (i = 0; i < lists; ++i)
			{
				if (lf_bits_flag(&b))
				{
					skip_scaling_list(&b, i < 6 ? 16u : 64u);
				}
			}
		}
	}

	/* log2_max_frame_num_minus4, then the picture order count's type and what that type needs. */
	if (lf_bits_ue(&b) > 12)
	{
		return false;
	}

	poc_type = lf_bits_ue(&b);

	if (poc_type == 0)
	{
		if (lf_bits_ue(&b) > 12)
		{
			return false;
		}
	}
	else if (poc_type == 1)
	{
		uint32_t cycle;
		uint32_t i;

		/* delta_pic_order_always_zero_flag and two offsets, then the offsets of the cycle. */
		lf_bits_skip(&b, 1);
		lf_bits_se(&b);
		lf_bits_se(&b);

		cycle = lf_bits_ue(&b);
		if (cycle > 255)
		{
			return false;
		}

		for (i = 0; i < cycle; ++i)
		{
			lf_bits_se(&b);
		}
	}
	else if (poc_type != 2)
	{
		return false;
	}

	/* max_num_ref_frames and gaps_in_frame_num_value_allowed_flag. */
	if (lf_bits_ue(&b) > 16)
	{
		return false;
	}
	lf_bits_skip(&b, 1);

	width_in_mbs = (uint64_t)lf_bits_ue(&b) + 1;
	height_in_map_units = (uint64_t)lf_bits_ue(&b) + 1;
	frame_mbs_only = lf_bits_flag(&b);
	/* mb_adaptive_frame_field_flag, then direct_8x8_inference_flag. */
	if (!frame_mbs_only)
	{
		lf_bits_skip(&b, 1);
	}
	lf_bits_skip(&b, 1);

	if (lf_bits_flag(&b))
	{
		crop_left = lf_bits_ue(&b);
		crop_right = lf_bits_ue(&b);
		crop_top = lf_bits_ue(&b);
		crop_bottom = lf_bits_ue(&b);
	}

	if (b.overrun)
	{
		return false;
	}

	/* Crop offsets count chroma samples, and lines of a field when frames may be coded as fields. */
	array_type = separate_planes ? 0 : chroma_format_idc;
	field_lines = frame_mbs_only ? 1 : 2;
	unit_x = array_type == 1 || array_type == 2 ? 2 : 1;
	unit_y = (array_type == 1 ? 2 : 1) * field_lines;
	coded_width = width_in_mbs * 16;
	coded_height = height_in_map_units * 16 * field_lines;
	crop_x = unit_x * (crop_left + crop_right);
	crop_y = unit_y * (crop_top + crop_bottom);
	if (crop_x >= coded_width || crop_y >= coded_height || !valid_size(coded_width - crop_x, coded_height - crop_y))
	{
		return false;
	}

	set_size(&h, coded_width - crop_x, coded_height - crop_y);
	h.chroma = chroma_from_idc(chroma_format_idc);
	h.bit_depth = (uint8_t)depth;
	h.interlaced = !frame_mbs_only;
	set_profile(arena, &h.profile, h264_profile(profile_idc, constraints));

	/* The VUI tells a player nothing it needs to decode; what of it is read whole is kept. */
	if (lf_bits_flag(&b))
	{
		read_vui_start(&b, &h);

		if (lf_bits_flag(&b))
		{
			const uint32_t units = lf_bits_u(&b, 32);
			const uint32_t scale = lf_bits_u(&b, 32);
			/* A tick is a field. */
			if (!b.overrun && units != 0 && scale != 0)
			{
				h.frame_rate = scale / (2.0 * units);
			}
		}
	}

	rgb_if_identity(&h);
	*out = h;
	return true;
}

bool lf_parse_avc_config(dd_view_u8 config, dd_arena* arena, lf_video_header* out)
{
	uint32_t sets;
	size_t at = 6;
	uint32_t i;

	if (config.len < 7 || config.p[0] != 1)
	{
		return false;
	}

	sets = config.p[5] & 0x1Fu;

	for (i = 0; i < sets; ++i)
	{
		uint16_t length;

		if (config.len - at < 2)
		{
			return false;
		}

		length = lf_load_be16(config.p + at);
		at += 2;
		if (config.len - at < length)
		{
			return false;
		}

		if (lf_parse_h264_sps(lf_view_u8_sub(config, at, length), arena, out))
		{
			return true;
		}
		at += length;
	}

	return false;
}

static bool parse_hevc_sps(dd_view_u8 nal, dd_arena* temp, dd_arena* arena, lf_video_header* out);

/* The unescaped bytes are read in a temporary arena, given back once the SPS is read: the header keeps only what was
   parsed from them. */
bool lf_parse_hevc_sps(dd_view_u8 nal, dd_arena* arena, lf_video_header* out)
{
	dd_arena temp;
	dd_allocator temp_alloc;
	bool ok;

	lf_temp_arena_init(&temp, arena, &temp_alloc, 0);
	ok = parse_hevc_sps(nal, &temp, arena, out);
	lf_media_free_temp(arena, &temp);
	return ok;
}

static bool parse_hevc_sps(dd_view_u8 nal, dd_arena* temp, dd_arena* arena, lf_video_header* out)
{
	lf_video_header h;
	dd_view_u8 rbsp;
	lf_bit_reader b;
	uint32_t sub_layers;
	hevc_profile_tier_level ptl;
	uint32_t chroma_format_idc;
	bool separate_planes = false;
	uint64_t coded_width;
	uint64_t coded_height;
	uint64_t crop_x = 0;
	uint64_t crop_y = 0;
	uint32_t luma_depth;
	uint32_t chroma_depth;

	/* forbidden_zero_bit clear, nal_unit_type 33, and a temporal ID. */
	if (nal.len < 3 || (nal.p[0] & 0x80) != 0 || (nal.p[0] >> 1) != 33 || (nal.p[1] & 7) == 0)
	{
		return false;
	}

	rbsp = unescape(temp, lf_view_u8_from(nal, 2));
	b = bits_of(rbsp);
	lf_video_header_reset(&h);

	/* sps_video_parameter_set_id, then sps_max_sub_layers_minus1; 7 marks a layer's SPS that takes its format from the
	   VPS, which is not read here. */
	lf_bits_skip(&b, 4);
	sub_layers = lf_bits_u(&b, 3);
	if (sub_layers == 7)
	{
		return false;
	}
	lf_bits_skip(&b, 1);

	ptl = read_profile_tier_level(&b, sub_layers);
	if (lf_bits_ue(&b) > 15)
	{
		return false;
	}

	chroma_format_idc = lf_bits_ue(&b);
	if (chroma_format_idc > 3)
	{
		return false;
	}

	if (chroma_format_idc == 3)
	{
		separate_planes = lf_bits_flag(&b);
	}

	coded_width = lf_bits_ue(&b);
	coded_height = lf_bits_ue(&b);

	if (lf_bits_flag(&b))
	{
		/* The conformance window counts chroma samples. */
		const uint32_t array_type = separate_planes ? 0 : chroma_format_idc;
		const uint64_t unit_x = array_type == 1 || array_type == 2 ? 2 : 1;
		const uint64_t unit_y = array_type == 1 ? 2 : 1;
		const uint64_t left = lf_bits_ue(&b);
		const uint64_t right = lf_bits_ue(&b);
		const uint64_t top = lf_bits_ue(&b);
		const uint64_t bottom = lf_bits_ue(&b);
		crop_x = unit_x * (left + right);
		crop_y = unit_y * (top + bottom);
	}

	luma_depth = lf_bits_ue(&b);
	chroma_depth = lf_bits_ue(&b);
	if (b.overrun || luma_depth > 8 || chroma_depth > 8)
	{
		return false;
	}
	if (crop_x >= coded_width || crop_y >= coded_height || !valid_size(coded_width - crop_x, coded_height - crop_y))
	{
		return false;
	}

	set_size(&h, coded_width - crop_x, coded_height - crop_y);
	h.chroma = chroma_from_idc(chroma_format_idc);
	h.bit_depth = (uint8_t)(8 + luma_depth);
	set_profile(arena, &h.profile, hevc_profile(ptl.profile_idc, ptl.compatibility));
	h.interlaced = ptl.interlaced_source && !ptl.progressive_source;

	/* What follows the depths matters only for the VUI after it; damage there keeps the picture. */
	if (skip_to_hevc_vui(&b, sub_layers) && lf_bits_flag(&b))
	{
		read_hevc_vui(&b, &h);
	}

	rgb_if_identity(&h);
	*out = h;
	return true;
}

/* The first SPS of an HEVC configuration record's base layer, which describes the picture in full. False when there is
   none. */
static bool find_hevc_base_sps(dd_view_u8 config, dd_arena* arena, lf_video_header* sps)
{
	size_t at = 23;
	uint32_t i;

	for (i = 0; i < config.p[22]; ++i)
	{
		uint32_t j;
		uint8_t type;
		uint16_t units;

		if (config.len - at < 3)
		{
			return false;
		}

		type = config.p[at] & 0x3Fu;
		units = lf_load_be16(config.p + at + 1);
		at += 3;

		for (j = 0; j < units; ++j)
		{
			uint16_t length;
			dd_view_u8 nal;
			bool base_layer;

			if (config.len - at < 2)
			{
				return false;
			}

			length = lf_load_be16(config.p + at);
			at += 2;
			if (config.len - at < length)
			{
				return false;
			}

			nal = lf_view_u8_sub(config, at, length);
			at += length;

			/* nuh_layer_id spans the NAL unit header's two bytes. */
			base_layer = nal.len >= 2 && (nal.p[0] & 1) == 0 && (nal.p[1] >> 3) == 0;
			if (type == 33 && base_layer && lf_parse_hevc_sps(nal, arena, sps))
			{
				return true;
			}
		}
	}

	return false;
}

bool lf_parse_hevc_config(dd_view_u8 config, dd_arena* arena, lf_video_header* out)
{
	lf_video_header h;
	lf_video_header sps;

	/* Version 1, or 0 from before the record was final. A start code instead is an Annex B stream, which some muxers
	   store in its place. */
	if (config.len < 23 || config.p[0] > 1 || (config.p[0] == 0 && config.p[1] == 0 && config.p[2] <= 1))
	{
		return false;
	}

	lf_video_header_reset(&h);
	set_profile(arena, &h.profile, hevc_profile(config.p[1] & 0x1Fu, lf_load_be32(config.p + 2)));
	h.chroma = chroma_from_idc(config.p[16] & 3u);
	h.bit_depth = (uint8_t)(8 + (config.p[17] & 7));
	/* general_progressive_source_flag and general_interlaced_source_flag lead the constraint flags. */
	h.interlaced = (config.p[6] & 0xC0) == 0x40;

	/* The base layer's first SPS describes the same picture in full, as a decoder reads it. */
	lf_video_header_reset(&sps);
	if (find_hevc_base_sps(config, arena, &sps))
	{
		*out = sps;
	}
	else
	{
		*out = h;
	}
	return true;
}

bool lf_parse_av1_sequence(dd_view_u8 obus, dd_arena* arena, lf_video_header* out)
{
	size_t at = 0;

	while (at < obus.len)
	{
		const uint8_t header = obus.p[at];
		uint8_t type;
		size_t start;
		uint64_t size;
		uint64_t available;

		if ((header & 0x80) != 0)
		{
			return false;
		}

		type = (header >> 3) & 0x0F;
		/* The header, and its extension byte when obu_extension_flag is set. */
		start = at + ((header & 0x04) != 0 ? 2 : 1);
		if (start > obus.len)
		{
			return false;
		}

		size = obus.len - start;
		if ((header & 0x02) != 0 && !read_leb128(obus, &start, &size))
		{
			return false;
		}

		available = obus.len - start;
		if (type == 1)
		{
			const uint64_t take = size < available ? size : available;
			return read_sequence_header_obu(arena, lf_view_u8_sub(obus, start, (size_t)take), out);
		}
		if (size > available)
		{
			return false;
		}

		at = start + (size_t)size;
	}

	return false;
}

bool lf_parse_av1_config(dd_view_u8 config, dd_arena* arena, lf_video_header* out)
{
	uint32_t profile;
	uint8_t flags;
	bool high_bitdepth;
	bool twelve_bit;
	lf_video_header h;
	lf_video_header sequence;

	/* The marker bit and version 1. */
	if (config.len < 4 || config.p[0] != 0x81)
	{
		return false;
	}

	profile = config.p[1] >> 5;
	if (profile > 2)
	{
		return false;
	}

	flags = config.p[2];
	high_bitdepth = (flags & 0x40) != 0;
	twelve_bit = (flags & 0x20) != 0;

	lf_video_header_reset(&h);
	set_profile(arena, &h.profile, av1_profile(profile));
	h.bit_depth = (uint8_t)(high_bitdepth ? (profile == 2 && twelve_bit ? 12 : 10) : 8);

	/* monochrome, then chroma_subsampling_x and chroma_subsampling_y. */
	if ((flags & 0x10) != 0)
	{
		h.chroma = LF_CHROMA_FORMAT_GRAY;
	}
	else if ((flags & 0x0C) == 0x0C)
	{
		h.chroma = LF_CHROMA_FORMAT_YUV420;
	}
	else if ((flags & 0x0C) == 0x08)
	{
		h.chroma = LF_CHROMA_FORMAT_YUV422;
	}
	else if ((flags & 0x0C) == 0)
	{
		h.chroma = LF_CHROMA_FORMAT_YUV444;
	}

	/* A sequence header among the configOBUs says all of this and more. */
	lf_video_header_reset(&sequence);
	if (lf_parse_av1_sequence(lf_view_u8_from(config, 4), arena, &sequence))
	{
		*out = sequence;
	}
	else
	{
		*out = h;
	}
	return true;
}

bool lf_parse_vp_config(dd_view_u8 config, dd_arena* arena, lf_video_header* out)
{
	uint8_t profile;
	uint8_t depth;
	uint8_t subsampling;
	lf_video_header h;

	if (config.len < 6)
	{
		return false;
	}

	profile = config.p[0];
	depth = config.p[2] >> 4;
	subsampling = (config.p[2] >> 1) & 7;
	if (profile > 3 || (depth != 8 && depth != 10 && depth != 12) || subsampling > 3)
	{
		return false;
	}

	lf_video_header_reset(&h);
	set_numbered_profile(arena, &h.profile, profile);
	h.bit_depth = depth;
	/* 0 and 1 are both 4:2:0, the chroma sited differently. */
	h.chroma = subsampling < 2    ? LF_CHROMA_FORMAT_YUV420
	           : subsampling == 2 ? LF_CHROMA_FORMAT_YUV422
	                              : LF_CHROMA_FORMAT_YUV444;
	h.full_range = (config.p[2] & 1) != 0;
	set_colour(&h, config.p[3], config.p[4], config.p[5]);
	rgb_if_identity(&h);
	*out = h;
	return true;
}

bool lf_parse_vp9_frame(dd_view_u8 frame, dd_arena* arena, lf_video_header* out)
{
	lf_bit_reader b = bits_of(frame);
	lf_video_header h;
	uint32_t low;
	uint32_t profile;
	bool key_frame;
	bool show_frame;
	bool error_resilient;
	uint64_t width;
	uint64_t height;

	lf_video_header_reset(&h);

	if (lf_bits_u(&b, 2) != 2)
	{
		return false;
	}

	low = lf_bits_u(&b, 1);
	profile = lf_bits_u(&b, 1) << 1 | low;
	if (profile == 3 && lf_bits_flag(&b))
	{
		return false;
	}

	/* show_existing_frame: a frame decoded before, which says nothing more. */
	if (lf_bits_flag(&b))
	{
		return false;
	}

	key_frame = !lf_bits_flag(&b);
	show_frame = lf_bits_flag(&b);
	error_resilient = lf_bits_flag(&b);
	set_numbered_profile(arena, &h.profile, profile);

	if (key_frame)
	{
		if (lf_bits_u(&b, 24) != vp9_sync_code || !read_vp9_color_config(&b, profile, &h))
		{
			return false;
		}
	}
	else
	{
		/* intra_only, for a frame not shown; then reset_frame_context. */
		const bool intra_only = !show_frame && lf_bits_flag(&b);
		if (!error_resilient)
		{
			lf_bits_skip(&b, 2);
		}

		if (intra_only)
		{
			if (lf_bits_u(&b, 24) != vp9_sync_code)
			{
				return false;
			}

			if (profile > 0)
			{
				if (!read_vp9_color_config(&b, profile, &h))
				{
					return false;
				}
			}
			else
			{
				/* Profile 0's intra-only frames are BT.601 4:2:0 at 8 bits, without saying so. */
				h.bit_depth = 8;
				h.chroma = LF_CHROMA_FORMAT_YUV420;
				h.matrix = 5;
			}

			lf_bits_skip(&b, 8);
		}
		else
		{
			uint32_t i;

			/* refresh_frame_flags, and each reference's index and sign bias. */
			lf_bits_skip(&b, 8 + 3 * 4);

			/* found_ref: the size of a reference frame, which is not in this one. */
			for (i = 0; i < 3; ++i)
			{
				if (lf_bits_flag(&b))
				{
					return false;
				}
			}
		}
	}

	width = (uint64_t)lf_bits_u(&b, 16) + 1;
	height = (uint64_t)lf_bits_u(&b, 16) + 1;
	if (b.overrun || !valid_size(width, height))
	{
		return false;
	}

	set_size(&h, width, height);
	*out = h;
	return true;
}

bool lf_parse_vp8_frame(dd_view_u8 frame, dd_arena* arena, lf_video_header* out)
{
	uint16_t width;
	uint16_t height;
	uint32_t version;
	lf_video_header h;

	/* The frame tag, whose low bit is clear for a key frame, then a key frame's start code. */
	if (frame.len < 10 || (frame.p[0] & 1) != 0 || frame.p[3] != 0x9D || frame.p[4] != 0x01 || frame.p[5] != 0x2A)
	{
		return false;
	}

	/* The top two bits of each are an upscaling a player may apply, not the coded size. */
	width = lf_load_le16(frame.p + 6) & 0x3FFFu;
	height = lf_load_le16(frame.p + 8) & 0x3FFFu;
	if (width == 0 || height == 0)
	{
		return false;
	}

	lf_video_header_reset(&h);
	h.width = width;
	h.height = height;
	h.chroma = LF_CHROMA_FORMAT_YUV420;
	h.bit_depth = 8;

	version = (frame.p[0] >> 1) & 7u;
	if (version <= 3)
	{
		set_numbered_profile(arena, &h.profile, version);
	}

	*out = h;
	return true;
}

bool lf_parse_mpeg4_video(dd_view_u8 data, dd_arena* arena, lf_video_header* out)
{
	lf_video_header h;
	uint32_t verid = 1u;
	size_t at;

	lf_video_header_reset(&h);

	for (at = find_start_code(data, 0); at + 4 <= data.len;)
	{
		const uint8_t code = data.p[at + 3];
		const size_t next = find_start_code(data, at + 4);
		const dd_view_u8 body = lf_view_u8_sub(data, at + 4, next - (at + 4));

		/* The visual object sequence's profile and level, a visual object, a video object layer. */
		if (code == 0xB0 && body.len != 0)
		{
			set_profile(arena, &h.profile, mpeg4_profiles[body.p[0] >> 4]);
		}
		else if (code == 0xB5)
		{
			read_visual_object(body, &verid, &h);
		}
		else if (code >= 0x20 && code <= 0x2F)
		{
			return read_video_object_layer(body, verid, h, out);
		}

		at = next;
	}

	return false;
}

bool lf_parse_mpeg12_video(dd_view_u8 data, dd_arena* arena, lf_video_header* out)
{
	size_t at;
	lf_bit_reader b;
	uint32_t width;
	uint32_t height;
	uint32_t aspect;
	uint32_t rate_code;
	size_t end;
	size_t next;
	bool follows;
	bool extension;
	lf_video_header h;

	at = find_start_code(data, 0);
	while (at + 4 <= data.len && data.p[at + 3] != sequence_header_code)
	{
		at = find_start_code(data, at + 3);
	}
	if (at + 4 > data.len)
	{
		return false;
	}

	b = bits_of(lf_view_u8_from(data, at + 4));
	width = lf_bits_u(&b, 12);
	height = lf_bits_u(&b, 12);
	aspect = lf_bits_u(&b, 4);
	rate_code = lf_bits_u(&b, 4);
	lf_bits_skip(&b, 18);
	if (!lf_bits_flag(&b))
	{
		return false;
	}

	/* vbv_buffer_size_value and constrained_parameters_flag, then the two quantiser matrices. */
	lf_bits_skip(&b, 10 + 1);
	if (lf_bits_flag(&b))
	{
		lf_bits_skip(&b, 64 * 8);
	}
	if (lf_bits_flag(&b))
	{
		lf_bits_skip(&b, 64 * 8);
	}
	if (b.overrun)
	{
		return false;
	}

	lf_video_header_reset(&h);
	h.chroma = LF_CHROMA_FORMAT_YUV420;
	h.bit_depth = 8;

	/* The header ends on a byte. An MPEG-2 sequence extension starts at the next start code; data that ends with the
	   header is MPEG-1, and anything there but a start code is damage. */
	end = at + 4 + (size_t)(b.position / 8);
	next = end;
	while (next < data.len && data.p[next] == 0)
	{
		++next;
	}

	follows = next < data.len;
	if (next > end && !follows)
	{
		return false;
	}
	if (follows && (next - end < 2 || data.p[next] != 1 || next + 1 >= data.len))
	{
		return false;
	}

	extension = follows && data.p[next + 1] == extension_start_code;
	if (extension && next + 2 >= data.len)
	{
		return false;
	}

	if (!extension || (data.p[next + 2] >> 4) != 1)
	{
		if (width == 0 || height == 0)
		{
			return false;
		}

		set_size(&h, width, height);
		if (aspect < sizeof mpeg1_pixel_aspects / sizeof mpeg1_pixel_aspects[0])
		{
			set_pixel_aspect(&h, mpeg1_pixel_aspects[aspect][0], mpeg1_pixel_aspects[aspect][1]);
		}
		set_mpeg_frame_rate(&h, rate_code, 1, 1);
		*out = h;
		return true;
	}

	{
		lf_bit_reader e = bits_of(lf_view_u8_from(data, next + 2));
		uint32_t indication;
		bool progressive;
		uint32_t chroma;
		uint32_t rate_numerator;
		uint32_t rate_denominator;

		lf_bits_skip(&e, 4);
		indication = lf_bits_u(&e, 8);
		progressive = lf_bits_flag(&e);
		chroma = lf_bits_u(&e, 2);
		width |= lf_bits_u(&e, 2) << 12;
		height |= lf_bits_u(&e, 2) << 12;
		/* bit_rate_extension, marker_bit, vbv_buffer_size_extension and low_delay. */
		lf_bits_skip(&e, 12 + 1 + 8 + 1);
		rate_numerator = lf_bits_u(&e, 2) + 1;
		rate_denominator = lf_bits_u(&e, 5) + 1;
		if (e.overrun || width == 0 || height == 0)
		{
			return false;
		}

		set_size(&h, width, height);
		set_profile(arena, &h.profile, mpeg2_profile(indication));
		h.interlaced = !progressive;
		/* 0 is reserved; FFmpeg takes it for 4:2:0. */
		if (chroma == 2)
		{
			h.chroma = LF_CHROMA_FORMAT_YUV422;
		}
		if (chroma == 3)
		{
			h.chroma = LF_CHROMA_FORMAT_YUV444;
		}

		if (aspect == 1)
		{
			set_pixel_aspect(&h, 1, 1);
		}
		else if (aspect < sizeof mpeg2_display_aspects / sizeof mpeg2_display_aspects[0])
		{
			set_pixel_aspect(&h, (uint32_t)mpeg2_display_aspects[aspect][0] * height,
			                 (uint32_t)mpeg2_display_aspects[aspect][1] * width);
		}

		set_mpeg_frame_rate(&h, rate_code, rate_numerator, rate_denominator);
		read_sequence_display_extension(data, next + 2 + 6, &h);
		*out = h;
		return true;
	}
}

bool lf_parse_jpeg_frame(dd_view_u8 data, dd_arena* arena, lf_video_header* out)
{
	jpeg_markers markers;
	size_t at = 2;

	if (data.len < 2 || data.p[0] != 0xFF || data.p[1] != 0xD8)
	{
		return false;
	}

	markers.polarity = 0;
	markers.adobe_transform = -1;
	markers.itu601 = false;

	for (;;)
	{
		uint8_t marker;
		uint16_t length;
		dd_view_u8 segment;

		/* A marker is FF and a code, after any fill bytes. Bytes before it that are not one are passed over, as
		   decoders pass over them. */
		while (at < data.len && data.p[at] != 0xFF)
		{
			++at;
		}
		while (at < data.len && data.p[at] == 0xFF)
		{
			++at;
		}
		if (at >= data.len)
		{
			return false;
		}

		marker = data.p[at++];
		/* 00 is no marker; TEM, RSTn and SOI stand alone. The image ends, or its scan begins, before any frame
		   header. */
		if (marker == 0x00 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8))
		{
			continue;
		}
		if (marker == 0xD9 || marker == 0xDA)
		{
			return false;
		}

		if (data.len - at < 2)
		{
			return false;
		}

		length = lf_load_be16(data.p + at);
		if (length < 2 || data.len - at < length)
		{
			return false;
		}

		segment = lf_view_u8_sub(data, at + 2, (size_t)length - 2u);
		at += length;

		if (is_frame_header(marker))
		{
			return read_jpeg_frame_header(arena, marker, segment, &markers, out);
		}

		if (marker == 0xE0 && segment.len >= 5 && bytes_start_with(segment, "AVI1"))
		{
			markers.polarity = segment.p[4];
		}
		else if (marker == 0xEE && segment.len >= 12 && bytes_start_with(segment, "Adobe"))
		{
			markers.adobe_transform = segment.p[11];
		}
		else if (marker == 0xFE && bytes_start_with(segment, "CS=ITU601"))
		{
			markers.itu601 = true;
		}
	}
}

bool lf_parse_theora_header(dd_view_u8 data, dd_arena* arena, lf_video_header* out)
{
	lf_bit_reader b;
	uint32_t frame_width;
	uint32_t frame_height;
	uint32_t width;
	uint32_t height;
	uint32_t x;
	uint32_t y;
	uint32_t rate_numerator;
	uint32_t rate_denominator;
	uint32_t aspect_numerator;
	uint32_t aspect_denominator;
	uint32_t colour_space;
	uint32_t pixel_format;
	lf_video_header h;

	(void)arena;

	/* The identification header of Theora 3.2, the only version the specification reads. */
	if (data.len < 42 || data.p[0] != 0x80 || !bytes_start_with(lf_view_u8_from(data, 1), "theora") || data.p[7] != 3 ||
	    data.p[8] != 2)
	{
		return false;
	}

	b = bits_of(lf_view_u8_from(data, 10));
	frame_width = lf_bits_u(&b, 16) * 16;
	frame_height = lf_bits_u(&b, 16) * 16;
	width = lf_bits_u(&b, 24);
	height = lf_bits_u(&b, 24);
	x = lf_bits_u(&b, 8);
	y = lf_bits_u(&b, 8);
	rate_numerator = lf_bits_u(&b, 32);
	rate_denominator = lf_bits_u(&b, 32);
	aspect_numerator = lf_bits_u(&b, 24);
	aspect_denominator = lf_bits_u(&b, 24);
	colour_space = lf_bits_u(&b, 8);
	/* The nominal bit rate, the quality and the keyframe granule shift. */
	lf_bits_skip(&b, 24 + 6 + 5);
	pixel_format = lf_bits_u(&b, 2);

	/* The picture lies within the frame of whole macroblocks; pixel format 1 is reserved. */
	if (width > frame_width || height > frame_height || x > frame_width - width || y > frame_height - height)
	{
		return false;
	}
	if (pixel_format == 1 || !valid_size(width, height))
	{
		return false;
	}

	lf_video_header_reset(&h);
	set_size(&h, width, height);
	h.bit_depth = 8;
	h.chroma = pixel_format == 0   ? LF_CHROMA_FORMAT_YUV420
	           : pixel_format == 2 ? LF_CHROMA_FORMAT_YUV422
	                               : LF_CHROMA_FORMAT_YUV444;
	set_pixel_aspect(&h, aspect_numerator, aspect_denominator);
	if (rate_numerator != 0 && rate_denominator != 0)
	{
		h.frame_rate = (double)rate_numerator / rate_denominator;
	}

	/* Rec. 470M and 470BG, as FFmpeg reads them: their primaries, BT.601's matrix and BT.709's transfer. */
	if (colour_space == 1 || colour_space == 2)
	{
		h.color_primaries = (uint8_t)(colour_space == 1 ? 4 : 5);
		h.transfer = 1;
		h.matrix = 5;
	}

	*out = h;
	return true;
}

bool lf_parse_dv_frame(dd_view_u8 data, dd_arena* arena, lf_video_header* out)
{
	bool fifty;
	bool consumer;
	bool vaux;
	uint32_t signal_type;
	bool hd;
	lf_video_header h;

	(void)arena;

	/* The header block: section type 0, the first DIF sequence, block 0; and the bit after DSF clear. */
	if (data.len < 5 || (data.p[0] & 0xE0) != 0 || (data.p[1] & 0xF0) != 0 || data.p[2] != 0 || (data.p[3] & 0x40) != 0)
	{
		return false;
	}

	/* DSF: the 625/50 system. APT: 0 for IEC 61834, the consumer format; SMPTE 314M and 370M otherwise. */
	fifty = (data.p[3] & 0x80) != 0;
	consumer = (data.p[4] & 7) == 0;

	/* With the first six blocks come the VAUX source pack, whose signal type tells the 50 Mbps and HD formats from the
	   25 Mbps one, and the source control pack. The header block alone reads as 25 Mbps. */
	vaux = data.len >= 6 * dif_block && (data.p[5 * dif_block] & 0xE0) == 0x40;
	signal_type = vaux && data.p[source_pack] == 0x60 ? (uint32_t)data.p[source_pack + 3] & 0x1Fu : 0u;
	hd = signal_type == 0x14 || signal_type == 0x18;

	lf_video_header_reset(&h);
	h.bit_depth = 8;
	h.chroma = LF_CHROMA_FORMAT_YUV422;
	h.frame_rate = fifty ? 25.0 : 30000.0 / 1001;

	switch (signal_type)
	{
	case 0:
	case 1:
		/* Type 1 is IEC 61883-5's, for 625/50 alone. IEC 61834 samples the 625/50 system at 4:2:0, and the rest of 25
		   Mbps DV is 4:1:1. */
		if (signal_type == 1 && !fifty)
		{
			return false;
		}
		set_size(&h, 720, fifty ? 576 : 480);
		h.chroma = fifty && (consumer || signal_type == 1) ? LF_CHROMA_FORMAT_YUV420 : LF_CHROMA_FORMAT_YUV411;
		break;
	case 4: set_size(&h, 720, fifty ? 576 : 480); break;
	case 0x14:
		set_size(&h, fifty ? 1440 : 1280, 1080);
		h.interlaced = true;
		break;
	case 0x18:
		set_size(&h, 960, 720);
		h.frame_rate = fifty ? 50.0 : 60000.0 / 1001;
		break;
	default: return false;
	}

	if (vaux && data.p[control_pack] == 0x61)
	{
		/* DISP: 2 is 16:9, and so is 7 in the consumer format. Each gives FFmpeg's pixel shape for 525/60, 625/50,
		   1080i at 60 Hz or the other HD formats, a 4:3 display's and then a 16:9 one's. IL marks an interlaced
		   picture, which the HD formats state by their size. */
		static const uint32_t pixel_aspects[4][4] = {{8, 9, 32, 27}, {16, 15, 64, 45}, {1, 1, 3, 2}, {1, 1, 4, 3}};
		const uint8_t display = data.p[control_pack + 2] & 7;
		const bool wide = display == 2 || (consumer && display == 7);
		const uint32_t* shapes = pixel_aspects[!hd ? (fifty ? 1 : 0) : (signal_type == 0x14 && !fifty ? 2 : 3)];

		set_pixel_aspect(&h, shapes[wide ? 2 : 0], shapes[wide ? 3 : 1]);
		if (!hd)
		{
			h.interlaced = (data.p[control_pack + 3] & 0x10) != 0;
		}
	}

	*out = h;
	return true;
}

static bool parse_vc1_sequence(dd_view_u8 data, dd_arena* temp, dd_arena* arena, lf_video_header* out);

/* Each unit is unescaped in a temporary arena, given back once the sequence is read: the header keeps only what was
   parsed from them. */
bool lf_parse_vc1_sequence(dd_view_u8 data, dd_arena* arena, lf_video_header* out)
{
	dd_arena temp;
	dd_allocator temp_alloc;
	bool ok;

	lf_temp_arena_init(&temp, arena, &temp_alloc, 0);
	ok = parse_vc1_sequence(data, &temp, arena, out);
	lf_media_free_temp(arena, &temp);
	return ok;
}

static bool parse_vc1_sequence(dd_view_u8 data, dd_arena* temp, dd_arena* arena, lf_video_header* out)
{
	lf_video_header h;
	vc1_state s;
	size_t first;
	bool opens_with_sequence;

	lf_video_header_reset(&h);
	memset(&s, 0, sizeof s);

	/* Without the FourCC the bytes tell the two layouts apart. The Advanced profile's record is start codes, which
	   FFmpeg looks for anywhere in a record of 16 bytes or more, and which open one after at most a byte; STRUCT_C is 4
	   bytes, 8 with a sprite, and perhaps a version byte. */
	first = find_vc1_start_code(data, 0);
	opens_with_sequence = first < data.len && first <= 1 && data.p[first + 3] == vc1_sequence_header_code;

	if (first < data.len && (data.len >= vc1_least_record || opens_with_sequence))
	{
		size_t start;
		bool sequence = false;
		bool entry_point = false;

		if (data.len < vc1_least_record)
		{
			return false;
		}

		/* Each sequence header and entry point in turn, a later one over an earlier; FFmpeg needs one of each. */
		for (start = first; start < data.len;)
		{
			const size_t next = find_vc1_start_code(data, start + 4);
			const uint8_t code = data.p[start + 3];

			if (next > start + 4 && (code == vc1_sequence_header_code || code == vc1_entry_point_code))
			{
				const dd_view_u8 unit = vc1_unescape(temp, lf_view_u8_sub(data, start + 4, next - start - 4));
				lf_bit_reader b = bits_of(unit);

				if (code == vc1_sequence_header_code)
				{
					if (!read_vc1_sequence_header(arena, &b, &h, &s))
					{
						return false;
					}
					sequence = true;
				}
				else
				{
					if (!read_vc1_entry_point(&b, &s, &h))
					{
						return false;
					}
					entry_point = true;
				}
			}

			start = next;
		}

		if (!sequence || !entry_point)
		{
			return false;
		}
	}
	else
	{
		/* STRUCT_C, read as it lies. Its picture is the container's size, unless a sprite states one. */
		lf_bit_reader b = bits_of(data);
		if (!read_vc1_sequence_header(arena, &b, &h, &s))
		{
			return false;
		}
	}

	finish_vc1(&h, &s);
	*out = h;
	return true;
}

void lf_for_each_annexb_nal(dd_view_u8 data, lf_nal_visitor visit, void* ctx)
{
	size_t at;

	for (at = find_start_code(data, 0); at < data.len;)
	{
		/* A NAL unit ends where three zeros or the next start code begin, and zeros at its end are padding. */
		const size_t start = at + 3;
		size_t end = start;
		size_t last;

		while (end + 3 <= data.len && !(data.p[end] == 0 && data.p[end + 1] == 0 && data.p[end + 2] <= 1))
		{
			++end;
		}
		if (end + 3 > data.len)
		{
			end = data.len;
		}

		last = end;
		while (last > start && data.p[last - 1] == 0)
		{
			--last;
		}
		if (last > start && !visit(ctx, lf_view_u8_sub(data, start, last - start)))
		{
			return;
		}

		at = find_start_code(data, end);
	}
}
