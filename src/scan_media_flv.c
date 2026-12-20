// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Scanning FLV files: onMetaData's values as tags, and what they say of the file and its streams; the first
// audio and video tags' codecs, with the sequence headers of AVC and AAC and of the codecs enhanced RTMP adds, and the
// picture headers of Flash's own video codecs; and the duration, from onMetaData or else the last tag's timestamp. The
// streams are the ones whose tags are seen, since the header's flags can be wrong, and tags are read from the start
// only until both are known or a bound is reached. The packet is onXMPData's, as the writer reads it.

#include "bmff_internal.h"
#include "flv_internal.h"
#include "media_internal.h"
#include "scan_internal.h"
#include "write_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* How far the tags are read for the streams' codecs, onMetaData aside. */
enum
{
	LF_FLV_MAX_SCAN_BYTES = ((uint64_t)256 * 1024),
	LF_FLV_MAX_SCAN_TAGS = 512,
	/* How many tags are stepped back over from the end for a timestamp, past script tags at time zero. */
	LF_FLV_MAX_TAIL_TAGS = 64,
	/* The most of a tag read for a codec configuration, and what is read first of an enhanced tag: its header, and
	   enough of a frame for the codecs whose frames state the picture. */
	LF_FLV_MAX_CONFIG = ((uint64_t)64 * 1024),
	LF_FLV_ENHANCED_HEAD = 1024u,
	/* The longest script string taken for a tag. */
	LF_FLV_MAX_TEXT = ((uint64_t)64 * 1024)
};

/* Enhanced RTMP's packet types, of video and of audio. */
enum
{
	LF_FLV_SEQUENCE_START = 0u,
	LF_FLV_CODED_FRAMES = 1u,
	LF_FLV_CODED_FRAMES_X = 3u,
	LF_FLV_VIDEO_METADATA = 4u,
	LF_FLV_VIDEO_MULTITRACK = 6u,
	LF_FLV_AUDIO_MULTICHANNEL = 4u,
	LF_FLV_AUDIO_MULTITRACK = 5u,
	LF_FLV_MOD_EX = 7u,
	/* A multitrack tag's first nibble: one track, or several each with its size. */
	LF_FLV_ONE_TRACK = 0u,
	/* A video tag's frame type for a command or information frame, which holds no picture. */
	LF_FLV_COMMAND_FRAME = 5u
};

/* Enhanced RTMP names its codecs by their ISO base media sample entries. */
enum
{
	LF_FLV_AVC1 = 0x61766331u, /* avc1 */
	LF_FLV_HVC1 = 0x68766331u, /* hvc1 */
	LF_FLV_AV01 = 0x61763031u, /* av01 */
	LF_FLV_VP09 = 0x76703039u, /* vp09 */
	LF_FLV_VP08 = 0x76703038u, /* vp08 */
	LF_FLV_VVC1 = 0x76766331u, /* vvc1 */
	LF_FLV_MP4A = 0x6D703461u, /* mp4a */
	LF_FLV_OPUS = 0x4F707573u, /* Opus */
	LF_FLV_MP3 = 0x2E6D7033u,  /* .mp3 */
	LF_FLV_FLAC = 0x664C6143u, /* fLaC */
	LF_FLV_AC3 = 0x61632D33u,  /* ac-3 */
	LF_FLV_EC3 = 0x65632D33u   /* ec-3 */
};

/* What onMetaData says of the file and its streams. */
typedef struct flv_metadata
{
	double duration;
	double width;
	double height;
	double frame_rate;
	double video_data_rate;
	double audio_data_rate;
	double sample_rate;
	bool has_stereo;
	bool stereo;
} flv_metadata;

typedef struct flv_track
{
	bool has_index;
	size_t index;
	bool done;
} flv_track;

/* The state of one scan: the file, the draft, and what the tags have shown so far. */
typedef struct flv_scan
{
	lf_file* file;
	lf_media_draft* out;
	dd_arena* arena;
	bool inspect;
	uint64_t first;
	flv_track audio;
	flv_track video;
	bool metadata_read;
	flv_metadata metadata;
} flv_scan;

/* What comes before an enhanced tag's body: the packet type, past any ModEx data; the FourCC; and for a multitrack tag
   the first track's id, and its size when the tag holds several. */
typedef struct flv_enhanced
{
	uint32_t packet_type;
	uint32_t codec;
	uint64_t track;
	dd_view_u8 body;
} flv_enhanced;

static uint64_t flv_min_u64(uint64_t a, uint64_t b)
{
	return a < b ? a : b;
}

static dd_status flv_fail(lf_media_draft* out, dd_status status, const char* text)
{
	out->error_status = status;
	out->error_text = dd_string_cstr(text);
	return status;
}

static dd_status flv_scan_failed(lf_media_context* context, dd_status status)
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
	return flv_fail(context->out, status, text);
}

static dd_string flv_id_text(dd_arena* arena, const char* prefix, uint64_t number)
{
	uint8_t buf[64];
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
	lf_string_buf_add(&b, dd_string_cstr(prefix));
	lf_string_buf_add_u64(&b, number);
	return dd_arena_string(arena, lf_string_buf_text(&b));
}

static double flv_double_of_bits(uint64_t bits)
{
	double v;
	memcpy(&v, &bits, sizeof v);
	return v;
}

/* The bytes of a string as a text, up to the first NUL. */
static dd_string flv_text_of(dd_arena* arena, dd_view_u8 bytes)
{
	return lf_text_from_unknown(arena, bytes);
}

/* ---- Codecs as the tags name them
   --------------------------------------------------------------------------------- */

