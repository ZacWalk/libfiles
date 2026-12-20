// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: HDR: PQ's transfer and BT.2390's roll-off, ISO 21496-1 gain map metadata written into a buffer - sized
// first, too small for it, the values it cannot hold - and read back, Apple's gain maps converted, and the headroom
// Apple's XMP states.

#include "lf_test_support.h"

#include "hdr_internal.h"
#include "libfiles/decode.h"
#include "libfiles/hdr.h"

#include <math.h>
#include <string.h>

static void pq_transfer(dd_test* t)
{
	DD_EXPECT_NEAR(t, 10000.0, lf_pq_to_nits(1.0), 1e-6);
	DD_EXPECT_NEAR(t, 0.0, lf_pq_to_nits(0.0), 1e-9);
	DD_EXPECT_NEAR(t, 203.0, lf_pq_to_nits(lf_pq_from_nits(203.0)), 1e-6);
	DD_EXPECT_NEAR(t, 0.58, lf_pq_from_nits(203.0), 0.01);
}

static void bt2390_rolls_off(dd_test* t)
{
	const double peak = lf_pq_from_nits(4000.0);
	const double target = lf_pq_from_nits(1000.0);
	const double low = lf_pq_from_nits(100.0);

	/* The peaks are signals too. Below the knee a signal passes untouched; above it, it rolls into the target's
	   peak. */
	DD_EXPECT_NEAR(t, low, lf_bt2390_eetf(low, peak, target), 1e-6);
	DD_EXPECT(t, lf_bt2390_eetf(peak, peak, target) <= target + 1e-9);
	DD_EXPECT(t, lf_bt2390_eetf(peak, peak, target) > lf_bt2390_eetf(lf_pq_from_nits(2000.0), peak, target));
}

static lf_gain_map_metadata sample_metadata(void)
{
	lf_gain_map_metadata m = lf_gain_map_metadata_default();
	int c;
	m.base_headroom = 0.0;
	m.alternate_headroom = 2.5;
	for (c = 0; c < 3; ++c)
	{
		m.gain_min[c] = 0.0;
		m.gain_max[c] = 2.5;
		m.gamma[c] = 1.0;
		m.base_offset[c] = 1.0 / 64.0;
		m.alternate_offset[c] = 1.0 / 64.0;
	}
	return m;
}

static void gain_map_metadata_round_trip(dd_test* t)
{
	const lf_gain_map_metadata m = sample_metadata();
	uint8_t out[LF_GAIN_MAP_METADATA_MAX];
	size_t size = 0;
	lf_gain_map_metadata back;
	int c;

	/* An empty out sizes it. */
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_write_gain_map_metadata(&m, dd_slice_u8_make(NULL, 0), &size, NULL));
	DD_EXPECT(t, size > 5 && size <= LF_GAIN_MAP_METADATA_MAX);
	if (DD_EXPECT_OK(t, lf_write_gain_map_metadata(&m, dd_slice_u8_make(out, sizeof out), &size, NULL)) &&
	    DD_EXPECT(t, lf_read_gain_map_metadata(dd_view_u8_make(out, size), &back)))
	{
		DD_EXPECT_NEAR(t, 2.5, back.alternate_headroom, 1e-6);
		DD_EXPECT_NEAR(t, 0.0, back.base_headroom, 1e-6);
		for (c = 0; c < 3; ++c)
		{
			DD_EXPECT_NEAR(t, 2.5, back.gain_max[c], 1e-6);
			DD_EXPECT_NEAR(t, 1.0, back.gamma[c], 1e-6);
			DD_EXPECT_NEAR(t, 1.0 / 64.0, back.base_offset[c], 1e-6);
		}
		/* Cut short, it does not read. */
		DD_EXPECT(t, !lf_read_gain_map_metadata(dd_view_u8_make(out, size - 1), &back));
	}
}

static void gain_map_metadata_refusals(dd_test* t)
{
	lf_gain_map_metadata m = sample_metadata();
	uint8_t out[LF_GAIN_MAP_METADATA_MAX];
	size_t size = 0;

	m.gamma[1] = 0.0;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 lf_write_gain_map_metadata(&m, dd_slice_u8_make(out, sizeof out), &size, NULL));
	m = sample_metadata();
	m.base_headroom = -1.0;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 lf_write_gain_map_metadata(&m, dd_slice_u8_make(out, sizeof out), &size, NULL));
	m = sample_metadata();
	m.gain_max[0] = 1e12;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 lf_write_gain_map_metadata(&m, dd_slice_u8_make(out, sizeof out), &size, NULL));
}

static void apple_gain_map_converted(dd_test* t)
{
	uint8_t pixels[4 * 2];
	dd_image_slice slice;
	lf_gain_map_metadata m;

	memset(pixels, 0, sizeof pixels);
	pixels[0] = 255;
	pixels[1] = 255;
	pixels[2] = 255;
	memset(&slice, 0, sizeof slice);
	slice.pixels = pixels;
	slice.stride = 8;
	slice.width = 2;
	slice.height = 1;
	slice.format = DD_PIXEL_BGRX8;
	m = lf_convert_apple_gain_map(slice, 4.0);
	DD_EXPECT_NEAR(t, 2.0, m.alternate_headroom, 1e-6);
	/* The brightest value multiplies by the headroom: all the map's range. */
	DD_EXPECT_EQ_U64(t, 255, pixels[0]);
	DD_EXPECT_EQ_U64(t, 0, pixels[4]);

	/* A headroom of 1 brightens nothing. */
	pixels[0] = 200;
	(void)lf_convert_apple_gain_map(slice, 1.0);
	DD_EXPECT_EQ_U64(t, 0, pixels[0]);
}

