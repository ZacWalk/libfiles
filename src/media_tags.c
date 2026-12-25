// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The tags media files share - ID3v2, ID3v1, APE and Vorbis comments, with FLAC pictures - the
// mapping of every container's tag names onto lf_properties_draft, and dates and places as tags write them.
// An ID3v2 tag's structure is read by id3.c, which the MP3 writer and read_packet share.

#include "date_internal.h"
#include "id3_internal.h"
#include "media_internal.h"
#include "text_internal.h"
#include "vocabulary_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The most a tag reader holds of one picture, and of one value or frame: room for a picture that large and the fields
   before it. What is larger is located, or described and left. */
static const size_t max_picture = (size_t)16 << 20;
static const size_t max_value = ((size_t)16 << 20) + ((size_t)64 << 10);

/* The most frames, items or fields one tag is read for, and the most keywords, comments and genres kept: far past any
   tagger's, and short of what a crafted tag could make a scan hold or compare. */
static const size_t max_entries = 65536;
static const size_t max_kept = 4096;

static const size_t npos = SIZE_MAX;

/* ---- Text ------------------------------------------------------------------------------------------------------- */

static uint8_t ascii_lower(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

static bool is_digit(uint8_t c)
{
	return c >= '0' && c <= '9';
}

static bool is_alpha(uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* Two texts equal but for ASCII case. */
static bool iequals(dd_string a, dd_string b)
{
	size_t i;
	if (a.len != b.len)
	{
		return false;
	}
	for (i = 0; i < a.len; ++i)
	{
		if (ascii_lower(a.p[i]) != ascii_lower(b.p[i]))
		{
			return false;
		}
	}
	return true;
}

static bool text_is(dd_string text, const char* name)
{
	return dd_string_eq(text, dd_string_cstr(name));
}

static bool text_iis(dd_string text, const char* name)
{
	return iequals(text, dd_string_cstr(name));
}

static bool text_starts_with(dd_string text, dd_string prefix)
{
	return text.len >= prefix.len && (prefix.len == 0 || memcmp(text.p, prefix.p, prefix.len) == 0);
}

static bool text_istarts_with(dd_string text, dd_string prefix)
{
	return text.len >= prefix.len && iequals(lf_string_sub(text, 0, prefix.len), prefix);
}

/* The index of the first c at or after from, or npos. */
static size_t text_find(dd_string text, uint8_t c, size_t from)
{
	size_t i;
	for (i = from; i < text.len; ++i)
	{
		if (text.p[i] == c)
		{
			return i;
		}
	}
	return npos;
}

/* The index of the last c, or npos. */
static size_t text_rfind(dd_string text, uint8_t c)
{
	size_t i = text.len;
	while (i > 0)
	{
		--i;
		if (text.p[i] == c)
		{
			return i;
		}
	}
	return npos;
}

/* The first byte at or after from that is one of the separators, or npos. */
static size_t text_find_any(dd_string text, const char* separators, size_t from)
{
	size_t i;
	for (i = from; i < text.len; ++i)
	{
		if (strchr(separators, (int)text.p[i]) != NULL && text.p[i] != 0)
		{
			return i;
		}
	}
	return npos;
}

/* The text from at to the end, or nothing past it. */
static dd_string text_from(dd_string text, size_t at)
{
	if (at >= text.len)
	{
		return dd_string_make(NULL, 0);
	}
	return lf_string_sub(text, at, text.len - at);
}

/* The bytes as a text, without a copy. */
static dd_string text_of_view(dd_view_u8 bytes)
{
	return dd_string_make(bytes.p, bytes.len);
}

/* Text built in the arena one piece at a time. The arena grows its newest allocation in place, so the text is copied
   rarely. */
typedef struct media_text
{
	uint8_t* p;
	size_t len;
	size_t cap;
} media_text;

static void media_text_add(dd_arena* arena, media_text* t, dd_string s)
{
	size_t need;
	size_t cap;
	uint8_t* grown;

	if (s.len == 0)
	{
		return;
	}
	if (!dd_add_size(t->len, s.len, &need))
	{
		arena->failed = true;
		return;
	}
	if (need > t->cap)
	{
		cap = t->cap != 0 ? t->cap : 64;
		while (cap < need && cap <= SIZE_MAX / 2)
		{
			cap *= 2;
		}
		if (cap < need)
		{
			cap = need;
		}
		grown = (uint8_t*)dd_arena_grow(arena, t->p, t->cap, cap, 1);
		if (grown == NULL)
		{
			return;
		}
		t->p = grown;
		t->cap = cap;
	}
	memcpy(t->p + t->len, s.p, s.len);
	t->len = need;
}

static void media_text_add_cstr(dd_arena* arena, media_text* t, const char* s)
{
	media_text_add(arena, t, dd_string_cstr(s));
}

static dd_string media_text_result(const media_text* t)
{
	return dd_string_make(t->p, t->len);
}

/* Several values of one tag, trimmed and joined as Windows shows them; empty ones are dropped. */
static void append_value(dd_arena* arena, media_text* joined, dd_string value)
{
	const dd_string v = lf_text_trim(value);
	if (v.len == 0)
	{
		return;
	}
	if (joined->len != 0)
	{
		media_text_add_cstr(arena, joined, "; ");
	}
	media_text_add(arena, joined, v);
}

/* A whole number of at most nine digits, so that it fits an int. */
static bool parse_count(dd_string text, int32_t* out)
{
	const dd_string t = lf_text_trim(text);
	int32_t v = 0;
	size_t i;

	if (t.len == 0 || t.len > 9)
	{
		return false;
	}
	for (i = 0; i < t.len; ++i)
	{
		if (!is_digit(t.p[i]))
		{
			return false;
		}
		v = v * 10 + (t.p[i] - '0');
	}
	*out = v;
	return true;
}

/* Digits, perhaps with a fraction after a point, as ratings are written. */
static bool parse_decimal(dd_string text, double* out)
{
	const dd_string t = lf_text_trim(text);
	size_t i = 0;
	size_t digits = 0;
	double v = 0.0;

	for (; i < t.len && is_digit(t.p[i]); ++i, ++digits)
	{
		if (digits == 9)
		{
			return false;
		}
		v = v * 10 + (t.p[i] - '0');
	}

	if (i < t.len && t.p[i] == '.')
	{
		double scale = 0.1;

		for (++i; i < t.len && is_digit(t.p[i]); ++i, ++digits, scale /= 10)
		{
			v += (t.p[i] - '0') * scale;
		}
	}

	if (digits == 0 || i != t.len)
	{
		return false;
	}
	*out = v;
	return true;
}

/* "7", "7/12" or "/12": the number and the total, each 0 when it is not there. */
static void number_and_total(dd_string text, int32_t* number, int32_t* total)
{
	const size_t slash = text_find(text, '/', 0);
	int32_t n = 0;
	int32_t of = 0;

	if (!parse_count(slash == npos ? text : lf_string_sub(text, 0, slash), &n))
	{
		n = 0;
	}
	if (slash != npos && !parse_count(text_from(text, slash + 1), &of))
	{
		of = 0;
	}
	*number = n;
	*total = of;
}

/* The text of a single integer genre, its name for an ID3v1 number, or the empty text. */
static dd_string media_empty(void)
{
	return dd_string_make(NULL, 0);
}

/* ---- Pictures and genres -------------------------------------------------------------------------------------- */

/* The ID3 and FLAC picture types, as a tag's description of a picture names them. */
static const char* const picture_types[] = {
	"other",
	"file icon",
	"other file icon",
	"front cover",
	"back cover",
	"leaflet page",
	"media",
	"lead artist",
	"artist",
	"conductor",
	"band",
	"composer",
	"lyricist",
	"recording location",
	"during recording",
	"during performance",
	"video capture",
	"bright coloured fish",
	"illustration",
	"band logo",
	"publisher logo",
};

/* "51234 bytes" or "1 byte": a size as a tag describes it. */
static dd_string byte_count(dd_arena* arena, uint64_t count)
{
	char text[48];
	int n = snprintf(text, sizeof text, "%" PRIu64 " %s", count, count == 1 ? "byte" : "bytes");
	if (n < 0)
	{
		n = 0;
	}
	return dd_arena_string(arena, dd_string_make((const uint8_t*)text, (size_t)n));
}

/* "image/jpeg, front cover, 51234 bytes": a picture described in place of its bytes. */
static dd_string describe_picture(dd_arena* arena, dd_string mime, int32_t type, uint64_t size)
{
	media_text text = {NULL, 0, 0};
	const dd_string bytes = byte_count(arena, size);

	media_text_add(arena, &text, mime);
	if (text.len != 0)
	{
		media_text_add_cstr(arena, &text, ", ");
	}

	if (type >= 0 && (size_t)type < sizeof picture_types / sizeof picture_types[0])
	{
		media_text_add_cstr(arena, &text, picture_types[type]);
	}
	else
	{
		char number[32];
		const int n = snprintf(number, sizeof number, "picture type %" PRId32, type);
		media_text_add(arena, &text, dd_string_make((const uint8_t*)number, n < 0 ? 0 : (size_t)n));
	}

	media_text_add_cstr(arena, &text, ", ");
	media_text_add(arena, &text, bytes);
	return media_text_result(&text);
}

/* The image type a file name's extension names, for a tag that names no MIME type but a file. */
static dd_string mime_of_file_name(dd_string name)
{
	const size_t dot = text_rfind(name, '.');
	dd_string extension;

	if (dot == npos)
	{
		return media_empty();
	}
	extension = text_from(name, dot + 1);

	if (text_iis(extension, "jpg") || text_iis(extension, "jpeg") || text_iis(extension, "jpe"))
	{
		return dd_string_cstr("image/jpeg");
	}
	if (text_iis(extension, "png"))
	{
		return dd_string_cstr("image/png");
	}
	if (text_iis(extension, "gif"))
	{
		return dd_string_cstr("image/gif");
	}
	if (text_iis(extension, "bmp"))
	{
		return dd_string_cstr("image/bmp");
	}
	if (text_iis(extension, "webp"))
	{
		return dd_string_cstr("image/webp");
	}
	if (text_iis(extension, "tif") || text_iis(extension, "tiff"))
	{
		return dd_string_cstr("image/tiff");
	}
	return media_empty();
}

/* A language as a comment names it: ISO 639-2 in lower case, or nothing for "und", "xxx" and what is not a language
   code at all. */
static dd_string comment_language(dd_arena* arena, dd_string language)
{
	const dd_string t = lf_text_trim(language);
	media_text code = {NULL, 0, 0};
	size_t i;

	for (i = 0; i < t.len; ++i)
	{
		const uint8_t c = t.p[i];
		uint8_t lowered;
		if (!is_alpha(c) && c != '-')
		{
			return media_empty();
		}
		lowered = ascii_lower(c);
		media_text_add(arena, &code, dd_string_make(&lowered, 1));
	}

	if (text_is(media_text_result(&code), "und") || text_is(media_text_result(&code), "xxx"))
	{
		return media_empty();
	}
	return media_text_result(&code);
}

/* ID3v1's genres, with Winamp's additions, by number. */
static const char* const id3v1_genres[] = {
	"Blues",
	"Classic Rock",
	"Country",
	"Dance",
	"Disco",
	"Funk",
	"Grunge",
	"Hip-Hop",
	"Jazz",
	"Metal",
	"New Age",
	"Oldies",
	"Other",
	"Pop",
	"R&B",
	"Rap",
	"Reggae",
	"Rock",
	"Techno",
	"Industrial",
	"Alternative",
	"Ska",
	"Death Metal",
	"Pranks",
	"Soundtrack",
	"Euro-Techno",
	"Ambient",
	"Trip-Hop",
	"Vocal",
	"Jazz+Funk",
	"Fusion",
	"Trance",
	"Classical",
	"Instrumental",
	"Acid",
	"House",
	"Game",
	"Sound Clip",
	"Gospel",
	"Noise",
	"AlternRock",
	"Bass",
	"Soul",
	"Punk",
	"Space",
	"Meditative",
	"Instrumental Pop",
	"Instrumental Rock",
	"Ethnic",
	"Gothic",
	"Darkwave",
	"Techno-Industrial",
	"Electronic",
	"Pop-Folk",
	"Eurodance",
	"Dream",
	"Southern Rock",
	"Comedy",
	"Cult",
	"Gangsta",
	"Top 40",
	"Christian Rap",
	"Pop/Funk",
	"Jungle",
	"Native American",
	"Cabaret",
	"New Wave",
	"Psychedelic",
	"Rave",
	"Showtunes",
	"Trailer",
	"Lo-Fi",
	"Tribal",
	"Acid Punk",
	"Acid Jazz",
	"Polka",
	"Retro",
	"Musical",
	"Rock & Roll",
	"Hard Rock",
	"Folk",
	"Folk-Rock",
	"National Folk",
	"Swing",
	"Fast Fusion",
	"Bebop",
	"Latin",
	"Revival",
	"Celtic",
	"Bluegrass",
	"Avantgarde",
	"Gothic Rock",
	"Progressive Rock",
	"Psychedelic Rock",
	"Symphonic Rock",
	"Slow Rock",
	"Big Band",
	"Chorus",
	"Easy Listening",
	"Acoustic",
	"Humour",
	"Speech",
	"Chanson",
	"Opera",
	"Chamber Music",
	"Sonata",
	"Symphony",
	"Booty Bass",
	"Primus",
	"Porn Groove",
	"Satire",
	"Slow Jam",
	"Club",
	"Tango",
	"Samba",
	"Folklore",
	"Ballad",
	"Power Ballad",
	"Rhythmic Soul",
	"Freestyle",
	"Duet",
	"Punk Rock",
	"Drum Solo",
	"A Cappella",
	"Euro-House",
	"Dance Hall",
	"Goa",
	"Drum & Bass",
	"Club-House",
	"Hardcore Techno",
	"Terror",
	"Indie",
	"BritPop",
	"Afro-Punk",
	"Polsk Punk",
	"Beat",
	"Christian Gangsta Rap",
	"Heavy Metal",
	"Black Metal",
	"Crossover",
	"Contemporary Christian",
	"Christian Rock",
	"Merengue",
	"Salsa",
	"Thrash Metal",
	"Anime",
	"Jpop",
	"Synthpop",
	"Abstract",
	"Art Rock",
	"Baroque",
	"Bhangra",
	"Big Beat",
	"Breakbeat",
	"Chillout",
	"Downtempo",
	"Dub",
	"EBM",
	"Eclectic",
	"Electro",
	"Electroclash",
	"Emo",
	"Experimental",
	"Garage",
	"Global",
	"IDM",
	"Illbient",
	"Industro-Goth",
	"Jam Band",
	"Krautrock",
	"Leftfield",
	"Lounge",
	"Math Rock",
	"New Romantic",
	"Nu-Breakz",
	"Post-Punk",
	"Post-Rock",
	"Psytrance",
	"Shoegaze",
	"Space Rock",
	"Trop Rock",
	"World Music",
	"Neoclassical",
	"Audiobook",
	"Audio Theatre",
	"Neue Deutsche Welle",
	"Podcast",
	"Indie Rock",
	"G-Funk",
	"Dubstep",
	"Garage Rock",
	"Psybient",
};

/* The genre with an ID3v1 number, or nothing. */
static dd_string genre_name(int32_t number)
{
	if (number >= 0 && (size_t)number < sizeof id3v1_genres / sizeof id3v1_genres[0])
	{
		return dd_string_cstr(id3v1_genres[number]);
	}
	return media_empty();
}

/* A list of texts a draft grows in the arena, one entry at a time. */
static dd_string* string_push(dd_arena* arena, dd_string** items, size_t* count, size_t* cap)
{
	return (dd_string*)lf_draft_push(arena, (void**)items, count, cap, sizeof(dd_string), _Alignof(dd_string));
}

/* One genre as an ID3v2 frame writes it - a name, an ID3v1 number, ID3v2.4's "RX" and "CR", or ID3v2.3's "(17)"
   references with perhaps a refinement after them - as names. */
static dd_string genre_reference(dd_string r)
{
	int32_t number = 0;

	if (text_is(r, "RX"))
	{
		return dd_string_cstr("Remix");
	}
	if (text_is(r, "CR"))
	{
		return dd_string_cstr("Cover");
	}
	if (parse_count(r, &number))
	{
		return genre_name(number);
	}
	return media_empty();
}

static void resolve_genre(dd_arena* arena, dd_string text, dd_string** names, size_t* name_count, size_t* name_cap)
{
	dd_string rest;
	dd_string* referenced = NULL;
	size_t referenced_count = 0;
	size_t referenced_cap = 0;
	size_t i;
	dd_string reference_name;

	text = lf_text_trim(text);
	if (text.len == 0)
	{
		return;
	}

	reference_name = genre_reference(text);
	if (reference_name.len != 0)
	{
		*string_push(arena, names, name_count, name_cap) = reference_name;
		return;
	}

	rest = text;
	while (rest.len >= 3 && rest.p[0] == '(' && rest.p[1] != '(')
	{
		const size_t close = text_find(rest, ')', 0);
		if (close == npos)
		{
			break;
		}

		reference_name = genre_reference(lf_string_sub(rest, 1, close - 1));
		if (reference_name.len == 0)
		{
			break;
		}

		*string_push(arena, &referenced, &referenced_count, &referenced_cap) = reference_name;
		rest = text_from(rest, close + 1);
	}

	/* A refinement is the more specific name; "((" stands for a parenthesis that begins one. */
	if (text_starts_with(rest, dd_string_cstr("((")))
	{
		rest = text_from(rest, 1);
	}
	rest = lf_text_trim(rest);

	if (rest.len != 0)
	{
		*string_push(arena, names, name_count, name_cap) = rest;
	}
	else
	{
		for (i = 0; i < referenced_count; ++i)
		{
			*string_push(arena, names, name_count, name_cap) = referenced[i];
		}
	}
}

/* A genre frame's values, joined where it held several, with every reference named. */
static dd_string resolve_genres(dd_arena* arena, dd_string value)
{
	dd_string* names = NULL;
	size_t name_count = 0;
	size_t name_cap = 0;
	media_text joined = {NULL, 0, 0};
	size_t start;
	size_t i;
	size_t j;

	for (start = 0; name_count < max_kept;)
	{
		const size_t semicolon = text_find(value, ';', start);
		resolve_genre(arena,
		              semicolon == npos ? text_from(value, start) : lf_string_sub(value, start, semicolon - start),
		              &names, &name_count, &name_cap);
		if (semicolon == npos)
		{
			break;
		}
		start = semicolon + 1;
	}

	for (i = 0; i < name_count; ++i)
	{
		bool same = false;
		for (j = 0; j < i && !same; ++j)
		{
			same = iequals(names[j], names[i]);
		}
		if (!same)
		{
			append_value(arena, &joined, names[i]);
		}
	}

	return media_text_result(&joined);
}

/* ---- The mapping ---------------------------------------------------------------------------------------------- */

/* What a tag's name maps to: a property, or one of the ways a property is written. */
typedef enum media_field
{
	FIELD_NONE,
	FIELD_TITLE,
	/* The title only when the file has none: QuickTime's display name. */
	FIELD_DISPLAY_NAME,
	FIELD_ARTIST,
	FIELD_ALBUM,
	FIELD_ALBUM_ARTIST,
	FIELD_COMPOSER,
	FIELD_PERFORMER,
	FIELD_GENRE,
	/* ID3v2's genre: names, ID3v1 numbers and references. */
	FIELD_GENRE_REFERENCES,
	/* iTunes' gnre: an ID3v1 genre's number plus one. */
	FIELD_GENRE_NUMBER,
	FIELD_PUBLISHER,
	FIELD_COPYRIGHT,
	FIELD_DESCRIPTION,
	FIELD_SYNOPSIS,
	FIELD_SHOW,
	FIELD_ENCODER,
	FIELD_CAMERA_MAKE,
	FIELD_CAMERA_MODEL,
	FIELD_COMMENT,
	FIELD_KEYWORDS,
	/* Windows' categories, which may hold commas: split only at semicolons. */
	FIELD_CATEGORIES,
	/* Stars from 0 to 5, a fraction rounded; a larger number is a percent. */
	FIELD_RATING,
	/* Windows' percent, where 0 means unrated. */
	FIELD_PERCENT_RATING,
	FIELD_YEAR,
	FIELD_CREATED,
	/* A date that stands for the recording only when nothing better does: a release or encoding date. */
	FIELD_CREATED_FALLBACK,
	FIELD_ORIGINAL_RELEASE,
	FIELD_TRACK,
	/* ASF's zero-based WM/Track, taken only when no track number is known. */
	FIELD_TRACK_FROM_ZERO,
	FIELD_TRACK_COUNT,
	FIELD_DISC,
	FIELD_DISC_COUNT,
	FIELD_SEASON,
	FIELD_EPISODE,
	/* iTunes' stik: what kind of recording the file is. */
	FIELD_MEDIA_KIND,
	FIELD_LOCATION,
} media_field;

typedef struct media_mapping
{
	const char* key;
	media_field target;
} media_mapping;

/* The names below are those FFmpeg's demuxers normalise each container's tags from, so that a recording files where
   FFmpeg's metadata files it. */

/* MP4 ilst atoms, named as box_type_text gives them. */
static const media_mapping itunes_names[] = {
	/* clang-format off */
	{"\xC2\xA9" "nam", FIELD_TITLE},
	{"\xC2\xA9" "ART", FIELD_ARTIST},
	{"\xC2\xA9" "aut", FIELD_ARTIST},
	{"aART", FIELD_ALBUM_ARTIST},
	{"\xC2\xA9" "alb", FIELD_ALBUM},
	{"\xC2\xA9" "cmt", FIELD_COMMENT},
	{"\xC2\xA9" "inf", FIELD_COMMENT},
	{"\xC2\xA9" "des", FIELD_DESCRIPTION},
	{"desc", FIELD_DESCRIPTION},
	{"ldes", FIELD_SYNOPSIS},
	{"\xC2\xA9" "day", FIELD_CREATED},
	{"\xC2\xA9" "gen", FIELD_GENRE},
	{"gnre", FIELD_GENRE_NUMBER},
	{"trkn", FIELD_TRACK},
	{"disk", FIELD_DISC},
	{"\xC2\xA9" "wrt", FIELD_COMPOSER},
	{"\xC2\xA9" "com", FIELD_COMPOSER},
	{"\xC2\xA9" "prf", FIELD_PERFORMER},
	{"\xC2\xA9" "too", FIELD_ENCODER},
	{"\xC2\xA9" "enc", FIELD_ENCODER},
	{"\xC2\xA9" "swr", FIELD_ENCODER},
	{"cprt", FIELD_COPYRIGHT},
	{"\xC2\xA9" "cpy", FIELD_COPYRIGHT},
	{"\xC2\xA9" "pub", FIELD_PUBLISHER},
	{"tvsh", FIELD_SHOW},
	{"tvsn", FIELD_SEASON},
	{"tves", FIELD_EPISODE},
	{"stik", FIELD_MEDIA_KIND},
	{"keyw", FIELD_KEYWORDS},
	{"\xC2\xA9" "key", FIELD_KEYWORDS},
	{"\xC2\xA9" "mak", FIELD_CAMERA_MAKE},
	{"\xC2\xA9" "mod", FIELD_CAMERA_MODEL},
	{"\xC2\xA9" "xyz", FIELD_LOCATION},
	/* iTunes' content advisory, not a rating. */
	{"rtng", FIELD_NONE},
	/* clang-format on */
};

/* QuickTime's udta atoms, 3GPP's asset boxes and the keys of a 'mdta' handler. */
static const media_mapping quicktime_names[] = {
	/* clang-format off */
	{"\xC2\xA9" "nam", FIELD_TITLE},
	{"titl", FIELD_TITLE},
	{"\xC2\xA9" "ART", FIELD_ARTIST},
	{"\xC2\xA9" "aut", FIELD_ARTIST},
	{"auth", FIELD_ARTIST},
	{"aART", FIELD_ALBUM_ARTIST},
	{"\xC2\xA9" "alb", FIELD_ALBUM},
	{"albm", FIELD_ALBUM},
	{"\xC2\xA9" "cmt", FIELD_COMMENT},
	{"\xC2\xA9" "inf", FIELD_COMMENT},
	{"\xC2\xA9" "des", FIELD_DESCRIPTION},
	{"dscp", FIELD_DESCRIPTION},
	{"desc", FIELD_DESCRIPTION},
	{"ldes", FIELD_SYNOPSIS},
	{"\xC2\xA9" "day", FIELD_CREATED},
	{"yrrc", FIELD_CREATED},
	{"\xC2\xA9" "wrt", FIELD_COMPOSER},
	{"\xC2\xA9" "com", FIELD_COMPOSER},
	{"\xC2\xA9" "prf", FIELD_PERFORMER},
	{"perf", FIELD_PERFORMER},
	{"\xC2\xA9" "gen", FIELD_GENRE},
	{"gnre", FIELD_GENRE},
	{"\xC2\xA9" "cpy", FIELD_COPYRIGHT},
	{"cprt", FIELD_COPYRIGHT},
	{"\xC2\xA9" "swr", FIELD_ENCODER},
	{"\xC2\xA9" "too", FIELD_ENCODER},
	{"\xC2\xA9" "enc", FIELD_ENCODER},
	{"\xC2\xA9" "pub", FIELD_PUBLISHER},
	{"\xC2\xA9" "mak", FIELD_CAMERA_MAKE},
	{"manu", FIELD_CAMERA_MAKE},
	{"\xC2\xA9" "mod", FIELD_CAMERA_MODEL},
	{"modl", FIELD_CAMERA_MODEL},
	{"\xC2\xA9" "xyz", FIELD_LOCATION},
	{"loci", FIELD_LOCATION},
	{"\xC2\xA9" "key", FIELD_KEYWORDS},
	{"kywd", FIELD_KEYWORDS},
	{"keyw", FIELD_KEYWORDS},
	{"trkn", FIELD_TRACK},
	{"disk", FIELD_DISC},
	{"tvsh", FIELD_SHOW},
	{"tvsn", FIELD_SEASON},
	{"tves", FIELD_EPISODE},
	/* 3GPP's content rating, not stars. */
	{"rtng", FIELD_NONE},
	{"com.apple.quicktime.make", FIELD_CAMERA_MAKE},
	{"com.apple.quicktime.model", FIELD_CAMERA_MODEL},
	{"com.apple.quicktime.software", FIELD_ENCODER},
	{"com.apple.quicktime.creationdate", FIELD_CREATED},
	{"com.apple.quicktime.location.ISO6709", FIELD_LOCATION},
	{"com.apple.quicktime.title", FIELD_TITLE},
	{"com.apple.quicktime.displayname", FIELD_DISPLAY_NAME},
	{"com.apple.quicktime.artist", FIELD_ARTIST},
	{"com.apple.quicktime.author", FIELD_ARTIST},
	{"com.apple.quicktime.album", FIELD_ALBUM},
	{"com.apple.quicktime.comment", FIELD_COMMENT},
	{"com.apple.quicktime.information", FIELD_COMMENT},
	{"com.apple.quicktime.description", FIELD_DESCRIPTION},
	{"com.apple.quicktime.keywords", FIELD_KEYWORDS},
	{"com.apple.quicktime.copyright", FIELD_COPYRIGHT},
	{"com.apple.quicktime.genre", FIELD_GENRE},
	{"com.apple.quicktime.publisher", FIELD_PUBLISHER},
	{"com.apple.quicktime.year", FIELD_YEAR},
	{"com.apple.quicktime.rating.user", FIELD_RATING},
	/* clang-format on */
};

/* ID3v2.3 and 2.4 frame IDs, and ID3v2.2's three-letter ones; those the MP3 writer writes by the names
   vocabulary_internal.h gives them. */
static const media_mapping id3v2_names[] = {
	{LF_ID3_TITLE_23, FIELD_TITLE},
	{LF_ID3_TITLE_22, FIELD_TITLE},
	{LF_ID3_ARTIST_23, FIELD_ARTIST},
	{LF_ID3_ARTIST_22, FIELD_ARTIST},
	{LF_ID3_ALBUM_ARTIST_23, FIELD_ALBUM_ARTIST},
	{LF_ID3_ALBUM_ARTIST_22, FIELD_ALBUM_ARTIST},
	{LF_ID3_ALBUM_23, FIELD_ALBUM},
	{LF_ID3_ALBUM_22, FIELD_ALBUM},
	{"TCOM", FIELD_COMPOSER},
	{"TCM", FIELD_COMPOSER},
	{"TPE3", FIELD_PERFORMER},
	{"TP3", FIELD_PERFORMER},
	{LF_ID3_GENRE_23, FIELD_GENRE_REFERENCES},
	{LF_ID3_GENRE_22, FIELD_GENRE_REFERENCES},
	{"TPUB", FIELD_PUBLISHER},
	{"TPB", FIELD_PUBLISHER},
	{LF_ID3_COPYRIGHT_23, FIELD_COPYRIGHT},
	{LF_ID3_COPYRIGHT_22, FIELD_COPYRIGHT},
	{"TENC", FIELD_ENCODER},
	{"TEN", FIELD_ENCODER},
	{"TSSE", FIELD_ENCODER},
	{"TSS", FIELD_ENCODER},
	{LF_ID3_TRACK_23, FIELD_TRACK},
	{LF_ID3_TRACK_22, FIELD_TRACK},
	{LF_ID3_DISC_23, FIELD_DISC},
	{LF_ID3_DISC_22, FIELD_DISC},
	/* The year alone; read_id3v2 makes a date of it with the day and time ID3v2.3 keeps in TDAT and TIME. */
	{LF_ID3_YEAR_23, FIELD_YEAR},
	{LF_ID3_YEAR_22, FIELD_YEAR},
	{LF_ID3_RECORDING_TIME, FIELD_CREATED},
	{"TDRL", FIELD_CREATED_FALLBACK},
	{"TDEN", FIELD_CREATED_FALLBACK},
	{"TDOR", FIELD_ORIGINAL_RELEASE},
	{"TORY", FIELD_ORIGINAL_RELEASE},
	{"TOR", FIELD_ORIGINAL_RELEASE},
	/* Only a comment without a description: "COMM:iTunNORM" and its like are data, not comments. */
	{LF_ID3_COMMENT_23, FIELD_COMMENT},
	{LF_ID3_COMMENT_22, FIELD_COMMENT},
};

/* ID3v1's fields, as read_id3v1 names them after "ID3v1:". */
static const media_mapping id3v1_names[] = {
	/* clang-format off */
	{"title", FIELD_TITLE},
	{"artist", FIELD_ARTIST},
	{"album", FIELD_ALBUM},
	{"year", FIELD_YEAR},
	{"comment", FIELD_COMMENT},
	{"track", FIELD_TRACK},
	{"genre", FIELD_GENRE},
	/* clang-format on */
};

static const media_mapping ape_names[] = {
	{"Title", FIELD_TITLE},
	{"Artist", FIELD_ARTIST},
	{"Album", FIELD_ALBUM},
	{"Album Artist", FIELD_ALBUM_ARTIST},
	{"AlbumArtist", FIELD_ALBUM_ARTIST},
	{"Composer", FIELD_COMPOSER},
	{"Conductor", FIELD_PERFORMER},
	{"Genre", FIELD_GENRE},
	{"Year", FIELD_CREATED},
	{"Record Date", FIELD_CREATED},
	{"Track", FIELD_TRACK},
	{"Disc", FIELD_DISC},
	{"Comment", FIELD_COMMENT},
	{"Copyright", FIELD_COPYRIGHT},
	{"Publisher", FIELD_PUBLISHER},
	{"Label", FIELD_PUBLISHER},
	{"Rating", FIELD_RATING},
};

static const media_mapping riff_info_names[] = {
	{LF_INFO_TITLE, FIELD_TITLE},
	{"TITL", FIELD_TITLE},
	{LF_INFO_ARTIST, FIELD_ARTIST},
	{"IPRD", FIELD_ALBUM},
	{LF_INFO_COMMENT, FIELD_COMMENT},
	{"COMM", FIELD_COMMENT},
	{LF_INFO_CREATED, FIELD_CREATED},
	{"IDIT", FIELD_CREATED},
	{LF_INFO_GENRE, FIELD_GENRE},
	{LF_INFO_COPYRIGHT, FIELD_COPYRIGHT},
	{"ISFT", FIELD_ENCODER},
	{"ITCH", FIELD_ENCODER},
	{"ISBJ", FIELD_DESCRIPTION},
	{"IKEY", FIELD_KEYWORDS},
	{"ITRK", FIELD_TRACK},
	{"IPRT", FIELD_TRACK},
};

/* ASF's Content Description names are looked up first, by the five names vocabulary_internal.h gives them, in the order
   the object keeps them. */
static const media_field asf_content_fields[] = {
	[LF_ASF_CD_TITLE] = FIELD_TITLE,
	[LF_ASF_CD_AUTHOR] = FIELD_ARTIST,
	[LF_ASF_CD_COPYRIGHT] = FIELD_COPYRIGHT,
	/* FFmpeg files the Content Description's description as the comment. */
	[LF_ASF_CD_DESCRIPTION] = FIELD_COMMENT,
	/* The Content Description's rating names an audience, not stars. */
	[LF_ASF_CD_RATING] = FIELD_NONE,
};

static const media_mapping asf_names[] = {
	{"WM/AlbumTitle", FIELD_ALBUM},
	{"WM/AlbumArtist", FIELD_ALBUM_ARTIST},
	{"WM/Composer", FIELD_COMPOSER},
	{"WM/Conductor", FIELD_PERFORMER},
	{"WM/Genre", FIELD_GENRE},
	{"WM/Year", FIELD_YEAR},
	{"WM/TrackNumber", FIELD_TRACK},
	{"WM/Track", FIELD_TRACK_FROM_ZERO},
	{"WM/PartOfSet", FIELD_DISC},
	{"WM/Publisher", FIELD_PUBLISHER},
	{"WM/EncodedBy", FIELD_ENCODER},
	{"WM/ToolName", FIELD_ENCODER},
	{"WM/Tool", FIELD_ENCODER},
	{"WM/EncodingSettings", FIELD_ENCODER},
	{"WM/OriginalReleaseYear", FIELD_ORIGINAL_RELEASE},
	{"WM/OriginalReleaseTime", FIELD_ORIGINAL_RELEASE},
	{LF_WM_CATEGORY, FIELD_CATEGORIES},
	{LF_WM_SHARED_USER_RATING, FIELD_PERCENT_RATING},
};

static const media_mapping matroska_names[] = {
	{"TITLE", FIELD_TITLE},
	{"ARTIST", FIELD_ARTIST},
	{"ALBUM_ARTIST", FIELD_ALBUM_ARTIST},
	{"COMPOSER", FIELD_COMPOSER},
	{"LEAD_PERFORMER", FIELD_PERFORMER},
	{"PERFORMER", FIELD_PERFORMER},
	{"GENRE", FIELD_GENRE},
	{"COMMENT", FIELD_COMMENT},
	{"DESCRIPTION", FIELD_DESCRIPTION},
	{"SUMMARY", FIELD_DESCRIPTION},
	{"SYNOPSIS", FIELD_SYNOPSIS},
	{"COPYRIGHT", FIELD_COPYRIGHT},
	{"PUBLISHER", FIELD_PUBLISHER},
	{"LABEL", FIELD_PUBLISHER},
	{"ENCODER", FIELD_ENCODER},
	{"ENCODED_BY", FIELD_ENCODER},
	{"DATE_RECORDED", FIELD_CREATED},
	{"DATE", FIELD_CREATED},
	{"DATE_RELEASED", FIELD_CREATED_FALLBACK},
	{"DATE_ORIGINAL", FIELD_ORIGINAL_RELEASE},
	{"ORIGINAL_DATE", FIELD_ORIGINAL_RELEASE},
	{"KEYWORDS", FIELD_KEYWORDS},
	{"RATING", FIELD_RATING},
	{"PART_NUMBER", FIELD_TRACK},
	{"TOTAL_PARTS", FIELD_TRACK_COUNT},
	/* Tags that name their level, as mkvmerge and media servers write a series: FFmpeg keys them under their TargetType
       and files them under no property, so a show, season and episode read as nothing. */
	{"COLLECTION/TITLE", FIELD_SHOW},
	{"SEASON/PART_NUMBER", FIELD_SEASON},
	{"EPISODE/PART_NUMBER", FIELD_EPISODE},
};

static const media_mapping vorbis_names[] = {
	{"TITLE", FIELD_TITLE},
	{"ARTIST", FIELD_ARTIST},
	{"ALBUM", FIELD_ALBUM},
	{"ALBUMARTIST", FIELD_ALBUM_ARTIST},
	{"ALBUM ARTIST", FIELD_ALBUM_ARTIST},
	{"COMPOSER", FIELD_COMPOSER},
	{"PERFORMER", FIELD_PERFORMER},
	{"GENRE", FIELD_GENRE},
	{"DATE", FIELD_CREATED},
	{"YEAR", FIELD_YEAR},
	{"TRACKNUMBER", FIELD_TRACK},
	{"TRACKTOTAL", FIELD_TRACK_COUNT},
	{"TOTALTRACKS", FIELD_TRACK_COUNT},
	{"DISCNUMBER", FIELD_DISC},
	{"DISCTOTAL", FIELD_DISC_COUNT},
	{"TOTALDISCS", FIELD_DISC_COUNT},
	{"COMMENT", FIELD_COMMENT},
	{"DESCRIPTION", FIELD_COMMENT},
	{"COPYRIGHT", FIELD_COPYRIGHT},
	{"ORGANIZATION", FIELD_PUBLISHER},
	{"LABEL", FIELD_PUBLISHER},
	{"PUBLISHER", FIELD_PUBLISHER},
	{"ENCODER", FIELD_ENCODER},
	{"ENCODED-BY", FIELD_ENCODER},
	{"ORIGINALDATE", FIELD_ORIGINAL_RELEASE},
	{"ORIGINALYEAR", FIELD_ORIGINAL_RELEASE},
	{"RATING", FIELD_RATING},
};

static const media_mapping flv_names[] = {
	/* clang-format off */
	{"title", FIELD_TITLE},
	{"artist", FIELD_ARTIST},
	{"author", FIELD_ARTIST},
	{"comment", FIELD_COMMENT},
	{"description", FIELD_DESCRIPTION},
	{"keywords", FIELD_KEYWORDS},
	{"creationdate", FIELD_CREATED},
	{"encoder", FIELD_ENCODER},
	{"metadatacreator", FIELD_ENCODER},
	/* clang-format on */
};

static const media_mapping aiff_names[] = {
	/* clang-format off */
	{"NAME", FIELD_TITLE},
	{"AUTH", FIELD_ARTIST},
	{"(c) ", FIELD_COPYRIGHT},
	{"ANNO", FIELD_COMMENT},
	{"COMT", FIELD_COMMENT},
	/* clang-format on */
};

/* FFmpeg's own names, which its muxers write into Matroska, Vorbis, APE, FLV, ASF and QuickTime tags, its demuxers pass
   on unchanged and ID3v2 user text frames are named by. */
static const media_mapping generic_names[] = {
	{"title", FIELD_TITLE},
	{"artist", FIELD_ARTIST},
	{"album", FIELD_ALBUM},
	{"album_artist", FIELD_ALBUM_ARTIST},
	{"composer", FIELD_COMPOSER},
	{"performer", FIELD_PERFORMER},
	{"genre", FIELD_GENRE},
	{"publisher", FIELD_PUBLISHER},
	{"copyright", FIELD_COPYRIGHT},
	{"comment", FIELD_COMMENT},
	{"description", FIELD_DESCRIPTION},
	{"synopsis", FIELD_SYNOPSIS},
	{"show", FIELD_SHOW},
	{"programme", FIELD_SHOW},
	{"encoder", FIELD_ENCODER},
	{"encoded_by", FIELD_ENCODER},
	{"make", FIELD_CAMERA_MAKE},
	{"maker", FIELD_CAMERA_MAKE},
	{"model", FIELD_CAMERA_MODEL},
	{"keywords", FIELD_KEYWORDS},
	{"rating", FIELD_RATING},
	{"date", FIELD_CREATED},
	{"creation_time", FIELD_CREATED},
	{"year", FIELD_YEAR},
	{"originaldate", FIELD_ORIGINAL_RELEASE},
	{"originalyear", FIELD_ORIGINAL_RELEASE},
	{"original_year", FIELD_ORIGINAL_RELEASE},
	{"track", FIELD_TRACK},
	{"disc", FIELD_DISC},
	{"disk", FIELD_DISC},
	{"episode_sort", FIELD_EPISODE},
	{"season_number", FIELD_SEASON},
	{"location", FIELD_LOCATION},
};

static bool find_field(const media_mapping* names, size_t count, dd_string key, bool any_case, media_field* out)
{
	size_t i;
	for (i = 0; i < count; ++i)
	{
		const dd_string name = dd_string_cstr(names[i].key);
		if (any_case ? iequals(name, key) : dd_string_eq(name, key))
		{
			*out = names[i].target;
			return true;
		}
	}
	return false;
}

typedef struct media_target
{
	media_field f;
	/* ID3v1 fills only what the file's other tags left empty. */
	bool only_lacking;
} media_target;

/* The field a name maps to in a family's own table, then in FFmpeg's generic one, which every family falls back to. */
static media_field with_generic(const media_mapping* names, size_t count, dd_string key, bool any_case)
{
	media_field f = FIELD_NONE;
	if (find_field(names, count, key, any_case, &f))
	{
		return f;
	}
	if (!find_field(generic_names, sizeof generic_names / sizeof generic_names[0], key, true, &f))
	{
		f = FIELD_NONE;
	}
	return f;
}

static media_target target_of(const lf_tag_family family, dd_string key)
{
	media_target t = {FIELD_NONE, false};
	const dd_string prefixes[] = {dd_string_cstr("TXXX:"), dd_string_cstr("TXX:")};
	size_t i;

	switch (family)
	{
	case LF_TAG_FAMILY_ITUNES:
		t.f = with_generic(itunes_names, sizeof itunes_names / sizeof itunes_names[0], key, false);
		break;
	case LF_TAG_FAMILY_QUICKTIME:
		t.f = with_generic(quicktime_names, sizeof quicktime_names / sizeof quicktime_names[0], key, false);
		break;
	case LF_TAG_FAMILY_ID3V2:
		for (i = 0; i < 2; ++i)
		{
			if (text_starts_with(key, prefixes[i]))
			{
				t.f = FIELD_NONE;
				if (!find_field(generic_names, sizeof generic_names / sizeof generic_names[0],
				                text_from(key, prefixes[i].len), true, &t.f))
				{
					t.f = FIELD_NONE;
				}
				return t;
			}
		}
		if (!find_field(id3v2_names, sizeof id3v2_names / sizeof id3v2_names[0], key, false, &t.f))
		{
			t.f = FIELD_NONE;
		}
		break;
	case LF_TAG_FAMILY_ID3V1:
		if (text_starts_with(key, dd_string_cstr("ID3v1:")))
		{
			key = text_from(key, 6);
		}
		if (!find_field(id3v1_names, sizeof id3v1_names / sizeof id3v1_names[0], key, false, &t.f))
		{
			t.f = FIELD_NONE;
		}
		t.only_lacking = true;
		break;
	case LF_TAG_FAMILY_APE: t.f = with_generic(ape_names, sizeof ape_names / sizeof ape_names[0], key, true); break;
	case LF_TAG_FAMILY_RIFF_INFO:
		if (!find_field(riff_info_names, sizeof riff_info_names / sizeof riff_info_names[0], key, false, &t.f))
		{
			t.f = FIELD_NONE;
		}
		break;
	case LF_TAG_FAMILY_ASF:
		for (i = 0; i < sizeof LF_ASF_CONTENT_DESCRIPTION_NAMES / sizeof LF_ASF_CONTENT_DESCRIPTION_NAMES[0]; ++i)
		{
			if (text_iis(key, LF_ASF_CONTENT_DESCRIPTION_NAMES[i]))
			{
				t.f = asf_content_fields[i];
				return t;
			}
		}
		t.f = with_generic(asf_names, sizeof asf_names / sizeof asf_names[0], key, true);
		break;
	case LF_TAG_FAMILY_MATROSKA:
		t.f = with_generic(matroska_names, sizeof matroska_names / sizeof matroska_names[0], key, true);
		break;
	case LF_TAG_FAMILY_VORBIS:
		t.f = with_generic(vorbis_names, sizeof vorbis_names / sizeof vorbis_names[0], key, true);
		break;
	case LF_TAG_FAMILY_FLV: t.f = with_generic(flv_names, sizeof flv_names / sizeof flv_names[0], key, true); break;
	case LF_TAG_FAMILY_AIFF:
		if (!find_field(aiff_names, sizeof aiff_names / sizeof aiff_names[0], key, false, &t.f))
		{
			t.f = FIELD_NONE;
		}
		break;
	}

	return t;
}

/* ---- Setting the properties ----------------------------------------------------------------------------------- */

/* Copies a text into the property when it has one and the property may take it: an ID3v1 field takes only what is
   empty. */
static void set_text(dd_arena* arena, dd_string* to, dd_string text, bool only_lacking)
{
	if (text.len != 0 && (!only_lacking || to->len == 0))
	{
		*to = dd_arena_string(arena, text);
	}
}

static void set_count(int32_t* to, dd_string text, bool only_lacking)
{
	int32_t n = 0;
	if (parse_count(text, &n) && n > 0 && (!only_lacking || *to == 0))
	{
		*to = n;
	}
}

static void set_number_and_total(int32_t* number, int32_t* total, dd_string text, bool only_lacking)
{
	int32_t n = 0;
	int32_t of = 0;
	number_and_total(text, &n, &of);
	if (n > 0 && (!only_lacking || *number == 0))
	{
		*number = n;
	}
	if (of > 0 && (!only_lacking || *total == 0))
	{
		*total = of;
	}
}

static void add_comment(dd_arena* arena, lf_properties_draft* p, dd_string text, dd_string language, bool only_lacking)
{
	lf_media_text_draft* slot;
	dd_string code;
	size_t i;

	if ((only_lacking && p->comment_count != 0) || p->comment_count >= max_kept)
	{
		return;
	}

	code = comment_language(arena, language);
	for (i = 0; i < p->comment_count; ++i)
	{
		if (dd_string_eq(p->comments[i].text, text) && dd_string_eq(p->comments[i].language, code))
		{
			return;
		}
	}

	slot = (lf_media_text_draft*)lf_draft_push(arena, (void**)&p->comments, &p->comment_count, &p->comment_cap,
	                                           sizeof(lf_media_text_draft), _Alignof(lf_media_text_draft));
	if (slot == NULL)
	{
		return;
	}
	slot->text = dd_arena_string(arena, text);
	slot->language = code;
}

/* Keywords separated by any of the separators, each trimmed and kept once, without regard to case. */
static void add_keywords(dd_arena* arena, lf_properties_draft* p, dd_string text, const char* separators)
{
	size_t start;

	for (start = 0; p->keyword_count < max_kept;)
	{
		const size_t end = text_find_any(text, separators, start);
		const dd_string word = lf_text_trim(end == npos ? text_from(text, start)
		                                                : lf_string_sub(text, start, end - start));
		bool same = false;
		size_t i;

		for (i = 0; i < p->keyword_count && !same; ++i)
		{
			same = iequals(p->keywords[i], word);
		}
		if (word.len != 0 && !same)
		{
			dd_string* slot = string_push(arena, &p->keywords, &p->keyword_count, &p->keyword_cap);
			if (slot != NULL)
			{
				*slot = dd_arena_string(arena, word);
			}
		}

		if (end == npos)
		{
			break;
		}
		start = end + 1;
	}
}

/* Stars from a number up to 5, else from a percent; nothing for no stars. */
static bool stars_of(dd_string text, int32_t* out)
{
	double value = 0.0;
	long lround_value; /* lround's result, which <math.h> declares as long: converted to rounded at once */
	int64_t rounded;
	int32_t stars;

	if (!parse_decimal(text, &value))
	{
		return false;
	}
	lround_value = lround(value);
	rounded = lround_value;
	stars = rounded <= 5 ? (int32_t)rounded : lf_stars_from_percent((int32_t)(rounded < 100 ? rounded : 100));
	if (stars <= 0)
	{
		return false;
	}
	*out = stars;
	return true;
}

static void apply_date(lf_properties_draft* p, const lf_date* date, bool only_lacking)
{
	if (!lf_date_valid(date) || (only_lacking && lf_date_valid(&p->created)))
	{
		return;
	}
	p->created = *date;
	if (!only_lacking || p->year == 0)
	{
		p->year = date->year;
	}
}

/* The first of the values a tag joined - a repeated Vorbis field, an ID3v2.4 frame of several - for a property that
   holds one, as FFmpeg reads only the first of an ID3v2.4 or APE tag's values. */
static dd_string first_value(dd_string text)
{
	const size_t semicolon = text_find(text, ';', 0);
	return lf_text_trim(semicolon == npos ? text : lf_string_sub(text, 0, semicolon));
}

static void apply_field(dd_arena* arena, lf_properties_draft* p, media_target t, dd_string text, dd_string language)
{
	const bool lacking = t.only_lacking;
	const dd_string one = first_value(text);
	lf_date date;
	int32_t n = 0;
	int32_t stars = 0;

	switch (t.f)
	{
	case FIELD_NONE: break;
	case FIELD_TITLE: set_text(arena, &p->title, text, lacking); break;
	case FIELD_DISPLAY_NAME: set_text(arena, &p->title, text, true); break;
	case FIELD_ARTIST: set_text(arena, &p->artist, text, lacking); break;
	case FIELD_ALBUM: set_text(arena, &p->album, text, lacking); break;
	case FIELD_ALBUM_ARTIST: set_text(arena, &p->album_artist, text, lacking); break;
	case FIELD_COMPOSER: set_text(arena, &p->composer, text, lacking); break;
	case FIELD_PERFORMER: set_text(arena, &p->performer, text, lacking); break;
	case FIELD_GENRE: set_text(arena, &p->genre, text, lacking); break;
	case FIELD_GENRE_REFERENCES: set_text(arena, &p->genre, resolve_genres(arena, text), lacking); break;
	case FIELD_GENRE_NUMBER:
		if (parse_count(one, &n))
		{
			set_text(arena, &p->genre, genre_name(n - 1), lacking);
		}
		else
		{
			set_text(arena, &p->genre, text, lacking);
		}
		break;
	case FIELD_PUBLISHER: set_text(arena, &p->publisher, text, lacking); break;
	case FIELD_COPYRIGHT: set_text(arena, &p->copyright, text, lacking); break;
	case FIELD_DESCRIPTION: set_text(arena, &p->description, text, lacking); break;
	case FIELD_SYNOPSIS: set_text(arena, &p->synopsis, text, lacking); break;
	case FIELD_SHOW: set_text(arena, &p->show, text, lacking); break;
	case FIELD_ENCODER: set_text(arena, &p->encoder, text, lacking); break;
	case FIELD_CAMERA_MAKE: set_text(arena, &p->camera_make, text, lacking); break;
	case FIELD_CAMERA_MODEL: set_text(arena, &p->camera_model, text, lacking); break;
	case FIELD_COMMENT: add_comment(arena, p, text, language, lacking); break;
	case FIELD_KEYWORDS: add_keywords(arena, p, text, ",;"); break;
	case FIELD_CATEGORIES: add_keywords(arena, p, text, ";"); break;
	case FIELD_RATING:
		if (stars_of(one, &stars))
		{
			p->rating = stars;
			p->has_rating = true;
		}
		break;
	case FIELD_PERCENT_RATING:
		if (parse_count(one, &n) && lf_stars_from_percent(n) > 0)
		{
			p->rating = lf_stars_from_percent(n);
			p->has_rating = true;
		}
		break;
	case FIELD_YEAR:
		lf_parse_media_date(one, &date);
		if (lf_date_valid(&date) && (!lacking || p->year == 0))
		{
			p->year = date.year;
		}
		break;
	case FIELD_CREATED:
		lf_parse_media_date(one, &date);
		apply_date(p, &date, lacking);
		break;
	case FIELD_CREATED_FALLBACK:
		if (!lf_date_valid(&p->created))
		{
			lf_parse_media_date(one, &date);
			apply_date(p, &date, lacking);
		}
		break;
	case FIELD_ORIGINAL_RELEASE:
		lf_parse_media_date(one, &date);
		if (lf_date_valid(&date) && (!lacking || !lf_date_valid(&p->original_release)))
		{
			p->original_release = date;
		}
		break;
	case FIELD_TRACK: set_number_and_total(&p->track, &p->track_count, one, lacking); break;
	case FIELD_TRACK_FROM_ZERO:
		if (parse_count(one, &n) && p->track == 0)
		{
			p->track = n + 1;
		}
		break;
	case FIELD_TRACK_COUNT: set_count(&p->track_count, one, lacking); break;
	case FIELD_DISC: set_number_and_total(&p->disc, &p->disc_count, one, lacking); break;
	case FIELD_DISC_COUNT: set_count(&p->disc_count, one, lacking); break;
	case FIELD_SEASON: set_count(&p->season, one, lacking); break;
	case FIELD_EPISODE:
	{
		int32_t of = 0;
		number_and_total(one, &n, &of);
		if (n > 0 && (!lacking || p->episode == 0))
		{
			p->episode = n;
		}
		break;
	}
	case FIELD_MEDIA_KIND:
		if (parse_count(one, &n) && (!lacking || !p->has_media_kind))
		{
			p->media_kind = n;
			p->has_media_kind = true;
		}
		break;
	case FIELD_LOCATION:
	{
		double altitude = NAN;
		lf_gps_position position;

		if (lf_parse_iso6709(one, &position, &altitude))
		{
			p->location = position;
			p->has_location = true;
			p->has_altitude = !isnan(altitude);
			if (p->has_altitude)
			{
				p->altitude = altitude;
			}
		}
		break;
	}
	}
}

/* ---- Dates and places ----------------------------------------------------------------------------------------- */

static size_t digits_at(dd_string s, size_t at)
{
	size_t i = at;
	while (i < s.len && is_digit(s.p[i]))
	{
		++i;
	}
	return i - at;
}

/* The number of count digits from at, which the caller has checked are there. */
static int32_t number_at(dd_string s, size_t at, size_t count)
{
	int32_t v = 0;
	size_t i;
	for (i = 0; i < count; ++i)
	{
		v = v * 10 + (s.p[at + i] - '0');
	}
	return v;
}

static bool valid_day(int32_t year, int32_t month, int32_t day)
{
	static const int32_t days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	bool leap;

	if (year < 1 || year > 9999 || month < 0 || month > 12 || day < 0)
	{
		return false;
	}
	if (month == 0)
	{
		return day == 0;
	}

	leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
	return day <= (month == 2 && leap ? 29 : days[month - 1]);
}

/* The time of day from at: hh, hh:mm or hh:mm:ss, or hhmm and hhmmss as compact dates write it, any fraction of a
   second dropped. */
static bool parse_clock(dd_string s, size_t* at, lf_date* d)
{
	size_t i = *at;
	const size_t lead = digits_at(s, i);
	int32_t hour = 0;
	int32_t minute = 0;
	int32_t second = 0;

	if (lead == 4 || lead == 6)
	{
		hour = number_at(s, i, 2);
		minute = number_at(s, i + 2, 2);
		if (lead == 6)
		{
			second = number_at(s, i + 4, 2);
		}
		i += lead;
	}
	else if (lead == 1 || lead == 2)
	{
		int32_t* const parts[2] = {&minute, &second};
		size_t k;

		hour = number_at(s, i, lead);
		i += lead;

		for (k = 0; k < 2; ++k)
		{
			size_t n;

			if (i >= s.len || s.p[i] != ':')
			{
				break;
			}

			n = digits_at(s, i + 1);
			if (n < 1 || n > 2)
			{
				return false;
			}
			*parts[k] = number_at(s, i + 1, n);
			i += 1 + n;
		}
	}
	else
	{
		return false;
	}

	if (i < s.len && s.p[i] == '.' && digits_at(s, i + 1) > 0)
	{
		i += 1 + digits_at(s, i + 1);
	}
	if (hour > 23 || minute > 59 || second > 59)
	{
		return false;
	}

	d->has_time = 1u;
	d->hour = hour;
	d->minute = minute;
	d->second = second;
	*at = i;
	return true;
}

/* What follows a time of day to the end of the text: nothing, "Z", UTC or GMT, or an offset as +hh, +hhmm or +hh:mm. */
static bool parse_zone(dd_string s, size_t at, lf_date* d)
{
	size_t hours;
	size_t minutes = 0;
	size_t end = 0;
	int32_t hh;
	dd_string zone;

	while (at < s.len && s.p[at] == ' ')
	{
		++at;
	}
	zone = text_from(s, at);
	if (zone.len == 0)
	{
		return true;
	}

	if (text_is(zone, "Z") || text_is(zone, "z") || text_iis(zone, "UTC") || text_iis(zone, "GMT"))
	{
		d->zone = LF_TIME_ZONE_UTC;
		return true;
	}

	if (zone.p[0] != '+' && zone.p[0] != '-')
	{
		return false;
	}

	hours = digits_at(zone, 1);

	if (hours == 2 && zone.len > 3 && zone.p[3] == ':')
	{
		if (digits_at(zone, 4) != 2)
		{
			return false;
		}
		minutes = (size_t)number_at(zone, 4, 2);
		end = 6;
	}
	else if (hours == 2 || hours == 4)
	{
		if (hours == 4)
		{
			minutes = (size_t)number_at(zone, 3, 2);
		}
		end = 1 + hours;
	}
	else
	{
		return false;
	}

	hh = number_at(zone, 1, 2);
	if (end != zone.len || hh > 14 || minutes > 59)
	{
		return false;
	}

	d->zone = LF_TIME_ZONE_OFFSET;
	d->offset_minutes = (zone.p[0] == '-' ? -1 : 1) * (hh * 60 + (int32_t)minutes);
	return true;
}

/* ISO 8601 and the forms near it: "2011", "2011-03", "2011-03-13" with "-", ":" or "/" between, then a time after "T"
   or spaces; and the compact "20110313", "20110313T151349" and "20110313151349". */
static bool parse_numeric_date(dd_string s, lf_date* out)
{
	const size_t lead = digits_at(s, 0);
	size_t i = 0;
	int32_t year = 0;
	int32_t month = 0;
	int32_t day = 0;
	lf_date d;

	if (lead == 4)
	{
		year = number_at(s, 0, 4);
		i = 4;

		if (i < s.len && (s.p[i] == '-' || s.p[i] == ':' || s.p[i] == '/'))
		{
			const uint8_t separator = s.p[i];
			const size_t m = digits_at(s, i + 1);
			if (m < 1 || m > 2)
			{
				return false;
			}
			month = number_at(s, i + 1, m);
			i += 1 + m;

			if (i < s.len && s.p[i] == separator)
			{
				const size_t n = digits_at(s, i + 1);
				if (n < 1 || n > 2)
				{
					return false;
				}
				day = number_at(s, i + 1, n);
				i += 1 + n;
			}
		}
	}
	else if (lead == 8 || lead == 12 || lead == 14)
	{
		year = number_at(s, 0, 4);
		month = number_at(s, 4, 2);
		day = number_at(s, 6, 2);
		i = 8;
	}
	else
	{
		return false;
	}

	/* A month or day of zero is one the writer did not know, as in "1999-00-00". */
	if (!valid_day(year, month, day))
	{
		return false;
	}

	memset(&d, 0, sizeof d);
	d.year = year;
	d.month = month;
	d.day = day;

	if (lead > 8)
	{
		if (!parse_clock(s, &i, &d) || i != lead)
		{
			return false;
		}
	}
	else if (i < s.len && (s.p[i] == 'T' || s.p[i] == 't' || s.p[i] == ' '))
	{
		if (day == 0)
		{
			return false;
		}

		if (s.p[i] == ' ')
		{
			while (i < s.len && s.p[i] == ' ')
			{
				++i;
			}
		}
		else
		{
			++i;
		}

		if (!parse_clock(s, &i, &d))
		{
			return false;
		}
	}

	if (i == s.len)
	{
		*out = d;
		return true;
	}
	if (!d.has_time || !parse_zone(s, i, &d))
	{
		return false;
	}
	*out = d;
	return true;
}

static const char* const day_names[] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
static const char* const month_names[] = {"jan", "feb", "mar", "apr", "may", "jun",
                                          "jul", "aug", "sep", "oct", "nov", "dec"};

/* Which of the names a word begins with - "Mar" or "March" for March - or -1. */
static int32_t name_index(dd_string word, const char* const* names, size_t count)
{
	size_t i;

	if (word.len < 3)
	{
		return -1;
	}
	for (i = 0; i < word.len; ++i)
	{
		if (!is_alpha(word.p[i]))
		{
			return -1;
		}
	}

	for (i = 0; i < count; ++i)
	{
		if (iequals(lf_string_sub(word, 0, 3), dd_string_cstr(names[i])))
		{
			return (int32_t)i;
		}
	}

	return -1;
}

/* The C library's asctime, as AVI's IDIT and FLV's creationdate write dates: "Sun Mar 13 15:13:49 2011", the day of the
   week optional, and UTC or GMT before the year as the date command puts it. */
static bool parse_asctime(dd_string s, lf_date* out)
{
	dd_string words[6];
	size_t count = 0;
	size_t i;
	size_t w = 0;
	int32_t month;
	int32_t day = 0;
	int32_t year = 0;
	size_t at = 0;
	lf_date d;

	memset(words, 0, sizeof words);

	for (i = 0; i < s.len;)
	{
		size_t start;

		if (s.p[i] == ' ' || s.p[i] == '\t')
		{
			++i;
			continue;
		}

		start = i;
		while (i < s.len && s.p[i] != ' ' && s.p[i] != '\t')
		{
			++i;
		}
		if (count == 6)
		{
			return false;
		}
		words[count++] = lf_string_sub(s, start, i - start);
	}

	if (w < count && name_index(words[w], day_names, 7) >= 0)
	{
		++w;
	}
	if (count - w < 4)
	{
		return false;
	}

	month = name_index(words[w++], month_names, 12) + 1;
	if (!parse_count(words[w], &day))
	{
		day = 0;
	}
	if (month == 0 || words[w++].len > 2)
	{
		return false;
	}

	memset(&d, 0, sizeof d);
	if (!parse_clock(words[w], &at, &d) || at != words[w].len)
	{
		return false;
	}
	++w;

	if (count - w == 2)
	{
		if (!text_iis(words[w], "UTC") && !text_iis(words[w], "GMT"))
		{
			return false;
		}
		d.zone = LF_TIME_ZONE_UTC;
		++w;
	}

	if (count - w != 1 || words[w].len != 4)
	{
		return false;
	}
	if (!parse_count(words[w], &year))
	{
		year = 0;
	}
	if (day == 0 || !valid_day(year, month, day))
	{
		return false;
	}

	d.year = year;
	d.month = month;
	d.day = day;
	*out = d;
	return true;
}

/* One ISO 6709 coordinate from at: a sign, then degrees, degrees and minutes, or degrees, minutes and seconds, told
   apart by how many whole digits there are, with a fraction of the last. */
static bool parse_coordinate(dd_string s, size_t* at, size_t degree_digits, double limit, double* out)
{
	size_t i;
	size_t whole;
	int32_t units;
	double fraction = 0.0;
	double value;
	bool negative;

	if (*at >= s.len || (s.p[*at] != '+' && s.p[*at] != '-'))
	{
		return false;
	}

	negative = s.p[*at] == '-';
	i = *at + 1;
	whole = digits_at(s, i);
	if (whole == 0 || whole > degree_digits + 4)
	{
		return false;
	}

	units = number_at(s, i, whole);
	i += whole;

	if (i < s.len && s.p[i] == '.')
	{
		double scale = 0.1;
		for (++i; i < s.len && is_digit(s.p[i]); ++i, scale /= 10)
		{
			fraction += (s.p[i] - '0') * scale;
		}
	}

	if (whole <= degree_digits)
	{
		value = units + fraction;
	}
	else if (whole == degree_digits + 2)
	{
		const double minutes = units % 100 + fraction;
		if (minutes >= 60)
		{
			return false;
		}
		value = units / 100 + minutes / 60;
	}
	else if (whole == degree_digits + 4)
	{
		const int32_t minutes = units / 100 % 100;
		const double seconds = units % 100 + fraction;
		if (minutes >= 60 || seconds >= 60)
		{
			return false;
		}
		value = units / 10000 + minutes / 60.0 + seconds / 3600;
	}
	else
	{
		return false;
	}

	if (value > limit)
	{
		return false;
	}

	*out = negative ? -value : value;
	*at = i;
	return true;
}

void lf_parse_media_date(dd_string text, lf_date* out)
{
	const dd_string s = lf_text_trim(text);
	lf_date d;
	bool ok = false;

	memset(&d, 0, sizeof d);
	if (s.len != 0)
	{
		ok = is_alpha(s.p[0]) ? parse_asctime(s, &d) : parse_numeric_date(s, &d);
	}
	if (ok)
	{
		*out = d;
	}
	else
	{
		memset(out, 0, sizeof *out);
	}
}

bool lf_parse_iso6709(dd_string text, lf_gps_position* out, double* altitude)
{
	const dd_string s = lf_text_trim(text);
	size_t at = 0;
	lf_gps_position position;
	bool has_height = false;
	double height = 0.0;

	memset(&position, 0, sizeof position);
	if (!parse_coordinate(s, &at, 2, 90, &position.latitude) || !parse_coordinate(s, &at, 3, 180, &position.longitude))
	{
		return false;
	}

	if (at < s.len && (s.p[at] == '+' || s.p[at] == '-'))
	{
		const bool negative = s.p[at] == '-';
		size_t end = at + 1;
		double metres = 0.0;

		while (end < s.len && (is_digit(s.p[end]) || s.p[end] == '.'))
		{
			++end;
		}

		if (!parse_decimal(lf_string_sub(s, at + 1, end - at - 1), &metres))
		{
			return false;
		}
		height = negative ? -metres : metres;
		has_height = true;
		at = end;
	}

	/* A coordinate reference system may follow, up to the terminating slash. */
	if (text_starts_with(text_from(s, at), dd_string_cstr("CRS")))
	{
		const size_t slash = text_find(s, '/', at);
		at = slash == npos ? s.len : slash;
	}

	/* After the terminating slash, the place a 3GPP 'loci' box names, as FFmpeg writes it. */
	if (at < s.len && s.p[at] == '/')
	{
		at = s.len;
	}
	if (at != s.len || (position.latitude == 0 && position.longitude == 0))
	{
		return false;
	}

	if (altitude != NULL && has_height)
	{
		*altitude = height;
	}
	*out = position;
	return true;
}

/* ---- Text a tag names: its frames and their parts ------------------------------------------------------------- */

/* A text's length in the bytes a frame's encoding terminates it with, and where what follows its terminator begins. */
typedef struct string_extent
{
	size_t length;
	size_t next;
	bool terminated;
} string_extent;

/* A string in a frame's encoding: a NUL byte ends it, or a pair of them in the UTF-16 encodings. */
static string_extent id3_string(dd_view_u8 bytes, uint8_t encoding)
{
	string_extent e;
	size_t i;

	e.length = bytes.len;
	e.next = bytes.len;
	e.terminated = false;

	if (encoding == 1 || encoding == 2)
	{
		for (i = 0; i + 1 < bytes.len; i += 2)
		{
			if (bytes.p[i] == 0 && bytes.p[i + 1] == 0)
			{
				e.length = i;
				e.next = i + 2;
				e.terminated = true;
				return e;
			}
		}
	}
	else
	{
		for (i = 0; i < bytes.len; ++i)
		{
			if (bytes.p[i] == 0)
			{
				e.length = i;
				e.next = i + 1;
				e.terminated = true;
				return e;
			}
		}
	}

	return e;
}

/* Text in a frame's encoding: 0 Latin-1, 1 UTF-16 with a byte order mark, 2 UTF-16BE, 3 UTF-8. */
typedef struct id3_decoder
{
	uint8_t encoding;
	/* UTF-16 without a mark follows the frame's last mark, else Windows' little-endian. */
	bool big_endian;
} id3_decoder;

static dd_string id3_decode(id3_decoder* decode, dd_arena* arena, dd_view_u8 bytes)
{
	switch (decode->encoding)
	{
	case 0: return lf_text_from_windows_1252(arena, bytes);
	case 1:
		if (bytes.len >= 2 && bytes.p[0] == 0xFE && bytes.p[1] == 0xFF)
		{
			decode->big_endian = true;
		}
		if (bytes.len >= 2 && bytes.p[0] == 0xFF && bytes.p[1] == 0xFE)
		{
			decode->big_endian = false;
		}
		return lf_text_from_utf16(arena, bytes, decode->big_endian);
	case 2: return lf_text_from_utf16(arena, bytes, true);
	default: return lf_text_from_utf8(arena, bytes);
	}
}

/* A text frame's strings: ID3v2.4 separates several with terminators, while before it the first terminator ends the
   text. */
static dd_string id3_values(dd_arena* arena, dd_view_u8 bytes, id3_decoder* decode, bool several)
{
	media_text joined = {NULL, 0, 0};

	while (bytes.len != 0)
	{
		const string_extent extent = id3_string(bytes, decode->encoding);
		append_value(arena, &joined, id3_decode(decode, arena, lf_view_u8_sub(bytes, 0, extent.length)));
		if (!several || !extent.terminated)
		{
			break;
		}
		bytes = lf_view_u8_from(bytes, extent.next);
	}

	return media_text_result(&joined);
}

/* "TXXX:Rip date": a frame's ID with the description or owner that tells it from others of its kind. */
static dd_string frame_key(dd_arena* arena, dd_string id, dd_string description)
{
	const dd_string name = lf_text_trim(description);
	media_text key = {NULL, 0, 0};

	if (name.len == 0)
	{
		return dd_arena_string(arena, id);
	}
	media_text_add(arena, &key, id);
	media_text_add_cstr(arena, &key, ":");
	media_text_add(arena, &key, name);
	return media_text_result(&key);
}

/* "51234 bytes" or "1 byte" for a number a tag states, as text. */
static dd_string number_text(dd_arena* arena, int64_t value)
{
	char text[32];
	const int n = snprintf(text, sizeof text, "%" PRId64, value);
	return dd_arena_string(arena, dd_string_make((const uint8_t*)text, n < 0 ? 0 : (size_t)n));
}

static bool all_digits(dd_string s, size_t n)
{
	size_t i;
	if (s.len != n)
	{
		return false;
	}
	for (i = 0; i < n; ++i)
	{
		if (!is_digit(s.p[i]))
		{
			return false;
		}
	}
	return true;
}

/* A tag's description of a picture or a frame: the key and the text, as the tag's own table lists them. */
static void add_description(dd_arena* arena, lf_media_draft* out, dd_string key, dd_string description)
{
	lf_media_tag_draft* tag = (lf_media_tag_draft*)lf_draft_push(arena, (void**)&out->tags, &out->tag_count,
	                                                             &out->tag_cap, sizeof(lf_media_tag_draft),
	                                                             _Alignof(lf_media_tag_draft));
	if (tag == NULL)
	{
		return;
	}
	tag->key = dd_arena_string(arena, key);
	tag->value = dd_arena_string(arena, description);
	tag->language = media_empty();
}

/* False when the arena refuses the picture, which is then not listed. */
static bool add_picture(dd_arena* arena, lf_media_draft* out, const lf_media_picture_draft* picture)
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

/* A copy of bytes in arena, which keeps them past the temporary they were read in; empty when the arena refuses
   them. */
static dd_view_u8 keep_bytes(dd_arena* arena, dd_view_u8 bytes)
{
	const dd_slice_u8 copy = dd_arena_bytes(arena, bytes.len);

	if (bytes.len == 0)
	{
		return lf_view_u8_make(copy.p, 0);
	}
	if (copy.p == NULL)
	{
		return lf_view_u8_make(NULL, 0);
	}
	memcpy(copy.p, bytes.p, bytes.len);
	return lf_view_u8_make(copy.p, bytes.len);
}

/* ---- ID3v2 ---------------------------------------------------------------------------------------------------- */

/* The most a tag reader holds of one picture's MIME type, description or image may be made from its frames: the fields
   of an attached picture before its image. */
typedef struct picture_fields
{
	dd_string mime;
	int32_t type;
	dd_string description;
	/* Where the image begins, within the frame's data. */
	size_t image;
} picture_fields;

/* What the frames of one tag are read into, and what the end of the tag needs of them. */
typedef struct id3_pass
{
	/* Starts as the properties the tag is applied over, so that its frames apply one by one. */
	lf_media_draft found;
	/* What the scan may still inflate of compressed frames. */
	lf_media_budget* budget;
	dd_arena* arena;
	/* Where a frame's bytes are read, given back after the frame: what the frame keeps is copied into arena. */
	dd_arena* temp;
	bool damaged;
	/* A frame ran past the end of the tag, which makes its packet unreadable to an update. */
	bool overran;
	bool xmp_seen;
	bool has_wmp_rating;
	int32_t wmp_rating;
	bool has_first_rating;
	int32_t first_rating;
	/* ID3v2.3's year, DDMM and HHMM, which together make one date. */
	dd_string year;
	dd_string day_month;
	dd_string clock_text;
} id3_pass;

static dd_string frame_name(const lf_id3_frame* f)
{
	return dd_string_make((const uint8_t*)f->id, f->id_length);
}

static void read_text_frame(id3_pass* pass, dd_string id, dd_view_u8 data, uint32_t version)
{
	id3_decoder decode;
	dd_view_u8 body;
	dd_string value;

	if (data.len == 0 || data.p[0] > 3)
	{
		return;
	}

	decode.encoding = data.p[0];
	decode.big_endian = false;
	body = lf_view_u8_from(data, 1);

	if (text_is(id, "TXXX") || text_is(id, "TXX"))
	{
		const string_extent description = id3_string(body, decode.encoding);
		const dd_string name = id3_decode(&decode, pass->arena, lf_view_u8_sub(body, 0, description.length));

		value = media_empty();
		if (description.terminated)
		{
			value = id3_values(pass->arena, lf_view_u8_from(body, description.next), &decode, version == 4);
		}
		lf_add_tag(&pass->found, pass->arena, LF_TAG_FAMILY_ID3V2, frame_key(pass->arena, id, name), value,
		           media_empty());
		return;
	}

	value = id3_values(pass->arena, body, &decode, version == 4);
	if ((text_is(id, "TYER") || text_is(id, "TYE")) && pass->year.len == 0)
	{
		pass->year = dd_arena_string(pass->arena, lf_text_trim(value));
	}
	if ((text_is(id, "TDAT") || text_is(id, "TDA")) && pass->day_month.len == 0)
	{
		pass->day_month = dd_arena_string(pass->arena, lf_text_trim(value));
	}
	if ((text_is(id, "TIME") || text_is(id, "TIM")) && pass->clock_text.len == 0)
	{
		pass->clock_text = dd_arena_string(pass->arena, lf_text_trim(value));
	}
	lf_add_tag(&pass->found, pass->arena, LF_TAG_FAMILY_ID3V2, id, value, media_empty());
}

/* COMM and USLT: a language, a description, then the text. */
static void read_comment_frame(id3_pass* pass, dd_string id, dd_view_u8 data)
{
	id3_decoder decode;
	dd_view_u8 body;
	string_extent description;
	dd_string language;
	dd_string name;
	dd_string text = media_empty();

	if (data.len < 4 || data.p[0] > 3)
	{
		return;
	}

	decode.encoding = data.p[0];
	decode.big_endian = false;
	language = comment_language(pass->arena, lf_text_from_windows_1252(pass->arena, lf_view_u8_sub(data, 1, 3)));
	body = lf_view_u8_from(data, 4);
	description = id3_string(body, decode.encoding);
	name = id3_decode(&decode, pass->arena, lf_view_u8_sub(body, 0, description.length));
	if (description.terminated)
	{
		text = id3_decode(&decode, pass->arena, lf_view_u8_from(body, description.next));
	}
	lf_add_tag(&pass->found, pass->arena, LF_TAG_FAMILY_ID3V2, frame_key(pass->arena, id, name), text, language);
}

static void read_url_frame(id3_pass* pass, dd_string id, dd_view_u8 data)
{
	id3_decoder decode;
	dd_view_u8 body;
	string_extent description;
	dd_string name;

	if (!text_is(id, "WXXX") && !text_is(id, "WXX"))
	{
		lf_add_tag(&pass->found, pass->arena, LF_TAG_FAMILY_ID3V2, id, lf_text_from_windows_1252(pass->arena, data),
		           media_empty());
		return;
	}

	if (data.len == 0 || data.p[0] > 3)
	{
		return;
	}

	decode.encoding = data.p[0];
	decode.big_endian = false;
	body = lf_view_u8_from(data, 1);
	description = id3_string(body, decode.encoding);
	name = id3_decode(&decode, pass->arena, lf_view_u8_sub(body, 0, description.length));
	if (description.terminated)
	{
		lf_add_tag(&pass->found, pass->arena, LF_TAG_FAMILY_ID3V2, frame_key(pass->arena, id, name),
		           lf_text_from_windows_1252(pass->arena, lf_view_u8_from(body, description.next)), media_empty());
	}
}

/* POPM: who rated, the rating from 1 to 255, and a play count. The rating is chosen at the end. */
static void read_popularimeter(id3_pass* pass, dd_string id, dd_view_u8 data)
{
	const string_extent email = id3_string(data, 0);
	dd_string owner;
	int32_t rating;

	if (!email.terminated || email.next >= data.len)
	{
		return;
	}

	owner = lf_text_from_windows_1252(pass->arena, lf_view_u8_sub(data, 0, email.length));
	rating = data.p[email.next];
	if (dd_string_eq(owner, dd_string_cstr(LF_ID3_WMP_RATING_OWNER)) && !pass->has_wmp_rating)
	{
		pass->has_wmp_rating = true;
		pass->wmp_rating = rating;
	}
	if (!pass->has_first_rating)
	{
		pass->has_first_rating = true;
		pass->first_rating = rating;
	}
	lf_add_tag(&pass->found, pass->arena, LF_TAG_FAMILY_ID3V2, frame_key(pass->arena, id, owner),
	           number_text(pass->arena, rating), media_empty());
}

/* PRIV: an owner, then data. The first owned by "XMP" is the packet, by the rule id3_packet keeps for read_packet and
   the writer. */
static void read_private_frame(id3_pass* pass, dd_string id, dd_view_u8 data)
{
	const string_extent end = id3_string(data, 0);
	const dd_string owner = lf_text_from_windows_1252(pass->arena, lf_view_u8_sub(data, 0, end.length));
	const dd_view_u8 payload = lf_view_u8_from(data, end.next);
	dd_view_u8 packet;

	if (!pass->xmp_seen && lf_id3_xmp_payload(data, &packet))
	{
		pass->xmp_seen = true;
		pass->found.xmp = keep_bytes(pass->arena, packet);
	}

	add_description(pass->arena, &pass->found, frame_key(pass->arena, id, owner), byte_count(pass->arena, payload.len));
}

/* ID3v2.2 names a picture's format in three letters rather than by MIME type. */
static dd_string mime_of_format(dd_string format)
{
	if (text_iis(format, "JPG"))
	{
		return dd_string_cstr("image/jpeg");
	}
	if (text_iis(format, "PNG"))
	{
		return dd_string_cstr("image/png");
	}
	if (text_iis(format, "GIF"))
	{
		return dd_string_cstr("image/gif");
	}
	if (text_iis(format, "BMP"))
	{
		return dd_string_cstr("image/bmp");
	}
	if (text_is(format, "-->"))
	{
		return dd_string_cstr("-->");
	}
	return media_empty();
}

/* APIC: the encoding, a MIME type, the picture type and a description; PIC has a format for the type. */
static bool parse_picture_fields(dd_arena* arena, dd_view_u8 b, uint32_t version, picture_fields* out)
{
	id3_decoder decode;
	picture_fields p;
	size_t at = 1;

	memset(&p, 0, sizeof p);
	p.type = 3;

	if (b.len == 0 || b.p[0] > 3)
	{
		return false;
	}

	decode.encoding = b.p[0];
	decode.big_endian = false;

	if (version == 2)
	{
		if (b.len < 5)
		{
			return false;
		}
		p.mime = mime_of_format(lf_text_from_windows_1252(arena, lf_view_u8_sub(b, 1, 3)));
		at = 4;
	}
	else
	{
		const string_extent mime = id3_string(lf_view_u8_from(b, at), 0);
		if (!mime.terminated)
		{
			return false;
		}
		p.mime = lf_text_trim(lf_text_from_windows_1252(arena, lf_view_u8_sub(b, at, mime.length)));
		at += mime.next;
	}

	if (at >= b.len)
	{
		return false;
	}
	p.type = b.p[at++];

	{
		const string_extent description = id3_string(lf_view_u8_from(b, at), decode.encoding);
		if (!description.terminated)
		{
			return false;
		}

		p.description = lf_text_trim(id3_decode(&decode, arena, lf_view_u8_sub(b, at, description.length)));
		p.image = at + description.next;
	}

	*out = p;
	return true;
}

/* An attached picture, located where its image lies as stored in the file, else copied. */
static void read_picture_frame(id3_pass* pass, lf_file* source, bool in_file, const lf_id3_header* tag,
                               const lf_id3_frame* f, const lf_id3_frame_layout* l)
{
	picture_fields fields;
	bool have = false;
	uint64_t image_size = 0;
	lf_media_picture_draft picture;
	const dd_string name = frame_name(f);

	memset(&fields, 0, sizeof fields);
	memset(&picture, 0, sizeof picture);

	if (lf_id3_layout_plain(l))
	{
		const uint64_t data = lf_id3_frame_body(f) + l->prefix;
		uint64_t data_size;
		size_t k;

		if (f->size < l->prefix)
		{
			return;
		}
		data_size = f->size - l->prefix;

		/* The fields are short: a little is read, and more only for a description that is not. */
		for (k = 0; k < 2; ++k)
		{
			const uint64_t want = k == 0 ? 1024 : (uint64_t)64 * 1024;
			const uint64_t length = want < data_size ? want : data_size;

			have = parse_picture_fields(pass->arena, lf_file_copy(source, data, (size_t)length, pass->temp),
			                            tag->version, &fields);
			if (have || length == data_size)
			{
				break;
			}
		}

		if (!have)
		{
			add_description(pass->arena, &pass->found, name, byte_count(pass->arena, f->size));
			return;
		}

		image_size = data_size - fields.image;
		if (in_file)
		{
			picture.location.offset = data + fields.image;
			picture.location.size = image_size;
		}
		else if (image_size <= max_picture)
		{
			picture.data = lf_file_copy(source, data + fields.image, (size_t)image_size, pass->arena);
		}
	}
	else
	{
		dd_view_u8 data = {NULL, 0};
		const size_t limit = l->compressed ? lf_media_budget_inflate_limit(pass->budget, max_value) : max_value;
		const bool ok = lf_id3_frame_data(source, f, l, limit, pass->temp, &data);

		if (ok && l->compressed)
		{
			lf_media_budget_inflated(pass->budget, data.len);
		}
		if (ok)
		{
			have = parse_picture_fields(pass->arena, data, tag->version, &fields);
		}

		if (!have)
		{
			add_description(pass->arena, &pass->found, name, byte_count(pass->arena, f->size));
			return;
		}

		image_size = data.len - fields.image;
		if (image_size <= max_picture)
		{
			picture.data = keep_bytes(pass->arena, lf_view_u8_from(data, fields.image));
		}
	}

	add_description(pass->arena, &pass->found, name,
	                describe_picture(pass->arena, fields.mime, fields.type, image_size));

	/* "-->" links to a picture elsewhere rather than holding one. */
	if (image_size == 0 || dd_string_eq(fields.mime, dd_string_cstr("-->")) ||
	    (lf_byte_range_empty(picture.location) && picture.data.len == 0))
	{
		return;
	}

	picture.mime_type = fields.mime;
	picture.type = fields.type;
	picture.description = fields.description;
	add_picture(pass->arena, &pass->found, &picture);
}

static void read_frame(id3_pass* pass, lf_file* source, bool in_file, const lf_id3_header* tag, const lf_id3_frame* f)
{
	lf_id3_frame_layout l;
	dd_string id;
	bool known;
	bool ok;
	size_t limit;
	dd_view_u8 data = {NULL, 0};

	if (f->size == 0)
	{
		return;
	}

	l = lf_id3_layout_of(tag, f);
	if (l.encrypted)
	{
		return;
	}

	id = frame_name(f);
	if (text_is(id, "PIC") || text_is(id, "APIC"))
	{
		read_picture_frame(pass, source, in_file, tag, f, &l);
		return;
	}

	known = (id.len != 0 && (id.p[0] == 'T' || id.p[0] == 'W')) || text_is(id, "COM") || text_is(id, "COMM") ||
	        text_is(id, "ULT") || text_is(id, "USLT") || text_is(id, "POP") || text_is(id, "POPM") ||
	        lf_is_id3_private_frame(f->id, f->id_length);

	/* A compressed frame inflates within what the scan has left; one that would pass it is described. */
	limit = l.compressed ? lf_media_budget_inflate_limit(pass->budget, max_value) : max_value;
	ok = known && lf_id3_frame_data(source, f, &l, limit, pass->temp, &data);
	if (ok && l.compressed)
	{
		lf_media_budget_inflated(pass->budget, data.len);
	}

	if (!ok)
	{
		add_description(pass->arena, &pass->found, id, byte_count(pass->arena, f->size));
		return;
	}

	if (id.p[0] == 'T')
	{
		read_text_frame(pass, id, data, tag->version);
	}
	else if (id.p[0] == 'W')
	{
		read_url_frame(pass, id, data);
	}
	else if (text_is(id, "POP") || text_is(id, "POPM"))
	{
		read_popularimeter(pass, id, data);
	}
	else if (lf_is_id3_private_frame(f->id, f->id_length))
	{
		read_private_frame(pass, id, data);
	}
	else
	{
		read_comment_frame(pass, id, data);
	}
}

/* What the end of a tag settles: the rating among its POPM frames, and the date ID3v2.3 spreads over three frames. */
static void finish_id3(id3_pass* pass)
{
	int32_t popm = 0;
	bool has_popm = false;
	char text[17];
	size_t n = 0;
	lf_date date;

	/* Windows Media Player's own rating when it left one, as Diffractor writes it; else the first. */
	if (pass->has_wmp_rating)
	{
		popm = pass->wmp_rating;
		has_popm = true;
	}
	else if (pass->has_first_rating)
	{
		popm = pass->first_rating;
		has_popm = true;
	}

	if (has_popm)
	{
		const int32_t stars = lf_stars_from_popm(popm);
		if (stars > 0)
		{
			pass->found.properties.rating = stars;
			pass->found.properties.has_rating = true;
		}
	}

	if (!all_digits(pass->year, 4) || !all_digits(pass->day_month, 4))
	{
		return;
	}

	/* The year, then the month and the day from DDMM, then the time from HHMM as a time of day when it is whole. */
	memcpy(text, pass->year.p, 4);
	n = 4;
	text[n++] = '-';
	text[n++] = (char)pass->day_month.p[2];
	text[n++] = (char)pass->day_month.p[3];
	text[n++] = '-';
	text[n++] = (char)pass->day_month.p[0];
	text[n++] = (char)pass->day_month.p[1];
	if (all_digits(pass->clock_text, 4))
	{
		text[n++] = 'T';
		text[n++] = (char)pass->clock_text.p[0];
		text[n++] = (char)pass->clock_text.p[1];
		text[n++] = ':';
		text[n++] = (char)pass->clock_text.p[2];
		text[n++] = (char)pass->clock_text.p[3];
	}

	lf_parse_media_date(dd_string_make((const uint8_t*)text, n), &date);
	apply_date(&pass->found.properties, &date, false);
}

/* Ends a sub-read that failed without ending the walk: the reader's failure is set back to what it was before. */
static void absorb_failure(lf_file* f, dd_status before)
{
	if (f->failed != before)
	{
		f->failed = before;
	}
}

/* Whether the walk's reads both succeeded: the tag's own file and the resynchronised stream read through it. */
static bool reads_ok(const lf_file* f, const lf_file* source)
{
	return lf_file_ok(f) && lf_file_ok(source);
}

/* One reading of a tag's frames, keeping what was read before any damage. The tag's resynchronised stream is made in
   tag_temp, which lasts the reading; each frame's bytes are read in frame_temp, given back after the frame. */
static id3_pass read_id3_frames(lf_file* f, uint64_t offset, const lf_id3_header* tag,
                                const lf_properties_draft* properties, lf_id3_sizes sizes, lf_media_budget* budget,
                                dd_arena* arena, dd_arena* tag_temp, dd_arena* frame_temp)
{
	id3_pass pass;
	const dd_status before = f->failed;
	const uint64_t end = offset + lf_id3_end(tag) < f->size ? offset + lf_id3_end(tag) : f->size;
	uint64_t begin = offset + LF_ID3_HEADER_SIZE;
	uint64_t stop = end;
	lf_file* source = f;
	lf_id3_resynchronised whole;
	lf_file resynchronised;
	bool walk = true;

	memset(&pass, 0, sizeof pass);
	pass.found.properties = *properties;
	pass.budget = budget;
	pass.arena = arena;
	pass.temp = frame_temp;

	if (lf_id3_unsynchronised(tag) && tag->version < 4)
	{
		if (lf_id3_resynchronised_init(&whole, f, begin, end, tag_temp))
		{
			lf_file_init_reader(&resynchronised, &whole.reader, tag_temp, LF_FILE_BLOCK_SIZE);
			source = &resynchronised;
			begin = 0;
			stop = whole.size;
		}
		else
		{
			walk = false;
			pass.damaged = true;
		}
	}

	if (walk)
	{
		uint64_t first = 0;

		if (!lf_id3_frames_begin(source, tag, begin, stop, &first))
		{
			pass.damaged = true;
		}
		else
		{
			lf_id3_frame_walker frames;
			lf_id3_frame frame;
			size_t count = 0;
			bool read_failed = false;

			lf_id3_walker_init(&frames, source, tag->version, first, stop, sizes);
			for (;;)
			{
				dd_arena_mark mark;

				if (!lf_id3_walker_next(&frames, &frame))
				{
					break;
				}
				mark = dd_arena_save(frame_temp);
				read_frame(&pass, source, source == f, tag, &frame);
				lf_media_restore(frame_temp, mark);
				if (!reads_ok(f, source))
				{
					read_failed = true;
					break;
				}
				if (++count == max_entries)
				{
					break;
				}
			}

			if (!reads_ok(f, source) || read_failed)
			{
				pass.damaged = true;
			}
			else
			{
				pass.overran = frames.overran;
				pass.damaged = frames.overran || frames.stray;
			}
		}
	}

	/* A read that failed inside the walk has marked the tag damaged, and the file reads on. */
	if (!lf_file_ok(f))
	{
		absorb_failure(f, before);
	}

	finish_id3(&pass);
	return pass;
}

/* Appends each of the pass's tags, then its pictures, to the draft, in the order they were read. */
static void append_tags(dd_arena* arena, lf_media_draft* out, const lf_media_draft* from)
{
	size_t i;

	for (i = 0; i < from->tag_count; ++i)
	{
		lf_media_tag_draft* slot = (lf_media_tag_draft*)lf_draft_push(arena, (void**)&out->tags, &out->tag_count,
		                                                              &out->tag_cap, sizeof(lf_media_tag_draft),
		                                                              _Alignof(lf_media_tag_draft));
		if (slot != NULL)
		{
			*slot = from->tags[i];
		}
	}

	for (i = 0; i < from->picture_count; ++i)
	{
		add_picture(arena, out, &from->pictures[i]);
	}
}

uint64_t lf_read_id3v2(lf_file* f, uint64_t offset, lf_media_budget* budget, dd_arena* arena, lf_media_draft* out)
{
	const dd_status before = f->failed;
	lf_id3_header tag;
	dd_view_u8 bytes;
	id3_pass pass;
	dd_arena tag_temp;
	dd_arena frame_temp;
	dd_allocator tag_alloc;
	dd_allocator frame_alloc;

	if (!lf_file_contains(f, offset, LF_ID3_HEADER_SIZE))
	{
		return 0;
	}
	bytes = lf_file_view(f, offset, LF_ID3_HEADER_SIZE);
	if (!lf_file_ok(f))
	{
		absorb_failure(f, before);
		return 0;
	}
	if (!lf_id3_parse_header(bytes, &tag))
	{
		return 0;
	}

	if (!lf_id3_known_version(&tag) || !tag.size_syncsafe)
	{
		return 0;
	}
	if (lf_id3_compressed(&tag))
	{
		return lf_id3_total(&tag);
	}

	lf_temp_arena_init(&tag_temp, arena, &tag_alloc, 0);
	lf_temp_arena_init(&frame_temp, arena, &frame_alloc, 0);
	pass = read_id3_frames(f, offset, &tag, &out->properties, LF_ID3_SIZES_STANDARD, budget, arena, &tag_temp,
	                       &frame_temp);
	lf_media_free_temp(arena, &tag_temp);

	if (lf_id3_retry_with_plain_sizes(f, offset, &tag, pass.damaged))
	{
		pass = read_id3_frames(f, offset, &tag, &out->properties, LF_ID3_SIZES_PLAIN, budget, arena, &tag_temp,
		                       &frame_temp);
		lf_media_free_temp(arena, &tag_temp);
	}
	lf_media_free_temp(arena, &frame_temp);

	/* The packet is the one lf_id3_packet reads: none from a tag an update could not take whole. */
	if (lf_id3_fault(&tag, offset, f->size) != NULL || pass.overran)
	{
		pass.found.xmp.p = NULL;
		pass.found.xmp.len = 0;
	}

	out->properties = pass.found.properties;
	append_tags(arena, out, &pass.found);
	if (out->xmp.len == 0)
	{
		out->xmp = pass.found.xmp;
	}
	return lf_id3_total(&tag);
}

/* ---- ID3v1 ---------------------------------------------------------------------------------------------------- */

static dd_string id3v1_text(dd_arena* arena, const uint8_t* tag, size_t at, size_t length)
{
	return lf_text_from_unknown(arena, lf_view_u8_make(tag + at, length));
}

bool lf_read_id3v1(lf_file* f, uint64_t offset, dd_arena* arena, lf_media_draft* out)
{
	const dd_status before = f->failed;
	uint8_t tag[128];
	uint8_t track;

	if (!lf_file_contains(f, offset, sizeof tag))
	{
		return false;
	}
	lf_file_read(f, offset, lf_slice_u8_make(tag, sizeof tag));
	if (!lf_file_ok(f))
	{
		absorb_failure(f, before);
		return false;
	}

	if (memcmp(tag, "TAG", 3) != 0)
	{
		return false;
	}

	/* ID3v1.1 gives the comment's last two bytes to a zero and the track. */
	track = tag[125] == 0 && tag[126] != 0 ? tag[126] : 0;

	lf_add_tag(out, arena, LF_TAG_FAMILY_ID3V1, dd_string_cstr("ID3v1:title"), id3v1_text(arena, tag, 3, 30),
	           media_empty());
	lf_add_tag(out, arena, LF_TAG_FAMILY_ID3V1, dd_string_cstr("ID3v1:artist"), id3v1_text(arena, tag, 33, 30),
	           media_empty());
	lf_add_tag(out, arena, LF_TAG_FAMILY_ID3V1, dd_string_cstr("ID3v1:album"), id3v1_text(arena, tag, 63, 30),
	           media_empty());
	lf_add_tag(out, arena, LF_TAG_FAMILY_ID3V1, dd_string_cstr("ID3v1:year"), id3v1_text(arena, tag, 93, 4),
	           media_empty());
	lf_add_tag(out, arena, LF_TAG_FAMILY_ID3V1, dd_string_cstr("ID3v1:comment"),
	           id3v1_text(arena, tag, 97, track != 0 ? 28 : 30), media_empty());
	if (track != 0)
	{
		lf_add_tag(out, arena, LF_TAG_FAMILY_ID3V1, dd_string_cstr("ID3v1:track"), number_text(arena, track),
		           media_empty());
	}
	lf_add_tag(out, arena, LF_TAG_FAMILY_ID3V1, dd_string_cstr("ID3v1:genre"), genre_name(tag[127]), media_empty());
	return true;
}

/* ---- APE ------------------------------------------------------------------------------------------------------ */

static const uint64_t ape_footer_size = 32;
static const uint32_t ape_contains_header = 1u << 31;
static const uint32_t ape_is_header = 1u << 29;

/* The picture type a cover art item's name gives in parentheses: "Cover Art (Back)". */
static int32_t cover_art_type(dd_string key)
{
	static const char* const names[] = {
		/* clang-format off */
		"Other", "Icon", "Other Icon", "Front", "Back", "Leaflet", "Media", "Lead Artist", "Artist", "Conductor",
		"Band", "Composer", "Lyricist", "Recording Location", "During Recording", "During Performance",
		"Video Capture", "Fish", "Illustration", "Band Logotype", "Publisher Logotype",
		/* clang-format on */
	};
	const size_t open = text_find(key, '(', 0);
	const size_t close = text_rfind(key, ')');
	dd_string name;
	size_t i;

	if (open == npos || close == npos || close < open)
	{
		return 3;
	}

	name = lf_text_trim(lf_string_sub(key, open + 1, close - open - 1));
	for (i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		if (text_iis(name, names[i]))
		{
			return (int32_t)i;
		}
	}

	return 0;
}

/* A binary item: cover art is a file's name, a NUL, then the image, which is located. */
static void read_ape_binary(lf_file* f, dd_arena* arena, dd_arena* temp, dd_string key, uint64_t at, uint64_t size,
                            lf_media_draft* out)
{
	lf_media_picture_draft picture;
	dd_view_u8 head;
	size_t nul;
	dd_string name;
	uint64_t name_length;
	uint64_t image_size;

	if (!text_istarts_with(key, dd_string_cstr("Cover Art")))
	{
		add_description(arena, out, key, byte_count(arena, size));
		return;
	}

	head = lf_file_copy(f, at, (size_t)(size < 4096 ? size : 4096), temp);
	if (!lf_file_ok(f))
	{
		return;
	}

	nul = text_find(text_of_view(head), 0, 0);
	if (nul == npos)
	{
		add_description(arena, out, key, byte_count(arena, size));
		return;
	}

	name_length = nul;
	name = lf_text_from_utf8(arena, lf_view_u8_sub(head, 0, nul));
	image_size = size - name_length - 1;

	memset(&picture, 0, sizeof picture);
	picture.location.offset = at + name_length + 1;
	picture.location.size = image_size;
	picture.mime_type = mime_of_file_name(name);
	picture.type = cover_art_type(key);
	picture.description = lf_text_trim(name);

	add_description(arena, out, key, describe_picture(arena, picture.mime_type, picture.type, image_size));
	if (image_size > 0)
	{
		add_picture(arena, out, &picture);
	}
}

/* A key is printable ASCII: nothing a tag names with the bytes above 0x7E or below the space. */
static bool printable_key(dd_string key)
{
	size_t i;
	for (i = 0; i < key.len; ++i)
	{
		if (key.p[i] < 0x20 || key.p[i] > 0x7E)
		{
			return false;
		}
	}
	return true;
}

/* One item of an APE tag at *at: its key, its size and its value, which *at is advanced past. False when the items end
   there. */
static bool read_ape_item(lf_file* f, uint64_t* at, uint64_t end, bool version2, dd_arena* arena, dd_arena* temp,
                          lf_media_draft* out)
{
	const uint32_t size = lf_file_le32(f, *at);
	const uint32_t flags = lf_file_le32(f, *at + 4);
	const size_t room_length = (size_t)(end - *at - 8 < 256 ? end - *at - 8 : 256);
	const dd_view_u8 room = lf_file_view(f, *at + 8, room_length);
	dd_string key;
	uint64_t value;
	uint32_t type;
	dd_view_u8 rest;
	media_text joined = {NULL, 0, 0};
	size_t nul;

	if (!lf_file_ok(f))
	{
		return false;
	}

	/* The key: printable ASCII ended by a NUL, at most 255 characters. */
	nul = text_find(text_of_view(room), 0, 0);
	if (nul == 0 || nul == npos)
	{
		return false;
	}

	key = dd_arena_string(temp, dd_string_make(room.p, nul));
	if (!printable_key(key))
	{
		return false;
	}

	value = *at + 8 + key.len + 1;
	if (size > end - value)
	{
		return false;
	}
	*at = value + size;

	/* APEv2 types an item's value: UTF-8 text, binary, or a locator that is text too. APEv1's are all text. */
	type = version2 ? ((flags >> 1) & 3) : 0;

	if (type == 1)
	{
		read_ape_binary(f, arena, temp, key, value, size, out);
		return true;
	}

	if (type == 3 || size > max_value)
	{
		add_description(arena, out, key, byte_count(arena, size));
		return true;
	}

	/* Several values are separated by NULs. */
	rest = lf_file_copy(f, value, size, temp);
	if (!lf_file_ok(f))
	{
		return false;
	}

	while (rest.len != 0)
	{
		const string_extent part = id3_string(rest, 0);
		const dd_view_u8 slice = lf_view_u8_sub(rest, 0, part.length);
		append_value(temp, &joined, version2 ? lf_text_from_utf8(temp, slice) : lf_text_from_unknown(temp, slice));
		rest = lf_view_u8_from(rest, part.next);
	}

	lf_add_tag(out, arena, LF_TAG_FAMILY_APE, key, media_text_result(&joined), media_empty());
	return true;
}

/* The items between an APE tag's header, or its start, and its footer. Each item is read in temp, given back once it is
   read; what it keeps is copied into arena. */
static void read_ape_items(lf_file* f, uint64_t at, uint64_t end, uint32_t count, bool version2, dd_arena* arena,
                           dd_arena* temp, lf_media_draft* out)
{
	size_t remaining = count < max_entries ? count : max_entries;

	for (; remaining > 0 && at <= end && end - at >= 9; --remaining)
	{
		const dd_arena_mark mark = dd_arena_save(temp);
		const bool more = read_ape_item(f, &at, end, version2, arena, temp, out);

		lf_media_restore(temp, mark);
		if (!more)
		{
			return;
		}
	}
}

uint64_t lf_read_ape_tag(lf_file* f, uint64_t end, dd_arena* arena, lf_media_draft* out)
{
	const dd_status before = f->failed;
	uint8_t footer[32];
	uint32_t version;
	uint64_t size;
	uint32_t count;
	uint32_t flags;
	bool version2;
	uint64_t total;
	dd_arena temp;
	dd_allocator temp_alloc;

	if (end < ape_footer_size || end > f->size)
	{
		return 0;
	}
	lf_file_read(f, end - ape_footer_size, lf_slice_u8_make(footer, sizeof footer));
	if (!lf_file_ok(f))
	{
		absorb_failure(f, before);
		return 0;
	}

	if (memcmp(footer, "APETAGEX", 8) != 0)
	{
		return 0;
	}

	version = lf_load_le32(footer + 8);
	size = lf_load_le32(footer + 12);
	count = lf_load_le32(footer + 16);
	flags = lf_load_le32(footer + 20);

	/* The size counts the items and the footer; APEv2 may put a header of the footer's size before them. */
	if ((version != 1000 && version != 2000) || (flags & ape_is_header) || size < ape_footer_size || size > end)
	{
		return 0;
	}

	version2 = version == 2000;
	total = size + (version2 && (flags & ape_contains_header) ? ape_footer_size : 0);
	if (total > end)
	{
		return 0;
	}

	/* The items read before any damage stand, and the footer still says how far the tag reaches. */
	lf_temp_arena_init(&temp, arena, &temp_alloc, 0);
	read_ape_items(f, end - size, end - ape_footer_size, count, version2, arena, &temp, out);
	lf_media_free_temp(arena, &temp);
	absorb_failure(f, before);
	return total;
}

/* ---- Vorbis comments ------------------------------------------------------------------------------------------ */

/* One field of a Vorbis comment block, in the order its name first appears; a picture is always its own entry. */
typedef struct vorbis_entry
{
	dd_string key;
	media_text value;
	bool picture;
} vorbis_entry;

/* The fields of a block: the entries in order, and a hash of their names, lower-cased, for finding a repeated one. */
typedef struct vorbis_fields
{
	vorbis_entry* entries;
	size_t count;
	size_t cap;
	/* Entry index plus one, or zero for an empty bucket. Its size is a power of two, more than twice the most
	   entries. */
	uint32_t* buckets;
	size_t bucket_count;
} vorbis_fields;

static uint32_t lower_name_hash(dd_string name)
{
	uint32_t h = 2166136261u;
	size_t i;

	for (i = 0; i < name.len; ++i)
	{
		h ^= ascii_lower(name.p[i]);
		h *= 16777619u;
	}
	return h;
}

/* The index of the entry whose name matches key without regard to case, which is made when there is none. npos when the
   arena refuses. */
static size_t vorbis_entry_named(dd_arena* arena, vorbis_fields* fields, dd_string key)
{
	const size_t mask = fields->bucket_count - 1;
	size_t slot = lower_name_hash(key) & mask;
	vorbis_entry* e;

	for (;;)
	{
		const uint32_t found = fields->buckets[slot];
		if (found == 0)
		{
			break;
		}
		if (iequals(fields->entries[found - 1].key, key))
		{
			return found - 1;
		}
		slot = (slot + 1) & mask;
	}

	e = (vorbis_entry*)lf_draft_push(arena, (void**)&fields->entries, &fields->count, &fields->cap,
	                                 sizeof(vorbis_entry), _Alignof(vorbis_entry));
	if (e == NULL)
	{
		return npos;
	}

	e->key = dd_arena_string(arena, key);
	e->picture = false;
	fields->buckets[slot] = (uint32_t)fields->count;
	return fields->count - 1;
}

static void vorbis_add_picture_entry(dd_arena* arena, vorbis_fields* fields, dd_string key, dd_string described)
{
	vorbis_entry* e = (vorbis_entry*)lf_draft_push(arena, (void**)&fields->entries, &fields->count, &fields->cap,
	                                               sizeof(vorbis_entry), _Alignof(vorbis_entry));
	if (e == NULL)
	{
		return;
	}

	e->key = dd_arena_string(arena, key);
	media_text_add(arena, &e->value, described);
	e->picture = true;
}

/* Base64, as a Vorbis comment holds a picture; false for what is not, or decodes past limit. */
static bool base64_decode(dd_arena* arena, dd_string text, size_t limit, dd_view_u8* out)
{
	const size_t capacity = (text.len / 4) * 3 + 3;
	uint8_t* bytes;
	size_t len = 0;
	uint32_t bits = 0;
	uint32_t count = 0;
	bool padded = false;
	size_t i;

	if (text.len / 4 > limit / 3 + 1)
	{
		return false;
	}

	bytes = (uint8_t*)dd_arena_alloc_uninit(arena, capacity, 1);
	if (bytes == NULL)
	{
		return false;
	}

	for (i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		uint32_t v;

		if (c >= 'A' && c <= 'Z')
		{
			v = (uint32_t)(c - 'A');
		}
		else if (c >= 'a' && c <= 'z')
		{
			v = (uint32_t)(c - 'a' + 26);
		}
		else if (c >= '0' && c <= '9')
		{
			v = (uint32_t)(c - '0' + 52);
		}
		else if (c == '+' || c == '-')
		{
			v = 62;
		}
		else if (c == '/' || c == '_')
		{
			v = 63;
		}
		else if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
		{
			continue;
		}
		else if (c == '=')
		{
			padded = true;
			continue;
		}
		else
		{
			return false;
		}

		if (padded)
		{
			return false;
		}

		bits = bits << 6 | v;

		if (++count == 4)
		{
			bytes[len++] = (uint8_t)(bits >> 16);
			bytes[len++] = (uint8_t)(bits >> 8);
			bytes[len++] = (uint8_t)bits;
			bits = 0;
			count = 0;
		}
	}

	if (count == 1)
	{
		return false;
	}
	if (count == 2)
	{
		bytes[len++] = (uint8_t)(bits >> 4);
	}

	if (count == 3)
	{
		bytes[len++] = (uint8_t)(bits >> 10);
		bytes[len++] = (uint8_t)(bits >> 2);
	}

	if (len > limit)
	{
		return false;
	}
	out->p = bytes;
	out->len = len;
	return true;
}

bool lf_read_vorbis_comments(dd_view_u8 block, dd_arena* arena, lf_media_draft* out)
{
	uint32_t vendor_length;
	dd_string vendor;
	size_t at;
	size_t count;
	size_t avail;
	size_t n_max;
	size_t want;
	vorbis_fields fields;
	dd_string* cover_mimes = NULL;
	size_t cover_mime_count = 0;
	size_t cover_mime_cap = 0;
	size_t* covers = NULL;
	size_t cover_count = 0;
	size_t cover_cap = 0;
	bool encoder_field = false;
	dd_arena temp;
	dd_allocator temp_alloc;
	dd_arena_mark mark;
	size_t i;

	if (block.len < 8)
	{
		return false;
	}

	vendor_length = lf_load_le32(block.p);
	if (vendor_length > block.len - 8)
	{
		return false;
	}

	vendor = lf_text_from_utf8(arena, lf_view_u8_sub(block, 4, vendor_length));
	at = 4 + (size_t)vendor_length;
	count = lf_load_le32(block.p + at);
	if (count > max_entries)
	{
		count = max_entries;
	}
	at += 4;

	lf_add_tag(out, arena, LF_TAG_FAMILY_VORBIS, dd_string_cstr("vendor"), vendor, media_empty());

	/* Every field takes at least four bytes, so a block holds no more fields than a quarter of what follows its
	   count. */
	memset(&fields, 0, sizeof fields);
	avail = block.len - at;
	n_max = avail / 4 < count ? avail / 4 : count;
	want = 1;
	while (want < 2 * n_max + 1)
	{
		want <<= 1;
	}
	fields.buckets = (uint32_t*)dd_arena_array(arena, want, sizeof(uint32_t), _Alignof(uint32_t));
	if (fields.buckets == NULL)
	{
		return false;
	}
	fields.bucket_count = want;

	lf_temp_arena_init(&temp, arena, &temp_alloc, 0);
	for (; count > 0 && block.len - at >= 4; --count)
	{
		const uint32_t length = lf_load_le32(block.p + at);
		dd_view_u8 comment;
		size_t equals;
		dd_string key;
		dd_view_u8 value;
		dd_string text;

		at += 4;
		if (length > block.len - at)
		{
			break;
		}

		comment = lf_view_u8_sub(block, at, length);
		at += length;

		/* NAME=value, the name ASCII and the value UTF-8. */
		equals = text_find(text_of_view(comment), '=', 0);
		if (equals == 0 || equals == npos)
		{
			continue;
		}

		/* What a comment's temporaries take is given back once it is read: what the fields keep is copied into
		   arena. */
		mark = dd_arena_save(&temp);
		key = lf_text_from_windows_1252(&temp, lf_view_u8_sub(comment, 0, equals));
		value = lf_view_u8_from(comment, equals + 1);

		if (text_iis(key, "METADATA_BLOCK_PICTURE"))
		{
			/* A FLAC picture block in base64: the form Xiph recommends. */
			dd_string described = byte_count(&temp, value.len);
			dd_view_u8 decoded = {NULL, 0};
			lf_media_picture_draft picture;

			memset(&picture, 0, sizeof picture);
			if (base64_decode(&temp, text_of_view(value), max_value, &decoded) &&
			    lf_read_flac_picture(decoded, 0, arena, &picture))
			{
				described = describe_picture(&temp, picture.mime_type, picture.type, picture.data.len);
				add_picture(arena, out, &picture);
			}

			vorbis_add_picture_entry(arena, &fields, key, described);
		}
		else if (text_iis(key, "COVERART"))
		{
			/* The older form: the image alone in base64, its type in a COVERARTMIME field. */
			dd_string described = byte_count(&temp, value.len);
			dd_view_u8 decoded = {NULL, 0};

			if (base64_decode(&temp, text_of_view(value), max_picture, &decoded) && decoded.len != 0)
			{
				lf_media_picture_draft picture;

				memset(&picture, 0, sizeof picture);
				described = describe_picture(&temp, dd_string_make(NULL, 0), 3, decoded.len);
				picture.data = keep_bytes(arena, decoded);

				/* A cover is recorded only once its picture is listed, so each recorded index names one. */
				if (add_picture(arena, out, &picture))
				{
					size_t* cover_slot = (size_t*)lf_draft_push(arena, (void**)&covers, &cover_count, &cover_cap,
					                                            sizeof(size_t), _Alignof(size_t));
					if (cover_slot != NULL)
					{
						*cover_slot = out->picture_count - 1;
					}
				}
			}

			vorbis_add_picture_entry(arena, &fields, key, described);
		}
		else
		{
			text = lf_text_from_utf8(&temp, value);
			if (text_iis(key, "COVERARTMIME"))
			{
				dd_string* slot = string_push(arena, &cover_mimes, &cover_mime_count, &cover_mime_cap);
				if (slot != NULL)
				{
					*slot = dd_arena_string(arena, lf_text_trim(text));
				}
			}

			{
				const size_t index = vorbis_entry_named(arena, &fields, key);
				if (index != npos)
				{
					append_value(arena, &fields.entries[index].value, text);
				}
			}
		}

		lf_media_restore(&temp, mark);
	}
	lf_media_free_temp(arena, &temp);

	/* The fields in the order their names first appear. A name that repeats, in any case, is one tag of every value
	   joined, as FFmpeg joins them; a picture is always its own, listed where it lies. */
	for (i = 0; i < fields.count; ++i)
	{
		const vorbis_entry* e = &fields.entries[i];
		const dd_string text = media_text_result(&e->value);

		if (e->picture)
		{
			add_description(arena, out, e->key, text);
			continue;
		}

		if (text.len != 0 && target_of(LF_TAG_FAMILY_VORBIS, e->key).f == FIELD_ENCODER)
		{
			encoder_field = true;
		}
		lf_add_tag(out, arena, LF_TAG_FAMILY_VORBIS, e->key, text, media_empty());
	}

	/* Each COVERART takes the COVERARTMIME given in its turn, or the last one given. */
	for (i = 0; i < cover_count && cover_mime_count != 0; ++i)
	{
		lf_media_picture_draft* picture = &out->pictures[covers[i]];
		if (picture->mime_type.len == 0)
		{
			picture->mime_type = cover_mimes[i < cover_mime_count - 1 ? i : cover_mime_count - 1];
		}
	}

	/* The library that wrote the stream, when no field names the encoder. */
	if (!encoder_field && out->properties.encoder.len == 0)
	{
		out->properties.encoder = dd_arena_string(arena, lf_text_trim(vendor));
	}
	return true;
}

/* ---- FLAC pictures -------------------------------------------------------------------------------------------- */

/* The next big-endian 32-bit field of a block, from at. False when fewer than four bytes remain. */
static bool flac_next(dd_view_u8 block, size_t* at, uint32_t* v)
{
	if (block.len - *at < 4)
	{
		return false;
	}
	*v = lf_load_be32(block.p + *at);
	*at += 4;
	return true;
}

bool lf_read_flac_picture(dd_view_u8 block, uint64_t block_offset, dd_arena* arena, lf_media_picture_draft* out)
{
	size_t at = 0;
	uint32_t type = 0;
	uint32_t mime_length = 0;
	uint32_t description_length = 0;
	uint32_t size = 0;
	uint32_t ignored = 0;
	dd_string mime;
	dd_string description;
	lf_media_picture_draft picture;
	uint32_t i;

	if (!flac_next(block, &at, &type) || !flac_next(block, &at, &mime_length) || mime_length > block.len - at)
	{
		return false;
	}
	mime = lf_text_from_windows_1252(arena, lf_view_u8_sub(block, at, mime_length));
	at += mime_length;

	if (!flac_next(block, &at, &description_length) || description_length > block.len - at)
	{
		return false;
	}
	description = lf_text_from_utf8(arena, lf_view_u8_sub(block, at, description_length));
	at += description_length;

	/* The width, height, depth and colour count, then the image's size. */
	for (i = 0; i < 4; ++i)
	{
		if (!flac_next(block, &at, &ignored))
		{
			return false;
		}
	}

	if (!flac_next(block, &at, &size) || size == 0 || dd_string_eq(mime, dd_string_cstr("-->")))
	{
		return false;
	}

	memset(&picture, 0, sizeof picture);
	picture.type = (int32_t)(type < 0x7FFFFFFFu ? type : 0x7FFFFFFFu);
	picture.mime_type = lf_text_trim(mime);
	picture.description = lf_text_trim(description);

	if (block_offset != 0)
	{
		/* Located, so the block need only hold the fields: a scan need not read the image to find it. */
		picture.location.offset = block_offset + at;
		picture.location.size = size;
	}
	else
	{
		dd_slice_u8 copy;
		if (size > block.len - at || size > max_picture)
		{
			return false;
		}
		copy = dd_arena_bytes(arena, size);
		if (size != 0 && copy.p == NULL)
		{
			return false;
		}
		lf_slice_u8_copy(copy, lf_view_u8_sub(block, at, size));
		picture.data.p = copy.p;
		picture.data.len = size;
	}

	*out = picture;
	return true;
}

/* ---- The tags a draft holds ----------------------------------------------------------------------------------- */

void lf_apply_tag(lf_properties_draft* properties, dd_arena* arena, lf_tag_family family, dd_string key,
                  dd_string value, dd_string language)
{
	const dd_string text = lf_text_trim(value);
	if (text.len != 0)
	{
		apply_field(arena, properties, target_of(family, key), text, language);
	}
}

void lf_add_tag(lf_media_draft* out, dd_arena* arena, lf_tag_family family, dd_string key, dd_string value,
                dd_string language)
{
	const dd_string text = lf_text_trim(value);
	dd_string named = language;
	lf_media_tag_draft* tag;

	if (text.len == 0)
	{
		return;
	}

	/* "und" names no language, which is reported as none, as a stream's is. */
	if (text_iis(lf_text_trim(language), "und"))
	{
		named = media_empty();
	}

	tag = (lf_media_tag_draft*)lf_draft_push(arena, (void**)&out->tags, &out->tag_count, &out->tag_cap,
	                                         sizeof(lf_media_tag_draft), _Alignof(lf_media_tag_draft));
	if (tag != NULL)
	{
		tag->key = dd_arena_string(arena, key);
		tag->value = dd_arena_string(arena, text);
		tag->language = dd_arena_string(arena, named);
	}

	lf_apply_tag(&out->properties, arena, family, key, text, named);
}
