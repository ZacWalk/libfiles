// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The HDR still mapping and the 16-bit row writer the still decoders share, an HDR signal's light and
// back, and the public conversions hdr.h declares for a picture's signal: shown as SDR, and given the edit its SDR
// rendition was given; hdr_internal.h has the rules. PQ's light and the BT.2390 roll-off are public, so an
// application's HDR video can show as a still from the same phone does.

#include "hdr_internal.h"
#include "libfiles/hdr.h"
#include "pixels_internal.h"
#include "result_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* SMPTE ST 2084's constants. */
static const double pq_m1 = 2610.0 / 16384.0;
static const double pq_m2 = 2523.0 / 4096.0 * 128.0;
static const double pq_c1 = 3424.0 / 4096.0;
static const double pq_c2 = 2413.0 / 4096.0 * 32.0;
static const double pq_c3 = 2392.0 / 4096.0 * 32.0;

static const double LF_HDR_DEFAULT_PQ_PEAK_NITS = 1000.0;
enum
{
	LF_HDR_GAIN_SIZE = 4096,
	LF_HDR_ENCODE_SIZE = 4096,
	LF_HDR_SIGNAL_COUNT = 65536
};

/* BT.2100's HLG constants, and its inverse OETF and OETF. */
static const double hlg_a = 0.17883277;
static const double hlg_b = 0.28466892;
static const double hlg_c = 0.55991073;

static double hlg_to_scene(double signal)
{
	const double e = lf_clamp_d(signal, 0.0, 1.0);
	return e <= 0.5 ? e * e / 3.0 : (exp((e - hlg_c) / hlg_a) + hlg_b) / 12.0;
}

static double hlg_from_scene(double light)
{
	const double e = lf_clamp_d(light, 0.0, 1.0);
	return e <= 1.0 / 12.0 ? sqrt(3.0 * e) : hlg_a * log(12.0 * e - hlg_b) + hlg_c;
}

double lf_pq_to_nits(double signal)
{
	const double p = pow(lf_clamp_d(signal, 0.0, 1.0), 1.0 / pq_m2);
	return 10000.0 * pow(lf_max_d(p - pq_c1, 0.0) / (pq_c2 - pq_c3 * p), 1.0 / pq_m1);
}

double lf_pq_from_nits(double nits)
{
	const double y = pow(lf_clamp_d(nits / 10000.0, 0.0, 1.0), pq_m1);
	return pow((pq_c1 + pq_c2 * y) / (1.0 + pq_c3 * y), pq_m2);
}

double lf_bt2390_eetf(double signal, double source_peak, double target_peak)
{
	double max_lum;
	double knee;
	double e;
	double t;
	double t2;
	double t3;
	double rolled;

	if (source_peak <= target_peak)
	{
		return lf_min_d(signal, target_peak);
	}

	max_lum = target_peak / source_peak;
	knee = 1.5 * max_lum - 0.5;
	e = lf_clamp_d(signal / source_peak, 0.0, 1.0);
	if (e < knee)
	{
		return e * source_peak;
	}

	t = (e - knee) / (1.0 - knee);
	t2 = t * t;
	t3 = t2 * t;
	rolled = (2.0 * t3 - 3.0 * t2 + 1.0) * knee + (t3 - 2.0 * t2 + t) * (1.0 - knee) + (-2.0 * t3 + 3.0 * t2) * max_lum;

	return rolled * source_peak;
}

bool lf_chromaticities_of(uint32_t colour_primaries, lf_chromaticities* out)
{
	lf_chromaticities c;

	switch (colour_primaries)
	{
	case 1: *out = lf_chromaticities_bt709(); return true;
	case 9:
		c.red_x = 0.708;
		c.red_y = 0.292;
		c.green_x = 0.170;
		c.green_y = 0.797;
		c.blue_x = 0.131;
		c.blue_y = 0.046;
		c.white_x = 0.3127;
		c.white_y = 0.3290;
		*out = c;
		return true;
	case 11:
		c.red_x = 0.680;
		c.red_y = 0.320;
		c.green_x = 0.265;
		c.green_y = 0.690;
		c.blue_x = 0.150;
		c.blue_y = 0.060;
		c.white_x = 0.314;
		c.white_y = 0.351;
		*out = c;
		return true;
	case 12:
		c.red_x = 0.680;
		c.red_y = 0.320;
		c.green_x = 0.265;
		c.green_y = 0.690;
		c.blue_x = 0.150;
		c.blue_y = 0.060;
		c.white_x = 0.3127;
		c.white_y = 0.3290;
		*out = c;
		return true;
	default: return false;
	}
}

