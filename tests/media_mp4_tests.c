// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Tests of the MP4 and QuickTime media scan. Every file is built here box by box, so every field a scan
// reports is one the test put there. Each file a test sweeps is also cut short near its ends and at its boxes' edges,
// damaged after each box's header and given wrong box sizes - a few at every byte - which must never crash, read past
// the end of the file or report more than the scan read, and whose packet must be the one read_packet reads.

#include "lf_test_support.h"

#include "media_internal.h"

#include "libfiles/media.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

static dd_string str(const char* s)
{
	return dd_string_cstr(s);
}

static dd_string text_of(const lf_media_scan_result* s, dd_ref r)
{
	return lft_media_text(s, r);
}

static bool near(double a, double b)
{
	return lft_near(a, b);
}

static uint32_t load_be32(const uint8_t* p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

/* Where needle first lies in haystack; SIZE_MAX when it does not. */
static size_t find_bytes(dd_view_u8 haystack, dd_view_u8 needle)
{
	size_t i;
	for (i = 0; needle.len != 0 && i + needle.len <= haystack.len; ++i)
	{
		if (memcmp(haystack.p + i, needle.p, needle.len) == 0)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static dd_view_u8 nothing(void)
{
	return lft_zeros(0);
}

static dd_view_u8 box(const char* type, dd_view_u8 payload)
{
	return lft_iso_box(type, payload);
}

static dd_view_u8 full(const char* type, uint32_t version, uint32_t flags, dd_view_u8 payload)
{
	return lft_iso_full_box(type, version, flags, payload);
}

/* A box in the 64-bit size form. */
static dd_view_u8 large_box(const char* type, dd_view_u8 payload)
{
	return lft_cat(4, lft_be32(1), lft_lit(type, 4), lft_be64(payload.len + 16), payload);
}

/* A language as mdhd and QuickTime's text pack it. */
static uint32_t packed(const char* language)
{
	return (uint32_t)((language[0] - 0x60) << 10 | (language[1] - 0x60) << 5 | (language[2] - 0x60));
}

static dd_view_u8 ftyp_of(const char* major, const char* const* compatible, size_t count, uint32_t minor)
{
	lft_buf w = lft_builder();
	size_t i;

	lft_put(&w, lft_lit(major, 4));
	lft_put_be32(&w, minor);
	for (i = 0; i < count; ++i)
	{
		lft_put(&w, lft_lit(compatible[i], 4));
	}
	return box("ftyp", lft_buf_view(&w));
}

static dd_view_u8 ftyp(const char* major)
{
	return ftyp_of(major, NULL, 0, 0);
}

/* QuickTime's file type, with its brand as its one compatible brand. */
static dd_view_u8 qt_ftyp(void)
{
	static const char* const qt[] = {"qt  "};
	return ftyp_of("qt  ", qt, 1, 0);
}

/* A transform's a, b, c and d in 16.16 fixed point. */
typedef struct transform
{
	int32_t a;
	int32_t b;
	int32_t c;
	int32_t d;
} transform;

enum
{
	ONE = 0x10000
};

static transform matrix_of(int32_t a, int32_t b, int32_t c, int32_t d)
{
	transform m;
	m.a = a;
	m.b = b;
	m.c = c;
	m.d = d;
	return m;
}

static transform identity(void)
{
	return matrix_of(ONE, 0, 0, ONE);
}

static void put_matrix(lft_buf* w, transform m)
{
	lft_put_be32(w, (uint32_t)m.a);
	lft_put_be32(w, (uint32_t)m.b);
	lft_put_be32(w, 0);
	lft_put_be32(w, (uint32_t)m.c);
	lft_put_be32(w, (uint32_t)m.d);
	lft_put_be32(w, 0);
	lft_put_be32(w, 0);
	lft_put_be32(w, 0);
	lft_put_be32(w, 0x40000000);
}

static dd_view_u8 mvhd_of(uint32_t timescale, uint64_t duration, uint64_t created, uint32_t version, transform m)
{
	lft_buf w = lft_builder();

	if (version == 1)
	{
		lft_put_be64(&w, created);
		lft_put_zeros(&w, 8);
		lft_put_be32(&w, timescale);
		lft_put_be64(&w, duration);
	}
	else
	{
		lft_put_be32(&w, (uint32_t)created);
		lft_put_be32(&w, 0);
		lft_put_be32(&w, timescale);
		lft_put_be32(&w, (uint32_t)duration);
	}
	lft_put_be32(&w, 0x10000);
	lft_put_be16(&w, 0x100);
	lft_put_zeros(&w, 10);
	put_matrix(&w, m);
	lft_put_zeros(&w, 24);
	lft_put_be32(&w, 10);
	return full("mvhd", version, 0, lft_buf_view(&w));
}

static dd_view_u8 mvhd(uint32_t timescale, uint64_t duration)
{
	return mvhd_of(timescale, duration, 0, 0, identity());
}

static dd_view_u8 mvhd_dated(uint32_t timescale, uint64_t duration, uint64_t created)
{
	return mvhd_of(timescale, duration, created, 0, identity());
}

static dd_view_u8 tkhd(uint32_t id, uint32_t flags, uint32_t width, uint32_t height, transform m)
{
	lft_buf w = lft_builder();

	lft_put_zeros(&w, 8);
	lft_put_be32(&w, id);
	lft_put_zeros(&w, 8);
	lft_put_zeros(&w, 8);
	lft_put_be16(&w, 0);
	lft_put_be16(&w, 0);
	lft_put_be16(&w, 0x100);
	lft_put_be16(&w, 0);
	put_matrix(&w, m);
	lft_put_be32(&w, width << 16);
	lft_put_be32(&w, height << 16);
	return full("tkhd", 0, flags, lft_buf_view(&w));
}

static dd_view_u8 mdhd(uint32_t timescale, uint64_t duration, uint32_t language)
{
	lft_buf w = lft_builder();

	lft_put_zeros(&w, 8);
	lft_put_be32(&w, timescale);
	lft_put_be32(&w, (uint32_t)duration);
	lft_put_be16(&w, language);
	lft_put_be16(&w, 0);
	return full("mdhd", 0, 0, lft_buf_view(&w));
}

/* ISO ends a handler's name with a NUL; QuickTime counts it, after its component type. */
static dd_view_u8 hdlr_of(const char* handler, const char* name, bool quicktime)
{
	lft_buf w = lft_builder();

	if (quicktime)
	{
		lft_put_text(&w, "mhlr");
	}
	else
	{
		lft_put_zeros(&w, 4);
	}
	lft_put(&w, lft_lit(handler, 4));
	lft_put_zeros(&w, 12);
	if (quicktime)
	{
		lft_put_u8(&w, (uint32_t)strlen(name));
		lft_put_text(&w, name);
	}
	else
	{
		lft_put_text(&w, name);
		lft_put_u8(&w, 0);
	}
	return full("hdlr", 0, 0, lft_buf_view(&w));
}

static dd_view_u8 hdlr(const char* handler)
{
	return hdlr_of(handler, "", false);
}

/* A visual sample description, its 78 bytes of fields and then its boxes. */
static dd_view_u8 visual_of(const char* type, uint32_t width, uint32_t height, dd_view_u8 boxes, uint32_t depth,
                            dd_view_u8 colour_table)
{
	lft_buf w = lft_builder();

	lft_put_zeros(&w, 6);
	lft_put_be16(&w, 1);
	lft_put_zeros(&w, 16);
	lft_put_be16(&w, width);
	lft_put_be16(&w, height);
	lft_put_be32(&w, 0x480000);
	lft_put_be32(&w, 0x480000);
	lft_put_be32(&w, 0);
	lft_put_be16(&w, 1);
	lft_put_u8(&w, 4);
	lft_put_text(&w, "test");
	lft_put_zeros(&w, 27);
	lft_put_be16(&w, depth);
	lft_put_be16(&w, colour_table.len == 0 ? 0xFFFFu : 0);
	lft_put(&w, colour_table);
	lft_put(&w, boxes);
	return box(type, lft_buf_view(&w));
}

static dd_view_u8 visual(const char* type, uint32_t width, uint32_t height, dd_view_u8 boxes)
{
	return visual_of(type, width, height, boxes, 24, nothing());
}

/* A sound sample description: ISO's, which is QuickTime's version 0, or QuickTime's version 1 with its four more
   fields. */
static dd_view_u8 sound_of(const char* type, uint32_t channels, uint32_t sample_size, uint32_t rate, dd_view_u8 boxes,
                           uint32_t version)
{
	lft_buf w = lft_builder();

	lft_put_zeros(&w, 6);
	lft_put_be16(&w, 1);
	lft_put_be16(&w, version);
	lft_put_be16(&w, 0);
	lft_put_be32(&w, 0);
	lft_put_be16(&w, channels);
	lft_put_be16(&w, sample_size);
	lft_put_be16(&w, 0);
	lft_put_be16(&w, 0);
	lft_put_be32(&w, rate << 16);
	if (version == 1)
	{
		lft_put_be32(&w, 1024);
		lft_put_be32(&w, 1);
		lft_put_be32(&w, 2);
		lft_put_be32(&w, 2);
	}
	lft_put(&w, boxes);
	return box(type, lft_buf_view(&w));
}

static dd_view_u8 sound(const char* type, uint32_t channels, uint32_t sample_size, uint32_t rate, dd_view_u8 boxes)
{
	return sound_of(type, channels, sample_size, rate, boxes, 0);
}

/* QuickTime's version 2 sound description, with its rate as a double and LPCM's flags. */
static dd_view_u8 sound_v2(const char* type, uint32_t channels, uint32_t bits, double rate, uint32_t flags)
{
	lft_buf w = lft_builder();
	uint64_t rate_bits;

	memcpy(&rate_bits, &rate, sizeof rate_bits);
	lft_put_zeros(&w, 6);
	lft_put_be16(&w, 1);
	lft_put_be16(&w, 2);
	lft_put_be16(&w, 0);
	lft_put_be32(&w, 0);
	lft_put_be16(&w, 3);
	lft_put_be16(&w, 16);
	lft_put_be16(&w, 0xFFFE);
	lft_put_be16(&w, 0);
	lft_put_be32(&w, 0x10000);
	lft_put_be32(&w, 72);
	lft_put_be64(&w, rate_bits);
	lft_put_be32(&w, channels);
	lft_put_be32(&w, 0x7F000000);
	lft_put_be32(&w, bits);
	lft_put_be32(&w, flags);
	lft_put_be32(&w, channels * bits / 8);
	lft_put_be32(&w, 1);
	return box(type, lft_buf_view(&w));
}

static void esds_length(lft_buf* w, size_t n, bool long_lengths)
{
	if (long_lengths)
	{
		lft_put_u8(w, 0x80);
		lft_put_u8(w, 0x80);
		lft_put_u8(w, 0x80);
	}
	lft_put_u8(w, (uint32_t)n);
}

/* An esds box: an ES_Descriptor holding the decoder configuration, its lengths written in one byte or, as Apple writes
   them, in four. */
static dd_view_u8 esds_of(uint32_t object_type, uint32_t average, dd_view_u8 specific, bool long_lengths)
{
	lft_buf config = lft_builder();
	lft_buf es = lft_builder();
	lft_buf w = lft_builder();

	lft_put_u8(&config, object_type);
	lft_put_u8(&config, 0x15);
	lft_put_u8(&config, 0);
	lft_put_be16(&config, 0x1800);
	lft_put_be32(&config, average * 2);
	lft_put_be32(&config, average);
	if (specific.len != 0)
	{
		lft_put_u8(&config, 5);
		esds_length(&config, specific.len, long_lengths);
		lft_put(&config, specific);
	}

	lft_put_be16(&es, 1);
	lft_put_u8(&es, 0);
	lft_put_u8(&es, 4);
	esds_length(&es, config.len, long_lengths);
	lft_put(&es, lft_buf_view(&config));
	lft_put_u8(&es, 6);
	lft_put_u8(&es, 1);
	lft_put_u8(&es, 2);

	lft_put_u8(&w, 3);
	esds_length(&w, es.len, long_lengths);
	lft_put(&w, lft_buf_view(&es));
	return full("esds", 0, 0, lft_buf_view(&w));
}

static dd_view_u8 esds(uint32_t object_type, uint32_t average, dd_view_u8 specific)
{
	return esds_of(object_type, average, specific, false);
}

static dd_view_u8 btrt(uint32_t average)
{
	return box("btrt", lft_cat(3, lft_be32(0x10000), lft_be32(average * 2), lft_be32(average)));
}

static dd_view_u8 pasp(uint32_t h, uint32_t v)
{
	return box("pasp", lft_cat(2, lft_be32(h), lft_be32(v)));
}

static dd_view_u8 colr_nclx(uint32_t primaries, uint32_t transfer, uint32_t matrix, bool full_range)
{
	return box("colr", lft_cat(5, lft_str("nclx"), lft_be16(primaries), lft_be16(transfer), lft_be16(matrix),
	                           lft_u8s(1, full_range ? 0x80 : 0)));
}

/* The avcC of a 640 x 480 High profile x264 stream, 4:2:0 at 8 bits, whose SPS says its pixels are 4:3, as
   anamorphic.mp4 holds it. */
static dd_view_u8 avc_config(void)
{
	static const uint8_t config[] = {0x01, 0x64, 0x00, 0x16, 0xFF, 0xE1, 0x00, 0x19, 0x67, 0x64, 0x00, 0x16,
	                                 0xAC, 0xD9, 0x40, 0xA0, 0x3D, 0xB0, 0xE1, 0x00, 0x00, 0x03, 0x00, 0x01,
	                                 0x00, 0x00, 0x03, 0x00, 0x1E, 0x0F, 0x16, 0x2D, 0x96, 0x01, 0x00, 0x06,
	                                 0x68, 0xEB, 0xE3, 0xCB, 0x22, 0xC0, 0xFD, 0xF8, 0xF8, 0x00};
	return dd_view_u8_make(config, sizeof config);
}

/* AudioSpecificConfigs: AAC LC at 48 kHz in mono, and at 24 kHz in stereo, the core of an HE-AAC stream whose SBR only
   the stream itself signals. */
static dd_view_u8 aac_48k_mono(void)
{
	return lft_u8s(2, 0x11, 0x88);
}

static dd_view_u8 aac_24k_stereo(void)
{
	return lft_u8s(2, 0x13, 0x10);
}

static dd_view_u8 stsd(dd_view_u8 entry)
{
	return full("stsd", 0, 0, lft_cat(2, lft_be32(1), entry));
}

typedef struct time_run
{
	uint32_t count;
	uint32_t delta;
} time_run;

static dd_view_u8 stts(const time_run* runs, size_t count)
{
	lft_buf w = lft_builder();
	size_t i;

	lft_put_be32(&w, (uint32_t)count);
	for (i = 0; i < count; ++i)
	{
		lft_put_be32(&w, runs[i].count);
		lft_put_be32(&w, runs[i].delta);
	}
	return full("stts", 0, 0, lft_buf_view(&w));
}

/* The sample sizes, each written out, and the chunk offsets, which a scan never reads. */
static dd_view_u8 stsz(uint32_t count)
{
	lft_buf w = lft_builder();
	uint32_t i;

	lft_put_be32(&w, 0);
	lft_put_be32(&w, count);
	for (i = 0; i < count; ++i)
	{
		lft_put_be32(&w, 100 + i);
	}
	return full("stsz", 0, 0, lft_buf_view(&w));
}

static dd_view_u8 stco(uint32_t count)
{
	lft_buf w = lft_builder();
	uint32_t i;

	lft_put_be32(&w, count);
	for (i = 0; i < count; ++i)
	{
		lft_put_be32(&w, 1000 * i);
	}
	return full("stco", 0, 0, lft_buf_view(&w));
}

typedef struct track_parts
{
	uint32_t id;
	uint32_t flags;
	const char* handler;
	const char* handler_name;
	uint32_t timescale;
	uint64_t duration;
	uint32_t language;
	dd_view_u8 entry;
	/* The one run of sample times, when there is one. */
	time_run times;
	size_t time_count;
	uint32_t samples;
	transform matrix;
	uint32_t width;
	uint32_t height;
	/* Boxes the track holds before its media - tref, edts - and after it - udta, meta. */
	dd_view_u8 before;
	dd_view_u8 after;
	bool quicktime;
} track_parts;

static track_parts default_track(void)
{
	track_parts p;
	memset(&p, 0, sizeof p);
	p.id = 1;
	p.flags = 3;
	p.handler = "vide";
	p.handler_name = "VideoHandler";
	p.timescale = 1000;
	p.duration = 2000;
	p.language = packed("und");
	p.matrix = identity();
	return p;
}

static dd_view_u8 trak(track_parts p)
{
	const dd_view_u8 table = box("stbl", lft_cat(4, stsd(p.entry), stts(&p.times, p.time_count), stsz(p.samples),
	                                             stco(p.samples)));
	const dd_view_u8 header = strcmp(p.handler, "soun") == 0 ? full("smhd", 0, 0, lft_zeros(4))
	                                                         : full("vmhd", 0, 1, lft_zeros(8));
	const dd_view_u8 information = box("dinf",
	                                   full("dref", 0, 0, lft_cat(2, lft_be32(1), full("url ", 0, 1, nothing()))));
	const dd_view_u8 minf = box("minf", lft_cat(3, header, information, table));
	const dd_view_u8 mdia = box("mdia", lft_cat(3, mdhd(p.timescale, p.duration, p.language),
	                                            hdlr_of(p.handler, p.handler_name, p.quicktime), minf));
	return box("trak", lft_cat(4, tkhd(p.id, p.flags, p.width, p.height, p.matrix), p.before, mdia, p.after));
}

/* An H.264 video track of 640 x 480 at 25 frames a second, two seconds long. */
static track_parts video_track_with(dd_view_u8 entry_boxes)
{
	track_parts p = default_track();
	p.entry = visual("avc1", 640, 480, lft_cat(2, box("avcC", avc_config()), entry_boxes));
	p.timescale = 12800;
	p.duration = 25600;
	p.times.count = 50;
	p.times.delta = 512;
	p.time_count = 1;
	p.samples = 50;
	p.width = 640;
	p.height = 480;
	return p;
}

static track_parts video_track(void)
{
	return video_track_with(nothing());
}

/* An AAC track of 48 kHz mono, two seconds long. */
static track_parts audio_track(uint32_t id)
{
	track_parts p = default_track();
	p.id = id;
	p.handler = "soun";
	p.handler_name = "SoundHandler";
	p.entry = sound("mp4a", 1, 16, 48000, esds(0x40, 96000, aac_48k_mono()));
	p.timescale = 48000;
	p.duration = 96000;
	p.language = packed("eng");
	p.times.count = 94;
	p.times.delta = 1024;
	p.time_count = 1;
	p.samples = 94;
	return p;
}

/* The ilst items of iTunes metadata, and the data boxes they hold. */
static dd_view_u8 data_in(uint32_t type, dd_view_u8 value, uint32_t locale)
{
	return box("data", lft_cat(3, lft_be32(type), lft_be32(locale), value));
}

static dd_view_u8 data(uint32_t type, dd_view_u8 value)
{
	return data_in(type, value, 0);
}

static dd_view_u8 item(const char* key, dd_view_u8 values)
{
	return box(key, values);
}

static dd_view_u8 text_item(const char* key, const char* text)
{
	return item(key, data(1, lft_str(text)));
}

/* iTunes metadata as udta holds it: a full meta box with an 'mdir' handler. */
static dd_view_u8 itunes(dd_view_u8 items)
{
	return full("meta", 0, 0, lft_cat(2, hdlr("mdir"), box("ilst", items)));
}

/* QuickTime metadata as the movie holds it: a meta box that is not a full box, an 'mdta' handler, the keys, and items
   named by their keys' places. */
static dd_view_u8 keyed(const char* const* keys, const dd_view_u8* values, size_t count)
{
	lft_buf k = lft_builder();
	lft_buf items = lft_builder();
	size_t i;

	lft_put_be32(&k, (uint32_t)count);
	for (i = 0; i < count; ++i)
	{
		lft_put_be32(&k, (uint32_t)strlen(keys[i]) + 8);
		lft_put_text(&k, "mdta");
		lft_put_text(&k, keys[i]);
	}
	for (i = 0; i < count; ++i)
	{
		lft_put_be32(&items, (uint32_t)values[i].len + 8);
		lft_put_be32(&items, (uint32_t)(i + 1));
		lft_put(&items, values[i]);
	}
	return box("meta",
	           lft_cat(3, hdlr("mdta"), full("keys", 0, 0, lft_buf_view(&k)), box("ilst", lft_buf_view(&items))));
}

/* A QuickTime user data text atom: the text's length and language, then the text. */
static dd_view_u8 text_atom(const char* type, dd_view_u8 text, uint32_t language)
{
	return box(type, lft_cat(3, lft_be16((uint32_t)text.len), lft_be16(language), text));
}

/* A 3GPP asset box: a full box, a packed language and a NUL-ended string. */
static dd_view_u8 asset_in(const char* type, dd_view_u8 text, uint32_t language)
{
	return full(type, 0, 0, lft_cat(3, lft_be16(language), text, lft_zeros(1)));
}

static dd_view_u8 asset(const char* type, const char* text)
{
	return asset_in(type, lft_str(text), packed("eng"));
}

/* The Xtra box Windows writes: entries of a name and values, each value its size, a VARTYPE and data. */
typedef struct xtra_value
{
	uint32_t type;
	dd_view_u8 data;
} xtra_value;

typedef struct xtra_entry
{
	const char* name;
	const xtra_value* values;
	size_t count;
} xtra_entry;

static xtra_value xv(uint32_t type, dd_view_u8 bytes)
{
	xtra_value v;
	v.type = type;
	v.data = bytes;
	return v;
}

static xtra_entry xe(const char* name, const xtra_value* values, size_t count)
{
	xtra_entry e;
	e.name = name;
	e.values = values;
	e.count = count;
	return e;
}

static dd_view_u8 xtra(const xtra_entry* entries, size_t count)
{
	lft_buf w = lft_builder();
	size_t e;

	for (e = 0; e < count; ++e)
	{
		const size_t name = strlen(entries[e].name);
		lft_buf v = lft_builder();
		size_t i;

		for (i = 0; i < entries[e].count; ++i)
		{
			lft_put_be32(&v, (uint32_t)entries[e].values[i].data.len + 6);
			lft_put_be16(&v, entries[e].values[i].type);
			lft_put(&v, entries[e].values[i].data);
		}
		lft_put_be32(&w, (uint32_t)(12 + name + v.len));
		lft_put_be32(&w, (uint32_t)name);
		lft_put_text(&w, entries[e].name);
		lft_put_be32(&w, (uint32_t)entries[e].count);
		lft_put(&w, lft_buf_view(&v));
	}
	return box("Xtra", lft_buf_view(&w));
}

/* The text as UTF-16LE with the zero unit that ends it, which the Xtra entries count. */
static dd_view_u8 utf16z(const char* text)
{
	return lft_cat(2, lft_utf16le(text), lft_zeros(2));
}

static dd_view_u8 xmp_box(const char* packet)
{
	static const uint8_t xmp_uuid_id[] = {0xBE, 0x7A, 0xCF, 0xCB, 0x97, 0xA9, 0x42, 0xE8,
	                                      0x9C, 0x71, 0x99, 0x94, 0x91, 0xE3, 0xAF, 0xAC};
	return box("uuid", lft_cat(2, dd_view_u8_make(xmp_uuid_id, sizeof xmp_uuid_id), lft_str(packet)));
}

static dd_view_u8 media(void)
{
	return lft_fill(64, 0xAB);
}

/* An ISO file: its file type, the movie and its media, the movie first unless asked otherwise. */
static dd_view_u8 iso_file_of(dd_view_u8 moov_payload, bool moov_last, const char* brand, dd_view_u8 trailing)
{
	const char* compatible[3];
	dd_view_u8 file_type;
	dd_view_u8 movie;
	dd_view_u8 media_box;

	compatible[0] = brand;
	compatible[1] = "iso2";
	compatible[2] = "mp41";
	file_type = ftyp_of(brand, compatible, 3, 512);
	movie = box("moov", moov_payload);
	media_box = box("mdat", media());
	return moov_last ? lft_cat(5, file_type, box("free", nothing()), media_box, movie, trailing)
	                 : lft_cat(4, file_type, movie, media_box, trailing);
}

static dd_view_u8 iso_file(dd_view_u8 moov_payload)
{
	return iso_file_of(moov_payload, false, "isom", nothing());
}

/* A file built from a head, a run of zeros a read cannot tell from media, and a tail: a large file without the memory,
   counting the reads a scan makes of it. It does not move once sparse_file_init has run. */
typedef struct sparse_file
{
	dd_view_u8 head;
	uint64_t gap;
	dd_view_u8 tail;
	uint64_t reads;
	uint64_t returned;
	dd_file_reader reader;
} sparse_file;

static uint64_t sparse_size(void* ctx)
{
	const sparse_file* s = (const sparse_file*)ctx;
	return s->head.len + s->gap + s->tail.len;
}

static dd_status sparse_read_at(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	sparse_file* s = (sparse_file*)ctx;
	const uint64_t total = sparse_size(ctx);
	size_t n = 0;
	size_t i;

	s->reads += 1;
	if (offset < total)
	{
		n = total - offset < out.len ? (size_t)(total - offset) : out.len;
	}
	for (i = 0; i < n; ++i)
	{
		const uint64_t at = offset + i;
		if (at < s->head.len)
		{
			out.p[i] = s->head.p[(size_t)at];
		}
		else if (at < s->head.len + s->gap)
		{
			out.p[i] = 0;
		}
		else
		{
			out.p[i] = s->tail.p[(size_t)(at - s->head.len - s->gap)];
		}
	}
	s->returned += n;
	*got = n;
	return DD_OK;
}

static void sparse_file_init(sparse_file* s, dd_view_u8 head, uint64_t gap, dd_view_u8 tail)
{
	s->head = head;
	s->gap = gap;
	s->tail = tail;
	s->reads = 0;
	s->returned = 0;
	s->reader.size = sparse_size;
	s->reader.read_at = sparse_read_at;
	s->reader.ctx = s;
}

static const lf_media_scan_result no_scan = {0};

/* The scan of a reader, or a blank failed one when the call itself fails. */
static const lf_media_scan_result* scan_reader(dd_test* t, const dd_file_reader* source)
{
	const lf_scan_options options = lft_options(LF_SCAN_INTENT_INDEX);
	dd_pack pack = lft_pack();
	const lf_media_scan_result* out = NULL;
	return DD_EXPECT_OK(t, lf_scan_media(source, &options, lft_scratch(), &pack, &out, NULL)) && out != NULL ? out
	                                                                                                         : &no_scan;
}

/* The scan of a file held in memory. */
static const lf_media_scan_result* scan_of(dd_test* t, dd_view_u8 file, lf_scan_intent intent)
{
	return lft_media(t, file, intent);
}

static const lf_media_scan_result* scan(dd_test* t, dd_view_u8 file)
{
	return scan_of(t, file, LF_SCAN_INTENT_INDEX);
}

/* What a scan that failed may report, what one that succeeded may not, and that its packet is the one read_packet
   reads. */
static void check_consistent(dd_test* t, dd_view_u8 file, const lf_media_scan_result* s)
{
	const lf_media_stream_list streams = lf_media_scan_streams(s);
	const lf_embedded_image_list pictures = lf_media_scan_pictures(s);
	const lf_packet_result* packet;
	dd_view_u8 expected;
	size_t i;

	if (s->success == 0)
	{
		const dd_string error = text_of(s, s->error.text);
		if (error.len == 0 || streams.len != 0 || lf_media_scan_tags(s).len != 0 || s->xmp.len != 0 ||
		    pictures.len != 0 || text_of(s, s->brand).len != 0 || s->duration != 0)
		{
			(void)dd_test_failed_at(t, __FILE__, __LINE__, "a scan that failed reported more than its format");
		}
		if (dd_string_eq(error, str("read past the end of the file")))
		{
			(void)dd_test_failed_at(t, __FILE__, __LINE__, "a scan read past the end of the file");
		}
		return;
	}

	for (i = 0; i < pictures.len; ++i)
	{
		const lf_byte_range at = pictures.p[i].location;
		if (at.size == 0 || at.offset > file.len || at.size > file.len - at.offset)
		{
			(void)dd_test_failed_at(t, __FILE__, __LINE__, "a picture lies outside the file");
		}
	}
	for (i = 0; i < streams.len; ++i)
	{
		if (!isfinite(streams.p[i].duration) || streams.p[i].duration < 0 || !isfinite(streams.p[i].video.frame_rate))
		{
			(void)dd_test_failed_at(t, __FILE__, __LINE__, "a stream's time is not a number");
		}
	}
	if (!isfinite(s->duration) || s->duration < 0)
	{
		(void)dd_test_failed_at(t, __FILE__, __LINE__, "the duration is not a number");
	}

	packet = lft_read_packet(t, file);
	expected = packet != NULL && packet->readable != 0 ? dd_block_bytes(&packet->block, packet->packet) : nothing();
	if (!dd_view_u8_eq(dd_block_bytes(&s->block, s->xmp), expected))
	{
		(void)dd_test_failed_at(t, __FILE__, __LINE__, "the scan's packet is not read_packet's");
	}
}

static void check_scan(dd_test* t, dd_view_u8 file, bool inspect)
{
	const dd_arena_mark mark = dd_arena_save(lft_arena());
	const lf_media_scan_result* index = scan(t, file);

	check_consistent(t, file, index);
	if (inspect)
	{
		const lf_media_scan_result* inspected = scan_of(t, file, LF_SCAN_INTENT_INSPECT);
		if (index->success != inspected->success ||
		    lf_media_scan_streams(index).len != lf_media_scan_streams(inspected).len ||
		    lf_media_scan_tags(index).len != lf_media_scan_tags(inspected).len ||
		    !dd_string_eq(text_of(index, index->xmp), text_of(inspected, inspected->xmp)))
		{
			(void)dd_test_failed_at(t, __FILE__, __LINE__, "an inspection read the file otherwise");
		}
	}
	dd_arena_restore(lft_arena(), mark);
}

static bool printable(uint8_t c)
{
	return (c >= 0x20 && c < 0x7F) || c == 0xA9;
}

/* Whether a box header seems to lie at i: a printable type after a size that fits what follows. */
static bool box_header_at(dd_view_u8 file, size_t i)
{
	uint32_t size;

	if (i + 8 > file.len || !printable(file.p[i + 4]) || !printable(file.p[i + 5]) || !printable(file.p[i + 6]) ||
	    !printable(file.p[i + 7]))
	{
		return false;
	}
	size = load_be32(file.p + i);
	return size >= 8 && size <= file.len - i;
}

/* Marks the places from before at to after it in a set of len flags. */
static void around(uint8_t* set, size_t len, size_t at, size_t before, size_t after)
{
	size_t i;
	for (i = at > before ? at - before : 0; i <= at + after && i < len; ++i)
	{
		set[i] = 1;
	}
}

/* A file is cut short near its ends and near every box's start and end, its boxes' sizes are made wrong, and the fields
   after each box's header - versions, flags and counts - are damaged. A thorough sweep also cuts it at every byte and
   damages every byte. Each must scan without crashing, and consistently; every eighth cut is inspected too. */
static void sweep(dd_test* t, dd_view_u8 file, bool thorough)
{
	const dd_arena_mark outer = dd_arena_save(lft_arena());
	uint8_t* cuts = (uint8_t*)dd_arena_alloc(lft_arena(), file.len + 1, 1);
	uint8_t* damage = (uint8_t*)dd_arena_alloc(lft_arena(), file.len + 1, 1);
	size_t inspected = 0;
	size_t i;

	if (cuts != NULL && damage != NULL)
	{
		around(cuts, file.len, 0, 0, 64);
		around(cuts, file.len, file.len, 64, 0);
		for (i = 0; i < file.len; ++i)
		{
			if (box_header_at(file, i))
			{
				around(cuts, file.len, i, 1, 8);
				around(cuts, file.len, i + load_be32(file.p + i), 1, 1);
				around(damage, file.len, i + 8, 0, 7);
			}
		}
		if (thorough)
		{
			around(cuts, file.len, 0, 0, file.len);
			around(damage, file.len, 0, 0, file.len);
		}

		for (i = 0; i < file.len; ++i)
		{
			if (cuts[i] != 0)
			{
				check_scan(t, lft_cut(file, i), inspected++ % 8 == 0);
			}
		}
		for (i = 0; i < file.len; ++i)
		{
			if (damage[i] != 0 && file.p[i] != 0xFF)
			{
				const dd_arena_mark mark = dd_arena_save(lft_arena());
				check_scan(t, lft_with_byte(file, i, 0xFF), false);
				dd_arena_restore(lft_arena(), mark);
			}
		}
		for (i = 0; i < file.len; ++i)
		{
			if (box_header_at(file, i))
			{
				const uint32_t size = load_be32(file.p + i);
				const uint32_t wrong[] = {0, 7, 8, size - 1, size + 1, 0xFFFFFFFFu};
				size_t w;
				for (w = 0; w < sizeof wrong / sizeof wrong[0]; ++w)
				{
					const dd_arena_mark mark = dd_arena_save(lft_arena());
					const dd_slice_u8 damaged = lft_dup(file);
					lft_poke_be32(damaged, i, wrong[w]);
					check_scan(t, lft_view(damaged), false);
					dd_arena_restore(lft_arena(), mark);
				}
			}
		}
	}
	check_scan(t, file, true);
	dd_arena_restore(lft_arena(), outer);
}

/* Every file a test scans this way is swept first. */
static const lf_media_scan_result* scan_bytes(dd_test* t, dd_view_u8 file, lf_scan_intent intent, bool thorough)
{
	sweep(t, file, thorough);
	return scan_of(t, file, intent);
}

static const lf_media_scan_result* swept(dd_test* t, dd_view_u8 file)
{
	return scan_bytes(t, file, LF_SCAN_INTENT_INDEX, false);
}

static const lf_media_scan_result* swept_thoroughly(dd_test* t, dd_view_u8 file)
{
	return scan_bytes(t, file, LF_SCAN_INTENT_INDEX, true);
}

/* The first container tag with the key, or null. */
static const lf_media_tag* find_tag(const lf_media_scan_result* s, const char* key)
{
	const lf_media_tag_list tags = lf_media_scan_tags(s);
	size_t i;
	for (i = 0; i < tags.len; ++i)
	{
		if (dd_string_eq(text_of(s, tags.p[i].key), str(key)))
		{
			return &tags.p[i];
		}
	}
	return NULL;
}

static dd_string tag_value(const lf_media_scan_result* s, const char* key)
{
	const lf_media_tag* tag = find_tag(s, key);
	return tag != NULL ? text_of(s, tag->value) : str("(none)");
}

static dd_string tag_language(const lf_media_scan_result* s, const char* key)
{
	const lf_media_tag* tag = find_tag(s, key);
	return tag != NULL ? text_of(s, tag->language) : str("(none)");
}

/* Whether the values of the tags with the key are, in order, those expected. */
static bool tag_values_are(const lf_media_scan_result* s, const char* key, const char* const* expected, size_t count)
{
	const lf_media_tag_list tags = lf_media_scan_tags(s);
	size_t found = 0;
	size_t i;
	for (i = 0; i < tags.len; ++i)
	{
		if (dd_string_eq(text_of(s, tags.p[i].key), str(key)))
		{
			if (found >= count || !dd_string_eq(text_of(s, tags.p[i].value), str(expected[found])))
			{
				return false;
			}
			++found;
		}
	}
	return found == count;
}

static const lf_media_stream no_stream = {0};

/* A missing stream fails the test without ending it. */
static const lf_media_stream* stream_of(dd_test* t, const lf_media_scan_result* s, size_t i)
{
	const lf_media_stream_list streams = lf_media_scan_streams(s);
	DD_EXPECT(t, i < streams.len);
	return i < streams.len ? &streams.p[i] : &no_stream;
}

static size_t stream_count(const lf_media_scan_result* s)
{
	return lf_media_scan_streams(s).len;
}

static bool begins_with(dd_string text, const char* prefix)
{
	const size_t n = strlen(prefix);
	return text.len >= n && (n == 0 || memcmp(text.p, prefix, n) == 0);
}

/* ---- Tests
   ------------------------------------------------------------------------------------------------------------ */

static void media_mp4_reads_an_iso_movie_s_tracks(dd_test* t)
{
	/* 2011-01-01T12:13:49Z, from 1904. */
	const uint64_t created = UINT64_C(3376728829);
	const lf_media_scan_result* s;
	const lf_media_stream* v;
	const lf_media_stream* a;
	const lf_date* date;

	lft_begin(t);
	s = swept(t,
	          iso_file(lft_cat(3, mvhd_dated(1000, 2040, created),
	                           trak(video_track_with(lft_cat(3, pasp(4, 3), btrt(800000), colr_nclx(1, 1, 1, false)))),
	                           trak(audio_track(2)))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MP4, s->format);
	DD_EXPECT_STR(t, "isom", text_of(s, s->brand));
	DD_EXPECT(t, near(s->duration, 2.04));
	DD_EXPECT(t, s->complete != 0);
	DD_EXPECT_EQ_U64(t, 2, stream_count(s));

	v = stream_of(t, s, 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_VIDEO, v->kind);
	DD_EXPECT_EQ_U64(t, 1, v->id);
	DD_EXPECT_STR(t, "h264", text_of(s, v->codec));
	DD_EXPECT_STR(t, "avc1", text_of(s, v->codec_tag));
	DD_EXPECT_STR(t, "", text_of(s, v->language));
	DD_EXPECT(t, near(v->duration, 2.0));
	DD_EXPECT_EQ_U64(t, 800000, v->bit_rate);
	DD_EXPECT(t, v->is_default != 0);
	DD_EXPECT_EQ_U64(t, 640, v->video.width);
	DD_EXPECT_EQ_U64(t, 480, v->video.height);
	DD_EXPECT_EQ_U64(t, 4, v->video.pixel_aspect_width);
	DD_EXPECT_EQ_U64(t, 3, v->video.pixel_aspect_height);
	DD_EXPECT(t, near(v->video.frame_rate, 25.0));
	DD_EXPECT_EQ_I64(t, 0, v->video.rotation);
	DD_EXPECT(t, v->video.mirrored == 0);
	DD_EXPECT_EQ_U64(t, 1, v->video.color_primaries);
	DD_EXPECT_EQ_U64(t, 1, v->video.transfer);
	DD_EXPECT_EQ_U64(t, 1, v->video.matrix);
	DD_EXPECT(t, v->video.full_range == 0);

	a = stream_of(t, s, 1);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, a->kind);
	DD_EXPECT_EQ_U64(t, 2, a->id);
	DD_EXPECT_STR(t, "aac", text_of(s, a->codec));
	DD_EXPECT_STR(t, "mp4a", text_of(s, a->codec_tag));
	DD_EXPECT_STR(t, "eng", text_of(s, a->language));
	DD_EXPECT(t, near(a->duration, 2.0));
	DD_EXPECT_EQ_U64(t, 96000, a->bit_rate);
	DD_EXPECT_EQ_U64(t, 48000, a->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 1, a->audio.channels);
	DD_EXPECT_EQ_U64(t, 0, a->audio.bits_per_sample);

	date = &s->properties.created;
	DD_EXPECT_EQ_I64(t, 2011, date->year);
	DD_EXPECT_EQ_I64(t, 1, date->month);
	DD_EXPECT_EQ_I64(t, 1, date->day);
	DD_EXPECT_EQ_I64(t, 12, date->hour);
	DD_EXPECT_EQ_I64(t, 13, date->minute);
	DD_EXPECT_EQ_I64(t, 49, date->second);
	DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_UTC, date->zone);

	/* What the codec configurations say, read by the shared codec headers. */
	DD_EXPECT_STR(t, "High", text_of(s, v->video.profile));
	DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, v->video.chroma);
	DD_EXPECT_EQ_U64(t, 8, v->video.bit_depth);
	DD_EXPECT_STR(t, "LC", text_of(s, a->audio.profile));
	lft_end(t);
}

static void media_mp4_reads_what_a_codec_s_configuration_says_over_what_the_container_says(dd_test* t)
{
	track_parts video;
	track_parts audio;
	const lf_media_scan_result* s;

	lft_begin(t);
	/* The sample description's size and rate are the container's; the configuration's replace them. */
	video = video_track();
	video.entry = visual("avc1", 320, 240, box("avcC", avc_config()));
	audio = audio_track(2);
	audio.entry = sound("mp4a", 2, 16, 32000, esds_of(0x40, 0, aac_48k_mono(), true));

	s = swept(t, iso_file(lft_cat(3, mvhd(1000, 2000), trak(video), trak(audio))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 640, stream_of(t, s, 0)->video.width);
	DD_EXPECT_EQ_U64(t, 480, stream_of(t, s, 0)->video.height);
	DD_EXPECT_EQ_U64(t, 4, stream_of(t, s, 0)->video.pixel_aspect_width);
	DD_EXPECT_EQ_U64(t, 3, stream_of(t, s, 0)->video.pixel_aspect_height);
	DD_EXPECT_EQ_U64(t, 48000, stream_of(t, s, 1)->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 1, stream_of(t, s, 1)->audio.channels);
	DD_EXPECT_EQ_U64(t, 0, stream_of(t, s, 1)->bit_rate);
	lft_end(t);
}

static void media_mp4_keeps_the_sample_description_s_rate_for_aac_whose_sbr_only_its_stream_signals(dd_test* t)
{
	track_parts audio;
	const lf_media_scan_result* s;

	lft_begin(t);
	audio = audio_track(1);
	audio.entry = sound("mp4a", 2, 16, 48000, esds(0x40, 64000, aac_24k_stereo()));

	s = swept(t, iso_file(lft_cat(2, mvhd(1000, 2000), trak(audio))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 48000, stream_of(t, s, 0)->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, stream_of(t, s, 0)->audio.channels);
	DD_EXPECT_EQ_U64(t, 64000, stream_of(t, s, 0)->bit_rate);
	lft_end(t);
}

static void media_mp4_reads_quicktime_s_sound_descriptions(dd_test* t)
{
	track_parts v1;
	track_parts v2;
	const lf_media_scan_result* s;
	const lf_media_scan_result* s2;

	lft_begin(t);
	/* Version 1, its configuration in a wave box, as QuickTime writes AAC. */
	v1 = audio_track(1);
	v1.entry = sound_of("mp4a", 1, 16, 48000,
	                    box("wave", lft_cat(4, box("frma", lft_str("mp4a")), box("mp4a", lft_zeros(4)),
	                                        esds_of(0x40, 48000, aac_48k_mono(), true), lft_zeros(8))),
	                    1);
	v1.quicktime = true;
	v1.handler_name = "Apple Sound Media Handler";

	s = swept_thoroughly(t, lft_cat(4, qt_ftyp(), box("wide", nothing()), box("mdat", media()),
	                                box("moov", lft_cat(2, mvhd(600, 1200), trak(v1)))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "qt  ", text_of(s, s->brand));
	DD_EXPECT_STR(t, "aac", text_of(s, stream_of(t, s, 0)->codec));
	DD_EXPECT_EQ_U64(t, 48000, stream_of(t, s, 0)->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 1, stream_of(t, s, 0)->audio.channels);
	DD_EXPECT_EQ_U64(t, 48000, stream_of(t, s, 0)->bit_rate);
	DD_EXPECT_STR(t, "LC", text_of(s, stream_of(t, s, 0)->audio.profile));

	/* Version 2, whose rate is a double and whose channels follow it. */
	v2 = audio_track(1);
	v2.entry = sound_v2("lpcm", 6, 24, 96000.0, 4 | 8);
	s2 = swept(t, lft_cat(3, ftyp("qt  "), box("moov", lft_cat(2, mvhd(600, 1200), trak(v2))), box("mdat", media())));
	DD_EXPECT(t, s2->success != 0);
	DD_EXPECT_STR(t, "pcm", text_of(s2, stream_of(t, s2, 0)->codec));
	DD_EXPECT_STR(t, "lpcm", text_of(s2, stream_of(t, s2, 0)->codec_tag));
	DD_EXPECT_EQ_U64(t, 96000, stream_of(t, s2, 0)->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 6, stream_of(t, s2, 0)->audio.channels);
	DD_EXPECT_EQ_U64(t, 24, stream_of(t, s2, 0)->audio.bits_per_sample);
	DD_EXPECT(t, stream_of(t, s2, 0)->audio.float_samples == 0);
	lft_end(t);
}

typedef struct pcm_case
{
	dd_view_u8 entry;
	uint32_t channels;
	uint32_t bits;
	bool floating;
	/* Whether the file is swept: those whose descriptions are laid out differently. */
	bool sweep;
} pcm_case;

static pcm_case pcm(dd_view_u8 entry, uint32_t channels, uint32_t bits, bool floating, bool swept_too)
{
	pcm_case c;
	c.entry = entry;
	c.channels = channels;
	c.bits = bits;
	c.floating = floating;
	c.sweep = swept_too;
	return c;
}

static void media_mp4_reads_pcm_in_each_of_its_forms(dd_test* t)
{
	dd_view_u8 little;
	pcm_case cases[12];
	size_t i;

	lft_begin(t);
	little = box("wave", lft_cat(3, box("frma", lft_str("in24")), box("enda", lft_be16(1)), lft_zeros(4)));
	cases[0] = pcm(sound("twos", 2, 16, 44100, nothing()), 2, 16, false, false);
	cases[1] = pcm(sound("twos", 1, 8, 22050, nothing()), 1, 8, false, false);
	cases[2] = pcm(sound("sowt", 2, 16, 44100, nothing()), 2, 16, false, false);
	cases[3] = pcm(sound("NONE", 2, 16, 44100, nothing()), 2, 16, false, false);
	cases[4] = pcm(sound("raw ", 1, 8, 11025, nothing()), 1, 8, false, false);
	cases[5] = pcm(sound_of("in24", 2, 16, 48000, little, 1), 2, 24, false, true);
	cases[6] = pcm(sound("in32", 2, 16, 48000, nothing()), 2, 32, false, false);
	cases[7] = pcm(sound("fl32", 2, 16, 48000, nothing()), 2, 32, true, false);
	cases[8] = pcm(sound("fl64", 2, 16, 48000, nothing()), 2, 64, true, false);
	cases[9] = pcm(sound_v2("lpcm", 2, 32, 48000.0, 1 | 8), 2, 32, true, true);
	cases[10] = pcm(sound("ipcm", 2, 16, 48000, full("pcmC", 0, 0, lft_u8s(2, 1, 24))), 2, 24, false, true);
	cases[11] = pcm(sound("fpcm", 2, 16, 48000, full("pcmC", 0, 0, lft_u8s(2, 0, 64))), 2, 64, true, false);

	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		track_parts track = audio_track(1);
		dd_view_u8 file;
		const lf_media_scan_result* s;

		track.entry = cases[i].entry;
		file = iso_file(lft_cat(2, mvhd(1000, 2000), trak(track)));
		s = cases[i].sweep ? swept(t, file) : scan(t, file);
		DD_EXPECT(t, s->success != 0);
		if (stream_count(s) == 1)
		{
			const lf_media_stream* a = stream_of(t, s, 0);
			DD_EXPECT_STR(t, "pcm", text_of(s, a->codec));
			DD_EXPECT_EQ_U64(t, cases[i].channels, a->audio.channels);
			DD_EXPECT_EQ_U64(t, cases[i].bits, a->audio.bits_per_sample);
			DD_EXPECT(t, (a->audio.float_samples != 0) == cases[i].floating);
		}
		dd_arena_restore(lft_arena(), mark);
	}
	lft_end(t);
}

static void media_mp4_names_sound_quicktime_keeps_by_its_wave_format_tag_as_wave_does(dd_test* t)
{
	/* Four-byte sample description types, NULs and all. */
	static const char* const types[] = {"ulaw", "alaw", "ms\0\x11"};
	static const uint16_t tags[] = {7, 6, 0x11};
	track_parts track;
	const lf_media_scan_result* s;
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof tags / sizeof tags[0]; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		track = audio_track(1);
		track.entry = sound(types[i], 1, 16, 8000, nothing());
		s = scan(t, iso_file(lft_cat(2, mvhd(1000, 2000), trak(track))));
		DD_EXPECT(t, s->success != 0);
		if (stream_count(s) == 1)
		{
			DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, stream_of(t, s, 0)->kind);
			DD_EXPECT_STR(t, lf_codec_from_wave_tag(tags[i]), text_of(s, stream_of(t, s, 0)->codec));
			DD_EXPECT_EQ_U64(t, 8000, stream_of(t, s, 0)->audio.sample_rate);
		}
		dd_arena_restore(lft_arena(), mark);
	}

	/* A track whose handler names no kind is known by its description. */
	track = audio_track(1);
	track.handler = "????";
	track.entry = sound("ms\0\x55", 2, 16, 44100, nothing());
	s = scan(t, iso_file(lft_cat(2, mvhd(1000, 2000), trak(track))));
	DD_EXPECT(t, stream_count(s) == 1 && stream_of(t, s, 0)->kind == LF_MEDIA_STREAM_KIND_AUDIO);
	DD_EXPECT_STR(t, "0x6D730055", text_of(s, stream_of(t, s, 0)->codec_tag));
	lft_end(t);
}

static void media_mp4_reads_the_other_audio_configurations(dd_test* t)
{
	track_parts ac3;
	track_parts opus;
	track_parts flac;
	track_parts alac;
	track_parts high;
	dd_view_u8 info;
	const lf_media_scan_result* a;
	const lf_media_scan_result* o;
	const lf_media_scan_result* f;
	const lf_media_scan_result* l;
	const lf_media_scan_result* h;

	lft_begin(t);
	/* AC-3: 48 kHz, 3/2 with LFE, 640 kbit/s. */
	ac3 = audio_track(1);
	ac3.entry = sound("ac-3", 2, 16, 48000, box("dac3", lft_u8s(3, 0x10, 0x3E, 0x40)));

	/* Opus: two channels, a pre-skip of 312, recorded at 44.1 kHz, played at 48. */
	opus = audio_track(1);
	opus.entry = sound("Opus", 2, 16, 48000,
	                   box("dOps",
	                       lft_cat(5, lft_u8s(2, 0, 2), lft_be16(312), lft_be32(44100), lft_be16(0), lft_u8s(1, 0))));

	/* FLAC: STREAMINFO for 44.1 kHz stereo at 16 bits. */
	info = lft_cat(9, lft_be16(4096), lft_be16(4096), lft_u8s(1, 0), lft_be16(0), lft_u8s(1, 0), lft_be16(0),
	               lft_u8s(4, 0x0A, 0xC4, 0x42, 0xF0), lft_zeros(4), lft_zeros(16));
	flac = audio_track(1);
	flac.entry = sound("fLaC", 2, 16, 44100, full("dfLa", 0, 0, lft_cat(2, lft_u8s(4, 0x80, 0, 0, 34), info)));

	/* ALAC: 24 bits, stereo, 96 kHz. */
	alac = audio_track(1);
	alac.entry = sound("alac", 2, 24, 96000,
	                   full("alac", 0, 0,
	                        lft_cat(6, lft_be32(4096), lft_u8s(6, 0, 24, 40, 10, 14, 2), lft_be16(255), lft_be32(0),
	                                lft_be32(0), lft_be32(96000))));

	a = swept(t, iso_file(lft_cat(2, mvhd(1000, 2000), trak(ac3))));
	DD_EXPECT_STR(t, "ac3", text_of(a, stream_of(t, a, 0)->codec));
	DD_EXPECT_STR(t, "ac-3", text_of(a, stream_of(t, a, 0)->codec_tag));
	DD_EXPECT_EQ_U64(t, 48000, stream_of(t, a, 0)->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 6, stream_of(t, a, 0)->audio.channels);
	DD_EXPECT_EQ_U64(t, 640000, stream_of(t, a, 0)->bit_rate);

	o = swept(t, iso_file(lft_cat(2, mvhd(1000, 2000), trak(opus))));
	DD_EXPECT_STR(t, "opus", text_of(o, stream_of(t, o, 0)->codec));
	DD_EXPECT_EQ_U64(t, 48000, stream_of(t, o, 0)->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, stream_of(t, o, 0)->audio.channels);

	f = swept(t, iso_file(lft_cat(2, mvhd(1000, 2000), trak(flac))));
	DD_EXPECT_STR(t, "flac", text_of(f, stream_of(t, f, 0)->codec));
	DD_EXPECT_EQ_U64(t, 44100, stream_of(t, f, 0)->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 16, stream_of(t, f, 0)->audio.bits_per_sample);

	l = swept(t, iso_file(lft_cat(2, mvhd(1000, 2000), trak(alac))));
	DD_EXPECT_STR(t, "alac", text_of(l, stream_of(t, l, 0)->codec));
	DD_EXPECT_EQ_U64(t, 96000, stream_of(t, l, 0)->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 24, stream_of(t, l, 0)->audio.bits_per_sample);

	/* A rate too high for the sample description's 16 bits is in an srat box. */
	high = audio_track(1);
	high.entry = sound("fLaC", 2, 16, 0, full("srat", 0, 0, lft_be32(192000)));
	h = swept(t, iso_file(lft_cat(2, mvhd(1000, 2000), trak(high))));
	DD_EXPECT_EQ_U64(t, 192000, stream_of(t, h, 0)->audio.sample_rate);
	lft_end(t);
}

typedef struct turn
{
	transform matrix;
	int32_t rotation;
	bool mirrored;
} turn;

static void media_mp4_turns_and_mirrors_a_picture_as_its_matrices_say(dd_test* t)
{
	turn turns[8];
	track_parts video;
	const lf_media_scan_result* twice;
	size_t i;

	lft_begin(t);
	turns[0].matrix = matrix_of(ONE, 0, 0, ONE);
	turns[0].rotation = 0;
	turns[0].mirrored = false;
	turns[1].matrix = matrix_of(0, ONE, -ONE, 0);
	turns[1].rotation = 90;
	turns[1].mirrored = false;
	turns[2].matrix = matrix_of(-ONE, 0, 0, -ONE);
	turns[2].rotation = 180;
	turns[2].mirrored = false;
	turns[3].matrix = matrix_of(0, -ONE, ONE, 0);
	turns[3].rotation = 270;
	turns[3].mirrored = false;
	turns[4].matrix = matrix_of(-ONE, 0, 0, ONE);
	turns[4].rotation = 0;
	turns[4].mirrored = true;
	turns[5].matrix = matrix_of(0, -ONE, -ONE, 0);
	turns[5].rotation = 90;
	turns[5].mirrored = true;
	turns[6].matrix = matrix_of(ONE, 0, 0, -ONE);
	turns[6].rotation = 180;
	turns[6].mirrored = true;
	turns[7].matrix = matrix_of(0, ONE, ONE, 0);
	turns[7].rotation = 270;
	turns[7].mirrored = true;

	for (i = 0; i < sizeof turns / sizeof turns[0]; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const lf_media_scan_result* s;

		video = video_track();
		video.matrix = turns[i].matrix;
		s = scan(t, iso_file(lft_cat(2, mvhd(1000, 2000), trak(video))));
		DD_EXPECT(t, s->success != 0 && stream_count(s) == 1);
		if (stream_count(s) == 1)
		{
			DD_EXPECT_EQ_I64(t, turns[i].rotation, stream_of(t, s, 0)->video.rotation);
			DD_EXPECT(t, (stream_of(t, s, 0)->video.mirrored != 0) == turns[i].mirrored);
			/* The picture is reported before it is turned. */
			DD_EXPECT_EQ_U64(t, 640, stream_of(t, s, 0)->video.width);
		}
		dd_arena_restore(lft_arena(), mark);
	}

	/* The movie's matrix applies after the track's: a quarter turn twice is a half turn. A matrix that scales as it
	   turns turns all the same. */
	video = video_track();
	video.matrix = matrix_of(0, ONE, -ONE, 0);
	twice = swept(t, iso_file(lft_cat(2, mvhd_of(1000, 2000, 0, 0, matrix_of(0, 2 * ONE, -2 * ONE, 0)), trak(video))));
	DD_EXPECT_EQ_I64(t, 180, stream_of(t, twice, 0)->video.rotation);
	DD_EXPECT(t, stream_of(t, twice, 0)->video.mirrored == 0);
	lft_end(t);
}

typedef struct picture_case
{
	dd_view_u8 entry;
	const char* codec;
	const char* pixel_format;
	const char* profile;
} picture_case;

static picture_case picture_of(dd_view_u8 entry, const char* codec, const char* pixel_format, const char* profile)
{
	picture_case c;
	c.entry = entry;
	c.codec = codec;
	c.pixel_format = pixel_format;
	c.profile = profile;
	return c;
}

/* The pixel format a video stream names, as the library writes it into a buffer of its own. */
static dd_string pixel_format_of(const lf_video_format* format, uint8_t* name, size_t size)
{
	return dd_string_make(name, lf_video_format_pixel_format(format, dd_slice_u8_make(name, size)));
}

static void media_mp4_reads_prores_dv_and_uncompressed_pictures_from_their_sample_descriptions(dd_test* t)
{
	uint8_t name[LF_PICTURE_NAME_MAX];
	picture_case cases[16];
	dd_view_u8 palette;
	track_parts video;
	const lf_media_scan_result* s;
	const lf_media_scan_result* d;
	size_t i;

	lft_begin(t);
	palette = lft_cat(4, lft_be32(0), lft_be16(0x8000), lft_be16(1), lft_zeros(16));
	cases[0] = picture_of(visual("apch", 1920, 1080, nothing()), "prores", "yuv422 10bit", "422 HQ");
	cases[1] = picture_of(visual("apco", 1920, 1080, nothing()), "prores", "yuv422 10bit", "422 Proxy");
	cases[2] = picture_of(visual_of("ap4h", 1920, 1080, nothing(), 32, nothing()), "prores", "yuva444 12bit", "4444");
	cases[3] = picture_of(visual_of("ap4x", 1920, 1080, nothing(), 24, nothing()), "prores", "yuv444 12bit", "4444 XQ");
	cases[4] = picture_of(visual("2vuy", 720, 486, nothing()), "rawvideo", "yuv422", "");
	cases[5] = picture_of(visual("v210", 1920, 1080, nothing()), "v210", "yuv422 10bit", "");
	cases[6] = picture_of(visual_of("raw ", 320, 240, nothing(), 24, nothing()), "rawvideo", "rgb", "");
	cases[7] = picture_of(visual_of("raw ", 320, 240, nothing(), 32, nothing()), "rawvideo", "rgba", "");
	cases[8] = picture_of(visual_of("raw ", 320, 240, nothing(), 40, nothing()), "rawvideo", "gray", "");
	cases[9] = picture_of(visual_of("raw ", 320, 240, pasp(10, 11), 8, palette), "rawvideo", "", "");
	cases[10] = picture_of(visual("dvc ", 720, 480, nothing()), "dv", "yuv411", "");
	cases[11] = picture_of(visual("dvcp", 720, 576, nothing()), "dv", "yuv420", "");
	cases[12] = picture_of(visual("dvh1", 1920, 1080, nothing()), "dv", "yuv422", "");
	cases[13] = picture_of(visual("hdv2", 1440, 1080, nothing()), "mpeg2", "yuv420", "");
	cases[14] = picture_of(visual("xd5c", 1920, 1080, nothing()), "mpeg2", "yuv422", "");
	cases[15] = picture_of(visual("b64a", 1920, 1080, nothing()), "rawvideo", "rgba 16bit", "");

	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		dd_view_u8 file;

		video = video_track();
		video.entry = cases[i].entry;
		file = iso_file(lft_cat(2, mvhd(1000, 2000), trak(video)));
		/* The one with a colour table is laid out differently, and swept. */
		s = i == 9 ? swept(t, file) : scan(t, file);
		DD_EXPECT(t, s->success != 0);
		if (stream_count(s) == 1)
		{
			const lf_media_stream* v = stream_of(t, s, 0);
			DD_EXPECT_STR(t, cases[i].codec, text_of(s, v->codec));
			DD_EXPECT_STR(t, cases[i].pixel_format, pixel_format_of(&v->video, name, sizeof name));
			DD_EXPECT_STR(t, cases[i].profile, text_of(s, v->video.profile));
		}
		dd_arena_restore(lft_arena(), mark);
	}

	/* The boxes after a QuickTime colour table are read. */
	video = video_track();
	video.entry = cases[9].entry;
	s = scan(t, iso_file(lft_cat(2, mvhd(1000, 2000), trak(video))));
	DD_EXPECT_EQ_U64(t, 10, stream_of(t, s, 0)->video.pixel_aspect_width);

	/* Dolby Vision's 'dvh1' is HEVC, told from DVCPRO HD by its HEVC configuration. */
	video = video_track();
	video.entry = visual("dvh1", 1920, 1080, box("hvcC", lft_zeros(23)));
	d = scan(t, iso_file(lft_cat(2, mvhd(1000, 2000), trak(video))));
	DD_EXPECT_STR(t, "hevc", text_of(d, stream_of(t, d, 0)->codec));
	lft_end(t);
}

