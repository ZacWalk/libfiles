// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The media scan's front: telling the containers apart, dispatching to each one's scanner,
// and what every scan finishes with - the duration and bit rate, whether the scan is complete, and the
// names its pixel formats take. Also the small rules every scanner shares: text as tags store it, FourCC
// names and dates counted in seconds.

#include "id3_internal.h"
#include "identify_internal.h"
#include "media_internal.h"
#include "scan_internal.h"
#include "result_internal.h"
#include "text_internal.h"
#include "write_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(lf_media_tag) == 24, "lf_media_tag is 24 bytes");
_Static_assert(sizeof(lf_embedded_image) == 48, "lf_embedded_image is 48 bytes");
_Static_assert(sizeof(lf_video_format) == 72, "lf_video_format is 72 bytes");
_Static_assert(sizeof(lf_audio_format) == 24, "lf_audio_format is 24 bytes");
_Static_assert(sizeof(lf_media_stream) == 176, "lf_media_stream is 176 bytes");
_Static_assert(sizeof(lf_media_scan_result) == 672, "lf_media_scan_result is 672 bytes");

/* The file-read failure as the scan reports it: the message the reader gives for each code. */
static dd_string file_failure_text(dd_status status)
{
	if (status == DD_TRUNCATED)
	{
		return dd_string_cstr("read past the end of the file");
	}
	if (status == DD_TOO_LARGE)
	{
		return dd_string_cstr("read too large to hold");
	}
	return dd_string_cstr("the file could not be read");
}

/* A transport stream is a run of fixed-size packets, each opening with the 0x47 sync byte: 188 bytes broadcast, 192
   with an M2TS arrival time before each, 204 with Reed-Solomon parity after. One from its first packet shows itself in
   three; one a partial capture or a recorder's dump began mid-packet is found anywhere in its first packet, by four
   packet starts in a row, which tell it from a file that happens to hold a 'G'. */
static bool is_packet_run(dd_view_u8 head, size_t first, size_t packet, size_t packets)
{
	size_t i;

	for (i = 0; i < packets; ++i)
	{
		const size_t at = first + i * packet;
		if (at >= head.len || head.p[at] != 0x47)
		{
			return false;
		}
	}

	return true;
}

static bool is_transport_stream(dd_view_u8 head)
{
	static const size_t packet_sizes[] = {188, 192, 204};
	size_t start;
	size_t k;

	if (is_packet_run(head, 0, 188, 3) || is_packet_run(head, 4, 192, 3) || is_packet_run(head, 0, 204, 3))
	{
		return true;
	}

	for (start = 1; start < 204; ++start)
	{
		for (k = 0; k < sizeof packet_sizes / sizeof packet_sizes[0]; ++k)
		{
			if (is_packet_run(head, start, packet_sizes[k], 4))
			{
				return true;
			}
		}
	}

	return false;
}

