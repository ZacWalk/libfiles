// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Scanning MPEG program streams: MPG, VOB, MOD and TOD. Packs hold PES packets whose stream ids - and in
// private stream 1 their substream ids - name the streams as FFmpeg's mpeg demuxer numbers them; each stream's own
// header is read from its first packets, and the duration from the timestamps at the start and at the end. No table
// need list the streams, so the start is read until those found are known and a second of the stream has passed for any
// that begin later.

#include "media_mpeg_internal.h"
#include "scan_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* How long the stream's clock runs, once the streams found so far are known, for one that begins later - a second audio
   track, subtitles - to show itself; and how far the scan reads for it when the packs keep no clock. */
enum
{
	LF_PS_DISCOVERY_TICKS = LF_MPEG_SYSTEM_TICKS_PER_SECOND,
	LF_PS_DISCOVERY_BYTES = 2u * 1024u * 1024u,
	/* How far a resynchronisation looks past damage for the next start code, and the pieces it reads at a time. */
	LF_PS_RESYNC_BYTES = 64u * 1024u,
	LF_PS_RESYNC_PIECE = 4096u,
	/* What of a PES packet is read for its header: the longest MPEG-2 header, and private stream 1's substream header
	   after it. */
	LF_PS_HEADER_BYTES = 9u + 255u + 5u,
	LF_PS_MAX_STREAMS = 128u
};

/* A stream the program stream has: its id as FFmpeg numbers it, its probe and clock, and where each payload's
   elementary stream begins. */
typedef struct ps_stream
{
	/* FFmpeg's AVStream::id for it. */
	uint32_t id;
	uint8_t stream_id;
	size_t index;
	/* The bytes before the elementary stream in each payload: private stream 1's substream id and the header that
	   follows it. */
	size_t skip;
	lf_es_probe probe;
	lf_es_clock clock;
	bool timed;
	bool ended;
} ps_stream;

/* Where a PES packet's payload goes. */
typedef struct ps_route
{
	uint32_t id;
	lf_es_type type;
	size_t skip;
} ps_route;

typedef struct ps_map_entry
{
	uint8_t stream_id;
	uint8_t stream_type;
	dd_string language;
} ps_map_entry;

typedef struct ps_system_stream
{
	uint8_t id;
	uint32_t bound;
} ps_system_stream;

/* The state of one scan: the file, the draft, the packs and system header and map read, the streams found, and the
   clock. */
typedef struct ps_scan
{
	lf_file* f;
	dd_arena* arena;
	lf_media_draft* out;
	bool inspect;
	uint64_t size;

	uint64_t packs;
	bool mpeg1;
	uint32_t mux_rate;
	bool any_pes;
	bool seen[256];

	bool system_header;
	uint32_t rate_bound;
	uint32_t audio_bound;
	uint32_t video_bound;
	ps_system_stream* system_streams;
	size_t system_stream_count;
	size_t system_stream_cap;

	bool map_read;
	ps_map_entry* map;
	size_t map_count;
	size_t map_cap;

	ps_stream* streams;
	size_t stream_count;
	size_t stream_cap;
	bool camera_taken;

	lf_timestamp_line pts;
	lf_timestamp_line scr_line;
	lf_es_clock scr;
	bool scr_ended;

	/* Why the scan stopped: DD_MALFORMED with its text, or DD_LIMIT. DD_OK while it runs. */
	dd_status status;
	dd_string error_text;
} ps_scan;

static void ps_stop(ps_scan* s, dd_status status, dd_string text)
{
	if (s->status != DD_OK)
	{
		return;
	}
	s->status = status;
	s->error_text = text;
}

/* Whether the scan may go on: nothing has stopped it, and the file reads. */
static bool ps_running(const ps_scan* s)
{
	return s->status == DD_OK && lf_file_ok(s->f);
}

/* The scan's outcome: the file's failure when it failed, else what stopped the scan. */
static dd_status ps_result(const ps_scan* s)
{
	if (!lf_file_ok(s->f))
	{
		return s->f->failed;
	}
	return s->status;
}

/* The map's entry for a stream id: the first one that names it. */
static const ps_map_entry* ps_mapped(const ps_scan* s, uint8_t stream_id)
{
	size_t i;

	for (i = 0; i < s->map_count; ++i)
	{
		if (s->map[i].stream_id == stream_id)
		{
			return &s->map[i];
		}
	}

	return NULL;
}

