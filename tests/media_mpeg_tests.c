// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Tests of the MPEG transport and program stream media scans. Each stream is built here packet by packet - the
// tables with their CRCs, PES packets with their timestamps, the codec headers bit by bit - so every field a test reads
// back is one it put there; each is also cut short and damaged.

#include "lf_test_support.h"

#include "lf_file.h"
#include "media_mpeg_internal.h"

#include "libfiles/media.h"
#include "libfiles/scan.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static dd_string str(const char* s)
{
	return dd_string_cstr(s);
}

static dd_string text_of(const lf_media_scan_result* s, dd_ref r)
{
	return lft_media_text(s, r);
}

static bool near(double a, double b)
{
	return lft_near(a, b);
}

static dd_view_u8 nothing(void)
{
	return lft_zeros(0);
}

static const lf_media_scan_result* scan_of(dd_test* t, dd_view_u8 file, lf_scan_intent intent)
{
	return lft_media(t, file, intent);
}

static const lf_media_scan_result* scan(dd_test* t, dd_view_u8 file)
{
	return scan_of(t, file, LF_SCAN_INTENT_INDEX);
}

/* A scan's result, and what it cost to read: the reads issued and the bytes the reader returned. */
typedef struct reading
{
	const lf_media_scan_result* result;
	uint64_t reads;
	uint64_t bytes;
} reading;

static const lf_media_scan_result no_result = {0};

static reading read_counted(dd_test* t, dd_view_u8 file)
{
	lft_counting_file source;
	dd_pack pack = lft_pack();
	const lf_media_scan_result* out = NULL;
	reading r;

	lft_counting_file_init(&source, file);
	r.result = DD_EXPECT_OK(t, lf_scan_media(&source.reader, NULL, lft_scratch(), &pack, &out, NULL)) && out != NULL
	               ? out
	               : &no_result;
	r.reads = source.reads;
	r.bytes = source.returned;
	return r;
}

static const lf_media_stream no_stream = {0};

/* The stream at i, or a blank one - failing the test - when there are fewer. */
static const lf_media_stream* stream_at(dd_test* t, const lf_media_scan_result* s, size_t i)
{
	const lf_media_stream_list streams = lf_media_scan_streams(s);
	DD_EXPECT(t, i < streams.len);
	return i < streams.len ? &streams.p[i] : &no_stream;
}

static bool begins_with(dd_string text, const char* prefix)
{
	const size_t n = strlen(prefix);
	return text.len >= n && (n == 0 || memcmp(text.p, prefix, n) == 0);
}

static bool has_row(const lf_media_scan_result* r, const char* key)
{
	const lf_structure_row_list rows = lf_media_scan_structure(r);
	size_t i;
	for (i = 0; i < rows.len; ++i)
	{
		if (begins_with(text_of(r, rows.p[i].key), key))
		{
			return true;
		}
	}
	return false;
}

/* The value of the structure row of the key; empty when there is none. */
static dd_string row_value(const lf_media_scan_result* r, const char* key)
{
	const lf_structure_row_list rows = lf_media_scan_structure(r);
	size_t i;
	for (i = 0; i < rows.len; ++i)
	{
		if (dd_string_eq(text_of(r, rows.p[i].key), str(key)))
		{
			return text_of(r, rows.p[i].value);
		}
	}
	return str("");
}

/* Where needle first lies in haystack; SIZE_MAX when it does not. */
static size_t find_bytes(dd_view_u8 haystack, dd_view_u8 needle)
{
	size_t i;
	for (i = 0; needle.len != 0 && i + needle.len <= haystack.len; ++i)
	{
		if (memcmp(haystack.p + i, needle.p, needle.len) == 0)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

/* ---- Codec headers
   ------------------------------------------------------------------------------------------------- */

/* An H.264 High profile SPS: 4:2:0 at 8 bits, cropped from whole macroblocks, square pixels, BT.709 colour in limited
   range, and a fixed frame rate. */
static dd_view_u8 h264_sps(uint32_t width, uint32_t height, uint32_t fps)
{
	const uint32_t columns = (width + 15) / 16;
	const uint32_t rows = (height + 15) / 16;
	const uint32_t crop_right = (columns * 16 - width) / 2;
	const uint32_t crop_bottom = (rows * 16 - height) / 2;
	lft_msb s = lft_msb_begin();

	lft_msb_put(&s, 0x67, 8);
	lft_msb_put(&s, 100, 8);
	lft_msb_put(&s, 0, 8);
	lft_msb_put(&s, 40, 8);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 1);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 0);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 2);
	lft_msb_ue(&s, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_ue(&s, columns - 1);
	lft_msb_ue(&s, rows - 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, crop_right != 0 || crop_bottom != 0 ? 1 : 0, 1);
	if (crop_right != 0 || crop_bottom != 0)
	{
		lft_msb_ue(&s, 0);
		lft_msb_ue(&s, crop_right);
		lft_msb_ue(&s, 0);
		lft_msb_ue(&s, crop_bottom);
	}

	/* VUI: aspect, video signal type and colour, timing. */
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 1, 8);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 5, 3);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 1, 8);
	lft_msb_put(&s, 1, 8);
	lft_msb_put(&s, 1, 8);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 1, 32);
	lft_msb_put(&s, fps * 2, 32);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_trailing(&s);
	return lft_msb_view(&s);
}

/* An AVCHD camcorder's SEI: user data with the MDPM UUID and the packs given, five bytes each. */
static dd_view_u8 mdpm_sei(dd_view_u8 packs)
{
	static const uint8_t uuid[] = {0x17, 0xEE, 0x8C, 0x60, 0xF8, 0x4D, 0x11, 0xD9,
	                               0x8C, 0xD6, 0x08, 0x00, 0x20, 0x0C, 0x9A, 0x66};
	const dd_view_u8 payload = lft_cat(4, dd_view_u8_make(uuid, sizeof uuid), lft_str("MDPM"),
	                                   lft_u8s(1, (int)(packs.len / 5)), packs);
	return lft_cat(3, lft_u8s(3, 0x06, 5, (int)payload.len), payload, lft_u8s(1, 0x80));
}

/* Packs 0x18 and 0x19, a recording time, and 0xE0, Sony's maker code, with 0xE4 to 0xE6, its model: a copy a test may
   change. */
static dd_slice_u8 sony_packs(uint32_t zone)
{
	// clang-format off
	return lft_dup(lft_cat(9,
	                       lft_u8s(5, 0x18, (int)zone, 0x20, 0x11, 0x07),
	                       lft_u8s(5, 0x19, 0x04, 0x14, 0x37, 0x28),
	                       lft_u8s(5, 0xE0, 0x01, 0x08, 0x30, 0x01),
	                       lft_u8s(1, 0xE4), lft_str("HDR-"),
	                       lft_u8s(1, 0xE5), lft_str("CX55"),
	                       lft_u8s(1, 0xE6), lft_cat(2, lft_str("0V"), lft_zeros(2))));
	// clang-format on
}

/* The first access unit of an H.264 stream: a delimiter, the parameter sets, any SEI and an IDR slice. */
static dd_view_u8 h264_first_unit(dd_view_u8 sps, dd_view_u8 sei)
{
	return lft_cat(5, lft_annexb(lft_u8s(2, 0x09, 0x10)), lft_annexb(sps),
	               lft_annexb(lft_u8s(4, 0x68, 0xCE, 0x38, 0x80)), sei.len != 0 ? lft_annexb(sei) : nothing(),
	               lft_annexb(lft_u8s(8, 0x65, 0x88, 0x84, 0x00, 0x33, 0xFF, 0x10, 0x20)));
}

static dd_view_u8 h264_unit(void)
{
	return lft_cat(2, lft_annexb(lft_u8s(2, 0x09, 0x30)), lft_annexb(lft_u8s(5, 0x41, 0x9A, 0x02, 0x04, 0x08)));
}

/* An HEVC Main profile SPS: 4:2:0 at 8 bits, no VUI. */
static dd_view_u8 hevc_sps(uint32_t width, uint32_t height)
{
	lft_msb s = lft_msb_begin();

	lft_msb_put(&s, 0x4201, 16);
	lft_msb_put(&s, 0, 4);
	lft_msb_put(&s, 0, 3);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 0, 2);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 1, 5);
	lft_msb_put(&s, 0x60000000, 32);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 0, 43);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 93, 8);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 1);
	lft_msb_ue(&s, width);
	lft_msb_ue(&s, height);
	lft_msb_put(&s, 0, 1);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 4);
	lft_msb_put(&s, 1, 1);
	lft_msb_ue(&s, 4);
	lft_msb_ue(&s, 2);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 3);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 3);
	lft_msb_ue(&s, 0);
	lft_msb_ue(&s, 0);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_ue(&s, 0);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_trailing(&s);
	return lft_msb_view(&s);
}

static dd_view_u8 hevc_first_unit(dd_view_u8 sps)
{
	return lft_cat(5, lft_annexb(lft_u8s(3, 0x46, 0x01, 0x10)),
	               lft_annexb(lft_u8s(6, 0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF)), lft_annexb(sps),
	               lft_annexb(lft_u8s(5, 0x44, 0x01, 0xC1, 0x72, 0xB4)),
	               lft_annexb(lft_u8s(5, 0x26, 0x01, 0xAF, 0x13, 0x40)));
}

/* An MPEG-1 or MPEG-2 sequence header for square pixels - MPEG-2 with its sequence extension, Main profile at Main
   level, progressive 4:2:0 - then a GOP, an I picture and a slice. */
static dd_view_u8 mpeg_video_sequence(uint32_t width, uint32_t height, uint32_t rate_code, bool mpeg2)
{
	lft_msb s = lft_msb_begin();

	lft_msb_put(&s, 0x1B3, 32);
	lft_msb_put(&s, width, 12);
	lft_msb_put(&s, height, 12);
	lft_msb_put(&s, 1, 4);
	lft_msb_put(&s, rate_code, 4);
	lft_msb_put(&s, 0x3FFFF, 18);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 112, 10);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	if (mpeg2)
	{
		lft_msb_put(&s, 0x1B5, 32);
		lft_msb_put(&s, 1, 4);
		lft_msb_put(&s, 0x48, 8);
		lft_msb_put(&s, 1, 1);
		lft_msb_put(&s, 1, 2);
		lft_msb_put(&s, 0, 4);
		lft_msb_put(&s, 0, 12);
		lft_msb_put(&s, 1, 1);
		lft_msb_put(&s, 0, 8);
		lft_msb_put(&s, 0, 8);
	}
	lft_msb_put(&s, 0x1B8, 32);
	lft_msb_put(&s, 0, 25);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_align(&s);
	lft_msb_put(&s, 0x100, 32);
	lft_msb_put(&s, 0, 10);
	lft_msb_put(&s, 1, 3);
	lft_msb_put(&s, 0xFFFF, 16);
	lft_msb_put(&s, 0, 1);
	lft_msb_align(&s);
	lft_msb_put(&s, 0x101, 32);
	lft_msb_put(&s, 0x2A, 8);
	lft_msb_put(&s, 0x55, 8);
	return lft_msb_view(&s);
}

/* A picture start and a slice, as every frame after a sequence's first begins. */
static dd_view_u8 mpeg_picture(void)
{
	return lft_u8s(8, 0, 0, 1, 0, 0x00, 0x58, 0xFF, 0xF8);
}

/* A VC-1 Advanced profile sequence header with no display extension, its entry point and a frame start code, as a
   Blu-ray or EVOB stream's first access unit begins. */
static dd_view_u8 vc1_sequence(uint32_t width, uint32_t height, bool interlace)
{
	lft_msb s = lft_msb_begin();

	/* PROFILE, LEVEL, COLORDIFF_FORMAT, FRMRTQ_POSTPROC, BITRTQ_POSTPROC and POSTPROCFLAG; the coded size; PULLDOWN,
	   INTERLACE, TFCNTRFLAG, FINTERPFLAG, a reserved bit, PSF, DISPLAY_EXT and HRD_PARAM_FLAG. */
	lft_msb_put(&s, 0x10F, 32);
	lft_msb_put(&s, 3, 2);
	lft_msb_put(&s, 3, 3);
	lft_msb_put(&s, 1, 2);
	lft_msb_put(&s, 7, 3);
	lft_msb_put(&s, 31, 5);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, width / 2 - 1, 12);
	lft_msb_put(&s, height / 2 - 1, 12);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, interlace ? 1 : 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_trailing(&s);
	/* BROKEN_LINK, CLOSED_ENTRY, PANSCAN_FLAG, REFDIST_FLAG, LOOPFILTER, FASTUVMC, EXTENDED_MV, DQUANT, VSTRANSFORM,
	   OVERLAP and QUANTIZER; CODED_SIZE_FLAG, RANGE_MAPY_FLAG and RANGE_MAPUV_FLAG. */
	lft_msb_put(&s, 0x10E, 32);
	lft_msb_put(&s, 0x2E, 7);
	lft_msb_put(&s, 0, 2);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 2);
	lft_msb_put(&s, 0, 3);
	lft_msb_trailing(&s);
	lft_msb_put(&s, 0x10D, 32);
	lft_msb_put(&s, 0x40, 8);
	return lft_msb_view(&s);
}

