// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Scanning RIFF media: AVI, with OpenDML's extensions, and WAV, with RF64 and BW64. The forms and
// their chunks are walked by riff_internal.h as the writer walks them, so the packet is the one read_packet
// reads. An AVI is read from what comes before its movie data, as FFmpeg reads it - the main header, each
// stream's header, format, data and name, IDIT and the camera chunks - from every LIST INFO in its first
// form, those before the movie data first, and, for a video codec whose bitstream alone describes the
// picture, from the start of the stream's first chunk. A WAV is read from its fmt, fact and ds64 chunks and
// the tags around its data, which is never read.

#include "media_internal.h"
#include "riff_internal.h"
#include "scan_internal.h"
#include "tiff_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* The ids and types this scanner reads that riff_internal.h does not name. */
enum
{
	LF_RIFF_ODML_TYPE = 0x6C6D646Fu,     /* odml */
	LF_RIFF_NCDT_TYPE = 0x7464636Eu,     /* ncdt */
	LF_RIFF_REC_TYPE = 0x20636572u,      /* rec  */
	LF_RIFF_ADTL_TYPE = 0x6C746461u,     /* adtl */
	LF_RIFF_AVIH_ID = 0x68697661u,       /* avih */
	LF_RIFF_STRH_ID = 0x68727473u,       /* strh */
	LF_RIFF_STRF_ID = 0x66727473u,       /* strf */
	LF_RIFF_STRD_ID = 0x64727473u,       /* strd */
	LF_RIFF_STRN_ID = 0x6E727473u,       /* strn */
	LF_RIFF_VPRP_ID = 0x70727076u,       /* vprp */
	LF_RIFF_DMLH_ID = 0x686C6D64u,       /* dmlh */
	LF_RIFF_IDX1_ID = 0x31786469u,       /* idx1 */
	LF_RIFF_NCTG_ID = 0x6774636Eu,       /* nctg */
	LF_RIFF_AVIF_ID = 0x46495641u,       /* AVIF */
	LF_RIFF_VIDS_TYPE = 0x73646976u,     /* vids */
	LF_RIFF_AUDS_TYPE = 0x73647561u,     /* auds */
	LF_RIFF_TXTS_TYPE = 0x73747874u,     /* txts */
	LF_RIFF_PADS_TYPE = 0x73646170u,     /* pads */
	LF_RIFF_IAVS_TYPE = 0x73766169u,     /* iavs */
	LF_RIFF_IVAS_TYPE = 0x73617669u,     /* ivas */
	LF_RIFF_FMT_ID = 0x20746D66u,        /* fmt  */
	LF_RIFF_FACT_ID = 0x74636166u,       /* fact */
	LF_RIFF_LIST_LOWER_ID = 0x7473696Cu, /* list */
	LF_RIFF_BEXT_ID = 0x74786562u,       /* bext */
	LF_RIFF_IXML_ID = 0x4C4D5869u,       /* iXML */
	LF_RIFF_ID3_ID = 0x20336469u,        /* id3  */
	LF_RIFF_ID3_UPPER_ID = 0x20334449u,  /* ID3  */
	LF_RIFF_CUE_ID = 0x20657563u,        /* cue  */
	LF_RIFF_SMPL_ID = 0x6C706D73u,       /* smpl */
	/* The palette change chunks of a stream, "00pc": their last two characters. */
	LF_RIFF_PALETTE_CHANGE_TAIL = 0x63703030u >> 16 /* 00pc */
};

/* The bounds a scan keeps to. */
/* The most a scan reads of a text chunk or an INFO item; a longer one is skipped. */
enum
{
	LF_RIFF_MAX_TEXT = ((uint64_t)1 << 20),
	/* The INFO items a scan reads across all its lists: as many tags as Matroska's scan keeps. A file with more is made
	   to be slow, keeping every one and comparing each late field with each early one. */
	LF_RIFF_MAX_INFO_ITEMS = 4096u,
	/* The most it reads of a stream's format or data, where a codec keeps its configuration. */
	LF_RIFF_MAX_FORMAT = ((uint64_t)1 << 16),
	/* The start of a video stream's first chunk that is read for its codec's headers: first a little, then as much as a
	   frame's headers may take. */
	LF_RIFF_FIRST_PEEK = ((uint64_t)4 << 10),
	LF_RIFF_MAX_PEEK = ((uint64_t)64 << 10),
	/* How many chunks into movi, and how far, the first chunks of such streams are looked for, and how many of a
	   stream's chunks are tried before its bitstream is given up on. */
	LF_RIFF_MAX_PEEK_CHUNKS = 256u,
	LF_RIFF_MAX_PEEK_DISTANCE = ((uint64_t)4 << 20),
	LF_RIFF_MAX_PEEKS = 2,
	/* AVI names a stream's chunks with two digits. */
	LF_RIFF_MAX_STREAMS = 100u,
	/* How deep the lists before movi are read, and how many chunks of them in all. */
	LF_RIFF_MAX_DEPTH = 8,
	LF_RIFF_MAX_HEADER_CHUNKS = 10000u,
	/* The chunks a structure listing shows. */
	LF_RIFF_MAX_LISTED_CHUNKS = 512u
};

/* The stream of no chunk: a size_t an int cannot hold. */
static const size_t LF_RIFF_NONE = SIZE_MAX;

/* The stream tags FFmpeg reads from a stream's header list besides strn: an older writer's lower-case INFO names. */
static const uint32_t riff_stream_tag_ids[8] = {
	0x6A627369u /* isbj */, 0x6D616E69u /* inam */, 0x74726169u /* iart */, 0x706F6369u /* icop */,
	0x746D6369u /* icmt */, 0x726E6769u /* ignr */, 0x646F7069u /* ipod */, 0x666F7369u /* isof */,
};

static uint64_t riff_min_u64(uint64_t a, uint64_t b)
{
	return a < b ? a : b;
}

static bool riff_is_stream_tag(uint32_t id)
{
	size_t i;
	for (i = 0; i < sizeof riff_stream_tag_ids / sizeof riff_stream_tag_ids[0]; ++i)
	{
		if (riff_stream_tag_ids[i] == id)
		{
			return true;
		}
	}
	return false;
}

/* The rule every scanner's error takes: its status, and its text for the scan's error record. Returns the status. */
static dd_status riff_fail(lf_media_draft* out, dd_status status, const char* text)
{
	out->error_status = status;
	out->error_text = dd_string_cstr(text);
	return status;
}

/* The text of a failure the reader or the arena makes. */
static const char* riff_status_text(dd_status status)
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

/* The scan's failure. The reader's first failure takes precedence over anything after it. A malformed status keeps the
   text it was given. */
static dd_status riff_scan_failed(lf_media_context* context, dd_status status)
{
	if (!lf_file_ok(context->file))
	{
		status = context->file->failed;
	}
	if (status == DD_OK || status == DD_MALFORMED)
	{
		return status;
	}
	return riff_fail(context->out, status, riff_status_text(status));
}

/* A chunk's name as the structure listing shows it: the id's four characters, as the text is written in the file. */
static dd_string riff_fourcc_text(dd_arena* arena, uint32_t id)
{
	uint8_t text[32];
	size_t n = lf_media_fourcc_text(id, lf_slice_u8_make(text, sizeof text));
	/* lf_media_fourcc_text returns at most 10 bytes; the clamp keeps the copy inside text. */
	if (n > sizeof text)
	{
		n = sizeof text;
	}
	return dd_arena_string(arena, dd_string_make(text, n));
}

static void riff_buf_fourcc(lf_string_buf* b, uint32_t id)
{
	uint8_t text[32];
	size_t n = lf_media_fourcc_text(id, lf_slice_u8_make(text, sizeof text));
	/* lf_media_fourcc_text returns at most 10 bytes; the clamp keeps the copy inside text. */
	if (n > sizeof text)
	{
		n = sizeof text;
	}
	lf_string_buf_add(b, dd_string_make(text, n));
}

static dd_string riff_chunk_name(dd_arena* arena, const lf_riff_chunk* c)
{
	uint8_t buf[64];
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
	riff_buf_fourcc(&b, c->id);
	if (c->type != 0)
	{
		lf_string_buf_add(&b, (dd_string)DD_STR(" "));
		riff_buf_fourcc(&b, c->type);
	}
	return dd_arena_string(arena, lf_string_buf_text(&b));
}

/* A row's id: its prefix and a number, in arena. */
static dd_string riff_id_text(dd_arena* arena, const char* prefix, uint64_t number)
{
	uint8_t buf[64];
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
	lf_string_buf_add(&b, dd_string_cstr(prefix));
	lf_string_buf_add_u64(&b, number);
	return dd_arena_string(arena, lf_string_buf_text(&b));
}

/* How much of a chunk's payload lies before end and inside the file. */
static uint64_t riff_available(const lf_file* f, const lf_riff_chunk* c, uint64_t end)
{
	const uint64_t stop = riff_min_u64(end, f->size);
	return lf_riff_chunk_payload(c) < stop ? riff_min_u64(c->size, stop - lf_riff_chunk_payload(c)) : 0;
}

/* The payload the file holds before end, up to limit bytes: a copy in arena. */
static dd_view_u8 riff_read_payload(lf_file* f, dd_arena* arena, const lf_riff_chunk* c, uint64_t end, uint64_t limit)
{
	return lf_file_copy(f, lf_riff_chunk_payload(c), (size_t)riff_min_u64(riff_available(f, c, end), limit), arena);
}

/* A chunk's text after its first skip bytes: UTF-8 when it is valid, else Windows-1252, to its first NUL. Empty for one
   longer than LF_RIFF_MAX_TEXT. */
static dd_string riff_read_text(lf_file* f, dd_arena* arena, const lf_riff_chunk* c, uint64_t end, uint64_t skip)
{
	dd_string text = {NULL, 0};
	dd_view_u8 bytes;

	if (c->size > LF_RIFF_MAX_TEXT + skip)
	{
		return text;
	}
	bytes = riff_read_payload(f, arena, c, end, LF_RIFF_MAX_TEXT + skip);
	if (bytes.len <= skip)
	{
		return text;
	}
	return lf_text_from_unknown(arena, lf_view_u8_from(bytes, (size_t)skip));
}

