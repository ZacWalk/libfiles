// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Scanning ASF files - WMV, WMA and ASF - from their header object: the File Properties'
// duration and date; each stream's properties, with the WAVEFORMATEX or BITMAPINFOHEADER they hold; the
// frame rate, name and language the extended stream properties give a stream, and its bit rate; and the
// tags of the Content Description, the Extended Content Description and the Metadata and Metadata Library
// objects, a WM/Picture located rather than read. The data object's packets are never read. The packet is
// the one the writer reads, in the first XMP object after the data.

#include "asf_internal.h"
#include "media_internal.h"
#include "scan_internal.h"
#include "vocabulary_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* The most of a text value read; a longer one is cut there. */
enum
{
	LF_ASF_MAX_TEXT = 64u * 1024u,
	/* The most of a stream's type-specific data read: its WAVEFORMATEX or BITMAPINFOHEADER, and the codec configuration
	   after it. */
	LF_ASF_MAX_TYPE_SPECIFIC = 1024u * 1024u,
	/* The most a WM/Picture's MIME type and description may take before its image. */
	LF_ASF_MAX_PICTURE_STRINGS = 64u * 1024u
};
/* FILETIME counts 100 ns from 1601; this many seconds lie between then and 1970. */
static const int64_t LF_ASF_FILETIME_TO_UNIX = INT64_C(11644473600);
/* The last stream number ASF has, in seven bits. */
enum
{
	LF_ASF_MAX_STREAM = 127u,
	LF_ASF_STREAM_COUNT = LF_ASF_MAX_STREAM + 1u,
	/* The Extended Stream Properties object's fixed part, up to its name and extension counts' end. */
	LF_ASF_EXTENDED_STREAM_FIXED = 88u
};

typedef struct asf_object_name
{
	const lf_asf_guid* id;
	const char* name;
} asf_object_name;

static const asf_object_name asf_object_names[] = {
	{&lf_asf_header_id, "Header"},
	{&lf_asf_data_id, "Data"},
	{&lf_asf_simple_index_id, "Simple Index"},
	{&lf_asf_index_id, "Index"},
	{&lf_asf_media_object_index_id, "Media Object Index"},
	{&lf_asf_timecode_index_id, "Timecode Index"},
	{&lf_asf_xmp_id, "XMP"},
	{&lf_asf_file_properties_id, "File Properties"},
	{&lf_asf_stream_properties_id, "Stream Properties"},
	{&lf_asf_header_extension_id, "Header Extension"},
	{&lf_asf_codec_list_id, "Codec List"},
	{&lf_asf_script_command_id, "Script Command"},
	{&lf_asf_marker_id, "Marker"},
	{&lf_asf_bitrate_mutual_exclusion_id, "Bitrate Mutual Exclusion"},
	{&lf_asf_error_correction_id, "Error Correction"},
	{&lf_asf_content_description_id, "Content Description"},
	{&lf_asf_extended_content_id, "Extended Content Description"},
	{&lf_asf_content_branding_id, "Content Branding"},
	{&lf_asf_stream_bitrate_id, "Stream Bitrate Properties"},
	{&lf_asf_content_encryption_id, "Content Encryption"},
	{&lf_asf_extended_content_encryption_id, "Extended Content Encryption"},
	{&lf_asf_digital_signature_id, "Digital Signature"},
	{&lf_asf_padding_id, "Padding"},
	{&lf_asf_extended_stream_properties_id, "Extended Stream Properties"},
	{&lf_asf_advanced_mutual_exclusion_id, "Advanced Mutual Exclusion"},
	{&lf_asf_group_mutual_exclusion_id, "Group Mutual Exclusion"},
	{&lf_asf_stream_prioritization_id, "Stream Prioritization"},
	{&lf_asf_bandwidth_sharing_id, "Bandwidth Sharing"},
	{&lf_asf_language_list_id, "Language List"},
	{&lf_asf_metadata_id, "Metadata"},
	{&lf_asf_metadata_library_id, "Metadata Library"},
	{&lf_asf_index_parameters_id, "Index Parameters"},
	{&lf_asf_media_object_index_parameters_id, "Media Object Index Parameters"},
	{&lf_asf_timecode_index_parameters_id, "Timecode Index Parameters"},
	{&lf_asf_compatibility_id, "Compatibility"},
	{&lf_asf_advanced_content_encryption_id, "Advanced Content Encryption"},
};

/* ID3's picture types, which WM/Picture shares. FFmpeg takes any other for "Other". */
static const char* const asf_picture_types[21] = {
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

static uint64_t asf_min_u64(uint64_t a, uint64_t b)
{
	return a < b ? a : b;
}

static uint64_t asf_gcd(uint64_t a, uint64_t b)
{
	while (b != 0)
	{
		const uint64_t t = a % b;
		a = b;
		b = t;
	}
	return a;
}

static bool asf_is(const lf_asf_object* o, const lf_asf_guid id)
{
	return memcmp(o->id, id, sizeof o->id) == 0;
}

/* What the header says of a stream outside its Stream Properties object. */
typedef struct asf_stream_extras
{
	double frame_rate;
	uint64_t data_bitrate;
	uint64_t average_bitrate;
	bool has_language;
	uint16_t language;
	/* A Metadata or Metadata Library record's WM/Language for the stream, the last that gives one: the stream's
	   language when the Language List gives it none, as FFmpeg reads it. */
	dd_string language_record;
	dd_string name;
	lf_media_tag_draft* tags;
	size_t tag_count;
	size_t tag_cap;
	uint64_t aspect_x;
	uint64_t aspect_y;
} asf_stream_extras;

/* The header object's scan: what the File Properties, streams and tags give, and the rows of the structure report. */
typedef struct asf_reader
{
	lf_file* file;
	lf_media_draft* out;
	dd_arena* arena;
	bool inspect;
	bool has_properties;
	dd_view_u8 properties;
	asf_stream_extras* streams;
	asf_stream_extras file_aspect;
	dd_string* languages;
	size_t language_count;
	size_t language_cap;
	lf_rows_draft summary_rows;
	lf_rows_draft object_rows;
	size_t* hidden;
	size_t hidden_count;
	size_t hidden_cap;
	size_t* encrypted;
	size_t encrypted_count;
	size_t encrypted_cap;
} asf_reader;

typedef struct asf_child_walk
{
	asf_reader* r;
	int32_t depth;
} asf_child_walk;

typedef struct asf_descriptor_walk
{
	asf_reader* r;
} asf_descriptor_walk;

static dd_status asf_fail(lf_media_draft* out, dd_status status, const char* text)
{
	out->error_status = status;
	out->error_text = dd_string_cstr(text);
	return status;
}

static dd_status asf_scan_failed(lf_media_context* context, dd_status status)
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
	return asf_fail(context->out, status, text);
}

static dd_string asf_id_text(dd_arena* arena, const char* prefix, uint64_t number)
{
	uint8_t buf[64];
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
	lf_string_buf_add(&b, dd_string_cstr(prefix));
	lf_string_buf_add_u64(&b, number);
	return dd_arena_string(arena, lf_string_buf_text(&b));
}

