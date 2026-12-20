// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The WebP scanner. The dimensions and pixel format come from the RIFF header and the first
// image chunk, read the way libwebp's WebPGetFeatures reads them. The metadata chunks follow the
// image data, so they are found by stepping from chunk header to chunk header: the image data
// itself is never read, where loading the whole file to hand to libwebp's mux read all of it.

#include "riff_internal.h"
#include "scan_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum
{
	LF_WEBP_TAG_SIZE = 4u,
	LF_WEBP_CHUNK_HEADER_SIZE = 8u,
	LF_WEBP_RIFF_HEADER_SIZE = 12u,
	LF_WEBP_VP8X_CHUNK_SIZE = 10u,
	LF_WEBP_VP8_FRAME_HEADER_SIZE = 10u,
	LF_WEBP_VP8L_FRAME_HEADER_SIZE = 5u,
	LF_WEBP_VP8L_MAGIC_BYTE = 0x2f,
	LF_WEBP_ALPHA_FLAG = 0x10u,
	LF_WEBP_ANIMATION_FLAG = 0x02u
};

/* The largest payload a chunk's 32-bit size can say with its header and padding: more than an int holds. */
static const uint32_t LF_WEBP_MAX_CHUNK_PAYLOAD = UINT32_MAX - LF_WEBP_CHUNK_HEADER_SIZE - 1u;

/* The cursor the header parser reads through: the file, and where the next header begins. */
typedef struct webp_parser
{
	lf_file* f;
	uint64_t pos;
} webp_parser;

/* What the parser has found besides the features it reports: what a short file answers with. */
typedef struct webp_found
{
	bool found_vp8x;
	bool found_alpha_chunk;
	int32_t image_width;
	int32_t image_height;
} webp_found;

static uint64_t webp_left(const webp_parser* p)
{
	return p->f->size - p->pos;
}

/* The next n bytes of the file, or fewer at its end, copied into buf: how the parser looks ahead without moving.
   Returns how many it holds. */
static size_t webp_peek(const webp_parser* p, size_t n, uint8_t* buf)
{
	const uint64_t left = webp_left(p);
	const size_t take = n < left ? n : (size_t)left;
	if (take != 0)
	{
		lf_file_read(p->f, p->pos, lf_slice_u8_make(buf, take));
	}
	return take;
}

static bool webp_is_tag(const uint8_t* at, size_t len, const char* tag)
{
	return len >= LF_WEBP_TAG_SIZE && memcmp(at, tag, LF_WEBP_TAG_SIZE) == 0;
}

/* Not-enough-data answers with the canvas when there is one, and fails otherwise. */
static bool webp_short_of_data(const webp_found* found, lf_webp_header* f)
{
	if (!found->found_vp8x)
	{
		return false;
	}
	f->has_alpha = f->has_alpha || found->found_alpha_chunk;
	f->width = found->image_width;
	f->height = found->image_height;
	return true;
}

/* The steps of libwebp's ParseHeadersInternal for a features query: no output headers, and
   not all data assumed present, so a VP8X file cut short in its optional chunks still yields
   the canvas. */