/* A tag under the container's own name, for one no tag family maps; the caller files what it means. Kept, trimmed, when
   some text is left. */
static void riff_keep_tag(dd_arena* arena, lf_media_tag_draft** tags, size_t* count, size_t* cap, dd_string key,
                          dd_string value)
{
	const dd_string text = lf_text_trim(value);
	lf_media_tag_draft* tag;

	if (text.len == 0)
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
	tag->value = text;
	tag->language = dd_string_make(NULL, 0);
}

typedef void (*riff_info_visitor)(void* ctx, uint32_t id, dd_string text);

/* Each item of a LIST INFO, as its id and text, while the scan's item budget lasts. A writer that leaves out the pad
   after an odd-sized item puts the next a byte early, so an item that runs past the list after an odd-sized one is read
   from a byte earlier, as FFmpeg reads it. */
static void riff_for_each_info_item(lf_file* f, dd_arena* arena, uint64_t pos, uint64_t end, size_t* items_left,
                                    riff_info_visitor visit, void* ctx)
{
	uint64_t at = pos;
	bool odd = false;

	end = riff_min_u64(end, f->size);
	while (end > at && end - at >= 8 && *items_left > 0)
	{
		uint64_t size = lf_file_le32(f, at + 4);
		uint32_t id;

		if (size > end - at - 8)
		{
			if (!odd || lf_file_le32(f, at + 3) > end - at - 7)
			{
				break;
			}
			--at;
			size = lf_file_le32(f, at + 4);
		}

		id = lf_file_le32(f, at);
		if (!lf_file_ok(f))
		{
			return;
		}
		if (id != 0 && size <= LF_RIFF_MAX_TEXT)
		{
			--*items_left;
			visit(ctx, id, lf_text_from_unknown(arena, lf_file_copy(f, at + 8, (size_t)size, arena)));
			if (!lf_file_ok(f))
			{
				return;
			}
		}

		odd = (size & 1) != 0;
		at += 8 + size + (size & 1);
	}
}

/* The WAV's and the AVI's late and early INFO items are added as tags the way a container's own tags are. */
typedef struct riff_info_add
{
	dd_arena* arena;
	lf_media_draft* out;
} riff_info_add;

static void riff_add_info_tag(void* ctx, uint32_t id, dd_string text)
{
	riff_info_add* add = (riff_info_add*)ctx;
	lf_add_tag(add->out, add->arena, LF_TAG_FAMILY_RIFF_INFO, riff_fourcc_text(add->arena, id), text,
	           dd_string_make(NULL, 0));
}

/* A LIST INFO's items, as tags. */
static void riff_read_info(lf_media_context* context, uint64_t pos, uint64_t end, size_t* items_left)
{
	riff_info_add add;
	add.arena = context->arena;
	add.out = context->out;
	riff_for_each_info_item(context->file, context->arena, pos, end, items_left, riff_add_info_tag, &add);
}

/* The ID3v2 tag in an 'id3 ' or 'ID3 ' chunk. A damaged tag keeps what was read of it. A failed read ends the tag's
   read and not the scan, so the file's sticky failure is set back to what it was before the tag. */
static void riff_read_id3_chunk(lf_media_context* context, const lf_riff_chunk* c)
{
	lf_file* f = context->file;
	const dd_status before = f->failed;

	(void)lf_read_id3v2(f, lf_riff_chunk_payload(c), context->budget, context->arena, context->out);
	if (!lf_file_ok(f))
	{
		f->failed = before;
	}
}

static const char* riff_chunk_description(const lf_riff_chunk* c)
{
	if (c->id == LF_RIFF_LIST_ID)
	{
		switch (c->type)
		{
		case LF_RIFF_HDRL_TYPE: return "header list";
		case LF_RIFF_MOVI_TYPE: return "movie data";
		case LF_RIFF_INFO_TYPE: return "text tags";
		case LF_RIFF_ODML_TYPE: return "OpenDML header";
		case LF_RIFF_NCDT_TYPE: return "Nikon camera tags";
		case LF_RIFF_ADTL_TYPE: return "cue labels";
		default: return "";
		}
	}

	switch (c->id)
	{
	case LF_RIFF_IDX1_ID: return "index";
	case LF_RIFF_JUNK_ID: return "padding";
	case LF_RIFF_PMX_ID: return "XMP packet";
	case LF_RIFF_IDIT_ID: return "original date";
	case LF_RIFF_FMT_ID: return "audio format";
	case LF_RIFF_DATA_ID: return "audio data";
	case LF_RIFF_FACT_ID: return "sample count";
	case LF_RIFF_DS64_ID: return "64-bit sizes";
	case LF_RIFF_BEXT_ID: return "broadcast extension";
	case LF_RIFF_DISP_ID: return "display title";
	case LF_RIFF_IXML_ID: return "iXML metadata";
	case LF_RIFF_ID3_ID:
	case LF_RIFF_ID3_UPPER_ID: return "ID3 tag";
	case LF_RIFF_CUE_ID: return "cue points";
	case LF_RIFF_SMPL_ID: return "sampler";
	default: return "";
	}
}

/* Every form and the chunks at the top of each, as the walk read them. */
static void riff_add_chunk_rows(dd_arena* arena, lf_rows_draft* rows, const lf_riff_layout* l)
{
	size_t listed = 0;
	size_t i;

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Chunks"), (dd_string)DD_STR("riff.chunks"), false);

	for (i = 0; i < l->form_count; ++i)
	{
		const lf_riff_form* form = &l->forms[i];
		uint8_t buf[512];
		lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
		lf_row_draft* row;
		size_t j;

		lf_string_buf_add(&b, (dd_string)DD_STR("offset "));
		lf_string_buf_add_u64(&b, form->header.start);
		lf_string_buf_add(&b, (dd_string)DD_STR(", "));
		lf_string_buf_add_u64(&b, form->header.size);
		lf_string_buf_add(&b, (dd_string)DD_STR(" bytes"));
		if (form->end != lf_riff_form_data_end(form))
		{
			lf_string_buf_add(&b, (dd_string)DD_STR(", cut short"));
		}

		row = lf_rows_add(arena, rows, riff_chunk_name(arena, &form->header), lf_string_buf_text(&b));
		if (row != NULL)
		{
			row->depth = 1;
			row->id = riff_id_text(arena, "riff.form.", form->header.start);
		}

		for (j = 0; j < form->child_count; ++j)
		{
			const lf_riff_chunk* c = &form->children[j];
			const char* description;

			if (++listed > LF_RIFF_MAX_LISTED_CHUNKS)
			{
				row = lf_rows_add(arena, rows, (dd_string)DD_STR("..."), (dd_string)DD_STR("more chunks not listed"));
				if (row != NULL)
				{
					row->depth = 2;
				}
				return;
			}

			b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
			description = riff_chunk_description(c);
			if (*description != 0)
			{
				lf_string_buf_add(&b, dd_string_cstr(description));
				lf_string_buf_add(&b, (dd_string)DD_STR(", "));
			}
			lf_string_buf_add(&b, (dd_string)DD_STR("offset "));
			lf_string_buf_add_u64(&b, c->start);
			lf_string_buf_add(&b, (dd_string)DD_STR(", "));
			lf_string_buf_add_u64(&b, c->size);
			lf_string_buf_add(&b, (dd_string)DD_STR(" bytes"));
			if (!lf_riff_fits(c, form->end))
			{
				lf_string_buf_add(&b, (dd_string)DD_STR(", cut short"));
			}

			row = lf_rows_add(arena, rows, riff_chunk_name(arena, c), lf_string_buf_text(&b));
			if (row != NULL)
			{
				row->depth = 2;
				row->id = riff_id_text(arena, "riff.chunk.", c->start);
			}
		}
	}
}

/* A stream as the AVI scan reads it: its header's fields, its format and data, the codec headers its bitstream
   gives. */
typedef struct riff_avi_stream
{
	lf_media_stream_draft stream;
	/* The stream's place among the stream headers, by which movi names its chunks. */
	size_t number;
	uint32_t type;
	uint32_t handler;
	uint32_t flags;
	uint32_t scale;
	uint32_t rate;
	uint32_t start;
	uint32_t length;
	uint32_t sample_size;
	/* rcFrame: left, top, right and bottom. */
	int16_t frame[4];
	bool has_format;
	uint32_t avg_bytes_per_second;
	/* A video stream's BITMAPINFOHEADER and what its codec keeps after it, and the stream's data. */
	dd_view_u8 format;
	dd_view_u8 data;
	bool has_header;
	lf_video_header header;
	/* How many more of its chunks are read for the codec's headers. */
	uint32_t peeks;
} riff_avi_stream;

typedef struct riff_avi_main
{
	bool present;
	uint32_t frame_period;
	uint32_t flags;
	uint32_t total_frames;
	uint32_t streams;
	uint32_t width;
	uint32_t height;
} riff_avi_main;

typedef struct riff_late_item
{
	uint32_t id;
	dd_string text;
} riff_late_item;

/* The AVI scan's state, as the walk over the file's chunks fills it. */
typedef struct riff_avi
{
	lf_media_context* context;
	lf_file* file;
	lf_media_draft* out;
	dd_arena* arena;
	riff_avi_main main;
	riff_avi_stream* streams;
	size_t stream_count;
	size_t stream_cap;
	/* The stream the last stream header named, which its own chunks follow. */
	size_t current;
	size_t header_chunks;
	bool header_list;
	bool open_dml;
	uint32_t dml_frames;
	bool movie_data;
	uint64_t movi_start;
	uint64_t movi_end;
	/* The INFO fields given before the movie data, and those found after it, waiting. */
	uint32_t* early_info;
	size_t early_count;
	size_t early_cap;
	riff_late_item* late;
	size_t late_count;
	size_t late_cap;
	size_t info_items_left;
	lf_date created;
	lf_date exif_created;
} riff_avi;

/* The codecs whose bitstream alone describes the picture, so a scan reads their configuration or the start of their
   first chunk. */
