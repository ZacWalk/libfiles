// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The audio codec headers the media scanners read - AAC, MPEG audio, AC-3 and E-AC-3, DTS, Opus,
// Vorbis, FLAC, ALAC and Speex - the Windows structures that describe a stream in AVI, ASF, WAV and
// Matroska, and the tables that name a codec from the identifiers containers give it.

#include "media_internal.h"
#include "scan_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* ---- AAC
   ---------------------------------------------------------------------------------------------------------- */

/* The ISO 14496-3 audio object types the configs below are read by. */
enum
{
	aot_main = 1,
	aot_lc = 2,
	aot_ssr = 3,
	aot_ltp = 4,
	aot_sbr = 5,
	aot_scalable = 6,
	aot_er_lc = 17,
	aot_er_ltp = 19,
	aot_er_scalable = 20,
	aot_er_bsac = 22,
	aot_er_ld = 23,
	aot_ps = 29,
	aot_er_eld = 39,
	aot_usac = 42,
};

/* A set of object types, a bit each. Types past 63 are in no set. */
static bool is_one_of(uint64_t set, uint32_t type)
{
	return type < 64 && ((set >> type) & 1) != 0;
}

/* The object types a GASpecificConfig follows; the error-resilient ones, whose config ends with an epConfig; and those
   an HE-AAC stream's AAC core may have. */
static const uint64_t general_audio_types = (UINT64_C(1) << 1) | (UINT64_C(1) << 2) | (UINT64_C(1) << 3) |
                                            (UINT64_C(1) << 4) | (UINT64_C(1) << 6) | (UINT64_C(1) << 7) |
                                            (UINT64_C(1) << 17) | (UINT64_C(1) << 19) | (UINT64_C(1) << 20) |
                                            (UINT64_C(1) << 21) | (UINT64_C(1) << 22) | (UINT64_C(1) << 23);
static const uint64_t error_resilient_types = (UINT64_C(1) << 17) | (UINT64_C(1) << 19) | (UINT64_C(1) << 20) |
                                              (UINT64_C(1) << 21) | (UINT64_C(1) << 22) | (UINT64_C(1) << 23) |
                                              (UINT64_C(1) << 24) | (UINT64_C(1) << 25) | (UINT64_C(1) << 26) |
                                              (UINT64_C(1) << 27) | (UINT64_C(1) << 39);
static const uint64_t aac_core_types = (UINT64_C(1) << 1) | (UINT64_C(1) << 2) | (UINT64_C(1) << 3) |
                                       (UINT64_C(1) << 4) | (UINT64_C(1) << 6) | (UINT64_C(1) << 17) |
                                       (UINT64_C(1) << 19) | (UINT64_C(1) << 20) | (UINT64_C(1) << 23);

static bool reserved_object_type(uint32_t type)
{
	return type == 0 || type == 10 || type == 11 || type == 18 || type > 46;
}

static const uint32_t aac_sample_rates[16] = {
	96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350, 0, 0, 0,
};

/* USAC fills some of the indices AAC reserves; 31 escapes to an explicit rate. */
static const uint32_t usac_sample_rates[32] = {
	96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350, 0, 0, 57600,
	51200, 40000, 38400, 34150, 28800, 25600, 20000, 19200, 17075, 14400, 12800, 9600, 0,    0, 0, 0,
};

/* The channels a channelConfiguration stands for. Zero for 0, whose program_config_element counts them, and for the
   reserved 8 to 10 and 15. */
static const uint8_t aac_channels[16] = {0, 1, 2, 3, 4, 5, 6, 8, 0, 0, 0, 7, 8, 24, 8, 0};

