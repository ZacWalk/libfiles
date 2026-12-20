// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Tests of the Matroska and WebM media scan. Files are built element by element - tracks of every kind, colour
// and display, tags at every level, attachments, SeekHeads that point past the clusters - and read whole, cut short and
// corrupted, with what their reads cost. The codec headers are ones FFmpeg wrote.

#include "lf_test_support.h"

#include "media_internal.h"

#include "libfiles/media.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Element IDs as RFC 8794 and RFC 9559 give them. */
enum
{
	MKV_EBML = 0x1A45DFA3,
	MKV_EBML_VERSION = 0x4286,
	MKV_EBML_READ_VERSION = 0x42F7,
	MKV_EBML_MAX_ID_LENGTH = 0x42F2,
	MKV_EBML_MAX_SIZE_LENGTH = 0x42F3,
	MKV_DOC_TYPE = 0x4282,
	MKV_DOC_TYPE_VERSION = 0x4287,
	MKV_DOC_TYPE_READ_VERSION = 0x4285,
	MKV_VOID = 0xEC,
	MKV_CRC32 = 0xBF,

	MKV_SEGMENT = 0x18538067,
	MKV_SEEK_HEAD = 0x114D9B74,
	MKV_SEEK = 0x4DBB,
	MKV_SEEK_ID = 0x53AB,
	MKV_SEEK_POSITION = 0x53AC,
	MKV_INFO = 0x1549A966,
	MKV_TIMESTAMP_SCALE = 0x2AD7B1,
	MKV_DURATION = 0x4489,
	MKV_DATE_UTC = 0x4461,
	MKV_TITLE = 0x7BA9,
	MKV_MUXING_APP = 0x4D80,
	MKV_WRITING_APP = 0x5741,
	MKV_TRACKS = 0x1654AE6B,
	MKV_CLUSTER = 0x1F43B675,
	MKV_CUES = 0x1C53BB6B,
	MKV_TAGS = 0x1254C367,
	MKV_ATTACHMENTS = 0x1941A469,

	MKV_TRACK_ENTRY = 0xAE,
	MKV_TRACK_NUMBER = 0xD7,
	MKV_TRACK_UID = 0x73C5,
	MKV_TRACK_TYPE = 0x83,
	MKV_FLAG_DEFAULT = 0x88,
	MKV_FLAG_VISUAL_IMPAIRED = 0x55AC,
	MKV_FLAG_COMMENTARY = 0x55AF,
	MKV_DEFAULT_DURATION = 0x23E383,
	MKV_NAME = 0x536E,
	MKV_LANGUAGE = 0x22B59C,
	MKV_LANGUAGE_BCP47 = 0x22B59D,
	MKV_CODEC_ID = 0x86,
	MKV_CODEC_PRIVATE = 0x63A2,
	MKV_VIDEO = 0xE0,
	MKV_AUDIO = 0xE1,
	MKV_CONTENT_ENCODINGS = 0x6D80,
	MKV_CONTENT_ENCODING = 0x6240,
	MKV_CONTENT_ENCODING_SCOPE = 0x5032,
	MKV_CONTENT_ENCODING_TYPE = 0x5033,
	MKV_CONTENT_COMPRESSION = 0x5034,
	MKV_CONTENT_COMP_ALGO = 0x4254,
	MKV_CONTENT_COMP_SETTINGS = 0x4255,

	MKV_FLAG_INTERLACED = 0x9A,
	MKV_STEREO_MODE = 0x53B8,
	MKV_ALPHA_MODE = 0x53C0,
	MKV_PIXEL_WIDTH = 0xB0,
	MKV_PIXEL_HEIGHT = 0xBA,
	MKV_PIXEL_CROP_BOTTOM = 0x54AA,
	MKV_PIXEL_CROP_TOP = 0x54BB,
	MKV_PIXEL_CROP_LEFT = 0x54CC,
	MKV_PIXEL_CROP_RIGHT = 0x54DD,
	MKV_DISPLAY_WIDTH = 0x54B0,
	MKV_DISPLAY_HEIGHT = 0x54BA,
	MKV_DISPLAY_UNIT = 0x54B2,
	MKV_UNCOMPRESSED_FOURCC = 0x2EB524,
	MKV_FRAME_RATE = 0x2383E3,
	MKV_COLOUR = 0x55B0,
	MKV_MATRIX_COEFFICIENTS = 0x55B1,
	MKV_BITS_PER_CHANNEL = 0x55B2,
	MKV_CHROMA_SUBSAMPLING_HORZ = 0x55B3,
	MKV_CHROMA_SUBSAMPLING_VERT = 0x55B4,
	MKV_RANGE = 0x55B9,
	MKV_TRANSFER_CHARACTERISTICS = 0x55BA,
	MKV_PRIMARIES = 0x55BB,
	MKV_PROJECTION = 0x7670,
	MKV_PROJECTION_TYPE = 0x7671,
	MKV_PROJECTION_POSE_YAW = 0x7673,
	MKV_PROJECTION_POSE_PITCH = 0x7674,
	MKV_PROJECTION_POSE_ROLL = 0x7675,

	MKV_SAMPLING_FREQUENCY = 0xB5,
	MKV_OUTPUT_SAMPLING_FREQUENCY = 0x78B5,
	MKV_CHANNELS = 0x9F,
	MKV_BIT_DEPTH = 0x6264,

	MKV_CLUSTER_TIMESTAMP = 0xE7,
	MKV_SIMPLE_BLOCK = 0xA3,
	MKV_BLOCK_GROUP = 0xA0,
	MKV_BLOCK = 0xA1,
	MKV_BLOCK_DURATION = 0x9B,

	MKV_TAG = 0x7373,
	MKV_TARGETS = 0x63C0,
	MKV_TARGET_TYPE_VALUE = 0x68CA,
	MKV_TARGET_TYPE = 0x63CA,
	MKV_TAG_TRACK_UID = 0x63C5,
	MKV_TAG_CHAPTER_UID = 0x63C4,
	MKV_TAG_ATTACHMENT_UID = 0x63C6,
	MKV_SIMPLE_TAG = 0x67C8,
	MKV_TAG_NAME = 0x45A3,
	MKV_TAG_LANGUAGE = 0x447A,
	MKV_TAG_LANGUAGE_BCP47 = 0x447B,
	MKV_TAG_STRING = 0x4487,
	MKV_TAG_BINARY = 0x4485,

	MKV_ATTACHED_FILE = 0x61A7,
	MKV_FILE_DESCRIPTION = 0x467E,
	MKV_FILE_NAME = 0x466E,
	MKV_FILE_MIME_TYPE = 0x4660,
	MKV_FILE_DATA = 0x465C,
	MKV_FILE_UID = 0x46AE
};

/* Codec headers and frame starts FFmpeg wrote, for a 320 x 240 picture and 48 kHz stereo sound but where noted. */
static const char avc_config[] =
	"0164000dffe100186764000dacd94141fa1000000300100000030320f142996001000668ebe3cb22c0fdf8f800";
static const char hevc_config[] =
	"0102200000009000000000003cf000fcfdfafa00000f03200001001840010c01ffff02200000030090000003000003003c959809210001"
	"002942010102200000030090000003000003003ca00a080f1365959a4932b9a020000003002000000303212200010007"
	"4401c172b46240";
static const char av1_config[] = "81000c000a0b0200000561e7fde017c002";
static const char mpeg4_config[] =
	"000001b001000001b58913000001000000012000c48d8800cd0a041e1443000001b24c61766336332e312e313032";
static const char aac_config[] = "119056e500";
static const char opus_head[] = "4f707573486561640102380180bb0000000000";
/* 44.1 kHz. */
static const char flac_private[] =
	"664c614380000022120012000003320005490ac442f00000ac44329626d06ec29f977ca65d95690a7626";
static const char alac_config[] = "000010000010280a0e02000000004004001588800000ac44";
static const char vorbis_identification[] = "01766f72626973000000000244ac0000000000000000000000000000bb01";
static const char vp9_frame[] = "824983420013f00ef60038241c184a000340620c43f62fa3f63c53eb3a8fa8fa35f57ee8eaff9a5a28";
static const char vp8_key_frame[] =
	"d028009d012a4001f00000470885858885848802021be7bb9f01fc07e80798affef407f407f80fc7f8";
static const char mpeg2_frame[] =
	"000001b31400f023ffffe000000001b5148a00010000000001b80008004000000100000ffff8000001b5";
/* 5.1 channels. */
static const char ac3_frame[] =
	"0b7761191e40ebf8403eff99c598b31662cc59fffb577cf9477b870df577d0df3e7d0df3e7c28ef70e1beaefa1be7cfa";
/* A JPEG's start of image and 4:2:2 frame header. */
static const char jpeg_frame[] = "ffd8ffc000110800f0014003012100021101031101";

static dd_string str(const char* s)
{
	return dd_string_cstr(s);
}