static bool riff_described_by_bitstream(dd_string codec)
{
	return dd_string_eq(codec, (dd_string)DD_STR("h264")) || dd_string_eq(codec, (dd_string)DD_STR("hevc")) ||
	       dd_string_eq(codec, (dd_string)DD_STR("mjpeg")) || dd_string_eq(codec, (dd_string)DD_STR("dv")) ||
	       dd_string_eq(codec, (dd_string)DD_STR("mpeg1")) || dd_string_eq(codec, (dd_string)DD_STR("mpeg2")) ||
	       dd_string_eq(codec, (dd_string)DD_STR("mpeg4")) || dd_string_eq(codec, (dd_string)DD_STR("vp9")) ||
	       dd_string_eq(codec, (dd_string)DD_STR("av1"));
}

/* Whether a codec name, as the draft holds it, is name. */
static bool riff_codec_is(dd_string codec, const char* name)
{
	return dd_string_eq(codec, dd_string_cstr(name));
}

/* The first sequence parameter set among NAL units with start codes. */
typedef struct riff_sps_search
{
	bool found;
	bool hevc;
	dd_arena* arena;
	lf_video_header* h;
} riff_sps_search;

static bool riff_sps_nal(void* ctx, dd_view_u8 nal)
{
	riff_sps_search* s = (riff_sps_search*)ctx;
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
	s->found = s->hevc ? lf_parse_hevc_sps(nal, s->arena, s->h) : lf_parse_h264_sps(nal, s->arena, s->h);
	return !s->found;
}

static bool riff_parse_annexb_sps(dd_view_u8 data, bool hevc, dd_arena* arena, lf_video_header* h)
{
	riff_sps_search s;
	s.found = false;
	s.hevc = hevc;
	s.arena = arena;
	s.h = h;
	lf_for_each_annexb_nal(data, riff_sps_nal, &s);
	return s.found;
}

/* The stream a movi chunk belongs to, from the two digits its id starts with; none for a chunk of no stream, or a
   palette change. */
static size_t riff_stream_number(uint32_t id)
{
	const int32_t d0 = (int32_t)(id & 0xFF) - '0';
	const int32_t d1 = (int32_t)(id >> 8 & 0xFF) - '0';

	if (d0 < 0 || d0 > 9 || d1 < 0 || d1 > 9 || id >> 16 == LF_RIFF_PALETTE_CHANGE_TAIL)
	{
		return LF_RIFF_NONE;
	}
	return (size_t)d0 * 10 + (size_t)d1;
}

static uint64_t riff_gcd(uint64_t a, uint64_t b)
{
	while (b != 0)
	{
		const uint64_t t = a % b;
		a = b;
		b = t;
	}
	return a;
}

/* A structure row: its key, and its value as the text built in buf. */
static void riff_row_text(dd_arena* arena, lf_rows_draft* rows, dd_string key, const lf_string_buf* value)
{
	lf_rows_add_structure(arena, rows, key, lf_string_buf_text(value), dd_string_make(NULL, 0),
	                      dd_string_make(NULL, 0));
}

/* A structure row whose value is a number, with a unit after it. */
static void riff_row_number(dd_arena* arena, lf_rows_draft* rows, dd_string key, uint64_t value, const char* suffix)
{
	uint8_t buf[64];
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
	lf_string_buf_add_u64(&b, value);
	lf_string_buf_add(&b, dd_string_cstr(suffix));
	riff_row_text(arena, rows, key, &b);
}

/* Adds a stream header's new stream to the scan's list. The list may move, so no pointer into it is kept across the
   call. */
static riff_avi_stream* riff_push_stream(riff_avi* avi)
{
	return (riff_avi_stream*)lf_draft_push(avi->arena, (void**)&avi->streams, &avi->stream_count, &avi->stream_cap,
	                                       sizeof *avi->streams, _Alignof(riff_avi_stream));
}

static void riff_stream_header(riff_avi* avi, const lf_riff_chunk* c, uint64_t end)
{
	uint8_t h[56];
	dd_view_u8 bytes;
	riff_avi_stream* s;

	avi->current = LF_RIFF_NONE;
	if (avi->stream_count >= LF_RIFF_MAX_STREAMS)
	{
		return;
	}

	bytes = riff_read_payload(avi->file, avi->arena, c, end, 56);
	if (bytes.len < 8)
	{
		return;
	}

	memset(h, 0, sizeof h);
	memcpy(h, bytes.p, bytes.len);

	s = riff_push_stream(avi);
	if (s == NULL)
	{
		return;
	}
	memset(s, 0, sizeof *s);
	lf_video_header_reset(&s->header);
	lf_media_stream_reset(&s->stream);
	s->number = avi->stream_count - 1;
	s->type = lf_load_le32(h);
	s->handler = lf_load_le32(h + 4);
	s->flags = lf_load_le32(h + 8);
	s->scale = lf_load_le32(h + 20);
	s->rate = lf_load_le32(h + 24);
	s->start = lf_load_le32(h + 28);
	s->length = lf_load_le32(h + 32);
	s->sample_size = lf_load_le32(h + 44);

	if (bytes.len >= 56)
	{
		size_t i;
		for (i = 0; i < 4; ++i)
		{
			s->frame[i] = (int16_t)lf_load_le16(h + 48 + 2 * i);
		}
	}

	switch (s->type)
	{
	case LF_RIFF_VIDS_TYPE: s->stream.kind = LF_MEDIA_STREAM_KIND_VIDEO; break;
	case LF_RIFF_AUDS_TYPE: s->stream.kind = LF_MEDIA_STREAM_KIND_AUDIO; break;
	case LF_RIFF_TXTS_TYPE: s->stream.kind = LF_MEDIA_STREAM_KIND_SUBTITLE; break;
	case LF_RIFF_IAVS_TYPE:
	case LF_RIFF_IVAS_TYPE:
		/* DV interleaved with its own audio, described by the DV frames alone. */
		s->stream.kind = LF_MEDIA_STREAM_KIND_VIDEO;
		s->stream.codec = dd_string_cstr("dv");
		s->stream.codec_tag = riff_fourcc_text(avi->arena, s->handler);
		break;
	default: s->stream.kind = LF_MEDIA_STREAM_KIND_DATA; break;
	}

	avi->current = avi->stream_count - 1;
}

static void riff_stream_format(riff_avi* avi, const lf_riff_chunk* c, uint64_t end)
{
	riff_avi_stream* s;
	dd_view_u8 bytes;

	if (avi->current == LF_RIFF_NONE)
	{
		return;
	}
	s = &avi->streams[avi->current];
	if (s->has_format || c->size == 0)
	{
		return;
	}

	bytes = riff_read_payload(avi->file, avi->arena, c, end, LF_RIFF_MAX_FORMAT);
	s->has_format = true;

	if (s->type == LF_RIFF_VIDS_TYPE)
	{
		lf_read_bitmap_info(bytes, avi->arena, &s->stream);

		/* DivX subtitles are pictures, in a video stream header. */
		if (dd_string_eq(s->stream.codec_tag, (dd_string)DD_STR("DXSB")) ||
		    dd_string_eq(s->stream.codec_tag, (dd_string)DD_STR("DXSA")))
		{
			s->stream.kind = LF_MEDIA_STREAM_KIND_SUBTITLE;
		}
		s->format = bytes;
	}
	else if (s->type == LF_RIFF_AUDS_TYPE)
	{
		lf_read_wave_format(bytes, avi->arena, &s->stream, &s->avg_bytes_per_second, NULL);
	}
}

static void riff_main_header(riff_avi* avi, const lf_riff_chunk* c, uint64_t end)
{
	const dd_view_u8 h = riff_read_payload(avi->file, avi->arena, c, end, 40);
	if (h.len < 40)
	{
		return;
	}

	avi->main.present = true;
	avi->main.frame_period = lf_load_le32(h.p);
	avi->main.flags = lf_load_le32(h.p + 12);
	avi->main.total_frames = lf_load_le32(h.p + 16);
	avi->main.streams = lf_load_le32(h.p + 24);
	avi->main.width = lf_load_le32(h.p + 32);
	avi->main.height = lf_load_le32(h.p + 36);
}

/* OpenDML's video properties: the frame's shape, from which the pixel's follows, and how many fields make a frame. */
static void riff_video_properties(riff_avi* avi, const lf_riff_chunk* c, uint64_t end)
{
	riff_avi_stream* s;
	lf_video_draft* v;
	dd_view_u8 p;
	uint64_t x;
	uint64_t y;
	uint64_t width;
	uint64_t height;

	if (avi->current == LF_RIFF_NONE || avi->streams[avi->current].stream.kind != LF_MEDIA_STREAM_KIND_VIDEO)
	{
		return;
	}

	p = riff_read_payload(avi->file, avi->arena, c, end, 36);
	if (p.len < 36)
	{
		return;
	}

	s = &avi->streams[avi->current];
	v = &s->stream.video;
	/* dwFrameAspectRatio keeps the frame's x in its high word and y in its low. */
	y = lf_load_le16(p.p + 20);
	x = lf_load_le16(p.p + 22);
	width = lf_load_le32(p.p + 24);
	height = lf_load_le32(p.p + 28);

	if (x != 0 && y != 0 && width != 0 && height != 0)
	{
		uint64_t n = x * height;
		uint64_t d = y * width;
		const uint64_t g = riff_gcd(n, d);
		n /= g;
		d /= g;

		if (n <= 0xFFFFFFFFu && d <= 0xFFFFFFFFu)
		{
			v->pixel_aspect_width = (uint32_t)n;
			v->pixel_aspect_height = (uint32_t)d;
		}
	}

	if (lf_load_le32(p.p + 32) == 2)
	{
		v->interlaced = true;
	}
}

/* IDIT: when the recording was made, as the camera's clock showed it - "Sun Mar 13 15:13:49 2011", or as some write it,
   "2011/03/13 15:13:49". */
