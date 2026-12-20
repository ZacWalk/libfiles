// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The format table and the one identification every operation dispatches through: each format's
// family, names, MIME type, extensions and capabilities in this build, and the order its signatures are
// tried in. What decode() and decode_document() read in this build is answered here too, from the codecs
// built, so that identifying or scanning a file links no decoder.

#include "id3_internal.h"
#include "identify_internal.h"
#include "lf_file.h"
#include "libfiles/decode.h"
#include "libfiles/document.h"
#include "libfiles/identify.h"
#include "libfiles/media.h"
#include "libfiles/scan.h"
#include "libfiles/version.h"

#include <string.h>

static const dd_string jpeg_ext[] = {DD_STR(".jpg"), DD_STR(".jpeg"), DD_STR(".jpe"), DD_STR(".jfif")};
static const dd_string png_ext[] = {DD_STR(".png")};
static const dd_string webp_ext[] = {DD_STR(".webp")};
static const dd_string gif_ext[] = {DD_STR(".gif")};
static const dd_string psd_ext[] = {DD_STR(".psd"), DD_STR(".psb")};
static const dd_string bmp_ext[] = {DD_STR(".bmp"), DD_STR(".dib")};
static const dd_string tiff_ext[] = {DD_STR(".tif"), DD_STR(".tiff")};
static const dd_string heif_ext[] = {DD_STR(".heic"), DD_STR(".heif"), DD_STR(".avif"), DD_STR(".hif")};
static const dd_string jxl_ext[] = {DD_STR(".jxl")};
static const dd_string pcx_ext[] = {DD_STR(".pcx")};
static const dd_string wpg_ext[] = {DD_STR(".wpg")};
static const dd_string mp4_ext[] = {DD_STR(".mp4"), DD_STR(".m4v"), DD_STR(".m4a"), DD_STR(".m4b"),
                                    DD_STR(".mov"), DD_STR(".qt"),  DD_STR(".3gp"), DD_STR(".3g2")};
static const dd_string mkv_ext[] = {DD_STR(".mkv"), DD_STR(".mka"), DD_STR(".mks"), DD_STR(".webm")};
static const dd_string avi_ext[] = {DD_STR(".avi")};
static const dd_string wav_ext[] = {DD_STR(".wav"), DD_STR(".wave")};
static const dd_string aiff_ext[] = {DD_STR(".aif"), DD_STR(".aiff"), DD_STR(".aifc")};
static const dd_string asf_ext[] = {DD_STR(".wmv"), DD_STR(".wma"), DD_STR(".asf")};
static const dd_string mpa_ext[] = {DD_STR(".mp3"), DD_STR(".mp2"), DD_STR(".mp1"), DD_STR(".mpa")};
static const dd_string flac_ext[] = {DD_STR(".flac")};
static const dd_string ogg_ext[] = {DD_STR(".ogg"), DD_STR(".oga"), DD_STR(".ogv"), DD_STR(".opus"), DD_STR(".spx")};
static const dd_string flv_ext[] = {DD_STR(".flv")};
static const dd_string ts_ext[] = {DD_STR(".ts"), DD_STR(".m2ts"), DD_STR(".mts"), DD_STR(".m2t")};
static const dd_string ps_ext[] = {DD_STR(".mpg"), DD_STR(".mpeg"), DD_STR(".m2p"),
                                   DD_STR(".vob"), DD_STR(".mod"),  DD_STR(".tod")};

/* The capabilities a row holds in any build - what the table says of the format itself - and what the build adds to
   each still format: the decoders it holds, and the document readers. These follow lf_can_decode and
   lf_can_decode_document below, which say the same at run time. */