double lf_hdr_description_peak_nits(const lf_hdr_description* hdr)
{
	if (hdr->max_cll > 0.0)
	{
		return hdr->max_cll;
	}
	if (hdr->has_mastering && hdr->mastering.max_luminance > 0.0)
	{
		return hdr->mastering.max_luminance;
	}
	if (hdr->intensity_target > 0.0 && hdr->intensity_target < 10000.0)
	{
		return hdr->intensity_target;
	}
	return 0.0;
}

/* ---- Matrices, row major ------------------------------------------------------------------------------------ */

static void matrix_multiply(const double a[9], const double b[9], double r[9])
{
	double t[9];
	size_t i;
	size_t j;
	size_t k;

	for (i = 0; i < 3; ++i)
	{
		for (j = 0; j < 3; ++j)
		{
			t[i * 3 + j] = 0;
			for (k = 0; k < 3; ++k)
			{
				t[i * 3 + j] += a[i * 3 + k] * b[k * 3 + j];
			}
		}
	}
	memcpy(r, t, sizeof t);
}

static void transform_vector(const double m[9], const double v[3], double out[3])
{
	const double r0 = m[0] * v[0] + m[1] * v[1] + m[2] * v[2];
	const double r1 = m[3] * v[0] + m[4] * v[1] + m[5] * v[2];
	const double r2 = m[6] * v[0] + m[7] * v[1] + m[8] * v[2];
	out[0] = r0;
	out[1] = r1;
	out[2] = r2;
}

static void xyz_of(double x, double y, double out[3])
{
	out[0] = x / y;
	out[1] = 1.0;
	out[2] = (1.0 - x - y) / y;
}

/* Linear RGB to XYZ, white at a luminance of 1. */
static void rgb_to_xyz(const lf_chromaticities* c, double out[9])
{
	double r[3];
	double g[3];
	double b[3];
	double primaries[9];
	double inverse[9];
	double white[3];
	double s[3];

	xyz_of(c->red_x, c->red_y, r);
	xyz_of(c->green_x, c->green_y, g);
	xyz_of(c->blue_x, c->blue_y, b);
	primaries[0] = r[0];
	primaries[1] = g[0];
	primaries[2] = b[0];
	primaries[3] = r[1];
	primaries[4] = g[1];
	primaries[5] = b[1];
	primaries[6] = r[2];
	primaries[7] = g[2];
	primaries[8] = b[2];
	lf_invert3(primaries, inverse);
	xyz_of(c->white_x, c->white_y, white);
	transform_vector(inverse, white, s);

	out[0] = r[0] * s[0];
	out[1] = g[0] * s[1];
	out[2] = b[0] * s[2];
	out[3] = r[1] * s[0];
	out[4] = g[1] * s[1];
	out[5] = b[1] * s[2];
	out[6] = r[2] * s[0];
	out[7] = g[2] * s[1];
	out[8] = b[2] * s[2];
}

/* Bradford's adaptation from one white to another, for primaries not on D65 - DCI-P3's. */
static void bradford(const lf_chromaticities* from, const lf_chromaticities* to, double out[9])
{
	static const double cone[9] = {0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};
	double inverse[9];
	double white_from[3];
	double white_to[3];
	double source[3];
	double target[3];
	double scale[9];
	double scaled[9];

	xyz_of(from->white_x, from->white_y, white_from);
	xyz_of(to->white_x, to->white_y, white_to);
	transform_vector(cone, white_from, source);
	transform_vector(cone, white_to, target);
	memset(scale, 0, sizeof scale);
	scale[0] = target[0] / source[0];
	scale[4] = target[1] / source[1];
	scale[8] = target[2] / source[2];

	lf_invert3(cone, inverse);
	matrix_multiply(scale, cone, scaled);
	matrix_multiply(inverse, scaled, out);
}

/* Linear RGB in these primaries to linear BT.709, adapted to D65 where the white differs - DCI-P3's - row major. */
void lf_to_bt709(const lf_chromaticities* primaries, double out[9])
{
	const lf_chromaticities bt709 = lf_chromaticities_bt709();
	double m[9];
	double bt709_xyz[9];
	double inverse[9];

	rgb_to_xyz(primaries, m);
	if (fabs(primaries->white_x - bt709.white_x) > 1e-4 || fabs(primaries->white_y - bt709.white_y) > 1e-4)
	{
		double adapt[9];
		bradford(primaries, &bt709, adapt);
		matrix_multiply(adapt, m, m);
	}
	rgb_to_xyz(&bt709, bt709_xyz);
	lf_invert3(bt709_xyz, inverse);
	matrix_multiply(inverse, m, out);
}

