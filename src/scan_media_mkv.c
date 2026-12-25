// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Scanning Matroska and WebM files. The EBML header names the variant, and the Segment's
// top-level elements are walked by their headers as far as the first Cluster; its SeekHeads lead to
// the rest - Info, Tracks, Tags and Attachments - wherever they lie, so Cues and Clusters are never
// read. A track whose codec keeps its parameters only in the bitstream is completed from its first
// block in the first Cluster, and an attached picture is located rather than read. Tags reach the
// result flattened as FFmpeg's matroskadec flattens them, so a recording files where FFmpeg files it.

#include "media_internal.h"
#include "scan_internal.h"
#include "text_internal.h"
#include "zlib_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* Element IDs as RFC 8794 and RFC 9559 give them, their length markers included. */
enum
{
	LF_MKV_ID_EBML = 0x1A45DFA3u,
	LF_MKV_ID_EBML_READ_VERSION = 0x42F7u,
	LF_MKV_ID_EBML_MAX_ID_LENGTH = 0x42F2u,
	LF_MKV_ID_EBML_MAX_SIZE_LENGTH = 0x42F3u,
	LF_MKV_ID_DOC_TYPE = 0x4282u,
	LF_MKV_ID_DOC_TYPE_VERSION = 0x4287u,
	LF_MKV_ID_DOC_TYPE_READ_VERSION = 0x4285u,
	LF_MKV_ID_VOID = 0xECu,
	LF_MKV_ID_CRC32 = 0xBFu
};

enum
{
	LF_MKV_ID_SEGMENT = 0x18538067u,
	LF_MKV_ID_SEEK_HEAD = 0x114D9B74u,
	LF_MKV_ID_INFO = 0x1549A966u,
	LF_MKV_ID_TRACKS = 0x1654AE6Bu,
	LF_MKV_ID_CLUSTER = 0x1F43B675u,
	LF_MKV_ID_CUES = 0x1C53BB6Bu,
	LF_MKV_ID_CHAPTERS = 0x1043A770u,
	LF_MKV_ID_TAGS = 0x1254C367u,
	LF_MKV_ID_ATTACHMENTS = 0x1941A469u
};

enum
{
	LF_MKV_ID_SEEK = 0x4DBBu,
	LF_MKV_ID_SEEK_ID = 0x53ABu,
	LF_MKV_ID_SEEK_POSITION = 0x53ACu
};

enum
{
	LF_MKV_ID_TIMESTAMP_SCALE = 0x2AD7B1u,
	LF_MKV_ID_DURATION = 0x4489u,
	LF_MKV_ID_DATE_UTC = 0x4461u,
	LF_MKV_ID_TITLE = 0x7BA9u,
	LF_MKV_ID_MUXING_APP = 0x4D80u,
	LF_MKV_ID_WRITING_APP = 0x5741u
};

enum
{
	LF_MKV_ID_TRACK_ENTRY = 0xAEu,
	LF_MKV_ID_TRACK_NUMBER = 0xD7u,
	LF_MKV_ID_TRACK_UID = 0x73C5u,
	LF_MKV_ID_TRACK_TYPE = 0x83u,
	LF_MKV_ID_FLAG_DEFAULT = 0x88u,
	LF_MKV_ID_FLAG_VISUAL_IMPAIRED = 0x55ACu,
	LF_MKV_ID_FLAG_COMMENTARY = 0x55AFu,
	LF_MKV_ID_DEFAULT_DURATION = 0x23E383u,
	LF_MKV_ID_NAME = 0x536Eu,
	LF_MKV_ID_LANGUAGE = 0x22B59Cu,
	LF_MKV_ID_LANGUAGE_BCP47 = 0x22B59Du,
	LF_MKV_ID_CODEC_ID = 0x86u,
	LF_MKV_ID_CODEC_PRIVATE = 0x63A2u,
	LF_MKV_ID_VIDEO = 0xE0u,
	LF_MKV_ID_AUDIO = 0xE1u,
	LF_MKV_ID_CONTENT_ENCODINGS = 0x6D80u,
	LF_MKV_ID_CONTENT_ENCODING = 0x6240u,
	LF_MKV_ID_CONTENT_ENCODING_SCOPE = 0x5032u,
	LF_MKV_ID_CONTENT_ENCODING_TYPE = 0x5033u,
	LF_MKV_ID_CONTENT_COMPRESSION = 0x5034u,
	LF_MKV_ID_CONTENT_COMP_ALGO = 0x4254u,
	LF_MKV_ID_CONTENT_COMP_SETTINGS = 0x4255u
};

enum
{
	LF_MKV_ID_FLAG_INTERLACED = 0x9Au,
	LF_MKV_ID_STEREO_MODE = 0x53B8u,
	LF_MKV_ID_ALPHA_MODE = 0x53C0u,
	LF_MKV_ID_PIXEL_WIDTH = 0xB0u,
	LF_MKV_ID_PIXEL_HEIGHT = 0xBAu,
	LF_MKV_ID_PIXEL_CROP_BOTTOM = 0x54AAu,
	LF_MKV_ID_PIXEL_CROP_TOP = 0x54BBu,
	LF_MKV_ID_PIXEL_CROP_LEFT = 0x54CCu,
	LF_MKV_ID_PIXEL_CROP_RIGHT = 0x54DDu,
	LF_MKV_ID_DISPLAY_WIDTH = 0x54B0u,
	LF_MKV_ID_DISPLAY_HEIGHT = 0x54BAu,
	LF_MKV_ID_DISPLAY_UNIT = 0x54B2u,
	LF_MKV_ID_UNCOMPRESSED_FOURCC = 0x2EB524u,
	LF_MKV_ID_FRAME_RATE = 0x2383E3u,
	LF_MKV_ID_COLOUR = 0x55B0u,
	LF_MKV_ID_MATRIX_COEFFICIENTS = 0x55B1u,
	LF_MKV_ID_BITS_PER_CHANNEL = 0x55B2u,
	LF_MKV_ID_CHROMA_SUBSAMPLING_HORZ = 0x55B3u,
	LF_MKV_ID_CHROMA_SUBSAMPLING_VERT = 0x55B4u,
	LF_MKV_ID_RANGE = 0x55B9u,
	LF_MKV_ID_TRANSFER_CHARACTERISTICS = 0x55BAu,
	LF_MKV_ID_PRIMARIES = 0x55BBu,
	LF_MKV_ID_PROJECTION = 0x7670u,
	LF_MKV_ID_PROJECTION_TYPE = 0x7671u,
	LF_MKV_ID_PROJECTION_PRIVATE = 0x7672u,
	LF_MKV_ID_PROJECTION_POSE_YAW = 0x7673u,
	LF_MKV_ID_PROJECTION_POSE_PITCH = 0x7674u,
	LF_MKV_ID_PROJECTION_POSE_ROLL = 0x7675u
};

enum
{
	LF_MKV_ID_SAMPLING_FREQUENCY = 0xB5u,
	LF_MKV_ID_OUTPUT_SAMPLING_FREQUENCY = 0x78B5u,
	LF_MKV_ID_CHANNELS = 0x9Fu,
	LF_MKV_ID_BIT_DEPTH = 0x6264u
};

enum
{
	LF_MKV_ID_TAG = 0x7373u,
	LF_MKV_ID_TARGETS = 0x63C0u,
	LF_MKV_ID_TARGET_TYPE = 0x63CAu,
	LF_MKV_ID_TAG_TRACK_UID = 0x63C5u,
	LF_MKV_ID_TAG_CHAPTER_UID = 0x63C4u,
	LF_MKV_ID_TAG_ATTACHMENT_UID = 0x63C6u,
	LF_MKV_ID_SIMPLE_TAG = 0x67C8u,
	LF_MKV_ID_TAG_NAME = 0x45A3u,
	LF_MKV_ID_TAG_LANGUAGE = 0x447Au,
	LF_MKV_ID_TAG_LANGUAGE_BCP47 = 0x447Bu,
	LF_MKV_ID_TAG_STRING = 0x4487u,
	LF_MKV_ID_TAG_BINARY = 0x4485u
};

enum
{
	LF_MKV_ID_ATTACHED_FILE = 0x61A7u,
	LF_MKV_ID_FILE_DESCRIPTION = 0x467Eu,
	LF_MKV_ID_FILE_NAME = 0x466Eu,
	LF_MKV_ID_FILE_MIME_TYPE = 0x4660u,
	LF_MKV_ID_FILE_DATA = 0x465Cu
};

enum
{
	LF_MKV_ID_CLUSTER_TIMESTAMP = 0xE7u,
	LF_MKV_ID_CLUSTER_POSITION = 0xA7u,
	LF_MKV_ID_CLUSTER_PREV_SIZE = 0xABu,
	LF_MKV_ID_SILENT_TRACKS = 0x5854u,
	LF_MKV_ID_SIMPLE_BLOCK = 0xA3u,
	LF_MKV_ID_BLOCK_GROUP = 0xA0u,
	LF_MKV_ID_BLOCK = 0xA1u,
	LF_MKV_ID_ENCRYPTED_BLOCK = 0xAFu
};

/* An element whose size is unknown: all ones in its size field. */
static const uint64_t LF_MKV_UNKNOWN_SIZE = UINT64_MAX;

/* libfiles' own bounds, which no well-formed file comes near. */
enum
{
	LF_MKV_MAX_EBML_HEADER = 64u * 1024u,
	LF_MKV_MAX_SMALL_ELEMENT = 1024u * 1024u,
	LF_MKV_MAX_HELD_ELEMENT = 16u * 1024u * 1024u,
	LF_MKV_MAX_TOP_LEVEL = 4096,
	LF_MKV_MAX_SEEK_ENTRIES = 1024,
	LF_MKV_MAX_ELEMENT_READS = 64,
	LF_MKV_MAX_TRACKS = 1000,
	LF_MKV_MAX_TAGS = 4096,
	LF_MKV_MAX_TAG_DEPTH = 16,
	LF_MKV_MAX_TAG_KEY = 1024,
	LF_MKV_MAX_ATTACHED_FILES = 128,
	LF_MKV_MAX_ATTACHED_FILE_CHILDREN = 32,
	LF_MKV_MAX_ATTACHMENT_TEXT = 64u * 1024u,
	LF_MKV_MAX_CHANNELS = 65535u,
	LF_MKV_MAX_DISPLAY_SIZE = 1u << 24
};

/* The first Cluster is read only for a track that needs its first block, and then no further than this; a frame is read
   a little at first, where codec headers lie, and more only when that was not enough. */
enum
{
	LF_MKV_MAX_CLUSTER_CHILDREN = 32,
	LF_MKV_MAX_BLOCK_GROUP_CHILDREN = 8,
	LF_MKV_NEEDED_BLOCK_SPAN = 1024u * 1024u,
	LF_MKV_MAX_BLOCK_HEADER = 4096,
	LF_MKV_VIDEO_FRAME_HEAD = 4096,
	LF_MKV_VIDEO_FRAME_MOST = 64u * 1024u,
	LF_MKV_AUDIO_FRAME_HEAD = 256
};

/* A block a track would merely like, an AC-3 or DTS frame, is read only where it costs nothing: within the first block
   a scan's first read brings in. */
enum
{
	LF_MKV_CHEAP_SPAN = LF_FILE_BLOCK_SIZE
};

/* An element header: its ID, its payload's size, or LF_MKV_UNKNOWN_SIZE, and the length of its ID and size bytes. */
typedef struct mkv_element
{
	uint32_t id;
	uint64_t size;
	size_t length;
} mkv_element;

static uint8_t mkv_clz8(uint8_t v)
{
	uint8_t n = 0;

	while (n < 8 && !(v & (uint8_t)(0x80u >> n)))
	{
		++n;
	}
	return n;
}

/* The element header at the start of bytes: an ID of one to four bytes, neither all zeros nor all ones after its
   marker, then a size of one to eight bytes, all ones meaning unknown. */
static bool mkv_parse_header(dd_view_u8 bytes, mkv_element* out)
{
	size_t id_length;
	uint32_t id = 0;
	uint32_t id_mask;
	uint8_t first;
	size_t size_length;
	uint64_t size;
	size_t i;

	if (bytes.len == 0 || bytes.p[0] < 0x10)
	{
		return false;
	}

	id_length = (size_t)mkv_clz8(bytes.p[0]) + 1;
	if (bytes.len <= id_length)
	{
		return false;
	}

	for (i = 0; i < id_length; ++i)
	{
		id = id << 8 | bytes.p[i];
	}

	id_mask = ((uint32_t)1 << (7 * id_length)) - 1;
	if ((id & id_mask) == 0 || (id & id_mask) == id_mask)
	{
		return false;
	}

	first = bytes.p[id_length];
	if (first == 0)
	{
		return false;
	}

	size_length = (size_t)mkv_clz8(first) + 1;
	if (bytes.len < id_length + size_length)
	{
		return false;
	}

	size = first & (0xFFu >> size_length);
	for (i = 1; i < size_length; ++i)
	{
		size = size << 8 | bytes.p[id_length + i];
	}
	if (size == ((uint64_t)1 << (7 * size_length)) - 1)
	{
		size = LF_MKV_UNKNOWN_SIZE;
	}

	out->id = id;
	out->size = size;
	out->length = id_length + size_length;
	return true;
}

/* A child element of a master element: its ID, and its payload. */
typedef struct mkv_child
{
	uint32_t id;
	dd_view_u8 data;
} mkv_child;

/* The children of a master element held in memory, in order, up to the first that is damaged, of unknown size or larger
   than what is left. */
typedef struct mkv_children
{
	dd_view_u8 rest;
	bool damaged;
} mkv_children;

static mkv_children mkv_children_of(dd_view_u8 payload)
{
	mkv_children c;

	c.rest = payload;
	c.damaged = false;
	return c;
}

static bool mkv_children_next(mkv_children* c, mkv_child* out)
{
	mkv_element h;
	size_t size;

	if (c->rest.len == 0)
	{
		return false;
	}

	if (!mkv_parse_header(c->rest, &h) || h.size == LF_MKV_UNKNOWN_SIZE || h.size > c->rest.len - h.length)
	{
		c->damaged = true;
		c->rest.p = NULL;
		c->rest.len = 0;
		return false;
	}

	size = (size_t)h.size;
	out->id = h.id;
	out->data = lf_view_u8_sub(c->rest, h.length, size);
	c->rest = lf_view_u8_from(c->rest, h.length + size);
	return true;
}

/* An optional unsigned integer: absent for none, which means the default, and for more than eight bytes, which is
   damage. */
typedef struct mkv_uint
{
	bool ok;
	uint64_t value;
} mkv_uint;

static mkv_uint mkv_to_uint(dd_view_u8 data)
{
	mkv_uint out = {false, 0};
	size_t i;

	if (data.len == 0 || data.len > 8)
	{
		return out;
	}

	out.ok = true;
	for (i = 0; i < data.len; ++i)
	{
		out.value = out.value << 8 | data.p[i];
	}
	return out;
}

