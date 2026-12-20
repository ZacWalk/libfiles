// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the MPEG transport and program stream scanners share: PES packet headers and their 33-bit timestamps,
// the stream types and descriptors both name codecs by, reading each elementary stream's own header from its first
// bytes - with the camera metadata an AVCHD camcorder keeps in its H.264 stream - and the duration as FFmpeg estimates
// it from the first and last timestamps. Defined in mpeg_parse.c; the scanners that use them are scan_media_ts.c and
// scan_media_ps.c.

#ifndef LF_MEDIA_MPEG_INTERNAL_H
#define LF_MEDIA_MPEG_INTERNAL_H

#include "lf_base.h"
#include "media_internal.h"
#include "write_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Timestamps count a 90 kHz clock in 33 bits; a PCR or an MPEG-2 SCR adds a 27 MHz extension. */
enum
{
	LF_MPEG_TICKS_PER_SECOND = UINT64_C(90000)
};
static const uint64_t LF_MPEG_TIMESTAMP_WRAP = UINT64_C(8589934592); /* 2 to the 33 */

/* What a scan reads from the start of a stream to find its streams' headers, and from its end to find their last
   timestamps. */
enum
{
	LF_MPEG_HEAD_BYTES = (UINT64_C(8) * 1024u * 1024u),
	LF_MPEG_TAIL_BYTES = (UINT64_C(8) * 1024u * 1024u)
};
/* The tail is read backwards in growing steps, ending at these distances from the end, until every audio and video
   stream has a last timestamp. */
static const uint64_t lf_mpeg_tail_steps[4] = {UINT64_C(256) * 1024u, UINT64_C(1024) * 1024u,
                                               UINT64_C(4) * 1024u * 1024u, LF_MPEG_TAIL_BYTES};

/* A 33-bit timestamp from the five bytes a PES header or an MPEG-1 pack header keeps it in. The marker bits are not
   checked: FFmpeg reads a timestamp whatever they hold. */
static inline uint64_t lf_mpeg_read_timestamp(const uint8_t* p)
{
	return (uint64_t)(p[0] >> 1 & 7) << 30 | (uint64_t)p[1] << 22 | (uint64_t)(p[2] >> 1) << 15 | (uint64_t)p[3] << 7 |
	       (uint64_t)(p[4] >> 1);
}

/* The CRC-32 of MPEG-2 systems' sections: 0 over a whole section, its own CRC included, when the section is intact. */
uint32_t lf_mpeg_crc32(dd_view_u8 bytes);

/* The status a scan that stopped reports, with its text: the file's failure stands over the scan's own status. The
   transport and program stream scanners end the same way. */
dd_status lf_mpeg_scan_failed(lf_media_context* context, dd_status status);

/* ---- PES packets
   ------------------------------------------------------------------------------------------------------ */

typedef struct lf_pes_header
{
	uint8_t stream_id;
	/* The bytes after the length field; 0 when a transport stream leaves a video packet's open. */
	uint16_t packet_length;
	/* The bytes from the start code to the payload. */
	size_t size;
	bool has_pts;
	uint64_t pts;
	bool has_dts;
	uint64_t dts;
	/* PES extension 2's stream_id_extension, which EVOB's VC-1 and Blu-ray's TrueHD streams use. */
	bool has_extended_stream_id;
	uint8_t extended_stream_id;
} lf_pes_header;

typedef enum lf_pes_read
{
	LF_PES_READ_OK,
	/* More bytes are needed to read the header. */
	LF_PES_READ_SHORT_DATA,
	/* Not a PES header. */
	LF_PES_READ_INVALID,
} lf_pes_read;

/* Reads a PES header from its start code. MPEG-1's form, without the 0x80 marker, is read too when mpeg1 allows it, as
   an MPEG-1 system stream writes it. */
lf_pes_read lf_read_pes_header(dd_view_u8 data, bool mpeg1, lf_pes_header* out);

/* ---- Codecs as stream types and descriptors name them
   ------------------------------------------------------------------- */