static void media_mp4_reads_itunes_metadata(dd_test* t)
{
	static const char* const albums[] = {"Album", "Second"};
	dd_view_u8 jpeg;
	dd_view_u8 png;
	dd_view_u8 free_form;
	dd_view_u8 items;
	dd_view_u8 file;
	const lf_media_scan_result* s;
	lf_embedded_image_list pictures;

	lft_begin(t);
	jpeg = lft_cat(2, lft_u8s(4, 0xFF, 0xD8, 0xFF, 0xE0), lft_fill(40, 0x4A));
	png = lft_cat(2, lft_u8s(4, 0x89, 'P', 'N', 'G'), lft_fill(30, 0x50));
	free_form = lft_cat(3, full("mean", 0, 0, lft_str("com.apple.iTunes")), full("name", 0, 0, lft_str("ISRC")),
	                    data(1, lft_str("USABC0901234")));
	items = lft_cat(17, text_item("\xA9nam", "Song"),
	                item("\xA9"
	                     "ART",
	                     data(2, lft_cat(6, lft_be16(0xC4), lft_be16('r'), lft_be16('t'), lft_be16('i'), lft_be16('s'),
	                                     lft_be16('t')))),
	                text_item("aART", "Band"), item("trkn", data(0, lft_u8s(8, 0, 0, 0, 3, 0, 12, 0, 0))),
	                item("disk", data(0, lft_u8s(6, 0, 0, 0, 1, 0, 2))), item("gnre", data(0, lft_u8s(2, 0, 18))),
	                item("tmpo", data(21, lft_u8s(2, 0, 120))), item("cpil", data(21, lft_u8s(1, 1))),
	                box("stik", lft_u8s(1, 9)),
	                text_item("\xA9"
	                          "day",
	                          "2009-05-04T10:20:30Z"),
	                item("\xA9"
	                     "cmt",
	                     data_in(1, lft_str("Bonjour"), packed("fra"))),
	                box("----", free_form), item("covr", lft_cat(2, data(13, jpeg), data(14, png))),
	                item("plID", data(21, lft_u8s(8, 0, 0, 0, 0, 0, 0, 1, 2))),
	                item("zzzz", data(0, lft_u8s(3, 1, 2, 3))), item("\xA9too", data(0, lft_str("Caf\x8E"))),
	                item("\xA9"
	                     "alb",
	                     lft_cat(2, data(1, lft_str("Album")), data(1, lft_str("Second")))));

	file = iso_file_of(lft_cat(3, mvhd(1000, 2000), trak(audio_track(1)), box("udta", itunes(items))), false, "M4A ",
	                   nothing());
	s = swept_thoroughly(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "M4A ", text_of(s, s->brand));

	// clang-format off
	DD_EXPECT_STR(t, "Song", tag_value(s, "\xC2\xA9nam"));
	DD_EXPECT_STR(t, "\xC3\x84rtist", tag_value(s, "\xC2\xA9" "ART"));
	DD_EXPECT_STR(t, "Band", tag_value(s, "aART"));
	DD_EXPECT_STR(t, "3/12", tag_value(s, "trkn"));
	DD_EXPECT_STR(t, "1/2", tag_value(s, "disk"));
	DD_EXPECT_STR(t, "18", tag_value(s, "gnre"));
	DD_EXPECT_STR(t, "120", tag_value(s, "tmpo"));
	DD_EXPECT_STR(t, "1", tag_value(s, "cpil"));
	DD_EXPECT_STR(t, "9", tag_value(s, "stik"));
	DD_EXPECT_STR(t, "2009-05-04T10:20:30Z", tag_value(s, "\xC2\xA9" "day"));
	DD_EXPECT_STR(t, "Bonjour", tag_value(s, "\xC2\xA9" "cmt"));
	DD_EXPECT_STR(t, "fra", tag_language(s, "\xC2\xA9" "cmt"));
	DD_EXPECT_STR(t, "", tag_language(s, "\xC2\xA9nam"));
	DD_EXPECT_STR(t, "USABC0901234", tag_value(s, "----:com.apple.iTunes:ISRC"));
	DD_EXPECT_STR(t, "258", tag_value(s, "plID"));
	DD_EXPECT_STR(t, "binary, 3 bytes", tag_value(s, "zzzz"));
	DD_EXPECT_STR(t, "Caf\xC3\xA9", tag_value(s, "\xC2\xA9too"));
	DD_EXPECT(t, tag_values_are(s, "\xC2\xA9" "alb", albums, 2));
	// clang-format on
	DD_EXPECT(t, find_tag(s, "covr") == NULL);

	/* Cover art is located, not read. */
	pictures = lf_media_scan_pictures(s);
	DD_EXPECT_EQ_U64(t, 2, pictures.len);
	if (pictures.len == 2)
	{
		DD_EXPECT_EQ_U64(t, find_bytes(file, jpeg), pictures.p[0].location.offset);
		DD_EXPECT_EQ_U64(t, jpeg.len, pictures.p[0].location.size);
		DD_EXPECT_STR(t, "image/jpeg", text_of(s, pictures.p[0].mime_type));
		DD_EXPECT_EQ_U64(t, 0, pictures.p[0].data.len);
		DD_EXPECT_EQ_I64(t, 3, pictures.p[0].type);
		DD_EXPECT_STR(t, "image/png", text_of(s, pictures.p[1].mime_type));
		DD_EXPECT_EQ_U64(t, png.len, pictures.p[1].location.size);
	}

	/* What the shared tag mapping makes of them. */
	DD_EXPECT_STR(t, "Song", text_of(s, s->properties.title));
	DD_EXPECT_STR(t, "\xC3\x84rtist", text_of(s, s->properties.artist));
	DD_EXPECT_STR(t, "Band", text_of(s, s->properties.album_artist));
	DD_EXPECT_EQ_I64(t, 3, s->properties.track);
	DD_EXPECT_EQ_I64(t, 12, s->properties.track_count);
	DD_EXPECT_EQ_I64(t, 1, s->properties.disc);
	DD_EXPECT_EQ_I64(t, 2, s->properties.disc_count);
	DD_EXPECT_EQ_I64(t, 2009, s->properties.created.year);
	lft_end(t);
}