static uint64_t mkv_uint_or(dd_view_u8 data, uint64_t fallback)
{
	const mkv_uint v = mkv_to_uint(data);
	return v.ok ? v.value : fallback;
}

typedef struct mkv_float
{
	bool ok;
	double value;
} mkv_float;

static mkv_float mkv_to_float(dd_view_u8 data)
{
	mkv_float out = {false, 0};

	if (data.len == 4)
	{
		const uint32_t bits = (uint32_t)mkv_to_uint(data).value;
		float f;

		memcpy(&f, &bits, sizeof f);
		out.ok = true;
		out.value = (double)f;
	}
	else if (data.len == 8)
	{
		const uint64_t bits = mkv_to_uint(data).value;
		double d;

		memcpy(&d, &bits, sizeof d);
		out.ok = true;
		out.value = d;
	}
	return out;
}

static bool mkv_equal_ignoring_case(dd_string a, const char* b)
{
	const size_t n = strlen(b);
	size_t i;

	if (a.len != n)
	{
		return false;
	}
	for (i = 0; i < n; ++i)
	{
		uint8_t x = a.p[i];
		uint8_t y = (uint8_t)b[i];

		if (x >= 'A' && x <= 'Z')
		{
			x = (uint8_t)(x - 'A' + 'a');
		}
		if (y >= 'A' && y <= 'Z')
		{
			y = (uint8_t)(y - 'A' + 'a');
		}
		if (x != y)
		{
			return false;
		}
	}
	return true;
}

/* ---- Text made in the arena -------------------------------------------------------------------------------------- */

/* The two texts one after the other, made in arena. */
static dd_string mkv_join(dd_arena* arena, dd_string a, dd_string b)
{
	dd_slice_u8 out;

	if (a.len == 0)
	{
		return dd_arena_string(arena, b);
	}
	if (b.len == 0)
	{
		return dd_arena_string(arena, a);
	}

	out = dd_arena_bytes(arena, a.len + b.len);
	if (out.p == NULL)
	{
		return dd_string_make(NULL, 0);
	}

	memcpy(out.p, a.p, a.len);
	memcpy(out.p + a.len, b.p, b.len);
	return lf_string_make(out.p, a.len + b.len);
}

/* A C string made into arena text. */
static dd_string mkv_text(dd_arena* arena, const char* s)
{
	return dd_arena_string(arena, dd_string_cstr(s));
}

/* ---- Codecs ------------------------------------------------------------------------------------------------------ */

typedef struct mkv_codec_mapping
{
	const char* codec_id;
	const char* codec;
} mkv_codec_mapping;

/* The Matroska codec mappings' CodecIDs, matched as prefixes as FFmpeg matches them, so that "A_AAC/MPEG4/LC/SBR" is
   AAC and "A_DTS/EXPRESS" DTS. V_MS/VFW/FOURCC and A_MS/ACM name their codec in the Windows structure they carry. */
static const mkv_codec_mapping mkv_codec_mappings[] = {
	{"V_MPEG4/ISO/AVC", "h264"},
	{"V_MPEGH/ISO/HEVC", "hevc"},
	{"V_MPEGI/ISO/VVC", "vvc"},
	{"V_AV1", "av1"},
	{"V_VP9", "vp9"},
	{"V_VP8", "vp8"},
	{"V_MPEG4/ISO/SP", "mpeg4"},
	{"V_MPEG4/ISO/ASP", "mpeg4"},
	{"V_MPEG4/ISO/AP", "mpeg4"},
	{"V_MPEG4/MS/V3", "msmpeg4v3"},
	{"V_MPEG1", "mpeg1"},
	{"V_MPEG2", "mpeg2"},
	{"V_MJPEG", "mjpeg"},
	{"V_THEORA", "theora"},
	{"V_PRORES", "prores"},
	{"V_FFV1", "ffv1"},
	{"V_DIRAC", "dirac"},
	{"V_JPEG2000", "jpeg2000"},
	{"V_UNCOMPRESSED", "rawvideo"},
	{"V_REAL/RV10", "rv10"},
	{"V_REAL/RV20", "rv20"},
	{"V_REAL/RV30", "rv30"},
	{"V_REAL/RV40", "rv40"},
	{"A_AAC", "aac"},
	{"A_MPEG/L3", "mp3"},
	{"A_MPEG/L2", "mp2"},
	{"A_MPEG/L1", "mp1"},
	{"A_AC3", "ac3"},
	{"A_EAC3", "eac3"},
	{"A_DTS", "dts"},
	{"A_OPUS", "opus"},
	{"A_VORBIS", "vorbis"},
	{"A_FLAC", "flac"},
	{"A_ALAC", "alac"},
	{"A_PCM/INT/LIT", "pcm"},
	{"A_PCM/INT/BIG", "pcm"},
	{"A_PCM/FLOAT/IEEE", "pcm"},
	{"A_TRUEHD", "truehd"},
	{"A_MLP", "mlp"},
	{"A_WAVPACK4", "wavpack"},
	{"A_TTA1", "tta"},
	{"A_ATRAC/AT1", "atrac1"},
	{"A_REAL/14_4", "ra_144"},
	{"A_REAL/28_8", "ra_288"},
	{"A_REAL/ATRC", "atrac3"},
	{"A_REAL/COOK", "cook"},
	{"A_REAL/SIPR", "sipr"},
	{"A_QUICKTIME/QDMC", "qdmc"},
	{"A_QUICKTIME/QDM2", "qdm2"},
	{"S_TEXT/UTF8", "subrip"},
	{"S_TEXT/ASCII", "text"},
	{"S_TEXT/ASS", "ass"},
	{"S_TEXT/SSA", "ass"},
	{"S_ASS", "ass"},
	{"S_SSA", "ass"},
	{"S_TEXT/WEBVTT", "webvtt"},
	{"D_WEBVTT/", "webvtt"},
	{"S_VOBSUB", "dvd_subtitle"},
	{"S_DVBSUB", "dvb_subtitle"},
	{"S_HDMV/PGS", "hdmv_pgs_subtitle"},
	{"S_HDMV/TEXTST", "hdmv_text_subtitle"},
	{"S_ARIBSUB", "arib_caption"},
	{NULL, NULL},
};

/* Whether text starts with the prefix. */
static bool mkv_starts_with(dd_string text, const char* prefix)
{
	const size_t n = strlen(prefix);

	return text.len >= n && memcmp(text.p, prefix, n) == 0;
}

/* Whether text holds the needle, anywhere. */
static bool mkv_contains(dd_string text, const char* needle)
{
	const size_t n = strlen(needle);
	size_t i;

	if (n == 0)
	{
		return true;
	}
	if (text.len < n)
	{
		return false;
	}
	for (i = 0; i + n <= text.len; ++i)
	{
		if (memcmp(text.p + i, needle, n) == 0)
		{
			return true;
		}
	}
	return false;
}

/* The codec a CodecID names, by its prefix in the table; "" when no mapping names it. */
static const char* mkv_codec_from_id(dd_string codec_id)
{
	size_t i;

	for (i = 0; mkv_codec_mappings[i].codec_id != NULL; ++i)
	{
		if (mkv_starts_with(codec_id, mkv_codec_mappings[i].codec_id))
		{
			return mkv_codec_mappings[i].codec;
		}
	}
	return "";
}

/* Whether a CodecID belongs to a track of this kind, as FFmpeg checks before it trusts one: a video track's starts with
   V, an audio track's with A, a subtitle's with S or D. */
static bool mkv_codec_fits_kind(dd_string codec_id, uint32_t kind)
{
	if (codec_id.len == 0)
	{
		return false;
	}

	switch (kind)
	{
	case LF_MEDIA_STREAM_KIND_VIDEO: return codec_id.p[0] == 'V';
	case LF_MEDIA_STREAM_KIND_AUDIO: return codec_id.p[0] == 'A';
	case LF_MEDIA_STREAM_KIND_SUBTITLE:
	case LF_MEDIA_STREAM_KIND_DATA: return codec_id.p[0] == 'S' || codec_id.p[0] == 'D';
	default: return false;
	}
}

static bool mkv_is_lossless(const char* codec)
{
	return strcmp(codec, "pcm") == 0 || strcmp(codec, "flac") == 0 || strcmp(codec, "alac") == 0 ||
	       strcmp(codec, "wavpack") == 0 || strcmp(codec, "truehd") == 0 || strcmp(codec, "mlp") == 0 ||
	       strcmp(codec, "tta") == 0;
}

/* The profile an old-style AAC CodecID names, for a track without an AudioSpecificConfig; "" for none. */
static const char* mkv_aac_profile_from_id(dd_string codec_id)
{
	if (mkv_contains(codec_id, "SBR"))
	{
		return "HE-AAC";
	}
	if (mkv_contains(codec_id, "MAIN"))
	{
		return "Main";
	}
	if (mkv_contains(codec_id, "SSR"))
	{
		return "SSR";
	}
	if (mkv_contains(codec_id, "LTP"))
	{
		return "LTP";
	}
	if (mkv_contains(codec_id, "LC"))
	{
		return "LC";
	}
	return "";
}

/* The first packet of a Xiph-laced CodecPrivate, as Matroska keeps Vorbis's and Theora's three headers: a count less
   one, the sizes of all but the last in runs of 255, then the packets. */
static bool mkv_first_xiph_packet(dd_view_u8 data, dd_view_u8* out)
{
	size_t sizes;
	size_t pos = 1;
	size_t first = 0;
	size_t total = 0;
	size_t i;

	if (data.len == 0)
	{
		return false;
	}

	sizes = data.p[0];
	for (i = 0; i < sizes; ++i)
	{
		size_t size = 0;

		for (;;)
		{
			uint8_t b;

			if (pos >= data.len)
			{
				return false;
			}
			b = data.p[pos++];
			size += b;
			if (b < 255)
			{
				break;
			}
		}

		if (i == 0)
		{
			first = size;
		}
		total += size;
	}

	if (total > data.len - pos)
	{
		return false;
	}
	*out = sizes == 0 ? lf_view_u8_from(data, pos) : lf_view_u8_sub(data, pos, first);
	return true;
}

/* The VP9 CodecPrivate WebM defines: features of an ID byte, a length byte and a value. Its profile, bit depth and
   chroma subsampling are what a first frame would otherwise be read for. */
static bool mkv_read_vp9_features(dd_arena* arena, dd_view_u8 data, lf_video_header* out)
{
	lf_video_header h;
	bool any = false;
	size_t pos = 0;

	lf_video_header_reset(&h);
	while (data.len - pos >= 2)
	{
		const uint8_t id = data.p[pos];
		const size_t length = data.p[pos + 1];

		pos += 2;
		if (length > data.len - pos)
		{
			break;
		}

		if (length == 1)
		{
			const uint8_t v = data.p[pos];

			if (id == 1 && v <= 3)
			{
				char text[128];

				(void)snprintf(text, sizeof text, "Profile %" PRIu32, (uint32_t)v);
				h.profile = dd_arena_string(arena, dd_string_cstr(text));
				any = true;
			}
			else if (id == 3 && (v == 8 || v == 10 || v == 12))
			{
				h.bit_depth = v;
				any = true;
			}
			else if (id == 4 && v <= 3)
			{
				h.chroma = v <= 1   ? LF_CHROMA_FORMAT_YUV420
				           : v == 2 ? LF_CHROMA_FORMAT_YUV422
				                    : LF_CHROMA_FORMAT_YUV444;
				any = true;
			}
		}

		pos += length;
	}

	if (any)
	{
		*out = h;
	}
	return any;
}

/* Whether an H.264 or HEVC CodecPrivate is an Annex B byte stream rather than a configuration record, as some muxers
   write it. */
static bool mkv_starts_with_start_code(dd_view_u8 data)
{
	return data.len >= 4 && data.p[0] == 0 && data.p[1] == 0 && (data.p[2] == 1 || (data.p[2] == 0 && data.p[3] == 1));
}

/* The first sequence parameter set among NAL units: an Annex B stream, else units each after a four-byte length, as a
   Matroska block holds them. */
typedef struct mkv_nal_pass
{
	dd_arena* arena;
	bool hevc;
	lf_video_header* out;
	bool found;
} mkv_nal_pass;

static bool mkv_visit_nal(void* ctx, dd_view_u8 nal)
{
	mkv_nal_pass* pass = (mkv_nal_pass*)ctx;
	uint8_t type;

	if (nal.len == 0)
	{
		return true;
	}
	type = pass->hevc ? (uint8_t)((nal.p[0] >> 1) & 0x3F) : (uint8_t)(nal.p[0] & 0x1F);
	if (type != (pass->hevc ? 33 : 7))
	{
		return true;
	}

	pass->found = pass->hevc ? lf_parse_hevc_sps(nal, pass->arena, pass->out)
	                         : lf_parse_h264_sps(nal, pass->arena, pass->out);
	return !pass->found;
}

static bool mkv_find_parameter_set(dd_arena* arena, dd_view_u8 data, bool hevc, lf_video_header* out)
{
	mkv_nal_pass pass;
	size_t pos = 0;

	pass.arena = arena;
	pass.hevc = hevc;
	pass.out = out;
	pass.found = false;

	if (mkv_starts_with_start_code(data))
	{
		lf_for_each_annexb_nal(data, mkv_visit_nal, &pass);
		return pass.found;
	}

	while (data.len - pos > 4)
	{
		const uint32_t length = lf_load_be32(data.p + pos);
		size_t take;
		dd_view_u8 nal;

		pos += 4;
		take = (uint64_t)length < data.len - pos ? length : data.len - pos;
		nal = lf_view_u8_sub(data, pos, take);
		if (!mkv_visit_nal(&pass, nal) || (uint64_t)nal.len < length)
		{
			break;
		}
		pos += nal.len;
	}

	return pass.found;
}

static uint32_t mkv_chroma_from_subsampling(uint64_t horizontal, uint64_t vertical)
{
	if (horizontal == 0 && vertical == 0)
	{
		return LF_CHROMA_FORMAT_YUV444;
	}
	if (horizontal == 1 && vertical == 0)
	{
		return LF_CHROMA_FORMAT_YUV422;
	}
	if (horizontal == 1 && vertical == 1)
	{
		return LF_CHROMA_FORMAT_YUV420;
	}
	if (horizontal == 2 && vertical == 0)
	{
		return LF_CHROMA_FORMAT_YUV411;
	}
	if (horizontal == 2 && vertical == 2)
	{
		return LF_CHROMA_FORMAT_YUV410;
	}
	if (horizontal == 0 && vertical == 1)
	{
		return LF_CHROMA_FORMAT_YUV440;
	}
	return LF_CHROMA_FORMAT_UNKNOWN;
}

/* The Colour element: H.273 code points as FFmpeg takes them - the reserved ones left out - with the range, the bit
   depth and the chroma subsampling. */