static bool webp_parse(webp_parser* p, lf_webp_header* f)
{
	uint8_t b[32];
	size_t n;
	uint64_t riff_size = 0;
	bool found_riff;
	bool found_vp8x = false;
	int32_t canvas_width = 0;
	int32_t canvas_height = 0;
	uint32_t flags = 0;
	bool animation_present;
	bool optional_chunks;
	webp_found found;

	if (webp_left(p) < LF_WEBP_RIFF_HEADER_SIZE)
	{
		return false;
	}

	n = webp_peek(p, LF_WEBP_RIFF_HEADER_SIZE, b);
	if (webp_is_tag(b, n, "RIFF"))
	{
		uint32_t size;

		if (memcmp(b + 8, "WEBP", LF_WEBP_TAG_SIZE) != 0)
		{
			return false;
		}

		size = lf_load_le32(b + LF_WEBP_TAG_SIZE);

		if (size < LF_WEBP_TAG_SIZE + LF_WEBP_CHUNK_HEADER_SIZE)
		{
			return false;
		}
		if (size > LF_WEBP_MAX_CHUNK_PAYLOAD)
		{
			return false;
		}

		riff_size = size;
		p->pos += LF_WEBP_RIFF_HEADER_SIZE;
	}

	found_riff = riff_size > 0;

	/* VP8X */
	if (webp_left(p) < LF_WEBP_CHUNK_HEADER_SIZE)
	{
		return false;
	}

	n = webp_peek(p, LF_WEBP_CHUNK_HEADER_SIZE, b);
	if (webp_is_tag(b, n, "VP8X"))
	{
		if (lf_load_le32(b + LF_WEBP_TAG_SIZE) != LF_WEBP_VP8X_CHUNK_SIZE)
		{
			return false;
		}
		if (webp_left(p) < LF_WEBP_CHUNK_HEADER_SIZE + LF_WEBP_VP8X_CHUNK_SIZE)
		{
			return false;
		}

		(void)webp_peek(p, LF_WEBP_CHUNK_HEADER_SIZE + LF_WEBP_VP8X_CHUNK_SIZE, b);
		flags = lf_load_le32(b + 8);
		canvas_width = 1 + (int32_t)(b[12] | b[13] << 8 | b[14] << 16);
		canvas_height = 1 + (int32_t)(b[15] | b[16] << 8 | b[17] << 16);

		if ((uint64_t)canvas_width * (uint64_t)canvas_height >= (uint64_t)1 << 32)
		{
			return false;
		}

		p->pos += LF_WEBP_CHUNK_HEADER_SIZE + LF_WEBP_VP8X_CHUNK_SIZE;
		found_vp8x = true;
	}

	if (!found_riff && found_vp8x)
	{
		return false;
	}

	animation_present = (flags & LF_WEBP_ANIMATION_FLAG) != 0;
	f->has_alpha = (flags & LF_WEBP_ALPHA_FLAG) != 0;
	f->has_animation = animation_present;
	f->format = 0;

	found.found_vp8x = found_vp8x;
	found.found_alpha_chunk = false;
	found.image_width = canvas_width;
	found.image_height = canvas_height;

	if (found_vp8x && animation_present)
	{
		f->width = found.image_width;
		f->height = found.image_height;
		return true;
	}

	if (webp_left(p) < LF_WEBP_TAG_SIZE)
	{
		return webp_short_of_data(&found, f);
	}

	/* Optional chunks: skipped where the data began "RIFF" + "VP8X" or with "ALPH". The "ALPH" look-ahead is
	   read only where the header alone does not settle it. */
	optional_chunks = found_riff && found_vp8x;
	if (!found_riff && !found_vp8x)
	{
		n = webp_peek(p, LF_WEBP_TAG_SIZE, b);
		optional_chunks = webp_is_tag(b, n, "ALPH");
	}

	if (optional_chunks)
	{
		uint64_t total_size = LF_WEBP_TAG_SIZE + LF_WEBP_CHUNK_HEADER_SIZE + LF_WEBP_VP8X_CHUNK_SIZE;

		for (;;)
		{
			uint32_t chunk_size;
			uint32_t disk_chunk_size;

			if (webp_left(p) < LF_WEBP_CHUNK_HEADER_SIZE)
			{
				return webp_short_of_data(&found, f);
			}

			n = webp_peek(p, LF_WEBP_CHUNK_HEADER_SIZE, b);
			if (!lf_file_ok(p->f))
			{
				return false;
			}
			chunk_size = lf_load_le32(b + LF_WEBP_TAG_SIZE);

			if (chunk_size > LF_WEBP_MAX_CHUNK_PAYLOAD)
			{
				return false;
			}

			disk_chunk_size = (LF_WEBP_CHUNK_HEADER_SIZE + chunk_size + 1u) & ~1u;
			total_size += disk_chunk_size;

			if (riff_size > 0 && total_size > riff_size)
			{
				return false;
			}

			if (webp_is_tag(b, n, "VP8 ") || webp_is_tag(b, n, "VP8L"))
			{
				break;
			}

			if (webp_left(p) < disk_chunk_size)
			{
				return webp_short_of_data(&found, f);
			}

			if (webp_is_tag(b, n, "ALPH"))
			{
				found.found_alpha_chunk = true;
			}

			p->pos += disk_chunk_size;
		}
	}

	/* The VP8 or VP8L chunk header, or a bare bitstream. */
	if (webp_left(p) < LF_WEBP_CHUNK_HEADER_SIZE)
	{
		return webp_short_of_data(&found, f);
	}

	{
		uint64_t compressed_size = 0;
		bool is_lossless = false;
		const uint32_t minimal_size = LF_WEBP_TAG_SIZE + LF_WEBP_CHUNK_HEADER_SIZE;

		n = webp_peek(p, LF_WEBP_CHUNK_HEADER_SIZE, b);
		if (webp_is_tag(b, n, "VP8 ") || webp_is_tag(b, n, "VP8L"))
		{
			const uint32_t size = lf_load_le32(b + LF_WEBP_TAG_SIZE);
			if (riff_size >= minimal_size && size > riff_size - minimal_size)
			{
				return false;
			}

			compressed_size = size;
			p->pos += LF_WEBP_CHUNK_HEADER_SIZE;
			is_lossless = webp_is_tag(b, n, "VP8L");
		}
		else
		{
			uint8_t d[LF_WEBP_VP8L_FRAME_HEADER_SIZE];
			const size_t m = webp_peek(p, LF_WEBP_VP8L_FRAME_HEADER_SIZE, d);
			is_lossless = m >= LF_WEBP_VP8L_FRAME_HEADER_SIZE && d[0] == LF_WEBP_VP8L_MAGIC_BYTE && (d[4] >> 5) == 0;
			compressed_size = webp_left(p);
		}

		if (compressed_size > LF_WEBP_MAX_CHUNK_PAYLOAD)
		{
			return false;
		}

		if (!animation_present)
		{
			f->format = is_lossless ? 2 : 1;
		}

		if (!is_lossless)
		{
			uint8_t d[LF_WEBP_VP8_FRAME_HEADER_SIZE];
			uint32_t bits;
			bool key_frame;
			int32_t w;
			int32_t h;

			if (webp_left(p) < LF_WEBP_VP8_FRAME_HEADER_SIZE)
			{
				return webp_short_of_data(&found, f);
			}

			webp_peek(p, LF_WEBP_VP8_FRAME_HEADER_SIZE, d);

			if (d[3] != 0x9d || d[4] != 0x01 || d[5] != 0x2a)
			{
				return false;
			}

			bits = (uint32_t)(d[0] | d[1] << 8 | d[2] << 16);
			key_frame = (bits & 1u) == 0;
			w = (d[7] << 8 | d[6]) & 0x3fff;
			h = (d[9] << 8 | d[8]) & 0x3fff;

			if (!key_frame)
			{
				return false;
			}
			if (((bits >> 1) & 7u) > 3u || ((bits >> 4) & 1u) == 0 || (bits >> 5) >= compressed_size)
			{
				return false;
			}
			if (w == 0 || h == 0)
			{
				return false;
			}

			found.image_width = w;
			found.image_height = h;
		}
		else
		{
			uint8_t d[LF_WEBP_VP8L_FRAME_HEADER_SIZE];
			uint32_t bits;

			if (webp_left(p) < LF_WEBP_VP8L_FRAME_HEADER_SIZE)
			{
				return webp_short_of_data(&found, f);
			}

			webp_peek(p, LF_WEBP_VP8L_FRAME_HEADER_SIZE, d);

			if (d[0] != LF_WEBP_VP8L_MAGIC_BYTE || (d[4] >> 5) != 0)
			{
				return false;
			}

			bits = lf_load_le32(d + 1);
			found.image_width = (int32_t)(bits & 0x3fff) + 1;
			found.image_height = (int32_t)((bits >> 14) & 0x3fff) + 1;
			f->has_alpha = ((bits >> 28) & 1u) != 0;
		}
	}

	if (found_vp8x && (canvas_width != found.image_width || canvas_height != found.image_height))
	{
		return false;
	}

	f->has_alpha = f->has_alpha || found.found_alpha_chunk;
	f->width = found.image_width;
	f->height = found.image_height;
	return true;
}