/* The inverse of a row-major 3 by 3 matrix. */
void lf_invert3(const double m[9], double out[9])
{
	const double c0 = m[4] * m[8] - m[5] * m[7];
	const double c1 = m[5] * m[6] - m[3] * m[8];
	const double c2 = m[3] * m[7] - m[4] * m[6];
	const double det = m[0] * c0 + m[1] * c1 + m[2] * c2;
	double r[9];
	double inv;

	if (fabs(det) < 1e-12)
	{
		static const double identity[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
		memcpy(out, identity, sizeof identity);
		return;
	}
	inv = 1.0 / det;
	r[0] = c0 * inv;
	r[1] = (m[2] * m[7] - m[1] * m[8]) * inv;
	r[2] = (m[1] * m[5] - m[2] * m[4]) * inv;
	r[3] = c1 * inv;
	r[4] = (m[0] * m[8] - m[2] * m[6]) * inv;
	r[5] = (m[2] * m[3] - m[0] * m[5]) * inv;
	r[6] = c2 * inv;
	r[7] = (m[1] * m[6] - m[0] * m[7]) * inv;
	r[8] = (m[0] * m[4] - m[1] * m[3]) * inv;
	memcpy(out, r, sizeof r);
}

double lf_srgb_encode(double linear)
{
	return linear <= 0.0031308 ? 12.92 * linear : 1.055 * pow(linear, 1.0 / 2.4) - 0.055;
}

double lf_srgb_decode(double encoded)
{
	return encoded <= 0.04045 ? encoded / 12.92 : pow((encoded + 0.055) / 1.055, 2.4);
}

bool lf_hdr_transfer_of(uint32_t transfer_characteristics, lf_hdr_transfer* out)
{
	if (transfer_characteristics == 16)
	{
		*out = LF_HDR_TRANSFER_PQ;
		return true;
	}
	if (transfer_characteristics == 18)
	{
		*out = LF_HDR_TRANSFER_HLG;
		return true;
	}
	return false;
}

/* ---- Text the listings give ---------------------------------------------------------------------------------- */

/* Copies text into out, as much as it holds, and returns the text's whole length. */
static size_t put_text(dd_slice_u8 out, dd_string text)
{
	const size_t take = text.len < out.len ? text.len : out.len;
	if (take != 0)
	{
		memcpy(out.p, text.p, take);
	}
	return text.len;
}

static size_t put_literal(dd_slice_u8 out, const char* text)
{
	return put_text(out, dd_string_cstr(text));
}

/* Nits as a listing gives them, into buf; the length written. Enough room for any double. */
static size_t nits_into(double nits, char* buf, size_t cap)
{
	const int n = nits >= 10.0 ? snprintf(buf, cap, "%.0f nits", nits) : snprintf(buf, cap, "%.3g nits", nits);
	return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

size_t lf_colour_primaries_text(uint32_t code, dd_slice_u8 out)
{
	switch (code)
	{
	case 1: return put_literal(out, "BT.709 primaries");
	case 2: return put_literal(out, "unspecified primaries");
	case 4: return put_literal(out, "BT.470 M primaries");
	case 5: return put_literal(out, "BT.601 625-line primaries");
	case 6: return put_literal(out, "BT.601 525-line primaries");
	case 7: return put_literal(out, "SMPTE 240M primaries");
	case 8: return put_literal(out, "film primaries");
	case 9: return put_literal(out, "BT.2020 primaries");
	case 10: return put_literal(out, "CIE XYZ");
	case 11: return put_literal(out, "DCI-P3 primaries");
	case 12: return put_literal(out, "Display P3 primaries");
	case 22: return put_literal(out, "EBU 3213 primaries");
	default:
	{
		char buf[64];
		const int n = snprintf(buf, sizeof buf, "primaries %" PRIu32, code);
		return put_text(out, lf_string_make((const uint8_t*)buf, (size_t)n));
	}
	}
}

size_t lf_transfer_text(uint32_t code, dd_slice_u8 out)
{
	switch (code)
	{
	case 1:
	case 6:
	case 14:
	case 15: return put_literal(out, "BT.709 transfer");
	case 2: return put_literal(out, "unspecified transfer");
	case 4: return put_literal(out, "gamma 2.2 transfer");
	case 5: return put_literal(out, "gamma 2.8 transfer");
	case 7: return put_literal(out, "SMPTE 240M transfer");
	case 8: return put_literal(out, "linear transfer");
	case 13: return put_literal(out, "sRGB transfer");
	case 16: return put_literal(out, "PQ transfer (HDR)");
	case 17: return put_literal(out, "DCI gamma 2.6 transfer");
	case 18: return put_literal(out, "HLG transfer (HDR)");
	default:
	{
		char buf[64];
		const int n = snprintf(buf, sizeof buf, "transfer %" PRIu32, code);
		return put_text(out, lf_string_make((const uint8_t*)buf, (size_t)n));
	}
	}
}

size_t lf_matrix_text(uint32_t code, dd_slice_u8 out)
{
	switch (code)
	{
	case 0: return put_literal(out, "identity matrix (RGB)");
	case 1: return put_literal(out, "BT.709 matrix");
	case 2: return put_literal(out, "unspecified matrix");
	case 4: return put_literal(out, "FCC matrix");
	case 5:
	case 6: return put_literal(out, "BT.601 matrix");
	case 7: return put_literal(out, "SMPTE 240M matrix");
	case 8: return put_literal(out, "YCgCo matrix");
	case 9: return put_literal(out, "BT.2020 non-constant luminance matrix");
	case 10: return put_literal(out, "BT.2020 constant luminance matrix");
	case 12: return put_literal(out, "chromaticity-derived non-constant luminance matrix");
	case 13: return put_literal(out, "chromaticity-derived constant luminance matrix");
	case 14: return put_literal(out, "ICtCp matrix");
	default:
	{
		char buf[64];
		const int n = snprintf(buf, sizeof buf, "matrix %" PRIu32, code);
		return put_text(out, lf_string_make((const uint8_t*)buf, (size_t)n));
	}
	}
}

size_t lf_nits_text(double nits, dd_slice_u8 out)
{
	char buf[512];
	const size_t n = nits_into(nits, buf, sizeof buf);
	return put_text(out, lf_string_make((const uint8_t*)buf, n));
}

size_t lf_light_level_text(double max_cll, double max_fall, dd_slice_u8 out)
{
	uint8_t text[1024];
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(text, sizeof text));
	char nits[512];
	size_t n;

	if (max_cll > 0)
	{
		n = nits_into(max_cll, nits, sizeof nits);
		lf_string_buf_add(&b, (dd_string)DD_STR("brightest pixel "));
		lf_string_buf_add(&b, lf_string_make((const uint8_t*)nits, n));
	}
	if (max_fall > 0)
	{
		n = nits_into(max_fall, nits, sizeof nits);
		if (b.len != 0)
		{
			lf_string_buf_add(&b, (dd_string)DD_STR(", "));
		}
		lf_string_buf_add(&b, (dd_string)DD_STR("brightest frame average "));
		lf_string_buf_add(&b, lf_string_make((const uint8_t*)nits, n));
	}
	if (b.len == 0)
	{
		return put_literal(out, "unknown");
	}
	return put_text(out, lf_string_buf_text(&b));
}

size_t lf_headroom_text(double log2_headroom, dd_slice_u8 out)
{
	char buf[512];
	const int n = snprintf(buf, sizeof buf, "up to %.3g times SDR white (%.2f stops)", exp2(log2_headroom),
	                       log2_headroom);
	return put_text(out, lf_string_make((const uint8_t*)buf, n > 0 && (size_t)n < sizeof buf ? (size_t)n : 0));
}

/* ---- The light and the mapping of a signal ------------------------------------------------------------------ */

static double hdr_light_signal_of(bool hlg, double light)
{
	return hlg ? hlg_from_scene(light) : lf_pq_from_nits(light * LF_SDR_WHITE_NITS);
}

bool lf_hdr_light_init(lf_hdr_light* light, lf_hdr_transfer transfer, dd_arena* arena)
{
	float* table;
	uint32_t i;

	light->hlg = transfer == LF_HDR_TRANSFER_HLG;
	table = (float*)dd_arena_array(arena, LF_HDR_SIGNAL_COUNT, sizeof(float), _Alignof(float));
	if (table == NULL)
	{
		return false;
	}

	for (i = 0; i < LF_HDR_SIGNAL_COUNT; ++i)
	{
		const double signal = i / 65535.0;
		table[i] = (float)(light->hlg ? hlg_to_scene(signal) : lf_pq_to_nits(signal) / LF_SDR_WHITE_NITS);
	}
	light->light = table;
	return true;
}

double lf_hdr_light_signal(const lf_hdr_light* light, double value)
{
	return hdr_light_signal_of(light->hlg, value);
}

double lf_hdr_light_peak(const lf_hdr_light* light)
{
	return light->hlg ? 1.0 : 10000.0 / LF_SDR_WHITE_NITS;
}

/* What a picture's description says its mapping works from: its matrix, transfer and peak. */
typedef struct mapping_constants
{
	double to_709[9];
	bool hlg;
	double source_peak;
	double target_peak;
} mapping_constants;

static void constants_of(const lf_hdr_description* source, mapping_constants* k)
{
	const double stated = lf_hdr_description_peak_nits(source);
	const double peak = stated > 0.0 ? lf_clamp_d(stated, LF_SDR_WHITE_NITS, 10000.0) : LF_HDR_DEFAULT_PQ_PEAK_NITS;

	lf_to_bt709(&source->primaries, k->to_709);
	k->hlg = source->transfer == LF_HDR_TRANSFER_HLG;
	k->source_peak = lf_pq_from_nits(peak);
	k->target_peak = lf_pq_from_nits(LF_SDR_WHITE_NITS);
}

/* R'G'B' signal mapped to SDR R'G'B', as lf_hdr_mapping_evaluate states it. */
static void evaluate_with(const mapping_constants* k, double r, double g, double b, double out[3])
{
	const double signal[3] = {r, g, b};
	double light[3];
	double rgb[3];
	double relative[3];
	double luminance;
	double mapped;
	double gain;
	double white;
	double fit = 1.0;
	size_t c;

	for (c = 0; c < 3; ++c)
	{
		light[c] = k->hlg ? hlg_to_scene(signal[c]) * LF_SDR_WHITE_NITS : lf_pq_to_nits(signal[c]);
	}

	transform_vector(k->to_709, light, rgb);
	luminance = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2];
	if (k->hlg || luminance <= 0.0)
	{
		mapped = lf_max_d(luminance, 0.0);
	}
	else
	{
		mapped = lf_pq_to_nits(lf_bt2390_eetf(lf_pq_from_nits(luminance), k->source_peak, k->target_peak));
	}
	gain = luminance > 0.0 ? mapped / luminance : 0.0;
	white = lf_clamp_d(mapped / LF_SDR_WHITE_NITS, 0.0, 1.0);

	for (c = 0; c < 3; ++c)
	{
		relative[c] = rgb[c] * gain / LF_SDR_WHITE_NITS;
		if (relative[c] > 1.0)
		{
			fit = lf_min_d(fit, (1.0 - white) / (relative[c] - white));
		}
		else if (relative[c] < 0.0)
		{
			fit = lf_min_d(fit, white / (white - relative[c]));
		}
	}

	for (c = 0; c < 3; ++c)
	{
		out[c] = lf_srgb_encode(lf_clamp_d(white + (relative[c] - white) * fit, 0.0, 1.0));
	}
}