static void mkv_read_colour(dd_view_u8 data, lf_video_draft* video)
{
	bool has_horizontal = false;
	bool has_vertical = false;
	uint64_t horizontal = 0;
	uint64_t vertical = 0;
	mkv_children c = mkv_children_of(data);
	mkv_child e;

	while (mkv_children_next(&c, &e))
	{
		const mkv_uint v = mkv_to_uint(e.data);
		if (!v.ok)
		{
			continue;
		}

		switch (e.id)
		{
		case LF_MKV_ID_MATRIX_COEFFICIENTS:
			if (v.value <= 255 && v.value != 3)
			{
				video->matrix = (uint32_t)v.value;
			}
			break;
		case LF_MKV_ID_PRIMARIES:
			if (v.value <= 255 && v.value != 0 && v.value != 3)
			{
				video->color_primaries = (uint32_t)v.value;
			}
			break;
		case LF_MKV_ID_TRANSFER_CHARACTERISTICS:
			if (v.value <= 255 && v.value != 0 && v.value != 3)
			{
				video->transfer = (uint32_t)v.value;
			}
			break;
		case LF_MKV_ID_RANGE:
			if (v.value == 1 || v.value == 2)
			{
				video->full_range = v.value == 2;
			}
			break;
		case LF_MKV_ID_BITS_PER_CHANNEL:
			if (v.value > 0 && v.value <= 16)
			{
				video->bit_depth = (uint32_t)v.value;
			}
			break;
		case LF_MKV_ID_CHROMA_SUBSAMPLING_HORZ:
			horizontal = v.value;
			has_horizontal = true;
			break;
		case LF_MKV_ID_CHROMA_SUBSAMPLING_VERT:
			vertical = v.value;
			has_vertical = true;
			break;
		default: break;
		}
	}

	if (has_horizontal && has_vertical)
	{
		video->chroma = mkv_chroma_from_subsampling(horizontal, vertical);
	}
}

/* The turn a rectangular Projection states, as FFmpeg turns it into a display matrix: its roll turns the picture
   counter-clockwise, and a yaw of 180 degrees, applied first, mirrors it. Any other pose is not a flat turn, and a turn
   that is not a right angle is left out. */
static void mkv_read_projection(dd_view_u8 data, lf_video_draft* video)
{
	uint64_t type = 0;
	dd_view_u8 projection_private = {NULL, 0};
	double yaw = 0;
	double pitch = 0;
	double roll = 0;
	double turn;
	int32_t quarter_turns;
	mkv_children c = mkv_children_of(data);
	mkv_child e;

	while (mkv_children_next(&c, &e))
	{
		switch (e.id)
		{
		case LF_MKV_ID_PROJECTION_TYPE: type = mkv_uint_or(e.data, 0); break;
		case LF_MKV_ID_PROJECTION_PRIVATE: projection_private = e.data; break;
		case LF_MKV_ID_PROJECTION_POSE_YAW: yaw = mkv_to_float(e.data).ok ? mkv_to_float(e.data).value : 0; break;
		case LF_MKV_ID_PROJECTION_POSE_PITCH: pitch = mkv_to_float(e.data).ok ? mkv_to_float(e.data).value : 0; break;
		case LF_MKV_ID_PROJECTION_POSE_ROLL: roll = mkv_to_float(e.data).ok ? mkv_to_float(e.data).value : 0; break;
		default: break;
		}
	}

	if (type != 0 || (projection_private.len != 0 && projection_private.p[0] != 0))
	{
		return;
	}
	if (pitch != 0 || (yaw != 0 && yaw != 180 && yaw != -180))
	{
		return;
	}
	if (!isfinite(roll) || fabs(roll) > 360 || (yaw == 0 && roll == 0))
	{
		return;
	}

	turn = round(-roll / 90) * 90;
	if (fabs(turn + roll) > 1)
	{
		return;
	}

	quarter_turns = (int32_t)turn;
	video->rotation = (quarter_turns % 360 + 360) % 360;
	video->mirrored = yaw != 0;
}

typedef struct mkv_pixel_crop
{
	uint64_t left;
	uint64_t right;
	uint64_t top;
	uint64_t bottom;
} mkv_pixel_crop;

typedef struct mkv_video_fields
{
	mkv_pixel_crop crop;
	/* V_UNCOMPRESSED's FourCC, which names the picture's layout. */
	bool has_fourcc;
	uint32_t fourcc;
} mkv_video_fields;

static uint64_t mkv_gcd64(uint64_t a, uint64_t b)
{
	while (b != 0)
	{
		const uint64_t t = a % b;
		a = b;
		b = t;
	}
	return a;
}

/* The Video element: the picture's size before cropping, the pixel shape its display size gives - for every display
   unit but unknown, as FFmpeg computes it, and only when the file states a display size - and the flags, colour and
   turn it states. The crop it returns applies to the size a codec header gives too. */
static mkv_video_fields mkv_read_video(dd_view_u8 data, lf_video_draft* video)
{
	uint64_t width = 0;
	uint64_t height = 0;
	mkv_video_fields fields;
	mkv_pixel_crop* crop = &fields.crop;
	mkv_uint display_width = {false, 0};
	mkv_uint display_height = {false, 0};
	uint64_t display_unit = 0;
	uint64_t stereo_mode = 0;
	bool colour_read = false;
	mkv_children c = mkv_children_of(data);
	mkv_child e;

	memset(&fields, 0, sizeof fields);

	while (mkv_children_next(&c, &e))
	{
		switch (e.id)
		{
		case LF_MKV_ID_PIXEL_WIDTH: width = mkv_uint_or(e.data, 0); break;
		case LF_MKV_ID_PIXEL_HEIGHT: height = mkv_uint_or(e.data, 0); break;
		case LF_MKV_ID_PIXEL_CROP_LEFT: crop->left = mkv_uint_or(e.data, 0); break;
		case LF_MKV_ID_PIXEL_CROP_RIGHT: crop->right = mkv_uint_or(e.data, 0); break;
		case LF_MKV_ID_PIXEL_CROP_TOP: crop->top = mkv_uint_or(e.data, 0); break;
		case LF_MKV_ID_PIXEL_CROP_BOTTOM: crop->bottom = mkv_uint_or(e.data, 0); break;
		case LF_MKV_ID_DISPLAY_WIDTH: display_width = mkv_to_uint(e.data); break;
		case LF_MKV_ID_DISPLAY_HEIGHT: display_height = mkv_to_uint(e.data); break;
		case LF_MKV_ID_DISPLAY_UNIT: display_unit = mkv_uint_or(e.data, 0); break;
		case LF_MKV_ID_STEREO_MODE: stereo_mode = mkv_uint_or(e.data, 0); break;
		case LF_MKV_ID_FLAG_INTERLACED: video->interlaced = mkv_uint_or(e.data, 0) == 1; break;
		case LF_MKV_ID_ALPHA_MODE: video->alpha = mkv_uint_or(e.data, 0) == 1; break;
		case LF_MKV_ID_FRAME_RATE:
		{
			const mkv_float f = mkv_to_float(e.data);
			if (f.ok && isfinite(f.value) && f.value > 0)
			{
				video->frame_rate = f.value;
			}
			break;
		}
		case LF_MKV_ID_COLOUR:
			if (!colour_read)
			{
				mkv_read_colour(e.data, video);
			}
			colour_read = true;
			break;
		case LF_MKV_ID_PROJECTION: mkv_read_projection(e.data, video); break;
		case LF_MKV_ID_UNCOMPRESSED_FOURCC:
			if (e.data.len == 4)
			{
				fields.has_fourcc = true;
				fields.fourcc = lf_load_le32(e.data.p);
			}
			break;
		default: break;
		}
	}

	if (width == 0 || height == 0 || width > LF_MAX_IMAGE_DIMENSION || height > LF_MAX_IMAGE_DIMENSION)
	{
		memset(crop, 0, sizeof *crop);
		return fields;
	}

	if (crop->left >= width || crop->right >= width - crop->left || crop->top >= height ||
	    crop->bottom >= height - crop->top)
	{
		memset(crop, 0, sizeof *crop);
	}

	video->width = (uint32_t)width;
	video->height = (uint32_t)height;

	if (display_unit >= 4 || (!display_width.ok && !display_height.ok))
	{
		return fields;
	}

	{
		const uint64_t shown_width = width - crop->left - crop->right;
		const uint64_t shown_height = height - crop->top - crop->bottom;
		const uint64_t across = display_width.ok ? display_width.value : (display_unit == 0 ? shown_width : 0);
		const uint64_t down = display_height.ok ? display_height.value : (display_unit == 0 ? shown_height : 0);
		uint64_t shape_width;
		uint64_t shape_height;
		uint64_t divisor;

		if (across == 0 || down == 0 || across > LF_MKV_MAX_DISPLAY_SIZE || down > LF_MKV_MAX_DISPLAY_SIZE)
		{
			return fields;
		}

		/* A stereo picture packed side by side, or one above the other, shows each eye at its display size. */
		{
			const bool side_by_side = stereo_mode == 1 || stereo_mode == 8 || stereo_mode == 9 || stereo_mode == 11;
			const bool stacked = stereo_mode == 2 || stereo_mode == 3 || stereo_mode == 6 || stereo_mode == 7;

			shape_width = shown_height * across * (side_by_side ? 2u : 1u);
			shape_height = shown_width * down * (stacked ? 2u : 1u);
		}

		divisor = mkv_gcd64(shape_width, shape_height);
		shape_width /= divisor;
		shape_height /= divisor;

		if (shape_width <= 0xFFFFFFFFu && shape_height <= 0xFFFFFFFFu)
		{
			video->pixel_aspect_width = (uint32_t)shape_width;
			video->pixel_aspect_height = (uint32_t)shape_height;
		}
	}

	return fields;
}

/* The Audio element, with Matroska's defaults of 8 kHz and one channel as FFmpeg applies them, and its fallback to 8
   kHz for a rate it cannot use. The rate that plays is the output rate, which AAC with SBR states apart. Returns the
   coded bit depth, 0 when not stated. */
static uint64_t mkv_read_audio(dd_view_u8 data, lf_audio_draft* audio)
{
	const double max_rate = 2147483647.0;
	double rate = 8000;
	double output = 0;
	double plays;
	uint64_t channels = 1;
	uint64_t bit_depth = 0;
	mkv_children c = mkv_children_of(data);
	mkv_child e;

	while (mkv_children_next(&c, &e))
	{
		switch (e.id)
		{
		case LF_MKV_ID_SAMPLING_FREQUENCY:
			if (mkv_to_float(e.data).ok)
			{
				rate = mkv_to_float(e.data).value;
			}
			break;
		case LF_MKV_ID_OUTPUT_SAMPLING_FREQUENCY:
			output = mkv_to_float(e.data).ok ? mkv_to_float(e.data).value : 0;
			break;
		case LF_MKV_ID_CHANNELS: channels = mkv_uint_or(e.data, 1); break;
		case LF_MKV_ID_BIT_DEPTH: bit_depth = mkv_uint_or(e.data, 0); break;
		default: break;
		}
	}

	if (isnan(rate) || rate < 0 || rate > max_rate)
	{
		rate = 8000;
	}
	plays = output > 0 && output <= max_rate ? output : rate;

	audio->sample_rate = (uint32_t)plays;
	audio->channels = channels <= LF_MKV_MAX_CHANNELS ? (uint32_t)channels : 0;
	return bit_depth <= 64 ? bit_depth : 0;
}

/* DateUTC counts nanoseconds from the start of 2001, in UTC. */
static lf_date mkv_date_from_nanoseconds(int64_t nanoseconds)
{
	const int64_t per_second = 1000000000;
	const int64_t seconds_before_2001 = 978307200;
	int64_t seconds = nanoseconds / per_second;
	lf_date date;

	if (nanoseconds % per_second < 0)
	{
		--seconds;
	}
	lf_utc_date_from_seconds(seconds + seconds_before_2001, &date);
	return date;
}

/* Up to nine decimal digits, and no others. */
static bool mkv_parse_digits(dd_string text, uint64_t* value)
{
	uint64_t v = 0;
	size_t i;

	if (text.len == 0 || text.len > 9)
	{
		return false;
	}
	for (i = 0; i < text.len; ++i)
	{
		if (text.p[i] < '0' || text.p[i] > '9')
		{
			return false;
		}
		v = v * 10 + (text.p[i] - '0');
	}

	*value = v;
	return true;
}