/* FLV's video codec ids, by the name FFmpeg gives them; "" when libfiles does not know the id. */
static const char* flv_video_codec(uint32_t id)
{
	switch (id)
	{
	case 2: return "flv1";
	case 3: return "flashsv";
	case 4: return "vp6f";
	case 5: return "vp6a";
	case 6: return "flashsv2";
	case 7: return "h264";
	/* What FFmpeg reads beyond the specification: H.263 itself, MPEG-4 Part 2, and HEVC as Chinese streaming services
	   carried it before enhanced RTMP. */
	case 8: return "h263";
	case 9: return "mpeg4";
	case 12: return "hevc";
	default: return "";
	}
}

static const char* flv_video_codec_fourcc(uint32_t id)
{
	switch (id)
	{
	case LF_FLV_AVC1: return "h264";
	case LF_FLV_HVC1: return "hevc";
	case LF_FLV_AV01: return "av1";
	case LF_FLV_VP09: return "vp9";
	case LF_FLV_VP08: return "vp8";
	case LF_FLV_VVC1: return "vvc";
	default: return "";
	}
}

static const char* flv_audio_codec_fourcc(uint32_t id)
{
	switch (id)
	{
	case LF_FLV_MP4A: return "aac";
	case LF_FLV_OPUS: return "opus";
	case LF_FLV_MP3: return "mp3";
	case LF_FLV_FLAC: return "flac";
	case LF_FLV_AC3: return "ac3";
	case LF_FLV_EC3: return "eac3";
	default: return "";
	}
}

/* ---- Picture sizes
   ------------------------------------------------------------------------------------------------ */

/* Sorenson Spark's picture header, which every frame starts with: a 17-bit start code, a version, a temporal reference,
   and the picture size - one of five fixed sizes, or one stated in 8 or 16 bits a side. */
static bool flv_sorenson_size(dd_view_u8 frame, lf_video_header* out)
{
	lf_bit_reader b;
	uint32_t width = 0;
	uint32_t height = 0;

	b.data = frame;
	b.position = 0;
	b.overrun = false;

	if (lf_bits_u(&b, 17) != 1 || lf_bits_u(&b, 5) > 1)
	{
		return false;
	}
	lf_bits_skip(&b, 8);

	switch (lf_bits_u(&b, 3))
	{
	case 0:
		width = lf_bits_u(&b, 8);
		height = lf_bits_u(&b, 8);
		break;
	case 1:
		width = lf_bits_u(&b, 16);
		height = lf_bits_u(&b, 16);
		break;
	case 2:
		width = 352;
		height = 288;
		break;
	case 3:
		width = 176;
		height = 144;
		break;
	case 4:
		width = 128;
		height = 96;
		break;
	case 5:
		width = 320;
		height = 240;
		break;
	case 6:
		width = 160;
		height = 120;
		break;
	default: return false;
	}

	if (b.overrun || width == 0 || height == 0)
	{
		return false;
	}

	out->width = width;
	out->height = height;
	return true;
}

/* A Screen Video packet starts with its block and image sizes, 4 and 12 bits each. */
static bool flv_screen_size(dd_view_u8 packet, lf_video_header* out)
{
	uint32_t width;
	uint32_t height;

	if (packet.len < 4)
	{
		return false;
	}

	width = (uint32_t)((packet.p[0] & 0x0F) << 8 | packet.p[1]);
	height = (uint32_t)((packet.p[2] & 0x0F) << 8 | packet.p[3]);
	if (width == 0 || height == 0)
	{
		return false;
	}

	out->width = width;
	out->height = height;
	return true;
}

/* A VP6 key frame's header gives the picture in macroblocks; FLV's adjustment byte, before the frame, takes what is not
   shown off the right and the bottom. */
static bool flv_vp6_size(dd_view_u8 frame, uint8_t adjustment, lf_video_header* out)
{
	size_t at;
	uint8_t rows;
	uint8_t columns;
	uint32_t width;
	uint32_t height;
	uint32_t crop_width;
	uint32_t crop_height;

	if (frame.len < 2 || (frame.p[0] & 0x80) != 0 || frame.p[1] >> 3 > 8)
	{
		return false;
	}

	/* Two bytes of coefficient offset come first when the frame separates its coefficients, or carries no filter
	   header. */
	at = (frame.p[0] & 1) != 0 || (frame.p[1] & 0x06) == 0 ? 4 : 2;
	if (frame.len < at + 2)
	{
		return false;
	}

	rows = frame.p[at];
	columns = frame.p[at + 1];
	if (rows == 0 || columns == 0)
	{
		return false;
	}

	width = 16u * columns;
	height = 16u * rows;
	crop_width = (uint32_t)(adjustment >> 4);
	crop_height = adjustment & 0x0Fu;
	if (crop_width >= width || crop_height >= height)
	{
		return false;
	}

	out->width = width - crop_width;
	out->height = height - crop_height;
	return true;
}

/* ---- The rows of the structure listing
   ---------------------------------------------------------------------------- */

static void flv_tag_row(flv_scan* s, const lf_flv_tag* t, dd_string key, dd_string what)
{
	uint8_t buf[256];
	lf_string_buf b;
	lf_row_draft* row;

	if (!s->inspect)
	{
		return;
	}

	b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
	if (what.len != 0)
	{
		lf_string_buf_add(&b, what);
		lf_string_buf_add(&b, (dd_string)DD_STR(", "));
	}
	lf_string_buf_add(&b, (dd_string)DD_STR("offset "));
	lf_string_buf_add_u64(&b, t->start);
	lf_string_buf_add(&b, (dd_string)DD_STR(", "));
	lf_string_buf_add_u64(&b, t->data_size);
	lf_string_buf_add(&b, (dd_string)DD_STR(" bytes, at "));
	lf_string_buf_add_u64(&b, t->timestamp);
	lf_string_buf_add(&b, (dd_string)DD_STR(" ms"));

	row = lf_rows_add(s->arena, &s->out->structure, key, lf_string_buf_text(&b));
	if (row == NULL)
	{
		return;
	}
	row->depth = 1;
	row->id = flv_id_text(s->arena, "flv.tag.", t->start);
}