static uint32_t nibble(char c)
{
	return (uint32_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
}

static dd_view_u8 hex(const char* text)
{
	const size_t n = strlen(text) / 2;
	lft_buf out = lft_builder();
	size_t i;
	for (i = 0; i < n; ++i)
	{
		lft_put_u8(&out, nibble(text[2 * i]) << 4 | nibble(text[2 * i + 1]));
	}
	return lft_buf_view(&out);
}

static dd_view_u8 nothing(void)
{
	return lft_zeros(0);
}

/* ---- An EBML writer ---------------------------------------------------------------------------------------------- */

static dd_view_u8 id_bytes(uint32_t element)
{
	const int length = element > 0xFFFFFF ? 4 : element > 0xFFFF ? 3 : element > 0xFF ? 2 : 1;
	lft_buf out = lft_builder();
	int i;
	for (i = length - 1; i >= 0; --i)
	{
		lft_put_u8(&out, element >> (8 * i) & 0xFF);
	}
	return lft_buf_view(&out);
}

/* A size in length bytes, or in the fewest that hold it when length is 0. */
static dd_view_u8 size_bytes(uint64_t size, int length)
{
	uint64_t marked;
	lft_buf out = lft_builder();
	int i;

	if (length == 0)
	{
		length = 1;
		while (length < 8 && size >= (UINT64_C(1) << (7 * length)) - 1)
		{
			++length;
		}
	}
	marked = size | UINT64_C(1) << (7 * length);
	for (i = length - 1; i >= 0; --i)
	{
		lft_put_u8(&out, (uint32_t)(marked >> (8 * i) & 0xFF));
	}
	return lft_buf_view(&out);
}

static dd_view_u8 el_sized(uint32_t element, dd_view_u8 payload, int size_length)
{
	return lft_cat(3, id_bytes(element), size_bytes(payload.len, size_length), payload);
}

static dd_view_u8 el(uint32_t element, dd_view_u8 payload)
{
	return el_sized(element, payload, 0);
}

/* An element whose size is unknown: all ones. */
static dd_view_u8 el_unknown(uint32_t element, dd_view_u8 payload)
{
	return lft_cat(3, id_bytes(element), lft_u8s(8, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF), payload);
}

static dd_view_u8 el_uint_of(uint32_t element, uint64_t value, int length)
{
	lft_buf payload = lft_builder();
	int i;

	if (length == 0)
	{
		length = 1;
		while (length < 8 && value >> (8 * length) != 0)
		{
			++length;
		}
	}
	for (i = length - 1; i >= 0; --i)
	{
		lft_put_u8(&payload, (uint32_t)(value >> (8 * i) & 0xFF));
	}
	return el(element, lft_buf_view(&payload));
}

static dd_view_u8 el_uint(uint32_t element, uint64_t value)
{
	return el_uint_of(element, value, 0);
}

static dd_view_u8 el_float(uint32_t element, double value)
{
	uint64_t bits;
	memcpy(&bits, &value, sizeof bits);
	return el(element, lft_be64(bits));
}

static dd_view_u8 el_float32(uint32_t element, float value)
{
	uint32_t bits;
	memcpy(&bits, &value, sizeof bits);
	return el(element, lft_be32(bits));
}

static dd_view_u8 el_str(uint32_t element, const char* text)
{
	return el(element, lft_str(text));
}

/* A master element: its children, already laid end to end. */
static dd_view_u8 master(uint32_t element, dd_view_u8 children)
{
	return el(element, children);
}

static dd_view_u8 ebml_header_of(const char* doc_type, uint64_t doc_read_version, uint64_t ebml_read_version)
{
	return master(MKV_EBML, lft_cat(7, el_uint(MKV_EBML_VERSION, 1), el_uint(MKV_EBML_READ_VERSION, ebml_read_version),
	                                el_uint(MKV_EBML_MAX_ID_LENGTH, 4), el_uint(MKV_EBML_MAX_SIZE_LENGTH, 8),
	                                el_str(MKV_DOC_TYPE, doc_type), el_uint(MKV_DOC_TYPE_VERSION, 4),
	                                el_uint(MKV_DOC_TYPE_READ_VERSION, doc_read_version)));
}

static dd_view_u8 ebml_header(void)
{
	return ebml_header_of("matroska", 2, 1);
}

static dd_view_u8 segment(dd_view_u8 children)
{
	return el_sized(MKV_SEGMENT, children, 8);
}

static dd_view_u8 info(dd_view_u8 more)
{
	return master(MKV_INFO, lft_cat(2, el_uint(MKV_TIMESTAMP_SCALE, 1000000), more));
}

/* Info with a duration in milliseconds. */
static dd_view_u8 info_lasting(double milliseconds)
{
	return info(el_float(MKV_DURATION, milliseconds));
}

static dd_view_u8 track(uint64_t number, uint64_t type, const char* codec, dd_view_u8 more)
{
	return master(MKV_TRACK_ENTRY, lft_cat(5, el_uint(MKV_TRACK_NUMBER, number), el_uint(MKV_TRACK_UID, number + 10),
	                                       el_uint(MKV_TRACK_TYPE, type), el_str(MKV_CODEC_ID, codec), more));
}

static dd_view_u8 picture_size(uint64_t width, uint64_t height, dd_view_u8 more)
{
	return master(MKV_VIDEO, lft_cat(3, el_uint(MKV_PIXEL_WIDTH, width), el_uint(MKV_PIXEL_HEIGHT, height), more));
}

static dd_view_u8 sound(double rate, uint64_t channels, dd_view_u8 more)
{
	return master(MKV_AUDIO, lft_cat(3, el_float(MKV_SAMPLING_FREQUENCY, rate), el_uint(MKV_CHANNELS, channels), more));
}

static dd_view_u8 simple_block_of(uint32_t track_number, dd_view_u8 frame, uint32_t flags)
{
	return el(MKV_SIMPLE_BLOCK, lft_cat(2, lft_u8s(4, (int)(0x80 | track_number), 0, 0, (int)flags), frame));
}

static dd_view_u8 simple_block(uint32_t track_number, dd_view_u8 frame)
{
	return simple_block_of(track_number, frame, 0x80);
}

static dd_view_u8 cluster(dd_view_u8 blocks)
{
	return master(MKV_CLUSTER, lft_cat(2, el_uint(MKV_CLUSTER_TIMESTAMP, 0), blocks));
}

static dd_view_u8 simple_tag_with(const char* name, const char* value, dd_view_u8 more)
{
	return master(MKV_SIMPLE_TAG, lft_cat(3, el_str(MKV_TAG_NAME, name), el_str(MKV_TAG_STRING, value), more));
}

static dd_view_u8 simple_tag(const char* name, const char* value)
{
	return simple_tag_with(name, value, nothing());
}

static dd_view_u8 tag(dd_view_u8 targets, dd_view_u8 simple_tags)
{
	return master(MKV_TAG, lft_cat(2, master(MKV_TARGETS, targets), simple_tags));
}

static dd_view_u8 attached_file_with(const char* file_name, const char* mime, dd_view_u8 data, const char* description)
{
	return master(MKV_ATTACHED_FILE,
	              lft_cat(5, description[0] == 0 ? nothing() : el_str(MKV_FILE_DESCRIPTION, description),
	                      el_str(MKV_FILE_NAME, file_name), el_str(MKV_FILE_MIME_TYPE, mime), el(MKV_FILE_DATA, data),
	                      el_uint(MKV_FILE_UID, data.len)));
}

static dd_view_u8 attached_file(const char* file_name, const char* mime, dd_view_u8 data)
{
	return attached_file_with(file_name, mime, data, "");
}

/* ContentEncodings of one encoding: zlib over the CodecPrivate, as a muxer may compress it. */
static dd_view_u8 zlib_private(void)
{
	return master(MKV_CONTENT_ENCODINGS,
	              master(MKV_CONTENT_ENCODING,
	                     lft_cat(3, el_uint(MKV_CONTENT_ENCODING_SCOPE, 2), el_uint(MKV_CONTENT_ENCODING_TYPE, 0),
	                             master(MKV_CONTENT_COMPRESSION, el_uint(MKV_CONTENT_COMP_ALGO, 0)))));
}

/* ContentEncodings of one encoding: header stripping, settings the bytes taken from what the scope names - 1 the
   frames, 2 the CodecPrivate - or from the frames when scope is 0, which states none. */
static dd_view_u8 stripped(uint32_t scope, dd_view_u8 settings)
{
	return master(MKV_CONTENT_ENCODINGS,
	              master(MKV_CONTENT_ENCODING,
	                     lft_cat(2, scope != 0 ? el_uint(MKV_CONTENT_ENCODING_SCOPE, scope) : nothing(),
	                             master(MKV_CONTENT_COMPRESSION, lft_cat(2, el_uint(MKV_CONTENT_COMP_ALGO, 3),
	                                                                     el(MKV_CONTENT_COMP_SETTINGS, settings))))));
}

/* A Seek entry: the element it names, the child of the Segment it points at, and what is added to that child's position
   to point it where it should not. */
typedef struct seek_to
{
	uint32_t element;
	size_t child;
	int64_t adjust;
} seek_to;

static seek_to seek_of(uint32_t element, size_t child)
{
	seek_to s;
	s.element = element;
	s.child = child;
	s.adjust = 0;
	return s;
}

enum
{
	SEGMENT_CHILDREN = 16,
	SEEK_ENTRIES = 8
};

/* A Segment's children, among them SeekHeads that point at others by index, before or after them. A SeekHead's
   positions are written in eight bytes, so its size does not depend on them. */
typedef struct segment_builder
{
	dd_view_u8 children[SEGMENT_CHILDREN];
	bool heads[SEGMENT_CHILDREN];
	seek_to entries[SEGMENT_CHILDREN][SEEK_ENTRIES];
	size_t entry_count[SEGMENT_CHILDREN];
	uint64_t positions[SEGMENT_CHILDREN];
	size_t count;
	uint64_t data;
} segment_builder;

static void segment_init(segment_builder* s)
{
	memset(s, 0, sizeof *s);
}

static size_t segment_add(segment_builder* s, dd_view_u8 child)
{
	const size_t index = s->count < SEGMENT_CHILDREN ? s->count++ : SEGMENT_CHILDREN - 1;
	s->children[index] = child;
	return index;
}

static size_t segment_add_seek_head(segment_builder* s)
{
	const size_t index = segment_add(s, nothing());
	s->heads[index] = true;
	return index;
}

static void segment_point(segment_builder* s, size_t head, const seek_to* entries, size_t count)
{
	size_t i;
	s->entry_count[head] = count < SEEK_ENTRIES ? count : SEEK_ENTRIES;
	for (i = 0; i < s->entry_count[head]; ++i)
	{
		s->entries[head][i] = entries[i];
	}
}

static dd_view_u8 seek_head(const seek_to* entries, size_t count, const uint64_t* positions)
{
	lft_buf payload = lft_builder();
	size_t i;
	for (i = 0; i < count; ++i)
	{
		const uint64_t position = (uint64_t)((int64_t)positions[entries[i].child] + entries[i].adjust);
		lft_put(&payload, master(MKV_SEEK, lft_cat(2, el(MKV_SEEK_ID, id_bytes(entries[i].element)),
		                                           el_uint_of(MKV_SEEK_POSITION, position, 8))));
	}
	return el(MKV_SEEK_HEAD, lft_buf_view(&payload));
}

static dd_view_u8 segment_build(segment_builder* s, dd_view_u8 header, bool unknown_size)
{
	static const uint64_t zeros[SEGMENT_CHILDREN] = {0};
	uint64_t at = 0;
	size_t i;

	for (i = 0; i < s->count; ++i)
	{
		if (s->heads[i])
		{
			s->children[i] = seek_head(s->entries[i], s->entry_count[i], zeros);
		}
	}
	for (i = 0; i < s->count; ++i)
	{
		s->positions[i] = at;
		at += s->children[i].len;
	}
	for (i = 0; i < s->count; ++i)
	{
		if (s->heads[i])
		{
			s->children[i] = seek_head(s->entries[i], s->entry_count[i], s->positions);
		}
	}
	s->data = header.len + 12;
	{
		const dd_view_u8 body = lft_join(s->children, s->count);
		return lft_cat(2, header, unknown_size ? el_unknown(MKV_SEGMENT, body) : el_sized(MKV_SEGMENT, body, 8));
	}
}

/* Where a child begins in the file, and where it ends. */
static uint64_t segment_offset(const segment_builder* s, size_t child)
{
	return s->data + s->positions[child];
}

static uint64_t segment_end(const segment_builder* s, size_t child)
{
	return segment_offset(s, child) + s->children[child].len;
}

/* ---- Reading ----------------------------------------------------------------------------------------------------- */

static const lf_media_scan_result no_result = {0};

static const lf_media_scan_result* scan_source(dd_test* t, const dd_file_reader* source, lf_scan_intent intent,
                                               lf_scan_limits limits)
{
	lf_scan_options options = lft_options(intent);
	dd_pack pack = lft_pack();
	const lf_media_scan_result* out = NULL;

	options.limits = limits;
	return DD_EXPECT_OK(t, lf_scan_media(source, &options, lft_scratch(), &pack, &out, NULL)) && out != NULL
	           ? out
	           : &no_result;
}

static const lf_media_scan_result* scan(dd_test* t, dd_view_u8 file)
{
	return lft_media(t, file, LF_SCAN_INTENT_INDEX);
}

static dd_string text(const lf_media_scan_result* r, dd_ref ref)
{
	return lft_media_text(r, ref);
}

static lf_media_stream_list streams_of(const lf_media_scan_result* r)
{
	return lf_media_scan_streams(r);
}

static lf_media_tag_list tags_of(const lf_media_scan_result* r)
{
	return lf_media_scan_tags(r);
}

static lf_embedded_image_list pictures_of(const lf_media_scan_result* r)
{
	return lf_media_scan_pictures(r);
}

static lf_structure_row_list structure_of(const lf_media_scan_result* r)
{
	return lf_media_scan_structure(r);
}

/* A scan through a reader that counts what it reads. */
typedef struct counted
{
	const lf_media_scan_result* result;
	uint64_t reads;
	uint64_t bytes_read;
} counted;

static counted scan_counted(dd_test* t, dd_view_u8 file)
{
	lft_counting_file source;
	counted c;

	lft_counting_file_init(&source, file);
	c.result = scan_source(t, &source.reader, LF_SCAN_INTENT_INDEX, lf_scan_limits_default());
	c.reads = source.reads;
	c.bytes_read = source.returned;
	return c;
}

static bool near(double a, double b)
{
	return lft_near(a, b);
}

static bool same_tag_in(const lf_media_scan_result* r, const lf_media_tag* t, const char* key, const char* value,
                        const char* language)
{
	return dd_string_eq(text(r, t->key), str(key)) && dd_string_eq(text(r, t->value), str(value)) &&
	       dd_string_eq(text(r, t->language), str(language));
}

static bool same_tag(const lf_media_scan_result* r, const lf_media_tag* t, const char* key, const char* value)
{
	return same_tag_in(r, t, key, value, "");
}

/* Where bytes first appear in a file; the file's length when they do not. */
static uint64_t find(dd_view_u8 file, dd_view_u8 what)
{
	size_t i;
	for (i = 0; what.len != 0 && i + what.len <= file.len; ++i)
	{
		if (memcmp(file.p + i, what.p, what.len) == 0)
		{
			return i;
		}
	}
	return file.len;
}

/* The file the cut and corruption tests start from. A SeekHead points at Info and Tracks before the Cluster, at
   Attachments and a second SeekHead after it, and into a Void where nothing begins; the second points at Cues and at
   Tags. */
typedef struct sample
{
	dd_view_u8 file;
	/* A file cut before Tracks ends cannot be read. */
	uint64_t tracks_end;
	lf_byte_range cover;
} sample;

static sample sample_file(void)
{
	segment_builder s;
	size_t head;
	size_t void_index;
	size_t info_index;
	size_t tracks_index;
	size_t cues;
	size_t end_tags;
	size_t attachments;
	size_t end_head;
	seek_to first[5];
	seek_to second[2];
	sample out;

	segment_init(&s);
	head = segment_add_seek_head(&s);
	void_index = segment_add(&s, el(MKV_VOID, lft_zeros(8)));
	info_index = segment_add(&s, info(lft_cat(5, el_float(MKV_DURATION, 2000.0), el_str(MKV_TITLE, "Sample"),
	                                          el_str(MKV_MUXING_APP, "libfiles mux"),
	                                          el_str(MKV_WRITING_APP, "libfiles writer"),
	                                          el_uint_of(MKV_DATE_UTC, UINT64_C(321722029000000000), 8))));
	tracks_index = segment_add(
		&s, master(MKV_TRACKS,
	               lft_cat(3,
	                       track(1, 1, "V_MPEG4/ISO/AVC",
	                             lft_cat(5, el(MKV_CODEC_PRIVATE, hex(avc_config)),
	                                     el_uint(MKV_DEFAULT_DURATION, 40000000), el_str(MKV_LANGUAGE, "ger"),
	                                     el_str(MKV_NAME, "Main"), picture_size(320, 240, nothing()))),
	                       track(2, 2, "A_AAC",
	                             lft_cat(3, el(MKV_CODEC_PRIVATE, hex(aac_config)), el_uint(MKV_FLAG_DEFAULT, 0),
	                                     sound(48000, 2, nothing()))),
	                       track(3, 0x11, "S_TEXT/UTF8",
	                             lft_cat(2, el_str(MKV_LANGUAGE, "fre"), el_str(MKV_LANGUAGE_BCP47, "fr-CA"))))));
	(void)segment_add(&s, master(MKV_TAGS, lft_cat(2, tag(nothing(), simple_tag("GENRE", "Test")),
	                                               tag(el_uint(MKV_TAG_TRACK_UID, 11),
	                                                   lft_cat(3, simple_tag("DURATION", "00:00:01.960000000"),
	                                                           simple_tag("BPS", "123456"),
	                                                           simple_tag("TITLE", "Track title"))))));
	(void)segment_add(&s, cluster(lft_cat(2, simple_block(1, lft_fill(8, 0x11)), simple_block(2, lft_fill(4, 0x22)))));
	cues = segment_add(&s, el(MKV_CUES, lft_fill(4, 0x33)));
	end_tags = segment_add(
		&s,
		master(MKV_TAGS,
	           lft_cat(6,
	                   tag(el_uint(MKV_TARGET_TYPE_VALUE, 50),
	                       lft_cat(6, simple_tag_with("ARTIST", "Artist Name", simple_tag("SORT_WITH", "Name, Artist")),
	                               simple_tag_with("COMMENT", "Kommentar", el_str(MKV_TAG_LANGUAGE, "ger")),
	                               simple_tag_with("TITLE", "Colour",
	                                               lft_cat(2, el_str(MKV_TAG_LANGUAGE, "und"),
	                                                       el_str(MKV_TAG_LANGUAGE_BCP47, "en-GB"))),
	                               master(MKV_SIMPLE_TAG, lft_cat(2, el_str(MKV_TAG_NAME, "COVER"),
	                                                              el(MKV_TAG_BINARY, lft_fill(10, 7)))),
	                               master(MKV_SIMPLE_TAG, el_str(MKV_TAG_STRING, "no name")), simple_tag("EMPTY", ""))),
	                   tag(lft_cat(2, el_uint(MKV_TARGET_TYPE_VALUE, 50), el_str(MKV_TARGET_TYPE, "ALBUM")),
	                       simple_tag("TITLE", "An Album")),
	                   tag(el_uint(MKV_TAG_CHAPTER_UID, 5), simple_tag("TITLE", "Chapter")),
	                   tag(el_uint(MKV_TAG_ATTACHMENT_UID, 7), simple_tag("TITLE", "Attachment")),
	                   tag(el_uint(MKV_TAG_TRACK_UID, 999), simple_tag("TITLE", "Nobody")),
	                   tag(lft_cat(2, el_uint(MKV_TAG_TRACK_UID, 11), el_uint(MKV_TAG_TRACK_UID, 12)),
	                       simple_tag("NOTE", "both")))));
	attachments =
		segment_add(&s, master(MKV_ATTACHMENTS,
	                           lft_cat(2, attached_file("font.ttf", "application/x-truetype-font", lft_fill(20, 0x44)),
	                                   attached_file_with("cover.jpg", "image/jpeg", hex(jpeg_frame), "The front"))));
	end_head = segment_add_seek_head(&s);

	first[0] = seek_of(MKV_INFO, info_index);
	first[1] = seek_of(MKV_TRACKS, tracks_index);
	first[2] = seek_of(MKV_ATTACHMENTS, attachments);
	first[3] = seek_of(MKV_SEEK_HEAD, end_head);
	first[4] = seek_of(MKV_TAGS, void_index);
	first[4].adjust = 3;
	segment_point(&s, head, first, 5);
	second[0] = seek_of(MKV_CUES, cues);
	second[1] = seek_of(MKV_TAGS, end_tags);
	segment_point(&s, end_head, second, 2);

	out.file = segment_build(&s, ebml_header(), false);
	out.tracks_end = segment_end(&s, tracks_index);
	out.cover.offset = find(out.file, hex(jpeg_frame));
	out.cover.size = hex(jpeg_frame).len;
	return out;
}

/* What the sample file's streams are as the container describes them, whatever the codec headers say. */
static void check_sample_streams(dd_test* t, const lf_media_scan_result* r)
{
	const lf_media_stream_list streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 3, streams.len);
	if (streams.len == 3)
	{
		const lf_media_stream* v = &streams.p[0];
		const lf_media_stream* a = &streams.p[1];
		const lf_media_stream* s = &streams.p[2];

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_VIDEO, v->kind);
		DD_EXPECT_EQ_U64(t, 1, v->id);
		DD_EXPECT_STR(t, "h264", text(r, v->codec));
		DD_EXPECT_STR(t, "V_MPEG4/ISO/AVC", text(r, v->codec_tag));
		DD_EXPECT_STR(t, "ger", text(r, v->language));
		DD_EXPECT_STR(t, "Main", text(r, v->title));
		DD_EXPECT(t, v->is_default != 0);
		DD_EXPECT_EQ_U64(t, 320, v->video.width);
		DD_EXPECT_EQ_U64(t, 240, v->video.height);
		DD_EXPECT(t, near(v->video.frame_rate, 25.0));

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, a->kind);
		DD_EXPECT_EQ_U64(t, 2, a->id);
		DD_EXPECT_STR(t, "aac", text(r, a->codec));
		DD_EXPECT_STR(t, "eng", text(r, a->language));
		DD_EXPECT(t, a->is_default == 0);
		DD_EXPECT_EQ_U64(t, 48000, a->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, a->audio.channels);
		DD_EXPECT_EQ_U64(t, 0, a->audio.bits_per_sample);

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_SUBTITLE, s->kind);
		DD_EXPECT_EQ_U64(t, 3, s->id);
		DD_EXPECT_STR(t, "subrip", text(r, s->codec));
		DD_EXPECT_STR(t, "fr-CA", text(r, s->language));
	}
}