/* The codec the program stream map names for a stream id, when it names one of this kind. */
static lf_es_type ps_mapped_type(const ps_scan* s, uint8_t stream_id, uint32_t kind)
{
	const ps_map_entry* entry = ps_mapped(s, stream_id);
	lf_es_type type = {LF_MEDIA_STREAM_KIND_DATA, "", LF_ES_SYNTAX_NONE};

	if (entry != NULL)
	{
		type = lf_es_type_from_stream_type(entry->stream_type, 0);
		if (!lf_es_type_known(&type) || type.kind != kind)
		{
			type = (lf_es_type){LF_MEDIA_STREAM_KIND_DATA, "", LF_ES_SYNTAX_NONE};
		}
	}

	return type;
}

static void ps_set_audio(ps_route* out, uint8_t sub, const char* codec, lf_es_syntax syntax, size_t skip)
{
	out->id = sub;
	out->type.kind = LF_MEDIA_STREAM_KIND_AUDIO;
	out->type.codec = codec;
	out->type.syntax = syntax;
	out->skip = skip;
}

/* The route of a PES packet: the stream it belongs to, numbered as FFmpeg's mpeg demuxer numbers it - MPEG video and
   audio by their start code, private stream 1 by its substream id, and EVOB's VC-1 by the extended stream id after
   0xFD. False for a packet FFmpeg passes over. */
static bool ps_route_of(const ps_scan* s, const lf_pes_header* h, dd_view_u8 payload, ps_route* out)
{
	const uint8_t id = h->stream_id;

	out->id = 0;
	out->type = (lf_es_type){LF_MEDIA_STREAM_KIND_DATA, "", LF_ES_SYNTAX_NONE};
	out->skip = 0;

	if (id >= 0xE0 && id <= 0xEF)
	{
		out->id = 0x100u | id;
		out->type = ps_mapped_type(s, id, LF_MEDIA_STREAM_KIND_VIDEO);
		if (!lf_es_type_known(&out->type))
		{
			out->type = (lf_es_type){LF_MEDIA_STREAM_KIND_VIDEO, "", LF_ES_SYNTAX_VIDEO};
		}
		return true;
	}

	if (id >= 0xC0 && id <= 0xDF)
	{
		out->id = 0x100u | id;
		out->type = ps_mapped_type(s, id, LF_MEDIA_STREAM_KIND_AUDIO);
		if (!lf_es_type_known(&out->type))
		{
			out->type = (lf_es_type){LF_MEDIA_STREAM_KIND_AUDIO, "mp2", LF_ES_SYNTAX_MPEG_AUDIO};
		}
		return true;
	}

	if (id == 0xFD)
	{
		const uint32_t extended = h->has_extended_stream_id ? h->extended_stream_id : 0;

		if (extended < 0x55 || extended > 0x5F)
		{
			return false;
		}

		out->id = 0xFD00u | extended;
		out->type = (lf_es_type){LF_MEDIA_STREAM_KIND_VIDEO, "vc1", LF_ES_SYNTAX_VC1};
		return true;
	}

	if (id != 0xBD || payload.len == 0)
	{
		return false;
	}

	{
		const uint8_t sub = payload.p[0];

		/* AC-3 without a substream header, which FFmpeg takes for substream 0x80. */
		if (sub == 0x0B && payload.len >= 2 && payload.p[1] == 0x77)
		{
			ps_set_audio(out, 0x80, "ac3", LF_ES_SYNTAX_AC3, 0);
			return true;
		}

		/* After the substream id, audio has a count of frames and a pointer to the first; LPCM's own header follows
		   them, and TrueHD has one byte more. */
		if (sub >= 0x80 && sub <= 0x87)
		{
			ps_set_audio(out, sub, "ac3", LF_ES_SYNTAX_AC3, 4);
			return true;
		}
		if ((sub >= 0x88 && sub <= 0x8F) || (sub >= 0x98 && sub <= 0x9F))
		{
			ps_set_audio(out, sub, "dts", LF_ES_SYNTAX_DTS, 4);
			return true;
		}
		if (sub >= 0xA0 && sub <= 0xAF)
		{
			ps_set_audio(out, sub, "pcm", LF_ES_SYNTAX_LPCM_DVD, 4);
			return true;
		}
		if (sub >= 0xB0 && sub <= 0xBF)
		{
			ps_set_audio(out, sub, "truehd", LF_ES_SYNTAX_NONE, 5);
			return true;
		}

		/* EVOB's E-AC-3; as FFmpeg does, the frames have the last word. */
		if (sub >= 0xC0 && sub <= 0xCF)
		{
			ps_set_audio(out, sub, "eac3", LF_ES_SYNTAX_AC3, 4);
			return true;
		}

		if (sub >= 0x20 && sub <= 0x3F)
		{
			out->id = sub;
			out->type = (lf_es_type){LF_MEDIA_STREAM_KIND_SUBTITLE, "dvd_subtitle", LF_ES_SYNTAX_NONE};
			out->skip = 1;
			return true;
		}
	}

	return false;
}