static void media_mp4_reads_quicktime_user_data_its_languages_and_its_metadata_keys(dd_test* t)
{
	static const char* const keys[] = {"com.apple.quicktime.make",         "com.apple.quicktime.model",
	                                   "com.apple.quicktime.creationdate", "com.apple.quicktime.location.ISO6709",
	                                   "com.apple.quicktime.rating.user",  "com.apple.quicktime.artwork"};
	dd_view_u8 udta;
	dd_view_u8 values[6];
	track_parts video;
	const lf_media_scan_result* s;
	lf_embedded_image_list pictures;
	lf_media_tag_list tags;

	lft_begin(t);
	udta = box("udta", lft_cat(8, text_atom("\xA9nam", lft_str("Caf\x8E"), 1),
	                           text_atom("\xA9xyz", lft_str("+51.5142-000.0985+027.885/"), packed("eng")),
	                           text_atom("\xA9mak", lft_str("Apple"), 0),
	                           text_atom("\xA9"
	                                     "day",
	                                     lft_str("2011-03-13T15:13:49+0000"), 0x7FFF),
	                           /* A text atom too short for its length is its text alone, as 'name' often is. */
	                           box("name", lft_str("Movie")),
	                           /* A camera's binary atom is not text. */
	                           box("\xA9TSC", lft_u8s(6, 0, 2, 0, 0, 1, 0)), box("free", lft_zeros(16)), lft_zeros(4)));

	values[0] = data_in(1, lft_str("Apple"), packed("eng"));
	values[1] = data(1, lft_str("iPhone 3GS"));
	values[2] = data(1, lft_str("2011-03-13T15:13:49+0100"));
	values[3] = data(1, lft_str("+51.5142-000.0985/"));
	/* 0.75 as a big-endian float. */
	values[4] = data(23, lft_be32(0x3F400000u));
	values[5] = data(13, lft_cat(2, lft_u8s(3, 0xFF, 0xD8, 0xFF), lft_fill(20, 0x11)));

	video = video_track();
	video.quicktime = true;
	s = swept_thoroughly(t, lft_cat(4, qt_ftyp(), box("wide", nothing()), box("mdat", media()),
	                                box("moov", lft_cat(4, mvhd_dated(600, 1200, UINT64_C(3382866829)), trak(video),
	                                                    udta, keyed(keys, values, 6)))));
	DD_EXPECT(t, s->success != 0);

	DD_EXPECT_STR(t, "Caf\xC3\xA9", tag_value(s, "\xC2\xA9nam"));
	DD_EXPECT_STR(t, "fra", tag_language(s, "\xC2\xA9nam"));
	DD_EXPECT_STR(t, "+51.5142-000.0985+027.885/", tag_value(s, "\xC2\xA9xyz"));
	DD_EXPECT_STR(t, "eng", tag_language(s, "\xC2\xA9xyz"));
	DD_EXPECT_STR(t, "Apple", tag_value(s, "\xC2\xA9mak"));
	DD_EXPECT_STR(t, "eng", tag_language(s, "\xC2\xA9mak"));
	// clang-format off
	DD_EXPECT_STR(t, "", tag_language(s, "\xC2\xA9" "day"));
	// clang-format on
	DD_EXPECT_STR(t, "Movie", tag_value(s, "name"));
	DD_EXPECT(t, find_tag(s, "\xC2\xA9TSC") == NULL);

	DD_EXPECT_STR(t, "Apple", tag_value(s, "com.apple.quicktime.make"));
	DD_EXPECT_STR(t, "eng", tag_language(s, "com.apple.quicktime.make"));
	DD_EXPECT_STR(t, "iPhone 3GS", tag_value(s, "com.apple.quicktime.model"));
	DD_EXPECT_STR(t, "2011-03-13T15:13:49+0100", tag_value(s, "com.apple.quicktime.creationdate"));
	DD_EXPECT_STR(t, "0.75", tag_value(s, "com.apple.quicktime.rating.user"));
	DD_EXPECT(t, find_tag(s, "com.apple.quicktime.artwork") == NULL);
	pictures = lf_media_scan_pictures(s);
	DD_EXPECT_EQ_U64(t, 1, pictures.len);
	if (pictures.len != 0)
	{
		DD_EXPECT_STR(t, "image/jpeg", text_of(s, pictures.p[0].mime_type));
	}

	/* The tags are in file order: the user data's, then the metadata's. */
	tags = lf_media_scan_tags(s);
	DD_EXPECT(t, tags.len != 0 && dd_string_eq(text_of(s, tags.p[0].key), str("\xC2\xA9nam")));
	DD_EXPECT(t, tags.len != 0 &&
	                 dd_string_eq(text_of(s, tags.p[tags.len - 1].key), str("com.apple.quicktime.rating.user")));

	/* What the shared tag mapping makes of them: a date in its own zone replaces the movie's. */
	DD_EXPECT_STR(t, "Apple", text_of(s, s->properties.camera_make));
	DD_EXPECT_STR(t, "iPhone 3GS", text_of(s, s->properties.camera_model));
	DD_EXPECT(t, s->properties.has_location != 0);
	DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_OFFSET, s->properties.created.zone);
	DD_EXPECT_EQ_I64(t, 60, s->properties.created.offset_minutes);
	lft_end(t);
}

