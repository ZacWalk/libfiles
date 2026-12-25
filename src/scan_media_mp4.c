// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Scanning ISO base media and QuickTime files: MP4, MOV, M4A, M4V, 3GP and 3G2. A scan walks the
// top-level boxes by their headers and reads the movie box: each track's header, media header, handler
// and first sample description with the codec configuration it holds, the counts of its sample tables
// but never their entries, and the movie's user data and metadata - QuickTime's text atoms, 3GPP's
// asset boxes, the iTunes and QuickTime metadata lists, and the Xtra box Windows writes. The media is
// never read, and cover art is located rather than read. The boxes are read through mp4_internal.h as
// the writer reads them, so the XMP packet a scan returns is the one read_packet returns.

#include "bmff_internal.h"
#include "media_internal.h"
#include "mp4_internal.h"
#include "scan_internal.h"
#include "text_internal.h"
#include "zlib_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The box types the scan reads, as FourCCs. */
enum
{
	LF_MP4_TRAK = 0x7472616Bu, /* trak */
	LF_MP4_TKHD = 0x746B6864u, /* tkhd */
	LF_MP4_MDIA = 0x6D646961u, /* mdia */
	LF_MP4_MDHD = 0x6D646864u, /* mdhd */
	LF_MP4_HDLR = 0x68646C72u, /* hdlr */
	LF_MP4_MINF = 0x6D696E66u, /* minf */
	LF_MP4_STBL = 0x7374626Cu, /* stbl */
	LF_MP4_STSD = 0x73747364u, /* stsd */
	LF_MP4_STTS = 0x73747473u, /* stts */
	LF_MP4_STSZ = 0x7374737Au, /* stsz */
	LF_MP4_STZ2 = 0x73747A32u, /* stz2 */
	LF_MP4_TREF = 0x74726566u, /* tref */
	LF_MP4_CHAP = 0x63686170u, /* chap */
	LF_MP4_META = 0x6D657461u, /* meta */
	LF_MP4_KEYS = 0x6B657973u, /* keys */
	LF_MP4_ILST = 0x696C7374u, /* ilst */
	LF_MP4_DATA = 0x64617461u, /* data */
	LF_MP4_MEAN = 0x6D65616Eu, /* mean */
	LF_MP4_NAME = 0x6E616D65u, /* name */
	LF_MP4_KIND = 0x6B696E64u, /* kind */
	LF_MP4_MVEX = 0x6D766578u, /* mvex */
	LF_MP4_MEHD = 0x6D656864u, /* mehd */
	LF_MP4_TREX = 0x74726578u, /* trex */
	LF_MP4_MOOF = 0x6D6F6F66u, /* moof */
	LF_MP4_SIDX = 0x73696478u, /* sidx */
	LF_MP4_CMOV = 0x636D6F76u, /* cmov */
	LF_MP4_DCOM = 0x64636F6Du, /* dcom */
	LF_MP4_CMVD = 0x636D7664u, /* cmvd */
	LF_MP4_ESDS = 0x65736473u, /* esds */
	LF_MP4_WAVE = 0x77617665u, /* wave */
	LF_MP4_SINF = 0x73696E66u, /* sinf */
	LF_MP4_FRMA = 0x66726D61u, /* frma */
	LF_MP4_AVCC = 0x61766343u, /* avcC */
	LF_MP4_HVCC = 0x68766343u, /* hvcC */
	LF_MP4_AV1C = 0x61763143u, /* av1C */
	LF_MP4_VPCC = 0x76706343u, /* vpcC */
	LF_MP4_D263 = 0x64323633u, /* d263 */
	LF_MP4_COLR = 0x636F6C72u, /* colr */
	LF_MP4_PASP = 0x70617370u, /* pasp */
	LF_MP4_BTRT = 0x62747274u, /* btrt */
	LF_MP4_FIEL = 0x6669656Cu, /* fiel */
	LF_MP4_DAC3 = 0x64616333u, /* dac3 */
	LF_MP4_DEC3 = 0x64656333u, /* dec3 */
	LF_MP4_DOPS = 0x644F7073u, /* dOps */
	LF_MP4_DFLA = 0x64664C61u, /* dfLa */
	LF_MP4_ALAC = 0x616C6163u, /* alac */
	LF_MP4_PCMC = 0x70636D43u, /* pcmC */
	LF_MP4_SRAT = 0x73726174u  /* srat */
};

/* 3GPP's asset boxes. */
enum
{
	LF_MP4_GPP_TITL = 0x7469746Cu, /* titl */
	LF_MP4_GPP_AUTH = 0x61757468u, /* auth */
	LF_MP4_GPP_PERF = 0x70657266u, /* perf */
	LF_MP4_GPP_GNRE = 0x676E7265u, /* gnre */
	LF_MP4_GPP_DSCP = 0x64736370u, /* dscp */
	LF_MP4_GPP_ALBM = 0x616C626Du, /* albm */
	LF_MP4_GPP_YRRC = 0x79727263u, /* yrrc */
	LF_MP4_GPP_LOCI = 0x6C6F6369u, /* loci */
	LF_MP4_GPP_KYWD = 0x6B797764u  /* kywd */
};

enum
{
	LF_MP4_HANDLER_MDIR = 0x6D646972u, /* mdir */
	LF_MP4_HANDLER_MDTA = 0x6D647461u, /* mdta */
	LF_MP4_COLOUR_NCLX = 0x6E636C78u,  /* nclx */
	LF_MP4_COLOUR_NCLC = 0x6E636C63u   /* nclc */
};

enum
{
	LF_MP4_ITEM_COVR = 0x636F7672u,      /* covr */
	LF_MP4_ITEM_FREE_FORM = 0x2D2D2D2Du, /* ---- */
	LF_MP4_ITEM_TRKN = 0x74726B6Eu,      /* trkn */
	LF_MP4_ITEM_DISK = 0x6469736Bu,      /* disk */
	LF_MP4_ITEM_GNRE = 0x676E7265u       /* gnre */
};

enum
{
	LF_MP4_TYPE_DVH1 = 0x64766831u, /* dvh1 */
	LF_MP4_TYPE_MP4S = 0x6D703473u, /* mp4s */
	LF_MP4_TYPE_RAW = 0x72617720u,  /* raw  */
	LF_MP4_TYPE_AP4H = 0x61703468u, /* ap4h */
	LF_MP4_TYPE_AP4X = 0x61703478u  /* ap4x */
};

/* The most of a box read to parse it: a sample description's field, a codec's configuration, a tag's value, a box of
   keys. */
enum
{
	LF_MP4_BOX_READ_MAX = ((uint64_t)1024 * 1024),
	/* The most boxes of one list in the movie that are looked at. */
	LF_MP4_LIST_MAX = 4096,
	LF_MP4_TRACKS_MAX = 1024,
	/* A time-to-sample table of no more entries than this is read for the frame rate; a longer one is not, and the rate
	   comes from the sample count and the media's duration. */
	LF_MP4_STTS_MAX_ENTRIES = 4096,
	/* The largest packet a scan keeps, as the image scans keep their metadata blocks. */
	LF_MP4_PACKET_MAX = ((uint64_t)16 * 1024 * 1024),
	/* The largest compressed movie box inflated. */
	LF_MP4_CMOV_MAX = ((uint64_t)16 * 1024 * 1024),
	/* The top-level boxes a structure report lists. */
	LF_MP4_LISTED_MAX = 256,
	/* Seconds from QuickTime's epoch, 1904, to 1970. */
	LF_MP4_EPOCH_1904 = INT64_C(2082844800)
};

/* ---- Big-endian fields of a payload held in memory
   ----------------------------------------------------------------- */

/* A read past the end yields zero and fails the cursor, so a parser reads what it needs and checks once. A failed
   cursor moves to the end, and its zero-byte reads still succeed, as the scan's cursor always did. */
typedef struct mp4_cursor
{
	dd_view_u8 data;
	size_t pos;
	bool failed;
} mp4_cursor;

static mp4_cursor mp4_cursor_make(dd_view_u8 data)
{
	mp4_cursor c;
	c.data = data;
	c.pos = 0;
	c.failed = false;
	return c;
}

static size_t mp4_cursor_remaining(const mp4_cursor* c)
{
	return c->data.len - c->pos;
}

static uint64_t mp4_cursor_read(mp4_cursor* c, size_t bytes)
{
	uint64_t value = 0;
	size_t i;

	if (mp4_cursor_remaining(c) < bytes)
	{
		c->pos = c->data.len;
		c->failed = true;
		return 0;
	}

	for (i = 0; i < bytes; ++i)
	{
		value = value << 8 | c->data.p[c->pos + i];
	}
	c->pos += bytes;
	return value;
}

static uint8_t mp4_u8(mp4_cursor* c)
{
	return (uint8_t)mp4_cursor_read(c, 1);
}

static uint16_t mp4_u16(mp4_cursor* c)
{
	return (uint16_t)mp4_cursor_read(c, 2);
}

static uint32_t mp4_u24(mp4_cursor* c)
{
	return (uint32_t)mp4_cursor_read(c, 3);
}

static uint32_t mp4_u32(mp4_cursor* c)
{
	return (uint32_t)mp4_cursor_read(c, 4);
}

static uint64_t mp4_u64(mp4_cursor* c)
{
	return mp4_cursor_read(c, 8);
}

static int32_t mp4_s32(mp4_cursor* c)
{
	return (int32_t)mp4_u32(c);
}

/* The next bytes as a view of the payload, or empty and failed when fewer are left. */
static dd_view_u8 mp4_take(mp4_cursor* c, size_t bytes)
{
	dd_view_u8 part = {NULL, 0};

	if (mp4_cursor_remaining(c) < bytes)
	{
		c->pos = c->data.len;
		c->failed = true;
		return part;
	}

	part = lf_view_u8_sub(c->data, c->pos, bytes);
	c->pos += bytes;
	return part;
}

static void mp4_skip(mp4_cursor* c, size_t bytes)
{
	(void)mp4_take(c, bytes);
}

/* An optional unsigned or signed number: ok false when there is none. */
typedef struct mp4_uint
{
	bool ok;
	uint64_t value;
} mp4_uint;

typedef struct mp4_int
{
	bool ok;
	int64_t value;
} mp4_int;

static mp4_uint mp4_none_uint(void)
{
	mp4_uint v = {false, 0};
	return v;
}

static mp4_uint mp4_some_uint(uint64_t value)
{
	mp4_uint v = {true, value};
	return v;
}

/* A big-endian integer of one to eight bytes. */
static mp4_uint mp4_be_unsigned(dd_view_u8 bytes)
{
	uint64_t v = 0;
	size_t i;

	if (bytes.len == 0 || bytes.len > 8)
	{
		return mp4_none_uint();
	}
	for (i = 0; i < bytes.len; ++i)
	{
		v = v << 8 | bytes.p[i];
	}
	return mp4_some_uint(v);
}

/* A little-endian integer of one to eight bytes, as Windows writes the Xtra box's numbers. */
static mp4_uint mp4_le_unsigned(dd_view_u8 bytes)
{
	uint64_t v = 0;
	size_t i;

	if (bytes.len == 0 || bytes.len > 8)
	{
		return mp4_none_uint();
	}
	for (i = bytes.len; i-- > 0;)
	{
		v = v << 8 | bytes.p[i];
	}
	return mp4_some_uint(v);
}

/* An integer of that many bytes read as two's complement. */
static mp4_int mp4_as_signed(mp4_uint v, size_t size)
{
	mp4_int out = {false, 0};
	uint64_t sign;

	if (!v.ok)
	{
		return out;
	}
	out.ok = true;
	if (size == 8)
	{
		out.value = (int64_t)v.value;
		return out;
	}

	sign = (uint64_t)1 << (size * 8 - 1);
	out.value = (int64_t)(v.value ^ sign) - (int64_t)sign;
	return out;
}

static mp4_int mp4_be_signed(dd_view_u8 bytes)
{
	return mp4_as_signed(mp4_be_unsigned(bytes), bytes.len);
}

static mp4_int mp4_le_signed(dd_view_u8 bytes)
{
	return mp4_as_signed(mp4_le_unsigned(bytes), bytes.len);
}

static uint32_t mp4_byteswap32(uint32_t v)
{
	return v >> 24 | (v >> 8 & 0xFF00u) | (v << 8 & 0xFF0000u) | v << 24;
}

static float mp4_float_of_bits(uint32_t bits)
{
	float v;
	memcpy(&v, &bits, sizeof v);
	return v;
}

static double mp4_double_of_bits(uint64_t bits)
{
	double v;
	memcpy(&v, &bits, sizeof v);
	return v;
}

/* ---- Text
   --------------------------------------------------------------------------------------------------------- */

/* The two texts one after the other, made in arena. */
static dd_string mp4_join(dd_arena* arena, dd_string a, dd_string b)
{
	dd_slice_u8 out;

	if (a.len == 0)
	{
		return dd_arena_string(arena, b);
	}
	if (b.len == 0)
	{
		return dd_arena_string(arena, a);
	}

	out = dd_arena_bytes(arena, a.len + b.len);
	if (out.p == NULL)
	{
		return dd_string_make(NULL, 0);
	}

	memcpy(out.p, a.p, a.len);
	memcpy(out.p + a.len, b.p, b.len);
	return lf_string_make(out.p, a.len + b.len);
}

static dd_string mp4_text(dd_arena* arena, const char* s)
{
	return dd_arena_string(arena, dd_string_cstr(s));
}

/* A box or sample entry type as text, made in arena: "avc1" for a printable type, else as lf_media_box_type_text writes
   it. */
static dd_string mp4_box_type_text(dd_arena* arena, uint32_t type)
{
	uint8_t buf[32];
	const size_t n = lf_media_box_type_text(type, lf_slice_u8_make(buf, sizeof buf));

	return dd_arena_string(arena, lf_string_make(buf, n));
}

/* A text the scan keeps, or its value as a number: empty when there is none. */
static dd_string mp4_u_text(dd_arena* arena, mp4_uint v)
{
	char text[128];

	if (!v.ok)
	{
		return dd_string_make(NULL, 0);
	}
	(void)snprintf(text, sizeof text, "%" PRIu64, (uint64_t)v.value);
	return dd_arena_string(arena, dd_string_cstr(text));
}

static dd_string mp4_i_text(dd_arena* arena, mp4_int v)
{
	char text[128];

	if (!v.ok)
	{
		return dd_string_make(NULL, 0);
	}
	(void)snprintf(text, sizeof text, "%" PRId64, (int64_t)v.value);
	return dd_arena_string(arena, dd_string_cstr(text));
}

/* A binary value, described rather than reproduced. */
static dd_string mp4_binary_text(dd_arena* arena, size_t size)
{
	char text[128];

	if (size == 0)
	{
		return dd_string_make(NULL, 0);
	}
	(void)snprintf(text, sizeof text, "binary, %zu bytes", size);
	return dd_arena_string(arena, dd_string_cstr(text));
}

/* Mac OS Roman from 0x80 up, as QuickTime's oldest text is written. */
static const uint16_t mp4_mac_roman[128] = {
	0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1, 0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5,
	0x00E7, 0x00E9, 0x00E8, 0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3, 0x00F2, 0x00F4,
	0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC, 0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6,
	0x00DF, 0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8, 0x221E, 0x00B1, 0x2264, 0x2265,
	0x00A5, 0x00B5, 0x2202, 0x2211, 0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8, 0x00BF,
	0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB, 0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5,
	0x0152, 0x0153, 0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA, 0x00FF, 0x0178, 0x2044,
	0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02, 0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1,
	0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4, 0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9,
	0x0131, 0x02C6, 0x02DC, 0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7,
};

/* Text in Mac OS Roman, to the first NUL, made in arena. */
static dd_string mp4_mac_roman_text(dd_arena* arena, dd_view_u8 bytes)
{
	size_t end = 0;
	size_t i;
	size_t n = 0;
	dd_slice_u8 out;

	while (end < bytes.len && bytes.p[end] != 0)
	{
		++end;
	}
	if (end == 0)
	{
		return dd_string_make(NULL, 0);
	}

	/* A code point is at most four bytes of UTF-8. */
	out = dd_arena_bytes(arena, end * 4);
	if (out.p == NULL)
	{
		return dd_string_make(NULL, 0);
	}

	for (i = 0; i < end; ++i)
	{
		const uint8_t b = bytes.p[i];
		const uint32_t cp = b < 0x80 ? b : mp4_mac_roman[b - 0x80];

		n += lf_text_put_utf8(out.p + n, cp);
	}

	return lf_string_make(out.p, n);
}

/* The Macintosh language codes QuickTime's oldest files name languages by, in ISO 639-2/T, as the packed codes are.
   Codes 95 to 127 are unassigned. */
static const char* const mp4_mac_languages[] = {
	"eng", "fra", "deu", "ita", "nld", "swe", "spa", "dan", "por", "nor", "heb", "jpn", "ara", "fin", "ell", "isl",
	"mlt", "tur", "hrv", "zho", "urd", "hin", "tha", "kor", "lit", "pol", "hun", "est", "lav", "smi", "fao", "fas",
	"rus", "zho", "nld", "gle", "sqi", "ron", "ces", "slk", "slv", "yid", "srp", "mkd", "bul", "ukr", "bel", "uzb",
	"kaz", "aze", "aze", "hye", "kat", "ron", "kir", "tgk", "tuk", "mon", "mon", "pus", "kur", "kas", "snd", "bod",
	"nep", "san", "mar", "ben", "asm", "guj", "pan", "ori", "mal", "kan", "tam", "tel", "sin", "mya", "khm", "lao",
	"vie", "ind", "tgl", "msa", "msa", "amh", "tir", "orm", "som", "swa", "kin", "run", "nya", "mlg", "epo", "",
	"",    "",    "",    "",    "",    "",    "",    "",    "",    "",    "",    "",    "",    "",    "",    "",
	"",    "",    "",    "",    "",    "",    "",    "",    "",    "",    "",    "",    "",    "",    "",    "",
	"cym", "eus", "cat", "lat", "que", "grn", "aym", "tat", "uig", "dzo", "jav", "sun", "glg", "afr", "bre", "iku",
	"gla", "glv", "gle", "ton", "grc", "kal", "aze", "nno",
};