static ps_stream* ps_find(ps_scan* s, uint32_t id)
{
	size_t i;

	for (i = 0; i < s->stream_count; ++i)
	{
		if (s->streams[i].id == id)
		{
			return &s->streams[i];
		}
	}

	return NULL;
}

/* A new stream, in the draft and the scan. Null when there are too many, or the arena refuses. */
static ps_stream* ps_add(ps_scan* s, const ps_route* route, uint8_t stream_id)
{
	lf_media_stream_draft* stream;
	const ps_map_entry* entry;
	ps_stream t;
	ps_stream* slot;
	bool camera;

	if (s->stream_count >= LF_PS_MAX_STREAMS)
	{
		return NULL;
	}

	stream = lf_media_stream_push(s->arena, s->out);
	if (stream == NULL)
	{
		ps_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
		return NULL;
	}

	lf_apply_es_type(&route->type, stream);
	stream->id = route->id;

	/* A map's entry for private stream 1 stands for all its substreams, so says nothing of one. */
	entry = ps_mapped(s, stream_id);
	if (entry != NULL && stream_id != 0xBD)
	{
		char text[64];

		(void)snprintf(text, sizeof text, "0x%02" PRIX32, (uint32_t)entry->stream_type);
		stream->codec_tag = dd_arena_string(s->arena, dd_string_cstr(text));
		stream->language = entry->language;
	}

	memset(&t, 0, sizeof t);
	t.id = route->id;
	t.stream_id = stream_id;
	t.index = s->out->stream_count - 1;
	t.skip = route->skip;
	t.timed = stream->kind == LF_MEDIA_STREAM_KIND_VIDEO || stream->kind == LF_MEDIA_STREAM_KIND_AUDIO;

	camera = (route->type.syntax == LF_ES_SYNTAX_H264 || route->type.syntax == LF_ES_SYNTAX_VIDEO) && !s->camera_taken;
	s->camera_taken = s->camera_taken || camera;
	lf_es_probe_init(&t.probe, route->type.syntax, camera);

	slot = (ps_stream*)lf_draft_push(s->arena, (void**)&s->streams, &s->stream_count, &s->stream_cap, sizeof *slot,
	                                 _Alignof(ps_stream));
	if (slot == NULL)
	{
		ps_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
		return NULL;
	}

	*slot = t;
	return slot;
}

/* A PES packet: its stream found or added, its timestamp seen, and its payload fed to the stream's probe while the head
   is read. */
static void ps_read_pes(ps_scan* s, uint64_t at, uint64_t length, bool head)
{
	const uint64_t available = length < s->size - at ? length : s->size - at;
	lf_pes_header h;
	ps_route where;
	ps_stream* stream;

	{
		const size_t n = (size_t)(available < LF_PS_HEADER_BYTES ? available : LF_PS_HEADER_BYTES);
		const dd_view_u8 bytes = lf_file_view(s->f, at, n);

		if (lf_read_pes_header(bytes, true, &h) != LF_PES_READ_OK)
		{
			return;
		}

		s->any_pes = true;
		s->seen[h.stream_id] = true;
		if (!ps_route_of(s, &h, lf_view_u8_from(bytes, h.size < bytes.len ? h.size : bytes.len), &where))
		{
			return;
		}
	}

	stream = ps_find(s, where.id);
	if (stream == NULL)
	{
		if (!head)
		{
			return;
		}
		stream = ps_add(s, &where, h.stream_id);
		if (stream == NULL)
		{
			return;
		}
	}

	if (h.has_pts && stream->timed)
	{
		const uint64_t payload = 6u + h.packet_length > h.size ? 6u + h.packet_length - h.size : 0u;

		lf_es_clock_see(&stream->clock, lf_timestamp_line_place(&s->pts, h.pts),
		                payload > stream->skip ? payload - stream->skip : 0);
		if (!head)
		{
			stream->ended = true;
		}
	}

	if (head && !stream->probe.done && h.size + stream->skip < available)
	{
		const dd_view_u8 bytes = lf_file_view(s->f, at, (size_t)available);

		lf_es_probe_add(&stream->probe, lf_view_u8_from(bytes, h.size + stream->skip), s->arena,
		                &s->out->streams[stream->index], &s->out->properties);
	}
}