enum
{
	CAP_SCAN = LF_CAPABILITY_SCAN,
	CAP_DECODE = LF_CAPABILITY_DECODE,
	CAP_DOCUMENT = LF_CAPABILITY_DECODE_DOCUMENT,
	CAP_MEDIA = LF_CAPABILITY_SCAN_MEDIA | LF_CAPABILITY_READ_PACKET,
	CAP_UPDATED = LF_CAPABILITY_READ_PACKET | LF_CAPABILITY_UPDATE,
	BUILT_JPEG = CAP_SCAN | (LF_HAS_JPEG != 0 ? CAP_DECODE | CAP_DOCUMENT : 0),
	BUILT_PNG = CAP_SCAN | (LF_HAS_PNG != 0 ? CAP_DECODE | CAP_DOCUMENT : 0),
	BUILT_WEBP = CAP_SCAN | (LF_HAS_WEBP != 0 ? CAP_DECODE : 0),
	BUILT_GIF = CAP_SCAN | (LF_HAS_GIF != 0 ? CAP_DOCUMENT : 0),
	BUILT_PSD = CAP_SCAN | CAP_DECODE | CAP_DOCUMENT,
	BUILT_BMP = CAP_SCAN | CAP_DOCUMENT,
	BUILT_TIFF = CAP_SCAN | (LF_HAS_TIFF != 0 ? CAP_DOCUMENT : 0),
	BUILT_HEIF = CAP_SCAN | (LF_HAS_HEIF != 0 ? CAP_DECODE : 0),
	BUILT_JXL = CAP_SCAN | (LF_HAS_JXL != 0 ? CAP_DECODE : 0),
	BUILT_PCX = CAP_DOCUMENT,
	BUILT_WPG = CAP_DOCUMENT
};

