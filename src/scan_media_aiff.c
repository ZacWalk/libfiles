// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Scanning AIFF and AIFF-C files: the COMM chunk's channels, frames, sample size and rate, and an
// AIFF-C's compression; the text chunks and an ID3 chunk as tags; and the XMP packet Adobe's toolkit keeps
// in an APPL chunk signed "XMP " (XMP Specification Part 3). The sound data is never read.

#include "media_internal.h"
#include "scan_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* Chunk ids as AIFF stores them, read big-endian: the four characters, first one most significant. */
enum
{
	aifc_type = 0x41494643,     /* "AIFC" */
	comm_id = 0x434F4D4D,       /* "COMM" */
	ssnd_id = 0x53534E44,       /* "SSND" */
	name_id = 0x4E414D45,       /* "NAME" */
	auth_id = 0x41555448,       /* "AUTH" */
	copyright_id = 0x28632920,  /* "(c) " */
	anno_id = 0x414E4E4F,       /* "ANNO" */
	id3_id = 0x49443320,        /* "ID3 " */
	id3_lower_id = 0x69643320,  /* "id3 " */
	appl_id = 0x4150504C,       /* "APPL" */
	xmp_signature = 0x584D5020, /* "XMP " */
	none_id = 0x4E4F4E45        /* "NONE" */
};

/* The most a scan reads of a text chunk; a longer one is skipped. */
static const uint64_t max_text = (uint64_t)1 << 20;

/* The chunks a structure listing shows. */
enum
{
	max_listed_chunks = 512
};

/* The COMM fields a scan keeps: the channels, frames, sample size and rate, an AIFF-C's compression type, and the name
   after it. */
enum
{
	comm_capacity = 18 + 4 + 256
};

typedef struct aiff_chunk
{
	uint64_t start;
	uint32_t id;
	uint32_t size;
	bool cut;
} aiff_chunk;

/* What an AIFF-C compression type names, as FFmpeg reads it: the codec; for PCM its depth, set by the type or else by
   COMM, and whether float; and for a codec that packs frames into packets, how many frames and bytes a packet holds -
   numSampleFrames counts packets then. Zero frames a packet for a codec whose packets COMM does not describe. */
typedef struct compression
{
	const char* codec;
	bool pcm;
	uint8_t bits;
	bool float_samples;
	uint32_t frames_per_packet;
	/* Bytes a packet, and the same again for each channel. */
	uint32_t packet_bytes;
	uint32_t packet_bytes_per_channel;
} compression;

/* A compression type a file may name. A codec the WAVE format tag names takes its name from that tag. */
typedef struct compression_row
{
	const char* id;
	bool pcm;
	uint8_t bits;
	bool float_samples;
	const char* codec;
	uint16_t wave_tag;
	uint32_t frames_per_packet;
	uint32_t packet_bytes;
	uint32_t packet_bytes_per_channel;
} compression_row;

/* FFmpeg matches a type whatever its case, and Apple writes "fl32" and "FL32" alike. The rows are its types. */
static const compression_row compression_rows[] = {
	{"NONE", true, 0, false, NULL, 0, 1, 0, 0},
	{"TWOS", true, 0, false, NULL, 0, 1, 0, 0},
	{"SOWT", true, 0, false, NULL, 0, 1, 0, 0},
	{"RAW ", true, 0, false, NULL, 0, 1, 0, 0},
	{"IN24", true, 24, false, NULL, 0, 1, 0, 0},
	{"IN32", true, 32, false, NULL, 0, 1, 0, 0},
	{"FL32", true, 32, true, NULL, 0, 1, 0, 0},
	{"FL64", true, 64, true, NULL, 0, 1, 0, 0},
	/* G.711 is named as WAVE names it, so a WAV and an AIFF of it name the same codec. */
	{"ULAW", false, 0, false, NULL, 0x0007, 1, 0, 1},
	{"ALAW", false, 0, false, NULL, 0x0006, 1, 0, 1},
	{"IMA4", false, 0, false, "adpcm_ima_qt", 0, 64, 0, 34},
	{"MAC3", false, 0, false, "mace3", 0, 6, 0, 2},
	{"MAC6", false, 0, false, "mace6", 0, 6, 0, 1},
	{"GSM ", false, 0, false, "gsm", 0, 160, 33, 0},
	{"QCLP", false, 0, false, "qcelp", 0, 160, 35, 0},
	{"QDM2", false, 0, false, "qdm2", 0, 0, 0, 0},
	{"QDMC", false, 0, false, "qdmc", 0, 0, 0, 0},
	{"SDX2", false, 0, false, "sdx2_dpcm", 0, 1, 0, 1},
	{"CBD2", false, 0, false, "cbd2_dpcm", 0, 1, 0, 1},
	{"G722", false, 0, false, "adpcm_g722", 0, 2, 0, 1},
	{"ADP4", false, 0, false, "adpcm_ima_ws", 0, 2, 0, 1},
	{"VAPC", false, 0, false, "adpcm_n64", 0, 16, 9, 0},
};

