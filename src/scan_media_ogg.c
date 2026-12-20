// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Scanning Ogg files: Vorbis, Opus, Speex, FLAC and Theora. The first page of each logical stream
// names its codec; its header packets, put together across pages, give its format and its comments; and the
// granule position of its last page, found from the end of the file, how long it plays. A chained file -
// links of streams one after another - is described by its first link alone.

#include "media_internal.h"
#include "scan_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* RFC 3533: a page is a 27-byte header, a table of up to 255 segment sizes, and the segments. */
enum
{
	page_header_size = 27,
	max_page_size = 27 + 255 + 255 * 255
};

/* Comments may carry pictures, base64-coded, so a header packet is put together up to this size. */
static const size_t max_packet = (size_t)16 * 1024 * 1024;
/* The first chunk of a stream's packet arena: most header packets are a few hundred bytes, and a stream holds nothing
   once its packet ends. */
static const size_t packet_chunk = 4096;
/* How far the first pages are walked for the streams' headers. */
static const uint64_t max_header_walk = 2 * (uint64_t)16 * 1024 * 1024;
/* Pages in a row that bring no stream a header before the walk gives up on what is missing. */
enum
{
	max_idle_pages = 64
};
/* How far from the end the streams' last pages are looked for. */
static const uint64_t max_tail = 1024 * 1024;
/* The most a scan checks the CRC of, pages and candidates that fail alike: the header walk and the tail twice over. A
   capture pattern can claim a whole page wherever it lies, so a file of them would otherwise cost a page's CRC for
   every few bytes it holds. */
static const uint64_t max_checked = 2 * ((2 * (uint64_t)16 * 1024 * 1024) + (1024 * 1024));
/* The granule position of a page on which no packet ends. */
static const uint64_t no_granule = ~(uint64_t)0;
/* As many logical streams as FFmpeg reads by default. Past that a file is made to be slow: each page searches every
   stream, so beginning pages alone would cost the square of their number. */
enum
{
	max_streams = 1000
};
enum
{
	continued_page = 1,
	first_page = 2
};
static const size_t no_position = (size_t)-1;

typedef enum ogg_codec
{
	ogg_unknown,
	ogg_skeleton,
	ogg_vorbis,
	ogg_opus,
	ogg_flac,
	ogg_theora,
	ogg_speex
} ogg_codec;

typedef struct ogg_page
{
	uint8_t flags;
	uint64_t granule;
	uint32_t serial;
	dd_view_u8 lacing;
	dd_view_u8 body;
	uint64_t body_offset;
} ogg_page;

/* A logical stream: the packet being put together while its headers are read, and what its headers and its last page
   say. */
typedef struct ogg_stream
{
	uint32_t serial;
	/* FFmpeg's number for it: its place among the streams that begin the file, Skeleton included. */
	uint64_t id;
	ogg_codec kind;
	/* Where it is in the result's streams; a Skeleton stream is not listed there. */
	size_t index;

	/* The packet being put together, while its headers are read: its bytes, where it begins, whether it runs onto
	   another page, and its first two bytes. Its bytes are staged in packets, the stream's own arena, since a packet
	   runs across pages while the others' are read; the arena is restored to packet_mark when the packet is consumed or
	   dropped, so a packet holds memory only while it is read. */
	uint8_t* packet;
	size_t packet_len;
	size_t packet_cap;
	dd_arena packets;
	dd_arena_mark packet_mark;
	bool in_packet;
	bool oversized;
	bool split;
	uint64_t packet_offset;
	uint8_t head[2];
	size_t head_size;

	size_t headers;
	bool headers_done;
	/* Whether the first page of data has said where the stream starts, as Opus and Theora need. */
	bool start_known;
	/* In granule units: samples, or Theora frames. */
	uint64_t start;

	uint32_t sample_rate;
	uint32_t pre_skip;
	double frame_rate;
	uint32_t granule_shift;
	/* Theora before 3.2.1 numbered its frames from 0. */
	bool zero_based;
	/* The header packets the Ogg FLAC mapping announces after its first, 0 when it does not say. */
	uint32_t flac_headers;

	uint64_t last_granule;
} ogg_stream;