/* The canvas a WebP's header declares, read as lf_scan_webp reads it. False when it cannot be read. */
bool lf_webp_canvas(lf_file* f, uint32_t* width, uint32_t* height, bool* has_alpha)
{
	webp_parser p;
	lf_webp_header features;

	p.f = f;
	p.pos = 0;
	memset(&features, 0, sizeof features);
	if (!webp_parse(&p, &features) || !lf_file_ok(f) || features.width <= 0 || features.height <= 0)
	{
		return false;
	}

	*width = (uint32_t)features.width;
	*height = (uint32_t)features.height;
	*has_alpha = features.has_alpha;
	return true;
}

bool lf_probe_webp_header(const dd_file_reader* file, lf_webp_header* out)
{
	/* The header is read through a small window in memory of the call's own: what it reads is a few chunk headers. */
	uint8_t memory[4096];
	dd_arena own;
	lf_file f;
	webp_parser p;
	lf_webp_header result;
	bool ok;

	memset(&result, 0, sizeof result);
	dd_arena_init(&own, lf_slice_u8_make(memory, sizeof memory));
	lf_file_init_reader(&f, file, &own, 1024);

	p.f = &f;
	p.pos = 0;
	ok = lf_file_ok(&f) && webp_parse(&p, &result) && lf_file_ok(&f) && result.width > 0 && result.height > 0;

	if (ok)
	{
		*out = result;
	}
	return ok;
}

