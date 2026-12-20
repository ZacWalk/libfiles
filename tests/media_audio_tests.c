// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Tests of the audio codec header parsers, the Windows stream structures and the codec name tables. Every
// header is built field by field, then read whole, cut short at every byte and damaged bit by bit.

#include "lf_test_support.h"

#include "media_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static dd_string str(const char* s)
{
	return dd_string_cstr(s);
}

static uint32_t le_fourcc(const char* s)
{
	return (uint32_t)(uint8_t)s[0] | (uint32_t)(uint8_t)s[1] << 8 | (uint32_t)(uint8_t)s[2] << 16 |
	       (uint32_t)(uint8_t)s[3] << 24;
}

/* ---- Headers, streams and what a refusal must leave alone
   -------------------------------------------------------------- */

static lf_audio_header audio_header(void)
{
	lf_audio_header h;
	memset(&h, 0, sizeof h);
	return h;
}

/* A video codec header, given the colour defaults the video readers start from. */
static lf_video_header video_header(void)
{
	lf_video_header h;
	lf_video_header_reset(&h);
	return h;
}

/* A stream as the readers see one before they fill it: the colour defaults lf_media_stream_push gives, and the data
   kind that a stream no reader names keeps. */
static lf_media_stream_draft stream_draft(void)
{
	lf_media_stream_draft s;
	memset(&s, 0, sizeof s);
	s.kind = LF_MEDIA_STREAM_KIND_DATA;
	s.video.color_primaries = 2;
	s.video.transfer = 2;
	s.video.matrix = 2;
	return s;
}

static bool parse_aac_config(dd_view_u8 config, lf_audio_header* h)
{
	return lf_parse_aac_config(config, lft_arena(), h);
}

static bool parse_adts_header(dd_view_u8 data, lf_audio_header* h)
{
	return lf_parse_adts_header(data, lft_arena(), h);
}

static bool parse_ac3_config(dd_view_u8 config, lf_audio_header* h)
{
	return lf_parse_ac3_config(config, lft_arena(), h);
}

static bool parse_eac3_config(dd_view_u8 config, lf_audio_header* h)
{
	return lf_parse_eac3_config(config, lft_arena(), h);
}

static bool parse_dts_frame(dd_view_u8 data, lf_audio_header* h)
{
	return lf_parse_dts_frame(data, lft_arena(), h);
}

static bool parse_vorbis_header(dd_view_u8 data, lf_audio_header* h)
{
	return lf_parse_vorbis_header(data, lft_arena(), h);
}

static bool parse_alac_config(dd_view_u8 data, lf_audio_header* h)
{
	return lf_parse_alac_config(data, lft_arena(), h);
}

static bool parse_speex_header(dd_view_u8 data, lf_audio_header* h)
{
	return lf_parse_speex_header(data, lft_arena(), h);
}

/* The codec name is given back only when the parser names one. */
static bool parse_ac3_frame(dd_view_u8 data, lf_audio_header* h, dd_string* codec)
{
	const char* name = NULL;
	const bool ok = lf_parse_ac3_frame(data, lft_arena(), h, &name);
	if (name != NULL)
	{
		*codec = str(name);
	}
	return ok;
}

static bool parse_mpeg_audio_header(uint32_t header, lf_audio_header* h, dd_string* codec)
{
	const char* name = NULL;
	const bool ok = lf_parse_mpeg_audio_header(header, lft_arena(), h, &name);
	if (name != NULL)
	{
		*codec = str(name);
	}
	return ok;
}

static bool read_wave_format(dd_view_u8 data, lf_media_stream_draft* s, uint32_t* bytes_per_second,
                             uint16_t* block_align)
{
	return lf_read_wave_format(data, lft_arena(), s, bytes_per_second, block_align);
}

static bool read_bitmap_info(dd_view_u8 data, lf_media_stream_draft* s)
{
	return lf_read_bitmap_info(data, lft_arena(), s);
}

/* The chroma, depth and alpha a draft video states, named as a still image's format is. */
static dd_string pixel_format_of(const lf_video_draft* v)
{
	lf_video_format format;
	uint8_t name[LF_PICTURE_NAME_MAX];
	size_t length;

	memset(&format, 0, sizeof format);
	format.chroma = v->chroma;
	format.bit_depth = v->bit_depth;
	format.alpha = v->alpha ? 1u : 0u;
	length = lf_video_format_pixel_format(&format, dd_slice_u8_make(name, sizeof name));
	return dd_string_of_bytes(lft_bytes(name, length <= sizeof name ? length : 0));
}

static dd_string describe(const lf_audio_header* h)
{
	return lft_concat(14, lft_u64_text(h->sample_rate), str(" Hz, "), lft_u64_text(h->channels), str(" ch, "),
	                  lft_u64_text(h->bits_per_sample), str(h->float_samples ? " float" : " int"), str(", '"),
	                  h->profile, str("', "), lft_u64_text(h->bit_rate), str(" b/s, "),
	                  lft_u64_text(h->samples_per_frame), str(" samples, "),
	                  lft_concat(2, lft_u64_text(h->frame_bytes), str(" bytes")));
}

static dd_string describe_stream(const lf_media_stream_draft* s)
{
	const dd_string head = lft_concat(5, str("'"), s->codec, str("' '"), s->codec_tag, str("' "));
	if (s->kind == LF_MEDIA_STREAM_KIND_AUDIO)
	{
		return lft_concat(10, head, str("audio: "), lft_u64_text(s->audio.sample_rate), str(" Hz, "),
		                  lft_u64_text(s->audio.channels), str(" ch, "), lft_u64_text(s->audio.bits_per_sample),
		                  str(s->audio.float_samples ? " float, '" : " int, '"), s->audio.profile, str("'"));
	}
	if (s->kind == LF_MEDIA_STREAM_KIND_VIDEO)
	{
		return lft_concat(8, head, str("video: "), lft_u64_text(s->video.width), str("x"),
		                  lft_u64_text(s->video.height), str(" "), pixel_format_of(&s->video),
		                  str(s->video.full_range ? " full" : ""));
	}
	return lft_concat(2, head, str("data"));
}

/* What a parser is handed to fill, so that a refusal can be seen to leave it alone. */
static lf_audio_header sentinel_header(void)
{
	lf_audio_header h = audio_header();
	h.sample_rate = 1;
	h.channels = 99;
	h.bits_per_sample = 7;
	h.float_samples = true;
	h.profile = str("untouched");
	h.bit_rate = 3;
	h.samples_per_frame = 5;
	h.frame_bytes = 9;
	return h;
}

static dd_string sentinel_text(void)
{
	const lf_audio_header h = sentinel_header();
	return describe(&h);
}

static lf_media_stream_draft sentinel_stream(void)
{
	lf_media_stream_draft s = stream_draft();
	s.codec = str("untouched");
	s.codec_tag = str("untouched");
	s.audio.sample_rate = 1;
	s.video.width = 3;
	return s;
}

static dd_string sentinel_stream_text(void)
{
	const lf_media_stream_draft s = sentinel_stream();
	return describe_stream(&s);
}

/* What a parser made of bytes: whether it read them, its outputs described, and whether a refusal left every output as
   it was. */
typedef struct outcome
{
	bool ok;
	dd_string found;
	bool untouched;
} outcome;

typedef outcome (*parser)(dd_view_u8 data);
typedef bool (*audio_parse)(dd_view_u8 data, lf_audio_header* h);

static outcome run_audio(audio_parse parse, dd_view_u8 data)
{
	lf_audio_header h = sentinel_header();
	outcome o;
	o.ok = parse(data, &h);
	o.found = describe(&h);
	o.untouched = o.ok || dd_string_eq(o.found, sentinel_text());
	return o;
}

static outcome run_aac_config(dd_view_u8 data)
{
	return run_audio(parse_aac_config, data);
}

static outcome run_adts_header(dd_view_u8 data)
{
	return run_audio(parse_adts_header, data);
}

static outcome run_ac3_config(dd_view_u8 data)
{
	return run_audio(parse_ac3_config, data);
}

static outcome run_eac3_config(dd_view_u8 data)
{
	return run_audio(parse_eac3_config, data);
}

static outcome run_dts_frame(dd_view_u8 data)
{
	return run_audio(parse_dts_frame, data);
}

static outcome run_vorbis_header(dd_view_u8 data)
{
	return run_audio(parse_vorbis_header, data);
}

static outcome run_alac_config(dd_view_u8 data)
{
	return run_audio(parse_alac_config, data);
}

static outcome run_speex_header(dd_view_u8 data)
{
	return run_audio(parse_speex_header, data);
}

static outcome run_ac3_frame(dd_view_u8 data)
{
	lf_audio_header h = sentinel_header();
	dd_string codec = str("untouched");
	outcome o;
	o.ok = parse_ac3_frame(data, &h, &codec);
	o.found = lft_concat(3, codec, str(": "), describe(&h));
	o.untouched = o.ok || dd_string_eq(o.found, lft_concat(2, str("untouched: "), sentinel_text()));
	return o;
}

static outcome run_opus_head(dd_view_u8 data)
{
	lf_audio_header h = sentinel_header();
	uint32_t pre_skip = 77;
	outcome o;
	o.ok = lf_parse_opus_head(data, lft_arena(), &h, &pre_skip);
	o.found = lft_concat(3, lft_u64_text(pre_skip), str(": "), describe(&h));
	o.untouched = o.ok || dd_string_eq(o.found, lft_concat(2, str("77: "), sentinel_text()));
	return o;
}

static outcome run_flac_streaminfo(dd_view_u8 data)
{
	lf_audio_header h = sentinel_header();
	uint64_t samples = 77;
	outcome o;
	o.ok = lf_parse_flac_streaminfo(data, lft_arena(), &h, &samples);
	o.found = lft_concat(3, lft_u64_text(samples), str(": "), describe(&h));
	o.untouched = o.ok || dd_string_eq(o.found, lft_concat(2, str("77: "), sentinel_text()));
	return o;
}

static outcome run_wave_format(dd_view_u8 data)
{
	lf_media_stream_draft s = sentinel_stream();
	uint32_t bytes_per_second = 77;
	uint16_t block_align = 77;
	outcome o;
	o.ok = read_wave_format(data, &s, &bytes_per_second, &block_align);
	o.found = lft_concat(5, lft_u64_text(bytes_per_second), str(" "), lft_u64_text(block_align), str(": "),
	                     describe_stream(&s));
	o.untouched = o.ok || dd_string_eq(o.found, lft_concat(2, str("77 77: "), sentinel_stream_text()));
	return o;
}

static outcome run_bitmap_info(dd_view_u8 data)
{
	lf_media_stream_draft s = sentinel_stream();
	outcome o;
	o.ok = read_bitmap_info(data, &s);
	o.found = describe_stream(&s);
	o.untouched = o.ok || dd_string_eq(o.found, sentinel_stream_text());
	return o;
}

/* Every prefix of data, each copied to a buffer of its own so that a read past it is caught: refused while shorter than
   shortest, and read from there on - as the whole is, when stable. A refusal must leave the outputs as they were. */
static void check_prefixes(dd_test* t, parser parse, dd_view_u8 data, size_t shortest, bool stable)
{
	const outcome whole = parse(data);
	int64_t wrong = 0;
	size_t n;

	DD_EXPECT(t, whole.ok);
	for (n = 0; n < data.len; ++n)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const outcome o = parse(lft_bytes(data.p, n));
		if (!o.untouched || o.ok != (n >= shortest) || (o.ok && stable && !dd_string_eq(o.found, whole.found)))
		{
			++wrong;
		}
		dd_arena_restore(lft_arena(), mark);
	}
	DD_EXPECT_EQ_I64(t, 0, wrong);
}

/* Every bit of 64 bytes from from flipped, and each of those bytes cleared and set: whatever the parser makes of it, it
   reads within the data and a refusal leaves the outputs alone. */
static void check_damage(dd_test* t, parser parse, dd_view_u8 data, size_t from)
{
	static const uint32_t values[] = {0x00, 0xFF};
	const size_t reach = data.len < from + 64 ? data.len : from + 64;
	int64_t wrong = 0;
	size_t bit;
	size_t at;
	size_t v;

	for (bit = from * 8; bit < reach * 8; ++bit)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		if (!parse(lft_with_byte(data, bit / 8, data.p[bit / 8] ^ 0x80u >> bit % 8)).untouched)
		{
			++wrong;
		}
		dd_arena_restore(lft_arena(), mark);
	}
	for (at = from; at < reach; ++at)
	{
		for (v = 0; v < sizeof values / sizeof values[0]; ++v)
		{
			const dd_arena_mark mark = dd_arena_save(lft_arena());
			if (!parse(lft_with_byte(data, at, values[v])).untouched)
			{
				++wrong;
			}
			dd_arena_restore(lft_arena(), mark);
		}
	}
	DD_EXPECT_EQ_I64(t, 0, wrong);
}

/* ---- AAC
   -------------------------------------------------------------------------------------------------------------- */

static void put_object_type(lft_msb* w, uint32_t type)
{
	if (type >= 31)
	{
		lft_msb_put(w, 31, 5);
		lft_msb_put(w, type - 32, 6);
	}
	else
	{
		lft_msb_put(w, type, 5);
	}
}

/* An AudioSpecificConfig of a General Audio type that is not error resilient: its common fields, then a
   GASpecificConfig with no core coder and no extension. */
static dd_view_u8 ga_config_framed(uint32_t type, uint32_t rate_index, uint32_t channels, bool short_frames)
{
	lft_msb w = lft_msb_begin();
	put_object_type(&w, type);
	lft_msb_put(&w, rate_index, 4);
	lft_msb_put(&w, channels, 4);
	lft_msb_put(&w, short_frames ? 1 : 0, 1);
	lft_msb_put(&w, 0, 1);
	lft_msb_put(&w, 0, 1);
	return lft_msb_view(&w);
}

static dd_view_u8 ga_config(uint32_t type, uint32_t rate_index, uint32_t channels)
{
	return ga_config_framed(type, rate_index, channels, false);
}

/* AAC LC at 24 kHz, followed by the backward-compatible extension that signals SBR, and PS with it. */
static dd_view_u8 compatible_he_aac(uint32_t channels, bool sbr_present, bool ps)
{
	lft_msb w = lft_msb_begin();
	lft_msb_put(&w, 2, 5);
	lft_msb_put(&w, 6, 4);
	lft_msb_put(&w, channels, 4);
	lft_msb_put(&w, 0, 3);
	lft_msb_put(&w, 0x2B7, 11);
	lft_msb_put(&w, 5, 5);
	lft_msb_put(&w, sbr_present ? 1 : 0, 1);
	if (sbr_present)
	{
		lft_msb_put(&w, 3, 4);
	}
	if (ps)
	{
		lft_msb_put(&w, 0x548, 11);
		lft_msb_put(&w, 1, 1);
	}
	lft_msb_align(&w);
	return lft_msb_view(&w);
}

/* A program_config_element: a single and a pair at the front, a pair at the side, an LFE, a coupling channel and a
   comment - six channels output. */
static void put_program_config(lft_msb* w)
{
	/* Element tag, object type and rate; then the front, side, back, LFE, data and coupling element counts. */
	lft_msb_put(w, 0, 4);
	lft_msb_put(w, 1, 2);
	lft_msb_put(w, 3, 4);
	lft_msb_put(w, 2, 4);
	lft_msb_put(w, 1, 4);
	lft_msb_put(w, 0, 4);
	lft_msb_put(w, 1, 2);
	lft_msb_put(w, 0, 3);
	lft_msb_put(w, 1, 4);
	/* No mono mixdown; a stereo mixdown, element 1; a matrix mixdown, index 2 with pseudo surround. */
	lft_msb_put(w, 0, 1);
	lft_msb_put(w, 1, 1);
	lft_msb_put(w, 1, 4);
	lft_msb_put(w, 1, 1);
	lft_msb_put(w, 2, 2);
	lft_msb_put(w, 1, 1);
	/* The elements, each a pair flag and a tag, in that order; the LFE's tag; the coupling channel. */
	lft_msb_put(w, 0, 1);
	lft_msb_put(w, 0, 4);
	lft_msb_put(w, 1, 1);
	lft_msb_put(w, 1, 4);
	lft_msb_put(w, 1, 1);
	lft_msb_put(w, 2, 4);
	lft_msb_put(w, 0, 4);
	lft_msb_put(w, 0, 1);
	lft_msb_put(w, 0, 4);
	lft_msb_align(w);
	lft_msb_put(w, 3, 8);
	lft_msb_put(w, 'a', 8);
	lft_msb_put(w, 'b', 8);
	lft_msb_put(w, 'c', 8);
}