typedef struct ogg_scan
{
	lf_media_context* context;
	lf_file* file;
	dd_arena* arena;
	lf_media_draft* out;
	/* The CRC-32 Ogg checks a page with: polynomial 0x04C11DB7, from zero, most significant bit first. */
	uint32_t crc_table[256];
	ogg_stream* streams;
	size_t stream_count;
	size_t stream_cap;
	dd_allocator packets_alloc; /* where a stream's packets grow when the scan's arena is fixed */
} ogg_scan;

/* A string's bytes as a C string for a format's %.*s; empty for a string that has none. */
static const char* text_of(dd_string s)
{
	return s.len != 0 ? (const char*)s.p : "";
}

static const char* ogg_failure_text(dd_status status)
{
	if (status == DD_TRUNCATED)
	{
		return "read past the end of the file";
	}
	if (status == DD_IO)
	{
		return "the file could not be read";
	}
	if (status == DD_TOO_LARGE)
	{
		return "read too large to hold";
	}
	return "the scan ran out of memory";
}

/* The scan's failure, with its text: the file's when the file has failed, which a malformed read could not tell apart
   from the scan's own. */
static dd_status ogg_fail(lf_media_context* context, dd_status status, const char* text)
{
	lf_media_draft* out = context->out;

	if (!lf_file_ok(context->file))
	{
		status = context->file->failed;
		text = ogg_failure_text(status);
	}

	out->error_status = status;
	out->error_text = dd_string_cstr(text);
	return status;
}

static uint64_t load_le64(const uint8_t* p)
{
	return ((uint64_t)lf_load_le32(p + 4) << 32) | lf_load_le32(p);
}

static void build_crc_table(uint32_t table[256])
{
	uint32_t i;

	for (i = 0; i < 256; ++i)
	{
		uint32_t c = i << 24;
		uint32_t k;

		for (k = 0; k < 8; ++k)
		{
			c = (c & 0x80000000u) != 0 ? (c << 1) ^ 0x04C11DB7u : c << 1;
		}
		table[i] = c;
	}
}

/* The page at the start of bytes, when it is whole, of version 0, and its CRC matches: the bytes it takes, else 0. What
   it checks counts against the scan's max_checked, and none is checked past it. */
static size_t parse_page(dd_view_u8 bytes, ogg_page* p, uint64_t* checked, const uint32_t* crc_table)
{
	size_t segments;
	size_t body;
	size_t length;
	uint32_t crc = 0;
	size_t i;

	if (bytes.len < page_header_size || !lf_starts_with(bytes, (dd_string)DD_STR("OggS")) || bytes.p[4] != 0)
	{
		return 0;
	}

	segments = bytes.p[26];
	if (bytes.len < page_header_size + segments)
	{
		return 0;
	}

	body = 0;
	for (i = 0; i < segments; ++i)
	{
		body += bytes.p[page_header_size + i];
	}

	length = page_header_size + segments + body;
	if (bytes.len < length || *checked >= max_checked)
	{
		return 0;
	}
	*checked += length;

	for (i = 0; i < length; ++i)
	{
		const uint32_t b = i >= 22 && i < 26 ? 0 : bytes.p[i];
		crc = (crc << 8) ^ crc_table[((crc >> 24) ^ b) & 0xFF];
	}

	if (crc != lf_load_le32(bytes.p + 22))
	{
		return 0;
	}

	p->flags = bytes.p[5];
	p->granule = load_le64(bytes.p + 6);
	p->serial = lf_load_le32(bytes.p + 14);
	p->lacing = lf_view_u8_sub(bytes, page_header_size, segments);
	p->body = lf_view_u8_sub(bytes, page_header_size + segments, body);
	return length;
}

/* The next capture pattern at or after from; none when there is none. */
static size_t find_capture(dd_view_u8 bytes, size_t from)
{
	size_t i;

	for (i = from; i + 4 <= bytes.len; ++i)
	{
		if (bytes.p[i] == 'O' && bytes.p[i + 1] == 'g' && bytes.p[i + 2] == 'g' && bytes.p[i + 3] == 'S')
		{
			return i;
		}
	}

	return no_position;
}

/* The page at offset, read in steps - its header, its segment table, then the page - so that no more is read than it
   takes; 0 when it is not a whole page that checks. */