/* "{75B22630-668E-11CF-A6D9-00AA0062CE6C}": the first three fields are stored little-endian. */
static dd_string asf_guid_text(dd_arena* arena, const uint8_t* g)
{
	char text[64];
	(void)snprintf(text, sizeof text,
	               "{%08" PRIX32 "-%04" PRIX32 "-%04" PRIX32 "-%02" PRIX32 "%02" PRIX32 "-%02" PRIX32 "%02" PRIX32
	               "%02" PRIX32 "%02" PRIX32 "%02" PRIX32 "%02" PRIX32 "}",
	               (uint32_t)lf_load_le32(g), (uint32_t)lf_load_le16(g + 4), (uint32_t)lf_load_le16(g + 6),
	               (uint32_t)g[8], (uint32_t)g[9], (uint32_t)g[10], (uint32_t)g[11], (uint32_t)g[12], (uint32_t)g[13],
	               (uint32_t)g[14], (uint32_t)g[15]);
	return dd_arena_string(arena, dd_string_cstr(text));
}

static dd_string asf_name_of(dd_arena* arena, const lf_asf_guid id)
{
	size_t i;
	for (i = 0; i < sizeof asf_object_names / sizeof asf_object_names[0]; ++i)
	{
		if (memcmp(asf_object_names[i].id, id, sizeof(lf_asf_guid)) == 0)
		{
			return dd_arena_string(arena, dd_string_cstr(asf_object_names[i].name));
		}
	}
	return asf_guid_text(arena, id);
}

/* A UTF-16 value's text, at most LF_ASF_MAX_TEXT bytes of it. */
static dd_string asf_utf16_text(lf_file* f, dd_arena* arena, uint64_t at, uint64_t length)
{
	const dd_view_u8 bytes = lf_file_view(f, at, (size_t)asf_min_u64(length, LF_ASF_MAX_TEXT));
	return lf_text_from_utf16(arena, bytes, false);
}

/* Bytes described in place of their value, in the words the other tag readers use: "7 bytes". */
static dd_string asf_byte_count(dd_arena* arena, uint64_t count)
{
	uint8_t buf[48];
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
	lf_string_buf_add_u64(&b, count);
	lf_string_buf_add(&b, dd_string_cstr(count == 1 ? " byte" : " bytes"));
	return dd_arena_string(arena, lf_string_buf_text(&b));
}

/* "image/jpeg, front cover, 51234 bytes" for a picture. */
static dd_string asf_describe_picture(dd_arena* arena, const lf_media_picture_draft* p)
{
	uint8_t buf[256];
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
	const dd_string bytes = asf_byte_count(arena, p->location.size);

	if (p->mime_type.len != 0)
	{
		lf_string_buf_add(&b, p->mime_type);
		lf_string_buf_add(&b, dd_string_cstr(", "));
	}
	lf_string_buf_add(&b, dd_string_cstr(asf_picture_types[p->type]));
	lf_string_buf_add(&b, dd_string_cstr(", "));
	lf_string_buf_add(&b, bytes);
	return dd_arena_string(arena, lf_string_buf_text(&b));
}

/* Keeps a tag in a list, under its name, when its text has some left after trimming. */
static void asf_push_tag(dd_arena* arena, lf_media_tag_draft** tags, size_t* count, size_t* cap, dd_string key,
                         dd_string value)
{
	lf_media_tag_draft* tag;

	if (value.len == 0)
	{
		return;
	}
	tag = (lf_media_tag_draft*)lf_draft_push(arena, (void**)tags, count, cap, sizeof *tag,
	                                         _Alignof(lf_media_tag_draft));
	if (tag == NULL)
	{
		return;
	}
	tag->key = key;
	tag->value = value;
	tag->language = dd_string_make(NULL, 0);
}

/* The rows of a structure listing, appended as they are. */
static void asf_append_rows(dd_arena* arena, lf_rows_draft* dst, const lf_rows_draft* src)
{
	size_t i;
	for (i = 0; i < src->count; ++i)
	{
		lf_row_draft* slot = (lf_row_draft*)lf_draft_push(arena, (void**)&dst->rows, &dst->count, &dst->cap,
		                                                  sizeof *dst->rows, _Alignof(lf_row_draft));
		if (slot == NULL)
		{
			return;
		}
		*slot = src->rows[i];
	}
}

/* The text a structure row gives a stream: its kind, codec, codec tag, size, rate, channels and bit rate. */
static dd_string asf_stream_text(dd_arena* arena, const lf_media_stream_draft* s)
{
	uint8_t buf[512];
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));

	if (s->kind == LF_MEDIA_STREAM_KIND_VIDEO)
	{
		lf_string_buf_add(&b, dd_string_cstr("video"));
	}
	else if (s->kind == LF_MEDIA_STREAM_KIND_AUDIO)
	{
		lf_string_buf_add(&b, dd_string_cstr("audio"));
	}
	else if (s->kind == LF_MEDIA_STREAM_KIND_SUBTITLE)
	{
		lf_string_buf_add(&b, dd_string_cstr("subtitle"));
	}
	else
	{
		lf_string_buf_add(&b, dd_string_cstr("data"));
	}

	if (s->codec.len != 0)
	{
		lf_string_buf_add(&b, dd_string_cstr(", "));
		lf_string_buf_add(&b, s->codec);
	}
	if (s->codec_tag.len != 0)
	{
		lf_string_buf_add(&b, dd_string_cstr(" ("));
		lf_string_buf_add(&b, s->codec_tag);
		lf_string_buf_add(&b, dd_string_cstr(")"));
	}
	if (s->kind == LF_MEDIA_STREAM_KIND_VIDEO && s->video.width != 0)
	{
		lf_string_buf_add(&b, dd_string_cstr(", "));
		lf_string_buf_add_u64(&b, s->video.width);
		lf_string_buf_add(&b, dd_string_cstr(" x "));
		lf_string_buf_add_u64(&b, s->video.height);
	}
	if (s->kind == LF_MEDIA_STREAM_KIND_AUDIO && s->audio.sample_rate != 0)
	{
		lf_string_buf_add(&b, dd_string_cstr(", "));
		lf_string_buf_add_u64(&b, s->audio.sample_rate);
		lf_string_buf_add(&b, dd_string_cstr(" Hz"));
	}
	if (s->kind == LF_MEDIA_STREAM_KIND_AUDIO && s->audio.channels != 0)
	{
		lf_string_buf_add(&b, dd_string_cstr(", "));
		lf_string_buf_add_u64(&b, s->audio.channels);
		lf_string_buf_add(&b, dd_string_cstr(" channels"));
	}
	if (s->bit_rate != 0)
	{
		lf_string_buf_add(&b, dd_string_cstr(", "));
		lf_string_buf_add_u64(&b, s->bit_rate);
		lf_string_buf_add(&b, dd_string_cstr(" bits a second"));
	}
	return dd_arena_string(arena, lf_string_buf_text(&b));
}

/* A video stream's BITMAPINFOHEADER: the codec's configuration that follows it, where the codec keeps one there. */
static void asf_read_codec_configuration(dd_arena* arena, dd_view_u8 format, lf_media_stream_draft* s);