/* The ISO 639-2 code a 16-bit language field names: three letters of five bits each, or below 0x400 a Macintosh
   language code. Empty for "und", for 0x7FFF, which QuickTime writes for none, and for anything that is not a code. */
static dd_string mp4_language_name(dd_arena* arena, uint16_t code)
{
	char letters[3];
	size_t i;

	if (code == 0x7FFF)
	{
		return dd_string_make(NULL, 0);
	}
	if (code < 0x400)
	{
		if (code < sizeof mp4_mac_languages / sizeof mp4_mac_languages[0])
		{
			return mp4_text(arena, mp4_mac_languages[code]);
		}
		return dd_string_make(NULL, 0);
	}

	letters[0] = (char)(0x60 + (code >> 10 & 0x1F));
	letters[1] = (char)(0x60 + (code >> 5 & 0x1F));
	letters[2] = (char)(0x60 + (code & 0x1F));
	for (i = 0; i < 3; ++i)
	{
		if (letters[i] < 'a' || letters[i] > 'z')
		{
			return dd_string_make(NULL, 0);
		}
	}

	if (memcmp(letters, "und", 3) == 0)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_arena_string(arena, lf_string_make((const uint8_t*)letters, 3));
}

/* Whether decoded text is text rather than a binary atom read as text: it holds no control characters but tab and the
   line breaks. */
static bool mp4_plain_text(dd_string text)
{
	size_t i;

	for (i = 0; i < text.len; ++i)
	{
		const uint8_t u = text.p[i];
		if (u < 0x20 && u != '\t' && u != '\n' && u != '\r')
		{
			return false;
		}
	}
	return true;
}

/* ---- Codecs, by sample description
   --------------------------------------------------------------------------------- */

/* A type and the name it stands for. Each table ends with a null codec. */
typedef struct mp4_named_type
{
	char type[5];
	const char* codec;
} mp4_named_type;

static uint32_t mp4_code(const char* four)
{
	return lf_load_be32((const uint8_t*)four);
}

/* The codec a table names for type, or "" when it names none. */
static const char* mp4_codec_of(const mp4_named_type* table, uint32_t type)
{
	size_t i;

	for (i = 0; table[i].codec != NULL; ++i)
	{
		if (mp4_code(table[i].type) == type)
		{
			return table[i].codec;
		}
	}
	return "";
}

/* The video sample descriptions of ISO base media, QuickTime and the registries beside them. */
static const mp4_named_type mp4_video_types[] = {
	{"avc1", "h264"},     {"avc2", "h264"},     {"avc3", "h264"},     {"avc4", "h264"},     {"dva1", "h264"},
	{"dvav", "h264"},     {"ai5p", "h264"},     {"ai5q", "h264"},     {"ai52", "h264"},     {"ai53", "h264"},
	{"ai55", "h264"},     {"ai56", "h264"},     {"ai1p", "h264"},     {"ai1q", "h264"},     {"ai12", "h264"},
	{"ai13", "h264"},     {"ai15", "h264"},     {"ai16", "h264"},     {"AVin", "h264"},     {"aivx", "h264"},
	{"xalg", "h264"},     {"avlg", "h264"},     {"hvc1", "hevc"},     {"hev1", "hevc"},     {"dvh1", "hevc"},
	{"dvhe", "hevc"},     {"vvc1", "vvc"},      {"vvi1", "vvc"},      {"av01", "av1"},      {"dav1", "av1"},
	{"vp08", "vp8"},      {"vp09", "vp9"},      {"mp4v", "mpeg4"},    {"DIVX", "mpeg4"},    {"XVID", "mpeg4"},
	{"3IV2", "mpeg4"},    {"apco", "prores"},   {"apcs", "prores"},   {"apcn", "prores"},   {"apch", "prores"},
	{"ap4h", "prores"},   {"ap4x", "prores"},   {"jpeg", "mjpeg"},    {"mjpa", "mjpeg"},    {"AVDJ", "mjpeg"},
	{"AVRn", "mjpeg"},    {"dmb1", "mjpeg"},    {"mjpb", "mjpegb"},   {"mjp2", "jpeg2000"}, {"png ", "png"},
	{"tiff", "tiff"},     {"gif ", "gif"},      {"h263", "h263"},     {"s263", "h263"},     {"H263", "h263"},
	{"SVQ1", "svq1"},     {"svq1", "svq1"},     {"svqi", "svq1"},     {"SVQ3", "svq3"},     {"cvid", "cinepak"},
	{"rle ", "qtrle"},    {"rpza", "rpza"},     {"smc ", "smc"},      {"8BPS", "8bps"},     {"dvc ", "dv"},
	{"dvcp", "dv"},       {"dvl ", "dv"},       {"dvlp", "dv"},       {"dvpp", "dv"},       {"dv5n", "dv"},
	{"dv5p", "dv"},       {"AVdv", "dv"},       {"AVd1", "dv"},       {"dvhq", "dv"},       {"dvhp", "dv"},
	{"dvh2", "dv"},       {"dvh3", "dv"},       {"dvh4", "dv"},       {"dvh5", "dv"},       {"dvh6", "dv"},
	{"m1v ", "mpeg1"},    {"m1v1", "mpeg1"},    {"mpeg", "mpeg1"},    {"mp1v", "mpeg1"},    {"m2v1", "mpeg2"},
	{"mp2v", "mpeg2"},    {"hdv1", "mpeg2"},    {"hdv2", "mpeg2"},    {"hdv3", "mpeg2"},    {"hdv4", "mpeg2"},
	{"hdv5", "mpeg2"},    {"hdv6", "mpeg2"},    {"hdv7", "mpeg2"},    {"hdv8", "mpeg2"},    {"hdv9", "mpeg2"},
	{"hdva", "mpeg2"},    {"mx3n", "mpeg2"},    {"mx3p", "mpeg2"},    {"mx4n", "mpeg2"},    {"mx4p", "mpeg2"},
	{"mx5n", "mpeg2"},    {"mx5p", "mpeg2"},    {"xd51", "mpeg2"},    {"xd54", "mpeg2"},    {"xd55", "mpeg2"},
	{"xd59", "mpeg2"},    {"xd5a", "mpeg2"},    {"xd5b", "mpeg2"},    {"xd5c", "mpeg2"},    {"xd5d", "mpeg2"},
	{"xd5e", "mpeg2"},    {"xd5f", "mpeg2"},    {"xdv1", "mpeg2"},    {"xdv2", "mpeg2"},    {"xdv3", "mpeg2"},
	{"xdv4", "mpeg2"},    {"xdv5", "mpeg2"},    {"xdv6", "mpeg2"},    {"xdv7", "mpeg2"},    {"xdv8", "mpeg2"},
	{"xdv9", "mpeg2"},    {"xdva", "mpeg2"},    {"xdvb", "mpeg2"},    {"xdvc", "mpeg2"},    {"xdvd", "mpeg2"},
	{"xdve", "mpeg2"},    {"xdvf", "mpeg2"},    {"xdhd", "mpeg2"},    {"xdh2", "mpeg2"},    {"AVmp", "mpeg2"},
	{"AVdn", "dnxhd"},    {"AVdh", "dnxhd"},    {"icod", "aic"},      {"drac", "dirac"},    {"vc-1", "vc1"},
	{"ovc1", "vc1"},      {"cfhd", "cfhd"},     {"Hap1", "hap"},      {"Hap5", "hap"},      {"HapY", "hap"},
	{"HapA", "hap"},      {"HapM", "hap"},      {"raw ", "rawvideo"}, {"2vuy", "rawvideo"}, {"yuv2", "rawvideo"},
	{"yuvs", "rawvideo"}, {"v308", "rawvideo"}, {"v408", "rawvideo"}, {"v410", "rawvideo"}, {"b16g", "rawvideo"},
	{"b48r", "rawvideo"}, {"b64a", "rawvideo"}, {"BGRA", "rawvideo"}, {"RGBA", "rawvideo"}, {"ABGR", "rawvideo"},
	{"24BG", "rawvideo"}, {"L555", "rawvideo"}, {"L565", "rawvideo"}, {"v210", "v210"},     {"r210", "r210"},
	{"R10k", "r10k"},     {"R10g", "r10k"},     {"AVrp", "avrp"},     {"AVUI", "avui"},     {"", NULL},
};

static const mp4_named_type mp4_audio_types[] = {
	{"mp4a", "aac"},
	{"ac-3", "ac3"},
	{"sac3", "ac3"},
	{"ec-3", "eac3"},
	{"ac-4", "ac4"},
	{"Opus", "opus"},
	{"fLaC", "flac"},
	{"alac", "alac"},
	{"samr", "amr_nb"},
	{"sawb", "amr_wb"},
	{"sevc", "evrc"},
	{"sqcp", "qcelp"},
	{"Qclp", "qcelp"},
	{"ssmv", "smv"},
	{".mp3", "mp3"},
	{"mp3 ", "mp3"},
	{".mp2", "mp2"},
	{".mp1", "mp1"},
	{"dtsc", "dts"},
	{"dtsh", "dts"},
	{"dtsl", "dts"},
	{"dtse", "dts"},
	{"dts+", "dts"},
	{"dts-", "dts"},
	{"DTS ", "dts"},
	{"mlpa", "truehd"},
	{"twos", "pcm"},
	{"sowt", "pcm"},
	{"in24", "pcm"},
	{"in32", "pcm"},
	{"fl32", "pcm"},
	{"fl64", "pcm"},
	{"raw ", "pcm"},
	{"NONE", "pcm"},
	{"lpcm", "pcm"},
	{"ipcm", "pcm"},
	{"fpcm", "pcm"},
	{"ima4", "adpcm_ima_qt"},
	{"MAC3", "mace3"},
	{"MAC6", "mace6"},
	{"QDM2", "qdm2"},
	{"QDMC", "qdmc"},
	{"agsm", "gsm"},
	{"spex", "speex"},
	{"nmos", "nellymoser"},
	{"mha1", "mpegh_3d_audio"},
	{"mhm1", "mpegh_3d_audio"},
	{"", NULL},
};

static const mp4_named_type mp4_subtitle_types[] = {
	{"tx3g", "mov_text"}, {"text", "mov_text"},     {"wvtt", "webvtt"}, {"stpp", "ttml"},
	{"c608", "eia_608"},  {"mp4s", "dvd_subtitle"}, {"", NULL},
};

/* QuickTime names some sound by its WAVE format tag: "ms" and the tag. 'ulaw' and 'alaw' are the WAVE formats 7 and
   6. */
static bool mp4_wave_tag_of(uint32_t type, uint16_t* tag)
{
	if (type >> 16 == 0x6D73)
	{
		*tag = (uint16_t)type;
		return true;
	}
	if (type == 0x756C6177u /* ulaw */)
	{
		*tag = 7;
		return true;
	}
	if (type == 0x616C6177u /* alaw */)
	{
		*tag = 6;
		return true;
	}
	return false;
}

static const char* mp4_audio_codec_of(uint32_t type)
{
	uint16_t tag = 0;

	if (mp4_wave_tag_of(type, &tag))
	{
		return lf_codec_from_wave_tag(tag);
	}
	return mp4_codec_of(mp4_audio_types, type);
}

/* The codec a video type names, from libfiles' table of them or, as FFmpeg falls back, from the FourCCs AVI files use,
   which lie in the file in the same order. */
static const char* mp4_video_codec_of(uint32_t type)
{
	const char* codec = mp4_codec_of(mp4_video_types, type);

	if (codec[0] != '\0')
	{
		return codec;
	}
	return lf_codec_from_fourcc(mp4_byteswap32(type));
}

/* A track is the kind its handler names; a track whose handler names none of them is known by its sample
   description. */
static uint32_t mp4_kind_of(uint32_t handler, uint32_t type)
{
	uint16_t tag = 0;

	if (handler == 0x76696465u /* vide */ || handler == 0x61757876u /* auxv */ || handler == 0x70696374u /* pict */)
	{
		return LF_MEDIA_STREAM_KIND_VIDEO;
	}
	if (handler == 0x736F756Eu /* soun */)
	{
		return LF_MEDIA_STREAM_KIND_AUDIO;
	}

	if (handler == 0x7362746Cu /* sbtl */ || handler == 0x73756274u /* subt */ || handler == 0x74657874u /* text */ ||
	    handler == 0x73756270u /* subp */ || handler == 0x636C6370u /* clcp */)
	{
		return LF_MEDIA_STREAM_KIND_SUBTITLE;
	}

	if (mp4_codec_of(mp4_audio_types, type)[0] != '\0' || mp4_wave_tag_of(type, &tag))
	{
		return LF_MEDIA_STREAM_KIND_AUDIO;
	}
	if (mp4_codec_of(mp4_video_types, type)[0] != '\0')
	{
		return LF_MEDIA_STREAM_KIND_VIDEO;
	}
	if (mp4_codec_of(mp4_subtitle_types, type)[0] != '\0')
	{
		return LF_MEDIA_STREAM_KIND_SUBTITLE;
	}
	return LF_MEDIA_STREAM_KIND_DATA;
}

/* The pictures a sample description's type fixes - ProRes 422, the uncompressed QuickTime formats and DV - so that no
   header need be read. */
typedef struct mp4_entry_format
{
	char type[5];
	uint32_t chroma;
	uint8_t bit_depth;
	bool alpha;
} mp4_entry_format;

static const mp4_entry_format mp4_entry_formats[] = {
	{"apco", LF_CHROMA_FORMAT_YUV422, 10, false}, {"apcs", LF_CHROMA_FORMAT_YUV422, 10, false},
	{"apcn", LF_CHROMA_FORMAT_YUV422, 10, false}, {"apch", LF_CHROMA_FORMAT_YUV422, 10, false},
	{"2vuy", LF_CHROMA_FORMAT_YUV422, 8, false},  {"yuv2", LF_CHROMA_FORMAT_YUV422, 8, false},
	{"yuvs", LF_CHROMA_FORMAT_YUV422, 8, false},  {"v210", LF_CHROMA_FORMAT_YUV422, 10, false},
	{"v308", LF_CHROMA_FORMAT_YUV444, 8, false},  {"v408", LF_CHROMA_FORMAT_YUV444, 8, true},
	{"v410", LF_CHROMA_FORMAT_YUV444, 10, false}, {"r210", LF_CHROMA_FORMAT_RGB, 10, false},
	{"R10k", LF_CHROMA_FORMAT_RGB, 10, false},    {"R10g", LF_CHROMA_FORMAT_RGB, 10, false},
	{"AVrp", LF_CHROMA_FORMAT_RGB, 10, false},    {"b48r", LF_CHROMA_FORMAT_RGB, 16, false},
	{"b64a", LF_CHROMA_FORMAT_RGB, 16, true},     {"BGRA", LF_CHROMA_FORMAT_RGB, 8, true},
	{"RGBA", LF_CHROMA_FORMAT_RGB, 8, true},      {"ABGR", LF_CHROMA_FORMAT_RGB, 8, true},
	{"24BG", LF_CHROMA_FORMAT_RGB, 8, false},     {"b16g", LF_CHROMA_FORMAT_GRAY, 16, false},
	{"dvc ", LF_CHROMA_FORMAT_YUV411, 8, false},  {"dvl ", LF_CHROMA_FORMAT_YUV411, 8, false},
	{"dvpp", LF_CHROMA_FORMAT_YUV411, 8, false},  {"dvcp", LF_CHROMA_FORMAT_YUV420, 8, false},
	{"dvlp", LF_CHROMA_FORMAT_YUV420, 8, false},  {"dv5n", LF_CHROMA_FORMAT_YUV422, 8, false},
	{"dv5p", LF_CHROMA_FORMAT_YUV422, 8, false},  {"AVd1", LF_CHROMA_FORMAT_YUV422, 8, false},
	{"dvhq", LF_CHROMA_FORMAT_YUV422, 8, false},  {"dvhp", LF_CHROMA_FORMAT_YUV422, 8, false},
	{"dvh2", LF_CHROMA_FORMAT_YUV422, 8, false},  {"dvh3", LF_CHROMA_FORMAT_YUV422, 8, false},
	{"dvh4", LF_CHROMA_FORMAT_YUV422, 8, false},  {"dvh5", LF_CHROMA_FORMAT_YUV422, 8, false},
	{"dvh6", LF_CHROMA_FORMAT_YUV422, 8, false},  {"dvh1", LF_CHROMA_FORMAT_YUV422, 8, false},
};

static const mp4_named_type mp4_prores_profiles[] = {
	{"apco", "422 Proxy"}, {"apcs", "422 LT"},  {"apcn", "422"}, {"apch", "422 HQ"},
	{"ap4h", "4444"},      {"ap4x", "4444 XQ"}, {"", NULL},
};