/* Whether two tags, each in its own scan, hold the same key, value and language. */
static bool same_tags(const lf_media_scan_result* rx, const lf_media_tag* x, const lf_media_scan_result* ry,
                      const lf_media_tag* y)
{
	return dd_string_eq(text(rx, x->key), text(ry, y->key)) && dd_string_eq(text(rx, x->value), text(ry, y->value)) &&
	       dd_string_eq(text(rx, x->language), text(ry, y->language));
}

/* Whether two pictures, each in its own scan, lie at the same bytes with the same type and MIME type. */
static bool same_pictures(const lf_media_scan_result* rx, const lf_embedded_image* x, const lf_media_scan_result* ry,
                          const lf_embedded_image* y)
{
	return x->location.offset == y->location.offset && x->location.size == y->location.size &&
	       dd_string_eq(text(rx, x->mime_type), text(ry, y->mime_type)) && x->type == y->type;
}

/* Whether the tags of a appear in b in the same order, as the tags a file cut short keeps must. */
static bool tags_in_order(const lf_media_scan_result* ra, const lf_media_scan_result* rb)
{
	const lf_media_tag_list a = tags_of(ra);
	const lf_media_tag_list b = tags_of(rb);
	size_t j = 0;
	size_t i;
	for (i = 0; i < a.len; ++i)
	{
		while (j < b.len && !same_tags(ra, &a.p[i], rb, &b.p[j]))
		{
			++j;
		}
		if (j == b.len)
		{
			return false;
		}
		++j;
	}
	return true;
}

static bool pictures_in_order(const lf_media_scan_result* ra, const lf_media_scan_result* rb)
{
	const lf_embedded_image_list a = pictures_of(ra);
	const lf_embedded_image_list b = pictures_of(rb);
	size_t j = 0;
	size_t i;
	for (i = 0; i < a.len; ++i)
	{
		while (j < b.len && !same_pictures(ra, &a.p[i], rb, &b.p[j]))
		{
			++j;
		}
		if (j == b.len)
		{
			return false;
		}
		++j;
	}
	return true;
}

/* The pixel format a video stream names, as the library writes it into a buffer of its own. */
static dd_string pixel_format_of(const lf_video_format* format, uint8_t* name, size_t size)
{
	return dd_string_make(name, lf_video_format_pixel_format(format, dd_slice_u8_make(name, size)));
}

/* A tag's key, value and language, as a test writes them down. */
typedef struct tag_text
{
	const char* key;
	const char* value;
	const char* language;
} tag_text;

/* What any scan of a damaged file keeps to: an error alone, or a result inside the file and the bounds. */
static void check_sound(dd_test* t, const lf_media_scan_result* r, uint64_t file_size)
{
	const lf_media_stream_list streams = streams_of(r);
	const lf_embedded_image_list pictures = pictures_of(r);
	size_t i;

	if (r->success == 0)
	{
		DD_EXPECT(t, text(r, r->error.text).len != 0);
		DD_EXPECT_EQ_U64(t, 0, streams.len);
		DD_EXPECT_EQ_U64(t, 0, tags_of(r).len);
		return;
	}
	DD_EXPECT(t, isfinite(r->duration) && r->duration >= 0);
	DD_EXPECT(t, streams.len <= 1000);
	DD_EXPECT(t, tags_of(r).len <= 4100);
	for (i = 0; i < pictures.len; ++i)
	{
		const lf_embedded_image* p = &pictures.p[i];
		DD_EXPECT(t, p->location.size != 0 && p->location.offset <= file_size &&
		                 p->location.size <= file_size - p->location.offset);
		DD_EXPECT_EQ_U64(t, 0, p->data.len);
	}
	for (i = 0; i < streams.len; ++i)
	{
		const lf_media_stream* s = &streams.p[i];
		DD_EXPECT(t, s->video.width <= 65535 && s->video.height <= 65535);
		DD_EXPECT(t, s->video.rotation % 90 == 0 && s->video.rotation >= 0 && s->video.rotation < 360);
	}
}

/* ---- Tests
   ------------------------------------------------------------------------------------------------------------ */

static void media_mkv_reads_a_video_and_an_audio_track(dd_test* t)
{
	dd_view_u8 file;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	file = lft_cat(
		2, ebml_header(),
		segment(
			lft_cat(3, info_lasting(1500.0),
	                master(MKV_TRACKS,
	                       lft_cat(2,
	                               track(1, 1, "V_MPEG4/ISO/AVC",
	                                     lft_cat(5, el(MKV_CODEC_PRIVATE, hex(avc_config)),
	                                             el_uint(MKV_DEFAULT_DURATION, 40000000), el_str(MKV_LANGUAGE, "ger"),
	                                             el_str(MKV_NAME, "Main"), picture_size(320, 240, nothing()))),
	                               track(2, 2, "A_AAC",
	                                     lft_cat(5, el(MKV_CODEC_PRIVATE, hex(aac_config)),
	                                             el_uint(MKV_FLAG_DEFAULT, 0), el_uint(MKV_FLAG_COMMENTARY, 1),
	                                             el_uint(MKV_FLAG_VISUAL_IMPAIRED, 1), sound(48000, 2, nothing()))))),
	                cluster(lft_cat(2, simple_block(1, lft_zeros(64)), simple_block(2, lft_zeros(16)))))));

	r = scan(t, file);
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MATROSKA, r->format);
	DD_EXPECT_STR(t, "matroska", text(r, r->brand));
	DD_EXPECT(t, near(r->duration, 1.5));
	DD_EXPECT(t, r->complete != 0);
	DD_EXPECT_EQ_U64(t, (uint64_t)((double)file.len * 8 / 1.5), r->bit_rate);
	DD_EXPECT_EQ_U64(t, 0, pictures_of(r).len);
	DD_EXPECT_EQ_U64(t, 0, r->xmp.len);
	DD_EXPECT_EQ_U64(t, 0, structure_of(r).len);
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 2, streams.len);
	if (streams.len == 2)
	{
		const lf_media_stream* v = &streams.p[0];
		const lf_media_stream* a = &streams.p[1];

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_VIDEO, v->kind);
		DD_EXPECT_EQ_U64(t, 1, v->id);
		DD_EXPECT_STR(t, "h264", text(r, v->codec));
		DD_EXPECT_STR(t, "V_MPEG4/ISO/AVC", text(r, v->codec_tag));
		DD_EXPECT_STR(t, "ger", text(r, v->language));
		DD_EXPECT_STR(t, "Main", text(r, v->title));
		DD_EXPECT(t, v->is_default != 0);
		DD_EXPECT(t, v->commentary == 0);
		DD_EXPECT(t, near(v->duration, 0));
		DD_EXPECT_EQ_U64(t, 0, v->bit_rate);
		DD_EXPECT_EQ_U64(t, 320, v->video.width);
		DD_EXPECT_EQ_U64(t, 240, v->video.height);
		DD_EXPECT_EQ_U64(t, 0, v->video.pixel_aspect_width);
		DD_EXPECT(t, near(v->video.frame_rate, 25.0));
		DD_EXPECT_EQ_I64(t, 0, v->video.rotation);
		DD_EXPECT(t, v->video.interlaced == 0);

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, a->kind);
		DD_EXPECT_EQ_U64(t, 2, a->id);
		DD_EXPECT_STR(t, "aac", text(r, a->codec));
		DD_EXPECT_STR(t, "A_AAC", text(r, a->codec_tag));
		DD_EXPECT_STR(t, "eng", text(r, a->language));
		DD_EXPECT(t, a->is_default == 0);
		DD_EXPECT(t, a->commentary != 0);
		DD_EXPECT(t, a->audio_description != 0);
		DD_EXPECT_EQ_U64(t, 48000, a->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, a->audio.channels);
		DD_EXPECT_EQ_U64(t, 0, a->audio.bits_per_sample);
		DD_EXPECT(t, a->audio.float_samples == 0);
	}
	lft_end(t);
}

static void media_mkv_reads_a_video_and_an_audio_track_s_codec_headers(dd_test* t)
{
	uint8_t name[LF_PICTURE_NAME_MAX];
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	r = scan(t,
	         lft_cat(2, ebml_header(),
	                 segment(lft_cat(2, info_lasting(1000.0),
	                                 master(MKV_TRACKS, lft_cat(2,
	                                                            track(1, 1, "V_MPEG4/ISO/AVC",
	                                                                  lft_cat(2, el(MKV_CODEC_PRIVATE, hex(avc_config)),
	                                                                          picture_size(320, 240, nothing()))),
	                                                            track(2, 2, "A_AAC",
	                                                                  lft_cat(2, el(MKV_CODEC_PRIVATE, hex(aac_config)),
	                                                                          sound(48000, 2, nothing())))))))));
	DD_EXPECT(t, r->success != 0);
	streams = streams_of(r);
	if (streams.len == 2)
	{
		const lf_video_format* v = &streams.p[0].video;
		DD_EXPECT_STR(t, "High", text(r, v->profile));
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, v->chroma);
		DD_EXPECT_EQ_U64(t, 8, v->bit_depth);
		DD_EXPECT_STR(t, "yuv420", pixel_format_of(v, name, sizeof name));
		DD_EXPECT_STR(t, "LC", text(r, streams.p[1].audio.profile));
	}
	lft_end(t);
}