void lf_hdr_mapping_evaluate(const lf_hdr_description* source, double r, double g, double b, double out[3])
{
	mapping_constants k;
	constants_of(source, &k);
	evaluate_with(&k, r, g, b, out);
}

bool lf_hdr_mapping_init(lf_hdr_mapping* mapping, const lf_hdr_description* source, dd_arena* arena)
{
	mapping_constants k;
	float* light;
	float* gain = NULL;
	float* encode;
	uint32_t i;

	constants_of(source, &k);
	mapping->hlg = k.hlg;
	for (i = 0; i < 9; ++i)
	{
		mapping->to_709[i] = (float)k.to_709[i];
	}

	light = (float*)dd_arena_array(arena, LF_HDR_SIGNAL_COUNT, sizeof(float), _Alignof(float));
	if (light == NULL)
	{
		return false;
	}
	for (i = 0; i < LF_HDR_SIGNAL_COUNT; ++i)
	{
		const double signal = i / 65535.0;
		light[i] = (float)(k.hlg ? hlg_to_scene(signal) * LF_SDR_WHITE_NITS : lf_pq_to_nits(signal));
	}
	mapping->light = light;

	mapping->gain = NULL;
	mapping->gain_count = 0;
	if (!k.hlg)
	{
		gain = (float*)dd_arena_array(arena, LF_HDR_GAIN_SIZE, sizeof(float), _Alignof(float));
		if (gain == NULL)
		{
			return false;
		}
		for (i = 0; i < LF_HDR_GAIN_SIZE; ++i)
		{
			const double root = i / (LF_HDR_GAIN_SIZE - 1.0);
			const double nits = 10000.0 * root * root * root * root;
			gain[i] = nits > 0.0
			              ? (float)(lf_pq_to_nits(lf_bt2390_eetf(lf_pq_from_nits(nits), k.source_peak, k.target_peak)) /
			                        nits)
			              : 1.0f;
		}
		mapping->gain = gain;
		mapping->gain_count = LF_HDR_GAIN_SIZE;
	}

	encode = (float*)dd_arena_array(arena, LF_HDR_ENCODE_SIZE, sizeof(float), _Alignof(float));
	if (encode == NULL)
	{
		return false;
	}
	for (i = 0; i < LF_HDR_ENCODE_SIZE; ++i)
	{
		const double root = i / (LF_HDR_ENCODE_SIZE - 1.0);
		encode[i] = (float)lf_srgb_encode(root * root);
	}
	mapping->encode = encode;
	mapping->encode_count = LF_HDR_ENCODE_SIZE;
	return true;
}