/* The encoded picture's size, a reserved byte, the size of the format data, and the format data: a BITMAPINFOHEADER and
   what the codec keeps after it. The BITMAPINFOHEADER's size is the one FFmpeg reads; the encoded size stands in when
   it gives none. */
static void asf_read_video_format(dd_arena* arena, dd_view_u8 data, lf_media_stream_draft* s)
{
	uint32_t encoded_width = 0;
	uint32_t encoded_height = 0;

	if (data.len >= 8 && lf_load_le32(data.p) <= LF_MAX_IMAGE_DIMENSION &&
	    lf_load_le32(data.p + 4) <= LF_MAX_IMAGE_DIMENSION)
	{
		encoded_width = lf_load_le32(data.p);
		encoded_height = lf_load_le32(data.p + 4);
	}

	if (data.len >= 11)
	{
		const size_t n = (size_t)asf_min_u64(lf_load_le16(data.p + 9), data.len - 11);
		const dd_view_u8 format = lf_view_u8_sub(data, 11, n);
		lf_read_bitmap_info(format, arena, s);
		asf_read_codec_configuration(arena, format, s);
	}

	if (s->video.width == 0 || s->video.height == 0)
	{
		s->video.width = encoded_width;
		s->video.height = encoded_height;
	}
}

/* The first sequence parameter set among NAL units with start codes: the visitor stops at the first NAL unit of its
   type. */
typedef struct asf_sps_search
{
	bool hevc;
	bool found;
	dd_arena* arena;
	lf_video_header* header;
} asf_sps_search;

static bool asf_sps_nal(void* ctx, dd_view_u8 nal)
{
	asf_sps_search* s = (asf_sps_search*)ctx;
	uint8_t type;

	if (nal.len == 0)
	{
		return true;
	}
	type = s->hevc ? (nal.p[0] >> 1 & 0x3F) : (nal.p[0] & 0x1F);
	if (type != (s->hevc ? 33 : 7))
	{
		return true;
	}

	s->found = s->hevc ? lf_parse_hevc_sps(nal, s->arena, s->header) : lf_parse_h264_sps(nal, s->arena, s->header);
	return false;
}

/* The bytes after a BITMAPINFOHEADER's 40, for the codecs that keep their configuration there. */
static void asf_read_codec_configuration(dd_arena* arena, dd_view_u8 format, lf_media_stream_draft* s)
{
	uint32_t declared;
	dd_view_u8 extra;
	lf_video_header header;
	bool found = false;

	if (format.len <= 40)
	{
		return;
	}

	declared = lf_load_le32(format.p);
	if (declared <= 40)
	{
		return;
	}

	extra = lf_view_u8_sub(format, 40, (size_t)asf_min_u64(declared - 40, format.len - 40));
	lf_video_header_reset(&header);

	if (dd_string_eq(s->codec, (dd_string)DD_STR("h264")) || dd_string_eq(s->codec, (dd_string)DD_STR("hevc")))
	{
		const bool hevc = dd_string_eq(s->codec, (dd_string)DD_STR("hevc"));

		if (extra.p[0] == 1)
		{
			found = hevc ? lf_parse_hevc_config(extra, arena, &header) : lf_parse_avc_config(extra, arena, &header);
		}
		else
		{
			asf_sps_search search;
			memset(&search, 0, sizeof search);
			search.hevc = hevc;
			search.arena = arena;
			search.header = &header;
			lf_for_each_annexb_nal(extra, asf_sps_nal, &search);
			found = search.found;
		}
	}
	else if (dd_string_eq(s->codec, (dd_string)DD_STR("mpeg4")))
	{
		found = lf_parse_mpeg4_video(extra, arena, &header);
	}

	if (found)
	{
		lf_apply_video_header(&header, &s->video);
	}
}

/* A descriptor's value as a number, read little-endian from the bytes it has, at most eight. */
static uint64_t asf_number(lf_file* f, const lf_asf_descriptor* d)
{
	const uint32_t size = d->type == LF_ASF_QWORD_VALUE ? 8u : d->type == LF_ASF_WORD_VALUE ? 2u : 4u;
	const size_t n = (size_t)asf_min_u64(d->value_length, size);
	const dd_view_u8 bytes = lf_file_view(f, d->value_at, n);
	uint64_t v = 0;
	size_t i;

	if (bytes.len != n)
	{
		return 0;
	}
	for (i = n; i-- > 0;)
	{
		v = v << 8 | bytes.p[i];
	}
	return v;
}

static bool asf_numeric(const lf_asf_descriptor* d)
{
	return d->type >= LF_ASF_BOOL_VALUE && d->type <= LF_ASF_WORD_VALUE && d->value_length != 0;
}

/* FFmpeg maps names to its own case-insensitively: whether a name is WM/Language. */
static bool asf_language_name(dd_string name)
{
	static const char wanted[] = "wm/language";
	size_t i;

	if (name.len != sizeof wanted - 1)
	{
		return false;
	}
	for (i = 0; i < name.len; ++i)
	{
		uint8_t c = name.p[i];
		if (c >= 'A' && c <= 'Z')
		{
			c = (uint8_t)(c + ('a' - 'A'));
		}
		if (c != (uint8_t)wanted[i])
		{
			return false;
		}
	}
	return true;
}

/* A Language List's tag as the file keeps it, but for "und", which names none. */
static dd_string asf_known_language(dd_string language)
{
	const bool undetermined = language.len == 3 && (language.p[0] | 0x20) == 'u' && (language.p[1] | 0x20) == 'n' &&
	                          (language.p[2] | 0x20) == 'd';
	dd_string none = {NULL, 0};
	return undetermined ? none : language;
}

/* A stream's, or the file's, extras, for a record's stream number. */
static asf_stream_extras* asf_extras_for(asf_reader* r, uint16_t stream)
{
	return stream == 0 ? &r->file_aspect : &r->streams[stream];
}

/* WM/Picture: the picture type, the image's size, the MIME type and the description - each a NUL-terminated UTF-16
   string - and then the image, which is located rather than read. False when the record is not a picture. */
static bool asf_picture(asf_reader* r, const lf_asf_descriptor* d, lf_media_picture_draft* p)
{
	lf_file* f = r->file;
	dd_view_u8 head;
	uint8_t type;
	uint64_t image_size;
	uint64_t strings_length;
	dd_view_u8 strings;
	size_t mime_end = 0;

	if (d->value_length < 9)
	{
		return false;
	}

	head = lf_file_view(f, d->value_at, 5);
	if (head.len < 5)
	{
		return false;
	}
	type = head.p[0];
	image_size = lf_load_le32(head.p + 1);

	if (image_size == 0 || image_size > d->value_length - 9)
	{
		return false;
	}

	strings_length = d->value_length - 5 - image_size;
	if (strings_length > LF_ASF_MAX_PICTURE_STRINGS)
	{
		return false;
	}

	strings = lf_file_view(f, d->value_at + 5, (size_t)strings_length);
	if (strings.len < strings_length)
	{
		return false;
	}

	while (mime_end + 1 < strings.len && (strings.p[mime_end] | strings.p[mime_end + 1]) != 0)
	{
		mime_end += 2;
	}
	if (mime_end + 1 >= strings.len)
	{
		return false;
	}

	memset(p, 0, sizeof *p);
	p->mime_type = lf_text_trim(lf_text_from_utf16(r->arena, lf_view_u8_sub(strings, 0, mime_end), false));
	p->description = lf_text_trim(lf_text_from_utf16(r->arena, lf_view_u8_from(strings, mime_end + 2), false));

	/* The types are ID3's; FFmpeg takes any other for "Other", as this does. */
	p->type = type <= 20 ? type : 0;
	p->location.offset = d->value_at + 5 + strings_length;
	p->location.size = image_size;
	return true;
}