/* The metadata chunks found so far, and the walk's end. */
typedef struct webp_metadata
{
	lf_file* f;
	dd_arena* arena;
	lf_scan_draft* out;
	uint64_t riff_end;
	bool found_icc;
	bool found_exif;
	bool found_xmp;
} webp_metadata;

static bool visit_metadata_chunk(void* ctx, const lf_riff_chunk* c)
{
	webp_metadata* m = (webp_metadata*)ctx;
	const size_t size = (size_t)c->size;

	if (!lf_riff_fits(c, m->riff_end))
	{
		return false;
	}

	if (!m->found_icc && c->id == LF_RIFF_ICCP_ID)
	{
		m->out->icc = lf_file_copy(m->f, lf_riff_chunk_payload(c), size, m->arena);
		lf_scan_locate_stored(m->out, LF_PART_ICC, lf_riff_chunk_payload(c), size);
		m->found_icc = true;
	}
	else if (!m->found_exif && c->id == LF_RIFF_EXIF_ID)
	{
		dd_view_u8 exif = lf_file_copy(m->f, lf_riff_chunk_payload(c), size, m->arena);
		uint64_t at = lf_riff_chunk_payload(c);

		/* Some writers keep the JPEG "Exif\0\0" signature; only that leading signature is
		   trimmed. */
		if (lf_starts_with(exif, (dd_string)DD_STR("Exif\0\0")))
		{
			exif = lf_view_u8_from(exif, 6);
			at += 6u;
		}

		m->out->exif = exif;
		lf_scan_locate_stored(m->out, LF_PART_EXIF, at, exif.len);
		m->found_exif = true;
	}
	else if (!m->found_xmp && c->id == LF_RIFF_XMP_ID)
	{
		m->out->xmp = lf_file_copy(m->f, lf_riff_chunk_payload(c), size, m->arena);
		lf_scan_locate_stored(m->out, LF_PART_XMP, lf_riff_chunk_payload(c), size);
		m->found_xmp = true;
	}

	return true;
}

/* The description a RIFF chunk's id is known by in a WebP, or empty for one it does not name. */
static dd_string chunk_description(uint32_t id)
{
	switch (id)
	{
	case LF_RIFF_VP8_ID: return (dd_string)DD_STR("lossy image data");
	case LF_RIFF_VP8L_ID: return (dd_string)DD_STR("lossless image data");
	case LF_RIFF_VP8X_ID: return (dd_string)DD_STR("extended format header");
	case LF_RIFF_ALPH_ID: return (dd_string)DD_STR("alpha channel");
	case LF_RIFF_ANIM_ID: return (dd_string)DD_STR("animation parameters");
	case LF_RIFF_ANMF_ID: return (dd_string)DD_STR("animation frame");
	case LF_RIFF_ICCP_ID: return (dd_string)DD_STR("ICC colour profile");
	case LF_RIFF_EXIF_ID: return (dd_string)DD_STR("Exif metadata");
	case LF_RIFF_XMP_ID: return (dd_string)DD_STR("XMP metadata");
	default: return dd_string_make(NULL, 0);
	}
}