static void apple_headroom_from_xmp(dd_test* t)
{
	lft_buf xmp;
	dd_arena scratch;
	double headroom = 0.0;

	lft_buf_init(&xmp, t->alloc);
	lft_xmp_packet(&xmp,
	               "xmlns:HDRGainMap=\"http://ns.apple.com/HDRGainMap/1.0/\" HDRGainMap:HDRGainMapHeadroom=\"3.5\"",
	               "");
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &xmp))
	{
		DD_EXPECT(t, lf_apple_gain_map_headroom(lft_buf_view(&xmp), dd_view_u8_make(NULL, 0), &scratch, &headroom));
		DD_EXPECT_NEAR(t, 3.5, headroom, 1e-9);
		DD_EXPECT_EQ_U64(t, 0, scratch.used);
		/* Neither a packet nor a maker note says. */
		DD_EXPECT(t,
		          !lf_apple_gain_map_headroom(dd_view_u8_make(NULL, 0), dd_view_u8_make(NULL, 0), &scratch, &headroom));
	}
	dd_arena_free(&scratch);
	lft_buf_free(&xmp);
}

/* ---- Mappings over whole pictures, and gain maps ----------------------------------------------------------------- */

static const lf_hdr_transfer both_transfers[2] = {LF_HDR_TRANSFER_PQ, LF_HDR_TRANSFER_HLG};

static lf_hdr_description bt2100(dd_test* t, lf_hdr_transfer transfer, double peak)
{
	lf_hdr_description source;
	memset(&source, 0, sizeof source);
	source.transfer = (uint32_t)transfer;
	/* Code point 9, BT.2020, which a description defaults to: a zeroed record would say unspecified. */
	source.colour_primaries = 9;
	DD_EXPECT(t, lf_chromaticities_of(9, &source.primaries));
	source.max_cll = peak;
	return source;
}

typedef struct rgb_d
{
	double c[3];
} rgb_d;

static rgb_d evaluate(const lf_hdr_description* source, double r, double g, double b)
{
	rgb_d out;
	lf_hdr_mapping_evaluate(source, r, g, b, out.c);
	return out;
}

/* One channel of what the mapping makes of a colour. */
static double evaluate_channel(const lf_hdr_description* source, double r, double g, double b, size_t channel)
{
	const rgb_d out = evaluate(source, r, g, b);
	return out.c[channel];
}

static double pq_signal(double nits)
{
	const double y = pow(nits / 10000.0, 2610.0 / 16384.0);
	return pow((3424.0 / 4096.0 + 2413.0 / 128.0 * y) / (1.0 + 2392.0 / 128.0 * y), 2523.0 / 32.0);
}

static double pq_nits(double signal)
{
	const double p = pow(signal, 32.0 / 2523.0);
	return 10000.0 * pow(fmax(p - 3424.0 / 4096.0, 0.0) / (2413.0 / 128.0 - 2392.0 / 128.0 * p), 16384.0 / 2610.0);
}

static double srgb(double linear)
{
	return linear <= 0.0031308 ? 12.92 * linear : 1.055 * pow(linear, 1.0 / 2.4) - 0.055;
}

static double srgb_linear(double encoded)
{
	return encoded <= 0.04045 ? encoded / 12.92 : pow((encoded + 0.055) / 1.055, 2.4);
}

static uint16_t round16(double v)
{
	return (uint16_t)floor(v + 0.5);
}

/* Sixteen-bit pixels, red first, the fourth channel full, in the test's arena. */
typedef struct signal_picture
{
	uint32_t width;
	uint32_t height;
	dd_slice_u8 bytes;
} signal_picture;

static signal_picture picture_make(uint32_t width, uint32_t height)
{
	signal_picture p;
	p.width = width;
	p.height = height;
	p.bytes = dd_arena_bytes(lft_arena(), (size_t)width * height * 8);
	return p;
}

static signal_picture picture_copy(const signal_picture* from)
{
	signal_picture p = *from;
	p.bytes = lft_dup(lft_view(from->bytes));
	return p;
}

static uint16_t sample_at(const signal_picture* p, uint32_t x, uint32_t y, uint32_t c)
{
	const size_t at = (((size_t)y * p->width + x) * 4 + c) * 2;
	uint16_t v = 0;
	if (at + 2 <= p->bytes.len)
	{
		memcpy(&v, p->bytes.p + at, 2);
	}
	return v;
}

static void set_sample(signal_picture* p, uint32_t x, uint32_t y, uint32_t c, uint16_t v)
{
	const size_t at = (((size_t)y * p->width + x) * 4 + c) * 2;
	if (at + 2 <= p->bytes.len)
	{
		memcpy(p->bytes.p + at, &v, 2);
	}
}