/* A VC-1 frame start code, as each frame after the first begins. */
static dd_view_u8 vc1_frame(void)
{
	return lft_u8s(5, 0, 0, 1, 0x0D, 0x40);
}

/* An ADTS frame of AAC LC with a payload of zeros. */
static dd_view_u8 adts_frame_of(uint32_t rate_index, uint32_t channels, size_t payload)
{
	lft_msb s = lft_msb_begin();

	lft_msb_put(&s, 0xFFF, 12);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 2);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 1, 2);
	lft_msb_put(&s, rate_index, 4);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, channels, 3);
	lft_msb_put(&s, 0, 4);
	lft_msb_put(&s, 7 + payload, 13);
	lft_msb_put(&s, 0x7FF, 11);
	lft_msb_put(&s, 0, 2);
	return lft_cat(2, lft_msb_view(&s), lft_zeros(payload));
}

static dd_view_u8 adts_frame(uint32_t rate_index, uint32_t channels)
{
	return adts_frame_of(rate_index, channels, 32);
}

/* An AC-3 frame: 48 kHz, 192 kb/s, 2/0. */
static dd_view_u8 ac3_frame(void)
{
	lft_msb s = lft_msb_begin();
	uint32_t i;

	lft_msb_put(&s, 0x0B77, 16);
	lft_msb_put(&s, 0, 16);
	lft_msb_put(&s, 0, 2);
	lft_msb_put(&s, 20, 6);
	lft_msb_put(&s, 8, 5);
	lft_msb_put(&s, 0, 3);
	lft_msb_put(&s, 2, 3);
	lft_msb_put(&s, 0, 2);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 27, 5);
	for (i = 0; i < 8; ++i)
	{
		lft_msb_put(&s, 0, 1);
	}
	return lft_cat(2, lft_msb_view(&s), lft_zeros(768 - s.b.len));
}

/* An MPEG-1 Layer II frame: 48 kHz, 192 kb/s, stereo; or Layer III at 128 kb/s. */
static dd_view_u8 mpeg_audio_frame_of(bool layer3)
{
	return lft_cat(2, lft_u8s(3, 0xFF, layer3 ? 0xFB : 0xFD, layer3 ? 0x94 : 0xA4), lft_zeros(layer3 ? 381 : 573));
}

static dd_view_u8 mpeg_audio_frame(void)
{
	return mpeg_audio_frame_of(false);
}

/* A LOAS frame: its AudioMuxElement holds a StreamMuxConfig for AAC LC unless config is false. */
static dd_view_u8 latm_frame(uint32_t rate_index, uint32_t channels, bool config)
{
	lft_msb e = lft_msb_begin();
	lft_msb frame = lft_msb_begin();

	lft_msb_put(&e, config ? 0 : 1, 1);
	if (config)
	{
		lft_msb_put(&e, 0, 1);
		lft_msb_put(&e, 1, 1);
		lft_msb_put(&e, 0, 6);
		lft_msb_put(&e, 0, 4);
		lft_msb_put(&e, 0, 3);
		lft_msb_put(&e, 2, 5);
		lft_msb_put(&e, rate_index, 4);
		lft_msb_put(&e, channels, 4);
		lft_msb_put(&e, 0, 3);
		lft_msb_put(&e, 0, 3);
		lft_msb_put(&e, 0xFF, 8);
		lft_msb_put(&e, 0, 1);
		lft_msb_put(&e, 0, 1);
	}
	lft_msb_put(&e, 4, 8);
	lft_msb_put(&e, 0, 32);
	lft_msb_align(&e);

	lft_msb_put(&frame, 0x2B7, 11);
	lft_msb_put(&frame, e.b.len, 13);
	return lft_cat(2, lft_msb_view(&frame), lft_msb_view(&e));
}

/* ---- PES packets
   --------------------------------------------------------------------------------------------------- */

static dd_view_u8 timestamp(uint64_t t, uint32_t prefix)
{
	return lft_u8s(5, (int)(prefix << 4 | (uint32_t)(t >> 29 & 0x0E) | 1), (int)(t >> 22 & 0xFF),
	               (int)((t >> 14 & 0xFE) | 1), (int)(t >> 7 & 0xFF), (int)((t << 1 & 0xFE) | 1));
}

typedef struct pes_options
{
	bool has_pts;
	uint64_t pts;
	bool has_dts;
	uint64_t dts;
	/* A video packet's length left open, as a transport stream may. */
	bool open;
	bool has_extended_id;
	uint32_t extended_id;
} pes_options;

static pes_options no_timestamps(void)
{
	pes_options o;
	memset(&o, 0, sizeof o);
	return o;
}

/* A PES packet's options with its PTS. */
static pes_options at(uint64_t pts)
{
	pes_options o = no_timestamps();
	o.has_pts = true;
	o.pts = pts;
	return o;
}

static pes_options with_dts(pes_options o, uint64_t dts)
{
	o.has_dts = true;
	o.dts = dts;
	return o;
}

static pes_options open_length(pes_options o)
{
	o.open = true;
	return o;
}

static pes_options extended(pes_options o, uint32_t id)
{
	o.has_extended_id = true;
	o.extended_id = id;
	return o;
}

/* A PES packet in MPEG-2's form. */
static dd_view_u8 pes(uint32_t stream_id, dd_view_u8 payload, pes_options o)
{
	const dd_view_u8 optional = lft_cat(3, o.has_pts ? timestamp(o.pts, o.has_dts ? 3 : 2) : nothing(),
	                                    o.has_dts ? timestamp(o.dts, 1) : nothing(),
	                                    o.has_extended_id ? lft_u8s(3, 0x0F, 0x81, (int)o.extended_id) : nothing());
	const uint32_t flags = (o.has_pts ? (o.has_dts ? 0xC0u : 0x80u) : 0) | (o.has_extended_id ? 0x01u : 0);
	const size_t length = 3 + optional.len + payload.len;
	return lft_cat(4, lft_be32(0x100u | stream_id), lft_be16(o.open ? 0 : (uint32_t)length),
	               lft_u8s(3, 0x80, (int)flags, (int)optional.len), lft_cat(2, optional, payload));
}

/* A PES packet in MPEG-1's form: stuffing, the STD buffer's size, then the timestamp. */
static dd_view_u8 pes_mpeg1(uint32_t stream_id, dd_view_u8 payload, uint64_t pts)
{
	const dd_view_u8 header = lft_cat(2, lft_u8s(4, 0xFF, 0xFF, 0x60, 0x2E), timestamp(pts, 2));
	return lft_cat(4, lft_be32(0x100u | stream_id), lft_be16((uint32_t)(header.len + payload.len)), header, payload);
}

/* ---- Transport streams
   --------------------------------------------------------------------------------------------- */

/* CRC-32/MPEG-2, written here rather than taken from the scanner it checks. */
static uint32_t crc_mpeg2(dd_view_u8 data)
{
	uint32_t crc = 0xFFFFFFFFu;
	size_t i;
	int bit;

	for (i = 0; i < data.len; ++i)
	{
		for (bit = 7; bit >= 0; --bit)
		{
			const uint32_t top = ((crc >> 31) ^ (uint32_t)(data.p[i] >> bit)) & 1;
			crc <<= 1;
			if (top != 0)
			{
				crc ^= 0x04C11DB7u;
			}
		}
	}
	return crc;
}

static dd_view_u8 psi_section(uint32_t table, uint32_t id, dd_view_u8 body, bool damage)
{
	const dd_view_u8 section = lft_cat(5, lft_u8s(1, (int)table), lft_be16(0xB000u | (uint32_t)(5 + body.len + 4)),
	                                   lft_be16(id), lft_u8s(3, 0xC1, 0, 0), body);
	return lft_cat(2, section, lft_be32(crc_mpeg2(section) ^ (damage ? 1u : 0u)));
}

typedef struct pat_entry
{
	uint32_t program;
	uint32_t pid;
} pat_entry;

static dd_view_u8 pat_of(const pat_entry* programs, size_t count, bool damage)
{
	lft_buf body = lft_builder();
	size_t i;
	for (i = 0; i < count; ++i)
	{
		lft_put_be16(&body, programs[i].program);
		lft_put_be16(&body, 0xE000u | programs[i].pid);
	}
	return psi_section(0x00, 1, lft_buf_view(&body), damage);
}

/* The table of one program. */
static dd_view_u8 pat(uint32_t program, uint32_t pid)
{
	pat_entry e;
	e.program = program;
	e.pid = pid;
	return pat_of(&e, 1, false);
}

typedef struct es_entry
{
	uint32_t type;
	uint32_t pid;
	dd_view_u8 descriptors;
} es_entry;

static es_entry es(uint32_t type, uint32_t pid, dd_view_u8 descriptors)
{
	es_entry e;
	e.type = type;
	e.pid = pid;
	e.descriptors = descriptors;
	return e;
}

static dd_view_u8 pmt_of(uint32_t program, uint32_t pcr_pid, dd_view_u8 descriptors, const es_entry* streams,
                         size_t count, bool damage)
{
	lft_buf body = lft_builder();
	size_t i;

	lft_put_be16(&body, 0xE000u | pcr_pid);
	lft_put_be16(&body, 0xF000u | (uint32_t)descriptors.len);
	lft_put(&body, descriptors);
	for (i = 0; i < count; ++i)
	{
		lft_put_u8(&body, streams[i].type);
		lft_put_be16(&body, 0xE000u | streams[i].pid);
		lft_put_be16(&body, 0xF000u | (uint32_t)streams[i].descriptors.len);
		lft_put(&body, streams[i].descriptors);
	}
	return psi_section(0x02, program, lft_buf_view(&body), damage);
}

static dd_view_u8 pmt(uint32_t program, uint32_t pcr_pid, dd_view_u8 descriptors, const es_entry* streams, size_t count)
{
	return pmt_of(program, pcr_pid, descriptors, streams, count, false);
}

static dd_view_u8 descriptor(uint32_t tag, dd_view_u8 body)
{
	return lft_cat(2, lft_u8s(2, (int)tag, (int)body.len), body);
}

static dd_view_u8 registration(const char* fourcc)
{
	return descriptor(0x05, lft_lit(fourcc, 4));
}

static dd_view_u8 language_of(const char* code, uint32_t audio_type)
{
	return descriptor(0x0A, lft_cat(2, lft_lit(code, 3), lft_u8s(1, (int)audio_type)));
}

static dd_view_u8 language(const char* code)
{
	return language_of(code, 0);
}

/* No PCR in a packet's adaptation field. */
static const uint64_t no_pcr = UINT64_MAX;

enum
{
	TS_PIDS = 8192
};

/* A transport stream being written, with each PID's continuity counter. */
typedef struct ts_writer
{
	lft_buf out;
	bool m2ts;
	uint8_t* counters;
	uint32_t arrival;
} ts_writer;

static ts_writer ts_begin(bool m2ts)
{
	ts_writer w;
	w.out = lft_builder();
	w.m2ts = m2ts;
	w.counters = (uint8_t*)dd_arena_alloc(lft_arena(), TS_PIDS, 1);
	w.arrival = 0;
	return w;
}

/* One packet with as much of the payload as fits after an adaptation field holding the PCR and any stuffing; returns
   how much fitted. */
static size_t ts_packet(ts_writer* w, uint32_t pid, bool start, dd_view_u8 payload, uint64_t pcr, uint32_t scrambling)
{
	const bool has_pcr = pcr != no_pcr;
	const size_t room = has_pcr ? 176 : 184;
	const size_t take = payload.len < room ? payload.len : room;
	const size_t adaptation = 184 - take;
	uint8_t spare = 0;
	uint8_t* counter = w->counters != NULL ? &w->counters[pid % TS_PIDS] : &spare;

	if (w->m2ts)
	{
		w->arrival += 1000;
		lft_put_be32(&w->out, w->arrival & 0x3FFFFFFFu);
	}
	lft_put_u8(&w->out, 0x47);
	lft_put_u8(&w->out, (start ? 0x40u : 0) | pid >> 8);
	lft_put_u8(&w->out, pid & 0xFFu);
	lft_put_u8(&w->out, scrambling << 6 | (adaptation != 0 ? 0x20u : 0) | (take != 0 ? 0x10u : 0) | (uint32_t)*counter);
	if (take != 0)
	{
		*counter = (uint8_t)((*counter + 1) & 0x0F);
	}
	if (adaptation != 0)
	{
		const size_t end = w->out.len + adaptation;
		lft_put_u8(&w->out, (uint32_t)(adaptation - 1));
		if (adaptation > 1)
		{
			lft_put_u8(&w->out, has_pcr ? 0x10 : 0x00);
			if (has_pcr)
			{
				const uint64_t base = pcr / 300;
				const uint64_t extension = pcr % 300;
				lft_put_be32(&w->out, (uint32_t)(base >> 1));
				lft_put_u8(&w->out, (uint32_t)((base & 1) << 7 | 0x7E | extension >> 8));
				lft_put_u8(&w->out, (uint32_t)(extension & 0xFF));
			}
			if (w->out.len < end)
			{
				lft_put(&w->out, lft_fill(end - w->out.len, 0xFF));
			}
		}
	}
	lft_put(&w->out, lft_cut(payload, take));
	return take;
}