static void riff_original_date(riff_avi* avi, const lf_riff_chunk* c, uint64_t end)
{
	const dd_string text = riff_read_text(avi->file, avi->arena, c, end, 0);
	dd_string date_text = text;
	lf_date date;

	riff_keep_tag(avi->arena, &avi->out->tags, &avi->out->tag_count, &avi->out->tag_cap, (dd_string)DD_STR("IDIT"),
	              text);

	if (text.len > 7 && text.p[4] == '/' && text.p[7] == '/')
	{
		/* A copy, so that the tag above keeps the text as the file states it. */
		const dd_slice_u8 copy = dd_arena_bytes(avi->arena, text.len);
		if (copy.p != NULL)
		{
			memcpy(copy.p, text.p, text.len);
			copy.p[4] = '-';
			copy.p[7] = '-';
			date_text = dd_string_make(copy.p, copy.len);
		}
	}

	memset(&date, 0, sizeof date);
	lf_parse_media_date(lf_text_trim(date_text), &date);
	if (lf_date_valid(&date))
	{
		avi->created = date;
	}
}

typedef struct riff_nikon_walk
{
	riff_avi* avi;
	uint64_t end;
} riff_nikon_walk;

/* One of Nikon's entries: its tag, its length and its text, which keeps the camera's make, model and date. */
static bool riff_nikon_chunk(void* ctx, const lf_riff_chunk* c)
{
	riff_nikon_walk* w = (riff_nikon_walk*)ctx;
	riff_avi* avi = w->avi;
	lf_file* f = avi->file;
	uint64_t stop;
	uint64_t at;

	if (c->id != LF_RIFF_NCTG_ID)
	{
		return true;
	}

	stop = lf_riff_chunk_payload(c) + riff_available(f, c, w->end);
	at = lf_riff_chunk_payload(c);

	while (stop - at >= 4)
	{
		const uint16_t tag = lf_file_le16(f, at);
		const uint64_t size = riff_min_u64(lf_file_le16(f, at + 2), stop - at - 4);
		const char* key = tag == 0x03 ? "Make" : tag == 0x04 ? "Model" : tag == 0x13 ? "DateTimeOriginal" : "";

		at += 4;
		if (*key != 0)
		{
			const dd_string value = lf_text_trim(
				lf_text_from_unknown(avi->arena, lf_file_copy(f, at, (size_t)size, avi->arena)));
			riff_keep_tag(avi->arena, &avi->out->tags, &avi->out->tag_count, &avi->out->tag_cap, dd_string_cstr(key),
			              value);

			if (tag == 0x03 && value.len != 0)
			{
				avi->out->properties.camera_make = value;
			}
			if (tag == 0x04 && value.len != 0)
			{
				avi->out->properties.camera_model = value;
			}

			if (tag == 0x13)
			{
				lf_date date;
				memset(&date, 0, sizeof date);
				lf_parse_media_date(value, &date);
				if (lf_date_valid(&date))
				{
					avi->created = date;
				}
			}
		}

		at += size;
		if (!lf_file_ok(f))
		{
			return false;
		}
	}

	return true;
}

/* Nikon's ncdt list: the make, model and date in its nctg chunk, the entries FFmpeg reads. */
static void riff_nikon_tags(riff_avi* avi, uint64_t pos, uint64_t end)
{
	riff_nikon_walk w;
	w.avi = avi;
	w.end = end;
	(void)lf_riff_for_each_chunk(avi->file, pos, end, NULL, riff_nikon_chunk, &w);
}

static void riff_early_visit(void* ctx, uint32_t id, dd_string text)
{
	riff_avi* avi = (riff_avi*)ctx;
	uint32_t* slot;

	if (lf_text_trim(text).len != 0)
	{
		slot = (uint32_t*)lf_draft_push(avi->arena, (void**)&avi->early_info, &avi->early_count, &avi->early_cap,
		                                sizeof *avi->early_info, _Alignof(uint32_t));
		if (slot != NULL)
		{
			*slot = id;
		}
	}
	lf_add_tag(avi->out, avi->arena, LF_TAG_FAMILY_RIFF_INFO, riff_fourcc_text(avi->arena, id), text,
	           dd_string_make(NULL, 0));
}

/* An INFO list before the movie data, at any depth: its items are tags now, and the fields it gives are kept from any
   list after the movie data. */
static void riff_early_info(riff_avi* avi, uint64_t pos, uint64_t end)
{
	riff_for_each_info_item(avi->file, avi->arena, pos, end, &avi->info_items_left, riff_early_visit, avi);
}

static void riff_late_visit(void* ctx, uint32_t id, dd_string text)
{
	riff_avi* avi = (riff_avi*)ctx;
	riff_late_item* slot = (riff_late_item*)lf_draft_push(avi->arena, (void**)&avi->late, &avi->late_count,
	                                                      &avi->late_cap, sizeof *avi->late, _Alignof(riff_late_item));
	if (slot == NULL)
	{
		return;
	}
	slot->id = id;
	slot->text = text;
}

/* An INFO list after the movie data, at the top of the first form. Its fields wait for the walk to end, since a list
   before the movie data gives the fields it shares with it. */
static void riff_late_info(riff_avi* avi, const lf_riff_chunk* c, uint64_t end)
{
	if (c->size < 4)
	{
		return;
	}
	riff_for_each_info_item(avi->file, avi->arena, lf_riff_chunk_payload(c) + 4,
	                        lf_riff_chunk_payload(c) + riff_available(avi->file, c, end), &avi->info_items_left,
	                        riff_late_visit, avi);
}

/* The EXIF directory some cameras keep in a stream's strd chunk, after "AVIF" and four bytes: a little-endian IFD whose
   offsets count from its own start. FFmpeg makes its entries the stream's tags. */
typedef struct riff_camera_walk
{
	dd_arena* arena;
	uint32_t exif_directory;
	dd_string make;
	dd_string model;
	dd_string modified;
	dd_string original;
} riff_camera_walk;

static dd_string riff_entry_text(dd_arena* arena, const lf_tiff_dir_entry* e)
{
	return lf_text_trim(lf_text_from_unknown(arena, dd_string_bytes(lf_tiff_entry_ascii(e, arena))));
}

static void riff_camera_first(void* ctx, const lf_tiff_dir_entry* e)
{
	riff_camera_walk* w = (riff_camera_walk*)ctx;

	if (e->tag == LF_TIFF_TAG_EXIF_IFD && (e->type == LF_TIFF_TYPE_LONG || e->type == LF_TIFF_TYPE_SHORT))
	{
		w->exif_directory = e->type == LF_TIFF_TYPE_LONG ? lf_tiff_entry_field_u32(e) : lf_tiff_entry_field_u16(e);
	}
	if (e->type != LF_TIFF_TYPE_ASCII)
	{
		return;
	}
	if (e->tag == LF_TIFF_TAG_MAKE)
	{
		w->make = riff_entry_text(w->arena, e);
	}
	if (e->tag == LF_TIFF_TAG_MODEL)
	{
		w->model = riff_entry_text(w->arena, e);
	}
	if (e->tag == LF_TIFF_TAG_DATE_TIME)
	{
		w->modified = riff_entry_text(w->arena, e);
	}
}

static void riff_camera_original(void* ctx, const lf_tiff_dir_entry* e)
{
	riff_camera_walk* w = (riff_camera_walk*)ctx;
	if (e->type == LF_TIFF_TYPE_ASCII && e->tag == LF_TIFF_TAG_DATE_TIME_ORIGINAL)
	{
		w->original = riff_entry_text(w->arena, e);
	}
}

static void riff_camera_exif(riff_avi* avi, riff_avi_stream* s)
{
	lf_file ifd;
	lf_tiff_bytes exif;
	riff_camera_walk w;
	lf_date date;

	if (s->data.len < 10 || lf_load_le32(s->data.p) != LF_RIFF_AVIF_ID)
	{
		return;
	}

	lf_file_init_memory(&ifd, lf_view_u8_from(s->data, 8));
	exif.file = &ifd;
	exif.little_endian = true;

	memset(&w, 0, sizeof w);
	w.arena = avi->arena;
	lf_tiff_for_each_entry(&exif, 0, LF_TIFF_KIND_EXIF, riff_camera_first, &w);
	if (w.exif_directory != 0)
	{
		lf_tiff_for_each_entry(&exif, w.exif_directory, LF_TIFF_KIND_EXIF, riff_camera_original, &w);
	}

	riff_keep_tag(avi->arena, &s->stream.tags, &s->stream.tag_count, &s->stream.tag_cap, (dd_string)DD_STR("Make"),
	              w.make);
	riff_keep_tag(avi->arena, &s->stream.tags, &s->stream.tag_count, &s->stream.tag_cap, (dd_string)DD_STR("Model"),
	              w.model);
	riff_keep_tag(avi->arena, &s->stream.tags, &s->stream.tag_count, &s->stream.tag_cap, (dd_string)DD_STR("DateTime"),
	              w.modified);
	riff_keep_tag(avi->arena, &s->stream.tags, &s->stream.tag_count, &s->stream.tag_cap,
	              (dd_string)DD_STR("DateTimeOriginal"), w.original);

	if (avi->out->properties.camera_make.len == 0)
	{
		avi->out->properties.camera_make = w.make;
	}
	if (avi->out->properties.camera_model.len == 0)
	{
		avi->out->properties.camera_model = w.model;
	}

	memset(&date, 0, sizeof date);
	lf_parse_media_date(w.original.len == 0 ? w.modified : w.original, &date);
	if (lf_date_valid(&date) && !lf_date_valid(&avi->exif_created))
	{
		avi->exif_created = date;
	}
}

/* The codec's configuration, where FFmpeg takes its extradata from: after the BITMAPINFOHEADER, else the stream's data,
   which some H.264 writers fill with something else. */