/* A value as text: text as it is, numbers in decimal and a GUID in its registry form. Empty for bytes, which are
   described instead, and for a type the specification does not define. */
static dd_string asf_value_text(asf_reader* r, const lf_asf_descriptor* d)
{
	dd_string none = {NULL, 0};

	switch (d->type)
	{
	case LF_ASF_UNICODE_VALUE: return asf_utf16_text(r->file, r->arena, d->value_at, d->value_length);
	case LF_ASF_BOOL_VALUE:
	case LF_ASF_DWORD_VALUE:
	case LF_ASF_QWORD_VALUE:
	case LF_ASF_WORD_VALUE:
	{
		uint8_t buf[32];
		lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
		if (d->value_length == 0)
		{
			return none;
		}
		lf_string_buf_add_u64(&b, asf_number(r->file, d));
		return dd_arena_string(r->arena, lf_string_buf_text(&b));
	}
	case LF_ASF_GUID_VALUE:
	{
		dd_view_u8 g = {NULL, 0};
		if (d->value_length >= 16)
		{
			g = lf_file_view(r->file, d->value_at, 16);
		}
		if (g.len != 16)
		{
			return none;
		}
		return asf_guid_text(r->arena, g.p);
	}
	default: return none;
	}
}

/* A descriptor or record: a tag of the file or, for a record of a stream, of that stream. Bytes are described, and so
   give no property its value. */
static void asf_descriptor(asf_reader* r, const lf_asf_descriptor* d)
{
	const dd_string name = lf_text_trim(asf_utf16_text(r->file, r->arena, d->name_at, d->name_length));
	dd_string text = {NULL, 0};
	const bool described = d->type == LF_ASF_BYTE_ARRAY_VALUE;

	if (name.len == 0)
	{
		return;
	}

	if (described)
	{
		lf_media_picture_draft picture;
		bool is_picture;

		if (d->value_length == 0)
		{
			return;
		}

		memset(&picture, 0, sizeof picture);
		is_picture = dd_string_eq(name, (dd_string)DD_STR("WM/Picture")) && asf_picture(r, d, &picture);
		text = is_picture ? asf_describe_picture(r->arena, &picture) : asf_byte_count(r->arena, d->value_length);
		if (is_picture)
		{
			lf_media_picture_draft* slot = (lf_media_picture_draft*)lf_draft_push(r->arena, (void**)&r->out->pictures,
			                                                                      &r->out->picture_count,
			                                                                      &r->out->picture_cap, sizeof *slot,
			                                                                      _Alignof(lf_media_picture_draft));
			if (slot != NULL)
			{
				*slot = picture;
			}
		}
	}
	else
	{
		/* The pixel aspect ratio, for the stream the record names or, given for the file, for each video stream that
		   does not give its own. */
		if ((dd_string_eq(name, (dd_string)DD_STR("AspectRatioX")) ||
		     dd_string_eq(name, (dd_string)DD_STR("AspectRatioY"))) &&
		    asf_numeric(d) && d->stream <= LF_ASF_MAX_STREAM)
		{
			asf_stream_extras* x = asf_extras_for(r, d->stream);
			if (dd_string_eq(name, (dd_string)DD_STR("AspectRatioX")))
			{
				x->aspect_x = asf_number(r->file, d);
			}
			else
			{
				x->aspect_y = asf_number(r->file, d);
			}
		}

		text = asf_value_text(r, d);
	}

	if (d->stream > LF_ASF_MAX_STREAM)
	{
		return;
	}

	if (d->stream == 0 && !described)
	{
		lf_add_tag(r->out, r->arena, LF_TAG_FAMILY_ASF, name, text, dd_string_make(NULL, 0));
		return;
	}

	{
		const dd_string trimmed = lf_text_trim(text);
		if (d->stream == 0)
		{
			asf_push_tag(r->arena, &r->out->tags, &r->out->tag_count, &r->out->tag_cap, name, trimmed);
		}
		else
		{
			asf_push_tag(r->arena, &r->streams[d->stream].tags, &r->streams[d->stream].tag_count,
			             &r->streams[d->stream].tag_cap, name, trimmed);
		}

		if (d->stream != 0 && d->type == LF_ASF_UNICODE_VALUE && trimmed.len != 0 && asf_language_name(name))
		{
			r->streams[d->stream].language_record = trimmed;
		}
	}
}

static void asf_descriptor_visit(void* ctx, const lf_asf_descriptor* d)
{
	asf_descriptor(((asf_descriptor_walk*)ctx)->r, d);
}

static void asf_child(asf_reader* r, const lf_asf_object* o, int32_t depth);
static void asf_extended_child_visit(void* ctx, const lf_asf_object* o);

static void asf_child_visit(void* ctx, const lf_asf_object* o)
{
	asf_child_walk* w = (asf_child_walk*)ctx;
	asf_child(w->r, o, w->depth);
}

static void asf_object_row(asf_reader* r, const lf_asf_object* o, int32_t depth)
{
	uint8_t buf[128];
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
	lf_row_draft* row;

	lf_string_buf_add(&b, (dd_string)DD_STR("offset "));
	lf_string_buf_add_u64(&b, o->start);
	lf_string_buf_add(&b, (dd_string)DD_STR(", "));
	lf_string_buf_add_u64(&b, o->size);
	lf_string_buf_add(&b, (dd_string)DD_STR(" bytes"));

	row = lf_rows_add(r->arena, &r->object_rows, asf_name_of(r->arena, o->id), lf_string_buf_text(&b));
	if (row == NULL)
	{
		return;
	}
	row->depth = depth;
	row->id = asf_id_text(r->arena, "asf.object.", o->start);
}

/* What the walk of the header could not read: a row of the listing, in inspect. */
static void asf_damaged(asf_reader* r, uint64_t at, uint64_t end, int32_t depth)
{
	uint8_t buf[128];
	lf_string_buf b;
	lf_row_draft* row;

	if (!r->inspect)
	{
		return;
	}

	b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
	lf_string_buf_add(&b, (dd_string)DD_STR("offset "));
	lf_string_buf_add_u64(&b, at);
	lf_string_buf_add(&b, (dd_string)DD_STR(", "));
	lf_string_buf_add_u64(&b, end - at);
	lf_string_buf_add(&b, (dd_string)DD_STR(" bytes"));

	row = lf_rows_add(r->arena, &r->object_rows, (dd_string)DD_STR("Unreadable"), lf_string_buf_text(&b));
	if (row != NULL)
	{
		row->depth = depth;
	}
}