static size_t read_page(lf_file* f, uint64_t offset, ogg_page* p, uint64_t* checked, const uint32_t* crc_table)
{
	size_t segments;
	size_t length;
	size_t read;

	if (!lf_file_contains(f, offset, page_header_size))
	{
		return 0;
	}

	segments = lf_file_u8(f, offset + 26);
	if (!lf_file_contains(f, offset, page_header_size + segments))
	{
		return 0;
	}

	length = page_header_size + segments;
	if (segments != 0)
	{
		const dd_view_u8 table = lf_file_view(f, offset + page_header_size, segments);
		size_t i;

		if (!lf_file_ok(f))
		{
			return 0;
		}
		for (i = 0; i < segments; ++i)
		{
			length += table.p[i];
		}
	}

	if (!lf_file_contains(f, offset, length))
	{
		return 0;
	}

	read = parse_page(lf_file_view(f, offset, length), p, checked, crc_table);
	p->body_offset = offset + page_header_size + segments;
	return read;
}

/* The codec a stream's first packet names: the codec, and its kind is timed when it plays for a time. */
static bool stream_timed(const ogg_stream* s)
{
	return s->kind >= ogg_vorbis;
}

static bool stream_done(const ogg_stream* s)
{
	return s->headers_done && s->start_known;
}

/* The samples an Opus packet decodes to, from its TOC byte and the frame count that may follow it (RFC 6716, 3.1). */
static uint64_t opus_samples(const ogg_stream* s)
{
	uint32_t config;
	uint32_t frame;
	uint32_t code;
	uint32_t frames;

	if (s->head_size == 0)
	{
		return 0;
	}

	config = s->head[0] >> 3u;
	if (config < 12)
	{
		const uint32_t scaled = 960u * (config & 3);
		frame = scaled > 480u ? scaled : 480u;
	}
	else
	{
		frame = config < 16 ? 480u << (config & 1) : 120u << (config & 3);
	}

	code = s->head[0] & 3u;
	frames = code == 0 ? 1 : code < 3 ? 2 : s->head_size > 1 ? (s->head[1] & 0x3Fu) : 0;
	return (uint64_t)frame * frames;
}

/* A Theora granule position as a count of frames: the last keyframe's number in its high bits, and the frames since in
   the low ones. */
static uint64_t theora_frames(const ogg_stream* s, uint64_t granule)
{
	return (granule >> s->granule_shift) + (granule & (((uint64_t)1 << s->granule_shift) - 1)) +
	       (s->zero_based ? 1 : 0);
}

static size_t find_stream(const ogg_scan* sc, uint32_t serial)
{
	size_t i;

	for (i = 0; i < sc->stream_count; ++i)
	{
		if (sc->streams[i].serial == serial)
		{
			return i;
		}
	}

	return sc->stream_count;
}

/* A stream begins: its first packet names its codec, and the stream is listed in the result unless it is a Skeleton. */
static void begin_stream(ogg_scan* sc, const ogg_page* p, uint64_t id, ogg_stream* s)
{
	static const char* const names[] = {"", "", "vorbis", "opus", "flac", "theora", "speex"};
	const dd_view_u8 b = p->body;
	lf_media_stream_draft* m;

	memset(s, 0, sizeof *s);
	s->serial = p->serial;
	s->id = id;
	s->index = no_position;
	s->last_granule = no_granule;

	if (lf_starts_with(b, (dd_string)DD_STR("\x01vorbis")))
	{
		s->kind = ogg_vorbis;
	}
	else if (lf_starts_with(b, (dd_string)DD_STR("OpusHead")))
	{
		s->kind = ogg_opus;
	}
	else if (lf_starts_with(b, (dd_string)DD_STR("\x7F"
	                                             "FLAC")))
	{
		s->kind = ogg_flac;
	}
	else if (lf_starts_with(b, (dd_string)DD_STR("\x80theora")))
	{
		s->kind = ogg_theora;
	}
	else if (lf_starts_with(b, (dd_string)DD_STR("Speex   ")))
	{
		s->kind = ogg_speex;
	}
	else if (lf_starts_with(b, dd_string_make((const uint8_t*)"fishead\0", 8)))
	{
		s->kind = ogg_skeleton;
	}

	s->headers_done = !stream_timed(s);
	s->start_known = s->kind != ogg_opus && s->kind != ogg_theora;
	if (s->kind == ogg_skeleton)
	{
		return;
	}

	m = lf_media_stream_push(sc->arena, sc->out);
	if (m == NULL)
	{
		return;
	}

	m->id = id;
	m->codec = dd_string_cstr(names[(size_t)s->kind]);
	m->kind = s->kind == ogg_theora ? LF_MEDIA_STREAM_KIND_VIDEO
	          : stream_timed(s)     ? LF_MEDIA_STREAM_KIND_AUDIO
	                                : LF_MEDIA_STREAM_KIND_DATA;
	s->index = sc->out->stream_count - 1;
}

