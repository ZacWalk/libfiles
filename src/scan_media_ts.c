// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Scanning MPEG transport streams: TS, and the 192-byte packets of M2TS and MTS that Blu-ray discs and AVCHD
// camcorders write. The program association table leads to the first program's map, whose streams are named by their
// types and descriptors; each stream's own header is read from its first PES packets, and the duration from the
// timestamps at the start and at the end - never the media between.

#include "media_mpeg_internal.h"
#include "scan_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	LF_TS_SYNC_BYTE = 0x47u,
	LF_TS_PACKET_SIZE = 188u,
	LF_TS_NULL_PID = 0x1FFFu,
	LF_TS_PID_COUNT = 8192u,
	/* A program-specific section: three header bytes and at most 1021 more. */
	LF_TS_MAX_SECTION = 1024u,
	LF_TS_MAX_PES_HEADER = 9u + 255u,
	/* How far a resynchronisation looks past damage for the next run of sync bytes, as FFmpeg's, and the pieces it
	   reads at a time. */
	LF_TS_RESYNC_BYTES = 64u * 1024u,
	LF_TS_RESYNC_PIECE = 4096u,
	/* FFmpeg's MAX_STREAMS_PER_PROGRAM, and the programs whose maps are read while one is chosen. */
	LF_TS_MAX_STREAMS = 128u,
	LF_TS_MAX_PROGRAMS = 64u,
	/* The stream_id_extension of the AC-3 core Blu-ray interleaves with a TrueHD stream. */
	LF_TS_TRUEHD_AC3_CORE = 0x76u
};

typedef enum ts_continuity
{
	TS_CONTINUITY_NEXT,
	/* The standard lets a packet be sent twice in a row. */
	TS_CONTINUITY_DUPLICATE,
	/* Packets were lost. */
	TS_CONTINUITY_BROKEN,
} ts_continuity;

/* The unit a packet takes in the file, and the bytes before its sync byte: 188 bytes, 192 with M2TS's arrival time, or
   204 with DVB's parity. */
typedef struct ts_layout
{
	size_t unit;
	size_t prefix;
} ts_layout;

static const ts_layout ts_layouts[3] = {{LF_TS_PACKET_SIZE, 0}, {192, 4}, {204, 0}};

/* One PID's program-specific sections, put back together from its packets' payloads. */
typedef struct ts_sections
{
	uint8_t bytes[LF_TS_MAX_SECTION];
	size_t len;
	bool active;
} ts_sections;

/* Where a complete section goes: the association table, or the map of the program on a PID. */
typedef enum ts_section_kind
{
	TS_SECTION_PAT,
	TS_SECTION_MAP,
} ts_section_kind;

typedef struct ts_target
{
	ts_section_kind kind;
	uint16_t pid;
} ts_target;

/* A PID that carries program maps, and its sections in progress. */
typedef struct ts_map_source
{
	uint16_t pid;
	ts_sections sections;
	int32_t counter;
} ts_map_source;

/* A program the association table lists, and its map once one is read: a copy in the arena, empty until then. */
typedef struct ts_program
{
	uint16_t number;
	uint16_t pid;
	dd_view_u8 map;
	uint32_t copies;
} ts_program;

typedef struct ts_pat_entry
{
	uint16_t program;
	uint16_t pid;
} ts_pat_entry;

typedef struct ts_stream
{
	uint16_t pid;
	uint8_t stream_type;
	size_t index;
	/* Blu-ray's TrueHD carries an AC-3 core in packets of its own, which FFmpeg lists as a second stream with the same
	   PID. */
	bool has_core;
	size_t core;
	lf_es_probe probe;
	lf_es_probe core_probe;
	lf_es_clock clock;
	lf_es_clock core_clock;
	bool timed;
	bool ended;
	bool core_ended;
	int32_t counter;
	/* The current PES packet's first bytes, gathered until its header is whole. */
	uint8_t head[LF_TS_MAX_PES_HEADER];
	size_t head_len;
	bool in_header;
	bool in_payload;
	bool to_core;
	dd_string descriptors;
} ts_stream;

/* The state of one scan: the file, the draft, the packet layout, the association table, the maps and streams found, and
   the clocks. */
typedef struct ts_scan
{
	lf_file* f;
	dd_arena* arena;
	lf_media_draft* out;
	bool inspect;
	uint64_t size;
	/* A packet's unit in the file, and where the first whole one begins. */
	uint64_t unit;
	uint64_t prefix;
	uint64_t first;

	ts_sections pat_sections;
	int32_t pat_counter;
	bool pat_read;
	bool pmt_read;
	ts_program* programs;
	size_t program_count;
	size_t program_cap;
	ts_map_source* maps;
	size_t map_count;
	size_t map_cap;
	uint16_t program;
	uint16_t pmt_pid;
	bool has_pcr_pid;
	uint16_t pcr_pid;

	ts_stream* streams;
	size_t stream_count;
	size_t stream_cap;
	int16_t* by_pid;
	bool camera_taken;

	lf_timestamp_line pts;
	lf_timestamp_line pcr_line;
	lf_es_clock pcr;
	bool pcr_ended;

	ts_pat_entry* pat_entries;
	size_t pat_entry_count;
	size_t pat_entry_cap;
	uint16_t transport_id;
	uint8_t pmt_version;
	dd_string program_descriptors;

	/* Why the scan stopped: DD_MALFORMED with its text, or DD_LIMIT. DD_OK while it runs. */
	dd_status status;
	dd_string error_text;
} ts_scan;

/* A PCR: its 33-bit base at 90 kHz, times 300, plus its 9-bit extension at 27 MHz. */
static uint64_t ts_read_pcr(const uint8_t* p)
{
	const uint64_t base = (uint64_t)p[0] << 25 | (uint64_t)p[1] << 17 | (uint64_t)p[2] << 9 | (uint64_t)p[3] << 1 |
	                      (uint64_t)(p[4] >> 7);

	return base * 300 + ((uint64_t)(p[4] & 1) << 8 | p[5]);
}