static bool riff_configuration(riff_avi* avi, riff_avi_stream* s)
{
	dd_view_u8 config = {NULL, 0};
	lf_video_header h;
	bool ok = false;
	const dd_string codec = s->stream.codec;

	if (s->format.len > 40)
	{
		/* What follows the BITMAPINFOHEADER's 40 bytes, to where its size says it ends, when it says. */
		const size_t stated = lf_load_le32(s->format.p);
		const size_t config_end = stated > 40 && stated < s->format.len ? stated : s->format.len;
		config = lf_view_u8_sub(s->format, 40, config_end - 40);
	}

	if (config.len == 0 && !dd_string_eq(s->stream.codec_tag, (dd_string)DD_STR("H264")))
	{
		config = s->data;
	}
	if (config.len == 0)
	{
		return false;
	}

	lf_video_header_reset(&h);
	if (riff_codec_is(codec, "h264"))
	{
		ok = config.p[0] == 1 ? lf_parse_avc_config(config, avi->arena, &h)
		                      : riff_parse_annexb_sps(config, false, avi->arena, &h);
	}
	else if (riff_codec_is(codec, "hevc"))
	{
		ok = config.p[0] == 1 ? lf_parse_hevc_config(config, avi->arena, &h)
		                      : riff_parse_annexb_sps(config, true, avi->arena, &h);
	}
	else if (riff_codec_is(codec, "mpeg4"))
	{
		ok = lf_parse_mpeg4_video(config, avi->arena, &h);
	}
	else if (riff_codec_is(codec, "mpeg1") || riff_codec_is(codec, "mpeg2"))
	{
		ok = lf_parse_mpeg12_video(config, avi->arena, &h);
	}
	else if (riff_codec_is(codec, "av1"))
	{
		ok = config.p[0] & 0x80 ? lf_parse_av1_config(config, avi->arena, &h)
		                        : lf_parse_av1_sequence(config, avi->arena, &h);
	}

	if (ok)
	{
		s->header = h;
		s->has_header = true;
	}
	return ok;
}

/* The codec headers in a chunk's data, for the codecs whose bitstream alone describes the picture. */
static bool riff_headers(riff_avi* avi, riff_avi_stream* s, dd_view_u8 data)
{
	const dd_string codec = s->stream.codec;
	const lf_video_draft* v = &s->stream.video;
	lf_video_header h;
	bool ok = false;

	lf_video_header_reset(&h);
	if (riff_codec_is(codec, "h264") || riff_codec_is(codec, "hevc"))
	{
		ok = riff_parse_annexb_sps(data, riff_codec_is(codec, "hevc"), avi->arena, &h);
	}
	else if (riff_codec_is(codec, "mjpeg"))
	{
		ok = lf_parse_jpeg_frame(data, avi->arena, &h);
	}
	else if (riff_codec_is(codec, "dv"))
	{
		ok = lf_parse_dv_frame(data, avi->arena, &h);
	}
	else if (riff_codec_is(codec, "mpeg1") || riff_codec_is(codec, "mpeg2"))
	{
		ok = lf_parse_mpeg12_video(data, avi->arena, &h);
	}
	else if (riff_codec_is(codec, "mpeg4"))
	{
		ok = lf_parse_mpeg4_video(data, avi->arena, &h);
	}
	else if (riff_codec_is(codec, "vp9"))
	{
		ok = lf_parse_vp9_frame(data, avi->arena, &h);
	}
	else if (riff_codec_is(codec, "av1"))
	{
		ok = lf_parse_av1_sequence(data, avi->arena, &h);
	}

	if (!ok)
	{
		return false;
	}

	/* Interlaced Motion JPEG keeps a frame's fields as two pictures, each half the frame's height. */
	if (riff_codec_is(codec, "mjpeg") && h.height != 0 && v->height >= 2 * h.height - 1 &&
	    v->height <= 2 * h.height + 1)
	{
		h.width = 0;
		h.height = 0;
		h.interlaced = true;
	}

	s->header = h;
	s->has_header = true;
	return true;
}

/* The codec's headers at the start of one of the stream's chunks: in its first bytes for most codecs, which the walk
   has usually read already, else further in. */
static bool riff_bitstream(riff_avi* avi, riff_avi_stream* s, const lf_riff_chunk* c)
{
	const uint64_t whole = riff_min_u64(riff_available(avi->file, c, avi->movi_end), LF_RIFF_MAX_PEEK);
	const uint64_t first = riff_min_u64(whole, LF_RIFF_FIRST_PEEK);
	dd_view_u8 data;

	if (first == 0)
	{
		return false;
	}

	data = lf_file_view(avi->file, lf_riff_chunk_payload(c), (size_t)first);
	if (riff_headers(avi, s, data))
	{
		return true;
	}
	if (whole <= first)
	{
		return false;
	}

	data = lf_file_view(avi->file, lf_riff_chunk_payload(c), (size_t)whole);
	return riff_headers(avi, s, data);
}

/* The walk through movi's chunks, into the 'rec ' lists that group them, for the chunks of the streams that want their
   bitstream. */
typedef struct riff_peek_walk
{
	riff_avi* avi;
	uint64_t limit;
	uint32_t depth;
	size_t* visited;
	size_t* wanted;
	bool go_on;
} riff_peek_walk;

static bool riff_first_chunks(riff_avi* avi, uint64_t pos, uint64_t limit, uint32_t depth, size_t* visited,
                              size_t* wanted);

static bool riff_peek_chunk(void* ctx, const lf_riff_chunk* c)
{
	riff_peek_walk* w = (riff_peek_walk*)ctx;
	riff_avi_stream* s;
	size_t number;

	if (++*w->visited > LF_RIFF_MAX_PEEK_CHUNKS)
	{
		w->go_on = false;
		return false;
	}

	if (c->id == LF_RIFF_LIST_ID)
	{
		uint64_t inner;
		if (c->type != LF_RIFF_REC_TYPE || w->depth >= 2)
		{
			return true;
		}

		inner = riff_min_u64(w->limit, lf_riff_chunk_payload(c) + riff_available(w->avi->file, c, w->avi->movi_end));
		w->go_on = riff_first_chunks(w->avi, lf_riff_chunk_payload(c) + 4, inner, w->depth + 1, w->visited, w->wanted);
		return w->go_on;
	}

	number = riff_stream_number(c->id);
	if (number >= w->avi->stream_count || c->size == 0)
	{
		return true;
	}

	s = &w->avi->streams[number];
	if (s->peeks == 0)
	{
		return true;
	}

	s->peeks = riff_bitstream(w->avi, s, c) ? 0 : s->peeks - 1;
	if (s->peeks == 0 && --*w->wanted == 0)
	{
		w->go_on = false;
		return false;
	}
	return true;
}

/* Walks from pos to limit; false ends the walk of every level above too. */
static bool riff_first_chunks(riff_avi* avi, uint64_t pos, uint64_t limit, uint32_t depth, size_t* visited,
                              size_t* wanted)
{
	riff_peek_walk w;

	memset(&w, 0, sizeof w);
	w.avi = avi;
	w.limit = limit;
	w.depth = depth;
	w.visited = visited;
	w.wanted = wanted;
	w.go_on = true;

	(void)lf_riff_for_each_chunk(avi->file, pos, limit, NULL, riff_peek_chunk, &w);
	return w.go_on;
}

/* The codec headers of each video stream whose bitstream alone describes its picture: from the configuration its format
   or data keeps, else from the start of its first chunks in movi. */
static void riff_codec_headers(riff_avi* avi)
{
	size_t wanted = 0;
	size_t visited = 0;
	size_t i;
	uint64_t limit;

	for (i = 0; i < avi->stream_count; ++i)
	{
		riff_avi_stream* s = &avi->streams[i];
		if (s->stream.kind != LF_MEDIA_STREAM_KIND_VIDEO || !riff_described_by_bitstream(s->stream.codec) ||
		    riff_configuration(avi, s))
		{
			continue;
		}
		s->peeks = LF_RIFF_MAX_PEEKS;
		++wanted;
	}

	if (wanted == 0)
	{
		return;
	}

	limit = avi->movi_end - avi->movi_start > LF_RIFF_MAX_PEEK_DISTANCE ? avi->movi_start + LF_RIFF_MAX_PEEK_DISTANCE
	                                                                    : avi->movi_end;
	(void)riff_first_chunks(avi, avi->movi_start, limit, 0, &visited, &wanted);
}

/* Where the movie data lies; and the codec headers of the video streams that need their bitstream, read now, while the
   walk is at the start of movi. */
static void riff_movie_data(riff_avi* avi, const lf_riff_chunk* c, uint64_t end)
{
	avi->movie_data = true;
	avi->movi_start = c->start + 12;
	avi->movi_end = c->size >= 4 && lf_riff_fits(c, end) ? lf_riff_chunk_payload(c) + c->size : end;
	riff_codec_headers(avi);
}

typedef struct riff_header_walk
{
	riff_avi* avi;
	uint64_t list_end;
	uint32_t depth;
} riff_header_walk;

static void riff_header_chunk(riff_avi* avi, const lf_riff_chunk* c, uint64_t end, uint32_t depth);

static bool riff_header_child(void* ctx, const lf_riff_chunk* inner)
{
	riff_header_walk* w = (riff_header_walk*)ctx;
	riff_header_chunk(w->avi, inner, w->list_end, w->depth + 1);
	return w->avi->header_chunks <= LF_RIFF_MAX_HEADER_CHUNKS;
}

/* A chunk before movi, at any depth. FFmpeg reads the header flat, so a stream's chunks belong to the last stream
   header before them, wherever they lie. Nested lists are read to LF_RIFF_MAX_DEPTH; depth is bounded, so the recursion
   is too. */