static dd_image_view picture_view(const signal_picture* p)
{
	return lft_view_of(p->bytes.p, (size_t)p->width * 8, p->width, p->height, DD_PIXEL_RGBX16, DD_ORIENTATION_TOP_LEFT);
}

static dd_image_slice slice_of(uint8_t* pixels, uint32_t width, uint32_t height, size_t stride, dd_pixel_format format)
{
	dd_image_slice s;
	memset(&s, 0, sizeof s);
	s.pixels = pixels;
	s.stride = (ptrdiff_t)stride;
	s.width = (int32_t)width;
	s.height = (int32_t)height;
	s.format = format;
	return s;
}

static dd_image_slice picture_slice(signal_picture* p)
{
	return slice_of(p->bytes.p, p->width, p->height, (size_t)p->width * 8, DD_PIXEL_RGBX16);
}

static signal_picture greys(const double* nits, size_t count)
{
	signal_picture p = picture_make((uint32_t)count, 1);
	uint32_t i;
	for (i = 0; i < (uint32_t)count; ++i)
	{
		const uint16_t v = round16(pq_signal(nits[i]) * 65535.0);
		set_sample(&p, i, 0, 0, v);
		set_sample(&p, i, 0, 1, v);
		set_sample(&p, i, 0, 2, v);
		set_sample(&p, i, 0, 3, 0xFFFF);
	}
	return p;
}

static signal_picture rendition(dd_test* t, const signal_picture* signal, const lf_hdr_description* hdr)
{
	signal_picture sdr = picture_make(signal->width, signal->height);
	const dd_image_view view = picture_view(signal);
	DD_EXPECT_OK(t, lf_map_hdr_to_sdr(&view, hdr, lft_scratch(), picture_slice(&sdr), NULL));
	return sdr;
}

/* The bytes the metadata writes as, empty where it cannot be written. */
static dd_view_u8 write_metadata(const lf_gain_map_metadata* metadata)
{
	uint8_t out[LF_GAIN_MAP_METADATA_MAX];
	size_t size = 0;
	if (lf_write_gain_map_metadata(metadata, dd_slice_u8_make(out, sizeof out), &size, NULL) != DD_OK)
	{
		return dd_view_u8_make(NULL, 0);
	}
	return lft_bytes(out, size);
}

/* The metadata the bytes hold; false where they are cut short, malformed or newer. */
static bool read_metadata(dd_view_u8 data, lf_gain_map_metadata* out)
{
	memset(out, 0, sizeof *out);
	return lf_read_gain_map_metadata(data, out);
}

static bool same3(const double x[3], const double y[3])
{
	return x[0] == y[0] && x[1] == y[1] && x[2] == y[2];
}

/* Every field of two metadata records alike. */
static bool same_metadata(const lf_gain_map_metadata* a, const lf_gain_map_metadata* b)
{
	return a->base_headroom == b->base_headroom && a->alternate_headroom == b->alternate_headroom &&
	       same3(a->gain_min, b->gain_min) && same3(a->gain_max, b->gain_max) && same3(a->gamma, b->gamma) &&
	       same3(a->base_offset, b->base_offset) && same3(a->alternate_offset, b->alternate_offset) &&
	       (a->use_base_colour_space != 0) == (b->use_base_colour_space != 0);
}

/* A gain map as the test reads it: its size, its BGRX8 pixels and its metadata. Empty where the map is refused. */
typedef struct made_gain_map
{
	uint32_t width;
	uint32_t height;
	dd_view_u8 pixels;
	lf_gain_map_metadata metadata;
} made_gain_map;

static made_gain_map make_gain_map(const dd_image_view* signal, const lf_hdr_description* hdr,
                                   const dd_image_view* base, uint32_t scale)
{
	made_gain_map made;
	made_gain_map none;
	dd_slice_u8 pixels;

	memset(&none, 0, sizeof none);
	none.metadata = lf_gain_map_metadata_default();
	made = none;
	if (lf_make_gain_map_size(signal, base, scale, &made.width, &made.height) != DD_OK)
	{
		return none;
	}
	pixels = dd_arena_bytes(lft_arena(), (size_t)made.width * 4 * made.height);
	if (lf_make_gain_map(signal, hdr, base, scale, lft_scratch(),
	                     slice_of(pixels.p, made.width, made.height, (size_t)made.width * 4, DD_PIXEL_BGRX8),
	                     &made.metadata, NULL) != DD_OK)
	{
		return none;
	}
	made.pixels = lft_view(pixels);
	return made;
}

/* The index of the first of the largest of three. */
static size_t strongest_of(const double v[3])
{
	size_t best = 0;
	size_t i;
	for (i = 1; i < 3; ++i)
	{
		if (v[i] > v[best])
		{
			best = i;
		}
	}
	return best;
}

static double pq_grey_at(const lf_hdr_description* source, double nits)
{
	const double s = pq_signal(nits);
	return evaluate_channel(source, s, s, s, 1);
}