static void media_mkv_reads_the_sample_file_whole(dd_test* t)
{
	/* Info's title and applications come first, then the Tags in file order, flattened as FFmpeg flattens them; a
	   TargetType prefixes its keys, and tags for chapters, attachments and tracks that do not exist are left out. */
	// clang-format off
	static const tag_text expected[] = {
		{"TITLE", "Sample", ""},
		{"ENCODER", "libfiles writer", ""},
		{"ENCODER", "libfiles mux", ""},
		{"GENRE", "Test", ""},
		{"ARTIST", "Artist Name", ""},
		{"ARTIST/SORT_WITH", "Name, Artist", ""},
		{"COMMENT", "Kommentar", "ger"},
		{"TITLE", "Colour", "en-GB"},
		{"COVER", "10 bytes of binary data", ""},
		{"ALBUM/TITLE", "An Album", ""},
	};
	// clang-format on
	sample s;
	const lf_media_scan_result* r;
	lf_media_tag_list tags;
	lf_media_tag_list video_tags;
	lf_embedded_image_list pictures;
	const lf_date* created;
	lf_media_stream_list streams;
	size_t i;

	lft_begin(t);
	s = sample_file();
	r = scan(t, s.file);
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT(t, near(r->duration, 2.0));
	check_sample_streams(t, r);
	streams = streams_of(r);
	if (streams.len == 3)
	{
		lf_media_tag_list audio_tags;

		tags = tags_of(r);
		DD_EXPECT_EQ_U64(t, sizeof expected / sizeof expected[0], tags.len);
		for (i = 0; i < tags.len && i < sizeof expected / sizeof expected[0]; ++i)
		{
			DD_EXPECT_STR(t, expected[i].key, text(r, tags.p[i].key));
			DD_EXPECT_STR(t, expected[i].value, text(r, tags.p[i].value));
			DD_EXPECT_STR(t, expected[i].language, text(r, tags.p[i].language));
		}

		/* Tags for a track go to its stream, and its statistics state its duration and bit rate. */
		video_tags = lf_block_media_tags(&r->block, streams.p[0].tags);
		DD_EXPECT_EQ_U64(t, 4, video_tags.len);
		if (video_tags.len == 4)
		{
			DD_EXPECT(t, same_tag(r, &video_tags.p[0], "DURATION", "00:00:01.960000000"));
			DD_EXPECT(t, same_tag(r, &video_tags.p[1], "BPS", "123456"));
			DD_EXPECT(t, same_tag(r, &video_tags.p[2], "TITLE", "Track title"));
			DD_EXPECT(t, same_tag(r, &video_tags.p[3], "NOTE", "both"));
		}

		DD_EXPECT(t, near(streams.p[0].duration, 1.96));
		DD_EXPECT_EQ_U64(t, 123456, streams.p[0].bit_rate);
		DD_EXPECT_STR(t, "Main", text(r, streams.p[0].title));
		audio_tags = lf_block_media_tags(&r->block, streams.p[1].tags);
		DD_EXPECT_EQ_U64(t, 1, audio_tags.len);
		if (audio_tags.len != 0)
		{
			DD_EXPECT(t, same_tag(r, &audio_tags.p[0], "NOTE", "both"));
		}
		DD_EXPECT(t, near(streams.p[1].duration, 0));
		DD_EXPECT_EQ_U64(t, 0, lf_block_media_tags(&r->block, streams.p[2].tags).len);

		/* DateUTC, 2011-03-13 15:13:49 in UTC. */
		created = &r->properties.created;
		DD_EXPECT_EQ_I64(t, 2011, created->year);
		DD_EXPECT_EQ_I64(t, 3, created->month);
		DD_EXPECT_EQ_I64(t, 13, created->day);
		DD_EXPECT(t, created->has_time != 0);
		DD_EXPECT_EQ_I64(t, 15, created->hour);
		DD_EXPECT_EQ_I64(t, 13, created->minute);
		DD_EXPECT_EQ_I64(t, 49, created->second);
		DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_UTC, created->zone);

		pictures = pictures_of(r);
		DD_EXPECT_EQ_U64(t, 1, pictures.len);
		if (pictures.len == 1)
		{
			const lf_embedded_image* p = &pictures.p[0];
			DD_EXPECT(t, p->location.offset == s.cover.offset && p->location.size == s.cover.size);
			DD_EXPECT_EQ_U64(t, 0, p->data.len);
			DD_EXPECT_STR(t, "image/jpeg", text(r, p->mime_type));
			DD_EXPECT_EQ_I64(t, 3, p->type);
			DD_EXPECT_STR(t, "The front", text(r, p->description));
		}
	}
	lft_end(t);
}

typedef struct codec_case
{
	const char* codec_id;
	uint64_t type;
	const char* codec;
	uint32_t kind;
} codec_case;

static void media_mkv_names_the_codecs_of_every_codecid(dd_test* t)
{
	// clang-format off
	static const codec_case cases[] = {
		{"V_MPEG4/ISO/AVC", 1, "h264", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_MPEGH/ISO/HEVC", 1, "hevc", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_AV1", 1, "av1", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_VP9", 1, "vp9", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_VP8", 1, "vp8", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_MPEG4/ISO/SP", 1, "mpeg4", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_MPEG4/ISO/ASP", 1, "mpeg4", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_MPEG4/ISO/AP", 1, "mpeg4", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_MPEG1", 1, "mpeg1", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_MPEG2", 1, "mpeg2", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_MJPEG", 1, "mjpeg", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_THEORA", 1, "theora", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_PRORES", 1, "prores", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_FFV1", 1, "ffv1", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_UNCOMPRESSED", 1, "rawvideo", LF_MEDIA_STREAM_KIND_VIDEO},
		{"A_AAC", 2, "aac", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_AAC/MPEG4/LC/SBR", 2, "aac", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_MPEG/L3", 2, "mp3", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_MPEG/L2", 2, "mp2", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_MPEG/L1", 2, "mp1", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_AC3", 2, "ac3", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_EAC3", 2, "eac3", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_DTS", 2, "dts", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_DTS/LOSSLESS", 2, "dts", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_OPUS", 2, "opus", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_VORBIS", 2, "vorbis", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_FLAC", 2, "flac", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_ALAC", 2, "alac", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_PCM/INT/LIT", 2, "pcm", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_PCM/INT/BIG", 2, "pcm", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_PCM/FLOAT/IEEE", 2, "pcm", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_TRUEHD", 2, "truehd", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_WAVPACK4", 2, "wavpack", LF_MEDIA_STREAM_KIND_AUDIO},
		{"A_TTA1", 2, "tta", LF_MEDIA_STREAM_KIND_AUDIO},
		{"S_TEXT/UTF8", 0x11, "subrip", LF_MEDIA_STREAM_KIND_SUBTITLE},
		{"S_TEXT/ASS", 0x11, "ass", LF_MEDIA_STREAM_KIND_SUBTITLE},
		{"S_TEXT/SSA", 0x11, "ass", LF_MEDIA_STREAM_KIND_SUBTITLE},
		{"S_TEXT/WEBVTT", 0x11, "webvtt", LF_MEDIA_STREAM_KIND_SUBTITLE},
		{"S_VOBSUB", 0x11, "dvd_subtitle", LF_MEDIA_STREAM_KIND_SUBTITLE},
		{"S_HDMV/PGS", 0x11, "hdmv_pgs_subtitle", LF_MEDIA_STREAM_KIND_SUBTITLE},
		/* FFmpeg reads a WebVTT metadata track as subtitles. */
		{"D_WEBVTT/METADATA", 0x21, "webvtt", LF_MEDIA_STREAM_KIND_SUBTITLE},
		/* A CodecID that does not fit its track's type, as FFmpeg checks, names nothing; nor does one nobody knows, nor
		   none at all. */
		{"A_AAC", 1, "", LF_MEDIA_STREAM_KIND_VIDEO},
		{"V_VP8", 2, "", LF_MEDIA_STREAM_KIND_AUDIO},
		{"V_FUTURE", 1, "", LF_MEDIA_STREAM_KIND_VIDEO},
		{"B_VOBBTN", 0x12, "", LF_MEDIA_STREAM_KIND_DATA},
		{"", 0x20, "", LF_MEDIA_STREAM_KIND_DATA},
		{"V_VP8", 3, "", LF_MEDIA_STREAM_KIND_DATA},
	};
	// clang-format on
	const size_t count = sizeof cases / sizeof cases[0];
	lft_buf entries;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;
	size_t i;

	lft_begin(t);
	entries = lft_builder();
	for (i = 0; i < count; ++i)
	{
		lft_put(&entries, track(i + 1, cases[i].type, cases[i].codec_id, nothing()));
	}

	r = scan(t, lft_cat(2, ebml_header(),
	                    segment(lft_cat(2, info(nothing()), master(MKV_TRACKS, lft_buf_view(&entries))))));
	DD_EXPECT(t, r->success != 0);
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, count, streams.len);
	if (streams.len == count)
	{
		for (i = 0; i < count; ++i)
		{
			DD_EXPECT_STR(t, cases[i].codec, text(r, streams.p[i].codec));
			DD_EXPECT_STR(t, cases[i].codec_id, text(r, streams.p[i].codec_tag));
			DD_EXPECT_EQ_U64(t, cases[i].kind, streams.p[i].kind);
			DD_EXPECT_EQ_U64(t, i + 1, streams.p[i].id);
		}
	}

	/* Nothing plays at a known length, so the scan is not complete. */
	DD_EXPECT(t, r->complete == 0);
	lft_end(t);
}

typedef struct sample_case
{
	const char* codec_id;
	uint64_t bit_depth;
	uint32_t bits;
	bool floating;
} sample_case;

static void media_mkv_reads_pcm_and_lossless_sample_formats(dd_test* t)
{
	/* FFmpeg reads PCM without a BitDepth as 16-bit integers or 32-bit floats; a lossy codec's BitDepth is not its
	   samples'. */
	// clang-format off
	static const sample_case cases[] = {
		{"A_PCM/INT/LIT", 16, 16, false},   {"A_PCM/INT/LIT", 24, 24, false},   {"A_PCM/INT/LIT", 8, 8, false},
		{"A_PCM/INT/LIT", 0, 16, false},    {"A_PCM/INT/BIG", 16, 16, false},   {"A_PCM/INT/BIG", 32, 32, false},
		{"A_PCM/FLOAT/IEEE", 32, 32, true}, {"A_PCM/FLOAT/IEEE", 64, 64, true}, {"A_PCM/FLOAT/IEEE", 0, 32, true},
		{"A_WAVPACK4", 24, 24, false},      {"A_TTA1", 16, 16, false},          {"A_TRUEHD", 24, 24, false},
		{"A_FLAC", 20, 20, false},          {"A_MPEG/L3", 16, 0, false},        {"A_AC3", 16, 0, false},
		{"A_WAVPACK4", 0, 0, false},
	};
	// clang-format on
	const size_t count = sizeof cases / sizeof cases[0];
	lft_buf entries;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;
	size_t i;

	lft_begin(t);
	entries = lft_builder();
	for (i = 0; i < count; ++i)
	{
		lft_put(&entries,
		        track(i + 1, 2, cases[i].codec_id,
		              sound(44100, 2,
		                    cases[i].bit_depth != 0 ? el_uint(MKV_BIT_DEPTH, cases[i].bit_depth) : nothing())));
	}

	r = scan(t, lft_cat(2, ebml_header(),
	                    segment(lft_cat(2, info_lasting(10.0), master(MKV_TRACKS, lft_buf_view(&entries))))));
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT(t, r->complete != 0);
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, count, streams.len);
	if (streams.len == count)
	{
		for (i = 0; i < count; ++i)
		{
			DD_EXPECT_EQ_U64(t, cases[i].bits, streams.p[i].audio.bits_per_sample);
			DD_EXPECT(t, (streams.p[i].audio.float_samples != 0) == cases[i].floating);
			DD_EXPECT_EQ_U64(t, 44100, streams.p[i].audio.sample_rate);
			DD_EXPECT_EQ_U64(t, 2, streams.p[i].audio.channels);
		}
	}
	lft_end(t);
}

static void media_mkv_reads_the_rate_that_plays_and_matroska_s_defaults(dd_test* t)
{
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	r = scan(
		t, lft_cat(
			   2, ebml_header(),
			   segment(lft_cat(
				   2, info(nothing()),
				   master(MKV_TRACKS,
	                      lft_cat(5,
	                              /* AAC with SBR states the rate it plays at apart. */
	                              track(1, 2, "A_AAC/MPEG4/LC/SBR",
	                                    sound(24000, 2, el_float(MKV_OUTPUT_SAMPLING_FREQUENCY, 48000.0))),
	                              /* No Audio element: 8 kHz and one channel, as FFmpeg reads it. */
	                              track(2, 2, "A_MPEG/L3", nothing()),
	                              /* A rate FFmpeg cannot use falls back to 8 kHz; a single-precision rate reads too. */
	                              track(3, 2, "A_MPEG/L3", sound(-5.0, 2, nothing())),
	                              track(4, 2, "A_MPEG/L2",
	                                    master(MKV_AUDIO, lft_cat(2, el_float32(MKV_SAMPLING_FREQUENCY, 32000.0f),
	                                                              el_uint(MKV_CHANNELS, 1)))),
	                              track(5, 2, "A_AAC/MPEG2/MAIN", sound(22050, 1, nothing()))))))));

	DD_EXPECT(t, r->success != 0);
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 5, streams.len);
	if (streams.len == 5)
	{
		DD_EXPECT_EQ_U64(t, 48000, streams.p[0].audio.sample_rate);
		DD_EXPECT_STR(t, "HE-AAC", text(r, streams.p[0].audio.profile));
		DD_EXPECT_EQ_U64(t, 8000, streams.p[1].audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 1, streams.p[1].audio.channels);
		DD_EXPECT_EQ_U64(t, 8000, streams.p[2].audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 32000, streams.p[3].audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 1, streams.p[3].audio.channels);
		DD_EXPECT_STR(t, "Main", text(r, streams.p[4].audio.profile));
		DD_EXPECT_EQ_U64(t, 22050, streams.p[4].audio.sample_rate);
	}
	lft_end(t);
}

/* A Projection of no type, posed with a roll and a yaw. */
static dd_view_u8 roll(double degrees, double yaw)
{
	return master(MKV_PROJECTION,
	              lft_cat(4, el_uint(MKV_PROJECTION_TYPE, 0), el_float(MKV_PROJECTION_POSE_YAW, yaw),
	                      el_float(MKV_PROJECTION_POSE_PITCH, 0), el_float(MKV_PROJECTION_POSE_ROLL, degrees)));
}