static void flv_header_rows(flv_scan* s)
{
	lf_rows_draft* rows = &s->out->structure;
	dd_arena* arena = s->arena;
	const uint8_t flags = lf_file_u8(s->file, 4);
	const uint8_t version = lf_file_u8(s->file, 3);
	uint8_t declared_buf[32];
	uint8_t version_buf[16];
	uint8_t size_buf[32];
	lf_string_buf declared = lf_string_buf_make(lf_slice_u8_make(declared_buf, sizeof declared_buf));
	lf_string_buf version_text = lf_string_buf_make(lf_slice_u8_make(version_buf, sizeof version_buf));
	lf_string_buf size = lf_string_buf_make(lf_slice_u8_make(size_buf, sizeof size_buf));

	if (flags & LF_FLV_HAS_AUDIO)
	{
		lf_string_buf_add(&declared, (dd_string)DD_STR("audio"));
	}
	if (flags & LF_FLV_HAS_VIDEO)
	{
		if (declared.len == 0)
		{
			lf_string_buf_add(&declared, (dd_string)DD_STR("video"));
		}
		else
		{
			lf_string_buf_add(&declared, (dd_string)DD_STR(", video"));
		}
	}

	lf_string_buf_add_u64(&version_text, version);
	lf_string_buf_add_u64(&size, s->first - 4);
	lf_string_buf_add(&size, (dd_string)DD_STR(" bytes"));

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Header"), (dd_string)DD_STR("flv.header"), true);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Version"), lf_string_buf_text(&version_text),
	                      dd_string_make(NULL, 0), dd_string_make(NULL, 0));
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Streams declared"),
	                      declared.len == 0 ? (dd_string)DD_STR("none") : lf_string_buf_text(&declared),
	                      dd_string_make(NULL, 0), dd_string_make(NULL, 0));
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Header size"), lf_string_buf_text(&size),
	                      dd_string_make(NULL, 0), dd_string_make(NULL, 0));
	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Tags"), (dd_string)DD_STR("flv.tags"), true);
}

/* ---- Tracks and streams
   ------------------------------------------------------------------------------------------- */

/* The stream a track is, created with its kind and number the first time a tag of the track is seen. Its pointer is
   valid until the next stream is added. */
static lf_media_stream_draft* flv_stream(flv_scan* s, flv_track* t, uint32_t kind, uint64_t id, bool* created)
{
	*created = !t->has_index;
	if (*created)
	{
		lf_media_stream_draft* st = lf_media_stream_push(s->arena, s->out);
		if (st == NULL)
		{
			return NULL;
		}
		t->has_index = true;
		t->index = s->out->stream_count - 1;
		st->kind = kind;
		st->id = id;
	}
	return &s->out->streams[t->index];
}

/* The enhanced header of a tag's data, as the packet type, the codec and the track. False when the data is not that. */
static bool flv_read_enhanced(dd_view_u8 data, uint32_t multitrack, flv_enhanced* out)
{
	size_t p = 1;
	uint32_t type;
	uint32_t tracks = LF_FLV_ONE_TRACK;
	bool many;
	size_t size;
	uint32_t i;

	memset(out, 0, sizeof *out);
	if (data.len == 0)
	{
		return false;
	}
	type = data.p[0] & 0x0Fu;

	for (i = 0; type == LF_FLV_MOD_EX; ++i)
	{
		if (i == 8 || p >= data.len)
		{
			return false;
		}

		size = (size_t)data.p[p++] + 1u;

		if (size == 256)
		{
			if (data.len - p < 2)
			{
				return false;
			}
			size = (size_t)lf_load_be16(data.p + p) + 1u;
			p += 2;
		}

		if (data.len - p < size + 1)
		{
			return false;
		}
		p += size;
		type = data.p[p++] & 0x0Fu;
	}

	many = type == multitrack;
	if (many)
	{
		if (p >= data.len)
		{
			return false;
		}
		tracks = data.p[p] & 0xF0u;
		type = data.p[p++] & 0x0Fu;
	}

	if (data.len - p < 4)
	{
		return false;
	}
	out->codec = lf_load_be32(data.p + p);
	p += 4;

	size = data.len - p;

	if (many)
	{
		if (p >= data.len)
		{
			return false;
		}
		out->track = data.p[p++];

		if (tracks != LF_FLV_ONE_TRACK)
		{
			size_t track_size;
			if (data.len - p < 3)
			{
				return false;
			}
			track_size = (size_t)data.p[p] << 16 | (size_t)data.p[p + 1] << 8 | data.p[p + 2];
			p += 3;
			size = data.len - p < track_size ? data.len - p : track_size;
		}
		else
		{
			size = data.len - p;
		}
	}

	out->packet_type = type;
	out->body = lf_view_u8_sub(data, p, size);
	return true;
}

/* ---- Audio
   -------------------------------------------------------------------------------------------------------- */