static ts_continuity ts_check_continuity(int32_t* last, int32_t counter, bool discontinuity)
{
	const int32_t previous = *last;

	*last = counter;
	if (previous < 0 || discontinuity)
	{
		return TS_CONTINUITY_NEXT;
	}
	if (counter == previous)
	{
		return TS_CONTINUITY_DUPLICATE;
	}
	return counter == ((previous + 1) & 0x0F) ? TS_CONTINUITY_NEXT : TS_CONTINUITY_BROKEN;
}

/* Stops the scan with a status and its text. The first stop stays. */
static void ts_stop(ts_scan* s, dd_status status, dd_string text)
{
	if (s->status != DD_OK)
	{
		return;
	}
	s->status = status;
	s->error_text = text;
}

/* Whether the scan may go on: nothing has stopped it, and the file reads. */
static bool ts_running(const ts_scan* s)
{
	return s->status == DD_OK && lf_file_ok(s->f);
}

/* The scan's outcome: the file's failure when it failed, else what stopped the scan. */
static dd_status ts_result(const ts_scan* s)
{
	if (!lf_file_ok(s->f))
	{
		return s->f->failed;
	}
	return s->status;
}

static void ts_add_pat_entry(ts_scan* s, uint16_t program, uint16_t pid)
{
	ts_pat_entry* slot = (ts_pat_entry*)lf_draft_push(s->arena, (void**)&s->pat_entries, &s->pat_entry_count,
	                                                  &s->pat_entry_cap, sizeof *slot, _Alignof(ts_pat_entry));

	if (slot == NULL)
	{
		ts_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
		return;
	}

	slot->program = program;
	slot->pid = pid;
}

static ts_map_source* ts_find_map(ts_scan* s, uint16_t pid)
{
	size_t i;

	for (i = 0; i < s->map_count; ++i)
	{
		if (s->maps[i].pid == pid)
		{
			return &s->maps[i];
		}
	}

	return NULL;
}

static ts_program* ts_find_program(ts_scan* s, uint16_t number)
{
	size_t i;

	for (i = 0; i < s->program_count; ++i)
	{
		if (s->programs[i].number == number)
		{
			return &s->programs[i];
		}
	}

	return NULL;
}

/* A program association table: the programs it lists, and the PIDs their maps are on. */
static void ts_read_pat(ts_scan* s, dd_view_u8 section)
{
	bool first;
	size_t at;

	if (s->pmt_read || section.len < 12 || section.p[0] != 0x00 || !(section.p[1] & 0x80) || !(section.p[5] & 1) ||
	    lf_mpeg_crc32(section) != 0)
	{
		return;
	}

	first = !s->pat_read;
	s->pat_read = true;
	if (first)
	{
		s->transport_id = lf_load_be16(section.p + 3);
	}

	for (at = 8; at + 4 <= section.len - 4; at += 4)
	{
		const uint16_t number = lf_load_be16(section.p + at);
		const uint16_t pid = (uint16_t)(lf_load_be16(section.p + at + 2) & 0x1FFF);

		if (first && s->inspect)
		{
			ts_add_pat_entry(s, number, pid);
		}
		if (!ts_running(s))
		{
			return;
		}

		/* Program 0 names the network information table's PID; FFmpeg skips a map PID that is reserved or null too. */
		if (number == 0 || pid <= 0x000F || pid == LF_TS_NULL_PID || s->program_count >= LF_TS_MAX_PROGRAMS)
		{
			continue;
		}
		if (ts_find_program(s, number) != NULL)
		{
			continue;
		}

		{
			ts_program* slot = (ts_program*)lf_draft_push(s->arena, (void**)&s->programs, &s->program_count,
			                                              &s->program_cap, sizeof *slot, _Alignof(ts_program));

			if (slot == NULL)
			{
				ts_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
				return;
			}

			slot->number = number;
			slot->pid = pid;
			slot->map = lf_view_u8_make(NULL, 0);
			slot->copies = 0;
		}

		if (ts_find_map(s, pid) == NULL)
		{
			ts_map_source* slot = (ts_map_source*)lf_draft_push(s->arena, (void**)&s->maps, &s->map_count, &s->map_cap,
			                                                    sizeof *slot, _Alignof(ts_map_source));

			if (slot == NULL)
			{
				ts_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
				return;
			}

			slot->pid = pid;
			slot->counter = -1;
		}
	}
}