static void the_hdr_mapping_s_tables_stay_within_a_level_of_the_mapping(dd_test* t)
{
	size_t k;

	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		const lf_hdr_description source = bt2100(t, both_transfers[k], 4000.0);
		lf_hdr_mapping mapping;
		double worst = 0.0;
		int r;
		int g;
		int b;
		int c;

		memset(&mapping, 0, sizeof mapping);
		if (!DD_EXPECT(t, lf_hdr_mapping_init(&mapping, &source, lft_arena())))
		{
			continue;
		}
		for (r = 0; r <= 40; ++r)
		{
			for (g = 0; g <= 40; ++g)
			{
				for (b = 0; b <= 40; ++b)
				{
					const rgb_d exact = evaluate(&source, r / 40.0, g / 40.0, b / 40.0);
					float sampled[3];
					lf_hdr_mapping_map(&mapping, (float)(r / 40.0), (float)(g / 40.0), (float)(b / 40.0), sampled);
					for (c = 0; c < 3; ++c)
					{
						worst = fmax(worst, fabs(exact.c[c] - (double)sampled[c]));
					}
				}
			}
		}
		/* Within a level even where the fit turns hardest towards white, at a bright saturated yellow; a cube read
		   trilinearly was tens of levels out there. */
		DD_EXPECT(t, worst < 1.0 / 255.0);
	}
	lft_end(t);
}

static void pq_keeps_its_midtones_and_rolls_its_highlights_into_white(dd_test* t)
{
	const lf_hdr_description source = bt2100(t, LF_HDR_TRANSFER_PQ, 1000.0);
	const lf_hdr_description unstated = bt2100(t, LF_HDR_TRANSFER_PQ, 0.0);

	DD_EXPECT(t, fabs(pq_grey_at(&source, 50.0) - srgb(50.0 / 203.0)) < 1e-6);
	DD_EXPECT(t, pq_grey_at(&source, 203.0) < 1.0);
	DD_EXPECT(t, pq_grey_at(&source, 203.0) > pq_grey_at(&source, 150.0));
	DD_EXPECT(t, pq_grey_at(&source, 1000.0) > 0.999);
	DD_EXPECT(t, pq_grey_at(&source, 500.0) < pq_grey_at(&source, 1000.0));
	DD_EXPECT(t, pq_grey_at(&source, 10000.0) > 0.999);

	/* No recorded peak is the 1000 nits most PQ is graded to. */
	DD_EXPECT(t, fabs(evaluate_channel(&unstated, 0.6, 0.6, 0.6, 0) - evaluate_channel(&source, 0.6, 0.6, 0.6, 0)) <
	                 1e-12);
}

static void pq_turns_signal_into_light_and_back_and_bt_2390_rolls_highlights_into_the_target_s_peak(dd_test* t)
{
	static const double levels[] = {0.0, 1.0, 100.0, 203.0, 1000.0, 10000.0};
	const double source = lf_pq_from_nits(1000.0);
	const double target = lf_pq_from_nits(203.0);
	const double knee = 1.5 * target / source - 0.5;
	size_t i;

	for (i = 0; i < sizeof levels / sizeof levels[0]; ++i)
	{
		const double nits = levels[i];
		DD_EXPECT(t, fabs(lf_pq_from_nits(nits) - pq_signal(nits)) < 1e-12);
		DD_EXPECT(t, fabs(lf_pq_to_nits(pq_signal(nits)) - nits) < nits * 1e-9 + 1e-9);
	}

	DD_EXPECT(t, fabs(lf_bt2390_eetf(knee * source * 0.5, source, target) - knee * source * 0.5) < 1e-12);
	DD_EXPECT(t, fabs(lf_bt2390_eetf(source, source, target) - target) < 1e-12);
	DD_EXPECT(t, lf_bt2390_eetf(target * 0.5, target, source) == target * 0.5);
}

static void hlg_puts_its_peak_on_white_and_its_reference_white_at_a_quarter_of_white_s_light(dd_test* t)
{
	const lf_hdr_description source = bt2100(t, LF_HDR_TRANSFER_HLG, 0.0);
	DD_EXPECT(t, evaluate_channel(&source, 1.0, 1.0, 1.0, 1) > 0.999);
	DD_EXPECT(t, fabs(evaluate_channel(&source, 0.75, 0.75, 0.75, 1) - srgb(0.2649574)) < 1e-5);
	DD_EXPECT(t, evaluate_channel(&source, 0.0, 0.0, 0.0, 1) < 1e-9);
}

static void a_wide_gamut_colour_is_fitted_into_bt_709_with_its_hue_kept(dd_test* t)
{
	static const double colours[5][3] = {
		{0.6, 0.0, 0.0}, {0.0, 0.6, 0.0}, {0.0, 0.0, 0.6}, {0.6, 0.6, 0.0}, {0.9, 0.2, 0.9},
	};
	size_t k;
	size_t i;

	for (k = 0; k < 2; ++k)
	{
		const lf_hdr_description source = bt2100(t, both_transfers[k], 0.0);
		for (i = 0; i < 5; ++i)
		{
			const double* in = colours[i];
			const rgb_d out = evaluate(&source, in[0], in[1], in[2]);
			const size_t strongest = strongest_of(in);
			bool inside = true;
			size_t c;
			size_t ties = 0;

			for (c = 0; c < 3; ++c)
			{
				inside = inside && out.c[c] >= 0.0 && out.c[c] <= 1.0 && isfinite(out.c[c]);
				ties += in[c] == in[strongest] ? 1u : 0u;
			}
			DD_EXPECT(t, inside);
			/* A single primary's channel stays the strongest. */
			if (ties == 1)
			{
				DD_EXPECT_EQ_U64(t, strongest, strongest_of(out.c));
			}
		}
	}
}