static void media_mp4_reads_3gpp_s_asset_boxes(dd_test* t)
{
	static const char* const keywords[] = {"beach", "dogs"};
	dd_view_u8 place;
	dd_view_u8 words;
	dd_view_u8 udta;
	const lf_media_scan_result* s;

	lft_begin(t);
	place = lft_cat(8, lft_be16(packed("eng")), lft_str("London"), lft_zeros(2), lft_be32((uint32_t)-6455),
	                lft_be32(3376035), lft_be32(1827471), lft_str("earth"), lft_zeros(2));
	words = lft_cat(5, lft_be16(packed("eng")), lft_u8s(2, 2, 5), lft_str("beach"), lft_u8s(1, 4), lft_str("dogs"));
	udta = box("udta",
	           lft_cat(10, asset("titl", "Title"),
	                   asset_in("auth",
	                            lft_cat(3, lft_u8s(2, 0xFE, 0xFF),
	                                    lft_cat(6, lft_be16('A'), lft_be16('u'), lft_be16('t'), lft_be16('h'),
	                                            lft_be16(0x00F6), lft_be16('r')),
	                                    lft_zeros(1)),
	                            packed("eng")),
	                   asset("perf", "Performer"), asset("gnre", "Jazz"),
	                   asset_in("dscp", lft_str("A description"), packed("fra")), asset("cprt", "(c) 2009"),
	                   asset_in("albm", lft_cat(2, lft_str("Album"), lft_u8s(2, 0, 7)), packed("eng")),
	                   full("yrrc", 0, 0, lft_be16(2009)), full("loci", 0, 0, place), full("kywd", 0, 0, words)));

	s = swept(t, iso_file_of(lft_cat(3, mvhd(1000, 2000), trak(audio_track(1)), udta), false, "3gp6", nothing()));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "3gp6", text_of(s, s->brand));
	DD_EXPECT_STR(t, "Title", tag_value(s, "titl"));
	DD_EXPECT_STR(t, "eng", tag_language(s, "titl"));
	DD_EXPECT_STR(t, "Auth\xC3\xB6r", tag_value(s, "auth"));
	DD_EXPECT_STR(t, "Performer", tag_value(s, "perf"));
	DD_EXPECT_STR(t, "Jazz", tag_value(s, "gnre"));
	DD_EXPECT_STR(t, "A description", tag_value(s, "dscp"));
	DD_EXPECT_STR(t, "fra", tag_language(s, "dscp"));
	DD_EXPECT_STR(t, "(c) 2009", tag_value(s, "cprt"));
	DD_EXPECT_STR(t, "Album", tag_value(s, "albm"));
	DD_EXPECT_STR(t, "2009", tag_value(s, "yrrc"));
	DD_EXPECT_STR(t, "", tag_language(s, "yrrc"));
	DD_EXPECT_STR(t, "+51.5142-000.0985+027.885/London", tag_value(s, "loci"));
	DD_EXPECT(t, tag_values_are(s, "kywd", keywords, 2));

	DD_EXPECT_STR(t, "Title", text_of(s, s->properties.title));
	DD_EXPECT_STR(t, "(c) 2009", text_of(s, s->properties.copyright));
	/* 'loci' is the place FFmpeg files as "location". */
	DD_EXPECT(t, s->properties.has_location != 0);
	if (s->properties.has_location != 0)
	{
		DD_EXPECT_NEAR(t, 51.5142, s->properties.location.latitude, 0.0001);
		DD_EXPECT_NEAR(t, -0.0985, s->properties.location.longitude, 0.0001);
	}
	lft_end(t);
}