static void media_mkv_reads_colour_display_shape_flags_and_turn(dd_test* t)
{
	uint8_t name[LF_PICTURE_NAME_MAX];
	dd_view_u8 colour;
	dd_view_u8 tracks;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	colour = master(MKV_COLOUR, lft_cat(7, el_uint(MKV_MATRIX_COEFFICIENTS, 9), el_uint(MKV_BITS_PER_CHANNEL, 10),
	                                    el_uint(MKV_CHROMA_SUBSAMPLING_HORZ, 1),
	                                    el_uint(MKV_CHROMA_SUBSAMPLING_VERT, 1), el_uint(MKV_RANGE, 2),
	                                    el_uint(MKV_TRANSFER_CHARACTERISTICS, 16), el_uint(MKV_PRIMARIES, 9)));
	tracks = lft_cat(
		10,
		/* HDR10 colour, 16:9 shown from 1440 x 1080, interlaced, with alpha. */
		track(1, 1, "V_FFV1",
	          picture_size(1440, 1080,
	                       lft_cat(5, el_uint(MKV_DISPLAY_WIDTH, 1920), el_uint(MKV_DISPLAY_HEIGHT, 1080),
	                               el_uint(MKV_FLAG_INTERLACED, 1), el_uint(MKV_ALPHA_MODE, 1), colour))),
		/* A display aspect ratio, and a crop that the size loses. */
		track(2, 1, "V_FFV1",
	          picture_size(720, 576,
	                       lft_cat(8, el_uint(MKV_PIXEL_CROP_LEFT, 8), el_uint(MKV_PIXEL_CROP_RIGHT, 8),
	                               el_uint(MKV_PIXEL_CROP_TOP, 2), el_uint(MKV_PIXEL_CROP_BOTTOM, 2),
	                               el_uint(MKV_DISPLAY_WIDTH, 16), el_uint(MKV_DISPLAY_HEIGHT, 9),
	                               el_uint(MKV_DISPLAY_UNIT, 3), el_uint(MKV_FLAG_INTERLACED, 2)))),
		/* Turned a quarter counter-clockwise, then mirrored and turned back; a unit that is unknown gives no shape, and
	       a display size that is the picture's is square. */
		track(3, 1, "V_FFV1",
	          picture_size(640, 480,
	                       lft_cat(3, roll(90, 0), el_uint(MKV_DISPLAY_WIDTH, 640), el_uint(MKV_DISPLAY_UNIT, 4)))),
		track(4, 1, "V_FFV1", picture_size(640, 480, lft_cat(2, roll(-90, 180), el_uint(MKV_DISPLAY_WIDTH, 640)))),
		/* A pose that is not a flat right-angle turn is left alone, and so is the shape of a picture whose display size
	       is missing. */
		track(5, 1, "V_FFV1", picture_size(640, 480, roll(45, 0))),
		track(6, 1, "V_FFV1",
	          picture_size(640, 480,
	                       master(MKV_PROJECTION, lft_cat(2, el_float(MKV_PROJECTION_POSE_PITCH, 90),
	                                                      el_float(MKV_PROJECTION_POSE_ROLL, 90))))),
		/* Side by side, each eye shown at the display size. */
		track(7, 1, "V_FFV1",
	          picture_size(3840, 1080,
	                       lft_cat(3, el_uint(MKV_STEREO_MODE, 1), el_uint(MKV_DISPLAY_WIDTH, 1920),
	                               el_uint(MKV_DISPLAY_HEIGHT, 1080)))),
		/* FrameRate stands only where DefaultDuration does not. */
		track(8, 1, "V_FFV1", picture_size(64, 64, el_float(MKV_FRAME_RATE, 29.97))),
		track(9, 1, "V_FFV1",
	          lft_cat(2, el_uint(MKV_DEFAULT_DURATION, 20000000),
	                  picture_size(64, 64, el_float(MKV_FRAME_RATE, 29.97)))),
		/* V_UNCOMPRESSED is tagged by its FourCC. */
		track(10, 1, "V_UNCOMPRESSED", picture_size(64, 48, el(MKV_UNCOMPRESSED_FOURCC, lft_str("I420")))));

	r = scan(t, lft_cat(2, ebml_header(), segment(lft_cat(2, info_lasting(1000.0), master(MKV_TRACKS, tracks)))));
	DD_EXPECT(t, r->success != 0);
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 10, streams.len);
	if (streams.len == 10)
	{
		const lf_video_format* hdr = &streams.p[0].video;
		const lf_video_format* pal = &streams.p[1].video;

		DD_EXPECT_EQ_U64(t, 1440, hdr->width);
		DD_EXPECT_EQ_U64(t, 1080, hdr->height);
		DD_EXPECT_EQ_U64(t, 4, hdr->pixel_aspect_width);
		DD_EXPECT_EQ_U64(t, 3, hdr->pixel_aspect_height);
		DD_EXPECT(t, hdr->interlaced != 0);
		DD_EXPECT(t, hdr->alpha != 0);
		DD_EXPECT(t, hdr->full_range != 0);
		DD_EXPECT_EQ_U64(t, 9, hdr->matrix);
		DD_EXPECT_EQ_U64(t, 16, hdr->transfer);
		DD_EXPECT_EQ_U64(t, 9, hdr->color_primaries);
		DD_EXPECT_EQ_U64(t, 10, hdr->bit_depth);
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, hdr->chroma);
		DD_EXPECT_STR(t, "yuva420 10bit", pixel_format_of(hdr, name, sizeof name));
		DD_EXPECT_STR(t, "PQ", lf_video_format_hdr_transfer(hdr));

		DD_EXPECT_EQ_U64(t, 704, pal->width);
		DD_EXPECT_EQ_U64(t, 572, pal->height);
		DD_EXPECT_EQ_U64(t, 13, pal->pixel_aspect_width);
		DD_EXPECT_EQ_U64(t, 9, pal->pixel_aspect_height);
		DD_EXPECT(t, pal->interlaced == 0);
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_UNKNOWN, pal->chroma);
		DD_EXPECT_EQ_U64(t, 2, pal->matrix);

		DD_EXPECT_EQ_I64(t, 270, streams.p[2].video.rotation);
		DD_EXPECT(t, streams.p[2].video.mirrored == 0);
		DD_EXPECT_EQ_U64(t, 0, streams.p[2].video.pixel_aspect_width);
		DD_EXPECT_EQ_I64(t, 90, streams.p[3].video.rotation);
		DD_EXPECT(t, streams.p[3].video.mirrored != 0);
		DD_EXPECT_EQ_U64(t, 1, streams.p[3].video.pixel_aspect_width);
		DD_EXPECT_EQ_U64(t, 1, streams.p[3].video.pixel_aspect_height);
		DD_EXPECT_EQ_I64(t, 0, streams.p[4].video.rotation);
		DD_EXPECT_EQ_I64(t, 0, streams.p[5].video.rotation);
		DD_EXPECT_EQ_U64(t, 0, streams.p[5].video.pixel_aspect_width);

		DD_EXPECT_EQ_U64(t, 1, streams.p[6].video.pixel_aspect_width);
		DD_EXPECT_EQ_U64(t, 1, streams.p[6].video.pixel_aspect_height);

		DD_EXPECT(t, near(streams.p[7].video.frame_rate, 29.97));
		DD_EXPECT(t, near(streams.p[8].video.frame_rate, 50.0));

		DD_EXPECT_STR(t, "rawvideo", text(r, streams.p[9].codec));
		DD_EXPECT_STR(t, "I420", text(r, streams.p[9].codec_tag));
	}
	lft_end(t);
}

static void media_mkv_reads_vfw_and_acm_tracks_through_their_windows_structures(dd_test* t)
{
	dd_view_u8 bitmap;
	dd_view_u8 wave;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	/* A BITMAPINFOHEADER for XviD at 640 x 480, and a WAVEFORMATEX for WMA 2 at 44.1 kHz in stereo. */
	bitmap = lft_cat(8, lft_le32(40), lft_le32(640), lft_le32(480), lft_le16(1), lft_le16(12), lft_str("XVID"),
	                 lft_le32(0), lft_zeros(16));
	wave = lft_cat(7, lft_le16(0x0161), lft_le16(2), lft_le32(44100), lft_le32(16000), lft_le16(2973), lft_le16(16),
	               lft_le16(0));

	r = scan(t, lft_cat(2, ebml_header(),
	                    segment(lft_cat(
							2, info_lasting(1000.0),
							master(MKV_TRACKS,
	                               lft_cat(3,
	                                       /* The container's size stands over the structure's, as FFmpeg reads them. */
	                                       track(1, 1, "V_MS/VFW/FOURCC",
	                                             lft_cat(2, el(MKV_CODEC_PRIVATE, bitmap),
	                                                     picture_size(640, 360, nothing()))),
	                                       track(2, 2, "A_MS/ACM",
	                                             lft_cat(2, el(MKV_CODEC_PRIVATE, wave), sound(44100, 2, nothing()))),
	                                       /* Too short to be a structure: the track names no codec. */
	                                       track(3, 1, "V_MS/VFW/FOURCC",
	                                             lft_cat(2, el(MKV_CODEC_PRIVATE, lft_zeros(20)),
	                                                     picture_size(320, 240, nothing())))))))));

	DD_EXPECT(t, r->success != 0);
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 3, streams.len);
	if (streams.len == 3)
	{
		DD_EXPECT_STR(t, "mpeg4", text(r, streams.p[0].codec));
		DD_EXPECT_STR(t, "XVID", text(r, streams.p[0].codec_tag));
		DD_EXPECT_EQ_U64(t, 640, streams.p[0].video.width);
		DD_EXPECT_EQ_U64(t, 360, streams.p[0].video.height);
		DD_EXPECT_STR(t, "wmav2", text(r, streams.p[1].codec));
		DD_EXPECT_STR(t, "0x0161", text(r, streams.p[1].codec_tag));
		DD_EXPECT_EQ_U64(t, 44100, streams.p[1].audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, streams.p[1].audio.channels);
		DD_EXPECT_EQ_U64(t, 0, text(r, streams.p[2].codec).len);
		DD_EXPECT_STR(t, "V_MS/VFW/FOURCC", text(r, streams.p[2].codec_tag));
		DD_EXPECT_EQ_U64(t, 320, streams.p[2].video.width);
	}
	lft_end(t);
}

/* Xiph lacing of three headers, the first given and the others of three and five bytes. */
static dd_view_u8 xiph(dd_view_u8 first)
{
	return lft_cat(3, lft_u8s(3, 2, (int)first.len, 1), first, lft_u8s(2, 3, 5));
}

static void media_mkv_reads_codec_headers_from_private_data(dd_test* t)
{
	dd_view_u8 theora;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	/* Theora's identification header for 320 x 240 at 25 fps, 4:2:0. */
	theora = lft_cat(16, lft_u8s(1, 0x80), lft_str("theora"), lft_u8s(3, 3, 2, 1), lft_be16(20), lft_be16(15),
	                 lft_u8s(1, 0), lft_be16(320), lft_u8s(1, 0), lft_be16(240), lft_u8s(2, 0, 0), lft_be32(25),
	                 lft_be32(1), lft_cat(2, lft_u8s(1, 0), lft_be16(1)), lft_cat(2, lft_u8s(1, 0), lft_be16(1)),
	                 lft_u8s(2, 0, 0), lft_cat(2, lft_be16(0), lft_be16(0x00C0)));

	r = scan(
		t,
		lft_cat(
			2, ebml_header(),
			segment(lft_cat(
				2, info_lasting(1000.0),
				master(
					MKV_TRACKS,
					lft_cat(
						8,
						track(1, 1, "V_MPEGH/ISO/HEVC",
	                          lft_cat(2, el(MKV_CODEC_PRIVATE, hex(hevc_config)), picture_size(320, 240, nothing()))),
						track(2, 1, "V_AV1",
	                          lft_cat(2, el(MKV_CODEC_PRIVATE, hex(av1_config)), picture_size(320, 240, nothing()))),
						track(3, 1, "V_MPEG4/ISO/ASP",
	                          lft_cat(2, el(MKV_CODEC_PRIVATE, hex(mpeg4_config)), picture_size(320, 240, nothing()))),
						track(4, 1, "V_THEORA",
	                          lft_cat(2, el(MKV_CODEC_PRIVATE, xiph(theora)), picture_size(320, 240, nothing()))),
						track(5, 2, "A_OPUS",
	                          lft_cat(2, el(MKV_CODEC_PRIVATE, hex(opus_head)), sound(48000, 2, nothing()))),
						track(6, 2, "A_VORBIS",
	                          lft_cat(2, el(MKV_CODEC_PRIVATE, xiph(hex(vorbis_identification))),
	                                  sound(44100, 2, nothing()))),
						track(7, 2, "A_FLAC",
	                          lft_cat(2, el(MKV_CODEC_PRIVATE, hex(flac_private)), sound(44100, 2, nothing()))),
						track(8, 2, "A_ALAC",
	                          lft_cat(2, el(MKV_CODEC_PRIVATE, hex(alac_config)), sound(44100, 2, nothing())))))))));

	DD_EXPECT(t, r->success != 0);
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 8, streams.len);
	if (streams.len == 8)
	{
		DD_EXPECT_STR(t, "Main 10", text(r, streams.p[0].video.profile));
		DD_EXPECT_EQ_U64(t, 10, streams.p[0].video.bit_depth);
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, streams.p[0].video.chroma);
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, streams.p[1].video.chroma);
		DD_EXPECT_EQ_U64(t, 8, streams.p[1].video.bit_depth);
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, streams.p[2].video.chroma);
		DD_EXPECT(t, text(r, streams.p[2].video.profile).len != 0);
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, streams.p[3].video.chroma);
		DD_EXPECT(t, near(streams.p[3].video.frame_rate, 25.0));

		DD_EXPECT_EQ_U64(t, 48000, streams.p[4].audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, streams.p[4].audio.channels);
		DD_EXPECT_EQ_U64(t, 0, streams.p[4].audio.bits_per_sample);
		DD_EXPECT_EQ_U64(t, 44100, streams.p[5].audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, streams.p[5].audio.channels);
		DD_EXPECT_EQ_U64(t, 16, streams.p[6].audio.bits_per_sample);
		DD_EXPECT_EQ_U64(t, 16, streams.p[7].audio.bits_per_sample);
	}
	lft_end(t);
}

/* VP9's CodecPrivate: profile 1, 10 bits, 4:4:4. */
static dd_view_u8 vp9_features(void)
{
	return lft_u8s(12, 1, 1, 1, 2, 1, 31, 3, 1, 10, 4, 1, 3);
}

