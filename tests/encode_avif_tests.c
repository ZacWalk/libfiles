// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding AVIFs: lossily, red and blue where they were and smaller at a lower quality; losslessly, alpha and
// all, and ten or twelve bits a sample from sixteen; the EXIF and XMP as items, turned by the image's rotation; an HDR
// picture's description in place of its profile; a gain map written as libavif writes one and decoded back turned as
// the picture is; Apple's gain map read in ISO 21496-1's terms; and what the encoder refuses. Read back by libfiles'
// decoder and scan, and by libheif through heif_reference.h. Built only with libheif.

#include "heif_reference.h"
#include "lf_encode_support.h"
#include "lf_pixels_support.h"
#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"
#include "libfiles/hdr.h"

#include <math.h>
#include <string.h>

static void avif_of(dd_test* t, const lfe_picture* p, dd_orientation orientation, const lf_embedded_metadata* metadata,
                    const lf_avif_options* options, lfe_encoded* out)
{
	const dd_image_view view = lfe_view(p, orientation);

	lfe_encode_avif(t, &view, metadata, options, out);
}

static void avif_encodes_lossily_red_and_blue_where_they_were_smaller_at_a_lower_quality(dd_test* t)
{
	lf_avif_options fine_options = lf_avif_options_default();
	lf_avif_options coarse_options = lf_avif_options_default();
	lfe_picture p;
	lfe_encoded fine;
	lfe_encoded coarse;
	lf_scan_record scanned;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	p = lfe_gradient(64, 48, DD_PIXEL_BGRX8);
	fine_options.quality = 90;
	coarse_options.quality = 20;
	avif_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &fine_options, &fine);
	avif_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &coarse_options, &coarse);
	DD_EXPECT_EQ_U64(t, 0, fine.notes.count);
	DD_EXPECT(t, fine.data.len != 0 && coarse.data.len != 0);
	DD_EXPECT(t, coarse.data.len < fine.data.len);

	scanned = lft_scan(t, fine.data, NULL);
	DD_EXPECT(t, (scanned.flags & LF_SCAN_SUCCESS) != 0);
	DD_EXPECT_EQ_U64(t, p.width, scanned.width);
	DD_EXPECT_EQ_U64(t, p.height, scanned.height);

	DD_EXPECT_OK(t, lfe_decode(t, fine.data, NULL, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, sink.frame.format);
	/* Red and blue swapped would differ by around fifty on average. */
	DD_EXPECT(t, lfe_mean_difference(&p, &sink) < 4.0);
	lfp_sink_free(&sink);
	lft_end(t);
}

/* How many colour samples' top bits, as many as bits keeps, differ from what a decode widened from them. */
static uint32_t differing_from_bits(const lfe_picture* written, const lfp_sink* decoded, uint32_t bits)
{
	const uint32_t top = (1u << bits) - 1u;
	uint32_t differing = 0;
	uint32_t x;
	uint32_t y;
	uint32_t c;

	if (decoded->memory == NULL || decoded->frame.width != written->width || decoded->frame.height != written->height)
	{
		return UINT32_MAX;
	}
	for (y = 0; y < written->height; ++y)
	{
		for (x = 0; x < written->width; ++x)
		{
			uint16_t channels[4];
			lfp_sink_wide(decoded, x, y, channels);
			for (c = 0; c < 3; ++c)
			{
				const uint32_t kept = ((uint32_t)channels[c] * top + 32767u) / 65535u;
				differing += kept != ((uint32_t)lfe_wide_sample(written, x, y, c) >> (16u - bits)) ? 1u : 0u;
			}
		}
	}
	return differing;
}