/* What a video sample description's type, the codec it names and its depth field say of its picture. */
static lf_video_header mp4_entry_picture(dd_arena* arena, uint32_t type, const char* codec, uint16_t depth)
{
	lf_video_header h;
	size_t i;
	bool fixed = false;

	lf_video_header_reset(&h);
	for (i = 0; i < sizeof mp4_entry_formats / sizeof mp4_entry_formats[0] && !fixed; ++i)
	{
		if (mp4_code(mp4_entry_formats[i].type) == type)
		{
			h.chroma = mp4_entry_formats[i].chroma;
			h.bit_depth = mp4_entry_formats[i].bit_depth;
			h.alpha = mp4_entry_formats[i].alpha;
			fixed = true;
		}
	}

	if (fixed)
	{
		/* The table fixes the picture. */
	}
	else if (type == LF_MP4_TYPE_AP4H || type == LF_MP4_TYPE_AP4X)
	{
		h.chroma = LF_CHROMA_FORMAT_YUV444;
		h.bit_depth = 12;
		h.alpha = depth == 32;
	}
	else if (type == LF_MP4_TYPE_RAW)
	{
		/* QuickTime's uncompressed RGB: 16 bits a pixel is RGB 5-5-5, 32 has alpha, and 33 to 40 are grey of depth less
		   32. Below 16 the pixels index a palette. */
		if (depth == 16)
		{
			h.chroma = LF_CHROMA_FORMAT_RGB;
			h.bit_depth = 5;
		}
		else if (depth == 24 || depth == 32)
		{
			h.chroma = LF_CHROMA_FORMAT_RGB;
			h.bit_depth = 8;
			h.alpha = depth == 32;
		}
		else if (depth > 32 && depth <= 40)
		{
			h.chroma = LF_CHROMA_FORMAT_GRAY;
			h.bit_depth = (uint8_t)(depth - 32);
		}
	}
	else if (strcmp(codec, "mpeg2") == 0)
	{
		/* The professional MPEG-2 formats fix their sampling: HDV's and XDCAM's 4:2:0, and XDCAM HD422's and IMX's
		   4:2:2. */
		uint8_t name_buf[32];
		const size_t name_len = lf_media_box_type_text(type, lf_slice_u8_make(name_buf, sizeof name_buf));
		const dd_string name = lf_string_make(name_buf, name_len);

		if (lf_starts_with(dd_string_bytes(name), (dd_string)DD_STR("hdv")) ||
		    lf_starts_with(dd_string_bytes(name), (dd_string)DD_STR("xdv")) ||
		    dd_string_eq(name, (dd_string)DD_STR("xdhd")))
		{
			h.chroma = LF_CHROMA_FORMAT_YUV420;
			h.bit_depth = 8;
		}
		else if (lf_starts_with(dd_string_bytes(name), (dd_string)DD_STR("xd5")) ||
		         lf_starts_with(dd_string_bytes(name), (dd_string)DD_STR("mx")) ||
		         dd_string_eq(name, (dd_string)DD_STR("xdh2")) || dd_string_eq(name, (dd_string)DD_STR("AVmp")))
		{
			h.chroma = LF_CHROMA_FORMAT_YUV422;
			h.bit_depth = 8;
		}
	}

	h.profile = mp4_text(arena, mp4_codec_of(mp4_prores_profiles, type));
	return h;
}

/* ---- Decoder configurations
   ---------------------------------------------------------------------------------------- */

/* The decoder configuration an esds box's ES_Descriptor holds (ISO/IEC 14496-1). */
typedef struct mp4_decoder_config
{
	uint8_t object_type;
	uint32_t average_bit_rate;
	dd_view_u8 specific;
	bool found;
} mp4_decoder_config;

/* A descriptor's length: up to four bytes of seven bits. */
static uint32_t mp4_descriptor_length(mp4_cursor* c)
{
	uint32_t length = 0;
	uint32_t i;

	for (i = 0; i < 4; ++i)
	{
		const uint8_t b = mp4_u8(c);
		length = length << 7 | (b & 0x7Fu);
		if ((b & 0x80u) == 0)
		{
			break;
		}
	}

	return length;
}

static mp4_decoder_config mp4_read_esds(dd_view_u8 payload)
{
	mp4_decoder_config config;
	mp4_cursor c = mp4_cursor_make(payload);
	uint8_t tag;

	config.object_type = 0;
	config.average_bit_rate = 0;
	config.specific.p = NULL;
	config.specific.len = 0;
	config.found = false;

	mp4_skip(&c, 4); /* version and flags */

	tag = mp4_u8(&c);
	(void)mp4_descriptor_length(&c);

	/* The ES_Descriptor's identifier and flags come before the decoder configuration, which some writers put first. */
	if (tag == 0x03)
	{
		uint8_t flags;

		mp4_skip(&c, 2);
		flags = mp4_u8(&c);
		if (flags & 0x80)
		{
			mp4_skip(&c, 2);
		}
		if (flags & 0x40)
		{
			mp4_skip(&c, mp4_u8(&c));
		}
		if (flags & 0x20)
		{
			mp4_skip(&c, 2);
		}
		tag = mp4_u8(&c);
		(void)mp4_descriptor_length(&c);
	}

	if (c.failed || tag != 0x04)
	{
		return config;
	}

	config.object_type = mp4_u8(&c);
	mp4_skip(&c, 1 + 3 + 4); /* stream type, buffer size and maximum bit rate */
	config.average_bit_rate = mp4_u32(&c);
	if (c.failed)
	{
		return config;
	}

	config.found = true;

	if (mp4_cursor_remaining(&c) >= 2 && mp4_u8(&c) == 0x05)
	{
		const uint32_t length = mp4_descriptor_length(&c);
		if (!c.failed)
		{
			const size_t take = length < mp4_cursor_remaining(&c) ? length : mp4_cursor_remaining(&c);
			config.specific = mp4_take(&c, take);
		}
	}

	return config;
}

/* ---- Metadata values
   ----------------------------------------------------------------------------------------------- */

/* The iTunes atoms whose untyped values are numbers rather than text. */
static const uint32_t mp4_numeric_items[] = {
	0x6370696Cu /* cpil */, 0x70676170u /* pgap */, 0x70637374u /* pcst */, 0x68647664u /* hdvd */,
	0x7374696Bu /* stik */, 0x72746E67u /* rtng */, 0x616B4944u /* akID */, 0x746D706Fu /* tmpo */,
	0x74766573u /* tves */, 0x7476736Eu /* tvsn */, 0x73664944u /* sfID */, 0x636E4944u /* cnID */,
	0x61744944u /* atID */, 0x67654944u /* geID */, 0x706C4944u /* plID */, 0x636D4944u /* cmID */,
	0x7368776Du /* shwm */,
};

/* Those whose untyped values are text, beside the ones named with a copyright sign. */
static const uint32_t mp4_text_items[] = {
	0x61415254u /* aART */, 0x64657363u /* desc */, 0x6C646573u /* ldes */, 0x73646573u /* sdes */,
	0x74767368u /* tvsh */, 0x7476656Eu /* tven */, 0x74766E6Eu /* tvnn */, 0x736F616Cu /* soal */,
	0x736F6172u /* soar */, 0x736F6161u /* soaa */, 0x736F636Fu /* soco */, 0x736F6E6Du /* sonm */,
	0x736F736Eu /* sosn */, 0x63617467u /* catg */, 0x6B657977u /* keyw */, 0x70757264u /* purd */,
	0x7075726Cu /* purl */, 0x65676964u /* egid */, 0x61704944u /* apID */, 0x6F776E72u /* ownr */,
	0x63707274u /* cprt */, 0x78696420u /* xid  */,
};

static bool mp4_in_list(const uint32_t* list, size_t count, uint32_t type)
{
	size_t i;

	for (i = 0; i < count; ++i)
	{
		if (list[i] == type)
		{
			return true;
		}
	}
	return false;
}

/* Whether a type is the copyright sign's, which names the iTunes atoms of text. */
static bool mp4_copyright_named(uint32_t type)
{
	return type >> 24 == 0xA9;
}

/* A value an iTunes atom holds without a type, as the atom's meaning reads it: a track or disc number and the count it
   is out of, a genre's number, another number, or text, which FFmpeg reads as Mac OS Roman. */
static dd_string mp4_implicit_value(dd_arena* arena, uint32_t item, dd_view_u8 v)
{
	if (item == LF_MP4_ITEM_TRKN || item == LF_MP4_ITEM_DISK)
	{
		char text[128];
		uint16_t number;
		uint16_t total;

		if (v.len < 4)
		{
			return dd_string_make(NULL, 0);
		}
		number = lf_load_be16(v.p + 2);
		total = v.len >= 6 ? lf_load_be16(v.p + 4) : 0;
		if (total != 0)
		{
			(void)snprintf(text, sizeof text, "%" PRIu32 "/%" PRIu32, (uint32_t)number, (uint32_t)total);
		}
		else
		{
			(void)snprintf(text, sizeof text, "%" PRIu32, (uint32_t)number);
		}
		return dd_arena_string(arena, dd_string_cstr(text));
	}

	/* The genre is iTunes' number for it, one more than ID3v1's. */
	if (item == LF_MP4_ITEM_GNRE)
	{
		if (v.len >= 2)
		{
			char text[128];

			(void)snprintf(text, sizeof text, "%" PRIu32, (uint32_t)lf_load_be16(v.p));
			return dd_arena_string(arena, dd_string_cstr(text));
		}
		return mp4_u_text(arena, mp4_be_unsigned(v));
	}
	if (mp4_in_list(mp4_numeric_items, sizeof mp4_numeric_items / sizeof mp4_numeric_items[0], item))
	{
		return mp4_u_text(arena, mp4_be_unsigned(v));
	}
	if (mp4_copyright_named(item) ||
	    mp4_in_list(mp4_text_items, sizeof mp4_text_items / sizeof mp4_text_items[0], item))
	{
		return mp4_mac_roman_text(arena, v);
	}
	return mp4_binary_text(arena, v.len);
}

static bool mp4_text_type(uint32_t type)
{
	return type >= 1 && type <= 5;
}

/* The size of Apple's well-known fixed-size integer types: signed 8, 16, 32 and 64 bits, then unsigned. */
static size_t mp4_integer_size(uint32_t type)
{
	switch (type)
	{
	case 65:
	case 75: return 1;
	case 66:
	case 76: return 2;
	case 67:
	case 77: return 4;
	case 74:
	case 78: return 8;
	default: return 0;
	}
}

/* A metadata 'data' box's value as text, by its well-known type. An iTunes item gives an untyped value its meaning, and
   track, disc and genre numbers read as that whatever their type, as FFmpeg reads them. */
static dd_string mp4_data_text(dd_arena* arena, uint32_t type, dd_view_u8 v, uint32_t item)
{
	size_t size;

	if (item != 0 && !mp4_text_type(type) &&
	    (type == 0 || item == LF_MP4_ITEM_TRKN || item == LF_MP4_ITEM_DISK || item == LF_MP4_ITEM_GNRE))
	{
		return mp4_implicit_value(arena, item, v);
	}

	switch (type)
	{
	case 1:
	case 4: return lf_text_from_utf8(arena, v);
	case 2:
	case 5: return lf_text_from_utf16(arena, v, true);
	case 3: return lf_text_from_unknown(arena, v);
	case 21: return v.len <= 4 || v.len == 8 ? mp4_i_text(arena, mp4_be_signed(v)) : mp4_binary_text(arena, v.len);
	case 22: return v.len <= 4 || v.len == 8 ? mp4_u_text(arena, mp4_be_unsigned(v)) : mp4_binary_text(arena, v.len);
	case 23:
		if (v.len != 4)
		{
			return mp4_binary_text(arena, v.len);
		}
		return lf_number_text(arena, (double)mp4_float_of_bits(lf_load_be32(v.p)), true);
	case 24:
		if (v.len != 8)
		{
			return mp4_binary_text(arena, v.len);
		}
		return lf_number_text(arena, mp4_double_of_bits(mp4_be_unsigned(v).value), false);
	default: break;
	}

	size = mp4_integer_size(type);
	if (size != 0 && v.len == size)
	{
		return type < 75 ? mp4_i_text(arena, mp4_be_signed(v)) : mp4_u_text(arena, mp4_be_unsigned(v));
	}

	return mp4_binary_text(arena, v.len);
}

/* An Xtra value as text, by its VARTYPE: text, a number, or a binary value described. */
static dd_string mp4_xtra_text(dd_arena* arena, const lf_mp4_xtra_value* value)
{
	switch (value->type)
	{
	case 8: /* VT_BSTR, as Windows writes the box's text */
	case 31: return lf_text_from_utf16(arena, value->data, false);
	case 30: return lf_text_from_unknown(arena, value->data);
	case 11:
	{
		size_t i;
		bool all_zero = true;

		if (value->data.len == 0)
		{
			return dd_string_make(NULL, 0);
		}
		for (i = 0; i < value->data.len; ++i)
		{
			if (value->data.p[i] != 0)
			{
				all_zero = false;
			}
		}
		return mp4_text(arena, all_zero ? "0" : "1");
	}
	case 2:
	case 3:
	case 16:
	case 20:
	case 22: return mp4_i_text(arena, mp4_le_signed(value->data));
	case 17:
	case 18:
	case 19:
	case 21:
	case 23:
	case 64: return mp4_u_text(arena, mp4_le_unsigned(value->data));
	default: return mp4_binary_text(arena, value->data.len);
	}
}

/* An OpusHead packet from a dOps box's payload, which holds the same fields big-endian and without the signature. */
static dd_view_u8 mp4_opus_head(dd_arena* arena, dd_view_u8 dops)
{
	static const uint8_t signature[8] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd'};
	dd_view_u8 none = {NULL, 0};
	dd_slice_u8 out;

	if (dops.len < 11)
	{
		return none;
	}

	out = dd_arena_bytes(arena, 19 + (dops.len - 11));
	if (out.p == NULL)
	{
		return none;
	}

	memcpy(out.p, signature, sizeof signature);
	out.p[8] = 1;
	out.p[9] = dops.p[1];
	out.p[10] = dops.p[3];
	out.p[11] = dops.p[2];
	out.p[12] = dops.p[7];
	out.p[13] = dops.p[6];
	out.p[14] = dops.p[5];
	out.p[15] = dops.p[4];
	out.p[16] = dops.p[9];
	out.p[17] = dops.p[8];
	out.p[18] = dops.p[10];
	if (dops.len > 11)
	{
		memcpy(out.p + 19, dops.p + 11, dops.len - 11);
	}
	return lf_slice_u8_view(out);
}

/* A 3GPP asset's string: UTF-8, or UTF-16 after a byte-order mark, to a NUL. used is what it took, its NUL included. */
static dd_string mp4_asset_string(dd_arena* arena, dd_view_u8 bytes, size_t* used)
{
	if (bytes.len >= 2 && ((bytes.p[0] == 0xFE && bytes.p[1] == 0xFF) || (bytes.p[0] == 0xFF && bytes.p[1] == 0xFE)))
	{
		size_t end = 2;
		while (end + 1 < bytes.len && (bytes.p[end] != 0 || bytes.p[end + 1] != 0))
		{
			end += 2;
		}
		*used = end + 2 < bytes.len ? end + 2 : bytes.len;
		return lf_text_from_utf16(arena, lf_view_u8_sub(bytes, 0, end < bytes.len ? end : bytes.len), true);
	}

	{
		size_t nul = 0;

		while (nul < bytes.len && bytes.p[nul] != 0)
		{
			++nul;
		}
		*used = nul + 1 < bytes.len ? nul + 1 : bytes.len;
		return lf_text_from_utf8(arena, lf_view_u8_sub(bytes, 0, nul));
	}
}

/* A place as FFmpeg gives a 3GPP location: ISO 6709 coordinates, then its name after the slash. */
static dd_string mp4_location_text(dd_arena* arena, double latitude, double longitude, double altitude, dd_string place)
{
	char buf[1024];
	dd_string text;

	(void)snprintf(buf, sizeof buf, "%+08.4f%+09.4f", latitude, longitude);
	text = dd_arena_string(arena, dd_string_cstr(buf));

	if (altitude != 0)
	{
		(void)snprintf(buf, sizeof buf, "%+08.3f", altitude);
		text = mp4_join(arena, text, dd_arena_string(arena, dd_string_cstr(buf)));
	}
	text = mp4_join(arena, text, mp4_text(arena, "/"));
	return mp4_join(arena, text, place);
}

/* ---- The movie as it is read
   --------------------------------------------------------------------------------------- */

/* A track as the movie box describes it: its stream, its header's and media header's fields, its handler and first
   sample description, and what its sample tables say of its duration and count. */
typedef struct mp4_track
{
	lf_media_stream_draft stream;
	uint32_t handler;
	dd_string handler_name;
	/* The first sample description's type, and how many the track has. */
	uint32_t entry_type;
	uint32_t entry_count;
	uint32_t timescale;
	mp4_uint media_duration;
	uint64_t sample_count;
	/* The time-to-sample table's totals, when it was short enough to read. */
	bool timed;
	uint64_t timed_samples;
	uint64_t timed_duration;
	/* The track header's transform - its a, b, c and d - and its size. */
	double matrix[4];
	uint32_t width;
	uint32_t height;
	/* The tracks this one names as its chapters. */
	uint32_t* chapters;
	size_t chapter_count;
	size_t chapter_cap;
} mp4_track;

/* Each track's default sample duration, from its trex box. */
typedef struct mp4_default_duration
{
	uint32_t track;
	uint32_t duration;
} mp4_default_duration;

/* The movie box: its boxes, from which the packet's place is found, its header's fields and its tracks. */
typedef struct mp4_movie
{
	lf_mp4_box_list boxes;
	uint32_t timescale;
	mp4_uint duration;
	/* The movie header's transform, which a player applies after each track's. */
	double matrix[4];
	/* An mvex box: the movie may go on in fragments. */
	bool extends;
	uint64_t fragment_duration;
	mp4_default_duration* default_durations;
	size_t default_count;
	size_t default_cap;
	mp4_track* tracks;
	size_t track_count;
	size_t track_cap;
} mp4_movie;

/* Where tags go: to the file, whose properties they are filed by, or to a track's stream. */
typedef struct mp4_target
{
	lf_media_draft* file;
	lf_media_stream_draft* stream;
} mp4_target;