lf_media_format lf_detect_media_format(dd_view_u8 head)
{
	if (head.len < 4)
	{
		return LF_MEDIA_FORMAT_UNKNOWN;
	}

	/* HEIF and AVIF stills are ISO base media too, but photos. */
	if (lf_detect_image_format(head) == LF_IMAGE_FORMAT_HEIF)
	{
		return LF_MEDIA_FORMAT_UNKNOWN;
	}

	if (head.len >= 16 && lf_is_asf(head))
	{
		return LF_MEDIA_FORMAT_ASF;
	}

	if (head.len >= 12)
	{
		const uint32_t id = lf_load_le32(head.p);
		const uint32_t type = lf_load_le32(head.p + 8);

		if ((id == lf_load_le32((const uint8_t*)"RIFF") || id == lf_load_le32((const uint8_t*)"RF64") ||
		     id == lf_load_le32((const uint8_t*)"BW64")) &&
		    type == lf_load_le32((const uint8_t*)"WAVE"))
		{
			return LF_MEDIA_FORMAT_WAV;
		}
		if (id == lf_load_le32((const uint8_t*)"RIFF") && type == lf_load_le32((const uint8_t*)"AVI "))
		{
			return LF_MEDIA_FORMAT_AVI;
		}
		if (id == lf_load_le32((const uint8_t*)"FORM") &&
		    (type == lf_load_le32((const uint8_t*)"AIFF") || type == lf_load_le32((const uint8_t*)"AIFC")))
		{
			return LF_MEDIA_FORMAT_AIFF;
		}
	}

	if (head.p[0] == 0x1A && head.p[1] == 0x45 && head.p[2] == 0xDF && head.p[3] == 0xA3)
	{
		return LF_MEDIA_FORMAT_MATROSKA;
	}
	if (dd_string_eq(dd_string_make(head.p, 4), dd_string_cstr("fLaC")))
	{
		return LF_MEDIA_FORMAT_FLAC;
	}
	if (dd_string_eq(dd_string_make(head.p, 4), dd_string_cstr("OggS")))
	{
		return LF_MEDIA_FORMAT_OGG;
	}
	if (lf_is_flv(head))
	{
		return LF_MEDIA_FORMAT_FLV;
	}
	if (lf_is_iso_media(head))
	{
		return LF_MEDIA_FORMAT_MP4;
	}
	if (head.p[0] == 0 && head.p[1] == 0 && head.p[2] == 1 && head.p[3] == 0xBA)
	{
		return LF_MEDIA_FORMAT_MPEG_PS;
	}
	if (is_transport_stream(head))
	{
		return LF_MEDIA_FORMAT_MPEG_TS;
	}
	if (lf_is_mpeg_audio(head))
	{
		return LF_MEDIA_FORMAT_MPEG_AUDIO;
	}
	return LF_MEDIA_FORMAT_UNKNOWN;
}

dd_string lf_video_format_hdr_transfer(const lf_video_format* format)
{
	if (format->transfer == 16)
	{
		return dd_string_cstr("PQ");
	}
	if (format->transfer == 18)
	{
		return dd_string_cstr("HLG");
	}
	return dd_string_make(NULL, 0);
}

/* Writes a text into out, which holds it (32 bytes always do), and returns its length. */
static size_t text_into(dd_slice_u8 out, const uint8_t* text, size_t length)
{
	const size_t n = length < out.len ? length : out.len;
	if (n != 0)
	{
		memcpy(out.p, text, n);
	}
	return length;
}

/* "0x00001234": an unprintable FourCC or box type as its hexadecimal value. */
static size_t hex32_text(uint32_t value, dd_slice_u8 out)
{
	char text[16];
	const int n = snprintf(text, sizeof text, "0x%08" PRIX32, (uint32_t)value);
	return text_into(out, (const uint8_t*)text, n < 0 ? 0 : (size_t)n);
}

static bool printable(uint8_t c)
{
	return c >= 0x20 && c < 0x7F;
}

size_t lf_media_fourcc_text(uint32_t little_endian_fourcc, dd_slice_u8 out)
{
	const uint8_t c[4] = {(uint8_t)little_endian_fourcc, (uint8_t)(little_endian_fourcc >> 8),
	                      (uint8_t)(little_endian_fourcc >> 16), (uint8_t)(little_endian_fourcc >> 24)};

	if (printable(c[0]) && printable(c[1]) && printable(c[2]) && printable(c[3]))
	{
		return text_into(out, c, 4);
	}
	return hex32_text(little_endian_fourcc, out);
}

size_t lf_media_box_type_text(uint32_t big_endian_type, dd_slice_u8 out)
{
	const uint8_t c[4] = {(uint8_t)(big_endian_type >> 24), (uint8_t)(big_endian_type >> 16),
	                      (uint8_t)(big_endian_type >> 8), (uint8_t)big_endian_type};
	uint8_t text[16];
	size_t len = 0;
	size_t i;

	/* QuickTime and iTunes name their text atoms with a leading copyright sign, 0xA9 in Mac Roman. */
	for (i = 0; i < 4; ++i)
	{
		if (!printable(c[i]) && c[i] != 0xA9)
		{
			return hex32_text(big_endian_type, out);
		}
	}

	for (i = 0; i < 4; ++i)
	{
		len += lf_text_put_utf8(text + len, c[i] == 0xA9 ? 0x00A9u : (uint32_t)c[i]);
	}

	return text_into(out, text, len);
}