static void media_mp4_reads_the_tags_and_rating_windows_keeps_in_the_xtra_box(dd_test* t)
{
	xtra_value rating[1];
	xtra_value category[2];
	xtra_value subtitle[1];
	xtra_value signed_value[1];
	xtra_value class_id[1];
	xtra_value flag[1];
	xtra_entry entries[6];
	dd_view_u8 whole;
	dd_view_u8 damaged;
	const lf_media_scan_result* s;
	static const char* const categories[] = {"beach", "Zurich"};

	lft_begin(t);
	rating[0] = xv(19, lft_cat(2, lft_le32(75), lft_le32(0)));
	category[0] = xv(8, utf16z("beach"));
	category[1] = xv(8, utf16z("Zurich"));
	subtitle[0] = xv(31, utf16z("Subtitle"));
	signed_value[0] = xv(3, lft_le32((uint32_t)-5));
	class_id[0] = xv(72, lft_fill(16, 0x42));
	flag[0] = xv(11, lft_u8s(2, 0xFF, 0xFF));
	entries[0] = xe("WM/SharedUserRating", rating, 1);
	entries[1] = xe("WM/Category", category, 2);
	entries[2] = xe("WM/SubTitle", subtitle, 1);
	entries[3] = xe("WM/Signed", signed_value, 1);
	entries[4] = xe("WM/MediaClassPrimaryID", class_id, 1);
	entries[5] = xe("WM/Flag", flag, 1);
	whole = xtra(entries, 6);

	/* An entry that runs past the box ends the entries, keeping those before it. */
	damaged = box("Xtra", lft_cat(5, lft_from(whole, 8), lft_be32(100), lft_be32(4), lft_str("WM/X"), lft_be32(1)));

	s = swept_thoroughly(t, iso_file(lft_cat(3, mvhd(1000, 2000), trak(video_track()), box("udta", damaged))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "75", tag_value(s, "WM/SharedUserRating"));
	DD_EXPECT(t, tag_values_are(s, "WM/Category", categories, 2));
	DD_EXPECT_STR(t, "Subtitle", tag_value(s, "WM/SubTitle"));
	DD_EXPECT_STR(t, "-5", tag_value(s, "WM/Signed"));
	DD_EXPECT_STR(t, "binary, 16 bytes", tag_value(s, "WM/MediaClassPrimaryID"));
	DD_EXPECT_STR(t, "1", tag_value(s, "WM/Flag"));
	DD_EXPECT(t, find_tag(s, "WM/X") == NULL);

	DD_EXPECT(t, s->properties.has_rating != 0 && s->properties.rating == 4);
	DD_EXPECT(t, lft_texts_are(t, &s->block, s->properties.keywords, 2, "beach", "Zurich"));
	lft_end(t);
}

/* The date a movie's header gives it. */
static lf_date date_of(dd_test* t, dd_view_u8 header)
{
	const dd_arena_mark mark = dd_arena_save(lft_arena());
	const lf_date date = scan(t, iso_file(lft_cat(2, header, trak(video_track()))))->properties.created;
	dd_arena_restore(lft_arena(), mark);
	return date;
}

static dd_view_u8 dated_udta(void)
{
	return box("udta", itunes(text_item("\xA9"
	                                    "day",
	                                    "1999-12-31")));
}

static void media_mp4_dates_a_movie_by_its_header_until_a_tag_dates_it(dd_test* t)
{
	uint32_t version;
	lf_date none;
	lf_date overflow;
	lf_date from_1970;
	const lf_media_scan_result* dated;
	const lf_media_scan_result* after;
	const lf_media_scan_result* before;

	lft_begin(t);
	/* 2011-01-01T12:13:49Z, from 1904, in both versions of the header. */
	for (version = 0; version <= 1; ++version)
	{
		const lf_date d = date_of(t, mvhd_of(1000, 2000, UINT64_C(3376728829), version, identity()));
		DD_EXPECT_EQ_I64(t, 2011, d.year);
		DD_EXPECT_EQ_I64(t, 1, d.month);
		DD_EXPECT_EQ_I64(t, 1, d.day);
		DD_EXPECT(t, d.has_time != 0);
		DD_EXPECT_EQ_I64(t, 12, d.hour);
		DD_EXPECT_EQ_I64(t, 13, d.minute);
		DD_EXPECT_EQ_I64(t, 49, d.second);
		DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_UTC, d.zone);
	}

	none = date_of(t, mvhd_dated(1000, 2000, 0));
	DD_EXPECT(t, !lf_date_valid(&none));
	overflow = date_of(t, mvhd_of(1000, 2000, UINT64_C(0x8000000000000000), 1, identity()));
	DD_EXPECT(t, !lf_date_valid(&overflow));

	/* A time before 1970 counts from 1970, as some writers count and FFmpeg reads it. */
	from_1970 = date_of(t, mvhd_dated(1000, 2000, 1300029229));
	DD_EXPECT_EQ_I64(t, 2011, from_1970.year);
	DD_EXPECT_EQ_I64(t, 3, from_1970.month);
	DD_EXPECT_EQ_I64(t, 13, from_1970.day);
	DD_EXPECT_EQ_I64(t, 15, from_1970.hour);

	/* The header's date gives the year, as a tag's date does. */
	dated = scan(t, iso_file(lft_cat(2, mvhd_dated(1000, 2000, UINT64_C(3376728829)), trak(video_track()))));
	DD_EXPECT_EQ_I64(t, 2011, dated->properties.year);

	/* A tag's date replaces the header's, wherever the tag lies. */
	after = swept(t, iso_file(
						 lft_cat(3, mvhd_dated(1000, 2000, UINT64_C(3376728829)), trak(video_track()), dated_udta())));
	DD_EXPECT_EQ_I64(t, 1999, after->properties.created.year);
	DD_EXPECT_EQ_I64(t, 12, after->properties.created.month);
	DD_EXPECT(t, after->properties.created.has_time == 0);
	DD_EXPECT_EQ_I64(t, 1999, after->properties.year);

	before = scan(t, iso_file(
						 lft_cat(3, dated_udta(), mvhd_dated(1000, 2000, UINT64_C(3376728829)), trak(video_track()))));
	DD_EXPECT_EQ_I64(t, 1999, before->properties.created.year);
	DD_EXPECT_EQ_I64(t, 1999, before->properties.year);
	lft_end(t);
}

