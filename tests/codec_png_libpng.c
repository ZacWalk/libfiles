// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: zlib-ng and libpng, as libfiles builds them, work as their own APIs promise: zlib-ng through the zlib API,
// against libfiles' own inflate and CRC-32, and libpng's simplified API writing and reading a PNG that libfiles'
// scanner reads too. A fenced file: it calls zlib and libpng directly, whose errors come back as values. Built only
// with libpng.

#include "lf_test_support.h"
#include "zlib_internal.h"

#include "libfiles/scan.h"

#include <string.h>

#include <png.h>
#include <zlib.h>

/* Bytes that compress, but not to nothing: runs, a ramp and noise, in the test's arena. */
static dd_slice_u8 compressible(size_t size)
{
	dd_slice_u8 data = lft_dup(lft_zeros(size));
	uint32_t seed = 1;
	size_t i;

	for (i = 0; i < data.len; ++i)
	{
		seed = seed * 1664525u + 1013904223u;
		data.p[i] = (i / 64) % 3 == 0 ? (uint8_t)i : (i / 64) % 3 == 1 ? (uint8_t)0x55 : (uint8_t)(seed >> 24);
	}
	return data;
}

static void zlib_ng_compresses_and_inflates_through_the_zlib_api_and_libfiles_inflate_agrees(dd_test* t)
{
	static const int levels[4] = {0, 1, 6, 9};
	static const size_t sizes[6] = {0, 1, 7, 64, 4096, 100000};
	static const char version[] = "1.3.1.zlib-ng";
	dd_slice_u8 data;
	size_t k;

	lft_begin(t);
	DD_EXPECT(t, strncmp(zlibVersion(), version, sizeof version - 1) == 0);
	data = compressible(100000);
	if (!DD_EXPECT(t, data.p != NULL))
	{
		lft_end(t);
		return;
	}

	for (k = 0; k < 4; ++k)
	{
		uLongf bound = compressBound((uLong)data.len);
		dd_slice_u8 packed = lft_dup(lft_zeros((size_t)bound));
		dd_slice_u8 unpacked = lft_dup(lft_zeros(data.len));
		uLongf unpacked_size = (uLongf)unpacked.len;
		dd_view_u8 inflated = dd_view_u8_make(NULL, 0);

		if (packed.p == NULL || unpacked.p == NULL)
		{
			break;
		}
		DD_EXPECT_EQ_I64(t, Z_OK, compress2(packed.p, &bound, data.p, (uLong)data.len, levels[k]));
		if (levels[k] > 0)
		{
			DD_EXPECT(t, bound < data.len);
		}
		DD_EXPECT_EQ_I64(t, Z_OK, uncompress(unpacked.p, &unpacked_size, packed.p, bound));
		DD_EXPECT(t, unpacked_size == data.len && memcmp(unpacked.p, data.p, data.len) == 0);

		/* The scanners' own inflate reads what zlib-ng deflates. */
		DD_EXPECT(t, lf_zlib_inflate(dd_view_u8_make(packed.p, (size_t)bound), lft_scratch(), data.len, &inflated));
		DD_EXPECT_BYTES(t, lft_view(data), inflated);
	}

	/* The scanners' CRC-32 is zlib's, and so is the Adler-32 at the end of a zlib stream. */
	for (k = 0; k < 6; ++k)
	{
		const uint32_t ours = lf_crc32(0, dd_view_u8_make(data.p, sizes[k]));
		const uLong theirs = crc32(0, data.p, (uInt)sizes[k]);
		DD_EXPECT_EQ_U64(t, theirs, ours);
	}
	lft_end(t);
}

static void libpng_writes_and_reads_a_png_and_libfiles_scanner_reads_what_it_wrote(dd_test* t)
{
	const uint32_t width = 37;
	const uint32_t height = 23;
	dd_slice_u8 rgba;
	dd_slice_u8 file;
	dd_slice_u8 decoded;
	png_image write;
	png_image read;
	png_alloc_size_t size = 0;
	lf_scan_record scanned;
	size_t i;

	lft_begin(t);
	rgba = lft_dup(lft_zeros((size_t)width * height * 4));
	for (i = 0; i < rgba.len; ++i)
	{
		rgba.p[i] = (uint8_t)(i * 7 + (i / 4) * 3);
	}

	memset(&write, 0, sizeof write);
	write.version = PNG_IMAGE_VERSION;
	write.width = width;
	write.height = height;
	write.format = PNG_FORMAT_RGBA;
	DD_EXPECT(t, png_image_write_to_memory(&write, NULL, &size, 0, rgba.p, 0, NULL) != 0);
	file = lft_dup(lft_zeros((size_t)size));
	DD_EXPECT(t, file.p != NULL && png_image_write_to_memory(&write, file.p, &size, 0, rgba.p, 0, NULL) != 0);
	file.len = (size_t)size;
	DD_EXPECT(t, file.len > 8 && png_sig_cmp(file.p, 0, 8) == 0);

	memset(&read, 0, sizeof read);
	read.version = PNG_IMAGE_VERSION;
	if (DD_EXPECT(t, png_image_begin_read_from_memory(&read, file.p, file.len) != 0))
	{
		DD_EXPECT_EQ_U64(t, width, read.width);
		DD_EXPECT_EQ_U64(t, height, read.height);
		read.format = PNG_FORMAT_RGBA;
		decoded = lft_dup(lft_zeros((size_t)PNG_IMAGE_SIZE(read)));
		DD_EXPECT(t, png_image_finish_read(&read, NULL, decoded.p, 0, NULL) != 0);
		DD_EXPECT_BYTES(t, lft_view(rgba), lft_view(decoded));
	}

	scanned = lft_scan(t, lft_view(file), NULL);
	DD_EXPECT(t, (scanned.flags & LF_SCAN_SUCCESS) != 0);
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_PNG, scanned.image_format);
	DD_EXPECT_EQ_U64(t, width, scanned.width);
	DD_EXPECT_EQ_U64(t, height, scanned.height);
	lft_end(t);
}

static const dd_test_case codec_png_cases[] = {
	{"zlib_ng_compresses_and_inflates_through_the_zlib_api_and_libfiles_inflate_agrees",
     zlib_ng_compresses_and_inflates_through_the_zlib_api_and_libfiles_inflate_agrees},
	{"libpng_writes_and_reads_a_png_and_libfiles_scanner_reads_what_it_wrote",
     libpng_writes_and_reads_a_png_and_libfiles_scanner_reads_what_it_wrote},
};

const dd_test_suite lf_codec_png_suite = {"codec_png", codec_png_cases,
                                          sizeof codec_png_cases / sizeof codec_png_cases[0]};