/* The data in packets of the PID, the PCR in the first only. */
static void ts_split(ts_writer* w, uint32_t pid, dd_view_u8 data, uint64_t pcr, uint32_t scrambling)
{
	dd_view_u8 rest = data;
	bool first = true;

	while (first || rest.len != 0)
	{
		rest = lft_from(rest, ts_packet(w, pid, first, rest, first ? pcr : no_pcr, scrambling));
		first = false;
	}
}

static void ts_section(ts_writer* w, uint32_t pid, dd_view_u8 section)
{
	ts_split(w, pid, lft_cat(2, lft_zeros(1), section), no_pcr, 0);
}

static void ts_pes(ts_writer* w, uint32_t pid, dd_view_u8 packet, uint64_t pcr)
{
	ts_split(w, pid, packet, pcr, 0);
}

static void ts_filler(ts_writer* w, size_t count)
{
	const dd_view_u8 stuffing = lft_fill(184, 0xFF);
	size_t i;
	for (i = 0; i < count; ++i)
	{
		(void)ts_packet(w, 0x1FFF, false, stuffing, no_pcr, 0);
	}
}

/* A stream of H.264 at 25 frames a second and AAC at 48 kHz, a second long from 10 s. */
static const uint64_t ts_start = 900000;

static dd_view_u8 h264_aac_stream(bool m2ts)
{
	ts_writer ts = ts_begin(m2ts);
	es_entry streams[2];
	uint64_t audio = 0;
	uint64_t frame;

	streams[0] = es(0x1B, 0x100, nothing());
	streams[1] = es(0x0F, 0x101, language("eng"));
	ts_section(&ts, 0, pat(1, 0x1000));
	ts_section(&ts, 0x1000, pmt(1, 0x100, nothing(), streams, 2));

	for (frame = 0; frame < 25; ++frame)
	{
		const uint64_t pts = ts_start + frame * 3600;
		const dd_view_u8 unit = frame == 0 ? h264_first_unit(h264_sps(1920, 1080, 25), nothing()) : h264_unit();
		ts_pes(&ts, 0x100, pes(0xE0, unit, open_length(with_dts(at(pts), pts))), (pts - 9000) * 300);
		for (; audio < 47 && ts_start + audio * 1920 < pts + 3600; ++audio)
		{
			ts_pes(&ts, 0x101, pes(0xC0, adts_frame(3, 2), at(ts_start + audio * 1920)), no_pcr);
		}
	}
	return lft_buf_view(&ts.out);
}

/* The checks that hold for any cut or damaged copy of a stream: an error, or a result whose streams are the whole
   stream's, timed no longer than it. */
static void check_consistent(dd_test* t, dd_view_u8 file, const lf_media_scan_result* whole, size_t at)
{
	const dd_arena_mark mark = dd_arena_save(lft_arena());
	const lf_media_scan_result* r = scan(t, file);
	char what[96];

	if (r->success == 0)
	{
		if (text_of(r, r->error.text).len == 0)
		{
			(void)snprintf(what, sizeof what, "a failed scan says why: %" PRIu64, (uint64_t)at);
			(void)dd_test_failed_at(t, __FILE__, __LINE__, what);
		}
	}
	else
	{
		const lf_media_stream_list streams = lf_media_scan_streams(r);
		const lf_media_stream_list whole_streams = lf_media_scan_streams(whole);
		bool ok = isfinite(r->duration) && r->duration >= 0 && r->duration <= whole->duration + 1.0 &&
		          streams.len <= whole_streams.len;
		size_t i;
		size_t j;

		for (i = 0; i < streams.len; ++i)
		{
			bool same = false;
			for (j = 0; j < whole_streams.len; ++j)
			{
				same = same ||
				       (whole_streams.p[j].id == streams.p[i].id && whole_streams.p[j].kind == streams.p[i].kind);
			}
			ok = ok && same && isfinite(streams.p[i].duration) && streams.p[i].duration >= 0;
		}
		if (!ok)
		{
			(void)snprintf(what, sizeof what, "an inconsistent scan of a stream cut or damaged at %" PRIu64,
			               (uint64_t)at);
			(void)dd_test_failed_at(t, __FILE__, __LINE__, what);
		}
	}
	dd_arena_restore(lft_arena(), mark);
}

/* Damage that leaves the result anyone's guess: only that it is an error or well formed. */
static void check_sane(dd_test* t, dd_view_u8 file, size_t at)
{
	const dd_arena_mark mark = dd_arena_save(lft_arena());
	const lf_media_scan_result* r = scan(t, file);
	const lf_media_stream_list streams = lf_media_scan_streams(r);
	bool ok = r->success != 0 ? isfinite(r->duration) && r->duration >= 0 && streams.len <= 256
	                          : text_of(r, r->error.text).len != 0;
	size_t i;

	for (i = 0; i < streams.len; ++i)
	{
		ok = ok && isfinite(streams.p[i].duration) && streams.p[i].duration >= 0;
	}
	if (!ok)
	{
		char what[96];
		(void)snprintf(what, sizeof what, "a damaged stream scanned badly at %" PRIu64, (uint64_t)at);
		(void)dd_test_failed_at(t, __FILE__, __LINE__, what);
	}
	dd_arena_restore(lft_arena(), mark);
}

/* The byte at at flipped, then set to value, each copy checked as sane. */
static void damage_at(dd_test* t, dd_view_u8 file, size_t at, uint32_t value)
{
	const dd_arena_mark mark = dd_arena_save(lft_arena());
	const dd_slice_u8 damaged = lft_dup(file);

	if (damaged.p != NULL)
	{
		damaged.p[at] = (uint8_t)(damaged.p[at] ^ 0xFFu);
		check_sane(t, lft_view(damaged), at);
		damaged.p[at] = (uint8_t)value;
		check_sane(t, lft_view(damaged), at);
	}
	dd_arena_restore(lft_arena(), mark);
}

static void cut_and_damage(dd_test* t, dd_view_u8 file, size_t unit, size_t prefix)
{
	const lf_media_scan_result* whole = scan(t, file);
	size_t n;
	size_t at;

	DD_EXPECT(t, whole->success != 0);

	/* Every length near both ends, and near every packet boundary. */
	for (n = 16; n < file.len; ++n)
	{
		const size_t boundary = (n - prefix) % unit;
		if (!(n > 3 * unit && n + 3 * unit < file.len && boundary > 3 && boundary < unit - 3))
		{
			check_consistent(t, lft_cut(file, n), whole, n);
		}
	}

	/* Every byte of the tables and the first packets, and a sample beyond, flipped and zeroed. */
	for (at = 0; at < file.len; at += at < 8 * unit ? 1 : 97)
	{
		damage_at(t, file, at, 0);
	}
}

/* ---- Program streams
   ----------------------------------------------------------------------------------------------- */

static dd_view_u8 pack_header_of(uint64_t scr, uint32_t mux_rate, bool mpeg1)
{
	const uint64_t base = scr / 300;
	lft_msb s = lft_msb_begin();

	lft_msb_put(&s, 0x1BA, 32);
	lft_msb_put(&s, mpeg1 ? 2 : 1, mpeg1 ? 4 : 2);
	lft_msb_put(&s, base >> 30, 3);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, base >> 15 & 0x7FFF, 15);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, base & 0x7FFF, 15);
	lft_msb_put(&s, 1, 1);
	if (mpeg1)
	{
		lft_msb_put(&s, 1, 1);
		lft_msb_put(&s, mux_rate, 22);
		lft_msb_put(&s, 1, 1);
		return lft_msb_view(&s);
	}
	lft_msb_put(&s, scr % 300, 9);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, mux_rate, 22);
	lft_msb_put(&s, 3, 2);
	lft_msb_put(&s, 0x1F, 5);
	lft_msb_put(&s, 2, 3);
	return lft_cat(2, lft_msb_view(&s), lft_u8s(2, 0xFF, 0xFF));
}

static dd_view_u8 pack_header(uint64_t scr)
{
	return pack_header_of(scr, 25200, false);
}

/* An MPEG-1 pack header, at a VCD's rate. */
static dd_view_u8 mpeg1_pack(uint64_t scr)
{
	return pack_header_of(scr, 3000, true);
}

typedef struct buffer_bound
{
	uint32_t id;
	uint32_t size;
} buffer_bound;

static dd_view_u8 system_header(const buffer_bound* streams, size_t count, uint32_t audio, uint32_t video)
{
	lft_msb s = lft_msb_begin();
	size_t i;

	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 25200, 22);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, audio, 6);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, 1, 1);
	lft_msb_put(&s, video, 5);
	lft_msb_put(&s, 0, 1);
	lft_msb_put(&s, 0x7F, 7);
	for (i = 0; i < count; ++i)
	{
		lft_msb_put(&s, streams[i].id, 8);
		lft_msb_put(&s, 3, 2);
		lft_msb_put(&s, 1, 1);
		lft_msb_put(&s, streams[i].size, 13);
	}
	return lft_cat(3, lft_be32(0x1BB), lft_be16((uint32_t)s.b.len), lft_msb_view(&s));
}

typedef struct map_line
{
	uint32_t type;
	uint32_t id;
	dd_view_u8 descriptors;
} map_line;

static map_line mapped(uint32_t type, uint32_t id, dd_view_u8 descriptors)
{
	map_line m;
	m.type = type;
	m.id = id;
	m.descriptors = descriptors;
	return m;
}

static dd_view_u8 stream_map(const map_line* entries, size_t count)
{
	lft_buf map = lft_builder();
	dd_view_u8 body;
	dd_view_u8 packet;
	size_t i;

	for (i = 0; i < count; ++i)
	{
		lft_put_u8(&map, entries[i].type);
		lft_put_u8(&map, entries[i].id);
		lft_put_be16(&map, (uint32_t)entries[i].descriptors.len);
		lft_put(&map, entries[i].descriptors);
	}
	body = lft_cat(3, lft_u8s(2, 0x80, 0xFF), lft_cat(2, lft_be16(0), lft_be16((uint32_t)map.len)), lft_buf_view(&map));
	packet = lft_cat(3, lft_be32(0x1BC), lft_be16((uint32_t)body.len + 4), body);
	return lft_cat(2, packet, lft_be32(crc_mpeg2(packet)));
}

static dd_view_u8 padding(size_t size)
{
	return lft_cat(3, lft_be32(0x1BE), lft_be16((uint32_t)size), lft_fill(size, 0xFF));
}

/* Private stream 1's substream headers: AC-3's frame count and pointer, and DVD LPCM's own after them. */
static dd_view_u8 ac3_substream(uint32_t id, dd_view_u8 frames)
{
	return lft_cat(2, lft_u8s(4, (int)id, 0x01, 0x00, 0x01), frames);
}

static dd_view_u8 lpcm_substream_of(uint32_t id, size_t samples, uint32_t format)
{
	return lft_cat(2, lft_u8s(7, (int)id, 0x01, 0x00, 0x04, 0x00, (int)format, 0x80), lft_zeros(samples * 4));
}

static dd_view_u8 lpcm_substream(uint32_t id, size_t samples)
{
	return lpcm_substream_of(id, samples, 0x01);
}

/* A DVD-like program stream: MPEG-2 video at 25 frames a second, AC-3 and LPCM in private stream 1, a subpicture
   stream, padding and navigation packets, a second long from 1 s. */
static const uint64_t ps_start = 90000;

static dd_view_u8 dvd_stream(void)
{
	static const buffer_bound bounds[] = {{0xE0, 232}, {0xBD, 58}, {0xBF, 2}};
	lft_buf ps = lft_builder();
	uint64_t ac3 = 0;
	uint64_t lpcm = 0;
	uint64_t frame;

	for (frame = 0; frame < 25; ++frame)
	{
		const uint64_t pts = ps_start + frame * 3600;
		lft_put(&ps, pack_header((pts - 18000) * 300));
		if (frame == 0)
		{
			lft_put(&ps, system_header(bounds, 3, 1, 1));
			lft_put(&ps, lft_cat(3, lft_be32(0x1BF), lft_be16(4), lft_be32(0)));
		}
		lft_put(&ps, pes(0xE0,
		                 frame == 0 ? mpeg_video_sequence(720, 576, 3, true)
		                            : lft_u8s(13, 0, 0, 1, 0, 0x00, 0x58, 0xFF, 0xF8, 0, 0, 1, 1, 0x2A),
		                 with_dts(at(pts + 3600), pts)));
		for (; ac3 < 32 && ps_start + ac3 * 2880 < pts + 3600; ++ac3)
		{
			lft_put(&ps, pes(0xBD, ac3_substream(0x80, ac3_frame()), at(ps_start + ac3 * 2880)));
		}
		for (; lpcm < 50 && ps_start + lpcm * 1800 < pts + 3600; ++lpcm)
		{
			lft_put(&ps, pes(0xBD, lpcm_substream(0xA0, 960), at(ps_start + lpcm * 1800)));
		}
		if (frame == 5)
		{
			lft_put(&ps, pes(0xBD, lft_u8s(8, 0x20, 0x00, 0x08, 0x00, 0x04, 0xFF, 0xFF, 0xFF), at(pts)));
		}
		lft_put(&ps, padding(30));
	}
	lft_put(&ps, lft_u8s(4, 0, 0, 1, 0xB9));
	return lft_buf_view(&ps);
}

/* ---- Transport stream tests
   ------------------------------------------------------------------------------------------- */