/* A table read between its entries, at a position from 0 to 1. */
static float table_read(const float* table, size_t count, float position)
{
	const float at = lf_clamp_f(position, 0.0f, 1.0f) * (float)(count - 1);
	const size_t index = (size_t)at < count - 2 ? (size_t)at : count - 2;
	return table[index] + (table[index + 1] - table[index]) * (at - (float)index);
}

/* A channel's linear light, read from its 16-bit signal's table. */
static float mapping_light(const lf_hdr_mapping* mapping, float v)
{
	return mapping->light[(size_t)(lf_clamp_f(v, 0.0f, 1.0f) * 65535.0f + 0.5f)];
}

void lf_hdr_mapping_map(const lf_hdr_mapping* mapping, float r, float g, float b, float out[3])
{
	const float linear[3] = {mapping_light(mapping, r), mapping_light(mapping, g), mapping_light(mapping, b)};
	float rgb[3];
	float relative[3];
	float luminance;
	float gain;
	float white;
	float fit = 1.0f;
	size_t c;

	for (c = 0; c < 3; ++c)
	{
		rgb[c] = mapping->to_709[c * 3] * linear[0] + mapping->to_709[c * 3 + 1] * linear[1] +
		         mapping->to_709[c * 3 + 2] * linear[2];
	}

	luminance = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
	if (luminance <= 0.0f)
	{
		out[0] = 0.0f;
		out[1] = 0.0f;
		out[2] = 0.0f;
		return;
	}

	gain = mapping->hlg
	           ? 1.0f
	           : table_read(mapping->gain, mapping->gain_count, sqrtf(sqrtf(lf_min_f(luminance / 10000.0f, 1.0f))));
	white = lf_clamp_f(luminance * gain / (float)LF_SDR_WHITE_NITS, 0.0f, 1.0f);

	for (c = 0; c < 3; ++c)
	{
		relative[c] = rgb[c] * gain / (float)LF_SDR_WHITE_NITS;
		if (relative[c] > 1.0f)
		{
			fit = lf_min_f(fit, (1.0f - white) / (relative[c] - white));
		}
		else if (relative[c] < 0.0f)
		{
			fit = lf_min_f(fit, white / (white - relative[c]));
		}
	}

	for (c = 0; c < 3; ++c)
	{
		out[c] = table_read(mapping->encode, mapping->encode_count,
		                    sqrtf(lf_clamp_f(white + (relative[c] - white) * fit, 0.0f, 1.0f)));
	}
}