/* The chunk inventory's walk: its rows, and the simple format the image data names, once found. */
typedef struct webp_listing
{
	lf_file* f;
	dd_arena* arena;
	lf_rows_draft* rows;
	uint64_t file_size;
	dd_string simple_format;
} webp_listing;

static bool visit_listing_chunk(void* ctx, const lf_riff_chunk* c)
{
	webp_listing* l = (webp_listing*)ctx;
	const dd_string description = chunk_description(c->id);
	uint8_t value[160];
	uint8_t name[4];
	uint8_t id_text[48];
	lf_string_buf b;
	lf_string_buf id;
	size_t name_len = 0;
	lf_row_draft* row;

	if (!lf_riff_fits(c, l->file_size))
	{
		return false;
	}

	if (l->simple_format.len == 0 && (c->id == LF_RIFF_VP8_ID || c->id == LF_RIFF_VP8L_ID))
	{
		if (c->id == LF_RIFF_VP8L_ID)
		{
			l->simple_format = (dd_string)DD_STR("lossless (VP8L)");
		}
		else
		{
			l->simple_format = (dd_string)DD_STR("lossy (VP8)");
		}
	}

	/* "offset N, M bytes", after the description when it has one. */
	b = lf_string_buf_make(lf_slice_u8_make(value, sizeof value));
	if (description.len != 0)
	{
		lf_string_buf_add(&b, description);
		lf_string_buf_add(&b, (dd_string)DD_STR(", "));
	}
	lf_string_buf_add(&b, (dd_string)DD_STR("offset "));
	lf_string_buf_add_u64(&b, c->start);
	lf_string_buf_add(&b, (dd_string)DD_STR(", "));
	lf_string_buf_add_u64(&b, c->size);
	lf_string_buf_add(&b, (dd_string)DD_STR(" bytes"));

	/* A FourCC is four bytes, and a NUL among them ends the name as the C string it was. */
	name[0] = (uint8_t)c->id;
	name[1] = (uint8_t)(c->id >> 8);
	name[2] = (uint8_t)(c->id >> 16);
	name[3] = (uint8_t)(c->id >> 24);
	while (name_len < sizeof name && name[name_len] != 0)
	{
		++name_len;
	}

	row = lf_rows_add(l->arena, l->rows, lf_string_make(name, name_len), lf_string_buf_text(&b));
	if (row == NULL)
	{
		return false;
	}
	row->depth = 1;

	id = lf_string_buf_make(lf_slice_u8_make(id_text, sizeof id_text));
	lf_string_buf_add(&id, (dd_string)DD_STR("webp.chunk."));
	lf_string_buf_add_u64(&id, c->start);
	row->id = dd_arena_string(l->arena, lf_string_buf_text(&id));
	return true;
}

/* Inserts an empty row at index, with the rows from it on moved down one. Returns the row, or null when the arena
   refuses. */
static lf_row_draft* insert_row(dd_arena* arena, lf_rows_draft* rows, size_t index)
{
	lf_row_draft* row = (lf_row_draft*)lf_draft_push(arena, (void**)&rows->rows, &rows->count, &rows->cap,
	                                                 sizeof *rows->rows, _Alignof(lf_row_draft));
	if (row == NULL)
	{
		return NULL;
	}
	memmove(rows->rows + index + 1, rows->rows + index, (rows->count - 1 - index) * sizeof *rows->rows);
	memset(rows->rows + index, 0, sizeof *rows->rows);
	return rows->rows + index;
}

/* A RIFF chunk inventory. WebP hides quite a lot behind its feature flags - alpha, animation,
   colour profile - and the chunk list is the plain statement of what the file holds. */