/* A QuickTime movie of one video track whose user data holds a title and the packet. */
static dd_view_u8 quicktime_movie(dd_view_u8 movie, const char* packet)
{
	return box("moov",
	           lft_cat(2, movie,
	                   box("udta", lft_cat(2, text_atom("\xA9nam", lft_str("x"), 0), box("XMP_", lft_str(packet))))));
}

static void media_mp4_reads_the_packet_read_packet_reads(dd_test* t)
{
	static const char* const packets[] = {"<last/>",  "<before/>", "<movie/>", "<uuid/>",
	                                      "<movie/>", "<uuid/>",   "<old/>",   ""};
	dd_view_u8 movie;
	dd_view_u8 files[8];
	const lf_media_scan_result* untitled;
	size_t i;

	lft_begin(t);
	movie = lft_cat(2, mvhd(1000, 2000), trak(video_track()));
	/* An ISO file's last XMP uuid box, after the movie or before it. */
	files[0] = lft_cat(6, ftyp("isom"), box("moov", movie), box("mdat", media()), xmp_box("<first/>"),
	                   box("free", nothing()), xmp_box("<last/>"));
	files[1] = lft_cat(4, ftyp("isom"), xmp_box("<before/>"), box("moov", movie), box("mdat", media()));
	/* A QuickTime file prefers its movie's, an ISO file its uuid box; each takes the other's alone. */
	files[2] = lft_cat(4, ftyp("qt  "), quicktime_movie(movie, "<movie/>"), box("mdat", media()), xmp_box("<uuid/>"));
	files[3] = lft_cat(4, ftyp("isom"), quicktime_movie(movie, "<movie/>"), box("mdat", media()), xmp_box("<uuid/>"));
	files[4] = lft_cat(3, ftyp("isom"), quicktime_movie(movie, "<movie/>"), box("mdat", media()));
	files[5] = lft_cat(3, ftyp("qt  "), box("moov", movie), xmp_box("<uuid/>"));
	/* A file with no file type box is QuickTime. */
	files[6] = lft_cat(3, quicktime_movie(movie, "<old/>"), box("mdat", media()), xmp_box("<uuid/>"));
	/* A walk that stops at damage after the movie reads no packet, as an update would read none. */
	files[7] = lft_cat(5, ftyp("isom"), box("moov", movie), xmp_box("<lost/>"), lft_be32(1000), lft_str("mdat"));

	for (i = 0; i < sizeof files / sizeof files[0]; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		/* The layouts that differ most are swept. */
		const lf_media_scan_result* s = i == 0 || i == 2 || i == 7 ? swept(t, files[i]) : scan(t, files[i]);
		DD_EXPECT(t, s->success != 0);
		DD_EXPECT_STR(t, packets[i], text_of(s, s->xmp));
		DD_EXPECT_BYTES(t, lft_str(packets[i]), lft_packet_bytes(t, files[i]));
		dd_arena_restore(lft_arena(), mark);
	}

	untitled = scan(t, files[6]);
	DD_EXPECT_STR(t, "", text_of(untitled, untitled->brand));
	lft_end(t);
}