/* ---- Writing rows --------------------------------------------------------------------------------------------- */

/* A view of pixels a 16-bit or packed format, of the size given. */
static bool covers(const dd_image_view* v, int32_t width, int32_t height)
{
	return lf_image_view_valid(v) && v->width == width && v->height == height &&
	       (lf_hdr_is_wide(v->format) || lf_hdr_is_packed(v->format));
}

/* A pixel's red, green and blue, each 0 to 1, from bytes blue first or sixteen bits red first. */
static void read_rgb(const dd_image_view* v, uint32_t x, uint32_t y, float out[3])
{
	const uint8_t* const row = lf_row_of(v, y);

	if (lf_hdr_is_wide(v->format))
	{
		const uint16_t* const p = (const uint16_t*)row + (size_t)x * 4;
		out[0] = p[0] / 65535.0f;
		out[1] = p[1] / 65535.0f;
		out[2] = p[2] / 65535.0f;
		return;
	}

	{
		const uint8_t* const p = row + (size_t)x * 4;
		out[0] = p[2] / 255.0f;
		out[1] = p[1] / 255.0f;
		out[2] = p[0] / 255.0f;
	}
}

static uint16_t to_16(float v)
{
	return (uint16_t)(lf_clamp_f(v, 0.0f, 1.0f) * 65535.0f + 0.5f);
}

static uint8_t to_8(float v)
{
	return (uint8_t)(lf_clamp_f(v, 0.0f, 1.0f) * 255.0f + 0.5f);
}

/* Whether out holds width by height pixels of a format the wide rows are written in. */
static bool slice_holds(dd_image_slice out, uint32_t width, uint32_t height)
{
	const size_t bytes = lf_hdr_is_wide(out.format) ? 8u : 4u;
	return out.pixels != NULL && (lf_hdr_is_wide(out.format) || lf_hdr_is_packed(out.format)) && out.width >= 0 &&
	       out.height >= 0 && (uint32_t)out.width >= width && (uint32_t)out.height >= height && out.stride > 0 &&
	       (size_t)out.stride / bytes >= (size_t)width;
}