void lf_apply_video_header(const lf_video_header* header, lf_video_draft* video)
{
	if (header->width != 0 && header->height != 0)
	{
		video->width = header->width;
		video->height = header->height;
	}

	if (header->chroma != LF_CHROMA_FORMAT_UNKNOWN)
	{
		video->chroma = header->chroma;
	}
	if (header->bit_depth != 0)
	{
		video->bit_depth = header->bit_depth;
	}
	video->alpha = video->alpha || header->alpha;
	video->interlaced = video->interlaced || header->interlaced;
	video->full_range = video->full_range || header->full_range;
	if (header->color_primaries != 2)
	{
		video->color_primaries = header->color_primaries;
	}
	if (header->transfer != 2)
	{
		video->transfer = header->transfer;
	}
	if (header->matrix != 2)
	{
		video->matrix = header->matrix;
	}
	if (header->profile.len != 0)
	{
		video->profile = header->profile;
	}

	if (video->pixel_aspect_width == 0 && header->pixel_aspect_width != 0 && header->pixel_aspect_height != 0)
	{
		video->pixel_aspect_width = header->pixel_aspect_width;
		video->pixel_aspect_height = header->pixel_aspect_height;
	}

	if (!(video->frame_rate > 0) && header->frame_rate > 0)
	{
		video->frame_rate = header->frame_rate;
	}
}

void lf_apply_audio_header(const lf_audio_header* header, lf_audio_draft* audio)
{
	if (header->sample_rate != 0)
	{
		audio->sample_rate = header->sample_rate;
	}
	if (header->channels != 0)
	{
		audio->channels = header->channels;
	}

	if (header->bits_per_sample != 0)
	{
		audio->bits_per_sample = header->bits_per_sample;
		audio->float_samples = header->float_samples;
	}

	if (header->profile.len != 0)
	{
		audio->profile = header->profile;
	}
}

void lf_finish_media_scan(lf_media_draft* out, uint64_t file_size)
{
	bool any = false;
	bool complete = true;
	double longest = 0.0;
	size_t i;

	for (i = 0; i < out->stream_count; ++i)
	{
		lf_media_stream_draft* s = &out->streams[i];

		if (!(s->duration > 0) || !isfinite(s->duration))
		{
			s->duration = 0;
		}

		if (s->kind == LF_MEDIA_STREAM_KIND_VIDEO)
		{
			any = true;
			s->video.rotation = ((s->video.rotation % 360) + 360) % 360 / 90 * 90;
			if (s->codec.len == 0 || s->video.width == 0 || s->video.height == 0)
			{
				complete = false;
			}
		}
		else if (s->kind == LF_MEDIA_STREAM_KIND_AUDIO)
		{
			any = true;
			if (s->codec.len == 0 || s->audio.sample_rate == 0 || s->audio.channels == 0)
			{
				complete = false;
			}
		}
		else
		{
			continue;
		}

		if (s->duration > longest)
		{
			longest = s->duration;
		}
	}

	if (!(out->duration > 0) || !isfinite(out->duration))
	{
		out->duration = longest;
	}

	/* As FFmpeg's update_stream_timings has it: the file's bits over the duration in whole microseconds. */
	{
		const double microseconds = out->duration > 0 ? round(out->duration * 1e6) : 0.0;
		const double bit_rate = microseconds > 0 ? (double)file_size * 8e6 / microseconds : 0.0;
		out->bit_rate = bit_rate > 0 && bit_rate <= 9.2e18 ? (uint64_t)bit_rate : 0;
	}

	out->complete = any && complete && out->duration > 0;
}

lf_media_stream_draft* lf_media_stream_push(dd_arena* arena, lf_media_draft* out)
{
	lf_media_stream_draft* s = (lf_media_stream_draft*)lf_draft_push(arena, (void**)&out->streams, &out->stream_count,
	                                                                 &out->stream_cap, sizeof(lf_media_stream_draft),
	                                                                 _Alignof(lf_media_stream_draft));
	if (s == NULL)
	{
		return NULL;
	}
	lf_media_stream_reset(s);
	return s;
}