static void ts_add_stream(ts_scan* s, uint8_t stream_type, uint16_t pid, dd_view_u8 descriptors, uint32_t registration)
{
	lf_es_descriptors d;
	lf_es_type type;
	lf_es_type ac3;
	lf_media_stream_draft* stream;
	lf_media_stream_draft* core;
	dd_string codec_tag;
	ts_stream t;
	ts_stream* slot;
	uint8_t box[32];
	bool camera;

	if (s->stream_count >= LF_TS_MAX_STREAMS || pid == s->pmt_pid || pid == 0 || pid == LF_TS_NULL_PID ||
	    s->by_pid[pid] >= 0)
	{
		return;
	}

	/* The stream type names the codec; for private data, a DVB descriptor; else a registration. */
	lf_read_es_descriptors(descriptors, s->arena, &d);
	type = lf_es_type_from_stream_type(stream_type, registration);
	if (!lf_es_type_known(&type) && stream_type == 0x06)
	{
		type = d.described;
	}
	if (!lf_es_type_known(&type))
	{
		type = d.registered;
	}

	stream = lf_media_stream_push(s->arena, s->out);
	if (stream == NULL)
	{
		ts_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
		return;
	}

	lf_apply_es_type(&type, stream);
	stream->id = pid;
	if (d.registration != 0)
	{
		const size_t n = lf_media_box_type_text(d.registration, lf_slice_u8_make(box, sizeof box));

		stream->codec_tag = dd_arena_string(s->arena, dd_string_make(box, n));
	}
	else
	{
		char text[64];

		(void)snprintf(text, sizeof text, "0x%02" PRIX32, (uint32_t)stream_type);
		stream->codec_tag = dd_arena_string(s->arena, dd_string_cstr(text));
	}
	stream->language = d.language;
	stream->audio_description = d.audio_description;

	/* Opus in a transport stream plays at 48 kHz, its channels in the descriptor that names it. */
	if (strcmp(type.codec, "opus") == 0)
	{
		stream->audio.sample_rate = 48000;
		stream->audio.channels = d.opus_channels;
	}

	memset(&t, 0, sizeof t);
	t.pid = pid;
	t.stream_type = stream_type;
	t.index = s->out->stream_count - 1;
	t.counter = -1;
	t.timed = stream->kind == LF_MEDIA_STREAM_KIND_VIDEO || stream->kind == LF_MEDIA_STREAM_KIND_AUDIO;

	camera = type.syntax == LF_ES_SYNTAX_H264 && !s->camera_taken;
	s->camera_taken = s->camera_taken || camera;
	lf_es_probe_init(&t.probe, type.syntax, camera);
	if (s->inspect)
	{
		t.descriptors = lf_describe_descriptors(descriptors, s->arena);
	}

	codec_tag = stream->codec_tag;
	if (strcmp(type.codec, "truehd") == 0)
	{
		/* The core is pushed after the stream, so the stream's pointer is not used past this point. */
		ac3.kind = LF_MEDIA_STREAM_KIND_AUDIO;
		ac3.codec = "ac3";
		ac3.syntax = LF_ES_SYNTAX_AC3;

		core = lf_media_stream_push(s->arena, s->out);
		if (core == NULL)
		{
			ts_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
			return;
		}

		lf_apply_es_type(&ac3, core);
		core->id = pid;
		core->codec_tag = codec_tag;
		core->language = d.language;
		t.has_core = true;
		t.core = s->out->stream_count - 1;
		lf_es_probe_init(&t.core_probe, LF_ES_SYNTAX_AC3, false);
	}

	s->by_pid[pid] = (int16_t)s->stream_count;
	slot = (ts_stream*)lf_draft_push(s->arena, (void**)&s->streams, &s->stream_count, &s->stream_cap, sizeof *slot,
	                                 _Alignof(ts_stream));
	if (slot == NULL)
	{
		ts_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
		return;
	}

	*slot = t;
}

/* The program map's streams: each a PID, its type and its descriptors. The program info's descriptors name the
   registration. */
static void ts_read_pmt(ts_scan* s, dd_view_u8 section)
{
	const size_t end = section.len - 4;
	const size_t info = lf_load_be16(section.p + 10) & 0x0FFFu;
	const dd_view_u8 program_info = lf_view_u8_sub(section, 12, info);
	uint32_t registration;
	size_t at;
	size_t i;

	s->has_pcr_pid = true;
	s->pcr_pid = (uint16_t)(lf_load_be16(section.p + 8) & 0x1FFF);
	s->pmt_version = (uint8_t)(section.p[5] >> 1 & 0x1F);

	s->by_pid = (int16_t*)dd_arena_array(s->arena, LF_TS_PID_COUNT, sizeof *s->by_pid, _Alignof(int16_t));
	if (s->by_pid == NULL)
	{
		ts_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
		return;
	}
	for (i = 0; i < LF_TS_PID_COUNT; ++i)
	{
		s->by_pid[i] = -1;
	}

	registration = lf_find_registration(program_info);
	if (s->inspect)
	{
		s->program_descriptors = lf_describe_descriptors(program_info, s->arena);
	}

	for (at = 12 + info; at + 5 <= end;)
	{
		const uint8_t stream_type = section.p[at];
		const uint16_t pid = (uint16_t)(lf_load_be16(section.p + at + 1) & 0x1FFF);
		const size_t length = lf_load_be16(section.p + at + 3) & 0x0FFFu;

		if (at + 5 + length > end)
		{
			break;
		}

		ts_add_stream(s, stream_type, pid, lf_view_u8_sub(section, at + 5, length), registration);
		if (!ts_running(s))
		{
			return;
		}
		at += 5 + length;
	}

	s->pmt_read = true;
}

/* The program read is the association table's first, once its map is read; or, when another program's map has come
   round again without the first's, the first whose map was read - as in a recording of one program that kept the whole
   table. At the end of the scan's reach, any. */
static void ts_choose(ts_scan* s, bool last)
{
	bool again = false;
	const ts_program* chosen = NULL;
	size_t i;

	if (s->pmt_read || s->program_count == 0)
	{
		return;
	}

	for (i = 0; i < s->program_count; ++i)
	{
		if (s->programs[i].copies >= 2)
		{
			again = true;
		}
	}

	if (s->programs[0].map.len == 0 && !again && !last)
	{
		return;
	}

	for (i = 0; i < s->program_count && chosen == NULL; ++i)
	{
		if (s->programs[i].map.len != 0)
		{
			chosen = &s->programs[i];
		}
	}

	if (chosen == NULL)
	{
		return;
	}

	s->program = chosen->number;
	s->pmt_pid = chosen->pid;
	ts_read_pmt(s, chosen->map);
}