static void avif_encodes_losslessly_alpha_and_all_and_ten_bits_a_sample_from_sixteen(dd_test* t)
{
	lf_avif_options options = lf_avif_options_default();
	lf_decode_options wide_options = lf_decode_options_default();
	lfe_picture p;
	lfe_picture wide;
	lfe_encoded avif;
	lfe_encoded deep;
	lfp_sink sink;
	lfp_sink decoded;
	lf_decode_outcome outcome;
	uint32_t alpha_differs = 0;
	uint32_t x;
	uint32_t y;

	lft_begin(t);
	p = lfe_gradient(24, 12, DD_PIXEL_BGRA8);
	options.lossless = true;
	avif_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &options, &avif);
	DD_EXPECT(t, avif.data.len != 0);
	DD_EXPECT_EQ_U64(t, 0, avif.notes.count);
	DD_EXPECT_OK(t, lfe_decode(t, avif.data, NULL, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRA8, sink.frame.format);
	DD_EXPECT_EQ_U64(t, 0, lfe_largest_difference(&p, &sink));
	for (y = 0; y < p.height && sink.memory != NULL; ++y)
	{
		for (x = 0; x < p.width; ++x)
		{
			alpha_differs += p.pixels.p[(size_t)y * p.stride + (size_t)4 * x + 3] !=
			                         lfp_sink_row(&sink, y)[(size_t)4 * x + 3]
			                     ? 1u
			                     : 0u;
		}
	}
	DD_EXPECT_EQ_U64(t, 0, alpha_differs);
	lfp_sink_free(&sink);

	/* Sixteen bits keep their ten most significant, which is what AVIF's main profile holds. */
	wide = lfe_wide_gradient(20, 10, DD_PIXEL_RGBX16);
	avif_of(t, &wide, DD_ORIENTATION_TOP_LEFT, NULL, &options, &deep);
	DD_EXPECT(t, deep.data.len != 0);
	wide_options.allow_16bit = true;
	DD_EXPECT_OK(t, lfe_decode(t, deep.data, &wide_options, &decoded, &outcome));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_RGBX16, decoded.frame.format);
	DD_EXPECT_EQ_U64(t, 0, differing_from_bits(&wide, &decoded, 10));
	lfp_sink_free(&decoded);
	lft_end(t);
}

static void avif_gives_its_exif_and_xmp_as_items_turned_by_its_images_rotation_as_the_exif_says(dd_test* t)
{
	const lf_avif_options options = lf_avif_options_default();
	lf_embedded_metadata metadata;
	lfe_picture p;
	lfe_encoded avif;
	const lf_scan_parts* scanned;
	lfp_sink sink;
	lf_decode_outcome outcome;

	lft_begin(t);
	memset(&metadata, 0, sizeof metadata);
	metadata.exif = lfe_tiff_with_orientation(1);
	metadata.xmp = lft_str("<x:xmpmeta/>");
	p = lfe_gradient(32, 16, DD_PIXEL_BGRX8);
	avif_of(t, &p, DD_ORIENTATION_RIGHT_TOP, &metadata, &options, &avif);
	DD_EXPECT(t, avif.data.len != 0);
	DD_EXPECT_EQ_U64(t, 0, avif.notes.count);

	/* libheif turns it by the rotation written, and the EXIF it holds describes that turn. */
	scanned = lft_scan_pack(t, avif.data, NULL);
	if (DD_EXPECT(t, scanned != NULL))
	{
		DD_EXPECT(t, (scanned->record.flags & LF_SCAN_SUCCESS) != 0);
		DD_EXPECT_BYTES(t, lfe_tiff_with_orientation(6), lf_scan_parts_bytes(scanned, LF_PART_EXIF));
		DD_EXPECT_BYTES(t, metadata.xmp, lf_scan_parts_bytes(scanned, LF_PART_XMP));
	}
	DD_EXPECT_OK(t, lfe_decode(t, avif.data, NULL, &sink, &outcome));
	DD_EXPECT_EQ_U64(t, p.height, sink.frame.width);
	DD_EXPECT_EQ_U64(t, p.width, sink.frame.height);
	lfp_sink_free(&sink);
	lft_end(t);
}

