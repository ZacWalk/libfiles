// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The camera raw codecs libfiles builds for its consumers work as their own APIs promise: LibRaw opening and
// developing the DNG SDK's own sample DNGs through the SDK - a JPEG XL compressed one among them, which LibRaw cannot
// read alone - and the SDK's XMP read and written through libfiles' XMP data model, its backend. LibRaw and the SDK are
// C++, reached through raw_reference.h. The samples are read from the DNG SDK's sample_files folder, which the run
// names as its --data folder: without it those cases skip. Built only with LibRaw.

#include "lf_test_support.h"
#include "raw_reference.h"

#include "libfiles/xmp.h"

#include <string.h>

static void dng_sdks_sample_dngs_develop_with_libraw_through_the_dng_sdk(dd_test* t)
{
	static const char* const names[3] = {"05_PGTM2_unsigned8.dng", "06_PGTM2_unsigned16.dng", "08_PGTM2_float32.dng"};
	dd_view_u8 file;
	lfr_developed d;
	size_t k;

	lft_begin(t);
	for (k = 0; k < 3; ++k)
	{
		if (!lft_fixture(t, names[k], &file))
		{
			lft_end(t);
			return;
		}
		d = lfr_develop_half(file);
		if (!DD_EXPECT(t, d.opened && d.dng && d.unpacked && d.processed))
		{
			dd_test_note(t, names[k]);
		}
		DD_EXPECT(t, d.width > 0 && d.height > 0);
		DD_EXPECT_EQ_I64(t, 3, d.colors);
	}

	/* Cut short, it does not develop. */
	if (lft_fixture(t, names[0], &file))
	{
		d = lfr_develop_half(lft_cut(file, file.len / 3));
		DD_EXPECT(t, !(d.opened && d.unpacked && d.processed && d.width > 0));
	}
	lft_end(t);
}

/* Only where libjxl is optimised: unoptimised, decoding the sample's 4667 x 7000 image takes it a minute and a half,
   and the route from LibRaw through the SDK to libjxl is the same in either build. */
static void jxl_compressed_dng_develops_which_libraw_hands_to_the_dng_sdk_and_libjxl(dd_test* t)
{
	dd_view_u8 file;
	lfr_developed d;

	if (!lfr_optimised())
	{
		dd_test_skip(t, "an unoptimised libjxl takes minutes over this sample");
		return;
	}
	lft_begin(t);
	if (lft_fixture(t, "02_jxl_linear_raw_float.dng", &file))
	{
		d = lfr_develop_half(file);
		DD_EXPECT(t, d.opened && d.dng && d.unpacked && d.processed);
		DD_EXPECT(t, d.width > 0 && d.height > 0);
	}
	lft_end(t);
}

static void dng_sdks_xmp_reads_and_writes_through_libfiles_xmp_data_model(dd_test* t)
{
	static const char packet[] =
		"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
		"<rdf:Description rdf:about=\"\" xmlns:tiff=\"http://ns.adobe.com/tiff/1.0/\" tiff:Make=\"Diffractor\"/>"
		"</rdf:RDF></x:xmpmeta>";
	char make[64];
	uint8_t* serialized = NULL;
	size_t size = 0;
	lf_xmp_meta* written;
	dd_string value = dd_string_make(NULL, 0);

	lft_begin(t);
	DD_EXPECT(t, lfr_dng_xmp_round_trip(lft_str(packet), "libfiles", t->alloc, make, sizeof make, &serialized, &size));
	DD_EXPECT_STR(t, "Diffractor", dd_string_cstr(make));
	if (DD_EXPECT(t, serialized != NULL))
	{
		written = lft_xmp_parsed(t, dd_string_make(serialized, size));
		if (DD_EXPECT(t, written != NULL))
		{
			DD_EXPECT(t, lf_xmp_get_property(written, LF_XMP_NS_TIFF, (dd_string)DD_STR("Make"), &value, NULL));
			DD_EXPECT_STR(t, "Diffractor", value);
			DD_EXPECT(t, lf_xmp_get_property(written, LF_XMP_NS_TIFF, (dd_string)DD_STR("Model"), &value, NULL));
			DD_EXPECT_STR(t, "libfiles", value);
		}
		dd_free(t->alloc, serialized, size);
	}
	lft_end(t);
}

static const dd_test_case raw_codec_cases[] = {
	{"dng_sdks_sample_dngs_develop_with_libraw_through_the_dng_sdk",
     dng_sdks_sample_dngs_develop_with_libraw_through_the_dng_sdk},
	{"jxl_compressed_dng_develops_which_libraw_hands_to_the_dng_sdk_and_libjxl",
     jxl_compressed_dng_develops_which_libraw_hands_to_the_dng_sdk_and_libjxl},
	{"dng_sdks_xmp_reads_and_writes_through_libfiles_xmp_data_model",
     dng_sdks_xmp_reads_and_writes_through_libfiles_xmp_data_model},
};

const dd_test_suite lf_raw_codec_suite = {"raw_codec", raw_codec_cases,
                                          sizeof raw_codec_cases / sizeof raw_codec_cases[0]};