/* A program map section, kept for its program until one is chosen. */
static void ts_read_map(ts_scan* s, dd_view_u8 section, uint16_t pid)
{
	const uint16_t number = section.len >= 16 ? lf_load_be16(section.p + 3) : 0;
	ts_program* program;
	dd_slice_u8 copy;

	if (s->pmt_read || section.len < 16 || section.p[0] != 0x02 || !(section.p[1] & 0x80) || !(section.p[5] & 1) ||
	    lf_mpeg_crc32(section) != 0)
	{
		return;
	}
	if (12u + (lf_load_be16(section.p + 10) & 0x0FFFu) > section.len - 4)
	{
		return;
	}

	program = ts_find_program(s, number);
	if (program == NULL || program->pid != pid)
	{
		return;
	}

	++program->copies;
	if (program->map.len == 0)
	{
		copy = dd_arena_bytes(s->arena, section.len);
		if (copy.p == NULL)
		{
			ts_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
			return;
		}

		memcpy(copy.p, section.p, section.len);
		program->map = lf_view_u8_make(copy.p, section.len);
	}

	ts_choose(s, false);
}

/* A section that is complete goes to its target. */
static void ts_take(ts_scan* s, ts_target target, dd_view_u8 section)
{
	if (target.kind == TS_SECTION_PAT)
	{
		ts_read_pat(s, section);
	}
	else
	{
		ts_read_map(s, section, target.pid);
	}
}

static void ts_sections_reset(ts_sections* r)
{
	r->len = 0;
	r->active = false;
}

static void ts_sections_append(ts_scan* s, ts_sections* r, ts_target target, dd_view_u8 bytes)
{
	while (r->active && bytes.len != 0 && ts_running(s))
	{
		if (r->len < 3)
		{
			const size_t n = bytes.len < 3 - r->len ? bytes.len : 3 - r->len;

			memcpy(r->bytes + r->len, bytes.p, n);
			r->len += n;
			bytes = lf_view_u8_from(bytes, n);
			if (r->len < 3)
			{
				return;
			}

			/* A table id of 0xFF is stuffing: no section follows in this packet. */
			if (r->bytes[0] == 0xFF)
			{
				ts_sections_reset(r);
				return;
			}
		}

		{
			const size_t total = 3u + (lf_load_be16(r->bytes + 1) & 0x0FFFu);
			size_t n;

			if (total > LF_TS_MAX_SECTION)
			{
				ts_sections_reset(r);
				return;
			}

			n = bytes.len < total - r->len ? bytes.len : total - r->len;
			memcpy(r->bytes + r->len, bytes.p, n);
			r->len += n;
			bytes = lf_view_u8_from(bytes, n);
			if (r->len < total)
			{
				return;
			}

			ts_take(s, target, lf_view_u8_make(r->bytes, r->len));
			r->len = 0;
		}
	}
}

/* The payload of one packet's section: a start begins a section after the pointer field's bytes, which end the one in
   progress. */
static void ts_sections_add(ts_scan* s, ts_sections* r, ts_target target, dd_view_u8 payload, bool start)
{
	if (start)
	{
		size_t pointer;

		if (payload.len == 0)
		{
			return;
		}

		pointer = payload.p[0];
		payload = lf_view_u8_from(payload, 1);

		if (pointer > payload.len)
		{
			ts_sections_reset(r);
			return;
		}

		if (r->active)
		{
			ts_sections_append(s, r, target, lf_view_u8_make(payload.p, pointer));
		}
		r->len = 0;
		r->active = true;
		payload = lf_view_u8_from(payload, pointer);
	}

	if (r->active)
	{
		ts_sections_append(s, r, target, payload);
	}
}

static void ts_take_sections(ts_scan* s, ts_sections* sections, int32_t* counter, const uint8_t* p, dd_view_u8 bytes,
                             bool discontinuity, ts_target target)
{
	const ts_continuity c = ts_check_continuity(counter, p[3] & 0x0F, discontinuity);

	if (c == TS_CONTINUITY_DUPLICATE)
	{
		return;
	}
	if (c == TS_CONTINUITY_BROKEN)
	{
		ts_sections_reset(sections);
	}
	ts_sections_add(s, sections, target, bytes, (p[1] & 0x40) != 0);
}

/* The packet's payload, after any adaptation field; reads a PCR on the program's PCR PID. Empty when the packet has
   none, or is damaged. */
static dd_view_u8 ts_payload(ts_scan* s, const uint8_t* p, bool* discontinuity, bool tail)
{
	const uint16_t pid = (uint16_t)((p[1] & 0x1F) << 8 | p[2]);
	const uint32_t control = (uint32_t)p[3] >> 4 & 3u;
	size_t at = 4;

	*discontinuity = false;

	if ((control & 2u) != 0)
	{
		const size_t length = p[4];

		if (length > LF_TS_PACKET_SIZE - 5)
		{
			return lf_view_u8_make(NULL, 0);
		}

		if (length > 0)
		{
			*discontinuity = (p[5] & 0x80) != 0;

			if ((p[5] & 0x10) && length >= 7 && s->has_pcr_pid && s->pcr_pid == pid)
			{
				lf_es_clock_see(&s->pcr, lf_timestamp_line_place(&s->pcr_line, ts_read_pcr(p + 6)), 0);
				if (tail)
				{
					s->pcr_ended = true;
				}
			}
		}

		at = 5 + length;
	}

	if ((control & 1u) == 0 || at >= LF_TS_PACKET_SIZE)
	{
		return lf_view_u8_make(NULL, 0);
	}
	return lf_view_u8_make(p + at, LF_TS_PACKET_SIZE - at);
}

/* The bytes of a PES packet's payload, as its length field counts them. */
static uint64_t ts_payload_bytes(const lf_pes_header* h)
{
	return h->packet_length != 0 && 6u + h->packet_length > h->size ? 6u + h->packet_length - h->size : 0u;
}

static void ts_feed(ts_scan* s, ts_stream* t, dd_view_u8 bytes)
{
	lf_es_probe* probe;
	size_t index;

	if (!t->in_payload || bytes.len == 0)
	{
		return;
	}

	probe = t->to_core ? &t->core_probe : &t->probe;
	index = t->to_core ? t->core : t->index;
	lf_es_probe_add(probe, bytes, s->arena, &s->out->streams[index], &s->out->properties);
	t->in_payload = !probe->done;
}