static void avif_refuses_to_encode_from_nothing_or_from_pixels_it_does_not_take(dd_test* t)
{
	const lf_avif_options options = lf_avif_options_default();
	dd_image_view nothing;
	lfe_picture p;
	lfe_encoded refused;

	lft_begin(t);
	memset(&nothing, 0, sizeof nothing);
	lfe_encode_avif(t, &nothing, NULL, &options, &refused);
	DD_EXPECT(t, refused.data.len == 0);
	p = lfe_nv12(16, 16, 128, 128);
	avif_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &options, &refused);
	DD_EXPECT(t, refused.data.len == 0);
	DD_EXPECT(t, refused.error.text[0] != '\0');
	lft_end(t);
}

/* What avif_writes_twelve_bits_a_sample_and_an_hdr_pictures_description_in_place_of_its_profile keeps. */
typedef struct twelve_bit_locals
{
	lfe_encoded plain;
	lfe_encoded avif;
	lfp_sink twelve;
	lfp_sink signal;
	lfp_sink shown;
} twelve_bit_locals;

static void avif_writes_twelve_bits_a_sample_and_an_hdr_pictures_description_in_place_of_its_profile(dd_test* t)
{
	twelve_bit_locals* locals;
	lfe_encoded* plain;
	lfe_encoded* avif;
	lfp_sink* twelve;
	lfp_sink* signal;
	lfp_sink* shown;
	const lf_hdr_description hlg = lfe_hlg_p3();
	lf_avif_options options = lf_avif_options_default();
	lf_decode_options wide_options = lf_decode_options_default();
	lf_decode_options keep = lf_decode_options_default();
	lf_embedded_metadata metadata;
	lfe_picture wide;
	const lf_scan_parts* avif_scan;
	lf_decode_outcome outcome;

	lft_begin(t);
	/* The sinks and files the test keeps, in its arena: on the stack they would make this frame larger than dd's
	   docs/c.md allows. */
	locals = (twelve_bit_locals*)dd_arena_alloc(lft_arena(), sizeof *locals, _Alignof(twelve_bit_locals));
	if (!DD_EXPECT(t, locals != NULL))
	{
		lft_end(t);
		return;
	}
	plain = &locals->plain;
	avif = &locals->avif;
	twelve = &locals->twelve;
	signal = &locals->signal;
	shown = &locals->shown;
	wide = lfe_wide_gradient(20, 10, DD_PIXEL_RGBX16);
	options.lossless = true;
	options.bit_depth = 12;
	avif_of(t, &wide, DD_ORIENTATION_TOP_LEFT, NULL, &options, plain);
	DD_EXPECT(t, plain->data.len != 0 && plain->notes.count == 0);
	DD_EXPECT_EQ_U64(t, 12, lft_scan(t, plain->data, NULL).picture.bit_depth);
	wide_options.allow_16bit = true;
	DD_EXPECT_OK(t, lfe_decode(t, plain->data, &wide_options, twelve, &outcome));
	DD_EXPECT_EQ_U64(t, 0, differing_from_bits(&wide, twelve, 12));
	lfp_sink_free(twelve);

	memset(&metadata, 0, sizeof metadata);
	metadata.icc = lft_icc_rgb();
	metadata.has_hdr = true;
	metadata.hdr = hlg;
	avif_of(t, &wide, DD_ORIENTATION_TOP_LEFT, &metadata, &options, avif);
	DD_EXPECT(t, avif->data.len != 0 && avif->notes.count == 0);
	avif_scan = lft_scan_pack(t, avif->data, NULL);
	if (DD_EXPECT(t, avif_scan != NULL))
	{
		DD_EXPECT_EQ_U64(t, 0, lf_scan_parts_bytes(avif_scan, LF_PART_ICC).len);
		/* The scan says what the decode finds: the nclx names HLG. */
		DD_EXPECT(t, (avif_scan->record.flags & LF_SCAN_HDR) != 0);
	}
	DD_EXPECT(t, (lft_scan(t, plain->data, NULL).flags & LF_SCAN_HDR) == 0);
	/* And the listing names it, with the light levels. */
	DD_EXPECT_STR(t, "Display P3 primaries, HLG transfer (HDR), identity matrix (RGB), full range",
	              lfe_listed(t, avif->data, "Colour"));
	DD_EXPECT_STR(t, "brightest pixel 1200 nits, brightest frame average 300 nits",
	              lfe_listed(t, avif->data, "Content light level"));
	DD_EXPECT_STR(t, "0.005 nits to 1000 nits", lfe_listed(t, avif->data, "Mastering display"));
	DD_EXPECT_STR(t, "(none)", lfe_listed(t, plain->data, "Content light level"));

	keep.keep_hdr = true;
	DD_EXPECT_OK(t, lfe_decode(t, avif->data, &keep, signal, &outcome));
	DD_EXPECT(t, !outcome.frame.tone_mapped && outcome.frame.has_hdr);
	DD_EXPECT_EQ_U64(t, DD_PIXEL_RGBX16, signal->frame.format);
	DD_EXPECT_EQ_U64(t, 0, differing_from_bits(&wide, signal, 12));
	if (outcome.frame.has_hdr)
	{
		const lf_hdr_description* hdr = &outcome.frame.hdr;
		DD_EXPECT_EQ_U64(t, LF_HDR_TRANSFER_HLG, hdr->transfer);
		DD_EXPECT_EQ_U64(t, 12, hdr->colour_primaries);
		DD_EXPECT(t, hdr->max_cll == 1200.0 && hdr->max_fall == 300.0);
		DD_EXPECT(t, hdr->has_mastering != 0 && fabs(hdr->mastering.max_luminance - 1000.0) < 0.01 &&
		                 fabs(hdr->mastering.min_luminance - 0.005) < 1e-3 &&
		                 fabs(hdr->mastering.primaries.red_x - 0.68) < 1e-4 &&
		                 fabs(hdr->mastering.primaries.green_y - 0.69) < 1e-4);
	}
	lfp_sink_free(signal);

	/* Shown, as before, it is mapped to SDR. */
	DD_EXPECT_OK(t, lfe_decode(t, avif->data, NULL, shown, &outcome));
	DD_EXPECT(t, outcome.frame.tone_mapped);
	lfp_sink_free(shown);
	lft_end(t);
}

