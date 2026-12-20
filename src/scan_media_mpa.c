// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Scanning MPEG audio files - MP3, MP2 and MP1 - with their tags: ID3v2 at the start, and at the
// end an APE tag, Lyrics3 lyrics, an appended ID3v2 tag and ID3v1. The stream is known by its first frame,
// confirmed by the frame its length leads to. How long it plays is the frame count an Xing, Info or VBRI
// header in that frame states, less the encoder delay and padding a LAME tag states - or the samples iTunes'
// gapless figures state - as Diffractor's FFmpeg counts them; without either, the audio's bytes over the
// first frame's bit rate.

#include "id3_internal.h"
#include "media_internal.h"
#include "scan_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* FFmpeg's demuxer looks this far past the tags for the first frame. */
static const uint64_t max_junk = 64 * 1024;
/* The sync word, version, layer and sample rate, which every frame of a stream repeats. */
static const uint32_t stream_bits = 0xFFFE0C00;
/* How many tags are looked for at either end, in whatever order taggers left them. */
enum
{
	max_tags = 8
};
/* An Xing header with all its fields, and the LAME tag after it up to its delay and padding. */
static const uint64_t max_xing = 8 + 4 + 4 + 100 + 4 + 24;
/* The most tag rows a scan makes: the first ID3v2 tag, the ID3v2 tags after it, the ID3v1 pair, and the tags after the
   audio. */
enum
{
	max_tag_rows = 2 * max_tags + 4
};
/* The most audio rows a scan makes: junk, the first frame, a VBR header, a LAME tag, the audio and its duration. */
enum
{
	max_audio_rows = 8
};

typedef struct mpa_frame
{
	uint64_t offset;
	uint32_t header;
	lf_audio_header audio;
	/* "mp1", "mp2" or "mp3"; empty when the header is none. */
	const char* codec;
} mpa_frame;

/* What an Xing or Info header - or a VBRI header, as Fraunhofer's encoder writes - in the first frame says of the
   stream, and the LAME tag after an Xing or Info header. */
typedef struct vbr_header
{
	/* "Xing", "Info" or "VBRI"; NULL when none is there. */
	const char* kind;
	uint32_t frames;
	uint32_t bytes;
	/* An Info header marks a constant bit rate. */
	bool constant;
	dd_string encoder;
	uint32_t delay;
	uint32_t padding;
	/* Whether the delay and padding are taken off the duration: FFmpeg takes them only from the encoders it knows to
	   write them. */
	bool trims;
} vbr_header;

/* The gapless playback figures iTunes writes to a comment named iTunSMPB, in hexadecimal: a field nothing reads, the
   encoder delay, the padding, and the samples that play. */
typedef struct itunes_gapless
{
	uint64_t delay;
	uint64_t padding;
	uint64_t samples;
} itunes_gapless;

typedef struct mpa_tag_row
{
	uint64_t offset;
	dd_string key;
	dd_string value;
} mpa_tag_row;

typedef struct mpa_scan
{
	lf_media_context* context;
	lf_file* file;
	dd_arena* arena;
	lf_media_budget* budget;
	lf_media_draft* out;
	bool inspect;
	mpa_tag_row tags[max_tag_rows];
	size_t tag_count;
	dd_string audio_keys[max_audio_rows];
	dd_string audio_values[max_audio_rows];
	size_t audio_count;
} mpa_scan;

/* A string's bytes as a C string for a format's %s; empty for a string that has none. */
static const char* text_of(dd_string s)
{
	return s.len != 0 ? (const char*)s.p : "";
}

static const char* mpa_failure_text(dd_status status)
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
static dd_status mpa_fail(lf_media_context* context, dd_status status, const char* text)
{
	lf_media_draft* out = context->out;

	if (!lf_file_ok(context->file))
	{
		status = context->file->failed;
		text = mpa_failure_text(status);
	}

	out->error_status = status;
	out->error_text = dd_string_cstr(text);
	return status;
}