/* Indexed by lf_file_type: unknown first, then each type at its own index. */
static const lf_file_type_info rows[] = {
	{.type = LF_FILE_TYPE_UNKNOWN},
	{.type = LF_FILE_TYPE_JPEG,
     .family = LF_FILE_FAMILY_IMAGE,
     .name = DD_STR("JPEG"),
     .mime_type = DD_STR("image/jpeg"),
     .extensions = {jpeg_ext, sizeof jpeg_ext / sizeof jpeg_ext[0]},
     .image = LF_IMAGE_FORMAT_JPEG,
     .media = LF_MEDIA_FORMAT_UNKNOWN,
     .update_format = LF_FILE_FORMAT_JPEG,
     .capabilities = CAP_SCAN | CAP_UPDATED | BUILT_JPEG},
	{.type = LF_FILE_TYPE_PNG,
     .family = LF_FILE_FAMILY_IMAGE,
     .name = DD_STR("PNG"),
     .mime_type = DD_STR("image/png"),
     .extensions = {png_ext, sizeof png_ext / sizeof png_ext[0]},
     .image = LF_IMAGE_FORMAT_PNG,
     .media = LF_MEDIA_FORMAT_UNKNOWN,
     .update_format = LF_FILE_FORMAT_PNG,
     .capabilities = CAP_SCAN | CAP_UPDATED | BUILT_PNG},
	{.type = LF_FILE_TYPE_WEBP,
     .family = LF_FILE_FAMILY_IMAGE,
     .name = DD_STR("WebP"),
     .mime_type = DD_STR("image/webp"),
     .extensions = {webp_ext, sizeof webp_ext / sizeof webp_ext[0]},
     .image = LF_IMAGE_FORMAT_WEBP,
     .media = LF_MEDIA_FORMAT_UNKNOWN,
     .update_format = LF_FILE_FORMAT_WEBP,
     .capabilities = CAP_SCAN | CAP_UPDATED | BUILT_WEBP},
	{.type = LF_FILE_TYPE_GIF,
     .family = LF_FILE_FAMILY_IMAGE,
     .name = DD_STR("GIF"),
     .mime_type = DD_STR("image/gif"),
     .extensions = {gif_ext, sizeof gif_ext / sizeof gif_ext[0]},
     .image = LF_IMAGE_FORMAT_GIF,
     .media = LF_MEDIA_FORMAT_UNKNOWN,
     .update_format = LF_FILE_FORMAT_GIF,
     .capabilities = CAP_SCAN | CAP_UPDATED | BUILT_GIF},
	{.type = LF_FILE_TYPE_PSD,
     .family = LF_FILE_FAMILY_IMAGE,
     .name = DD_STR("Photoshop"),
     .mime_type = DD_STR("image/vnd.adobe.photoshop"),
     .extensions = {psd_ext, sizeof psd_ext / sizeof psd_ext[0]},
     .image = LF_IMAGE_FORMAT_PSD,
     .media = LF_MEDIA_FORMAT_UNKNOWN,
     .update_format = LF_FILE_FORMAT_PSD,
     .capabilities = CAP_SCAN | CAP_UPDATED | BUILT_PSD},
	{.type = LF_FILE_TYPE_BMP,
     .family = LF_FILE_FAMILY_IMAGE,
     .name = DD_STR("BMP"),
     .mime_type = DD_STR("image/bmp"),
     .extensions = {bmp_ext, sizeof bmp_ext / sizeof bmp_ext[0]},
     .image = LF_IMAGE_FORMAT_BMP,
     .media = LF_MEDIA_FORMAT_UNKNOWN,
     .update_format = LF_FILE_FORMAT_UNKNOWN,
     .capabilities = BUILT_BMP},
	{.type = LF_FILE_TYPE_TIFF,
     .family = LF_FILE_FAMILY_IMAGE,
     .name = DD_STR("TIFF"),
     .mime_type = DD_STR("image/tiff"),
     .extensions = {tiff_ext, sizeof tiff_ext / sizeof tiff_ext[0]},
     .image = LF_IMAGE_FORMAT_TIFF,
     .media = LF_MEDIA_FORMAT_UNKNOWN,
     .update_format = LF_FILE_FORMAT_TIFF,
     .capabilities = CAP_SCAN | CAP_UPDATED | BUILT_TIFF},
	{.type = LF_FILE_TYPE_HEIF,
     .family = LF_FILE_FAMILY_IMAGE,
     .name = DD_STR("HEIF and AVIF"),
     .mime_type = DD_STR("image/heif"),
     .extensions = {heif_ext, sizeof heif_ext / sizeof heif_ext[0]},
     .image = LF_IMAGE_FORMAT_HEIF,
     .media = LF_MEDIA_FORMAT_UNKNOWN,
     .update_format = LF_FILE_FORMAT_HEIF,
     .capabilities = CAP_UPDATED | BUILT_HEIF},
	{.type = LF_FILE_TYPE_JXL,
     .family = LF_FILE_FAMILY_IMAGE,
     .name = DD_STR("JPEG XL"),
     .mime_type = DD_STR("image/jxl"),
     .extensions = {jxl_ext, sizeof jxl_ext / sizeof jxl_ext[0]},
     .image = LF_IMAGE_FORMAT_JXL,
     .media = LF_MEDIA_FORMAT_UNKNOWN,
     .update_format = LF_FILE_FORMAT_JXL,
     .capabilities = CAP_UPDATED | BUILT_JXL},
	{.type = LF_FILE_TYPE_PCX,
     .family = LF_FILE_FAMILY_IMAGE,
     .name = DD_STR("PCX"),
     .mime_type = DD_STR("image/vnd.zbrush.pcx"),
     .extensions = {pcx_ext, sizeof pcx_ext / sizeof pcx_ext[0]},
     .image = LF_IMAGE_FORMAT_PCX,
     .media = LF_MEDIA_FORMAT_UNKNOWN,
     .update_format = LF_FILE_FORMAT_UNKNOWN,
     .capabilities = BUILT_PCX},
	{.type = LF_FILE_TYPE_WPG,
     .family = LF_FILE_FAMILY_IMAGE,
     .name = DD_STR("WordPerfect Graphics"),
     .mime_type = DD_STR("image/x-wpg"),
     .extensions = {wpg_ext, sizeof wpg_ext / sizeof wpg_ext[0]},
     .image = LF_IMAGE_FORMAT_WPG,
     .media = LF_MEDIA_FORMAT_UNKNOWN,
     .update_format = LF_FILE_FORMAT_UNKNOWN,
     .capabilities = BUILT_WPG},
	{.type = LF_FILE_TYPE_MP4,
     .family = LF_FILE_FAMILY_MEDIA,
     .name = DD_STR("MP4 and QuickTime"),
     .mime_type = DD_STR("video/mp4"),
     .extensions = {mp4_ext, sizeof mp4_ext / sizeof mp4_ext[0]},
     .image = LF_IMAGE_FORMAT_UNKNOWN,
     .media = LF_MEDIA_FORMAT_MP4,
     .update_format = LF_FILE_FORMAT_MP4,
     .capabilities = CAP_MEDIA | CAP_UPDATED},
	{.type = LF_FILE_TYPE_MATROSKA,
     .family = LF_FILE_FAMILY_MEDIA,
     .name = DD_STR("Matroska and WebM"),
     .mime_type = DD_STR("video/x-matroska"),
     .extensions = {mkv_ext, sizeof mkv_ext / sizeof mkv_ext[0]},
     .image = LF_IMAGE_FORMAT_UNKNOWN,
     .media = LF_MEDIA_FORMAT_MATROSKA,
     .update_format = LF_FILE_FORMAT_UNKNOWN,
     .capabilities = LF_CAPABILITY_SCAN_MEDIA},
	{.type = LF_FILE_TYPE_AVI,
     .family = LF_FILE_FAMILY_MEDIA,
     .name = DD_STR("AVI"),
     .mime_type = DD_STR("video/x-msvideo"),
     .extensions = {avi_ext, sizeof avi_ext / sizeof avi_ext[0]},
     .image = LF_IMAGE_FORMAT_UNKNOWN,
     .media = LF_MEDIA_FORMAT_AVI,
     .update_format = LF_FILE_FORMAT_RIFF,
     .capabilities = CAP_MEDIA | CAP_UPDATED},
	{.type = LF_FILE_TYPE_WAV,
     .family = LF_FILE_FAMILY_MEDIA,
     .name = DD_STR("WAV"),
     .mime_type = DD_STR("audio/wav"),
     .extensions = {wav_ext, sizeof wav_ext / sizeof wav_ext[0]},
     .image = LF_IMAGE_FORMAT_UNKNOWN,
     .media = LF_MEDIA_FORMAT_WAV,
     .update_format = LF_FILE_FORMAT_RIFF,
     .capabilities = CAP_MEDIA | CAP_UPDATED},
	{.type = LF_FILE_TYPE_AIFF,
     .family = LF_FILE_FAMILY_MEDIA,
     .name = DD_STR("AIFF"),
     .mime_type = DD_STR("audio/aiff"),
     .extensions = {aiff_ext, sizeof aiff_ext / sizeof aiff_ext[0]},
     .image = LF_IMAGE_FORMAT_UNKNOWN,
     .media = LF_MEDIA_FORMAT_AIFF,
     .update_format = LF_FILE_FORMAT_UNKNOWN,
     .capabilities = CAP_MEDIA},
	{.type = LF_FILE_TYPE_ASF,
     .family = LF_FILE_FAMILY_MEDIA,
     .name = DD_STR("ASF"),
     .mime_type = DD_STR("video/x-ms-asf"),
     .extensions = {asf_ext, sizeof asf_ext / sizeof asf_ext[0]},
     .image = LF_IMAGE_FORMAT_UNKNOWN,
     .media = LF_MEDIA_FORMAT_ASF,
     .update_format = LF_FILE_FORMAT_ASF,
     .capabilities = CAP_MEDIA | CAP_UPDATED},
	{.type = LF_FILE_TYPE_MPEG_AUDIO,
     .family = LF_FILE_FAMILY_MEDIA,
     .name = DD_STR("MPEG audio"),
     .mime_type = DD_STR("audio/mpeg"),
     .extensions = {mpa_ext, sizeof mpa_ext / sizeof mpa_ext[0]},
     .image = LF_IMAGE_FORMAT_UNKNOWN,
     .media = LF_MEDIA_FORMAT_MPEG_AUDIO,
     .update_format = LF_FILE_FORMAT_MP3,
     .capabilities = CAP_MEDIA | CAP_UPDATED},
	{.type = LF_FILE_TYPE_FLAC,
     .family = LF_FILE_FAMILY_MEDIA,
     .name = DD_STR("FLAC"),
     .mime_type = DD_STR("audio/flac"),
     .extensions = {flac_ext, sizeof flac_ext / sizeof flac_ext[0]},
     .image = LF_IMAGE_FORMAT_UNKNOWN,
     .media = LF_MEDIA_FORMAT_FLAC,
     .update_format = LF_FILE_FORMAT_UNKNOWN,
     .capabilities = CAP_MEDIA},
	{.type = LF_FILE_TYPE_OGG,
     .family = LF_FILE_FAMILY_MEDIA,
     .name = DD_STR("Ogg"),
     .mime_type = DD_STR("audio/ogg"),
     .extensions = {ogg_ext, sizeof ogg_ext / sizeof ogg_ext[0]},
     .image = LF_IMAGE_FORMAT_UNKNOWN,
     .media = LF_MEDIA_FORMAT_OGG,
     .update_format = LF_FILE_FORMAT_UNKNOWN,
     .capabilities = LF_CAPABILITY_SCAN_MEDIA},
	{.type = LF_FILE_TYPE_FLV,
     .family = LF_FILE_FAMILY_MEDIA,
     .name = DD_STR("FLV"),
     .mime_type = DD_STR("video/x-flv"),
     .extensions = {flv_ext, sizeof flv_ext / sizeof flv_ext[0]},
     .image = LF_IMAGE_FORMAT_UNKNOWN,
     .media = LF_MEDIA_FORMAT_FLV,
     .update_format = LF_FILE_FORMAT_FLV,
     .capabilities = CAP_MEDIA | CAP_UPDATED},
	{.type = LF_FILE_TYPE_MPEG_TS,
     .family = LF_FILE_FAMILY_MEDIA,
     .name = DD_STR("MPEG transport stream"),
     .mime_type = DD_STR("video/mp2t"),
     .extensions = {ts_ext, sizeof ts_ext / sizeof ts_ext[0]},
     .image = LF_IMAGE_FORMAT_UNKNOWN,
     .media = LF_MEDIA_FORMAT_MPEG_TS,
     .update_format = LF_FILE_FORMAT_UNKNOWN,
     .capabilities = LF_CAPABILITY_SCAN_MEDIA},
	{.type = LF_FILE_TYPE_MPEG_PS,
     .family = LF_FILE_FAMILY_MEDIA,
     .name = DD_STR("MPEG program stream"),
     .mime_type = DD_STR("video/mpeg"),
     .extensions = {ps_ext, sizeof ps_ext / sizeof ps_ext[0]},
     .image = LF_IMAGE_FORMAT_UNKNOWN,
     .media = LF_MEDIA_FORMAT_MPEG_PS,
     .update_format = LF_FILE_FORMAT_UNKNOWN,
     .capabilities = LF_CAPABILITY_SCAN_MEDIA},
};