void lf_write_wide_rows(const uint8_t* source, size_t source_stride, uint32_t max_value, uint32_t width,
                        uint32_t height, bool premultiplied, const lf_hdr_mapping* mapping, dd_image_slice out)
{
	const float scale = 1.0f / (float)(max_value > 1u ? max_value : 1u);
	const dd_pixel_format format = out.format;
	const bool wide = lf_hdr_is_wide(format);
	const bool opaque = format == DD_PIXEL_RGBX16 || format == DD_PIXEL_BGRX8;
	uint32_t y;

	if (!slice_holds(out, width, height))
	{
		return;
	}
	for (y = 0; y < height; ++y)
	{
		const uint16_t* src = (const uint16_t*)(source + source_stride * y);
		uint8_t* const row = out.pixels + (size_t)out.stride * y;
		uint32_t x;

		for (x = 0; x < width; ++x, src += 4)
		{
			float r = src[0] * scale;
			float g = src[1] * scale;
			float b = src[2] * scale;
			const float a = src[3] * scale;

			if (premultiplied)
			{
				if (a > 0.0f)
				{
					r = lf_min_f(r / a, 1.0f);
					g = lf_min_f(g / a, 1.0f);
					b = lf_min_f(b / a, 1.0f);
				}
				else
				{
					r = 0.0f;
					g = 0.0f;
					b = 0.0f;
				}
			}

			if (mapping != NULL)
			{
				float mapped[3];
				lf_hdr_mapping_map(mapping, r, g, b, mapped);
				r = mapped[0];
				g = mapped[1];
				b = mapped[2];
			}

			if (wide)
			{
				uint16_t* const px = (uint16_t*)row + (size_t)x * 4;
				px[0] = to_16(r);
				px[1] = to_16(g);
				px[2] = to_16(b);
				px[3] = opaque ? 0xffffu : to_16(a);
			}
			else
			{
				uint8_t* const px = row + (size_t)x * 4;
				px[0] = to_8(b);
				px[1] = to_8(g);
				px[2] = to_8(r);
				px[3] = opaque ? 0xffu : to_8(a);
			}
		}
	}
}

dd_pixel_format lf_output_format(int32_t bits_per_channel, bool has_alpha, const lf_decode_options* options, bool hdr)
{
	const bool allow_16bit = options != NULL && options->allow_16bit;
	const bool keep_hdr = options != NULL && options->keep_hdr;

	if ((bits_per_channel > 8 && allow_16bit) || (hdr && keep_hdr))
	{
		return has_alpha ? DD_PIXEL_RGBA16 : DD_PIXEL_RGBX16;
	}
	return has_alpha ? DD_PIXEL_BGRA8 : DD_PIXEL_BGRX8;
}

/* ---- Public conversions --------------------------------------------------------------------------------------- */

dd_status lf_map_hdr_to_sdr(const dd_image_view* signal, const lf_hdr_description* hdr, dd_arena* scratch,
                            dd_image_slice out, dd_error* error)
{
	dd_arena_mark mark;
	lf_hdr_mapping mapping;

	if (signal == NULL || hdr == NULL || scratch == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the signal, its description and scratch are required");
	}
	if (!lf_hdr_is_wide(signal->format) || (!lf_hdr_is_wide(out.format) && !lf_hdr_is_packed(out.format)))
	{
		return lf_fail(error, DD_UNSUPPORTED,
		               "an HDR signal is rgbx16 or rgba16, mapped to bgrx8, bgra8, rgbx16 or rgba16");
	}
	if (!lf_image_view_valid(signal) || out.width != signal->width || out.height != signal->height ||
	    !slice_holds(out, (uint32_t)signal->width, (uint32_t)signal->height))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT,
		               "the signal or the memory for its rendition does not hold the picture");
	}

	mark = dd_arena_save(scratch);
	if (!lf_hdr_mapping_init(&mapping, hdr, scratch))
	{
		const dd_status refused = lf_arena_status(scratch);
		dd_arena_restore(scratch, mark);
		return lf_fail(error, refused, "the mapping's tables would not fit in scratch");
	}

	lf_write_wide_rows(signal->pixels, (size_t)signal->stride, 65535, (uint32_t)signal->width, (uint32_t)signal->height,
	                   false, &mapping, out);
	dd_arena_restore(scratch, mark);
	return DD_OK;
}