/* What the edit left alone keeps its signal exactly; what it brightened is brightened in light by the factor its
   rendition was, with ISO 21496-1's offsets - so a highlight above SDR white keeps its headroom over the new base. */
static void an_sdr_edit_carried_into_an_hdr_signal_scales_each_pixel_s_light_as_it_scaled_the_rendition_s(dd_test* t)
{
	static const double levels[3] = {100.0, 600.0, 20.0};
	static const double one_level[1] = {100.0};
	const double offset = 1.0 / 64.0;
	lf_hdr_description hdr;
	signal_picture signal;
	signal_picture before;
	signal_picture after;
	signal_picture out;
	signal_picture small;
	dd_image_view signal_view;
	dd_image_view before_view;
	dd_image_view after_view;
	dd_image_view small_view;
	dd_image_view eight_bits;
	double brighter;
	uint32_t x;
	uint32_t c;

	lft_begin(t);
	hdr = bt2100(t, LF_HDR_TRANSFER_PQ, 1000.0);
	signal = greys(levels, 3);
	before = rendition(t, &signal, &hdr);
	signal_view = picture_view(&signal);
	before_view = picture_view(&before);
	out = picture_make(signal.width, 1);
	DD_EXPECT_OK(t, lf_carry_sdr_edit(&signal_view, &hdr, &before_view, &before_view, lft_scratch(),
	                                  picture_slice(&out), NULL));
	DD_EXPECT_BYTES(t, lft_view(signal.bytes), lft_view(out.bytes));

	/* The first two brightened by a fifth in linear light; the third left as it was. */
	after = picture_copy(&before);
	for (x = 0; x < 2; ++x)
	{
		for (c = 0; c < 3; ++c)
		{
			const double linear = fmin(srgb_linear(sample_at(&after, x, 0, c) / 65535.0) * 1.2, 1.0);
			set_sample(&after, x, 0, c, round16(srgb(linear) * 65535.0));
		}
	}

	after_view = picture_view(&after);
	DD_EXPECT_OK(t, lf_carry_sdr_edit(&signal_view, &hdr, &before_view, &after_view, lft_scratch(), picture_slice(&out),
	                                  NULL));
	for (x = 0; x < 2; ++x)
	{
		const double was = srgb_linear(sample_at(&before, x, 0, 1) / 65535.0);
		const double now = srgb_linear(sample_at(&after, x, 0, 1) / 65535.0);
		const double light = pq_nits(sample_at(&signal, x, 0, 1) / 65535.0) / 203.0;
		const double expected = (now + offset) * (light + offset) / (was + offset) - offset;
		const double got = pq_nits(sample_at(&out, x, 0, 1) / 65535.0) / 203.0;
		DD_EXPECT(t, fabs(got - expected) / expected < 0.01);
	}

	/* 600 nits is past SDR white, and stays past it, brighter than it was: its rendition was rolled off close to white,
	   so the edit could brighten that only to white, and the light follows. */
	brighter = pq_nits(sample_at(&out, 1, 0, 1) / 65535.0);
	DD_EXPECT(t, brighter > pq_nits(sample_at(&signal, 1, 0, 1) / 65535.0) && brighter > 203.0);
	DD_EXPECT_BYTES(t, lft_from(lft_view(signal.bytes), 16), lft_from(lft_view(out.bytes), 16));

	/* Renditions of another size are refused. */
	small = greys(one_level, 1);
	small_view = picture_view(&small);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 lf_carry_sdr_edit(&signal_view, &hdr, &small_view, &small_view, lft_scratch(), picture_slice(&out),
	                                   NULL));
	/* And a signal of eight bits, which is no HDR signal. */
	eight_bits = signal_view;
	eight_bits.format = DD_PIXEL_BGRX8;
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED,
	                 lf_carry_sdr_edit(&eight_bits, &hdr, &small_view, &small_view, lft_scratch(), picture_slice(&out),
	                                   NULL));
	lft_end(t);
}

