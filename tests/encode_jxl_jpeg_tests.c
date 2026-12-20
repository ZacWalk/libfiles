// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Repacking JPEGs as JPEG XLs and giving them back: a JPEG repacked without loss, its EXIF and XMP in plain
// boxes and its IPTC kept only for the JPEG given back, byte for byte; what libjxl cannot keep left unrepacked, and no
// JPEG given back from a JPEG XL made from pixels; and how a JPEG XL was compressed. Built only with libjpeg-turbo and
// libjxl.

#include "lf_encode_support.h"
#include "lf_pixels_support.h"
#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"

#include <string.h>

/* The four-character types of a JPEG XL container's boxes, in order, each followed by a space, in the test's arena. */
static dd_string box_types(dd_view_u8 file)
{
	lft_buf b = lft_builder();
	size_t pos = 12;

	while (pos + 8 <= file.len)
	{
		uint64_t size = (uint64_t)file.p[pos] << 24 | (uint64_t)file.p[pos + 1] << 16 | (uint64_t)file.p[pos + 2] << 8 |
		                (uint64_t)file.p[pos + 3];
		size_t i;

		lft_put(&b, dd_view_u8_make(file.p + pos + 4, 4));
		lft_put_u8(&b, ' ');
		if (size == 1 && pos + 16 <= file.len)
		{
			size = 0;
			for (i = 0; i < 8; ++i)
			{
				size = size << 8 | file.p[pos + 8 + i];
			}
		}
		if (size < 8 || size > file.len - pos)
		{
			break;
		}
		pos += (size_t)size;
	}
	return dd_string_make(b.p, b.len);
}

static bool has_box(dd_string types, const char* type)
{
	const size_t n = strlen(type);
	size_t i;

	for (i = 0; i + n <= types.len; i += 5)
	{
		if (memcmp(types.p + i, type, n) == 0)
		{
			return true;
		}
	}
	return false;
}

/* The JPEG a JPEG XL gives back, in the test's arena: empty for one made from pixels. */
static dd_view_u8 reconstruct_jpeg(dd_test* t, dd_view_u8 jxl)
{
	dd_memory_file file;
	dd_file_writer writer;
	dd_error error;

	dd_memory_file_growable(&file, lft_arena());
	writer = dd_memory_file_writer(&file);
	memset(&error, 0, sizeof error);
	if (lf_reconstruct_jpeg(jxl, t->alloc, NULL, &writer, &error) != DD_OK)
	{
		return dd_view_u8_make(NULL, 0);
	}
	return dd_memory_file_bytes(&file);
}

static void jpeg_repacks_as_a_jpeg_xl_that_gives_it_back_byte_for_byte_its_exif_and_xmp_in_boxes_of_their_own(
	dd_test* t)
{
	lf_embedded_metadata metadata;
	lfe_picture picture;
	dd_view_u8 jpeg;
	lfe_encoded repacked;
	dd_string types;
	const lf_scan_parts* scanned;
	lfp_sink from_jpeg;
	lfp_sink from_jxl;
	lf_decode_outcome outcome;

	lft_begin(t);
	memset(&metadata, 0, sizeof metadata);
	metadata.exif = lfe_tiff_with_orientation(6);
	metadata.xmp = lft_str("<x:xmpmeta xmlns:x='adobe:ns:meta/'/>");
	metadata.iptc = lft_u8s(8, 0x1C, 0x02, 0x05, 0x00, 0x03, 'c', 'a', 't');
	picture = lfe_gradient(64, 48, DD_PIXEL_BGRX8);
	jpeg = lfe_jpeg_of(t, &picture, DD_ORIENTATION_RIGHT_TOP, &metadata, NULL);
	lfe_transcode_jpeg_to_jxl(t, jpeg, &repacked);
	DD_EXPECT(t, repacked.data.len != 0);
	DD_EXPECT_EQ_U64(t, 0, repacked.notes.count);
	DD_EXPECT_BYTES(t, jpeg, reconstruct_jpeg(t, repacked.data));

	/* Plain boxes, which a reader without Brotli finds, and the IPTC kept only for the JPEG given back. */
	types = box_types(repacked.data);
	DD_EXPECT(t, has_box(types, "jbrd "));
	DD_EXPECT(t, has_box(types, "Exif "));
	DD_EXPECT(t, has_box(types, "xml "));
	DD_EXPECT(t, !has_box(types, "brob "));

	scanned = lft_scan_pack(t, repacked.data, NULL);
	if (DD_EXPECT(t, scanned != NULL))
	{
		DD_EXPECT(t, (scanned->record.flags & LF_SCAN_SUCCESS) != 0);
		DD_EXPECT(t, (scanned->record.flags & LF_SCAN_HAS_ORIENTATION) != 0 && scanned->record.orientation == 6);
		DD_EXPECT_BYTES(t, metadata.exif, lf_scan_parts_bytes(scanned, LF_PART_EXIF));
		DD_EXPECT_BYTES(t, metadata.xmp, lf_scan_parts_bytes(scanned, LF_PART_XMP));
		DD_EXPECT_EQ_U64(t, 0, lf_scan_parts_bytes(scanned, LF_PART_IPTC).len);
	}

	/* Its picture is the JPEG's, decoded by libjxl rather than libjpeg-turbo. */
	DD_EXPECT_OK(t, lfe_decode(t, jpeg, NULL, &from_jpeg, &outcome));
	DD_EXPECT_OK(t, lfe_decode(t, repacked.data, NULL, &from_jxl, &outcome));
	DD_EXPECT_EQ_U64(t, picture.width, from_jxl.frame.width);
	DD_EXPECT_EQ_U64(t, picture.height, from_jxl.frame.height);
	DD_EXPECT(t, lfe_mean_difference(&picture, &from_jxl) < 3.0);
	lfp_sink_free(&from_jxl);
	lfp_sink_free(&from_jpeg);
	lft_end(t);
}