static size_t mkv_find_char(dd_string text, char c, size_t from)
{
	size_t i;

	for (i = from; i < text.len; ++i)
	{
		if (text.p[i] == (uint8_t)c)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

/* A track's statistics tag DURATION, as mkvmerge and FFmpeg write it: "01:23:45.678901234". */
static bool mkv_parse_duration_tag(dd_string text, double* out)
{
	const size_t first = mkv_find_char(text, ':', 0);
	size_t second;
	uint64_t hours = 0;
	uint64_t minutes = 0;
	uint64_t seconds = 0;
	dd_string rest;
	size_t dot;
	double total;
	size_t i;

	if (first == SIZE_MAX)
	{
		return false;
	}
	second = mkv_find_char(text, ':', first + 1);
	if (second == SIZE_MAX)
	{
		return false;
	}

	rest = lf_string_sub(text, second + 1, text.len - second - 1);
	dot = mkv_find_char(rest, '.', 0);

	if (!mkv_parse_digits(lf_string_sub(text, 0, first), &hours) ||
	    !mkv_parse_digits(lf_string_sub(text, first + 1, second - first - 1), &minutes) ||
	    !mkv_parse_digits(lf_string_sub(rest, 0, dot == SIZE_MAX ? rest.len : dot), &seconds) || minutes >= 60 ||
	    seconds >= 60)
	{
		return false;
	}

	total = (double)(hours * 3600 + minutes * 60 + seconds);

	if (dot != SIZE_MAX)
	{
		double scale = 0.1;

		for (i = dot + 1; i < rest.len; ++i)
		{
			const uint8_t c = rest.p[i];

			if (c < '0' || c > '9')
			{
				return false;
			}
			total += (c - '0') * scale;
			scale /= 10;
		}
	}

	if (!(total > 0))
	{
		return false;
	}
	*out = total;
	return true;
}

/* A cover in the names Matroska's attachment conventions give one: cover.jpg, small_cover.png, cover_land.jpg and
   small_cover_land.png. */
static bool mkv_is_cover_name(dd_string name)
{
	size_t dot = SIZE_MAX;
	size_t i;

	for (i = 0; i < name.len; ++i)
	{
		if (name.p[i] == '.')
		{
			dot = i;
		}
	}
	if (dot != SIZE_MAX)
	{
		name = lf_string_sub(name, 0, dot);
	}

	return mkv_equal_ignoring_case(name, "cover") || mkv_equal_ignoring_case(name, "small_cover") ||
	       mkv_equal_ignoring_case(name, "cover_land") || mkv_equal_ignoring_case(name, "small_cover_land");
}

/* ---- Scan state -------------------------------------------------------------------------------------------------- */

/* An element found in the file rather than held in memory. */
typedef struct mkv_located
{
	uint32_t id;
	uint64_t offset;
	uint64_t data;
	/* The payload's size, or LF_MKV_UNKNOWN_SIZE. */
	uint64_t size;
} mkv_located;

/* How a track's blocks are read: not at all, only where it costs nothing, or as needed. */
typedef enum mkv_block_use
{
	MKV_BLOCK_NONE,
	/* Read only where it costs nothing. */
	MKV_BLOCK_CHEAP,
	MKV_BLOCK_NEEDED,
} mkv_block_use;

typedef struct mkv_track
{
	lf_media_stream_draft stream;
	uint64_t uid;
	uint64_t type;
	dd_string codec_id;
	dd_view_u8 codec_private;
	mkv_pixel_crop crop;
	/* What a muxer stripped from the front of every frame, and whether a frame can be read at all. */
	dd_view_u8 stripped;
	bool frames_readable;
	mkv_block_use block;
} mkv_track;

/* A SimpleTag: the names of the SimpleTags it nests in and its own, joined by "/", as FFmpeg keys it. */
typedef struct mkv_simple_tag
{
	dd_string key;
	dd_string value;
	dd_string language;
	bool binary;
} mkv_simple_tag;

typedef struct mkv_tag_group
{
	/* The Tags element it came from, which puts the groups in file order. */
	uint64_t offset;
	dd_string target_type;
	uint64_t* track_uids;
	size_t track_uid_count;
	size_t track_uid_cap;
	/* Chapters and attachments, which the result does not describe. */
	bool other_target;
	mkv_simple_tag* tags;
	size_t tag_count;
	size_t tag_cap;
} mkv_tag_group;

typedef struct mkv_info
{
	double duration;
	uint64_t timestamp_scale;
	dd_string title;
	dd_string muxing_app;
	dd_string writing_app;
	bool has_date_utc;
	int64_t date_utc;
} mkv_info;

typedef struct mkv_seek_entry
{
	uint32_t id;
	uint64_t position;
	bool done;
} mkv_seek_entry;

/* The whole scan: the file, the draft, what the walk has found so far, and a sticky failure that ends the walk. */
typedef struct mkv_scan
{
	lf_file* f;
	dd_arena* arena;
	lf_media_draft* out;
	lf_media_budget* budget;
	lf_scan_intent intent;
	uint64_t file_size;
	dd_string doc_type;
	uint64_t doc_type_version;
	uint64_t doc_type_read_version;
	uint64_t ebml_end;
	mkv_located segment;
	uint64_t segment_end;
	bool has_first_cluster;
	mkv_located first_cluster;
	mkv_seek_entry* seeks;
	size_t seek_count;
	size_t seek_cap;
	/* The top-level elements read, by offset. */
	uint64_t* read;
	size_t read_count;
	size_t read_cap;
	/* The top-level elements seen, for the structure listing. */
	mkv_located* elements;
	size_t element_count;
	size_t element_cap;
	bool has_info;
	mkv_info info;
	mkv_track* tracks;
	size_t track_count;
	size_t track_cap;
	bool have_tracks;
	mkv_tag_group* tag_groups;
	size_t tag_group_count;
	size_t tag_group_cap;
	size_t tag_count;
	size_t stream_tag_count;
	size_t attached_files;
	lf_media_picture_draft* pictures;
	size_t picture_count;
	size_t picture_cap;
	bool blocks_read;
	size_t needed;
	size_t cheap;
	/* The sticky failure: set once, with its text, and checked on entry to every step. */
	bool failed;
	dd_status error_status;
	dd_string error_text;
} mkv_scan;

static const char* mkv_element_name(uint32_t id)
{
	switch (id)
	{
	case LF_MKV_ID_SEEK_HEAD: return "SeekHead";
	case LF_MKV_ID_INFO: return "Info";
	case LF_MKV_ID_TRACKS: return "Tracks";
	case LF_MKV_ID_CLUSTER: return "Cluster";
	case LF_MKV_ID_CUES: return "Cues";
	case LF_MKV_ID_CHAPTERS: return "Chapters";
	case LF_MKV_ID_TAGS: return "Tags";
	case LF_MKV_ID_ATTACHMENTS: return "Attachments";
	case LF_MKV_ID_VOID: return "Void";
	case LF_MKV_ID_CRC32: return "CRC-32";
	default: return NULL;
	}
}

static const char* mkv_kind_name(uint32_t kind)
{
	switch (kind)
	{
	case LF_MEDIA_STREAM_KIND_VIDEO: return "video";
	case LF_MEDIA_STREAM_KIND_AUDIO: return "audio";
	case LF_MEDIA_STREAM_KIND_SUBTITLE: return "subtitle";
	case LF_MEDIA_STREAM_KIND_DATA: return "data";
	default: return "";
	}
}

static dd_status mkv_fail(mkv_scan* s, dd_string text)
{
	if (!s->failed)
	{
		s->failed = true;
		s->error_status = DD_MALFORMED;
		s->error_text = text;
	}
	return DD_MALFORMED;
}

static void mkv_read_top_level(mkv_scan* s, const mkv_located* e);
static void mkv_read_seek_head(mkv_scan* s, const mkv_located* e);
static void mkv_read_info(mkv_scan* s, const mkv_located* e);
static void mkv_read_tracks(mkv_scan* s, const mkv_located* e);
static void mkv_read_tags(mkv_scan* s, const mkv_located* e);
static void mkv_read_attachments(mkv_scan* s, const mkv_located* e);
static void mkv_read_track_entry(mkv_scan* s, dd_view_u8 entry, mkv_track* t);
static void mkv_read_encodings(mkv_scan* s, dd_view_u8 data, mkv_track* t);
static void mkv_describe_video(mkv_scan* s, mkv_track* t, dd_view_u8 extra);
static void mkv_describe_audio(mkv_scan* s, mkv_track* t, uint64_t bit_depth);
static void mkv_read_attached_file(mkv_scan* s, const mkv_located* file, uint64_t end);
static void mkv_take_block_group(mkv_scan* s, uint64_t offset, uint64_t end);
static void mkv_take_block(mkv_scan* s, uint64_t offset, uint64_t size);
static bool mkv_apply_frame(mkv_scan* s, mkv_track* t, dd_view_u8 frame);
static void mkv_sort_elements(mkv_scan* s);

/* The element at offset, its header read within end: false when no element starts there. */
static bool mkv_header_at(mkv_scan* s, uint64_t offset, uint64_t end, mkv_located* out)
{
	mkv_element h;
	size_t available;
	dd_view_u8 bytes;

	if (offset >= end)
	{
		return false;
	}

	available = (size_t)(end - offset < 12 ? end - offset : 12);
	bytes = lf_file_view(s->f, offset, available);
	if (!mkv_parse_header(bytes, &h))
	{
		return false;
	}

	out->id = h.id;
	out->offset = offset;
	out->data = offset + h.length;
	out->size = h.size;
	return true;
}

/* As much of an element's payload as lies in the segment, up to most. */
static size_t mkv_held_size(const mkv_scan* s, const mkv_located* e, size_t most)
{
	const uint64_t remaining = s->segment_end - e->data;
	const uint64_t available = e->size < remaining ? e->size : remaining;

	return (size_t)(available < most ? available : most);
}

static bool mkv_whole(const mkv_scan* s, const mkv_located* e)
{
	return e->size != LF_MKV_UNKNOWN_SIZE && e->size <= s->segment_end - e->data;
}

static void mkv_note(mkv_scan* s, const mkv_located* e)
{
	if (s->intent == LF_SCAN_INTENT_INSPECT && s->element_count < LF_MKV_MAX_TOP_LEVEL + LF_MKV_MAX_SEEK_ENTRIES)
	{
		mkv_located* slot = (mkv_located*)lf_draft_push(s->arena, (void**)&s->elements, &s->element_count,
		                                                &s->element_cap, sizeof *slot, _Alignof(mkv_located));
		if (slot != NULL)
		{
			*slot = *e;
		}
	}
}

static void mkv_read_ebml_header(mkv_scan* s)
{
	mkv_located h;
	dd_view_u8 payload;
	uint64_t read_version = 1;
	uint64_t max_id_length = 4;
	uint64_t max_size_length = 8;
	mkv_children c;
	mkv_child e;

	if (s->failed)
	{
		return;
	}

	if (!mkv_header_at(s, 0, s->file_size, &h) || h.id != LF_MKV_ID_EBML)
	{
		mkv_fail(s, (dd_string)DD_STR("the file has no EBML header"));
		return;
	}
	if (h.size == LF_MKV_UNKNOWN_SIZE || h.size > LF_MKV_MAX_EBML_HEADER || h.size > s->file_size - h.data)
	{
		mkv_fail(s, (dd_string)DD_STR("the EBML header cannot be read"));
		return;
	}

	payload = lf_file_copy(s->f, h.data, (size_t)h.size, s->arena);
	c = mkv_children_of(payload);
	while (mkv_children_next(&c, &e))
	{
		switch (e.id)
		{
		case LF_MKV_ID_EBML_READ_VERSION: read_version = mkv_uint_or(e.data, 1); break;
		case LF_MKV_ID_EBML_MAX_ID_LENGTH: max_id_length = mkv_uint_or(e.data, 4); break;
		case LF_MKV_ID_EBML_MAX_SIZE_LENGTH: max_size_length = mkv_uint_or(e.data, 8); break;
		case LF_MKV_ID_DOC_TYPE: s->doc_type = lf_text_from_utf8(s->arena, e.data); break;
		case LF_MKV_ID_DOC_TYPE_VERSION: s->doc_type_version = mkv_uint_or(e.data, 1); break;
		case LF_MKV_ID_DOC_TYPE_READ_VERSION: s->doc_type_read_version = mkv_uint_or(e.data, 1); break;
		default: break;
		}
	}

	/* What FFmpeg refuses: an EBML or a DocType it cannot read, and IDs or sizes longer than it parses. */
	if (read_version > 1 || max_id_length > 4 || max_size_length > 8)
	{
		mkv_fail(s, (dd_string)DD_STR("the file needs an EBML reader newer than version 1"));
		return;
	}

	if (s->doc_type_read_version > 3)
	{
		char text[128];

		(void)snprintf(text, sizeof text, "Matroska read version %" PRIu64 " is not read",
		               (uint64_t)s->doc_type_read_version);
		mkv_fail(s, dd_arena_string(s->arena, dd_string_cstr(text)));
		return;
	}

	s->ebml_end = h.data + h.size;
}

static void mkv_find_segment(mkv_scan* s)
{
	uint64_t offset;
	uint32_t skipped;

	if (s->failed)
	{
		return;
	}

	offset = s->ebml_end;
	for (skipped = 0;; ++skipped)
	{
		mkv_located e;

		if (!mkv_header_at(s, offset, s->file_size, &e))
		{
			break;
		}

		if (e.id == LF_MKV_ID_SEGMENT)
		{
			s->segment = e;
			s->segment_end = e.size == LF_MKV_UNKNOWN_SIZE || e.size > s->file_size - e.data ? s->file_size
			                                                                                 : e.data + e.size;
			return;
		}

		if ((e.id != LF_MKV_ID_VOID && e.id != LF_MKV_ID_CRC32) || skipped >= 16 || e.size == LF_MKV_UNKNOWN_SIZE ||
		    e.size > s->file_size - e.data)
		{
			break;
		}

		offset = e.data + e.size;
	}

	mkv_fail(s, (dd_string)DD_STR("the file has no Matroska segment"));
}

/* The Segment's top-level elements in order, by their headers alone, as far as the first Cluster. */
static void mkv_walk_segment(mkv_scan* s)
{
	uint64_t offset;
	size_t count;

	if (s->failed)
	{
		return;
	}

	offset = s->segment.data;
	for (count = 0; count < LF_MKV_MAX_TOP_LEVEL && offset < s->segment_end; ++count)
	{
		mkv_located e;

		if (!mkv_header_at(s, offset, s->segment_end, &e))
		{
			break;
		}

		mkv_note(s, &e);

		if (e.id == LF_MKV_ID_CLUSTER)
		{
			s->has_first_cluster = true;
			s->first_cluster = e;
			break;
		}

		if (e.size == LF_MKV_UNKNOWN_SIZE)
		{
			break;
		}

		mkv_read_top_level(s, &e);
		if (s->failed)
		{
			return;
		}
		if (e.size > s->segment_end - e.data)
		{
			break;
		}
		offset = e.data + e.size;
	}
}

/* The elements the SeekHeads point at. A SeekHead read on the way adds its entries, as the one many muxers leave at the
   end of the file does. As FFmpeg does, an element is read by the ID found where an entry points, not the ID the entry
   names. */
static void mkv_follow_seeks(mkv_scan* s, bool before_clusters)
{
	size_t i;

	if (s->failed)
	{
		return;
	}

	for (i = 0; i < s->seek_count; ++i)
	{
		const mkv_seek_entry entry = s->seeks[i];
		bool wanted;
		mkv_located e;
		size_t k;
		bool seen = false;

		if (entry.done)
		{
			continue;
		}
		if (before_clusters && s->has_first_cluster && entry.position > s->first_cluster.offset)
		{
			continue;
		}

		s->seeks[i].done = true;

		wanted = entry.id == LF_MKV_ID_INFO || entry.id == LF_MKV_ID_TRACKS || entry.id == LF_MKV_ID_TAGS ||
		         entry.id == LF_MKV_ID_ATTACHMENTS || entry.id == LF_MKV_ID_SEEK_HEAD;
		if (!wanted && s->intent != LF_SCAN_INTENT_INSPECT)
		{
			continue;
		}

		if (!mkv_header_at(s, entry.position, s->segment_end, &e))
		{
			continue;
		}

		for (k = 0; k < s->element_count; ++k)
		{
			if (s->elements[k].offset == e.offset)
			{
				seen = true;
			}
		}
		if (!seen)
		{
			mkv_note(s, &e);
		}
		if (wanted)
		{
			mkv_read_top_level(s, &e);
		}
		if (s->failed)
		{
			return;
		}
	}
}

static void mkv_read_top_level(mkv_scan* s, const mkv_located* e)
{
	size_t i;

	if (s->failed)
	{
		return;
	}
	if (e->id != LF_MKV_ID_SEEK_HEAD && e->id != LF_MKV_ID_INFO && e->id != LF_MKV_ID_TRACKS &&
	    e->id != LF_MKV_ID_TAGS && e->id != LF_MKV_ID_ATTACHMENTS)
	{
		return;
	}
	if (e->size == LF_MKV_UNKNOWN_SIZE || s->read_count >= LF_MKV_MAX_ELEMENT_READS)
	{
		return;
	}

	for (i = 0; i < s->read_count; ++i)
	{
		if (s->read[i] == e->offset)
		{
			return;
		}
	}

	{
		uint64_t* slot = (uint64_t*)lf_draft_push(s->arena, (void**)&s->read, &s->read_count, &s->read_cap,
		                                          sizeof *slot, _Alignof(uint64_t));
		if (slot != NULL)
		{
			*slot = e->offset;
		}
	}

	switch (e->id)
	{
	case LF_MKV_ID_SEEK_HEAD: mkv_read_seek_head(s, e); break;
	case LF_MKV_ID_INFO: mkv_read_info(s, e); break;
	case LF_MKV_ID_TRACKS: mkv_read_tracks(s, e); break;
	case LF_MKV_ID_TAGS: mkv_read_tags(s, e); break;
	case LF_MKV_ID_ATTACHMENTS: mkv_read_attachments(s, e); break;
	default: break;
	}
}

static void mkv_read_seek_head(mkv_scan* s, const mkv_located* e)
{
	const dd_view_u8 payload = lf_file_copy(s->f, e->data, mkv_held_size(s, e, LF_MKV_MAX_SMALL_ELEMENT), s->arena);
	mkv_children c = mkv_children_of(payload);
	mkv_child seek;

	while (mkv_children_next(&c, &seek))
	{
		mkv_children fields;
		mkv_child f;
		bool has_id = false;
		uint32_t id = 0;
		mkv_uint position = {false, 0};

		if (seek.id != LF_MKV_ID_SEEK)
		{
			continue;
		}

		fields = mkv_children_of(seek.data);
		while (mkv_children_next(&fields, &f))
		{
			if (f.id == LF_MKV_ID_SEEK_ID && f.data.len <= 4)
			{
				id = (uint32_t)mkv_uint_or(f.data, 0);
				has_id = true;
			}
			else if (f.id == LF_MKV_ID_SEEK_POSITION)
			{
				position = mkv_to_uint(f.data);
			}
		}

		if (!has_id || !position.ok || position.value >= s->segment_end - s->segment.data)
		{
			continue;
		}
		if (s->seek_count >= LF_MKV_MAX_SEEK_ENTRIES)
		{
			break;
		}

		{
			mkv_seek_entry* slot = (mkv_seek_entry*)lf_draft_push(s->arena, (void**)&s->seeks, &s->seek_count,
			                                                      &s->seek_cap, sizeof *slot, _Alignof(mkv_seek_entry));
			if (slot != NULL)
			{
				slot->id = id;
				slot->position = s->segment.data + position.value;
				slot->done = false;
			}
		}
	}
}

/* A list of views, grown in arena. */
typedef struct mkv_view_list
{
	dd_view_u8* items;
	size_t count;
	size_t cap;
} mkv_view_list;

static void mkv_push_view(dd_arena* arena, mkv_view_list* list, dd_view_u8 v)
{
	dd_view_u8* slot = (dd_view_u8*)lf_draft_push(arena, (void**)&list->items, &list->count, &list->cap, sizeof *slot,
	                                              _Alignof(dd_view_u8));
	if (slot != NULL)
	{
		*slot = v;
	}
}

/* The two byte runs one after the other, made in arena. */
static dd_view_u8 mkv_concat_bytes(dd_arena* arena, dd_view_u8 a, dd_view_u8 b)
{
	dd_slice_u8 out = dd_arena_bytes(arena, a.len + b.len);
	dd_view_u8 none = {NULL, 0};

	if (out.p == NULL)
	{
		return none;
	}
	if (a.len != 0)
	{
		memcpy(out.p, a.p, a.len);
	}
	if (b.len != 0)
	{
		memcpy(out.p + a.len, b.p, b.len);
	}
	return lf_slice_u8_view(out);
}

/* A text as a NUL-terminated C string, copied into arena, for the comparisons with names. */
/* A little-endian FourCC as the media helper writes it, made in arena. */
static dd_string mkv_fourcc_text(dd_arena* arena, uint32_t fourcc)
{
	uint8_t buf[32];
	const size_t n = lf_media_fourcc_text(fourcc, lf_slice_u8_make(buf, sizeof buf));

	return dd_arena_string(arena, lf_string_make(buf, n));
}

static const char* mkv_c_string(dd_arena* arena, dd_string s)
{
	dd_slice_u8 out = dd_arena_bytes(arena, s.len + 1);

	if (out.p == NULL)
	{
		return "";
	}
	if (s.len != 0)
	{
		memcpy(out.p, s.p, s.len);
	}
	out.p[s.len] = 0;
	return (const char*)out.p;
}

static void mkv_read_info(mkv_scan* s, const mkv_located* e)
{
	mkv_info info;
	mkv_float duration = {false, 0};
	dd_view_u8 payload;
	mkv_children c;
	mkv_child x;

	if (s->has_info || !mkv_whole(s, e) || e->size > LF_MKV_MAX_SMALL_ELEMENT)
	{
		return;
	}

	payload = lf_file_copy(s->f, e->data, (size_t)e->size, s->arena);

	memset(&info, 0, sizeof info);
	info.timestamp_scale = 1000000;
	info.title = dd_string_make(NULL, 0);
	info.muxing_app = dd_string_make(NULL, 0);
	info.writing_app = dd_string_make(NULL, 0);

	c = mkv_children_of(payload);
	while (mkv_children_next(&c, &x))
	{
		switch (x.id)
		{
		case LF_MKV_ID_TIMESTAMP_SCALE:
		{
			const mkv_uint v = mkv_to_uint(x.data);
			if (v.ok && v.value != 0)
			{
				info.timestamp_scale = v.value;
			}
			break;
		}
		case LF_MKV_ID_DURATION: duration = mkv_to_float(x.data); break;
		case LF_MKV_ID_TITLE: info.title = lf_text_from_utf8(s->arena, x.data); break;
		case LF_MKV_ID_MUXING_APP: info.muxing_app = lf_text_from_utf8(s->arena, x.data); break;
		case LF_MKV_ID_WRITING_APP: info.writing_app = lf_text_from_utf8(s->arena, x.data); break;
		case LF_MKV_ID_DATE_UTC:
			if (x.data.len == 8)
			{
				info.has_date_utc = true;
				info.date_utc = (int64_t)mkv_to_uint(x.data).value;
			}
			break;
		default: break;
		}
	}

	if (duration.ok && isfinite(duration.value) && duration.value > 0)
	{
		info.duration = duration.value * (double)info.timestamp_scale / 1e9;
	}

	s->info = info;
	s->has_info = true;
}

static void mkv_read_tracks(mkv_scan* s, const mkv_located* e)
{
	dd_view_u8 payload;
	mkv_children c;
	mkv_child entry;

	if (s->have_tracks || !mkv_whole(s, e) || e->size > LF_MKV_MAX_HELD_ELEMENT)
	{
		return;
	}

	payload = lf_file_copy(s->f, e->data, (size_t)e->size, s->arena);
	c = mkv_children_of(payload);
	while (mkv_children_next(&c, &entry))
	{
		mkv_track* slot;

		if (entry.id != LF_MKV_ID_TRACK_ENTRY)
		{
			continue;
		}
		if (s->track_count >= LF_MKV_MAX_TRACKS)
		{
			break;
		}

		slot = (mkv_track*)lf_draft_push(s->arena, (void**)&s->tracks, &s->track_count, &s->track_cap, sizeof *slot,
		                                 _Alignof(mkv_track));
		if (slot == NULL)
		{
			return;
		}

		mkv_read_track_entry(s, entry.data, slot);
		if (s->failed)
		{
			return;
		}
	}

	/* Damage after a track keeps the tracks before it; damage before any leaves none to keep. */
	if (c.damaged && s->track_count == 0)
	{
		return;
	}

	s->have_tracks = true;
}

static void mkv_read_track_entry(mkv_scan* s, dd_view_u8 entry, mkv_track* t)
{
	lf_media_stream_draft* st = &t->stream;
	dd_string language;
	dd_string language_bcp47;
	uint64_t default_duration = 0;
	dd_view_u8 video = {NULL, 0};
	dd_view_u8 audio = {NULL, 0};
	dd_view_u8 encodings = {NULL, 0};
	mkv_children c;
	mkv_child e;

	memset(t, 0, sizeof *t);
	t->frames_readable = true;
	t->block = MKV_BLOCK_NONE;
	st->video.color_primaries = 2;
	st->video.transfer = 2;
	st->video.matrix = 2;
	st->is_default = true;
	language = mkv_text(s->arena, "eng");
	language_bcp47 = dd_string_make(NULL, 0);
	t->codec_id = dd_string_make(NULL, 0);
	t->codec_private.p = NULL;
	t->codec_private.len = 0;
	st->title = dd_string_make(NULL, 0);
	st->codec = dd_string_make(NULL, 0);
	st->codec_tag = dd_string_make(NULL, 0);
	st->language = dd_string_make(NULL, 0);

	c = mkv_children_of(entry);
	while (mkv_children_next(&c, &e))
	{
		switch (e.id)
		{
		case LF_MKV_ID_TRACK_NUMBER: st->id = mkv_uint_or(e.data, 0); break;
		case LF_MKV_ID_TRACK_UID: t->uid = mkv_uint_or(e.data, 0); break;
		case LF_MKV_ID_TRACK_TYPE: t->type = mkv_uint_or(e.data, 0); break;
		case LF_MKV_ID_FLAG_DEFAULT: st->is_default = mkv_uint_or(e.data, 1) != 0; break;
		case LF_MKV_ID_FLAG_COMMENTARY: st->commentary = mkv_uint_or(e.data, 0) != 0; break;
		case LF_MKV_ID_FLAG_VISUAL_IMPAIRED: st->audio_description = mkv_uint_or(e.data, 0) != 0; break;
		case LF_MKV_ID_DEFAULT_DURATION: default_duration = mkv_uint_or(e.data, 0); break;
		case LF_MKV_ID_NAME: st->title = lf_text_from_utf8(s->arena, e.data); break;
		case LF_MKV_ID_LANGUAGE: language = lf_text_from_utf8(s->arena, e.data); break;
		case LF_MKV_ID_LANGUAGE_BCP47: language_bcp47 = lf_text_from_utf8(s->arena, e.data); break;
		case LF_MKV_ID_CODEC_ID: t->codec_id = lf_text_from_utf8(s->arena, e.data); break;
		case LF_MKV_ID_CODEC_PRIVATE: t->codec_private = e.data; break;
		case LF_MKV_ID_VIDEO: video = e.data; break;
		case LF_MKV_ID_AUDIO: audio = e.data; break;
		case LF_MKV_ID_CONTENT_ENCODINGS: encodings = e.data; break;
		default: break;
		}
	}

	/* LanguageBCP47, where there is one, replaces Language; "und" names no language at all. */
	st->language = language_bcp47.len != 0 ? language_bcp47 : language.len != 0 ? language : mkv_text(s->arena, "eng");
	if (dd_string_eq(st->language, (dd_string)DD_STR("und")))
	{
		st->language = dd_string_make(NULL, 0);
	}

	st->kind = t->type == 1      ? LF_MEDIA_STREAM_KIND_VIDEO
	           : t->type == 2    ? LF_MEDIA_STREAM_KIND_AUDIO
	           : t->type == 0x11 ? LF_MEDIA_STREAM_KIND_SUBTITLE
	                             : LF_MEDIA_STREAM_KIND_DATA;
	st->codec_tag = t->codec_id;

	if (mkv_codec_fits_kind(t->codec_id, st->kind))
	{
		st->codec = mkv_text(s->arena, mkv_codec_from_id(t->codec_id));
	}
	if (dd_string_eq(st->codec, (dd_string)DD_STR("webvtt")))
	{
		st->kind = LF_MEDIA_STREAM_KIND_SUBTITLE;
	}

	mkv_read_encodings(s, encodings, t);
	if (s->failed)
	{
		return;
	}

	if (st->kind == LF_MEDIA_STREAM_KIND_VIDEO)
	{
		dd_view_u8 extra = t->codec_private;
		mkv_video_fields fields;

		/* A Video for Windows track names its codec in a BITMAPINFOHEADER, whose own data follows it. */
		if (dd_string_eq(t->codec_id, (dd_string)DD_STR("V_MS/VFW/FOURCC")))
		{
			if (t->codec_private.len >= 40)
			{
				(void)lf_read_bitmap_info(t->codec_private, s->arena, st);
			}
			extra = extra.len >= 40 ? lf_view_u8_from(extra, 40) : lf_view_u8_make(NULL, 0);
		}

		fields = mkv_read_video(video, &st->video);
		t->crop = fields.crop;
		if (default_duration > 0)
		{
			st->video.frame_rate = 1e9 / (double)default_duration;
		}

		/* An uncompressed track names its layout with a FourCC, as FFmpeg tags it. */
		if (dd_string_eq(t->codec_id, (dd_string)DD_STR("V_UNCOMPRESSED")) && fields.has_fourcc)
		{
			st->codec_tag = mkv_fourcc_text(s->arena, fields.fourcc);
		}
		mkv_describe_video(s, t, extra);
	}
	else if (st->kind == LF_MEDIA_STREAM_KIND_AUDIO)
	{
		const uint64_t bit_depth = mkv_read_audio(audio, &st->audio);

		/* An ACM track names its codec in a WAVEFORMATEX; FFmpeg keeps the container's rate. */
		if (dd_string_eq(t->codec_id, (dd_string)DD_STR("A_MS/ACM")))
		{
			const uint32_t rate = st->audio.sample_rate;
			const uint32_t channels = st->audio.channels;
			uint32_t avg_bytes = 0;
			uint16_t block_align = 0;

			if (lf_read_wave_format(t->codec_private, s->arena, st, &avg_bytes, &block_align))
			{
				st->audio.sample_rate = rate;
				if (st->audio.channels == 0)
				{
					st->audio.channels = channels;
				}
			}
		}
		else
		{
			mkv_describe_audio(s, t, bit_depth);
		}
	}
}

/* A ContentEncoding undoes what a muxer did to the frames or the CodecPrivate: header stripping is undone here, a
   compressed CodecPrivate inflated, and frames otherwise compressed or encrypted are left unread. More than one
   encoding, which FFmpeg does not combine, leaves the frames unread too. */
static void mkv_read_encodings(mkv_scan* s, dd_view_u8 data, mkv_track* t)
{
	size_t count = 0;
	uint64_t scope = 1;
	uint64_t type = 0;
	uint64_t algorithm = 0;
	dd_view_u8 settings = {NULL, 0};
	mkv_children c = mkv_children_of(data);
	mkv_child e;

	while (mkv_children_next(&c, &e))
	{
		mkv_children fields;
		mkv_child f;

		if (e.id != LF_MKV_ID_CONTENT_ENCODING || ++count > 1)
		{
			continue;
		}

		fields = mkv_children_of(e.data);
		while (mkv_children_next(&fields, &f))
		{
			if (f.id == LF_MKV_ID_CONTENT_ENCODING_SCOPE)
			{
				scope = mkv_uint_or(f.data, 1);
			}
			else if (f.id == LF_MKV_ID_CONTENT_ENCODING_TYPE)
			{
				type = mkv_uint_or(f.data, 0);
			}
			else if (f.id == LF_MKV_ID_CONTENT_COMPRESSION)
			{
				mkv_children compression = mkv_children_of(f.data);
				mkv_child x;

				while (mkv_children_next(&compression, &x))
				{
					if (x.id == LF_MKV_ID_CONTENT_COMP_ALGO)
					{
						algorithm = mkv_uint_or(x.data, 0);
					}
					else if (x.id == LF_MKV_ID_CONTENT_COMP_SETTINGS)
					{
						settings = x.data;
					}
				}
			}
		}
	}

	if (count == 0)
	{
		return;
	}

	if (count > 1 || type != 0)
	{
		if (count > 1 || (scope & 1))
		{
			t->frames_readable = false;
		}
		return;
	}

	if (algorithm == 3)
	{
		if (scope & 1)
		{
			t->stripped = settings;
		}
		if (scope & 2)
		{
			t->codec_private = mkv_concat_bytes(s->arena, settings, t->codec_private);
		}
		return;
	}

	if (scope & 1)
	{
		t->frames_readable = false;
	}

	if ((scope & 2) && t->codec_private.len != 0)
	{
		/* Within what the scan may inflate in all; what fails or would pass it holds nothing. */
		dd_view_u8 inflated = {NULL, 0};
		const size_t limit = lf_media_budget_inflate_limit(s->budget, LF_MKV_MAX_HELD_ELEMENT);

		if (algorithm != 0 || limit == 0 || !lf_zlib_inflate(t->codec_private, s->arena, limit, &inflated))
		{
			inflated.p = NULL;
			inflated.len = 0;
		}
		lf_media_budget_inflated(s->budget, inflated.len);
		t->codec_private = inflated;
	}
}

/* The codec header in a video track's private data, and whether its first block is needed for what only the bitstream
   says. */
static void mkv_describe_video(mkv_scan* s, mkv_track* t, dd_view_u8 extra)
{
	lf_media_stream_draft* st = &t->stream;
	const char* codec = mkv_c_string(s->arena, st->codec);
	lf_video_header h;
	bool parsed = false;
	const lf_video_draft* v;

	lf_video_header_reset(&h);

	if (strcmp(codec, "h264") == 0)
	{
		parsed = extra.len != 0 && extra.p[0] == 1 ? lf_parse_avc_config(extra, s->arena, &h)
		                                           : mkv_find_parameter_set(s->arena, extra, false, &h);
	}
	else if (strcmp(codec, "hevc") == 0)
	{
		/* FFmpeg's rule for telling an hvcC from an Annex B stream. */
		const bool config = extra.len > 3 && (extra.p[0] != 0 || extra.p[1] != 0 || extra.p[2] > 1);
		parsed = config ? lf_parse_hevc_config(extra, s->arena, &h) : mkv_find_parameter_set(s->arena, extra, true, &h);
	}
	else if (strcmp(codec, "av1") == 0)
	{
		parsed = lf_parse_av1_config(extra, s->arena, &h);
	}
	else if (strcmp(codec, "vp9") == 0)
	{
		parsed = mkv_read_vp9_features(s->arena, extra, &h);
	}
	else if (strcmp(codec, "mpeg4") == 0)
	{
		parsed = lf_parse_mpeg4_video(extra, s->arena, &h);
	}
	else if (strcmp(codec, "mpeg1") == 0 || strcmp(codec, "mpeg2") == 0)
	{
		parsed = lf_parse_mpeg12_video(extra, s->arena, &h);
	}
	else if (strcmp(codec, "theora") == 0)
	{
		dd_view_u8 packet;

		parsed = mkv_first_xiph_packet(extra, &packet) && lf_parse_theora_header(packet, s->arena, &h);
	}

	if (parsed)
	{
		lf_apply_video_header(&h, &st->video);
	}
	if (!t->frames_readable)
	{
		return;
	}

	v = &st->video;

	if (strcmp(codec, "h264") == 0 || strcmp(codec, "hevc") == 0 || strcmp(codec, "av1") == 0 ||
	    strcmp(codec, "mpeg4") == 0 || strcmp(codec, "mpeg1") == 0 || strcmp(codec, "mpeg2") == 0)
	{
		if (!parsed)
		{
			t->block = MKV_BLOCK_NEEDED;
		}
	}
	else if (strcmp(codec, "vp9") == 0 || strcmp(codec, "mjpeg") == 0)
	{
		if (v->chroma == LF_CHROMA_FORMAT_UNKNOWN || v->bit_depth == 0)
		{
			t->block = MKV_BLOCK_NEEDED;
		}
	}
	else if (strcmp(codec, "vp8") == 0)
	{
		if (v->width == 0 || v->height == 0)
		{
			t->block = MKV_BLOCK_NEEDED;
		}
	}
}

/* The coded sample format for PCM and lossless codecs, and the codec header in the private data. */
static void mkv_describe_audio(mkv_scan* s, mkv_track* t, uint64_t bit_depth)
{
	lf_media_stream_draft* st = &t->stream;
	const char* codec = mkv_c_string(s->arena, st->codec);
	const dd_view_u8 data = t->codec_private;
	lf_audio_header h;
	bool parsed = false;

	memset(&h, 0, sizeof h);

	if (strcmp(codec, "pcm") == 0)
	{
		/* FFmpeg reads PCM without a BitDepth as 16-bit integers or 32-bit floats. */
		st->audio.float_samples = mkv_starts_with(t->codec_id, "A_PCM/FLOAT");
		st->audio.bits_per_sample = (uint32_t)(bit_depth != 0 ? bit_depth : st->audio.float_samples ? 32 : 16);
	}
	else if (mkv_is_lossless(codec) && bit_depth != 0)
	{
		st->audio.bits_per_sample = (uint32_t)bit_depth;
	}

	if (strcmp(codec, "aac") == 0)
	{
		parsed = lf_parse_aac_config(data, s->arena, &h);
	}
	else if (strcmp(codec, "opus") == 0)
	{
		uint32_t pre_skip = 0;

		parsed = lf_parse_opus_head(data, s->arena, &h, &pre_skip);
	}
	else if (strcmp(codec, "vorbis") == 0)
	{
		dd_view_u8 packet;

		parsed = mkv_first_xiph_packet(data, &packet) && lf_parse_vorbis_header(packet, s->arena, &h);
	}
	else if (strcmp(codec, "flac") == 0)
	{
		/* "fLaC", then the STREAMINFO block's header and its 34 bytes. */
		uint64_t total_samples = 0;

		parsed = data.len >= 42 && mkv_starts_with(lf_string_make(data.p, data.len), "fLaC") &&
		         (data.p[4] & 0x7F) == 0 &&
		         lf_parse_flac_streaminfo(lf_view_u8_sub(data, 8, 34), s->arena, &h, &total_samples);
	}
	else if (strcmp(codec, "alac") == 0)
	{
		parsed = lf_parse_alac_config(data, s->arena, &h);
	}

	if (parsed)
	{
		lf_apply_audio_header(&h, &st->audio);
	}
	else if (strcmp(codec, "aac") == 0)
	{
		st->audio.profile = mkv_text(s->arena, mkv_aac_profile_from_id(t->codec_id));
	}

	if (data.len == 0 && t->frames_readable &&
	    (strcmp(codec, "ac3") == 0 || strcmp(codec, "eac3") == 0 || strcmp(codec, "dts") == 0))
	{
		t->block = MKV_BLOCK_CHEAP;
	}
}

/* A SimpleTag and those nested in it, each keyed by the names it nests in as FFmpeg keys them, "ARTIST/SORT_WITH". A
   tag without a name is skipped with what it holds, as FFmpeg skips it. */
static void mkv_flatten(mkv_scan* s, dd_view_u8 data, dd_string parent, uint32_t depth, mkv_tag_group* group)
{
	dd_string name = dd_string_make(NULL, 0);
	dd_string value = dd_string_make(NULL, 0);
	dd_string language = dd_string_make(NULL, 0);
	dd_string language_bcp47 = dd_string_make(NULL, 0);
	bool has_value = false;
	bool has_binary = false;
	size_t binary = 0;
	mkv_view_list nested = {NULL, 0, 0};
	mkv_children c = mkv_children_of(data);
	mkv_child e;
	dd_string key;
	dd_string tag_language;
	size_t i;

	while (mkv_children_next(&c, &e))
	{
		switch (e.id)
		{
		case LF_MKV_ID_TAG_NAME: name = lf_text_from_utf8(s->arena, e.data); break;
		case LF_MKV_ID_TAG_STRING:
			value = lf_text_from_utf8(s->arena, e.data);
			has_value = true;
			break;
		case LF_MKV_ID_TAG_BINARY:
			binary = e.data.len;
			has_binary = true;
			break;
		case LF_MKV_ID_TAG_LANGUAGE: language = lf_text_from_utf8(s->arena, e.data); break;
		case LF_MKV_ID_TAG_LANGUAGE_BCP47: language_bcp47 = lf_text_from_utf8(s->arena, e.data); break;
		case LF_MKV_ID_SIMPLE_TAG: mkv_push_view(s->arena, &nested, e.data); break;
		default: break;
		}
	}

	if (name.len == 0 || parent.len + 1 + name.len > LF_MKV_MAX_TAG_KEY)
	{
		return;
	}

	key = parent.len == 0 ? name : mkv_join(s->arena, mkv_join(s->arena, parent, mkv_text(s->arena, "/")), name);
	tag_language = language_bcp47.len != 0 ? language_bcp47 : language;
	if (dd_string_eq(tag_language, (dd_string)DD_STR("und")))
	{
		tag_language = dd_string_make(NULL, 0);
	}

	if (s->tag_count >= LF_MKV_MAX_TAGS)
	{
		return;
	}

	if (has_value || has_binary)
	{
		mkv_simple_tag* slot;

		++s->tag_count;
		slot = (mkv_simple_tag*)lf_draft_push(s->arena, (void**)&group->tags, &group->tag_count, &group->tag_cap,
		                                      sizeof *slot, _Alignof(mkv_simple_tag));
		if (slot != NULL)
		{
			slot->key = key;
			slot->language = tag_language;
			slot->binary = !has_value;
			if (has_value)
			{
				slot->value = value;
			}
			else
			{
				char text[128];

				(void)snprintf(text, sizeof text, "%" PRIu64 " bytes of binary data", (uint64_t)binary);
				slot->value = dd_arena_string(s->arena, dd_string_cstr(text));
			}
		}
	}

	if (depth + 1 >= LF_MKV_MAX_TAG_DEPTH)
	{
		return;
	}
	for (i = 0; i < nested.count; ++i)
	{
		mkv_flatten(s, nested.items[i], key, depth + 1, group);
	}
}

static void mkv_read_targets(dd_arena* arena, dd_view_u8 data, mkv_tag_group* group)
{
	mkv_children c = mkv_children_of(data);
	mkv_child e;

	while (mkv_children_next(&c, &e))
	{
		const uint64_t v = mkv_uint_or(e.data, 0);

		switch (e.id)
		{
		case LF_MKV_ID_TARGET_TYPE: group->target_type = lf_text_from_utf8(arena, e.data); break;
		case LF_MKV_ID_TAG_TRACK_UID:
			if (v != 0 && group->track_uid_count < LF_MKV_MAX_TRACKS)
			{
				uint64_t* slot = (uint64_t*)lf_draft_push(arena, (void**)&group->track_uids, &group->track_uid_count,
				                                          &group->track_uid_cap, sizeof *slot, _Alignof(uint64_t));
				if (slot != NULL)
				{
					*slot = v;
				}
			}
			break;
		case LF_MKV_ID_TAG_CHAPTER_UID:
		case LF_MKV_ID_TAG_ATTACHMENT_UID:
			if (v != 0)
			{
				group->other_target = true;
			}
			break;
		default: break;
		}
	}
}

static void mkv_read_tags(mkv_scan* s, const mkv_located* e)
{
	const dd_view_u8 payload = lf_file_copy(s->f, e->data, mkv_held_size(s, e, LF_MKV_MAX_HELD_ELEMENT), s->arena);
	mkv_children c = mkv_children_of(payload);
	mkv_child tag;

	while (mkv_children_next(&c, &tag))
	{
		mkv_tag_group group;
		mkv_view_list simple = {NULL, 0, 0};
		mkv_children parts;
		mkv_child p;
		size_t i;

		if (s->tag_count >= LF_MKV_MAX_TAGS)
		{
			break;
		}
		if (tag.id != LF_MKV_ID_TAG)
		{
			continue;
		}

		memset(&group, 0, sizeof group);
		group.offset = e->offset;
		group.target_type = dd_string_make(NULL, 0);

		parts = mkv_children_of(tag.data);
		while (mkv_children_next(&parts, &p))
		{
			if (p.id == LF_MKV_ID_TARGETS)
			{
				mkv_read_targets(s->arena, p.data, &group);
			}
			else if (p.id == LF_MKV_ID_SIMPLE_TAG)
			{
				mkv_push_view(s->arena, &simple, p.data);
			}
		}

		for (i = 0; i < simple.count; ++i)
		{
			mkv_flatten(s, simple.items[i], dd_string_make(NULL, 0), 0, &group);
		}

		if (group.tag_count != 0)
		{
			mkv_tag_group* slot = (mkv_tag_group*)lf_draft_push(s->arena, (void**)&s->tag_groups, &s->tag_group_count,
			                                                    &s->tag_group_cap, sizeof *slot,
			                                                    _Alignof(mkv_tag_group));
			if (slot != NULL)
			{
				*slot = group;
			}
		}
		if (s->failed)
		{
			return;
		}
	}
}

/* The attached files by their headers. FileData is located, never read. */
static void mkv_read_attachments(mkv_scan* s, const mkv_located* e)
{
	const uint64_t end = e->data + (e->size < s->segment_end - e->data ? e->size : s->segment_end - e->data);
	uint64_t offset = e->data;

	while (s->attached_files < LF_MKV_MAX_ATTACHED_FILES && offset < end)
	{
		mkv_located file;
		uint64_t file_end;

		if (!mkv_header_at(s, offset, end, &file) || file.size == LF_MKV_UNKNOWN_SIZE)
		{
			break;
		}

		++s->attached_files;
		if (file.id == LF_MKV_ID_ATTACHED_FILE)
		{
			file_end = file.data + (file.size < end - file.data ? file.size : end - file.data);
			mkv_read_attached_file(s, &file, file_end);
			if (s->failed)
			{
				return;
			}
		}
		if (file.size > end - file.data)
		{
			break;
		}
		offset = file.data + file.size;
	}
}

static void mkv_read_attached_file(mkv_scan* s, const mkv_located* file, uint64_t end)
{
	dd_string name = dd_string_make(NULL, 0);
	dd_string mime = dd_string_make(NULL, 0);
	dd_string description = dd_string_make(NULL, 0);
	bool has_data = false;
	uint64_t data_offset = 0;
	uint64_t data_size = 0;
	uint64_t offset = file->data;
	size_t n;

	for (n = 0; n < LF_MKV_MAX_ATTACHED_FILE_CHILDREN && offset < end; ++n)
	{
		mkv_located el;

		if (!mkv_header_at(s, offset, end, &el) || el.size == LF_MKV_UNKNOWN_SIZE || el.size > end - el.data)
		{
			break;
		}

		switch (el.id)
		{
		case LF_MKV_ID_FILE_NAME:
		case LF_MKV_ID_FILE_MIME_TYPE:
		case LF_MKV_ID_FILE_DESCRIPTION:
		{
			dd_string text = dd_string_make(NULL, 0);

			if (el.size <= LF_MKV_MAX_ATTACHMENT_TEXT)
			{
				const dd_view_u8 bytes = lf_file_copy(s->f, el.data, (size_t)el.size, s->arena);
				text = lf_text_from_utf8(s->arena, bytes);
			}

			if (el.id == LF_MKV_ID_FILE_NAME)
			{
				name = text;
			}
			else if (el.id == LF_MKV_ID_FILE_MIME_TYPE)
			{
				mime = text;
			}
			else
			{
				description = text;
			}
			break;
		}
		case LF_MKV_ID_FILE_DATA:
			has_data = true;
			data_offset = el.data;
			data_size = el.size;
			break;
		default: break;
		}

		offset = el.data + el.size;
	}

	if (!has_data || data_size == 0 || mime.len < 6 || !mkv_equal_ignoring_case(lf_string_sub(mime, 0, 6), "image/"))
	{
		return;
	}

	{
		lf_media_picture_draft picture;
		lf_media_picture_draft* slot;

		memset(&picture, 0, sizeof picture);
		picture.location.offset = data_offset;
		picture.location.size = data_size;
		picture.data = lf_view_u8_make(NULL, 0);
		picture.mime_type = mime;
		picture.type = mkv_is_cover_name(name) ? 3 : 0;
		picture.description = description.len == 0 ? name : description;

		slot = (lf_media_picture_draft*)lf_draft_push(s->arena, (void**)&s->pictures, &s->picture_count,
		                                              &s->picture_cap, sizeof *slot, _Alignof(lf_media_picture_draft));
		if (slot != NULL)
		{
			*slot = picture;
		}
	}
}

static void mkv_take_block_group(mkv_scan* s, uint64_t offset, uint64_t end)
{
	size_t n;

	for (n = 0; n < LF_MKV_MAX_BLOCK_GROUP_CHILDREN && offset < end; ++n)
	{
		mkv_located e;

		if (!mkv_header_at(s, offset, end, &e) || e.size == LF_MKV_UNKNOWN_SIZE)
		{
			return;
		}

		if (e.id == LF_MKV_ID_BLOCK)
		{
			mkv_take_block(s, e.data, e.size < end - e.data ? e.size : end - e.data);
			return;
		}

		if (e.size > end - e.data)
		{
			return;
		}
		offset = e.data + e.size;
	}
}

/* The first block of each track that needs one, from the start of the first Cluster. */
static void mkv_read_first_blocks(mkv_scan* s)
{
	mkv_located cluster;
	bool unknown;
	uint64_t end;
	uint64_t offset;
	size_t i;
	size_t n;

	if (s->failed || s->blocks_read || !s->have_tracks || !s->has_first_cluster)
	{
		return;
	}
	s->blocks_read = true;

	for (i = 0; i < s->track_count; ++i)
	{
		if (s->tracks[i].block == MKV_BLOCK_NEEDED)
		{
			++s->needed;
		}
		else if (s->tracks[i].block == MKV_BLOCK_CHEAP)
		{
			++s->cheap;
		}
	}

	cluster = s->first_cluster;
	if (s->needed == 0 && (s->cheap == 0 || cluster.data >= LF_MKV_CHEAP_SPAN))
	{
		return;
	}

	unknown = cluster.size == LF_MKV_UNKNOWN_SIZE;
	end = unknown || cluster.size > s->segment_end - cluster.data ? s->segment_end : cluster.data + cluster.size;
	offset = cluster.data;

	for (n = 0; n < LF_MKV_MAX_CLUSTER_CHILDREN && offset < end && (s->needed > 0 || s->cheap > 0); ++n)
	{
		mkv_located e;
		bool in_cluster;
		uint64_t size;

		if (offset >= (s->needed > 0 ? cluster.data + LF_MKV_NEEDED_BLOCK_SPAN : LF_MKV_CHEAP_SPAN))
		{
			break;
		}

		if (!mkv_header_at(s, offset, end, &e) || e.size == LF_MKV_UNKNOWN_SIZE)
		{
			break;
		}

		/* A Cluster of unknown size ends where an element that cannot be its child begins. */
		in_cluster = e.id == LF_MKV_ID_SIMPLE_BLOCK || e.id == LF_MKV_ID_BLOCK_GROUP ||
		             e.id == LF_MKV_ID_CLUSTER_TIMESTAMP || e.id == LF_MKV_ID_CLUSTER_POSITION ||
		             e.id == LF_MKV_ID_CLUSTER_PREV_SIZE || e.id == LF_MKV_ID_SILENT_TRACKS ||
		             e.id == LF_MKV_ID_ENCRYPTED_BLOCK || e.id == LF_MKV_ID_VOID || e.id == LF_MKV_ID_CRC32;
		if (unknown && !in_cluster)
		{
			break;
		}

		size = e.size < end - e.data ? e.size : end - e.data;
		if (e.id == LF_MKV_ID_SIMPLE_BLOCK)
		{
			mkv_take_block(s, e.data, size);
		}
		else if (e.id == LF_MKV_ID_BLOCK_GROUP)
		{
			mkv_take_block_group(s, e.data, e.data + size);
		}
		if (s->failed)
		{
			return;
		}

		if (e.size > end - e.data)
		{
			break;
		}
		offset = e.data + e.size;
	}
}

/* A block's track, then its first frame - past the lace sizes when it is laced - with what the muxer stripped put back
   in front. */
static void mkv_take_block(mkv_scan* s, uint64_t offset, uint64_t size)
{
	const size_t head_len = (size_t)(size < LF_MKV_MAX_BLOCK_HEADER ? size : LF_MKV_MAX_BLOCK_HEADER);
	const dd_view_u8 head = lf_file_copy(s->f, offset, head_len, s->arena);
	size_t number_length;
	uint64_t number;
	size_t i;
	mkv_track* t = NULL;
	mkv_block_use use;
	uint8_t lacing;
	size_t pos;
	uint64_t frame_size;
	bool video;
	uint64_t wanted;

	if (head.len == 0 || head.p[0] == 0)
	{
		return;
	}

	number_length = (size_t)mkv_clz8(head.p[0]) + 1;
	if (head.len < number_length + 3)
	{
		return;
	}

	number = head.p[0] & (0xFFu >> number_length);
	for (i = 1; i < number_length; ++i)
	{
		number = number << 8 | head.p[i];
	}

	/* The first track that needs a block, of those with one wanted. */
	for (i = 0; i < s->track_count; ++i)
	{
		if (s->tracks[i].stream.id == number && s->tracks[i].block != MKV_BLOCK_NONE)
		{
			t = &s->tracks[i];
			break;
		}
	}
	if (t == NULL)
	{
		return;
	}

	/* Only a track's first block is read, whatever it holds. */
	if (t->block == MKV_BLOCK_NEEDED)
	{
		--s->needed;
	}
	else
	{
		--s->cheap;
	}
	use = t->block;
	t->block = MKV_BLOCK_NONE;

	lacing = (head.p[number_length + 2] >> 1) & 3;
	pos = number_length + 3;
	frame_size = size - pos;

	if (lacing != 0)
	{
		size_t laces;
		uint64_t first = 0;

		if (pos >= head.len)
		{
			return;
		}
		laces = head.p[pos++] + 1u;

		/* Fixed lacing divides the block evenly. Xiph and EBML lacing give every size but the last, which are walked to
		   find where the frames begin. */
		for (i = 0; lacing != 2 && i + 1 < laces; ++i)
		{
			uint64_t lace = 0;

			if (lacing == 1)
			{
				for (;;)
				{
					uint8_t b;

					if (pos >= head.len)
					{
						return;
					}
					b = head.p[pos++];
					lace += b;
					if (b < 255)
					{
						break;
					}
				}
			}
			else
			{
				/* The sizes after the first are signed differences, only skipped here. */
				size_t length;
				size_t j;

				if (pos >= head.len || head.p[pos] == 0)
				{
					return;
				}
				length = (size_t)mkv_clz8(head.p[pos]) + 1;
				if (head.len - pos < length)
				{
					return;
				}
				lace = head.p[pos] & (0xFFu >> length);
				for (j = 1; j < length; ++j)
				{
					lace = lace << 8 | head.p[pos + j];
				}
				pos += length;
			}

			if (i == 0)
			{
				first = lace;
			}
		}

		if (pos > size)
		{
			return;
		}
		if (lacing == 2)
		{
			frame_size = (size - pos) / laces;
		}
		else if (laces > 1)
		{
			frame_size = first;
		}
		else
		{
			frame_size = size - pos;
		}
	}

	if (pos > size || frame_size > size - pos)
	{
		return;
	}

	video = t->stream.kind == LF_MEDIA_STREAM_KIND_VIDEO;
	wanted = frame_size < (video ? LF_MKV_VIDEO_FRAME_HEAD : LF_MKV_AUDIO_FRAME_HEAD)
	             ? frame_size
	             : (video ? LF_MKV_VIDEO_FRAME_HEAD : LF_MKV_AUDIO_FRAME_HEAD);
	if (use == MKV_BLOCK_CHEAP && s->needed == 0 && offset + pos + wanted > LF_MKV_CHEAP_SPAN)
	{
		return;
	}

	for (;;)
	{
		const dd_view_u8 bytes = lf_file_copy(s->f, offset + pos, (size_t)wanted, s->arena);
		const dd_view_u8 frame = mkv_concat_bytes(s->arena, t->stripped, bytes);

		if (mkv_apply_frame(s, t, frame) || !video || wanted == frame_size || wanted >= LF_MKV_VIDEO_FRAME_MOST)
		{
			return;
		}
		if (s->failed)
		{
			return;
		}
		wanted = frame_size < LF_MKV_VIDEO_FRAME_MOST ? frame_size : LF_MKV_VIDEO_FRAME_MOST;
	}
}

static bool mkv_apply_frame(mkv_scan* s, mkv_track* t, dd_view_u8 frame)
{
	lf_media_stream_draft* st = &t->stream;
	const char* codec = mkv_c_string(s->arena, st->codec);

	if (st->kind == LF_MEDIA_STREAM_KIND_VIDEO)
	{
		lf_video_header h;
		bool parsed = false;

		lf_video_header_reset(&h);
		if (strcmp(codec, "h264") == 0 || strcmp(codec, "hevc") == 0)
		{
			parsed = mkv_find_parameter_set(s->arena, frame, strcmp(codec, "hevc") == 0, &h);
		}
		else if (strcmp(codec, "av1") == 0)
		{
			parsed = lf_parse_av1_sequence(frame, s->arena, &h);
		}
		else if (strcmp(codec, "vp9") == 0)
		{
			parsed = lf_parse_vp9_frame(frame, s->arena, &h);
		}
		else if (strcmp(codec, "vp8") == 0)
		{
			parsed = lf_parse_vp8_frame(frame, s->arena, &h);
		}
		else if (strcmp(codec, "mpeg4") == 0)
		{
			parsed = lf_parse_mpeg4_video(frame, s->arena, &h);
		}
		else if (strcmp(codec, "mpeg1") == 0 || strcmp(codec, "mpeg2") == 0)
		{
			parsed = lf_parse_mpeg12_video(frame, s->arena, &h);
		}
		else if (strcmp(codec, "mjpeg") == 0)
		{
			parsed = lf_parse_jpeg_frame(frame, s->arena, &h);
		}

		if (parsed)
		{
			lf_apply_video_header(&h, &st->video);
		}
		return parsed;
	}

	{
		lf_audio_header h;
		const char* name = "";
		bool parsed = false;

		memset(&h, 0, sizeof h);
		if (strcmp(codec, "ac3") == 0 || strcmp(codec, "eac3") == 0)
		{
			parsed = lf_parse_ac3_frame(frame, s->arena, &h, &name);
		}
		else if (strcmp(codec, "dts") == 0)
		{
			parsed = lf_parse_dts_frame(frame, s->arena, &h);
		}
		if (!parsed)
		{
			return false;
		}

		/* An A_AC3 track can hold E-AC-3, which only its frames tell. */
		if (name[0] != '\0')
		{
			st->codec = mkv_text(s->arena, name);
		}
		lf_apply_audio_header(&h, &st->audio);
		return true;
	}
}

/* A video track's last word: the container's crop applied to whatever size stands, and the chroma and depth that codecs
   like VP8 fix, where nothing has stated them. */
static void mkv_finish_video(mkv_scan* s, mkv_track* t)
{
	lf_video_draft* v = &t->stream.video;
	const mkv_pixel_crop* crop = &t->crop;

	if (v->width > crop->left + crop->right && v->height > crop->top + crop->bottom)
	{
		v->width -= (uint32_t)(crop->left + crop->right);
		v->height -= (uint32_t)(crop->top + crop->bottom);
	}

	if (v->chroma == LF_CHROMA_FORMAT_UNKNOWN && t->stream.codec.len != 0)
	{
		lf_video_header h;

		lf_video_header_reset(&h);
		if (lf_fixed_video_format(mkv_c_string(s->arena, t->stream.codec), &h))
		{
			lf_apply_video_header(&h, v);
		}
	}
}

/* A tag's value as a stream's, and for DURATION and BPS the figures it states. */
static bool mkv_parse_uint64(dd_string text, uint64_t* out)
{
	uint64_t v = 0;
	size_t i;

	if (text.len == 0)
	{
		return false;
	}
	for (i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];

		if (c < '0' || c > '9')
		{
			return false;
		}
		if (v > (UINT64_MAX - (uint64_t)(c - '0')) / 10)
		{
			return false;
		}
		v = v * 10 + (uint64_t)(c - '0');
	}

	*out = v;
	return true;
}

static void mkv_add_stream_tag(mkv_scan* s, lf_media_stream_draft* st, const mkv_simple_tag* tag)
{
	const dd_string value = lf_text_trim(tag->value);
	lf_media_tag_draft* slot;

	if (value.len == 0 || s->stream_tag_count >= LF_MKV_MAX_TAGS)
	{
		return;
	}

	++s->stream_tag_count;
	slot = (lf_media_tag_draft*)lf_draft_push(s->arena, (void**)&st->tags, &st->tag_count, &st->tag_cap, sizeof *slot,
	                                          _Alignof(lf_media_tag_draft));
	if (slot != NULL)
	{
		slot->key = dd_arena_string(s->arena, tag->key);
		slot->value = dd_arena_string(s->arena, value);
		slot->language = dd_arena_string(s->arena, tag->language);
	}

	if (tag->binary)
	{
		return;
	}

	/* mkvmerge's and FFmpeg's statistics tags state what the container has no element for. */
	if (dd_string_eq(tag->key, (dd_string)DD_STR("DURATION")))
	{
		double seconds;

		if (mkv_parse_duration_tag(value, &seconds))
		{
			st->duration = seconds;
		}
	}
	else if (dd_string_eq(tag->key, (dd_string)DD_STR("BPS")))
	{
		uint64_t bits;

		if (mkv_parse_uint64(value, &bits))
		{
			st->bit_rate = bits;
		}
	}
}

/* As FFmpeg routes a Tag: by its attachment or chapter, which the result does not describe; by its track, to that
   stream; else to the file, keyed under its TargetType when it names one. */
static void mkv_route(mkv_scan* s, const mkv_tag_group* group)
{
	size_t i;
	size_t k;

	if (group->other_target)
	{
		return;
	}

	if (group->track_uid_count != 0)
	{
		for (i = 0; i < s->track_count; ++i)
		{
			bool named = false;

			if (s->tracks[i].uid == 0)
			{
				continue;
			}
			for (k = 0; k < group->track_uid_count; ++k)
			{
				if (group->track_uids[k] == s->tracks[i].uid)
				{
					named = true;
				}
			}
			if (!named)
			{
				continue;
			}

			for (k = 0; k < group->tag_count; ++k)
			{
				mkv_add_stream_tag(s, &s->tracks[i].stream, &group->tags[k]);
			}
		}
		return;
	}

	for (k = 0; k < group->tag_count; ++k)
	{
		const mkv_simple_tag* tag = &group->tags[k];
		const dd_string key = group->target_type.len == 0
		                          ? tag->key
		                          : mkv_join(s->arena, mkv_join(s->arena, group->target_type, mkv_text(s->arena, "/")),
		                                     tag->key);

		if (key.len > LF_MKV_MAX_TAG_KEY)
		{
			continue;
		}

		if (!tag->binary)
		{
			lf_add_tag(s->out, s->arena, LF_TAG_FAMILY_MATROSKA, key, tag->value, tag->language);
		}
		else
		{
			const dd_string value = lf_text_trim(tag->value);

			/* A binary value is listed, described, but stands for no property. */
			if (value.len != 0)
			{
				lf_media_tag_draft* slot = (lf_media_tag_draft*)lf_draft_push(s->arena, (void**)&s->out->tags,
				                                                              &s->out->tag_count, &s->out->tag_cap,
				                                                              sizeof *slot,
				                                                              _Alignof(lf_media_tag_draft));
				if (slot != NULL)
				{
					slot->key = dd_arena_string(s->arena, key);
					slot->value = dd_arena_string(s->arena, value);
					slot->language = dd_arena_string(s->arena, tag->language);
				}
			}
		}
	}
}

/* The tag groups in file order: a stable insertion sort by offset, as the tags are few. */
static void mkv_sort_groups(mkv_scan* s)
{
	size_t i;

	for (i = 1; i < s->tag_group_count; ++i)
	{
		size_t j = i;

		while (j > 0 && s->tag_groups[j - 1].offset > s->tag_groups[j].offset)
		{
			const mkv_tag_group tmp = s->tag_groups[j - 1];

			s->tag_groups[j - 1] = s->tag_groups[j];
			s->tag_groups[j] = tmp;
			--j;
		}
	}
}

/* The elements seen, in offset order: a stable insertion sort, as there are few of them. */
static void mkv_sort_elements(mkv_scan* s)
{
	size_t i;

	for (i = 1; i < s->element_count; ++i)
	{
		size_t j = i;

		while (j > 0 && s->elements[j - 1].offset > s->elements[j].offset)
		{
			const mkv_located tmp = s->elements[j - 1];

			s->elements[j - 1] = s->elements[j];
			s->elements[j] = tmp;
			--j;
		}
	}
}

static void mkv_structure(mkv_scan* s)
{
	dd_arena* arena = s->arena;
	lf_rows_draft* rows = &s->out->structure;
	const dd_string none = dd_string_make(NULL, 0);
	size_t i;
	char text[1024];

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Summary"), (dd_string)DD_STR("mkv.summary"), true);
	(void)snprintf(text, sizeof text, "%" PRIu64 " bytes", (uint64_t)s->file_size);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("File size"), dd_arena_string(arena, dd_string_cstr(text)),
	                      none, none);
	(void)snprintf(text, sizeof text, ", version %" PRIu64 ", read version %" PRIu64, (uint64_t)s->doc_type_version,
	               (uint64_t)s->doc_type_read_version);
	{
		const dd_string parts[] = {lf_media_printed(s->doc_type), dd_string_cstr(text)};

		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("DocType"), lf_media_text_parts(arena, parts, 2), none,
		                      none);
	}
	if (s->segment.size == LF_MKV_UNKNOWN_SIZE)
	{
		(void)snprintf(text, sizeof text, "offset %" PRIu64 ", size unknown", (uint64_t)s->segment.offset);
	}
	else
	{
		(void)snprintf(text, sizeof text, "offset %" PRIu64 ", %" PRIu64 " bytes", (uint64_t)s->segment.offset,
		               (uint64_t)(s->segment.data - s->segment.offset + s->segment.size));
	}
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Segment"), dd_arena_string(arena, dd_string_cstr(text)), none,
	                      none);
	(void)snprintf(text, sizeof text, "%" PRIu64 " ns", (uint64_t)s->info.timestamp_scale);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Timestamp scale"),
	                      dd_arena_string(arena, dd_string_cstr(text)), none, none);
	if (s->info.duration > 0)
	{
		(void)snprintf(text, sizeof text, "%.3f s", s->info.duration);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Duration"), dd_arena_string(arena, dd_string_cstr(text)),
		                      none, none);
	}
	if (s->info.muxing_app.len != 0)
	{
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Muxing application"), s->info.muxing_app, none, none);
	}
	if (s->info.writing_app.len != 0)
	{
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Writing application"), s->info.writing_app, none, none);
	}

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Segment elements"), (dd_string)DD_STR("mkv.elements"), false);
	mkv_sort_elements(s);

	for (i = 0; i < s->element_count; ++i)
	{
		const mkv_located* e = &s->elements[i];
		const char* name;
		dd_string value;
		dd_string label;
		lf_row_draft* row;

		if (i > 0 && s->elements[i - 1].offset == e->offset)
		{
			continue;
		}

		if (e->size == LF_MKV_UNKNOWN_SIZE)
		{
			(void)snprintf(text, sizeof text, "offset %" PRIu64 ", size unknown", (uint64_t)e->offset);
		}
		else
		{
			(void)snprintf(text, sizeof text, "offset %" PRIu64 ", %" PRIu64 " bytes", (uint64_t)e->offset,
			               (uint64_t)(e->data - e->offset + e->size));
		}
		value = dd_arena_string(arena, dd_string_cstr(text));
		if (s->has_first_cluster && e->offset == s->first_cluster.offset)
		{
			value = mkv_join(arena, value, mkv_text(arena, ", the first cluster"));
		}

		name = mkv_element_name(e->id);
		if (name != NULL)
		{
			label = mkv_text(arena, name);
		}
		else
		{
			(void)snprintf(text, sizeof text, "0x%" PRIX32, (uint32_t)e->id);
			label = dd_arena_string(arena, dd_string_cstr(text));
		}
		row = lf_rows_add(arena, rows, label, value);
		if (row == NULL)
		{
			break;
		}
		row->depth = 1;
		(void)snprintf(text, sizeof text, "mkv.element.%" PRIu64, (uint64_t)e->offset);
		row->id = dd_arena_string(arena, dd_string_cstr(text));
	}

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Tracks"), (dd_string)DD_STR("mkv.tracks"), false);

	for (i = 0; i < s->track_count; ++i)
	{
		const lf_media_stream_draft* st = &s->tracks[i].stream;
		const dd_string kind = dd_string_cstr(mkv_kind_name(st->kind));
		const dd_string codec_text = lf_media_printed(s->tracks[i].codec_id);
		dd_string value = lf_media_text_parts(arena, (dd_string[]){kind, (dd_string)DD_STR(", "), codec_text}, 3);
		lf_row_draft* row;

		if (s->tracks[i].codec_id.len == 0)
		{
			(void)snprintf(text, sizeof text, "%s, no codec", mkv_kind_name(st->kind));
			value = dd_arena_string(arena, dd_string_cstr(text));
		}
		if (st->kind == LF_MEDIA_STREAM_KIND_VIDEO && st->video.width != 0)
		{
			(void)snprintf(text, sizeof text, ", %" PRIu32 " x %" PRIu32, (uint32_t)st->video.width,
			               (uint32_t)st->video.height);
			value = mkv_join(arena, value, dd_arena_string(arena, dd_string_cstr(text)));
		}
		if (st->kind == LF_MEDIA_STREAM_KIND_AUDIO)
		{
			(void)snprintf(text, sizeof text, ", %" PRIu32 " Hz, %" PRIu32 " channels", (uint32_t)st->audio.sample_rate,
			               (uint32_t)st->audio.channels);
			value = mkv_join(arena, value, dd_arena_string(arena, dd_string_cstr(text)));
		}
		if (st->language.len != 0)
		{
			value = mkv_join(arena, value, mkv_join(arena, mkv_text(arena, ", "), st->language));
		}

		(void)snprintf(text, sizeof text, "Track %" PRIu64, (uint64_t)st->id);
		row = lf_rows_add(arena, rows, dd_arena_string(arena, dd_string_cstr(text)), value);
		if (row == NULL)
		{
			break;
		}
		row->depth = 1;
		(void)snprintf(text, sizeof text, "mkv.track.%" PRIu64, (uint64_t)st->id);
		row->id = dd_arena_string(arena, dd_string_cstr(text));
	}

	lf_rows_finish_sections(arena, rows);
}