static void media_mp4_reads_a_movie_wherever_it_lies_and_however_its_boxes_are_sized(dd_test* t)
{
	dd_view_u8 payload;
	dd_view_u8 moov;
	dd_view_u8 files[6];
	track_parts other;
	const lf_media_scan_result* second;
	size_t i;

	lft_begin(t);
	payload = lft_cat(3, mvhd(1000, 2000), trak(video_track()), trak(audio_track(2)));
	moov = box("moov", payload);
	/* After the media, with QuickTime's wide box and free space before it. */
	files[0] = lft_cat(6, ftyp("isom"), box("wide", nothing()), box("free", lft_zeros(10)), box("skip", nothing()),
	                   box("mdat", media()), moov);
	/* Before media that runs to the end of the file. */
	files[1] = lft_cat(4, ftyp("isom"), moov, lft_cat(2, lft_be32(0), lft_str("mdat")), media());
	/* After media in a 64-bit box, and in a 64-bit box itself. */
	files[2] = lft_cat(3, ftyp("isom"), large_box("mdat", media()), moov);
	files[3] = lft_cat(3, ftyp("isom"), large_box("moov", payload), box("mdat", media()));
	/* With fewer bytes after the last box than make a box. */
	files[4] = lft_cat(4, ftyp("isom"), moov, box("mdat", media()), lft_zeros(5));
	/* With no file type, as the oldest QuickTime movies. */
	files[5] = lft_cat(2, box("mdat", media()), moov);

	for (i = 0; i < sizeof files / sizeof files[0]; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		/* The layouts that differ most are swept. */
		const lf_media_scan_result* s = i == 0 || i == 1 || i == 3 ? swept(t, files[i]) : scan(t, files[i]);
		DD_EXPECT(t, s->success != 0);
		DD_EXPECT(t, near(s->duration, 2.0));
		DD_EXPECT_EQ_U64(t, 2, stream_count(s));
		DD_EXPECT(t, s->complete != 0);
		dd_arena_restore(lft_arena(), mark);
	}

	/* A second movie box is not read, as the writer and FFmpeg read none. */
	other = video_track();
	other.id = 9;
	second = scan(t, lft_cat(3, ftyp("isom"), moov, box("moov", lft_cat(2, mvhd(1000, 5000), trak(other)))));
	DD_EXPECT(t, near(second->duration, 2.0));
	DD_EXPECT_EQ_U64(t, 2, stream_count(second));
	lft_end(t);
}

static dd_view_u8 sidx(uint32_t id, uint32_t timescale, uint32_t earliest, const uint32_t* durations, size_t count)
{
	lft_buf w = lft_builder();
	size_t i;

	lft_put_be32(&w, id);
	lft_put_be32(&w, timescale);
	lft_put_be32(&w, earliest);
	lft_put_be32(&w, 0);
	lft_put_be16(&w, 0);
	lft_put_be16(&w, (uint32_t)count);
	for (i = 0; i < count; ++i)
	{
		lft_put_be32(&w, 1000);
		lft_put_be32(&w, durations[i]);
		lft_put_be32(&w, 0x90000000u);
	}
	return full("sidx", 0, 0, lft_buf_view(&w));
}

static dd_view_u8 mvex(bool with_duration)
{
	const dd_view_u8 trex = full("trex", 0, 0,
	                             lft_cat(5, lft_be32(1), lft_be32(1), lft_be32(512), lft_be32(0), lft_be32(0)));
	return box("mvex", lft_cat(2, with_duration ? full("mehd", 0, 0, lft_be32(90000)) : nothing(), trex));
}

static dd_view_u8 fragment(void)
{
	return lft_cat(2, box("moof", full("mfhd", 0, 0, lft_be32(1))), box("mdat", media()));
}

static void media_mp4_times_a_fragmented_movie_by_mehd_else_its_segment_indexes_else_its_tracks(dd_test* t)
{
	static const uint32_t first[] = {25600, 25600};
	static const uint32_t last[] = {76800};
	track_parts empty;
	track_parts stated_track;
	const lf_media_scan_result* stated;
	const lf_media_scan_result* indexed;
	const lf_media_scan_result* tracks;
	const lf_media_scan_result* whole;

	lft_begin(t);
	/* The movie box holds no samples; its fragments do. */
	empty = video_track();
	empty.duration = 0;
	empty.time_count = 0;
	empty.samples = 0;

	stated = swept(t, lft_cat(4, ftyp("iso6"), box("moov", lft_cat(3, mvhd(1000, 0), trak(empty), mvex(true))),
	                          fragment(), fragment()));
	DD_EXPECT(t, stated->success != 0);
	DD_EXPECT(t, near(stated->duration, 90.0));
	DD_EXPECT(t, near(stream_of(t, stated, 0)->duration, 0.0));
	/* Without samples to count, the frame rate is the default duration's. */
	DD_EXPECT(t, near(stream_of(t, stated, 0)->video.frame_rate, 25.0));

	indexed = swept(t, lft_cat(6, ftyp("iso6"), box("moov", lft_cat(3, mvhd(1000, 0), trak(empty), mvex(false))),
	                           sidx(1, 12800, 0, first, 2), fragment(), sidx(1, 12800, 51200, last, 1), fragment()));
	DD_EXPECT(t, indexed->success != 0);
	DD_EXPECT(t, near(indexed->duration, 10.0));
	DD_EXPECT(t, near(stream_of(t, indexed, 0)->duration, 10.0));

	/* Neither: the movie lasts as long as its longest track says. */
	stated_track = empty;
	stated_track.duration = 38400;
	tracks = scan(t, lft_cat(3, ftyp("iso6"),
	                         box("moov", lft_cat(3, mvhd(1000, 1000), trak(stated_track), mvex(false))), fragment()));
	DD_EXPECT(t, near(tracks->duration, 3.0));

	/* A movie that may have fragments but has none is timed by its header. */
	whole = scan(t, lft_cat(3, ftyp("isom"), box("moov", lft_cat(3, mvhd(1000, 3000), trak(video_track()), mvex(true))),
	                        box("mdat", media())));
	DD_EXPECT(t, near(whole->duration, 3.0));
	lft_end(t);
}

static void media_mp4_knows_chapter_tracks_track_names_and_roles(dd_test* t)
{
	static const char role[] = "urn:mpeg:dash:role:2011\0commentary";
	track_parts video;
	track_parts audio;
	track_parts chapters;
	track_parts subtitles;
	const lf_media_scan_result* s;

	lft_begin(t);
	video = video_track();
	video.before = box("tref", box("chap", lft_be32(3)));

	audio = audio_track(2);
	audio.flags = 2;
	audio.after = box("udta", lft_cat(2, box("name", lft_str("Stereo")),
	                                  full("kind", 0, 0, lft_cat(2, lft_lit(role, sizeof role - 1), lft_zeros(1)))));

	chapters = default_track();
	chapters.id = 3;
	chapters.flags = 0;
	chapters.handler = "text";
	chapters.handler_name = "SubtitleHandler";
	chapters.entry = box("text", lft_zeros(60));
	chapters.language = packed("eng");

	subtitles = chapters;
	subtitles.id = 4;
	subtitles.flags = 1;
	subtitles.entry = box("tx3g", lft_zeros(38));
	subtitles.after = box("udta", text_atom("\xA9nam", lft_str("English"), packed("eng")));

	s = swept(t, iso_file(lft_cat(5, mvhd(1000, 2000), trak(video), trak(audio), trak(chapters), trak(subtitles))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 4, stream_count(s));
	if (stream_count(s) == 4)
	{
		const lf_media_tag_list stereo_tags = lf_block_media_tags(&s->block, stream_of(t, s, 1)->tags);

		DD_EXPECT_STR(t, "Stereo", text_of(s, stream_of(t, s, 1)->title));
		DD_EXPECT(t, stream_of(t, s, 1)->commentary != 0);
		DD_EXPECT(t, stream_of(t, s, 1)->is_default == 0);
		DD_EXPECT(t, stereo_tags.len == 1 && dd_string_eq(text_of(s, stereo_tags.p[0].key), str("name")) &&
		                 dd_string_eq(text_of(s, stereo_tags.p[0].value), str("Stereo")));

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_DATA, stream_of(t, s, 2)->kind);
		DD_EXPECT_STR(t, "mov_text", text_of(s, stream_of(t, s, 2)->codec));
		DD_EXPECT_STR(t, "text", text_of(s, stream_of(t, s, 2)->codec_tag));
		DD_EXPECT_STR(t, "eng", text_of(s, stream_of(t, s, 2)->language));
		DD_EXPECT(t, stream_of(t, s, 2)->is_default == 0);

		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_SUBTITLE, stream_of(t, s, 3)->kind);
		DD_EXPECT_STR(t, "mov_text", text_of(s, stream_of(t, s, 3)->codec));
		DD_EXPECT_STR(t, "English", text_of(s, stream_of(t, s, 3)->title));
		DD_EXPECT(t, stream_of(t, s, 3)->is_default != 0);

		/* The tracks' tags are their own, not the file's. */
		DD_EXPECT_EQ_U64(t, 0, lf_media_scan_tags(s).len);
		DD_EXPECT_EQ_U64(t, 0, s->properties.title.len);
	}
	lft_end(t);
}

static void media_mp4_reads_a_compressed_movie(dd_test* t)
{
	dd_view_u8 inner;
	dd_view_u8 compressed;
	const lf_media_scan_result* s;

	lft_begin(t);
	inner = box("moov",
	            lft_cat(3, mvhd_dated(1000, 2000, UINT64_C(3376728829)), trak(video_track()),
	                    box("udta", itunes(lft_cat(2, text_item("\xA9nam", "Packed"),
	                                               item("covr", data(13, lft_cat(2, lft_u8s(3, 0xFF, 0xD8, 0xFF),
	                                                                             lft_fill(20, 0x11)))))))));
	compressed = box("cmov",
	                 lft_cat(2, box("dcom", lft_str("zlib")),
	                         box("cmvd", lft_cat(2, lft_be32((uint32_t)inner.len), lft_zlib_stored_block(inner)))));

	s = swept(t, lft_cat(3, ftyp("qt  "), box("moov", compressed), box("mdat", media())));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, near(s->duration, 2.0));
	DD_EXPECT_EQ_U64(t, 1, stream_count(s));
	if (stream_count(s) != 0)
	{
		DD_EXPECT_STR(t, "h264", text_of(s, stream_of(t, s, 0)->codec));
	}
	DD_EXPECT_STR(t, "Packed", tag_value(s, "\xC2\xA9nam"));
	DD_EXPECT_EQ_I64(t, 2011, s->properties.created.year);
	/* Its cover art lies in no place in the file. */
	DD_EXPECT_EQ_U64(t, 0, lf_media_scan_pictures(s).len);
	lft_end(t);
}

