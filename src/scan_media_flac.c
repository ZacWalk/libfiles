// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Scanning FLAC files: the metadata blocks after "fLaC" - STREAMINFO for the stream, the Vorbis
// comment for its tags and PICTURE blocks for its cover art, located rather than read. When STREAMINFO
// does not count the samples, as an encoder writing to a pipe leaves it, the header of the last frame says
// where the stream ends.

#include "media_internal.h"
#include "scan_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	streaminfo_type = 0,
	vorbis_comment_type = 4,
	picture_type = 6,
	streaminfo_size = 34
};

/* Files hold a handful; one made of empty blocks is not walked to its end. */
enum
{
	max_blocks = 1024
};

/* How much of the end is read for the last frame's header, unless STREAMINFO allows larger frames. */
static const uint64_t min_tail = 64 * 1024;
/* A frame header is at most 16 bytes. */
static const uint64_t max_frame_header = 16;
/* How much of a PICTURE block is read: its fields come first, and the image after them need only be located. */
static const uint64_t picture_head = 64 * 1024;

/* What every frame of the stream shares with STREAMINFO. */
typedef struct stream_shape
{
	uint32_t sample_rate;
	uint32_t channels;
	uint32_t bits;
	/* The block size of every frame but the last in a stream of fixed block size. */
	uint32_t block_size;
} stream_shape;

static const char* flac_failure_text(dd_status status)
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
static dd_status flac_fail(lf_media_context* context, dd_status status, const char* text)
{
	lf_media_draft* out = context->out;

	if (!lf_file_ok(context->file))
	{
		status = context->file->failed;
		text = flac_failure_text(status);
	}

	out->error_status = status;
	out->error_text = dd_string_cstr(text);
	return status;
}

/* The name a metadata block's type gives, in the arena for a reserved type. */
static dd_string block_name(dd_arena* arena, uint32_t type)
{
	static const char* const names[] = {"STREAMINFO",     "PADDING",  "APPLICATION", "SEEKTABLE",
	                                    "VORBIS_COMMENT", "CUESHEET", "PICTURE"};
	char buf[256];

	if (type < sizeof names / sizeof names[0])
	{
		return dd_string_cstr(names[type]);
	}
	snprintf(buf, sizeof buf, "Reserved (%" PRIu32 ")", type);
	return dd_arena_string(arena, dd_string_cstr(buf));
}

static uint32_t load_be24(const uint8_t* p)
{
	return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | (uint32_t)p[2];
}

/* Where the fields at the start of a PICTURE block end - its type, its MIME type and description, each counted, then
   the image's dimensions and size - as far as the head of it that was read can tell: at least there, when the head ends
   before the description is counted. */
static uint64_t picture_fields_end(dd_view_u8 head)
{
	uint64_t mime;

	if (head.len < 8)
	{
		return 32;
	}

	mime = lf_load_be32(head.p + 4);
	if (head.len < 12 + mime)
	{
		return 32 + mime;
	}
	return 32 + mime + lf_load_be32(head.p + 8 + (size_t)mime);
}

/* The picture a PICTURE block locates, from the head of the block, and from the whole of it only when its fields run
   past the head: a scan does not read the image to find it. A picture that would run past its block is not one. */
