// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: libwebp, as libfiles builds it, works as its own API promises: lossless round trips exactly and lossy
// closely, libfiles' scanner reads what it wrote, and its mux adds a chunk its demux finds. A fenced file: it calls
// libwebp directly, and gives back what libwebp allocates with libwebp's own free functions. Built only with libwebp.

#include "lf_test_support.h"

#include "libfiles/scan.h"

#include <string.h>

#include <webp/decode.h>
#include <webp/demux.h>
#include <webp/encode.h>
#include <webp/mux.h>

static void libwebp_round_trips_lossless_exactly_and_lossy_closely_and_libfiles_scanner_reads_what_it_wrote(dd_test* t)
{
	const int width = 37;
	const int height = 23;
	dd_slice_u8 bgra;
	uint8_t* lossless = NULL;
	uint8_t* lossy = NULL;
	size_t lossless_size;
	size_t lossy_size;
	dd_view_u8 file;
	WebPBitstreamFeatures features;
	lf_scan_record scanned;
	int w = 0;
	int h = 0;
	size_t i;

	lft_begin(t);
	bgra = lft_dup(lft_zeros((size_t)width * (size_t)height * 4));
	for (i = 0; i < bgra.len; ++i)
	{
		const size_t pixel = i / 4;
		const size_t x = pixel % (size_t)width;
		const size_t y = pixel / (size_t)width;
		bgra.p[i] = i % 4 == 3   ? (uint8_t)255
		            : i % 4 == 0 ? (uint8_t)(x * 6)
		            : i % 4 == 1 ? (uint8_t)(y * 10)
		                         : (uint8_t)90;
	}

	lossless_size = WebPEncodeLosslessBGRA(bgra.p, width, height, width * 4, &lossless);
	if (DD_EXPECT(t, lossless_size > 0 && lossless != NULL))
	{
		uint8_t* exact = WebPDecodeBGRA(lossless, lossless_size, &w, &h);
		DD_EXPECT(t, exact != NULL && w == width && h == height);
		DD_EXPECT(t, exact != NULL && memcmp(exact, bgra.p, bgra.len) == 0);
		WebPFree(exact);

		file = lft_bytes(lossless, lossless_size);
		scanned = lft_scan(t, file, NULL);
		DD_EXPECT(t, (scanned.flags & LF_SCAN_SUCCESS) != 0);
		DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_WEBP, scanned.image_format);
		DD_EXPECT_EQ_U64(t, (uint64_t)width, scanned.width);
		DD_EXPECT_EQ_U64(t, (uint64_t)height, scanned.height);
	}
	WebPFree(lossless);

	lossy_size = WebPEncodeBGRA(bgra.p, width, height, width * 4, 90.0f, &lossy);
	if (DD_EXPECT(t, lossy_size > 0 && lossy != NULL))
	{
		uint8_t* close;
		uint32_t worst = 0;

		memset(&features, 0, sizeof features);
		DD_EXPECT(t, WebPGetFeatures(lossy, lossy_size, &features) == VP8_STATUS_OK);
		DD_EXPECT_EQ_I64(t, 1, features.format);
		DD_EXPECT_EQ_I64(t, width, features.width);

		close = WebPDecodeBGRA(lossy, lossy_size, &w, &h);
		DD_EXPECT(t, close != NULL);
		for (i = 0; close != NULL && i < bgra.len; ++i)
		{
			const uint32_t d = close[i] > bgra.p[i] ? (uint32_t)(close[i] - bgra.p[i])
			                                        : (uint32_t)(bgra.p[i] - close[i]);
			worst = d > worst ? d : worst;
		}
		DD_EXPECT(t, worst <= 24);
		WebPFree(close);
	}
	WebPFree(lossy);
	lft_end(t);
}

static void libwebps_mux_adds_a_chunk_its_demux_finds(dd_test* t)
{
	static const uint8_t exif[14] = {'I', 'I', 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	uint8_t bgra[4 * 4 * 4];
	uint8_t* encoded = NULL;
	size_t size;
	WebPData image;
	WebPData chunk;
	WebPData assembled;
	WebPMux* mux;
	WebPDemuxer* demux;
	WebPChunkIterator it;

	memset(bgra, 0x80, sizeof bgra);
	size = WebPEncodeLosslessBGRA(bgra, 4, 4, 16, &encoded);
	if (!DD_EXPECT(t, size > 0 && encoded != NULL))
	{
		WebPFree(encoded);
		return;
	}

	image.bytes = encoded;
	image.size = size;
	mux = WebPMuxCreate(&image, 1);
	WebPDataInit(&assembled);
	if (DD_EXPECT(t, mux != NULL))
	{
		chunk.bytes = exif;
		chunk.size = sizeof exif;
		DD_EXPECT(t, WebPMuxSetChunk(mux, "EXIF", &chunk, 1) == WEBP_MUX_OK);
		DD_EXPECT(t, WebPMuxAssemble(mux, &assembled) == WEBP_MUX_OK);
		WebPMuxDelete(mux);
	}
	WebPFree(encoded);

	demux = WebPDemux(&assembled);
	if (DD_EXPECT(t, demux != NULL))
	{
		DD_EXPECT(t, (WebPDemuxGetI(demux, WEBP_FF_FORMAT_FLAGS) & EXIF_FLAG) != 0);
		memset(&it, 0, sizeof it);
		if (DD_EXPECT(t, WebPDemuxGetChunk(demux, "EXIF", 1, &it) != 0))
		{
			DD_EXPECT(t, it.chunk.size == sizeof exif && memcmp(it.chunk.bytes, exif, sizeof exif) == 0);
			WebPDemuxReleaseChunkIterator(&it);
		}
		WebPDemuxDelete(demux);
	}
	WebPDataClear(&assembled);
}

static const dd_test_case codec_webp_cases[] = {
	{"libwebp_round_trips_lossless_exactly_and_lossy_closely_and_libfiles_scanner_reads_what_it_wrote",
     libwebp_round_trips_lossless_exactly_and_lossy_closely_and_libfiles_scanner_reads_what_it_wrote},
	{"libwebps_mux_adds_a_chunk_its_demux_finds", libwebps_mux_adds_a_chunk_its_demux_finds},
};

const dd_test_suite lf_codec_webp_suite = {"codec_webp", codec_webp_cases,
                                           sizeof codec_webp_cases / sizeof codec_webp_cases[0]};