/* A grey gain map: its value in every channel, its rows not padded. */
static lfe_picture grey_map(uint32_t width, uint32_t height)
{
	lfe_picture p;
	uint32_t x;
	uint32_t y;

	memset(&p, 0, sizeof p);
	p.width = width;
	p.height = height;
	p.format = DD_PIXEL_BGRX8;
	p.stride = (size_t)4 * width;
	p.pixels = lft_dup(lft_zeros(p.stride * height));
	for (y = 0; y < height && p.pixels.p != NULL; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			uint8_t* px = p.pixels.p + (size_t)y * p.stride + (size_t)4 * x;
			const uint32_t v = x * 15 + y * 9;
			px[0] = (uint8_t)(v < 255 ? v : 255);
			px[1] = px[0];
			px[2] = px[0];
			px[3] = 255;
		}
	}
	return p;
}

static lf_gain_map_metadata two_stops(void)
{
	lf_gain_map_metadata m = lf_gain_map_metadata_default();
	size_t c;

	m.alternate_headroom = 2.0;
	for (c = 0; c < 3; ++c)
	{
		m.gain_min[c] = 0.0;
		m.gain_max[c] = 2.0;
	}
	return m;
}

/* Whether two gain map descriptions say the same, field for field. */
static bool same_gain_map(const lf_gain_map_metadata* a, const lf_gain_map_metadata* b)
{
	size_t c;

	if (a->base_headroom != b->base_headroom || a->alternate_headroom != b->alternate_headroom ||
	    a->use_base_colour_space != b->use_base_colour_space)
	{
		return false;
	}
	for (c = 0; c < 3; ++c)
	{
		if (a->gain_min[c] != b->gain_min[c] || a->gain_max[c] != b->gain_max[c] || a->gamma[c] != b->gamma[c] ||
		    a->base_offset[c] != b->base_offset[c] || a->alternate_offset[c] != b->alternate_offset[c])
		{
			return false;
		}
	}
	return true;
}