static void iso_21496_1_s_gain_map_metadata_reads_back_as_it_was_written_one_channel_or_three(dd_test* t)
{
	lf_gain_map_metadata one = lf_gain_map_metadata_default();
	lf_gain_map_metadata three;
	lf_gain_map_metadata negative;
	lf_gain_map_metadata flat;
	lf_gain_map_metadata read;
	dd_view_u8 written;
	dd_view_u8 multi;
	dd_view_u8 common;
	size_t c;

	lft_begin(t);
	one.base_headroom = 0.0;
	one.alternate_headroom = 2.5;
	for (c = 0; c < 3; ++c)
	{
		one.gain_min[c] = -0.25;
		one.gain_max[c] = 2.5;
		one.gamma[c] = 1.0;
	}

	written = write_metadata(&one);
	/* Versions, flags, two headrooms, and one channel of five fractions. */
	DD_EXPECT_EQ_U64(t, 4 + 1 + 16 + 40, written.len);
	if (written.len > 4)
	{
		DD_EXPECT_EQ_U64(t, 0x40, written.p[4]);
	}
	DD_EXPECT(t, read_metadata(written, &read) && same_metadata(&read, &one));

	three = one;
	three.gain_max[0] = 2.0;
	three.gain_max[1] = 2.5;
	three.gain_max[2] = 3.0;
	three.base_offset[0] = 0.0;
	three.base_offset[1] = 1.0 / 64.0;
	three.base_offset[2] = 1.0 / 32.0;
	three.use_base_colour_space = 0;
	multi = write_metadata(&three);
	DD_EXPECT_EQ_U64(t, 4 + 1 + 16 + 120, multi.len);
	if (multi.len > 4)
	{
		DD_EXPECT_EQ_U64(t, 0x80, multi.p[4]);
	}
	DD_EXPECT(t, read_metadata(multi, &read) && same_metadata(&read, &three));

	/* One denominator shared by every value, as libultrahdr reads it. */
	common = lft_cat(11, lft_be16(0), lft_be16(0), lft_u8s(1, 0x48), lft_be32(4), lft_be32(0), lft_be32(10),
	                 lft_be32(0), lft_be32(10), lft_be32(4), lft_be32(1), lft_be32(1));
	DD_EXPECT(t, read_metadata(common, &read) && read.alternate_headroom == 2.5 && read.gain_max[2] == 2.5 &&
	                 read.gamma[0] == 1.0 && read.base_offset[1] == 0.25);

	/* What cannot be written is not, and what is malformed or newer is not read. */
	negative = one;
	negative.alternate_headroom = -1.0;
	DD_EXPECT_EQ_U64(t, 0, write_metadata(&negative).len);
	flat = one;
	flat.gamma[1] = 0.0;
	DD_EXPECT_EQ_U64(t, 0, write_metadata(&flat).len);
	if (written.len > 4)
	{
		DD_EXPECT(t, !read_metadata(lft_cut(written, written.len - 1), &read));
		DD_EXPECT(t, !read_metadata(lft_with_byte(written, 1, 1), &read));
		DD_EXPECT(t, !read_metadata(lft_with_byte(written, 4, (uint32_t)(written.p[4] | 0x04)), &read));
	}
	lft_end(t);
}

/* Applied by its metadata to the SDR rendition it was made for, the gain map gives back the HDR picture's light. */
static void a_gain_map_made_for_an_hdr_picture_brings_its_sdr_rendition_back_to_the_picture_s_light(dd_test* t)
{
	lf_hdr_description hdr;
	signal_picture signal;
	dd_slice_u8 base;
	dd_image_view signal_view;
	dd_image_view base_view;
	made_gain_map made;
	lf_gain_map_metadata m;
	uint32_t x;
	uint32_t y;

	lft_begin(t);
	hdr = bt2100(t, LF_HDR_TRANSFER_PQ, 1000.0);
	signal = picture_make(8, 4);
	for (y = 0; y < 4; ++y)
	{
		for (x = 0; x < 8; ++x)
		{
			const uint16_t v = round16(pq_signal(x < 4 ? 100.0 : 1000.0) * 65535.0);
			set_sample(&signal, x, y, 0, v);
			set_sample(&signal, x, y, 1, v);
			set_sample(&signal, x, y, 2, v);
			set_sample(&signal, x, y, 3, 0xFFFF);
		}
	}

	base = dd_arena_bytes(lft_arena(), 8 * 4 * 4);
	signal_view = picture_view(&signal);
	DD_EXPECT_OK(t, lf_map_hdr_to_sdr(&signal_view, &hdr, lft_scratch(), slice_of(base.p, 8, 4, 32, DD_PIXEL_BGRX8),
	                                  NULL));
	base_view = lft_view_of(base.p, 32, 8, 4, DD_PIXEL_BGRX8, DD_ORIENTATION_TOP_LEFT);

	made = make_gain_map(&signal_view, &hdr, &base_view, 2);
	DD_EXPECT_EQ_U64(t, 4, made.width);
	DD_EXPECT_EQ_U64(t, 2, made.height);
	DD_EXPECT_EQ_U64(t, 4 * 4 * 2, made.pixels.len);

	m = made.metadata;
	DD_EXPECT(t, m.gain_max[0] > m.gain_min[0] && m.alternate_headroom >= m.gain_max[0] && m.base_headroom == 0.0);

	if (made.pixels.len >= 16 && base.len >= 32)
	{
		for (x = 0; x < 4; ++x)
		{
			const double v = made.pixels.p[x * 4] / 255.0;
			const double gain = m.gain_min[0] + v * (m.gain_max[0] - m.gain_min[0]);
			const double sdr = srgb_linear(base.p[x * 2 * 4 + 1] / 255.0);
			const double light = (sdr + m.base_offset[0]) * exp2(gain) - m.alternate_offset[0];
			const double expected = (x < 2 ? 100.0 : 1000.0) / 203.0;
			DD_EXPECT(t, fabs(light - expected) / expected < 0.03);
		}
	}

	made = make_gain_map(&signal_view, &hdr, &base_view, 3);
	DD_EXPECT_EQ_U64(t, 3, made.width);
	DD_EXPECT_EQ_U64(t, 2, made.height);
	DD_EXPECT_EQ_U64(t, 3 * 2 * 4, made.pixels.len);

	DD_EXPECT_EQ_U64(t, 0, make_gain_map(&signal_view, &hdr, &base_view, 0).pixels.len);
	lft_end(t);
}