static void jpeg_xl_repacks_nothing_libjxl_cannot_keep_and_gives_back_no_jpeg_from_one_made_from_pixels(dd_test* t)
{
	const lf_jxl_options options = lf_jxl_options_default();
	lfe_picture picture;
	lfe_picture small;
	dd_view_u8 jpeg;
	dd_view_u8 refused[2];
	dd_view_u8 files[3];
	lfe_encoded repacked;
	lfe_encoded pixels_file;
	dd_image_view view;
	size_t k;

	lft_begin(t);
	picture = lfe_gradient(64, 48, DD_PIXEL_BGRX8);
	jpeg = lfe_jpeg_of(t, &picture, DD_ORIENTATION_TOP_LEFT, NULL, NULL);
	refused[0] = lft_u8s(3, 1, 2, 3);
	refused[1] = lft_cut(jpeg, jpeg.len / 2);
	for (k = 0; k < 2; ++k)
	{
		lfe_transcode_jpeg_to_jxl(t, refused[k], &repacked);
		DD_EXPECT(t, repacked.data.len == 0);
		DD_EXPECT(t, repacked.error.text[0] != '\0');
	}

	lfe_transcode_jpeg_to_jxl(t, jpeg, &repacked);
	DD_EXPECT(t, repacked.data.len != 0);
	small = lfe_gradient(16, 16, DD_PIXEL_BGRX8);
	view = lfe_view(&small, DD_ORIENTATION_TOP_LEFT);
	lfe_encode_jxl(t, &view, NULL, &options, &pixels_file);
	files[0] = pixels_file.data;
	files[1] = lft_cut(repacked.data, repacked.data.len / 2);
	files[2] = jpeg;
	for (k = 0; k < 3; ++k)
	{
		DD_EXPECT_EQ_U64(t, 0, reconstruct_jpeg(t, files[k]).len);
	}
	lft_end(t);
}

/* A JPEG XL written again as itself keeps how it was compressed: losslessly where libjxl coded its colour as the file
   describes it - which a JPEG repacked as one is too, but holding that JPEG's loss, so it is lossy. */
static void jpeg_xl_says_whether_it_was_compressed_losslessly(dd_test* t)
{
	lf_jxl_options exact = lf_jxl_options_default();
	const lf_jxl_options lossy_options = lf_jxl_options_default();
	lfe_picture picture;
	lfe_picture source;
	dd_image_view view;
	lfe_encoded exact_file;
	lfe_encoded lossy_file;
	lfe_encoded repacked;
	lf_jxl_compression read;

	lft_begin(t);
	picture = lfe_gradient(32, 24, DD_PIXEL_BGRX8);
	view = lfe_view(&picture, DD_ORIENTATION_TOP_LEFT);
	exact.lossless = true;
	lfe_encode_jxl(t, &view, NULL, &exact, &exact_file);
	memset(&read, 0, sizeof read);
	DD_EXPECT(t, lf_read_jxl_compression(exact_file.data, t->alloc, &read) && read.lossless);
	lfe_encode_jxl(t, &view, NULL, &lossy_options, &lossy_file);
	memset(&read, 0, sizeof read);
	DD_EXPECT(t, lf_read_jxl_compression(lossy_file.data, t->alloc, &read) && !read.lossless);

	source = lfe_gradient(64, 48, DD_PIXEL_BGRX8);
	lfe_transcode_jpeg_to_jxl(t, lfe_jpeg_of(t, &source, DD_ORIENTATION_TOP_LEFT, NULL, NULL), &repacked);
	DD_EXPECT(t, repacked.data.len != 0);
	memset(&read, 0, sizeof read);
	DD_EXPECT(t, lf_read_jxl_compression(repacked.data, t->alloc, &read) && !read.lossless);

	DD_EXPECT(t, !lf_read_jxl_compression(lft_u8s(3, 1, 2, 3), t->alloc, &read));
	lft_end(t);
}

static const dd_test_case encode_jxl_from_jpeg_cases[] = {
	{"jpeg_repacks_as_a_jpeg_xl_that_gives_it_back_byte_for_byte_its_exif_and_xmp_in_boxes_of_their_own",
     jpeg_repacks_as_a_jpeg_xl_that_gives_it_back_byte_for_byte_its_exif_and_xmp_in_boxes_of_their_own},
	{"jpeg_xl_repacks_nothing_libjxl_cannot_keep_and_gives_back_no_jpeg_from_one_made_from_pixels",
     jpeg_xl_repacks_nothing_libjxl_cannot_keep_and_gives_back_no_jpeg_from_one_made_from_pixels},
	{"jpeg_xl_says_whether_it_was_compressed_losslessly", jpeg_xl_says_whether_it_was_compressed_losslessly},
};

const dd_test_suite lf_encode_jxl_from_jpeg_suite = {"encode_jxl_from_jpeg", encode_jxl_from_jpeg_cases,
                                                     sizeof encode_jxl_from_jpeg_cases /
                                                         sizeof encode_jxl_from_jpeg_cases[0]};