/* The reader a scan walks the movie with: the file, the arena its text is made in, the draft, and the movie being
   read. */
typedef struct mp4_reader
{
	lf_file* f;
	dd_arena* arena;
	lf_media_draft* out;
	mp4_movie* m;
	bool quicktime;
	bool in_file;
} mp4_reader;

static void mp4_track_init(mp4_track* t)
{
	memset(t, 0, sizeof *t);
	t->matrix[0] = 1;
	t->matrix[1] = 0;
	t->matrix[2] = 0;
	t->matrix[3] = 1;
	t->stream.video.color_primaries = 2;
	t->stream.video.transfer = 2;
	t->stream.video.matrix = 2;
	t->handler_name = dd_string_make(NULL, 0);
	t->stream.language = dd_string_make(NULL, 0);
}

static void mp4_add_tag(mp4_reader* r, const mp4_target* target, lf_tag_family family, dd_string key, dd_string value,
                        dd_string language)
{
	if (target->file != NULL)
	{
		lf_add_tag(target->file, r->arena, family, key, value, language);
		return;
	}

	{
		const dd_string text = lf_text_trim(value);
		lf_media_tag_draft* tag;

		if (text.len == 0)
		{
			return;
		}

		tag = (lf_media_tag_draft*)lf_draft_push(r->arena, (void**)&target->stream->tags, &target->stream->tag_count,
		                                         &target->stream->tag_cap, sizeof(lf_media_tag_draft),
		                                         _Alignof(lf_media_tag_draft));
		if (tag == NULL)
		{
			return;
		}
		tag->key = dd_arena_string(r->arena, key);
		tag->value = dd_arena_string(r->arena, text);
		tag->language = dd_arena_string(r->arena, language);
	}
}

/* A box's payload, its first limit bytes, copied in the arena. Failed reads are the file's, checked when the scan
   ends. */
static dd_view_u8 mp4_payload(mp4_reader* r, const lf_mp4_box* b, uint64_t limit)
{
	const uint64_t size = lf_mp4_box_payload_size(b) < limit ? lf_mp4_box_payload_size(b) : limit;
	return lf_file_copy(r->f, lf_mp4_box_payload(b), (size_t)size, r->arena);
}

/* The boxes a box holds, from skip bytes into its payload: the first LF_MP4_LIST_MAX of them. */
static void mp4_children(mp4_reader* r, const lf_mp4_box* b, uint64_t skip, lf_mp4_box_list* out)
{
	memset(out, 0, sizeof *out);
	if (lf_mp4_box_payload_size(b) < skip)
	{
		return;
	}
	(void)lf_mp4_list_boxes(r->f, lf_mp4_box_payload(b) + skip, lf_mp4_box_end(b), LF_MP4_LIST_MAX, r->arena, out);
}

/* The first box of a list with the type, or null. */
static const lf_mp4_box* mp4_first(const lf_mp4_box_list* list, uint32_t type)
{
	size_t i;

	for (i = 0; i < list->count; ++i)
	{
		if (list->boxes[i].type == type)
		{
			return &list->boxes[i];
		}
	}
	return NULL;
}

/* Passes the boxes a box holds, from skip bytes into its payload, to a visitor as each is read: the first
   LF_MP4_LIST_MAX of them. */
typedef void (*mp4_child_visit)(mp4_reader* r, void* state, const lf_mp4_box* child);

/* The state of a walk that only reads where its values go: the target, which the walk does not change. */
typedef struct mp4_target_pass
{
	const mp4_target* target;
} mp4_target_pass;

typedef struct mp4_child_pass
{
	mp4_reader* r;
	mp4_child_visit visit;
	void* state;
	size_t count;
} mp4_child_pass;

static void mp4_child_each(void* ctx, const lf_mp4_box* child)
{
	mp4_child_pass* pass = (mp4_child_pass*)ctx;

	if (pass->count++ < LF_MP4_LIST_MAX)
	{
		pass->visit(pass->r, pass->state, child);
	}
}

static void mp4_each_child(mp4_reader* r, const lf_mp4_box* b, uint64_t skip, mp4_child_visit visit, void* state)
{
	mp4_child_pass pass;

	if (lf_mp4_box_payload_size(b) < skip)
	{
		return;
	}

	pass.r = r;
	pass.visit = visit;
	pass.state = state;
	pass.count = 0;
	(void)lf_mp4_for_each_box(r->f, lf_mp4_box_payload(b) + skip, lf_mp4_box_end(b), mp4_child_each, &pass);
}

/* A transform matrix's a, b, c and d, in 16.16 fixed point; the rest only moves the picture. */
static void mp4_read_matrix(mp4_cursor* c, double matrix[4])
{
	const int32_t a = mp4_s32(c);
	const int32_t b = mp4_s32(c);
	int32_t cc;
	int32_t d;

	mp4_skip(c, 4);
	cc = mp4_s32(c);
	d = mp4_s32(c);
	mp4_skip(c, 16);
	if (c->failed)
	{
		return;
	}

	matrix[0] = a / 65536.0;
	matrix[1] = b / 65536.0;
	matrix[2] = cc / 65536.0;
	matrix[3] = d / 65536.0;
}

static void mp4_read_movie_header(mp4_reader* r, const lf_mp4_box* b)
{
	const dd_view_u8 p = mp4_payload(r, b, 112);
	mp4_cursor c = mp4_cursor_make(p);
	const uint8_t version = mp4_u8(&c);
	uint64_t created;
	uint32_t timescale;
	uint64_t duration;
	int64_t seconds = 0;
	lf_date date;

	mp4_skip(&c, 3);
	created = version == 1 ? mp4_u64(&c) : mp4_u32(&c);
	mp4_skip(&c, version == 1 ? 8 : 4);
	timescale = mp4_u32(&c);
	duration = version == 1 ? mp4_u64(&c) : mp4_u32(&c);
	if (c.failed)
	{
		return;
	}

	r->m->timescale = timescale;
	if (duration != (version == 1 ? UINT64_MAX : 0xFFFFFFFFu))
	{
		r->m->duration = mp4_some_uint(duration);
	}

	mp4_skip(&c, 4 + 2 + 10); /* rate, volume and reserved */
	mp4_read_matrix(&c, r->m->matrix);

	if (version == 1)
	{
		if (created <= (uint64_t)INT64_MAX)
		{
			seconds = (int64_t)created;
		}
	}
	else
	{
		/* A time before 1970 is taken to count from 1970, as some writers do and FFmpeg reads it. */
		seconds = (int64_t)created;
		if (seconds > 0 && seconds < LF_MP4_EPOCH_1904)
		{
			seconds += LF_MP4_EPOCH_1904;
		}
	}

	if (seconds == 0)
	{
		return;
	}

	/* The movie's date is applied as a tag's would be, before any tag's, which replaces it; a tag read before the movie
	   header has replaced it already. */
	lf_utc_date_from_seconds(seconds - LF_MP4_EPOCH_1904, &date);
	if (!lf_date_valid(&date) || lf_date_valid(&r->out->properties.created))
	{
		return;
	}

	r->out->properties.created = date;
	if (r->out->properties.year == 0)
	{
		r->out->properties.year = date.year;
	}
}

static void mp4_read_track_header(mp4_reader* r, const lf_mp4_box* b, mp4_track* t)
{
	const dd_view_u8 p = mp4_payload(r, b, 96);
	mp4_cursor c = mp4_cursor_make(p);
	const uint8_t version = mp4_u8(&c);
	const uint32_t flags = mp4_u24(&c);
	uint32_t id;
	uint32_t width;
	uint32_t height;

	mp4_skip(&c, version == 1 ? 16 : 8);
	id = mp4_u32(&c);
	if (c.failed)
	{
		return;
	}

	t->stream.id = id;
	t->stream.is_default = (flags & 1) != 0;

	/* Reserved, duration, reserved, layer, alternate group, volume and reserved. */
	mp4_skip(&c, 4 + (version == 1 ? 8 : 4) + 8 + 2 + 2 + 2 + 2);
	mp4_read_matrix(&c, t->matrix);
	width = mp4_u32(&c);
	height = mp4_u32(&c);
	if (c.failed)
	{
		return;
	}

	t->width = width >> 16;
	t->height = height >> 16;
}

static void mp4_read_media_header(mp4_reader* r, const lf_mp4_box* b, mp4_track* t)
{
	const dd_view_u8 p = mp4_payload(r, b, 36);
	mp4_cursor c = mp4_cursor_make(p);
	const uint8_t version = mp4_u8(&c);
	uint32_t timescale;
	uint64_t duration;
	uint16_t language;

	mp4_skip(&c, 3 + (version == 1 ? 16 : 8));
	timescale = mp4_u32(&c);
	duration = version == 1 ? mp4_u64(&c) : mp4_u32(&c);
	if (c.failed)
	{
		return;
	}

	t->timescale = timescale;
	if (duration != (version == 1 ? UINT64_MAX : 0xFFFFFFFFu))
	{
		t->media_duration = mp4_some_uint(duration);
	}

	language = mp4_u16(&c);
	if (!c.failed)
	{
		t->stream.language = mp4_language_name(r->arena, language);
	}
}

static void mp4_read_handler(mp4_reader* r, const lf_mp4_box* b, mp4_track* t)
{
	const dd_view_u8 p = mp4_payload(r, b, 24 + 256);
	dd_view_u8 name;

	if (p.len < 12)
	{
		return;
	}

	t->handler = lf_load_be32(p.p + 8);
	if (p.len <= 24)
	{
		return;
	}

	/* QuickTime counts the name's length in its first byte, where ISO ends it with a NUL. */
	name = lf_view_u8_from(p, 24);
	if (r->quicktime && (size_t)name.p[0] == name.len - 1)
	{
		name = lf_view_u8_from(name, 1);
	}
	t->handler_name = lf_text_trim(lf_text_from_utf8(r->arena, name));
}

static void mp4_read_sample_table(mp4_reader* r, const lf_mp4_box* stbl, mp4_track* t);

typedef struct mp4_table_pass
{
	mp4_track* t;
	bool table;
} mp4_table_pass;

static void mp4_table_child(mp4_reader* r, void* state, const lf_mp4_box* b)
{
	mp4_table_pass* pass = (mp4_table_pass*)state;

	if (b->type != LF_MP4_STBL || pass->table)
	{
		return;
	}
	pass->table = true;
	mp4_read_sample_table(r, b, pass->t);
}

static void mp4_read_media(mp4_reader* r, const lf_mp4_box* mdia, mp4_track* t)
{
	lf_mp4_box_list boxes;
	const lf_mp4_box* header;
	const lf_mp4_box* handler;
	const lf_mp4_box* information;

	mp4_children(r, mdia, 0, &boxes);

	/* The handler comes before the sample descriptions, which it says how to read. */
	header = mp4_first(&boxes, LF_MP4_MDHD);
	handler = mp4_first(&boxes, LF_MP4_HDLR);
	information = mp4_first(&boxes, LF_MP4_MINF);

	if (header != NULL)
	{
		mp4_read_media_header(r, header, t);
	}
	if (handler != NULL)
	{
		mp4_read_handler(r, handler, t);
	}

	if (information != NULL)
	{
		mp4_table_pass pass;

		pass.t = t;
		pass.table = false;
		mp4_each_child(r, information, 0, mp4_table_child, &pass);
	}
}

static void mp4_read_references(mp4_reader* r, const lf_mp4_box* b, mp4_track* t);
static void mp4_read_track_user_data(mp4_reader* r, const lf_mp4_box* b, mp4_track* t);
static void mp4_read_meta(mp4_reader* r, const lf_mp4_box* b, const mp4_target* target);
static void mp4_read_user_data(mp4_reader* r, const lf_mp4_box* b, const mp4_target* target);
static void mp4_read_movie_extends(mp4_reader* r, const lf_mp4_box* b);
static void mp4_read_compressed_movie(mp4_reader* r, const lf_mp4_box* b);

typedef struct mp4_track_pass
{
	mp4_track* t;
	mp4_target target;
	bool header;
	bool media;
} mp4_track_pass;

static void mp4_track_child(mp4_reader* r, void* state, const lf_mp4_box* b)
{
	mp4_track_pass* pass = (mp4_track_pass*)state;

	if (b->type == LF_MP4_TKHD && !pass->header)
	{
		pass->header = true;
		mp4_read_track_header(r, b, pass->t);
	}
	else if (b->type == LF_MP4_MDIA && !pass->media)
	{
		pass->media = true;
		mp4_read_media(r, b, pass->t);
	}
	else if (b->type == LF_MP4_TREF)
	{
		mp4_read_references(r, b, pass->t);
	}
	else if (b->type == LF_MP4_UDTA)
	{
		mp4_read_track_user_data(r, b, pass->t);
	}
	else if (b->type == LF_MP4_META)
	{
		mp4_read_meta(r, b, &pass->target);
	}
}

static void mp4_read_track(mp4_reader* r, const lf_mp4_box* trak)
{
	mp4_track t;
	mp4_track_pass pass;
	mp4_track* slot;

	mp4_track_init(&t);
	pass.t = &t;
	pass.target.file = NULL;
	pass.target.stream = &t.stream;
	pass.header = false;
	pass.media = false;
	mp4_each_child(r, trak, 0, mp4_track_child, &pass);

	t.stream.kind = mp4_kind_of(t.handler, t.entry_type);
	slot = (mp4_track*)lf_draft_push(r->arena, (void**)&r->m->tracks, &r->m->track_count, &r->m->track_cap,
	                                 sizeof *slot, _Alignof(mp4_track));
	if (slot != NULL)
	{
		*slot = t;
	}
}

typedef struct mp4_table_state
{
	mp4_track* t;
	bool descriptions;
	bool times;
	bool sizes;
} mp4_table_state;

static void mp4_read_sample_descriptions(mp4_reader* r, const lf_mp4_box* stsd, mp4_track* t);
static void mp4_read_sample_times(mp4_reader* r, const lf_mp4_box* b, mp4_track* t);
static void mp4_read_video_entry(mp4_reader* r, const lf_mp4_box* entry, mp4_track* t);
static void mp4_read_audio_entry(mp4_reader* r, const lf_mp4_box* entry, uint8_t version, mp4_track* t);
static void mp4_read_subtitle_entry(mp4_reader* r, const lf_mp4_box* entry, mp4_track* t);

static void mp4_sample_table_child(mp4_reader* r, void* state, const lf_mp4_box* b)
{
	mp4_table_state* s = (mp4_table_state*)state;

	if (b->type == LF_MP4_STSD && !s->descriptions)
	{
		s->descriptions = true;
		mp4_read_sample_descriptions(r, b, s->t);
	}
	else if (b->type == LF_MP4_STTS && !s->times)
	{
		s->times = true;
		mp4_read_sample_times(r, b, s->t);
	}
	else if ((b->type == LF_MP4_STSZ || b->type == LF_MP4_STZ2) && !s->sizes)
	{
		/* The count alone: the sizes themselves are never read. */
		s->sizes = true;
		if (lf_mp4_box_payload_size(b) >= 12)
		{
			s->t->sample_count = lf_file_be32(r->f, lf_mp4_box_payload(b) + 8);
		}
	}
}

/* The sample tables, read as each is met: only the first sample description, the time-to-sample table when it is short,
   and the sample count. */
static void mp4_read_sample_table(mp4_reader* r, const lf_mp4_box* stbl, mp4_track* t)
{
	mp4_table_state s;

	s.t = t;
	s.descriptions = false;
	s.times = false;
	s.sizes = false;
	mp4_each_child(r, stbl, 0, mp4_sample_table_child, &s);
}

static void mp4_read_sample_times(mp4_reader* r, const lf_mp4_box* b, mp4_track* t)
{
	uint32_t count;
	dd_view_u8 entries;
	uint64_t samples = 0;
	uint64_t duration = 0;
	size_t i;

	if (lf_mp4_box_payload_size(b) < 8)
	{
		return;
	}

	count = lf_file_be32(r->f, lf_mp4_box_payload(b) + 4);
	if (count == 0 || count > LF_MP4_STTS_MAX_ENTRIES || lf_mp4_box_payload_size(b) - 8 < UINT64_C(8) * count)
	{
		return;
	}

	entries = lf_file_copy(r->f, lf_mp4_box_payload(b) + 8, 8u * count, r->arena);
	if (entries.len != 8u * count)
	{
		return;
	}

	for (i = 0; i < count; ++i)
	{
		const uint32_t n = lf_load_be32(entries.p + 8 * i);
		const uint64_t span = (uint64_t)n * lf_load_be32(entries.p + 8 * i + 4);

		samples += n;
		duration = span > UINT64_MAX - duration ? UINT64_MAX : duration + span;
	}

	t->timed = true;
	t->timed_samples = samples;
	t->timed_duration = duration;
}

static void mp4_read_sample_descriptions(mp4_reader* r, const lf_mp4_box* stsd, mp4_track* t)
{
	uint8_t version;
	lf_mp4_box entry;

	if (lf_mp4_box_payload_size(stsd) < 8)
	{
		return;
	}

	version = lf_file_u8(r->f, lf_mp4_box_payload(stsd));
	t->entry_count = lf_file_be32(r->f, lf_mp4_box_payload(stsd) + 4);
	if (t->entry_count == 0)
	{
		return;
	}
	if (lf_mp4_read_box(r->f, lf_mp4_box_payload(stsd) + 8, lf_mp4_box_end(stsd), &entry) != LF_MP4_HEADER_BOX)
	{
		return;
	}

	t->entry_type = entry.type;
	t->stream.codec_tag = mp4_box_type_text(r->arena, entry.type);

	switch (mp4_kind_of(t->handler, entry.type))
	{
	case LF_MEDIA_STREAM_KIND_VIDEO: mp4_read_video_entry(r, &entry, t); break;
	case LF_MEDIA_STREAM_KIND_AUDIO: mp4_read_audio_entry(r, &entry, version, t); break;
	case LF_MEDIA_STREAM_KIND_SUBTITLE: mp4_read_subtitle_entry(r, &entry, t); break;
	default: break;
	}
}

