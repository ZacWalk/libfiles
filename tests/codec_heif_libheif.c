// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: libheif, as libfiles builds it, works as its own API promises: it decodes HEVC with libde265 and AV1 with
// dav1d - libheif's own examples, read from libheif's source tree, which the run names as its --data folder - and has
// no FFmpeg decoder of its own; and it round-trips an image through its uncompressed codec exactly. A fenced file: it
// calls libheif directly, whose errors come back as values. Built only with libheif.

#include "lf_test_support.h"

#include <string.h>

#include <libheif/heif.h>

static bool has_decoder(enum heif_compression_format format, const char* id)
{
	const struct heif_decoder_descriptor* descriptors[16] = {NULL};
	int count;
	int i;

	count = heif_get_decoder_descriptors(format, descriptors, 16);
	for (i = 0; i < count; ++i)
	{
		if (strcmp(heif_decoder_descriptor_get_id_name(descriptors[i]), id) == 0)
		{
			return true;
		}
	}
	return false;
}

/* The primary image as interleaved RGBA, through whichever decoder libheif picks, appended to rgba. */
static bool decode_primary(dd_view_u8 file, lft_buf* rgba, int* width, int* height)
{
	struct heif_context* ctx = heif_context_alloc();
	struct heif_image_handle* handle = NULL;
	struct heif_image* image = NULL;
	bool ok = false;

	*width = 0;
	*height = 0;
	if (ctx != NULL && heif_context_read_from_memory_without_copy(ctx, file.p, file.len, NULL).code == heif_error_Ok &&
	    heif_context_get_primary_image_handle(ctx, &handle).code == heif_error_Ok &&
	    heif_decode_image(handle, &image, heif_colorspace_RGB, heif_chroma_interleaved_RGBA, NULL).code ==
	        heif_error_Ok)
	{
		int stride = 0;
		const uint8_t* plane = heif_image_get_plane_readonly(image, heif_channel_interleaved, &stride);
		int y;

		*width = heif_image_get_width(image, heif_channel_interleaved);
		*height = heif_image_get_height(image, heif_channel_interleaved);
		for (y = 0; plane != NULL && y < *height; ++y)
		{
			lft_put(rgba, dd_view_u8_make(plane + (size_t)y * (size_t)stride, (size_t)*width * 4));
		}
		ok = plane != NULL && !rgba->failed;
	}
	if (image != NULL)
	{
		heif_image_release(image);
	}
	if (handle != NULL)
	{
		heif_image_handle_release(handle);
	}
	if (ctx != NULL)
	{
		heif_context_free(ctx);
	}
	return ok;
}

static void libheif_decodes_hevc_with_libde265_and_av1_with_dav1d_and_has_no_ffmpeg_decoder_of_its_own(dd_test* t)
{
	static const char* const names[2] = {"examples/example.heic", "examples/example.avif"};
	size_t k;

	DD_EXPECT(t, has_decoder(heif_compression_HEVC, "libde265"));
	DD_EXPECT(t, has_decoder(heif_compression_AV1, "dav1d"));
	DD_EXPECT(t, !has_decoder(heif_compression_HEVC, "ffmpeg"));
	DD_EXPECT(t, (heif_have_encoder_for_format(heif_compression_AV1) != 0) == (LF_HAS_AVIF_ENCODE != 0));

	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		lft_buf rgba = lft_builder();
		dd_view_u8 file;
		int width = 0;
		int height = 0;
		bool distinct = false;
		size_t i;

		if (!lft_fixture(t, names[k], &file))
		{
			break;
		}
		DD_EXPECT(t, file.len > 10000);
		DD_EXPECT(t, decode_primary(file, &rgba, &width, &height));
		DD_EXPECT(t, width > 100 && height > 100);

		/* A photograph: not one colour. */
		for (i = 4; i < rgba.len && !distinct; i += 4)
		{
			distinct = rgba.p[i] != rgba.p[0];
		}
		DD_EXPECT(t, distinct);
	}
	lft_end(t);
}