/* The profile an object type names, or NULL for one none is named for. */
static const char* aac_profile(uint32_t type)
{
	switch (type)
	{
	case aot_main: return "Main";
	case aot_lc: return "LC";
	case aot_ssr: return "SSR";
	case aot_ltp: return "LTP";
	case aot_er_ld: return "LD";
	case aot_er_eld: return "ELD";
	case aot_usac: return "xHE-AAC";
	default: return NULL;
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

static lf_bit_reader bits_of(dd_view_u8 data)
{
	lf_bit_reader b;
	b.data = data;
	b.position = 0;
	b.overrun = false;
	return b;
}

static uint32_t read_object_type(lf_bit_reader* b)
{
	const uint32_t type = lf_bits_u(b, 5);
	return type == 31 ? 32 + lf_bits_u(b, 6) : type;
}

/* A samplingFrequencyIndex, or the 24-bit frequency 15 escapes to. Zero for a reserved index. */
static uint32_t read_sampling_frequency(lf_bit_reader* b)
{
	const uint32_t index = lf_bits_u(b, 4);
	return index == 15 ? lf_bits_u(b, 24) : aac_sample_rates[index];
}

/* USAC's escapedValue(): a field that grows by a second, then a third, when the one before is full. */
static uint32_t read_escaped_value(lf_bit_reader* b, uint32_t first, uint32_t second, uint32_t third)
{
	uint32_t value = lf_bits_u(b, first);
	uint32_t more;

	if (value != (1u << first) - 1)
	{
		return value;
	}

	more = lf_bits_u(b, second);
	value += more;
	if (more == (1u << second) - 1)
	{
		value += lf_bits_u(b, third);
	}
	return value;
}

/* A program_config_element's output channels: one for each single channel and LFE element, two for each channel pair;
   coupling channels are not output. Its byte alignment counts from the start of the reader's data, where the
   AudioSpecificConfig or the raw data block that holds it begins. */
static uint32_t read_program_config_channels(lf_bit_reader* b)
{
	uint32_t front;
	uint32_t side;
	uint32_t back;
	uint32_t lfe;
	uint32_t data;
	uint32_t coupling;
	uint32_t channels;
	uint32_t i;

	lf_bits_skip(b, 4 + 2 + 4);
	front = lf_bits_u(b, 4);
	side = lf_bits_u(b, 4);
	back = lf_bits_u(b, 4);
	lfe = lf_bits_u(b, 2);
	data = lf_bits_u(b, 3);
	coupling = lf_bits_u(b, 4);

	if (lf_bits_flag(b))
	{
		lf_bits_skip(b, 4);
	}
	if (lf_bits_flag(b))
	{
		lf_bits_skip(b, 4);
	}
	if (lf_bits_flag(b))
	{
		lf_bits_skip(b, 3);
	}

	channels = lfe;

	for (i = front + side + back; i > 0; --i)
	{
		channels += lf_bits_flag(b) ? 2u : 1u;
		lf_bits_skip(b, 4);
	}

	lf_bits_skip(b, 4 * (uint64_t)(lfe + data) + 5 * (uint64_t)coupling);
	lf_bits_align(b);
	lf_bits_skip(b, 8 * (uint64_t)lf_bits_u(b, 8));
	return channels;
}

/* A GASpecificConfig: the frame length, and the channels of the program_config_element that a channelConfiguration of 0
   brings. */
static bool read_ga_specific_config(lf_bit_reader* b, uint32_t type, uint32_t channel_configuration, uint32_t* channels,
                                    uint32_t* frame_length)
{
	const bool short_frames = lf_bits_flag(b);
	bool extension;

	*frame_length = type == aot_er_ld ? (short_frames ? 480u : 512u) : (short_frames ? 960u : 1024u);
	if (lf_bits_flag(b))
	{
		lf_bits_skip(b, 14);
	}
	extension = lf_bits_flag(b);
	if (channel_configuration == 0)
	{
		*channels = read_program_config_channels(b);
	}
	if (type == aot_scalable || type == aot_er_scalable)
	{
		lf_bits_skip(b, 3);
	}

	if (extension)
	{
		if (type == aot_er_bsac)
		{
			lf_bits_skip(b, 5 + 11);
		}
		if (type == aot_er_lc || type == aot_er_ltp || type == aot_er_scalable || type == aot_er_ld)
		{
			lf_bits_skip(b, 3);
		}
		lf_bits_skip(b, 1);
	}

	return !b->overrun;
}

/* A UsacConfig's rate, channels and output frame length; its decoder configuration is not read. */
static bool read_usac_config(lf_bit_reader* b, lf_audio_header* h)
{
	static const uint32_t output_frame_lengths[5] = {768, 1024, 2048, 2048, 4096};
	const uint32_t index = lf_bits_u(b, 5);
	const uint32_t rate = index == 31 ? lf_bits_u(b, 24) : usac_sample_rates[index];
	const uint32_t core_sbr_frame_length = lf_bits_u(b, 3);
	const uint32_t channel_configuration = lf_bits_u(b, 5);
	uint32_t channels = 0;

	if (channel_configuration == 0)
	{
		channels = read_escaped_value(b, 5, 8, 16);
	}
	else if (channel_configuration < 16)
	{
		channels = aac_channels[channel_configuration];
	}

	if (b->overrun || rate == 0 || core_sbr_frame_length > 4 || channels > 64)
	{
		return false;
	}

	h->sample_rate = rate;
	h->channels = channels;
	h->samples_per_frame = output_frame_lengths[core_sbr_frame_length];
	return true;
}

/* The extension an encoder appends to a config that older decoders read as plain AAC: SBR, and PS with it, signalled
   after a sync word rather than by the object type. Taken whole or not at all. */
static void read_sync_extension(lf_bit_reader b, uint32_t* extension_rate, bool* sbr, bool* ps)
{
	uint32_t type;
	uint32_t rate;
	bool parametric_stereo = false;

	if (lf_bits_u(&b, 11) != 0x2B7)
	{
		return;
	}

	type = read_object_type(&b);
	if ((type != aot_sbr && type != aot_er_bsac) || !lf_bits_flag(&b))
	{
		return;
	}

	rate = read_sampling_frequency(&b);

	if (type == aot_sbr)
	{
		if (lf_bits_remaining(&b) >= 12 && lf_bits_u(&b, 11) == 0x548)
		{
			parametric_stereo = lf_bits_flag(&b);
		}
	}
	else
	{
		lf_bits_skip(&b, 4);
	}

	if (b.overrun || rate == 0)
	{
		return;
	}
	*extension_rate = rate;
	*sbr = true;
	*ps = parametric_stereo;
}

/* ---- AC-3 and E-AC-3
   ---------------------------------------------------------------------------------------------- */

static const uint32_t ac3_sample_rates[3] = {48000, 44100, 32000};
static const uint32_t ac3_bit_rates[19] = {32,  40,  48,  56,  64,  80,  96,  112, 128, 160,
                                           192, 224, 256, 320, 384, 448, 512, 576, 640};
static const uint32_t eac3_blocks[4] = {1, 2, 3, 6};

/* Channel locations as E-AC-3's custom channel map numbers them - left, centre, right, the surrounds, then the pairs
   and singles past 5.1, LFE last - so that the channels a dependent substream adds are counted against those its
   independent substream's acmod and lfeon give. */
enum
{
	location_l = 1 << 0,
	location_c = 1 << 1,
	location_r = 1 << 2,
	location_ls = 1 << 3,
	location_rs = 1 << 4,
	location_cs = 1 << 7,
	location_lfe2 = 1 << 14,
	location_lfe = 1 << 15,
	location_pairs = (1 << 5) | (1 << 6) | (1 << 9) | (1 << 10) | (1 << 11) | (1 << 13),
};

/* acmod 0 is two independent mono channels. */
static const uint16_t acmod_locations[8] = {
	location_l | location_r,
	location_c,
	location_l | location_r,
	location_l | location_c | location_r,
	location_l | location_r | location_cs,
	location_l | location_c | location_r | location_cs,
	location_l | location_r | location_ls | location_rs,
	location_l | location_c | location_r | location_ls | location_rs,
};

static uint32_t popcount16(uint32_t v)
{
	uint32_t n = 0;

	while (v != 0)
	{
		v &= v - 1;
		++n;
	}

	return n;
}

static uint32_t location_channels(uint16_t locations)
{
	return popcount16(locations) + popcount16((uint32_t)(locations & location_pairs));
}

static uint16_t standard_locations(uint32_t acmod, bool lfe)
{
	return (uint16_t)(acmod_locations[acmod] | (lfe ? location_lfe : 0));
}

/* chanmap's first bit, its most significant, is location 0. */
static uint16_t chanmap_locations(uint32_t chanmap)
{
	uint16_t locations = 0;
	uint32_t i;

	for (i = 0; i < 16; ++i)
	{
		if ((chanmap >> (15 - i)) & 1)
		{
			locations = (uint16_t)(locations | (1u << i));
		}
	}

	return locations;
}

/* dec3's chan_loc: bits 0 to 7, least significant first, are locations 5 to 12, and bit 8 is LFE2, as Diffractor's
   FFmpeg writes them. */
static uint16_t chan_loc_locations(uint32_t chan_loc)
{
	uint16_t locations = 0;
	uint32_t bit;

	for (bit = 0; bit < 8; ++bit)
	{
		if ((chan_loc >> bit) & 1)
		{
			locations = (uint16_t)(locations | (1u << (5 + bit)));
		}
	}

	if ((chan_loc >> 8) & 1)
	{
		locations = (uint16_t)(locations | location_lfe2);
	}
	return locations;
}

typedef struct ac3_sync_frame
{
	bool enhanced;
	/* E-AC-3's strmtyp: 0 independent, 1 dependent, 2 independent and converted from AC-3. */
	uint32_t stream_type;
	uint32_t substream;
	uint32_t bytes;
	uint32_t sample_rate;
	uint32_t blocks;
	uint32_t bit_rate;
	uint16_t locations;
} ac3_sync_frame;

/* A sync frame as it starts before any is read: six blocks, the rest zero. */
static void ac3_frame_reset(ac3_sync_frame* f)
{
	memset(f, 0, sizeof *f);
	f->blocks = 6;
}

static bool read_ac3_sync_frame(dd_view_u8 data, ac3_sync_frame* f)
{
	lf_bit_reader b;
	uint32_t bsid;
	uint32_t fscod;
	uint32_t acmod;
	uint32_t stream_type;
	uint32_t substream;
	uint32_t bytes;
	uint32_t rate;
	uint32_t blocks;
	uint16_t locations;
	bool lfe;

	if (data.len < 6 || data.p[0] != 0x0B || data.p[1] != 0x77)
	{
		return false;
	}

	/* bsid lies in the same bits in both syntaxes, and tells them apart. */
	bsid = data.p[5] >> 3;
	b = bits_of(lf_view_u8_from(data, 2));

	if (bsid <= 10)
	{
		uint32_t frmsizecod;
		uint32_t shift;
		uint32_t kbps;
		uint32_t words;

		lf_bits_skip(&b, 16);
		fscod = lf_bits_u(&b, 2);
		frmsizecod = lf_bits_u(&b, 6);
		lf_bits_skip(&b, 5 + 3);
		acmod = lf_bits_u(&b, 3);
		if ((acmod & 1) != 0 && acmod != 1)
		{
			lf_bits_skip(&b, 2);
		}
		if ((acmod & 4) != 0)
		{
			lf_bits_skip(&b, 2);
		}
		if (acmod == 2)
		{
			lf_bits_skip(&b, 2);
		}
		lfe = lf_bits_flag(&b);
		if (b.overrun || fscod == 3 || frmsizecod > 37)
		{
			return false;
		}

		/* bsid 9 and 10 halve and quarter the rate. */
		shift = bsid > 8 ? bsid - 8 : 0;
		kbps = ac3_bit_rates[frmsizecod / 2];
		/* Two-byte words: a 44.1 kHz frame rounds down, and the odd codes add one to it. */
		words = fscod == 0 ? 2 * kbps : fscod == 2 ? 3 * kbps : 96000 * kbps / 44100 + (frmsizecod & 1);

		ac3_frame_reset(f);
		f->bytes = 2 * words;
		f->sample_rate = ac3_sample_rates[fscod] >> shift;
		f->bit_rate = (kbps * 1000) >> shift;
		f->locations = standard_locations(acmod, lfe);
		return true;
	}

	if (bsid > 16)
	{
		return false;
	}

	stream_type = lf_bits_u(&b, 2);
	substream = lf_bits_u(&b, 3);
	bytes = 2 * (lf_bits_u(&b, 11) + 1);
	fscod = lf_bits_u(&b, 2);
	blocks = 6;

	if (fscod == 3)
	{
		const uint32_t reduced = lf_bits_u(&b, 2);
		if (reduced == 3)
		{
			return false;
		}
		rate = ac3_sample_rates[reduced] / 2;
	}
	else
	{
		blocks = eac3_blocks[lf_bits_u(&b, 2)];
		rate = ac3_sample_rates[fscod];
	}

	acmod = lf_bits_u(&b, 3);
	lfe = lf_bits_flag(&b);
	locations = standard_locations(acmod, lfe);
	lf_bits_skip(&b, 5);

	if (stream_type == 1)
	{
		lf_bits_skip(&b, 5);
		if (lf_bits_flag(&b))
		{
			lf_bits_skip(&b, 8);
		}

		if (acmod == 0)
		{
			lf_bits_skip(&b, 5);
			if (lf_bits_flag(&b))
			{
				lf_bits_skip(&b, 8);
			}
		}

		if (lf_bits_flag(&b))
		{
			locations = chanmap_locations(lf_bits_u(&b, 16));
		}
	}

	if (b.overrun || stream_type == 3 || bytes < 7)
	{
		return false;
	}

	ac3_frame_reset(f);
	f->enhanced = true;
	f->stream_type = stream_type;
	f->substream = substream;
	f->bytes = bytes;
	f->sample_rate = rate;
	f->blocks = blocks;
	f->bit_rate = (uint32_t)(UINT64_C(8) * bytes * rate / (UINT64_C(256) * blocks));
	f->locations = locations;
	return true;
}

/* ---- DTS
   ---------------------------------------------------------------------------------------------------------- */

static const uint8_t dts_channels[16] = {1, 2, 2, 2, 2, 3, 3, 4, 4, 5, 6, 6, 6, 7, 8, 8};
static const uint32_t dts_sample_rates[16] = {
	0, 8000, 16000, 32000, 0, 0, 11025, 22050, 44100, 0, 0, 12000, 24000, 48000, 96000, 192000,
};

/* RATE's nominal bit rates; the last three codes are open, variable and lossless, and say none. */
static const uint32_t dts_bit_rates[32] = {
	32000,   56000,   64000,   96000,   112000,  128000,  192000,  224000,  256000,  320000,  384000,
	448000,  512000,  576000,  640000,  768000,  896000,  1024000, 1152000, 1280000, 1344000, 1408000,
	1411200, 1472000, 1536000, 1920000, 2048000, 3072000, 3840000, 0,       0,       0,
};

enum
{
	dts_start_length = 16
};

/* The start of a DTS core frame as the 16-bit big-endian form holds it. Streams are also stored with their words
   little-endian, and with 14 bits in each word - as CD audio carries DTS - either way; FFmpeg accepts the 14-bit forms
   only where the bits after the sync word begin a normal frame. */
static size_t dts_core_start(dd_view_u8 data, uint8_t start[dts_start_length], bool* fourteen_bit)
{
	uint32_t signature;
	bool little;
	size_t count = 0;
	uint32_t pending = 0;
	uint32_t pending_bits = 0;
	size_t at;

	if (data.len < 6)
	{
		return 0;
	}

	signature = lf_load_be32(data.p);
	little = signature == 0xFE7F0180 || signature == 0xFF1F00E8;
	*fourteen_bit = signature == 0x1FFFE800 || signature == 0xFF1F00E8;

	if (signature == 0x1FFFE800 && (data.p[4] != 0x07 || (data.p[5] & 0xF0) != 0xF0))
	{
		return 0;
	}
	if (signature == 0xFF1F00E8 && ((data.p[4] & 0xF0) != 0xF0 || data.p[5] != 0x07))
	{
		return 0;
	}
	if (signature != 0x7FFE8001 && !little && !*fourteen_bit)
	{
		return 0;
	}

	for (at = 0; at + 1 < data.len && count < dts_start_length; at += 2)
	{
		const uint32_t word = little ? lf_load_le16(data.p + at) : lf_load_be16(data.p + at);

		if (!*fourteen_bit)
		{
			start[count++] = (uint8_t)(word >> 8);
			start[count++] = (uint8_t)word;
			continue;
		}

		pending = ((pending << 14) | (word & 0x3FFF)) & 0x3FFFFF;
		pending_bits += 14;

		while (pending_bits >= 8 && count < dts_start_length)
		{
			pending_bits -= 8;
			start[count++] = (uint8_t)(pending >> pending_bits);
		}
	}

	return count;
}

/* ---- Codec names and picture formats
   ------------------------------------------------------------------------------ */

/* The little-endian value of a FourCC, from its four characters as a table or a file spells it. */
static uint32_t fourcc_of_text(const char* s)
{
	const uint8_t* p = (const uint8_t*)s;
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t upper_fourcc(uint32_t fourcc)
{
	uint32_t upper = 0;
	uint32_t shift;

	for (shift = 0; shift < 32; shift += 8)
	{
		uint32_t c = (fourcc >> shift) & 0xFF;
		if (c >= 'a' && c <= 'z')
		{
			c -= 'a' - 'A';
		}
		upper |= c << shift;
	}

	return upper;
}

/* "0x" and four hex digits, as WAVE format tags are written. */
static void wave_tag_text(uint32_t tag, char* out)
{
	static const char digits[] = "0123456789ABCDEF";
	uint32_t i;

	out[0] = '0';
	out[1] = 'x';
	for (i = 0; i < 4; ++i)
	{
		out[2 + i] = digits[(tag >> (12 - 4 * i)) & 15];
	}
}

typedef struct numeric_fourcc
{
	uint32_t number;
	const char* codec;
} numeric_fourcc;

/* The compression values BITMAPINFOHEADER gives uncompressed and run-length pictures, and the MPEG FourCCs some writers
   store as numbers. */
static const numeric_fourcc numeric_fourccs[] = {
	{0x00000000, "rawvideo"}, {0x00000001, "msrle"}, {0x00000002, "msrle"}, {0x00000003, "rawvideo"},
	{0x00000004, "mpeg4"},    {0x10000001, "mpeg1"}, {0x10000002, "mpeg2"}, {0x10000004, "mpeg4"},
};

typedef struct fourcc_group
{
	const char* codec;
	/* FourCCs four characters each, as files store them, in FFmpeg's order where two would match. */
	const char* fourccs;
} fourcc_group;

/* The FourCCs FFmpeg reads AVI, ASF and Matroska's VfW video by, with HEVC's unofficial ones. */
static const fourcc_group fourcc_groups[] = {
	{"h264", "H264h264X264x264avc1DAVCSMV2VSSHQ264V264GAVCUMSVtshdINMC"},
	{"hevc", "HEVCH265HVC1"},
	{"h263", "H263X263T263L263VX1KZyGoM263lsvmU263VSM4"},
	{"h263i", "I263"},
	{"h261", "H261"},
	{"mpeg4", "FMP4DIVXDX50XVIDMP4SM4S2ZMP4DIV1BLZ0mp4vUMP4WV1FSEDGRMP43IV2WAWVFFDSFVFWDCODMVXMPM4VSMP4"
              "DXGMVIDMM4T3GEOXG264HDX4DM4VDMK2DYM4DIGIEPHVEM4AM4CCSN40VSPXULDXGEOVSIPPSM4VXVIXDreXQMP4PLV1"
              "GLV4GMP4MNM4GTM4"},
	{"msmpeg4v3", "MP43DIV3MPG3DIV5DIV6DIV4DVX3AP41COL1COL0"},
	{"msmpeg4v2", "MP42DIV2"},
	{"msmpeg4v1", "MPG4MP41"},
	{"wmv1", "WMV1"},
	{"wmv2", "WMV2GXVE"},
	{"wmv3", "WMV3"},
	{"wmv3image", "WMVP"},
	{"vc1", "WVC1WMVA"},
	{"vc1image", "WVP2"},
	{"dv", "dvsddvhddvh1dvsldv25dv50cdvcCDVHCDV5dvc dvcsdvispdvcSL25SLDVAVd1"},
	{"mpeg1", "mpg1PIM1BW10XMPG"},
	{"mpeg2", "mpg2MPEGPIM2VCR2DVR MMESLMP2slifEM2VM701M702M703M704M705mpgv"},
	{"mjpeg", "MJPGMSC2LJPGdmb1mjpaJR24JPGLjpegIJPGAVRnACDVQIVGSLMJCJPGIJLVMVJPAVI1AVI2MTSJZJPGMMJP"},
	{"jpegls", "MJLS"},
	{"huffyuv", "HFYU"},
	{"ffvhuff", "FFVH"},
	{"cyuv", "CYUV"},
	{"rawvideo", "I420YUY2Y210Y216Y416Y422V422Y410YUNVUYNVUYNYuyv12Vu12vuyyuvsyuv2P422YV12YV16YV24UYVYVYUY"
                 "IYUVAYUVY800Y8  HDYCYVU9VDTZY411NV12NV21Y41BY42BYUV9auv2YVYUYUYVI410I411I422I440I444J420J422"
                 "J440J444YUVAI40AI42ARGB2RV15RV16RV24RV32RGBAAV32GREYI09LI09BI29LI29BI49LI49BI0ALI0ABI2ALI2AB"
                 "I4ALI4ABI4FLI4FBI0CLI0CBI2CLI2CBI4CLI4CBI0FLI0FBv308v408v410y408"},
	{"frwu", "FRWU"},
	{"r10k", "R10k"},
	{"r210", "r210"},
	{"v210", "v210C210"},
	{"yuv4", "yuv4"},
	{"indeo3", "IV31IV32"},
	{"indeo4", "IV41"},
	{"indeo5", "IV50"},
	{"vp3", "VP31VP30"},
	{"vp4", "VP40"},
	{"vp5", "VP50"},
	{"vp6", "VP60VP61VP62"},
	{"vp6a", "VP6A"},
	{"vp6f", "VP6FFLV4"},
	{"vp7", "VP70VP71"},
	{"vp8", "VP80"},
	{"vp9", "VP90"},
	{"asv1", "ASV1"},
	{"asv2", "ASV2"},
	{"vcr1", "VCR1"},
	{"ffv1", "FFV1"},
	{"xan_wc4", "Xxan"},
	{"mimic", "LM20"},
	{"msrle", "mrle"},
	{"msvideo1", "MSVCmsvcCRAMcramWHAMwham"},
	{"cinepak", "cvid"},
	{"truemotion1", "DUCKPVEZ"},
	{"mszh", "MSZH"},
	{"zlib", "ZLIB"},
	{"snow", "SNOW"},
	{"4xm", "4XMV"},
	{"flv1", "FLV1S263"},
	{"flashsv", "FSV1"},
	{"svq1", "svq1"},
	{"tscc", "tscc"},
	{"ulti", "ULTI"},
	{"vixl", "VIXL"},
	{"qpeg", "QPEGQ1.0Q1.1"},
	{"loco", "LOCO"},
	{"wnv1", "WNV1YUV8"},
	{"aasc", "AAS4AASC"},
	{"indeo2", "RT21"},
	{"fraps", "FPS1"},
	{"theora", "theo"},
	{"truemotion2", "TM20"},
	{"truemotion2rt", "TR20"},
	{"cscd", "CSCD"},
	{"zmbv", "ZMBV"},
	{"kmvc", "KMVC"},
	{"cavs", "CAVS"},
	{"avs2", "AVS2"},
	{"jpeg2000", "mjp2MJ2CLJ2CLJ2KIPJ2AVj2"},
	{"vmnc", "VMnc"},
	{"targa", "tga "},
	{"png", "MPNGPNG1png "},
	{"cljr", "CLJR"},
	{"dirac", "drac"},
	{"rpza", "azprRPZArpza"},
	{"sp5x", "SP54"},
	{"aura", "AURA"},
	{"aura2", "AUR2"},
	{"dpx", "dpx "},
	{"kgv1", "KGV1"},
	{"lagarith", "LAGS"},
	{"amv", "AMVF"},
	{"utvideo", "ULRAULRGULY0ULY2ULY4ULH0ULH2ULH4UQY0UQY2UQRAUQRGUMY2UMH2UMY4UMH4UMRAUMRG"},
	{"vble", "VBLE"},
	{"escape130", "E130"},
	{"dxtory", "xtor"},
	{"zerocodec", "ZECO"},
	{"y41p", "Y41P"},
	{"flic", "AFLC"},
	{"mss1", "MSS1"},
	{"msa1", "MSA1"},
	{"tscc2", "TSC2"},
	{"mts2", "MTS2"},
	{"cllc", "CLLC"},
	{"mss2", "MSS2"},
	{"svq3", "SVQ3"},
	{"012v", "012va12v"},
	{"g2m", "G2M2G2M3G2M4G2M5"},
	{"fic", "FICV"},
	{"hqx", "CHQX"},
	{"tdsc", "TDSC"},
	{"hq_hqa", "CUVC"},
	{"rv40", "RV40"},
	{"screenpresso", "SPV1"},
	{"rscc", "RSCCISCC"},
	{"cfhd", "CFHD"},
	{"m101", "M101M102"},
	{"magicyuv", "MAGYM8RGM8RAM8G0M8Y0M8Y2M8Y4M8YAM0RAM0RGM0G0M0Y0M0Y2M0Y4M2RAM2RGM4RAM4RG"},
	{"ylc", "YLC0"},
	{"speedhq", "SHQ0SHQ1SHQ2SHQ3SHQ4SHQ5SHQ7SHQ9"},
	{"fmvc", "FMVC"},
	{"scpr", "SCPR"},
	{"clearvideo", "UCOD"},
	{"av1", "AV01"},
	{"mscc", "MSCC"},
	{"srgc", "SRGC"},
	{"imm4", "IMM4"},
	{"prosumer", "BT20"},
	{"mwsc", "MWSC"},
	{"wcmv", "WCMV"},
	{"rasc", "RASC"},
	{"hymt", "HYMT"},
	{"arbc", "ARBC"},
	{"agm", "AGM0AGM1AGM2AGM3AGM4AGM5AGM6AGM7"},
	{"lscr", "LSCR"},
	{"imm5", "IMM5"},
	{"imm6", "IMM6"},
	{"mvdv", "MVDV"},
	{"mvha", "MVHA"},
	{"mv30", "MV30"},
	{"notchlc", "nlc1"},
	{"vqc", "VQC1VQC2"},
	{"rtv1", "RTV1"},
	{"vmix", "VMX1"},
	{"lead", "LEAD"},
	{"evc", "evc1"},
	{"rv60", "RV60"},
};

static bool same_fourcc(uint32_t a, uint32_t b, bool ignore_case)
{
	return ignore_case ? upper_fourcc(a) == upper_fourcc(b) : a == b;
}

/* The codec a FourCC names among the numeric codes and then the lists, compared case-blind when ignore_case; "" when
   none does. */
static const char* find_fourcc(uint32_t fourcc, bool ignore_case)
{
	size_t i;
	size_t j;

	for (i = 0; i < sizeof numeric_fourccs / sizeof numeric_fourccs[0]; ++i)
	{
		if (same_fourcc(numeric_fourccs[i].number, fourcc, ignore_case))
		{
			return numeric_fourccs[i].codec;
		}
	}

	for (i = 0; i < sizeof fourcc_groups / sizeof fourcc_groups[0]; ++i)
	{
		const char* fourccs = fourcc_groups[i].fourccs;
		const size_t length = strlen(fourccs);

		for (j = 0; j < length; j += 4)
		{
			if (same_fourcc(fourcc_of_text(fourccs + j), fourcc, ignore_case))
			{
				return fourcc_groups[i].codec;
			}
		}
	}

	return "";
}

typedef struct wave_tag_entry
{
	uint16_t tag;
	const char* codec;
} wave_tag_entry;

/* The WAVE format tags FFmpeg knows, with raw AAC's and the Ogg Vorbis ACM codec's six modes. */
static const wave_tag_entry wave_tags[] = {
	{0x0001, "pcm"},
	{0x0002, "adpcm_ms"},
	{0x0003, "pcm"},
	{0x0006, "alaw"},
	{0x0007, "mulaw"},
	{0x000A, "wmavoice"},
	{0x0010, "adpcm_ima_oki"},
	{0x0011, "adpcm_ima_wav"},
	{0x0014, "adpcm_g726"},
	{0x0017, "adpcm_ima_oki"},
	{0x0020, "adpcm_yamaha"},
	{0x0022, "truespeech"},
	{0x0031, "gsm_ms"},
	{0x0032, "gsm_ms"},
	{0x0038, "amr_nb"},
	{0x0040, "adpcm_g726"},
	{0x0041, "g728"},
	{0x0042, "g723_1"},
	{0x0045, "adpcm_g726"},
	{0x0050, "mp2"},
	{0x0055, "mp3"},
	{0x0057, "amr_nb"},
	{0x0058, "amr_wb"},
	{0x0061, "adpcm_ima_dk4"},
	{0x0062, "adpcm_ima_dk3"},
	{0x0064, "adpcm_g726"},
	{0x0069, "adpcm_ima_xbox"},
	{0x0075, "metasound"},
	{0x0083, "g729"},
	{0x00FF, "aac"},
	{0x0100, "adpcm_rhetorex"},
	{0x0111, "g723_1"},
	{0x0125, "adpcm_sanyo"},
	{0x0130, "sipr"},
	{0x0135, "acelp.kelvin"},
	{0x0160, "wmav1"},
	{0x0161, "wmav2"},
	{0x0162, "wmapro"},
	{0x0163, "wmalossless"},
	{0x0165, "xma1"},
	{0x0166, "xma2"},
	{0x0180, "ftr"},
	{0x0200, "adpcm_ct"},
	{0x0215, "dvaudio"},
	{0x0216, "dvaudio"},
	{0x0270, "atrac3"},
	{0x028E, "msnsiren"},
	{0x028F, "adpcm_g722"},
	{0x0350, "misc4"},
	{0x0400, "adpcm_citrix"},
	{0x0401, "imc"},
	{0x0402, "iac"},
	{0x0500, "on2avc"},
	{0x0501, "on2avc"},
	{0x1500, "gsm_ms"},
	{0x1501, "truespeech"},
	{0x1600, "aac"},
	{0x1601, "aac"},
	{0x1602, "aac_latm"},
	{0x1610, "aac"},
	{0x2000, "ac3"},
	{0x2001, "dts"},
	{0x2048, "sonic"},
	{0x2222, "g729"},
	{0x4143, "aac"},
	{0x4180, "ftr"},
	{0x5346, "adpcm_swf"},
	{0x566F, "vorbis"},
	{0x594A, "xan_dpcm"},
	{0x674F, "vorbis"},
	{0x6750, "vorbis"},
	{0x6751, "vorbis"},
	{0x676F, "vorbis"},
	{0x6770, "vorbis"},
	{0x6771, "vorbis"},
	{0x6C75, "mulaw"},
	{0x706D, "aac"},
	{0x729A, "g729"},
	{0x8180, "ftr"},
	{0xA100, "g723_1"},
	{0xA106, "aac"},
	{0xA109, "speex"},
	{0xCD02, "g728"},
	{0xF1AC, "flac"},
};

/* The last twelve bytes of the GUIDs whose first four are a WAVE format tag, as a file stores them:
   KSDATAFORMAT_SUBTYPE_PCM and its kind, the ambisonic subtypes, and the base shifted by four bytes that some writers
   stored and FFmpeg reads too. */
static const uint8_t subtype_bases[3][12] = {
	{0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71},
	{0x21, 0x07, 0xD3, 0x11, 0x86, 0x44, 0xC8, 0xC1, 0xCA, 0x00, 0x00, 0x00},
	{0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA},
};

typedef struct wave_subformat
{
	uint8_t guid[16];
	const char* codec;
} wave_subformat;

/* Subformats that stand for no format tag. */
static const wave_subformat wave_subformats[] = {
	{{0x2C, 0x80, 0x6D, 0xE0, 0x46, 0xDB, 0xCF, 0x11, 0xB4, 0xD1, 0x00, 0x80, 0x5F, 0x6C, 0xBB, 0xEA}, "ac3"},
	{{0x2B, 0x80, 0x6D, 0xE0, 0x46, 0xDB, 0xCF, 0x11, 0xB4, 0xD1, 0x00, 0x80, 0x5F, 0x6C, 0xBB, 0xEA}, "mp2"},
	{{0xAF, 0x87, 0xFB, 0xA7, 0x02, 0x2D, 0xFB, 0x42, 0xA4, 0xD4, 0x05, 0xCD, 0x93, 0x84, 0x3B, 0xDD}, "eac3"},
	{{0xBF, 0xAA, 0x23, 0xE9, 0x58, 0xCB, 0x71, 0x44, 0xA1, 0x19, 0xFF, 0xFA, 0x01, 0xE4, 0xCE, 0x62}, "atrac3p"},
	{{0xD2, 0x42, 0xE1, 0x47, 0xBA, 0x36, 0x8D, 0x4D, 0x88, 0xFC, 0x61, 0x65, 0x4F, 0x8C, 0x83, 0x6C}, "atrac9"},
	{{0x82, 0xEC, 0x1F, 0x6A, 0xCA, 0xDB, 0x19, 0x45, 0xBD, 0xE7, 0x56, 0xD3, 0xB3, 0xEF, 0x98, 0x1D}, "adpcm_agm"},
	{{0x3A, 0xC1, 0xFA, 0x38, 0x81, 0x1D, 0x43, 0x61, 0xA4, 0x0D, 0xCE, 0x53, 0xCA, 0x60, 0x7C, 0xD1}, "dfpwm"},
};

/* A picture's chroma, its bit depth, and the alpha and full-range flags. */
typedef struct picture_format
{
	uint32_t chroma;
	uint8_t depth;
	bool alpha;
	bool full_range;
} picture_format;

static const picture_format rgb_8 = {LF_CHROMA_FORMAT_RGB, 8, false, false};
static const picture_format rgb_5 = {LF_CHROMA_FORMAT_RGB, 5, false, false};
/* RGB whose depth the header does not give: BI_BITFIELDS, whose masks are not read. */
static const picture_format rgb_depth_unknown = {LF_CHROMA_FORMAT_RGB, 0, false, false};

typedef struct fixed_format
{
	const char* codec;
	picture_format format;
} fixed_format;

/* The codecs whose every stream is sampled and deep alike. */
static const fixed_format fixed_formats[] = {
	{"vp8", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"vp3", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"vp4", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"vp5", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"vp6", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"vp6f", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"vp6a", {LF_CHROMA_FORMAT_YUV420, 8, true, false}},
	{"vp7", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"h261", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"h263", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"h263i", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"h263p", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"flv1", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"mpeg1", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"mpeg4", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"msmpeg4v1", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"msmpeg4v2", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"msmpeg4v3", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"wmv1", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"wmv2", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"wmv3", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"wmv3image", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"vc1", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"vc1image", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"rv10", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"rv20", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"rv30", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"rv40", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"rv60", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"cavs", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"cinepak", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"svq1", {LF_CHROMA_FORMAT_YUV410, 8, false, false}},
	{"svq3", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"indeo2", {LF_CHROMA_FORMAT_YUV410, 8, false, false}},
	{"indeo3", {LF_CHROMA_FORMAT_YUV410, 8, false, false}},
	{"indeo4", {LF_CHROMA_FORMAT_YUV410, 8, false, false}},
	{"indeo5", {LF_CHROMA_FORMAT_YUV410, 8, false, false}},
	{"yuv4", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"y41p", {LF_CHROMA_FORMAT_YUV411, 8, false, false}},
	{"v210", {LF_CHROMA_FORMAT_YUV422, 10, false, false}},
	{"012v", {LF_CHROMA_FORMAT_YUV422, 10, false, false}},
	{"r210", {LF_CHROMA_FORMAT_RGB, 10, false, false}},
	{"r10k", {LF_CHROMA_FORMAT_RGB, 10, false, false}},
};

typedef struct raw_format
{
	/* A FourCC as the file stores it: its four characters. */
	const char* fourcc;
	picture_format format;
} raw_format;

/* Uncompressed pictures, by FourCC. */
static const raw_format raw_formats[] = {
	{"I420", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},  {"IYUV", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"YV12", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},  {"NV12", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},
	{"NV21", {LF_CHROMA_FORMAT_YUV420, 8, false, false}},  {"J420", {LF_CHROMA_FORMAT_YUV420, 8, false, true}},
	{"I40A", {LF_CHROMA_FORMAT_YUV420, 8, true, false}},   {"YUY2", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},
	{"YUYV", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},  {"YUNV", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},
	{"V422", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},  {"Y422", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},
	{"VYUY", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},  {"YVYU", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},
	{"UYVY", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},  {"UYNV", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},
	{"UYNY", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},  {"HDYC", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},
	{"uyv1", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},  {"2Vu1", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},
	{"2vuy", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},  {"yuv2", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},
	{"yuvs", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},  {"VDTZ", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},
	{"auv2", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},  {"P422", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},
	{"YV16", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},  {"Y42B", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},
	{"I422", {LF_CHROMA_FORMAT_YUV422, 8, false, false}},  {"J422", {LF_CHROMA_FORMAT_YUV422, 8, false, true}},
	{"I42A", {LF_CHROMA_FORMAT_YUV422, 8, true, false}},   {"Y210", {LF_CHROMA_FORMAT_YUV422, 10, false, false}},
	{"Y216", {LF_CHROMA_FORMAT_YUV422, 16, false, false}}, {"YV24", {LF_CHROMA_FORMAT_YUV444, 8, false, false}},
	{"I444", {LF_CHROMA_FORMAT_YUV444, 8, false, false}},  {"v308", {LF_CHROMA_FORMAT_YUV444, 8, false, false}},
	{"J444", {LF_CHROMA_FORMAT_YUV444, 8, false, true}},   {"YUVA", {LF_CHROMA_FORMAT_YUV444, 8, true, false}},
	{"AYUV", {LF_CHROMA_FORMAT_YUV444, 8, true, false}},   {"v408", {LF_CHROMA_FORMAT_YUV444, 8, true, false}},
	{"y408", {LF_CHROMA_FORMAT_YUV444, 8, true, false}},   {"Y410", {LF_CHROMA_FORMAT_YUV444, 10, false, false}},
	{"v410", {LF_CHROMA_FORMAT_YUV444, 10, false, false}}, {"Y416", {LF_CHROMA_FORMAT_YUV444, 16, false, false}},
	{"Y411", {LF_CHROMA_FORMAT_YUV411, 8, false, false}},  {"Y41B", {LF_CHROMA_FORMAT_YUV411, 8, false, false}},
	{"I411", {LF_CHROMA_FORMAT_YUV411, 8, false, false}},  {"YUV9", {LF_CHROMA_FORMAT_YUV410, 8, false, false}},
	{"YVU9", {LF_CHROMA_FORMAT_YUV410, 8, false, false}},  {"I410", {LF_CHROMA_FORMAT_YUV410, 8, false, false}},
	{"I440", {LF_CHROMA_FORMAT_YUV440, 8, false, false}},  {"J440", {LF_CHROMA_FORMAT_YUV440, 8, false, true}},
	{"Y800", {LF_CHROMA_FORMAT_GRAY, 8, false, false}},    {"Y8  ", {LF_CHROMA_FORMAT_GRAY, 8, false, false}},
	{"GREY", {LF_CHROMA_FORMAT_GRAY, 8, false, false}},    {"RV24", {LF_CHROMA_FORMAT_RGB, 8, false, false}},
	{"RV32", {LF_CHROMA_FORMAT_RGB, 8, false, false}},     {"RGBA", {LF_CHROMA_FORMAT_RGB, 8, true, false}},
	{"AV32", {LF_CHROMA_FORMAT_RGB, 8, true, false}},
};

static void apply_picture_format(const picture_format* format, lf_video_header* out)
{
	out->chroma = format->chroma;
	out->bit_depth = format->depth;
	out->alpha = format->alpha;
	out->full_range = format->full_range;
}

/* The picture format an uncompressed FourCC names, or NULL when the list does not name it. */
static const picture_format* raw_format_of(uint32_t fourcc)
{
	size_t i;

	for (i = 0; i < sizeof raw_formats / sizeof raw_formats[0]; ++i)
	{
		if (fourcc_of_text(raw_formats[i].fourcc) == fourcc)
		{
			return &raw_formats[i].format;
		}
	}

	return NULL;
}

/* ---- Audio codec headers
   ------------------------------------------------------------------------------------------ */

bool lf_parse_aac_config(dd_view_u8 config, dd_arena* arena, lf_audio_header* out)
{
	lf_bit_reader b = bits_of(config);
	uint32_t type = read_object_type(&b);
	const uint32_t core_rate = read_sampling_frequency(&b);
	const uint32_t channel_configuration = lf_bits_u(&b, 4);
	uint32_t extension_rate = 0;
	bool sbr = false;
	bool ps = false;
	uint32_t frame_length = 0;
	bool extension_may_follow = false;
	lf_audio_header h;

	/* Explicit signalling: SBR, or PS with it, as the object type, then the core's own. */
	if (type == aot_sbr || type == aot_ps)
	{
		sbr = true;
		ps = type == aot_ps;
		extension_rate = read_sampling_frequency(&b);
		type = read_object_type(&b);
		if (type == aot_er_bsac)
		{
			lf_bits_skip(&b, 4);
		}
		if (extension_rate == 0 || type == aot_sbr || type == aot_ps || type == aot_usac)
		{
			return false;
		}
	}

	if (b.overrun || core_rate == 0 || reserved_object_type(type))
	{
		return false;
	}

	memset(&h, 0, sizeof h);
	h.sample_rate = core_rate;

	if (type == aot_usac)
	{
		if (!read_usac_config(&b, &h))
		{
			return false;
		}
		set_profile(arena, &h.profile, aac_profile(type));
		*out = h;
		return true;
	}

	if ((channel_configuration >= 8 && channel_configuration <= 10) || channel_configuration == 15)
	{
		return false;
	}
	h.channels = aac_channels[channel_configuration];

	if (is_one_of(general_audio_types, type))
	{
		if (!read_ga_specific_config(&b, type, channel_configuration, &h.channels, &frame_length))
		{
			return false;
		}
		if (h.channels == 0)
		{
			return false;
		}
		/* epConfig 2 and 3 bring an ErrorProtectionSpecificConfig, which is not read. */
		extension_may_follow = !is_one_of(error_resilient_types, type) || lf_bits_u(&b, 2) < 2;
	}
	else if (type == aot_er_eld)
	{
		const bool short_frames = lf_bits_flag(&b);
		lf_bits_skip(&b, 3);
		/* Low-delay SBR changes the output frame by a ratio its own header gives, which is not read. */
		frame_length = lf_bits_flag(&b) ? 0u : short_frames ? 480u : 512u;
	}

	if (b.overrun)
	{
		return false;
	}
	if (!sbr && extension_may_follow && lf_bits_remaining(&b) >= 16)
	{
		read_sync_extension(b, &extension_rate, &sbr, &ps);
	}

	if (sbr)
	{
		if (extension_rate > core_rate)
		{
			frame_length *= 2;
		}
		h.sample_rate = extension_rate;
	}

	/* PS makes stereo of a mono core, and is not applied to any other. */
	ps = ps && h.channels == 1;
	if (ps)
	{
		h.channels = 2;
	}

	h.samples_per_frame = frame_length;
	set_profile(arena, &h.profile,
	            sbr && is_one_of(aac_core_types, type) ? (ps ? "HE-AACv2" : "HE-AAC") : aac_profile(type));
	*out = h;
	return true;
}

bool lf_parse_adts_header(dd_view_u8 data, dd_arena* arena, lf_audio_header* out)
{
	static const char* const profiles[4] = {"Main", "LC", "SSR", "LTP"};
	lf_bit_reader b;
	uint32_t layer;
	bool protection_absent;
	uint32_t profile;
	uint32_t rate;
	uint32_t channel_configuration;
	uint32_t frame_bytes;
	uint32_t blocks;
	uint32_t header_bytes;
	lf_audio_header h;

	if (data.len < 7)
	{
		return false;
	}

	b = bits_of(data);
	if (lf_bits_u(&b, 12) != 0xFFF)
	{
		return false;
	}
	lf_bits_skip(&b, 1);
	layer = lf_bits_u(&b, 2);
	protection_absent = lf_bits_flag(&b);
	profile = lf_bits_u(&b, 2);
	rate = aac_sample_rates[lf_bits_u(&b, 4)];
	lf_bits_skip(&b, 1);
	channel_configuration = lf_bits_u(&b, 3);
	lf_bits_skip(&b, 4);
	frame_bytes = lf_bits_u(&b, 13);
	lf_bits_skip(&b, 11);
	blocks = lf_bits_u(&b, 2) + 1;
	/* A CRC follows the header, after the position of each raw data block past the first. */
	header_bytes = protection_absent ? 7u : 7u + 2 * blocks;
	if (layer != 0 || rate == 0 || frame_bytes < header_bytes)
	{
		return false;
	}

	memset(&h, 0, sizeof h);
	h.sample_rate = rate;
	h.channels = aac_channels[channel_configuration];

	/* Without a channel configuration, the first raw data block opens with a program_config_element. */
	if (channel_configuration == 0 && data.len > header_bytes)
	{
		lf_bit_reader block = bits_of(lf_view_u8_from(data, header_bytes));

		if (lf_bits_u(&block, 3) == 5)
		{
			const uint32_t configured = read_program_config_channels(&block);
			if (!block.overrun)
			{
				h.channels = configured;
			}
		}
	}

	set_profile(arena, &h.profile, profiles[profile]);
	h.samples_per_frame = 1024 * blocks;
	h.frame_bytes = frame_bytes;
	h.bit_rate = (uint32_t)(UINT64_C(8) * frame_bytes * rate / h.samples_per_frame);
	*out = h;
	return true;
}

bool lf_parse_mpeg_audio_header(uint32_t header, dd_arena* arena, lf_audio_header* out, const char** codec)
{
	/* Kilobits a second by MPEG-1 or the lower rates of MPEG-2 and 2.5, layer and index; 0 is free format. */
	static const uint32_t bit_rates[2][3][15] = {
		{
			{0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448},
			{0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384},
			{0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320},
		},
		{
			{0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256},
			{0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},
			{0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},
		},
	};
	static const uint32_t sample_rates[3] = {44100, 48000, 32000};
	static const char* const codecs[3] = {"mp1", "mp2", "mp3"};
	static const char* const versions[4] = {"MPEG-2.5", "", "MPEG-2", "MPEG-1"};
	uint32_t version;
	uint32_t layer;
	uint32_t bit_rate_index;
	uint32_t rate_index;
	uint32_t rate;
	uint32_t kbps;
	uint32_t samples;
	uint32_t padding;
	bool lower;
	lf_audio_header h;
	char text[32];
	int n;

	version = (header >> 19) & 3;
	layer = 4 - ((header >> 17) & 3);
	bit_rate_index = (header >> 12) & 15;
	rate_index = (header >> 10) & 3;

	/* Version 1 and layer 4 are reserved, as is rate 3, and bit rate 15 is forbidden. */
	if ((header & 0xFFE00000) != 0xFFE00000 || version == 1 || layer == 4 || bit_rate_index == 15 || rate_index == 3)
	{
		return false;
	}

	lower = version != 3;
	rate = sample_rates[rate_index] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
	kbps = bit_rates[lower ? 1 : 0][layer - 1][bit_rate_index];
	samples = layer == 1 ? 384u : layer == 3 && lower ? 576u : 1152u;
	padding = (header >> 9) & 1;

	memset(&h, 0, sizeof h);
	h.sample_rate = rate;
	h.channels = ((header >> 6) & 3) == 3 ? 1u : 2u;
	h.bit_rate = kbps * 1000;
	h.samples_per_frame = samples;

	/* Layer I counts four-byte slots. */
	if (kbps != 0)
	{
		h.frame_bytes = layer == 1 ? (12 * kbps * 1000 / rate + padding) * 4
		                           : samples / 8 * kbps * 1000 / rate + padding;
	}

	n = snprintf(text, sizeof text, "%s Layer %" PRIu32, versions[version], layer);
	h.profile = dd_arena_string(arena, dd_string_make((const uint8_t*)text, n < 0 ? 0 : (size_t)n));
	*codec = codecs[layer - 1];
	*out = h;
	return true;
}

bool lf_parse_ac3_frame(dd_view_u8 data, dd_arena* arena, lf_audio_header* out, const char** codec)
{
	ac3_sync_frame first;
	ac3_sync_frame next;
	uint16_t locations;
	uint64_t bytes;
	uint64_t bit_rate;
	bool enhanced;
	lf_audio_header h;
	size_t i;

	(void)arena;

	/* The first frame must stand alone: an independent substream, and the first program's. */
	ac3_frame_reset(&first);
	if (!read_ac3_sync_frame(data, &first) || first.stream_type == 1 || first.substream != 0)
	{
		return false;
	}

	locations = first.locations;
	bytes = first.bytes;
	bit_rate = first.bit_rate;
	enhanced = first.enhanced;

	/* Channels past 5.1 come in dependent substreams, each in a frame after the one it extends, and count when they
	   code the same rate and blocks, as FFmpeg's decoder takes them. */
	for (i = 0; i < 8 && bytes < data.len; ++i)
	{
		ac3_frame_reset(&next);

		if (!read_ac3_sync_frame(lf_view_u8_from(data, (size_t)bytes), &next) || next.stream_type != 1 ||
		    next.sample_rate != first.sample_rate || next.blocks != first.blocks)
		{
			break;
		}

		locations = (uint16_t)(locations | next.locations);
		bytes += next.bytes;
		bit_rate += next.bit_rate;
		enhanced = true;
	}

	memset(&h, 0, sizeof h);
	h.sample_rate = first.sample_rate;
	h.channels = location_channels(locations);
	h.samples_per_frame = 256 * first.blocks;
	h.frame_bytes = (uint32_t)bytes;
	h.bit_rate = (uint32_t)bit_rate;
	*codec = enhanced ? "eac3" : "ac3";
	*out = h;
	return true;
}

bool lf_parse_ac3_config(dd_view_u8 config, dd_arena* arena, lf_audio_header* out)
{
	lf_bit_reader b;
	uint32_t fscod;
	uint32_t bsid;
	uint32_t acmod;
	uint32_t bit_rate_code;
	uint32_t shift;
	bool lfe;
	lf_audio_header h;

	(void)arena;
	if (config.len < 3)
	{
		return false;
	}

	b = bits_of(config);
	fscod = lf_bits_u(&b, 2);
	bsid = lf_bits_u(&b, 5);
	lf_bits_skip(&b, 3);
	acmod = lf_bits_u(&b, 3);
	lfe = lf_bits_flag(&b);
	bit_rate_code = lf_bits_u(&b, 5);
	shift = bsid > 8 && bsid <= 10 ? bsid - 8 : 0;

	/* FFmpeg reads only the channels from the box, so a rate or bit rate code it does not know leaves those unknown
	   rather than refusing the box. */
	memset(&h, 0, sizeof h);
	h.sample_rate = fscod < 3 ? ac3_sample_rates[fscod] >> shift : 0;
	h.channels = location_channels(standard_locations(acmod, lfe));
	h.bit_rate = bit_rate_code < 19 ? (ac3_bit_rates[bit_rate_code] * 1000) >> shift : 0;
	h.samples_per_frame = 1536;
	*out = h;
	return true;
}

bool lf_parse_eac3_config(dd_view_u8 config, dd_arena* arena, lf_audio_header* out)
{
	lf_bit_reader b;
	uint32_t data_rate;
	uint32_t fscod;
	uint32_t acmod;
	uint32_t dependents;
	bool lfe;
	uint16_t locations;
	lf_audio_header h;

	(void)arena;
	b = bits_of(config);
	data_rate = lf_bits_u(&b, 13);
	lf_bits_skip(&b, 3);

	/* The first independent substream, with the locations its dependent substreams add. */
	fscod = lf_bits_u(&b, 2);
	lf_bits_skip(&b, 5 + 1 + 1 + 3);
	acmod = lf_bits_u(&b, 3);
	lfe = lf_bits_flag(&b);
	lf_bits_skip(&b, 3);
	dependents = lf_bits_u(&b, 4);
	locations = standard_locations(acmod, lfe);
	if (dependents != 0)
	{
		locations = (uint16_t)(locations | chan_loc_locations(lf_bits_u(&b, 9)));
	}
	if (b.overrun)
	{
		return false;
	}

	/* fscod 3 is a reduced rate, which the box does not say. */
	memset(&h, 0, sizeof h);
	h.sample_rate = fscod < 3 ? ac3_sample_rates[fscod] : 0;
	h.channels = location_channels(locations);
	h.bit_rate = data_rate * 1000;
	*out = h;
	return true;
}

bool lf_parse_dts_frame(dd_view_u8 data, dd_arena* arena, lf_audio_header* out)
{
	uint8_t start[dts_start_length];
	bool fourteen_bit = false;
	size_t count;
	lf_bit_reader b;
	uint32_t deficit;
	uint32_t blocks;
	uint32_t frame_bytes;
	uint32_t mode;
	uint32_t rate;
	uint32_t bit_rate;
	uint32_t extension_type;
	uint32_t lfe;
	uint32_t resolution;
	bool crc;
	bool reserved;
	bool extension;
	lf_audio_header h;

	(void)arena;
	memset(start, 0, sizeof start);
	count = dts_core_start(data, start, &fourteen_bit);
	if (count == 0)
	{
		return false;
	}

	b = bits_of(lf_view_u8_make(start, count));
	if (lf_bits_u(&b, 32) != 0x7FFE8001)
	{
		return false;
	}
	lf_bits_skip(&b, 1);
	deficit = lf_bits_u(&b, 5);
	crc = lf_bits_flag(&b);
	blocks = lf_bits_u(&b, 7) + 1;
	frame_bytes = lf_bits_u(&b, 14) + 1;
	mode = lf_bits_u(&b, 6);
	rate = dts_sample_rates[lf_bits_u(&b, 4)];
	bit_rate = dts_bit_rates[lf_bits_u(&b, 5)];
	reserved = lf_bits_flag(&b);
	lf_bits_skip(&b, 4);
	extension_type = lf_bits_u(&b, 3);
	extension = lf_bits_flag(&b);
	lf_bits_skip(&b, 1);
	lfe = lf_bits_u(&b, 2);
	lf_bits_skip(&b, 1);
	if (crc)
	{
		lf_bits_skip(&b, 16);
	}
	lf_bits_skip(&b, 1 + 4 + 2);
	resolution = lf_bits_u(&b, 3);

	/* FFmpeg's checks: a normal frame of whole subband blocks, with a known layout, rate and source resolution; AMODE
	   past 15 is user-defined. */
	if (b.overrun || deficit != 31 || blocks % 8 != 0 || frame_bytes < 96 || mode > 15 || rate == 0 || reserved ||
	    lfe == 3 || resolution == 4 || resolution == 7)
	{
		return false;
	}

	memset(&h, 0, sizeof h);
	h.sample_rate = rate;
	/* The XCh extension adds a back centre channel to the core's, as FFmpeg's decoder plays it. */
	h.channels = dts_channels[mode] + (lfe != 0 ? 1u : 0u) + (extension && extension_type == 0 ? 1u : 0u);
	h.bit_rate = bit_rate;
	h.samples_per_frame = 32 * blocks;
	/* FSIZE counts the frame as 16-bit words carry it; 14-bit words take more of them. */
	h.frame_bytes = fourteen_bit ? 2 * ((8 * frame_bytes + 13) / 14) : frame_bytes;
	*out = h;
	return true;
}

bool lf_parse_opus_head(dd_view_u8 data, dd_arena* arena, lf_audio_header* out, uint32_t* pre_skip)
{
	uint32_t channels;
	uint32_t family;
	lf_audio_header h;

	(void)arena;
	/* Under RFC 7845 a version with any of its upper four bits set is one this reader cannot read. */
	if (data.len < 19 || !lf_starts_with(data, (dd_string)DD_STR("OpusHead")) || data.p[8] > 15)
	{
		return false;
	}

	channels = data.p[9];
	family = data.p[18];
	if (channels == 0 || (family == 0 && channels > 2))
	{
		return false;
	}

	if (family != 0)
	{
		uint32_t streams;
		uint32_t coupled;
		size_t i;

		if (data.len < 21 + channels)
		{
			return false;
		}

		streams = data.p[19];
		coupled = data.p[20];
		if (streams == 0 || coupled > streams || streams + coupled > 255)
		{
			return false;
		}
		if (family == 1 && channels > 8)
		{
			return false;
		}

		/* Ambisonics of order n: (n + 1) squared channels, and two more for a stereo pair. */
		if (family == 2)
		{
			bool ambisonic = false;
			uint32_t order;

			for (order = 1; order * order <= channels; ++order)
			{
				ambisonic = ambisonic || channels == order * order || channels == order * order + 2;
			}

			if (!ambisonic)
			{
				return false;
			}
		}

		/* Families 1, 2 and 255 map each channel to a stream, or to silence. Other families are read as 255 is, but
		   their tables - family 3's demixing matrix among them - are not. */
		if (family == 1 || family == 2 || family == 255)
		{
			for (i = 0; i < channels; ++i)
			{
				const uint32_t stream = data.p[21 + i];
				if (stream != 255 && stream >= streams + coupled)
				{
					return false;
				}
			}
		}
	}

	memset(&h, 0, sizeof h);
	h.sample_rate = 48000;
	h.channels = channels;
	*pre_skip = lf_load_le16(data.p + 10);
	*out = h;
	return true;
}

bool lf_parse_vorbis_header(dd_view_u8 data, dd_arena* arena, lf_audio_header* out)
{
	uint32_t version;
	uint32_t channels;
	uint32_t rate;
	int32_t nominal;
	uint32_t short_block;
	uint32_t long_block;
	lf_audio_header h;

	(void)arena;
	if (data.len < 30 || data.p[0] != 1 || !lf_starts_with(lf_view_u8_from(data, 1), (dd_string)DD_STR("vorbis")))
	{
		return false;
	}

	version = lf_load_le32(data.p + 7);
	channels = data.p[11];
	rate = lf_load_le32(data.p + 12);
	nominal = (int32_t)lf_load_le32(data.p + 20);
	short_block = data.p[28] & 15;
	long_block = data.p[28] >> 4;

	if (version != 0 || channels == 0 || rate == 0 || short_block < 6 || long_block > 13 || short_block > long_block ||
	    (data.p[29] & 1) == 0)
	{
		return false;
	}

	memset(&h, 0, sizeof h);
	h.sample_rate = rate;
	h.channels = channels;
	h.bit_rate = nominal > 0 ? (uint32_t)nominal : 0;
	*out = h;
	return true;
}

bool lf_parse_flac_streaminfo(dd_view_u8 data, dd_arena* arena, lf_audio_header* out, uint64_t* total_samples)
{
	lf_bit_reader b;
	uint32_t min_block;
	uint32_t max_block;
	uint32_t rate;
	uint32_t channels;
	uint32_t bits;
	uint32_t high;
	uint64_t samples;
	lf_audio_header h;

	(void)arena;
	if (data.len < 34)
	{
		return false;
	}

	b = bits_of(lf_view_u8_sub(data, 0, 34));
	min_block = lf_bits_u(&b, 16);
	max_block = lf_bits_u(&b, 16);
	lf_bits_skip(&b, 24 + 24);
	rate = lf_bits_u(&b, 20);
	channels = lf_bits_u(&b, 3) + 1;
	bits = lf_bits_u(&b, 5) + 1;
	high = lf_bits_u(&b, 4);
	samples = (uint64_t)high << 32 | lf_bits_u(&b, 32);

	/* FFmpeg's checks. A rate of 0 is left to the frames, which state their own. */
	if (max_block < 16 || bits < 4)
	{
		return false;
	}

	memset(&h, 0, sizeof h);
	h.sample_rate = rate;
	h.channels = channels;
	h.bits_per_sample = (uint8_t)bits;
	h.samples_per_frame = min_block == max_block ? max_block : 0;
	*total_samples = samples;
	*out = h;
	return true;
}

bool lf_parse_alac_config(dd_view_u8 data, dd_arena* arena, lf_audio_header* out)
{
	uint32_t frame_length;
	uint32_t average_bit_rate;
	uint32_t rate;
	uint8_t bits;
	uint8_t channels;
	lf_audio_header h;

	(void)arena;
	if (data.len >= 36 && lf_starts_with(lf_view_u8_from(data, 4), (dd_string)DD_STR("alac")))
	{
		data = lf_view_u8_from(data, 12);
	}
	if (data.len < 24)
	{
		return false;
	}

	frame_length = lf_load_be32(data.p);
	bits = data.p[5];
	channels = data.p[9];
	average_bit_rate = lf_load_be32(data.p + 16);
	rate = lf_load_be32(data.p + 20);

	/* What FFmpeg's decoder accepts. With no channel count it takes the container's. */
	if (frame_length == 0 || frame_length > 4096 * 4096 || (bits != 16 && bits != 20 && bits != 24 && bits != 32) ||
	    channels > 8)
	{
		return false;
	}

	memset(&h, 0, sizeof h);
	h.sample_rate = rate;
	h.channels = channels;
	h.bits_per_sample = bits;
	h.bit_rate = average_bit_rate;
	h.samples_per_frame = frame_length;
	*out = h;
	return true;
}

bool lf_parse_speex_header(dd_view_u8 data, dd_arena* arena, lf_audio_header* out)
{
	int32_t rate;
	int32_t mode;
	int32_t channels;
	int32_t bit_rate;
	int32_t frame_size;
	lf_audio_header h;

	(void)arena;
	/* FFmpeg reads the header up to its frames per packet; the reserved fields after need not be there. */
	if (data.len < 68 || !lf_starts_with(data, (dd_string)DD_STR("Speex   ")))
	{
		return false;
	}

	rate = (int32_t)lf_load_le32(data.p + 36);
	mode = (int32_t)lf_load_le32(data.p + 40);
	channels = (int32_t)lf_load_le32(data.p + 48);
	bit_rate = (int32_t)lf_load_le32(data.p + 52);
	frame_size = (int32_t)lf_load_le32(data.p + 56);

	/* Narrowband, wideband or ultra-wideband; mono or stereo. */
	if (rate <= 0 || mode < 0 || mode > 2 || channels < 1 || channels > 2)
	{
		return false;
	}

	memset(&h, 0, sizeof h);
	h.sample_rate = (uint32_t)rate;
	h.channels = (uint32_t)channels;
	h.bit_rate = bit_rate > 0 ? (uint32_t)bit_rate : 0;
	h.samples_per_frame = frame_size > 0 ? (uint32_t)frame_size : 0;
	*out = h;
	return true;
}

/* ---- Windows structures and codec names -------------------------------------------------------------------------- */

bool lf_read_wave_format(dd_view_u8 data, dd_arena* arena, lf_media_stream_draft* stream,
                         uint32_t* avg_bytes_per_second, uint16_t* block_align)
{
	uint16_t tag;
	uint32_t channels;
	uint32_t rate;
	uint32_t bytes_per_second;
	uint16_t align;
	uint32_t bits;
	dd_view_u8 extra = {NULL, 0};
	dd_view_u8 config = {NULL, 0};
	uint32_t format;
	const char* codec;
	char text[6];

	/* WAVEFORMAT, then PCMWAVEFORMAT's bits, then WAVEFORMATEX's cbSize and the bytes it counts. */
	if (data.len < 14)
	{
		return false;
	}

	tag = lf_load_le16(data.p);
	channels = lf_load_le16(data.p + 2);
	rate = lf_load_le32(data.p + 4);
	bytes_per_second = lf_load_le32(data.p + 8);
	align = lf_load_le16(data.p + 12);
	bits = data.len >= 16 ? lf_load_le16(data.p + 14) : 0;
	if (data.len >= 18)
	{
		const size_t available = data.len - 18;
		const size_t declared = lf_load_le16(data.p + 16);
		extra = lf_view_u8_sub(data, 18, declared < available ? declared : available);
	}

	format = tag;
	codec = lf_codec_from_wave_tag(tag);

	if (tag == 0xFFFE)
	{
		codec = "";

		/* WAVEFORMATEXTENSIBLE: the valid bits, the channel mask, then the SubFormat. */
		if (extra.len >= 22)
		{
			const uint16_t valid_bits = lf_load_le16(extra.p);
			const dd_view_u8 guid = lf_view_u8_sub(extra, 6, 16);
			const uint32_t subtype = lf_load_le32(guid.p);
			bool base = false;
			size_t i;

			if (valid_bits != 0)
			{
				bits = valid_bits;
			}

			for (i = 0; i < 3; ++i)
			{
				if (memcmp(guid.p + 4, subtype_bases[i], 12) == 0)
				{
					base = true;
				}
			}

			if (base && subtype <= 0xFFFF)
			{
				format = subtype;
				codec = lf_codec_from_wave_tag((uint16_t)subtype);
			}
			else if (!base)
			{
				for (i = 0; i < sizeof wave_subformats / sizeof wave_subformats[0]; ++i)
				{
					if (memcmp(guid.p, wave_subformats[i].guid, 16) == 0)
					{
						codec = wave_subformats[i].codec;
					}
				}
			}
		}
	}
	else if (tag == 0x0165)
	{
		/* XMAWAVEFORMAT lays its streams out after a header of its own, each with its rate and channels. */
		size_t streams;
		size_t i;

		if (data.len < 32)
		{
			return false;
		}

		streams = lf_load_le16(data.p + 8);
		if (data.len < 12 + streams * 20)
		{
			return false;
		}

		rate = lf_load_le32(data.p + 16);
		channels = 0;
		for (i = 0; i < streams; ++i)
		{
			channels += data.p[29 + i * 20];
		}
		bits = 0;
	}

	if (rate == 0)
	{
		return false;
	}

	stream->kind = LF_MEDIA_STREAM_KIND_AUDIO;
	wave_tag_text(format, text);
	stream->codec_tag = dd_arena_string(arena, dd_string_make((const uint8_t*)text, sizeof text));
	stream->audio.sample_rate = rate;
	stream->audio.channels = channels;

	/* The samples as coded: for linear PCM, IEEE float and the lossless tags. WAVEFORMAT, which has no bits, leaves
	   PCM's to its block alignment. */
	stream->audio.bits_per_sample = 0;
	stream->audio.float_samples = false;

	if (format == 0x0001 || format == 0x0003 || format == 0x0163 || format == 0xF1AC)
	{
		if (data.len < 16 && format <= 0x0003 && channels != 0 && (uint32_t)align % channels == 0)
		{
			bits = (uint32_t)align / channels * 8;
		}
		stream->audio.bits_per_sample = bits < 255 ? bits : 255;
		stream->audio.float_samples = format == 0x0003;
	}

	/* The AAC tags carry an AudioSpecificConfig; HEAACWAVEFORMAT's follows an HEAACWAVEINFO whose payload type 3 is
	   LATM. LATM's rate and channels are its core's, which FFmpeg leaves to the decoder. */
	if (format == 0x00FF || format == 0x1601 || format == 0x4143 || format == 0x706D || format == 0xA106)
	{
		config = extra;
	}

	if (format == 0x1610 && extra.len >= 12)
	{
		if (lf_load_le16(extra.p) == 3)
		{
			codec = "aac_latm";
		}
		if (lf_load_le16(extra.p + 4) == 0)
		{
			config = lf_view_u8_from(extra, 12);
		}
	}

	stream->codec = dd_string_cstr(codec);

	if (strcmp(codec, "aac_latm") == 0)
	{
		stream->audio.sample_rate = 0;
		stream->audio.channels = 0;
	}
	else if (config.len != 0)
	{
		lf_audio_header h;
		memset(&h, 0, sizeof h);
		if (lf_parse_aac_config(config, arena, &h))
		{
			lf_apply_audio_header(&h, &stream->audio);
		}
	}

	if (avg_bytes_per_second != NULL)
	{
		*avg_bytes_per_second = bytes_per_second;
	}
	if (block_align != NULL)
	{
		*block_align = align;
	}
	return true;
}

bool lf_read_bitmap_info(dd_view_u8 data, dd_arena* arena, lf_media_stream_draft* stream)
{
	int32_t width;
	int64_t height;
	uint16_t bit_count;
	uint32_t compression;
	const char* codec;
	lf_video_header format;
	uint8_t text[32];
	size_t n;

	if (data.len < 40 || lf_load_le32(data.p) < 40)
	{
		return false;
	}

	width = (int32_t)lf_load_le32(data.p + 4);
	/* A negative height is a picture stored top-down. */
	height = (int64_t)(int32_t)lf_load_le32(data.p + 8);
	if (height < 0)
	{
		height = -height;
	}
	bit_count = lf_load_le16(data.p + 14);
	compression = lf_load_le32(data.p + 16);
	codec = lf_codec_from_fourcc(compression);

	lf_video_header_reset(&format);

	if (compression == 0 || compression == 3)
	{
		/* BI_RGB and BI_BITFIELDS: 24 and 32 bits are 8-bit RGB, and BI_RGB's 16 are RGB555, where the masks of
		   BI_BITFIELDS, not read, may make them 565. Fewer bits are a palette. */
		if (bit_count == 24 || bit_count == 32)
		{
			apply_picture_format(&rgb_8, &format);
		}
		if (bit_count == 15 || bit_count == 16)
		{
			apply_picture_format(compression == 0 ? &rgb_5 : &rgb_depth_unknown, &format);
		}
	}
	else if (strcmp(codec, "rawvideo") == 0)
	{
		const picture_format* found = raw_format_of(compression);
		if (found != NULL)
		{
			apply_picture_format(found, &format);
		}
	}
	else
	{
		lf_fixed_video_format(codec, &format);
	}

	stream->kind = LF_MEDIA_STREAM_KIND_VIDEO;
	stream->codec = dd_string_cstr(codec);
	n = lf_media_fourcc_text(compression, lf_slice_u8_make(text, sizeof text));
	stream->codec_tag = dd_arena_string(arena, dd_string_make(text, n));
	stream->video.width = width > 0 && width <= LF_MAX_IMAGE_DIMENSION ? (uint32_t)width : 0;
	stream->video.height = height > 0 && height <= LF_MAX_IMAGE_DIMENSION ? (uint32_t)height : 0;

	if (format.chroma != LF_CHROMA_FORMAT_UNKNOWN)
	{
		stream->video.chroma = format.chroma;
		stream->video.bit_depth = format.bit_depth;
		stream->video.alpha = format.alpha;
		stream->video.full_range = format.full_range;
	}

	/* VC-1's sequence header follows the 40 bytes, inside the size biSize gives, as FFmpeg's AVI, ASF and Matroska
	   demuxers all take it. WMVP's sprites are left alone: FFmpeg names no profile for WMV9 Image, and sizes its
	   pictures by the container. */
	if (strcmp(codec, "wmv3") == 0 || strcmp(codec, "vc1") == 0)
	{
		lf_video_header sequence;
		lf_video_header_reset(&sequence);
		if (lf_parse_vc1_sequence(lf_view_u8_from(data, 40), arena, &sequence))
		{
			lf_apply_video_header(&sequence, &stream->video);
		}
	}

	return true;
}

const char* lf_codec_from_fourcc(uint32_t little_endian_fourcc)
{
	/* FFmpeg's way: the exact FourCC first, then one that differs only in case. */
	const char* exact = find_fourcc(little_endian_fourcc, false);
	if (exact[0] != '\0')
	{
		return exact;
	}

	return find_fourcc(little_endian_fourcc, true);
}

const char* lf_codec_from_wave_tag(uint16_t tag)
{
	size_t i;

	for (i = 0; i < sizeof wave_tags / sizeof wave_tags[0]; ++i)
	{
		if (wave_tags[i].tag == tag)
		{
			return wave_tags[i].codec;
		}
	}

	return "";
}

const char* lf_codec_from_object_type(uint8_t object_type)
{
	switch (object_type)
	{
	case 0x08: return "mov_text";
	case 0x20: return "mpeg4";
	case 0x21: return "h264";
	case 0x23: return "hevc";
	case 0x33: return "vvc";
	case 0x40:
	case 0x66:
	case 0x67:
	case 0x68: return "aac";
	case 0x60:
	case 0x61:
	case 0x62:
	case 0x63:
	case 0x64:
	case 0x65: return "mpeg2";
	/* MPEG-1 and MPEG-2 audio of any layer; the frames say which. */
	case 0x69:
	case 0x6B: return "mp3";
	case 0x6A: return "mpeg1";
	case 0x6C: return "mjpeg";
	case 0x6D: return "png";
	case 0x6E: return "jpeg2000";
	case 0xA3: return "vc1";
	case 0xA4: return "dirac";
	case 0xA5: return "ac3";
	case 0xA6: return "eac3";
	/* DTS core, and DTS-HD's high resolution, master audio and express as MP4RA registers them. */
	case 0xA9:
	case 0xAA:
	case 0xAB:
	case 0xAC: return "dts";
	case 0xAD: return "opus";
	case 0xB1: return "vp9";
	case 0xD0: return "tscc2";
	case 0xD1: return "evrc";
	case 0xDD: return "vorbis";
	case 0xE0: return "dvd_subtitle";
	case 0xE1: return "qcelp";
	default: return "";
	}
}

bool lf_fixed_video_format(const char* codec, lf_video_header* out)
{
	size_t i;

	if (codec == NULL)
	{
		return false;
	}

	for (i = 0; i < sizeof fixed_formats / sizeof fixed_formats[0]; ++i)
	{
		if (strcmp(fixed_formats[i].codec, codec) == 0)
		{
			apply_picture_format(&fixed_formats[i].format, out);
			return true;
		}
	}

	return false;
}