static void flv_enhanced_audio(flv_scan* s, const lf_flv_tag* t)
{
	lf_file* f = s->file;
	dd_arena* arena = s->arena;
	flv_enhanced e;
	dd_view_u8 data;
	lf_media_stream_draft* st;
	bool created = false;
	bool framed;
	lf_audio_header h;
	bool found = false;

	data = lf_file_copy(f, lf_flv_tag_data(t), (size_t)flv_min_u64(t->data_size, LF_FLV_ENHANCED_HEAD), arena);
	if (!lf_file_ok(f))
	{
		return;
	}
	if (!flv_read_enhanced(data, LF_FLV_AUDIO_MULTITRACK, &e))
	{
		return;
	}

	if (e.packet_type == LF_FLV_SEQUENCE_START && t->data_size > data.len)
	{
		data = lf_file_copy(f, lf_flv_tag_data(t), (size_t)flv_min_u64(t->data_size, LF_FLV_MAX_CONFIG), arena);
		if (!lf_file_ok(f))
		{
			return;
		}
		if (!flv_read_enhanced(data, LF_FLV_AUDIO_MULTITRACK, &e))
		{
			return;
		}
	}

	st = flv_stream(s, &s->audio, LF_MEDIA_STREAM_KIND_AUDIO, e.track, &created);
	if (st == NULL)
	{
		return;
	}

	if (created)
	{
		uint8_t box[32];
		size_t n = lf_media_box_type_text(e.codec, lf_slice_u8_make(box, sizeof box));
		st->codec = dd_string_cstr(flv_audio_codec_fourcc(e.codec));
		st->codec_tag = dd_arena_string(arena, dd_string_make(box, n));
		flv_tag_row(s, t, (dd_string)DD_STR("Audio"), st->codec.len == 0 ? st->codec_tag : st->codec);
	}

	if (t->filtered || st->codec.len == 0)
	{
		s->audio.done = true;
		return;
	}

	/* A count of channels, ahead of the configuration. */
	if (e.packet_type == LF_FLV_AUDIO_MULTICHANNEL)
	{
		if (e.body.len >= 2 && e.body.p[1] != 0)
		{
			st->audio.channels = e.body.p[1];
		}
		return;
	}

	/* MP3, AC-3 and E-AC-3 are described by their frames; the others by their sequence start. */
	framed = dd_string_eq(st->codec, (dd_string)DD_STR("mp3")) || dd_string_eq(st->codec, (dd_string)DD_STR("ac3")) ||
	         dd_string_eq(st->codec, (dd_string)DD_STR("eac3"));
	memset(&h, 0, sizeof h);

	if (e.packet_type == LF_FLV_SEQUENCE_START && !framed)
	{
		if (dd_string_eq(st->codec, (dd_string)DD_STR("aac")))
		{
			found = lf_parse_aac_config(e.body, arena, &h);
		}
		else if (dd_string_eq(st->codec, (dd_string)DD_STR("opus")))
		{
			uint32_t pre_skip = 0;
			found = lf_parse_opus_head(e.body, arena, &h, &pre_skip);
		}
		else if (dd_string_eq(st->codec, (dd_string)DD_STR("flac")))
		{
			/* STREAMINFO, after the "fLaC" marker and its block header when the tag keeps them. */
			dd_view_u8 info = e.body;
			uint64_t samples = 0;
			if (lf_starts_with(info, (dd_string)DD_STR("fLaC")) && info.len >= 8)
			{
				info = lf_view_u8_from(info, 8);
			}
			found = info.len >= 34 && lf_parse_flac_streaminfo(lf_view_u8_sub(info, 0, 34), arena, &h, &samples);
		}

		s->audio.done = true;
	}
	else if (e.packet_type == LF_FLV_CODED_FRAMES && framed && e.body.len != 0)
	{
		const char* codec = NULL;
		if (dd_string_eq(st->codec, (dd_string)DD_STR("mp3")))
		{
			found = e.body.len >= 4 && lf_parse_mpeg_audio_header(lf_load_be32(e.body.p), arena, &h, &codec);
		}
		else
		{
			found = lf_parse_ac3_frame(e.body, arena, &h, &codec);
		}

		s->audio.done = found;
	}

	if (found)
	{
		lf_apply_audio_header(&h, &st->audio);
	}
}