static void asf_file_properties(asf_reader* r, const lf_asf_object* o)
{
	dd_view_u8 bytes;

	if (r->has_properties || o->size < LF_ASF_FILE_PROPERTIES_SIZE)
	{
		return;
	}

	bytes = lf_file_copy(r->file, o->start, LF_ASF_FILE_PROPERTIES_SIZE, r->arena);
	if (!lf_file_ok(r->file))
	{
		return;
	}
	r->properties = bytes;
	r->has_properties = true;
}

static void asf_push_stream_index(dd_arena* arena, size_t** list, size_t* count, size_t* cap, size_t value)
{
	size_t* slot = (size_t*)lf_draft_push(arena, (void**)list, count, cap, sizeof **list, _Alignof(size_t));
	if (slot != NULL)
	{
		*slot = value;
	}
}

/* The Stream Properties object: a stream's type, its format and its flags. A stream an Extended Stream Properties
   object declares is hidden in the listing, and one whose content is encrypted is so marked. */
static void asf_stream_properties(asf_reader* r, const lf_asf_object* o, bool embedded)
{
	lf_file* f = r->file;
	dd_arena* arena = r->arena;
	dd_view_u8 h;
	dd_view_u8 specific;
	lf_asf_guid type;
	uint64_t specific_length;
	uint64_t available;
	uint16_t flags;
	lf_media_stream_draft* s;

	if (o->size < LF_ASF_STREAM_PROPERTIES_FIXED)
	{
		return;
	}

	h = lf_file_view(f, o->start, LF_ASF_STREAM_PROPERTIES_FIXED);
	if (h.len < LF_ASF_STREAM_PROPERTIES_FIXED)
	{
		return;
	}
	memcpy(type, h.p + 24, sizeof type);
	specific_length = lf_load_le32(h.p + 64);
	flags = lf_load_le16(h.p + 72);

	available = o->size - LF_ASF_STREAM_PROPERTIES_FIXED;
	specific = lf_file_copy(f, o->start + LF_ASF_STREAM_PROPERTIES_FIXED,
	                        (size_t)asf_min_u64(asf_min_u64(specific_length, available), LF_ASF_MAX_TYPE_SPECIFIC),
	                        arena);
	if (!lf_file_ok(f))
	{
		return;
	}

	if (embedded)
	{
		asf_push_stream_index(arena, &r->hidden, &r->hidden_count, &r->hidden_cap, r->out->stream_count);
	}
	if ((flags & 0x8000) != 0)
	{
		asf_push_stream_index(arena, &r->encrypted, &r->encrypted_count, &r->encrypted_cap, r->out->stream_count);
	}

	s = lf_media_stream_push(arena, r->out);
	if (s == NULL)
	{
		return;
	}
	s->id = flags & 0x7Fu;

	if (memcmp(type, lf_asf_audio_media_id, sizeof type) == 0)
	{
		uint32_t bytes_per_second = 0;
		s->kind = LF_MEDIA_STREAM_KIND_AUDIO;
		(void)lf_read_wave_format(specific, arena, s, &bytes_per_second, NULL);
		if (s->bit_rate == 0)
		{
			s->bit_rate = (uint64_t)bytes_per_second * 8;
		}
	}
	else if (memcmp(type, lf_asf_video_media_id, sizeof type) == 0)
	{
		s->kind = LF_MEDIA_STREAM_KIND_VIDEO;
		asf_read_video_format(arena, specific, s);
	}
	else
	{
		/* Command, JFIF, binary and file transfer streams: script commands, slides and opaque data. */
		s->kind = LF_MEDIA_STREAM_KIND_DATA;
		if (memcmp(type, lf_asf_jfif_media_id, sizeof type) == 0 ||
		    memcmp(type, lf_asf_degradable_jpeg_media_id, sizeof type) == 0)
		{
			s->codec = dd_string_cstr("mjpeg");
		}
	}
}

static void asf_header_extension(asf_reader* r, const lf_asf_object* o)
{
	asf_child_walk w;
	const uint64_t end = lf_asf_object_end(o);
	uint64_t stop;

	if (o->size < LF_ASF_EXTENSION_FIXED)
	{
		return;
	}

	w.r = r;
	w.depth = 2;
	stop = lf_asf_walk_objects(r->file, o->start + LF_ASF_EXTENSION_FIXED, end, asf_child_visit, &w);
	if (stop != end)
	{
		asf_damaged(r, stop, end, 2);
	}
}

static void asf_content_description(asf_reader* r, const lf_asf_object* o)
{
	lf_byte_range fields[5];
	size_t count;
	size_t i;

	memset(fields, 0, sizeof fields);
	count = lf_asf_content_description_fields(r->file, o->start + LF_ASF_OBJECT_HEADER, lf_asf_object_end(o), fields);

	for (i = 0; i < count; ++i)
	{
		lf_add_tag(r->out, r->arena, LF_TAG_FAMILY_ASF, dd_string_cstr(LF_ASF_CONTENT_DESCRIPTION_NAMES[i]),
		           asf_utf16_text(r->file, r->arena, fields[i].offset, fields[i].size), dd_string_make(NULL, 0));
	}
}

static void asf_extended_content(asf_reader* r, const lf_asf_object* o)
{
	asf_descriptor_walk w;
	w.r = r;
	(void)lf_asf_walk_content_descriptors(r->file, o->start + LF_ASF_OBJECT_HEADER, lf_asf_object_end(o),
	                                      asf_descriptor_visit, &w, true);
}

static void asf_metadata(asf_reader* r, const lf_asf_object* o)
{
	asf_descriptor_walk w;
	w.r = r;
	(void)lf_asf_walk_metadata_records(r->file, o->start + LF_ASF_OBJECT_HEADER, lf_asf_object_end(o),
	                                   asf_descriptor_visit, &w);
}

/* A stream's leaky bucket, language, frame time and names, then the systems that extend its payloads, and last, for a
   stream the header lists nowhere else, its Stream Properties object. */