/* A frame's header, read as the frames of a stream repeat it. It is a frame when it is a valid MPEG audio header with a
   length and a rate. Its profile is in the arena, and kept only when keep_profile; a candidate's is given back at once,
   as the search tries many. */
static bool parse_frame(uint32_t header, dd_arena* arena, bool keep_profile, mpa_frame* f)
{
	const dd_arena_mark mark = dd_arena_save(arena);
	bool ok;

	f->header = header;
	memset(&f->audio, 0, sizeof f->audio);
	f->codec = "";
	ok = lf_parse_mpeg_audio_header(header, arena, &f->audio, &f->codec) && f->audio.frame_bytes >= 4 &&
	     f->audio.sample_rate != 0;

	if (!keep_profile)
	{
		lf_media_restore(arena, mark);
		f->audio.profile = dd_string_make(NULL, 0);
	}

	return ok;
}

static bool same_stream(uint32_t a, uint32_t b)
{
	return (a & stream_bits) == (b & stream_bits);
}

/* The first frame at most max_junk past start whose length leads to the header of another frame of the stream, to the
   end of the file, or to a tag after the audio - a stream of one frame. Read through the file a byte at a time, so a
   stream that starts where it should costs no read past its first frames. */
static bool find_first_frame(lf_file* f, dd_arena* arena, uint64_t start, mpa_frame* found)
{
	const uint64_t size = f->size;
	const uint64_t last = size < start + max_junk ? size : start + max_junk;
	uint64_t at;

	for (at = start; at < last && size - at >= 4; ++at)
	{
		mpa_frame frame;
		uint64_t next;
		bool confirmed;

		if (lf_file_u8(f, at) != 0xFF)
		{
			continue;
		}
		if (!parse_frame(lf_file_be32(f, at), arena, false, &frame))
		{
			continue;
		}

		next = at + frame.audio.frame_bytes;
		confirmed = next == size;

		if (!confirmed && lf_file_contains(f, next, 4))
		{
			/* The frame and what follows it in one view, which keeps a frame that straddles two of the reader's blocks
			   from costing a read each way. */
			const uint64_t through_length = size - at < frame.audio.frame_bytes + 11 ? size - at
			                                                                         : frame.audio.frame_bytes + 11;
			const dd_view_u8 through = lf_file_view(f, at, (size_t)through_length);
			mpa_frame following;
			dd_view_u8 after;

			if (!lf_file_ok(f))
			{
				return false;
			}

			after = lf_view_u8_from(through, frame.audio.frame_bytes);
			confirmed = lf_starts_with(after, (dd_string)DD_STR("TAG")) ||
			            lf_starts_with(after, (dd_string)DD_STR("APETAGEX")) ||
			            lf_starts_with(after, (dd_string)DD_STR("LYRICSBEGIN")) ||
			            lf_starts_with(after, (dd_string)DD_STR("ID3")) ||
			            (same_stream(lf_load_be32(after.p), frame.header) &&
			             parse_frame(lf_load_be32(after.p), arena, false, &following));
		}

		if (confirmed)
		{
			*found = frame;
			found->offset = at;
			return true;
		}
	}

	return false;
}

/* Read where FFmpeg reads them: an Xing header after the side information, whose size depends on the version and on
   whether the frame is mono, and a VBRI header 32 bytes after the frame header. */