static void flv_audio(flv_scan* s, const lf_flv_tag* t)
{
	lf_file* f = s->file;
	dd_arena* arena = s->arena;
	dd_view_u8 data;
	uint8_t flags;
	uint32_t format;
	bool created = false;
	lf_media_stream_draft* st;

	if (s->audio.done || t->data_size == 0)
	{
		return;
	}

	/* The flags, and enough after them for an MPEG audio frame header or AAC's packet type. */
	data = lf_file_copy(f, lf_flv_tag_data(t), (size_t)flv_min_u64(t->data_size, 16), arena);
	if (!lf_file_ok(f) || data.len == 0)
	{
		return;
	}

	flags = data.p[0];
	format = flags >> 4u;

	if (format == 9)
	{
		flv_enhanced_audio(s, t);
		return;
	}

	st = flv_stream(s, &s->audio, LF_MEDIA_STREAM_KIND_AUDIO, 0, &created);
	if (st == NULL)
	{
		return;
	}

	if (created)
	{
		static const uint32_t rates[4] = {5512, 11025, 22050, 44100};
		char name[16];

		(void)snprintf(name, sizeof name, "%" PRIu32, format);
		st->codec_tag = dd_arena_string(arena, dd_string_cstr(name));
		st->audio.sample_rate = rates[flags >> 2 & 3];
		st->audio.channels = (flags & 1) != 0 ? 2 : 1;

		switch (format)
		{
		case 0: /* in the byte order of the machine that wrote it, where 3 is little-endian */
		case 3:
			st->codec = dd_string_cstr("pcm");
			st->audio.bits_per_sample = (flags & 2) != 0 ? 16 : 8;
			break;
		case 1: st->codec = dd_string_cstr("adpcm_swf"); break;
		case 2: st->codec = dd_string_cstr("mp3"); break;
		case 14:
			st->codec = dd_string_cstr("mp3");
			st->audio.sample_rate = 8000;
			break;
		case 4:
			st->codec = dd_string_cstr("nellymoser");
			st->audio.sample_rate = 16000;
			st->audio.channels = 1;
			break;
		case 5:
			st->codec = dd_string_cstr("nellymoser");
			st->audio.sample_rate = 8000;
			st->audio.channels = 1;
			break;
		case 6: st->codec = dd_string_cstr("nellymoser"); break;
		case 7:
			st->codec = dd_string_cstr("alaw");
			st->audio.sample_rate = 8000;
			break;
		case 8:
			st->codec = dd_string_cstr("mulaw");
			st->audio.sample_rate = 8000;
			break;
		case 10: st->codec = dd_string_cstr("aac"); break;
		case 11:
			st->codec = dd_string_cstr("speex");
			st->audio.sample_rate = 16000;
			st->audio.channels = 1;
			break;
		default: break;
		}

		if (st->codec.len == 0)
		{
			uint8_t what[32];
			lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(what, sizeof what));
			lf_string_buf_add(&b, (dd_string)DD_STR("format "));
			lf_string_buf_add_u64(&b, format);
			flv_tag_row(s, t, (dd_string)DD_STR("Audio"), lf_string_buf_text(&b));
		}
		else
		{
			flv_tag_row(s, t, (dd_string)DD_STR("Audio"), st->codec);
		}
	}

	if (t->filtered)
	{
		s->audio.done = true;
		return;
	}

	if (format == 10)
	{
		/* Raw frames until the sequence header, AACPacketType 0, gives the AudioSpecificConfig. */
		lf_audio_header h;
		dd_view_u8 config;

		if (data.len < 2 || data.p[1] != 0)
		{
			return;
		}

		config = lf_file_copy(f, lf_flv_tag_data(t) + 2, (size_t)flv_min_u64(t->data_size - 2, LF_FLV_MAX_CONFIG),
		                      arena);
		memset(&h, 0, sizeof h);
		if (lf_parse_aac_config(config, arena, &h))
		{
			lf_apply_audio_header(&h, &st->audio);
		}
	}
	else if ((format == 2 || format == 14) && data.len >= 5)
	{
		lf_audio_header h;
		const char* codec = NULL;

		memset(&h, 0, sizeof h);
		if (lf_parse_mpeg_audio_header(lf_load_be32(data.p + 1), arena, &h, &codec))
		{
			lf_apply_audio_header(&h, &st->audio);
		}
	}

	s->audio.done = true;
}

/* ---- Video
   -------------------------------------------------------------------------------------------------------- */

/* Gives the video stream the codec's fixed chroma and depth, where its codec fixes them and the header gave none. */
static void flv_fixed_format(lf_media_stream_draft* st, dd_arena* arena)
{
	lf_video_header fixed;
	const char* codec = (const char*)dd_arena_string(arena, st->codec).p;

	lf_video_header_reset(&fixed);
	if (st->video.chroma == LF_CHROMA_FORMAT_UNKNOWN && codec != NULL && lf_fixed_video_format(codec, &fixed))
	{
		lf_apply_video_header(&fixed, &st->video);
	}
}

static void flv_enhanced_video(flv_scan* s, const lf_flv_tag* t)
{
	lf_file* f = s->file;
	dd_arena* arena = s->arena;
	flv_enhanced e;
	dd_view_u8 data;
	lf_media_stream_draft* st;
	lf_video_header h;
	bool created = false;
	bool found = false;

	data = lf_file_copy(f, lf_flv_tag_data(t), (size_t)flv_min_u64(t->data_size, LF_FLV_ENHANCED_HEAD), arena);
	if (!lf_file_ok(f))
	{
		return;
	}
	if (!flv_read_enhanced(data, LF_FLV_VIDEO_MULTITRACK, &e))
	{
		return;
	}

	if (e.packet_type == LF_FLV_SEQUENCE_START && t->data_size > data.len)
	{
		data = lf_file_copy(f, lf_flv_tag_data(t), (size_t)flv_min_u64(t->data_size, LF_FLV_MAX_CONFIG), arena);
		if (!lf_file_ok(f))
		{
			return;
		}
		if (!flv_read_enhanced(data, LF_FLV_VIDEO_MULTITRACK, &e))
		{
			return;
		}
	}

	if (e.packet_type == LF_FLV_VIDEO_METADATA)
	{
		return;
	}

	st = flv_stream(s, &s->video, LF_MEDIA_STREAM_KIND_VIDEO, e.track, &created);
	if (st == NULL)
	{
		return;
	}

	if (created)
	{
		uint8_t box[32];
		size_t n = lf_media_box_type_text(e.codec, lf_slice_u8_make(box, sizeof box));
		st->codec = dd_string_cstr(flv_video_codec_fourcc(e.codec));
		st->codec_tag = dd_arena_string(arena, dd_string_make(box, n));
		flv_tag_row(s, t, (dd_string)DD_STR("Video"), st->codec.len == 0 ? st->codec_tag : st->codec);
	}

	if (t->filtered || st->codec.len == 0)
	{
		s->video.done = true;
		return;
	}

	lf_video_header_reset(&h);

	if (e.packet_type == LF_FLV_SEQUENCE_START)
	{
		if (dd_string_eq(st->codec, (dd_string)DD_STR("h264")))
		{
			found = lf_parse_avc_config(e.body, arena, &h);
		}
		else if (dd_string_eq(st->codec, (dd_string)DD_STR("hevc")))
		{
			found = lf_parse_hevc_config(e.body, arena, &h);
		}
		else if (dd_string_eq(st->codec, (dd_string)DD_STR("av1")))
		{
			found = lf_parse_av1_config(e.body, arena, &h);
		}
		else if (dd_string_eq(st->codec, (dd_string)DD_STR("vp9")) || dd_string_eq(st->codec, (dd_string)DD_STR("vp8")))
		{
			/* A vpcC box's payload: its version and flags, then the record. */
			if (e.body.len >= 4 && e.body.p[0] == 1)
			{
				found = lf_parse_vp_config(lf_view_u8_from(e.body, 4), arena, &h);
			}
		}

		s->video.done = true;
	}
	else if ((e.packet_type == LF_FLV_CODED_FRAMES || e.packet_type == LF_FLV_CODED_FRAMES_X) && e.body.len != 0)
	{
		/* A key frame states the picture of the codecs that need no sequence header, and an AV1 one carries its
		   sequence header among its OBUs. */
		if (dd_string_eq(st->codec, (dd_string)DD_STR("vp9")))
		{
			found = lf_parse_vp9_frame(e.body, arena, &h);
		}
		else if (dd_string_eq(st->codec, (dd_string)DD_STR("vp8")))
		{
			found = lf_parse_vp8_frame(e.body, arena, &h);
		}
		else if (dd_string_eq(st->codec, (dd_string)DD_STR("av1")))
		{
			found = lf_parse_av1_sequence(e.body, arena, &h);
		}
		if (found)
		{
			s->video.done = true;
		}
	}

	if (found)
	{
		lf_apply_video_header(&h, &st->video);
	}
	flv_fixed_format(st, arena);
}

