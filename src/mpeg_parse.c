// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the MPEG transport and program stream scanners share, declared in media_mpeg_internal.h: the CRC-32 of
// MPEG-2 sections, PES headers, the stream types and descriptors both name codecs by, each elementary stream's own
// header read from its first bytes through a probe - with the AVCHD camera metadata a camcorder keeps in its H.264
// stream - and the duration as FFmpeg estimates it from the first and last timestamps.

#include "media_mpeg_internal.h"
#include "scan_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const size_t LF_MPEG_NPOS = SIZE_MAX;

/* The most of a stream a probe holds at once, and what it keeps of a full window to look on from, so that a header the
   window's end cut through is still found whole. */
enum
{
	LF_MPEG_PROBE_WINDOW = 64u * 1024u,
	LF_MPEG_PROBE_KEEP = 4u * 1024u
};

/* The status a scan that stopped reports: the file's own failure stands over any other, and each status gets its
   text. */
dd_status lf_mpeg_scan_failed(lf_media_context* context, dd_status status)
{
	const char* text = "the scan ran out of memory";

	if (!lf_file_ok(context->file))
	{
		status = context->file->failed;
	}
	if (status == DD_OK || status == DD_MALFORMED)
	{
		return status;
	}
	if (status == DD_TRUNCATED)
	{
		text = "read past the end of the file";
	}
	else if (status == DD_IO)
	{
		text = "the file could not be read";
	}
	else if (status == DD_TOO_LARGE)
	{
		text = "read too large to hold";
	}
	context->out->error_status = status;
	context->out->error_text = dd_string_cstr(text);
	return status;
}

/* The next 00 00 01 at or after from with its code byte; npos when there is none. */
static size_t mpeg_next_start_code(dd_view_u8 data, size_t from)
{
	while (from + 4 <= data.len)
	{
		/* A start code ends in a 1 after two zeros, so none begins in the next three bytes when the third is
		   neither. */
		if (data.p[from + 2] > 1)
		{
			from += 3;
			continue;
		}

		if (data.p[from] == 0 && data.p[from + 1] == 0 && data.p[from + 2] == 1)
		{
			return from;
		}
		++from;
	}

	return LF_MPEG_NPOS;
}

typedef bool (*mpeg_code_match)(uint8_t code);

/* The first start code at or after from whose code byte matches; npos when none does. */
static size_t mpeg_find_start_code(dd_view_u8 data, size_t from, mpeg_code_match match)
{
	size_t at;

	for (at = mpeg_next_start_code(data, from); at != LF_MPEG_NPOS; at = mpeg_next_start_code(data, at + 3))
	{
		if (match(data.p[at + 3]))
		{
			return at;
		}
	}

	return LF_MPEG_NPOS;
}