static void asf_extended_stream_properties(asf_reader* r, const lf_asf_object* o, int32_t depth)
{
	dd_view_u8 h;
	uint32_t data_bitrate;
	uint16_t number;
	uint16_t language;
	uint64_t frame_time;
	uint16_t name_count;
	uint16_t extension_count;
	asf_stream_extras ignored;
	asf_stream_extras* x;
	uint64_t end;
	uint64_t pos;
	uint16_t i;

	if (o->size < LF_ASF_EXTENDED_STREAM_FIXED)
	{
		return;
	}

	h = lf_file_view(r->file, o->start, LF_ASF_EXTENDED_STREAM_FIXED);
	if (h.len < LF_ASF_EXTENDED_STREAM_FIXED)
	{
		return;
	}
	data_bitrate = lf_load_le32(h.p + 40);
	number = lf_load_le16(h.p + 72);
	language = lf_load_le16(h.p + 74);
	frame_time = lf_asf_load_le64(h.p + 76);
	name_count = lf_load_le16(h.p + 84);
	extension_count = lf_load_le16(h.p + 86);

	memset(&ignored, 0, sizeof ignored);
	x = number >= 1 && number <= LF_ASF_MAX_STREAM ? &r->streams[number] : &ignored;
	x->data_bitrate = data_bitrate;
	x->has_language = true;
	x->language = language;

	/* In 100 ns units. A frame time under 10 microseconds is no frame rate. */
	if (frame_time >= 100)
	{
		x->frame_rate = 10000000.0 / (double)frame_time;
	}

	end = lf_asf_object_end(o);
	pos = o->start + LF_ASF_EXTENDED_STREAM_FIXED;

	for (i = 0; i < name_count; ++i)
	{
		uint64_t length;

		if (end - pos < 4)
		{
			return;
		}
		length = lf_file_le16(r->file, pos + 2);
		if (end - pos - 4 < length)
		{
			return;
		}

		if (x->name.len == 0)
		{
			x->name = lf_text_trim(asf_utf16_text(r->file, r->arena, pos + 4, length));
		}
		pos += 4 + length;
	}

	for (i = 0; i < extension_count; ++i)
	{
		uint64_t length;

		if (end - pos < 22)
		{
			return;
		}
		length = lf_file_le32(r->file, pos + 18);
		if (end - pos - 22 < length)
		{
			return;
		}
		pos += 22 + length;
	}

	if (!lf_file_ok(r->file))
	{
		return;
	}

	{
		asf_child_walk w;
		w.r = r;
		w.depth = depth;
		(void)lf_asf_walk_objects(r->file, pos, end, asf_extended_child_visit, &w);
	}
}

/* The Extended Stream Properties' objects, read in the same walk as the header's: each is a row in inspect, and a
   Stream Properties object is a hidden stream. */
static void asf_extended_stream_children(asf_reader* r, const lf_asf_object* c, int32_t depth)
{
	if (r->inspect)
	{
		asf_object_row(r, c, depth + 1);
	}
	if (asf_is(c, lf_asf_stream_properties_id))
	{
		asf_stream_properties(r, c, true);
	}
}

static void asf_extended_child_visit(void* ctx, const lf_asf_object* o)
{
	asf_child_walk* w = (asf_child_walk*)ctx;
	asf_extended_stream_children(w->r, o, w->depth);
}

static void asf_stream_bitrates(asf_reader* r, const lf_asf_object* o)
{
	uint16_t count;
	uint64_t pos;
	uint32_t i;

	if (o->size < LF_ASF_OBJECT_HEADER + 2)
	{
		return;
	}

	count = lf_file_le16(r->file, o->start + LF_ASF_OBJECT_HEADER);
	pos = o->start + LF_ASF_OBJECT_HEADER + 2;

	for (i = 0; i < count && lf_asf_object_end(o) - pos >= 6; ++i, pos += 6)
	{
		const uint16_t number = lf_file_le16(r->file, pos) & 0x7Fu;
		if (number != 0)
		{
			r->streams[number].average_bitrate = lf_file_le32(r->file, pos + 2);
		}
	}
}

static void asf_add_language(asf_reader* r, dd_string language)
{
	dd_string* slot = (dd_string*)lf_draft_push(r->arena, (void**)&r->languages, &r->language_count, &r->language_cap,
	                                            sizeof *r->languages, _Alignof(dd_string));
	if (slot != NULL)
	{
		*slot = asf_known_language(language);
	}
}

static void asf_language_list(asf_reader* r, const lf_asf_object* o)
{
	uint16_t count;
	uint64_t pos;
	uint32_t i;

	if (r->language_count != 0 || o->size < LF_ASF_OBJECT_HEADER + 2)
	{
		return;
	}

	count = lf_file_le16(r->file, o->start + LF_ASF_OBJECT_HEADER);
	pos = o->start + LF_ASF_OBJECT_HEADER + 2;

	for (i = 0; i < count && pos < lf_asf_object_end(o); ++i)
	{
		const uint64_t length = lf_file_u8(r->file, pos);
		if (lf_asf_object_end(o) - pos - 1 < length)
		{
			return;
		}

		asf_add_language(r, lf_text_trim(asf_utf16_text(r->file, r->arena, pos + 1, length)));
		pos += 1 + length;
	}
}

/* The header's child objects, at the depth they lie at. */
static void asf_child(asf_reader* r, const lf_asf_object* o, int32_t depth)
{
	if (r->inspect)
	{
		asf_object_row(r, o, depth);
	}

	if (asf_is(o, lf_asf_file_properties_id))
	{
		asf_file_properties(r, o);
	}
	else if (asf_is(o, lf_asf_stream_properties_id))
	{
		asf_stream_properties(r, o, depth > 1);
	}
	else if (asf_is(o, lf_asf_header_extension_id) && depth == 1)
	{
		asf_header_extension(r, o);
	}
	else if (asf_is(o, lf_asf_content_description_id))
	{
		asf_content_description(r, o);
	}
	else if (asf_is(o, lf_asf_extended_content_id))
	{
		asf_extended_content(r, o);
	}
	else if (asf_is(o, lf_asf_stream_bitrate_id))
	{
		asf_stream_bitrates(r, o);
	}
	else if (asf_is(o, lf_asf_extended_stream_properties_id))
	{
		asf_extended_stream_properties(r, o, depth);
	}
	else if (asf_is(o, lf_asf_language_list_id))
	{
		asf_language_list(r, o);
	}
	else if (asf_is(o, lf_asf_metadata_id) || asf_is(o, lf_asf_metadata_library_id))
	{
		asf_metadata(r, o);
	}
}

/* Each stream's extras go into its stream: its frame rate and aspect ratio, bit rate, language, title and tags. Each
   stream is claimed once. */
static void asf_finish_streams(asf_reader* r)
{
	bool claimed[LF_ASF_STREAM_COUNT];
	size_t i;

	memset(claimed, 0, sizeof claimed);

	for (i = 0; i < r->out->stream_count; ++i)
	{
		lf_media_stream_draft* s = &r->out->streams[i];
		asf_stream_extras* x;
		size_t number;

		if (s->id == 0 || s->id > LF_ASF_MAX_STREAM)
		{
			continue;
		}

		number = (size_t)s->id;
		if (claimed[number])
		{
			continue;
		}

		claimed[number] = true;
		x = &r->streams[number];

		if (s->kind == LF_MEDIA_STREAM_KIND_VIDEO)
		{
			const asf_stream_extras* aspect;

			if (!(s->video.frame_rate > 0))
			{
				s->video.frame_rate = x->frame_rate;
			}

			aspect = x->aspect_x != 0 && x->aspect_y != 0 ? x : &r->file_aspect;

			if (aspect->aspect_x != 0 && aspect->aspect_y != 0)
			{
				const uint64_t divisor = asf_gcd(aspect->aspect_x, aspect->aspect_y);
				const uint64_t width = aspect->aspect_x / divisor;
				const uint64_t height = aspect->aspect_y / divisor;

				if (width <= UINT32_MAX && height <= UINT32_MAX)
				{
					s->video.pixel_aspect_width = (uint32_t)width;
					s->video.pixel_aspect_height = (uint32_t)height;
				}
			}
		}

		if (s->bit_rate == 0)
		{
			s->bit_rate = x->average_bitrate != 0 ? x->average_bitrate : x->data_bitrate;
		}
		if (x->has_language && x->language < r->language_count)
		{
			s->language = r->languages[x->language];
		}
		if (s->language.len == 0)
		{
			s->language = asf_known_language(x->language_record);
		}
		if (x->name.len != 0)
		{
			s->title = x->name;
		}

		{
			size_t k;
			for (k = 0; k < x->tag_count; ++k)
			{
				lf_media_tag_draft* slot = (lf_media_tag_draft*)lf_draft_push(r->arena, (void**)&s->tags, &s->tag_count,
				                                                              &s->tag_cap, sizeof *slot,
				                                                              _Alignof(lf_media_tag_draft));
				if (slot != NULL)
				{
					*slot = x->tags[k];
				}
			}
		}
	}
}