static void flv_video(flv_scan* s, const lf_flv_tag* t)
{
	lf_file* f = s->file;
	dd_arena* arena = s->arena;
	uint8_t first;
	bool enhanced;
	uint32_t codec;
	bool created = false;
	lf_media_stream_draft* st;
	lf_video_header h;
	bool found = false;

	if (s->video.done || t->data_size == 0)
	{
		return;
	}

	first = lf_file_u8(f, lf_flv_tag_data(t));
	if (!lf_file_ok(f))
	{
		return;
	}

	enhanced = (first & 0x80) != 0;
	if (((first >> 4) & 7u) == LF_FLV_COMMAND_FRAME && enhanced)
	{
		return;
	}
	if ((first >> 4) == LF_FLV_COMMAND_FRAME && !enhanced)
	{
		return;
	}

	if (enhanced)
	{
		flv_enhanced_video(s, t);
		return;
	}

	codec = first & 0x0Fu;
	st = flv_stream(s, &s->video, LF_MEDIA_STREAM_KIND_VIDEO, 0, &created);
	if (st == NULL)
	{
		return;
	}

	if (created)
	{
		char name[16];

		st->codec = dd_string_cstr(flv_video_codec(codec));
		(void)snprintf(name, sizeof name, "%" PRIu32, codec);
		st->codec_tag = dd_arena_string(arena, dd_string_cstr(name));
		/* The codec id says so: VP6 with an alpha channel. */
		if (codec == 5)
		{
			st->video.alpha = true;
		}

		if (st->codec.len == 0)
		{
			uint8_t what[32];
			lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(what, sizeof what));
			lf_string_buf_add(&b, (dd_string)DD_STR("codec "));
			lf_string_buf_add_u64(&b, codec);
			flv_tag_row(s, t, (dd_string)DD_STR("Video"), lf_string_buf_text(&b));
		}
		else
		{
			flv_tag_row(s, t, (dd_string)DD_STR("Video"), st->codec);
		}
	}

	if (t->filtered || st->codec.len == 0)
	{
		s->video.done = true;
		return;
	}

	lf_video_header_reset(&h);

	if (codec == 7 || codec == 9 || codec == 12)
	{
		/* The packet type, 0 for the sequence header, and a composition time come before the configuration. */
		dd_view_u8 head = lf_file_copy(f, lf_flv_tag_data(t), (size_t)flv_min_u64(t->data_size, 5), arena);
		dd_view_u8 config;

		if (head.len < 5 || head.p[1] != 0)
		{
			return;
		}

		config = lf_file_copy(f, lf_flv_tag_data(t) + 5, (size_t)flv_min_u64(t->data_size - 5, LF_FLV_MAX_CONFIG),
		                      arena);
		if (codec == 7)
		{
			found = lf_parse_avc_config(config, arena, &h);
		}
		else if (codec == 12)
		{
			found = lf_parse_hevc_config(config, arena, &h);
		}
		else
		{
			found = lf_parse_mpeg4_video(config, arena, &h);
		}

		/* A sequence header that cannot be read is not followed by a better one. */
		s->video.done = true;
	}
	else
	{
		dd_view_u8 head = lf_file_copy(f, lf_flv_tag_data(t), (size_t)flv_min_u64(t->data_size, 32), arena);
		dd_view_u8 packet;

		if (head.len == 0)
		{
			return;
		}
		packet = lf_view_u8_from(head, 1);

		if (codec == 2)
		{
			found = flv_sorenson_size(packet, &h);
		}
		else if (codec == 3 || codec == 6)
		{
			found = flv_screen_size(packet, &h);
		}
		else if (codec == 4 && packet.len >= 2)
		{
			found = flv_vp6_size(lf_view_u8_from(packet, 1), packet.p[0], &h);
		}
		else if (codec == 5 && packet.len >= 5)
		{
			found = flv_vp6_size(lf_view_u8_from(packet, 4), packet.p[0], &h);
		}
		else
		{
			found = true;
		}

		s->video.done = found;
	}

	if (found)
	{
		lf_apply_video_header(&h, &st->video);
	}
	flv_fixed_format(st, arena);
}

/* ---- Script data
   -------------------------------------------------------------------------------------------------- */

/* The timestamp of the last tag, found from the size field that ends the file; a tag at time zero - onMetaData written
   again at the end - is stepped back over. */