/* Whether the head can stop here: every audio and video stream has its header and first timestamp, and either the map
   has named every stream seen, or the clock has run a discovery second, or the scan has read far enough. */
static bool ps_settled(const ps_scan* s, uint64_t at)
{
	bool known = true;
	size_t i;

	if (s->stream_count == 0)
	{
		return false;
	}

	for (i = 0; i < s->stream_count; ++i)
	{
		const ps_stream* t = &s->streams[i];

		if (t->timed && !(t->probe.done && t->clock.has_first))
		{
			known = false;
			break;
		}
	}

	if (!known)
	{
		return false;
	}

	/* A map lists the streams, so once each has been seen there are no more to wait for. A system header does not: a
	   VCD has one for each stream, the first naming the video alone. */
	if (s->map_read)
	{
		bool all = true;

		for (i = 0; i < s->map_count && all; ++i)
		{
			if (!s->seen[s->map[i].stream_id])
			{
				all = false;
			}
		}

		if (all)
		{
			return true;
		}
	}

	return (s->scr.has_first && s->scr.has_last && s->scr.last - s->scr.first >= (int64_t)LF_PS_DISCOVERY_TICKS) ||
	       at >= LF_PS_DISCOVERY_BYTES;
}

static bool ps_tail_complete(const ps_scan* s)
{
	bool timed = false;
	size_t i;

	for (i = 0; i < s->stream_count; ++i)
	{
		const ps_stream* t = &s->streams[i];

		if (!t->timed || !t->clock.has_first)
		{
			continue;
		}
		timed = true;
		if (!t->ended)
		{
			return false;
		}
	}

	/* Without timestamps the packs' clock alone times the stream. */
	return timed || !s->scr.has_first || s->scr_ended;
}

/* A pack header's size, noting its clock reference; 0 when it is not one. */
static uint64_t ps_read_pack(ps_scan* s, uint64_t at, bool head)
{
	uint8_t b[14] = {0};
	const size_t available = (size_t)(s->size - at < sizeof b ? s->size - at : sizeof b);
	uint64_t scr = 0;
	uint64_t length = 12;
	uint32_t rate = 0;
	bool mpeg1 = false;

	if (available < 12)
	{
		return 0;
	}
	lf_file_read(s->f, at, lf_slice_u8_make(b, available));

	if ((b[4] & 0xC0) == 0x40)
	{
		uint64_t base;
		uint64_t extension;

		if (available < 14)
		{
			return 0;
		}

		/* MPEG-2's: a 33-bit base and a 9-bit extension at 27 MHz, split by marker bits. */
		base = (uint64_t)(b[4] >> 3 & 7) << 30 | (uint64_t)(b[4] & 3) << 28 | (uint64_t)b[5] << 20 |
		       (uint64_t)(b[6] >> 3) << 15 | (uint64_t)(b[6] & 3) << 13 | (uint64_t)b[7] << 5 | (uint64_t)(b[8] >> 3);
		extension = (uint64_t)(b[8] & 3) << 7 | (uint64_t)(b[9] >> 1);
		scr = base * 300 + extension;
		rate = (uint32_t)b[10] << 14 | (uint32_t)b[11] << 6 | (uint32_t)(b[12] >> 2);
		length = 14u + (b[13] & 7u);
	}
	else if ((b[4] & 0xF0) == 0x20)
	{
		/* MPEG-1's: 33 bits at 90 kHz, laid out as a PES timestamp is. */
		scr = lf_mpeg_read_timestamp(b + 4) * 300;
		rate = (uint32_t)(b[9] & 0x7F) << 15 | (uint32_t)b[10] << 7 | (uint32_t)(b[11] >> 1);
		mpeg1 = true;
	}
	else
	{
		return 0;
	}

	if (s->packs++ == 0)
	{
		s->mpeg1 = mpeg1;
		s->mux_rate = rate;
	}

	lf_es_clock_see(&s->scr, lf_timestamp_line_place(&s->scr_line, scr), 0);
	if (!head)
	{
		s->scr_ended = true;
	}
	return length;
}