/* The format an encrypted sample description stands for, from its protection scheme's frma box. */
static bool mp4_original_format(mp4_reader* r, const lf_mp4_box_list* boxes, uint32_t* out)
{
	size_t i;

	for (i = 0; i < boxes->count; ++i)
	{
		const lf_mp4_box* b = &boxes->boxes[i];
		lf_mp4_box_list inner;
		size_t j;

		if (b->type != LF_MP4_SINF)
		{
			continue;
		}

		mp4_children(r, b, 0, &inner);
		for (j = 0; j < inner.count; ++j)
		{
			const lf_mp4_box* frma = &inner.boxes[j];

			if (frma->type == LF_MP4_FRMA && lf_mp4_box_payload_size(frma) >= 4)
			{
				*out = lf_file_be32(r->f, lf_mp4_box_payload(frma));
				return true;
			}
		}
	}

	return false;
}

/* A colr box's nclx (ISO) or nclc (QuickTime) colour: H.273's primaries, transfer and matrix, and in nclx whether the
   range is full. */
typedef struct mp4_colour
{
	lf_video_header header;
	bool states_range;
} mp4_colour;

static uint8_t mp4_colour_code(dd_view_u8 p, size_t at)
{
	const uint16_t value = lf_load_be16(p.p + at);
	return (uint8_t)(value <= 255 ? value : 2);
}

static bool mp4_read_colour(mp4_reader* r, const lf_mp4_box* b, mp4_colour* out)
{
	const dd_view_u8 p = mp4_payload(r, b, 11);
	uint32_t kind;

	if (p.len < 10)
	{
		return false;
	}

	kind = lf_load_be32(p.p);
	if (kind != LF_MP4_COLOUR_NCLX && kind != LF_MP4_COLOUR_NCLC)
	{
		return false;
	}

	lf_video_header_reset(&out->header);
	out->header.color_primaries = mp4_colour_code(p, 4);
	out->header.transfer = mp4_colour_code(p, 6);
	out->header.matrix = mp4_colour_code(p, 8);
	out->states_range = kind == LF_MP4_COLOUR_NCLX && p.len == 11;
	out->header.full_range = out->states_range && (p.p[10] & 0x80) != 0;
	return true;
}

static void mp4_read_video_entry(mp4_reader* r, const lf_mp4_box* entry, mp4_track* t)
{
	lf_media_stream_draft* s = &t->stream;
	lf_video_draft* v = &s->video;
	uint32_t type = entry->type;
	lf_mp4_box_list boxes;
	uint16_t depth = 0;
	uint32_t format = 0;
	bool dolby_vision;
	const char* codec;
	lf_video_header coded;
	bool coded_found = false;
	mp4_colour colour;
	bool has_colour = false;
	dd_string stated_profile = dd_string_make(NULL, 0);
	uint32_t stated_rate = 0;
	uint32_t es_rate = 0;
	size_t i;

	memset(&boxes, 0, sizeof boxes);
	memset(&colour, 0, sizeof colour);
	lf_video_header_reset(&coded);

	/* A visual sample description's fields take 78 bytes. QuickTime puts a colour table after them when its depth calls
	   for a palette and it names no standard one. */
	if (lf_mp4_box_payload_size(entry) >= 78)
	{
		const dd_view_u8 fields = mp4_payload(r, entry, 78);
		uint64_t first = 78;

		if (fields.len == 78)
		{
			v->width = lf_load_be16(fields.p + 24);
			v->height = lf_load_be16(fields.p + 26);
			depth = lf_load_be16(fields.p + 74);

			if (lf_load_be16(fields.p + 76) == 0 && (depth == 1 || depth == 2 || depth == 4 || depth == 8) &&
			    lf_mp4_box_payload_size(entry) - first >= 8)
			{
				const uint32_t last = lf_file_be16(r->f, lf_mp4_box_payload(entry) + first + 6);
				first += 8 + (last <= 255 ? (last + 1u) * 8u : 0u);
			}

			mp4_children(r, entry, first, &boxes);
		}
	}

	if (mp4_original_format(r, &boxes, &format))
	{
		type = format;
	}

	/* Dolby Vision's HEVC shares DVCPRO HD's 'dvh1', and is told apart by its HEVC configuration. */
	dolby_vision = type == LF_MP4_TYPE_DVH1 && mp4_first(&boxes, LF_MP4_HVCC) != NULL;
	codec = type == LF_MP4_TYPE_DVH1 && !dolby_vision ? "dv" : mp4_video_codec_of(type);
	s->codec = mp4_text(r->arena, codec);

	for (i = 0; i < boxes.count; ++i)
	{
		const lf_mp4_box* b = &boxes.boxes[i];

		if (b->type == LF_MP4_AVCC)
		{
			const dd_view_u8 p = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);
			coded_found = lf_parse_avc_config(p, r->arena, &coded) || coded_found;
		}
		else if (b->type == LF_MP4_HVCC)
		{
			const dd_view_u8 p = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);
			coded_found = lf_parse_hevc_config(p, r->arena, &coded) || coded_found;
		}
		else if (b->type == LF_MP4_AV1C)
		{
			const dd_view_u8 p = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);
			coded_found = lf_parse_av1_config(p, r->arena, &coded) || coded_found;
		}
		else if (b->type == LF_MP4_VPCC)
		{
			const dd_view_u8 p = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);
			if (p.len > 4)
			{
				coded_found = lf_parse_vp_config(lf_view_u8_from(p, 4), r->arena, &coded) || coded_found;
			}
		}
		else if (b->type == LF_MP4_ESDS)
		{
			const mp4_decoder_config es = mp4_read_esds(mp4_payload(r, b, LF_MP4_BOX_READ_MAX));
			const char* object;

			if (!es.found)
			{
				continue;
			}

			object = lf_codec_from_object_type(es.object_type);
			if (object[0] != '\0')
			{
				codec = object;
				s->codec = mp4_text(r->arena, codec);
			}
			es_rate = es.average_bit_rate;

			if (strcmp(codec, "mpeg4") == 0)
			{
				coded_found = lf_parse_mpeg4_video(es.specific, r->arena, &coded) || coded_found;
			}
			else if (strcmp(codec, "mpeg2") == 0 || strcmp(codec, "mpeg1") == 0)
			{
				coded_found = lf_parse_mpeg12_video(es.specific, r->arena, &coded) || coded_found;
			}
		}
		else if (b->type == LF_MP4_D263)
		{
			/* Its vendor and decoder version, then H.263's level and profile. */
			const dd_view_u8 p = mp4_payload(r, b, 7);
			if (p.len == 7)
			{
				if (p.p[6] == 0)
				{
					stated_profile = mp4_text(r->arena, "Baseline");
				}
				else
				{
					char text[128];

					(void)snprintf(text, sizeof text, "Profile %" PRIu32, (uint32_t)p.p[6]);
					stated_profile = dd_arena_string(r->arena, dd_string_cstr(text));
				}
			}
		}
		else if (b->type == LF_MP4_COLR)
		{
			mp4_colour c;

			if (mp4_read_colour(r, b, &c))
			{
				colour = c;
				has_colour = true;
			}
		}
		else if (b->type == LF_MP4_PASP)
		{
			const dd_view_u8 p = mp4_payload(r, b, 8);

			if (p.len == 8 && lf_load_be32(p.p) != 0 && lf_load_be32(p.p + 4) != 0)
			{
				v->pixel_aspect_width = lf_load_be32(p.p);
				v->pixel_aspect_height = lf_load_be32(p.p + 4);
			}
		}
		else if (b->type == LF_MP4_BTRT)
		{
			const dd_view_u8 p = mp4_payload(r, b, 12);
			if (p.len == 12)
			{
				stated_rate = lf_load_be32(p.p + 8);
			}
		}
		else if (b->type == LF_MP4_FIEL)
		{
			const dd_view_u8 p = mp4_payload(r, b, 2);
			if (p.len != 0 && p.p[0] == 2)
			{
				v->interlaced = true;
			}
		}
	}

	/* What the codec, and the type and depth of the description, fix of the picture, which its configuration may then
	   say more exactly. */
	{
		lf_video_header base;

		lf_video_header_reset(&base);
		(void)lf_fixed_video_format(codec, &base);

		if (!dolby_vision)
		{
			const lf_video_header picture = mp4_entry_picture(r->arena, type, codec, depth);

			if (picture.chroma != LF_CHROMA_FORMAT_UNKNOWN)
			{
				base.chroma = picture.chroma;
				base.bit_depth = picture.bit_depth;
				base.alpha = picture.alpha;
			}

			if (picture.profile.len != 0)
			{
				base.profile = picture.profile;
			}
		}

		if (stated_profile.len != 0)
		{
			base.profile = stated_profile;
		}

		lf_apply_video_header(&base, v);
		if (coded_found)
		{
			lf_apply_video_header(&coded, v);
		}

		/* The container's colour is what players follow, where the stream says otherwise; nclx states the range too. */
		if (has_colour)
		{
			lf_apply_video_header(&colour.header, v);
			if (colour.states_range)
			{
				v->full_range = colour.header.full_range;
			}
		}

		s->bit_rate = stated_rate != 0 ? stated_rate : es_rate;
	}
}

/* The state of a sound description's boxes, as the lambda that visits them holds it. */
typedef struct mp4_audio_visit
{
	mp4_reader* r;
	dd_view_u8 esds;
	lf_audio_header coded;
	bool coded_found;
	uint32_t stated_rate;
	uint32_t stated_sample_rate;
	uint32_t pcm_size;
} mp4_audio_visit;

static void mp4_visit_audio_box(mp4_audio_visit* v, const lf_mp4_box* b)
{
	mp4_reader* r = v->r;

	if (b->type == LF_MP4_ESDS && v->esds.len == 0)
	{
		v->esds = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);
	}
	else if (b->type == LF_MP4_DAC3)
	{
		const dd_view_u8 p = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);
		v->coded_found = lf_parse_ac3_config(p, r->arena, &v->coded) || v->coded_found;
	}
	else if (b->type == LF_MP4_DEC3)
	{
		const dd_view_u8 p = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);
		v->coded_found = lf_parse_eac3_config(p, r->arena, &v->coded) || v->coded_found;
	}
	else if (b->type == LF_MP4_DOPS)
	{
		const dd_view_u8 head = mp4_opus_head(r->arena, mp4_payload(r, b, LF_MP4_BOX_READ_MAX));
		uint32_t pre_skip = 0;

		v->coded_found = lf_parse_opus_head(head, r->arena, &v->coded, &pre_skip) || v->coded_found;
	}
	else if (b->type == LF_MP4_DFLA)
	{
		/* A full box, then FLAC's metadata blocks, of which the first is STREAMINFO. */
		const dd_view_u8 p = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);
		uint64_t total = 0;

		if (p.len >= 42 && (p.p[4] & 0x7F) == 0 && (p.p[5] << 16 | p.p[6] << 8 | p.p[7]) >= 34)
		{
			v->coded_found = lf_parse_flac_streaminfo(lf_view_u8_sub(p, 8, 34), r->arena, &v->coded, &total) ||
			                 v->coded_found;
		}
	}
	else if (b->type == LF_MP4_ALAC)
	{
		/* The configuration is read from the box's start, its header included, for up to 256 bytes. */
		const size_t n = b->size < 256 ? (size_t)b->size : 256;
		const dd_view_u8 config = lf_file_copy(r->f, b->start, n, r->arena);
		v->coded_found = lf_parse_alac_config(config, r->arena, &v->coded) || v->coded_found;
	}
	else if (b->type == LF_MP4_BTRT)
	{
		const dd_view_u8 p = mp4_payload(r, b, 12);
		if (p.len == 12)
		{
			v->stated_rate = lf_load_be32(p.p + 8);
		}
	}
	else if (b->type == LF_MP4_PCMC)
	{
		/* A full box, the format's flags, then the sample size. */
		const dd_view_u8 p = mp4_payload(r, b, 6);
		if (p.len == 6)
		{
			v->pcm_size = p.p[5];
		}
	}
	else if (b->type == LF_MP4_SRAT)
	{
		const dd_view_u8 p = mp4_payload(r, b, 8);
		if (p.len == 8)
		{
			v->stated_sample_rate = lf_load_be32(p.p + 4);
		}
	}
}

/* The sample format of QuickTime's and ISO's PCM: fixed by the type, or stated by the sound description - its sample
   size, or version 2's flags - or by ISO's pcmC box. */
static void mp4_set_pcm_format(uint32_t type, uint32_t sample_size, uint32_t lpcm_flags, uint32_t pcm_size,
                               lf_audio_draft* a)
{
	uint32_t bits = sample_size;
	bool floating = false;

	if (type == LF_MP4_TYPE_RAW)
	{
		bits = 8;
	}
	else if (type == 0x696E3234u /* in24 */)
	{
		bits = 24;
	}
	else if (type == 0x696E3332u /* in32 */ || type == 0x666C3332u /* fl32 */)
	{
		bits = 32;
	}
	else if (type == 0x666C3634u /* fl64 */)
	{
		bits = 64;
	}
	else if ((type == 0x6970636Du /* ipcm */ || type == 0x6670636Du /* fpcm */) && pcm_size != 0)
	{
		bits = pcm_size;
	}

	if (type == 0x666C3332u /* fl32 */ || type == 0x666C3634u /* fl64 */ || type == 0x6670636Du /* fpcm */)
	{
		floating = true;
	}
	else if (type == 0x6C70636Du /* lpcm */)
	{
		floating = (lpcm_flags & 1) != 0;
	}

	if (bits == 0 || bits > 64)
	{
		return;
	}
	a->bits_per_sample = bits;
	a->float_samples = floating;
}

static void mp4_read_audio_entry(mp4_reader* r, const lf_mp4_box* entry, uint8_t stsd_version, mp4_track* t)
{
	lf_media_stream_draft* s = &t->stream;
	lf_audio_draft* a = &s->audio;
	uint32_t type = entry->type;
	lf_mp4_box_list boxes;
	uint32_t sample_size = 0;
	uint32_t lpcm_flags = 0;
	uint32_t format = 0;
	mp4_audio_visit v;
	const char* codec;
	uint32_t es_rate = 0;
	size_t i;

	memset(&boxes, 0, sizeof boxes);
	memset(&v, 0, sizeof v);
	v.r = r;

	if (lf_mp4_box_payload_size(entry) >= 28)
	{
		const dd_view_u8 fields = mp4_payload(r, entry, 64);
		uint64_t first = 28;

		if (fields.len >= 28)
		{
			const uint16_t version = lf_load_be16(fields.p + 8);

			a->channels = lf_load_be16(fields.p + 16);
			sample_size = lf_load_be16(fields.p + 18);
			a->sample_rate = lf_load_be32(fields.p + 24) >> 16;

			/* QuickTime's sound descriptions add fields in their versions 1 and 2, as FFmpeg reads them unless an ISO
			   sample description box says its entries are ISO's own version 1. */
			if (r->quicktime || stsd_version == 0)
			{
				if (version == 1 && fields.len >= 44)
				{
					first = 44;
				}
				else if (version == 2 && fields.len >= 64)
				{
					const uint64_t bits = (uint64_t)lf_load_be32(fields.p + 32) << 32 | lf_load_be32(fields.p + 36);
					const double rate = mp4_double_of_bits(bits);

					a->sample_rate = rate >= 1 && rate < 4294967295.0 ? (uint32_t)llround(rate) : 0;
					a->channels = lf_load_be32(fields.p + 40);
					sample_size = lf_load_be32(fields.p + 48);
					lpcm_flags = lf_load_be32(fields.p + 52);
					first = 64;
				}
			}

			mp4_children(r, entry, first, &boxes);
		}
	}

	if (mp4_original_format(r, &boxes, &format))
	{
		type = format;
	}
	codec = mp4_audio_codec_of(type);
	s->codec = mp4_text(r->arena, codec);

	/* QuickTime keeps a sound's configuration in a wave box. */
	for (i = 0; i < boxes.count; ++i)
	{
		const lf_mp4_box* b = &boxes.boxes[i];

		if (b->type == LF_MP4_WAVE)
		{
			lf_mp4_box_list inner;
			size_t j;

			mp4_children(r, b, 0, &inner);
			for (j = 0; j < inner.count; ++j)
			{
				mp4_visit_audio_box(&v, &inner.boxes[j]);
			}
		}
		else
		{
			mp4_visit_audio_box(&v, b);
		}
	}

	if (v.stated_sample_rate != 0)
	{
		a->sample_rate = v.stated_sample_rate;
	}

	if (v.esds.len != 0)
	{
		const mp4_decoder_config es = mp4_read_esds(v.esds);

		if (es.found)
		{
			const char* object = lf_codec_from_object_type(es.object_type);
			lf_audio_header config;

			if (object[0] != '\0')
			{
				codec = object;
				s->codec = mp4_text(r->arena, codec);
			}
			es_rate = es.average_bit_rate;

			memset(&config, 0, sizeof config);
			if (strcmp(codec, "aac") == 0 && lf_parse_aac_config(es.specific, r->arena, &config))
			{
				/* AAC whose SBR only its stream signals gives the core's rate, half the rate that plays, which the
				   sample description states. */
				if (config.sample_rate != 0 && a->sample_rate == 2 * config.sample_rate)
				{
					config.sample_rate = a->sample_rate;
				}
				v.coded = config;
				v.coded_found = true;
			}
		}
	}

	if (strcmp(codec, "pcm") == 0)
	{
		mp4_set_pcm_format(type, sample_size, lpcm_flags, v.pcm_size, a);
	}
	if (v.coded_found)
	{
		lf_apply_audio_header(&v.coded, a);
	}
	s->bit_rate = v.stated_rate != 0 ? v.stated_rate : es_rate != 0 ? es_rate : v.coded.bit_rate;
}