static void read_vbr_header(lf_file* f, dd_arena* arena, const mpa_frame* first, vbr_header* v)
{
	const bool lsf = first->audio.samples_per_frame < 1152;
	const bool mono = first->audio.channels == 1;
	const uint64_t side_info = lsf ? (mono ? 9 : 17) : (mono ? 17 : 32);
	const uint64_t xing = first->offset + 4 + side_info;
	const uint64_t vbri = first->offset + 4 + 32;

	memset(v, 0, sizeof *v);

	if (lf_file_contains(f, xing, 8))
	{
		const uint64_t length = f->size - xing < max_xing ? f->size - xing : max_xing;
		const dd_view_u8 b = lf_file_view(f, xing, (size_t)length);
		uint64_t rest;

		if (!lf_file_ok(f))
		{
			return;
		}

		if (lf_starts_with(b, (dd_string)DD_STR("Xing")) || lf_starts_with(b, (dd_string)DD_STR("Info")))
		{
			const bool info = lf_starts_with(b, (dd_string)DD_STR("Info"));
			const uint32_t flags = lf_load_be32(b.p + 4);
			size_t at = 8;

			v->kind = info ? "Info" : "Xing";
			v->constant = info;

			if ((flags & 1) && at + 4 <= b.len)
			{
				v->frames = lf_load_be32(b.p + at);
				at += 4;
			}

			if ((flags & 2) && at + 4 <= b.len)
			{
				v->bytes = lf_load_be32(b.p + at);
				at += 4;
			}

			if (flags & 4)
			{
				at += 100;
			}
			if (flags & 8)
			{
				at += 4;
			}

			/* The LAME tag: a nine-character encoder version, and twelve bytes on the delay and the padding, twelve
			   bits each. */
			if (at + 24 <= b.len)
			{
				const dd_view_u8 lame = lf_view_u8_from(b, at);
				const uint32_t both = (uint32_t)lf_view_u8_at(lame, 21) << 16 | (uint32_t)lf_view_u8_at(lame, 22) << 8 |
				                      lf_view_u8_at(lame, 23);

				v->encoder = lf_text_trim(lf_text_from_windows_1252(arena, lf_view_u8_sub(lame, 0, 9)));
				v->delay = both >> 12;
				v->padding = both & 0xFFF;
				v->trims = lf_starts_with(lame, (dd_string)DD_STR("LAME")) ||
				           lf_starts_with(lame, (dd_string)DD_STR("Lavf")) ||
				           lf_starts_with(lame, (dd_string)DD_STR("Lavc"));
			}

			/* As FFmpeg: a file more than a sixteenth larger than its header says is streams joined together, and the
			   first one's frame count is not the file's. */
			rest = f->size - (f->size < first->offset + 4 ? f->size : first->offset + 4);
			if (v->bytes != 0 && rest > v->bytes && rest - v->bytes > v->bytes / 16)
			{
				v->frames = 0;
			}
		}
	}

	if (lf_file_contains(f, vbri, 18))
	{
		const dd_view_u8 b = lf_file_view(f, vbri, 18);

		if (!lf_file_ok(f))
		{
			return;
		}

		if (lf_starts_with(b, (dd_string)DD_STR("VBRI")) && lf_load_be16(b.p + 4) == 1)
		{
			v->kind = "VBRI";
			v->bytes = lf_load_be32(b.p + 10);
			v->frames = lf_load_be32(b.p + 14);
		}
	}
}

/* Lyrics3 lyrics that end at end, before an ID3v1 tag: version 2's sized by the six digits before "LYRICS200", version
   1's from "LYRICSBEGIN" to "LYRICSEND", with at most 5100 bytes between. Returns the bytes they take, or 0. */