/* One pixel's linear light in BT.709's primaries, from its rendition's sRGB-encoded channels. */
static void linear_of(const dd_image_view* v, uint32_t x, uint32_t y, const float* decode_16, const double to_linear[9],
                      double out[3])
{
	float encoded[3];
	double rgb[3];
	size_t c;

	read_rgb(v, x, y, encoded);
	for (c = 0; c < 3; ++c)
	{
		rgb[c] = decode_16[(size_t)(lf_clamp_f(encoded[c], 0.0f, 1.0f) * 65535.0f + 0.5f)];
	}

	transform_vector(to_linear, rgb, out);
}

dd_status lf_carry_sdr_edit(const dd_image_view* signal, const lf_hdr_description* hdr, const dd_image_view* before,
                            const dd_image_view* after, dd_arena* scratch, dd_image_slice out, dd_error* error)
{
	dd_arena_mark mark;
	lf_hdr_light light;
	double from_709[9];
	double to_709[9];
	float* decode_16;
	double peak;
	int32_t width;
	int32_t height;
	uint32_t y;
	uint32_t x;
	uint32_t c;
	const double offset = 1.0 / 64.0;

	if (signal == NULL || hdr == NULL || before == NULL || after == NULL || scratch == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT,
		               "the signal, its renditions, its description and scratch are required");
	}
	if (!lf_hdr_is_wide(signal->format))
	{
		return lf_fail(error, DD_UNSUPPORTED, "an HDR signal is rgbx16 or rgba16");
	}

	width = signal->width;
	height = signal->height;
	if (!covers(signal, width, height) || !covers(before, width, height) || !covers(after, width, height) ||
	    out.format != signal->format || out.width != width || out.height != height ||
	    !slice_holds(out, (uint32_t)width, (uint32_t)height))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT,
		               "the signal, its renditions and the memory for the edit are not one size");
	}

	/* The renditions are BT.709 and sRGB-encoded; the gain each channel takes is worked out in the signal's own
	   primaries, where the picture's colours outside BT.709 still are. */
	lf_to_bt709(&hdr->primaries, to_709);
	lf_invert3(to_709, from_709);

	mark = dd_arena_save(scratch);
	if (!lf_hdr_light_init(&light, (lf_hdr_transfer)hdr->transfer, scratch))
	{
		const dd_status refused = lf_arena_status(scratch);
		dd_arena_restore(scratch, mark);
		return lf_fail(error, refused, "the edit's tables would not fit in scratch");
	}
	peak = lf_hdr_light_peak(&light);

	decode_16 = (float*)dd_arena_array(scratch, LF_HDR_SIGNAL_COUNT, sizeof(float), _Alignof(float));
	if (decode_16 == NULL)
	{
		const dd_status refused = lf_arena_status(scratch);
		dd_arena_restore(scratch, mark);
		return lf_fail(error, refused, "the edit's tables would not fit in scratch");
	}
	for (c = 0; c < LF_HDR_SIGNAL_COUNT; ++c)
	{
		decode_16[c] = (float)lf_srgb_decode(c / 65535.0);
	}

	for (y = 0; y < (uint32_t)height; ++y)
	{
		const uint16_t* const src = (const uint16_t*)lf_row_of(signal, y);
		uint16_t* const dst = (uint16_t*)(out.pixels + (size_t)out.stride * (size_t)y);

		for (x = 0; x < (uint32_t)width; ++x)
		{
			const uint16_t* const s = src + (size_t)x * 4;
			uint16_t* const d = dst + (size_t)x * 4;
			double was[3];
			double now[3];

			linear_of(before, x, y, decode_16, from_709, was);
			linear_of(after, x, y, decode_16, from_709, now);

			for (c = 0; c < 3; ++c)
			{
				/* What the edit left alone keeps its signal exactly, rather than whatever a round trip through
				   the transfer gives back. */
				if (fabs(now[c] - was[c]) < 1e-9)
				{
					d[c] = s[c];
					continue;
				}

				{
					const double l = (double)lf_hdr_light_at(&light, s[c]);
					const double edited = (lf_max_d(now[c], 0.0) + offset) * (l + offset) /
					                          (lf_max_d(was[c], 0.0) + offset) -
					                      offset;
					d[c] = (uint16_t)(lf_clamp_d(lf_hdr_light_signal(&light, lf_clamp_d(edited, 0.0, peak)), 0.0, 1.0) *
					                      65535.0 +
					                  0.5);
				}
			}

			d[3] = signal->format == DD_PIXEL_RGBA16 ? s[3] : (uint16_t)0xffff;
		}
	}

	dd_arena_restore(scratch, mark);
	return DD_OK;
}