static void mp4_read_subtitle_entry(mp4_reader* r, const lf_mp4_box* entry, mp4_track* t)
{
	lf_media_stream_draft* s = &t->stream;
	lf_mp4_box_list boxes;
	size_t i;

	s->codec = mp4_text(r->arena, mp4_codec_of(mp4_subtitle_types, entry->type));
	if (entry->type != LF_MP4_TYPE_MP4S)
	{
		return;
	}

	/* An MPEG-4 systems stream, as DVD subpictures are carried, names its codec in an esds box. */
	mp4_children(r, entry, 8, &boxes);
	for (i = 0; i < boxes.count; ++i)
	{
		const lf_mp4_box* b = &boxes.boxes[i];

		if (b->type != LF_MP4_ESDS)
		{
			continue;
		}

		{
			const mp4_decoder_config es = mp4_read_esds(mp4_payload(r, b, LF_MP4_BOX_READ_MAX));
			const char* object = lf_codec_from_object_type(es.object_type);

			if (es.found && object[0] != '\0')
			{
				s->codec = mp4_text(r->arena, object);
			}
		}
		break;
	}
}

static void mp4_read_references_child(mp4_reader* r, void* state, const lf_mp4_box* b)
{
	mp4_track* t = (mp4_track*)state;

	if (b->type != LF_MP4_CHAP)
	{
		return;
	}
	{
		const dd_view_u8 p = mp4_payload(r, b, 4 * 256);
		size_t i;

		for (i = 0; i + 4 <= p.len; i += 4)
		{
			uint32_t* slot = (uint32_t*)lf_draft_push(r->arena, (void**)&t->chapters, &t->chapter_count,
			                                          &t->chapter_cap, sizeof(uint32_t), _Alignof(uint32_t));
			if (slot != NULL)
			{
				*slot = lf_load_be32(p.p + i);
			}
		}
	}
}

static void mp4_read_references(mp4_reader* r, const lf_mp4_box* tref, mp4_track* t)
{
	mp4_each_child(r, tref, 0, mp4_read_references_child, t);
}

typedef struct mp4_text_atom
{
	dd_string text;
	dd_string language;
} mp4_text_atom;

/* A QuickTime user data text atom: a list of strings, each after its length and language, of which the first is read,
   as FFmpeg reads it. An atom too short for that is its text alone. Nothing for an atom whose text holds control
   characters, which is binary. */
static bool mp4_read_text_atom(mp4_reader* r, const lf_mp4_box* b, mp4_text_atom* atom)
{
	const dd_view_u8 p = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);

	if (p.len >= 4 && (size_t)lf_load_be16(p.p) <= p.len - 4)
	{
		const uint16_t code = lf_load_be16(p.p + 2);
		const dd_view_u8 text = lf_view_u8_sub(p, 4, lf_load_be16(p.p));

		/* A Macintosh language code, or none, means Mac OS Roman; a packed code, UTF-8. */
		atom->text = code < 0x400 || code == 0x7FFF ? mp4_mac_roman_text(r->arena, text)
		                                            : lf_text_from_utf8(r->arena, text);
		atom->language = mp4_language_name(r->arena, code);
	}
	else
	{
		atom->text = lf_text_from_utf8(r->arena, p);
		atom->language = dd_string_make(NULL, 0);
	}

	return mp4_plain_text(atom->text);
}

/* A track's role, as DASH names roles: commentary, or a description for those who cannot see. */
static void mp4_read_kind(mp4_reader* r, const lf_mp4_box* b, mp4_track* t)
{
	const dd_view_u8 p = mp4_payload(r, b, 1024);
	dd_view_u8 strings;
	dd_view_u8 value;
	size_t end = 0;
	size_t n = 0;

	if (p.len <= 4)
	{
		return;
	}

	strings = lf_view_u8_from(p, 4);
	while (end < strings.len && strings.p[end] != 0)
	{
		++end;
	}
	if (end == strings.len)
	{
		return;
	}
	if (!dd_string_eq(lf_string_make(strings.p, end), (dd_string)DD_STR("urn:mpeg:dash:role:2011")))
	{
		return;
	}

	value = lf_view_u8_from(strings, end + 1);
	while (n < value.len && value.p[n] != 0)
	{
		++n;
	}
	value = lf_view_u8_sub(value, 0, n);

	if (dd_string_eq(lf_string_make(value.p, value.len), (dd_string)DD_STR("commentary")))
	{
		t->stream.commentary = true;
	}
	else if (dd_string_eq(lf_string_make(value.p, value.len), (dd_string)DD_STR("description")))
	{
		t->stream.audio_description = true;
	}
}

typedef struct mp4_track_data_pass
{
	mp4_track* t;
	mp4_target target;
} mp4_track_data_pass;

static void mp4_track_user_data_child(mp4_reader* r, void* state, const lf_mp4_box* b)
{
	mp4_track_data_pass* pass = (mp4_track_data_pass*)state;
	mp4_text_atom atom;

	if (b->type == LF_MP4_KIND)
	{
		mp4_read_kind(r, b, pass->t);
		return;
	}

	if (b->type != LF_MP4_NAME && !mp4_copyright_named(b->type))
	{
		return;
	}
	if (!mp4_read_text_atom(r, b, &atom))
	{
		return;
	}

	mp4_add_tag(r, &pass->target, LF_TAG_FAMILY_QUICKTIME, mp4_box_type_text(r->arena, b->type), atom.text,
	            atom.language);

	/* A track's name is its title, or failing one its ©nam. */
	if (b->type == LF_MP4_NAME || (b->type == 0xA96E616Du /* \xA9nam */ && pass->t->stream.title.len == 0))
	{
		pass->t->stream.title = lf_text_trim(atom.text);
	}
}

static void mp4_read_track_user_data(mp4_reader* r, const lf_mp4_box* udta, mp4_track* t)
{
	mp4_track_data_pass pass;

	pass.t = t;
	pass.target.file = NULL;
	pass.target.stream = &t->stream;
	mp4_each_child(r, udta, 0, mp4_track_user_data_child, &pass);
}

/* Whether a box is a 3GPP asset: one whose text, after a full box and a packed language, lies in its payload. */
static bool mp4_asset_box(uint32_t type)
{
	return type == LF_MP4_GPP_TITL || type == LF_MP4_GPP_AUTH || type == LF_MP4_GPP_PERF || type == LF_MP4_GPP_GNRE ||
	       type == LF_MP4_GPP_DSCP || type == LF_MP4_CPRT || type == LF_MP4_GPP_ALBM || type == LF_MP4_GPP_YRRC ||
	       type == LF_MP4_GPP_LOCI || type == LF_MP4_GPP_KYWD;
}

/* A 3GPP asset box (TS 26.244): a full box, a packed language, then a string - but for the recording year, a number
   alone, and a place, whose coordinates follow its name. */
static void mp4_read_asset(mp4_reader* r, const lf_mp4_box* b, const mp4_target* target)
{
	const dd_view_u8 p = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);
	dd_string key;
	dd_string language;
	dd_view_u8 rest;
	size_t used = 0;

	if (p.len < 6)
	{
		return;
	}

	key = mp4_box_type_text(r->arena, b->type);

	if (b->type == LF_MP4_GPP_YRRC)
	{
		char text[128];

		(void)snprintf(text, sizeof text, "%" PRIu32, (uint32_t)lf_load_be16(p.p + 4));
		mp4_add_tag(r, target, LF_TAG_FAMILY_QUICKTIME, key, dd_arena_string(r->arena, dd_string_cstr(text)),
		            dd_string_make(NULL, 0));
		return;
	}

	language = mp4_language_name(r->arena, lf_load_be16(p.p + 4));
	rest = lf_view_u8_from(p, 6);

	if (b->type == LF_MP4_GPP_LOCI)
	{
		const dd_string place = mp4_asset_string(r->arena, rest, &used);
		mp4_cursor c = mp4_cursor_make(lf_view_u8_from(rest, used));
		double longitude;
		double latitude;
		double altitude;

		mp4_skip(&c, 1); /* role */
		longitude = mp4_s32(&c) / 65536.0;
		latitude = mp4_s32(&c) / 65536.0;
		altitude = mp4_s32(&c) / 65536.0;
		if (!c.failed)
		{
			mp4_add_tag(r, target, LF_TAG_FAMILY_QUICKTIME, key,
			            mp4_location_text(r->arena, latitude, longitude, altitude, place), language);
		}
		return;
	}

	if (b->type == LF_MP4_GPP_KYWD)
	{
		mp4_cursor c = mp4_cursor_make(rest);
		const uint8_t count = mp4_u8(&c);
		uint32_t i;

		for (i = 0; i < count; ++i)
		{
			const uint8_t length = mp4_u8(&c);
			const dd_view_u8 keyword = mp4_take(&c, length);

			if (c.failed)
			{
				break;
			}
			mp4_add_tag(r, target, LF_TAG_FAMILY_QUICKTIME, key, mp4_asset_string(r->arena, keyword, &used), language);
		}
		return;
	}

	mp4_add_tag(r, target, LF_TAG_FAMILY_QUICKTIME, key, mp4_asset_string(r->arena, rest, &used), language);
}

typedef struct mp4_xtra_pass
{
	mp4_reader* r;
	const mp4_target* target;
	dd_string name;
} mp4_xtra_pass;

static void mp4_xtra_value_child(void* ctx, const lf_mp4_xtra_value* value)
{
	mp4_xtra_pass* pass = (mp4_xtra_pass*)ctx;

	mp4_add_tag(pass->r, pass->target, LF_TAG_FAMILY_ASF, pass->name, mp4_xtra_text(pass->r->arena, value),
	            dd_string_make(NULL, 0));
}

static void mp4_xtra_entry_child(void* ctx, const lf_mp4_xtra_entry* entry)
{
	mp4_xtra_pass* outer = (mp4_xtra_pass*)ctx;
	mp4_xtra_pass pass;
	size_t n = 0;

	/* The name, up to its first NUL. */
	while (n < entry->name.len && entry->name.p[n] != 0)
	{
		++n;
	}
	if (n == 0)
	{
		return;
	}

	pass = *outer;
	pass.name = lf_string_make(entry->name.p, n);
	lf_mp4_for_each_xtra_value(entry, mp4_xtra_value_child, &pass);
}

/* The Xtra box Windows keeps tags and a rating in: each entry's values, under its name. */
static void mp4_read_xtra(mp4_reader* r, const lf_mp4_box* b, const mp4_target* target)
{
	const dd_view_u8 content = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);
	mp4_xtra_pass pass;

	pass.r = r;
	pass.target = target;
	pass.name = dd_string_make(NULL, 0);
	lf_mp4_for_each_xtra_entry(content, mp4_xtra_entry_child, &pass);
}

static void mp4_user_data_child(mp4_reader* r, void* state, const lf_mp4_box* b)
{
	const mp4_target* target = ((const mp4_target_pass*)state)->target;

	if (mp4_copyright_named(b->type) || b->type == LF_MP4_NAME || b->type == 0x6D616E75u /* manu */ ||
	    b->type == 0x6D6F646Cu /* modl */ || b->type == 0x6B657977u /* keyw */)
	{
		mp4_text_atom atom;

		if (mp4_read_text_atom(r, b, &atom))
		{
			mp4_add_tag(r, target, LF_TAG_FAMILY_QUICKTIME, mp4_box_type_text(r->arena, b->type), atom.text,
			            atom.language);
		}
	}
	else if (mp4_asset_box(b->type))
	{
		mp4_read_asset(r, b, target);
	}
	else if (b->type == LF_MP4_META)
	{
		mp4_read_meta(r, b, target);
	}
	else if (b->type == LF_MP4_XTRA)
	{
		mp4_read_xtra(r, b, target);
	}
}

static void mp4_read_user_data(mp4_reader* r, const lf_mp4_box* udta, const mp4_target* target)
{
	mp4_target_pass pass;

	pass.target = target;
	mp4_each_child(r, udta, 0, mp4_user_data_child, &pass);
}

/* The keys an 'mdta' handler names its items by, in order. A key outside the mdta namespace is left unnamed, as FFmpeg
   leaves it. */
typedef struct mp4_keys
{
	dd_string* names;
	size_t count;
	size_t cap;
} mp4_keys;

static void mp4_read_keys(mp4_reader* r, const lf_mp4_box* b, mp4_keys* keys)
{
	const dd_view_u8 p = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);
	mp4_cursor c = mp4_cursor_make(p);
	uint32_t count;
	uint32_t i;

	mp4_skip(&c, 4);
	count = mp4_u32(&c);

	for (i = 0; i < count && mp4_cursor_remaining(&c) >= 8; ++i)
	{
		const uint32_t size = mp4_u32(&c);
		const uint32_t space = mp4_u32(&c);
		dd_view_u8 name;
		dd_string* slot;

		if (size < 8)
		{
			break;
		}

		name = mp4_take(&c, size - 8);
		if (c.failed)
		{
			break;
		}

		slot = (dd_string*)lf_draft_push(r->arena, (void**)&keys->names, &keys->count, &keys->cap, sizeof *slot,
		                                 _Alignof(dd_string));
		if (slot != NULL)
		{
			*slot = space == LF_MP4_HANDLER_MDTA ? lf_text_from_utf8(r->arena, name) : dd_string_make(NULL, 0);
		}
	}
}

/* A data box: its type, its locale - a country, then a language, of which none means any - then its value. */
static void mp4_read_data(mp4_reader* r, const lf_mp4_box* data, dd_string key, uint32_t item, lf_tag_family family,
                          const mp4_target* target)
{
	const uint32_t type = lf_file_be32(r->f, lf_mp4_box_payload(data));
	const uint16_t language = (uint16_t)lf_file_be32(r->f, lf_mp4_box_payload(data) + 4);
	const uint64_t size = lf_mp4_box_payload_size(data) - 8;
	dd_string text;

	if (size <= LF_MP4_BOX_READ_MAX)
	{
		const dd_view_u8 value = lf_file_copy(r->f, lf_mp4_box_payload(data) + 8, (size_t)size, r->arena);
		text = mp4_data_text(r->arena, type, value, item);
	}
	else
	{
		text = mp4_binary_text(r->arena, (size_t)size);
	}

	mp4_add_tag(r, target, family, key, text,
	            language == 0 ? dd_string_make(NULL, 0) : mp4_language_name(r->arena, language));
}

/* Cover art, located where its data box holds the image, and named by the box's type. */
static void mp4_add_picture(mp4_reader* r, const lf_mp4_box* data, const mp4_target* target)
{
	lf_media_picture_draft picture;
	lf_media_picture_draft* slot;

	if (target->file == NULL || !r->in_file || lf_mp4_box_payload_size(data) <= 8)
	{
		return;
	}

	memset(&picture, 0, sizeof picture);
	picture.type = 3; /* A covr atom states no picture type: it is cover art, the front cover (3). */
	picture.location.offset = lf_mp4_box_payload(data) + 8;
	picture.location.size = lf_mp4_box_payload_size(data) - 8;
	picture.mime_type = dd_string_make(NULL, 0);
	picture.description = dd_string_make(NULL, 0);

	switch (lf_file_be32(r->f, lf_mp4_box_payload(data)))
	{
	case 13: picture.mime_type = mp4_text(r->arena, "image/jpeg"); break;
	case 14: picture.mime_type = mp4_text(r->arena, "image/png"); break;
	case 27: picture.mime_type = mp4_text(r->arena, "image/bmp"); break;
	default: break;
	}

	slot = (lf_media_picture_draft*)lf_draft_push(r->arena, (void**)&target->file->pictures,
	                                              &target->file->picture_count, &target->file->picture_cap,
	                                              sizeof *slot, _Alignof(lf_media_picture_draft));
	if (slot != NULL)
	{
		*slot = picture;
	}
}

typedef struct mp4_item_pass
{
	dd_string key;
	uint32_t item;
	const mp4_target* target;
} mp4_item_pass;

static void mp4_item_data_child(mp4_reader* r, void* state, const lf_mp4_box* data)
{
	const mp4_item_pass* pass = (const mp4_item_pass*)state;

	if (data->type != LF_MP4_DATA || lf_mp4_box_payload_size(data) < 8)
	{
		return;
	}

	if (pass->item == LF_MP4_ITEM_COVR)
	{
		mp4_add_picture(r, data, pass->target);
	}
	else
	{
		mp4_read_data(r, data, pass->key, pass->item, LF_TAG_FAMILY_ITUNES, pass->target);
	}
}

static void mp4_read_free_form_item(mp4_reader* r, const lf_mp4_box* item, const mp4_target* target);

/* An iTunes item list: each item named by its type, holding data boxes. */
static void mp4_item_child(mp4_reader* r, void* state, const lf_mp4_box* item)
{
	const mp4_target* target = ((const mp4_target_pass*)state)->target;
	mp4_item_pass pass;

	if (item->type == LF_MP4_ITEM_FREE_FORM)
	{
		mp4_read_free_form_item(r, item, target);
		return;
	}

	pass.key = mp4_box_type_text(r->arena, item->type);

	/* An item too short to hold a data box holds its value bare, as some writers left one and FFmpeg reads it. */
	if (lf_mp4_box_payload_size(item) <= 8)
	{
		mp4_add_tag(r, target, LF_TAG_FAMILY_ITUNES, pass.key,
		            mp4_implicit_value(r->arena, item->type, mp4_payload(r, item, LF_MP4_BOX_READ_MAX)),
		            dd_string_make(NULL, 0));
		return;
	}

	pass.item = item->type;
	pass.target = target;
	mp4_each_child(r, item, 0, mp4_item_data_child, &pass);
}