static void apple_s_gain_map_said_in_iso_21496_1_s_terms_gives_the_light_apple_s_formula_gives(dd_test* t)
{
	static const uint8_t values[5] = {0, 64, 128, 200, 255};
	uint8_t pixels[20];
	uint8_t original[20];
	lf_gain_map_metadata m;
	size_t i;

	for (i = 0; i < 5; ++i)
	{
		pixels[i * 4] = values[i];
		pixels[i * 4 + 1] = values[i];
		pixels[i * 4 + 2] = values[i];
		pixels[i * 4 + 3] = 255;
	}
	memcpy(original, pixels, sizeof pixels);

	m = lf_convert_apple_gain_map(slice_of(pixels, 5, 1, sizeof pixels, DD_PIXEL_BGRX8), 4.0);
	DD_EXPECT(t, m.gain_min[0] == 0.0 && m.gain_max[0] == 2.0 && m.alternate_headroom == 2.0 &&
	                 m.base_offset[0] == 0.0 && m.alternate_offset[0] == 0.0);

	for (i = 0; i < 5; ++i)
	{
		const double v = original[i * 4] / 255.0;
		const double linear = v < 0.081 ? v / 4.5 : pow((v + 0.099) / 1.099, 1.0 / 0.45);
		const double apple = 1.0 + 3.0 * linear;
		const double iso = exp2(m.gain_max[0] * pixels[i * 4] / 255.0);
		DD_EXPECT(t, fabs(iso - apple) / apple < 0.01);
		DD_EXPECT(t, pixels[i * 4] == pixels[i * 4 + 1] && pixels[i * 4 + 1] == pixels[i * 4 + 2] &&
		                 pixels[i * 4 + 3] == 255);
	}
}

static void the_default_hdr_description_is_pq_with_bt_2020_s_primaries_and_states_no_light_or_mastering_display(
	dd_test* t)
{
	const lf_hdr_description d = lf_hdr_description_default();
	DD_EXPECT_EQ_U64(t, LF_HDR_TRANSFER_PQ, d.transfer);
	DD_EXPECT_EQ_U64(t, 9, d.colour_primaries);
	DD_EXPECT(t, d.primaries.red_x == 0.708 && d.primaries.red_y == 0.292 && d.primaries.green_x == 0.170 &&
	                 d.primaries.green_y == 0.797 && d.primaries.blue_x == 0.131 && d.primaries.blue_y == 0.046 &&
	                 d.primaries.white_x == 0.3127 && d.primaries.white_y == 0.3290);
	DD_EXPECT(t, d.max_cll == 0.0 && d.max_fall == 0.0 && d.intensity_target == 0.0);
	DD_EXPECT(t, d.has_mastering == 0 && d.mastering.max_luminance == 0.0 && d.mastering.min_luminance == 0.0);
	DD_EXPECT(t, lf_hdr_description_peak_nits(&d) == 0.0);
}

/* An EXIF block whose Exif directory holds an Apple maker note with tags 33 and 48: the note's own big-endian directory
   after "Apple iOS", its values counted from the note's start. */
static dd_view_u8 apple_exif(double maker33, double maker48)
{
	lft_buf note = lft_builder();
	lft_buf tiff = lft_builder();

	lft_put(&note, lft_lit("Apple iOS\0", 10));
	lft_put_be16(&note, 1);
	lft_put_text(&note, "MM");
	lft_put_be16(&note, 2);
	lft_put_be16(&note, 0x0021);
	lft_put_be16(&note, 10);
	lft_put_be32(&note, 1);
	lft_put_be32(&note, 44);
	lft_put_be16(&note, 0x0030);
	lft_put_be16(&note, 10);
	lft_put_be32(&note, 1);
	lft_put_be32(&note, 52);
	lft_put_be32(&note, 0);
	lft_put_be32(&note, (uint32_t)floor(maker33 * 1000000.0 + 0.5));
	lft_put_be32(&note, 1000000);
	lft_put_be32(&note, (uint32_t)floor(maker48 * 1000000.0 + 0.5));
	lft_put_be32(&note, 1000000);

	lft_put_text(&tiff, "II");
	lft_put_le16(&tiff, 42);
	lft_put_le32(&tiff, 8);
	lft_put_le16(&tiff, 1);
	lft_put_le16(&tiff, 0x8769);
	lft_put_le16(&tiff, 4);
	lft_put_le32(&tiff, 1);
	lft_put_le32(&tiff, 26);
	lft_put_le32(&tiff, 0);
	lft_put_le16(&tiff, 1);
	lft_put_le16(&tiff, 0x927C);
	lft_put_le16(&tiff, 7);
	lft_put_le32(&tiff, (uint32_t)lft_buf_view(&note).len);
	lft_put_le32(&tiff, 44);
	lft_put_le32(&tiff, 0);
	lft_put(&tiff, lft_buf_view(&note));
	return lft_buf_view(&tiff);
}