static void take_audio_header(ogg_stream* s, const lf_audio_header* a, lf_media_stream_draft* m)
{
	if (m != NULL)
	{
		lf_apply_audio_header(a, &m->audio);
		m->bit_rate = a->bit_rate;
	}

	s->sample_rate = a->sample_rate;
}

static bool push_picture(dd_arena* arena, lf_media_draft* out, const lf_media_picture_draft* picture)
{
	lf_media_picture_draft* slot = (lf_media_picture_draft*)lf_draft_push(arena, (void**)&out->pictures,
	                                                                      &out->picture_count, &out->picture_cap,
	                                                                      sizeof(lf_media_picture_draft),
	                                                                      _Alignof(lf_media_picture_draft));
	if (slot == NULL)
	{
		return false;
	}

	*slot = *picture;
	return true;
}

/* A header packet - or what was taken for one - of a stream whose headers are being read, at offset in the file when it
   lies there whole. True when it turns out to be the first packet of data. */
static bool take_header(ogg_scan* sc, ogg_stream* s, dd_view_u8 packet, uint64_t offset)
{
	const size_t number = s->headers++;
	lf_media_stream_draft* m = s->index == no_position ? NULL : &sc->out->streams[s->index];

	switch (s->kind)
	{
	case ogg_vorbis:
		if (number == 0)
		{
			lf_audio_header a;

			memset(&a, 0, sizeof a);
			if (lf_parse_vorbis_header(packet, sc->arena, &a))
			{
				take_audio_header(s, &a, m);
			}
			return false;
		}

		if (lf_starts_with(packet, (dd_string)DD_STR("\x03vorbis")))
		{
			(void)lf_read_vorbis_comments(lf_view_u8_from(packet, 7), sc->arena, sc->out);
		}
		s->headers_done = true;
		return false;

	case ogg_opus:
		if (number == 0)
		{
			lf_audio_header a;
			uint32_t pre_skip = 0;

			memset(&a, 0, sizeof a);
			if (lf_parse_opus_head(packet, sc->arena, &a, &pre_skip))
			{
				take_audio_header(s, &a, m);
				s->pre_skip = pre_skip;
			}

			return false;
		}

		s->headers_done = true;
		if (!lf_starts_with(packet, (dd_string)DD_STR("OpusTags")))
		{
			return packet.len != 0;
		}
		(void)lf_read_vorbis_comments(lf_view_u8_from(packet, 8), sc->arena, sc->out);
		return false;

	case ogg_flac:
		if (number == 0)
		{
			/* The mapping's own header - 0x7F "FLAC", its version, the count of header packets after it - then "fLaC"
			   and the STREAMINFO block with its block header. */
			if (packet.len >= 51 && packet.p[5] == 1 &&
			    lf_starts_with(lf_view_u8_from(packet, 9), (dd_string)DD_STR("fLaC")))
			{
				lf_audio_header a;
				uint64_t total_samples = 0;

				memset(&a, 0, sizeof a);
				s->flac_headers = lf_load_be16(packet.p + 7);
				if (lf_parse_flac_streaminfo(lf_view_u8_sub(packet, 17, 34), sc->arena, &a, &total_samples))
				{
					take_audio_header(s, &a, m);
				}
			}

			return false;
		}

		/* A frame's sync code: the metadata blocks have ended. */
		if (packet.len < 4 || packet.p[0] == 0xFF)
		{
			s->headers_done = true;
			return packet.len != 0;
		}

		if ((packet.p[0] & 0x7F) == 4)
		{
			(void)lf_read_vorbis_comments(lf_view_u8_from(packet, 4), sc->arena, sc->out);
		}
		else if ((packet.p[0] & 0x7F) == 6)
		{
			/* Located when the packet lies whole in the file, as long as the picture lies inside it. */
			const dd_view_u8 block = lf_view_u8_from(packet, 4);
			const uint64_t located = offset != 0 ? offset + 4 : 0;
			lf_media_picture_draft picture;

			memset(&picture, 0, sizeof picture);
			if (lf_read_flac_picture(block, located, sc->arena, &picture))
			{
				const lf_byte_range place = picture.location;
				const bool inside = located == 0 || (place.offset >= located && place.offset - located <= block.len &&
				                                     place.size <= block.len - (place.offset - located));
				if (inside)
				{
					(void)push_picture(sc->arena, sc->out, &picture);
				}
			}
		}

		s->headers_done = (packet.p[0] & 0x80) != 0 || (s->flac_headers != 0 && number >= s->flac_headers);
		return false;

	case ogg_theora:
		if (number == 0)
		{
			lf_video_header v;

			lf_video_header_reset(&v);
			if (lf_parse_theora_header(packet, sc->arena, &v))
			{
				if (m != NULL)
				{
					lf_apply_video_header(&v, &m->video);
				}
				s->frame_rate = v.frame_rate;
			}

			/* The version, and the keyframe shift that splits a granule position (Theora 6.2). */
			if (packet.len >= 42)
			{
				s->zero_based = (((uint32_t)packet.p[7] << 16) | ((uint32_t)packet.p[8] << 8) | packet.p[9]) < 0x030201;
				s->granule_shift = ((packet.p[40] & 3u) << 3) | (packet.p[41] >> 5);
			}

			return false;
		}

		/* A packet without the header bit is the first frame; an empty one repeats a frame. */
		if (packet.len == 0 || !(packet.p[0] & 0x80))
		{
			s->headers_done = true;
			return true;
		}

		if (lf_starts_with(packet, (dd_string)DD_STR("\x81theora")))
		{
			(void)lf_read_vorbis_comments(lf_view_u8_from(packet, 7), sc->arena, sc->out);
		}
		s->headers_done = number >= 2;
		return false;

	case ogg_speex:
		if (number == 0)
		{
			lf_audio_header a;

			memset(&a, 0, sizeof a);
			if (lf_parse_speex_header(packet, sc->arena, &a))
			{
				take_audio_header(s, &a, m);
			}
			return false;
		}

		(void)lf_read_vorbis_comments(packet, sc->arena, sc->out);
		s->headers_done = true;
		return false;

	case ogg_unknown:
	case ogg_skeleton: s->headers_done = true; return false;
	}
	return false;
}