static void mp4_read_items(mp4_reader* r, const lf_mp4_box* ilst, const mp4_target* target)
{
	mp4_target_pass pass;

	pass.target = target;
	mp4_each_child(r, ilst, 0, mp4_item_child, &pass);
}

/* A free-form item, named by its mean and name boxes: "----:com.apple.iTunes:iTunSMPB". */
typedef struct mp4_free_form
{
	dd_string mean;
	dd_string name;
	const mp4_target* target;
} mp4_free_form;

static void mp4_free_form_child(mp4_reader* r, void* state, const lf_mp4_box* b)
{
	mp4_free_form* ff = (mp4_free_form*)state;

	if (b->type == LF_MP4_MEAN && lf_mp4_box_payload_size(b) > 4)
	{
		const dd_view_u8 p = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);
		if (p.len >= 4)
		{
			ff->mean = lf_text_from_utf8(r->arena, lf_view_u8_from(p, 4));
		}
	}
	else if (b->type == LF_MP4_NAME && lf_mp4_box_payload_size(b) > 4)
	{
		const dd_view_u8 p = mp4_payload(r, b, LF_MP4_BOX_READ_MAX);
		if (p.len >= 4)
		{
			ff->name = lf_text_from_utf8(r->arena, lf_view_u8_from(p, 4));
		}
	}
	else if (b->type == LF_MP4_DATA && lf_mp4_box_payload_size(b) >= 8 && ff->name.len != 0)
	{
		const dd_string key = mp4_join(r->arena, mp4_join(r->arena, mp4_text(r->arena, "----:"), ff->mean),
		                               mp4_join(r->arena, mp4_text(r->arena, ":"), ff->name));
		mp4_read_data(r, b, key, 0, LF_TAG_FAMILY_ITUNES, ff->target);
	}
}

static void mp4_read_free_form_item(mp4_reader* r, const lf_mp4_box* item, const mp4_target* target)
{
	mp4_free_form ff;

	ff.mean = dd_string_make(NULL, 0);
	ff.name = dd_string_make(NULL, 0);
	ff.target = target;
	mp4_each_child(r, item, 0, mp4_free_form_child, &ff);
}

/* A QuickTime metadata item list: each item named by its key's place in the keys box, counted from one. */
typedef struct mp4_keyed_pass
{
	const mp4_keys* keys;
	const mp4_target* target;
} mp4_keyed_pass;

typedef struct mp4_keyed_data
{
	dd_string key;
	const mp4_target* target;
} mp4_keyed_data;

static void mp4_keyed_data_child(mp4_reader* r, void* state, const lf_mp4_box* data)
{
	const mp4_keyed_data* kd = (const mp4_keyed_data*)state;

	if (data->type != LF_MP4_DATA || lf_mp4_box_payload_size(data) < 8)
	{
		return;
	}

	if (dd_string_eq(kd->key, (dd_string)DD_STR("com.apple.quicktime.artwork")))
	{
		mp4_add_picture(r, data, kd->target);
	}
	else
	{
		mp4_read_data(r, data, kd->key, 0, LF_TAG_FAMILY_QUICKTIME, kd->target);
	}
}

static void mp4_keyed_item_child(mp4_reader* r, void* state, const lf_mp4_box* item)
{
	const mp4_keyed_pass* pass = (const mp4_keyed_pass*)state;
	mp4_keyed_data kd;

	if (item->type == 0 || item->type > pass->keys->count || pass->keys->names[item->type - 1].len == 0)
	{
		return;
	}

	kd.key = pass->keys->names[item->type - 1];
	kd.target = pass->target;
	mp4_each_child(r, item, 0, mp4_keyed_data_child, &kd);
}

static void mp4_read_keyed_items(mp4_reader* r, const lf_mp4_box* ilst, const mp4_keys* keys, const mp4_target* target)
{
	mp4_keyed_pass pass;

	pass.keys = keys;
	pass.target = target;
	mp4_each_child(r, ilst, 0, mp4_keyed_item_child, &pass);
}

/* The meta box's handler, keys and item lists, read as each is met. */
typedef struct mp4_meta_pass
{
	const mp4_target* target;
	uint32_t handler;
	bool has_keys;
	mp4_keys keys;
} mp4_meta_pass;

static void mp4_meta_child(mp4_reader* r, void* state, const lf_mp4_box* b)
{
	mp4_meta_pass* m = (mp4_meta_pass*)state;

	if (b->type == LF_MP4_HDLR && m->handler == 0)
	{
		if (lf_mp4_box_payload_size(b) >= 12)
		{
			m->handler = lf_file_be32(r->f, lf_mp4_box_payload(b) + 8);
		}
	}
	else if (b->type == LF_MP4_KEYS && m->handler == LF_MP4_HANDLER_MDTA && !m->has_keys)
	{
		mp4_read_keys(r, b, &m->keys);
		m->has_keys = true;
	}
	else if (b->type == LF_MP4_ILST && m->handler == LF_MP4_HANDLER_MDIR)
	{
		mp4_read_items(r, b, m->target);
	}
	else if (b->type == LF_MP4_ILST && m->has_keys)
	{
		mp4_read_keyed_items(r, b, &m->keys, m->target);
	}
}

static void mp4_read_meta(mp4_reader* r, const lf_mp4_box* meta, const mp4_target* target)
{
	uint64_t skip = 0;
	mp4_meta_pass m;

	/* ISO's meta box is a full box; QuickTime's is not, and begins with its handler. */
	if (lf_mp4_box_payload_size(meta) >= 12 && lf_file_be32(r->f, lf_mp4_box_payload(meta) + 8) == LF_MP4_HDLR)
	{
		skip = 4;
	}
	else if (lf_mp4_box_payload_size(meta) < 8 || lf_file_be32(r->f, lf_mp4_box_payload(meta) + 4) != LF_MP4_HDLR)
	{
		return;
	}

	memset(&m, 0, sizeof m);
	m.target = target;
	mp4_each_child(r, meta, skip, mp4_meta_child, &m);
}

static void mp4_movie_extends_child(mp4_reader* r, void* state, const lf_mp4_box* b)
{
	const dd_view_u8 p = mp4_payload(r, b, 24);
	size_t i;

	(void)state;
	if (b->type == LF_MP4_MEHD && p.len >= 8)
	{
		if (p.p[0] == 1 && p.len >= 12)
		{
			r->m->fragment_duration = (uint64_t)lf_load_be32(p.p + 4) << 32 | lf_load_be32(p.p + 8);
		}
		else if (p.p[0] == 0)
		{
			r->m->fragment_duration = lf_load_be32(p.p + 4);
		}
	}
	else if (b->type == LF_MP4_TREX && p.len >= 16 && r->m->default_count < LF_MP4_TRACKS_MAX)
	{
		const uint32_t track = lf_load_be32(p.p + 4);
		const uint32_t duration = lf_load_be32(p.p + 12);

		for (i = 0; i < r->m->default_count; ++i)
		{
			if (r->m->default_durations[i].track == track)
			{
				break;
			}
		}

		if (i < r->m->default_count)
		{
			r->m->default_durations[i].duration = duration;
		}
		else
		{
			mp4_default_duration* slot = (mp4_default_duration*)lf_draft_push(r->arena,
			                                                                  (void**)&r->m->default_durations,
			                                                                  &r->m->default_count, &r->m->default_cap,
			                                                                  sizeof *slot,
			                                                                  _Alignof(mp4_default_duration));
			if (slot != NULL)
			{
				slot->track = track;
				slot->duration = duration;
			}
		}
	}
}

static void mp4_read_movie_extends(mp4_reader* r, const lf_mp4_box* mvex)
{
	r->m->extends = true;
	mp4_each_child(r, mvex, 0, mp4_movie_extends_child, NULL);
}

/* The movie box's boxes, as its walk passes them: the header, the tracks, the user data, the metadata, the movie
   extends box and a compressed movie. Each box the list keeps is read as it is met. */
typedef struct mp4_movie_pass
{
	mp4_reader* r;
	lf_mp4_box_list* listed;
	size_t cap;
	bool header;
} mp4_movie_pass;

static void mp4_movie_visit(void* ctx, const lf_mp4_box* b)
{
	mp4_movie_pass* pass = (mp4_movie_pass*)ctx;
	mp4_reader* r = pass->r;
	lf_mp4_box* slot;

	if (b->type == LF_MP4_UDTA && !pass->listed->has_first_user_data)
	{
		pass->listed->has_first_user_data = true;
		pass->listed->first_user_data = *b;
	}

	if (pass->listed->count >= LF_MP4_LIST_MAX)
	{
		return;
	}

	slot = (lf_mp4_box*)lf_draft_push(r->arena, (void**)&pass->listed->boxes, &pass->listed->count, &pass->cap,
	                                  sizeof *slot, _Alignof(lf_mp4_box));
	if (slot != NULL)
	{
		*slot = *b;
	}

	if (b->type == LF_MP4_MVHD && !pass->header)
	{
		pass->header = true;
		mp4_read_movie_header(r, b);
	}
	else if (b->type == LF_MP4_TRAK && r->m->track_count < LF_MP4_TRACKS_MAX)
	{
		mp4_read_track(r, b);
	}
	else if (b->type == LF_MP4_UDTA)
	{
		const mp4_target file = {r->out, NULL};

		mp4_read_user_data(r, b, &file);
	}
	else if (b->type == LF_MP4_META)
	{
		const mp4_target file = {r->out, NULL};

		mp4_read_meta(r, b, &file);
	}
	else if (b->type == LF_MP4_MVEX)
	{
		mp4_read_movie_extends(r, b);
	}
	else if (b->type == LF_MP4_CMOV && r->in_file)
	{
		mp4_read_compressed_movie(r, b);
	}
}

/* Reads a movie box's boxes into the movie and the scan's tags, leaving in listed what the list keeps, as
   lf_mp4_list_boxes does. */
static void mp4_read_movie(mp4_reader* r, const lf_mp4_box* moov, lf_mp4_box_list* listed)
{
	mp4_movie_pass pass;
	lf_mp4_list_end how;

	memset(listed, 0, sizeof *listed);
	pass.r = r;
	pass.listed = listed;
	pass.cap = 0;
	pass.header = false;

	how = lf_mp4_for_each_box(r->f, lf_mp4_box_payload(moov), lf_mp4_box_end(moov), mp4_movie_visit, &pass);
	listed->terminator = how == LF_MP4_LIST_TERMINATOR;
	listed->damaged = how == LF_MP4_LIST_DAMAGED;
}

/* A compressed movie, as QuickTime wrote from version 3: the movie box deflated in a cmvd box. A compressed movie is
   read from memory, where what it holds cannot be located in the file. */
static void mp4_read_compressed_movie(mp4_reader* r, const lf_mp4_box* cmov)
{
	lf_mp4_box_list boxes;
	lf_mp4_box_list listed;
	uint32_t method = 0;
	const lf_mp4_box* data = NULL;
	size_t i;
	uint32_t size;
	dd_view_u8 inflated;
	lf_file inner;
	mp4_reader inner_r;
	lf_mp4_box moov;

	mp4_children(r, cmov, 0, &boxes);
	for (i = 0; i < boxes.count; ++i)
	{
		const lf_mp4_box* b = &boxes.boxes[i];

		if (b->type == LF_MP4_DCOM && lf_mp4_box_payload_size(b) >= 4)
		{
			method = lf_file_be32(r->f, lf_mp4_box_payload(b));
		}
		else if (b->type == LF_MP4_CMVD && data == NULL)
		{
			data = b;
		}
	}

	if (method != 0x7A6C6962u /* zlib */ || data == NULL || lf_mp4_box_payload_size(data) < 4 ||
	    lf_mp4_box_payload_size(data) - 4 > LF_MP4_CMOV_MAX)
	{
		return;
	}

	size = lf_file_be32(r->f, lf_mp4_box_payload(data));
	if (size < 8 || size > LF_MP4_CMOV_MAX)
	{
		return;
	}

	{
		const dd_view_u8 in = lf_file_copy(r->f, lf_mp4_box_payload(data) + 4,
		                                   (size_t)(lf_mp4_box_payload_size(data) - 4), r->arena);
		if (!lf_zlib_inflate(in, r->arena, size, &inflated))
		{
			return;
		}
	}

	lf_file_init_memory(&inner, inflated);
	if (lf_mp4_read_box(&inner, 0, inner.size, &moov) != LF_MP4_HEADER_BOX || moov.type != LF_MP4_MOOV)
	{
		return;
	}

	inner_r = *r;
	inner_r.f = &inner;
	inner_r.in_file = false;
	mp4_read_movie(&inner_r, &moov, &listed);
}

/* ---- The scan
   ------------------------------------------------------------------------------------------------------- */

/* A track's segment index times, by its id: the span its references cover, in seconds. */
typedef struct mp4_index
{
	uint32_t id;
	double start;
	double end;
} mp4_index;

/* The whole scan: the reader, what the walk of the top-level boxes has found, the movie and its segment indexes. */
typedef struct mp4_scan
{
	mp4_reader r;
	lf_scan_intent intent;
	bool has_ftyp;
	lf_mp4_box ftyp;
	bool ftyp_quicktime;
	bool has_moov;
	lf_mp4_box moov;
	/* The last XMP uuid box, which read_packet takes. */
	bool has_xmp_uuid;
	lf_mp4_box xmp_uuid;
	uint32_t minor_version;
	uint32_t* brands;
	size_t brand_count;
	size_t brand_cap;
	mp4_movie movie;
	uint64_t fragments;
	mp4_index* indexed;
	size_t indexed_count;
	size_t indexed_cap;
	uint64_t box_count;
	lf_mp4_box* listed;
	size_t listed_count;
	size_t listed_cap;
} mp4_scan;

static dd_status mp4_fail(lf_media_draft* out, dd_status status, const char* text)
{
	out->error_status = status;
	out->error_text = dd_string_cstr(text);
	return status;
}

static dd_status mp4_scan_failed(lf_media_context* context, dd_status status)
{
	const char* text = "the scan ran out of memory";

	if (!lf_file_ok(context->file))
	{
		status = context->file->failed;
	}
	if (status == DD_OK || status == DD_MALFORMED)
	{
		return status;
	}
	if (status == DD_TRUNCATED)
	{
		text = "read past the end of the file";
	}
	else if (status == DD_IO)
	{
		text = "the file could not be read";
	}
	else if (status == DD_TOO_LARGE)
	{
		text = "read too large to hold";
	}
	return mp4_fail(context->out, status, text);
}

/* Whether the file is QuickTime: judged from its file type box when it has one, else from its first boxes. */
static bool mp4_quicktime(mp4_scan* s)
{
	return s->has_ftyp ? s->ftyp_quicktime : lf_mp4_is_quicktime(s->r.f, NULL);
}

static void mp4_read_file_type(mp4_scan* s, const lf_mp4_box* b)
{
	const uint64_t n = lf_mp4_box_payload_size(b) < 4 * 64 ? lf_mp4_box_payload_size(b) : 4 * 64;
	dd_view_u8 p;
	size_t i;

	/* Judged now, while the box is at hand, rather than read again from the start of the file. */
	s->ftyp_quicktime = lf_mp4_is_quicktime(s->r.f, b);
	if (lf_mp4_box_payload_size(b) < 4)
	{
		return;
	}

	p = lf_file_copy(s->r.f, lf_mp4_box_payload(b), (size_t)n, s->r.arena);
	if (p.len < 4)
	{
		return;
	}

	s->r.out->brand = mp4_box_type_text(s->r.arena, lf_load_be32(p.p));
	if (p.len >= 8)
	{
		s->minor_version = lf_load_be32(p.p + 4);
	}
	for (i = 8; i + 4 <= p.len; i += 4)
	{
		uint32_t* slot = (uint32_t*)lf_draft_push(s->r.arena, (void**)&s->brands, &s->brand_count, &s->brand_cap,
		                                          sizeof *slot, _Alignof(uint32_t));
		if (slot != NULL)
		{
			*slot = lf_load_be32(p.p + i);
		}
	}
}

static mp4_index* mp4_find_index(mp4_scan* s, uint32_t id)
{
	size_t i;

	for (i = 0; i < s->indexed_count; ++i)
	{
		if (s->indexed[i].id == id)
		{
			return &s->indexed[i];
		}
	}
	return NULL;
}

/* A segment index: the time its references span, from the earliest presentation time. */
static void mp4_read_segment_index(mp4_scan* s, const lf_mp4_box* b)
{
	const uint64_t n = lf_mp4_box_payload_size(b) < LF_MP4_BOX_READ_MAX ? lf_mp4_box_payload_size(b)
	                                                                    : LF_MP4_BOX_READ_MAX;
	const dd_view_u8 p = lf_file_copy(s->r.f, lf_mp4_box_payload(b), (size_t)n, s->r.arena);
	mp4_cursor c = mp4_cursor_make(p);
	uint8_t version;
	uint32_t id;
	uint32_t timescale;
	uint64_t earliest;
	uint32_t count;
	uint32_t i;
	uint64_t total = 0;
	double start;
	double end;
	mp4_index* found;

	version = mp4_u8(&c);
	mp4_skip(&c, 3);
	id = mp4_u32(&c);
	timescale = mp4_u32(&c);
	earliest = version == 1 ? mp4_u64(&c) : mp4_u32(&c);
	mp4_skip(&c, (version == 1 ? 8 : 4) + 2); /* the first offset, and reserved */
	count = mp4_u16(&c);
	if (c.failed || timescale == 0)
	{
		return;
	}

	for (i = 0; i < count; ++i)
	{
		mp4_skip(&c, 4); /* the reference's type and size */
		total += mp4_u32(&c);
		mp4_skip(&c, 4); /* its stream access point */
	}
	if (c.failed)
	{
		return;
	}

	found = mp4_find_index(s, id);
	if (found == NULL && s->indexed_count >= LF_MP4_TRACKS_MAX)
	{
		return;
	}

	start = (double)earliest / timescale;
	end = ((double)earliest + (double)total) / timescale;

	if (found != NULL)
	{
		if (start < found->start)
		{
			found->start = start;
		}
		if (end > found->end)
		{
			found->end = end;
		}
	}
	else
	{
		mp4_index* slot = (mp4_index*)lf_draft_push(s->r.arena, (void**)&s->indexed, &s->indexed_count, &s->indexed_cap,
		                                            sizeof *slot, _Alignof(mp4_index));
		if (slot != NULL)
		{
			slot->id = id;
			slot->start = start;
			slot->end = end;
		}
	}
}