/* How an elementary stream's own header is read. */
typedef enum lf_es_syntax
{
	/* Nothing to read: subtitles, data, or a codec libfiles reads no header of. */
	LF_ES_SYNTAX_NONE,
	/* MPEG-1 or MPEG-2 video: a sequence extension after the sequence header makes it MPEG-2. */
	LF_ES_SYNTAX_MPEG_VIDEO,
	LF_ES_SYNTAX_H264,
	LF_ES_SYNTAX_HEVC,
	LF_ES_SYNTAX_MPEG4_VIDEO,
	LF_ES_SYNTAX_VC1,
	/* Program stream video the stream map does not name: its first start codes decide. */
	LF_ES_SYNTAX_VIDEO,
	LF_ES_SYNTAX_MPEG_AUDIO,
	LF_ES_SYNTAX_ADTS,
	LF_ES_SYNTAX_LATM,
	/* AC-3 or E-AC-3: the frame decides. */
	LF_ES_SYNTAX_AC3,
	LF_ES_SYNTAX_DTS,
	/* Blu-ray LPCM: a four-byte header begins every PES payload. */
	LF_ES_SYNTAX_LPCM_BLURAY,
	/* DVD LPCM: a three-byte header after private stream 1's own. */
	LF_ES_SYNTAX_LPCM_DVD,
} lf_es_syntax;

/* An elementary stream's type: its kind, and its codec - a static name, empty when libfiles does not know the codec -
   and how its header is read. */
typedef struct lf_es_type
{
	uint32_t kind;
	const char* codec;
	lf_es_syntax syntax;
} lf_es_type;

static inline bool lf_es_type_known(const lf_es_type* type)
{
	return type->codec != NULL && type->codec[0] != 0;
}

static inline uint32_t lf_mpeg_registration(const char* s)
{
	return (uint32_t)(uint8_t)s[0] << 24 | (uint32_t)(uint8_t)s[1] << 16 | (uint32_t)(uint8_t)s[2] << 8 |
	       (uint32_t)(uint8_t)s[3];
}

/* A PMT's or program stream map's stream_type. A program registered as Blu-ray's ("HDMV" or "HDPR") gives 0x80 to 0x86
   and a few others their Blu-ray meaning. */
lf_es_type lf_es_type_from_stream_type(uint8_t stream_type, uint32_t program_registration);

/* A stream as its type names it: its kind and codec, and for a codec whose bitstream fixes them its chroma and
   depth. */
void lf_apply_es_type(const lf_es_type* type, lf_media_stream_draft* stream);

/* An elementary stream's descriptors, as a PMT or a program stream map lists them. */
typedef struct lf_es_descriptors
{
	/* The language a supplementary audio descriptor names, else a subtitling or teletext descriptor, else the first ISO
	   639 code other than "und". */
	dd_string language;
	/* The format identifier of a registration descriptor, 0 when there is none. */
	uint32_t registration;
	/* The codec a DVB descriptor names, for stream type 0x06. */
	lf_es_type described;
	/* The codec the registration names, for a stream type that names none. */
	lf_es_type registered;
	bool audio_description;
	/* An Opus stream's channels, from its DVB extension descriptor; 0 when not stated. */
	uint32_t opus_channels;
} lf_es_descriptors;

/* Reads a descriptor loop into out; its language is in arena. */
void lf_read_es_descriptors(dd_view_u8 loop, dd_arena* arena, lf_es_descriptors* out);

/* The format identifier of the first registration descriptor in a descriptor loop, 0 when none. */
uint32_t lf_find_registration(dd_view_u8 loop);

/* "registration HDMV, language eng" for the structure rows, in arena. */
dd_string lf_describe_descriptors(dd_view_u8 loop, dd_arena* arena);

/* ---- Elementary stream headers
   ---------------------------------------------------------------------------------------- */

/* Reads an elementary stream's own header - an SPS, a sequence header, a frame header - from the stream's first bytes,
   gathered across PES packets from the start of one. At most a bounded window of the stream is kept: a header not found
   in it is looked for in what follows. The window is held in arena, as lf_byte_list. */