/* The system header's bounds, kept for the structure rows: its rate and audio and video bounds, and each stream it
   bounds. */
static void ps_read_system_header(ps_scan* s, uint64_t at, uint64_t length)
{
	dd_view_u8 b;
	size_t i;

	if (!s->inspect || s->system_header || length < 12 || !lf_file_contains(s->f, at, length))
	{
		return;
	}

	b = lf_file_view(s->f, at, (size_t)length);
	s->system_header = true;
	s->rate_bound = (uint32_t)(b.p[6] & 0x7F) << 15 | (uint32_t)b.p[7] << 7 | (uint32_t)(b.p[8] >> 1);
	s->audio_bound = b.p[9] >> 2;
	s->video_bound = b.p[10] & 0x1F;

	/* Each stream it bounds: its id, then the scale and size of its decoder's buffer. */
	for (i = 12; i + 3 <= b.len && (b.p[i] & 0x80); i += 3)
	{
		const uint32_t scale = (b.p[i + 1] & 0x20) != 0 ? 1024u : 128u;
		ps_system_stream* slot = (ps_system_stream*)lf_draft_push(s->arena, (void**)&s->system_streams,
		                                                          &s->system_stream_count, &s->system_stream_cap,
		                                                          sizeof *slot, _Alignof(ps_system_stream));

		if (slot == NULL)
		{
			ps_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
			return;
		}

		slot->id = b.p[i];
		slot->bound = (uint32_t)(lf_load_be16(b.p + i + 1) & 0x1FFFu) * scale;
	}
}

/* The program stream map's entries: each stream id with its type, and its language. Its CRC is not checked: FFmpeg
   reads the map whatever it says. */
static void ps_read_map(ps_scan* s, uint64_t at, uint64_t length)
{
	dd_view_u8 b;
	size_t info;
	size_t map_length;
	size_t end;
	size_t i;

	if (s->map_read || length < 16 || !lf_file_contains(s->f, at, length))
	{
		return;
	}

	b = lf_file_view(s->f, at, (size_t)length);
	info = lf_load_be16(b.p + 8);
	if (12 + info > b.len - 4)
	{
		return;
	}

	map_length = lf_load_be16(b.p + 10 + info);
	end = 12 + info + map_length < b.len - 4 ? 12 + info + map_length : b.len - 4;

	for (i = 12 + info; i + 4 <= end;)
	{
		const size_t descriptors = lf_load_be16(b.p + i + 2);
		lf_es_descriptors d;
		ps_map_entry* slot;

		if (i + 4 + descriptors > end)
		{
			break;
		}

		lf_read_es_descriptors(lf_view_u8_sub(b, i + 4, descriptors), s->arena, &d);

		slot = (ps_map_entry*)lf_draft_push(s->arena, (void**)&s->map, &s->map_count, &s->map_cap, sizeof *slot,
		                                    _Alignof(ps_map_entry));
		if (slot == NULL)
		{
			ps_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
			return;
		}

		slot->stream_type = b.p[i];
		slot->stream_id = b.p[i + 1];
		slot->language = d.language;
		i += 4 + descriptors;
	}

	s->map_read = true;
}

/* Whether a start code, 00 00 01 and a code of 0xB9 or more, begins at this offset. */
static bool ps_is_start_code(ps_scan* s, uint64_t at)
{
	uint32_t code;

	if (!lf_file_contains(s->f, at, 4))
	{
		return false;
	}

	code = lf_file_be32(s->f, at);
	return (code >> 8) == 1 && (code & 0xFF) >= 0xB9;
}

/* Whether a pack header or a packet begins at this offset, and another start code follows it. */
static bool ps_synced(ps_scan* s, uint64_t at)
{
	uint64_t length = 0;
	uint8_t id;

	if (!lf_file_contains(s->f, at, 6))
	{
		return false;
	}

	id = lf_file_u8(s->f, at + 3);
	if (id != 0xBA)
	{
		length = 6u + lf_file_be16(s->f, at + 4);
	}
	else if ((lf_file_u8(s->f, at + 4) & 0xC0) == 0x40 && lf_file_contains(s->f, at, 14))
	{
		length = 14u + (lf_file_u8(s->f, at + 13) & 7u);
	}
	else if ((lf_file_u8(s->f, at + 4) & 0xF0) == 0x20)
	{
		length = 12;
	}
	else
	{
		return false;
	}

	return !lf_file_contains(s->f, at + length, 4) || ps_is_start_code(s, at + length);
}