/* ---- The media draft as a block
   ----------------------------------------------------------------------------------- */

/* The tags a draft holds, packed as lf_media_tag records. */
static dd_span pack_tags(dd_packer* p, const lf_media_tag_draft* tags, size_t count)
{
	const dd_span array = dd_pack_array(p, count, sizeof(lf_media_tag), _Alignof(lf_media_tag));
	lf_media_tag* out = (lf_media_tag*)dd_packer_records(p, array);
	size_t i;

	for (i = 0; i < count; ++i)
	{
		lf_media_tag t;

		t.key = dd_pack_string(p, tags[i].key);
		t.value = dd_pack_string(p, tags[i].value);
		t.language = dd_pack_string(p, tags[i].language);
		if (out != NULL)
		{
			out[i] = t;
		}
	}

	return array;
}

/* The pictures a draft holds, packed as lf_embedded_image records: their bytes copied, their text packed. */
static dd_span pack_pictures(dd_packer* p, const lf_media_picture_draft* pictures, size_t count)
{
	const dd_span array = dd_pack_array(p, count, sizeof(lf_embedded_image), _Alignof(lf_embedded_image));
	lf_embedded_image* out = (lf_embedded_image*)dd_packer_records(p, array);
	size_t i;

	for (i = 0; i < count; ++i)
	{
		lf_embedded_image e;

		memset(&e, 0, sizeof e);
		e.location = pictures[i].location;
		e.data = dd_pack_bytes(p, pictures[i].data);
		e.mime_type = dd_pack_string(p, pictures[i].mime_type);
		e.description = dd_pack_string(p, pictures[i].description);
		e.type = pictures[i].type;
		e.pad = 0;
		if (out != NULL)
		{
			out[i] = e;
		}
	}

	return array;
}

/* The streams a draft holds, packed as lf_media_stream records, each with its tags. */
static dd_span pack_streams(dd_packer* p, const lf_media_stream_draft* streams, size_t count)
{
	const dd_span array = dd_pack_array(p, count, sizeof(lf_media_stream), _Alignof(lf_media_stream));
	lf_media_stream* out = (lf_media_stream*)dd_packer_records(p, array);
	size_t i;

	for (i = 0; i < count; ++i)
	{
		const lf_media_stream_draft* s = &streams[i];
		lf_media_stream st;

		memset(&st, 0, sizeof st);
		st.id = s->id;
		st.duration = s->duration;
		st.bit_rate = s->bit_rate;
		st.kind = s->kind;
		st.is_default = s->is_default ? 1u : 0u;
		st.commentary = s->commentary ? 1u : 0u;
		st.audio_description = s->audio_description ? 1u : 0u;
		st.codec = dd_pack_string(p, s->codec);
		st.codec_tag = dd_pack_string(p, s->codec_tag);
		st.language = dd_pack_string(p, s->language);
		st.title = dd_pack_string(p, s->title);

		st.video.frame_rate = s->video.frame_rate;
		st.video.width = s->video.width;
		st.video.height = s->video.height;
		st.video.pixel_aspect_width = s->video.pixel_aspect_width;
		st.video.pixel_aspect_height = s->video.pixel_aspect_height;
		st.video.rotation = s->video.rotation;
		st.video.mirrored = s->video.mirrored ? 1u : 0u;
		st.video.chroma = s->video.chroma;
		st.video.bit_depth = s->video.bit_depth;
		st.video.alpha = s->video.alpha ? 1u : 0u;
		st.video.interlaced = s->video.interlaced ? 1u : 0u;
		st.video.full_range = s->video.full_range ? 1u : 0u;
		st.video.color_primaries = s->video.color_primaries;
		st.video.transfer = s->video.transfer;
		st.video.matrix = s->video.matrix;
		st.video.profile = dd_pack_string(p, s->video.profile);

		st.audio.sample_rate = s->audio.sample_rate;
		st.audio.channels = s->audio.channels;
		st.audio.bits_per_sample = s->audio.bits_per_sample;
		st.audio.float_samples = s->audio.float_samples ? 1u : 0u;
		st.audio.profile = dd_pack_string(p, s->audio.profile);

		st.tags = pack_tags(p, s->tags, s->tag_count);
		if (out != NULL)
		{
			out[i] = st;
		}
	}

	return array;
}