static void ts_pes_bytes(ts_scan* s, ts_stream* t, dd_view_u8 bytes, bool start)
{
	size_t room;
	size_t take;
	lf_pes_header h;
	lf_pes_read read;
	lf_es_clock* clock;
	lf_es_probe* probe;

	if (start)
	{
		t->head_len = 0;
		t->in_header = true;
		t->in_payload = false;
	}

	if (!t->in_header)
	{
		if (t->in_payload)
		{
			ts_feed(s, t, bytes);
		}
		return;
	}

	room = LF_TS_MAX_PES_HEADER - t->head_len;
	take = bytes.len < room ? bytes.len : room;
	memcpy(t->head + t->head_len, bytes.p, take);
	t->head_len += take;

	read = lf_read_pes_header(lf_view_u8_make(t->head, t->head_len), false, &h);
	if (read == LF_PES_READ_SHORT_DATA && t->head_len < LF_TS_MAX_PES_HEADER)
	{
		return;
	}

	t->in_header = false;
	if (read != LF_PES_READ_OK || h.stream_id == 0xBE)
	{
		return;
	}

	t->to_core = t->has_core && h.has_extended_stream_id && h.extended_stream_id == LF_TS_TRUEHD_AC3_CORE;
	clock = t->to_core ? &t->core_clock : &t->clock;
	if (h.has_pts && t->timed)
	{
		lf_es_clock_see(clock, lf_timestamp_line_place(&s->pts, h.pts), ts_payload_bytes(&h));
	}

	probe = t->to_core ? &t->core_probe : &t->probe;
	t->in_payload = !probe->done;
	if (!t->in_payload)
	{
		return;
	}

	ts_feed(s, t, lf_view_u8_from(lf_view_u8_make(t->head, t->head_len), h.size));
	ts_feed(s, t, lf_view_u8_from(bytes, take));
}

/* Whether every audio and video stream has its header read and its first timestamp seen; subtitles and data, which may
   not appear for minutes, are not waited for. */
static bool ts_settled(const ts_scan* s)
{
	size_t i;

	if (!s->pmt_read)
	{
		return false;
	}

	for (i = 0; i < s->stream_count; ++i)
	{
		const ts_stream* t = &s->streams[i];

		if (!t->timed)
		{
			continue;
		}
		if (!t->probe.done || !t->clock.has_first)
		{
			return false;
		}
		if (t->has_core && !(t->core_probe.done && t->core_clock.has_first))
		{
			return false;
		}
	}

	return true;
}

/* Whether the tail has the last timestamp of every audio and video stream; without any timestamps, the PCR alone times
   the stream. */
static bool ts_tail_complete(const ts_scan* s)
{
	bool timed = false;
	size_t i;

	for (i = 0; i < s->stream_count; ++i)
	{
		const ts_stream* t = &s->streams[i];

		if (!t->timed)
		{
			continue;
		}

		if (t->clock.has_first)
		{
			timed = true;
			if (!t->ended)
			{
				return false;
			}
		}

		if (t->has_core && t->core_clock.has_first)
		{
			timed = true;
			if (!t->core_ended)
			{
				return false;
			}
		}
	}

	return timed || !s->pcr.has_first || s->pcr_ended;
}

/* Returns whether the walk goes on, after the packet has been read from the head. */
static bool ts_head_packet(ts_scan* s, const uint8_t* p)
{
	uint16_t pid;
	bool start;
	bool discontinuity = false;
	dd_view_u8 bytes;
	ts_stream* t;
	ts_continuity c;

	/* A packet the transport marks as damaged is not read. */
	if (p[1] & 0x80)
	{
		return true;
	}

	pid = (uint16_t)((p[1] & 0x1F) << 8 | p[2]);
	start = (p[1] & 0x40) != 0;
	bytes = ts_payload(s, p, &discontinuity, false);
	if (bytes.len == 0)
	{
		return !ts_settled(s);
	}

	if (pid == 0)
	{
		const ts_target target = {TS_SECTION_PAT, 0};

		ts_take_sections(s, &s->pat_sections, &s->pat_counter, p, bytes, discontinuity, target);
		return !ts_settled(s);
	}

	/* Until a program is chosen, the maps of every program the association table lists are read. */
	if (!s->pmt_read)
	{
		ts_map_source* map = ts_find_map(s, pid);

		if (map != NULL)
		{
			const ts_target target = {TS_SECTION_MAP, pid};

			ts_take_sections(s, &map->sections, &map->counter, p, bytes, discontinuity, target);
		}

		return !ts_settled(s);
	}

	if (s->by_pid[pid] < 0)
	{
		return true;
	}

	t = &s->streams[(size_t)s->by_pid[pid]];
	c = ts_check_continuity(&t->counter, p[3] & 0x0F, discontinuity);
	if (c == TS_CONTINUITY_DUPLICATE)
	{
		return true;
	}

	/* Lost packets leave the PES packet in progress incomplete; a scrambled payload cannot be read at all. */
	if (c == TS_CONTINUITY_BROKEN || (p[3] & 0xC0) != 0)
	{
		t->in_header = false;
		t->in_payload = false;
		if ((p[3] & 0xC0) != 0)
		{
			return true;
		}
	}

	ts_pes_bytes(s, t, bytes, start);
	return !ts_settled(s);
}