static void media_ts_reads_h_264_and_aac_in_188_byte_packets(dd_test* t)
{
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	r = scan(t, h264_aac_stream(false));
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_TS, r->format);
	DD_EXPECT_STR(t, "MPEG-TS", text_of(r, r->brand));
	streams = lf_media_scan_streams(r);
	DD_EXPECT_EQ_U64(t, 2, streams.len);
	if (streams.len == 2)
	{
		const lf_media_stream* v = &streams.p[0];
		const lf_media_stream* a = &streams.p[1];

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_VIDEO, v->kind);
		DD_EXPECT_EQ_U64(t, 0x100, v->id);
		DD_EXPECT_STR(t, "h264", text_of(r, v->codec));
		DD_EXPECT_STR(t, "0x1B", text_of(r, v->codec_tag));
		DD_EXPECT_EQ_U64(t, 1920, v->video.width);
		DD_EXPECT_EQ_U64(t, 1080, v->video.height);
		DD_EXPECT(t, near(v->video.frame_rate, 25.0));
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, v->video.chroma);
		DD_EXPECT_EQ_U64(t, 8, v->video.bit_depth);
		DD_EXPECT_STR(t, "High", text_of(r, v->video.profile));
		DD_EXPECT_EQ_U64(t, 1, v->video.color_primaries);
		DD_EXPECT_EQ_U64(t, 1, v->video.transfer);
		DD_EXPECT_EQ_U64(t, 1, v->video.matrix);
		DD_EXPECT(t, v->video.full_range == 0);

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, a->kind);
		DD_EXPECT_EQ_U64(t, 0x101, a->id);
		DD_EXPECT_STR(t, "aac", text_of(r, a->codec));
		DD_EXPECT_STR(t, "0x0F", text_of(r, a->codec_tag));
		DD_EXPECT_STR(t, "eng", text_of(r, a->language));
		DD_EXPECT_EQ_U64(t, 48000, a->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, a->audio.channels);
		DD_EXPECT_STR(t, "LC", text_of(r, a->audio.profile));
		DD_EXPECT_EQ_U64(t, 0, a->audio.bits_per_sample);

		/* An ADTS frame's length gives its own rate, not the stream's, which nothing states. */
		DD_EXPECT_EQ_U64(t, 0, a->bit_rate);

		/* Each stream from its first timestamp to its last plus a frame: 25 frames of 1/25 s, and 47 of 1024 samples;
		   the file from the earliest start to the latest end. */
		DD_EXPECT(t, near(v->duration, 1.0));
		DD_EXPECT(t, near(a->duration, 47 * 1024 / 48000.0));
		DD_EXPECT(t, near(r->duration, 47 * 1024 / 48000.0));
		DD_EXPECT(t, r->complete != 0);
		DD_EXPECT_EQ_U64(t, 0, text_of(r, r->properties.camera_make).len);
		DD_EXPECT(t, !lf_date_valid(&r->properties.created));
	}
	lft_end(t);
}

static void media_ts_reads_192_byte_m2ts_packets_with_blu_ray_s_stream_types_and_the_avchd_camera_metadata(dd_test* t)
{
	const uint64_t start = 900000;
	ts_writer ts;
	pat_entry programs[2];
	es_entry types[4];
	uint64_t frame;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	ts = ts_begin(true);
	programs[0].program = 0;
	programs[0].pid = 0x1F;
	programs[1].program = 1;
	programs[1].pid = 0x100;
	ts_section(&ts, 0, pat_of(programs, 2, false));

	types[0] = es(0x1B, 0x1011, lft_cat(2, registration("HDMV"), lft_u8s(4, 0xFF, 0x1B, 0x43, 0x3F)));
	types[1] = es(0x80, 0x1100, nothing());
	types[2] = es(0x81, 0x1101, registration("AC-3"));
	types[3] = es(0x90, 0x1200, nothing());
	ts_section(&ts, 0x100,
	           pmt(1, 0x1001, lft_cat(2, registration("HDMV"), descriptor(0x88, lft_u8s(4, 0x0F, 0xFF, 0xFC, 0xFC))),
	               types, 4));

	for (frame = 0; frame < 25; ++frame)
	{
		const uint64_t pts = start + frame * 3600;
		const dd_view_u8 unit = frame == 0
		                            ? h264_first_unit(h264_sps(1440, 1080, 25), mdpm_sei(lft_view(sony_packs(0x42))))
		                            : h264_unit();
		ts_pes(&ts, 0x1011, pes(0xE0, unit, open_length(with_dts(at(pts), pts))), no_pcr);
		ts_pes(&ts, 0x1001, nothing(), (pts - 9000) * 300);

		/* Blu-ray LPCM: 48 kHz stereo at 16 bits, 1/25 s a packet. */
		ts_pes(&ts, 0x1100, pes(0xBD, lft_cat(2, lft_u8s(4, 0x0F, 0x00, 0x31, 0x40), lft_zeros(1920 * 4)), at(pts)),
		       no_pcr);
	}
	for (frame = 0; frame < 32; ++frame)
	{
		ts_pes(&ts, 0x1101, pes(0xBD, ac3_frame(), at(start + frame * 2880)), no_pcr);
	}

	r = scan(t, lft_buf_view(&ts.out));
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT_STR(t, "M2TS", text_of(r, r->brand));
	streams = lf_media_scan_streams(r);
	DD_EXPECT_EQ_U64(t, 4, streams.len);
	if (streams.len == 4)
	{
		const lf_media_stream* lpcm = &streams.p[1];
		const lf_media_stream* ac3 = &streams.p[2];
		const lf_media_stream* pgs = &streams.p[3];
		const lf_date* created = &r->properties.created;

		DD_EXPECT_STR(t, "h264", text_of(r, streams.p[0].codec));
		DD_EXPECT_STR(t, "HDMV", text_of(r, streams.p[0].codec_tag));
		DD_EXPECT_EQ_U64(t, 0x1011, streams.p[0].id);
		DD_EXPECT_EQ_U64(t, 1440, streams.p[0].video.width);

		DD_EXPECT_STR(t, "pcm", text_of(r, lpcm->codec));
		DD_EXPECT_STR(t, "0x80", text_of(r, lpcm->codec_tag));
		DD_EXPECT_EQ_U64(t, 48000, lpcm->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, lpcm->audio.channels);
		DD_EXPECT_EQ_U64(t, 16, lpcm->audio.bits_per_sample);
		DD_EXPECT(t, lpcm->audio.float_samples == 0);

		/* FFmpeg counts the last LPCM packet's samples from its size: 1920 frames of two 16-bit channels. */
		DD_EXPECT(t, near(lpcm->duration, 1.0));

		DD_EXPECT_STR(t, "ac3", text_of(r, ac3->codec));
		DD_EXPECT_STR(t, "AC-3", text_of(r, ac3->codec_tag));
		DD_EXPECT_EQ_U64(t, 48000, ac3->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, ac3->audio.channels);
		DD_EXPECT_EQ_U64(t, 192000, ac3->bit_rate);
		DD_EXPECT(t, near(ac3->duration, 32 * 1536 / 48000.0));

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_SUBTITLE, pgs->kind);
		DD_EXPECT_STR(t, "hdmv_pgs_subtitle", text_of(r, pgs->codec));
		DD_EXPECT_EQ_U64(t, 0x1200, pgs->id);

		/* Recorded 2011-07-04 14:37:28 at UTC+1 with daylight saving in effect. */
		DD_EXPECT_EQ_I64(t, 2011, created->year);
		DD_EXPECT_EQ_I64(t, 7, created->month);
		DD_EXPECT_EQ_I64(t, 4, created->day);
		DD_EXPECT_EQ_I64(t, 14, created->hour);
		DD_EXPECT_EQ_I64(t, 37, created->minute);
		DD_EXPECT_EQ_I64(t, 28, created->second);
		DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_OFFSET, created->zone);
		DD_EXPECT_EQ_I64(t, 120, created->offset_minutes);
		DD_EXPECT_STR(t, "Sony", text_of(r, r->properties.camera_make));
		DD_EXPECT_STR(t, "HDR-CX550V", text_of(r, r->properties.camera_model));
		DD_EXPECT(t, near(r->duration, 32 * 1536 / 48000.0));
	}
	lft_end(t);
}

static void media_ts_reads_dvb_s_204_byte_packets_and_a_capture_begun_partway_through_a_packet(dd_test* t)
{
	dd_view_u8 plain;
	const lf_media_scan_result* whole;
	lft_buf parity;
	ts_writer stamped;
	dd_view_u8 m2ts;
	dd_view_u8 partial;
	dd_view_u8 files[5];
	const lf_media_scan_result* r;
	size_t p;
	size_t i;

	lft_begin(t);
	plain = h264_aac_stream(false);
	whole = scan(t, plain);

	parity = lft_builder();
	for (p = 0; p + 188 <= plain.len; p += 188)
	{
		lft_put(&parity, dd_view_u8_make(plain.p + p, 188));
		lft_put_zeros(&parity, 16);
	}

	/* An M2TS capture begun within an arrival time reads from the packet after. */
	stamped = ts_begin(true);
	ts_filler(&stamped, 1);
	m2ts = lft_cat(2, lft_buf_view(&stamped.out), h264_aac_stream(true));

	partial = lft_fill(100, 0xFF);
	files[0] = lft_buf_view(&parity);
	files[1] = lft_cat(2, partial, plain);
	files[2] = lft_cat(2, partial, h264_aac_stream(true));
	files[3] = lft_cat(2, partial, lft_buf_view(&parity));
	files[4] = lft_from(m2ts, 2);

	for (i = 0; i < sizeof files / sizeof files[0]; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const lf_media_scan_result* s = scan(t, files[i]);
		DD_EXPECT(t, s->success != 0);
		DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_TS, s->format);
		DD_EXPECT_EQ_U64(t, lf_media_scan_streams(whole).len, lf_media_scan_streams(s).len);
		DD_EXPECT(t, near(s->duration, whole->duration));
		dd_arena_restore(lft_arena(), mark);
	}

	r = scan_of(t, files[3], LF_SCAN_INTENT_INSPECT);
	DD_EXPECT_STR(t, "204 bytes: a 188-byte packet, then 16 bytes of parity", row_value(r, "Packets"));
	DD_EXPECT_STR(t, "offset 100", row_value(r, "First packet"));
	lft_end(t);
}

static bool read_camera(dd_view_u8 sei, lf_properties_draft* out)
{
	memset(out, 0, sizeof *out);
	return lf_read_avchd_camera(sei, lft_arena(), out);
}

/* A camera's SEI: the Sony packs with the zone and maker code given, read into out; the read is checked as it is
   made. */
static void read_maker(dd_test* t, lf_properties_draft* out, uint32_t zone, uint32_t maker)
{
	const dd_slice_u8 packs = sony_packs(zone);
	if (packs.p != NULL)
	{
		packs.p[11] = (uint8_t)(maker >> 8 & 0xFF);
		packs.p[12] = (uint8_t)(maker & 0xFF);
	}
	DD_EXPECT(t, read_camera(mdpm_sei(lft_view(packs)), out));
}

static void media_ts_reads_the_avchd_date_s_zone_only_when_the_camera_states_one(dd_test* t)
{
	lf_properties_draft p;
	dd_slice_u8 packs;
	dd_slice_u8 other;

	lft_begin(t);
	/* West of UTC by 5 hours and 30 minutes. */
	read_maker(t, &p, 0x2B, 0x0108);
	DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_OFFSET, p.created.zone);
	DD_EXPECT_EQ_I64(t, -330, p.created.offset_minutes);

	/* All zeros is what Panasonic's cameras write, a zone they do not keep; bit 7 set is no zone at all. */
	read_maker(t, &p, 0x00, 0x0103);
	DD_EXPECT(t, lf_date_valid(&p.created));
	DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_UNSTATED, p.created.zone);
	DD_EXPECT_STR(t, "Panasonic", p.camera_make);
	DD_EXPECT_EQ_U64(t, 0, p.camera_model.len);

	read_maker(t, &p, 0xFF, 0x1011);
	DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_UNSTATED, p.created.zone);
	read_maker(t, &p, 0xFF, 0x1011);
	DD_EXPECT_STR(t, "Canon", p.camera_make);

	read_maker(t, &p, 0x40, 0x9999);
	DD_EXPECT_EQ_U64(t, 0, p.camera_make.len);

	/* A date that is not BCD, and an SEI without the UUID. */
	packs = sony_packs(0x02);
	if (packs.p != NULL)
	{
		packs.p[3] = 0x1A;
	}
	DD_EXPECT(t, read_camera(mdpm_sei(lft_view(packs)), &p));
	DD_EXPECT(t, !lf_date_valid(&p.created));

	other = lft_dup(mdpm_sei(lft_view(sony_packs(0x02))));
	if (other.p != NULL)
	{
		other.p[3] = (uint8_t)(other.p[3] ^ 1u);
	}
	DD_EXPECT(t, !read_camera(lft_view(other), &p));
	DD_EXPECT(t, !read_camera(lft_u8s(1, 0x06), &p));
	lft_end(t);
}