typedef struct lf_es_probe
{
	lf_es_syntax syntax;
	/* Also read the AVCHD camera metadata, from the SEI of the stream's first access unit. */
	bool camera;
	bool done;
	/* Whether the window still begins where a PES payload began, as a stream's first frame does. */
	bool aligned;
	lf_byte_list data;
	size_t next_attempt;
	/* H.264 and HEVC: the parameter set is read, and the first access unit has ended. */
	bool parameters;
	bool first_unit;
	bool camera_read;
	uint32_t samples_per_frame;
} lf_es_probe;

/* Makes a probe for a stream of the syntax; camera asks for the AVCHD camera metadata. */
void lf_es_probe_init(lf_es_probe* probe, lf_es_syntax syntax, bool camera);

/* The stream's next bytes, in order. Fills the stream, and the properties for the camera metadata. */
void lf_es_probe_add(lf_es_probe* probe, dd_view_u8 bytes, dd_arena* arena, lf_media_stream_draft* stream,
                     lf_properties_draft* properties);

/* No more bytes will come: what was gathered is read as it stands. */
void lf_es_probe_finish(lf_es_probe* probe, dd_arena* arena, lf_media_stream_draft* stream,
                        lf_properties_draft* properties);

/* The duration FFmpeg adds to a stream's last timestamp, in 90 kHz ticks: one frame's, or for LPCM what the last
   packet's payload holds. 0 when unknown. */
uint64_t lf_es_probe_end_ticks(const lf_es_probe* probe, const lf_media_stream_draft* stream, uint64_t last_payload);

/* The AVCHD "MDPM" metadata in an H.264 SEI NAL unit, its header byte included and emulation prevention still in place:
   the recording date and the camera's maker and model. False when the unit carries none. */
bool lf_read_avchd_camera(dd_view_u8 sei, dd_arena* arena, lf_properties_draft* properties);

/* ---- Timestamps and duration
   ------------------------------------------------------------------------------------------ */

/* Timestamps on one line across their wrap: a PTS's 33 bits at 90 kHz, or a PCR's or SCR's count at 27 MHz of the same
   33-bit base. The first one given is the reference; as FFmpeg does, a later one up to 60 seconds before it counts as
   earlier, and any other as later. */
typedef struct lf_timestamp_line
{
	uint64_t wrap;
	uint64_t before;
	bool has_reference;
	uint64_t reference;
} lf_timestamp_line;

static inline void lf_timestamp_line_init(lf_timestamp_line* line, uint64_t wrap, uint64_t ticks_per_second)
{
	line->wrap = wrap;
	line->before = 60 * ticks_per_second;
	line->has_reference = false;
	line->reference = 0;
}

int64_t lf_timestamp_line_place(lf_timestamp_line* line, uint64_t timestamp);

/* A PCR or an MPEG-2 SCR counts 27 MHz: its 33-bit base at 90 kHz times 300, plus its extension. */
static const uint64_t LF_MPEG_SYSTEM_CLOCK_WRAP = UINT64_C(2576980377600); /* LF_MPEG_TIMESTAMP_WRAP times 300 */
enum
{
	LF_MPEG_SYSTEM_TICKS_PER_SECOND = UINT64_C(27000000)
};

/* One stream's first and last timestamps, placed on a shared line, and the payload of the packet with the last. */
typedef struct lf_es_clock
{
	bool has_first;
	int64_t first;
	bool has_last;
	int64_t last;
	uint64_t last_payload;
} lf_es_clock;

static inline void lf_es_clock_see(lf_es_clock* clock, int64_t placed, uint64_t payload)
{
	if (!clock->has_first)
	{
		clock->has_first = true;
		clock->first = placed;
	}

	if (!clock->has_last || placed > clock->last)
	{
		clock->has_last = true;
		clock->last = placed;
		clock->last_payload = payload;
	}
}

typedef struct lf_timed_stream
{
	lf_media_stream_draft* stream;
	lf_es_clock clock;
	/* What FFmpeg adds to the last timestamp: lf_es_probe_end_ticks. */
	uint64_t end_ticks;
} lf_timed_stream;

/* Each audio and video stream's duration, from its first timestamp to its last plus one frame, and the file's, from the
   earliest first to the latest end: FFmpeg's estimate_timings_from_pts. Zero when no stream has both. */
double lf_finish_pts_durations(lf_timed_stream* streams, size_t count);

#ifdef __cplusplus
}
#endif

#endif