/* Makes room in a stream's packet for needed bytes, in the stream's arena: the buffer grows by doubling up to the
   largest packet. */
static bool packet_reserve(ogg_stream* s, size_t needed)
{
	size_t cap;
	uint8_t* grown;

	if (needed <= s->packet_cap)
	{
		return true;
	}

	cap = s->packet_cap == 0 ? 256 : s->packet_cap;
	while (cap < needed)
	{
		cap *= 2;
	}
	if (cap > max_packet)
	{
		cap = max_packet;
	}

	grown = (uint8_t*)dd_arena_grow(&s->packets, s->packet, s->packet_cap, cap, 1);
	if (grown == NULL)
	{
		return false;
	}

	s->packet = grown;
	s->packet_cap = cap;
	return true;
}

static bool packet_append(ogg_stream* s, dd_view_u8 bytes)
{
	if (!packet_reserve(s, s->packet_len + bytes.len))
	{
		return false;
	}
	if (bytes.len != 0)
	{
		memcpy(s->packet + s->packet_len, bytes.p, bytes.len);
	}
	s->packet_len += bytes.len;
	return true;
}

/* Gives back a stream's packet bytes: its arena is restored to where it stood when the packet began, which frees all
   the packet took. */
static void drop_packet(ogg_stream* s)
{
	lf_media_restore(&s->packets, s->packet_mark);
	s->packet = NULL;
	s->packet_len = 0;
	s->packet_cap = 0;
}

/* Frees every stream's packet arena, carrying a failure in one to the scan's arena. A walk can end with a packet in
   progress, which nothing reads after it. */
static void free_packets(ogg_scan* sc)
{
	size_t i;

	for (i = 0; i < sc->stream_count; ++i)
	{
		lf_media_free_temp(sc->arena, &sc->streams[i].packets);
	}
}

/* One page of a stream whose headers are being read. Its segments make packets: header packets are read as they end,
   and for Opus and Theora the first page on which data ends says where the stream starts, as FFmpeg reckons it - the
   page's granule position less what its packets hold. */