static void riff_header_chunk(riff_avi* avi, const lf_riff_chunk* c, uint64_t end, uint32_t depth)
{
	lf_file* f = avi->file;

	if (++avi->header_chunks > LF_RIFF_MAX_HEADER_CHUNKS)
	{
		return;
	}

	if (c->id == LF_RIFF_LIST_ID)
	{
		riff_header_walk w;
		uint64_t list_end;

		if (c->size < 4)
		{
			return;
		}
		list_end = lf_riff_chunk_payload(c) + riff_available(f, c, end);

		switch (c->type)
		{
		case LF_RIFF_INFO_TYPE: riff_early_info(avi, lf_riff_chunk_payload(c) + 4, list_end); return;
		case LF_RIFF_NCDT_TYPE: riff_nikon_tags(avi, lf_riff_chunk_payload(c) + 4, list_end); return;
		case LF_RIFF_HDRL_TYPE: avi->header_list = true; break;
		case LF_RIFF_ODML_TYPE: avi->open_dml = true; break;
		default: break;
		}

		if (depth >= LF_RIFF_MAX_DEPTH)
		{
			return;
		}

		w.avi = avi;
		w.list_end = list_end;
		w.depth = depth;
		(void)lf_riff_for_each_chunk(f, lf_riff_chunk_payload(c) + 4, list_end, NULL, riff_header_child, &w);
		return;
	}

	switch (c->id)
	{
	case LF_RIFF_AVIH_ID: riff_main_header(avi, c, end); break;
	case LF_RIFF_STRH_ID: riff_stream_header(avi, c, end); break;
	case LF_RIFF_STRF_ID: riff_stream_format(avi, c, end); break;
	case LF_RIFF_STRD_ID:
		if (avi->current != LF_RIFF_NONE && avi->streams[avi->current].data.len == 0)
		{
			avi->streams[avi->current].data = riff_read_payload(f, avi->arena, c, end, LF_RIFF_MAX_FORMAT);
		}
		break;
	case LF_RIFF_STRN_ID:
		if (avi->current != LF_RIFF_NONE)
		{
			avi->streams[avi->current].stream.title = lf_text_trim(riff_read_text(f, avi->arena, c, end, 0));
		}
		break;
	case LF_RIFF_VPRP_ID: riff_video_properties(avi, c, end); break;
	case LF_RIFF_DMLH_ID:
		avi->open_dml = true;
		if (riff_available(f, c, end) >= 4)
		{
			avi->dml_frames = lf_file_le32(f, lf_riff_chunk_payload(c));
		}
		break;
	case LF_RIFF_IDIT_ID: riff_original_date(avi, c, end); break;
	default:
		if (avi->current != LF_RIFF_NONE && riff_is_stream_tag(c->id))
		{
			lf_media_stream_draft* stream = &avi->streams[avi->current].stream;
			riff_keep_tag(avi->arena, &stream->tags, &stream->tag_count, &stream->tag_cap,
			              riff_fourcc_text(avi->arena, c->id), riff_read_text(f, avi->arena, c, end, 0));
		}
		break;
	}
}

/* An INFO list before the movie data gives the fields it shares with a list after it: the one before wins. True when id
   is among those. */
static bool riff_seen_early(const riff_avi* avi, uint32_t id)
{
	size_t i;
	for (i = 0; i < avi->early_count; ++i)
	{
		if (avi->early_info[i] == id)
		{
			return true;
		}
	}
	return false;
}

/* The structure listing of an AVI: its summary, its streams, and its chunks. */
static void riff_avi_structure(riff_avi* avi, const lf_riff_layout* l, bool stopped)
{
	lf_rows_draft* rows = &avi->out->structure;
	dd_arena* arena = avi->arena;
	size_t i;

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Summary"), (dd_string)DD_STR("avi.summary"), true);
	riff_row_number(arena, rows, (dd_string)DD_STR("File size"), avi->file->size, " bytes");
	riff_row_number(arena, rows, (dd_string)DD_STR("Forms"), l->form_count, "");

	if (avi->main.present)
	{
		uint8_t buf[128];
		lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
		char hex[16];

		riff_row_number(arena, rows, (dd_string)DD_STR("Frame period"), avi->main.frame_period, " microseconds");
		riff_row_number(arena, rows, (dd_string)DD_STR("Total frames"), avi->main.total_frames, "");
		riff_row_number(arena, rows, (dd_string)DD_STR("Streams"), avi->main.streams, "");

		lf_string_buf_add_u64(&b, avi->main.width);
		lf_string_buf_add(&b, (dd_string)DD_STR(" x "));
		lf_string_buf_add_u64(&b, avi->main.height);
		riff_row_text(arena, rows, (dd_string)DD_STR("Frame size"), &b);

		b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
		(void)snprintf(hex, sizeof hex, "0x%08" PRIX32, (uint32_t)avi->main.flags);
		lf_string_buf_add(&b, dd_string_cstr(hex));
		riff_row_text(arena, rows, (dd_string)DD_STR("Flags"), &b);
	}

	if (avi->dml_frames != 0)
	{
		riff_row_number(arena, rows, (dd_string)DD_STR("OpenDML total frames"), avi->dml_frames, "");
	}

	if (avi->movie_data)
	{
		uint8_t buf[128];
		lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));

		lf_string_buf_add(&b, (dd_string)DD_STR("offset "));
		lf_string_buf_add_u64(&b, avi->movi_start);
		lf_string_buf_add(&b, (dd_string)DD_STR(", "));
		lf_string_buf_add_u64(&b, avi->movi_end - avi->movi_start);
		lf_string_buf_add(&b, (dd_string)DD_STR(" bytes"));
		if (stopped)
		{
			lf_string_buf_add(&b, (dd_string)DD_STR(", its size unstated"));
		}
		riff_row_text(arena, rows, (dd_string)DD_STR("Movie data"), &b);
	}

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Streams"), (dd_string)DD_STR("avi.streams"), false);
	for (i = 0; i < avi->stream_count; ++i)
	{
		const riff_avi_stream* s = &avi->streams[i];
		uint8_t key_buf[32];
		uint8_t buf[512];
		lf_string_buf key = lf_string_buf_make(lf_slice_u8_make(key_buf, sizeof key_buf));
		lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));

		lf_string_buf_add(&key, (dd_string)DD_STR("Stream "));
		lf_string_buf_add_u64(&key, s->number);

		lf_string_buf_add(&b, (dd_string)DD_STR("'"));
		riff_buf_fourcc(&b, s->type);
		lf_string_buf_add(&b, (dd_string)DD_STR("', handler '"));
		riff_buf_fourcc(&b, s->handler);
		lf_string_buf_add(&b, (dd_string)DD_STR("', scale "));
		lf_string_buf_add_u64(&b, s->scale);
		lf_string_buf_add(&b, (dd_string)DD_STR(", rate "));
		lf_string_buf_add_u64(&b, s->rate);
		lf_string_buf_add(&b, (dd_string)DD_STR(", start "));
		lf_string_buf_add_u64(&b, s->start);
		lf_string_buf_add(&b, (dd_string)DD_STR(", length "));
		lf_string_buf_add_u64(&b, s->length);
		lf_string_buf_add(&b, (dd_string)DD_STR(", sample size "));
		lf_string_buf_add_u64(&b, s->sample_size);

		riff_row_text(arena, rows, lf_string_buf_text(&key), &b);
	}

	riff_add_chunk_rows(arena, rows, l);
	lf_rows_finish_sections(arena, rows);
}

/* The rest of an AVI's scan: its streams, duration and tags, from what the walk read. */
static dd_status riff_avi_finish(riff_avi* avi, const lf_riff_layout* l, bool stopped, lf_scan_intent intent)
{
	lf_media_draft* out = avi->out;
	dd_arena* arena = avi->arena;
	lf_file* f = avi->file;
	uint64_t id = 0;
	bool first_video = true;
	double longest_video = 0.0;
	double longest_audio = 0.0;
	double present = 1.0;
	uint64_t declared_end;
	size_t i;

	if (l->form_count == 0)
	{
		return riff_fail(out, DD_MALFORMED, l->fault != NULL ? l->fault : "the file is not a RIFF file");
	}
	if (!avi->header_list)
	{
		return riff_fail(out, DD_MALFORMED, "the AVI has no header list");
	}

	/* Where an INFO list before the movie data and one after it give the same field, the one before wins: it is the one
	   the writer edits, and an edit must show. */
	for (i = 0; i < avi->late_count; ++i)
	{
		const riff_late_item* late = &avi->late[i];
		if (!riff_seen_early(avi, late->id))
		{
			lf_add_tag(out, arena, LF_TAG_FAMILY_RIFF_INFO, riff_fourcc_text(arena, late->id), late->text,
			           dd_string_make(NULL, 0));
		}
	}

	/* A file cut short plays for the part of it that is there, as FFmpeg reckons it. */
	declared_end = lf_riff_form_data_end(&l->forms[0]);
	if (declared_end > f->size)
	{
		present = (double)f->size / (double)declared_end;
	}

	for (i = 0; i < avi->stream_count; ++i)
	{
		riff_avi_stream* s = &avi->streams[i];
		lf_media_stream_draft* m = &s->stream;
		lf_media_stream_draft* dst;
		double frames;

		if (s->type == LF_RIFF_PADS_TYPE)
		{
			continue;
		}

		m->id = id++;
		frames = (double)s->length;

		if (m->kind == LF_MEDIA_STREAM_KIND_VIDEO)
		{
			lf_video_draft* v = &m->video;

			/* OpenDML counts the frames of every form, where an older writer's stream header counts only the first
			   form's. */
			if (first_video && avi->dml_frames > s->length)
			{
				frames = avi->dml_frames;
			}
			first_video = false;

			if (v->width == 0 || v->height == 0)
			{
				if (s->frame[2] > s->frame[0] && s->frame[3] > s->frame[1])
				{
					v->width = (uint32_t)(s->frame[2] - s->frame[0]);
					v->height = (uint32_t)(s->frame[3] - s->frame[1]);
				}
				else if (avi->main.width != 0 && avi->main.height != 0)
				{
					v->width = avi->main.width;
					v->height = avi->main.height;
				}
			}

			if (s->scale != 0 && s->rate != 0)
			{
				v->frame_rate = (double)s->rate / s->scale;
			}
			else if (avi->main.frame_period != 0)
			{
				v->frame_rate = 1e6 / avi->main.frame_period;
			}

			if (s->has_header)
			{
				lf_apply_video_header(&s->header, v);
			}
			else
			{
				lf_video_header h;
				const char* codec = (const char*)dd_arena_string(arena, m->codec).p;

				lf_video_header_reset(&h);
				if (codec != NULL && lf_fixed_video_format(codec, &h))
				{
					lf_apply_video_header(&h, v);
				}
			}
		}
		else if (m->kind == LF_MEDIA_STREAM_KIND_AUDIO && m->bit_rate == 0)
		{
			m->bit_rate = (uint64_t)s->avg_bytes_per_second * 8;
		}

		if (s->scale != 0 && s->rate != 0)
		{
			m->duration = frames * s->scale / s->rate * present;
		}
		else if (m->kind == LF_MEDIA_STREAM_KIND_VIDEO && avi->main.frame_period != 0)
		{
			m->duration = frames * avi->main.frame_period / 1e6 * present;
		}

		if (m->kind == LF_MEDIA_STREAM_KIND_VIDEO)
		{
			longest_video = longest_video < m->duration ? m->duration : longest_video;
		}
		if (m->kind == LF_MEDIA_STREAM_KIND_AUDIO)
		{
			longest_audio = longest_audio < m->duration ? m->duration : longest_audio;
		}

		riff_camera_exif(avi, s);

		dst = lf_media_stream_push(arena, out);
		if (dst == NULL)
		{
			return riff_scan_failed(avi->context, DD_LIMIT);
		}
		*dst = *m;
	}

	if (out->stream_count == 0)
	{
		return riff_fail(out, DD_MALFORMED, "the AVI's header describes no streams");
	}

	out->brand = avi->open_dml ? (dd_string)DD_STR("AVI OpenDML") : (dd_string)DD_STR("AVI");
	out->duration = longest_video > 0 ? longest_video : longest_audio;

	if (lf_date_valid(&avi->created))
	{
		out->properties.created = avi->created;
	}
	else if (lf_date_valid(&avi->exif_created))
	{
		out->properties.created = avi->exif_created;
	}

	/* The packet read_packet reads: none from a file the writer would refuse, nor from one whose movie data gives no
	   size, where read_packet would walk the frames as chunks. */
	if (!stopped && l->fault == NULL)
	{
		out->xmp = lf_riff_read_current_packet(f, l, arena);
	}
	if (!lf_file_ok(f))
	{
		return riff_scan_failed(avi->context, DD_OK);
	}

	if (intent == LF_SCAN_INTENT_INSPECT)
	{
		riff_avi_structure(avi, l, stopped);
	}
	return DD_OK;
}