/* The next place at or after from where a pack header, or a packet whose length leads to another start code, begins;
   else where the search's reach ends, for the scan to go on from. The pieces are copied out, so the sync checks read
   through the window without moving them. */
static uint64_t ps_resync(ps_scan* s, uint64_t from, uint64_t end)
{
	const uint64_t limit = end < from + LF_PS_RESYNC_BYTES ? end : from + LF_PS_RESYNC_BYTES;
	uint8_t piece[LF_PS_RESYNC_PIECE];
	uint64_t at = from;

	while (at < limit && at + 4 <= s->size && ps_running(s))
	{
		const uint64_t rest = s->size - at;
		const size_t n = rest < LF_PS_RESYNC_PIECE ? (size_t)rest : LF_PS_RESYNC_PIECE;
		size_t i;

		lf_file_read(s->f, at, lf_slice_u8_make(piece, n));

		/* The last three bytes are looked at again with the next piece, so a start code across the boundary is not
		   missed. */
		for (i = 0; i + 4 <= n && at + i < limit; ++i)
		{
			if (piece[i] == 0 && piece[i + 1] == 0 && piece[i + 2] == 1 && piece[i + 3] >= 0xBA && ps_synced(s, at + i))
			{
				return at + i;
			}
		}

		if (n < 4)
		{
			break;
		}
		at += n - 3;
	}

	return limit;
}

/* Walks the packs and packets from at to end: the head reads the system header, the map and the streams' headers, the
   tail only their timestamps and the packs' clock. Returns where the walk stopped. */
static uint64_t ps_walk(ps_scan* s, uint64_t at, uint64_t end, bool head)
{
	while (at < end && ps_running(s) && lf_file_contains(s->f, at, 4))
	{
		uint32_t code;
		uint8_t id;

		if (head && ps_settled(s, at))
		{
			break;
		}

		code = lf_file_be32(s->f, at);
		if ((code >> 8) != 1)
		{
			at = ps_resync(s, at + 1, end);
			continue;
		}

		id = (uint8_t)code;

		if (id == 0xBA)
		{
			const uint64_t length = ps_read_pack(s, at, head);

			at = length != 0 ? at + length : ps_resync(s, at + 1, end);
			continue;
		}

		/* The program end code: FFmpeg reads on past it, and so does this. */
		if (id == 0xB9)
		{
			at += 4;
			continue;
		}

		if (id < 0xBB)
		{
			at = ps_resync(s, at + 1, end);
			continue;
		}

		if (!lf_file_contains(s->f, at, 6))
		{
			break;
		}

		{
			const uint64_t length = 6u + (uint64_t)lf_file_be16(s->f, at + 4);

			if (id == 0xBB)
			{
				if (head)
				{
					ps_read_system_header(s, at, length);
				}
			}
			else if (id == 0xBC)
			{
				if (head)
				{
					ps_read_map(s, at, length);
				}
			}
			else if (id == 0xBD || (id >= 0xC0 && id <= 0xEF) || id == 0xFD)
			{
				ps_read_pes(s, at, length, head);
			}

			at += length;
		}
	}

	return at < s->size ? at : s->size;
}

/* Each stream's duration, and the file's, from the timestamps; without them, from the packs' clock. */
static void ps_finish_timing(ps_scan* s)
{
	lf_timed_stream* timed = NULL;
	size_t count = 0;
	size_t cap = 0;
	size_t i;
	double duration;

	for (i = 0; i < s->stream_count; ++i)
	{
		const ps_stream* t = &s->streams[i];
		lf_timed_stream* slot = (lf_timed_stream*)lf_draft_push(s->arena, (void**)&timed, &count, &cap, sizeof *slot,
		                                                        _Alignof(lf_timed_stream));

		if (slot == NULL)
		{
			ps_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
			return;
		}

		slot->stream = &s->out->streams[t->index];
		slot->clock = t->clock;
		slot->end_ticks = lf_es_probe_end_ticks(&t->probe, slot->stream, t->clock.last_payload);
	}

	duration = lf_finish_pts_durations(timed, count);

	if (!(duration > 0) && s->scr.has_first && s->scr.has_last && s->scr.last > s->scr.first)
	{
		duration = (double)(s->scr.last - s->scr.first) / (double)LF_MPEG_SYSTEM_TICKS_PER_SECOND;
	}

	s->out->duration = duration;
}