static void take_page(ogg_scan* sc, ogg_stream* s, const ogg_page* p)
{
	size_t segment = 0;
	size_t at = 0;
	uint64_t held = 0;
	uint32_t data_packets = 0;

	if ((p->flags & continued_page) != 0)
	{
		/* The rest of a packet that began on a page not read is passed over. */
		while (!s->in_packet && segment < p->lacing.len)
		{
			const size_t length = p->lacing.p[segment++];
			at += length;
			if (length < 255)
			{
				break;
			}
		}
	}
	else if (s->in_packet)
	{
		/* The packet in progress never ended. */
		drop_packet(s);
		s->in_packet = false;
	}

	for (; segment < p->lacing.len; ++segment)
	{
		const size_t length = p->lacing.p[segment];
		const dd_view_u8 bytes = lf_view_u8_sub(p->body, at, length);
		size_t i;

		at += length;

		if (!s->in_packet)
		{
			s->in_packet = true;
			s->packet_mark = dd_arena_save(&s->packets);
			s->oversized = false;
			s->split = false;
			s->packet_offset = p->body_offset + (at - length);
			s->head_size = 0;
		}

		for (i = 0; i < bytes.len && s->head_size < 2; ++i)
		{
			s->head[s->head_size++] = bytes.p[i];
		}

		if (!s->headers_done && !s->oversized)
		{
			if (s->packet_len + length > max_packet)
			{
				drop_packet(s);
				s->oversized = true;
			}
			else
			{
				(void)packet_append(s, bytes);
			}
		}

		if (length == 255)
		{
			continue;
		}

		{
			bool data = s->headers_done;

			if (!data)
			{
				const dd_view_u8 packet = s->oversized ? lf_view_u8_make(NULL, 0)
				                                       : lf_view_u8_make(s->packet, s->packet_len);
				data = take_header(sc, s, packet, s->split ? 0 : s->packet_offset);
			}

			if (data)
			{
				++data_packets;
				held += s->kind == ogg_opus ? opus_samples(s) : 1;
			}
		}

		drop_packet(s);
		s->in_packet = false;
	}

	if (s->in_packet)
	{
		s->split = true;
	}

	if (s->headers_done && !s->start_known && data_packets != 0)
	{
		s->start_known = true;

		if (p->granule < ((uint64_t)1 << 63))
		{
			const uint64_t end = s->kind == ogg_theora ? theora_frames(s, p->granule) : p->granule;
			s->start = end > held ? end - held : 0;
		}
	}
}

/* The granule positions of the pages that begin in [from, stop), read from bytes that run to `to` so that the last of
   them is whole: each stream that has none yet takes the last of its own. A page of a stream that did not begin the
   file belongs to a later link, and so does a stream's first page after the first link's: links joined end to end may
   reuse a serial number. */
static void read_last_pages(ogg_scan* sc, uint64_t from, uint64_t to, uint64_t stop, uint64_t first_link_begun,
                            bool* chained, uint64_t* checked)
{
	const size_t n = sc->stream_count;
	const dd_view_u8 bytes = lf_file_view(sc->file, from, (size_t)(to - from));
	/* Taken after the view: the file's window may grow in the arena, and a restore must not free it. */
	const dd_arena_mark mark = dd_arena_save(sc->arena);
	uint64_t* found;
	size_t at;
	size_t i;

	if (!lf_file_ok(sc->file))
	{
		return;
	}

	found = (uint64_t*)dd_arena_array(sc->arena, n, sizeof *found, _Alignof(uint64_t));
	if (found == NULL && n != 0)
	{
		lf_media_restore(sc->arena, mark);
		return;
	}
	for (i = 0; i < n; ++i)
	{
		found[i] = no_granule;
	}

	for (at = 0; at < bytes.len && from + at < stop && *checked < max_checked;)
	{
		ogg_page p;
		size_t length;
		size_t idx;

		memset(&p, 0, sizeof p);
		p.granule = no_granule;
		length = bytes.p[at] == 'O' ? parse_page(lf_view_u8_from(bytes, at), &p, checked, sc->crc_table) : 0;

		if (length == 0)
		{
			++at;
			continue;
		}

		idx = find_stream(sc, p.serial);

		if (idx == n || ((p.flags & first_page) && from + at >= first_link_begun))
		{
			*chained = true;
		}
		else if (p.granule != no_granule && p.granule != 0 && p.granule < ((uint64_t)1 << 63))
		{
			found[idx] = p.granule;
		}

		at += length;
	}

	for (i = 0; i < n; ++i)
	{
		if (sc->streams[i].last_granule == no_granule)
		{
			sc->streams[i].last_granule = found[i];
		}
	}

	lf_media_restore(sc->arena, mark);
}