static void media_ts_reads_mpeg_2_video_and_private_data_named_by_its_descriptors(dd_test* t)
{
	ts_writer ts;
	es_entry types[7];
	uint64_t frame;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	ts = ts_begin(false);
	ts_section(&ts, 0, pat(3, 0x20));
	types[0] = es(0x02, 0x200, nothing());
	types[1] = es(0x06, 0x201, lft_cat(2, descriptor(0x6A, lft_u8s(1, 0x00)), language_of("deu", 3)));
	types[2] = es(0x06, 0x202, descriptor(0x56, lft_cat(2, lft_str("eng"), lft_u8s(2, 0x09, 0x88))));
	types[3] = es(0x06, 0x203, descriptor(0x59, lft_cat(2, lft_str("fra"), lft_u8s(5, 0x10, 0x00, 0x01, 0x00, 0x01))));
	types[4] = es(0x06, 0x204,
	              lft_cat(3, registration("Opus"), descriptor(0x7F, lft_u8s(2, 0x80, 0x06)), language("und")));
	types[5] = es(0x05, 0x205, nothing());
	types[6] = es(0x06, 0x206,
	              lft_cat(2, descriptor(0x7A, lft_u8s(1, 0x00)),
	                      descriptor(0x0A, lft_cat(4, lft_str("und"), lft_zeros(1), lft_str("spa"), lft_zeros(1)))));
	ts_section(&ts, 0x20, pmt(3, 0x200, nothing(), types, 7));

	for (frame = 0; frame < 25; ++frame)
	{
		const uint64_t pts = ts_start + frame * 3600;
		const dd_view_u8 video = frame == 0 ? mpeg_video_sequence(720, 576, 3, true) : mpeg_picture();
		ts_pes(&ts, 0x200, pes(0xE0, video, open_length(with_dts(at(pts + 3600), pts))), pts * 300);
		ts_pes(&ts, 0x204, pes(0xBD, lft_u8s(5, 0x7F, 0xE0, 0x10, 0xFC, 0x00), at(pts)), no_pcr);
	}
	for (frame = 0; frame < 31; ++frame)
	{
		ts_pes(&ts, 0x201, pes(0xBD, ac3_frame(), at(ts_start + frame * 2880)), no_pcr);
	}

	r = scan(t, lft_buf_view(&ts.out));
	DD_EXPECT(t, r->success != 0);
	streams = lf_media_scan_streams(r);
	DD_EXPECT_EQ_U64(t, 7, streams.len);
	if (streams.len == 7)
	{
		const lf_media_stream* video = &streams.p[0];
		const lf_media_stream* ac3 = &streams.p[1];
		const lf_media_stream* opus = &streams.p[4];

		DD_EXPECT_STR(t, "mpeg2", text_of(r, video->codec));
		DD_EXPECT_EQ_U64(t, 720, video->video.width);
		DD_EXPECT_EQ_U64(t, 576, video->video.height);
		DD_EXPECT(t, near(video->video.frame_rate, 25.0));
		DD_EXPECT_STR(t, "Main", text_of(r, video->video.profile));
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, video->video.chroma);

		DD_EXPECT_STR(t, "ac3", text_of(r, ac3->codec));
		DD_EXPECT_STR(t, "0x06", text_of(r, ac3->codec_tag));
		DD_EXPECT_STR(t, "deu", text_of(r, ac3->language));
		DD_EXPECT(t, ac3->audio_description != 0);
		DD_EXPECT_EQ_U64(t, 2, ac3->audio.channels);

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_SUBTITLE, streams.p[2].kind);
		DD_EXPECT_STR(t, "dvb_teletext", text_of(r, streams.p[2].codec));
		DD_EXPECT_STR(t, "eng", text_of(r, streams.p[2].language));
		DD_EXPECT_STR(t, "dvb_subtitle", text_of(r, streams.p[3].codec));
		DD_EXPECT_STR(t, "fra", text_of(r, streams.p[3].language));

		DD_EXPECT_STR(t, "opus", text_of(r, opus->codec));
		DD_EXPECT_STR(t, "Opus", text_of(r, opus->codec_tag));
		DD_EXPECT_EQ_U64(t, 48000, opus->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 6, opus->audio.channels);

		/* "und" names no language, so none is reported; a descriptor's next code stands instead. */
		DD_EXPECT_EQ_U64(t, 0, text_of(r, opus->language).len);

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_DATA, streams.p[5].kind);
		DD_EXPECT_EQ_U64(t, 0, text_of(r, streams.p[5].codec).len);
		DD_EXPECT_STR(t, "0x05", text_of(r, streams.p[5].codec_tag));
		DD_EXPECT_STR(t, "eac3", text_of(r, streams.p[6].codec));
		DD_EXPECT_STR(t, "spa", text_of(r, streams.p[6].language));
		DD_EXPECT(t, streams.p[6].audio_description == 0);

		/* The video's 25 frames from its first PTS, 1/25 s each; the AC-3's 31 frames of 1536 samples. */
		DD_EXPECT(t, near(video->duration, 1.0));
		DD_EXPECT(t, near(ac3->duration, 31 * 1536 / 48000.0));
		DD_EXPECT(t, near(r->duration, 1.04));
	}
	lft_end(t);
}

static void media_ts_reads_hevc_mpeg_audio_s_layer_and_latm(dd_test* t)
{
	ts_writer ts;
	es_entry types[3];
	uint64_t frame;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	ts = ts_begin(false);
	ts_section(&ts, 0, pat(1, 0x100));
	types[0] = es(0x24, 0x200, nothing());
	types[1] = es(0x04, 0x201, nothing());
	types[2] = es(0x11, 0x202, nothing());
	ts_section(&ts, 0x100, pmt(1, 0x200, nothing(), types, 3));

	for (frame = 0; frame < 10; ++frame)
	{
		const uint64_t pts = ts_start + frame * 3000;
		const dd_view_u8 unit = frame == 0 ? hevc_first_unit(hevc_sps(1280, 720))
		                                   : lft_annexb(lft_u8s(4, 0x02, 0x01, 0xD0, 0x10));
		ts_pes(&ts, 0x200, pes(0xE0, unit, open_length(at(pts))), pts * 300);
		ts_pes(&ts, 0x201, pes(0xC0, lft_cat(2, mpeg_audio_frame_of(true), mpeg_audio_frame_of(true)), at(pts)),
		       no_pcr);
		ts_pes(&ts, 0x202, pes(0xC0, lft_cat(2, latm_frame(3, 2, frame == 1), latm_frame(3, 2, false)), at(pts)),
		       no_pcr);
	}

	r = scan(t, lft_buf_view(&ts.out));
	DD_EXPECT(t, r->success != 0);
	streams = lf_media_scan_streams(r);
	DD_EXPECT_EQ_U64(t, 3, streams.len);
	if (streams.len == 3)
	{
		const lf_media_stream* hevc = &streams.p[0];
		const lf_media_stream* mp3 = &streams.p[1];
		const lf_media_stream* latm = &streams.p[2];

		DD_EXPECT_STR(t, "hevc", text_of(r, hevc->codec));
		DD_EXPECT_EQ_U64(t, 1280, hevc->video.width);
		DD_EXPECT_EQ_U64(t, 720, hevc->video.height);
		DD_EXPECT_STR(t, "Main", text_of(r, hevc->video.profile));
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, hevc->video.chroma);

		/* The stream type says MPEG-2 audio; the frame says MPEG-1 Layer III. */
		DD_EXPECT_STR(t, "mp3", text_of(r, mp3->codec));
		DD_EXPECT_EQ_U64(t, 48000, mp3->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, mp3->audio.channels);
		DD_EXPECT_EQ_U64(t, 128000, mp3->bit_rate);

		/* LATM's configuration comes in its second frame here; the first reuses an earlier one. */
		DD_EXPECT_STR(t, "aac", text_of(r, latm->codec));
		DD_EXPECT_EQ_U64(t, 48000, latm->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, latm->audio.channels);
	}
	lft_end(t);
}

static void media_ts_reads_a_vc_1_stream_s_sequence_header_and_entry_point(dd_test* t)
{
	ts_writer ts;
	es_entry types[1];
	uint64_t frame;
	dd_view_u8 file;
	size_t entry;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	ts = ts_begin(true);
	ts_section(&ts, 0, pat(1, 0x100));
	types[0] = es(0xEA, 0x1011, nothing());
	ts_section(&ts, 0x100, pmt(1, 0x1011, registration("HDMV"), types, 1));

	for (frame = 0; frame < 10; ++frame)
	{
		const uint64_t pts = ts_start + frame * 3600;
		const dd_view_u8 unit = frame == 0 ? vc1_sequence(1440, 1080, true) : vc1_frame();
		ts_pes(&ts, 0x1011, pes(0xFD, unit, extended(open_length(at(pts)), 0x55)), pts * 300);
	}
	file = lft_buf_view(&ts.out);

	r = scan(t, file);
	DD_EXPECT(t, r->success != 0);
	streams = lf_media_scan_streams(r);
	DD_EXPECT_EQ_U64(t, 1, streams.len);
	if (streams.len == 1)
	{
		const lf_media_stream* v = &streams.p[0];
		DD_EXPECT_STR(t, "vc1", text_of(r, v->codec));
		DD_EXPECT_EQ_U64(t, 1440, v->video.width);
		DD_EXPECT_EQ_U64(t, 1080, v->video.height);
		DD_EXPECT_STR(t, "Advanced", text_of(r, v->video.profile));
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, v->video.chroma);
		DD_EXPECT_EQ_U64(t, 8, v->video.bit_depth);
		DD_EXPECT(t, r->complete != 0);

		/* Cut before the entry point, which FFmpeg's decoder needs too, the stream is named but not sized. */
		entry = find_bytes(file, lft_u8s(4, 0, 0, 1, 0x0E));
		DD_EXPECT(t, entry != SIZE_MAX);
		if (entry != SIZE_MAX)
		{
			const lf_media_scan_result* cut = scan(t, lft_cut(file, entry));
			const lf_media_stream_list cut_streams = lf_media_scan_streams(cut);
			DD_EXPECT(t, cut->complete == 0);
			DD_EXPECT_EQ_U64(t, 1, cut_streams.len);
			if (cut_streams.len == 1)
			{
				DD_EXPECT_STR(t, "vc1", text_of(cut, cut_streams.p[0].codec));
				DD_EXPECT_EQ_U64(t, 0, cut_streams.p[0].video.width);
			}
		}
	}
	lft_end(t);
}

static void media_ts_lists_blu_ray_truehd_s_ac_3_core_as_ffmpeg_does(dd_test* t)
{
	ts_writer ts;
	es_entry types[2];
	uint64_t frame;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	ts = ts_begin(true);
	ts_section(&ts, 0, pat(1, 0x100));
	types[0] = es(0xEA, 0x1011, nothing());
	types[1] = es(0x83, 0x1100, language("jpn"));
	ts_section(&ts, 0x100, pmt(1, 0x1011, registration("HDMV"), types, 2));

	for (frame = 0; frame < 10; ++frame)
	{
		const uint64_t pts = ts_start + frame * 3600;
		ts_pes(&ts, 0x1011, pes(0xFD, lft_u8s(5, 0, 0, 1, 0x0F, 0x10), extended(open_length(at(pts)), 0x55)),
		       pts * 300);
		ts_pes(&ts, 0x1100, pes(0xFD, lft_u8s(4, 0xF8, 0x72, 0x6F, 0xBA), extended(at(pts), 0x72)), no_pcr);
		ts_pes(&ts, 0x1100, pes(0xFD, ac3_frame(), extended(at(pts), 0x76)), no_pcr);
	}

	r = scan(t, lft_buf_view(&ts.out));
	DD_EXPECT(t, r->success != 0);
	streams = lf_media_scan_streams(r);
	DD_EXPECT_EQ_U64(t, 3, streams.len);
	if (streams.len == 3)
	{
		DD_EXPECT_STR(t, "vc1", text_of(r, streams.p[0].codec));
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, streams.p[0].video.chroma);
		DD_EXPECT_STR(t, "truehd", text_of(r, streams.p[1].codec));
		DD_EXPECT_EQ_U64(t, 0x1100, streams.p[1].id);
		DD_EXPECT_STR(t, "jpn", text_of(r, streams.p[1].language));
		DD_EXPECT_STR(t, "ac3", text_of(r, streams.p[2].codec));
		DD_EXPECT_EQ_U64(t, 0x1100, streams.p[2].id);
		DD_EXPECT_EQ_U64(t, 48000, streams.p[2].audio.sample_rate);

		/* VC-1 and TrueHD have no frame this scan times, so their last timestamps end them. */
		DD_EXPECT(t, near(streams.p[0].duration, 0.36));
		DD_EXPECT(t, near(streams.p[1].duration, 0.36));
		DD_EXPECT(t, near(streams.p[2].duration, 0.36 + 1536 / 48000.0));
	}
	lft_end(t);
}