static uint32_t flv_last_timestamp(flv_scan* s)
{
	lf_file* f = s->file;
	uint64_t end = f->size;
	uint32_t i;

	for (i = 0; i < LF_FLV_MAX_TAIL_TAGS; ++i)
	{
		uint64_t previous;
		uint64_t start;
		uint32_t data_size;
		uint32_t timestamp;
		dd_view_u8 h;

		if (end - s->first < LF_FLV_TAG_HEADER + 4)
		{
			return 0;
		}

		previous = lf_file_be32(f, end - 4);
		if (!lf_file_ok(f))
		{
			return 0;
		}
		if (previous < LF_FLV_TAG_HEADER || previous > end - 4 - s->first)
		{
			return 0;
		}

		start = end - 4 - previous;
		h = lf_file_view(f, start, LF_FLV_TAG_HEADER);
		if (h.len < LF_FLV_TAG_HEADER)
		{
			return 0;
		}

		data_size = (uint32_t)h.p[1] << 16 | (uint32_t)h.p[2] << 8 | h.p[3];
		timestamp = (uint32_t)h.p[7] << 24 | (uint32_t)h.p[4] << 16 | (uint32_t)h.p[5] << 8 | h.p[6];

		if (previous != (uint64_t)data_size + LF_FLV_TAG_HEADER)
		{
			return 0;
		}
		if (timestamp != 0)
		{
			return timestamp;
		}
		end = start;
	}

	return 0;
}

/* onMetaData's data rates are in kilobits of 1024 bits, as FFmpeg reads and writes them. */
static uint64_t flv_data_rate(double kilobits)
{
	return kilobits > 0 && kilobits < 1e9 ? (uint64_t)llround(kilobits * 1024) : 0;
}

/* A date as onMetaData states it: milliseconds since 1970 in UTC, and a time zone the specification reserves and FFmpeg
   ignores, as this does. */
static dd_string flv_date_text(flv_scan* s, uint64_t at)
{
	const double milliseconds = flv_double_of_bits(lf_file_be64(s->file, at));
	lf_date d;
	char text[48];
	dd_string none = {NULL, 0};

	if (!isfinite(milliseconds) || fabs(milliseconds) > 3e17)
	{
		return none;
	}

	memset(&d, 0, sizeof d);
	lf_utc_date_from_seconds((int64_t)floor(milliseconds / 1000), &d);
	if (!lf_date_valid(&d))
	{
		return none;
	}

	(void)snprintf(text, sizeof text,
	               "%04" PRId32 "-%02" PRId32 "-%02" PRId32 "T%02" PRId32 ":%02" PRId32 ":%02" PRId32 "Z", d.year,
	               d.month, d.day, d.hour, d.minute, d.second);
	return dd_arena_string(s->arena, dd_string_cstr(text));
}

static void flv_remember(flv_metadata* m, dd_string key, double n)
{
	if (dd_string_eq(key, (dd_string)DD_STR("duration")))
	{
		m->duration = n;
	}
	else if (dd_string_eq(key, (dd_string)DD_STR("width")))
	{
		m->width = n;
	}
	else if (dd_string_eq(key, (dd_string)DD_STR("height")))
	{
		m->height = n;
	}
	else if (dd_string_eq(key, (dd_string)DD_STR("framerate")))
	{
		m->frame_rate = n;
	}
	else if (dd_string_eq(key, (dd_string)DD_STR("videodatarate")))
	{
		m->video_data_rate = n;
	}
	else if (dd_string_eq(key, (dd_string)DD_STR("audiodatarate")))
	{
		m->audio_data_rate = n;
	}
	else if (dd_string_eq(key, (dd_string)DD_STR("audiosamplerate")))
	{
		m->sample_rate = n;
	}
	else if (dd_string_eq(key, (dd_string)DD_STR("stereo")))
	{
		m->has_stereo = true;
		m->stereo = n != 0;
	}
}

/* One of onMetaData's own values, as a tag. What nests in its objects and arrays - the keyframe index, track
   descriptions - describes the media rather than the recording. */
static void flv_metadata_value(void* ctx, const lf_amf_value* v)
{
	flv_scan* s = (flv_scan*)ctx;
	dd_arena* arena = s->arena;
	lf_file* f = s->file;
	dd_string key;
	dd_string text = {NULL, 0};

	if (v->depth != 1 || v->in_array)
	{
		return;
	}

	key = flv_text_of(arena, dd_string_bytes(v->key));
	if (key.len == 0)
	{
		return;
	}

	switch (v->type)
	{
	case LF_AMF_NUMBER:
	{
		const double n = flv_double_of_bits(lf_file_be64(f, v->at));
		if (!isfinite(n))
		{
			return;
		}

		flv_remember(&s->metadata, key, n);
		text = lf_number_text(arena, n, false);
		break;
	}
	case LF_AMF_BOOLEAN:
	{
		const bool b = lf_file_u8(f, v->at) != 0;
		if (dd_string_eq(key, (dd_string)DD_STR("stereo")))
		{
			s->metadata.has_stereo = true;
			s->metadata.stereo = b;
		}
		text = b ? (dd_string)DD_STR("true") : (dd_string)DD_STR("false");
		break;
	}
	case LF_AMF_STRING:
	case LF_AMF_LONG_STRING:
		if (v->length > LF_FLV_MAX_TEXT)
		{
			return;
		}
		text = flv_text_of(arena, lf_file_copy(f, v->at, (size_t)v->length, arena));
		break;
	case LF_AMF_DATE: text = flv_date_text(s, v->at); break;
	default: return;
	}

	lf_add_tag(s->out, arena, LF_TAG_FAMILY_FLV, key, text, dd_string_make(NULL, 0));
}

