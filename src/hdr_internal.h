// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the still decoders, the HDR conversions and the gain map arithmetic share for a picture of more than a
// byte a channel: rows of 16-bit RGBA written into the sink's format, rounded once; the mapping that shows a PQ or HLG
// still - an HDR photo from a phone or a camera - as the SDR picture an SDR display can show, by the rules Diffractor's
// HDR video follows; an HDR signal's light, relative to SDR white, and back; and the words the scanners' structure
// listings describe a picture's colour, light levels and gain map in.

#ifndef LF_HDR_INTERNAL_H
#define LF_HDR_INTERNAL_H

#include "lf_base.h"
#include "libfiles/decode.h"
#include "libfiles/pixels.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* What an SDR picture shows as white, in the light PQ and HLG describe. */
static const double LF_SDR_WHITE_NITS = 203.0;

enum
{
	/* The longest text the listings below write: a caller's buffer of this size holds any of them. */
	LF_HDR_TEXT_MAX = 128
};

/* Maximum, minimum and clamp by comparison alone. A comparison with a NaN is false, so max and min give their first
   argument and clamp gives v: the HDR and gain map arithmetic depends on this bit for bit. */
static inline double lf_max_d(double a, double b)
{
	return a < b ? b : a;
}

static inline double lf_min_d(double a, double b)
{
	return b < a ? b : a;
}

static inline double lf_clamp_d(double v, double lo, double hi)
{
	return v < lo ? lo : hi < v ? hi : v;
}

static inline float lf_min_f(float a, float b)
{
	return b < a ? b : a;
}

static inline float lf_clamp_f(float v, float lo, float hi)
{
	return v < lo ? lo : hi < v ? hi : v;
}

/* The HDR transfer an H.273 transfer-characteristics code point names: PQ (16) or HLG (18). False for any other
   code. */
bool lf_hdr_transfer_of(uint32_t transfer_characteristics, lf_hdr_transfer* out);

/* The H.273 transfer-characteristics code point of an HDR transfer. */
static inline uint32_t lf_code_point_of(lf_hdr_transfer transfer)
{
	return transfer == LF_HDR_TRANSFER_HLG ? 18u : 16u;
}

/* H.273's code points as the structure listings name them - "BT.2020 primaries", "PQ transfer (HDR)", "BT.2020
   non-constant luminance matrix" - and a code point they do not name by its number, so a listing says what a file holds
   even where it is unusual. Each writes its text into out, when out holds it (LF_HDR_TEXT_MAX bytes always do), and
   returns the text's length. */
size_t lf_colour_primaries_text(uint32_t code, dd_slice_u8 out);
size_t lf_transfer_text(uint32_t code, dd_slice_u8 out);
size_t lf_matrix_text(uint32_t code, dd_slice_u8 out);

/* Light in nits as the listings give it: whole nits from 10, three significant figures below. */
size_t lf_nits_text(double nits, dd_slice_u8 out);

/* A content light level as the listings give it: the brightest pixel's light and the brightest frame's average, either
   left out when unknown (0). */
size_t lf_light_level_text(double max_cll, double max_fall, dd_slice_u8 out);

/* A gain map's reach as the listings give it, from its alternate headroom, log2 of its peak over SDR white: "up to 7.37
   times SDR white (2.88 stops)". */
size_t lf_headroom_text(double log2_headroom, dd_slice_u8 out);

/* Linear RGB in these primaries to linear BT.709, adapted to D65 where the white differs - DCI-P3's - row major. */
void lf_to_bt709(const lf_chromaticities* primaries, double out[9]);

/* The inverse of a row-major 3 by 3 matrix. */
void lf_invert3(const double m[9], double out[9]);

/* sRGB's encoding of linear light, 0 to 1, and its decoding. */
double lf_srgb_encode(double linear);
double lf_srgb_decode(double encoded);

/* An HDR signal's light, relative to SDR white: PQ's absolute light over 203 nits, HLG's scene light, whose peak
   libfiles shows as white. Read from a table for each 16-bit signal, which lives in the arena the light was made in. */