static void media_ts_times_a_stream_across_the_33_bit_wrap(dd_test* t)
{
	/* VC-1 and Opus: neither has a frame duration this scan adds, so the timestamps alone time them. */
	const uint64_t first = LF_MPEG_TIMESTAMP_WRAP - 45000;
	ts_writer ts;
	es_entry types[2];
	uint64_t frame;
	const lf_media_scan_result* r;

	lft_begin(t);
	ts = ts_begin(false);
	ts_section(&ts, 0, pat(1, 0x100));
	types[0] = es(0xEA, 0x200, nothing());
	types[1] = es(0x06, 0x201, registration("Opus"));
	ts_section(&ts, 0x100, pmt(1, 0x200, nothing(), types, 2));

	for (frame = 0; frame < 50; ++frame)
	{
		const uint64_t pts = (first + frame * 3600) % LF_MPEG_TIMESTAMP_WRAP;
		ts_pes(&ts, 0x200, pes(0xE0, vc1_frame(), open_length(at(pts))), pts * 300);
		ts_pes(&ts, 0x201, pes(0xBD, lft_u8s(3, 0x7F, 0xE0, 0x10), at((pts + 1800) % LF_MPEG_TIMESTAMP_WRAP)), no_pcr);
	}

	r = scan(t, lft_buf_view(&ts.out));
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT(t, near(stream_at(t, r, 0)->duration, 49 * 3600 / 90000.0));
	DD_EXPECT(t, near(stream_at(t, r, 1)->duration, 49 * 3600 / 90000.0));
	DD_EXPECT(t, near(r->duration, (49 * 3600 + 1800) / 90000.0));
	lft_end(t);
}

static void media_ts_times_scrambled_payloads_by_the_pcr_across_its_wrap(dd_test* t)
{
	const uint64_t first = LF_MPEG_SYSTEM_CLOCK_WRAP - 27000000;
	ts_writer ts;
	es_entry types[2];
	uint64_t i;
	const lf_media_scan_result* r;

	lft_begin(t);
	ts = ts_begin(false);
	ts_section(&ts, 0, pat(1, 0x100));
	types[0] = es(0x1B, 0x200, nothing());
	types[1] = es(0x0F, 0x201, nothing());
	ts_section(&ts, 0x100, pmt(1, 0x200, nothing(), types, 2));

	for (i = 0; i < 30; ++i)
	{
		const uint64_t pcr = (first + i * 2700000) % LF_MPEG_SYSTEM_CLOCK_WRAP;
		ts_split(&ts, 0x200, pes(0xE0, h264_unit(), open_length(at(i * 9000))), pcr, 2);
		ts_split(&ts, 0x201, pes(0xC0, adts_frame(3, 2), at(i * 9000)), no_pcr, 3);
	}

	r = scan(t, lft_buf_view(&ts.out));
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT_EQ_U64(t, 2, lf_media_scan_streams(r).len);
	DD_EXPECT(t, near(r->duration, 2.9));
	DD_EXPECT(t, r->complete == 0);
	lft_end(t);
}

static void media_ts_passes_over_damaged_tables_to_their_next_copy(dd_test* t)
{
	pat_entry lost;
	es_entry types[1];
	ts_writer ts;
	ts_writer broken;
	ts_writer unmapped;
	const lf_media_scan_result* r;
	const lf_media_scan_result* b;
	lf_media_stream_list streams;

	lft_begin(t);
	lost.program = 1;
	lost.pid = 0x300;
	ts = ts_begin(false);
	ts_section(&ts, 0, pat_of(&lost, 1, true));
	ts_section(&ts, 0, pat(1, 0x100));
	types[0] = es(0x02, 0x300, nothing());
	ts_section(&ts, 0x100, pmt_of(1, 0x200, nothing(), types, 1, true));
	ts_filler(&ts, 3);
	types[0] = es(0xEA, 0x200, nothing());
	ts_section(&ts, 0x100, pmt(1, 0x200, nothing(), types, 1));
	ts_pes(&ts, 0x200, pes(0xE0, lft_u8s(4, 0, 0, 1, 0x0D), open_length(at(9000))), 9000 * 300);

	r = scan(t, lft_buf_view(&ts.out));
	DD_EXPECT(t, r->success != 0);
	streams = lf_media_scan_streams(r);
	DD_EXPECT_EQ_U64(t, 1, streams.len);
	if (streams.len != 0)
	{
		DD_EXPECT_EQ_U64(t, 0x200, streams.p[0].id);
	}

	/* Only the damaged copies: no table to read. */
	lost.pid = 0x100;
	broken = ts_begin(false);
	ts_section(&broken, 0, pat_of(&lost, 1, true));
	ts_filler(&broken, 4);
	b = scan(t, lft_buf_view(&broken.out));
	DD_EXPECT(t, b->success == 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_TS, b->format);
	DD_EXPECT(t, text_of(b, b->error.text).len != 0);

	unmapped = ts_begin(false);
	ts_section(&unmapped, 0, pat(1, 0x100));
	ts_section(&unmapped, 0x100, pmt_of(1, 0x200, nothing(), types, 1, true));
	ts_filler(&unmapped, 4);
	DD_EXPECT(t, scan(t, lft_buf_view(&unmapped.out))->success == 0);
	lft_end(t);
}

static void media_ts_reads_the_first_program_or_the_one_a_recording_kept(dd_test* t)
{
	pat_entry programs[2];
	es_entry first[1];
	es_entry second[1];
	ts_writer both;
	ts_writer kept;
	uint64_t frame;
	const lf_media_scan_result* b;
	const lf_media_scan_result* k;
	lf_media_stream_list bs;
	lf_media_stream_list ks;

	lft_begin(t);
	programs[0].program = 1;
	programs[0].pid = 0x100;
	programs[1].program = 2;
	programs[1].pid = 0x200;
	first[0] = es(0xEA, 0x110, nothing());
	second[0] = es(0xEA, 0x210, nothing());

	/* Both maps: the table's first program, though the other's map comes first. */
	both = ts_begin(false);
	ts_section(&both, 0, pat_of(programs, 2, false));
	ts_section(&both, 0x200, pmt(2, 0x210, nothing(), second, 1));
	ts_section(&both, 0x100, pmt(1, 0x110, nothing(), first, 1));
	ts_pes(&both, 0x210, pes(0xE0, vc1_frame(), open_length(at(9000))), 9000 * 300);
	ts_pes(&both, 0x110, pes(0xE0, vc1_frame(), open_length(at(9000))), 9000 * 300);

	b = scan(t, lft_buf_view(&both.out));
	DD_EXPECT(t, b->success != 0);
	bs = lf_media_scan_streams(b);
	DD_EXPECT_EQ_U64(t, 1, bs.len);
	if (bs.len == 1)
	{
		DD_EXPECT_EQ_U64(t, 0x110, bs.p[0].id);
	}

	/* A recording of the second program that kept the whole table: once its map comes round again without the first's,
	   it is read. */
	kept = ts_begin(false);
	ts_section(&kept, 0, pat_of(programs, 2, false));
	ts_section(&kept, 0x200, pmt(2, 0x210, nothing(), second, 1));
	ts_pes(&kept, 0x210, pes(0xE0, vc1_frame(), open_length(at(9000))), 9000 * 300);
	ts_section(&kept, 0x200, pmt(2, 0x210, nothing(), second, 1));
	for (frame = 1; frame <= 10; ++frame)
	{
		ts_pes(&kept, 0x210, pes(0xE0, vc1_frame(), open_length(at(9000 + frame * 3600))), (9000 + frame * 3600) * 300);
	}

	k = scan(t, lft_buf_view(&kept.out));
	DD_EXPECT(t, k->success != 0);
	ks = lf_media_scan_streams(k);
	DD_EXPECT_EQ_U64(t, 1, ks.len);
	if (ks.len == 1)
	{
		DD_EXPECT_EQ_U64(t, 0x210, ks.p[0].id);
	}
	DD_EXPECT(t, near(k->duration, 9 * 3600 / 90000.0));
	lft_end(t);
}

static void media_ts_resynchronises_after_lost_and_damaged_packets(dd_test* t)
{
	ts_writer ts;
	es_entry types[2];
	uint64_t frame;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	ts = ts_begin(false);
	ts_section(&ts, 0, pat(1, 0x100));
	types[0] = es(0xEA, 0x200, nothing());
	types[1] = es(0x80, 0x201, nothing());
	ts_section(&ts, 0x100, pmt(1, 0x200, registration("HDMV"), types, 2));

	for (frame = 0; frame < 20; ++frame)
	{
		const uint64_t pts = ts_start + frame * 3600;
		ts_pes(&ts, 0x200, pes(0xE0, lft_fill(400, 0x11), open_length(at(pts))), pts * 300);

		/* Junk between packets, and a packet sent twice. */
		if (frame == 5)
		{
			lft_put(&ts.out, lft_fill(77, 0x47));
		}
		if (frame == 9 && ts.out.len >= 188)
		{
			const dd_view_u8 again = lft_bytes(ts.out.p + ts.out.len - 188, 188);
			lft_put(&ts.out, again);
		}
	}

	/* A continuity break inside a PES packet; the stream's next packet starts afresh. */
	ts_pes(&ts, 0x201, pes(0xBD, lft_cat(2, lft_u8s(4, 0x01, 0x00, 0x31, 0x40), lft_zeros(800)), at(ts_start)), no_pcr);
	if (ts.counters != NULL)
	{
		ts.counters[0x201] = 9;
	}
	ts_pes(&ts, 0x201, pes(0xBD, lft_cat(2, lft_u8s(4, 0x01, 0x00, 0x31, 0x40), lft_zeros(8)), at(ts_start + 7200)),
	       no_pcr);

	r = scan(t, lft_buf_view(&ts.out));
	DD_EXPECT(t, r->success != 0);
	streams = lf_media_scan_streams(r);
	DD_EXPECT_EQ_U64(t, 2, streams.len);
	if (streams.len == 2)
	{
		DD_EXPECT(t, near(streams.p[0].duration, 19 * 3600 / 90000.0));
		DD_EXPECT_EQ_U64(t, 48000, streams.p[1].audio.sample_rate);
		DD_EXPECT(t, streams.p[1].duration > 0.08);
	}
	lft_end(t);
}

static void media_ts_survives_every_cut_and_damage(dd_test* t)
{
	lft_begin(t);
	cut_and_damage(t, h264_aac_stream(false), 188, 0);
	cut_and_damage(t, h264_aac_stream(true), 192, 4);
	lft_end(t);
}

/* VC-1 and Blu-ray LPCM, whose headers this scanner reads itself, at pts. */
static void vc1_lpcm_at(ts_writer* ts, uint64_t pts, bool first)
{
	ts_pes(ts, 0x200, pes(0xE0, first ? vc1_sequence(1920, 1080, false) : vc1_frame(), open_length(at(pts))),
	       pts * 300);
	ts_pes(ts, 0x201, pes(0xBD, lft_cat(2, lft_u8s(4, 0x07, 0x84, 0x31, 0x40), lft_zeros(1920)), at(pts)), no_pcr);
}

static void media_ts_reads_a_large_stream_s_ends_and_nothing_between(dd_test* t)
{
	es_entry types[2];
	dd_arena_mark mark;

	lft_begin(t);
	/* VC-1 and Blu-ray LPCM, whose headers this scanner reads itself; then 30 MB of null packets. */
	mark = dd_arena_save(lft_arena());
	{
		ts_writer ts = ts_begin(false);
		reading s;

		ts_section(&ts, 0, pat(1, 0x100));
		types[0] = es(0xEA, 0x200, nothing());
		types[1] = es(0x80, 0x201, nothing());
		ts_section(&ts, 0x100, pmt(1, 0x200, registration("HDMV"), types, 2));
		vc1_lpcm_at(&ts, ts_start, true);
		ts_filler(&ts, 170000);
		vc1_lpcm_at(&ts, ts_start + 90000 * 600, false);

		s = read_counted(t, lft_buf_view(&ts.out));
		DD_EXPECT(t, s.result->success != 0);
		DD_EXPECT(t, near(s.result->duration, 600 + 480 / 48000.0));
		DD_EXPECT(t, s.reads <= 6);
		DD_EXPECT(t, s.bytes <= 6 * LF_FILE_BLOCK_SIZE);
	}
	dd_arena_restore(lft_arena(), mark);

	/* H.264 and AAC need their headers read before the scan stops. */
	{
		ts_writer av = ts_begin(false);
		reading sb;

		ts_section(&av, 0, pat(1, 0x1000));
		types[0] = es(0x1B, 0x100, nothing());
		types[1] = es(0x0F, 0x101, nothing());
		ts_section(&av, 0x1000, pmt(1, 0x100, nothing(), types, 2));
		ts_pes(&av, 0x100,
		       pes(0xE0, h264_first_unit(h264_sps(1920, 1080, 25), nothing()),
		           open_length(with_dts(at(ts_start), ts_start))),
		       ts_start * 300);
		ts_pes(&av, 0x101, pes(0xC0, lft_cat(2, adts_frame(3, 2), adts_frame(3, 2)), at(ts_start)), no_pcr);
		ts_filler(&av, 170000);
		ts_pes(&av, 0x100, pes(0xE0, h264_unit(), open_length(at(ts_start + 90000 * 600))),
		       (ts_start + 90000 * 600) * 300);
		ts_pes(&av, 0x101, pes(0xC0, adts_frame(3, 2), at(ts_start + 90000 * 600)), no_pcr);

		sb = read_counted(t, lft_buf_view(&av.out));
		DD_EXPECT(t, sb.result->success != 0);
		DD_EXPECT(t, sb.result->complete != 0);
		DD_EXPECT(t, near(sb.result->duration, 600.04));
		DD_EXPECT(t, sb.reads <= 6);
	}
	lft_end(t);
}