static void mp4_top_visit(void* ctx, const lf_mp4_box* b)
{
	mp4_scan* s = (mp4_scan*)ctx;

	++s->box_count;
	if (s->intent == LF_SCAN_INTENT_INSPECT && s->listed_count < LF_MP4_LISTED_MAX)
	{
		lf_mp4_box* slot = (lf_mp4_box*)lf_draft_push(s->r.arena, (void**)&s->listed, &s->listed_count, &s->listed_cap,
		                                              sizeof *slot, _Alignof(lf_mp4_box));
		if (slot != NULL)
		{
			*slot = *b;
		}
	}

	if (b->type == LF_MP4_FTYP && !s->has_ftyp)
	{
		s->has_ftyp = true;
		s->ftyp = *b;
		mp4_read_file_type(s, b);
	}
	else if (b->type == LF_MP4_MOOV && !s->has_moov)
	{
		/* Read where it is met, while what the walk read of it is at hand. Movie boxes after the first are not read, as
		   the writer and FFmpeg read none. */
		s->has_moov = true;
		s->moov = *b;
		s->r.quicktime = mp4_quicktime(s);
		s->r.in_file = true;
		mp4_read_movie(&s->r, b, &s->movie.boxes);
	}
	else if (b->type == LF_MP4_MOOF)
	{
		++s->fragments;
	}
	else if (b->type == LF_MP4_SIDX)
	{
		mp4_read_segment_index(s, b);
	}
	else if (lf_mp4_is_xmp_uuid(s->r.f, b))
	{
		s->has_xmp_uuid = true;
		s->xmp_uuid = *b;
	}
}

/* Whether a track is another's chapters: the tracks another names as its chapters hold chapter titles or pictures, not
   a stream to play. */
static bool mp4_is_chapter(const mp4_movie* m, uint64_t id)
{
	size_t i;
	size_t j;

	for (i = 0; i < m->track_count; ++i)
	{
		const mp4_track* t = &m->tracks[i];

		for (j = 0; j < t->chapter_count; ++j)
		{
			if (t->chapters[j] != t->stream.id && t->chapters[j] == id)
			{
				return true;
			}
		}
	}
	return false;
}

static bool mp4_fragmented(const mp4_scan* s)
{
	return s->fragments > 0 && s->movie.extends;
}

/* Frames a second: the time-to-sample table's count over its time where it was read, else the sample count over the
   media's duration, else, in a fragmented movie, its default duration. The track's transform, then the movie's: a
   transform that mirrors has a negative determinant; undoing the mirror leaves the turn. */
static void mp4_finish_video(mp4_scan* s, mp4_track* t)
{
	lf_video_draft* v = &t->stream.video;
	const double* m = s->movie.matrix;
	double rate = 0;
	double a;
	double b;
	double c;
	double d;
	bool mirrored;
	double cosine;
	double sine;

	if (v->width == 0 || v->height == 0)
	{
		v->width = t->width;
		v->height = t->height;
	}

	if (t->timed && t->timed_duration != 0 && t->timescale != 0)
	{
		rate = (double)t->timed_samples * t->timescale / (double)t->timed_duration;
	}
	else if (t->sample_count != 0 && (t->media_duration.ok ? t->media_duration.value : 0) != 0 && t->timescale != 0)
	{
		rate = (double)t->sample_count * t->timescale / (double)t->media_duration.value;
	}
	else if (mp4_fragmented(s) && t->timescale != 0)
	{
		size_t i;

		for (i = 0; i < s->movie.default_count; ++i)
		{
			if (s->movie.default_durations[i].track == (uint32_t)t->stream.id)
			{
				if (s->movie.default_durations[i].duration != 0)
				{
					rate = (double)t->timescale / s->movie.default_durations[i].duration;
				}
				break;
			}
		}
	}

	if (rate > 0 && isfinite(rate))
	{
		v->frame_rate = rate;
	}

	a = t->matrix[0] * m[0] + t->matrix[1] * m[2];
	b = t->matrix[0] * m[1] + t->matrix[1] * m[3];
	c = t->matrix[2] * m[0] + t->matrix[3] * m[2];
	d = t->matrix[2] * m[1] + t->matrix[3] * m[3];
	mirrored = a * d - b * c < 0;
	v->mirrored = mirrored;

	cosine = mirrored ? -a : a;
	sine = mirrored ? -b : b;

	if (cosine != 0 || sine != 0)
	{
		const int32_t quarters = (int32_t)lround(atan2(sine, cosine) / (3.14159265358979323846 / 2));
		v->rotation = (int32_t)((quarters % 4 + 4) % 4) * 90;
	}
}

static void mp4_finish_tracks(mp4_scan* s)
{
	mp4_movie* m = &s->movie;
	size_t i;

	for (i = 0; i < m->track_count; ++i)
	{
		mp4_track* t = &m->tracks[i];
		lf_media_stream_draft* st = &t->stream;
		lf_media_stream_draft* slot;

		if (st->kind != LF_MEDIA_STREAM_KIND_AUDIO && mp4_is_chapter(m, st->id))
		{
			st->kind = LF_MEDIA_STREAM_KIND_DATA;
		}
		if (t->timescale != 0 && t->media_duration.ok)
		{
			st->duration = (double)t->media_duration.value / t->timescale;
		}

		if (!(st->duration > 0))
		{
			const mp4_index* it = mp4_find_index(s, (uint32_t)st->id);
			if (it != NULL)
			{
				st->duration = it->end - it->start;
			}
		}

		if (st->kind == LF_MEDIA_STREAM_KIND_VIDEO)
		{
			mp4_finish_video(s, t);
		}

		slot = lf_media_stream_push(s->r.arena, s->r.out);
		if (slot != NULL)
		{
			*slot = *st;
		}
	}
}

static void mp4_finish_duration(mp4_scan* s)
{
	/* A fragmented movie's header times only what the movie box holds. The whole is what mehd states, else what the
	   segment indexes span; else it is left to the tracks. */
	if (mp4_fragmented(s))
	{
		if (s->movie.fragment_duration != 0 && s->movie.timescale != 0)
		{
			s->r.out->duration = (double)s->movie.fragment_duration / s->movie.timescale;
		}
		else
		{
			size_t i;

			for (i = 0; i < s->indexed_count; ++i)
			{
				const double span = s->indexed[i].end - s->indexed[i].start;
				if (span > s->r.out->duration)
				{
					s->r.out->duration = span;
				}
			}
		}
	}
	else if (s->movie.duration.ok && s->movie.timescale != 0)
	{
		s->r.out->duration = (double)s->movie.duration.value / s->movie.timescale;
	}
}

/* The packet read_packet returns, from what the walk found: none when the walk stopped at damage or the movie box is
   larger than an update reads, as read_packet then reads none. */
static dd_status mp4_read_packet(mp4_scan* s, bool walked_whole)
{
	bool in_movie_found = false;
	lf_mp4_box in_movie;
	lf_byte_range place;
	dd_error error;
	dd_status status;

	if (!walked_whole || s->moov.size > LF_MP4_MAX_MOOV)
	{
		return DD_OK;
	}

	memset(&error, 0, sizeof error);
	memset(&in_movie, 0, sizeof in_movie);
	status = lf_mp4_movie_xmp(s->r.f, &s->movie.boxes, s->r.arena, &in_movie_found, &in_movie, &error);
	/* A movie box an update would find damaged leaves no packet; a file that cannot be read fails the scan. */
	if (status == DD_MALFORMED)
	{
		return DD_OK;
	}
	if (status != DD_OK)
	{
		return status;
	}

	if (lf_mp4_packet_place(mp4_quicktime(s), in_movie_found, in_movie_found ? &in_movie : NULL,
	                        s->has_xmp_uuid ? &s->xmp_uuid : NULL, &place) &&
	    place.size <= LF_MP4_PACKET_MAX)
	{
		s->r.out->xmp = lf_file_copy(s->r.f, place.offset, (size_t)place.size, s->r.arena);
		lf_media_locate_xmp(s->r.out, place.offset, place.size);
	}
	return DD_OK;
}

static dd_string mp4_describe_box(mp4_scan* s, const lf_mp4_box* b)
{
	const char* what = NULL;
	dd_string value;
	char text[128];

	if (b->type == LF_MP4_FTYP)
	{
		what = "file type";
	}
	else if (b->type == LF_MP4_MOOV)
	{
		what = b->start == s->moov.start ? "movie" : "movie, not read";
	}
	else if (b->type == LF_MP4_MDAT)
	{
		what = "media data";
	}
	else if (b->type == LF_MP4_FREE || b->type == LF_MP4_SKIP || b->type == LF_MP4_WIDE)
	{
		what = "free space";
	}
	else if (b->type == LF_MP4_MOOF)
	{
		what = "movie fragment";
	}
	else if (b->type == LF_MP4_SIDX)
	{
		what = "segment index";
	}
	else if (b->type == 0x6D667261u /* mfra */)
	{
		what = "fragment index";
	}
	else if (b->type == LF_MP4_PNOT)
	{
		what = "preview";
	}
	else if (b->type == LF_MP4_UUID)
	{
		what = lf_mp4_is_xmp_uuid(s->r.f, b) ? "XMP packet" : "extension";
	}

	(void)snprintf(text, sizeof text, "offset %" PRIu64 ", %" PRIu64 " bytes", (uint64_t)b->start, (uint64_t)b->size);
	value = dd_arena_string(s->r.arena, dd_string_cstr(text));
	if (what != NULL)
	{
		const dd_string parts[] = {dd_string_cstr(what), DD_STR(", "), value};

		value = lf_media_text_parts(s->r.arena, parts, 3);
	}
	return value;
}

/* The file type, the top-level boxes and the tracks, with their handlers and sample descriptions. */
static void mp4_describe(mp4_scan* s)
{
	dd_arena* arena = s->r.arena;
	lf_rows_draft* rows = &s->r.out->structure;
	const dd_string none = dd_string_make(NULL, 0);
	size_t i;
	char text[128];

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Summary"), (dd_string)DD_STR("mp4.summary"), true);
	(void)snprintf(text, sizeof text, "%" PRIu64 " bytes", (uint64_t)s->r.f->size);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("File size"), dd_arena_string(arena, dd_string_cstr(text)),
	                      none, none);

	if (s->has_ftyp)
	{
		dd_string brands = none;

		if (s->r.out->brand.len != 0)
		{
			lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Major brand"), s->r.out->brand, none, none);
		}
		(void)snprintf(text, sizeof text, "%" PRIu32, (uint32_t)s->minor_version);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Minor version"),
		                      dd_arena_string(arena, dd_string_cstr(text)), none, none);

		for (i = 0; i < s->brand_count; ++i)
		{
			const dd_string piece = mp4_box_type_text(arena, s->brands[i]);
			brands = mp4_join(arena, brands, brands.len == 0 ? piece : mp4_join(arena, mp4_text(arena, ", "), piece));
		}
		if (brands.len != 0)
		{
			lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Compatible brands"), brands, none, none);
		}
	}
	else
	{
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("File type"),
		                      (dd_string)DD_STR("none, as in the oldest QuickTime movies"), none, none);
	}

	if (s->movie.timescale != 0)
	{
		(void)snprintf(text, sizeof text, "%" PRIu32 " a second", (uint32_t)s->movie.timescale);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Movie time scale"),
		                      dd_arena_string(arena, dd_string_cstr(text)), none, none);
	}
	if (s->movie.duration.ok)
	{
		(void)snprintf(text, sizeof text, "%" PRIu64 " units", (uint64_t)s->movie.duration.value);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Movie duration"),
		                      dd_arena_string(arena, dd_string_cstr(text)), none, none);
	}
	if (s->fragments != 0)
	{
		(void)snprintf(text, sizeof text, "%" PRIu64, (uint64_t)s->fragments);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Movie fragments"),
		                      dd_arena_string(arena, dd_string_cstr(text)), none, none);
	}
	if (s->r.out->xmp.len != 0)
	{
		(void)snprintf(text, sizeof text, "%zu bytes", s->r.out->xmp.len);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("XMP packet"),
		                      dd_arena_string(arena, dd_string_cstr(text)), none, none);
	}

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Boxes"), (dd_string)DD_STR("mp4.boxes"), false);
	for (i = 0; i < s->listed_count; ++i)
	{
		const lf_mp4_box* b = &s->listed[i];
		lf_row_draft* row = lf_rows_add(arena, rows, mp4_box_type_text(arena, b->type), mp4_describe_box(s, b));

		if (row == NULL)
		{
			break;
		}
		row->depth = 1;
		(void)snprintf(text, sizeof text, "mp4.box.%" PRIu64, (uint64_t)b->start);
		row->id = dd_arena_string(arena, dd_string_cstr(text));
	}

	if (s->box_count > s->listed_count)
	{
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Boxes not listed"),
		                      mp4_u_text(arena, mp4_some_uint(s->box_count - s->listed_count)), none, none);
	}

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Tracks"), (dd_string)DD_STR("mp4.tracks"), false);
	for (i = 0; i < s->movie.track_count; ++i)
	{
		const mp4_track* t = &s->movie.tracks[i];
		dd_string value = t->handler != 0
		                      ? mp4_join(arena, mp4_box_type_text(arena, t->handler), mp4_text(arena, " handler"))
		                      : mp4_text(arena, "no handler");
		lf_row_draft* row;

		if (t->handler_name.len != 0)
		{
			const dd_string parts[] = {DD_STR(" \""), lf_media_printed(t->handler_name), DD_STR("\"")};

			value = mp4_join(arena, value, lf_media_text_parts(arena, parts, 3));
		}
		if (t->entry_type != 0)
		{
			value = mp4_join(arena, value,
			                 mp4_join(arena, mp4_text(arena, ", sample description "),
			                          mp4_box_type_text(arena, t->entry_type)));
		}
		if (t->entry_count > 1)
		{
			(void)snprintf(text, sizeof text, " and %" PRIu32 " more", (uint32_t)(t->entry_count - 1));
			value = mp4_join(arena, value, dd_arena_string(arena, dd_string_cstr(text)));
		}
		if (t->timescale != 0)
		{
			(void)snprintf(text, sizeof text, ", time scale %" PRIu32, (uint32_t)t->timescale);
			value = mp4_join(arena, value, dd_arena_string(arena, dd_string_cstr(text)));
		}
		if (t->sample_count != 0)
		{
			(void)snprintf(text, sizeof text, ", %" PRIu64 " samples", (uint64_t)t->sample_count);
			value = mp4_join(arena, value, dd_arena_string(arena, dd_string_cstr(text)));
		}

		(void)snprintf(text, sizeof text, "Track %" PRIu64, (uint64_t)t->stream.id);
		row = lf_rows_add(arena, rows, dd_arena_string(arena, dd_string_cstr(text)), value);
		if (row == NULL)
		{
			break;
		}
		row->depth = 1;
		(void)snprintf(text, sizeof text, "mp4.track.%zu", i);
		row->id = dd_arena_string(arena, dd_string_cstr(text));
	}

	lf_rows_finish_sections(arena, rows);
}

static dd_status mp4_run(mp4_scan* s)
{
	const lf_mp4_header_status status = lf_mp4_for_each_top_level_box(s->r.f, mp4_top_visit, s);
	dd_status packet;

	if (!lf_file_ok(s->r.f))
	{
		return s->r.f->failed;
	}

	if (!s->has_moov)
	{
		return mp4_fail(s->r.out, DD_MALFORMED,
		                status == LF_MP4_HEADER_NONE ? "the MP4 has no movie box"
		                                             : "an MP4 box runs past the end of the file");
	}

	mp4_finish_tracks(s);
	mp4_finish_duration(s);
	packet = mp4_read_packet(s, status == LF_MP4_HEADER_NONE);
	if (packet != DD_OK)
	{
		return packet;
	}
	if (s->intent == LF_SCAN_INTENT_INSPECT)
	{
		mp4_describe(s);
	}

	return lf_file_ok(s->r.f) ? DD_OK : s->r.f->failed;
}

dd_status lf_scan_mp4_media(lf_media_context* context)
{
	mp4_scan s;
	dd_status status;

	memset(&s, 0, sizeof s);
	s.r.f = context->file;
	s.r.arena = context->arena;
	s.r.out = context->out;
	s.r.m = &s.movie;
	s.r.quicktime = false;
	s.r.in_file = true;
	s.intent = context->intent;
	s.movie.matrix[0] = 1;
	s.movie.matrix[3] = 1;

	status = mp4_run(&s);
	if (status != DD_OK)
	{
		return mp4_scan_failed(context, status);
	}
	if (context->arena->failed)
	{
		return mp4_scan_failed(context, DD_LIMIT);
	}
	return DD_OK;
}