static struct heif_error write_to(struct heif_context* ctx, const void* data, size_t size, void* userdata)
{
	struct heif_error ok;

	(void)ctx;
	lft_put((lft_buf*)userdata, dd_view_u8_make((const uint8_t*)data, size));
	ok.code = heif_error_Ok;
	ok.subcode = heif_suberror_Unspecified;
	ok.message = "";
	return ok;
}

/* The image, as libheif writes it through its uncompressed codec, appended to file. */
static bool write_uncompressed(struct heif_image* image, lft_buf* file)
{
	struct heif_context* ctx = heif_context_alloc();
	struct heif_encoder* encoder = NULL;
	struct heif_writer writer;
	bool ok;

	if (ctx == NULL)
	{
		return false;
	}
	ok = heif_context_get_encoder_for_format(ctx, heif_compression_uncompressed, &encoder).code == heif_error_Ok &&
	     heif_context_encode_image(ctx, image, encoder, NULL, NULL).code == heif_error_Ok;
	if (encoder != NULL)
	{
		heif_encoder_release(encoder);
	}
	if (ok)
	{
		memset(&writer, 0, sizeof writer);
		writer.writer_api_version = 1;
		writer.write = write_to;
		ok = heif_context_write(ctx, &writer, file).code == heif_error_Ok && !file->failed;
	}
	heif_context_free(ctx);
	return ok;
}

static void libheif_round_trips_an_image_through_its_uncompressed_codec_exactly(dd_test* t)
{
	const int width = 19;
	const int height = 11;
	struct heif_image* image = NULL;
	lft_buf rgba;
	lft_buf file;
	lft_buf decoded;
	int stride = 0;
	uint8_t* plane = NULL;
	int decoded_width = 0;
	int decoded_height = 0;
	int x;
	int y;

	lft_begin(t);
	rgba = lft_builder();
	file = lft_builder();
	decoded = lft_builder();
	DD_EXPECT(t, heif_image_create(width, height, heif_colorspace_RGB, heif_chroma_interleaved_RGB, &image).code ==
	                 heif_error_Ok);
	if (image != NULL &&
	    DD_EXPECT(t, heif_image_add_plane(image, heif_channel_interleaved, width, height, 8).code == heif_error_Ok))
	{
		plane = heif_image_get_plane(image, heif_channel_interleaved, &stride);
	}
	if (DD_EXPECT(t, plane != NULL))
	{
		for (y = 0; y < height; ++y)
		{
			for (x = 0; x < width; ++x)
			{
				uint8_t* p = plane + (size_t)y * (size_t)stride + (size_t)x * 3;
				p[0] = (uint8_t)(x * 13);
				p[1] = (uint8_t)(y * 23);
				p[2] = (uint8_t)(x * y);
				lft_put_u8(&rgba, p[0]);
				lft_put_u8(&rgba, p[1]);
				lft_put_u8(&rgba, p[2]);
				lft_put_u8(&rgba, 255);
			}
		}
		DD_EXPECT(t, write_uncompressed(image, &file));
		DD_EXPECT(t, decode_primary(lft_buf_view(&file), &decoded, &decoded_width, &decoded_height));
		DD_EXPECT(t, decoded_width == width && decoded_height == height);
		DD_EXPECT_BYTES(t, lft_buf_view(&rgba), lft_buf_view(&decoded));
	}
	if (image != NULL)
	{
		heif_image_release(image);
	}
	lft_end(t);
}

static const dd_test_case codec_heif_cases[] = {
	{"libheif_decodes_hevc_with_libde265_and_av1_with_dav1d_and_has_no_ffmpeg_decoder_of_its_own",
     libheif_decodes_hevc_with_libde265_and_av1_with_dav1d_and_has_no_ffmpeg_decoder_of_its_own},
	{"libheif_round_trips_an_image_through_its_uncompressed_codec_exactly",
     libheif_round_trips_an_image_through_its_uncompressed_codec_exactly},
};

const dd_test_suite lf_codec_heif_suite = {"codec_heif", codec_heif_cases,
                                           sizeof codec_heif_cases / sizeof codec_heif_cases[0]};