/* Reads a packet from the tail: only a PES header that fits in its first packet is read here. */
static void ts_tail_packet(ts_scan* s, const uint8_t* p)
{
	uint16_t pid;
	bool discontinuity = false;
	dd_view_u8 bytes;
	lf_pes_header h;
	ts_stream* t;
	bool core;

	if (p[1] & 0x80)
	{
		return;
	}

	pid = (uint16_t)((p[1] & 0x1F) << 8 | p[2]);
	bytes = ts_payload(s, p, &discontinuity, true);
	if (bytes.len == 0 || !(p[1] & 0x40) || (p[3] & 0xC0) != 0 || s->by_pid[pid] < 0)
	{
		return;
	}

	t = &s->streams[(size_t)s->by_pid[pid]];
	if (!t->timed)
	{
		return;
	}

	if (lf_read_pes_header(bytes, false, &h) != LF_PES_READ_OK || !h.has_pts)
	{
		return;
	}

	core = t->has_core && h.has_extended_stream_id && h.extended_stream_id == LF_TS_TRUEHD_AC3_CORE;
	lf_es_clock_see(core ? &t->core_clock : &t->clock, lf_timestamp_line_place(&s->pts, h.pts), ts_payload_bytes(&h));
	if (core)
	{
		t->core_ended = true;
	}
	else
	{
		t->ended = true;
	}
}

/* Whether the unit at this offset begins a packet that two more sync bytes follow, a packet apart; fewer at the file's
   end. */
static bool ts_synced(ts_scan* s, uint64_t unit)
{
	uint64_t k;

	if (!lf_file_contains(s->f, unit, s->unit))
	{
		return false;
	}

	for (k = 1; k <= 2; ++k)
	{
		const uint64_t next = unit + k * s->unit + s->prefix;

		if (next >= s->size)
		{
			break;
		}
		if (lf_file_u8(s->f, next) != LF_TS_SYNC_BYTE)
		{
			return false;
		}
	}

	return true;
}

/* The next unit at or after from that resynchronises, as FFmpeg does; else where the search's reach ends, for the scan
   to go on from. The search reads in pieces, each copied out: a borrowed view would not outlast the reads that check
   the sync bytes after it. */
static uint64_t ts_resync(ts_scan* s, uint64_t from, uint64_t end)
{
	const uint64_t limit = end < from + LF_TS_RESYNC_BYTES ? end : from + LF_TS_RESYNC_BYTES;
	uint8_t piece[LF_TS_RESYNC_PIECE];
	uint64_t at = from;

	while (at < limit && at + s->prefix < s->size && ts_running(s))
	{
		const uint64_t rest = s->size - at - s->prefix;
		const size_t n = rest < LF_TS_RESYNC_PIECE ? (size_t)rest : LF_TS_RESYNC_PIECE;
		size_t i;

		lf_file_read(s->f, at + s->prefix, lf_slice_u8_make(piece, n));
		for (i = 0; i < n && at + i < limit; ++i)
		{
			if (piece[i] == LF_TS_SYNC_BYTE && ts_synced(s, at + i))
			{
				return at + i;
			}
		}

		at += n;
	}

	return limit;
}

/* How many sync bytes run from first, a unit apart. */
static size_t ts_sync_run(const uint8_t* head, size_t size, size_t first, size_t unit)
{
	size_t count = 0;
	size_t at;

	for (at = first; at < size && head[at] == LF_TS_SYNC_BYTE; at += unit)
	{
		++count;
	}
	return count;
}

/* The packets identify finds: the sync byte every 188 bytes, every 192 after the 4-byte arrival time M2TS puts before
   each packet, or every 204 before the 16 bytes of parity DVB puts after. */
static void ts_find_packets(ts_scan* s)
{
	uint8_t head[9 * 204];
	size_t size;
	size_t longest = 0;
	size_t i;

	size = s->size < sizeof head ? (size_t)s->size : sizeof head;
	lf_file_read(s->f, 0, lf_slice_u8_make(head, size));

	/* From the start, the form with the longest run; 188 bytes where another is no longer. */
	for (i = 0; i < 3; ++i)
	{
		const size_t count = ts_sync_run(head, size, ts_layouts[i].prefix, ts_layouts[i].unit);

		if (count > longest)
		{
			longest = count;
			s->unit = ts_layouts[i].unit;
			s->prefix = ts_layouts[i].prefix;
		}
	}

	if (longest >= 2)
	{
		return;
	}

	/* A capture that began partway through a packet, from the first whole one: four sync bytes in a row tell it from a
	   stray 'G'. Begun within an arrival time, it reads from the next packet. */
	{
		size_t sync;

		for (sync = 1; sync < 204; ++sync)
		{
			for (i = 0; i < 3; ++i)
			{
				const ts_layout* l = &ts_layouts[i];

				if (ts_sync_run(head, size, sync, l->unit) < 4)
				{
					continue;
				}

				s->unit = l->unit;
				s->prefix = l->prefix;
				s->first = sync >= l->prefix ? sync - l->prefix : sync + l->unit - l->prefix;
				return;
			}
		}
	}

	ts_stop(s, DD_MALFORMED, (dd_string)DD_STR("no transport stream packets begin the file"));
}

/* Walks the packets from at to end, each read whole: the head's packets are read by head_packet, which says when to
   stop, and the tail's by tail_packet. Returns where the walk stopped. */
static uint64_t ts_walk(ts_scan* s, uint64_t at, uint64_t end, bool head)
{
	uint8_t packet[LF_TS_PACKET_SIZE];

	while (at < end && ts_running(s) && lf_file_contains(s->f, at, s->unit))
	{
		lf_file_read(s->f, at + s->prefix, lf_slice_u8_make(packet, sizeof packet));

		if (packet[0] != LF_TS_SYNC_BYTE)
		{
			at = ts_resync(s, at + 1, end);
			continue;
		}

		at += s->unit;
		if (head)
		{
			if (!ts_head_packet(s, packet))
			{
				break;
			}
		}
		else
		{
			ts_tail_packet(s, packet);
		}
	}

	return at;
}

