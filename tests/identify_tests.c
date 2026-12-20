// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Identification: what a file's first bytes say it is, what lies past a leading ID3v2 tag, the format table -
// names, MIME types, extensions - and what this build does with each format.

#include "lf_test_support.h"

#include "libfiles/identify.h"
#include "libfiles/scan.h"

#include <string.h>

/* The first bytes given, then zeros to sixteen. */
static lf_file_type identify_head(const uint8_t* bytes, size_t n)
{
	uint8_t head[32];
	memset(head, 0, sizeof head);
	memcpy(head, bytes, n < sizeof head ? n : sizeof head);
	return lf_identify(dd_view_u8_make(head, sizeof head));
}

static void heads(dd_test* t)
{
	static const uint8_t jpeg[] = {0xFF, 0xD8, 0xFF, 0xE0};
	static const uint8_t png[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
	static const uint8_t gif[] = {'G', 'I', 'F', '8', '9', 'a'};
	static const uint8_t tiff[] = {'I', 'I', 42, 0, 8, 0, 0, 0};
	static const uint8_t psd[] = {'8', 'B', 'P', 'S', 0, 1};
	static const uint8_t wav[] = {'R', 'I', 'F', 'F', 4, 0, 0, 0, 'W', 'A', 'V', 'E'};
	static const uint8_t webp[] = {'R', 'I', 'F', 'F', 4, 0, 0, 0, 'W', 'E', 'B', 'P'};
	static const uint8_t flac[] = {'f', 'L', 'a', 'C'};
	static const uint8_t ogg[] = {'O', 'g', 'g', 'S', 0};
	static const uint8_t mkv[] = {0x1A, 0x45, 0xDF, 0xA3};
	static const uint8_t mp4[] = {0, 0, 0, 24, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm'};
	static const uint8_t id3[] = {'I', 'D', '3', 3, 0, 0, 0, 0, 0, 0};
	static const uint8_t text[] = {'h', 'e', 'l', 'l', 'o', ' ', 'w', 'o', 'r', 'l', 'd'};

	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_JPEG, identify_head(jpeg, sizeof jpeg));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_PNG, identify_head(png, sizeof png));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_GIF, identify_head(gif, sizeof gif));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_TIFF, identify_head(tiff, sizeof tiff));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_PSD, identify_head(psd, sizeof psd));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_WAV, identify_head(wav, sizeof wav));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_WEBP, identify_head(webp, sizeof webp));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_FLAC, identify_head(flac, sizeof flac));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_OGG, identify_head(ogg, sizeof ogg));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_MATROSKA, identify_head(mkv, sizeof mkv));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_MP4, identify_head(mp4, sizeof mp4));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_MPEG_AUDIO, identify_head(id3, sizeof id3));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, identify_head(text, sizeof text));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_PNG, lf_detect_image_format(dd_view_u8_make(png, sizeof png)));
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_UNKNOWN, lf_detect_image_format(dd_view_u8_make(text, sizeof text)));
}

static void past_id3(dd_test* t)
{
	lft_buf file;
	size_t tag;
	lft_file f;

	lft_buf_init(&file, t->alloc);
	tag = lft_id3_begin(&file);
	lft_id3_text(&file, "TIT2", "Song");
	lft_id3_end(&file, tag);
	lft_put_text(&file, "fLaC");
	lft_put_zeros(&file, 64);
	if (lft_buf_ok(t, &file))
	{
		lft_file_init(&f, lft_buf_view(&file));
		DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_FLAC, lf_identify_file(&f.reader));
		/* The head alone says MPEG audio. */
		DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_MPEG_AUDIO, lf_identify(lft_buf_view(&file)));
	}
	lft_buf_free(&file);

	/* A file that cannot be read is unknown. */
	{
		lft_failing_file failing;
		static const uint8_t png[16] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
		lft_failing_file_init(&failing, dd_view_u8_make(png, sizeof png), 0);
		DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, lf_identify_file(&failing.reader));
	}
}

static bool has_extension(const lf_file_type_info* info, const char* extension)
{
	size_t i;
	for (i = 0; i < info->extensions.len; ++i)
	{
		if (dd_string_eq(info->extensions.p[i], dd_string_cstr(extension)))
		{
			return true;
		}
	}
	return false;
}

static void format_table(dd_test* t)
{
	const lf_file_type_info_list all = lf_file_types();
	const lf_file_type_info* jpeg = lf_file_type_info_of(LF_FILE_TYPE_JPEG);
	size_t i;

	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_MPEG_PS, all.len);
	for (i = 0; i < all.len; ++i)
	{
		DD_EXPECT_EQ_U64(t, i + 1, all.p[i].type);
		DD_EXPECT(t, all.p[i].name.len != 0);
	}
	DD_EXPECT_STR(t, "image/jpeg", jpeg->mime_type);
	DD_EXPECT_EQ_U64(t, LF_FILE_FAMILY_IMAGE, jpeg->family);
	DD_EXPECT(t, has_extension(jpeg, ".jpg"));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_JPEG, lf_file_type_from_extension(dd_string_cstr("JPG")));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_JPEG, lf_file_type_from_extension(dd_string_cstr(".jpeg")));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_WAV, lf_file_type_from_extension(dd_string_cstr(".wav")));
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, lf_file_type_from_extension(dd_string_cstr(".xyz")));
	DD_EXPECT_EQ_U64(t, LF_FILE_FAMILY_MEDIA, lf_file_type_info_of(LF_FILE_TYPE_MP4)->family);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MP4, lf_file_type_info_of(LF_FILE_TYPE_MP4)->media);
	DD_EXPECT_EQ_U64(t, LF_IMAGE_FORMAT_UNKNOWN, lf_file_type_info_of(LF_FILE_TYPE_MP4)->image);
	DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_UNKNOWN, lf_file_type_info_of(LF_FILE_TYPE_UNKNOWN)->type);
}

static void capabilities(dd_test* t)
{
	DD_EXPECT(t, lf_supports_file_type_capability(LF_FILE_TYPE_JPEG, LF_CAPABILITY_SCAN));
	DD_EXPECT(t, lf_supports_file_type_capability(LF_FILE_TYPE_WAV, LF_CAPABILITY_SCAN_MEDIA));
	DD_EXPECT(t, !lf_supports_file_type_capability(LF_FILE_TYPE_WAV, LF_CAPABILITY_SCAN));
	DD_EXPECT(t, lf_supports_image_format_capability(LF_IMAGE_FORMAT_PNG, LF_CAPABILITY_SCAN));
	DD_EXPECT_EQ_U64(t, LF_CAPABILITY_NONE, lf_supports_file_type(LF_FILE_TYPE_UNKNOWN));
	DD_EXPECT(t, lf_can_scan(LF_IMAGE_FORMAT_JPEG));
	DD_EXPECT(t, !lf_can_scan(LF_IMAGE_FORMAT_UNKNOWN));
}

static const dd_test_case identify_cases[] = {
	{"heads", heads},
	{"past_id3", past_id3},
	{"format_table", format_table},
	{"capabilities", capabilities},
};

const dd_test_suite lf_identify_suite = {"identify", identify_cases, sizeof identify_cases / sizeof identify_cases[0]};