static void apple_s_gain_map_headroom_comes_from_its_own_xmp_else_the_photo_s_maker_note_by_apple_s_formula(dd_test* t)
{
	const dd_view_u8 none = dd_view_u8_make(NULL, 0);
	dd_view_u8 packet;
	double headroom = 0.0;

	lft_begin(t);
	packet = lft_str(
		"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
		"<rdf:Description rdf:about=\"\" xmlns:HDRGainMap=\"http://ns.apple.com/HDRGainMap/1.0/\" "
		"HDRGainMap:HDRGainMapVersion=\"65536\" HDRGainMap:HDRGainMapHeadroom=\"2.987\"/></rdf:RDF></x:xmpmeta>");

	DD_EXPECT(t, lf_apple_gain_map_headroom(packet, apple_exif(1.01, 0.0098), lft_scratch(), &headroom) &&
	                 fabs(headroom - 2.987) < 1e-9);

	/* 33 at least 1 and 48 at most 0.01: 3 - 70 * 0.0098 stops. */
	DD_EXPECT(t, lf_apple_gain_map_headroom(none, apple_exif(1.01, 0.0098), lft_scratch(), &headroom) &&
	                 fabs(headroom - exp2(3.0 - 70.0 * 0.0098)) < 1e-6);
	/* 33 below 1 and 48 above 0.01: 1.601 - 0.101 * 48 stops. */
	DD_EXPECT(t, lf_apple_gain_map_headroom(none, apple_exif(0.5, 0.2), lft_scratch(), &headroom) &&
	                 fabs(headroom - exp2(1.601 - 0.101 * 0.2)) < 1e-6);

	DD_EXPECT(t, !lf_apple_gain_map_headroom(none, none, lft_scratch(), &headroom));
	DD_EXPECT(t, !lf_apple_gain_map_headroom(none,
	                                         lft_cat(5, lft_str("II"), lft_le16(42), lft_le32(8), lft_le16(0),
	                                                 lft_le32(0)),
	                                         lft_scratch(), &headroom));
	lft_end(t);
}

static const dd_test_case hdr_cases[] = {
	{"pq_transfer", pq_transfer},
	{"bt2390_rolls_off", bt2390_rolls_off},
	{"gain_map_metadata_round_trip", gain_map_metadata_round_trip},
	{"gain_map_metadata_refusals", gain_map_metadata_refusals},
	{"apple_gain_map_converted", apple_gain_map_converted},
	{"apple_headroom_from_xmp", apple_headroom_from_xmp},
	{"the_hdr_mapping_s_tables_stay_within_a_level_of_the_mapping",
     the_hdr_mapping_s_tables_stay_within_a_level_of_the_mapping},
	{"pq_keeps_its_midtones_and_rolls_its_highlights_into_white",
     pq_keeps_its_midtones_and_rolls_its_highlights_into_white},
	{"pq_turns_signal_into_light_and_back_and_bt_2390_rolls_highlights_into_the_target_s_peak",
     pq_turns_signal_into_light_and_back_and_bt_2390_rolls_highlights_into_the_target_s_peak},
	{"hlg_puts_its_peak_on_white_and_its_reference_white_at_a_quarter_of_white_s_light",
     hlg_puts_its_peak_on_white_and_its_reference_white_at_a_quarter_of_white_s_light},
	{"a_wide_gamut_colour_is_fitted_into_bt_709_with_its_hue_kept",
     a_wide_gamut_colour_is_fitted_into_bt_709_with_its_hue_kept},
	{"an_sdr_edit_carried_into_an_hdr_signal_scales_each_pixel_s_light_as_it_scaled_the_rendition_s",
     an_sdr_edit_carried_into_an_hdr_signal_scales_each_pixel_s_light_as_it_scaled_the_rendition_s},
	{"iso_21496_1_s_gain_map_metadata_reads_back_as_it_was_written_one_channel_or_three",
     iso_21496_1_s_gain_map_metadata_reads_back_as_it_was_written_one_channel_or_three},
	{"a_gain_map_made_for_an_hdr_picture_brings_its_sdr_rendition_back_to_the_picture_s_light",
     a_gain_map_made_for_an_hdr_picture_brings_its_sdr_rendition_back_to_the_picture_s_light},
	{"apple_s_gain_map_said_in_iso_21496_1_s_terms_gives_the_light_apple_s_formula_gives",
     apple_s_gain_map_said_in_iso_21496_1_s_terms_gives_the_light_apple_s_formula_gives},
	{"the_default_hdr_description_is_pq_with_bt_2020_s_primaries_and_states_no_light_or_mastering_display",
     the_default_hdr_description_is_pq_with_bt_2020_s_primaries_and_states_no_light_or_mastering_display},
	{"apple_s_gain_map_headroom_comes_from_its_own_xmp_else_the_photo_s_maker_note_by_apple_s_formula",
     apple_s_gain_map_headroom_comes_from_its_own_xmp_else_the_photo_s_maker_note_by_apple_s_formula},
};

const dd_test_suite lf_hdr_suite = {"hdr", hdr_cases, sizeof hdr_cases / sizeof hdr_cases[0]};