static void ps_structure(ps_scan* s, uint64_t head_end, uint64_t tail_start)
{
	dd_arena* arena = s->arena;
	lf_rows_draft* rows = &s->out->structure;
	const dd_string none = dd_string_make(NULL, 0);
	size_t i;
	char text[1024];

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Program stream"), (dd_string)DD_STR("ps.summary"), true);
	(void)snprintf(text, sizeof text, "%s, mux rate %" PRIu64 " bit/s", s->mpeg1 ? "MPEG-1" : "MPEG-2",
	               (uint64_t)s->mux_rate * 400);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Pack header"), dd_arena_string(arena, dd_string_cstr(text)),
	                      (dd_string)DD_STR("0xBA"), none);
	(void)snprintf(text, sizeof text, "%" PRIu64, (uint64_t)s->packs);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Packs read"), dd_arena_string(arena, dd_string_cstr(text)),
	                      none, none);

	if (s->scr.has_first && s->scr.has_last)
	{
		(void)snprintf(text, sizeof text, "%.3f s to %.3f s",
		               (double)s->scr.first / (double)LF_MPEG_SYSTEM_TICKS_PER_SECOND,
		               (double)s->scr.last / (double)LF_MPEG_SYSTEM_TICKS_PER_SECOND);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("SCR"), dd_arena_string(arena, dd_string_cstr(text)), none,
		                      none);
	}

	if (s->system_header)
	{
		(void)snprintf(text, sizeof text,
		               "rate bound %" PRIu64 " bit/s, %" PRIu32 " audio and %" PRIu32 " video streams at most",
		               (uint64_t)s->rate_bound * 400, s->audio_bound, s->video_bound);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("System header"),
		                      dd_arena_string(arena, dd_string_cstr(text)), (dd_string)DD_STR("0xBB"), none);

		for (i = 0; i < s->system_stream_count; ++i)
		{
			const ps_system_stream* b = &s->system_streams[i];

			dd_string key;
			dd_string value;

			(void)snprintf(text, sizeof text, "Bound 0x%02" PRIX32, (uint32_t)b->id);
			key = dd_arena_string(arena, dd_string_cstr(text));
			(void)snprintf(text, sizeof text, "buffer %" PRIu32 " bytes", (uint32_t)b->bound);
			value = dd_arena_string(arena, dd_string_cstr(text));
			lf_rows_add_structure(arena, rows, key, value, none, none);
		}
	}

	if (s->map_read)
	{
		(void)snprintf(text, sizeof text, "%" PRIu64 " streams", (uint64_t)s->map_count);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Program stream map"),
		                      dd_arena_string(arena, dd_string_cstr(text)), (dd_string)DD_STR("0xBC"), none);

		for (i = 0; i < s->map_count; ++i)
		{
			const ps_map_entry* e = &s->map[i];

			dd_string key;
			dd_string value;

			(void)snprintf(text, sizeof text, "Map 0x%02" PRIX32, (uint32_t)e->stream_id);
			key = dd_arena_string(arena, dd_string_cstr(text));
			(void)snprintf(text, sizeof text, "stream type 0x%02" PRIX32, (uint32_t)e->stream_type);
			value = dd_arena_string(arena, dd_string_cstr(text));
			lf_rows_add_structure(arena, rows, key, value, none, none);
		}
	}

	if (tail_start < s->size)
	{
		(void)snprintf(text, sizeof text, "%" PRIu64 " bytes from the start, and the last %" PRIu64, (uint64_t)head_end,
		               (uint64_t)(s->size - tail_start));
	}
	else
	{
		(void)snprintf(text, sizeof text, "%" PRIu64 " bytes from the start", (uint64_t)head_end);
	}
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Read"), dd_arena_string(arena, dd_string_cstr(text)), none,
	                      none);

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Streams"), (dd_string)DD_STR("ps.streams"), false);

	for (i = 0; i < s->stream_count; ++i)
	{
		const ps_stream* t = &s->streams[i];
		const lf_media_stream_draft* stream = &s->out->streams[t->index];
		dd_string value = stream->codec.len != 0 ? stream->codec : (dd_string)DD_STR("unknown");
		dd_string key;

		if (t->clock.has_first && t->clock.has_last)
		{
			(void)snprintf(text, sizeof text, ", PTS %.3f s to %.3f s",
			               (double)t->clock.first / (double)LF_MPEG_TICKS_PER_SECOND,
			               (double)t->clock.last / (double)LF_MPEG_TICKS_PER_SECOND);
			value = lf_media_text_parts(arena, (dd_string[]){lf_media_printed(value), dd_string_cstr(text)}, 2);
		}

		if (t->stream_id == 0xBD)
		{
			(void)snprintf(text, sizeof text, "Private stream 1, substream 0x%02" PRIX32, (uint32_t)t->id);
		}
		else
		{
			(void)snprintf(text, sizeof text, "Stream 0x%" PRIX32, (uint32_t)t->id);
		}
		key = dd_arena_string(arena, dd_string_cstr(text));
		(void)snprintf(text, sizeof text, "0x%02" PRIX32, (uint32_t)t->stream_id);
		lf_rows_add_structure(arena, rows, key, value, dd_arena_string(arena, dd_string_cstr(text)), none);
	}

	lf_rows_finish_sections(arena, rows);
}