static void media_mp4_reads_the_format_an_encrypted_sample_description_stands_for(dd_test* t)
{
	track_parts video;
	track_parts audio;
	const lf_media_scan_result* s;

	lft_begin(t);
	video = video_track();
	video.entry = visual("encv", 640, 480,
	                     lft_cat(2, box("avcC", avc_config()),
	                             box("sinf",
	                                 lft_cat(2, box("frma", lft_str("avc1")),
	                                         full("schm", 0, 0, lft_cat(2, lft_str("cenc"), lft_be32(0x10000)))))));
	audio = audio_track(2);
	audio.entry = sound("enca", 1, 16, 48000,
	                    lft_cat(2, esds(0x40, 96000, aac_48k_mono()), box("sinf", box("frma", lft_str("mp4a")))));

	s = swept(t, iso_file(lft_cat(3, mvhd(1000, 2000), trak(video), trak(audio))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "h264", text_of(s, stream_of(t, s, 0)->codec));
	DD_EXPECT_STR(t, "encv", text_of(s, stream_of(t, s, 0)->codec_tag));
	DD_EXPECT_STR(t, "aac", text_of(s, stream_of(t, s, 1)->codec));
	DD_EXPECT_STR(t, "enca", text_of(s, stream_of(t, s, 1)->codec_tag));
	lft_end(t);
}

static dd_view_u8 media_header(uint64_t size)
{
	return lft_cat(3, lft_be32(1), lft_str("mdat"), lft_be64(size));
}

static void media_mp4_reads_a_few_blocks_however_large_its_media(dd_test* t)
{
	const uint64_t gap = UINT64_C(6) * 1024 * 1024 * 1024;
	dd_view_u8 moov;
	sparse_file after;
	sparse_file before;
	const lf_media_scan_result* s1;
	const lf_media_scan_result* s2;

	lft_begin(t);
	moov = box("moov", lft_cat(3, mvhd(1000, 2000), trak(video_track()), trak(audio_track(2))));

	/* Six gigabytes of media before the movie, and the packet after it. */
	sparse_file_init(&after, lft_cat(2, ftyp("isom"), media_header(16 + gap)), gap,
	                 lft_cat(2, moov, xmp_box("<after/>")));
	s1 = scan_reader(t, &after.reader);
	DD_EXPECT(t, s1->success != 0);
	DD_EXPECT_EQ_U64(t, 2, stream_count(s1));
	DD_EXPECT_STR(t, "<after/>", text_of(s1, s1->xmp));
	DD_EXPECT(t, after.reads <= 2);

	/* The movie first, then the media, then a packet appended at the end. */
	sparse_file_init(&before, lft_cat(3, ftyp("isom"), moov, media_header(16 + gap)), gap, xmp_box("<appended/>"));
	s2 = scan_reader(t, &before.reader);
	DD_EXPECT(t, s2->success != 0);
	DD_EXPECT_EQ_U64(t, 2, stream_count(s2));
	DD_EXPECT_STR(t, "<appended/>", text_of(s2, s2->xmp));
	DD_EXPECT(t, before.reads <= 2);
	lft_end(t);
}

static void media_mp4_reads_the_counts_of_sample_tables_but_never_their_entries(dd_test* t)
{
	track_parts video;
	dd_view_u8 file;
	lft_counting_file source;
	const lf_media_scan_result* s;

	lft_begin(t);
	/* A long track's sample sizes and chunk offsets: 400 KB each. */
	video = video_track();
	video.samples = 100000;
	video.times.count = 100000;
	video.times.delta = 512;
	video.duration = UINT64_C(100000) * 512;

	file = iso_file(lft_cat(4, mvhd(1000, 4000000), trak(video), trak(audio_track(2)),
	                        box("udta", itunes(text_item("\xA9nam", "Long")))));
	lft_counting_file_init(&source, file);
	s = scan_reader(t, &source.reader);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 2, stream_count(s));
	DD_EXPECT(t, near(stream_of(t, s, 0)->video.frame_rate, 25.0));
	DD_EXPECT_STR(t, "Long", tag_value(s, "\xC2\xA9nam"));
	DD_EXPECT(t, source.reads <= 6);
	DD_EXPECT(t, source.returned < file.len / 2);
	lft_end(t);
}

/* The structure row of the key, or null. */
static const lf_structure_row* structure_row(const lf_media_scan_result* s, const char* key)
{
	const lf_structure_row_list rows = lf_media_scan_structure(s);
	size_t i;
	for (i = 0; i < rows.len; ++i)
	{
		if (dd_string_eq(text_of(s, rows.p[i].key), str(key)))
		{
			return &rows.p[i];
		}
	}
	return NULL;
}

/* Whether the row of the key is there and its value begins with the text. */
static bool row_begins(const lf_media_scan_result* s, const char* key, const char* text)
{
	const lf_structure_row* row = structure_row(s, key);
	return row != NULL && begins_with(text_of(s, row->value), text);
}

static bool row_is(const lf_media_scan_result* s, const char* key, const char* text)
{
	const lf_structure_row* row = structure_row(s, key);
	return row != NULL && dd_string_eq(text_of(s, row->value), str(text));
}

static void media_mp4_describes_its_boxes_and_tracks_when_asked(dd_test* t)
{
	dd_view_u8 file;
	const lf_media_scan_result* s;

	lft_begin(t);
	file = iso_file_of(lft_cat(3, mvhd(1000, 2000), trak(video_track()), trak(audio_track(2))), true, "isom",
	                   xmp_box("<x/>"));
	s = scan_bytes(t, file, LF_SCAN_INTENT_INSPECT, false);
	DD_EXPECT(t, s->success != 0);

	DD_EXPECT(t, structure_row(s, "Summary (7)") != NULL);
	DD_EXPECT(t, structure_row(s, "Boxes (5)") != NULL);
	DD_EXPECT(t, structure_row(s, "Tracks (2)") != NULL);
	DD_EXPECT(t, row_is(s, "Major brand", "isom"));
	DD_EXPECT(t, row_is(s, "Compatible brands", "isom, iso2, mp41"));
	DD_EXPECT(t, row_begins(s, "moov", "movie, offset "));
	DD_EXPECT(t, row_begins(s, "uuid", "XMP packet, "));
	DD_EXPECT(t, row_begins(s, "Track 1", "vide handler \"VideoHandler\", sample description avc1"));
	DD_EXPECT(t, row_begins(s, "Track 2", "soun handler \"SoundHandler\", sample description mp4a"));

	DD_EXPECT_EQ_U64(t, 0, lf_media_scan_structure(scan(t, file)).len);
	lft_end(t);
}

static void media_mp4_refuses_a_file_without_a_movie_it_can_read(dd_test* t)
{
	dd_view_u8 movie;
	dd_view_u8 whole;
	const lf_media_scan_result* none;
	const lf_media_scan_result* cut;
	const lf_media_scan_result* short_movie;
	const lf_media_scan_result* damaged;

	lft_begin(t);
	movie = box("moov", lft_cat(2, mvhd(1000, 2000), trak(video_track())));

	none = scan(t, lft_cat(3, ftyp("isom"), box("mdat", media()), box("free", lft_zeros(8))));
	DD_EXPECT(t, none->success == 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_MP4, none->format);
	DD_EXPECT_STR(t, "the MP4 has no movie box", text_of(none, none->error.text));

	/* Media that runs past the end of the file before the movie is met. */
	cut = scan(t, lft_cat(4, ftyp("isom"), lft_be32(5000), lft_str("mdat"), movie));
	DD_EXPECT(t, cut->success == 0);
	DD_EXPECT(t, text_of(cut, cut->error.text).len != 0);

	/* A movie that runs past the end of the file. */
	whole = lft_cat(3, ftyp("isom"), box("mdat", media()), movie);
	short_movie = scan(t, lft_cut(whole, whole.len - 1));
	DD_EXPECT(t, short_movie->success == 0);

	/* A movie whose boxes are damaged has no tracks to report, but the file is still a movie. */
	damaged = swept(t, lft_cat(3, ftyp("isom"), box("moov", lft_fill(24, 0xFF)), box("mdat", media())));
	DD_EXPECT(t, damaged->success != 0);
	DD_EXPECT_EQ_U64(t, 0, stream_count(damaged));
	DD_EXPECT(t, damaged->complete == 0);
	lft_end(t);
}

static void media_mp4_names_languages_in_iso_639_2_whatever_code_the_file_uses(dd_test* t)
{
	static const char* const names[] = {"deu", "deu", "eng", "jpn", "", "", "", ""};
	uint32_t codes[8];
	lft_buf tracks;
	lf_media_stream_list streams;
	const lf_media_scan_result* s;
	size_t i;

	lft_begin(t);
	codes[0] = packed("deu");
	codes[1] = 2;
	codes[2] = 0;
	codes[3] = 11;
	codes[4] = 0x7FFF;
	codes[5] = packed("und");
	codes[6] = 0x7C00;
	codes[7] = 200;

	tracks = lft_builder();
	for (i = 0; i < sizeof codes / sizeof codes[0]; ++i)
	{
		track_parts track = audio_track((uint32_t)(i + 1));
		track.language = codes[i];
		lft_put(&tracks, trak(track));
	}

	s = scan(t, iso_file(lft_cat(2, mvhd(1000, 2000), lft_buf_view(&tracks))));
	streams = lf_media_scan_streams(s);
	DD_EXPECT_EQ_U64(t, sizeof codes / sizeof codes[0], streams.len);
	for (i = 0; i < streams.len && i < sizeof codes / sizeof codes[0]; ++i)
	{
		DD_EXPECT_STR(t, names[i], text_of(s, streams.p[i].language));
	}
	lft_end(t);
}

static void media_mp4_reads_boxes_as_the_writer_does_which_refuses_one_smaller_than_its_64_bit_header(dd_test* t)
{
	dd_view_u8 file;
	const lf_packet_result* packet;
	lf_metadata_update update;
	lf_write_plan plan;
	const lf_media_scan_result* s;

	lft_begin(t);
	/* The movie's user data holds a box whose 64-bit size, 8, is less than its own sixteen-byte header. */
	file = lft_cat(3, ftyp("qt  "),
	               box("moov",
	                   lft_cat(3, mvhd(1000, 2000), trak(video_track()),
	                           box("udta", lft_cat(4, lft_be32(1), lft_str("XMP_"), lft_be32(0), lft_be32(8))))),
	               box("mdat", media()));

	packet = lft_read_packet(t, file);
	DD_EXPECT(t, packet != NULL && packet->readable == 0);

	memset(&update, 0, sizeof update);
	update.legacy.has_rating = true;
	update.legacy.rating = 3;
	memset(&plan, 0, sizeof plan);
	(void)lf_plan_update(lft_reader(file), &update, lft_alloc(), lft_scratch(), lft_arena(), &plan, NULL);
	DD_EXPECT(t, !lf_write_plan_ok(&plan));

	s = swept(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 0, s->xmp.len);
	DD_EXPECT_EQ_U64(t, 1, stream_count(s));
	lft_end(t);
}

static const dd_test_case media_mp4_cases[] = {
	{"media_mp4_reads_an_iso_movie_s_tracks", media_mp4_reads_an_iso_movie_s_tracks},
	{"media_mp4_reads_what_a_codec_s_configuration_says_over_what_the_container_says",
     media_mp4_reads_what_a_codec_s_configuration_says_over_what_the_container_says},
	{"media_mp4_keeps_the_sample_description_s_rate_for_aac_whose_sbr_only_its_stream_signals",
     media_mp4_keeps_the_sample_description_s_rate_for_aac_whose_sbr_only_its_stream_signals},
	{"media_mp4_reads_quicktime_s_sound_descriptions", media_mp4_reads_quicktime_s_sound_descriptions},
	{"media_mp4_reads_pcm_in_each_of_its_forms", media_mp4_reads_pcm_in_each_of_its_forms},
	{"media_mp4_names_sound_quicktime_keeps_by_its_wave_format_tag_as_wave_does",
     media_mp4_names_sound_quicktime_keeps_by_its_wave_format_tag_as_wave_does},
	{"media_mp4_reads_the_other_audio_configurations", media_mp4_reads_the_other_audio_configurations},
	{"media_mp4_turns_and_mirrors_a_picture_as_its_matrices_say",
     media_mp4_turns_and_mirrors_a_picture_as_its_matrices_say},
	{"media_mp4_reads_prores_dv_and_uncompressed_pictures_from_their_sample_descriptions",
     media_mp4_reads_prores_dv_and_uncompressed_pictures_from_their_sample_descriptions},
	{"media_mp4_reads_itunes_metadata", media_mp4_reads_itunes_metadata},
	{"media_mp4_reads_quicktime_user_data_its_languages_and_its_metadata_keys",
     media_mp4_reads_quicktime_user_data_its_languages_and_its_metadata_keys},
	{"media_mp4_reads_3gpp_s_asset_boxes", media_mp4_reads_3gpp_s_asset_boxes},
	{"media_mp4_reads_the_tags_and_rating_windows_keeps_in_the_xtra_box",
     media_mp4_reads_the_tags_and_rating_windows_keeps_in_the_xtra_box},
	{"media_mp4_dates_a_movie_by_its_header_until_a_tag_dates_it",
     media_mp4_dates_a_movie_by_its_header_until_a_tag_dates_it},
	{"media_mp4_reads_the_packet_read_packet_reads", media_mp4_reads_the_packet_read_packet_reads},
	{"media_mp4_reads_a_movie_wherever_it_lies_and_however_its_boxes_are_sized",
     media_mp4_reads_a_movie_wherever_it_lies_and_however_its_boxes_are_sized},
	{"media_mp4_times_a_fragmented_movie_by_mehd_else_its_segment_indexes_else_its_tracks",
     media_mp4_times_a_fragmented_movie_by_mehd_else_its_segment_indexes_else_its_tracks},
	{"media_mp4_knows_chapter_tracks_track_names_and_roles", media_mp4_knows_chapter_tracks_track_names_and_roles},
	{"media_mp4_reads_a_compressed_movie", media_mp4_reads_a_compressed_movie},
	{"media_mp4_reads_the_format_an_encrypted_sample_description_stands_for",
     media_mp4_reads_the_format_an_encrypted_sample_description_stands_for},
	{"media_mp4_reads_a_few_blocks_however_large_its_media", media_mp4_reads_a_few_blocks_however_large_its_media},
	{"media_mp4_reads_the_counts_of_sample_tables_but_never_their_entries",
     media_mp4_reads_the_counts_of_sample_tables_but_never_their_entries},
	{"media_mp4_describes_its_boxes_and_tracks_when_asked", media_mp4_describes_its_boxes_and_tracks_when_asked},
	{"media_mp4_refuses_a_file_without_a_movie_it_can_read", media_mp4_refuses_a_file_without_a_movie_it_can_read},
	{"media_mp4_names_languages_in_iso_639_2_whatever_code_the_file_uses",
     media_mp4_names_languages_in_iso_639_2_whatever_code_the_file_uses},
	{"media_mp4_reads_boxes_as_the_writer_does_which_refuses_one_smaller_than_its_64_bit_header",
     media_mp4_reads_boxes_as_the_writer_does_which_refuses_one_smaller_than_its_64_bit_header},
};

const dd_test_suite lf_media_mp4_suite = {"media_mp4", media_mp4_cases,
                                          sizeof media_mp4_cases / sizeof media_mp4_cases[0]};