/* What the File Properties say of the whole file. A broadcast file is still being written, and its duration and date
   are not yet true. */
static void asf_finish_file(asf_reader* r)
{
	dd_view_u8 p;
	bool broadcast;
	uint64_t created;
	uint64_t play;
	uint64_t preroll;
	lf_media_draft* out = r->out;

	if (!r->has_properties)
	{
		return;
	}

	p = r->properties;
	broadcast = lf_asf_broadcast(p);
	created = lf_asf_load_le64(p.p + LF_ASF_CREATION_DATE_AT);
	play = lf_asf_load_le64(p.p + LF_ASF_PLAY_DURATION_AT);
	preroll = lf_asf_load_le64(p.p + LF_ASF_PREROLL_AT);

	if (r->inspect)
	{
		const uint32_t flags = lf_load_le32(p.p + LF_ASF_FLAGS_AT);
		const uint32_t min_packet = lf_load_le32(p.p + LF_ASF_MIN_PACKET_SIZE_AT);
		const uint32_t max_packet = lf_load_le32(p.p + LF_ASF_MAX_PACKET_SIZE_AT);
		const uint32_t max_bitrate = lf_load_le32(p.p + LF_ASF_MAX_BITRATE_AT);
		uint8_t buf[128];
		lf_string_buf b;
		char seconds[48];

		b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
		if (broadcast)
		{
			lf_string_buf_add(&b, (dd_string)DD_STR("broadcast"));
		}
		if ((flags & 2) != 0)
		{
			if (b.len == 0)
			{
				lf_string_buf_add(&b, (dd_string)DD_STR("seekable"));
			}
			else
			{
				lf_string_buf_add(&b, (dd_string)DD_STR(", seekable"));
			}
		}

		{
			uint8_t vb[64];
			lf_string_buf v = lf_string_buf_make(lf_slice_u8_make(vb, sizeof vb));
			lf_string_buf_add_u64(&v, lf_asf_load_le64(p.p + LF_ASF_FILE_SIZE_AT));
			lf_string_buf_add(&v, (dd_string)DD_STR(" bytes"));
			lf_rows_add_structure(r->arena, &r->summary_rows, (dd_string)DD_STR("File size"), lf_string_buf_text(&v),
			                      dd_string_make(NULL, 0), dd_string_make(NULL, 0));
		}

		(void)snprintf(seconds, sizeof seconds, "%.3f s", (double)play / 1e7);
		lf_rows_add_structure(r->arena, &r->summary_rows, (dd_string)DD_STR("Play duration"), dd_string_cstr(seconds),
		                      dd_string_make(NULL, 0), dd_string_make(NULL, 0));

		{
			uint8_t vb[64];
			lf_string_buf v = lf_string_buf_make(lf_slice_u8_make(vb, sizeof vb));
			lf_string_buf_add_u64(&v, preroll);
			lf_string_buf_add(&v, (dd_string)DD_STR(" ms"));
			lf_rows_add_structure(r->arena, &r->summary_rows, (dd_string)DD_STR("Preroll"), lf_string_buf_text(&v),
			                      dd_string_make(NULL, 0), dd_string_make(NULL, 0));
		}

		lf_rows_add_structure(r->arena, &r->summary_rows, (dd_string)DD_STR("Flags"),
		                      b.len == 0 ? (dd_string)DD_STR("none") : lf_string_buf_text(&b), dd_string_make(NULL, 0),
		                      dd_string_make(NULL, 0));

		{
			uint8_t vb[64];
			lf_string_buf v = lf_string_buf_make(lf_slice_u8_make(vb, sizeof vb));
			lf_string_buf_add_u64(&v, lf_asf_load_le64(p.p + LF_ASF_DATA_PACKETS_AT));
			lf_rows_add_structure(r->arena, &r->summary_rows, (dd_string)DD_STR("Data packets"), lf_string_buf_text(&v),
			                      dd_string_make(NULL, 0), dd_string_make(NULL, 0));
		}

		{
			uint8_t vb[64];
			lf_string_buf v = lf_string_buf_make(lf_slice_u8_make(vb, sizeof vb));
			lf_string_buf_add_u64(&v, min_packet);
			lf_string_buf_add(&v, (dd_string)DD_STR(" to "));
			lf_string_buf_add_u64(&v, max_packet);
			lf_string_buf_add(&v, (dd_string)DD_STR(" bytes"));
			lf_rows_add_structure(r->arena, &r->summary_rows, (dd_string)DD_STR("Packet size"), lf_string_buf_text(&v),
			                      dd_string_make(NULL, 0), dd_string_make(NULL, 0));
		}

		{
			uint8_t vb[64];
			lf_string_buf v = lf_string_buf_make(lf_slice_u8_make(vb, sizeof vb));
			lf_string_buf_add_u64(&v, max_bitrate);
			lf_string_buf_add(&v, (dd_string)DD_STR(" bits a second"));
			lf_rows_add_structure(r->arena, &r->summary_rows, (dd_string)DD_STR("Maximum bit rate"),
			                      lf_string_buf_text(&v), dd_string_make(NULL, 0), dd_string_make(NULL, 0));
		}
	}

	if (broadcast)
	{
		return;
	}

	{
		const double seconds_played = (double)play / 1e7 - (double)preroll / 1e3;

		if (seconds_played > 0)
		{
			size_t i;
			out->duration = seconds_played;
			for (i = 0; i < out->stream_count; ++i)
			{
				out->streams[i].duration = seconds_played;
			}
		}
	}

	/* Tags that say when the recording was made come before the file's own date. */
	if (created != 0 && !lf_date_valid(&out->properties.created))
	{
		lf_utc_date_from_seconds((int64_t)(created / 10000000) - LF_ASF_FILETIME_TO_UNIX, &out->properties.created);
	}
}

/* The header object's walk: its children, then the checks the scan makes of what it found. */
static dd_status asf_read_header(asf_reader* r, uint64_t header_size)
{
	asf_child_walk w;
	uint64_t stop;

	w.r = r;
	w.depth = 1;
	stop = lf_asf_walk_objects(r->file, LF_ASF_HEADER_FIXED, header_size, asf_child_visit, &w);
	if (!lf_file_ok(r->file))
	{
		return r->file->failed;
	}
	if (stop != header_size)
	{
		asf_damaged(r, stop, header_size, 1);
	}
	if (r->out->stream_count == 0)
	{
		return asf_fail(r->out, DD_MALFORMED, "the ASF header describes no streams");
	}

	asf_finish_streams(r);
	asf_finish_file(r);
	return DD_OK;
}