/* WordPerfect's own header, "\xFFWPC", naming a WPG (type 0x16) that is not encrypted, as the native reader
   requires. */
static bool is_wpg(dd_view_u8 h)
{
	return h.len >= 16 && h.p[0] == 0xFF && h.p[1] == 'W' && h.p[2] == 'P' && h.p[3] == 'C' && h.p[9] == 0x16 &&
	       h.p[14] == 0 && h.p[15] == 0;
}

/* A ZSoft header the native reader takes: run-length encoded, and a layout it decodes - 1 to 8 bits in one plane, or 8
   bits in three. The planes lie at byte 65, so fewer bytes name no PCX. */
static bool is_pcx(dd_view_u8 h)
{
	uint8_t bits;
	uint8_t planes;

	if (h.len < 128 || h.p[0] != 0x0A || h.p[2] != 1)
	{
		return false;
	}
	if (h.p[1] != 0 && (h.p[1] < 2 || h.p[1] > 5))
	{
		return false;
	}

	bits = h.p[3];
	planes = h.p[65];
	return (planes == 3 && bits == 8) || (planes == 1 && (bits == 1 || bits == 2 || bits == 4 || bits == 8));
}

static char lower(uint8_t c)
{
	return (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
}

static bool bytes_start_with(dd_view_u8 bytes, const char* prefix, size_t n)
{
	size_t i;
	if (bytes.len < n)
	{
		return false;
	}
	for (i = 0; i < n; ++i)
	{
		if (bytes.p[i] != (uint8_t)prefix[i])
		{
			return false;
		}
	}
	return true;
}

lf_file_type_info_list lf_file_types(void)
{
	lf_file_type_info_list list;
	list.p = rows + 1;
	list.len = sizeof rows / sizeof rows[0] - 1;
	return list;
}

const lf_file_type_info* lf_file_type_info_of(lf_file_type type)
{
	const size_t index = (size_t)type;
	return index < sizeof rows / sizeof rows[0] ? &rows[index] : &rows[0];
}

bool lf_file_type_info_can(const lf_file_type_info* info, lf_capability what)
{
	return what != LF_CAPABILITY_NONE && (info->capabilities & what) == what;
}

lf_file_type lf_file_type_from_extension(dd_string extension)
{
	size_t i;

	if (extension.len != 0 && extension.p[0] == '.')
	{
		extension.p += 1;
		extension.len -= 1;
	}
	if (extension.len == 0)
	{
		return LF_FILE_TYPE_UNKNOWN;
	}

	for (i = 1; i < sizeof rows / sizeof rows[0]; ++i)
	{
		size_t j;
		for (j = 0; j < rows[i].extensions.len; ++j)
		{
			/* The table's extension has its dot; the name compared does not. */
			const dd_string e = rows[i].extensions.p[j];
			size_t k;
			bool same;

			if (e.len - 1 != extension.len)
			{
				continue;
			}
			same = true;
			for (k = 0; k < extension.len && same; ++k)
			{
				same = e.p[1 + k] == (uint8_t)lower(extension.p[k]);
			}
			if (same)
			{
				return rows[i].type;
			}
		}
	}

	return LF_FILE_TYPE_UNKNOWN;
}

lf_file_type lf_identify(dd_view_u8 head)
{
	const lf_image_format image = lf_detect_image_format(head);
	lf_media_format media;

	switch (image)
	{
	case LF_IMAGE_FORMAT_JPEG: return LF_FILE_TYPE_JPEG;
	case LF_IMAGE_FORMAT_PNG: return LF_FILE_TYPE_PNG;
	case LF_IMAGE_FORMAT_WEBP: return LF_FILE_TYPE_WEBP;
	case LF_IMAGE_FORMAT_GIF: return LF_FILE_TYPE_GIF;
	case LF_IMAGE_FORMAT_PSD: return LF_FILE_TYPE_PSD;
	case LF_IMAGE_FORMAT_TIFF: return LF_FILE_TYPE_TIFF;
	case LF_IMAGE_FORMAT_HEIF: return LF_FILE_TYPE_HEIF;
	case LF_IMAGE_FORMAT_JXL: return LF_FILE_TYPE_JXL;
	case LF_IMAGE_FORMAT_UNKNOWN:
	case LF_IMAGE_FORMAT_BMP:
	case LF_IMAGE_FORMAT_PCX:
	case LF_IMAGE_FORMAT_WPG: break;
	}

	media = lf_detect_media_format(head);
	switch (media)
	{
	case LF_MEDIA_FORMAT_MP4: return LF_FILE_TYPE_MP4;
	case LF_MEDIA_FORMAT_MATROSKA: return LF_FILE_TYPE_MATROSKA;
	case LF_MEDIA_FORMAT_AVI: return LF_FILE_TYPE_AVI;
	case LF_MEDIA_FORMAT_WAV: return LF_FILE_TYPE_WAV;
	case LF_MEDIA_FORMAT_AIFF: return LF_FILE_TYPE_AIFF;
	case LF_MEDIA_FORMAT_ASF: return LF_FILE_TYPE_ASF;
	case LF_MEDIA_FORMAT_MPEG_AUDIO: return LF_FILE_TYPE_MPEG_AUDIO;
	case LF_MEDIA_FORMAT_FLAC: return LF_FILE_TYPE_FLAC;
	case LF_MEDIA_FORMAT_OGG: return LF_FILE_TYPE_OGG;
	case LF_MEDIA_FORMAT_FLV: return LF_FILE_TYPE_FLV;
	case LF_MEDIA_FORMAT_MPEG_TS: return LF_FILE_TYPE_MPEG_TS;
	case LF_MEDIA_FORMAT_MPEG_PS: return LF_FILE_TYPE_MPEG_PS;
	case LF_MEDIA_FORMAT_UNKNOWN: break;
	}

	/* "BM" is two bytes, which a QuickTime file's first box size can begin with. */
	if (image == LF_IMAGE_FORMAT_BMP)
	{
		return LF_FILE_TYPE_BMP;
	}
	if (is_wpg(head))
	{
		return LF_FILE_TYPE_WPG;
	}
	if (is_pcx(head))
	{
		return LF_FILE_TYPE_PCX;
	}
	return LF_FILE_TYPE_UNKNOWN;
}

lf_file_type lf_identify_file(const dd_file_reader* file)
{
	uint8_t buffer[LF_IDENTIFY_BYTES];
	const uint64_t size = file->size(file->ctx);
	const size_t head_len = size < (uint64_t)LF_IDENTIFY_BYTES ? (size_t)size : (size_t)LF_IDENTIFY_BYTES;
	lf_file_type type;
	dd_view_u8 head;

	if (dd_file_read_exact(file, 0, lf_slice_u8_make(buffer, head_len)) != DD_OK)
	{
		return LF_FILE_TYPE_UNKNOWN;
	}
	head = lf_view_u8_make(buffer, head_len);
	type = lf_identify(head);

	/* A leading ID3v2 tag says nothing of what follows it: FLAC is sometimes tagged that way too. */
	if (type == LF_FILE_TYPE_MPEG_AUDIO)
	{
		const uint64_t tag = lf_leading_id3_size(head);

		if (tag != 0 && tag <= size && 4 <= size - tag)
		{
			uint8_t after[4];
			if (dd_file_read_exact(file, tag, lf_slice_u8_make(after, sizeof after)) == DD_OK &&
			    bytes_start_with(lf_view_u8_make(after, sizeof after), "fLaC", 4))
			{
				type = LF_FILE_TYPE_FLAC;
			}
		}
	}

	return type;
}

lf_file_type lf_identify_read(lf_file* f)
{
	const size_t head_len = (size_t)(f->size < (uint64_t)LF_IDENTIFY_BYTES ? f->size : (uint64_t)LF_IDENTIFY_BYTES);
	dd_view_u8 head;
	lf_file_type type;

	head = lf_file_view(f, 0, head_len);
	if (!lf_file_ok(f))
	{
		return LF_FILE_TYPE_UNKNOWN;
	}

	type = lf_identify(head);

	/* A leading ID3v2 tag says nothing of what follows it: FLAC is sometimes tagged that way too. */
	if (type == LF_FILE_TYPE_MPEG_AUDIO)
	{
		const uint64_t tag = lf_leading_id3_size(head);

		if (tag != 0 && lf_file_contains(f, tag, 4))
		{
			const dd_view_u8 after = lf_file_view(f, tag, 4);
			if (!lf_file_ok(f))
			{
				return LF_FILE_TYPE_UNKNOWN;
			}
			if (after.len == 4 && memcmp(after.p, "fLaC", 4) == 0)
			{
				type = LF_FILE_TYPE_FLAC;
			}
		}
	}

	return type;
}

lf_file_type lf_file_type_of_image(lf_image_format format)
{
	size_t i;

	if (format == LF_IMAGE_FORMAT_UNKNOWN)
	{
		return LF_FILE_TYPE_UNKNOWN;
	}
	for (i = 1; i < sizeof rows / sizeof rows[0]; ++i)
	{
		if (rows[i].image == format)
		{
			return rows[i].type;
		}
	}
	return LF_FILE_TYPE_UNKNOWN;
}

lf_capability lf_supports_file_type(lf_file_type type)
{
	return lf_file_type_info_of(type)->capabilities;
}

lf_capability lf_supports_image_format(lf_image_format format)
{
	size_t i;

	if (format == LF_IMAGE_FORMAT_UNKNOWN)
	{
		return LF_CAPABILITY_NONE;
	}

	for (i = 1; i < sizeof rows / sizeof rows[0]; ++i)
	{
		if (rows[i].image == format)
		{
			return rows[i].capabilities;
		}
	}

	return LF_CAPABILITY_NONE;
}

bool lf_supports_file_type_capability(lf_file_type type, lf_capability what)
{
	return lf_file_type_info_can(lf_file_type_info_of(type), what);
}

bool lf_supports_image_format_capability(lf_image_format format, lf_capability what)
{
	return what != LF_CAPABILITY_NONE && (lf_supports_image_format(format) & what) == what;
}

/* What decode() and decode_document() read depends on the codecs built, so it is answered here, with the table, rather
   than where the decoders are: a program that only identifies or scans files links none. */
bool lf_can_decode(lf_image_format format)
{
	switch (format)
	{
	case LF_IMAGE_FORMAT_JPEG: return LF_HAS_JPEG != 0;
	case LF_IMAGE_FORMAT_PNG: return LF_HAS_PNG != 0;
	case LF_IMAGE_FORMAT_WEBP: return LF_HAS_WEBP != 0;
	case LF_IMAGE_FORMAT_HEIF: return LF_HAS_HEIF != 0;
	case LF_IMAGE_FORMAT_JXL: return LF_HAS_JXL != 0;
	case LF_IMAGE_FORMAT_PSD: return true;
	case LF_IMAGE_FORMAT_UNKNOWN:
	case LF_IMAGE_FORMAT_GIF:
	case LF_IMAGE_FORMAT_BMP:
	case LF_IMAGE_FORMAT_TIFF:
	case LF_IMAGE_FORMAT_PCX:
	case LF_IMAGE_FORMAT_WPG: return false;
	}
	return false;
}

bool lf_can_decode_document(lf_image_format format)
{
	switch (format)
	{
	case LF_IMAGE_FORMAT_JPEG: return LF_HAS_JPEG != 0;
	case LF_IMAGE_FORMAT_PNG: return LF_HAS_PNG != 0;
	case LF_IMAGE_FORMAT_GIF: return LF_HAS_GIF != 0;
	case LF_IMAGE_FORMAT_TIFF: return LF_HAS_TIFF != 0;
	case LF_IMAGE_FORMAT_PCX:
	case LF_IMAGE_FORMAT_BMP:
	case LF_IMAGE_FORMAT_WPG:
	case LF_IMAGE_FORMAT_PSD: return true;
	case LF_IMAGE_FORMAT_UNKNOWN:
	case LF_IMAGE_FORMAT_WEBP:
	case LF_IMAGE_FORMAT_HEIF:
	case LF_IMAGE_FORMAT_JXL: return false;
	}
	return false;
}

bool lf_supports_encode_format(lf_encode_format output)
{
	bool built = false;
	switch (output)
	{
	case LF_ENCODE_FORMAT_UNKNOWN: built = false; break;
	case LF_ENCODE_FORMAT_BMP: built = true; break;
	case LF_ENCODE_FORMAT_JPEG: built = LF_HAS_JPEG != 0; break;
	case LF_ENCODE_FORMAT_PNG: built = LF_HAS_PNG != 0; break;
	case LF_ENCODE_FORMAT_WEBP: built = LF_HAS_WEBP != 0; break;
	case LF_ENCODE_FORMAT_JXL: built = LF_HAS_JXL != 0; break;
	case LF_ENCODE_FORMAT_AVIF: built = LF_HAS_AVIF_ENCODE != 0; break;
	case LF_ENCODE_FORMAT_HEIC: built = false; break;
	case LF_ENCODE_FORMAT_GIF: built = LF_HAS_GIF != 0; break;
	case LF_ENCODE_FORMAT_TIFF: built = LF_HAS_TIFF != 0; break;
	}
	return built;
}