static void webp_structure(lf_scan_context* context)
{
	lf_file* f = context->file;
	dd_arena* arena = context->scratch;
	lf_rows_draft* rows = &context->out->structure;
	const uint64_t file_size = f->size;
	webp_listing listing;
	uint8_t text[64];
	lf_string_buf b;
	const dd_string none = dd_string_make(NULL, 0);

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Summary"), (dd_string)DD_STR("webp.summary"), true);

	b = lf_string_buf_make(lf_slice_u8_make(text, sizeof text));
	lf_string_buf_add_u64(&b, file_size);
	lf_string_buf_add(&b, (dd_string)DD_STR(" bytes"));
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("File size"), lf_string_buf_text(&b), none, none);

	b = lf_string_buf_make(lf_slice_u8_make(text, sizeof text));
	lf_string_buf_add_u64(&b, (uint32_t)(lf_file_le32(f, 4) + 8u));
	lf_string_buf_add(&b, (dd_string)DD_STR(" bytes"));
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("RIFF size"), lf_string_buf_text(&b), none, none);

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Chunks"), (dd_string)DD_STR("webp.chunks"), false);

	listing.f = f;
	listing.arena = arena;
	listing.rows = rows;
	listing.file_size = file_size;
	listing.simple_format = none;
	lf_riff_for_each_chunk(f, LF_WEBP_RIFF_HEADER_SIZE, file_size, NULL, visit_listing_chunk, &listing);

	if (listing.simple_format.len != 0)
	{
		/* Reported next to the summary rather than buried in the chunk list. */
		lf_row_draft* compression = insert_row(arena, rows, 1);
		if (compression != NULL)
		{
			compression->key = dd_arena_string(arena, (dd_string)DD_STR("Compression"));
			compression->value = dd_arena_string(arena, listing.simple_format);
			compression->depth = 1;
		}
	}

	lf_rows_finish_sections(arena, rows);
}

dd_status lf_scan_webp(lf_scan_context* context)
{
	lf_file* f = context->file;
	lf_scan_draft* out = context->out;
	webp_parser parser;
	lf_webp_header features;

	parser.f = f;
	parser.pos = 0;
	memset(&features, 0, sizeof features);

	if (webp_parse(&parser, &features))
	{
		const bool lossless = features.format == 2;
		uint64_t riff_end;
		webp_metadata metadata;

		out->width = (uint32_t)features.width;
		out->height = (uint32_t)features.height;

		/* Lossless WebP stores RGB(A) directly; lossy WebP is always 4:2:0, with any alpha riding
		   alongside in its own plane. */
		if (lossless)
		{
			if (features.has_alpha)
			{
				out->pixel_format = (dd_string)DD_STR("rgba");
			}
			else
			{
				out->pixel_format = (dd_string)DD_STR("rgb");
			}
		}
		else
		{
			if (features.has_alpha)
			{
				out->pixel_format = (dd_string)DD_STR("yuva420");
			}
			else
			{
				out->pixel_format = (dd_string)DD_STR("yuv420");
			}
		}
		out->picture.chroma = lossless ? LF_CHROMA_FORMAT_RGB : LF_CHROMA_FORMAT_YUV420;
		out->picture.bit_depth = 8;
		out->picture.alpha = features.has_alpha ? 1u : 0u;
		out->animated = features.has_animation;

		/* The metadata chunks, by their headers. A writer may emit a chunk the VP8X flags do not
		   declare; it is read all the same, where libwebp's mux refused the whole file. */
		riff_end = (uint64_t)lf_file_le32(f, 4) + 8u;
		if (riff_end > f->size)
		{
			riff_end = f->size;
		}

		memset(&metadata, 0, sizeof metadata);
		metadata.f = f;
		metadata.arena = context->scratch;
		metadata.out = out;
		metadata.riff_end = riff_end;
		lf_riff_for_each_chunk(f, LF_WEBP_RIFF_HEADER_SIZE, riff_end, NULL, visit_metadata_chunk, &metadata);
	}
	if (!lf_file_ok(f))
	{
		return f->failed;
	}

	if (context->intent == LF_SCAN_INTENT_INSPECT && f->size >= 12u && lf_file_le32(f, 0) == LF_RIFF_RIFF_ID &&
	    lf_file_le32(f, 8) == LF_RIFF_WEBP_TYPE)
	{
		webp_structure(context);
		if (!lf_file_ok(f))
		{
			return f->failed;
		}
	}

	out->success = out->width != 0 && out->height != 0;
	return DD_OK;
}