static lf_audio_header read_aac(dd_view_u8 config, bool* ok)
{
	lf_audio_header h = audio_header();
	*ok = parse_aac_config(config, &h);
	return h;
}

/* A config of bits given as pairs of value and width. */
static dd_view_u8 config_of(const uint64_t* fields, size_t pairs)
{
	lft_msb w = lft_msb_begin();
	size_t i;
	for (i = 0; i < pairs; ++i)
	{
		lft_msb_put(&w, fields[2 * i], (uint32_t)fields[2 * i + 1]);
	}
	lft_msb_align(&w);
	return lft_msb_view(&w);
}

static void media_audio_aac_configs_give_the_object_type_rate_channels_and_frame_length(dd_test* t)
{
	static const struct
	{
		uint32_t type;
		const char* profile;
	} named[] = {{1, "Main"}, {2, "LC"}, {3, "SSR"}, {4, "LTP"}};
	static const uint32_t rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
	                                   22050, 16000, 12000, 11025, 8000,  7350};
	static const uint32_t channels[16] = {0, 1, 2, 3, 4, 5, 6, 8, 0, 0, 0, 7, 8, 24, 8, 0};
	static const uint32_t reserved_types[] = {0, 10, 11, 18, 47, 95};
	static const uint64_t escaped_rate[] = {2, 5, 15, 4, 50000, 24, 2, 4, 0, 3};
	static const uint64_t escaped_zero[] = {2, 5, 15, 4, 0, 24, 2, 4, 0, 3};
	static const uint64_t als_fields[] = {31, 5, 4, 6, 3, 4, 2, 4};
	lf_audio_header lc = audio_header();
	lf_audio_header untouched = sentinel_header();
	lf_audio_header h;
	bool ok = false;
	size_t i;
	uint32_t index;

	lft_begin(t);
	/* LC at 44.1 kHz in stereo, as most MP4 files hold it. */
	DD_EXPECT(t, parse_aac_config(lft_u8s(2, 0x12, 0x10), &lc));
	DD_EXPECT_EQ_U64(t, 44100, lc.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, lc.channels);
	DD_EXPECT_STR(t, "LC", lc.profile);
	DD_EXPECT_EQ_U64(t, 1024, lc.samples_per_frame);
	DD_EXPECT_EQ_U64(t, 0, lc.bits_per_sample);
	DD_EXPECT(t, !lc.float_samples);
	DD_EXPECT_EQ_U64(t, 0, lc.bit_rate);
	DD_EXPECT_EQ_U64(t, 0, lc.frame_bytes);

	for (i = 0; i < sizeof named / sizeof named[0]; ++i)
	{
		h = read_aac(ga_config_framed(named[i].type, 3, 1, true), &ok);
		DD_EXPECT(t, ok);
		DD_EXPECT_STR(t, named[i].profile, h.profile);
		DD_EXPECT_EQ_U64(t, 48000, h.sample_rate);
		DD_EXPECT_EQ_U64(t, 1, h.channels);
		DD_EXPECT_EQ_U64(t, 960, h.samples_per_frame);
	}

	for (index = 0; index < 13; ++index)
	{
		DD_EXPECT_EQ_U64(t, rates[index], read_aac(ga_config(2, index, 2), &ok).sample_rate);
		DD_EXPECT(t, ok);
	}

	/* The 24-bit frequency index 15 escapes to. */
	DD_EXPECT_EQ_U64(t, 50000, read_aac(config_of(escaped_rate, 5), &ok).sample_rate);
	DD_EXPECT(t, ok);

	for (index = 1; index < 16; ++index)
	{
		h = read_aac(ga_config(2, 4, index), &ok);
		DD_EXPECT(t, ok == (channels[index] != 0));
		if (ok)
		{
			DD_EXPECT_EQ_U64(t, channels[index], h.channels);
		}
	}

	/* Reserved rates, an escaped rate of 0, and reserved object types. */
	DD_EXPECT(t, !parse_aac_config(ga_config(2, 13, 2), &untouched));
	DD_EXPECT(t, !parse_aac_config(ga_config(2, 14, 2), &untouched));
	DD_EXPECT(t, !parse_aac_config(config_of(escaped_zero, 5), &untouched));
	for (i = 0; i < sizeof reserved_types / sizeof reserved_types[0]; ++i)
	{
		DD_EXPECT(t, !parse_aac_config(ga_config(reserved_types[i], 4, 2), &untouched));
	}
	DD_EXPECT(t, !parse_aac_config(lft_zeros(0), &untouched));
	DD_EXPECT(t, !parse_aac_config(lft_u8s(1, 0x12), &untouched));
	DD_EXPECT(t, dd_string_eq(describe(&untouched), sentinel_text()));

	/* Types without a profile name still give the rate and channels: ALS, escaped as 32 + 4. */
	h = read_aac(config_of(als_fields, 4), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_EQ_U64(t, 48000, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, h.channels);
	DD_EXPECT_STR(t, "", h.profile);
	DD_EXPECT_EQ_U64(t, 0, h.samples_per_frame);
	lft_end(t);
}

/* ER AAC LD: a GASpecificConfig whose extension carries the resilience flags, then epConfig. */
static dd_view_u8 ld_bits(uint32_t ep_config)
{
	const uint64_t fields[] = {23, 5, 3, 4, 2, 4, 1, 1, 0, 1, 1, 1, 0, 3, 0, 1, ep_config, 2};
	return config_of(fields, 9);
}

/* USAC, escaped as 32 + 10: the UsacConfig's own rate, frame length and channels. */
static dd_view_u8 usac(uint32_t rate_index, uint32_t explicit_rate, uint32_t core_sbr, uint32_t configuration,
                       uint32_t outputs)
{
	lft_msb w = lft_msb_begin();
	lft_msb_put(&w, 31, 5);
	lft_msb_put(&w, 10, 6);
	lft_msb_put(&w, 3, 4);
	lft_msb_put(&w, 2, 4);
	lft_msb_put(&w, rate_index, 5);
	if (rate_index == 31)
	{
		lft_msb_put(&w, explicit_rate, 24);
	}
	lft_msb_put(&w, core_sbr, 3);
	lft_msb_put(&w, configuration, 5);
	if (configuration == 0)
	{
		lft_msb_put(&w, outputs, 5);
	}
	lft_msb_put(&w, 0, 8);
	lft_msb_align(&w);
	return lft_msb_view(&w);
}