static void layout_media_scan_result(dd_packer* p, const void* draft_ptr)
{
	const lf_media_draft* d = (const lf_media_draft*)draft_ptr;
	const dd_ref root = dd_pack_space(p, sizeof(lf_media_scan_result), _Alignof(lf_media_scan_result));
	const dd_ref brand = dd_pack_string(p, d->brand);
	const dd_span streams = pack_streams(p, d->streams, d->stream_count);
	const dd_span tags = pack_tags(p, d->tags, d->tag_count);
	const dd_ref xmp = dd_pack_bytes(p, d->xmp);
	const dd_span pictures = pack_pictures(p, d->pictures, d->picture_count);
	const dd_span structure = lf_pack_structure_rows(p, &d->structure);
	const dd_ref error_text = dd_pack_string(p, d->error_text);
	lf_media_scan_result* r = (lf_media_scan_result*)dd_packer_at(p, root);

	lf_pack_properties_data(p, &d->properties, r != NULL ? &r->properties : NULL);
	if (r == NULL)
	{
		return;
	}

	r->duration = d->duration;
	r->bit_rate = d->bit_rate;
	r->brand = brand;
	r->streams = streams;
	r->tags = tags;
	r->xmp = xmp;
	r->pictures = pictures;
	r->structure = structure;
	r->error.status = (uint32_t)d->error_status;
	r->error.text = error_text;
	r->format = d->format;
	r->success = d->success ? 1u : 0u;
	r->complete = d->complete ? 1u : 0u;
	r->pad[0] = 0;
	r->pad[1] = 0;
}

/* ---- The scan
   ----------------------------------------------------------------------------------------------------- */

/* A scan that did not finish keeps what it says of the file's format, and why it stopped: nothing else is reported. */
static void media_failed(lf_media_draft* d, dd_status status, dd_string text)
{
	const uint32_t format = d->format;
	memset(d, 0, sizeof *d);
	d->format = format;
	d->error_status = status;
	d->error_text = text;
}

/* Interprets the recording into the draft: the ID3v2 tag before the audio, then the container's scanner, then what
   every scan finishes with. */