static uint64_t lyrics3_size(lf_file* f, uint64_t start, uint64_t end)
{
	static const char begin[] = "LYRICSBEGIN";
	const uint64_t begin_size = sizeof begin - 1;
	dd_view_u8 footer;
	size_t i;

	if (end - start < 15 + begin_size)
	{
		return 0;
	}

	footer = lf_file_view(f, end - 15, 15);
	if (!lf_file_ok(f))
	{
		return 0;
	}

	if (lf_starts_with(lf_view_u8_from(footer, 6), (dd_string)DD_STR("LYRICS200")))
	{
		uint64_t length = 0;

		for (i = 0; i < 6; ++i)
		{
			if (footer.p[i] < '0' || footer.p[i] > '9')
			{
				return 0;
			}
			length = length * 10 + (footer.p[i] - '0');
		}

		if (length < begin_size || length > end - start - 15)
		{
			return 0;
		}
		return lf_starts_with(lf_file_view(f, end - 15 - length, (size_t)begin_size), (dd_string)DD_STR("LYRICSBEGIN"))
		           ? length + 15
		           : 0;
	}

	if (lf_starts_with(lf_view_u8_from(footer, 6), (dd_string)DD_STR("LYRICSEND")))
	{
		const uint64_t limit = 5100 + begin_size + 9;
		const uint64_t length = end - start < limit ? end - start : limit;
		const dd_view_u8 bytes = lf_file_view(f, end - length, (size_t)length);

		if (!lf_file_ok(f))
		{
			return 0;
		}

		for (i = 0; i + begin_size <= bytes.len; ++i)
		{
			if (memcmp(bytes.p + i, begin, (size_t)begin_size) == 0)
			{
				return length - i;
			}
		}
	}

	return 0;
}

/* An ID3v2.4 tag appended after the audio, found from its footer, "3DI", which repeats its header. Returns the bytes it
   takes, or 0. */
static uint64_t appended_id3v2_size(lf_file* f, uint64_t start, uint64_t end)
{
	dd_view_u8 footer;
	uint64_t length;

	if (end - start < 20)
	{
		return 0;
	}

	footer = lf_file_view(f, end - 10, 10);
	if (!lf_file_ok(f))
	{
		return 0;
	}

	if (!lf_starts_with(footer, (dd_string)DD_STR("3DI")) || footer.p[3] != 4 || footer.p[4] == 0xFF ||
	    ((footer.p[6] | footer.p[7] | footer.p[8] | footer.p[9]) & 0x80))
	{
		return 0;
	}

	length = 20 + (uint64_t)lf_id3_syncsafe(footer.p + 6);
	if (length > end - start)
	{
		return 0;
	}
	return lf_starts_with(lf_file_view(f, end - length, 3), (dd_string)DD_STR("ID3")) ? length : 0;
}

/* An ID3v2 tag other than the one at the start of the file adds its frames, but its XMP packet is not the one
   read_packet finds, so it does not replace the first tag's. */
static uint64_t read_other_id3v2(lf_file* f, dd_arena* arena, uint64_t offset, lf_media_budget* budget,
                                 lf_media_draft* out)
{
	const dd_view_u8 xmp = out->xmp;
	uint64_t length;

	out->xmp = lf_view_u8_make(NULL, 0);
	length = lf_read_id3v2(f, offset, budget, arena, out);
	out->xmp = xmp;
	return length;
}

/* The gapless figures as Diffractor's FFmpeg reads them: four fields of at most sixteen hexadecimal digits, each a
   count it can add. */