static void media_mkv_reads_vp9_s_codec_features_and_private_data_a_muxer_encoded(dd_test* t)
{
	dd_view_u8 features;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;
	size_t i;

	lft_begin(t);
	features = vp9_features();
	r = scan(t,
	         lft_cat(2, ebml_header_of("webm", 2, 1),
	                 segment(
						 lft_cat(2, info(nothing()),
	                             master(MKV_TRACKS,
	                                    lft_cat(4,
	                                            track(1, 1, "V_VP9",
	                                                  lft_cat(2, el(MKV_CODEC_PRIVATE, features),
	                                                          picture_size(320, 240, nothing()))),
	                                            track(2, 1, "V_VP9",
	                                                  lft_cat(3, el(MKV_CODEC_PRIVATE, lft_zlib_stored_block(features)),
	                                                          zlib_private(), picture_size(320, 240, nothing()))),
	                                            track(3, 1, "V_VP9",
	                                                  lft_cat(3, el(MKV_CODEC_PRIVATE, lft_from(features, 4)),
	                                                          stripped(3, lft_u8s(4, 1, 1, 1, 2)),
	                                                          picture_size(320, 240, nothing()))),
	                                            /* A private the scan cannot inflate is dropped, as FFmpeg drops it. */
	                                            track(4, 1, "V_VP9",
	                                                  lft_cat(3, el(MKV_CODEC_PRIVATE, lft_u8s(3, 9, 9, 9)),
	                                                          zlib_private(), picture_size(320, 240, nothing())))))))));

	DD_EXPECT(t, r->success != 0);
	DD_EXPECT_STR(t, "webm", text(r, r->brand));
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 4, streams.len);
	if (streams.len == 4)
	{
		for (i = 0; i < 3; ++i)
		{
			const lf_video_format* v = &streams.p[i].video;
			DD_EXPECT_STR(t, "Profile 1", text(r, v->profile));
			DD_EXPECT_EQ_U64(t, 10, v->bit_depth);
			DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV444, v->chroma);
		}
		DD_EXPECT_EQ_U64(t, 0, text(r, streams.p[3].video.profile).len);
	}
	lft_end(t);
}

static void media_mkv_inflates_codec_headers_within_the_scan_s_budget(dd_test* t)
{
	lft_buf tracks;
	lf_scan_limits limits;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;
	uint64_t n;
	size_t i;

	lft_begin(t);
	/* Eight tracks whose 12-byte features are compressed, read with room for three. */
	tracks = lft_builder();
	for (n = 1; n <= 8; ++n)
	{
		lft_put(&tracks, track(n, 1, "V_VP9",
		                       lft_cat(3, el(MKV_CODEC_PRIVATE, lft_zlib_stored_block(vp9_features())), zlib_private(),
		                               picture_size(320, 240, nothing()))));
	}

	limits = lf_scan_limits_default();
	limits.media_inflated_bytes = 40;
	r = scan_source(t,
	                lft_reader(
						lft_cat(2, ebml_header_of("webm", 2, 1),
	                            segment(lft_cat(2, info(nothing()), master(MKV_TRACKS, lft_buf_view(&tracks)))))),
	                LF_SCAN_INTENT_INDEX, limits);
	DD_EXPECT(t, r->success != 0);
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 8, streams.len);
	if (streams.len == 8)
	{
		for (i = 0; i < 8; ++i)
		{
			DD_EXPECT(t, (text(r, streams.p[i].video.profile).len == 0) == (i >= 3));
		}
	}
	lft_end(t);
}

/* The Cluster begins inside the first 64 KiB, but a large block of another track comes first, so reaching the block
   after it costs a read of its own. */
static dd_view_u8 file_with(dd_view_u8 tracks, dd_view_u8 block)
{
	return lft_cat(2, ebml_header(),
	               segment(lft_cat(3, info_lasting(1000.0),
	                               master(MKV_TRACKS,
	                                      lft_cat(2, tracks, track(9, 2, "A_FLAC", sound(44100, 2, nothing())))),
	                               cluster(lft_cat(2, simple_block(9, lft_zeros(100000)), block)))));
}

static void media_mkv_reads_a_first_block_only_for_a_codec_that_needs_it(dd_test* t)
{
	counted described;
	counted needed;
	counted encrypted;

	lft_begin(t);
	/* Every track described by its private data, or one a block would not help, and an AC-3 frame that lies past what
	   the scan has read: the Cluster is not read. */
	described = scan_counted(t, file_with(lft_cat(3,
	                                              track(1, 1, "V_VP9",
	                                                    lft_cat(2, el(MKV_CODEC_PRIVATE, lft_u8s(6, 4, 1, 0, 3, 1, 8)),
	                                                            picture_size(320, 240, nothing()))),
	                                              track(2, 1, "V_VP8", picture_size(320, 240, nothing())),
	                                              track(3, 2, "A_AC3", sound(48000, 2, nothing()))),
	                                      simple_block(3, hex(ac3_frame))));
	DD_EXPECT(t, described.result->success != 0);
	DD_EXPECT_EQ_U64(t, 1, described.reads);
	{
		const lf_media_stream_list streams = streams_of(described.result);
		if (streams.len == 4)
		{
			DD_EXPECT_EQ_U64(t, 2, streams.p[2].audio.channels);
		}
	}

	/* Motion JPEG keeps its sampling in its frames, so its first block is read: a read more, and no more of the frame
	   than its headers need. */
	needed = scan_counted(t, file_with(track(1, 1, "V_MJPEG", picture_size(320, 240, nothing())),
	                                   simple_block(1, lft_cat(2, hex(jpeg_frame), lft_zeros(1000000)))));
	DD_EXPECT(t, needed.result->success != 0);
	DD_EXPECT(t, needed.reads > described.reads);
	DD_EXPECT(t, needed.reads <= 3);
	DD_EXPECT(t, needed.bytes_read <= 3u * 64 * 1024);

	/* Encrypted frames cannot be read, so they are not. */
	encrypted = scan_counted(t, file_with(track(1, 1, "V_MJPEG",
	                                            lft_cat(2, picture_size(320, 240, nothing()),
	                                                    master(MKV_CONTENT_ENCODINGS,
	                                                           master(MKV_CONTENT_ENCODING,
	                                                                  el_uint(MKV_CONTENT_ENCODING_TYPE, 1))))),
	                                      simple_block(1, hex(jpeg_frame))));
	DD_EXPECT(t, encrypted.result->success != 0);
	DD_EXPECT_EQ_U64(t, 1, encrypted.reads);
	lft_end(t);
}

static void media_mkv_reads_what_only_a_first_block_says(dd_test* t)
{
	dd_view_u8 config;
	dd_view_u8 sps;
	dd_view_u8 ac3;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	/* The sequence parameter set of the avcC, as a block holds it after a four-byte length. */
	config = hex(avc_config);
	sps = lft_cat(2, lft_u8s(4, 0, 0, 0, 0x18), lft_cut(lft_from(config, 8), 24));
	ac3 = hex(ac3_frame);

	r = scan(t,
	         lft_cat(2, ebml_header(),
	                 segment(
						 lft_cat(3, info_lasting(1000.0),
	                             master(MKV_TRACKS,
	                                    lft_cat(6, track(1, 1, "V_MJPEG", picture_size(320, 240, nothing())),
	                                            track(2, 1, "V_VP9", picture_size(320, 240, nothing())),
	                                            track(3, 1, "V_MPEG4/ISO/AVC", picture_size(320, 240, nothing())),
	                                            track(4, 1, "V_MPEG2", picture_size(320, 240, nothing())),
	                                            track(5, 1, "V_VP8", nothing()),
	                                            /* A track whose muxer stripped the sync word from every frame. */
	                                            track(6, 2, "A_AC3",
	                                                  lft_cat(2, sound(48000, 2, nothing()),
	                                                          stripped(0, lft_u8s(2, 0x0B, 0x77)))))),
	                             cluster(lft_cat(6,
	                                             master(MKV_BLOCK_GROUP,
	                                                    lft_cat(2, el_uint(MKV_BLOCK_DURATION, 40),
	                                                            el(MKV_BLOCK, lft_cat(2, lft_u8s(4, 0x81, 0, 0, 0),
	                                                                                  hex(jpeg_frame))))),
	                                             simple_block(2, hex(vp9_frame)), simple_block(3, sps),
	                                             simple_block(4, hex(mpeg2_frame)), simple_block(5, hex(vp8_key_frame)),
	                                             simple_block(6, lft_from(ac3, 2))))))));

	DD_EXPECT(t, r->success != 0);
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 6, streams.len);
	if (streams.len == 6)
	{
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV422, streams.p[0].video.chroma);
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, streams.p[1].video.chroma);
		DD_EXPECT_STR(t, "Profile 0", text(r, streams.p[1].video.profile));
		DD_EXPECT_STR(t, "High", text(r, streams.p[2].video.profile));
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, streams.p[3].video.chroma);
		DD_EXPECT_EQ_U64(t, 320, streams.p[4].video.width);
		DD_EXPECT_EQ_U64(t, 240, streams.p[4].video.height);
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, streams.p[4].video.chroma);
		DD_EXPECT_EQ_U64(t, 6, streams.p[5].audio.channels);
		DD_EXPECT_STR(t, "ac3", text(r, streams.p[5].codec));
	}
	lft_end(t);
}

static void media_mkv_reads_the_first_frame_of_a_laced_block(dd_test* t)
{
	dd_view_u8 ac3;
	dd_view_u8 two;
	dd_view_u8 xiph_laced;
	dd_view_u8 ebml_laced;
	dd_view_u8 fixed_laced;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;
	size_t i;

	lft_begin(t);
	ac3 = hex(ac3_frame);
	two = lft_cat(2, ac3, ac3);

	/* Xiph lacing gives every size but the last in runs of 255; EBML lacing gives the first as a number and the rest as
	   differences; fixed lacing divides the block evenly. */
	xiph_laced = lft_cat(2, lft_u8s(2, 1, (int)ac3.len), two);
	ebml_laced = lft_cat(3, lft_u8s(3, 2, (int)(0x80 | ac3.len), 0xBF), two, ac3);
	fixed_laced = lft_cat(2, lft_u8s(1, 1), two);

	r = scan(t, lft_cat(2, ebml_header(),
	                    segment(lft_cat(3, info_lasting(1000.0),
	                                    master(MKV_TRACKS, lft_cat(3, track(1, 2, "A_AC3", sound(48000, 2, nothing())),
	                                                               track(2, 2, "A_AC3", sound(48000, 2, nothing())),
	                                                               track(3, 2, "A_AC3", sound(48000, 2, nothing())))),
	                                    cluster(lft_cat(3, simple_block_of(1, xiph_laced, 0x82),
	                                                    simple_block_of(2, ebml_laced, 0x86),
	                                                    simple_block_of(3, fixed_laced, 0x84)))))));

	DD_EXPECT(t, r->success != 0);
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 3, streams.len);
	for (i = 0; i < streams.len; ++i)
	{
		DD_EXPECT_EQ_U64(t, 6, streams.p[i].audio.channels);
	}
	lft_end(t);
}

static void media_mkv_locates_attached_pictures_without_reading_them(dd_test* t)
{
	dd_view_u8 big;
	dd_view_u8 file;
	counted c;
	const lf_media_scan_result* r;
	lf_embedded_image_list pictures;
	size_t i;

	lft_begin(t);
	big = lft_cat(2, hex(jpeg_frame), lft_fill(1000000, 0x55));
	file = lft_cat(2, ebml_header(),
	               segment(lft_cat(4, info_lasting(1000.0),
	                               master(MKV_TRACKS, track(1, 2, "A_FLAC", sound(44100, 2, nothing()))),
	                               master(MKV_ATTACHMENTS,
	                                      lft_cat(6, attached_file("cover.png", "image/png", big),
	                                              attached_file("Small_Cover.JPG", "IMAGE/JPEG", lft_fill(30, 1)),
	                                              attached_file("cover_land.webp", "image/webp", lft_fill(30, 2)),
	                                              attached_file_with("photo.jpg", "image/jpeg", lft_fill(30, 3),
	                                                                 "On the beach"),
	                                              attached_file("font.otf", "font/otf", lft_fill(30, 4)),
	                                              attached_file("empty.png", "image/png", nothing()))),
	                               cluster(simple_block(1, lft_zeros(10))))));

	c = scan_counted(t, file);
	r = c.result;
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT(t, c.bytes_read < 300000);
	DD_EXPECT_EQ_U64(t, 2, c.reads);
	pictures = pictures_of(r);
	DD_EXPECT_EQ_U64(t, 4, pictures.len);
	if (pictures.len == 4)
	{
		DD_EXPECT(t, pictures.p[0].location.offset == find(file, hex(jpeg_frame)) &&
		                 pictures.p[0].location.size == big.len);
		DD_EXPECT_STR(t, "image/png", text(r, pictures.p[0].mime_type));
		DD_EXPECT_EQ_I64(t, 3, pictures.p[0].type);
		DD_EXPECT_EQ_I64(t, 3, pictures.p[1].type);
		DD_EXPECT_STR(t, "IMAGE/JPEG", text(r, pictures.p[1].mime_type));
		DD_EXPECT_EQ_I64(t, 3, pictures.p[2].type);
		DD_EXPECT_EQ_I64(t, 0, pictures.p[3].type);

		/* The FileDescription, else the attachment's name. */
		DD_EXPECT_STR(t, "cover.png", text(r, pictures.p[0].description));
		DD_EXPECT_STR(t, "Small_Cover.JPG", text(r, pictures.p[1].description));
		DD_EXPECT_STR(t, "cover_land.webp", text(r, pictures.p[2].description));
		DD_EXPECT_STR(t, "On the beach", text(r, pictures.p[3].description));

		for (i = 0; i < pictures.len; ++i)
		{
			DD_EXPECT_EQ_U64(t, 0, pictures.p[i].data.len);
			DD_EXPECT(t, pictures.p[i].location.offset + pictures.p[i].location.size <= file.len);
		}
	}
	lft_end(t);
}