typedef struct lf_hdr_light
{
	bool hlg;
	/* One entry for each 16-bit signal. */
	float* light;
} lf_hdr_light;

/* Makes the table for a transfer in arena. False when the arena refuses. */
bool lf_hdr_light_init(lf_hdr_light* light, lf_hdr_transfer transfer, dd_arena* arena);

static inline float lf_hdr_light_at(const lf_hdr_light* light, uint16_t signal)
{
	return light->light[signal];
}

/* The signal, 0 to 1, of light relative to SDR white, clamped to what the transfer codes: 10000 nits for PQ, the peak
   for HLG. */
double lf_hdr_light_signal(const lf_hdr_light* light, double value);

/* The most light the transfer codes, relative to SDR white. */
double lf_hdr_light_peak(const lf_hdr_light* light);

/* R'G'B' signal mapped to SDR R'G'B' for an sRGB display. PQ is absolute light: rolled off on luminance by BT.2390's
   EETF from the picture's peak into SDR white, 203 nits, where BT.2408 puts HDR reference white, leaving midtones
   untouched. HLG is relative: rendered by BT.2100's HLG EOTF for a display whose peak is SDR white, at a system gamma
   of 1.0, so the signal's peak lands on white. The wide gamut is taken into BT.709 colorimetrically, and a colour that
   falls outside it - past white or below black - is desaturated towards its luminance until it fits, which keeps its
   hue. Evaluated for every pixel, its transfers read from tables: a cube read trilinearly cannot follow the fit's turn
   towards white, and was tens of levels out on bright saturated colours. */
typedef struct lf_hdr_mapping
{
	bool hlg;
	float to_709[9];
	/* Light in nits for each 16-bit signal. */
	float* light;
	/* PQ's luminance gain, the EETF's output over its input, by the fourth root of the luminance's share of 10000
	   nits. */
	float* gain;
	size_t gain_count;
	/* sRGB's encoding by the square root of linear light. */
	float* encode;
	size_t encode_count;
} lf_hdr_mapping;

/* Makes the tables for a picture's description in arena. False when the arena refuses. */
bool lf_hdr_mapping_init(lf_hdr_mapping* mapping, const lf_hdr_description* source, dd_arena* arena);

/* One pixel of signal, each channel 0 to 1, to SDR, each channel 0 to 1, into out. */
void lf_hdr_mapping_map(const lf_hdr_mapping* mapping, float r, float g, float b, float out[3]);

/* The mapping without its tables, for a test to hold them to. */
void lf_hdr_mapping_evaluate(const lf_hdr_description* source, double r, double g, double b, double out[3]);

/* Rows of 16-bit RGBA - red first, each channel 0 to max_value, rows source_stride bytes apart - written as width by
   height pixels into out, in out's format: straight alpha where premultiplied, mapped to SDR where there is a mapping,
   and rounded once to the format's precision. The fourth channel of an opaque format is written full. mapping may be
   null. out may be larger than width by height; its format is BGRX8, BGRA8, RGBX16 or RGBA16, and a slice too small, or
   of another format, is left as it is. */
void lf_write_wide_rows(const uint8_t* source, size_t source_stride, uint32_t max_value, uint32_t width,
                        uint32_t height, bool premultiplied, const lf_hdr_mapping* mapping, dd_image_slice out);

/* The format a decoder of a picture this deep writes for these options: 16 bits a channel where the picture has more
   than eight and the caller takes them, or where it is HDR and the caller keeps its signal; else a byte. Alpha where
   the picture has it. */
dd_pixel_format lf_output_format(int32_t bits_per_channel, bool has_alpha, const lf_decode_options* options, bool hdr);

/* The two formats of a picture of more than a byte a channel, and the four-byte formats an HDR signal maps into. */
static inline bool lf_hdr_is_wide(dd_pixel_format format)
{
	return format == DD_PIXEL_RGBX16 || format == DD_PIXEL_RGBA16;
}

static inline bool lf_hdr_is_packed(dd_pixel_format format)
{
	return format == DD_PIXEL_BGRX8 || format == DD_PIXEL_BGRA8;
}

#ifdef __cplusplus
}
#endif

#endif