/* Each audio and video stream's duration, and the file's, from the timestamps; without them, from the PCRs. */
static void ts_finish_timing(ts_scan* s)
{
	lf_timed_stream* timed = NULL;
	size_t count = 0;
	size_t cap = 0;
	size_t i;
	double duration;

	for (i = 0; i < s->stream_count; ++i)
	{
		const ts_stream* t = &s->streams[i];
		lf_timed_stream* slot = (lf_timed_stream*)lf_draft_push(s->arena, (void**)&timed, &count, &cap, sizeof *slot,
		                                                        _Alignof(lf_timed_stream));

		if (slot == NULL)
		{
			ts_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
			return;
		}

		slot->stream = &s->out->streams[t->index];
		slot->clock = t->clock;
		slot->end_ticks = lf_es_probe_end_ticks(&t->probe, slot->stream, t->clock.last_payload);

		if (t->has_core)
		{
			slot = (lf_timed_stream*)lf_draft_push(s->arena, (void**)&timed, &count, &cap, sizeof *slot,
			                                       _Alignof(lf_timed_stream));
			if (slot == NULL)
			{
				ts_stop(s, DD_LIMIT, dd_string_make(NULL, 0));
				return;
			}

			slot->stream = &s->out->streams[t->core];
			slot->clock = t->core_clock;
			slot->end_ticks = lf_es_probe_end_ticks(&t->core_probe, slot->stream, t->core_clock.last_payload);
		}
	}

	duration = lf_finish_pts_durations(timed, count);

	/* Scrambled payloads keep their PES headers from view, but never the PCRs. */
	if (!(duration > 0) && s->pcr.has_first && s->pcr.has_last && s->pcr.last > s->pcr.first)
	{
		duration = (double)(s->pcr.last - s->pcr.first) / (double)LF_MPEG_SYSTEM_TICKS_PER_SECOND;
	}

	s->out->duration = duration;
}

static void ts_structure(ts_scan* s, uint64_t head_end, uint64_t tail_start)
{
	dd_arena* arena = s->arena;
	lf_rows_draft* rows = &s->out->structure;
	const dd_string none = dd_string_make(NULL, 0);
	size_t i;
	char text[1024];

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Transport stream"), (dd_string)DD_STR("ts.summary"), true);
	(void)snprintf(text, sizeof text, "%" PRIu64 " bytes", (uint64_t)s->unit);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Packets"),
	                      s->prefix != 0 ? (dd_string)DD_STR("192 bytes: a 4-byte arrival time, then a 188-byte packet")
	                      : s->unit > 192 ? (dd_string)DD_STR("204 bytes: a 188-byte packet, then 16 bytes of parity")
	                                      : (dd_string)DD_STR("188 bytes"),
	                      dd_arena_string(arena, dd_string_cstr(text)), none);
	(void)snprintf(text, sizeof text, "offset %" PRIu64, (uint64_t)s->first);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("First packet"), dd_arena_string(arena, dd_string_cstr(text)),
	                      none, none);
	if (tail_start < s->size)
	{
		(void)snprintf(text, sizeof text, "%" PRIu64 " bytes from the start, and the last %" PRIu64,
		               (uint64_t)(head_end - s->first), (uint64_t)(s->size - tail_start));
	}
	else
	{
		(void)snprintf(text, sizeof text, "%" PRIu64 " bytes from the start", (uint64_t)(head_end - s->first));
	}
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Read"), dd_arena_string(arena, dd_string_cstr(text)), none,
	                      none);

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Program association table"), (dd_string)DD_STR("ts.pat"),
	                    false);
	(void)snprintf(text, sizeof text, "%" PRIu32, (uint32_t)s->transport_id);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Transport stream id"),
	                      dd_arena_string(arena, dd_string_cstr(text)), none, none);
	for (i = 0; i < s->pat_entry_count; ++i)
	{
		const ts_pat_entry* e = &s->pat_entries[i];

		if (e->program == 0)
		{
			(void)snprintf(text, sizeof text, "PID 0x%04" PRIX32, (uint32_t)e->pid);
			lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Network"),
			                      dd_arena_string(arena, dd_string_cstr(text)), none, none);
		}
		else
		{
			dd_string key;
			dd_string value;

			(void)snprintf(text, sizeof text, "Program %" PRIu32, (uint32_t)e->program);
			key = dd_arena_string(arena, dd_string_cstr(text));
			(void)snprintf(text, sizeof text, "map on PID 0x%04" PRIX32, (uint32_t)e->pid);
			value = dd_arena_string(arena, dd_string_cstr(text));
			lf_rows_add_structure(arena, rows, key, value, none, none);
		}
	}

	(void)snprintf(text, sizeof text, "Program %" PRIu32, (uint32_t)s->program);
	lf_rows_add_section(arena, rows, dd_arena_string(arena, dd_string_cstr(text)), (dd_string)DD_STR("ts.program"),
	                    false);
	(void)snprintf(text, sizeof text, "PID 0x%04" PRIX32 ", version %" PRIu32, (uint32_t)s->pmt_pid,
	               (uint32_t)s->pmt_version);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Program map"), dd_arena_string(arena, dd_string_cstr(text)),
	                      none, none);
	if (s->has_pcr_pid)
	{
		(void)snprintf(text, sizeof text, "PID 0x%04" PRIX32, (uint32_t)s->pcr_pid);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("PCR"), dd_arena_string(arena, dd_string_cstr(text)), none,
		                      none);
	}
	if (s->program_descriptors.len != 0)
	{
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Descriptors"), s->program_descriptors, none, none);
	}

	for (i = 0; i < s->stream_count; ++i)
	{
		const ts_stream* t = &s->streams[i];
		const lf_media_stream_draft* stream = &s->out->streams[t->index];
		const dd_string codec = stream->codec.len != 0 ? stream->codec : (dd_string)DD_STR("unknown");
		dd_string value;
		dd_string key;

		(void)snprintf(text, sizeof text, "stream type 0x%02" PRIX32 ", ", (uint32_t)t->stream_type);
		value = lf_media_text_parts(arena, (dd_string[]){dd_string_cstr(text), lf_media_printed(codec)}, 2);

		if (t->descriptors.len != 0)
		{
			value = lf_media_text_parts(arena,
			                            (dd_string[]){lf_media_printed(value), (dd_string)DD_STR("; "),
			                                          lf_media_printed(t->descriptors)},
			                            3);
		}

		(void)snprintf(text, sizeof text, "PID 0x%04" PRIX32, (uint32_t)t->pid);
		key = dd_arena_string(arena, dd_string_cstr(text));
		(void)snprintf(text, sizeof text, "0x%02" PRIX32, (uint32_t)t->stream_type);
		lf_rows_add_structure(arena, rows, key, value, dd_arena_string(arena, dd_string_cstr(text)), none);
	}

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Timing"), (dd_string)DD_STR("ts.timing"), false);

	if (s->pcr.has_first && s->pcr.has_last)
	{
		(void)snprintf(text, sizeof text, "%.3f s to %.3f s",
		               (double)s->pcr.first / (double)LF_MPEG_SYSTEM_TICKS_PER_SECOND,
		               (double)s->pcr.last / (double)LF_MPEG_SYSTEM_TICKS_PER_SECOND);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("PCR"), dd_arena_string(arena, dd_string_cstr(text)), none,
		                      none);
	}

	for (i = 0; i < s->stream_count; ++i)
	{
		const ts_stream* t = &s->streams[i];
		dd_string key;
		dd_string value;

		if (!t->clock.has_first || !t->clock.has_last)
		{
			continue;
		}
		(void)snprintf(text, sizeof text, "PID 0x%04" PRIX32 " PTS", (uint32_t)t->pid);
		key = dd_arena_string(arena, dd_string_cstr(text));
		(void)snprintf(text, sizeof text, "%.3f s to %.3f s", (double)t->clock.first / (double)LF_MPEG_TICKS_PER_SECOND,
		               (double)t->clock.last / (double)LF_MPEG_TICKS_PER_SECOND);
		value = dd_arena_string(arena, dd_string_cstr(text));
		lf_rows_add_structure(arena, rows, key, value, none, none);
	}

	lf_rows_finish_sections(arena, rows);
}