static void media_mkv_follows_seekheads_past_a_large_cluster_at_few_reads(dd_test* t)
{
	segment_builder s;
	lft_buf blocks;
	size_t head;
	size_t info_index;
	size_t tracks_index;
	size_t cues;
	size_t tags;
	size_t attachments;
	size_t second;
	seek_to first_entries[3];
	seek_to second_entries[3];
	dd_view_u8 file;
	counted c;
	const lf_media_scan_result* r;
	lf_media_tag_list found;
	lf_embedded_image_list pictures;
	uint32_t i;

	lft_begin(t);
	blocks = lft_builder();
	for (i = 0; i < 64; ++i)
	{
		lft_put(&blocks, simple_block(1, lft_fill(256 * 1024, i)));
	}

	segment_init(&s);
	head = segment_add_seek_head(&s);
	info_index = segment_add(&s, info(lft_cat(2, el_float(MKV_DURATION, 60000.0), el_str(MKV_MUXING_APP, "mux"))));
	tracks_index = segment_add(&s, master(MKV_TRACKS, track(1, 1, "V_MPEG4/ISO/AVC",
	                                                        lft_cat(2, el(MKV_CODEC_PRIVATE, hex(avc_config)),
	                                                                picture_size(320, 240, nothing())))));
	(void)segment_add(&s, cluster(lft_buf_view(&blocks)));
	cues = segment_add(&s, el(MKV_CUES, lft_zeros(100)));
	tags = segment_add(&s, master(MKV_TAGS, tag(nothing(), simple_tag("ARTIST", "At the end"))));
	attachments = segment_add(&s, master(MKV_ATTACHMENTS, attached_file("cover.jpg", "image/jpeg", hex(jpeg_frame))));
	second = segment_add_seek_head(&s);

	/* The first SeekHead knows only Info, Tracks and the second, which knows the rest. */
	first_entries[0] = seek_of(MKV_INFO, info_index);
	first_entries[1] = seek_of(MKV_TRACKS, tracks_index);
	first_entries[2] = seek_of(MKV_SEEK_HEAD, second);
	segment_point(&s, head, first_entries, 3);
	second_entries[0] = seek_of(MKV_CUES, cues);
	second_entries[1] = seek_of(MKV_TAGS, tags);
	second_entries[2] = seek_of(MKV_ATTACHMENTS, attachments);
	segment_point(&s, second, second_entries, 3);
	file = segment_build(&s, ebml_header(), false);
	DD_EXPECT(t, file.len > 16u * 1024 * 1024);

	c = scan_counted(t, file);
	r = c.result;
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT(t, c.reads <= 3);
	DD_EXPECT(t, c.bytes_read <= 3u * 64 * 1024);
	DD_EXPECT(t, near(r->duration, 60.0));
	DD_EXPECT_EQ_U64(t, 1, streams_of(r).len);
	found = tags_of(r);
	DD_EXPECT_EQ_U64(t, 2, found.len);
	if (found.len == 2)
	{
		DD_EXPECT(t, same_tag(r, &found.p[1], "ARTIST", "At the end"));
	}
	pictures = pictures_of(r);
	DD_EXPECT_EQ_U64(t, 1, pictures.len);
	if (pictures.len != 0)
	{
		DD_EXPECT_EQ_U64(t, find(file, hex(jpeg_frame)), pictures.p[0].location.offset);
	}
	lft_end(t);
}

static void media_mkv_reads_an_unknown_size_segment_and_cluster_among_void_and_crc_32_elements(dd_test* t)
{
	segment_builder s;
	dd_view_u8 crc;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;
	lf_media_tag_list tags;

	lft_begin(t);
	crc = el(MKV_CRC32, lft_u8s(4, 1, 2, 3, 4));
	segment_init(&s);
	(void)segment_add(&s, el(MKV_VOID, lft_zeros(7)));
	(void)segment_add(&s, master(MKV_INFO, lft_cat(4, crc, el_uint(MKV_TIMESTAMP_SCALE, 1000000),
	                                               el(MKV_VOID, lft_zeros(3)), el_float(MKV_DURATION, 3000.0))));
	(void)segment_add(&s,
	                  master(MKV_TRACKS,
	                         lft_cat(2, crc,
	                                 track(1, 1, "V_MJPEG",
	                                       lft_cat(2, picture_size(320, 240, nothing()), el(MKV_VOID, nothing()))))));
	(void)segment_add(&s, master(MKV_TAGS, lft_cat(2, crc, tag(nothing(), simple_tag("TITLE", "Unknown sizes")))));
	(void)segment_add(&s,
	                  el_unknown(MKV_CLUSTER, lft_cat(4, el_uint(MKV_CLUSTER_TIMESTAMP, 0), crc,
	                                                  el(MKV_VOID, lft_zeros(2)), simple_block(1, hex(jpeg_frame)))));
	(void)segment_add(&s, el_unknown(MKV_CLUSTER,
	                                 lft_cat(2, el_uint(MKV_CLUSTER_TIMESTAMP, 40), simple_block(1, lft_zeros(30)))));

	r = scan(t, segment_build(&s, ebml_header(), true));
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT(t, near(r->duration, 3.0));
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 1, streams.len);
	tags = tags_of(r);
	DD_EXPECT_EQ_U64(t, 1, tags.len);
	if (tags.len != 0)
	{
		DD_EXPECT(t, same_tag(r, &tags.p[0], "TITLE", "Unknown sizes"));
	}
	if (streams.len == 1)
	{
		DD_EXPECT_EQ_U64(t, 320, streams.p[0].video.width);
	}

	/* The Void before the Segment, too. */
	DD_EXPECT(t,
	          scan(t,
	               lft_cat(3, ebml_header(), el(MKV_VOID, lft_zeros(5)),
	                       segment(lft_cat(2, info(nothing()), master(MKV_TRACKS, track(1, 2, "A_OPUS", nothing()))))))
	                  ->success != 0);
	lft_end(t);
}

static void media_mkv_reads_the_first_block_of_a_cluster_of_unknown_size(dd_test* t)
{
	segment_builder s;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	segment_init(&s);
	(void)segment_add(&s, info_lasting(3000.0));
	(void)segment_add(&s, master(MKV_TRACKS, track(1, 1, "V_MJPEG", picture_size(320, 240, nothing()))));
	(void)segment_add(&s, el_unknown(MKV_CLUSTER,
	                                 lft_cat(3, el_uint(MKV_CLUSTER_TIMESTAMP, 0),
	                                         el(MKV_CRC32, lft_u8s(4, 1, 2, 3, 4)), simple_block(1, hex(jpeg_frame)))));
	r = scan(t, segment_build(&s, ebml_header(), true));
	DD_EXPECT(t, r->success != 0);
	streams = streams_of(r);
	if (streams.len == 1)
	{
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV422, streams.p[0].video.chroma);
	}
	lft_end(t);
}

static void media_mkv_files_a_series_tagged_by_level_under_show_season_and_episode(dd_test* t)
{
	const lf_media_scan_result* r;

	lft_begin(t);
	/* As mkvmerge and media servers tag an episode: the series at COLLECTION, the season at SEASON and the episode at
	   EPISODE. FFmpeg keys these under their TargetType and files them under nothing. */
	r = scan(t, lft_cat(2, ebml_header(),
	                    segment(lft_cat(3, info_lasting(1000.0),
	                                    master(MKV_TRACKS, track(1, 1, "V_VP8", picture_size(16, 16, nothing()))),
	                                    master(MKV_TAGS, lft_cat(3,
	                                                             tag(lft_cat(2, el_uint(MKV_TARGET_TYPE_VALUE, 70),
	                                                                         el_str(MKV_TARGET_TYPE, "COLLECTION")),
	                                                                 simple_tag("TITLE", "The Show")),
	                                                             tag(lft_cat(2, el_uint(MKV_TARGET_TYPE_VALUE, 60),
	                                                                         el_str(MKV_TARGET_TYPE, "SEASON")),
	                                                                 simple_tag("PART_NUMBER", "2")),
	                                                             tag(lft_cat(2, el_uint(MKV_TARGET_TYPE_VALUE, 50),
	                                                                         el_str(MKV_TARGET_TYPE, "EPISODE")),
	                                                                 simple_tag("PART_NUMBER", "7"))))))));

	DD_EXPECT(t, r->success != 0);
	DD_EXPECT_STR(t, "The Show", text(r, r->properties.show));
	DD_EXPECT_EQ_I64(t, 2, r->properties.season);
	DD_EXPECT_EQ_I64(t, 7, r->properties.episode);
	DD_EXPECT_EQ_I64(t, 0, r->properties.track);
	lft_end(t);
}

static void media_mkv_files_its_tags_under_the_properties_ffmpeg_gave_them(dd_test* t)
{
	const lf_media_scan_result* r;
	const lf_media_scan_result* german;
	const lf_properties_data* p;
	lf_media_text_list comments;
	lf_media_tag_list german_tags;

	lft_begin(t);
	/* tagged.mkv's tags, as Diffractor reads them, and an encoder named twice: MuxingApp is the one FFmpeg reports. */
	r = scan(
		t,
		lft_cat(2, ebml_header(),
	            segment(lft_cat(
					3,
					info(lft_cat(3, el_float(MKV_DURATION, 1000.0), el_str(MKV_MUXING_APP, "the muxer"),
	                             el_str(MKV_WRITING_APP, "the writer"))),
					master(MKV_TRACKS, track(1, 1, "V_VP8", picture_size(16, 16, nothing()))),
					master(MKV_TAGS,
	                       lft_cat(3,
	                               tag(nothing(),
	                                   lft_cat(6, simple_tag("TITLE", "Matroska Test Title"),
	                                           simple_tag("ARTIST", "Matroska Test Artist"),
	                                           simple_tag("GENRE", "TestGenre"),
	                                           simple_tag("COMMENT", "matroska test comment"),
	                                           simple_tag("RATING", "4"),
	                                           simple_tag("KEYWORDS", "alpha,beta"))),
	                               /* Album-level under its TargetType, and a track's own title, are not the recording's
	                                  title. */
	                               tag(el_str(MKV_TARGET_TYPE, "ALBUM"), simple_tag("TITLE", "The Album")),
	                               tag(el_uint(MKV_TAG_TRACK_UID, 11), simple_tag("TITLE", "The Track"))))))));

	DD_EXPECT(t, r->success != 0);
	p = &r->properties;
	DD_EXPECT_STR(t, "Matroska Test Title", text(r, p->title));
	DD_EXPECT_STR(t, "Matroska Test Artist", text(r, p->artist));
	DD_EXPECT_STR(t, "TestGenre", text(r, p->genre));
	DD_EXPECT_STR(t, "the muxer", text(r, p->encoder));
	DD_EXPECT(t, p->rating == 4);
	comments = lf_block_media_texts(&r->block, p->comments);
	DD_EXPECT_EQ_U64(t, 1, comments.len);
	if (comments.len != 0)
	{
		DD_EXPECT_STR(t, "matroska test comment", text(r, comments.p[0].text));
	}
	DD_EXPECT_EQ_U64(t, 2, lf_block_ref_list(&r->block, p->keywords).len);

	/* A title in a stated language is the title still, where FFmpeg keys it apart as "TITLE-ger". */
	german = scan(t,
	              lft_cat(2, ebml_header(),
	                      segment(lft_cat(3, info(nothing()), master(MKV_TRACKS, track(1, 2, "A_OPUS", nothing())),
	                                      master(MKV_TAGS,
	                                             tag(nothing(), simple_tag_with("TITLE", "Der Titel",
	                                                                            el_str(MKV_TAG_LANGUAGE, "ger"))))))));
	DD_EXPECT(t, german->success != 0);
	DD_EXPECT_STR(t, "Der Titel", text(german, german->properties.title));
	german_tags = tags_of(german);
	DD_EXPECT_EQ_U64(t, 1, german_tags.len);
	if (german_tags.len != 0)
	{
		DD_EXPECT(t, same_tag_in(german, &german_tags.p[0], "TITLE", "Der Titel", "ger"));
	}
	lft_end(t);
}

/* A file the scan refuses: an error, the format, and nothing else. */
static void check_refused(dd_test* t, dd_view_u8 file)
{
	const dd_arena_mark mark = dd_arena_save(lft_arena());
	const lf_media_scan_result* r = scan(t, file);
	DD_EXPECT(t, r->success == 0);
	DD_EXPECT(t, text(r, r->error.text).len != 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MATROSKA, r->format);
	DD_EXPECT_EQ_U64(t, 0, streams_of(r).len);
	dd_arena_restore(lft_arena(), mark);
}

static void media_mkv_refuses_what_it_cannot_read(dd_test* t)
{
	dd_view_u8 body;
	dd_view_u8 whole;

	lft_begin(t);
	body = segment(lft_cat(2, info(nothing()), master(MKV_TRACKS, track(1, 2, "A_OPUS", nothing()))));
	DD_EXPECT(t, scan(t, lft_cat(2, ebml_header(), body))->success != 0);

	/* An EBML or a Matroska version FFmpeg does not read, an EBML header of unknown size, and none at all. */
	check_refused(t, lft_cat(2, ebml_header_of("matroska", 2, 2), body));
	check_refused(t, lft_cat(2, ebml_header_of("matroska", 4, 1), body));
	check_refused(t, lft_cat(2, el_unknown(MKV_EBML, nothing()), body));
	check_refused(t, lft_cat(2, id_bytes(MKV_EBML), lft_zeros(20)));

	/* No Segment, and Segments without Info or Tracks. */
	check_refused(t, lft_cat(3, ebml_header(), el(MKV_CUES, lft_zeros(10)), body));
	check_refused(t, lft_cat(2, ebml_header(), segment(master(MKV_TRACKS, track(1, 2, "A_OPUS", nothing())))));
	check_refused(t, lft_cat(2, ebml_header(), segment(info(nothing()))));

	/* Tracks whose only entry is damaged, and Tracks that runs past the end of the file. */
	check_refused(t, lft_cat(2, ebml_header(),
	                         segment(lft_cat(2, info(nothing()), el(MKV_TRACKS, lft_u8s(4, 0xAE, 0x90, 1, 2))))));
	whole = lft_cat(2, ebml_header(), body);
	check_refused(t, lft_cut(whole, whole.len - 2));
	lft_end(t);
}

static void media_mkv_survives_files_cut_short(dd_test* t)
{
	sample s;
	const lf_media_scan_result* whole;
	size_t size;

	lft_begin(t);
	s = sample_file();
	whole = scan(t, s.file);
	DD_EXPECT(t, whole->success != 0);
	for (size = 16; whole->success != 0 && size < s.file.len; ++size)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const lf_media_scan_result* r = scan(t, lft_cut(s.file, size));

		check_sound(t, r, size);
		/* A file is read once Tracks is whole, keeping what lies before the cut. */
		DD_EXPECT(t, (r->success != 0) == (size >= s.tracks_end));
		if (r->success != 0)
		{
			DD_EXPECT(t, near(r->duration, whole->duration));
			check_sample_streams(t, r);
			DD_EXPECT(t, tags_in_order(r, whole));
			DD_EXPECT(t, pictures_in_order(r, whole));
		}
		dd_arena_restore(lft_arena(), mark);
	}
	lft_end(t);
}