static void media_audio_aac_configs_read_the_low_delay_and_usac_types(dd_test* t)
{
	static const uint64_t eld_fields[] = {31, 5, 7, 6, 3, 4, 1, 4, 0, 1, 0, 3, 0, 1};
	static const uint64_t eld_sbr_fields[] = {31, 5, 7, 6, 3, 4, 1, 4, 1, 1, 0, 3, 1, 1};
	static const uint64_t outputs_fields[] = {31, 5, 10, 6, 3, 4, 0, 4, 3, 5, 1, 3, 0, 5, 31, 5, 2, 8};
	lf_audio_header untouched = audio_header();
	lf_audio_header h;
	bool ok = false;

	lft_begin(t);
	h = read_aac(ld_bits(0), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_STR(t, "LD", h.profile);
	DD_EXPECT_EQ_U64(t, 48000, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, h.channels);
	DD_EXPECT_EQ_U64(t, 480, h.samples_per_frame);
	DD_EXPECT(t, read_aac(ld_bits(2), &ok).channels == 2 && ok);

	/* The epConfig must be there. */
	check_prefixes(t, run_aac_config, ld_bits(0), 3, true);

	/* ER AAC ELD, escaped as 32 + 7; low-delay SBR leaves the frame length unknown. */
	h = read_aac(config_of(eld_fields, 7), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_STR(t, "ELD", h.profile);
	DD_EXPECT_EQ_U64(t, 48000, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 1, h.channels);
	DD_EXPECT_EQ_U64(t, 512, h.samples_per_frame);
	DD_EXPECT_EQ_U64(t, 0, read_aac(config_of(eld_sbr_fields, 7), &ok).samples_per_frame);
	DD_EXPECT(t, ok);

	h = read_aac(usac(3, 0, 3, 2, 0), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_STR(t, "xHE-AAC", h.profile);
	DD_EXPECT_EQ_U64(t, 48000, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, h.channels);
	DD_EXPECT_EQ_U64(t, 2048, h.samples_per_frame);

	h = read_aac(usac(15, 0, 1, 0, 6), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_EQ_U64(t, 57600, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 6, h.channels);
	DD_EXPECT_EQ_U64(t, 1024, h.samples_per_frame);

	h = read_aac(usac(31, 44100, 4, 13, 0), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_EQ_U64(t, 44100, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 24, h.channels);
	DD_EXPECT_EQ_U64(t, 4096, h.samples_per_frame);

	DD_EXPECT_EQ_U64(t, 768, read_aac(usac(3, 0, 0, 1, 0), &ok).samples_per_frame);
	DD_EXPECT(t, ok);

	/* numOutChannels escapes to a further byte when its five bits are full. */
	DD_EXPECT_EQ_U64(t, 33, read_aac(config_of(outputs_fields, 9), &ok).channels);
	DD_EXPECT(t, ok);

	/* Reserved frame lengths and rates. */
	DD_EXPECT(t, !parse_aac_config(usac(3, 0, 5, 2, 0), &untouched));
	DD_EXPECT(t, !parse_aac_config(usac(13, 0, 1, 2, 0), &untouched));
	DD_EXPECT(t, !parse_aac_config(usac(31, 0, 1, 2, 0), &untouched));
	lft_end(t);
}

static void media_audio_aac_configs_signal_sbr_and_ps_explicitly_and_backward_compatibly(dd_test* t)
{
	static const uint64_t stereo_ps_fields[] = {29, 5, 6, 4, 2, 4, 3, 4, 2, 5, 0, 3};
	static const uint64_t downsampled_fields[] = {5, 5, 3, 4, 2, 4, 3, 4, 2, 5, 0, 3};
	static const uint64_t no_core_rate[] = {5, 5, 6, 4, 2, 4, 13, 4, 2, 5, 0, 3};
	static const uint64_t no_core[] = {5, 5, 6, 4, 2, 4, 3, 4, 5, 5, 0, 3};
	lf_audio_header untouched = audio_header();
	lf_audio_header h;
	dd_view_u8 config;
	bool ok = false;
	size_t n;

	lft_begin(t);
	/* Explicit HE-AAC: object type 5, the 48 kHz SBR rate, then LC at 24 kHz. */
	h = read_aac(lft_u8s(4, 0x2B, 0x11, 0x88, 0x00), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_STR(t, "HE-AAC", h.profile);
	DD_EXPECT_EQ_U64(t, 48000, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, h.channels);
	DD_EXPECT_EQ_U64(t, 2048, h.samples_per_frame);

	/* Explicit HE-AACv2: PS makes stereo of the mono core. */
	h = read_aac(lft_u8s(4, 0xEB, 0x09, 0x88, 0x00), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_STR(t, "HE-AACv2", h.profile);
	DD_EXPECT_EQ_U64(t, 48000, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, h.channels);

	/* PS signalled over a stereo core does not apply. */
	h = read_aac(config_of(stereo_ps_fields, 6), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_STR(t, "HE-AAC", h.profile);
	DD_EXPECT_EQ_U64(t, 2, h.channels);

	/* Downsampled SBR: the output rate is the core's, and so is the frame. */
	h = read_aac(config_of(downsampled_fields, 6), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_STR(t, "HE-AAC", h.profile);
	DD_EXPECT_EQ_U64(t, 48000, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 1024, h.samples_per_frame);

	/* Implicit SBR cannot be told from the config: the core's rate stands. */
	h = read_aac(ga_config(2, 6, 2), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_STR(t, "LC", h.profile);
	DD_EXPECT_EQ_U64(t, 24000, h.sample_rate);

	/* The backward-compatible extension after a plain LC config. */
	h = read_aac(compatible_he_aac(2, true, false), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_STR(t, "HE-AAC", h.profile);
	DD_EXPECT_EQ_U64(t, 48000, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, h.channels);
	DD_EXPECT_EQ_U64(t, 2048, h.samples_per_frame);

	h = read_aac(compatible_he_aac(1, true, true), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_STR(t, "HE-AACv2", h.profile);
	DD_EXPECT_EQ_U64(t, 48000, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, h.channels);

	/* sbrPresentFlag 0 says there is none. */
	h = read_aac(compatible_he_aac(2, false, false), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_STR(t, "LC", h.profile);
	DD_EXPECT_EQ_U64(t, 24000, h.sample_rate);

	/* Bytes after the config that are not the extension's sync word change nothing. */
	DD_EXPECT_EQ_U64(t, 24000, read_aac(lft_cat(2, ga_config(2, 6, 2), lft_u8s(3, 0x12, 0x34, 0x56)), &ok).sample_rate);
	DD_EXPECT(t, ok);

	/* Explicit signalling must name a core, at a known rate. */
	DD_EXPECT(t, !parse_aac_config(config_of(no_core_rate, 6), &untouched));
	DD_EXPECT(t, !parse_aac_config(config_of(no_core, 6), &untouched));

	/* Cut short, the extension is read whole or not at all: the core's figures until it is all there. */
	config = compatible_he_aac(1, true, true);
	DD_EXPECT_EQ_U64(t, 7, config.len);
	for (n = 0; n <= config.len; ++n)
	{
		h = read_aac(lft_cut(config, n), &ok);
		DD_EXPECT(t, ok == (n >= 2));
		if (!ok)
		{
			continue;
		}
		if (n < 5)
		{
			DD_EXPECT_STR(t, "24000 Hz, 1 ch, 0 int, 'LC', 0 b/s, 1024 samples, 0 bytes", describe(&h));
		}
		else if (n < 7)
		{
			DD_EXPECT_STR(t, "48000 Hz, 1 ch, 0 int, 'HE-AAC', 0 b/s, 2048 samples, 0 bytes", describe(&h));
		}
		else
		{
			DD_EXPECT_STR(t, "48000 Hz, 2 ch, 0 int, 'HE-AACv2', 0 b/s, 2048 samples, 0 bytes", describe(&h));
		}
	}

	check_damage(t, run_aac_config, config, 0);
	check_prefixes(t, run_aac_config, lft_u8s(4, 0x2B, 0x11, 0x88, 0x00), 4, true);
	check_damage(t, run_aac_config, lft_u8s(4, 0xEB, 0x09, 0x88, 0x00), 0);
	lft_end(t);
}

static void media_audio_aac_configs_count_a_program_config_element_s_channels(dd_test* t)
{
	lft_msb w;
	lft_msb empty;
	lft_msb mono;
	dd_view_u8 config;
	lf_audio_header untouched = audio_header();
	lf_audio_header h;
	bool ok = false;

	lft_begin(t);
	w = lft_msb_begin();
	lft_msb_put(&w, 2, 5);
	lft_msb_put(&w, 3, 4);
	lft_msb_put(&w, 0, 4);
	lft_msb_put(&w, 0, 3);
	put_program_config(&w);
	lft_msb_align(&w);
	config = lft_msb_view(&w);

	h = read_aac(config, &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_EQ_U64(t, 6, h.channels);
	DD_EXPECT_EQ_U64(t, 48000, h.sample_rate);
	DD_EXPECT_STR(t, "LC", h.profile);

	/* A program with no channels is no program. */
	empty = lft_msb_begin();
	lft_msb_put(&empty, 2, 5);
	lft_msb_put(&empty, 3, 4);
	lft_msb_put(&empty, 0, 4);
	lft_msb_put(&empty, 0, 3);
	lft_msb_put(&empty, 0, 4);
	lft_msb_put(&empty, 1, 2);
	lft_msb_put(&empty, 3, 4);
	lft_msb_put(&empty, 0, 23);
	lft_msb_align(&empty);
	lft_msb_put(&empty, 0, 8);
	DD_EXPECT(t, !parse_aac_config(lft_msb_view(&empty), &untouched));

	/* The comment is part of the element: cut into, the config is refused. */
	check_prefixes(t, run_aac_config, config, config.len, true);
	check_damage(t, run_aac_config, config, 0);

	/* PS over a program of one channel makes it two. */
	mono = lft_msb_begin();
	lft_msb_put(&mono, 29, 5);
	lft_msb_put(&mono, 6, 4);
	lft_msb_put(&mono, 0, 4);
	lft_msb_put(&mono, 3, 4);
	lft_msb_put(&mono, 2, 5);
	lft_msb_put(&mono, 0, 3);
	lft_msb_put(&mono, 0, 4);
	lft_msb_put(&mono, 1, 2);
	lft_msb_put(&mono, 6, 4);
	lft_msb_put(&mono, 1, 4);
	lft_msb_put(&mono, 0, 4);
	lft_msb_put(&mono, 0, 4);
	lft_msb_put(&mono, 0, 2);
	lft_msb_put(&mono, 0, 3);
	lft_msb_put(&mono, 0, 4);
	lft_msb_put(&mono, 0, 3);
	lft_msb_put(&mono, 0, 1);
	lft_msb_put(&mono, 0, 4);
	lft_msb_align(&mono);
	lft_msb_put(&mono, 0, 8);
	h = read_aac(lft_msb_view(&mono), &ok);
	DD_EXPECT(t, ok);
	DD_EXPECT_EQ_U64(t, 2, h.channels);
	DD_EXPECT_STR(t, "HE-AACv2", h.profile);
	lft_end(t);
}

/* An ADTS header; with a CRC, the positions of the raw data blocks after the first and the CRC follow it. */
static dd_view_u8 adts_of(uint32_t profile, uint32_t rate_index, uint32_t channels, uint32_t frame_bytes, bool crc,
                          uint32_t blocks, uint32_t id, uint32_t layer)
{
	lft_msb w = lft_msb_begin();
	uint32_t i;

	lft_msb_put(&w, 0xFFF, 12);
	lft_msb_put(&w, id, 1);
	lft_msb_put(&w, layer, 2);
	lft_msb_put(&w, crc ? 0 : 1, 1);
	lft_msb_put(&w, profile, 2);
	lft_msb_put(&w, rate_index, 4);
	lft_msb_put(&w, 0, 1);
	lft_msb_put(&w, channels, 3);
	lft_msb_put(&w, 0, 4);
	lft_msb_put(&w, frame_bytes, 13);
	lft_msb_put(&w, 0x7FF, 11);
	lft_msb_put(&w, blocks - 1, 2);
	for (i = 0; crc && i < blocks; ++i)
	{
		lft_msb_put(&w, 0xABCD, 16);
	}
	return lft_msb_view(&w);
}

static dd_view_u8 adts(uint32_t profile, uint32_t rate_index, uint32_t channels, uint32_t frame_bytes)
{
	return adts_of(profile, rate_index, channels, frame_bytes, false, 1, 0, 0);
}

static void media_audio_adts_headers_give_the_profile_rate_channels_and_frame(dd_test* t)
{
	static const uint32_t channels[8] = {0, 1, 2, 3, 4, 5, 6, 8};
	static const uint32_t rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
	                                   22050, 16000, 12000, 11025, 8000,  7350};
	lf_audio_header h = audio_header();
	lf_audio_header untouched = sentinel_header();
	uint32_t i;

	lft_begin(t);
	DD_EXPECT(t, parse_adts_header(adts(1, 3, 2, 400), &h));
	DD_EXPECT_STR(t, "48000 Hz, 2 ch, 0 int, 'LC', 150000 b/s, 1024 samples, 400 bytes", describe(&h));

	/* MPEG-2's ID, a CRC and four raw data blocks. */
	DD_EXPECT(t, parse_adts_header(adts_of(0, 4, 1, 1600, true, 4, 1, 0), &h));
	DD_EXPECT_STR(t, "44100 Hz, 1 ch, 0 int, 'Main', 137812 b/s, 4096 samples, 1600 bytes", describe(&h));

	DD_EXPECT(t, parse_adts_header(adts(2, 3, 2, 400), &h));
	DD_EXPECT_STR(t, "SSR", h.profile);
	DD_EXPECT(t, parse_adts_header(adts(3, 3, 2, 400), &h));
	DD_EXPECT_STR(t, "LTP", h.profile);

	for (i = 1; i < 8; ++i)
	{
		DD_EXPECT(t, parse_adts_header(adts(1, 3, i, 400), &h));
		DD_EXPECT_EQ_U64(t, channels[i], h.channels);
	}
	for (i = 0; i < 13; ++i)
	{
		DD_EXPECT(t, parse_adts_header(adts(1, i, 2, 400), &h));
		DD_EXPECT_EQ_U64(t, rates[i], h.sample_rate);
	}

	/* Reserved rates, a layer other than 0, a frame shorter than its header, and no sync word. */
	DD_EXPECT(t, !parse_adts_header(adts(1, 13, 2, 400), &untouched));
	DD_EXPECT(t, !parse_adts_header(adts(1, 15, 2, 400), &untouched));
	DD_EXPECT(t, !parse_adts_header(adts_of(1, 3, 2, 400, false, 1, 0, 1), &untouched));
	DD_EXPECT(t, !parse_adts_header(adts(1, 3, 2, 6), &untouched));
	DD_EXPECT(t, !parse_adts_header(adts_of(1, 3, 2, 8, true, 1, 0, 0), &untouched));
	DD_EXPECT(t, parse_adts_header(adts_of(1, 3, 2, 9, true, 1, 0, 0), &h));
	DD_EXPECT(t, !parse_adts_header(lft_with_byte(adts(1, 3, 2, 400), 1, 0xE1), &untouched));
	DD_EXPECT(t, dd_string_eq(describe(&untouched), sentinel_text()));

	check_prefixes(t, run_adts_header, adts(1, 3, 2, 400), 7, true);
	check_prefixes(t, run_adts_header, adts_of(0, 4, 1, 1600, true, 4, 1, 0), 7, true);
	check_damage(t, run_adts_header, adts(1, 3, 2, 400), 0);
	lft_end(t);
}

static void media_audio_adts_headers_count_the_channels_of_a_program_config_element(dd_test* t)
{
	lft_msb block;
	dd_view_u8 frame;
	lf_audio_header h = audio_header();
	size_t n;

	lft_begin(t);
	/* Without a channel configuration, the raw data block opens with the element: ID_PCE, then the element. */
	block = lft_msb_begin();
	lft_msb_put(&block, 5, 3);
	put_program_config(&block);
	frame = lft_cat(2, adts(1, 3, 0, 200), lft_msb_view(&block));

	DD_EXPECT(t, parse_adts_header(frame, &h));
	DD_EXPECT_EQ_U64(t, 6, h.channels);
	DD_EXPECT_EQ_U64(t, 48000, h.sample_rate);

	/* Cut into, or after a CRC that is not there, the element leaves the channels unknown. */
	for (n = 7; n < frame.len; ++n)
	{
		DD_EXPECT(t, parse_adts_header(lft_cut(frame, n), &h));
		DD_EXPECT_EQ_U64(t, 0, h.channels);
	}

	/* A raw data block that opens with a single channel element. */
	DD_EXPECT(t, parse_adts_header(lft_cat(2, adts(1, 3, 0, 200), lft_zeros(3)), &h));
	DD_EXPECT_EQ_U64(t, 0, h.channels);

	/* After a CRC. */
	DD_EXPECT(t, parse_adts_header(lft_cat(2, adts_of(1, 3, 0, 200, true, 1, 0, 0), lft_msb_view(&block)), &h));
	DD_EXPECT_EQ_U64(t, 6, h.channels);

	check_prefixes(t, run_adts_header, frame, 7, false);
	check_damage(t, run_adts_header, frame, 0);
	lft_end(t);
}

/* ---- MPEG audio, AC-3 and DTS
   ----------------------------------------------------------------------------------------- */

static void media_audio_mpeg_audio_headers_name_the_version_and_layer(dd_test* t)
{
	static const struct
	{
		uint32_t header;
		const char* codec;
		const char* found;
	} frames[] = {
		{0xFFFB9064u, "mp3", "44100 Hz, 2 ch, 0 int, 'MPEG-1 Layer 3', 128000 b/s, 1152 samples, 417 bytes"},
		{0xFFFB9264u, "mp3", "44100 Hz, 2 ch, 0 int, 'MPEG-1 Layer 3', 128000 b/s, 1152 samples, 418 bytes"},
		{0xFFF380C0u, "mp3", "22050 Hz, 1 ch, 0 int, 'MPEG-2 Layer 3', 64000 b/s, 576 samples, 208 bytes"},
		{0xFFE31800u, "mp3", "8000 Hz, 2 ch, 0 int, 'MPEG-2.5 Layer 3', 8000 b/s, 576 samples, 72 bytes"},
		{0xFFFDA400u, "mp2", "48000 Hz, 2 ch, 0 int, 'MPEG-1 Layer 2', 192000 b/s, 1152 samples, 576 bytes"},
		{0xFFF58440u, "mp2", "24000 Hz, 2 ch, 0 int, 'MPEG-2 Layer 2', 64000 b/s, 1152 samples, 384 bytes"},
		{0xFFFF1AC0u, "mp1", "32000 Hz, 1 ch, 0 int, 'MPEG-1 Layer 1', 32000 b/s, 384 samples, 52 bytes"},
		/* Free format: the frame's size is not in its header. */
		{0xFFFB0064u, "mp3", "44100 Hz, 2 ch, 0 int, 'MPEG-1 Layer 3', 0 b/s, 1152 samples, 0 bytes"},
	};
	static const uint32_t refused[] = {0xFFDB9064u, 0x00000000u, 0xFFEB9064u, 0xFFF99064u, 0xFFFBF064u, 0xFFFB9C64u};
	lf_audio_header h;
	dd_string codec;
	int64_t wrong = 0;
	uint32_t fields;
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof frames / sizeof frames[0]; ++i)
	{
		h = audio_header();
		codec = str("");
		DD_EXPECT(t, parse_mpeg_audio_header(frames[i].header, &h, &codec));
		DD_EXPECT_STR(t, frames[i].codec, codec);
		DD_EXPECT_STR(t, frames[i].found, describe(&h));
	}

	/* Every version, layer, bit rate, rate and padding: the reserved and forbidden values are refused, and the rest
	   read, a frame size with every bit rate but free format's. */
	for (fields = 0; fields < 2048; ++fields)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const uint32_t version = fields >> 9 & 3;
		const uint32_t layer = fields >> 7 & 3;
		const uint32_t bit_rate = fields >> 3 & 15;
		const uint32_t rate = fields >> 1 & 3;
		const uint32_t header = 0xFFE10000u | version << 19 | layer << 17 | bit_rate << 12 | rate << 10 |
		                        (fields & 1) << 9;
		const bool valid = version != 1 && layer != 0 && bit_rate != 15 && rate != 3;
		bool ok;

		h = sentinel_header();
		codec = str("untouched");
		ok = parse_mpeg_audio_header(header, &h, &codec);
		if (ok != valid)
		{
			++wrong;
		}
		if (!ok && (!dd_string_eq(codec, str("untouched")) || !dd_string_eq(describe(&h), sentinel_text())))
		{
			++wrong;
		}
		if (ok && (h.frame_bytes != 0) != (bit_rate != 0))
		{
			++wrong;
		}
		if (ok && (h.channels != 2u || h.sample_rate == 0 || h.bits_per_sample != 0))
		{
			++wrong;
		}
		dd_arena_restore(lft_arena(), mark);
	}
	DD_EXPECT_EQ_I64(t, 0, wrong);

	h = audio_header();
	codec = str("");
	for (i = 0; i < sizeof refused / sizeof refused[0]; ++i)
	{
		DD_EXPECT(t, !parse_mpeg_audio_header(refused[i], &h, &codec));
	}
	DD_EXPECT_EQ_U64(t, 0, codec.len);
	lft_end(t);
}

/* An AC-3 sync frame's header, padded to size. */
static dd_view_u8 ac3_frame_of(uint32_t fscod, uint32_t frmsizecod, uint32_t bsid, uint32_t acmod, bool lfe,
                               size_t size)
{
	lft_msb w = lft_msb_begin();
	lft_msb_put(&w, 0x0B77, 16);
	lft_msb_put(&w, 0, 16);
	lft_msb_put(&w, fscod, 2);
	lft_msb_put(&w, frmsizecod, 6);
	lft_msb_put(&w, bsid, 5);
	lft_msb_put(&w, 0, 3);
	lft_msb_put(&w, acmod, 3);
	if ((acmod & 1) != 0 && acmod != 1)
	{
		lft_msb_put(&w, 0, 2);
	}
	if ((acmod & 4) != 0)
	{
		lft_msb_put(&w, 0, 2);
	}
	if (acmod == 2)
	{
		lft_msb_put(&w, 0, 2);
	}
	lft_msb_put(&w, lfe ? 1 : 0, 1);
	lft_msb_align(&w);
	if (w.b.len < size)
	{
		lft_put_zeros(&w.b, size - w.b.len);
	}
	return lft_msb_view(&w);
}

static dd_view_u8 ac3_frame(uint32_t fscod, uint32_t frmsizecod, uint32_t bsid, uint32_t acmod, bool lfe)
{
	return ac3_frame_of(fscod, frmsizecod, bsid, acmod, lfe, 16);
}

/* An E-AC-3 sync frame's header, padded to the frame's size. With fscod 3 the field that otherwise counts the blocks
   gives the reduced rate; a dependent substream may carry a channel map, unless chanmap is negative. */
static dd_view_u8 eac3_frame_of(uint32_t stream_type, uint32_t substream, uint32_t frame_bytes, uint32_t fscod,
                                uint32_t blocks_or_rate, uint32_t acmod, bool lfe, int32_t chanmap)
{
	lft_msb w = lft_msb_begin();
	lft_msb_put(&w, 0x0B77, 16);
	lft_msb_put(&w, stream_type, 2);
	lft_msb_put(&w, substream, 3);
	lft_msb_put(&w, frame_bytes / 2 - 1, 11);
	lft_msb_put(&w, fscod, 2);
	lft_msb_put(&w, blocks_or_rate, 2);
	lft_msb_put(&w, acmod, 3);
	lft_msb_put(&w, lfe ? 1 : 0, 1);
	lft_msb_put(&w, 16, 5);
	lft_msb_put(&w, 0, 5);
	lft_msb_put(&w, 0, 1);
	if (acmod == 0)
	{
		lft_msb_put(&w, 0, 5);
		lft_msb_put(&w, 0, 1);
	}
	if (stream_type == 1 && chanmap >= 0)
	{
		lft_msb_put(&w, 1, 1);
		lft_msb_put(&w, (uint32_t)chanmap, 16);
	}
	else if (stream_type == 1)
	{
		lft_msb_put(&w, 0, 1);
	}
	lft_msb_align(&w);
	if (w.b.len < frame_bytes)
	{
		lft_put_zeros(&w.b, frame_bytes - w.b.len);
	}
	return lft_msb_view(&w);
}

static dd_view_u8 eac3_frame(uint32_t stream_type, uint32_t substream, uint32_t frame_bytes, uint32_t fscod,
                             uint32_t blocks_or_rate, uint32_t acmod, bool lfe)
{
	return eac3_frame_of(stream_type, substream, frame_bytes, fscod, blocks_or_rate, acmod, lfe, -1);
}

/* A location of E-AC-3's custom channel map: location 0 is its most significant bit. */
static int32_t chanmap_location(int32_t location)
{
	return 0x8000 >> location;
}

static void media_audio_ac_3_sync_frames_give_the_rate_channels_bit_rate_and_frame_size(dd_test* t)
{
	static const struct
	{
		uint32_t code;
		uint32_t words[3];
	} rows[] = {{0, {64, 69, 96}},     {1, {64, 70, 96}},     {8, {128, 139, 192}},     {9, {128, 140, 192}},
	            {26, {640, 696, 960}}, {27, {640, 697, 960}}, {36, {1280, 1393, 1920}}, {37, {1280, 1394, 1920}}};
	static const uint32_t rates[3] = {48000, 44100, 32000};
	static const uint32_t kbps[19] = {32,  40,  48,  56,  64,  80,  96,  112, 128, 160,
	                                  192, 224, 256, 320, 384, 448, 512, 576, 640};
	static const uint32_t channels[8] = {2, 1, 2, 3, 3, 4, 4, 5};
	lf_audio_header h = audio_header();
	lf_audio_header untouched = sentinel_header();
	dd_string codec = str("");
	dd_string name = str("untouched");
	size_t i;
	uint32_t fscod;
	uint32_t code;
	uint32_t acmod;

	lft_begin(t);
	DD_EXPECT(t, parse_ac3_frame(ac3_frame(0, 30, 8, 7, true), &h, &codec));
	DD_EXPECT_STR(t, "ac3", codec);
	DD_EXPECT_STR(t, "48000 Hz, 6 ch, 0 int, '', 448000 b/s, 1536 samples, 1792 bytes", describe(&h));

	/* Rows of A/52's frame size table: two-byte words at 48, 44.1 and 32 kHz. */
	for (i = 0; i < sizeof rows / sizeof rows[0]; ++i)
	{
		for (fscod = 0; fscod < 3; ++fscod)
		{
			DD_EXPECT(t, parse_ac3_frame(ac3_frame(fscod, rows[i].code, 8, 2, false), &h, &codec));
			DD_EXPECT_EQ_U64(t, 2 * rows[i].words[fscod], h.frame_bytes);
			DD_EXPECT_EQ_U64(t, rates[fscod], h.sample_rate);
		}
	}

	for (code = 0; code < 38; ++code)
	{
		DD_EXPECT(t, parse_ac3_frame(ac3_frame(0, code, 8, 2, false), &h, &codec));
		DD_EXPECT_EQ_U64(t, kbps[code / 2] * 1000, h.bit_rate);
	}

	/* Each audio coding mode, with and without LFE. */
	for (acmod = 0; acmod < 8; ++acmod)
	{
		DD_EXPECT(t, parse_ac3_frame(ac3_frame(0, 30, 8, acmod, false), &h, &codec));
		DD_EXPECT_EQ_U64(t, channels[acmod], h.channels);
		DD_EXPECT(t, parse_ac3_frame(ac3_frame(0, 30, 6, acmod, true), &h, &codec));
		DD_EXPECT_EQ_U64(t, channels[acmod] + 1, h.channels);
	}

	/* bsid 9 and 10 halve and quarter the rate. */
	DD_EXPECT(t, parse_ac3_frame(ac3_frame(0, 30, 9, 2, false), &h, &codec));
	DD_EXPECT_EQ_U64(t, 24000, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 224000, h.bit_rate);
	DD_EXPECT(t, parse_ac3_frame(ac3_frame(0, 30, 10, 2, false), &h, &codec));
	DD_EXPECT_EQ_U64(t, 12000, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 112000, h.bit_rate);

	/* A reserved rate or frame size, a bsid past E-AC-3's, and no sync word. */
	DD_EXPECT(t, !parse_ac3_frame(ac3_frame(3, 30, 8, 2, false), &untouched, &name));
	DD_EXPECT(t, !parse_ac3_frame(ac3_frame(0, 38, 8, 2, false), &untouched, &name));
	DD_EXPECT(t, !parse_ac3_frame(ac3_frame(0, 30, 17, 2, false), &untouched, &name));
	DD_EXPECT(t, !parse_ac3_frame(lft_with_byte(ac3_frame(0, 30, 8, 2, false), 1, 0x78), &untouched, &name));
	DD_EXPECT_STR(t, "untouched", name);
	DD_EXPECT(t, dd_string_eq(describe(&untouched), sentinel_text()));

	check_prefixes(t, run_ac3_frame, ac3_frame(0, 30, 8, 7, true), 7, true);
	check_damage(t, run_ac3_frame, ac3_frame(0, 30, 8, 7, true), 0);
	lft_end(t);
}

static void media_audio_e_ac_3_sync_frames_add_the_channels_of_their_dependent_substreams(dd_test* t)
{
	lf_audio_header h = audio_header();
	lf_audio_header untouched = sentinel_header();
	dd_string codec = str("");
	dd_string name = str("untouched");
	dd_view_u8 independent;
	dd_view_u8 rears;
	dd_view_u8 seven_one;

	lft_begin(t);
	independent = eac3_frame(0, 0, 1536, 0, 3, 7, true);
	DD_EXPECT(t, parse_ac3_frame(independent, &h, &codec));
	DD_EXPECT_STR(t, "eac3", codec);
	DD_EXPECT_STR(t, "48000 Hz, 6 ch, 0 int, '', 384000 b/s, 1536 samples, 1536 bytes", describe(&h));

	/* 7.1: a dependent substream adds the rear surround pair. */
	rears = eac3_frame_of(1, 0, 512, 0, 3, 2, false, chanmap_location(6));
	seven_one = lft_cat(2, independent, rears);
	DD_EXPECT(t, parse_ac3_frame(seven_one, &h, &codec));
	DD_EXPECT_STR(t, "48000 Hz, 8 ch, 0 int, '', 512000 b/s, 1536 samples, 2048 bytes", describe(&h));

	/* A map that repeats the surrounds the independent substream has adds only what is new. */
	DD_EXPECT(t,
	          parse_ac3_frame(lft_cat(2, independent,
	                                  eac3_frame_of(1, 0, 512, 0, 3, 6, false,
	                                                chanmap_location(3) | chanmap_location(4) | chanmap_location(6))),
	                          &h, &codec));
	DD_EXPECT_EQ_U64(t, 8, h.channels);

	/* Two dependent substreams: the rear pair, then the wide pair and LFE2. */
	DD_EXPECT(t, parse_ac3_frame(lft_cat(2, seven_one,
	                                     eac3_frame_of(1, 1, 512, 0, 3, 3, false,
	                                                   chanmap_location(10) | chanmap_location(14))),
	                             &h, &codec));
	DD_EXPECT_EQ_U64(t, 11, h.channels);
	DD_EXPECT_EQ_U64(t, 2560, h.frame_bytes);

	/* Without a map, a dependent substream's channels are its acmod's. */
	DD_EXPECT(t, parse_ac3_frame(lft_cat(2, independent, eac3_frame(1, 0, 512, 0, 3, 2, false)), &h, &codec));
	DD_EXPECT_EQ_U64(t, 6, h.channels);
	DD_EXPECT_EQ_U64(t, 2048, h.frame_bytes);

	/* One at another rate is not this frame's, as FFmpeg's decoder ignores it. */
	DD_EXPECT(t, parse_ac3_frame(lft_cat(2, independent, eac3_frame_of(1, 0, 512, 1, 3, 2, false, chanmap_location(6))),
	                             &h, &codec));
	DD_EXPECT_EQ_U64(t, 6, h.channels);
	DD_EXPECT_EQ_U64(t, 1536, h.frame_bytes);

	/* An AC-3 frame extended by an E-AC-3 dependent substream is E-AC-3. */
	DD_EXPECT(t, parse_ac3_frame(lft_cat(2, ac3_frame_of(0, 30, 8, 7, true, 1792), rears), &h, &codec));
	DD_EXPECT_STR(t, "eac3", codec);
	DD_EXPECT_EQ_U64(t, 8, h.channels);
	DD_EXPECT_EQ_U64(t, 448000u + 128000u, h.bit_rate);

	/* A reduced rate, and frames of fewer blocks. */
	DD_EXPECT(t, parse_ac3_frame(eac3_frame(0, 0, 768, 3, 1, 2, false), &h, &codec));
	DD_EXPECT_STR(t, "22050 Hz, 2 ch, 0 int, '', 88200 b/s, 1536 samples, 768 bytes", describe(&h));
	DD_EXPECT(t, parse_ac3_frame(eac3_frame(0, 0, 512, 0, 1, 1, false), &h, &codec));
	DD_EXPECT_STR(t, "48000 Hz, 1 ch, 0 int, '', 384000 b/s, 512 samples, 512 bytes", describe(&h));
	DD_EXPECT(t, parse_ac3_frame(eac3_frame(0, 0, 256, 1, 0, 0, false), &h, &codec));
	DD_EXPECT_STR(t, "44100 Hz, 2 ch, 0 int, '', 352800 b/s, 256 samples, 256 bytes", describe(&h));
	DD_EXPECT(t, parse_ac3_frame(eac3_frame(2, 0, 1536, 0, 3, 7, true), &h, &codec));
	DD_EXPECT_EQ_U64(t, 6, h.channels);

	/* A dependent substream or another program's cannot stand alone; a reserved stream type, rate or size is
	   refused. */
	DD_EXPECT(t, !parse_ac3_frame(rears, &untouched, &name));
	DD_EXPECT(t, !parse_ac3_frame(eac3_frame(0, 1, 1536, 0, 3, 7, true), &untouched, &name));
	DD_EXPECT(t, !parse_ac3_frame(eac3_frame(3, 0, 1536, 0, 3, 7, true), &untouched, &name));
	DD_EXPECT(t, !parse_ac3_frame(eac3_frame(0, 0, 1536, 3, 3, 7, true), &untouched, &name));
	DD_EXPECT(t, !parse_ac3_frame(eac3_frame(0, 0, 6, 0, 3, 2, false), &untouched, &name));
	DD_EXPECT_STR(t, "untouched", name);
	DD_EXPECT(t, dd_string_eq(describe(&untouched), sentinel_text()));

	check_prefixes(t, run_ac3_frame, independent, 6, true);
	check_prefixes(t, run_ac3_frame, seven_one, 6, false);
	DD_EXPECT_STR(t, "eac3: 48000 Hz, 6 ch, 0 int, '', 384000 b/s, 1536 samples, 1536 bytes",
	              run_ac3_frame(lft_cut(seven_one, 1544)).found);
	DD_EXPECT_STR(t, "eac3: 48000 Hz, 8 ch, 0 int, '', 512000 b/s, 1536 samples, 2048 bytes",
	              run_ac3_frame(lft_cut(seven_one, 1545)).found);
	check_damage(t, run_ac3_frame, seven_one, 0);
	check_damage(t, run_ac3_frame, seven_one, 1536);
	lft_end(t);
}

static dd_view_u8 dac3(uint32_t fscod, uint32_t bsid, uint32_t acmod, bool lfe, uint32_t bit_rate_code)
{
	lft_msb w = lft_msb_begin();
	lft_msb_put(&w, fscod, 2);
	lft_msb_put(&w, bsid, 5);
	lft_msb_put(&w, 0, 3);
	lft_msb_put(&w, acmod, 3);
	lft_msb_put(&w, lfe ? 1 : 0, 1);
	lft_msb_put(&w, bit_rate_code, 5);
	lft_msb_put(&w, 0, 5);
	return lft_msb_view(&w);
}

static dd_view_u8 dec3(uint32_t data_rate, uint32_t fscod, uint32_t acmod, bool lfe, uint32_t dependents,
                       uint32_t chan_loc)
{
	lft_msb w = lft_msb_begin();
	lft_msb_put(&w, data_rate, 13);
	lft_msb_put(&w, 0, 3);
	lft_msb_put(&w, fscod, 2);
	lft_msb_put(&w, 16, 5);
	lft_msb_put(&w, 0, 1);
	lft_msb_put(&w, 0, 1);
	lft_msb_put(&w, 0, 3);
	lft_msb_put(&w, acmod, 3);
	lft_msb_put(&w, lfe ? 1 : 0, 1);
	lft_msb_put(&w, 0, 3);
	lft_msb_put(&w, dependents, 4);
	if (dependents != 0)
	{
		lft_msb_put(&w, chan_loc, 9);
	}
	else
	{
		lft_msb_put(&w, 0, 1);
	}
	lft_msb_align(&w);
	return lft_msb_view(&w);
}

static void media_audio_dac3_and_dec3_boxes_give_the_channels_of_their_substreams(dd_test* t)
{
	lf_audio_header h = audio_header();

	lft_begin(t);
	DD_EXPECT(t, parse_ac3_config(dac3(0, 8, 7, true, 15), &h));
	DD_EXPECT_STR(t, "48000 Hz, 6 ch, 0 int, '', 448000 b/s, 1536 samples, 0 bytes", describe(&h));
	DD_EXPECT(t, parse_ac3_config(dac3(1, 8, 2, false, 18), &h));
	DD_EXPECT_STR(t, "44100 Hz, 2 ch, 0 int, '', 640000 b/s, 1536 samples, 0 bytes", describe(&h));
	DD_EXPECT(t, parse_ac3_config(dac3(0, 9, 1, false, 10), &h));
	DD_EXPECT_STR(t, "24000 Hz, 1 ch, 0 int, '', 96000 b/s, 1536 samples, 0 bytes", describe(&h));

	/* FFmpeg reads only the channels from the box: a reserved rate or bit rate code is left unknown. */
	DD_EXPECT(t, parse_ac3_config(dac3(3, 8, 7, true, 31), &h));
	DD_EXPECT_STR(t, "0 Hz, 6 ch, 0 int, '', 0 b/s, 1536 samples, 0 bytes", describe(&h));

	/* chan_loc's bit 1 is the rear surround pair: 7.1. */
	DD_EXPECT(t, parse_eac3_config(dec3(640, 0, 7, true, 1, 0x002), &h));
	DD_EXPECT_STR(t, "48000 Hz, 8 ch, 0 int, '', 640000 b/s, 0 samples, 0 bytes", describe(&h));
	DD_EXPECT(t, parse_eac3_config(dec3(384, 0, 7, true, 0, 0), &h));
	DD_EXPECT_STR(t, "48000 Hz, 6 ch, 0 int, '', 384000 b/s, 0 samples, 0 bytes", describe(&h));

	/* LFE2 in bit 8; the centre pair and the back centre in bits 0 and 2; and the back centre that acmod 5's surround
	   already is. */
	DD_EXPECT(t, parse_eac3_config(dec3(640, 0, 7, true, 1, 0x100), &h));
	DD_EXPECT_EQ_U64(t, 7, h.channels);
	DD_EXPECT(t, parse_eac3_config(dec3(640, 0, 7, true, 1, 0x005), &h));
	DD_EXPECT_EQ_U64(t, 9, h.channels);
	DD_EXPECT(t, parse_eac3_config(dec3(640, 2, 5, false, 2, 0x004), &h));
	DD_EXPECT_EQ_U64(t, 4, h.channels);
	DD_EXPECT_EQ_U64(t, 32000, h.sample_rate);

	/* fscod 3 is a reduced rate, which the box does not give. */
	DD_EXPECT(t, parse_eac3_config(dec3(96, 3, 2, false, 0, 0), &h));
	DD_EXPECT_EQ_U64(t, 0, h.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, h.channels);

	check_prefixes(t, run_ac3_config, dac3(0, 8, 7, true, 15), 3, true);
	check_prefixes(t, run_eac3_config, dec3(640, 0, 7, true, 1, 0x002), 6, true);
	check_prefixes(t, run_eac3_config, dec3(384, 0, 7, true, 0, 0), 5, true);
	check_damage(t, run_ac3_config, dac3(0, 8, 7, true, 15), 0);
	check_damage(t, run_eac3_config, dec3(640, 0, 7, true, 1, 0x002), 0);
	check_damage(t, run_eac3_config, dec3(384, 0, 7, true, 0, 0), 0);
	lft_end(t);
}

typedef struct dts_fields
{
	uint32_t deficit;
	bool crc;
	uint32_t blocks;
	uint32_t frame_bytes;
	uint32_t mode;
	uint32_t rate;
	uint32_t bit_rate;
	uint32_t reserved;
	uint32_t extension_type;
	bool extension;
	uint32_t lfe;
	uint32_t resolution;
} dts_fields;

static dts_fields dts_defaults(void)
{
	dts_fields f;
	f.deficit = 31;
	f.crc = false;
	f.blocks = 16;
	f.frame_bytes = 1006;
	f.mode = 9;
	f.rate = 13;
	f.bit_rate = 15;
	f.reserved = 0;
	f.extension_type = 0;
	f.extension = false;
	f.lfe = 1;
	f.resolution = 5;
	return f;
}

/* A DTS core frame header as 16-bit big-endian words, padded to 32 bytes. */
static dd_view_u8 dts_core(const dts_fields* f)
{
	lft_msb w = lft_msb_begin();
	lft_msb_put(&w, 0x7FFE8001u, 32);
	lft_msb_put(&w, 1, 1);
	lft_msb_put(&w, f->deficit, 5);
	lft_msb_put(&w, f->crc ? 1 : 0, 1);
	lft_msb_put(&w, f->blocks - 1, 7);
	lft_msb_put(&w, f->frame_bytes - 1, 14);
	lft_msb_put(&w, f->mode, 6);
	lft_msb_put(&w, f->rate, 4);
	lft_msb_put(&w, f->bit_rate, 5);
	lft_msb_put(&w, f->reserved, 1);
	lft_msb_put(&w, 0, 4);
	lft_msb_put(&w, f->extension_type, 3);
	lft_msb_put(&w, f->extension ? 1 : 0, 1);
	lft_msb_put(&w, 1, 1);
	lft_msb_put(&w, f->lfe, 2);
	lft_msb_put(&w, 0, 1);
	if (f->crc)
	{
		lft_msb_put(&w, 0xABCD, 16);
	}
	lft_msb_put(&w, 0, 1);
	lft_msb_put(&w, 7, 4);
	lft_msb_put(&w, 0, 2);
	lft_msb_put(&w, f->resolution, 3);
	lft_msb_put(&w, 0, 2);
	lft_msb_put(&w, 0, 4);
	lft_msb_align(&w);
	return lft_cat(2, lft_cut(lft_msb_view(&w), 32), lft_zeros(w.b.len < 32 ? 32 - w.b.len : 0));
}

static dd_view_u8 dts_little_endian(dd_view_u8 b)
{
	const dd_slice_u8 out = lft_dup(b);
	size_t i;
	for (i = 0; i + 1 < out.len; i += 2)
	{
		const uint8_t first = out.p[i];
		out.p[i] = out.p[i + 1];
		out.p[i + 1] = first;
	}
	return lft_view(out);
}

/* The same bits fourteen to a 16-bit word, sign-extended into its top two bits, as CD audio carries DTS. */
static dd_view_u8 dts_fourteen_bit(dd_view_u8 words, bool little_endian)
{
	lft_buf out = lft_builder();
	const size_t total = words.len * 8;
	size_t at;

	for (at = 0; at < total; at += 14)
	{
		uint32_t word = 0;
		size_t i;
		for (i = at; i < at + 14; ++i)
		{
			word = word << 1 | (i < total ? ((uint32_t)words.p[i / 8] >> (uint32_t)(7 - i % 8) & 1u) : 0u);
		}
		if ((word & 0x2000) != 0)
		{
			word |= 0xC000;
		}
		lft_put_u8(&out, little_endian ? word & 0xFF : word >> 8 & 0xFF);
		lft_put_u8(&out, little_endian ? word >> 8 & 0xFF : word & 0xFF);
	}
	return lft_buf_view(&out);
}

/* Whether a header of the defaults, changed by change, is refused with its outputs left alone. */
static bool dts_refused(dts_fields f)
{
	lf_audio_header untouched = sentinel_header();
	const bool ok = parse_dts_frame(dts_core(&f), &untouched);
	return !ok && dd_string_eq(describe(&untouched), sentinel_text());
}

static void media_audio_dts_core_headers_give_the_layout_rate_and_bit_rate_in_each_of_their_forms(dd_test* t)
{
	static const uint32_t channels[16] = {1, 2, 2, 2, 2, 3, 3, 4, 4, 5, 6, 6, 6, 7, 8, 8};
	static const struct
	{
		uint32_t code;
		uint32_t value;
	} sample_rates[] = {{1, 8000},   {2, 16000},  {3, 32000},  {6, 11025},  {7, 22050},  {8, 44100},
	                    {11, 12000}, {12, 24000}, {13, 48000}, {14, 96000}, {15, 192000}},
	  bit_rates[] = {{0, 32000}, {22, 1411200}, {24, 1536000}, {28, 3840000}, {29, 0}, {30, 0}, {31, 0}};
	const dts_fields defaults = dts_defaults();
	dts_fields f;
	dd_view_u8 core;
	lf_audio_header h = audio_header();
	size_t i;
	uint32_t mode;

	lft_begin(t);
	core = dts_core(&defaults);
	DD_EXPECT(t, parse_dts_frame(core, &h));
	DD_EXPECT_STR(t, "48000 Hz, 6 ch, 0 int, '', 768000 b/s, 512 samples, 1006 bytes", describe(&h));

	/* Little-endian words, and fourteen bits to a word either way, which take more bytes to a frame. */
	DD_EXPECT(t, parse_dts_frame(dts_little_endian(core), &h));
	DD_EXPECT_STR(t, "48000 Hz, 6 ch, 0 int, '', 768000 b/s, 512 samples, 1006 bytes", describe(&h));
	DD_EXPECT(t, parse_dts_frame(dts_fourteen_bit(core, false), &h));
	DD_EXPECT_STR(t, "48000 Hz, 6 ch, 0 int, '', 768000 b/s, 512 samples, 1150 bytes", describe(&h));
	DD_EXPECT(t, parse_dts_frame(dts_fourteen_bit(core, true), &h));
	DD_EXPECT_STR(t, "48000 Hz, 6 ch, 0 int, '', 768000 b/s, 512 samples, 1150 bytes", describe(&h));

	for (mode = 0; mode < 16; ++mode)
	{
		f = dts_defaults();
		f.mode = mode;
		f.lfe = 0;
		DD_EXPECT(t, parse_dts_frame(dts_core(&f), &h));
		DD_EXPECT_EQ_U64(t, channels[mode], h.channels);
	}

	for (i = 0; i < sizeof sample_rates / sizeof sample_rates[0]; ++i)
	{
		f = dts_defaults();
		f.rate = sample_rates[i].code;
		DD_EXPECT(t, parse_dts_frame(dts_core(&f), &h));
		DD_EXPECT_EQ_U64(t, sample_rates[i].value, h.sample_rate);
	}

	/* Open, variable and lossless rates say none. */
	for (i = 0; i < sizeof bit_rates / sizeof bit_rates[0]; ++i)
	{
		f = dts_defaults();
		f.bit_rate = bit_rates[i].code;
		DD_EXPECT(t, parse_dts_frame(dts_core(&f), &h));
		DD_EXPECT_EQ_U64(t, bit_rates[i].value, h.bit_rate);
	}

	/* XCh adds a back centre channel, as FFmpeg plays it; X96 adds none; either LFE flag adds one; a header CRC moves
	   the fields after it. */
	f = dts_defaults();
	f.extension = true;
	DD_EXPECT(t, parse_dts_frame(dts_core(&f), &h));
	DD_EXPECT_EQ_U64(t, 7, h.channels);
	f.extension_type = 2;
	DD_EXPECT(t, parse_dts_frame(dts_core(&f), &h));
	DD_EXPECT_EQ_U64(t, 6, h.channels);
	f = dts_defaults();
	f.lfe = 2;
	DD_EXPECT(t, parse_dts_frame(dts_core(&f), &h));
	DD_EXPECT_EQ_U64(t, 6, h.channels);
	f = dts_defaults();
	f.crc = true;
	f.blocks = 128;
	DD_EXPECT(t, parse_dts_frame(dts_core(&f), &h));
	DD_EXPECT_STR(t, "48000 Hz, 6 ch, 0 int, '', 768000 b/s, 4096 samples, 1006 bytes", describe(&h));

	/* FFmpeg's refusals: a frame cut short of 32 samples, blocks that are not whole subband groups, a frame under 96
	   bytes, a user-defined layout, a reserved rate, the reserved bit set, LFE flag 3 and an unknown source
	   resolution. */
	f = dts_defaults();
	f.deficit = 30;
	DD_EXPECT(t, dts_refused(f));
	f = dts_defaults();
	f.blocks = 15;
	DD_EXPECT(t, dts_refused(f));
	f = dts_defaults();
	f.frame_bytes = 95;
	DD_EXPECT(t, dts_refused(f));
	f = dts_defaults();
	f.mode = 16;
	DD_EXPECT(t, dts_refused(f));
	f = dts_defaults();
	f.rate = 0;
	DD_EXPECT(t, dts_refused(f));
	f = dts_defaults();
	f.rate = 9;
	DD_EXPECT(t, dts_refused(f));
	f = dts_defaults();
	f.reserved = 1;
	DD_EXPECT(t, dts_refused(f));
	f = dts_defaults();
	f.lfe = 3;
	DD_EXPECT(t, dts_refused(f));
	f = dts_defaults();
	f.resolution = 4;
	DD_EXPECT(t, dts_refused(f));
	f = dts_defaults();
	f.resolution = 7;
	DD_EXPECT(t, dts_refused(f));

	/* No sync word, and a 14-bit marker that does not begin a normal frame. */
	DD_EXPECT(t, !parse_dts_frame(lft_with_byte(core, 3, 0x02), &h));
	DD_EXPECT(t, !parse_dts_frame(lft_with_byte(dts_fourteen_bit(core, false), 4, 0x06), &h));
	DD_EXPECT(t, !parse_dts_frame(lft_with_byte(dts_fourteen_bit(core, true), 5, 0x06), &h));

	/* The header needs whole words: seven of 16 bits, or eight of 14. */
	check_prefixes(t, run_dts_frame, core, 14, true);
	check_prefixes(t, run_dts_frame, dts_little_endian(core), 14, true);
	check_prefixes(t, run_dts_frame, dts_fourteen_bit(core, false), 16, true);
	check_prefixes(t, run_dts_frame, dts_fourteen_bit(core, true), 16, true);
	check_damage(t, run_dts_frame, core, 0);
	check_damage(t, run_dts_frame, dts_little_endian(core), 0);
	check_damage(t, run_dts_frame, dts_fourteen_bit(core, false), 0);
	check_damage(t, run_dts_frame, dts_fourteen_bit(core, true), 0);
	lft_end(t);
}

/* ---- Opus, Vorbis, FLAC, ALAC and Speex
   -------------------------------------------------------------------------------- */

static dd_view_u8 opus_head_of(uint32_t version, uint32_t channels, uint32_t pre_skip, uint32_t family,
                               dd_view_u8 table)
{
	return lft_cat(7, lft_str("OpusHead"), lft_u8s(2, (int)version, (int)channels), lft_le16(pre_skip), lft_le32(44100),
	               lft_le16(0), lft_u8s(1, (int)family), table);
}

static dd_view_u8 opus_head(uint32_t version, uint32_t channels, uint32_t pre_skip, uint32_t family)
{
	return opus_head_of(version, channels, pre_skip, family, lft_zeros(0));
}

static void media_audio_opus_heads_play_at_48_khz_with_their_channels_and_pre_skip(dd_test* t)
{
	lf_audio_header h = audio_header();
	uint32_t pre_skip = 0;
	dd_view_u8 refused[11];
	size_t i;

	lft_begin(t);
	DD_EXPECT(t, lf_parse_opus_head(opus_head(1, 2, 312, 0), lft_arena(), &h, &pre_skip));
	DD_EXPECT_STR(t, "48000 Hz, 2 ch, 0 int, '', 0 b/s, 0 samples, 0 bytes", describe(&h));
	DD_EXPECT_EQ_U64(t, 312, pre_skip);

	/* 5.1 in Vorbis order: four streams, two of them coupled. */
	DD_EXPECT(t, lf_parse_opus_head(opus_head_of(1, 6, 3840, 1, lft_u8s(8, 4, 2, 0, 4, 1, 2, 3, 5)), lft_arena(), &h,
	                                &pre_skip));
	DD_EXPECT_EQ_U64(t, 6, h.channels);
	DD_EXPECT_EQ_U64(t, 3840, pre_skip);

	/* A silent channel; ambisonics of four channels, and of six with a stereo pair; discrete channels; family 3's
	   projection, read as 255 is without its demixing matrix; and the last compatible version. */
	DD_EXPECT(t, lf_parse_opus_head(opus_head_of(1, 2, 0, 1, lft_u8s(4, 1, 0, 0, 255)), lft_arena(), &h, &pre_skip));
	DD_EXPECT(t,
	          lf_parse_opus_head(opus_head_of(1, 4, 0, 2, lft_u8s(6, 4, 0, 0, 1, 2, 3)), lft_arena(), &h, &pre_skip));
	DD_EXPECT(t, lf_parse_opus_head(opus_head_of(1, 6, 0, 2, lft_u8s(8, 6, 0, 0, 1, 2, 3, 4, 5)), lft_arena(), &h,
	                                &pre_skip));
	DD_EXPECT(t, lf_parse_opus_head(opus_head_of(1, 3, 0, 255, lft_u8s(5, 3, 0, 0, 1, 2)), lft_arena(), &h, &pre_skip));
	DD_EXPECT(t,
	          lf_parse_opus_head(opus_head_of(1, 4, 0, 3, lft_u8s(6, 2, 2, 9, 9, 9, 9)), lft_arena(), &h, &pre_skip));
	DD_EXPECT_EQ_U64(t, 4, h.channels);
	DD_EXPECT(t, lf_parse_opus_head(opus_head(15, 1, 0, 0), lft_arena(), &h, &pre_skip));
	DD_EXPECT_EQ_U64(t, 1, h.channels);

	refused[0] = opus_head(16, 2, 312, 0);
	refused[1] = opus_head(1, 0, 312, 0);
	refused[2] = opus_head(1, 3, 312, 0);
	refused[3] = opus_head_of(1, 9, 0, 1, lft_u8s(11, 9, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8));
	refused[4] = opus_head_of(1, 2, 0, 1, lft_u8s(4, 0, 0, 0, 0));
	refused[5] = opus_head_of(1, 2, 0, 1, lft_u8s(4, 1, 2, 0, 0));
	refused[6] = opus_head_of(1, 1, 0, 255, lft_u8s(3, 200, 100, 0));
	refused[7] = opus_head_of(1, 2, 0, 1, lft_u8s(4, 1, 0, 0, 1));
	refused[8] = opus_head_of(1, 5, 0, 2, lft_u8s(7, 5, 0, 0, 1, 2, 3, 4));
	refused[9] = opus_head_of(1, 6, 0, 1, lft_u8s(7, 4, 2, 0, 4, 1, 2, 3));
	refused[10] = lft_cat(6, lft_str("OpusTags"), lft_u8s(2, 1, 2), lft_le16(312), lft_le32(44100), lft_le16(0),
	                      lft_u8s(1, 0));
	for (i = 0; i < sizeof refused / sizeof refused[0]; ++i)
	{
		const outcome o = run_opus_head(refused[i]);
		DD_EXPECT(t, !o.ok);
		DD_EXPECT(t, o.untouched);
	}

	check_prefixes(t, run_opus_head, opus_head(1, 2, 312, 0), 19, true);
	check_prefixes(t, run_opus_head, opus_head_of(1, 6, 3840, 1, lft_u8s(8, 4, 2, 0, 4, 1, 2, 3, 5)), 27, true);
	check_damage(t, run_opus_head, opus_head(1, 2, 312, 0), 0);
	check_damage(t, run_opus_head, opus_head_of(1, 6, 3840, 1, lft_u8s(8, 4, 2, 0, 4, 1, 2, 3, 5)), 0);
	lft_end(t);
}

static dd_view_u8 vorbis_identification_of(uint32_t channels, uint32_t rate, int32_t nominal, uint32_t block_sizes,
                                           uint32_t framing, uint32_t version)
{
	return lft_cat(9, lft_u8s(1, 1), lft_str("vorbis"), lft_le32(version), lft_u8s(1, (int)channels), lft_le32(rate),
	               lft_le32(0), lft_le32((uint32_t)nominal), lft_le32(0), lft_u8s(2, (int)block_sizes, (int)framing));
}

static dd_view_u8 vorbis_identification(uint32_t channels, uint32_t rate, int32_t nominal)
{
	return vorbis_identification_of(channels, rate, nominal, 0xB8, 1, 0);
}

static void media_audio_vorbis_identification_headers_give_the_rate_channels_and_nominal_bit_rate(dd_test* t)
{
	lf_audio_header h = audio_header();
	dd_view_u8 refused[9];
	size_t i;

	lft_begin(t);
	DD_EXPECT(t, parse_vorbis_header(vorbis_identification(2, 44100, 128000), &h));
	DD_EXPECT_STR(t, "44100 Hz, 2 ch, 0 int, '', 128000 b/s, 0 samples, 0 bytes", describe(&h));
	DD_EXPECT(t, parse_vorbis_header(vorbis_identification_of(6, 48000, -1, 0x66, 1, 0), &h));
	DD_EXPECT_STR(t, "48000 Hz, 6 ch, 0 int, '', 0 b/s, 0 samples, 0 bytes", describe(&h));
	DD_EXPECT(t, parse_vorbis_header(vorbis_identification_of(1, 8000, 0, 0xDD, 1, 0), &h));
	DD_EXPECT_EQ_U64(t, 0, h.bit_rate);

	/* What follows the packet does not matter. */
	DD_EXPECT(t, parse_vorbis_header(lft_cat(2, vorbis_identification(2, 44100, 128000), lft_u8s(1, 0x03)), &h));

	refused[0] = vorbis_identification_of(2, 44100, 128000, 0xB8, 1, 1);
	refused[1] = vorbis_identification(0, 44100, 128000);
	refused[2] = vorbis_identification(2, 0, 128000);
	refused[3] = vorbis_identification_of(2, 44100, 128000, 0x5B, 1, 0);
	refused[4] = vorbis_identification_of(2, 44100, 128000, 0xB5, 1, 0);
	refused[5] = vorbis_identification_of(2, 44100, 128000, 0xE8, 1, 0);
	refused[6] = vorbis_identification_of(2, 44100, 128000, 0xB8, 0, 0);
	refused[7] = lft_cat(3, lft_u8s(1, 3), lft_str("vorbis"), lft_zeros(23));
	refused[8] = lft_cat(7, lft_u8s(1, 1), lft_str("vorbiz"), lft_le32(0), lft_u8s(1, 2), lft_le32(44100),
	                     lft_zeros(12), lft_u8s(2, 0xB8, 1));
	for (i = 0; i < sizeof refused / sizeof refused[0]; ++i)
	{
		lf_audio_header untouched = sentinel_header();
		DD_EXPECT(t, !parse_vorbis_header(refused[i], &untouched));
		DD_EXPECT(t, dd_string_eq(describe(&untouched), sentinel_text()));
	}

	check_prefixes(t, run_vorbis_header, vorbis_identification(2, 44100, 128000), 30, true);
	check_damage(t, run_vorbis_header, vorbis_identification(2, 44100, 128000), 0);
	lft_end(t);
}

static dd_view_u8 streaminfo(uint32_t min_block, uint32_t max_block, uint32_t rate, uint32_t channels, uint32_t bits,
                             uint64_t samples)
{
	lft_msb w = lft_msb_begin();
	int i;
	lft_msb_put(&w, min_block, 16);
	lft_msb_put(&w, max_block, 16);
	lft_msb_put(&w, 14, 24);
	lft_msb_put(&w, 12000, 24);
	lft_msb_put(&w, rate, 20);
	lft_msb_put(&w, channels - 1, 3);
	lft_msb_put(&w, bits - 1, 5);
	lft_msb_put(&w, samples, 36);
	for (i = 0; i < 16; ++i)
	{
		lft_msb_put(&w, 0xA5, 8);
	}
	return lft_msb_view(&w);
}

static void media_audio_flac_streaminfo_gives_the_sample_format_and_length(dd_test* t)
{
	lf_audio_header h = audio_header();
	lf_audio_header untouched = sentinel_header();
	uint64_t samples = 0;
	uint64_t unchanged = 7;

	lft_begin(t);
	DD_EXPECT(t, lf_parse_flac_streaminfo(streaminfo(4096, 4096, 44100, 2, 16, 441000), lft_arena(), &h, &samples));
	DD_EXPECT_STR(t, "44100 Hz, 2 ch, 16 int, '', 0 b/s, 4096 samples, 0 bytes", describe(&h));
	DD_EXPECT_EQ_U64(t, 441000, samples);

	/* Blocks of varying size, and a length past 32 bits. */
	DD_EXPECT(t, lf_parse_flac_streaminfo(streaminfo(1152, 4608, 96000, 6, 24, UINT64_C(0x900000001)), lft_arena(), &h,
	                                      &samples));
	DD_EXPECT_STR(t, "96000 Hz, 6 ch, 24 int, '', 0 b/s, 0 samples, 0 bytes", describe(&h));
	DD_EXPECT_EQ_U64(t, UINT64_C(0x900000001), samples);
	DD_EXPECT(t, lf_parse_flac_streaminfo(streaminfo(16, 65535, 655350, 8, 32, 0), lft_arena(), &h, &samples));
	DD_EXPECT_STR(t, "655350 Hz, 8 ch, 32 int, '', 0 b/s, 0 samples, 0 bytes", describe(&h));
	DD_EXPECT_EQ_U64(t, 0, samples);

	/* A rate of 0 is left to the frames, as FFmpeg leaves it. */
	DD_EXPECT(t, lf_parse_flac_streaminfo(streaminfo(4096, 4096, 0, 2, 16, 0), lft_arena(), &h, &samples));
	DD_EXPECT_EQ_U64(t, 0, h.sample_rate);

	/* FFmpeg's refusals: blocks under 16 samples, and fewer than 4 bits. */
	DD_EXPECT(t, !lf_parse_flac_streaminfo(streaminfo(15, 15, 44100, 2, 16, 0), lft_arena(), &untouched, &unchanged));
	DD_EXPECT(t,
	          !lf_parse_flac_streaminfo(streaminfo(4096, 4096, 44100, 2, 3, 0), lft_arena(), &untouched, &unchanged));
	DD_EXPECT(t, dd_string_eq(describe(&untouched), sentinel_text()));
	DD_EXPECT_EQ_U64(t, 7, unchanged);

	check_prefixes(t, run_flac_streaminfo, streaminfo(4096, 4096, 44100, 2, 16, 441000), 34, true);
	check_damage(t, run_flac_streaminfo, streaminfo(4096, 4096, 44100, 2, 16, 441000), 0);
	lft_end(t);
}

static dd_view_u8 alac_config(uint32_t frame_length, uint32_t bits, uint32_t channels, uint32_t rate, bool box)
{
	return lft_cat(7, box ? lft_cat(3, lft_be32(36), lft_str("alac"), lft_be32(0)) : lft_zeros(0),
	               lft_be32(frame_length), lft_u8s(6, 0, (int)bits, 40, 10, 14, (int)channels), lft_be16(255),
	               lft_be32(0), lft_be32(900000), lft_be32(rate));
}

static void media_audio_alac_configs_give_the_sample_format_with_or_without_their_box_header(dd_test* t)
{
	lf_audio_header h = audio_header();
	dd_view_u8 refused[4];
	size_t i;

	lft_begin(t);
	DD_EXPECT(t, parse_alac_config(alac_config(4096, 16, 2, 44100, false), &h));
	DD_EXPECT_STR(t, "44100 Hz, 2 ch, 16 int, '', 900000 b/s, 4096 samples, 0 bytes", describe(&h));
	DD_EXPECT(t, parse_alac_config(alac_config(4096, 16, 2, 44100, true), &h));
	DD_EXPECT_STR(t, "44100 Hz, 2 ch, 16 int, '', 900000 b/s, 4096 samples, 0 bytes", describe(&h));
	DD_EXPECT(t, parse_alac_config(alac_config(4096, 24, 6, 96000, true), &h));
	DD_EXPECT_STR(t, "96000 Hz, 6 ch, 24 int, '', 900000 b/s, 4096 samples, 0 bytes", describe(&h));

	/* With no channel count FFmpeg takes the container's. */
	DD_EXPECT(t, parse_alac_config(alac_config(4096, 20, 0, 48000, false), &h));
	DD_EXPECT_EQ_U64(t, 0, h.channels);
	DD_EXPECT_EQ_U64(t, 20, h.bits_per_sample);

	refused[0] = alac_config(4096, 12, 2, 44100, false);
	refused[1] = alac_config(4096, 16, 9, 44100, false);
	refused[2] = alac_config(0, 16, 2, 44100, true);
	refused[3] = alac_config(4096 * 4096 + 1, 16, 2, 44100, true);
	for (i = 0; i < sizeof refused / sizeof refused[0]; ++i)
	{
		lf_audio_header untouched = sentinel_header();
		DD_EXPECT(t, !parse_alac_config(refused[i], &untouched));
		DD_EXPECT(t, dd_string_eq(describe(&untouched), sentinel_text()));
	}

	/* Cut into, the box header is read as a config, whose bit depth its type's letters cannot be. */
	check_prefixes(t, run_alac_config, alac_config(4096, 16, 2, 44100, false), 24, true);
	check_prefixes(t, run_alac_config, alac_config(4096, 16, 2, 44100, true), 36, true);
	check_damage(t, run_alac_config, alac_config(4096, 16, 2, 44100, true), 0);
	lft_end(t);
}

static dd_view_u8 speex_header(int32_t rate, int32_t mode, int32_t channels, int32_t bit_rate, int32_t frame_size)
{
	return lft_cat(14, lft_str("Speex   "), lft_str("speex-1.2"), lft_zeros(11), lft_le32(1), lft_le32(80),
	               lft_le32((uint32_t)rate), lft_le32((uint32_t)mode), lft_le32(4), lft_le32((uint32_t)channels),
	               lft_le32((uint32_t)bit_rate), lft_le32((uint32_t)frame_size), lft_le32(0), lft_le32(1),
	               lft_zeros(12));
}

static void media_audio_speex_headers_give_the_rate_channels_and_frame(dd_test* t)
{
	lf_audio_header h = audio_header();
	dd_view_u8 refused[7];
	size_t i;

	lft_begin(t);
	DD_EXPECT(t, parse_speex_header(speex_header(16000, 1, 1, -1, 320), &h));
	DD_EXPECT_STR(t, "16000 Hz, 1 ch, 0 int, '', 0 b/s, 320 samples, 0 bytes", describe(&h));
	DD_EXPECT(t, parse_speex_header(speex_header(8000, 0, 2, 15000, 160), &h));
	DD_EXPECT_STR(t, "8000 Hz, 2 ch, 0 int, '', 15000 b/s, 160 samples, 0 bytes", describe(&h));
	DD_EXPECT(t, parse_speex_header(speex_header(32000, 2, 1, 0, 640), &h));
	DD_EXPECT_EQ_U64(t, 32000, h.sample_rate);

	refused[0] = speex_header(16000, 3, 1, -1, 320);
	refused[1] = speex_header(16000, -1, 1, -1, 320);
	refused[2] = speex_header(16000, 1, 0, -1, 320);
	refused[3] = speex_header(16000, 1, 3, -1, 320);
	refused[4] = speex_header(0, 1, 1, -1, 320);
	refused[5] = speex_header(-8000, 1, 1, -1, 320);
	refused[6] = lft_with_byte(speex_header(16000, 1, 1, -1, 320), 0, 's');
	for (i = 0; i < sizeof refused / sizeof refused[0]; ++i)
	{
		lf_audio_header untouched = sentinel_header();
		DD_EXPECT(t, !parse_speex_header(refused[i], &untouched));
		DD_EXPECT(t, dd_string_eq(describe(&untouched), sentinel_text()));
	}

	/* FFmpeg reads the header up to its frames per packet. */
	check_prefixes(t, run_speex_header, speex_header(16000, 1, 1, -1, 320), 68, true);
	check_damage(t, run_speex_header, speex_header(16000, 1, 1, -1, 320), 0);
	lft_end(t);
}

/* ---- Windows stream structures
   ---------------------------------------------------------------------------------------- */

/* WAVEFORMATEX: PCMWAVEFORMAT's sixteen bytes, then cbSize and the bytes it counts. */
static dd_view_u8 wave_format_with(uint32_t tag, uint32_t channels, uint32_t rate, uint32_t bits, dd_view_u8 extra)
{
	const uint32_t block = channels * ((bits + 7) / 8);
	return lft_cat(8, lft_le16(tag), lft_le16(channels), lft_le32(rate), lft_le32(rate * block), lft_le16(block),
	               lft_le16(bits), lft_le16((uint32_t)extra.len), extra);
}

static dd_view_u8 wave_format(uint32_t tag, uint32_t channels, uint32_t rate, uint32_t bits)
{
	return wave_format_with(tag, channels, rate, bits, lft_zeros(0));
}

/* A KSDATAFORMAT_SUBTYPE GUID, as the file stores it: the format tag, then the common base. */
static dd_view_u8 subtype(uint32_t tag)
{
	return lft_cat(2, lft_le32(tag),
	               lft_u8s(12, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71));
}

/* WAVEFORMATEXTENSIBLE's 22 bytes after cbSize: the valid bits, the channel mask and the SubFormat. */
static dd_view_u8 extensible(uint32_t valid_bits, uint32_t mask, dd_view_u8 subformat)
{
	return lft_cat(3, lft_le16(valid_bits), lft_le32(mask), subformat);
}

static dd_string wave(dd_view_u8 data)
{
	lf_media_stream_draft s = stream_draft();
	return read_wave_format(data, &s, NULL, NULL) ? describe_stream(&s) : str("refused");
}

static void media_audio_waveformatex_gives_the_codec_rate_channels_and_coded_sample_format(dd_test* t)
{
	lf_media_stream_draft s = stream_draft();
	lf_media_stream_draft untouched = sentinel_stream();
	uint32_t bytes_per_second = 0;
	uint16_t block_align = 0;
	dd_view_u8 pcm;

	lft_begin(t);
	pcm = wave_format(1, 2, 44100, 16);
	DD_EXPECT(t, read_wave_format(pcm, &s, &bytes_per_second, &block_align));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, s.kind);
	DD_EXPECT_STR(t, "'pcm' '0x0001' audio: 44100 Hz, 2 ch, 16 int, ''", describe_stream(&s));
	DD_EXPECT_EQ_U64(t, 176400, bytes_per_second);
	DD_EXPECT_EQ_U64(t, 4, block_align);

	/* PCMWAVEFORMAT, without cbSize; and WAVEFORMAT, without the bits, which PCM's block alignment gives. */
	DD_EXPECT_STR(t, "'pcm' '0x0001' audio: 44100 Hz, 2 ch, 16 int, ''", wave(lft_cut(pcm, 16)));
	DD_EXPECT_STR(t, "'pcm' '0x0001' audio: 44100 Hz, 2 ch, 16 int, ''", wave(lft_cut(pcm, 14)));

	/* 8-bit PCM is unsigned in WAV, which the model does not record; 24 bits; IEEE float. */
	DD_EXPECT_STR(t, "'pcm' '0x0001' audio: 8000 Hz, 1 ch, 8 int, ''", wave(wave_format(1, 1, 8000, 8)));
	DD_EXPECT_STR(t, "'pcm' '0x0001' audio: 96000 Hz, 6 ch, 24 int, ''", wave(wave_format(1, 6, 96000, 24)));
	DD_EXPECT_STR(t, "'pcm' '0x0003' audio: 48000 Hz, 2 ch, 32 float, ''", wave(wave_format(3, 2, 48000, 32)));
	DD_EXPECT_STR(t, "'pcm' '0x0003' audio: 48000 Hz, 2 ch, 64 float, ''", wave(wave_format(3, 2, 48000, 64)));

	/* Lossy codecs have no sample format; the lossless ones keep theirs. */
	DD_EXPECT_STR(t, "'wmav2' '0x0161' audio: 48000 Hz, 2 ch, 0 int, ''",
	              wave(wave_format_with(0x0161, 2, 48000, 16, lft_zeros(10))));
	DD_EXPECT_STR(t, "'wmalossless' '0x0163' audio: 96000 Hz, 2 ch, 24 int, ''",
	              wave(wave_format_with(0x0163, 2, 96000, 24, lft_zeros(18))));
	DD_EXPECT_STR(t, "'flac' '0xF1AC' audio: 44100 Hz, 2 ch, 16 int, ''", wave(wave_format(0xF1AC, 2, 44100, 16)));
	DD_EXPECT_STR(t, "'mp3' '0x0055' audio: 44100 Hz, 2 ch, 0 int, ''",
	              wave(wave_format_with(0x0055, 2, 44100, 0, lft_zeros(12))));
	DD_EXPECT_STR(t, "'alaw' '0x0006' audio: 8000 Hz, 1 ch, 0 int, ''", wave(wave_format(0x0006, 1, 8000, 8)));
	DD_EXPECT_STR(t, "'mulaw' '0x0007' audio: 8000 Hz, 1 ch, 0 int, ''", wave(wave_format(0x0007, 1, 8000, 8)));
	DD_EXPECT_STR(t, "'adpcm_ima_wav' '0x0011' audio: 22050 Hz, 2 ch, 0 int, ''",
	              wave(wave_format_with(0x0011, 2, 22050, 4, lft_zeros(2))));
	DD_EXPECT_STR(t, "'vorbis' '0x674F' audio: 44100 Hz, 2 ch, 0 int, ''", wave(wave_format(0x674F, 2, 44100, 16)));
	DD_EXPECT_STR(t, "'' '0x1234' audio: 44100 Hz, 2 ch, 0 int, ''", wave(wave_format(0x1234, 2, 44100, 16)));

	/* The pointers are optional. */
	DD_EXPECT(t, read_wave_format(pcm, &s, NULL, NULL));

	/* A rate of 0, and a structure cut short of WAVEFORMAT. */
	DD_EXPECT(t, !read_wave_format(wave_format(1, 2, 0, 16), &untouched, NULL, NULL));
	DD_EXPECT(t, !read_wave_format(lft_cut(pcm, 13), &untouched, &bytes_per_second, &block_align));
	DD_EXPECT(t, dd_string_eq(describe_stream(&untouched), sentinel_stream_text()));
	DD_EXPECT_EQ_U64(t, 176400, bytes_per_second);

	check_prefixes(t, run_wave_format, pcm, 14, true);
	check_damage(t, run_wave_format, pcm, 0);
	lft_end(t);
}

static void media_audio_waveformatextensible_stands_for_the_format_tag_of_its_subformat(dd_test* t)
{
	dd_view_u8 pcm;
	dd_view_u8 ambisonic;
	dd_view_u8 ac3;
	dd_view_u8 overstated;

	lft_begin(t);
	/* 24 valid bits of 32, in 5.1. */
	pcm = wave_format_with(0xFFFE, 6, 48000, 32, extensible(24, 0x3F, subtype(1)));
	DD_EXPECT_STR(t, "'pcm' '0x0001' audio: 48000 Hz, 6 ch, 24 int, ''", wave(pcm));
	DD_EXPECT_STR(t, "'pcm' '0x0003' audio: 48000 Hz, 2 ch, 32 float, ''",
	              wave(wave_format_with(0xFFFE, 2, 48000, 32, extensible(32, 3, subtype(3)))));

	/* With no valid bits stated, the container's bits stand. */
	DD_EXPECT_STR(t, "'pcm' '0x0001' audio: 48000 Hz, 2 ch, 24 int, ''",
	              wave(wave_format_with(0xFFFE, 2, 48000, 24, extensible(0, 3, subtype(1)))));

	/* A lossy subtype, and the ambisonic subtype of PCM. */
	DD_EXPECT_STR(t, "'mp3' '0x0055' audio: 44100 Hz, 2 ch, 0 int, ''",
	              wave(wave_format_with(0xFFFE, 2, 44100, 0, extensible(0, 3, subtype(0x55)))));
	ambisonic = lft_u8s(16, 0x01, 0x00, 0x00, 0x00, 0x21, 0x07, 0xD3, 0x11, 0x86, 0x44, 0xC8, 0xC1, 0xCA, 0x00, 0x00,
	                    0x00);
	DD_EXPECT_STR(t, "'pcm' '0x0001' audio: 48000 Hz, 4 ch, 16 int, ''",
	              wave(wave_format_with(0xFFFE, 4, 48000, 16, extensible(16, 0, ambisonic))));

	/* SubFormats that stand for no tag: AC-3's, and one nobody knows; and a tag too wide for WAVE. */
	ac3 = lft_u8s(16, 0x2C, 0x80, 0x6D, 0xE0, 0x46, 0xDB, 0xCF, 0x11, 0xB4, 0xD1, 0x00, 0x80, 0x5F, 0x6C, 0xBB, 0xEA);
	DD_EXPECT_STR(t, "'ac3' '0xFFFE' audio: 48000 Hz, 6 ch, 0 int, ''",
	              wave(wave_format_with(0xFFFE, 6, 48000, 16, extensible(0, 0x3F, ac3))));
	DD_EXPECT_STR(t, "'' '0xFFFE' audio: 48000 Hz, 2 ch, 0 int, ''",
	              wave(wave_format_with(0xFFFE, 2, 48000, 16, extensible(16, 3, lft_fill(16, 0x42)))));
	DD_EXPECT_STR(t, "'' '0xFFFE' audio: 48000 Hz, 2 ch, 0 int, ''",
	              wave(wave_format_with(0xFFFE, 2, 48000, 16, extensible(16, 3, subtype(0x10001)))));

	/* cbSize short of the extension, or more than the structure holds. */
	DD_EXPECT_STR(t, "'' '0xFFFE' audio: 48000 Hz, 2 ch, 0 int, ''", wave(wave_format(0xFFFE, 2, 48000, 16)));
	overstated = lft_with_byte(pcm, 16, 0xFF);
	DD_EXPECT_STR(t, "'pcm' '0x0001' audio: 48000 Hz, 6 ch, 24 int, ''", wave(overstated));
	DD_EXPECT_STR(t, "'' '0xFFFE' audio: 48000 Hz, 6 ch, 0 int, ''", wave(lft_cut(overstated, 39)));

	check_prefixes(t, run_wave_format, pcm, 14, false);
	check_damage(t, run_wave_format, pcm, 0);
	lft_end(t);
}

/* HEAACWAVEINFO: payload type, profile, structure type and reserved. */
static dd_view_u8 heaac_info(uint32_t payload, uint32_t structure)
{
	return lft_cat(5, lft_le16(payload), lft_le16(0x29), lft_le16(structure), lft_le16(0), lft_le32(0));
}

static void media_audio_waveformatex_applies_the_audiospecificconfig_the_aac_tags_carry(dd_test* t)
{
	dd_view_u8 he_aac;
	dd_view_u8 heaac;

	lft_begin(t);
	/* Explicit HE-AAC after raw AAC's tags: the output rate, not the core's the structure states. */
	he_aac = lft_u8s(4, 0x2B, 0x11, 0x88, 0x00);
	DD_EXPECT_STR(t, "'aac' '0x00FF' audio: 48000 Hz, 2 ch, 0 int, 'HE-AAC'",
	              wave(wave_format_with(0x00FF, 2, 24000, 16, he_aac)));
	DD_EXPECT_STR(t, "'aac' '0x1601' audio: 44100 Hz, 2 ch, 0 int, 'LC'",
	              wave(wave_format_with(0x1601, 2, 44100, 16, lft_u8s(2, 0x12, 0x10))));
	DD_EXPECT_STR(t, "'aac' '0x706D' audio: 48000 Hz, 2 ch, 0 int, 'HE-AAC'",
	              wave(wave_format_with(0x706D, 2, 24000, 16, he_aac)));

	/* A config that does not read leaves the structure's figures; ADTS carries none. */
	DD_EXPECT_STR(t, "'aac' '0x00FF' audio: 24000 Hz, 2 ch, 0 int, ''",
	              wave(wave_format_with(0x00FF, 2, 24000, 16, lft_zeros(2))));
	DD_EXPECT_STR(t, "'aac' '0x1600' audio: 44100 Hz, 2 ch, 0 int, ''",
	              wave(wave_format_with(0x1600, 2, 44100, 16, lft_u8s(2, 0x12, 0x10))));

	/* HEAACWAVEFORMAT: an HEAACWAVEINFO, then the config. */
	heaac = lft_cat(2, heaac_info(0, 0), he_aac);
	DD_EXPECT_STR(t, "'aac' '0x1610' audio: 48000 Hz, 2 ch, 0 int, 'HE-AAC'",
	              wave(wave_format_with(0x1610, 2, 24000, 16, heaac)));
	DD_EXPECT_STR(t, "'aac' '0x1610' audio: 24000 Hz, 2 ch, 0 int, ''",
	              wave(wave_format_with(0x1610, 2, 24000, 16, lft_cat(2, heaac_info(0, 1), he_aac))));

	/* LATM, whose rate and channels are its core's: FFmpeg leaves them to the decoder. */
	DD_EXPECT_STR(t, "'aac_latm' '0x1610' audio: 0 Hz, 0 ch, 0 int, ''",
	              wave(wave_format_with(0x1610, 2, 24000, 16, lft_cat(2, heaac_info(3, 0), he_aac))));
	DD_EXPECT_STR(t, "'aac_latm' '0x1602' audio: 0 Hz, 0 ch, 0 int, ''", wave(wave_format(0x1602, 2, 24000, 16)));

	check_damage(t, run_wave_format, wave_format_with(0x1610, 2, 24000, 16, heaac), 0);
	check_prefixes(t, run_wave_format, wave_format_with(0x1610, 2, 24000, 16, heaac), 14, false);
	lft_end(t);
}

static dd_view_u8 xma(uint32_t streams, uint32_t written)
{
	lft_buf b = lft_builder();
	uint32_t i;

	lft_put_le16(&b, 0x0165);
	lft_put_le16(&b, 16);
	lft_put_le16(&b, 0);
	lft_put_le16(&b, 0);
	lft_put_le16(&b, streams);
	lft_put_u8(&b, 0);
	lft_put_u8(&b, 3);
	for (i = 0; i < written; ++i)
	{
		lft_put_le32(&b, 176400);
		lft_put_le32(&b, 44100);
		lft_put_le32(&b, 0);
		lft_put_le32(&b, 0);
		lft_put_u8(&b, 0);
		lft_put_u8(&b, i == 0 ? 2u : 1u);
		lft_put_le16(&b, 0);
	}
	return lft_buf_view(&b);
}

static void media_audio_xmawaveformat_counts_the_channels_of_its_streams(dd_test* t)
{
	lft_begin(t);
	DD_EXPECT_STR(t, "'xma1' '0x0165' audio: 44100 Hz, 3 ch, 0 int, ''", wave(xma(2, 2)));
	DD_EXPECT_STR(t, "'xma1' '0x0165' audio: 44100 Hz, 2 ch, 0 int, ''", wave(xma(1, 1)));
	DD_EXPECT_STR(t, "'xma1' '0x0165' audio: 44100 Hz, 0 ch, 0 int, ''", wave(xma(0, 1)));
	DD_EXPECT_STR(t, "refused", wave(xma(2, 1)));

	check_prefixes(t, run_wave_format, xma(2, 2), 52, true);
	check_damage(t, run_wave_format, xma(2, 2), 0);
	lft_end(t);
}

static dd_view_u8 bitmap_info_sized(int32_t width, int32_t height, uint32_t bit_count, uint32_t compression,
                                    uint32_t size)
{
	return lft_cat(11, lft_le32(size), lft_le32((uint32_t)width), lft_le32((uint32_t)height), lft_le16(1),
	               lft_le16(bit_count), lft_le32(compression), lft_le32(0), lft_le32(2835), lft_le32(2835), lft_le32(0),
	               lft_le32(0));
}

static dd_view_u8 bitmap_info(int32_t width, int32_t height, uint32_t bit_count, uint32_t compression)
{
	return bitmap_info_sized(width, height, bit_count, compression, 40);
}

static dd_string bitmap(dd_view_u8 data)
{
	lf_media_stream_draft s = stream_draft();
	return read_bitmap_info(data, &s) ? describe_stream(&s) : str("refused");
}

static void media_audio_bitmapinfoheader_gives_the_codec_size_and_the_sampling_its_format_fixes(dd_test* t)
{
	static const struct
	{
		const char* fourcc;
		const char* format;
	} raw[] = {
		{"YUY2", "yuv422"},      {"UYVY", "yuv422"},  {"YV12", "yuv420"},       {"I420", "yuv420"},
		{"IYUV", "yuv420"},      {"NV12", "yuv420"},  {"Y800", "gray"},         {"GREY", "gray"},
		{"YV16", "yuv422"},      {"YV24", "yuv444"},  {"Y41B", "yuv411"},       {"YVU9", "yuv410"},
		{"AYUV", "yuva444"},     {"I40A", "yuva420"}, {"Y210", "yuv422 10bit"}, {"Y416", "yuv444 16bit"},
		{"J420", "yuv420 full"}, {"I440", "yuv440"},  {"RGBA", "rgba"},         {"yuv2", "yuv422"},
	};
	lf_media_stream_draft s = stream_draft();
	lf_media_stream_draft untouched = sentinel_stream();
	dd_view_u8 whole;
	size_t i;

	lft_begin(t);
	DD_EXPECT_STR(t, "'mpeg4' 'XVID' video: 640x480 yuv420", bitmap(bitmap_info(640, 480, 12, le_fourcc("XVID"))));
	DD_EXPECT_STR(t, "'mpeg4' 'xvid' video: 640x480 yuv420", bitmap(bitmap_info(640, 480, 12, le_fourcc("xvid"))));
	DD_EXPECT_STR(t, "'h264' 'H264' video: 1920x1080 ", bitmap(bitmap_info(1920, 1080, 24, le_fourcc("H264"))));
	DD_EXPECT_STR(t, "'wmv3' 'WMV3' video: 854x480 yuv420", bitmap(bitmap_info(854, 480, 24, le_fourcc("WMV3"))));
	DD_EXPECT_STR(t, "'cinepak' 'cvid' video: 320x240 yuv420", bitmap(bitmap_info(320, 240, 24, le_fourcc("cvid"))));
	DD_EXPECT_STR(t, "'indeo5' 'IV50' video: 320x240 yuv410", bitmap(bitmap_info(320, 240, 24, le_fourcc("IV50"))));
	DD_EXPECT_STR(t, "'dv' 'dvsd' video: 720x576 ", bitmap(bitmap_info(720, 576, 24, le_fourcc("dvsd"))));
	DD_EXPECT_STR(t, "'mjpeg' 'MJPG' video: 640x480 ", bitmap(bitmap_info(640, 480, 24, le_fourcc("MJPG"))));

	/* Uncompressed: a negative height is a picture stored top-down. */
	DD_EXPECT_STR(t, "'rawvideo' '0x00000000' video: 320x240 rgb", bitmap(bitmap_info(320, -240, 24, 0)));
	DD_EXPECT_STR(t, "'rawvideo' '0x00000000' video: 320x240 rgb", bitmap(bitmap_info(320, 240, 32, 0)));
	DD_EXPECT_STR(t, "'rawvideo' '0x00000003' video: 320x240 rgb", bitmap(bitmap_info(320, 240, 32, 3)));
	DD_EXPECT_STR(t, "'rawvideo' '0x00000000' video: 320x240 ", bitmap(bitmap_info(320, 240, 8, 0)));
	DD_EXPECT_STR(t, "'msrle' '0x00000001' video: 320x240 ", bitmap(bitmap_info(320, 240, 8, 1)));
	DD_EXPECT_STR(t, "'msrle' '0x00000002' video: 320x240 ", bitmap(bitmap_info(320, 240, 4, 2)));

	DD_EXPECT(t, read_bitmap_info(bitmap_info(320, 240, 16, 0), &s));
	DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_RGB, s.video.chroma);
	DD_EXPECT_EQ_U64(t, 5, s.video.bit_depth);
	DD_EXPECT(t, read_bitmap_info(bitmap_info(320, 240, 16, 3), &s));
	DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_RGB, s.video.chroma);
	DD_EXPECT_EQ_U64(t, 0, s.video.bit_depth);

	/* Uncompressed by FourCC. */
	for (i = 0; i < sizeof raw / sizeof raw[0]; ++i)
	{
		char expected[64];
		(void)snprintf(expected, sizeof expected, "'rawvideo' '%s' video: 64x64 %s", raw[i].fourcc, raw[i].format);
		DD_EXPECT_STR(t, expected, bitmap(bitmap_info(64, 64, 16, le_fourcc(raw[i].fourcc))));
	}

	/* A FourCC no table holds keeps its name. */
	DD_EXPECT_STR(t, "'' 'ABCD' video: 64x64 ", bitmap(bitmap_info(64, 64, 24, le_fourcc("ABCD"))));
	DD_EXPECT_STR(t, "'' '0x12345678' video: 64x64 ", bitmap(bitmap_info(64, 64, 24, 0x12345678u)));

	/* Sizes past what a scan reports are unknown; a later header's larger biSize is no matter. */
	DD_EXPECT_STR(t, "'mpeg4' 'XVID' video: 0x480 yuv420", bitmap(bitmap_info(0, 480, 12, le_fourcc("XVID"))));
	DD_EXPECT_STR(t, "'mpeg4' 'XVID' video: 0x480 yuv420", bitmap(bitmap_info(-640, 480, 12, le_fourcc("XVID"))));
	DD_EXPECT_STR(t, "'mpeg4' 'XVID' video: 0x480 yuv420", bitmap(bitmap_info(65536, 480, 12, le_fourcc("XVID"))));
	DD_EXPECT_STR(t, "'mpeg4' 'XVID' video: 640x0 yuv420", bitmap(bitmap_info(640, INT32_MIN, 12, le_fourcc("XVID"))));
	DD_EXPECT_STR(t, "'mpeg4' 'XVID' video: 640x480 yuv420",
	              bitmap(bitmap_info_sized(640, 480, 12, le_fourcc("XVID"), 108)));

	/* A header smaller than BITMAPINFOHEADER, or cut short. */
	DD_EXPECT(t, !read_bitmap_info(bitmap_info_sized(640, 480, 12, le_fourcc("XVID"), 39), &untouched));
	whole = bitmap_info(640, 480, 12, le_fourcc("XVID"));
	DD_EXPECT(t, !read_bitmap_info(lft_cut(whole, 39), &untouched));
	DD_EXPECT(t, dd_string_eq(describe_stream(&untouched), sentinel_stream_text()));

	check_prefixes(t, run_bitmap_info, whole, 40, true);
	check_damage(t, run_bitmap_info, whole, 0);
	lft_end(t);
}

/* ---- Codec names
   -------------------------------------------------------------------------------------------------------- */

static void media_audio_codec_tables_name_fourccs_wave_tags_and_object_types(dd_test* t)
{
	static const struct
	{
		const char* fourcc;
		const char* codec;
	} fourccs[] = {
		{"H264", "h264"},      {"h264", "h264"},      {"avc1", "h264"},      {"AVC1", "h264"},
		{"X264", "h264"},      {"DAVC", "h264"},      {"HEVC", "hevc"},      {"H265", "hevc"},
		{"HVC1", "hevc"},      {"hvc1", "hevc"},      {"XVID", "mpeg4"},     {"xvid", "mpeg4"},
		{"DIVX", "mpeg4"},     {"DX50", "mpeg4"},     {"FMP4", "mpeg4"},     {"MP4V", "mpeg4"},
		{"3IV2", "mpeg4"},     {"DIV3", "msmpeg4v3"}, {"MP43", "msmpeg4v3"}, {"MPG3", "msmpeg4v3"},
		{"div3", "msmpeg4v3"}, {"MP42", "msmpeg4v2"}, {"MP41", "msmpeg4v1"}, {"MPG4", "msmpeg4v1"},
		{"WMV1", "wmv1"},      {"WMV2", "wmv2"},      {"WMV3", "wmv3"},      {"WVC1", "vc1"},
		{"WMVA", "vc1"},       {"MJPG", "mjpeg"},     {"AVRn", "mjpeg"},     {"AVRN", "mjpeg"},
		{"LJPG", "mjpeg"},     {"dmb1", "mjpeg"},     {"DMB1", "mjpeg"},     {"MJLS", "jpegls"},
		{"mjls", "jpegls"},    {"dvsd", "dv"},        {"dv25", "dv"},        {"dv50", "dv"},
		{"dvhd", "dv"},        {"dvsl", "dv"},        {"CDVC", "dv"},        {"mpg1", "mpeg1"},
		{"mpg2", "mpeg2"},     {"MPEG", "mpeg2"},     {"H263", "h263"},      {"U263", "h263"},
		{"I263", "h263i"},     {"VP80", "vp8"},       {"VP90", "vp9"},       {"AV01", "av1"},
		{"cvid", "cinepak"},   {"MSVC", "msvideo1"},  {"CRAM", "msvideo1"},  {"WHAM", "msvideo1"},
		{"IV31", "indeo3"},    {"IV32", "indeo3"},    {"IV41", "indeo4"},    {"IV50", "indeo5"},
		{"HFYU", "huffyuv"},   {"FFVH", "ffvhuff"},   {"FFV1", "ffv1"},      {"tscc", "tscc"},
		{"YUY2", "rawvideo"},  {"Y8  ", "rawvideo"},  {"FLV1", "flv1"},      {"VP62", "vp6"},
		{"theo", "theora"},    {"SVQ3", "svq3"},      {"RV40", "rv40"},      {"ULY2", "utvideo"},
		{"MAGY", "magicyuv"},  {"v210", "v210"},      {"rpza", "rpza"},      {"IMM5", "imm5"},
		{"IMM6", "imm6"},
	};
	static const struct
	{
		uint16_t tag;
		const char* codec;
	} tags[] = {
		{0x0001, "pcm"},    {0x0003, "pcm"},           {0x0002, "adpcm_ms"},     {0x0006, "alaw"},
		{0x0007, "mulaw"},  {0x0011, "adpcm_ima_wav"}, {0x0031, "gsm_ms"},       {0x0050, "mp2"},
		{0x0055, "mp3"},    {0x00FF, "aac"},           {0x1600, "aac"},          {0x1601, "aac"},
		{0x1610, "aac"},    {0x4143, "aac"},           {0x706D, "aac"},          {0x0160, "wmav1"},
		{0x0161, "wmav2"},  {0x0162, "wmapro"},        {0x0163, "wmalossless"},  {0x000A, "wmavoice"},
		{0x2000, "ac3"},    {0x2001, "dts"},           {0xF1AC, "flac"},         {0x674F, "vorbis"},
		{0x6750, "vorbis"}, {0x6771, "vorbis"},        {0x0057, "amr_nb"},       {0x0058, "amr_wb"},
		{0xA109, "speex"},  {0x1602, "aac_latm"},      {0x0400, "adpcm_citrix"}, {0x0401, "imc"},
		{0x0402, "iac"},
	};
	static const struct
	{
		uint8_t type;
		const char* codec;
	} types[] = {
		{0x20, "mpeg4"}, {0x21, "h264"}, {0x23, "hevc"},     {0x40, "aac"}, {0x60, "mpeg2"},  {0x65, "mpeg2"},
		{0x66, "aac"},   {0x67, "aac"},  {0x68, "aac"},      {0x69, "mp3"}, {0x6A, "mpeg1"},  {0x6B, "mp3"},
		{0x6C, "mjpeg"}, {0x6D, "png"},  {0x6E, "jpeg2000"}, {0xA3, "vc1"}, {0xA4, "dirac"},  {0xA5, "ac3"},
		{0xA6, "eac3"},  {0xA9, "dts"},  {0xAD, "opus"},     {0xB1, "vp9"}, {0xDD, "vorbis"},
	};
	size_t i;

	for (i = 0; i < sizeof fourccs / sizeof fourccs[0]; ++i)
	{
		DD_EXPECT_STR(t, fourccs[i].codec, str(lf_codec_from_fourcc(le_fourcc(fourccs[i].fourcc))));
	}

	/* BITMAPINFOHEADER's compression values, and the MPEG FourCCs written as numbers. */
	DD_EXPECT_STR(t, "rawvideo", str(lf_codec_from_fourcc(0)));
	DD_EXPECT_STR(t, "msrle", str(lf_codec_from_fourcc(1)));
	DD_EXPECT_STR(t, "rawvideo", str(lf_codec_from_fourcc(3)));
	DD_EXPECT_STR(t, "mpeg1", str(lf_codec_from_fourcc(0x10000001u)));
	DD_EXPECT_STR(t, "mpeg2", str(lf_codec_from_fourcc(0x10000002u)));
	DD_EXPECT_STR(t, "", str(lf_codec_from_fourcc(le_fourcc("ABCD"))));
	DD_EXPECT_STR(t, "", str(lf_codec_from_fourcc(0xFFFFFFFFu)));
	DD_EXPECT_STR(t, "", str(lf_codec_from_fourcc(0x20202020u)));

	for (i = 0; i < sizeof tags / sizeof tags[0]; ++i)
	{
		DD_EXPECT_STR(t, tags[i].codec, str(lf_codec_from_wave_tag(tags[i].tag)));
	}
	DD_EXPECT_STR(t, "", str(lf_codec_from_wave_tag(0x0000)));
	DD_EXPECT_STR(t, "", str(lf_codec_from_wave_tag(0xFFFE)));
	DD_EXPECT_STR(t, "", str(lf_codec_from_wave_tag(0x1234)));

	for (i = 0; i < sizeof types / sizeof types[0]; ++i)
	{
		DD_EXPECT_STR(t, types[i].codec, str(lf_codec_from_object_type(types[i].type)));
	}
	DD_EXPECT_STR(t, "", str(lf_codec_from_object_type(0x00)));
	DD_EXPECT_STR(t, "", str(lf_codec_from_object_type(0x22)));
	DD_EXPECT_STR(t, "", str(lf_codec_from_object_type(0xFF)));
}

static void media_audio_fixed_video_formats_are_known_only_where_every_stream_shares_them(dd_test* t)
{
	static const struct
	{
		const char* codec;
		const char* format;
	} fixed[] = {
		{"vp8", "yuv420"},        {"h263", "yuv420"},      {"flv1", "yuv420"},    {"mpeg1", "yuv420"},
		{"mpeg4", "yuv420"},      {"msmpeg4v3", "yuv420"}, {"wmv1", "yuv420"},    {"wmv2", "yuv420"},
		{"wmv3", "yuv420"},       {"vc1", "yuv420"},       {"cinepak", "yuv420"}, {"svq1", "yuv410"},
		{"svq3", "yuv420"},       {"indeo3", "yuv410"},    {"indeo5", "yuv410"},  {"vp6a", "yuva420"},
		{"v210", "yuv422 10bit"}, {"r210", "rgb 10bit"},
	};
	static const char* const varied[] = {"h264", "hevc",    "av1",   "vp9", "mpeg2",    "prores", "theora",
	                                     "ffv1", "huffyuv", "mjpeg", "dv",  "rawvideo", ""};
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof fixed / sizeof fixed[0]; ++i)
	{
		lf_video_header h = video_header();
		lf_video_draft v;
		memset(&v, 0, sizeof v);
		DD_EXPECT(t, lf_fixed_video_format(fixed[i].codec, &h));
		lf_apply_video_header(&h, &v);
		DD_EXPECT_STR(t, fixed[i].format, pixel_format_of(&v));
		DD_EXPECT(t, h.bit_depth >= 8);
	}

	for (i = 0; i < sizeof varied / sizeof varied[0]; ++i)
	{
		lf_video_header h = video_header();
		h.chroma = (uint32_t)LF_CHROMA_FORMAT_YUV444;
		h.bit_depth = 12;
		DD_EXPECT(t, !lf_fixed_video_format(varied[i], &h));
		DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV444, h.chroma);
		DD_EXPECT_EQ_U64(t, 12, h.bit_depth);
	}
	lft_end(t);
}

static const dd_test_case media_audio_cases[] = {
	{"media_audio_aac_configs_give_the_object_type_rate_channels_and_frame_length",
     media_audio_aac_configs_give_the_object_type_rate_channels_and_frame_length},
	{"media_audio_aac_configs_read_the_low_delay_and_usac_types",
     media_audio_aac_configs_read_the_low_delay_and_usac_types},
	{"media_audio_aac_configs_signal_sbr_and_ps_explicitly_and_backward_compatibly",
     media_audio_aac_configs_signal_sbr_and_ps_explicitly_and_backward_compatibly},
	{"media_audio_aac_configs_count_a_program_config_element_s_channels",
     media_audio_aac_configs_count_a_program_config_element_s_channels},
	{"media_audio_adts_headers_give_the_profile_rate_channels_and_frame",
     media_audio_adts_headers_give_the_profile_rate_channels_and_frame},
	{"media_audio_adts_headers_count_the_channels_of_a_program_config_element",
     media_audio_adts_headers_count_the_channels_of_a_program_config_element},
	{"media_audio_mpeg_audio_headers_name_the_version_and_layer",
     media_audio_mpeg_audio_headers_name_the_version_and_layer},
	{"media_audio_ac_3_sync_frames_give_the_rate_channels_bit_rate_and_frame_size",
     media_audio_ac_3_sync_frames_give_the_rate_channels_bit_rate_and_frame_size},
	{"media_audio_e_ac_3_sync_frames_add_the_channels_of_their_dependent_substreams",
     media_audio_e_ac_3_sync_frames_add_the_channels_of_their_dependent_substreams},
	{"media_audio_dac3_and_dec3_boxes_give_the_channels_of_their_substreams",
     media_audio_dac3_and_dec3_boxes_give_the_channels_of_their_substreams},
	{"media_audio_dts_core_headers_give_the_layout_rate_and_bit_rate_in_each_of_their_forms",
     media_audio_dts_core_headers_give_the_layout_rate_and_bit_rate_in_each_of_their_forms},
	{"media_audio_opus_heads_play_at_48_khz_with_their_channels_and_pre_skip",
     media_audio_opus_heads_play_at_48_khz_with_their_channels_and_pre_skip},
	{"media_audio_vorbis_identification_headers_give_the_rate_channels_and_nominal_bit_rate",
     media_audio_vorbis_identification_headers_give_the_rate_channels_and_nominal_bit_rate},
	{"media_audio_flac_streaminfo_gives_the_sample_format_and_length",
     media_audio_flac_streaminfo_gives_the_sample_format_and_length},
	{"media_audio_alac_configs_give_the_sample_format_with_or_without_their_box_header",
     media_audio_alac_configs_give_the_sample_format_with_or_without_their_box_header},
	{"media_audio_speex_headers_give_the_rate_channels_and_frame",
     media_audio_speex_headers_give_the_rate_channels_and_frame},
	{"media_audio_waveformatex_gives_the_codec_rate_channels_and_coded_sample_format",
     media_audio_waveformatex_gives_the_codec_rate_channels_and_coded_sample_format},
	{"media_audio_waveformatextensible_stands_for_the_format_tag_of_its_subformat",
     media_audio_waveformatextensible_stands_for_the_format_tag_of_its_subformat},
	{"media_audio_waveformatex_applies_the_audiospecificconfig_the_aac_tags_carry",
     media_audio_waveformatex_applies_the_audiospecificconfig_the_aac_tags_carry},
	{"media_audio_xmawaveformat_counts_the_channels_of_its_streams",
     media_audio_xmawaveformat_counts_the_channels_of_its_streams},
	{"media_audio_bitmapinfoheader_gives_the_codec_size_and_the_sampling_its_format_fixes",
     media_audio_bitmapinfoheader_gives_the_codec_size_and_the_sampling_its_format_fixes},
	{"media_audio_codec_tables_name_fourccs_wave_tags_and_object_types",
     media_audio_codec_tables_name_fourccs_wave_tags_and_object_types},
	{"media_audio_fixed_video_formats_are_known_only_where_every_stream_shares_them",
     media_audio_fixed_video_formats_are_known_only_where_every_stream_shares_them},
};

const dd_test_suite lf_media_audio_suite = {"media_audio", media_audio_cases,
                                            sizeof media_audio_cases / sizeof media_audio_cases[0]};