static bool mpeg_is_letter(uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* An ISO 639-2 code as a descriptor holds it, made in arena; empty when the bytes are not three letters, or name no
   language: "und", which every container's scan reports as no language at all. */
static dd_string mpeg_language_code(dd_arena* arena, dd_view_u8 bytes)
{
	if (bytes.len < 3 || !mpeg_is_letter(bytes.p[0]) || !mpeg_is_letter(bytes.p[1]) || !mpeg_is_letter(bytes.p[2]))
	{
		return dd_string_make(NULL, 0);
	}
	if ((bytes.p[0] | 0x20) == 'u' && (bytes.p[1] | 0x20) == 'n' && (bytes.p[2] | 0x20) == 'd')
	{
		return dd_string_make(NULL, 0);
	}
	return dd_arena_string(arena, lf_string_make(bytes.p, 3));
}

static lf_es_type mpeg_type(uint32_t kind, const char* codec, lf_es_syntax syntax)
{
	lf_es_type type;

	type.kind = kind;
	type.codec = codec;
	type.syntax = syntax;
	return type;
}

static lf_es_type mpeg_video_type(const char* codec, lf_es_syntax syntax)
{
	return mpeg_type(LF_MEDIA_STREAM_KIND_VIDEO, codec, syntax);
}

static lf_es_type mpeg_audio_type(const char* codec, lf_es_syntax syntax)
{
	return mpeg_type(LF_MEDIA_STREAM_KIND_AUDIO, codec, syntax);
}

static lf_es_type mpeg_subtitle_type(const char* codec)
{
	return mpeg_type(LF_MEDIA_STREAM_KIND_SUBTITLE, codec, LF_ES_SYNTAX_NONE);
}

static lf_es_type mpeg_data_type(const char* codec)
{
	return mpeg_type(LF_MEDIA_STREAM_KIND_DATA, codec, LF_ES_SYNTAX_NONE);
}

/* A registration descriptor's format identifier, for a stream whose type names no codec, as FFmpeg's mpegts demuxer
   reads it. */
static lf_es_type mpeg_type_from_registration(uint32_t id)
{
	const lf_es_type none = mpeg_type(LF_MEDIA_STREAM_KIND_DATA, "", LF_ES_SYNTAX_NONE);

	if (id == lf_mpeg_registration("AC-3"))
	{
		return mpeg_audio_type("ac3", LF_ES_SYNTAX_AC3);
	}
	if (id == lf_mpeg_registration("EAC3"))
	{
		return mpeg_audio_type("eac3", LF_ES_SYNTAX_AC3);
	}
	if (id == lf_mpeg_registration("AC-4"))
	{
		return mpeg_audio_type("ac4", LF_ES_SYNTAX_NONE);
	}
	if (id == lf_mpeg_registration("DTS1") || id == lf_mpeg_registration("DTS2") || id == lf_mpeg_registration("DTS3"))
	{
		return mpeg_audio_type("dts", LF_ES_SYNTAX_DTS);
	}
	if (id == lf_mpeg_registration("Opus"))
	{
		return mpeg_audio_type("opus", LF_ES_SYNTAX_NONE);
	}
	if (id == lf_mpeg_registration("BSSD"))
	{
		return mpeg_audio_type("s302m", LF_ES_SYNTAX_NONE);
	}
	if (id == lf_mpeg_registration("HEVC"))
	{
		return mpeg_video_type("hevc", LF_ES_SYNTAX_HEVC);
	}
	if (id == lf_mpeg_registration("VC-1"))
	{
		return mpeg_video_type("vc1", LF_ES_SYNTAX_VC1);
	}
	if (id == lf_mpeg_registration("VVC "))
	{
		return mpeg_video_type("vvc", LF_ES_SYNTAX_NONE);
	}
	if (id == lf_mpeg_registration("drac"))
	{
		return mpeg_video_type("dirac", LF_ES_SYNTAX_NONE);
	}
	if (id == lf_mpeg_registration("KLVA"))
	{
		return mpeg_data_type("klv");
	}
	if (id == lf_mpeg_registration("ID3 "))
	{
		return mpeg_data_type("timed_id3");
	}
	return none;
}

/* The DVB descriptors that name what a stream of type 0x06, private data, carries (ETSI EN 300 468). */
static lf_es_type mpeg_type_from_descriptor(uint8_t tag)
{
	switch (tag)
	{
	case 0x56: return mpeg_subtitle_type("dvb_teletext");
	case 0x59: return mpeg_subtitle_type("dvb_subtitle");
	case 0x6A: return mpeg_audio_type("ac3", LF_ES_SYNTAX_AC3);
	case 0x7A: return mpeg_audio_type("eac3", LF_ES_SYNTAX_AC3);
	case 0x7B: return mpeg_audio_type("dts", LF_ES_SYNTAX_DTS);
	default: return mpeg_type(LF_MEDIA_STREAM_KIND_DATA, "", LF_ES_SYNTAX_NONE);
	}
}

/* ---- Audio frames
   ----------------------------------------------------------------------------------------------------- */

typedef struct mpeg_audio_frame
{
	lf_audio_header header;
	const char* codec;
} mpeg_audio_frame;

/* The bytes each framed syntax's parser needs from its sync word on. */
static size_t mpeg_frame_header_bytes(lf_es_syntax syntax)
{
	switch (syntax)
	{
	case LF_ES_SYNTAX_MPEG_AUDIO: return 4;
	case LF_ES_SYNTAX_ADTS: return 9;
	case LF_ES_SYNTAX_AC3:
	case LF_ES_SYNTAX_DTS: return 16;
	case LF_ES_SYNTAX_NONE:
	case LF_ES_SYNTAX_MPEG_VIDEO:
	case LF_ES_SYNTAX_H264:
	case LF_ES_SYNTAX_HEVC:
	case LF_ES_SYNTAX_MPEG4_VIDEO:
	case LF_ES_SYNTAX_VC1:
	case LF_ES_SYNTAX_VIDEO:
	case LF_ES_SYNTAX_LATM:
	case LF_ES_SYNTAX_LPCM_BLURAY:
	case LF_ES_SYNTAX_LPCM_DVD: return 0;
	}
	return 0;
}

/* Four bytes at p. */
static bool mpeg_frame_sync(lf_es_syntax syntax, const uint8_t* p)
{
	switch (syntax)
	{
	case LF_ES_SYNTAX_MPEG_AUDIO: return p[0] == 0xFF && (p[1] & 0xE0) == 0xE0;
	case LF_ES_SYNTAX_ADTS: return p[0] == 0xFF && (p[1] & 0xF6) == 0xF0;
	case LF_ES_SYNTAX_AC3: return p[0] == 0x0B && p[1] == 0x77;
	case LF_ES_SYNTAX_DTS:
	{
		/* A DTS core in 16-bit or 14-bit words, either byte order. */
		const uint32_t word = lf_load_be32(p);
		return word == 0x7FFE8001 || word == 0xFE7F0180 || word == 0x1FFFE800 || word == 0xFF1F00E8;
	}
	case LF_ES_SYNTAX_NONE:
	case LF_ES_SYNTAX_MPEG_VIDEO:
	case LF_ES_SYNTAX_H264:
	case LF_ES_SYNTAX_HEVC:
	case LF_ES_SYNTAX_MPEG4_VIDEO:
	case LF_ES_SYNTAX_VC1:
	case LF_ES_SYNTAX_VIDEO:
	case LF_ES_SYNTAX_LATM:
	case LF_ES_SYNTAX_LPCM_BLURAY:
	case LF_ES_SYNTAX_LPCM_DVD: return false;
	}
	return false;
}

static bool mpeg_parse_frame(dd_arena* arena, lf_es_syntax syntax, dd_view_u8 data, mpeg_audio_frame* out)
{
	out->codec = "";
	memset(&out->header, 0, sizeof out->header);

	switch (syntax)
	{
	case LF_ES_SYNTAX_MPEG_AUDIO:
		return data.len >= 4 && lf_parse_mpeg_audio_header(lf_load_be32(data.p), arena, &out->header, &out->codec);
	case LF_ES_SYNTAX_ADTS: return lf_parse_adts_header(data, arena, &out->header);
	case LF_ES_SYNTAX_AC3: return lf_parse_ac3_frame(data, arena, &out->header, &out->codec);
	case LF_ES_SYNTAX_DTS: return lf_parse_dts_frame(data, arena, &out->header);
	case LF_ES_SYNTAX_NONE:
	case LF_ES_SYNTAX_MPEG_VIDEO:
	case LF_ES_SYNTAX_H264:
	case LF_ES_SYNTAX_HEVC:
	case LF_ES_SYNTAX_MPEG4_VIDEO:
	case LF_ES_SYNTAX_VC1:
	case LF_ES_SYNTAX_VIDEO:
	case LF_ES_SYNTAX_LATM:
	case LF_ES_SYNTAX_LPCM_BLURAY:
	case LF_ES_SYNTAX_LPCM_DVD: return false;
	}
	return false;
}

/* LatmGetValue (ISO/IEC 14496-3, 1.7.3). */
static uint32_t mpeg_latm_value(lf_bit_reader* bits)
{
	const uint32_t count = lf_bits_u(bits, 2);
	uint32_t value = 0;
	uint32_t i;

	for (i = 0; i <= count; ++i)
	{
		value = value << 8 | lf_bits_u(bits, 8);
	}
	return value;
}

/* The first AudioSpecificConfig of an AudioMuxElement's StreamMuxConfig. False when the element reuses an earlier
   frame's configuration, as most do, or is not one. */
static bool mpeg_read_stream_mux_config(dd_arena* arena, dd_view_u8 element, lf_audio_header* out)
{
	lf_bit_reader bits;
	uint32_t version;
	uint8_t config[32];
	size_t size;
	size_t i;

	bits.data = element;
	bits.position = 0;
	bits.overrun = false;

	/* useSameStreamMux. */
	if (lf_bits_flag(&bits))
	{
		return false;
	}

	version = lf_bits_u(&bits, 1);

	/* audioMuxVersionA, whose 1 is reserved; then taraBufferFullness. */
	if (version != 0 && lf_bits_u(&bits, 1) != 0)
	{
		return false;
	}
	if (version != 0)
	{
		(void)mpeg_latm_value(&bits);
	}

	/* allStreamsSameTimeFraming, numSubFrames, numProgram and the first program's numLayer: the first layer's
	   configuration follows, after its length in bits when the version is 1. */
	lf_bits_skip(&bits, 1 + 6 + 4 + 3);
	if (version != 0)
	{
		(void)mpeg_latm_value(&bits);
	}
	if (bits.overrun)
	{
		return false;
	}

	/* The configuration starts at any bit; parse_aac_config reads it from a byte. */
	memset(config, 0, sizeof config);
	size = (size_t)(lf_bits_remaining(&bits) / 8 < sizeof config ? lf_bits_remaining(&bits) / 8 : sizeof config);
	for (i = 0; i < size; ++i)
	{
		config[i] = (uint8_t)lf_bits_u(&bits, 8);
	}
	return lf_parse_aac_config(lf_view_u8_make(config, size), arena, out);
}

/* ---- AVCHD camera metadata
   -------------------------------------------------------------------------------------------- */

/* "Modified DV pack metadata": an AVCHD camcorder's SEI user data, after this UUID, holds DV packs of a tag and four
   bytes each (IEC 61834-4 as AVCHD adapts it; ExifTool's H264.pm and MediaInfo read them the same way). */
static const uint8_t mpeg_mdpm_uuid[16] = {0x17, 0xEE, 0x8C, 0x60, 0xF8, 0x4D, 0x11, 0xD9,
                                           0x8C, 0xD6, 0x08, 0x00, 0x20, 0x0C, 0x9A, 0x66};

static int32_t mpeg_from_bcd(uint8_t b)
{
	if ((b >> 4) > 9 || (b & 0x0F) > 9)
	{
		return -1;
	}
	return (b >> 4) * 10 + (b & 0x0F);
}

static const char* mpeg_mdpm_maker(uint16_t code)
{
	switch (code)
	{
	case 0x0103: return "Panasonic";
	case 0x0108: return "Sony";
	case 0x1011: return "Canon";
	case 0x1104: return "JVC";
	default: return "";
	}
}

/* The recording date: pack 0x18 holds a time zone byte, the year in four BCD digits and the month; pack 0x19 the day,
   hour, minute and second. */
static lf_date mpeg_mdpm_date(const uint8_t* date, const uint8_t* time)
{
	const int32_t century = mpeg_from_bcd(date[1]);
	const int32_t year = mpeg_from_bcd(date[2]);
	const int32_t month = mpeg_from_bcd(date[3]);
	const int32_t day = mpeg_from_bcd(time[0]);
	const int32_t hour = mpeg_from_bcd(time[1]);
	const int32_t minute = mpeg_from_bcd(time[2]);
	const int32_t second = mpeg_from_bcd(time[3]);
	lf_date d;
	uint8_t zone;
	int32_t hours;
	bool west;

	memset(&d, 0, sizeof d);
	if (century < 0 || year < 0 || century * 100 + year == 0)
	{
		return d;
	}
	if (month < 1 || month > 12 || day < 1 || day > 31 || hour < 0 || hour > 23 || minute < 0 || minute > 59 ||
	    second < 0 || second > 59)
	{
		return d;
	}

	d.year = century * 100 + year;
	d.month = month;
	d.day = day;
	d.has_time = 1;
	d.hour = hour;
	d.minute = minute;
	d.second = second;

	/* The zone byte: bit 7 clear, then daylight saving, the sign, the hours and a half hour. Daylight saving is in
	   effect on top of the zone's standard time. All zeros is what cameras that keep no zone write - Panasonic's do -
	   so it states nothing. */
	zone = date[0];
	hours = zone >> 1 & 0x0F;
	west = (zone & 0x20) != 0;

	if ((zone & 0x80) == 0 && zone != 0 && hours <= (west ? 12 : 14))
	{
		const int32_t minutes = hours * 60 + (zone & 1 ? 30 : 0);

		d.zone = LF_TIME_ZONE_OFFSET;
		d.offset_minutes = (west ? -minutes : minutes) + (zone & 0x40 ? 60 : 0);
	}

	return d;
}

static bool mpeg_read_mdpm(dd_arena* arena, dd_view_u8 payload, lf_properties_draft* properties)
{
	const uint8_t* date = NULL;
	const uint8_t* time = NULL;
	uint16_t maker = 0;
	uint8_t model[12];
	bool has_model = false;
	size_t count;
	size_t i;
	const char* maker_name;

	if (payload.len < 21 || memcmp(payload.p, mpeg_mdpm_uuid, sizeof mpeg_mdpm_uuid) != 0 ||
	    !lf_starts_with(lf_view_u8_from(payload, 16), (dd_string)DD_STR("MDPM")))
	{
		return false;
	}

	memset(model, 0, sizeof model);
	count = payload.p[20];

	for (i = 0; i < count && 21 + i * 5 + 5 <= payload.len; ++i)
	{
		const uint8_t* pack = payload.p + 21 + i * 5;

		switch (pack[0])
		{
		case 0x18: date = pack + 1; break;
		case 0x19: time = pack + 1; break;
		case 0xE0: maker = lf_load_be16(pack + 1); break;
		case 0xE4:
		case 0xE5:
		case 0xE6:
			memcpy(model + (pack[0] - 0xE4) * 4, pack + 1, 4);
			has_model = true;
			break;
		default: break;
		}
	}

	if (date != NULL && time != NULL && !lf_date_valid(&properties->created))
	{
		properties->created = mpeg_mdpm_date(date, time);
	}

	maker_name = mpeg_mdpm_maker(maker);
	if (maker_name[0] != '\0' && properties->camera_make.len == 0)
	{
		properties->camera_make = dd_arena_string(arena, dd_string_cstr(maker_name));
	}

	/* Packs 0xE4 to 0xE6 hold the model's name in Sony's cameras; others use them otherwise. */
	if (has_model && maker == 0x0108 && properties->camera_model.len == 0)
	{
		properties->camera_model = lf_text_trim(lf_text_from_windows_1252(arena, lf_view_u8_make(model, sizeof model)));
	}

	return true;
}

uint32_t lf_mpeg_crc32(dd_view_u8 bytes)
{
	uint32_t crc = 0xFFFFFFFF;
	size_t n;

	for (n = 0; n < bytes.len; ++n)
	{
		uint32_t i;

		crc ^= (uint32_t)bytes.p[n] << 24;
		for (i = 0; i < 8; ++i)
		{
			crc = (crc & 0x80000000) != 0 ? (crc << 1) ^ 0x04C11DB7 : crc << 1;
		}
	}

	return crc;
}

static bool mpeg_fits(const lf_pes_header* h, size_t size)
{
	return h->packet_length == 0 || size <= 6u + h->packet_length;
}

lf_pes_read lf_read_pes_header(dd_view_u8 data, bool mpeg1, lf_pes_header* out)
{
	lf_pes_header h;
	size_t at;
	uint8_t flags;
	uint8_t marker;

	if (data.len < 6)
	{
		return LF_PES_READ_SHORT_DATA;
	}
	if (data.p[0] != 0 || data.p[1] != 0 || data.p[2] != 1 || data.p[3] < 0xBC)
	{
		return LF_PES_READ_INVALID;
	}

	memset(&h, 0, sizeof h);
	h.stream_id = data.p[3];
	h.packet_length = lf_load_be16(data.p + 4);

	/* The streams whose packets have no optional header: the program stream map, padding, private stream 2, ECM, EMM,
	   DSM-CC, H.222.1 type E and the program stream directory. */
	switch (h.stream_id)
	{
	case 0xBC:
	case 0xBE:
	case 0xBF:
	case 0xF0:
	case 0xF1:
	case 0xF2:
	case 0xF8:
	case 0xFF:
		h.size = 6;
		*out = h;
		return LF_PES_READ_OK;
	default: break;
	}

	/* A stated length bounds the header; an open one does not. */
	if (data.len < 7)
	{
		return LF_PES_READ_SHORT_DATA;
	}

	if ((data.p[6] & 0xC0) == 0x80)
	{
		if (data.len < 9)
		{
			return LF_PES_READ_SHORT_DATA;
		}

		flags = data.p[7];
		h.size = 9u + data.p[8];
		if (!mpeg_fits(&h, h.size))
		{
			return LF_PES_READ_INVALID;
		}
		if (data.len < h.size)
		{
			return LF_PES_READ_SHORT_DATA;
		}

		at = 9;

		/* '01' is forbidden, and FFmpeg reads no timestamp from it either. */
		if (flags >> 6 >= 2)
		{
			if (at + 5 > h.size)
			{
				return LF_PES_READ_INVALID;
			}
			h.has_pts = true;
			h.pts = lf_mpeg_read_timestamp(data.p + at);
			at += 5;
		}

		if (flags >> 6 == 3)
		{
			if (at + 5 > h.size)
			{
				return LF_PES_READ_INVALID;
			}
			h.has_dts = true;
			h.dts = lf_mpeg_read_timestamp(data.p + at);
			at += 5;
		}

		/* ESCR, ES rate, DSM trick mode, additional copy info and the previous packet's CRC. */
		if (flags & 0x20)
		{
			at += 6;
		}
		if (flags & 0x10)
		{
			at += 3;
		}
		if (flags & 0x08)
		{
			at += 1;
		}
		if (flags & 0x04)
		{
			at += 1;
		}
		if (flags & 0x02)
		{
			at += 2;
		}

		if ((flags & 0x01) && at < h.size)
		{
			const uint8_t extension = data.p[at++];

			/* PES private data, a pack header, the program packet sequence counter and the P-STD buffer. */
			if (extension & 0x80)
			{
				at += 16;
			}
			if ((extension & 0x40) && at < h.size)
			{
				at += 1u + data.p[at];
			}
			if (extension & 0x20)
			{
				at += 2;
			}
			if (extension & 0x10)
			{
				at += 2;
			}

			if ((extension & 0x01) && at + 2 <= h.size && (data.p[at] & 0x7F) != 0 && (data.p[at + 1] & 0x80) == 0)
			{
				h.has_extended_stream_id = true;
				h.extended_stream_id = data.p[at + 1];
			}
		}

		*out = h;
		return LF_PES_READ_OK;
	}

	if (!mpeg1)
	{
		return LF_PES_READ_INVALID;
	}

	/* MPEG-1's form: up to 16 stuffing bytes, the STD buffer's size, then the timestamps or 0x0F. */
	at = 6;

	{
		uint32_t stuffing;

		for (stuffing = 0;; ++stuffing)
		{
			if (at >= data.len)
			{
				return LF_PES_READ_SHORT_DATA;
			}
			if (data.p[at] != 0xFF)
			{
				break;
			}
			if (stuffing == 16)
			{
				return LF_PES_READ_INVALID;
			}
			++at;
		}
	}

	if ((data.p[at] & 0xC0) == 0x40)
	{
		at += 2;
		if (at >= data.len)
		{
			return LF_PES_READ_SHORT_DATA;
		}
	}

	marker = data.p[at] & 0xF0;

	if (marker == 0x20 || marker == 0x30)
	{
		const size_t end = at + (marker == 0x30 ? 10u : 5u);

		if (data.len < end)
		{
			return LF_PES_READ_SHORT_DATA;
		}
		h.has_pts = true;
		h.pts = lf_mpeg_read_timestamp(data.p + at);
		if (marker == 0x30)
		{
			h.has_dts = true;
			h.dts = lf_mpeg_read_timestamp(data.p + at + 5);
		}
		at = end;
	}
	else if (data.p[at] == 0x0F)
	{
		++at;
	}
	else
	{
		return LF_PES_READ_INVALID;
	}

	h.size = at;
	if (!mpeg_fits(&h, h.size))
	{
		return LF_PES_READ_INVALID;
	}
	*out = h;
	return LF_PES_READ_OK;
}

lf_es_type lf_es_type_from_stream_type(uint8_t stream_type, uint32_t program_registration)
{
	if (program_registration == lf_mpeg_registration("HDMV") || program_registration == lf_mpeg_registration("HDPR"))
	{
		switch (stream_type)
		{
		case 0x80: return mpeg_audio_type("pcm", LF_ES_SYNTAX_LPCM_BLURAY);
		case 0x81: return mpeg_audio_type("ac3", LF_ES_SYNTAX_AC3);
		case 0x82:
		case 0x85:
		case 0x86:
		case 0xA2: return mpeg_audio_type("dts", LF_ES_SYNTAX_DTS);
		case 0x83: return mpeg_audio_type("truehd", LF_ES_SYNTAX_NONE);
		case 0x84:
		case 0xA1: return mpeg_audio_type("eac3", LF_ES_SYNTAX_AC3);
		case 0x90: return mpeg_subtitle_type("hdmv_pgs_subtitle");
		case 0x92: return mpeg_subtitle_type("hdmv_text_subtitle");
		default: break;
		}
	}

	switch (stream_type)
	{
	case 0x01: return mpeg_video_type("mpeg1", LF_ES_SYNTAX_MPEG_VIDEO);
	case 0x02: return mpeg_video_type("mpeg2", LF_ES_SYNTAX_MPEG_VIDEO);
	/* The layer is the frame header's to say; until one is read, MP2 is what broadcasts and discs carry. */
	case 0x03:
	case 0x04: return mpeg_audio_type("mp2", LF_ES_SYNTAX_MPEG_AUDIO);
	case 0x0F: return mpeg_audio_type("aac", LF_ES_SYNTAX_ADTS);
	case 0x10: return mpeg_video_type("mpeg4", LF_ES_SYNTAX_MPEG4_VIDEO);
	case 0x11: return mpeg_audio_type("aac", LF_ES_SYNTAX_LATM);
	case 0x1B:
	case 0x20: return mpeg_video_type("h264", LF_ES_SYNTAX_H264);
	case 0x1C: return mpeg_audio_type("aac", LF_ES_SYNTAX_NONE);
	case 0x21: return mpeg_video_type("jpeg2000", LF_ES_SYNTAX_NONE);
	case 0x24: return mpeg_video_type("hevc", LF_ES_SYNTAX_HEVC);
	case 0x33: return mpeg_video_type("vvc", LF_ES_SYNTAX_NONE);
	case 0x42: return mpeg_video_type("cavs", LF_ES_SYNTAX_NONE);
	case 0xD1: return mpeg_video_type("dirac", LF_ES_SYNTAX_NONE);
	case 0xD2: return mpeg_video_type("avs2", LF_ES_SYNTAX_NONE);
	case 0xD4: return mpeg_video_type("avs3", LF_ES_SYNTAX_NONE);
	case 0xEA: return mpeg_video_type("vc1", LF_ES_SYNTAX_VC1);
	/* ATSC's AC-3 and E-AC-3, and the DTS FFmpeg finds beside them. */
	case 0x81: return mpeg_audio_type("ac3", LF_ES_SYNTAX_AC3);
	case 0x87: return mpeg_audio_type("eac3", LF_ES_SYNTAX_AC3);
	case 0x8A: return mpeg_audio_type("dts", LF_ES_SYNTAX_DTS);
	case 0x86:
		if (program_registration == lf_mpeg_registration("CUEI"))
		{
			return mpeg_data_type("scte_35");
		}
		return mpeg_type(LF_MEDIA_STREAM_KIND_DATA, "", LF_ES_SYNTAX_NONE);
	default: return mpeg_type(LF_MEDIA_STREAM_KIND_DATA, "", LF_ES_SYNTAX_NONE);
	}
}

void lf_apply_es_type(const lf_es_type* type, lf_media_stream_draft* stream)
{
	lf_video_header fixed;

	stream->kind = type->kind;
	stream->codec = dd_string_cstr(type->codec);

	lf_video_header_reset(&fixed);
	if (type->kind == LF_MEDIA_STREAM_KIND_VIDEO && lf_fixed_video_format(type->codec, &fixed))
	{
		lf_apply_video_header(&fixed, &stream->video);
	}
}

void lf_read_es_descriptors(dd_view_u8 loop, dd_arena* arena, lf_es_descriptors* out)
{
	dd_string subtitle_language = dd_string_make(NULL, 0);
	dd_string supplementary_language = dd_string_make(NULL, 0);
	size_t at = 0;

	memset(out, 0, sizeof *out);
	out->language = dd_string_make(NULL, 0);
	out->described = mpeg_type(LF_MEDIA_STREAM_KIND_DATA, "", LF_ES_SYNTAX_NONE);
	out->registered = mpeg_type(LF_MEDIA_STREAM_KIND_DATA, "", LF_ES_SYNTAX_NONE);

	while (at + 2 <= loop.len)
	{
		const uint8_t tag = loop.p[at];
		const size_t length = loop.p[at + 1];
		dd_view_u8 body;

		if (length > loop.len - at - 2)
		{
			break;
		}

		body = lf_view_u8_sub(loop, at + 2, length);
		at += 2 + length;

		switch (tag)
		{
		case 0x05:
			if (length >= 4 && out->registration == 0)
			{
				out->registration = lf_load_be32(body.p);
			}
			break;
		case 0x0A:
			/* ISO 639: a code and an audio type each; type 3 is a commentary for the visually impaired. */
			{
				size_t i;

				for (i = 0; i + 4 <= length; i += 4)
				{
					if (out->language.len == 0)
					{
						out->language = mpeg_language_code(arena, lf_view_u8_sub(body, i, 3));
					}
					if (body.p[i + 3] == 3)
					{
						out->audio_description = true;
					}
				}
			}
			break;
		case 0x56:
		case 0x59:
			if (!lf_es_type_known(&out->described))
			{
				out->described = mpeg_type_from_descriptor(tag);
			}
			if (subtitle_language.len == 0)
			{
				subtitle_language = mpeg_language_code(arena, body);
			}
			break;
		case 0x6A:
		case 0x7A:
			if (!lf_es_type_known(&out->described))
			{
				out->described = mpeg_type_from_descriptor(tag);
			}

			/* A component type whose service type is 2 serves the visually impaired. */
			if (length >= 2 && (body.p[0] & 0x80) && (body.p[1] >> 3 & 7) == 2)
			{
				out->audio_description = true;
			}
			break;
		case 0x7B:
			if (!lf_es_type_known(&out->described))
			{
				out->described = mpeg_type_from_descriptor(tag);
			}
			break;
		case 0x7F:
			/* DVB extensions: Opus's channel configuration, and the supplementary audio descriptor. */
			if (length >= 2 && body.p[0] == 0x80 && body.p[1] <= 8)
			{
				out->opus_channels = body.p[1] != 0 ? body.p[1] : 2u;
			}

			if (length >= 2 && body.p[0] == 0x06)
			{
				if ((body.p[1] >> 2 & 0x1F) == 1)
				{
					out->audio_description = true;
				}
				if ((body.p[1] & 1) && length >= 5)
				{
					supplementary_language = mpeg_language_code(arena, lf_view_u8_sub(body, 2, 3));
				}
			}
			break;
		default: break;
		}
	}

	/* The more particular descriptors' languages stand over ISO 639's, as FFmpeg sets them. */
	if (subtitle_language.len != 0)
	{
		out->language = subtitle_language;
	}
	if (supplementary_language.len != 0)
	{
		out->language = supplementary_language;
	}
	if (out->registration != 0)
	{
		out->registered = mpeg_type_from_registration(out->registration);
	}
}

uint32_t lf_find_registration(dd_view_u8 loop)
{
	size_t at = 0;

	while (at + 2 <= loop.len)
	{
		const size_t length = loop.p[at + 1];

		if (length > loop.len - at - 2)
		{
			break;
		}
		if (loop.p[at] == 0x05 && length >= 4)
		{
			return lf_load_be32(loop.p + at + 2);
		}
		at += 2 + length;
	}

	return 0;
}

static dd_string mpeg_text(dd_arena* arena, const char* s)
{
	return dd_arena_string(arena, dd_string_cstr(s));
}

/* The two texts one after the other, made in arena. */
static dd_string mpeg_join(dd_arena* arena, dd_string a, dd_string b)
{
	dd_slice_u8 out;

	if (a.len == 0)
	{
		return dd_arena_string(arena, b);
	}
	if (b.len == 0)
	{
		return dd_arena_string(arena, a);
	}

	out = dd_arena_bytes(arena, a.len + b.len);
	if (out.p == NULL)
	{
		return dd_string_make(NULL, 0);
	}

	memcpy(out.p, a.p, a.len);
	memcpy(out.p + a.len, b.p, b.len);
	return lf_string_make(out.p, a.len + b.len);
}

/* A descriptor's line in the structure rows, joined to the ones before it with a comma. */
static dd_string mpeg_add_part(dd_arena* arena, dd_string text, dd_string part)
{
	if (text.len != 0)
	{
		text = mpeg_join(arena, text, mpeg_text(arena, ", "));
	}
	return mpeg_join(arena, text, part);
}

/* "registration HDMV, language eng" for the structure rows, in arena. */
dd_string lf_describe_descriptors(dd_view_u8 loop, dd_arena* arena)
{
	dd_string text = dd_string_make(NULL, 0);
	size_t at = 0;

	while (at + 2 <= loop.len)
	{
		const uint8_t tag = loop.p[at];
		const size_t length = loop.p[at + 1];
		dd_view_u8 body;

		if (length > loop.len - at - 2)
		{
			text = mpeg_add_part(arena, text, mpeg_text(arena, "damaged descriptor"));
			break;
		}

		body = lf_view_u8_sub(loop, at + 2, length);
		at += 2 + length;

		switch (tag)
		{
		case 0x05:
			if (length >= 4)
			{
				uint8_t buf[32];
				const size_t n = lf_media_box_type_text(lf_load_be32(body.p), lf_slice_u8_make(buf, sizeof buf));

				text = mpeg_add_part(arena, text,
				                     mpeg_join(arena, mpeg_text(arena, "registration "), lf_string_make(buf, n)));
			}
			else
			{
				text = mpeg_add_part(arena, text, mpeg_text(arena, "registration"));
			}
			break;
		case 0x0A:
			if (length >= 3 && mpeg_is_letter(body.p[0]) && mpeg_is_letter(body.p[1]) && mpeg_is_letter(body.p[2]))
			{
				text = mpeg_add_part(arena, text,
				                     mpeg_join(arena, mpeg_text(arena, "language "), lf_string_make(body.p, 3)));
			}
			else
			{
				text = mpeg_add_part(arena, text, mpeg_text(arena, "language"));
			}
			break;
		case 0x56: text = mpeg_add_part(arena, text, mpeg_text(arena, "teletext")); break;
		case 0x59: text = mpeg_add_part(arena, text, mpeg_text(arena, "DVB subtitles")); break;
		case 0x6A: text = mpeg_add_part(arena, text, mpeg_text(arena, "AC-3")); break;
		case 0x7A: text = mpeg_add_part(arena, text, mpeg_text(arena, "E-AC-3")); break;
		case 0x7B: text = mpeg_add_part(arena, text, mpeg_text(arena, "DTS")); break;
		default:
		{
			char buf[32];
			const int n = snprintf(buf, sizeof buf, "descriptor 0x%02" PRIX32, (uint32_t)tag);

			text = mpeg_add_part(arena, text, dd_arena_string(arena, lf_string_make((const uint8_t*)buf, (size_t)n)));
			break;
		}
		}
	}

	return text;
}

/* ---- Elementary stream probes
   ------------------------------------------------------------------------------------------- */

static bool mpeg_is_b3(uint8_t c)
{
	return c == 0xB3;
}

static bool mpeg_is_b0(uint8_t c)
{
	return c == 0xB0;
}

static bool mpeg_is_visual_object(uint8_t c)
{
	return c <= 0x2F || c == 0xB0 || c == 0xB5;
}

static bool mpeg_is_layer(uint8_t c)
{
	return c >= 0x20 && c <= 0x2F;
}

static bool mpeg_is_0f(uint8_t c)
{
	return c == 0x0F;
}

static bool mpeg_is_0e(uint8_t c)
{
	return c == 0x0E;
}

static dd_view_u8 mpeg_window(const lf_es_probe* probe)
{
	return lf_byte_list_view(&probe->data);
}

void lf_es_probe_init(lf_es_probe* probe, lf_es_syntax syntax, bool camera)
{
	memset(probe, 0, sizeof *probe);
	probe->syntax = syntax;
	probe->camera = camera && (syntax == LF_ES_SYNTAX_H264 || syntax == LF_ES_SYNTAX_VIDEO);
	probe->done = syntax == LF_ES_SYNTAX_NONE;
	probe->aligned = true;
	probe->next_attempt = 0;
}

/* Drops everything but the last keep bytes of the window, moving them to its start in the same storage. */
static void mpeg_window_keep_tail(lf_byte_list* list, size_t keep)
{
	const size_t drop = list->len - keep;

	memmove(list->p, list->p + drop, keep);
	list->len = keep;
}

static bool mpeg_identify_video(lf_es_probe* probe, lf_media_stream_draft* stream, bool final)
{
	/* Program stream video the map does not name, told apart as FFmpeg's probes tell it: a sequence header is MPEG-1 or
	   MPEG-2 video, a visual object sequence MPEG-4 Part 2, a parameter set H.264 or HEVC; and a video object layer
	   after a video object MPEG-4 Part 2 again. An H.264 parameter set is believed only with a profile H.264 has, since
	   MPEG-2's slice start codes look like one. */
	static const uint8_t profiles[] = {44, 66, 77, 83, 86, 88, 100, 110, 118, 122, 128, 134, 135, 138, 139, 144, 244};
	const dd_view_u8 data = mpeg_window(probe);
	lf_es_type type = mpeg_type(LF_MEDIA_STREAM_KIND_DATA, "", LF_ES_SYNTAX_NONE);

	if (mpeg_find_start_code(data, 0, mpeg_is_b3) != LF_MPEG_NPOS)
	{
		type = mpeg_video_type("mpeg2", LF_ES_SYNTAX_MPEG_VIDEO);
	}
	else if (mpeg_find_start_code(data, 0, mpeg_is_b0) != LF_MPEG_NPOS)
	{
		type = mpeg_video_type("mpeg4", LF_ES_SYNTAX_MPEG4_VIDEO);
	}
	else
	{
		uint8_t previous = 0xFF;
		size_t at;

		for (at = mpeg_next_start_code(data, 0); at != LF_MPEG_NPOS && !lf_es_type_known(&type);
		     at = mpeg_next_start_code(data, at + 3))
		{
			const uint8_t code = data.p[at + 3];
			const uint8_t next = at + 4 < data.len ? data.p[at + 4] : 0;
			const uint8_t after = at + 5 < data.len ? data.p[at + 5] : 0;
			size_t k;
			bool listed = false;

			for (k = 0; k < sizeof profiles / sizeof profiles[0]; ++k)
			{
				if (profiles[k] == next)
				{
					listed = true;
				}
			}

			if ((code & 0x9F) == 0x07 && listed && (after & 0x03) == 0)
			{
				type = mpeg_video_type("h264", LF_ES_SYNTAX_H264);
			}
			else if ((code == 0x40 || code == 0x42 || code == 0x46) && next == 0x01)
			{
				type = mpeg_video_type("hevc", LF_ES_SYNTAX_HEVC);
			}
			else if (code >= 0x20 && code <= 0x2F && previous <= 0x1F)
			{
				type = mpeg_video_type("mpeg4", LF_ES_SYNTAX_MPEG4_VIDEO);
			}

			previous = code;
		}
	}

	if (!lf_es_type_known(&type))
	{
		if (final)
		{
			probe->done = true;
		}
		return false;
	}

	lf_apply_es_type(&type, stream);
	probe->syntax = type.syntax;
	return true;
}

typedef struct mpeg_nal_pass
{
	lf_es_probe* probe;
	dd_arena* arena;
	lf_media_stream_draft* stream;
	lf_properties_draft* properties;
	bool final;
	bool hevc;
	const uint8_t* end;
} mpeg_nal_pass;

static bool mpeg_visit_annexb_nal(void* ctx, dd_view_u8 nal)
{
	mpeg_nal_pass* pass = (mpeg_nal_pass*)ctx;
	lf_es_probe* probe = pass->probe;
	uint8_t type;
	bool whole;

	if (nal.len == 0 || (nal.p[0] & 0x80))
	{
		return true;
	}

	/* A unit is whole when a start code follows it; the last in the window may still be arriving. */
	whole = pass->final || (size_t)(pass->end - (nal.p + nal.len)) >= 3;

	if (pass->hevc)
	{
		if (nal.len >= 2 && (nal.p[0] >> 1 & 0x3F) == 33 && !probe->parameters && whole)
		{
			lf_video_header header;

			lf_video_header_reset(&header);
			if (lf_parse_hevc_sps(nal, pass->arena, &header))
			{
				lf_apply_video_header(&header, &pass->stream->video);
				probe->parameters = true;
			}
		}

		return !probe->parameters;
	}

	type = nal.p[0] & 0x1F;

	if (type == 7 && !probe->parameters && whole)
	{
		lf_video_header header;

		lf_video_header_reset(&header);
		if (lf_parse_h264_sps(nal, pass->arena, &header))
		{
			lf_apply_video_header(&header, &pass->stream->video);
			probe->parameters = true;
		}
	}
	else if (type == 6 && probe->camera && !probe->first_unit && !probe->camera_read && whole)
	{
		/* The first access unit's SEI, where AVCHD keeps the camera's metadata. */
		probe->camera_read = lf_read_avchd_camera(nal, pass->arena, pass->properties);
	}
	else if (type >= 1 && type <= 5)
	{
		/* A slice: the first access unit's SEI, where AVCHD keeps the camera's metadata, is behind. */
		probe->first_unit = true;
	}

	return !(probe->parameters && (probe->first_unit || !probe->camera));
}

static void mpeg_read_annexb(lf_es_probe* probe, dd_arena* arena, lf_media_stream_draft* stream,
                             lf_properties_draft* properties, bool final, bool hevc)
{
	const dd_view_u8 data = mpeg_window(probe);
	mpeg_nal_pass pass;

	pass.probe = probe;
	pass.arena = arena;
	pass.stream = stream;
	pass.properties = properties;
	pass.final = final;
	pass.hevc = hevc;
	pass.end = data.p + data.len;

	lf_for_each_annexb_nal(data, mpeg_visit_annexb_nal, &pass);
	probe->done = probe->parameters && (hevc || probe->first_unit || !probe->camera);
}

static void mpeg_read_mpeg_video(lf_es_probe* probe, dd_arena* arena, lf_media_stream_draft* stream, bool final)
{
	const dd_view_u8 data = mpeg_window(probe);
	size_t at = mpeg_find_start_code(data, 0, mpeg_is_b3);

	while (at != LF_MPEG_NPOS)
	{
		/* The header's fixed eight bytes, then up to two quantiser matrices; the start code after them says whether a
		   sequence extension follows, which MPEG-2 has and MPEG-1 has not. */
		const size_t next = mpeg_next_start_code(data, at + 12);
		const bool extension = next != LF_MPEG_NPOS && data.p[next + 3] == 0xB5;
		lf_video_header header;

		if (!final && (next == LF_MPEG_NPOS || (extension && next + 10 > data.len)))
		{
			return;
		}

		lf_video_header_reset(&header);
		if (lf_parse_mpeg12_video(lf_view_u8_from(data, at), arena, &header))
		{
			lf_apply_video_header(&header, &stream->video);
			stream->codec = dd_string_cstr(extension && next + 4 < data.len && (data.p[next + 4] >> 4) == 1 ? "mpeg2"
			                                                                                                : "mpeg1");
			probe->done = true;
			return;
		}

		at = mpeg_find_start_code(data, at + 4, mpeg_is_b3);
	}
}

static void mpeg_read_mpeg4_video(lf_es_probe* probe, dd_arena* arena, lf_media_stream_draft* stream, bool final)
{
	/* From the first visual object sequence, visual object or video object start code, through a whole video object
	   layer. */
	const dd_view_u8 data = mpeg_window(probe);
	const size_t first = mpeg_find_start_code(data, 0, mpeg_is_visual_object);
	size_t layer;
	lf_video_header header;

	if (first == LF_MPEG_NPOS)
	{
		return;
	}

	layer = mpeg_find_start_code(data, first, mpeg_is_layer);
	if (layer == LF_MPEG_NPOS || (!final && mpeg_next_start_code(data, layer + 4) == LF_MPEG_NPOS))
	{
		return;
	}

	lf_video_header_reset(&header);
	if (!lf_parse_mpeg4_video(lf_view_u8_from(data, first), arena, &header))
	{
		return;
	}

	lf_apply_video_header(&header, &stream->video);
	probe->done = true;
}

static void mpeg_read_vc1(lf_es_probe* probe, dd_arena* arena, lf_media_stream_draft* stream, bool final)
{
	/* An Advanced profile sequence header and the entry point after it, which FFmpeg's decoder needs both of, as a VfW
	   record holds them. */
	const dd_view_u8 data = mpeg_window(probe);
	const size_t sequence = mpeg_find_start_code(data, 0, mpeg_is_0f);
	size_t entry;
	lf_video_header header;

	if (sequence == LF_MPEG_NPOS)
	{
		return;
	}

	entry = mpeg_find_start_code(data, sequence + 4, mpeg_is_0e);
	if (!final && (entry == LF_MPEG_NPOS || mpeg_next_start_code(data, entry + 4) == LF_MPEG_NPOS))
	{
		return;
	}

	lf_video_header_reset(&header);
	if (!lf_parse_vc1_sequence(lf_view_u8_from(data, sequence), arena, &header))
	{
		return;
	}

	lf_apply_video_header(&header, &stream->video);
	probe->done = true;
}

static void mpeg_read_frames(lf_es_probe* probe, dd_arena* arena, lf_media_stream_draft* stream, bool final)
{
	const dd_view_u8 data = mpeg_window(probe);
	const size_t need = mpeg_frame_header_bytes(probe->syntax);
	size_t at;

	for (at = 0; at + 4 <= data.len; ++at)
	{
		mpeg_audio_frame frame;
		size_t length;

		if (!mpeg_frame_sync(probe->syntax, data.p + at))
		{
			continue;
		}

		if (at + need > data.len)
		{
			if (!final)
			{
				return;
			}
			break;
		}

		if (!mpeg_parse_frame(arena, probe->syntax, lf_view_u8_from(data, at), &frame))
		{
			continue;
		}

		/* A header is believed when the next frame's follows it, or when it opens the stream's first payload, where a
		   stream's first frame begins; otherwise the next frame is waited for. */
		length = frame.header.frame_bytes;

		if (length != 0 && length < data.len - at && data.len - at - length >= need)
		{
			mpeg_audio_frame following;
			const size_t next = at + length;

			if (!mpeg_frame_sync(probe->syntax, data.p + next) ||
			    !mpeg_parse_frame(arena, probe->syntax, lf_view_u8_from(data, next), &following))
			{
				continue;
			}
		}
		else if (!final && !(at == 0 && probe->aligned))
		{
			return;
		}

		lf_apply_audio_header(&frame.header, &stream->audio);
		if (frame.codec[0] != '\0')
		{
			stream->codec = dd_string_cstr(frame.codec);
		}

		/* MPEG audio, AC-3 and DTS frames state the stream's bit rate; an ADTS frame's length says only its own, which
		   in a variable rate is not the stream's. */
		if (frame.header.bit_rate != 0 && probe->syntax != LF_ES_SYNTAX_ADTS)
		{
			stream->bit_rate = frame.header.bit_rate;
		}
		probe->samples_per_frame = frame.header.samples_per_frame;
		probe->done = true;
		return;
	}
}

static void mpeg_read_latm(lf_es_probe* probe, dd_arena* arena, lf_media_stream_draft* stream)
{
	/* LOAS frames: the sync word 0x2B7 in 11 bits and a 13-bit length, then an AudioMuxElement. */
	const dd_view_u8 data = mpeg_window(probe);
	size_t at = 0;

	while (at + 3 <= data.len)
	{
		size_t length;
		lf_audio_header header;

		if (data.p[at] != 0x56 || (data.p[at + 1] & 0xE0) != 0xE0)
		{
			++at;
			continue;
		}

		length = (size_t)(data.p[at + 1] & 0x1F) << 8 | data.p[at + 2];
		if (at + 3 + length > data.len)
		{
			return;
		}

		memset(&header, 0, sizeof header);
		if (mpeg_read_stream_mux_config(arena, lf_view_u8_sub(data, at + 3, length), &header))
		{
			lf_apply_audio_header(&header, &stream->audio);
			probe->samples_per_frame = header.samples_per_frame;
			probe->done = true;
			return;
		}

		at += 3 + length;
	}
}

static void mpeg_read_lpcm(lf_es_probe* probe, lf_media_stream_draft* stream)
{
	lf_audio_draft* audio = &stream->audio;
	const dd_view_u8 data = mpeg_window(probe);

	if (probe->syntax == LF_ES_SYNTAX_LPCM_BLURAY)
	{
		/* Blu-ray's header: the payload's size, a channel layout and a rate, then the sample size. */
		static const uint8_t channels[16] = {0, 1, 0, 2, 3, 3, 4, 4, 5, 6, 7, 8, 0, 0, 0, 0};
		uint8_t rate;
		uint8_t bits;

		if (data.len < 4)
		{
			return;
		}

		rate = data.p[2] & 0x0F;
		bits = data.p[3] >> 6;

		audio->sample_rate = rate == 1 ? 48000 : rate == 4 ? 96000 : rate == 5 ? 192000 : 0;
		audio->channels = channels[data.p[2] >> 4];
		audio->bits_per_sample = bits == 0 ? 0 : 12 + bits * 4u;
	}
	else
	{
		/* DVD's: emphasis, mute and the frame number; then the sample size, the rate and the channels. */
		static const uint32_t rates[4] = {48000, 96000, 44100, 32000};
		uint8_t quantization;

		if (data.len < 3)
		{
			return;
		}

		quantization = data.p[1] >> 6;

		audio->sample_rate = rates[data.p[1] >> 4 & 3];
		audio->channels = (data.p[1] & 7) + 1u;
		audio->bits_per_sample = quantization == 3 ? 0 : 16 + quantization * 4u;
	}

	audio->float_samples = false;
	probe->done = true;
}

static void mpeg_probe_attempt(lf_es_probe* probe, dd_arena* arena, lf_media_stream_draft* stream,
                               lf_properties_draft* properties, bool final);

/* The next stream's bytes are gathered in the window, which is trimmed to its last bytes when full. */
void lf_es_probe_add(lf_es_probe* probe, dd_view_u8 bytes, dd_arena* arena, lf_media_stream_draft* stream,
                     lf_properties_draft* properties)
{
	while (!probe->done && bytes.len != 0)
	{
		const size_t room = LF_MPEG_PROBE_WINDOW - probe->data.len;
		const size_t take = bytes.len < room ? bytes.len : room;

		if (!lf_byte_list_append(arena, &probe->data, lf_view_u8_sub(bytes, 0, take)))
		{
			return;
		}
		bytes = lf_view_u8_from(bytes, take);

		/* Each look doubles what it reads, so the window is searched a few times rather than at every packet. */
		if (probe->data.len >= probe->next_attempt || probe->data.len >= LF_MPEG_PROBE_WINDOW)
		{
			mpeg_probe_attempt(probe, arena, stream, properties, false);
			probe->next_attempt = probe->data.len * 2 > 256 ? probe->data.len * 2 : 256;
		}

		if (!probe->done && probe->data.len >= LF_MPEG_PROBE_WINDOW)
		{
			mpeg_window_keep_tail(&probe->data, LF_MPEG_PROBE_KEEP);
			probe->aligned = false;
			probe->next_attempt = LF_MPEG_PROBE_WINDOW;
		}
	}
}

/* No more bytes will come: what was gathered is read as it stands. */
void lf_es_probe_finish(lf_es_probe* probe, dd_arena* arena, lf_media_stream_draft* stream,
                        lf_properties_draft* properties)
{
	if (!probe->done && probe->data.len != 0)
	{
		mpeg_probe_attempt(probe, arena, stream, properties, true);
	}
	probe->done = true;
	probe->data.len = 0;
}

uint64_t lf_es_probe_end_ticks(const lf_es_probe* probe, const lf_media_stream_draft* stream, uint64_t last_payload)
{
	const lf_audio_draft* audio = &stream->audio;
	uint64_t samples;

	if (stream->kind == LF_MEDIA_STREAM_KIND_VIDEO)
	{
		if (!(stream->video.frame_rate > 0))
		{
			return 0;
		}
		return (uint64_t)floor((double)LF_MPEG_TICKS_PER_SECOND / stream->video.frame_rate + 1e-6);
	}

	if (stream->kind != LF_MEDIA_STREAM_KIND_AUDIO || audio->sample_rate == 0)
	{
		return 0;
	}

	samples = probe->samples_per_frame;

	/* LPCM packets hold what their size says, as FFmpeg counts them: Blu-ray's in pairs of channels after a 4-byte
	   header, DVD's in pairs of samples after a 3-byte one. */
	if (probe->syntax == LF_ES_SYNTAX_LPCM_BLURAY && audio->bits_per_sample >= 8 && audio->channels != 0 &&
	    last_payload >= 4)
	{
		const uint64_t frame_bytes = (uint64_t)(audio->channels + (audio->channels & 1)) * audio->bits_per_sample / 8;
		samples = (last_payload - 4) / frame_bytes;
	}
	else if (probe->syntax == LF_ES_SYNTAX_LPCM_DVD && audio->bits_per_sample >= 8 && audio->channels != 0 &&
	         last_payload >= 3)
	{
		const uint64_t frame_bytes = (uint64_t)audio->bits_per_sample * 2u / 8u * audio->channels;
		samples = 2 * ((last_payload - 3) / frame_bytes);
	}

	return samples * LF_MPEG_TICKS_PER_SECOND / audio->sample_rate;
}

static void mpeg_probe_attempt(lf_es_probe* probe, dd_arena* arena, lf_media_stream_draft* stream,
                               lf_properties_draft* properties, bool final)
{
	if (probe->syntax == LF_ES_SYNTAX_VIDEO && !mpeg_identify_video(probe, stream, final))
	{
		return;
	}

	switch (probe->syntax)
	{
	case LF_ES_SYNTAX_H264: mpeg_read_annexb(probe, arena, stream, properties, final, false); break;
	case LF_ES_SYNTAX_HEVC: mpeg_read_annexb(probe, arena, stream, properties, final, true); break;
	case LF_ES_SYNTAX_MPEG_VIDEO: mpeg_read_mpeg_video(probe, arena, stream, final); break;
	case LF_ES_SYNTAX_MPEG4_VIDEO: mpeg_read_mpeg4_video(probe, arena, stream, final); break;
	case LF_ES_SYNTAX_VC1: mpeg_read_vc1(probe, arena, stream, final); break;
	case LF_ES_SYNTAX_MPEG_AUDIO:
	case LF_ES_SYNTAX_ADTS:
	case LF_ES_SYNTAX_AC3:
	case LF_ES_SYNTAX_DTS: mpeg_read_frames(probe, arena, stream, final); break;
	case LF_ES_SYNTAX_LATM: mpeg_read_latm(probe, arena, stream); break;
	case LF_ES_SYNTAX_LPCM_BLURAY:
	case LF_ES_SYNTAX_LPCM_DVD: mpeg_read_lpcm(probe, stream); break;
	case LF_ES_SYNTAX_NONE:
	case LF_ES_SYNTAX_VIDEO: probe->done = true; break;
	}

	if (probe->done)
	{
		probe->data.len = 0;
	}
}

bool lf_read_avchd_camera(dd_view_u8 sei, dd_arena* arena, lf_properties_draft* properties)
{
	uint8_t* rbsp;
	size_t n = 0;
	size_t i;
	size_t at;
	uint32_t zeros = 0;

	if (sei.len < 2)
	{
		return false;
	}

	/* The payload as the SEI syntax reads it, without the emulation prevention bytes. */
	{
		dd_slice_u8 storage = dd_arena_bytes(arena, sei.len);

		if (storage.p == NULL)
		{
			return false;
		}
		rbsp = storage.p;
	}

	for (i = 1; i < sei.len; ++i)
	{
		const uint8_t b = sei.p[i];

		if (zeros >= 2 && b == 3)
		{
			zeros = 0;
			continue;
		}

		rbsp[n++] = b;
		zeros = b == 0 ? zeros + 1 : 0;
	}

	/* SEI messages: a type and a size, each in bytes of 255 and a last, then the payload. */
	for (at = 0; at + 2 <= n;)
	{
		size_t type = 0;
		size_t size = 0;

		while (at < n && rbsp[at] == 0xFF)
		{
			type += rbsp[at++];
		}
		if (at >= n)
		{
			return false;
		}
		type += rbsp[at++];

		while (at < n && rbsp[at] == 0xFF)
		{
			size += rbsp[at++];
		}
		if (at >= n)
		{
			return false;
		}
		size += rbsp[at++];

		if (size > n - at)
		{
			return false;
		}

		/* Type 5 is user data registered by a UUID. */
		if (type == 5 && mpeg_read_mdpm(arena, lf_view_u8_make(rbsp + at, size), properties))
		{
			return true;
		}
		at += size;
	}

	return false;
}

int64_t lf_timestamp_line_place(lf_timestamp_line* line, uint64_t timestamp)
{
	const uint64_t t = timestamp % line->wrap;
	uint64_t ahead;
	int64_t offset;

	if (!line->has_reference)
	{
		line->has_reference = true;
		line->reference = t;
	}

	ahead = (t + line->wrap - line->reference) % line->wrap;
	offset = ahead >= line->wrap - line->before ? (int64_t)ahead - (int64_t)line->wrap : (int64_t)ahead;
	return (int64_t)line->reference + offset;
}

double lf_finish_pts_durations(lf_timed_stream* streams, size_t count)
{
	bool has_start = false;
	bool has_end = false;
	int64_t start = 0;
	int64_t end = 0;
	size_t i;

	for (i = 0; i < count; ++i)
	{
		lf_timed_stream* t = &streams[i];
		int64_t first;
		int64_t stream_end;

		if (t->stream == NULL || !t->clock.has_first || !t->clock.has_last)
		{
			continue;
		}
		if (t->stream->kind != LF_MEDIA_STREAM_KIND_VIDEO && t->stream->kind != LF_MEDIA_STREAM_KIND_AUDIO)
		{
			continue;
		}

		first = t->clock.first;
		stream_end = t->clock.last + (int64_t)t->end_ticks;
		if (stream_end <= first)
		{
			continue;
		}

		t->stream->duration = (double)(stream_end - first) / (double)LF_MPEG_TICKS_PER_SECOND;
		if (!has_start || first < start)
		{
			start = first;
			has_start = true;
		}
		if (!has_end || stream_end > end)
		{
			end = stream_end;
			has_end = true;
		}
	}

	if (!has_start || !has_end || end <= start)
	{
		return 0;
	}
	return (double)(end - start) / (double)LF_MPEG_TICKS_PER_SECOND;
}

/*@@MORE@@*/