static void media_ts_lists_its_packets_tables_and_streams_for_inspection(dd_test* t)
{
	const lf_media_scan_result* r;

	lft_begin(t);
	r = scan_of(t, h264_aac_stream(true), LF_SCAN_INTENT_INSPECT);
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT(t, has_row(r, "Transport stream"));
	DD_EXPECT(t, has_row(r, "Packets"));
	DD_EXPECT(t, has_row(r, "Program 1"));
	DD_EXPECT(t, has_row(r, "PID 0x0100"));
	DD_EXPECT(t, has_row(r, "PID 0x0101"));
	DD_EXPECT_EQ_U64(t, 0, lf_media_scan_structure(scan(t, h264_aac_stream(false))).len);
	lft_end(t);
}

static void media_ts_reads_pes_headers_in_both_forms_and_refuses_others(dd_test* t)
{
	lf_pes_header h;
	dd_view_u8 two;
	dd_view_u8 one;
	size_t n;

	lft_begin(t);
	memset(&h, 0, sizeof h);
	two = pes(0xE0, lft_u8s(3, 1, 2, 3), extended(with_dts(at(UINT64_C(0x1FFFFFFFF)), 5), 0x55));
	DD_EXPECT(t, lf_read_pes_header(two, false, &h) == LF_PES_READ_OK);
	DD_EXPECT_EQ_U64(t, 0xE0, h.stream_id);
	DD_EXPECT_EQ_U64(t, UINT64_C(0x1FFFFFFFF), h.pts);
	DD_EXPECT_EQ_U64(t, 5, h.dts);
	DD_EXPECT_EQ_U64(t, 0x55, h.extended_stream_id);
	DD_EXPECT_EQ_U64(t, two.len - 3, h.size);

	one = pes_mpeg1(0xC0, lft_u8s(2, 1, 2), 123456789);
	DD_EXPECT(t, lf_read_pes_header(one, false, &h) == LF_PES_READ_INVALID);
	DD_EXPECT(t, lf_read_pes_header(one, true, &h) == LF_PES_READ_OK);
	DD_EXPECT_EQ_U64(t, 123456789, h.pts);
	DD_EXPECT_EQ_U64(t, one.len - 2, h.size);

	for (n = 0; n + 3 < two.len; ++n)
	{
		DD_EXPECT(t, lf_read_pes_header(lft_cut(two, n), false, &h) == LF_PES_READ_SHORT_DATA);
	}

	DD_EXPECT(t, lf_read_pes_header(lft_u8s(6, 0, 0, 1, 0xBA, 0, 0), true, &h) == LF_PES_READ_INVALID);
	DD_EXPECT(t, lf_read_pes_header(lft_u8s(6, 0, 0, 2, 0xE0, 0, 0), true, &h) == LF_PES_READ_INVALID);

	/* A header longer than the packet's stated length. */
	DD_EXPECT(t, lf_read_pes_header(lft_with_byte(two, 5, 4), false, &h) == LF_PES_READ_INVALID);
	lft_end(t);
}

static void media_ts_places_timestamps_across_the_wrap_as_ffmpeg_does(dd_test* t)
{
	lf_timestamp_line line;
	int64_t first;

	lf_timestamp_line_init(&line, LF_MPEG_TIMESTAMP_WRAP, 90000);
	first = lf_timestamp_line_place(&line, LF_MPEG_TIMESTAMP_WRAP - 100);
	DD_EXPECT_EQ_I64(t, 150, lf_timestamp_line_place(&line, 50) - first);
	DD_EXPECT_EQ_I64(t, -100, lf_timestamp_line_place(&line, LF_MPEG_TIMESTAMP_WRAP - 200) - first);

	/* Up to 60 seconds before the first counts as earlier; anything else as later. */
	DD_EXPECT_EQ_I64(t, -59 * 90000, lf_timestamp_line_place(&line, LF_MPEG_TIMESTAMP_WRAP - 100 - 59 * 90000) - first);
	DD_EXPECT(t, lf_timestamp_line_place(&line, LF_MPEG_TIMESTAMP_WRAP - 100 - 61 * 90000) > first);
}

/* ---- Program stream tests
   --------------------------------------------------------------------------------------------- */

static void media_ps_reads_a_dvd_s_mpeg_2_video_ac_3_lpcm_and_subpictures(dd_test* t)
{
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	r = scan(t, dvd_stream());
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_PS, r->format);
	DD_EXPECT_STR(t, "MPEG-PS", text_of(r, r->brand));
	streams = lf_media_scan_streams(r);
	DD_EXPECT_EQ_U64(t, 4, streams.len);
	if (streams.len == 4)
	{
		/* In order of appearance, numbered as FFmpeg numbers them. */
		const lf_media_stream* video = &streams.p[0];
		const lf_media_stream* ac3 = &streams.p[1];
		const lf_media_stream* lpcm = &streams.p[2];
		const lf_media_stream* sub = &streams.p[3];

		DD_EXPECT_EQ_U64(t, 0x1E0, video->id);
		DD_EXPECT_STR(t, "mpeg2", text_of(r, video->codec));
		DD_EXPECT_EQ_U64(t, 0, text_of(r, video->codec_tag).len);
		DD_EXPECT_EQ_U64(t, 720, video->video.width);
		DD_EXPECT_EQ_U64(t, 576, video->video.height);
		DD_EXPECT(t, near(video->video.frame_rate, 25.0));

		DD_EXPECT_EQ_U64(t, 0x80, ac3->id);
		DD_EXPECT_STR(t, "ac3", text_of(r, ac3->codec));
		DD_EXPECT_EQ_U64(t, 48000, ac3->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, ac3->audio.channels);

		DD_EXPECT_EQ_U64(t, 0xA0, lpcm->id);
		DD_EXPECT_STR(t, "pcm", text_of(r, lpcm->codec));
		DD_EXPECT_EQ_U64(t, 48000, lpcm->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, lpcm->audio.channels);
		DD_EXPECT_EQ_U64(t, 16, lpcm->audio.bits_per_sample);

		DD_EXPECT_EQ_U64(t, 0x20, sub->id);
		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_SUBTITLE, sub->kind);
		DD_EXPECT_STR(t, "dvd_subtitle", text_of(r, sub->codec));
		/* Video from its first PTS, 1/25 s on; AC-3's 32 frames; LPCM's 50 packets of 960 samples. */
		DD_EXPECT(t, near(video->duration, 1.0));
		DD_EXPECT(t, near(ac3->duration, 32 * 1536 / 48000.0));
		DD_EXPECT(t, near(lpcm->duration, 1.0));
		DD_EXPECT(t, near(r->duration, 1.04));
		DD_EXPECT(t, r->complete != 0);
	}
	lft_end(t);
}

static void media_ps_reads_an_mpeg_1_system_stream(dd_test* t)
{
	static const buffer_bound bounds[] = {{0xE0, 46}, {0xC0, 32}};
	lft_buf ps;
	uint64_t frame;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	ps = lft_builder();
	for (frame = 0; frame < 25; ++frame)
	{
		const uint64_t pts = ps_start + frame * 3600;
		lft_put(&ps, mpeg1_pack(pts * 300));
		if (frame == 0)
		{
			lft_put(&ps, system_header(bounds, 2, 1, 1));
		}
		lft_put(&ps, pes_mpeg1(0xE0, frame == 0 ? mpeg_video_sequence(352, 288, 3, false) : mpeg_picture(), pts));
		lft_put(&ps, pes_mpeg1(0xC0, mpeg_audio_frame(), pts));
	}

	r = scan(t, lft_buf_view(&ps));
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT_STR(t, "MPEG-1 system", text_of(r, r->brand));
	streams = lf_media_scan_streams(r);
	DD_EXPECT_EQ_U64(t, 2, streams.len);
	if (streams.len == 2)
	{
		DD_EXPECT_EQ_U64(t, 0x1E0, streams.p[0].id);
		DD_EXPECT_STR(t, "mpeg1", text_of(r, streams.p[0].codec));
		DD_EXPECT_EQ_U64(t, 352, streams.p[0].video.width);
		DD_EXPECT_EQ_U64(t, 0x1C0, streams.p[1].id);
		DD_EXPECT_STR(t, "mp2", text_of(r, streams.p[1].codec));
		DD_EXPECT_EQ_U64(t, 48000, streams.p[1].audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 192000, streams.p[1].bit_rate);
		DD_EXPECT(t, near(streams.p[1].duration, (24 * 3600 + 2160) / 90000.0));
	}
	lft_end(t);
}

static void media_ps_knows_h_264_by_its_content_or_by_the_stream_map(dd_test* t)
{
	map_line lines[2];
	dd_view_u8 plain;
	dd_view_u8 with_map;
	const lf_media_scan_result* r;
	const lf_media_scan_result* m;
	lf_media_stream_list streams;
	lf_media_stream_list mapped_streams;

	lft_begin(t);
	/* FFmpeg's muxer puts H.264 in stream 0xE2 and names it nowhere. */
	plain = lft_cat(3, pack_header(0), pes(0xE2, h264_first_unit(h264_sps(640, 360, 30), nothing()), at(3003)),
	                pes(0xE2, h264_unit(), at(6006)));
	r = scan(t, plain);
	DD_EXPECT(t, r->success != 0);
	streams = lf_media_scan_streams(r);
	DD_EXPECT_EQ_U64(t, 1, streams.len);
	if (streams.len == 1)
	{
		DD_EXPECT_EQ_U64(t, 0x1E2, streams.p[0].id);
		DD_EXPECT_STR(t, "h264", text_of(r, streams.p[0].codec));
		DD_EXPECT_EQ_U64(t, 640, streams.p[0].video.width);
		DD_EXPECT_EQ_U64(t, 360, streams.p[0].video.height);
	}

	/* A map naming HEVC for 0xE0 and AAC for 0xC0, with a language. */
	lines[0] = mapped(0x24, 0xE0, nothing());
	lines[1] = mapped(0x0F, 0xC0, language("ita"));
	with_map = lft_cat(4, pack_header(0), stream_map(lines, 2),
	                   pes(0xE0, hevc_first_unit(hevc_sps(1920, 1080)), at(3600)),
	                   pes(0xC0, lft_cat(2, adts_frame(4, 1), adts_frame(4, 1)), at(3600)));
	m = scan(t, with_map);
	DD_EXPECT(t, m->success != 0);
	mapped_streams = lf_media_scan_streams(m);
	DD_EXPECT_EQ_U64(t, 2, mapped_streams.len);
	if (mapped_streams.len == 2)
	{
		DD_EXPECT_STR(t, "hevc", text_of(m, mapped_streams.p[0].codec));
		DD_EXPECT_STR(t, "0x24", text_of(m, mapped_streams.p[0].codec_tag));
		DD_EXPECT_EQ_U64(t, 1920, mapped_streams.p[0].video.width);
		DD_EXPECT_STR(t, "aac", text_of(m, mapped_streams.p[1].codec));
		DD_EXPECT_STR(t, "ita", text_of(m, mapped_streams.p[1].language));
		DD_EXPECT_EQ_U64(t, 44100, mapped_streams.p[1].audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 1, mapped_streams.p[1].audio.channels);
	}
	lft_end(t);
}

static void media_ps_reads_private_stream_1_s_other_substreams(dd_test* t)
{
	dd_view_u8 ps;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	/* AC-3 without a substream header, which FFmpeg takes for substream 0x80; EVOB's E-AC-3; DTS; TrueHD; 24-bit 96 kHz
	   LPCM; and a substream FFmpeg passes over. */
	ps = lft_cat(7, pack_header(0), pes(0xBD, lft_cat(2, ac3_frame(), ac3_frame()), at(9000)),
	             pes(0xBD, ac3_substream(0xC0, ac3_frame()), at(9000)),
	             pes(0xBD,
	                 lft_cat(3, lft_u8s(4, 0x89, 0x01, 0x00, 0x01), lft_u8s(4, 0x7F, 0xFE, 0x80, 0x01), lft_zeros(64)),
	                 at(9000)),
	             pes(0xBD, lft_cat(2, lft_u8s(5, 0xB0, 0x01, 0x00, 0x01, 0x00), lft_zeros(16)), at(9000)),
	             pes(0xBD, lpcm_substream_of(0xA1, 64, 0x95), at(9000)),
	             pes(0xBD, lft_u8s(3, 0x60, 0x00, 0x00), at(9000)));

	r = scan(t, ps);
	DD_EXPECT(t, r->success != 0);
	streams = lf_media_scan_streams(r);
	DD_EXPECT_EQ_U64(t, 5, streams.len);
	if (streams.len == 5)
	{
		DD_EXPECT_EQ_U64(t, 0x80, streams.p[0].id);
		DD_EXPECT_STR(t, "ac3", text_of(r, streams.p[0].codec));
		DD_EXPECT_EQ_U64(t, 0xC0, streams.p[1].id);
		DD_EXPECT_STR(t, "ac3", text_of(r, streams.p[1].codec));
		DD_EXPECT_EQ_U64(t, 0x89, streams.p[2].id);
		DD_EXPECT_STR(t, "dts", text_of(r, streams.p[2].codec));
		DD_EXPECT_EQ_U64(t, 0xB0, streams.p[3].id);
		DD_EXPECT_STR(t, "truehd", text_of(r, streams.p[3].codec));
		DD_EXPECT_EQ_U64(t, 0xA1, streams.p[4].id);
		DD_EXPECT_EQ_U64(t, 96000, streams.p[4].audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 6, streams.p[4].audio.channels);
		DD_EXPECT_EQ_U64(t, 24, streams.p[4].audio.bits_per_sample);
	}
	lft_end(t);
}