static bool read_picture_block(lf_file* f, dd_arena* arena, uint64_t data, uint32_t length,
                               lf_media_picture_draft* picture)
{
	const dd_view_u8 head = lf_file_view(f, data, (size_t)(length < picture_head ? length : picture_head));
	bool found;

	if (!lf_file_ok(f))
	{
		return false;
	}

	memset(picture, 0, sizeof *picture);
	found = lf_read_flac_picture(head, data, arena, picture);

	if (!found && head.len < length)
	{
		const uint64_t fields = picture_fields_end(head);

		if (fields > head.len && fields <= length)
		{
			const dd_view_u8 whole = lf_file_view(f, data, length);
			if (!lf_file_ok(f))
			{
				return false;
			}
			found = lf_read_flac_picture(whole, data, arena, picture);
		}
	}

	if (!found || picture->location.offset < data || picture->location.offset - data > length ||
	    picture->location.size > length - (picture->location.offset - data))
	{
		return false;
	}

	return true;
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

/* The CRC-8 that ends a frame header: x^8 + x^2 + x + 1, from zero. */
static uint8_t crc8(dd_view_u8 bytes)
{
	uint8_t crc = 0;
	size_t i;

	for (i = 0; i < bytes.len; ++i)
	{
		uint32_t bit;

		crc ^= bytes.p[i];
		for (bit = 0; bit < 8; ++bit)
		{
			crc = (uint8_t)((crc & 0x80) != 0 ? (crc << 1) ^ 0x07 : crc << 1);
		}
	}

	return crc;
}

/* The sample after the frame whose header starts h. The header must agree with STREAMINFO and end in its CRC, as a run
   of coded audio that happens to begin with the sync code does not. */
static bool frame_end(dd_view_u8 h, const stream_shape* shape, uint64_t* end)
{
	static const uint32_t rates[12] = {0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000};
	static const uint32_t depths[8] = {0, 8, 12, 0, 16, 20, 24, 32};
	bool variable;
	uint32_t size_code;
	uint32_t rate_code;
	uint32_t channel_code;
	uint32_t depth_code;
	uint32_t channels;
	size_t at;
	uint32_t lead;
	uint64_t number;
	uint32_t block;
	size_t size_bytes;
	size_t rate_bytes;
	uint32_t rate;

	if (h.len < 6 || h.p[0] != 0xFF || (h.p[1] & 0xFE) != 0xF8)
	{
		return false;
	}

	variable = (h.p[1] & 1) != 0;
	size_code = h.p[2] >> 4;
	rate_code = h.p[2] & 15;
	channel_code = h.p[3] >> 4;
	depth_code = (h.p[3] >> 1) & 7;
	if (size_code == 0 || rate_code == 15 || channel_code > 10 || depth_code == 3 || (h.p[3] & 1))
	{
		return false;
	}

	/* The frame's number in a stream of fixed block size, else its first sample: coded as UTF-8 is, extended to seven
	   bytes. */
	at = 4;
	lead = h.p[at++];
	number = lead;

	if (lead >= 0x80)
	{
		uint32_t ones = 0;
		uint32_t i;

		while (ones < 8 && (lead & (0x80u >> ones)))
		{
			++ones;
		}
		if (ones < 2 || ones > 7 || (!variable && ones > 6) || h.len < at + ones - 1)
		{
			return false;
		}

		number = lead & (0x7Fu >> ones);

		for (i = 1; i < ones; ++i)
		{
			const uint32_t c = h.p[at++];
			if ((c & 0xC0) != 0x80)
			{
				return false;
			}
			number = (number << 6) | (c & 0x3F);
		}
	}

	size_bytes = size_code == 6 ? 1 : size_code == 7 ? 2 : 0;
	rate_bytes = rate_code == 12 ? 1 : rate_code >= 13 ? 2 : 0;
	if (h.len < at + size_bytes + rate_bytes + 1)
	{
		return false;
	}

	if (size_code == 1)
	{
		block = 192;
	}
	else if (size_code <= 5)
	{
		block = 576u << (size_code - 2);
	}
	else if (size_code == 6)
	{
		block = h.p[at] + 1u;
	}
	else if (size_code == 7)
	{
		block = lf_load_be16(h.p + at) + 1u;
	}
	else
	{
		block = 1u << size_code;
	}

	at += size_bytes;

	if (rate_code < 12)
	{
		rate = rates[rate_code];
	}
	else if (rate_code == 12)
	{
		rate = h.p[at] * 1000u;
	}
	else if (rate_code == 13)
	{
		rate = lf_load_be16(h.p + at);
	}
	else
	{
		rate = lf_load_be16(h.p + at) * 10u;
	}

	at += rate_bytes;
	if (crc8(lf_view_u8_sub(h, 0, at)) != h.p[at])
	{
		return false;
	}

	channels = channel_code < 8 ? channel_code + 1 : 2;
	if ((rate_code != 0 && rate != shape->sample_rate) || channels != shape->channels)
	{
		return false;
	}
	if (depth_code != 0 && depths[depth_code] != shape->bits)
	{
		return false;
	}
	if (!variable && shape->block_size == 0)
	{
		return false;
	}

	*end = (variable ? number : number * shape->block_size) + block;
	return true;
}

/* The samples the stream holds by the header of its last frame, found from the end of the file; 0 when no frame header
   there agrees with STREAMINFO. */
static uint64_t samples_by_last_frame(lf_file* f, uint64_t audio_start, const stream_shape* shape,
                                      uint32_t max_frame_size)
{
	const uint64_t size = f->size;
	const uint64_t reach = (uint64_t)max_frame_size + max_frame_header;
	const uint64_t tail = min_tail > reach ? min_tail : reach;
	uint64_t length;
	dd_view_u8 bytes;
	size_t i;
	uint64_t end;

	if (audio_start >= size)
	{
		return 0;
	}

	length = size - audio_start < tail ? size - audio_start : tail;
	bytes = lf_file_view(f, size - length, (size_t)length);
	if (!lf_file_ok(f))
	{
		return 0;
	}

	for (i = bytes.len; i-- > 0;)
	{
		if (bytes.p[i] != 0xFF)
		{
			continue;
		}
		if (frame_end(lf_view_u8_from(bytes, i), shape, &end))
		{
			return end;
		}
	}

	return 0;
}

dd_status lf_scan_flac_media(lf_media_context* context, uint64_t offset)
{
	lf_file* f = context->file;
	dd_arena* arena = context->arena;
	lf_media_draft* out = context->out;
	const bool inspect = context->intent == LF_SCAN_INTENT_INSPECT;
	lf_audio_header audio;
	uint64_t total_samples = 0;
	stream_shape shape;
	uint32_t max_frame_size = 0;
	bool found = false;
	bool last = false;
	uint64_t at = offset + 4;
	uint32_t count;
	const char* samples_source;
	lf_media_stream_draft* stream;

	if (!lf_file_contains(f, offset, 4) || !lf_starts_with(lf_file_view(f, offset, 4), (dd_string)DD_STR("fLaC")))
	{
		return flac_fail(context, DD_MALFORMED, "the file has no FLAC signature");
	}

	memset(&audio, 0, sizeof audio);
	memset(&shape, 0, sizeof shape);

	if (inspect)
	{
		lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Metadata blocks"),
		                    (dd_string)DD_STR("flac.blocks"), true);
	}

	for (count = 0; !last && count < max_blocks && lf_file_contains(f, at, 4); ++count)
	{
		const dd_view_u8 h = lf_file_view(f, at, 4);
		uint32_t type;
		uint32_t length;
		uint64_t data;

		if (!lf_file_ok(f))
		{
			return flac_fail(context, f->failed, "");
		}

		type = h.p[0] & 0x7F;
		length = load_be24(h.p + 1);
		data = at + 4;
		last = (h.p[0] & 0x80) != 0;

		if (!lf_file_contains(f, data, length))
		{
			break;
		}

		if (count == 0)
		{
			uint8_t info[streaminfo_size];

			if (type != streaminfo_type || length != streaminfo_size)
			{
				return flac_fail(context, DD_MALFORMED, "the FLAC stream does not begin with its STREAMINFO block");
			}

			memset(info, 0, sizeof info);
			lf_file_read(f, data, lf_slice_u8_make(info, sizeof info));
			if (!lf_file_ok(f))
			{
				return flac_fail(context, f->failed, "");
			}

			if (!lf_parse_flac_streaminfo(lf_view_u8_make(info, sizeof info), arena, &audio, &total_samples))
			{
				return flac_fail(context, DD_MALFORMED, "the FLAC STREAMINFO block is damaged");
			}

			shape.sample_rate = audio.sample_rate;
			shape.channels = audio.channels;
			shape.bits = audio.bits_per_sample;
			shape.block_size = lf_load_be16(info + 2);
			max_frame_size = load_be24(info + 7);
			found = true;
		}
		else if (type == vorbis_comment_type)
		{
			(void)lf_read_vorbis_comments(lf_file_view(f, data, length), arena, out);
		}
		else if (type == picture_type)
		{
			lf_media_picture_draft picture;

			if (read_picture_block(f, arena, data, length, &picture))
			{
				(void)push_picture(arena, out, &picture);
			}
		}

		if (inspect)
		{
			char buf[256];
			dd_string value;

			snprintf(buf, sizeof buf, "offset %" PRIu64 ", %" PRIu32 " bytes%s", at, length, last ? ", last" : "");
			value = dd_arena_string(arena, dd_string_cstr(buf));
			lf_rows_add_structure(arena, &out->structure, block_name(arena, type), value, dd_string_make(NULL, 0),
			                      dd_string_make(NULL, 0));
		}

		at = data + length;
	}

	if (!lf_file_ok(f))
	{
		return flac_fail(context, f->failed, "");
	}
	if (!found)
	{
		return flac_fail(context, DD_MALFORMED, "the FLAC STREAMINFO block is cut short");
	}

	samples_source = "STREAMINFO";

	if (total_samples == 0)
	{
		total_samples = samples_by_last_frame(f, at, &shape, max_frame_size);
		samples_source = "the last frame's header";
	}

	if (!lf_file_ok(f))
	{
		return flac_fail(context, f->failed, "");
	}

	stream = lf_media_stream_push(arena, out);
	if (stream == NULL)
	{
		return flac_fail(context, DD_LIMIT, "the scan ran out of memory");
	}

	stream->kind = LF_MEDIA_STREAM_KIND_AUDIO;
	stream->codec = dd_string_cstr("flac");
	lf_apply_audio_header(&audio, &stream->audio);

	if (total_samples != 0 && audio.sample_rate != 0)
	{
		stream->duration = (double)total_samples / audio.sample_rate;
	}

	out->brand = dd_string_cstr("FLAC");

	if (inspect)
	{
		const uint64_t size = f->size;
		char buf[256];
		dd_string samples = DD_STR("unknown");

		lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Audio"), (dd_string)DD_STR("flac.audio"), true);
		snprintf(buf, sizeof buf, "offset %" PRIu64 ", %" PRIu64 " bytes", at, size - (at < size ? at : size));
		lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Frames"),
		                      dd_arena_string(arena, dd_string_cstr(buf)), dd_string_make(NULL, 0),
		                      dd_string_make(NULL, 0));
		if (total_samples != 0)
		{
			snprintf(buf, sizeof buf, "%" PRIu64 ", from %s", total_samples, samples_source);
			samples = dd_arena_string(arena, dd_string_cstr(buf));
		}
		lf_rows_add_structure(arena, &out->structure, (dd_string)DD_STR("Samples"), samples, dd_string_make(NULL, 0),
		                      dd_string_make(NULL, 0));
		lf_rows_finish_sections(arena, &out->structure);
	}

	if (!lf_file_ok(f))
	{
		return flac_fail(context, f->failed, "");
	}
	if (arena->failed)
	{
		return flac_fail(context, DD_LIMIT, "the scan ran out of memory");
	}
	return DD_OK;
}