static void mkv_fill_result(mkv_scan* s)
{
	const mkv_info* info = &s->info;
	size_t i;

	s->out->brand = s->doc_type;
	s->out->duration = info->duration;

	/* FFmpeg reports MuxingApp as the encoder and ignores WritingApp. apply_tag lets a later tag replace an earlier
	   one, as FFmpeg's dictionary does, so MuxingApp comes after WritingApp - and a global ENCODER SimpleTag, which
	   FFmpeg's muxer writes, after both, as in FFmpeg. */
	lf_add_tag(s->out, s->arena, LF_TAG_FAMILY_MATROSKA, (dd_string)DD_STR("TITLE"), info->title,
	           dd_string_make(NULL, 0));
	if (!dd_string_eq(info->writing_app, info->muxing_app))
	{
		lf_add_tag(s->out, s->arena, LF_TAG_FAMILY_MATROSKA, (dd_string)DD_STR("ENCODER"), info->writing_app,
		           dd_string_make(NULL, 0));
	}
	lf_add_tag(s->out, s->arena, LF_TAG_FAMILY_MATROSKA, (dd_string)DD_STR("ENCODER"), info->muxing_app,
	           dd_string_make(NULL, 0));
	if (info->has_date_utc)
	{
		s->out->properties.created = mkv_date_from_nanoseconds(info->date_utc);
	}

	mkv_sort_groups(s);
	for (i = 0; i < s->tag_group_count; ++i)
	{
		mkv_route(s, &s->tag_groups[i]);
	}

	for (i = 0; i < s->track_count; ++i)
	{
		if (s->tracks[i].stream.kind == LF_MEDIA_STREAM_KIND_VIDEO)
		{
			mkv_finish_video(s, &s->tracks[i]);
		}
	}

	if (s->intent == LF_SCAN_INTENT_INSPECT)
	{
		mkv_structure(s);
	}

	for (i = 0; i < s->track_count; ++i)
	{
		lf_media_stream_draft* slot = lf_media_stream_push(s->arena, s->out);
		if (slot != NULL)
		{
			*slot = s->tracks[i].stream;
		}
	}

	s->out->pictures = s->pictures;
	s->out->picture_count = s->picture_count;
	s->out->picture_cap = s->picture_cap;
}