static void media_mkv_survives_corrupted_sizes_and_ids(dd_test* t)
{
	static const uint32_t changes[] = {0x00, 0xFF, 0x80, 0x01, 0x40, 0x7F};
	sample s;
	size_t i;
	size_t c;
	size_t j;

	lft_begin(t);
	s = sample_file();
	for (i = 0; i < s.file.len; ++i)
	{
		for (c = 0; c < sizeof changes / sizeof changes[0]; ++c)
		{
			const dd_arena_mark mark = dd_arena_save(lft_arena());
			const uint32_t change = changes[c];
			const uint32_t value = change == 0x00 || change == 0xFF ? change : s.file.p[i] ^ change;
			check_sound(t, scan(t, lft_with_byte(s.file, i, value)), s.file.len);
			dd_arena_restore(lft_arena(), mark);
		}
	}

	/* Sizes that claim the whole of a 64-bit range. */
	for (i = 0; i + 8 <= s.file.len; i += 7)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const dd_slice_u8 damaged = lft_dup(s.file);
		if (damaged.p != NULL)
		{
			damaged.p[i] = 0x01;
			for (j = 1; j < 8; ++j)
			{
				damaged.p[i + j] = 0xFE;
			}
			check_sound(t, scan(t, lft_view(damaged)), damaged.len);
		}
		dd_arena_restore(lft_arena(), mark);
	}
	lft_end(t);
}

/* Whether a structure row of the key has a value beginning with the text. */
static bool has_row(const lf_media_scan_result* r, const char* key, const char* value_start)
{
	const lf_structure_row_list rows = structure_of(r);
	const size_t n = strlen(value_start);
	size_t i;
	for (i = 0; i < rows.len; ++i)
	{
		const dd_string value = text(r, rows.p[i].value);
		if (dd_string_eq(text(r, rows.p[i].key), str(key)) && value.len >= n &&
		    (n == 0 || memcmp(value.p, value_start, n) == 0))
		{
			return true;
		}
	}
	return false;
}

static void media_mkv_reports_its_structure_for_inspection(dd_test* t)
{
	sample s;
	const lf_media_scan_result* r;

	lft_begin(t);
	s = sample_file();
	r = lft_media(t, s.file, LF_SCAN_INTENT_INSPECT);
	DD_EXPECT(t, r->success != 0);

	DD_EXPECT(t, has_row(r, "Summary (7)", ""));
	DD_EXPECT(t, has_row(r, "DocType", "matroska, version 4, read version 2"));
	DD_EXPECT(t, has_row(r, "Segment elements (10)", ""));
	DD_EXPECT(t, has_row(r, "SeekHead", "offset 52, "));
	DD_EXPECT(t, has_row(r, "Void", ""));
	DD_EXPECT(t, has_row(r, "Info", ""));
	DD_EXPECT(t, has_row(r, "Cluster", ""));
	DD_EXPECT(t, has_row(r, "Cues", ""));
	DD_EXPECT(t, has_row(r, "Attachments", ""));
	DD_EXPECT(t, has_row(r, "Tracks (3)", ""));
	DD_EXPECT(t, has_row(r, "Track 1", "video, V_MPEG4/ISO/AVC, 320 x 240, ger"));
	DD_EXPECT(t, has_row(r, "Track 2", "audio, A_AAC, 48000 Hz, 2 channels, eng"));
	DD_EXPECT(t, has_row(r, "Track 3", "subtitle, S_TEXT/UTF8, fr-CA"));

	/* Index scans list nothing. */
	DD_EXPECT_EQ_U64(t, 0, structure_of(scan(t, s.file)).len);
	lft_end(t);
}

static void media_mkv_reads_webm(dd_test* t)
{
	const lf_media_scan_result* r;
	lf_media_stream_list streams;

	lft_begin(t);
	r = scan(t, lft_cat(2, ebml_header_of("webm", 2, 1),
	                    segment(lft_cat(
							2, info(lft_cat(2, el_float(MKV_DURATION, 2500.0), el_uint(MKV_TIMESTAMP_SCALE, 1000000))),
							master(MKV_TRACKS,
	                               lft_cat(2, track(1, 1, "V_VP8", picture_size(640, 360, el_uint(MKV_ALPHA_MODE, 1))),
	                                       track(2, 2, "A_OPUS",
	                                             lft_cat(2, el(MKV_CODEC_PRIVATE, hex(opus_head)),
	                                                     sound(48000, 2, nothing())))))))));

	DD_EXPECT(t, r->success != 0);
	DD_EXPECT_STR(t, "webm", text(r, r->brand));
	DD_EXPECT(t, near(r->duration, 2.5));
	DD_EXPECT(t, r->complete != 0);
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 2, streams.len);
	if (streams.len == 2)
	{
		DD_EXPECT_STR(t, "vp8", text(r, streams.p[0].codec));
		DD_EXPECT(t, streams.p[0].video.alpha != 0);
		DD_EXPECT_STR(t, "opus", text(r, streams.p[1].codec));
		DD_EXPECT_EQ_U64(t, 48000, streams.p[1].audio.sample_rate);
	}
	lft_end(t);
}

static void media_mkv_reads_a_stream_s_language(dd_test* t)
{
	static const char* const languages[] = {"eng", "ger", "", "fr-CA", "", "eng"};
	const lf_media_scan_result* r;
	lf_media_stream_list streams;
	size_t i;

	lft_begin(t);
	/* Matroska's default is English; LanguageBCP47 replaces Language; "und", either way, names none. */
	r = scan(t,
	         lft_cat(2, ebml_header(),
	                 segment(lft_cat(2, info(nothing()),
	                                 master(MKV_TRACKS, lft_cat(6, track(1, 2, "A_OPUS", nothing()),
	                                                            track(2, 2, "A_OPUS", el_str(MKV_LANGUAGE, "ger")),
	                                                            track(3, 2, "A_OPUS", el_str(MKV_LANGUAGE, "und")),
	                                                            track(4, 0x11, "S_TEXT/UTF8",
	                                                                  lft_cat(2, el_str(MKV_LANGUAGE, "fre"),
	                                                                          el_str(MKV_LANGUAGE_BCP47, "fr-CA"))),
	                                                            track(5, 0x11, "S_TEXT/UTF8",
	                                                                  lft_cat(2, el_str(MKV_LANGUAGE, "fre"),
	                                                                          el_str(MKV_LANGUAGE_BCP47, "und"))),
	                                                            track(6, 2, "A_OPUS", el_str(MKV_LANGUAGE, ""))))))));

	DD_EXPECT(t, r->success != 0);
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 6, streams.len);
	for (i = 0; i < streams.len && i < 6; ++i)
	{
		DD_EXPECT_STR(t, languages[i], text(r, streams.p[i].language));
	}
	lft_end(t);
}

static void media_mkv_reads_a_timestampscale_other_than_a_millisecond(dd_test* t)
{
	const lf_media_scan_result* r;

	lft_begin(t);
	r = scan(t, lft_cat(2, ebml_header(),
	                    segment(lft_cat(2,
	                                    master(MKV_INFO, lft_cat(2, el_float(MKV_DURATION, 90000.0),
	                                                             el_uint(MKV_TIMESTAMP_SCALE, 100000))),
	                                    master(MKV_TRACKS, track(1, 2, "A_FLAC", sound(96000, 2, nothing())))))));
	DD_EXPECT(t, r->success != 0);
	DD_EXPECT(t, near(r->duration, 9.0));
	lft_end(t);
}

static void media_mkv_bounds_what_a_crafted_file_makes_it_hold(dd_test* t)
{
	lft_buf entries;
	lft_buf names;
	lft_buf empty_tags;
	dd_view_u8 nested;
	const lf_media_scan_result* r;
	lf_media_stream_list streams;
	lf_media_tag_list tags;
	size_t stream_tag_count = 0;
	size_t deepest = 0;
	size_t i;
	uint64_t n;

	lft_begin(t);
	/* Tracks past the thousand FFmpeg would open, all sharing one UID that a Tag of many names targets. */
	entries = lft_builder();
	for (n = 1; n <= 1500; ++n)
	{
		lft_put(&entries, master(MKV_TRACK_ENTRY, lft_cat(4, el_uint(MKV_TRACK_NUMBER, n), el_uint(MKV_TRACK_UID, 7),
		                                                  el_uint(MKV_TRACK_TYPE, 2), el_str(MKV_CODEC_ID, "A_OPUS"))));
	}
	names = lft_builder();
	for (i = 0; i < 5000; ++i)
	{
		char name[16];
		(void)snprintf(name, sizeof name, "NAME%" PRIu64, (uint64_t)i);
		lft_put(&names, simple_tag(name, "value"));
	}

	/* SimpleTags nested forty deep, and twenty thousand Tags that hold nothing. */
	nested = simple_tag("DEEP", "bottom");
	for (i = 0; i < 40; ++i)
	{
		nested = simple_tag_with("DEEP", "level", nested);
	}
	empty_tags = lft_builder();
	for (i = 0; i < 20000; ++i)
	{
		lft_put(&empty_tags, lft_u8s(3, 0x73, 0x73, 0x80));
	}

	r = scan(t,
	         lft_cat(2, ebml_header(),
	                 segment(lft_cat(4, info(nothing()), master(MKV_TRACKS, lft_buf_view(&entries)),
	                                 master(MKV_TAGS, lft_cat(3, tag(nothing(), nested),
	                                                          tag(el_uint(MKV_TAG_TRACK_UID, 7), lft_buf_view(&names)),
	                                                          tag(nothing(), lft_buf_view(&names)))),
	                                 el(MKV_TAGS, lft_buf_view(&empty_tags))))));

	DD_EXPECT(t, r->success != 0);
	streams = streams_of(r);
	DD_EXPECT_EQ_U64(t, 1000, streams.len);
	for (i = 0; i < streams.len; ++i)
	{
		stream_tag_count += lf_block_media_tags(&r->block, streams.p[i].tags).len;
	}
	DD_EXPECT(t, stream_tag_count <= 4096);
	tags = tags_of(r);
	DD_EXPECT(t, tags.len <= 4096);

	/* The nesting is followed sixteen deep. */
	for (i = 0; i < tags.len; ++i)
	{
		const dd_string key = text(r, tags.p[i].key);
		size_t slashes = 0;
		size_t k;
		for (k = 0; k < key.len; ++k)
		{
			slashes += key.p[k] == '/' ? 1u : 0u;
		}
		deepest = slashes > deepest ? slashes : deepest;
	}
	DD_EXPECT_EQ_U64(t, 15, deepest);
	lft_end(t);
}

static const dd_test_case media_mkv_cases[] = {
	{"media_mkv_reads_a_video_and_an_audio_track", media_mkv_reads_a_video_and_an_audio_track},
	{"media_mkv_reads_a_video_and_an_audio_track_s_codec_headers",
     media_mkv_reads_a_video_and_an_audio_track_s_codec_headers},
	{"media_mkv_reads_the_sample_file_whole", media_mkv_reads_the_sample_file_whole},
	{"media_mkv_names_the_codecs_of_every_codecid", media_mkv_names_the_codecs_of_every_codecid},
	{"media_mkv_reads_pcm_and_lossless_sample_formats", media_mkv_reads_pcm_and_lossless_sample_formats},
	{"media_mkv_reads_the_rate_that_plays_and_matroska_s_defaults",
     media_mkv_reads_the_rate_that_plays_and_matroska_s_defaults},
	{"media_mkv_reads_colour_display_shape_flags_and_turn", media_mkv_reads_colour_display_shape_flags_and_turn},
	{"media_mkv_reads_vfw_and_acm_tracks_through_their_windows_structures",
     media_mkv_reads_vfw_and_acm_tracks_through_their_windows_structures},
	{"media_mkv_reads_codec_headers_from_private_data", media_mkv_reads_codec_headers_from_private_data},
	{"media_mkv_reads_vp9_s_codec_features_and_private_data_a_muxer_encoded",
     media_mkv_reads_vp9_s_codec_features_and_private_data_a_muxer_encoded},
	{"media_mkv_inflates_codec_headers_within_the_scan_s_budget",
     media_mkv_inflates_codec_headers_within_the_scan_s_budget},
	{"media_mkv_reads_a_first_block_only_for_a_codec_that_needs_it",
     media_mkv_reads_a_first_block_only_for_a_codec_that_needs_it},
	{"media_mkv_reads_what_only_a_first_block_says", media_mkv_reads_what_only_a_first_block_says},
	{"media_mkv_reads_the_first_frame_of_a_laced_block", media_mkv_reads_the_first_frame_of_a_laced_block},
	{"media_mkv_locates_attached_pictures_without_reading_them",
     media_mkv_locates_attached_pictures_without_reading_them},
	{"media_mkv_follows_seekheads_past_a_large_cluster_at_few_reads",
     media_mkv_follows_seekheads_past_a_large_cluster_at_few_reads},
	{"media_mkv_reads_an_unknown_size_segment_and_cluster_among_void_and_crc_32_elements",
     media_mkv_reads_an_unknown_size_segment_and_cluster_among_void_and_crc_32_elements},
	{"media_mkv_reads_the_first_block_of_a_cluster_of_unknown_size",
     media_mkv_reads_the_first_block_of_a_cluster_of_unknown_size},
	{"media_mkv_files_a_series_tagged_by_level_under_show_season_and_episode",
     media_mkv_files_a_series_tagged_by_level_under_show_season_and_episode},
	{"media_mkv_files_its_tags_under_the_properties_ffmpeg_gave_them",
     media_mkv_files_its_tags_under_the_properties_ffmpeg_gave_them},
	{"media_mkv_refuses_what_it_cannot_read", media_mkv_refuses_what_it_cannot_read},
	{"media_mkv_survives_files_cut_short", media_mkv_survives_files_cut_short},
	{"media_mkv_survives_corrupted_sizes_and_ids", media_mkv_survives_corrupted_sizes_and_ids},
	{"media_mkv_reports_its_structure_for_inspection", media_mkv_reports_its_structure_for_inspection},
	{"media_mkv_reads_webm", media_mkv_reads_webm},
	{"media_mkv_reads_a_stream_s_language", media_mkv_reads_a_stream_s_language},
	{"media_mkv_reads_a_timestampscale_other_than_a_millisecond",
     media_mkv_reads_a_timestampscale_other_than_a_millisecond},
	{"media_mkv_bounds_what_a_crafted_file_makes_it_hold", media_mkv_bounds_what_a_crafted_file_makes_it_hold},
};

const dd_test_suite lf_media_mkv_suite = {"media_mkv", media_mkv_cases,
                                          sizeof media_mkv_cases / sizeof media_mkv_cases[0]};