/* How long a stream plays, by its last granule position. Vorbis, FLAC and Speex are timed from position 0, as
   Diffractor's FFmpeg times them; Opus and Theora from where their first page of data starts them, the start FFmpeg
   reckons for those two. */
static double stream_duration(const ogg_stream* s)
{
	const uint64_t g = s->last_granule;

	if (g == no_granule)
	{
		return 0;
	}

	switch (s->kind)
	{
	case ogg_vorbis:
	case ogg_flac:
	case ogg_speex: return s->sample_rate != 0 ? (double)g / s->sample_rate : 0;
	case ogg_opus:
		/* RFC 7845, 4: the samples the pre-skip discards are not played. */
		return g > s->start && g - s->start > s->pre_skip ? (double)(g - s->start - s->pre_skip) / 48000 : 0;
	case ogg_theora:
	{
		const uint64_t frames = theora_frames(s, g);
		return frames > s->start && s->frame_rate > 0 ? (double)(frames - s->start) / s->frame_rate : 0;
	}
	case ogg_unknown:
	case ogg_skeleton: return 0;
	}
	return 0;
}

dd_status lf_scan_ogg_media(lf_media_context* context)
{
	static const char* const names[] = {"unknown", "Skeleton", "Vorbis", "Opus", "FLAC", "Theora", "Speex"};
	ogg_scan sc;
	lf_file* f = context->file;
	dd_arena* arena = context->arena;
	lf_media_draft* out = context->out;
	const bool inspect = context->intent == LF_SCAN_INTENT_INSPECT;
	const uint64_t size = f->size;
	bool chained = false;
	bool group_closed = false;
	uint32_t idle = 0;
	uint64_t offset = 0;
	uint64_t header_pages = 0;
	/* Where the first page that begins no stream lies: past it, a page that begins one begins a later link. */
	uint64_t first_link_begun = size;
	uint64_t checked = 0;
	uint64_t scanned;
	uint64_t tail;
	size_t i;

	memset(&sc, 0, sizeof sc);
	sc.context = context;
	sc.file = f;
	sc.arena = arena;
	sc.out = out;
	build_crc_table(sc.crc_table);

	/* The first pages: each stream's beginning, then its headers. */
	while (offset < size && offset < max_header_walk)
	{
		ogg_page p;
		size_t length;
		uint64_t page_offset;
		size_t idx;

		memset(&p, 0, sizeof p);
		length = read_page(f, offset, &p, &checked, sc.crc_table);

		if (length == 0)
		{
			size_t next;

			if (checked >= max_checked)
			{
				break;
			}

			/* Not a whole page that checks: on to the next capture pattern, as FFmpeg resynchronises. */
			{
				const uint64_t window = size - offset < max_page_size ? size - offset : max_page_size;
				next = find_capture(lf_file_view(f, offset, (size_t)window), 1);
			}

			if (next == no_position)
			{
				break;
			}
			offset += next;
			continue;
		}

		page_offset = offset;
		offset += length;
		++header_pages;

		if (p.flags & first_page)
		{
			/* Every stream of a link begins before any page of data, so one that begins later starts the next link. */
			if (group_closed)
			{
				chained = true;
				break;
			}

			if (find_stream(&sc, p.serial) == sc.stream_count)
			{
				ogg_stream* slot;
				ogg_stream begun;

				if (sc.stream_count >= max_streams)
				{
					break;
				}

				begin_stream(&sc, &p, sc.stream_count, &begun);
				slot = (ogg_stream*)lf_draft_push(arena, (void**)&sc.streams, &sc.stream_count, &sc.stream_cap,
				                                  sizeof(ogg_stream), _Alignof(ogg_stream));
				if (slot == NULL)
				{
					free_packets(&sc);
					return ogg_fail(context, DD_LIMIT, "the scan ran out of memory");
				}
				*slot = begun;
				lf_temp_arena_init(&slot->packets, arena, &sc.packets_alloc, packet_chunk);
			}
		}
		else if (!group_closed)
		{
			group_closed = true;
			first_link_begun = page_offset;
		}

		idx = find_stream(&sc, p.serial);

		if (idx != sc.stream_count && !stream_done(&sc.streams[idx]))
		{
			take_page(&sc, &sc.streams[idx], &p);
			idle = 0;
		}
		else if (group_closed && ++idle > max_idle_pages)
		{
			break;
		}

		if (group_closed)
		{
			bool all = true;

			for (i = 0; i < sc.stream_count; ++i)
			{
				if (!stream_done(&sc.streams[i]))
				{
					all = false;
				}
			}

			if (all)
			{
				break;
			}
		}
	}

	free_packets(&sc);
	if (!lf_file_ok(f))
	{
		return ogg_fail(context, f->failed, "");
	}
	if (sc.stream_count == 0)
	{
		return ogg_fail(context, DD_MALFORMED, "no Ogg stream begins in the file");
	}

	/* The last pages, from the end: the last page's worth of bytes, then twice as much each time a stream that plays
	   for a time has yet to be found. */
	scanned = size;
	tail = size < max_page_size ? size : max_page_size;

	for (;;)
	{
		bool missing = false;
		uint64_t from;
		uint64_t to;
		uint64_t wider;

		for (i = 0; i < sc.stream_count; ++i)
		{
			if (stream_timed(&sc.streams[i]) && sc.streams[i].last_granule == no_granule)
			{
				missing = true;
			}
		}

		if (chained || !missing)
		{
			break;
		}

		from = size - tail;
		to = scanned + max_page_size < size ? scanned + max_page_size : size;
		read_last_pages(&sc, from, to, scanned, first_link_begun, &chained, &checked);
		scanned = from;

		wider = size;
		if (tail * 2 < wider)
		{
			wider = tail * 2;
		}
		if (max_tail < wider)
		{
			wider = max_tail;
		}
		if (wider <= tail)
		{
			break;
		}
		tail = wider;
	}

	if (!lf_file_ok(f))
	{
		return ogg_fail(context, f->failed, "");
	}

	if (!chained)
	{
		for (i = 0; i < sc.stream_count; ++i)
		{
			if (sc.streams[i].index != no_position)
			{
				out->streams[sc.streams[i].index].duration = stream_duration(&sc.streams[i]);
			}
		}
	}

	out->brand = dd_string_cstr("Ogg");

	if (inspect)
	{
		const dd_string none = dd_string_make(NULL, 0);
		char buf[256];

		lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Streams"), (dd_string)DD_STR("ogg.streams"),
		                    true);

		for (i = 0; i < sc.stream_count; ++i)
		{
			const ogg_stream* s = &sc.streams[i];
			dd_string value;

			snprintf(buf, sizeof buf, "serial 0x%08" PRIx32 ", %s", s->serial, names[(size_t)s->kind]);
			value = dd_arena_string(arena, dd_string_cstr(buf));

			if (s->last_granule != no_granule)
			{
				snprintf(buf, sizeof buf, "%.*s, last granule position %" PRIu64, (int)value.len, text_of(value),
				         s->last_granule);
				value = dd_arena_string(arena, dd_string_cstr(buf));
			}

			snprintf(buf, sizeof buf, "Stream %" PRIu64, s->id);
			lf_rows_add_structure(arena, &out->structure, dd_arena_string(arena, dd_string_cstr(buf)), value, none,
			                      none);
		}

		lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Pages"), (dd_string)DD_STR("ogg.pages"), false);
		snprintf(buf, sizeof buf, "%" PRIu64 " pages, offset 0 to %" PRIu64, header_pages, offset);
		lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Headers"),
		                      dd_arena_string(arena, dd_string_cstr(buf)), none, none);
		if (scanned < size)
		{
			snprintf(buf, sizeof buf, "offset %" PRIu64 " to %" PRIu64, scanned, size);
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Last pages"),
			                      dd_arena_string(arena, dd_string_cstr(buf)), none, none);
		}
		if (chained)
		{
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Chained"),
			                      (dd_string)DD_STR("a later link follows; only the first is described"), none, none);
		}
		lf_rows_finish_sections(arena, &out->structure);
	}

	if (!lf_file_ok(f))
	{
		return ogg_fail(context, f->failed, "");
	}
	if (arena->failed)
	{
		return ogg_fail(context, DD_LIMIT, "the scan ran out of memory");
	}
	return DD_OK;
}