typedef struct asf_top_walk
{
	dd_arena* arena;
	lf_rows_draft* rows;
} asf_top_walk;

/* A top-level object, as the structure listing's Objects section gives it. */
static void asf_top_visit(void* ctx, const lf_asf_object* o)
{
	asf_top_walk* w = (asf_top_walk*)ctx;
	uint8_t buf[128];
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
	lf_row_draft* row;

	lf_string_buf_add(&b, (dd_string)DD_STR("offset "));
	lf_string_buf_add_u64(&b, o->start);
	lf_string_buf_add(&b, (dd_string)DD_STR(", "));
	lf_string_buf_add_u64(&b, o->size);
	lf_string_buf_add(&b, (dd_string)DD_STR(" bytes"));

	row = lf_rows_add(w->arena, w->rows, asf_name_of(w->arena, o->id), lf_string_buf_text(&b));
	if (row == NULL)
	{
		return;
	}
	row->depth = 1;
	row->id = asf_id_text(w->arena, "asf.top.", o->start);
}

/* The structure listing of an ASF: its summary, its top-level objects, its header's objects, and its streams. */
static void asf_structure(lf_media_context* context, const asf_reader* r)
{
	dd_arena* arena = context->arena;
	lf_media_draft* out = context->out;
	lf_rows_draft* rows = &out->structure;
	const uint64_t size = context->file->size;
	asf_top_walk w;
	uint64_t stop;
	size_t i;

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Summary"), (dd_string)DD_STR("asf.summary"), true);
	asf_append_rows(arena, rows, &r->summary_rows);

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Objects"), (dd_string)DD_STR("asf.objects"), true);
	w.arena = arena;
	w.rows = rows;
	stop = lf_asf_walk_objects(context->file, 0, size, asf_top_visit, &w);
	if (stop != size)
	{
		uint8_t buf[128];
		lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
		lf_string_buf_add(&b, (dd_string)DD_STR("offset "));
		lf_string_buf_add_u64(&b, stop);
		lf_string_buf_add(&b, (dd_string)DD_STR(", "));
		lf_string_buf_add_u64(&b, size - stop);
		lf_string_buf_add(&b, (dd_string)DD_STR(" bytes"));
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Unreadable"), lf_string_buf_text(&b),
		                      dd_string_make(NULL, 0), dd_string_make(NULL, 0));
	}

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Header"), (dd_string)DD_STR("asf.header"), false);
	asf_append_rows(arena, rows, &r->object_rows);

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Streams"), (dd_string)DD_STR("asf.streams"), true);
	for (i = 0; i < out->stream_count; ++i)
	{
		const lf_media_stream_draft* s = &out->streams[i];
		uint8_t key_buf[32];
		uint8_t buf[768];
		lf_string_buf key = lf_string_buf_make(lf_slice_u8_make(key_buf, sizeof key_buf));
		lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
		size_t k;
		bool hidden = false;
		bool encrypted = false;

		for (k = 0; k < r->hidden_count; ++k)
		{
			if (r->hidden[k] == i)
			{
				hidden = true;
			}
		}
		for (k = 0; k < r->encrypted_count; ++k)
		{
			if (r->encrypted[k] == i)
			{
				encrypted = true;
			}
		}

		lf_string_buf_add(&key, (dd_string)DD_STR("Stream "));
		lf_string_buf_add_u64(&key, s->id);

		lf_string_buf_add(&b, asf_stream_text(arena, s));
		if (hidden)
		{
			lf_string_buf_add(&b, (dd_string)DD_STR(", hidden"));
		}
		if (encrypted)
		{
			lf_string_buf_add(&b, (dd_string)DD_STR(", encrypted"));
		}
		lf_rows_add_structure(arena, rows, lf_string_buf_text(&key), lf_string_buf_text(&b), dd_string_make(NULL, 0),
		                      dd_string_make(NULL, 0));
	}

	lf_rows_finish_sections(arena, rows);
}

dd_status lf_scan_asf_media(lf_media_context* context)
{
	lf_file* f = context->file;
	lf_media_draft* out = context->out;
	dd_arena* arena = context->arena;
	asf_reader r;
	lf_asf_object header;
	lf_asf_layout layout;
	uint64_t header_size;
	dd_status status;
	lf_optional_mark mark;

	out->brand = (dd_string)DD_STR("ASF");

	if (f->size < LF_ASF_HEADER_FIXED)
	{
		return asf_fail(out, DD_MALFORMED, "the ASF header is cut short");
	}

	header_size = lf_file_le64(f, 16);
	if (!lf_file_ok(f))
	{
		return asf_scan_failed(context, DD_OK);
	}
	if (header_size < LF_ASF_HEADER_FIXED)
	{
		return asf_fail(out, DD_MALFORMED, "the ASF header is damaged");
	}
	if (header_size > f->size)
	{
		return asf_fail(out, DD_MALFORMED, "the ASF header is cut short");
	}

	memset(&r, 0, sizeof r);
	r.file = f;
	r.out = out;
	r.arena = arena;
	r.inspect = context->intent == LF_SCAN_INTENT_INSPECT;
	r.streams = (asf_stream_extras*)dd_arena_array(arena, LF_ASF_STREAM_COUNT, sizeof *r.streams,
	                                               _Alignof(asf_stream_extras));
	if (r.streams == NULL)
	{
		return asf_scan_failed(context, DD_LIMIT);
	}

	status = asf_read_header(&r, header_size);
	if (status != DD_OK)
	{
		return asf_scan_failed(context, status);
	}

	/* The packet the writer reads and would replace: the first XMP object after the data, or none when the file's
	   objects do not let it read one. The header object is not read again. A layout it cannot read, or a read that
	   fails, leaves no packet, and the failures it leaves are set back, as the scan goes on. */
	mark = lf_optional_begin(f, arena);
	memset(&header, 0, sizeof header);
	memcpy(header.id, lf_asf_header_id, sizeof header.id);
	header.size = header_size;

	if (lf_asf_read_layout(f, &header, arena, &layout, NULL) == DD_OK && layout.xmp_count != 0)
	{
		const lf_asf_object* x = &layout.objects[layout.xmp_at[0]];
		const uint64_t length = x->size - LF_ASF_OBJECT_HEADER;

		/* A packet longer than memory can address, as on a 32-bit build, is not read rather than cut short. */
		if (length <= (uint64_t)SIZE_MAX)
		{
			out->xmp = lf_file_copy(f, x->start + LF_ASF_OBJECT_HEADER, (size_t)length, arena);
			lf_media_locate_xmp(out, x->start + LF_ASF_OBJECT_HEADER, length);
		}
	}

	if (lf_optional_discard(f, arena, mark))
	{
		out->xmp = lf_view_u8_make(NULL, 0);
		memset(&out->xmp_located, 0, sizeof out->xmp_located);
	}

	if (r.inspect)
	{
		asf_structure(context, &r);
	}
	if (arena->failed)
	{
		return asf_scan_failed(context, DD_LIMIT);
	}
	return DD_OK;
}