static dd_status mkv_scan_failed(lf_media_context* context, dd_status status)
{
	const char* text = "the scan ran out of memory";

	if (!lf_file_ok(context->file))
	{
		status = context->file->failed;
	}
	if (status == DD_OK || status == DD_MALFORMED)
	{
		return status;
	}
	if (status == DD_TRUNCATED)
	{
		text = "read past the end of the file";
	}
	else if (status == DD_IO)
	{
		text = "the file could not be read";
	}
	else if (status == DD_TOO_LARGE)
	{
		text = "read too large to hold";
	}
	context->out->error_status = status;
	context->out->error_text = dd_string_cstr(text);
	return status;
}

static dd_status mkv_run(mkv_scan* s)
{
	mkv_read_ebml_header(s);
	mkv_find_segment(s);
	mkv_walk_segment(s);

	/* What lies before the first Cluster is read while the file's start is at hand, then its first blocks, and only
	   then what the SeekHeads place at the end. */
	mkv_follow_seeks(s, true);
	mkv_read_first_blocks(s);
	mkv_follow_seeks(s, false);
	mkv_read_first_blocks(s);

	if (!s->failed && !s->has_info)
	{
		mkv_fail(s, (dd_string)DD_STR("the Matroska segment has no readable Info"));
	}
	if (!s->failed && !s->have_tracks)
	{
		mkv_fail(s, (dd_string)DD_STR("the Matroska segment has no readable Tracks"));
	}

	if (s->failed)
	{
		if (!lf_file_ok(s->f))
		{
			return s->f->failed;
		}
		s->out->error_status = DD_MALFORMED;
		s->out->error_text = s->error_text;
		return DD_MALFORMED;
	}

	mkv_fill_result(s);
	return lf_file_ok(s->f) ? DD_OK : s->f->failed;
}

dd_status lf_scan_matroska_media(lf_media_context* context)
{
	mkv_scan s;
	dd_status status;

	memset(&s, 0, sizeof s);
	s.f = context->file;
	s.arena = context->arena;
	s.out = context->out;
	s.budget = context->budget;
	s.intent = context->intent;
	s.file_size = context->file->size;
	s.doc_type = dd_string_make(NULL, 0);
	s.doc_type_version = 1;
	s.doc_type_read_version = 1;
	s.info.timestamp_scale = 1000000;

	status = mkv_run(&s);
	if (status != DD_OK)
	{
		return mkv_scan_failed(context, status);
	}
	if (context->arena->failed)
	{
		return mkv_scan_failed(context, DD_LIMIT);
	}
	return DD_OK;
}