/* Returns true for the onMetaData that is read, which the scan's bound does not count. */
static bool flv_script(flv_scan* s, const lf_flv_tag* t)
{
	dd_arena* arena = s->arena;
	uint64_t after = 0;
	dd_string name = lf_flv_script_name(s->file, t, arena, &after);

	if (s->inspect)
	{
		const dd_string shown = flv_text_of(arena, dd_string_bytes(name));
		flv_tag_row(s, t, shown.len == 0 ? (dd_string)DD_STR("Script data") : shown, (dd_string)DD_STR("script data"));
	}

	if (!dd_string_eq(name, (dd_string)DD_STR("onMetaData")) || s->metadata_read)
	{
		return false;
	}

	s->metadata_read = true;
	{
		lf_amf_walker walker;
		uint64_t end;
		walker.file = s->file;
		walker.end = lf_flv_tag_data(t) + t->data_size;
		walker.arena = arena;
		walker.on_value = flv_metadata_value;
		walker.ctx = s;
		(void)lf_amf_value_end(&walker, after, dd_string_make(NULL, 0), &end);
	}
	return true;
}

/* ---- The scan
   ----------------------------------------------------------------------------------------------------- */

/* onMetaData fills what the tags did not say. Its frame rate is the container's, which a player follows ahead of the
   codec's; its size is the encoder's word, behind the codec header's. */
static void flv_finish(flv_scan* s)
{
	const flv_metadata* m = &s->metadata;
	lf_media_draft* out = s->out;

	if (s->video.has_index)
	{
		lf_media_stream_draft* v = &out->streams[s->video.index];
		const uint64_t rate = flv_data_rate(m->video_data_rate);

		if ((v->video.width == 0 || v->video.height == 0) && m->width >= 1 && m->height >= 1 &&
		    m->width <= LF_MAX_IMAGE_DIMENSION && m->height <= LF_MAX_IMAGE_DIMENSION)
		{
			v->video.width = (uint32_t)m->width;
			v->video.height = (uint32_t)m->height;
		}

		if (m->frame_rate > 0 && m->frame_rate < 10000)
		{
			v->video.frame_rate = m->frame_rate;
		}
		if (rate != 0)
		{
			v->bit_rate = rate;
		}
	}

	if (s->audio.has_index)
	{
		lf_media_stream_draft* a = &out->streams[s->audio.index];
		const uint64_t rate = flv_data_rate(m->audio_data_rate);

		if (a->audio.sample_rate == 0 && m->sample_rate >= 1 && m->sample_rate <= 1e6)
		{
			a->audio.sample_rate = (uint32_t)m->sample_rate;
		}
		if (a->audio.channels == 0 && m->has_stereo)
		{
			a->audio.channels = m->stereo ? 2 : 1;
		}
		if (rate != 0)
		{
			a->bit_rate = rate;
		}
	}

	if (m->duration > 0)
	{
		out->duration = m->duration;
	}
	else
	{
		out->duration = flv_last_timestamp(s) / 1000.0;
	}
}

/* The tags from the first, and the header's rows, then the bounded walk over them. Returns DD_MALFORMED, with the
   draft's text, for a file too short to be FLV. */
static dd_status flv_read(flv_scan* s)
{
	lf_file* f = s->file;
	dd_error error;
	dd_status status;
	uint64_t pos;
	uint64_t scanned = 0;
	uint32_t n;

	memset(&error, 0, sizeof error);
	status = lf_flv_first_tag(f, &s->first, &error);
	if (status != DD_OK)
	{
		if (!lf_file_ok(f))
		{
			return f->failed;
		}
		s->out->error_status = status;
		s->out->error_text = dd_arena_string(s->arena, dd_string_cstr(error.text));
		return status;
	}

	if (s->inspect)
	{
		flv_header_rows(s);
	}

	pos = s->first;
	for (n = 0; n < LF_FLV_MAX_SCAN_TAGS && scanned <= LF_FLV_MAX_SCAN_BYTES; ++n)
	{
		lf_flv_tag t;
		bool counted = true;

		if (!lf_flv_read_tag(f, pos, &t) || !lf_file_ok(f))
		{
			break;
		}

		if (t.type == LF_FLV_SCRIPT_TAG)
		{
			counted = !flv_script(s, &t);
		}
		else if (t.type == LF_FLV_AUDIO_TAG)
		{
			flv_audio(s, &t);
		}
		else if (t.type == LF_FLV_VIDEO_TAG)
		{
			flv_video(s, &t);
		}

		if (counted)
		{
			scanned += lf_flv_tag_end(&t) - t.start;
		}
		if (s->audio.done && s->video.done)
		{
			break;
		}
		pos = lf_flv_tag_end(&t);
	}

	flv_finish(s);
	if (s->inspect)
	{
		lf_rows_finish_sections(s->arena, &s->out->structure);
	}
	return lf_file_ok(f) ? DD_OK : f->failed;
}

dd_status lf_scan_flv_media(lf_media_context* context)
{
	lf_file* f = context->file;
	lf_media_draft* out = context->out;
	dd_arena* arena = context->arena;
	flv_scan s;
	lf_packet_reading packet;
	lf_optional_mark mark;
	dd_status status;

	memset(&s, 0, sizeof s);
	s.file = f;
	s.out = out;
	s.arena = arena;
	s.inspect = context->intent == LF_SCAN_INTENT_INSPECT;

	out->brand = (dd_string)DD_STR("FLV");

	/* The packet the writer reads and would replace, read first while the start of the file is at hand. A file the
	   packet reader cannot read leaves no packet, and the failures it leaves are set back, as the scan goes on. */
	mark = lf_optional_begin(f, arena);
	memset(&packet, 0, sizeof packet);
	lf_read_flv_packet(f, arena, &packet);
	out->xmp = lf_optional_discard(f, arena, mark) ? lf_view_u8_make(NULL, 0) : packet.packet;

	status = flv_read(&s);
	if (status != DD_OK)
	{
		return flv_scan_failed(context, status);
	}
	if (arena->failed)
	{
		return flv_scan_failed(context, DD_LIMIT);
	}
	return DD_OK;
}