static bool parse_itunes_gapless(dd_string value, itunes_gapless* out)
{
	const uint8_t* p = value.p;
	size_t len = value.len;
	uint64_t fields[4];
	size_t i;

	memset(fields, 0, sizeof fields);

	for (i = 0; i < 4; ++i)
	{
		size_t length = 0;

		while (len != 0 && (*p == ' ' || (*p >= '\t' && *p <= '\r')))
		{
			++p;
			--len;
		}

		for (; length < len && ((p[length] >= '0' && p[length] <= '9') || (p[length] >= 'a' && p[length] <= 'f') ||
		                        (p[length] >= 'A' && p[length] <= 'F'));
		     ++length)
		{
			const uint8_t c = p[length];
			if (length == 16)
			{
				return false;
			}
			fields[i] = fields[i] << 4 | (uint64_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
		}

		if (length == 0)
		{
			return false;
		}
		p += length;
		len -= length;
	}

	if (fields[1] > ((uint64_t)1 << 40) || fields[2] > ((uint64_t)1 << 40) || fields[3] > ((uint64_t)1 << 40))
	{
		return false;
	}

	out->delay = fields[1];
	out->padding = fields[2];
	out->samples = fields[3];
	return true;
}

/* The first tag whose key is the id or short_id, a colon, and iTunSMPB in any case. */
static const lf_media_tag_draft* named_tag(const lf_media_draft* out, const char* id, const char* short_id)
{
	size_t i;

	for (i = 0; i < out->tag_count; ++i)
	{
		const dd_string key = out->tags[i].key;
		size_t colon = 0;

		while (colon < key.len && key.p[colon] != ':')
		{
			++colon;
		}
		if (colon == key.len)
		{
			continue;
		}

		if (!dd_string_eq(lf_string_sub(key, 0, colon), dd_string_cstr(id)) &&
		    !dd_string_eq(lf_string_sub(key, 0, colon), dd_string_cstr(short_id)))
		{
			continue;
		}

		if (key.len - colon - 1 == 8)
		{
			const uint8_t* name = key.p + colon + 1;
			static const char itunes[] = "iTunSMPB";
			size_t k;
			bool same = true;

			for (k = 0; k < 8 && same; ++k)
			{
				same = (name[k] | 0x20) == (itunes[k] | 0x20);
			}
			if (same)
			{
				return &out->tags[i];
			}
		}
	}

	return NULL;
}

/* The figures where Diffractor's FFmpeg looks for them among the tags read so far: in the first comment whose
   description is iTunSMPB, in whatever language, and failing that in the first user-defined text frame of that name, as
   files remuxed by older FFmpeg keep them - ID3v2.2's frames as well as 2.3's and 2.4's, the name matched without
   regard to case, as FFmpeg's metadata keys are. */
static bool find_itunes_gapless(const lf_media_draft* out, itunes_gapless* g)
{
	const lf_media_tag_draft* tag = named_tag(out, "COMM", "COM");

	if (tag == NULL)
	{
		tag = named_tag(out, "TXXX", "TXX");
	}
	if (tag == NULL)
	{
		return false;
	}
	return parse_itunes_gapless(tag->value, g);
}

static void add_tag_row(mpa_scan* s, uint64_t offset, dd_string key, uint64_t length)
{
	mpa_tag_row* row;
	char buf[256];

	if (!s->inspect || s->tag_count == max_tag_rows)
	{
		return;
	}

	row = &s->tags[s->tag_count++];
	row->offset = offset;
	row->key = key;
	snprintf(buf, sizeof buf, "offset %" PRIu64 ", %" PRIu64 " bytes", offset, length);
	row->value = dd_arena_string(s->arena, dd_string_cstr(buf));
}

static void add_audio_row(mpa_scan* s, dd_string key, dd_string value)
{
	if (!s->inspect || s->audio_count == max_audio_rows)
	{
		return;
	}

	s->audio_keys[s->audio_count] = key;
	s->audio_values[s->audio_count] = value;
	++s->audio_count;
}

/* The key of an ID3v2 tag's row, "ID3v2.3 tag"; empty when no row is made. */
static dd_string id3v2_key(mpa_scan* s, uint8_t version)
{
	char buf[256];

	if (!s->inspect)
	{
		return dd_string_make(NULL, 0);
	}
	snprintf(buf, sizeof buf, "ID3v2.%" PRIu32 " tag", (uint32_t)version);
	return dd_arena_string(s->arena, dd_string_cstr(buf));
}

/* Sorts the tag rows by offset, as a stable sort does, so that rows at the same offset keep the order they were
   added. */
static void sort_tag_rows(mpa_tag_row* rows, size_t count)
{
	size_t i;

	for (i = 1; i < count; ++i)
	{
		const mpa_tag_row row = rows[i];
		size_t j = i;

		while (j > 0 && rows[j - 1].offset > row.offset)
		{
			rows[j] = rows[j - 1];
			--j;
		}

		rows[j] = row;
	}
}

dd_status lf_scan_mpeg_audio_media(lf_media_context* context, uint64_t tag_size)
{
	mpa_scan s;
	lf_file* f = context->file;
	dd_arena* arena = context->arena;
	lf_media_draft* out = context->out;
	const uint64_t size = f->size;
	mpa_frame first;
	const char* codec;
	vbr_header vbr;
	bool has_vbr;
	uint64_t start;
	uint64_t samples_per_frame;
	uint64_t total;
	bool have_itunes = false;
	uint64_t itunes_samples = 0;
	uint64_t audio_start;
	uint64_t frame_bit_rate;
	uint64_t end;
	bool have_id3v1 = false;
	uint64_t id3v1_offset = 0;
	uint64_t audio_end;
	uint64_t stream_bit_rate;
	uint64_t trimmed;
	double duration = 0.0;
	lf_media_stream_draft* stream;
	size_t i;

	memset(&s, 0, sizeof s);
	s.context = context;
	s.file = f;
	s.arena = arena;
	s.budget = context->budget;
	s.out = out;
	s.inspect = context->intent == LF_SCAN_INTENT_INSPECT;

	if (tag_size != 0)
	{
		const uint8_t version = lf_file_u8(f, 3);
		add_tag_row(&s, 0, id3v2_key(&s, version), tag_size);
	}

	/* FFmpeg reads a second ID3v2 tag that follows the first, as some taggers leave. */
	start = tag_size < size ? tag_size : size;

	for (i = 0; i < max_tags && lf_file_contains(f, start, 10) &&
	            lf_starts_with(lf_file_view(f, start, 3), (dd_string)DD_STR("ID3"));
	     ++i)
	{
		const uint8_t version = lf_file_u8(f, start + 3);
		uint64_t length = read_other_id3v2(f, arena, start, context->budget, out);

		if (length > size - start)
		{
			length = size - start;
		}
		if (length == 0)
		{
			break;
		}

		add_tag_row(&s, start, id3v2_key(&s, version), length);
		start += length;
	}

	if (!lf_file_ok(f))
	{
		return mpa_fail(context, f->failed, "");
	}
	if (start >= size)
	{
		return mpa_fail(context, DD_MALFORMED, "the file holds no MPEG audio after its tags");
	}

	if (!find_first_frame(f, arena, start, &first))
	{
		return mpa_fail(context, DD_MALFORMED, "no MPEG audio frame was found where the audio should begin");
	}

	/* The search gave back the first frame's profile; the frame is read again to keep it. */
	parse_frame(first.header, arena, true, &first);
	codec = first.codec;

	if (s.inspect && first.offset > start)
	{
		char buf[256];

		snprintf(buf, sizeof buf, "%" PRIu64 " bytes before the first frame", first.offset - start);
		add_audio_row(&s, (dd_string)DD_STR("Junk"), dd_arena_string(arena, dd_string_cstr(buf)));
	}

	if (s.inspect)
	{
		char buf[256];

		snprintf(buf, sizeof buf, "offset %" PRIu64 ", %.*s, %" PRIu32 " kbit/s, %" PRIu32 " Hz, %s, %" PRIu32 " bytes",
		         first.offset, (int)first.audio.profile.len, text_of(first.audio.profile), first.audio.bit_rate / 1000,
		         first.audio.sample_rate, first.audio.channels == 1 ? "mono" : "stereo", first.audio.frame_bytes);
		add_audio_row(&s, (dd_string)DD_STR("First frame"), dd_arena_string(arena, dd_string_cstr(buf)));
	}

	/* FFmpeg reads these headers only in Layer III streams. */
	memset(&vbr, 0, sizeof vbr);
	if (strcmp(codec, "mp3") == 0)
	{
		read_vbr_header(f, arena, &first, &vbr);
	}
	has_vbr = vbr.frames != 0 || vbr.bytes != 0;

	if (vbr.kind != NULL)
	{
		if (s.inspect)
		{
			char buf[256];
			dd_string header_text;
			dd_string counts_text;

			snprintf(buf, sizeof buf, "%s header", vbr.kind);
			header_text = dd_arena_string(arena, dd_string_cstr(buf));
			snprintf(buf, sizeof buf, "%" PRIu32 " frames, %" PRIu32 " bytes", vbr.frames, vbr.bytes);
			counts_text = dd_arena_string(arena, dd_string_cstr(buf));
			add_audio_row(&s, header_text, counts_text);

			if (vbr.encoder.len != 0)
			{
				snprintf(buf, sizeof buf, "%.*s, encoder delay %" PRIu32 ", padding %" PRIu32, (int)vbr.encoder.len,
				         text_of(vbr.encoder), vbr.delay, vbr.padding);
				add_audio_row(&s, (dd_string)DD_STR("LAME tag"), dd_arena_string(arena, dd_string_cstr(buf)));
			}
		}
	}

	/* Diffractor's FFmpeg takes iTunes' gapless figures from the tags at the start when no LAME tag gave a delay and
	   padding, and when a frame count, if there is one, agrees with them. */
	samples_per_frame = first.audio.samples_per_frame;
	total = (uint64_t)vbr.frames * samples_per_frame;

	if (strcmp(codec, "mp3") == 0 && !vbr.trims)
	{
		itunes_gapless g;

		if (find_itunes_gapless(out, &g) && g.delay <= 16384 && g.samples != 0 &&
		    (total == 0 || g.delay + g.samples + g.padding == total))
		{
			have_itunes = true;
			itunes_samples = g.samples;
		}
	}

	/* A frame that holds an Xing, Info or VBRI header plays as silence, and so is not audio; the bit rate of the frame
	   after it is the stream's. */
	audio_start = has_vbr ? first.offset + first.audio.frame_bytes : first.offset;
	frame_bit_rate = first.audio.bit_rate;

	if (has_vbr && lf_file_contains(f, audio_start, 4))
	{
		mpa_frame next;

		if (parse_frame(lf_file_be32(f, audio_start), arena, false, &next) && same_stream(next.header, first.header))
		{
			frame_bit_rate = next.audio.bit_rate;
		}
	}

	/* The tags after the audio, found from the end: ID3v1 in the last 128 bytes, an extended ID3v1 tag before it, and
	   before those any of the others. */
	end = size;

	if (end - first.offset >= 128 && lf_starts_with(lf_file_view(f, end - 128, 3), (dd_string)DD_STR("TAG")))
	{
		have_id3v1 = true;
		id3v1_offset = end - 128;
		end -= 128;
		add_tag_row(&s, end, (dd_string)DD_STR("ID3v1 tag"), 128);

		if (end - first.offset >= 227 && lf_starts_with(lf_file_view(f, end - 227, 4), (dd_string)DD_STR("TAG+")))
		{
			end -= 227;
			add_tag_row(&s, end, (dd_string)DD_STR("Extended ID3v1 tag"), 227);
		}
	}

	if (!lf_file_ok(f))
	{
		return mpa_fail(context, f->failed, "");
	}

	for (i = 0; i < max_tags && end > first.offset; ++i)
	{
		const uint64_t ape_found = lf_read_ape_tag(f, end, arena, out);
		const uint64_t ape = ape_found < end - first.offset ? ape_found : end - first.offset;
		uint64_t lyrics;
		uint64_t appended;

		if (ape != 0)
		{
			end -= ape;
			add_tag_row(&s, end, (dd_string)DD_STR("APE tag"), ape);
			continue;
		}

		lyrics = lyrics3_size(f, first.offset, end);
		if (lyrics != 0)
		{
			end -= lyrics;
			add_tag_row(&s, end, (dd_string)DD_STR("Lyrics3 tag"), lyrics);
			continue;
		}

		appended = appended_id3v2_size(f, first.offset, end);
		if (appended != 0)
		{
			end -= appended;
			(void)read_other_id3v2(f, arena, end, context->budget, out);
			add_tag_row(&s, end, (dd_string)DD_STR("ID3v2.4 tag after the audio"), appended);
			continue;
		}

		break;
	}

	if (!lf_file_ok(f))
	{
		return mpa_fail(context, f->failed, "");
	}

	audio_end = end > audio_start ? end : audio_start;
	if (s.inspect)
	{
		char buf[256];

		snprintf(buf, sizeof buf, "offset %" PRIu64 ", %" PRIu64 " bytes", audio_start, audio_end - audio_start);
		add_audio_row(&s, (dd_string)DD_STR("Audio"), dd_arena_string(arena, dd_string_cstr(buf)));
	}

	/* A counted stream's bit rate is its bytes over its frames' samples, unless Info marks it constant. */
	stream_bit_rate = frame_bit_rate;
	if (total != 0 && vbr.bytes != 0 && !vbr.constant)
	{
		stream_bit_rate = ((uint64_t)vbr.bytes * 8 * first.audio.sample_rate + total / 2) / total;
	}

	trimmed = vbr.trims ? (uint64_t)vbr.delay + vbr.padding : 0;

	if (have_itunes)
	{
		duration = (double)itunes_samples / first.audio.sample_rate;
		if (s.inspect)
		{
			char buf[256];

			snprintf(buf, sizeof buf, "%" PRIu64 " samples from iTunSMPB", itunes_samples);
			add_audio_row(&s, (dd_string)DD_STR("Duration"), dd_arena_string(arena, dd_string_cstr(buf)));
		}
	}
	else if (total > trimmed)
	{
		duration = (double)(total - trimmed) / first.audio.sample_rate;
		if (s.inspect)
		{
			char buf[256];

			snprintf(buf, sizeof buf, "%" PRIu64 " samples from the frame count", total - trimmed);
			add_audio_row(&s, (dd_string)DD_STR("Duration"), dd_arena_string(arena, dd_string_cstr(buf)));
		}
	}
	else if (frame_bit_rate != 0)
	{
		duration = (double)(audio_end - audio_start) * 8 / (double)frame_bit_rate;
		if (s.inspect)
		{
			add_audio_row(&s, (dd_string)DD_STR("Duration"), (dd_string)DD_STR("from the bit rate"));
		}
	}

	stream = lf_media_stream_push(arena, out);
	if (stream == NULL)
	{
		return mpa_fail(context, DD_LIMIT, "the scan ran out of memory");
	}

	stream->kind = LF_MEDIA_STREAM_KIND_AUDIO;
	stream->codec = dd_string_cstr(codec);
	stream->bit_rate = stream_bit_rate;
	lf_apply_audio_header(&first.audio, &stream->audio);
	stream->duration = duration;

	out->brand = first.audio.profile;

	/* Last, as it takes only what no other tag gave. */
	if (have_id3v1)
	{
		(void)lf_read_id3v1(f, id3v1_offset, arena, out);
	}

	if (s.inspect)
	{
		sort_tag_rows(s.tags, s.tag_count);
		lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Tags"), (dd_string)DD_STR("mpa.tags"), false);
		for (i = 0; i < s.tag_count; ++i)
		{
			lf_rows_add_structure(arena, &out->structure, s.tags[i].key, s.tags[i].value, dd_string_make(NULL, 0),
			                      dd_string_make(NULL, 0));
		}
		lf_rows_add_section(arena, &out->structure, (dd_string)DD_STR("Audio"), (dd_string)DD_STR("mpa.audio"), true);
		for (i = 0; i < s.audio_count; ++i)
		{
			lf_rows_add_structure(arena, &out->structure, s.audio_keys[i], s.audio_values[i], dd_string_make(NULL, 0),
			                      dd_string_make(NULL, 0));
		}
		lf_rows_finish_sections(arena, &out->structure);
	}

	if (!lf_file_ok(f))
	{
		return mpa_fail(context, f->failed, "");
	}
	if (arena->failed)
	{
		return mpa_fail(context, DD_LIMIT, "the scan ran out of memory");
	}
	return DD_OK;
}