void lf_media_scan_file(lf_file* f, lf_media_format format, lf_scan_intent intent, const lf_scan_limits* limits,
                        dd_arena* arena, lf_media_draft* out)
{
	lf_media_budget budget;
	lf_media_context context;
	dd_status status = DD_OK;
	uint64_t tag_size = 0;
	uint8_t head[LF_ID3_HEADER_SIZE];

	memset(out, 0, sizeof *out);
	out->format = (uint32_t)format;
	if (f->size < 16)
	{
		media_failed(out, DD_TRUNCATED, dd_string_cstr("the file is too short to be audio or video"));
		return;
	}
	if (!lf_file_ok(f))
	{
		media_failed(out, f->failed, file_failure_text(f->failed));
		return;
	}

	lf_file_read(f, 0, lf_slice_u8_make(head, sizeof head));
	if (!lf_file_ok(f))
	{
		media_failed(out, f->failed, file_failure_text(f->failed));
		return;
	}
	if (format == LF_MEDIA_FORMAT_MPEG_AUDIO || format == LF_MEDIA_FORMAT_FLAC)
	{
		tag_size = lf_leading_id3_size(lf_view_u8_make(head, sizeof head));
	}

	budget.left = limits->media_inflated_bytes;

	if (tag_size != 0)
	{
		(void)lf_read_id3v2(f, 0, &budget, arena, out);
	}

	context.file = f;
	context.intent = intent;
	context.budget = &budget;
	context.arena = arena;
	context.out = out;

	switch (format)
	{
	case LF_MEDIA_FORMAT_MP4: status = lf_scan_mp4_media(&context); break;
	case LF_MEDIA_FORMAT_MATROSKA: status = lf_scan_matroska_media(&context); break;
	case LF_MEDIA_FORMAT_AVI: status = lf_scan_avi_media(&context); break;
	case LF_MEDIA_FORMAT_WAV: status = lf_scan_wav_media(&context); break;
	case LF_MEDIA_FORMAT_AIFF: status = lf_scan_aiff_media(&context); break;
	case LF_MEDIA_FORMAT_ASF: status = lf_scan_asf_media(&context); break;
	case LF_MEDIA_FORMAT_MPEG_AUDIO: status = lf_scan_mpeg_audio_media(&context, tag_size); break;
	case LF_MEDIA_FORMAT_FLAC: status = lf_scan_flac_media(&context, tag_size); break;
	case LF_MEDIA_FORMAT_OGG: status = lf_scan_ogg_media(&context); break;
	case LF_MEDIA_FORMAT_FLV: status = lf_scan_flv_media(&context); break;
	case LF_MEDIA_FORMAT_MPEG_TS: status = lf_scan_mpeg_ts_media(&context); break;
	case LF_MEDIA_FORMAT_MPEG_PS: status = lf_scan_mpeg_ps_media(&context); break;
	case LF_MEDIA_FORMAT_UNKNOWN:
		media_failed(out, DD_UNSUPPORTED, dd_string_cstr("the file is not audio or video libfiles reads"));
		return;
	}

	if (!lf_file_ok(f))
	{
		media_failed(out, f->failed, file_failure_text(f->failed));
		return;
	}

	if (status != DD_OK)
	{
		const dd_string text = out->error_text;
		media_failed(out, status, text);
		out->format = (uint32_t)format;
		return;
	}

	lf_finish_media_scan(out, f->size);
	out->success = true;
}

dd_status lf_scan_media(const dd_file_reader* file, const lf_scan_options* options, dd_arena* scratch, dd_pack* pack,
                        const lf_media_scan_result** out, dd_error* error)
{
	const lf_scan_limits limits = lf_scan_limits_of(options);
	const lf_scan_intent intent = options != NULL ? options->intent : LF_SCAN_INTENT_INDEX;
	dd_arena_mark mark;
	lf_file f;
	lf_media_draft* draft;
	const dd_block* block = NULL;
	dd_status status;

	if (out == NULL || pack == NULL || file == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the file and somewhere for the result are required");
	}
	if (scratch == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "scratch is required");
	}

	mark = dd_arena_save(scratch);
	draft = (lf_media_draft*)dd_arena_alloc(scratch, sizeof *draft, _Alignof(lf_media_draft));
	if (draft != NULL)
	{
		lf_file_init_reader(&f, file, scratch, LF_FILE_BLOCK_SIZE);
		if (!scratch->failed)
		{
			/* One identification for the scan, read_packet and plan_update: a leading ID3v2 tag says nothing of what
			   follows it, and FLAC is sometimes tagged that way too. */
			const lf_file_type type = f.size < 16 ? LF_FILE_TYPE_UNKNOWN : lf_identify_read(&f);
			lf_media_scan_file(&f, lf_file_type_info_of(type)->media, intent, &limits, scratch, draft);
		}
	}

	if (scratch->failed)
	{
		status = lf_fail(error, lf_arena_status(scratch), "the scan's scratch ran out");
	}
	else
	{
		status = dd_pack_make(layout_media_scan_result, draft, LF_MEDIA_SCAN_RESULT_MAGIC, LF_MEDIA_SCAN_RESULT_VERSION,
		                      pack, &block);
		if (status != DD_OK)
		{
			status = lf_fail(error, status,
			                 status == DD_TOO_SMALL ? "the buffer is smaller than the scan"
			                                        : "the scan could not be packed");
		}
	}
	dd_arena_restore(scratch, mark);
	if (status == DD_OK)
	{
		*out = (const lf_media_scan_result*)block;
	}
	return status;
}