/* The walk over an AVI's chunks: movie data, the chunks before it, and after it only the first form's INFO lists. */
typedef struct riff_avi_walk
{
	riff_avi* avi;
	bool stopped;
} riff_avi_walk;

static bool riff_avi_chunk(void* ctx, size_t form_index, const lf_riff_chunk* c, uint64_t end)
{
	riff_avi_walk* w = (riff_avi_walk*)ctx;
	riff_avi* avi = w->avi;

	if (form_index > 0)
	{
		/* A form OpenDML continues the file in. */
		avi->open_dml = true;
		return true;
	}

	/* After the movie data only the first form's INFO lists are read, and the packet once the walk is done. */
	if (avi->movie_data)
	{
		if (c->id == LF_RIFF_LIST_ID && c->type == LF_RIFF_INFO_TYPE)
		{
			riff_late_info(avi, c, end);
		}
		return true;
	}

	if (c->id == LF_RIFF_LIST_ID &&
	    (c->type == LF_RIFF_MOVI_TYPE ||
	     (c->size < 4 && end - c->start >= 12 && lf_file_le32(avi->file, c->start + 8) == LF_RIFF_MOVI_TYPE)))
	{
		riff_movie_data(avi, c, end);

		/* Movie data that gives no size runs to the end, and what follows its header is media, not chunks. */
		if (c->size < 4)
		{
			w->stopped = true;
			return false;
		}
		return true;
	}

	riff_header_chunk(avi, c, end, 0);
	return true;
}

dd_status lf_scan_avi_media(lf_media_context* context)
{
	riff_avi avi;
	riff_avi_walk walk;
	lf_riff_layout l;
	dd_status status;

	memset(&avi, 0, sizeof avi);
	avi.context = context;
	avi.file = context->file;
	avi.out = context->out;
	avi.arena = context->arena;
	avi.current = LF_RIFF_NONE;
	avi.info_items_left = LF_RIFF_MAX_INFO_ITEMS;
	walk.avi = &avi;
	walk.stopped = false;

	status = lf_riff_walk_layout(context->file, context->arena, riff_avi_chunk, &walk, &l);
	if (status != DD_OK || !lf_file_ok(context->file))
	{
		return riff_scan_failed(context, status);
	}

	status = riff_avi_finish(&avi, &l, walk.stopped, context->intent);
	if (status != DD_OK)
	{
		return riff_scan_failed(context, status);
	}
	if (context->arena->failed)
	{
		return riff_scan_failed(context, DD_LIMIT);
	}
	return DD_OK;
}

/* The digits of text[at, at + count), as a number; -1 when they are not all digits. */
static int32_t riff_digits(dd_string text, size_t at, size_t count)
{
	int32_t value = 0;
	size_t i;

	if (at + count > text.len)
	{
		return -1;
	}
	for (i = at; i < at + count; ++i)
	{
		if (text.p[i] < '0' || text.p[i] > '9')
		{
			return -1;
		}
		value = value * 10 + (text.p[i] - '0');
	}
	return value;
}

/* A field of a BEXT chunk as text: UTF-8 when valid, else Windows-1252, to its first NUL. */
static dd_string riff_bext_field(dd_arena* arena, dd_view_u8 bytes, size_t at, size_t length)
{
	return lf_text_from_unknown(arena, lf_view_u8_sub(bytes, at, length));
}

/* A BEXT field kept as a tag under the specification's name, and filed where FFmpeg files its INFO counterpart. */
static void riff_bext_file(lf_media_context* context, dd_string key, dd_string value, dd_string info_key)
{
	const dd_string text = lf_text_trim(value);
	riff_keep_tag(context->arena, &context->out->tags, &context->out->tag_count, &context->out->tag_cap, key, value);
	if (text.len != 0)
	{
		lf_apply_tag(&context->out->properties, context->arena, LF_TAG_FAMILY_RIFF_INFO, info_key, text,
		             dd_string_make(NULL, 0));
	}
}

/* A Broadcast Wave bext chunk (EBU Tech 3285): its text as tags under the specification's names; the description filed
   as a comment and the originator as who encoded it - where FFmpeg files them, as it files INFO's ICMT and ITCH - and
   the origination date and time, "yyyy-mm-dd" and "hh:mm:ss" with any separators, as when the recording was made, in a
   zone it does not name. */
static void riff_read_bext(lf_media_context* context, const lf_riff_chunk* c, uint64_t end, lf_date* created)
{
	lf_media_draft* out = context->out;
	dd_arena* arena = context->arena;
	const dd_view_u8 bytes = riff_read_payload(context->file, arena, c, end, 602 + LF_RIFF_MAX_TEXT);
	dd_string date;
	dd_string time;
	lf_date d;
	int32_t hour;
	int32_t minute;
	int32_t second;

	if (bytes.len < 338)
	{
		return;
	}

	riff_bext_file(context, (dd_string)DD_STR("Description"), riff_bext_field(arena, bytes, 0, 256),
	               (dd_string)DD_STR("ICMT"));
	riff_bext_file(context, (dd_string)DD_STR("Originator"), riff_bext_field(arena, bytes, 256, 32),
	               (dd_string)DD_STR("ITCH"));
	riff_keep_tag(arena, &out->tags, &out->tag_count, &out->tag_cap, (dd_string)DD_STR("OriginatorReference"),
	              riff_bext_field(arena, bytes, 288, 32));

	date = riff_bext_field(arena, bytes, 320, 10);
	time = riff_bext_field(arena, bytes, 330, 8);
	riff_keep_tag(arena, &out->tags, &out->tag_count, &out->tag_cap, (dd_string)DD_STR("OriginationDate"), date);
	riff_keep_tag(arena, &out->tags, &out->tag_count, &out->tag_cap, (dd_string)DD_STR("OriginationTime"), time);

	memset(&d, 0, sizeof d);
	d.year = riff_digits(date, 0, 4);
	d.month = riff_digits(date, 5, 2);
	d.day = riff_digits(date, 8, 2);

	if (d.year >= 1 && d.month >= 1 && d.month <= 12 && d.day >= 1 && d.day <= 31)
	{
		hour = riff_digits(time, 0, 2);
		minute = riff_digits(time, 3, 2);
		second = riff_digits(time, 6, 2);

		if (hour >= 0 && hour <= 23 && minute >= 0 && minute <= 59 && second >= 0 && second <= 59)
		{
			d.has_time = 1;
			d.hour = hour;
			d.minute = minute;
			d.second = second;
		}

		*created = d;
	}

	if (bytes.len > 602)
	{
		riff_keep_tag(arena, &out->tags, &out->tag_count, &out->tag_cap, (dd_string)DD_STR("CodingHistory"),
		              riff_bext_field(arena, bytes, 602, bytes.len - 602));
	}
}

/* A WAV's scan state, as its walk fills it. */
typedef struct riff_wav
{
	lf_media_context* context;
	lf_media_stream_draft stream;
	bool format;
	bool format_read;
	bool data;
	bool stopped;
	uint32_t avg_bytes_per_second;
	uint16_t block_align;
	bool has_fact;
	uint32_t fact;
	uint64_t data_bytes;
	dd_string display_title;
	lf_date created;
	size_t info_items_left;
} riff_wav;