/* The big-endian value of a chunk id written as its four characters. */
static uint32_t id_of_text(const char* s)
{
	const uint8_t* p = (const uint8_t*)s;
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

static compression compression_of(uint32_t type)
{
	uint32_t upper = type;
	uint32_t shift;
	size_t i;
	compression c;

	for (shift = 0; shift < 32; shift += 8)
	{
		const uint32_t ch = (upper >> shift) & 0xFF;
		if (ch >= 'a' && ch <= 'z')
		{
			upper -= 0x20u << shift;
		}
	}

	memset(&c, 0, sizeof c);
	c.codec = "";

	for (i = 0; i < sizeof compression_rows / sizeof compression_rows[0]; ++i)
	{
		const compression_row* row = &compression_rows[i];

		if (id_of_text(row->id) != upper)
		{
			continue;
		}

		c.pcm = row->pcm;
		c.bits = row->bits;
		c.float_samples = row->float_samples;
		c.frames_per_packet = row->frames_per_packet;
		c.packet_bytes = row->packet_bytes;
		c.packet_bytes_per_channel = row->packet_bytes_per_channel;

		if (row->pcm)
		{
			c.codec = "pcm";
		}
		else if (row->codec != NULL)
		{
			c.codec = row->codec;
		}
		else
		{
			c.codec = lf_codec_from_wave_tag(row->wave_tag);
		}
		return c;
	}

	return c;
}

/* COMM's sample rate, an IEEE 754 80-bit extended number - a sign, a 15-bit exponent and a 64-bit significand with its
   integer bit - rounded to a whole rate; 0 when it is not one. */
static uint32_t extended_rate(const uint8_t* p)
{
	const uint16_t sign_exponent = lf_load_be16(p);
	const uint64_t significand = ((uint64_t)lf_load_be32(p + 2) << 32) | lf_load_be32(p + 6);
	double rate;

	if (sign_exponent & 0x8000)
	{
		return 0;
	}

	rate = ldexp((double)significand, (int)(sign_exponent & 0x7FFF) - 16383 - 63);
	if (!(rate >= 0.5) || rate >= 4294967295.5)
	{
		return 0;
	}
	return (uint32_t)floor(rate + 0.5);
}

/* A string's bytes as a C string for a format's %.*s; empty for a string that has none. */
static const char* text_of(dd_string s)
{
	return s.len != 0 ? (const char*)s.p : "";
}

/* A chunk id or compression type as the four characters a file names it by, in the arena. */
static dd_string box_text(dd_arena* arena, uint32_t type)
{
	uint8_t text[32];
	size_t n = lf_media_box_type_text(type, lf_slice_u8_make(text, sizeof text));

	return dd_arena_string(arena, dd_string_make(text, n));
}

static const char* aiff_failure_text(dd_status status)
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
static dd_status aiff_fail(lf_media_context* context, dd_status status, const char* text)
{
	lf_media_draft* out = context->out;

	if (!lf_file_ok(context->file))
	{
		status = context->file->failed;
		text = aiff_failure_text(status);
	}

	out->error_status = status;
	out->error_text = dd_string_cstr(text);
	return status;
}

/* Where the form's chunks end: where its size says, or the end of the file for a form that runs past it. */
static uint64_t aiff_form_end(lf_file* f, bool* cut)
{
	const uint32_t form_size = lf_file_be32(f, 4);

	*cut = form_size < 4 || form_size > f->size - 8;
	return *cut ? f->size : 8 + (uint64_t)form_size;
}

/* The chunk at pos of a form that ends at end, as every reader of the form walks them. */
static aiff_chunk aiff_chunk_at(lf_file* f, uint64_t pos, uint64_t end)
{
	aiff_chunk c;

	c.start = pos;
	c.id = lf_file_be32(f, pos);
	c.size = lf_file_be32(f, pos + 4);
	c.cut = c.size > end - pos - 8;
	return c;
}

static uint64_t next_aiff_chunk(const aiff_chunk* c)
{
	return c->start + 8 + c->size + (c->size & 1);
}

/* The toolkit's packet: an APPL chunk signed "XMP ", whole. Of several, the toolkit reads the last. */
static bool is_aiff_packet(lf_file* f, const aiff_chunk* c)
{
	return c->id == appl_id && !c->cut && c->size >= 4 && lf_file_be32(f, c->start + 8) == xmp_signature;
}

/* The packet's bytes, copied into the arena, without the zeros a chunk pads it with at its end. */
static dd_view_u8 aiff_packet(lf_file* f, dd_arena* arena, const aiff_chunk* c)
{
	dd_view_u8 packet = lf_file_copy(f, c->start + 12, c->size - 4, arena);

	while (packet.len != 0 && packet.p[packet.len - 1] == 0)
	{
		--packet.len;
	}
	return packet;
}

static bool push_chunk(dd_arena* arena, aiff_chunk** chunks, size_t* count, size_t* cap, const aiff_chunk* c)
{
	aiff_chunk* slot = (aiff_chunk*)lf_draft_push(arena, (void**)chunks, count, cap, sizeof(aiff_chunk),
	                                              _Alignof(aiff_chunk));
	if (slot == NULL)
	{
		return false;
	}

	*slot = *c;
	return true;
}

dd_status lf_scan_aiff_media(lf_media_context* context)
{
	lf_file* f = context->file;
	dd_arena* arena = context->arena;
	lf_media_draft* out = context->out;
	const bool inspect = context->intent == LF_SCAN_INTENT_INSPECT;
	const uint64_t size = f->size;
	const uint32_t form_size = lf_file_be32(f, 4);
	const uint32_t form_type = lf_file_be32(f, 8);
	bool form_cut = false;
	const uint64_t end = aiff_form_end(f, &form_cut);
	aiff_chunk* chunks = NULL;
	size_t chunk_count = 0;
	size_t chunk_cap = 0;
	uint8_t comm[comm_capacity];
	size_t comm_size = 0;
	bool have_packet = false;
	aiff_chunk packet;
	bool comm_found = false;
	uint64_t pos = 12;
	lf_media_stream_draft* stream;
	dd_arena temp;
	dd_allocator temp_alloc;
	size_t i;

	memset(comm, 0, sizeof comm);
	memset(&packet, 0, sizeof packet);
	lf_temp_arena_init(&temp, arena, &temp_alloc, 0);

	while (end > pos && end - pos >= 8)
	{
		const aiff_chunk c = aiff_chunk_at(f, pos, end);
		const uint64_t payload = pos + 8;
		const uint64_t available = c.size < end - payload ? c.size : end - payload;

		if (!lf_file_ok(f))
		{
			return aiff_fail(context, f->failed, "");
		}

		switch (c.id)
		{
		case comm_id:
			/* Its fields, an AIFF-C's compression type and the name after it, a Pascal string. */
			if (comm_size == 0)
			{
				const uint64_t n = available < comm_capacity ? available : comm_capacity;

				if (n != 0)
				{
					lf_file_read(f, payload, lf_slice_u8_make(comm, (size_t)n));
				}
				comm_size = (size_t)n;
				if (!lf_file_ok(f))
				{
					return aiff_fail(context, f->failed, "");
				}
			}
			break;
		case name_id:
		case auth_id:
		case copyright_id:
		case anno_id:
		{
			const dd_string key = box_text(arena, c.id);
			dd_string value = dd_string_make(NULL, 0);

			if (c.size <= max_text)
			{
				/* The bytes are copied to temp, given back once the text is made: the text is what the draft keeps. */
				const dd_arena_mark mark = dd_arena_save(&temp);
				const dd_view_u8 bytes = lf_file_copy(f, payload, (size_t)available, &temp);

				value = lf_text_from_unknown(arena, bytes);
				lf_media_restore(&temp, mark);
				if (temp.failed)
				{
					arena->failed = true;
				}
				if (!lf_file_ok(f))
				{
					return aiff_fail(context, f->failed, "");
				}
			}

			lf_add_tag(out, arena, LF_TAG_FAMILY_AIFF, key, value, dd_string_make(NULL, 0));
			break;
		}
		case id3_id:
		case id3_lower_id:
		{
			/* A damaged tag keeps what was read of it: a read or format error it meets is absorbed, and the file is not
			   failed by it. */
			const dd_status before = f->failed;

			(void)lf_read_id3v2(f, payload, context->budget, arena, out);
			f->failed = before;
			break;
		}
		case appl_id:
			if (is_aiff_packet(f, &c))
			{
				packet = c;
				have_packet = true;
			}
			break;
		default: break;
		}

		if (!lf_file_ok(f))
		{
			return aiff_fail(context, f->failed, "");
		}
		if (!push_chunk(arena, &chunks, &chunk_count, &chunk_cap, &c))
		{
			return aiff_fail(context, DD_LIMIT, "the scan ran out of memory");
		}
		if (c.cut)
		{
			break;
		}
		pos = next_aiff_chunk(&c);
	}

	if (!lf_file_ok(f))
	{
		return aiff_fail(context, f->failed, "");
	}

	for (i = 0; i < chunk_count; ++i)
	{
		if (chunks[i].id == comm_id)
		{
			comm_found = true;
		}
	}

	if (!comm_found)
	{
		return aiff_fail(context, DD_MALFORMED, "the AIFF has no COMM chunk");
	}
	if (comm_size < 18)
	{
		return aiff_fail(context, DD_MALFORMED, "the AIFF's COMM chunk is cut short");
	}

	{
		const uint32_t channels = lf_load_be16(comm);
		const uint32_t frames = lf_load_be32(comm + 2);
		const uint32_t sample_size = lf_load_be16(comm + 6);
		const uint32_t rate = extended_rate(comm + 8);

		/* AIFF-C names its compression after the rate; plain AIFF, and an AIFF-C whose COMM is too short to name one,
		   is big-endian PCM. */
		const bool aifc = form_type == aifc_type && comm_size >= 22;
		const uint32_t type = aifc ? lf_load_be32(comm + 18) : none_id;
		compression c = compression_of(type);
		uint64_t packet_bytes;

		if (c.pcm)
		{
			if (c.bits == 0)
			{
				c.bits = sample_size >= 1 && sample_size <= 32 ? (uint8_t)sample_size : 0;
			}
			if (c.bits == 0)
			{
				c.codec = "";
			}
			c.packet_bytes_per_channel = (c.bits + 7u) / 8u;
		}

		stream = lf_media_stream_push(arena, out);
		if (stream == NULL)
		{
			return aiff_fail(context, DD_LIMIT, "the scan ran out of memory");
		}

		stream->kind = LF_MEDIA_STREAM_KIND_AUDIO;
		stream->audio.channels = channels;
		stream->audio.sample_rate = rate;
		if (aifc)
		{
			stream->codec_tag = box_text(arena, type);
		}
		if (c.pcm)
		{
			stream->audio.bits_per_sample = c.bits;
			stream->audio.float_samples = c.float_samples;
		}
		stream->codec = dd_string_cstr(c.codec);

		if (c.frames_per_packet != 0 && rate != 0)
		{
			stream->duration = (double)frames * c.frames_per_packet / rate;
			packet_bytes = (uint64_t)c.packet_bytes + (uint64_t)c.packet_bytes_per_channel * channels;
			stream->bit_rate = packet_bytes * 8 * rate / c.frames_per_packet;
		}

		out->brand = dd_string_cstr(aifc ? "AIFC" : "AIFF");
		out->duration = stream->duration;

		/* Only the APPL packet is the file's, as read_packet reads it: one an ID3 tag carries is not. */
		out->xmp = lf_view_u8_make(NULL, 0);
		if (have_packet)
		{
			out->xmp = aiff_packet(f, arena, &packet);
		}
		if (!lf_file_ok(f))
		{
			return aiff_fail(context, f->failed, "");
		}

		if (inspect)
		{
			const dd_string none = dd_string_make(NULL, 0);
			const dd_string summary_type = box_text(arena, form_type);
			dd_string compression_name = dd_string_make(NULL, 0);
			dd_string type_text;
			dd_string compression_value;
			char buf[256];

			lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Summary"), (dd_string)DD_STR("aiff.summary"),
			                    true);
			snprintf(buf, sizeof buf, "%" PRIu64 " bytes", size);
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("File size"),
			                      dd_arena_string(arena, dd_string_cstr(buf)), none, none);
			snprintf(buf, sizeof buf, "%.*s, %" PRIu32 " bytes%s", (int)summary_type.len, text_of(summary_type),
			         form_size, form_cut ? ", cut short" : "");
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Form"),
			                      dd_arena_string(arena, dd_string_cstr(buf)), none, none);
			snprintf(buf, sizeof buf, "%" PRIu32, channels);
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Channels"),
			                      dd_arena_string(arena, dd_string_cstr(buf)), none, none);
			snprintf(buf, sizeof buf, "%" PRIu32, frames);
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Sample frames"),
			                      dd_arena_string(arena, dd_string_cstr(buf)), none, none);
			snprintf(buf, sizeof buf, "%" PRIu32 " bits", sample_size);
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Sample size"),
			                      dd_arena_string(arena, dd_string_cstr(buf)), none, none);
			snprintf(buf, sizeof buf, "%" PRIu32 " Hz", rate);
			lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Sample rate"),
			                      dd_arena_string(arena, dd_string_cstr(buf)), none, none);

			if (aifc)
			{
				type_text = box_text(arena, type);

				/* The compression's name follows its type, as a Pascal string. */
				if (comm_size > 22)
				{
					const size_t name_length = comm[22] < comm_size - 23 ? comm[22] : comm_size - 23;
					compression_name = lf_text_from_unknown(arena, lf_view_u8_make(comm + 23, name_length));
				}

				compression_value = type_text;
				if (compression_name.len != 0)
				{
					snprintf(buf, sizeof buf, "%.*s, %.*s", (int)type_text.len, text_of(type_text),
					         (int)compression_name.len, text_of(compression_name));
					compression_value = dd_arena_string(arena, dd_string_cstr(buf));
				}
				lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Compression"), compression_value, none,
				                      none);
			}

			lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Chunks"), (dd_string)DD_STR("aiff.chunks"),
			                    false);

			for (i = 0; i < chunk_count; ++i)
			{
				const aiff_chunk* chunk = &chunks[i];
				dd_string value;
				lf_row_draft* row;

				if (i + 1 > max_listed_chunks)
				{
					lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("..."),
					                      (dd_string)DD_STR("more chunks not listed"), none, none);
					break;
				}

				snprintf(buf, sizeof buf, "offset %" PRIu64 ", %" PRIu32 " bytes", chunk->start, chunk->size);
				value = dd_arena_string(arena, dd_string_cstr(buf));

				if (chunk->id == ssnd_id && !chunk->cut && chunk->size >= 8)
				{
					const uint32_t data_offset = lf_file_be32(f, chunk->start + 8);
					const uint32_t block_size = lf_file_be32(f, chunk->start + 12);

					snprintf(buf, sizeof buf, "sound data, %.*s, data offset %" PRIu32 ", block size %" PRIu32,
					         (int)value.len, text_of(value), data_offset, block_size);
					value = dd_arena_string(arena, dd_string_cstr(buf));
				}

				if (chunk->cut)
				{
					snprintf(buf, sizeof buf, "%.*s, cut short", (int)value.len, text_of(value));
					value = dd_arena_string(arena, dd_string_cstr(buf));
				}

				row = lf_rows_add(arena, &out->structure, box_text(arena, chunk->id), value);
				if (row != NULL)
				{
					row->depth = 1;
					snprintf(buf, sizeof buf, "aiff.chunk.%" PRIu64, chunk->start);
					row->id = dd_arena_string(arena, dd_string_cstr(buf));
				}
			}

			lf_rows_finish_sections(arena, &out->structure);
		}
	}

	if (!lf_file_ok(f))
	{
		return aiff_fail(context, f->failed, "");
	}
	if (arena->failed)
	{
		return aiff_fail(context, DD_LIMIT, "the scan ran out of memory");
	}
	return DD_OK;
}