/* The mean difference between a gain map and what decoded of it, turned as an EXIF orientation of 1 or 6 turns it. */
static double map_difference(const lfe_picture* map, const lfp_sink* decoded, bool turned)
{
	const uint32_t width = turned ? map->height : map->width;
	const uint32_t height = turned ? map->width : map->height;
	double total = 0.0;
	uint32_t x;
	uint32_t y;

	if (decoded->memory == NULL || decoded->frame.width != width || decoded->frame.height != height)
	{
		return 1e9;
	}
	for (y = 0; y < height; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			const uint32_t sx = turned ? y : x;
			const uint32_t sy = turned ? map->height - 1 - x : y;
			const uint8_t a = map->pixels.p[(size_t)sy * map->stride + (size_t)4 * sx + 1];
			const uint8_t b = lfp_sink_row(decoded, y)[(size_t)4 * x + 1];
			total += a > b ? (double)(a - b) : (double)(b - a);
		}
	}
	return total / ((double)width * (double)height);
}

/* What avif_writes_its_gain_map_as_libavif_does_and_decodes_it_back_turned_as_the_picture_is keeps. */
typedef struct gain_map_locals
{
	lfe_encoded avif;
	lfe_encoded without_map;
	lfe_encoded signal;
	lfp_sink shown;
	lfp_sink gain;
	lfp_sink none;
} gain_map_locals;