static void media_ps_times_streams_without_timestamps_by_the_packs_clock(dd_test* t)
{
	lft_buf ps;
	uint64_t i;
	const lf_media_scan_result* r;

	lft_begin(t);
	ps = lft_builder();
	for (i = 0; i < 20; ++i)
	{
		lft_put(&ps, pack_header((ps_start + i * 4500) * 300 + 150));
		lft_put(&ps, pes(0xBD, lpcm_substream(0xA0, 16), no_timestamps()));
	}

	r = scan(t, lft_buf_view(&ps));
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT(t, near(r->duration, 19 * 4500 / 90000.0));
	DD_EXPECT(t, near(stream_at(t, r, 0)->duration, 0));
	lft_end(t);
}

static void media_ps_survives_every_cut_and_damage(dd_test* t)
{
	dd_view_u8 file;
	const lf_media_scan_result* whole;
	const lf_media_scan_result* j;
	size_t n;
	size_t at;

	lft_begin(t);
	file = dvd_stream();
	whole = scan(t, file);
	DD_EXPECT(t, whole->success != 0);

	for (n = 16; n < file.len; ++n)
	{
		if (!(n > 600 && n + 600 < file.len && n % 97 != 0))
		{
			check_consistent(t, lft_cut(file, n), whole, n);
		}
	}
	for (at = 0; at < file.len; at += at < 1200 ? 1 : 89)
	{
		damage_at(t, file, at, 0x01);
	}

	/* A file that only begins as a program stream. */
	j = scan(t, lft_cat(2, lft_u8s(5, 0, 0, 1, 0xBA, 0x00), lft_fill(4000, 0x5A)));
	DD_EXPECT(t, j->success == 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MPEG_PS, j->format);
	DD_EXPECT(t, text_of(j, j->error.text).len != 0);

	DD_EXPECT(t, scan(t, lft_cat(3, pack_header(0), pack_header(9000), padding(100)))->success == 0);
	lft_end(t);
}

/* VC-1 behind EVOB's extended stream id, and DVD LPCM, at pts. */
static void vc1_dvd_lpcm_at(lft_buf* ps, uint64_t pts, bool first)
{
	lft_put(ps, pack_header((pts - 9000) * 300));
	lft_put(ps, pes(0xFD, first ? vc1_sequence(720, 480, true) : vc1_frame(), extended(at(pts), 0x55)));
	lft_put(ps, pes(0xBD, lpcm_substream(0xA0, 480), at(pts)));
}

static void media_ps_reads_a_large_stream_s_ends_and_nothing_between(dd_test* t)
{
	lft_buf ps;
	uint64_t i;
	reading s;
	lf_media_stream_list streams;

	lft_begin(t);
	/* VC-1 behind EVOB's extended stream id, and DVD LPCM: neither needs a shared codec header. */
	ps = lft_builder();
	vc1_dvd_lpcm_at(&ps, ps_start, true);
	vc1_dvd_lpcm_at(&ps, ps_start + 120000, false);
	for (i = 0; i < 12000; ++i)
	{
		lft_put(&ps, pack_header((ps_start + 120000 + i * 4500) * 300));
		lft_put(&ps, padding(2034));
	}
	vc1_dvd_lpcm_at(&ps, ps_start + 90000 * 600, false);

	s = read_counted(t, lft_buf_view(&ps));
	DD_EXPECT(t, s.result->success != 0);
	streams = lf_media_scan_streams(s.result);
	DD_EXPECT_EQ_U64(t, 2, streams.len);
	if (streams.len == 2)
	{
		DD_EXPECT_EQ_U64(t, 0xFD55, streams.p[0].id);
		DD_EXPECT_EQ_U64(t, 720, streams.p[0].video.width);
		DD_EXPECT_STR(t, "Advanced", text_of(s.result, streams.p[0].video.profile));
	}
	DD_EXPECT(t, near(s.result->duration, 600 + 480 / 48000.0));
	DD_EXPECT(t, s.reads <= 6);
	lft_end(t);
}

static void media_ps_finds_a_vcd_s_audio_which_has_a_system_header_of_its_own(dd_test* t)
{
	/* The VCD standard gives each stream its system header, in its first pack: the first names the video alone and
	   bounds no audio. */
	static const buffer_bound video_bound[] = {{0xE0, 46}};
	static const buffer_bound audio_bound[] = {{0xC0, 32}};
	lft_buf ps;
	uint64_t i;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	ps = lft_builder();
	lft_put(&ps, mpeg1_pack(ps_start * 300));
	lft_put(&ps, system_header(video_bound, 1, 0, 1));
	lft_put(&ps, pes_mpeg1(0xE0, mpeg_video_sequence(352, 288, 3, false), ps_start));
	for (i = 1; i < 10; ++i)
	{
		lft_put(&ps, mpeg1_pack((ps_start + i * 3600) * 300));
		if (i == 3)
		{
			lft_put(&ps, system_header(audio_bound, 1, 1, 0));
		}
		if (i >= 3)
		{
			lft_put(&ps, pes_mpeg1(0xC0, mpeg_audio_frame(), ps_start + i * 3600));
		}
		lft_put(&ps, pes_mpeg1(0xE0, mpeg_picture(), ps_start + i * 3600));
	}

	r = scan(t, lft_buf_view(&ps));
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT(t, r->complete != 0);
	streams = lf_media_scan_streams(r);
	DD_EXPECT_EQ_U64(t, 2, streams.len);
	if (streams.len == 2)
	{
		DD_EXPECT_STR(t, "mp2", text_of(r, streams.p[1].codec));
	}
	lft_end(t);
}

static void media_ps_stops_once_it_has_the_streams_its_map_lists(dd_test* t)
{
	map_line lines[2];
	lft_buf ps;
	uint64_t i;
	reading s;
	lf_media_stream_list streams;

	lft_begin(t);
	/* The packs' clock barely moves, so only the map ends the search before 2 MiB. */
	lines[0] = mapped(0x01, 0xE0, nothing());
	lines[1] = mapped(0x03, 0xC0, nothing());
	ps = lft_builder();
	lft_put(&ps, pack_header(ps_start * 300));
	lft_put(&ps, stream_map(lines, 2));
	lft_put(&ps, pes(0xE0, mpeg_video_sequence(352, 288, 3, false), at(ps_start)));
	lft_put(&ps, pes(0xC0, lft_cat(2, mpeg_audio_frame(), mpeg_audio_frame()), at(ps_start)));
	for (i = 0; i < 12000; ++i)
	{
		lft_put(&ps, pack_header((ps_start + i) * 300));
		lft_put(&ps, padding(2026));
	}
	lft_put(&ps, pack_header((ps_start + 90000 * 300) * 300));
	lft_put(&ps, pes(0xE0, mpeg_picture(), at(ps_start + 90000 * 300)));
	lft_put(&ps, pes(0xC0, mpeg_audio_frame(), at(ps_start + 90000 * 300)));

	s = read_counted(t, lft_buf_view(&ps));
	DD_EXPECT(t, s.result->success != 0);
	DD_EXPECT(t, s.result->complete != 0);
	streams = lf_media_scan_streams(s.result);
	DD_EXPECT_EQ_U64(t, 2, streams.len);
	if (streams.len == 2)
	{
		DD_EXPECT_STR(t, "0x01", text_of(s.result, streams.p[0].codec_tag));
	}
	DD_EXPECT(t, near(s.result->duration, 300 + 0.04));
	DD_EXPECT(t, s.reads <= 6);
	lft_end(t);
}

static void media_ps_lists_its_packs_and_streams_for_inspection(dd_test* t)
{
	const lf_media_scan_result* r;

	lft_begin(t);
	r = scan_of(t, dvd_stream(), LF_SCAN_INTENT_INSPECT);
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT(t, has_row(r, "Program stream"));
	DD_EXPECT(t, has_row(r, "Pack header"));
	DD_EXPECT(t, has_row(r, "System header"));
	DD_EXPECT(t, has_row(r, "Stream 0x1E0"));
	DD_EXPECT(t, has_row(r, "Private stream 1, substream 0x80"));
	DD_EXPECT_EQ_U64(t, 0, lf_media_scan_structure(scan(t, dvd_stream())).len);
	lft_end(t);
}

static const dd_test_case media_mpeg_cases[] = {
	{"media_ts_reads_h_264_and_aac_in_188_byte_packets", media_ts_reads_h_264_and_aac_in_188_byte_packets},
	{"media_ts_reads_192_byte_m2ts_packets_with_blu_ray_s_stream_types_and_the_avchd_camera_metadata",
     media_ts_reads_192_byte_m2ts_packets_with_blu_ray_s_stream_types_and_the_avchd_camera_metadata},
	{"media_ts_reads_dvb_s_204_byte_packets_and_a_capture_begun_partway_through_a_packet",
     media_ts_reads_dvb_s_204_byte_packets_and_a_capture_begun_partway_through_a_packet},
	{"media_ts_reads_the_avchd_date_s_zone_only_when_the_camera_states_one",
     media_ts_reads_the_avchd_date_s_zone_only_when_the_camera_states_one},
	{"media_ts_reads_mpeg_2_video_and_private_data_named_by_its_descriptors",
     media_ts_reads_mpeg_2_video_and_private_data_named_by_its_descriptors},
	{"media_ts_reads_hevc_mpeg_audio_s_layer_and_latm", media_ts_reads_hevc_mpeg_audio_s_layer_and_latm},
	{"media_ts_reads_a_vc_1_stream_s_sequence_header_and_entry_point",
     media_ts_reads_a_vc_1_stream_s_sequence_header_and_entry_point},
	{"media_ts_lists_blu_ray_truehd_s_ac_3_core_as_ffmpeg_does",
     media_ts_lists_blu_ray_truehd_s_ac_3_core_as_ffmpeg_does},
	{"media_ts_times_a_stream_across_the_33_bit_wrap", media_ts_times_a_stream_across_the_33_bit_wrap},
	{"media_ts_times_scrambled_payloads_by_the_pcr_across_its_wrap",
     media_ts_times_scrambled_payloads_by_the_pcr_across_its_wrap},
	{"media_ts_passes_over_damaged_tables_to_their_next_copy", media_ts_passes_over_damaged_tables_to_their_next_copy},
	{"media_ts_reads_the_first_program_or_the_one_a_recording_kept",
     media_ts_reads_the_first_program_or_the_one_a_recording_kept},
	{"media_ts_resynchronises_after_lost_and_damaged_packets", media_ts_resynchronises_after_lost_and_damaged_packets},
	{"media_ts_survives_every_cut_and_damage", media_ts_survives_every_cut_and_damage},
	{"media_ts_reads_a_large_stream_s_ends_and_nothing_between",
     media_ts_reads_a_large_stream_s_ends_and_nothing_between},
	{"media_ts_lists_its_packets_tables_and_streams_for_inspection",
     media_ts_lists_its_packets_tables_and_streams_for_inspection},
	{"media_ts_reads_pes_headers_in_both_forms_and_refuses_others",
     media_ts_reads_pes_headers_in_both_forms_and_refuses_others},
	{"media_ts_places_timestamps_across_the_wrap_as_ffmpeg_does",
     media_ts_places_timestamps_across_the_wrap_as_ffmpeg_does},
	{"media_ps_reads_a_dvd_s_mpeg_2_video_ac_3_lpcm_and_subpictures",
     media_ps_reads_a_dvd_s_mpeg_2_video_ac_3_lpcm_and_subpictures},
	{"media_ps_reads_an_mpeg_1_system_stream", media_ps_reads_an_mpeg_1_system_stream},
	{"media_ps_knows_h_264_by_its_content_or_by_the_stream_map",
     media_ps_knows_h_264_by_its_content_or_by_the_stream_map},
	{"media_ps_reads_private_stream_1_s_other_substreams", media_ps_reads_private_stream_1_s_other_substreams},
	{"media_ps_times_streams_without_timestamps_by_the_packs_clock",
     media_ps_times_streams_without_timestamps_by_the_packs_clock},
	{"media_ps_survives_every_cut_and_damage", media_ps_survives_every_cut_and_damage},
	{"media_ps_reads_a_large_stream_s_ends_and_nothing_between",
     media_ps_reads_a_large_stream_s_ends_and_nothing_between},
	{"media_ps_finds_a_vcd_s_audio_which_has_a_system_header_of_its_own",
     media_ps_finds_a_vcd_s_audio_which_has_a_system_header_of_its_own},
	{"media_ps_stops_once_it_has_the_streams_its_map_lists", media_ps_stops_once_it_has_the_streams_its_map_lists},
	{"media_ps_lists_its_packs_and_streams_for_inspection", media_ps_lists_its_packs_and_streams_for_inspection},
};

const dd_test_suite lf_media_mpeg_suite = {"media_mpeg", media_mpeg_cases,
                                           sizeof media_mpeg_cases / sizeof media_mpeg_cases[0]};