static bool riff_wav_chunk(void* ctx, size_t form_index, const lf_riff_chunk* c, uint64_t end)
{
	riff_wav* wav = (riff_wav*)ctx;
	lf_media_context* context = wav->context;
	lf_file* f = context->file;
	dd_arena* arena = context->arena;

	(void)form_index;
	switch (c->id)
	{
	case LF_RIFF_FMT_ID:
		/* FFmpeg reads the first. */
		if (!wav->format)
		{
			const dd_view_u8 bytes = riff_read_payload(f, arena, c, end, LF_RIFF_MAX_FORMAT);
			wav->format = true;
			wav->format_read = lf_read_wave_format(bytes, arena, &wav->stream, &wav->avg_bytes_per_second,
			                                       &wav->block_align);
		}
		break;
	case LF_RIFF_DATA_ID:
		if (!wav->data)
		{
			wav->data = true;
			wav->data_bytes = riff_available(f, c, end);

			/* Data that gives no size runs to the end of the file, as FFmpeg reads it, and what follows its header is
			   audio, not chunks. */
			if (c->size == 0)
			{
				wav->data_bytes = riff_min_u64(end, f->size) - lf_riff_chunk_payload(c);
				wav->stopped = true;
				return false;
			}
		}
		break;
	case LF_RIFF_FACT_ID:
		if (!wav->has_fact && riff_available(f, c, end) >= 4)
		{
			wav->has_fact = true;
			wav->fact = lf_file_le32(f, lf_riff_chunk_payload(c));
		}
		break;
	case LF_RIFF_LIST_ID:
		if (c->type == LF_RIFF_INFO_TYPE)
		{
			riff_read_info(context, lf_riff_chunk_payload(c) + 4, lf_riff_chunk_payload(c) + riff_available(f, c, end),
			               &wav->info_items_left);
		}
		break;
	case LF_RIFF_LIST_LOWER_ID:
		/* Some writers name the list in lower case, which FFmpeg reads too. */
		if (riff_available(f, c, end) >= 4 && lf_file_le32(f, lf_riff_chunk_payload(c)) == LF_RIFF_INFO_TYPE)
		{
			riff_read_info(context, lf_riff_chunk_payload(c) + 4, lf_riff_chunk_payload(c) + riff_available(f, c, end),
			               &wav->info_items_left);
		}
		break;
	case LF_RIFF_ID3_ID:
	case LF_RIFF_ID3_UPPER_ID: riff_read_id3_chunk(context, c); break;
	case LF_RIFF_BEXT_ID: riff_read_bext(context, c, end, &wav->created); break;
	case LF_RIFF_DISP_ID:
		/* The writer's: CF_TEXT, a title, the last of which it edits. */
		if (riff_available(f, c, end) >= 4 && lf_file_le32(f, lf_riff_chunk_payload(c)) == 1)
		{
			wav->display_title = lf_text_trim(riff_read_text(f, arena, c, end, 4));
			riff_keep_tag(arena, &context->out->tags, &context->out->tag_count, &context->out->tag_cap,
			              (dd_string)DD_STR("DISP"), wav->display_title);
		}
		break;
	case LF_RIFF_IXML_ID:
		riff_keep_tag(arena, &context->out->tags, &context->out->tag_count, &context->out->tag_cap,
		              (dd_string)DD_STR("iXML"), riff_read_text(f, arena, c, end, 0));
		break;
	default: break;
	}

	return true;
}

/* The structure listing of a WAV: its summary, its format, its data and its chunks. */
static void riff_wav_structure(const riff_wav* wav, const lf_riff_layout* l, lf_media_context* context)
{
	lf_rows_draft* rows = &context->out->structure;
	dd_arena* arena = context->arena;
	const lf_riff_form* form = &l->forms[0];
	const lf_media_stream_draft* s = &wav->stream;
	uint8_t buf[256];
	lf_string_buf b;

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Summary"), (dd_string)DD_STR("wav.summary"), true);
	riff_row_number(arena, rows, (dd_string)DD_STR("File size"), context->file->size, " bytes");

	b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
	riff_buf_fourcc(&b, form->header.id);
	lf_string_buf_add(&b, (dd_string)DD_STR(", "));
	lf_string_buf_add_u64(&b, form->header.size);
	lf_string_buf_add(&b, (dd_string)DD_STR(" bytes"));
	riff_row_text(arena, rows, (dd_string)DD_STR("Form"), &b);

	if (l->has_sizes)
	{
		b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
		lf_string_buf_add(&b, (dd_string)DD_STR("RIFF "));
		lf_string_buf_add_u64(&b, l->sizes.riff);
		lf_string_buf_add(&b, (dd_string)DD_STR(" bytes, data "));
		lf_string_buf_add_u64(&b, l->sizes.data);
		lf_string_buf_add(&b, (dd_string)DD_STR(" bytes, "));
		lf_string_buf_add_u64(&b, l->sizes.samples);
		lf_string_buf_add(&b, (dd_string)DD_STR(" samples"));
		riff_row_text(arena, rows, (dd_string)DD_STR("64-bit sizes"), &b);
	}

	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Format tag"), s->codec_tag, dd_string_make(NULL, 0),
	                      dd_string_make(NULL, 0));
	riff_row_number(arena, rows, (dd_string)DD_STR("Channels"), s->audio.channels, "");
	riff_row_number(arena, rows, (dd_string)DD_STR("Sample rate"), s->audio.sample_rate, " Hz");
	riff_row_number(arena, rows, (dd_string)DD_STR("Average bytes per second"), wav->avg_bytes_per_second, "");
	riff_row_number(arena, rows, (dd_string)DD_STR("Block align"), wav->block_align, "");
	if (s->audio.bits_per_sample != 0)
	{
		riff_row_number(arena, rows, (dd_string)DD_STR("Bits per sample"), s->audio.bits_per_sample, "");
	}
	if (wav->has_fact)
	{
		riff_row_number(arena, rows, (dd_string)DD_STR("Samples, as fact counts them"), wav->fact, "");
	}

	b = lf_string_buf_make(lf_slice_u8_make(buf, sizeof buf));
	lf_string_buf_add_u64(&b, wav->data_bytes);
	lf_string_buf_add(&b, (dd_string)DD_STR(" bytes"));
	if (wav->stopped)
	{
		lf_string_buf_add(&b, (dd_string)DD_STR(", its size unstated"));
	}
	riff_row_text(arena, rows, (dd_string)DD_STR("Audio data"), &b);

	riff_add_chunk_rows(arena, rows, l);
	lf_rows_finish_sections(arena, rows);
}

dd_status lf_scan_wav_media(lf_media_context* context)
{
	lf_file* f = context->file;
	lf_media_draft* out = context->out;
	dd_arena* arena = context->arena;
	riff_wav wav;
	lf_riff_layout l;
	dd_status status;
	const lf_audio_draft* a;
	dd_string codec;
	bool constant;
	uint64_t bytes_per_second;
	uint64_t samples = 0;
	uint32_t form_id;
	lf_media_stream_draft* dst;

	memset(&wav, 0, sizeof wav);
	lf_media_stream_reset(&wav.stream);
	wav.context = context;
	wav.stream.kind = LF_MEDIA_STREAM_KIND_AUDIO;
	wav.info_items_left = LF_RIFF_MAX_INFO_ITEMS;

	status = lf_riff_walk_layout(f, arena, riff_wav_chunk, &wav, &l);
	if (status != DD_OK || !lf_file_ok(f))
	{
		return riff_scan_failed(context, status);
	}
	if (l.form_count == 0)
	{
		return riff_fail(out, DD_MALFORMED, l.fault != NULL ? l.fault : "the file is not a RIFF file");
	}
	if (!wav.format)
	{
		return riff_fail(out, DD_MALFORMED, "the WAV has no format chunk");
	}
	if (!wav.format_read)
	{
		return riff_fail(out, DD_MALFORMED, "the WAV's format chunk is cut short");
	}

	a = &wav.stream.audio;
	codec = wav.stream.codec;

	/* Samples of one size, whose count the data's size gives: PCM, and G.711's A-law and mu-law. Its rate in bytes is
	   the block's size at the sample rate, when the block holds what the samples say it should. */
	constant = codec.len != 0 && (dd_string_eq(codec, (dd_string)DD_STR("pcm")) ||
	                              dd_string_eq(codec, dd_string_cstr(lf_codec_from_wave_tag(0x0006))) ||
	                              dd_string_eq(codec, dd_string_cstr(lf_codec_from_wave_tag(0x0007))));
	bytes_per_second = wav.avg_bytes_per_second;

	if (constant && a->sample_rate != 0 && a->bits_per_sample != 0 && wav.block_align != 0 &&
	    wav.block_align == a->channels * ((a->bits_per_sample + 7u) / 8u))
	{
		bytes_per_second = (uint64_t)wav.block_align * a->sample_rate;
	}

	/* A compressed format's count of samples, from the ds64 chunk, else the fact chunk. */
	if (l.has_sizes && l.sizes.samples != 0)
	{
		samples = l.sizes.samples;
	}
	else if (wav.has_fact && wav.fact != LF_RIFF_SIZE_IN_DS64)
	{
		samples = wav.fact;
	}

	if (!constant && samples != 0 && a->sample_rate != 0)
	{
		wav.stream.duration = (double)samples / a->sample_rate;
	}
	else if (bytes_per_second != 0)
	{
		wav.stream.duration = (double)wav.data_bytes / (double)bytes_per_second;
	}

	if (wav.stream.bit_rate == 0)
	{
		wav.stream.bit_rate = bytes_per_second * 8;
	}
	wav.stream.id = 0;
	out->duration = wav.stream.duration;

	dst = lf_media_stream_push(arena, out);
	if (dst == NULL)
	{
		return riff_scan_failed(context, DD_LIMIT);
	}
	*dst = wav.stream;

	form_id = l.forms[0].header.id;
	out->brand = form_id == LF_RIFF_RF64_ID   ? (dd_string)DD_STR("RF64")
	             : form_id == LF_RIFF_BW64_ID ? (dd_string)DD_STR("BW64")
	                                          : (dd_string)DD_STR("WAVE");

	/* The toolkit reads DISP's title over INFO's. */
	if (wav.display_title.len != 0)
	{
		out->properties.title = wav.display_title;
	}
	if (lf_date_valid(&wav.created))
	{
		out->properties.created = wav.created;
	}

	/* The packet read_packet reads, which reads a RIFF form only, and none from a file the writer would refuse, nor
	   from one whose data gives no size; a packet in an ID3 tag is not the file's. */
	if (form_id == LF_RIFF_RIFF_ID && !wav.stopped && l.fault == NULL)
	{
		out->xmp = lf_riff_read_current_packet(f, &l, arena);
	}
	if (!lf_file_ok(f))
	{
		return riff_scan_failed(context, DD_OK);
	}

	if (context->intent == LF_SCAN_INTENT_INSPECT)
	{
		riff_wav_structure(&wav, &l, context);
	}
	if (arena->failed)
	{
		return riff_scan_failed(context, DD_LIMIT);
	}
	return DD_OK;
}