/* The whole scan: the packets found, the head read from the start, the association table and its map chosen, each
   stream's header finished, the tail read backwards in growing steps until every stream's last timestamp is found, then
   the timing and the structure. */
static dd_status ts_run(ts_scan* s)
{
	uint64_t head_end;
	uint64_t covered;
	size_t i;

	ts_find_packets(s);
	if (!ts_running(s))
	{
		return ts_result(s);
	}
	s->out->brand = s->prefix != 0 ? (dd_string)DD_STR("M2TS") : (dd_string)DD_STR("MPEG-TS");

	head_end = ts_walk(s, s->first, s->size < LF_MPEG_HEAD_BYTES ? s->size : LF_MPEG_HEAD_BYTES, true);
	if (!ts_running(s))
	{
		return ts_result(s);
	}

	ts_choose(s, true);
	if (!ts_running(s))
	{
		return ts_result(s);
	}
	if (!s->pat_read)
	{
		ts_stop(s, DD_MALFORMED, (dd_string)DD_STR("the transport stream has no program association table"));
		return ts_result(s);
	}
	if (!s->pmt_read)
	{
		ts_stop(s, DD_MALFORMED, (dd_string)DD_STR("the transport stream has no program map table"));
		return ts_result(s);
	}

	for (i = 0; i < s->stream_count; ++i)
	{
		ts_stream* t = &s->streams[i];

		lf_es_probe_finish(&t->probe, s->arena, &s->out->streams[t->index], &s->out->properties);
		if (t->has_core)
		{
			lf_es_probe_finish(&t->core_probe, s->arena, &s->out->streams[t->core], &s->out->properties);
		}
	}

	/* The tail, read backwards in growing steps until every stream's last timestamp is found. */
	covered = s->size;
	for (i = 0; i < 4; ++i)
	{
		const uint64_t step = lf_mpeg_tail_steps[i];
		uint64_t back;
		uint64_t from;
		uint64_t at;

		if (head_end >= covered || ts_tail_complete(s))
		{
			break;
		}

		back = s->size > step ? s->size - step : 0;
		from = head_end > back ? head_end : back;
		if (from >= covered)
		{
			continue;
		}

		at = s->first + (from - s->first + s->unit - 1) / s->unit * s->unit;
		ts_walk(s, at, covered, false);
		if (!ts_running(s))
		{
			return ts_result(s);
		}
		covered = from;
	}

	ts_finish_timing(s);
	if (!ts_running(s))
	{
		return ts_result(s);
	}
	if (s->inspect)
	{
		ts_structure(s, head_end, covered);
	}
	return ts_result(s);
}

dd_status lf_scan_mpeg_ts_media(lf_media_context* context)
{
	ts_scan s;
	dd_status status;

	memset(&s, 0, sizeof s);
	s.f = context->file;
	s.arena = context->arena;
	s.out = context->out;
	s.inspect = context->intent == LF_SCAN_INTENT_INSPECT;
	s.size = context->file->size;
	s.unit = LF_TS_PACKET_SIZE;
	s.pat_counter = -1;
	s.status = DD_OK;
	s.error_text = dd_string_make(NULL, 0);
	s.program_descriptors = dd_string_make(NULL, 0);
	lf_timestamp_line_init(&s.pts, LF_MPEG_TIMESTAMP_WRAP, LF_MPEG_TICKS_PER_SECOND);
	lf_timestamp_line_init(&s.pcr_line, LF_MPEG_SYSTEM_CLOCK_WRAP, LF_MPEG_SYSTEM_TICKS_PER_SECOND);

	status = ts_run(&s);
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