static void avif_writes_its_gain_map_as_libavif_does_and_decodes_it_back_turned_as_the_picture_is(dd_test* t)
{
	gain_map_locals* locals;
	lfe_encoded* avif;
	lfe_encoded* without_map;
	lfe_encoded* signal;
	lfp_sink* shown;
	lfp_sink* gain;
	lfp_sink* none;
	const lf_gain_map_metadata stops = two_stops();
	const lf_avif_options plain_options = lf_avif_options_default();
	lf_avif_options options = lf_avif_options_default();
	lf_decode_options options_for_map = lf_decode_options_default();
	lf_embedded_metadata hdr;
	lfe_picture p;
	lfe_picture map;
	lfe_picture wide;
	lfh_layout layout;
	lf_scan_record signal_scan;
	lf_decode_outcome outcome;
	dd_error error;

	lft_begin(t);
	/* The sinks and files the test keeps, in its arena: on the stack they would make this frame larger than dd's
	   docs/c.md allows. */
	locals = (gain_map_locals*)dd_arena_alloc(lft_arena(), sizeof *locals, _Alignof(gain_map_locals));
	if (!DD_EXPECT(t, locals != NULL))
	{
		lft_end(t);
		return;
	}
	avif = &locals->avif;
	without_map = &locals->without_map;
	signal = &locals->signal;
	shown = &locals->shown;
	gain = &locals->gain;
	none = &locals->none;
	p = lfe_gradient(32, 16, DD_PIXEL_BGRX8);
	map = grey_map(16, 8);
	options.has_gain_map = true;
	options.gain_map.image = lfe_view(&map, DD_ORIENTATION_TOP_LEFT);
	options.gain_map.metadata = stops;
	avif_of(t, &p, DD_ORIENTATION_RIGHT_TOP, NULL, &options, avif);
	DD_EXPECT(t, avif->data.len != 0 && avif->notes.count == 0);
	/* The listing names it, its size as it is shown, turned with the picture. */
	DD_EXPECT_STR(t, "ISO 21496-1, 8 x 16, up to 4 times SDR white (2.00 stops)",
	              lfe_listed(t, avif->data, "Gain map"));
	/* An index scan knows it is there from the tone map item alone. */
	DD_EXPECT(t, (lft_scan(t, avif->data, NULL).flags & LF_SCAN_GAIN_MAP) != 0);

	/* One picture to a reader that does not apply gain maps: the gain map is hidden, and the tone map item and the
	   primary are alternatives. */
	if (DD_EXPECT(t, lfh_layout_of(avif->data, &layout)))
	{
		DD_EXPECT_EQ_I64(t, 1, layout.top_level_images);
		DD_EXPECT(t, layout.tmap_brand);
		DD_EXPECT_EQ_I64(t, 1, layout.altr_groups);
		DD_EXPECT(t, layout.altr_entities == 2 && layout.second_is_primary && layout.first_is_tone_map);
	}

	DD_EXPECT_OK(t, lfe_decode(t, avif->data, NULL, shown, &outcome));
	DD_EXPECT(t, shown->frame.width == 16 && shown->frame.height == 32);
	DD_EXPECT(t, !shown->frame.has_gain_map);
	lfp_sink_free(shown);

	options_for_map.heif_gain_map = true;
	DD_EXPECT_OK(t, lfe_decode(t, avif->data, &options_for_map, gain, &outcome));
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRX8, gain->frame.format);
	DD_EXPECT(t, gain->frame.has_gain_map && same_gain_map(&gain->frame.gain_map, &stops));
	DD_EXPECT(t, gain->frame.width == 8 && gain->frame.height == 16);
	DD_EXPECT(t, map_difference(&map, gain, true) < 3.0);
	lfp_sink_free(gain);

	/* A picture without one says so, and allocates nothing. */
	avif_of(t, &p, DD_ORIENTATION_TOP_LEFT, NULL, &plain_options, without_map);
	lfp_sink_init(none, t);
	memset(&error, 0, sizeof error);
	DD_EXPECT(t, lfp_decode(t, without_map->data, &options_for_map, none, &outcome, &error) != DD_OK);
	DD_EXPECT(t, error.text[0] != '\0');
	DD_EXPECT(t, none->calls == 0 && none->memory == NULL);
	lfp_sink_free(none);

	/* An HDR picture's signal needs none, and is written without it. */
	wide = lfe_wide_gradient(32, 16, DD_PIXEL_RGBX16);
	memset(&hdr, 0, sizeof hdr);
	hdr.has_hdr = true;
	hdr.hdr = lfe_hlg_p3();
	avif_of(t, &wide, DD_ORIENTATION_TOP_LEFT, &hdr, &options, signal);
	DD_EXPECT(t, signal->data.len != 0 && signal->notes.count != 0);
	DD_EXPECT(t, !lfh_has_brand(signal->data, "tmap"));
	signal_scan = lft_scan(t, signal->data, NULL);
	DD_EXPECT(t, (signal_scan.flags & LF_SCAN_GAIN_MAP) == 0);
	DD_EXPECT(t, (signal_scan.flags & LF_SCAN_HDR) != 0);
	DD_EXPECT_EQ_U64(t, 12, signal_scan.colour_primaries);
	lft_end(t);
}

static dd_view_u8 apple_style(dd_test* t, uint32_t map_value, const char* headroom)
{
	lft_buf b = lft_builder();

	DD_EXPECT(t, lfh_apple_style(map_value, headroom, &b));
	return lft_buf_view(&b);
}