/* The whole scan: the head read from the start for the system header, the map and the streams; each stream's header
   finished; the tail read backwards in growing steps until every stream's last timestamp is found; then the timing and
   the structure. */
static dd_status ps_run(ps_scan* s)
{
	const uint64_t head_end = ps_walk(s, 0, s->size < LF_MPEG_HEAD_BYTES ? s->size : LF_MPEG_HEAD_BYTES, true);
	uint64_t covered;
	size_t i;

	if (!ps_running(s))
	{
		return ps_result(s);
	}
	if (s->packs == 0)
	{
		ps_stop(s, DD_MALFORMED, (dd_string)DD_STR("the program stream has no pack header that can be read"));
		return ps_result(s);
	}
	if (!s->any_pes)
	{
		ps_stop(s, DD_MALFORMED, (dd_string)DD_STR("the program stream holds no PES packet"));
		return ps_result(s);
	}

	s->out->brand = s->mpeg1 ? (dd_string)DD_STR("MPEG-1 system") : (dd_string)DD_STR("MPEG-PS");

	for (i = 0; i < s->stream_count; ++i)
	{
		ps_stream* t = &s->streams[i];

		lf_es_probe_finish(&t->probe, s->arena, &s->out->streams[t->index], &s->out->properties);
	}

	/* The tail, read backwards in growing steps until every stream's last timestamp is found. */
	covered = s->size;
	for (i = 0; i < 4; ++i)
	{
		const uint64_t step = lf_mpeg_tail_steps[i];
		uint64_t back;
		uint64_t from;

		if (head_end >= covered || ps_tail_complete(s))
		{
			break;
		}

		back = s->size > step ? s->size - step : 0;
		from = head_end > back ? head_end : back;
		if (from >= covered)
		{
			continue;
		}

		ps_walk(s, ps_resync(s, from, covered), covered, false);
		if (!ps_running(s))
		{
			return ps_result(s);
		}
		covered = from;
	}

	ps_finish_timing(s);
	if (!ps_running(s))
	{
		return ps_result(s);
	}
	if (s->inspect)
	{
		ps_structure(s, head_end, covered);
	}
	return ps_result(s);
}

dd_status lf_scan_mpeg_ps_media(lf_media_context* context)
{
	ps_scan s;
	dd_status status;

	memset(&s, 0, sizeof s);
	s.f = context->file;
	s.arena = context->arena;
	s.out = context->out;
	s.inspect = context->intent == LF_SCAN_INTENT_INSPECT;
	s.size = context->file->size;
	s.status = DD_OK;
	s.error_text = dd_string_make(NULL, 0);
	lf_timestamp_line_init(&s.pts, LF_MPEG_TIMESTAMP_WRAP, LF_MPEG_TICKS_PER_SECOND);
	lf_timestamp_line_init(&s.scr_line, LF_MPEG_SYSTEM_CLOCK_WRAP, LF_MPEG_SYSTEM_TICKS_PER_SECOND);

	status = ps_run(&s);
	if (status == DD_MALFORMED)
	{
		context->out->error_status = DD_MALFORMED;
		context->out->error_text = s.error_text;
		return DD_MALFORMED;
	}
	if (status != DD_OK)
	{
		return lf_mpeg_scan_failed(context, status);
	}
	if (context->arena->failed)
	{
		return lf_mpeg_scan_failed(context, DD_LIMIT);
	}
	return DD_OK;
}