static void apples_hdr_gain_map_decodes_with_its_values_in_iso_21496_1s_terms_its_headroom_from_its_xmp(dd_test* t)
{
	lf_decode_options options = lf_decode_options_default();
	uint8_t expected[4] = {200, 200, 200, 255};
	dd_image_slice expected_slice;
	lf_gain_map_metadata metadata;
	dd_view_u8 file;
	lfp_sink gain;
	lfp_sink shown;
	lfp_sink flat;
	lf_decode_outcome outcome;

	lft_begin(t);
	options.heif_gain_map = true;
	file = apple_style(t, 200, "4");
	DD_EXPECT_STR(t, "Apple, 16 x 8, up to 4 times SDR white (2.00 stops)", lfe_listed(t, file, "Gain map"));
	DD_EXPECT(t, (lft_scan(t, file, NULL).flags & LF_SCAN_GAIN_MAP) != 0);

	DD_EXPECT_OK(t, lfe_decode(t, file, &options, &gain, &outcome));
	DD_EXPECT(t, gain.frame.width == 16 && gain.frame.height == 8 && gain.frame.format == DD_PIXEL_BGRX8);
	memset(&expected_slice, 0, sizeof expected_slice);
	expected_slice.pixels = expected;
	expected_slice.stride = 4;
	expected_slice.width = 1;
	expected_slice.height = 1;
	expected_slice.format = DD_PIXEL_BGRX8;
	metadata = lf_convert_apple_gain_map(expected_slice, 4.0);
	DD_EXPECT(t, gain.frame.has_gain_map && same_gain_map(&gain.frame.gain_map, &metadata));
	if (gain.memory != NULL && gain.frame.width == 16 && gain.frame.height == 8)
	{
		DD_EXPECT(t, lfp_sink_row(&gain, 2)[3 * 4] == expected[0] && lfp_sink_row(&gain, 2)[3 * 4 + 1] == expected[1] &&
		                 lfp_sink_row(&gain, 7)[15 * 4 + 2] == expected[2]);
	}
	lfp_sink_free(&gain);

	/* The picture decodes as it would without one. */
	DD_EXPECT_OK(t, lfe_decode(t, file, NULL, &shown, &outcome));
	DD_EXPECT(t, shown.frame.width == 32 && !shown.frame.has_gain_map);
	lfp_sink_free(&shown);

	/* A headroom that brightens nothing gives no gain map to apply. */
	DD_EXPECT(t, lfe_decode(t, apple_style(t, 200, "1"), &options, &flat, &outcome) != DD_OK);
	lfp_sink_free(&flat);
	lft_end(t);
}

static const dd_test_case encode_avif_cases[] = {
	{"avif_encodes_lossily_red_and_blue_where_they_were_smaller_at_a_lower_quality",
     avif_encodes_lossily_red_and_blue_where_they_were_smaller_at_a_lower_quality},
	{"avif_encodes_losslessly_alpha_and_all_and_ten_bits_a_sample_from_sixteen",
     avif_encodes_losslessly_alpha_and_all_and_ten_bits_a_sample_from_sixteen},
	{"avif_gives_its_exif_and_xmp_as_items_turned_by_its_images_rotation_as_the_exif_says",
     avif_gives_its_exif_and_xmp_as_items_turned_by_its_images_rotation_as_the_exif_says},
	{"avif_refuses_to_encode_from_nothing_or_from_pixels_it_does_not_take",
     avif_refuses_to_encode_from_nothing_or_from_pixels_it_does_not_take},
	{"avif_writes_twelve_bits_a_sample_and_an_hdr_pictures_description_in_place_of_its_profile",
     avif_writes_twelve_bits_a_sample_and_an_hdr_pictures_description_in_place_of_its_profile},
	{"avif_writes_its_gain_map_as_libavif_does_and_decodes_it_back_turned_as_the_picture_is",
     avif_writes_its_gain_map_as_libavif_does_and_decodes_it_back_turned_as_the_picture_is},
	{"apples_hdr_gain_map_decodes_with_its_values_in_iso_21496_1s_terms_its_headroom_from_its_xmp",
     apples_hdr_gain_map_decodes_with_its_values_in_iso_21496_1s_terms_its_headroom_from_its_xmp},
};

const dd_test_suite lf_encode_avif_suite = {"encode_avif", encode_avif_cases,
                                            sizeof encode_avif_cases / sizeof encode_avif_cases[0]};
