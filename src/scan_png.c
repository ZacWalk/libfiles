// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The PNG scanner: one walk over the chunks. IHDR gives the dimensions and pixel format;
// iCCP, eXIf and the "XML:com.adobe.xmp" text chunk give the metadata, and a cICP naming PQ or HLG that the
// picture is HDR. Metadata may follow the image data, so the walk continues to IEND - over chunk headers
// only, never the image data itself. Asked to inspect, it also lists the header's fields, the colour chunks -
// cICP, cLLI and mDCV - and each chunk type with its count and bytes.
//
// The rules are those of the reader this replaced, which was two: libpng's header read, up to the
// first IDAT, and a walk of every chunk for metadata. What makes a file unreadable is what made
// libpng 1.6.59 fail - a bad signature or IHDR, an unknown critical chunk, a misplaced IEND, or a
// palette image without a valid PLTE. The colour profile and cICP are libpng's. The XMP and Exif are the
// walk's: the last valid chunk of each, with a damaged one ending the search. Where the walk ended before
// finding one, the chunk libpng accepted before the first IDAT stands in.

#include "scan_internal.h"
#include "document_internal.h"
#include "hdr_internal.h"
#include "zlib_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const uint8_t png_signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
static const char LF_PNG_XMP_KEY[] = "XML:com.adobe.xmp";
enum
{
	LF_PNG_XMP_KEY_LEN = 17u
};

/* What a metadata chunk, and what it inflates to, may hold before the walk refuses it. */
enum
{
	LF_PNG_MAX_METADATA_CHUNK = 16u * 1024u * 1024u,
	LF_PNG_MAX_DECOMPRESSED_TEXT = 16u * 1024u * 1024u
};

/* libpng's limits: an image edge, and its allocation limit, which bounds profiles, eXIf, text chunks and inflated
   text. */
enum
{
	LF_PNG_MAX_DIMENSION = 1000000u,
	LF_PNG_CHUNK_MAX = 8000000u,
	LF_PNG_MAX_UINT31 = 0x7fffffffu
};

/* The smallest zlib stream: header, an empty stored block, and the Adler-32. */
enum
{
	LF_PNG_LZ77_MIN = 2u + 5u + 4u
};

/* The chunk types a listing names, the rest counted together. */
enum
{
	LF_PNG_MAX_LISTED_TYPES = 64
};

enum
{
	LF_PNG_IHDR = 0x49484452u, /* IHDR */
	LF_PNG_PLTE = 0x504C5445u, /* PLTE */
	LF_PNG_IDAT = 0x49444154u, /* IDAT */
	LF_PNG_IEND = 0x49454E44u, /* IEND */
	LF_PNG_ICCP = 0x69434350u, /* iCCP */
	LF_PNG_CICP = 0x63494350u, /* cICP */
	LF_PNG_EXIF = 0x65584966u, /* eXIf */
	LF_PNG_TEXT = 0x74455874u, /* tEXt */
	LF_PNG_ZTXT = 0x7A545874u, /* zTXt */
	LF_PNG_ITXT = 0x69545874u, /* iTXt */
	/* An animated PNG's control chunk, which comes before the image data. */
	LF_PNG_ACTL = 0x6163544Cu, /* acTL */
	/* The colour chunks an HDR picture's description adds beside cICP, with the spellings of the drafts before the
	   third edition, and the chunk that says a picture is sRGB's. */
	LF_PNG_CLLI = 0x634C4C49u,     /* cLLI */
	LF_PNG_CLLI_OLD = 0x634C4C69u, /* cLLi */
	LF_PNG_MDCV = 0x6D444356u,     /* mDCV */
	LF_PNG_MDCV_OLD = 0x6D444376u, /* mDCv */
	LF_PNG_SRGB = 0x73524742u,     /* sRGB */
	LF_PNG_IPTC = 0x69505443u,     /* iPTC */
	LF_PNG_IPSH = 0x69505348u,     /* iPSH */
	LF_PNG_PHYS = 0x70485973u      /* pHYs */
};

/* A chunk type a listing counts: its type and how many chunks of it there are, with their bytes. */
typedef struct png_chunk_tally
{
	uint32_t type;
	uint64_t count;
	uint64_t bytes;
} png_chunk_tally;

/* The walk's state: what the chunks so far say, and where the metadata found so far lies. */
typedef struct png_walk
{
	lf_scan_context* context;
	lf_file* f;
	dd_arena* arena;
	lf_scan_draft* out;
	lf_document_decode* document;
	bool inspect;
	bool seen_ihdr;
	bool seen_plte;
	bool seen_idat;
	bool have_cicp;
	bool have_profile;
	bool has_srgb;
	bool searching;
	uint8_t color_type;
	uint8_t interlace;
	bool has_cicp_values;
	uint8_t cicp[4];
	bool has_light_level;
	uint32_t light_level[2];
	bool has_mastering;
	uint32_t mastering[2];
	bool has_frames;
	uint32_t frames;
	png_chunk_tally chunks[LF_PNG_MAX_LISTED_TYPES];
	size_t chunk_count;
	png_chunk_tally other_chunks;
	bool has_walk_exif;
	dd_view_u8 walk_exif;
	lf_locator walk_exif_at;
	bool has_walk_xmp;
	dd_view_u8 walk_xmp;
	lf_locator walk_xmp_at;
	bool has_libpng_exif;
	dd_view_u8 libpng_exif;
	lf_locator libpng_exif_at;
	bool has_libpng_xmp;
	dd_view_u8 libpng_xmp;
	lf_locator libpng_xmp_at;
} png_walk;

/* Where bytes the walk keeps of a chunk lie: stored in its data, where they are a part of it, else inflated from the
   chunk. */
static lf_locator chunk_part(dd_view_u8 data, uint64_t data_pos, dd_view_u8 part)
{
	lf_locator l;
	const uintptr_t start = (uintptr_t)data.p;
	const uintptr_t at = (uintptr_t)part.p;

	memset(&l, 0, sizeof l);
	if (part.len == 0)
	{
		return l;
	}
	l.pieces = 1;
	if (data.p != NULL && at >= start && at - start <= data.len && part.len <= data.len - (at - start))
	{
		l.offset = data_pos + (uint64_t)(at - start);
		l.stored = part.len;
		l.expanded = part.len;
		l.encoding = (uint32_t)LF_PART_STORED;
	}
	else
	{
		l.offset = data_pos;
		l.stored = data.len;
		l.expanded = part.len;
		l.encoding = (uint32_t)LF_PART_DEFLATE;
	}
	return l;
}

/* Sets the error text and returns the status a malformed file stops the scan with. */
static dd_status malformed(png_walk* w, const char* text)
{
	w->out->error_text = dd_string_cstr(text);
	return DD_MALFORMED;
}

/* Reports working bytes to the document, when this walk is a document's. */
static dd_status working_bytes(png_walk* w, uint64_t bytes)
{
	if (w->document == NULL)
	{
		return DD_OK;
	}
	return lf_document_working_bytes(w->document, bytes);
}

static void emit_metadata(png_walk* w, uint32_t kind, dd_view_u8 bytes)
{
	const lf_document_sink* sink = w->document->output;
	if (sink != NULL && sink->metadata != NULL)
	{
		sink->metadata(sink->ctx, (lf_document_metadata)kind, bytes);
	}
}

static dd_status push_warning(png_walk* w, const char* text)
{
	lf_document_warn(w->document, dd_string_cstr(text));
	return DD_OK;
}

static bool is_critical(uint32_t type)
{
	return (type & 0x20000000u) == 0;
}

static bool is_valid_type(uint32_t type)
{
	uint32_t shift;
	for (shift = 0; shift < 32; shift += 8)
	{
		const uint8_t c = (uint8_t)(type >> shift);
		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')))
		{
			return false;
		}
	}
	return true;
}

/* Whether the chunk's CRC matches its type and data, which the chunk's length says lie at type_pos. The check borrows
   the bytes: the window they are read through is the one the chunk's data is then copied from. */
static bool crc_matches(png_walk* w, uint64_t type_pos, uint32_t length)
{
	const size_t checked_len = (size_t)length + 8u;
	const dd_view_u8 checked = lf_file_view(w->f, type_pos, checked_len);
	if (!lf_file_ok(w->f) || checked.len != checked_len)
	{
		return false;
	}
	return lf_crc32(0, lf_view_u8_sub(checked, 0, 4u + (size_t)length)) == lf_load_be32(checked.p + 4u + length);
}

static bool is_tiff_header(dd_view_u8 data)
{
	if (data.len < 4)
	{
		return false;
	}
	{
		const uint32_t header = lf_load_be32(data.p);
		return header == 0x49492A00 || header == 0x4D4D002A;
	}
}

/* The walk takes an eXIf with or without the JPEG "Exif\0\0" signature some writers put first. */
static dd_view_u8 walk_exif_payload(dd_view_u8 data)
{
	dd_view_u8 none = {NULL, 0};
	if (data.len >= 6 && memcmp(data.p, "Exif\0\0", 6) == 0)
	{
		data = lf_view_u8_from(data, 6);
	}
	return is_tiff_header(data) ? data : none;
}

/* Where the NUL that ends a text chunk's keyword lies, and whether the keyword is the XMP one. */
static bool has_xmp_key(dd_view_u8 data, size_t* key_end)
{
	const uint8_t* nul = data.len != 0 ? (const uint8_t*)memchr(data.p, 0, data.len) : NULL;
	*key_end = nul != NULL ? (size_t)(nul - data.p) : data.len;
	return nul != NULL && *key_end == LF_PNG_XMP_KEY_LEN && memcmp(data.p, LF_PNG_XMP_KEY, LF_PNG_XMP_KEY_LEN) == 0;
}

/* Whether a text chunk's keyword is the XMP one, checked on the borrowed bytes so that the chunk is copied only when it
   is that. The caller checks the file's failure. */
static bool is_xmp_text_chunk(png_walk* w, uint64_t data_pos, uint32_t length)
{
	const dd_view_u8 data = lf_file_view(w->f, data_pos, length);
	size_t key_end;
	return lf_file_ok(w->f) && has_xmp_key(data, &key_end);
}

/* The index of the first zero byte at or after from, or the length when there is none. */
static size_t find_zero(dd_view_u8 data, size_t from)
{
	size_t i;
	for (i = from; i < data.len; ++i)
	{
		if (data.p[i] == 0)
		{
			return i;
		}
	}
	return data.len;
}

/* The walk's reading of an XMP text chunk. A packet that fails to inflate reads as empty, and replaces any earlier one.
   Nothing is returned for a chunk that is not XMP or is malformed. True when a packet is returned, in text. */
static bool walk_text_chunk(png_walk* w, uint32_t type, dd_view_u8 data, dd_view_u8* text)
{
	size_t key_end;
	dd_view_u8 rest;

	*text = (dd_view_u8){NULL, 0};
	if (!has_xmp_key(data, &key_end))
	{
		return false;
	}

	rest = lf_view_u8_from(data, key_end);

	if (type == LF_PNG_TEXT)
	{
		*text = lf_view_u8_from(rest, 1);
		return true;
	}

	if (type == LF_PNG_ZTXT)
	{
		if (rest.len < 2 || rest.p[1] != 0)
		{
			return false;
		}
		if (!lf_zlib_inflate(lf_view_u8_from(rest, 2), w->arena, LF_PNG_MAX_DECOMPRESSED_TEXT, text))
		{
			*text = (dd_view_u8){NULL, 0};
		}
		return true;
	}

	if (rest.len < 3)
	{
		return false;
	}

	{
		const bool compressed = rest.p[1] != 0;
		size_t language_end;
		size_t translated_end;
		dd_view_u8 body;

		if (rest.p[2] != 0)
		{
			return false;
		}

		language_end = find_zero(rest, 3);
		if (language_end == rest.len)
		{
			return false;
		}

		translated_end = find_zero(rest, language_end + 1);
		if (translated_end == rest.len)
		{
			return false;
		}

		body = lf_view_u8_from(rest, translated_end + 1);

		if (compressed)
		{
			if (!lf_zlib_inflate(body, w->arena, LF_PNG_MAX_DECOMPRESSED_TEXT, text))
			{
				*text = (dd_view_u8){NULL, 0};
			}
		}
		else
		{
			*text = body;
		}
		return true;
	}
}

/* libpng's reading of the same chunk, before the first IDAT. It keeps only what it could read whole: a compressed
   packet that fails to inflate is no packet at all. True when a packet is returned, in text. */
static bool libpng_text_chunk(png_walk* w, uint32_t type, dd_view_u8 data, dd_view_u8* text)
{
	size_t key_end;
	dd_view_u8 rest;

	*text = (dd_view_u8){NULL, 0};
	if (!has_xmp_key(data, &key_end))
	{
		return false;
	}

	rest = lf_view_u8_from(data, key_end);

	if (type == LF_PNG_TEXT)
	{
		*text = lf_view_u8_from(rest, 1);
		return true;
	}

	if (type == LF_PNG_ZTXT)
	{
		if (rest.len < 3 || rest.p[1] != 0)
		{
			return false;
		}
		return lf_zlib_inflate(lf_view_u8_from(rest, 2), w->arena, LF_PNG_CHUNK_MAX, text);
	}

	/* iTXt: compression flag 0, or 1 with method 0, then the language and translated keyword. */
	if (rest.len < 5)
	{
		return false;
	}

	{
		const uint8_t flag = rest.p[1];
		size_t language_end;
		size_t translated_end;
		dd_view_u8 body;

		if (flag != 0 && (flag != 1 || rest.p[2] != 0))
		{
			return false;
		}

		language_end = find_zero(rest, 3);
		if (language_end == rest.len)
		{
			return false;
		}

		translated_end = find_zero(rest, language_end + 1);
		if (translated_end == rest.len)
		{
			return false;
		}

		body = lf_view_u8_from(rest, translated_end + 1);

		if (flag == 0)
		{
			*text = body;
			return true;
		}
		if (body.len == 0)
		{
			return false;
		}
		return lf_zlib_inflate(body, w->arena, LF_PNG_CHUNK_MAX, text);
	}
}

static uint32_t icc_field(dd_view_u8 profile, size_t offset)
{
	return lf_load_be32(profile.p + offset);
}

/* The colour profile in an iCCP chunk, as libpng 1.6.59 accepts one: the declared number of bytes inflates, the header
   is a well-formed ICC header whose colour space suits the image, and every tag lies inside the profile. libpng
   examines nothing past the profile - not the rest of the stream, nor the chunk's CRC. input_ended, when given, is set
   when the profile was refused only because data ran out before the profile did. Returns the profile in *profile, empty
   when refused; a failure of the document's budget is its status. */
static dd_status read_icc_profile(png_walk* w, dd_view_u8 data, uint8_t color_type, bool* input_ended,
                                  dd_view_u8* profile)
{
	const size_t header_size = 132;
	size_t read_length;
	size_t key_len = 0;
	dd_view_u8 stream;
	uint32_t profile_length;
	uint32_t tag_count;
	uint32_t color_space;
	uint32_t device_class;
	uint32_t pcs;
	bool has_color;
	dd_view_u8 header;
	dd_status status;
	size_t i;

	*profile = (dd_view_u8){NULL, 0};

	/* The keyword is read from the first 81 bytes, and at least a minimal zlib stream must follow those. */
	read_length = data.len < 81u ? data.len : 81u;
	if (data.len - read_length < LF_PNG_LZ77_MIN)
	{
		return DD_OK;
	}

	while (key_len < 80 && key_len < read_length && data.p[key_len] != 0)
	{
		++key_len;
	}

	if (key_len < 1 || key_len > 79)
	{
		return DD_OK;
	}
	if (key_len + 1 >= read_length || data.p[key_len + 1] != 0)
	{
		return DD_OK;
	}

	stream = lf_view_u8_from(data, key_len + 2);

	if (w->document != NULL)
	{
		status = working_bytes(w, header_size);
		if (status != DD_OK)
		{
			return status;
		}
	}
	if (!lf_zlib_inflate_prefix(stream, w->arena, header_size, &header, input_ended))
	{
		return DD_OK;
	}

	profile_length = icc_field(header, 0);

	if (profile_length < header_size || profile_length > LF_PNG_CHUNK_MAX)
	{
		return DD_OK;
	}
	if (w->document != NULL)
	{
		status = working_bytes(w, profile_length);
		if (status != DD_OK)
		{
			return status;
		}
	}
	if (header.p[8] > 3 && (profile_length & 3u) != 0)
	{
		return DD_OK; /* version 4 profiles are padded */
	}

	tag_count = icc_field(header, 128);
	if (tag_count > 357913930u || profile_length < header_size + 12u * tag_count)
	{
		return DD_OK;
	}

	if (icc_field(header, 64) >= 0xffff)
	{
		return DD_OK; /* rendering intent */
	}
	if (icc_field(header, 36) != 0x61637370)
	{
		return DD_OK; /* 'acsp' */
	}

	color_space = icc_field(header, 16);
	has_color = (color_type & 2) != 0;

	if (has_color && color_space != 0x52474220)
	{
		return DD_OK; /* 'RGB ' */
	}
	if (!has_color && color_space != 0x47524159)
	{
		return DD_OK; /* 'GRAY' */
	}

	device_class = icc_field(header, 12);
	if (device_class == 0x61627374 || device_class == 0x6c696e6b)
	{
		return DD_OK; /* 'abst', 'link' */
	}

	pcs = icc_field(header, 20);
	if (pcs != 0x58595a20 && pcs != 0x4c616220)
	{
		return DD_OK; /* 'XYZ ', 'Lab ' */
	}

	if (!lf_zlib_inflate_prefix(stream, w->arena, profile_length, profile, NULL))
	{
		return DD_OK;
	}

	for (i = 0; i < tag_count; ++i)
	{
		const size_t entry = header_size + 12u * i;
		const uint32_t tag_offset = icc_field(*profile, entry + 4);
		const uint32_t tag_length = icc_field(*profile, entry + 8);

		if (tag_offset > profile_length || tag_length > profile_length - tag_offset)
		{
			*profile = (dd_view_u8){NULL, 0};
			return DD_OK;
		}
	}

	return DD_OK;
}

static bool is_valid_ihdr(const uint8_t* p)
{
	const uint32_t width = lf_load_be32(p);
	const uint32_t height = lf_load_be32(p + 4);
	const uint8_t bit_depth = p[8];
	const uint8_t color_type = p[9];

	if (width == 0 || height == 0)
	{
		return false;
	}
	if (width > LF_PNG_MAX_UINT31 || height > LF_PNG_MAX_UINT31)
	{
		return false;
	}
	if (width > LF_PNG_MAX_DIMENSION || height > LF_PNG_MAX_DIMENSION)
	{
		return false;
	}
	if (bit_depth != 1 && bit_depth != 2 && bit_depth != 4 && bit_depth != 8 && bit_depth != 16)
	{
		return false;
	}
	if (color_type == 1 || color_type == 5 || color_type > 6)
	{
		return false;
	}
	if (color_type == 3 && bit_depth > 8)
	{
		return false;
	}
	if ((color_type == 2 || color_type == 4 || color_type == 6) && bit_depth < 8)
	{
		return false;
	}
	if (p[10] != 0 || p[11] != 0 || p[12] > 1)
	{
		return false; /* compression, filter, interlace */
	}

	return true;
}

/* The metadata a text chunk holds, for a document: its keyword's kind, its text, and where it goes. */
static dd_status document_text(png_walk* w, uint32_t type, dd_view_u8 data)
{
	size_t key_size = find_zero(data, 0);
	dd_view_u8 body;
	dd_view_u8 inflated = {NULL, 0};
	size_t prefix_size;
	bool compressed = type == LF_PNG_ZTXT;
	dd_status status;

	if (key_size == data.len || key_size == 0 || key_size > 79)
	{
		return push_warning(w, "a PNG text keyword is invalid");
	}

	{
		const bool author = key_size == 6 && memcmp(data.p, "Author", 6) == 0;
		const bool comment = key_size == 7 && memcmp(data.p, "Comment", 7) == 0;
		const bool xmp = key_size == LF_PNG_XMP_KEY_LEN && memcmp(data.p, LF_PNG_XMP_KEY, LF_PNG_XMP_KEY_LEN) == 0;

		if (xmp)
		{
			return DD_OK;
		}

		body = lf_view_u8_from(data, key_size + 1);
		prefix_size = key_size + 1;

		if (type == LF_PNG_ZTXT)
		{
			if (body.len == 0 || body.p[0] != 0)
			{
				return push_warning(w, "a PNG text compression method is invalid");
			}
			body = lf_view_u8_from(body, 1);
		}
		else if (type == LF_PNG_ITXT)
		{
			size_t language_end;
			size_t translated_end;

			if (body.len < 4 || body.p[0] > 1 || body.p[1] != 0)
			{
				return push_warning(w, "a PNG international text header is invalid");
			}
			compressed = body.p[0] == 1;
			language_end = find_zero(body, 2);
			translated_end = language_end == body.len ? body.len : find_zero(body, language_end + 1);
			if (translated_end == body.len)
			{
				return push_warning(w, "a PNG international text language is truncated");
			}

			body = lf_view_u8_from(body, translated_end + 1);
			prefix_size = (size_t)(body.p - data.p);
		}

		if (compressed)
		{
			uint64_t budget = w->document->options->maximum_working_bytes;
			const size_t limit = (size_t)(LF_PNG_MAX_DECOMPRESSED_TEXT < budget ? LF_PNG_MAX_DECOMPRESSED_TEXT
			                                                                    : budget);
			if (!lf_zlib_inflate(body, w->document->scratch, limit, &inflated))
			{
				return push_warning(w, "a PNG text value could not be inflated within its limit");
			}
			body = inflated;
		}

		status = working_bytes(w, body.len);
		if (status != DD_OK)
		{
			return status;
		}

		if (type != LF_PNG_ITXT && (author || comment))
		{
			emit_metadata(w, author ? LF_DOCUMENT_METADATA_AUTHOR : LF_DOCUMENT_METADATA_COMMENT, body);
			return DD_OK;
		}

		status = working_bytes(w, UINT64_C(4) + prefix_size + body.len);
		if (status != DD_OK)
		{
			return status;
		}
		{
			dd_slice_u8 block = dd_arena_bytes(w->document->scratch, 4u + prefix_size + body.len);
			if (block.p == NULL)
			{
				return DD_LIMIT;
			}
			memcpy(block.p, type == LF_PNG_ITXT ? "iTXt" : "tEXt", 4);
			memcpy(block.p + 4, data.p, prefix_size);
			if (type == LF_PNG_ITXT)
			{
				block.p[4 + key_size + 1] = 0;
			}
			if (body.len != 0)
			{
				memcpy(block.p + 4 + prefix_size, body.p, body.len);
			}
			emit_metadata(w, LF_DOCUMENT_METADATA_PNG_TEXT, lf_slice_u8_view(block));
		}
	}
	return DD_OK;
}

/* Reads a chunk's data into a copy in the arena: the bytes it holds, empty when the file cannot give them. */
static dd_view_u8 chunk_data(png_walk* w, uint64_t data_pos, size_t length)
{
	return lf_file_copy(w->f, data_pos, length, w->arena);
}

/* Handles a chunk before the first IDAT, which is read whole, its CRC included. A malformed chunk stops the scan with
   its status. */
static dd_status handle_pre_idat_chunk(png_walk* w, uint64_t pos, uint64_t data_pos, uint32_t length, uint32_t type,
                                       bool chunk_fits)
{
	const bool palette = w->color_type == 3;
	lf_scan_draft* result = w->out;
	dd_status status;

	if (length > LF_PNG_MAX_UINT31)
	{
		return malformed(w, "png chunk length out of range");
	}
	if (!is_valid_type(type))
	{
		return malformed(w, "invalid png chunk type");
	}
	if (!w->seen_ihdr && type != LF_PNG_IHDR)
	{
		return malformed(w, "png is missing IHDR");
	}

	/* Every chunk before the image data is read whole, its CRC included. */
	if (type != LF_PNG_IDAT && !chunk_fits)
	{
		return malformed(w, "png chunk runs past the end of the file");
	}

	if (type == LF_PNG_IHDR)
	{
		uint8_t ihdr[13];

		if (w->seen_ihdr || length != 13u || !crc_matches(w, pos + 4, length))
		{
			return malformed(w, "invalid png IHDR");
		}

		lf_file_read(w->f, data_pos, lf_slice_u8_make(ihdr, sizeof ihdr));
		if (!lf_file_ok(w->f))
		{
			return w->f->failed;
		}
		if (!is_valid_ihdr(ihdr))
		{
			return malformed(w, "invalid png IHDR");
		}

		w->seen_ihdr = true;
		result->width = lf_load_be32(ihdr);
		result->height = lf_load_be32(ihdr + 4);
		w->color_type = ihdr[9];
		w->interlace = ihdr[12];

		result->picture.chroma = (w->color_type & 2) != 0 ? LF_CHROMA_FORMAT_RGB : LF_CHROMA_FORMAT_GRAY;
		result->picture.bit_depth = ihdr[8];
		result->picture.alpha = (w->color_type & 4) != 0 ? 1u : 0u;
		result->picture.palette = w->color_type == 3 ? 1u : 0u;

		switch (w->color_type)
		{
		case 0: result->pixel_format = (dd_string)DD_STR("gray"); break;
		case 3: result->pixel_format = (dd_string)DD_STR("palette"); break;
		case 2: result->pixel_format = (dd_string)DD_STR("rgb"); break;
		case 6: result->pixel_format = (dd_string)DD_STR("rgba"); break;
		default: break;
		}
		return DD_OK;
	}

	if (type == LF_PNG_PLTE)
	{
		if (w->seen_plte || length > 768u || length % 3u != 0)
		{
			if (palette)
			{
				return malformed(w, "invalid png PLTE");
			}
		}
		else if ((w->color_type & 2) != 0)
		{
			if (palette && !crc_matches(w, pos + 4, length))
			{
				return malformed(w, "damaged png PLTE");
			}
			w->seen_plte = true;
		}
		return DD_OK;
	}

	if (type == LF_PNG_IDAT)
	{
		if (palette && !w->seen_plte)
		{
			return malformed(w, "png palette image has no PLTE");
		}
		w->seen_idat = true;
		result->success = true;
		return DD_OK;
	}

	if (type == LF_PNG_IEND)
	{
		return malformed(w, "png has no image data");
	}
	if (is_critical(type))
	{
		return malformed(w, "unknown critical png chunk");
	}

	if (type == LF_PNG_CICP)
	{
		if (!w->have_cicp && !w->seen_plte && length == 4u && crc_matches(w, pos + 4, length))
		{
			uint8_t cicp[4];
			lf_file_read(w->f, data_pos, lf_slice_u8_make(cicp, sizeof cicp));
			if (!lf_file_ok(w->f))
			{
				return w->f->failed;
			}
			if (cicp[2] == 0)
			{
				lf_hdr_transfer transfer;
				w->have_cicp = true;
				result->hdr = lf_hdr_transfer_of(cicp[1], &transfer);
				result->colour_primaries = cicp[0];
				result->colour_transfer = cicp[1];
				w->has_cicp_values = true;
				memcpy(w->cicp, cicp, sizeof cicp);
			}
		}
	}
	else if (w->inspect && (type == LF_PNG_CLLI || type == LF_PNG_CLLI_OLD || type == LF_PNG_MDCV ||
	                        type == LF_PNG_MDCV_OLD || type == LF_PNG_SRGB))
	{
		if (length <= 24u && crc_matches(w, pos + 4, length))
		{
			const dd_view_u8 data = lf_file_view(w->f, data_pos, length);
			if (!lf_file_ok(w->f))
			{
				return w->f->failed;
			}
			if ((type == LF_PNG_CLLI || type == LF_PNG_CLLI_OLD) && length == 8u)
			{
				w->has_light_level = true;
				w->light_level[0] = lf_load_be32(data.p);
				w->light_level[1] = lf_load_be32(data.p + 4);
			}
			else if ((type == LF_PNG_MDCV || type == LF_PNG_MDCV_OLD) && length == 24u)
			{
				w->has_mastering = true;
				w->mastering[0] = lf_load_be32(data.p + 20);
				w->mastering[1] = lf_load_be32(data.p + 16);
			}
			else if (type == LF_PNG_SRGB)
			{
				w->has_srgb = true;
			}
		}
	}
	else if (type == LF_PNG_ICCP)
	{
		if (!w->have_profile && !w->seen_plte && length >= 3u + LF_PNG_LZ77_MIN)
		{
			const size_t window = length < LF_PNG_MAX_METADATA_CHUNK ? length : LF_PNG_MAX_METADATA_CHUNK;
			bool input_ended = false;
			dd_view_u8 profile = {NULL, 0};

			status = working_bytes(w, length);
			if (status != DD_OK)
			{
				return status;
			}

			status = read_icc_profile(w, lf_file_view(w->f, data_pos, window), w->color_type, &input_ended, &profile);
			if (status != DD_OK)
			{
				return status;
			}
			if (profile.len == 0 && input_ended && window < length)
			{
				status = read_icc_profile(w, lf_file_view(w->f, data_pos, length), w->color_type, NULL, &profile);
				if (status != DD_OK)
				{
					return status;
				}
			}
			if (profile.len != 0)
			{
				result->icc = profile;
				lf_scan_locate(result, LF_PART_ICC, data_pos, length, LF_PART_DEFLATE, 1);
				result->located[LF_PART_ICC].expanded = profile.len;
				w->have_profile = true;
			}
		}
	}
	else if (type == LF_PNG_EXIF)
	{
		if (!w->has_libpng_exif && length >= 4u && length <= LF_PNG_CHUNK_MAX && crc_matches(w, pos + 4, length))
		{
			const dd_view_u8 data = chunk_data(w, data_pos, length);
			if (is_tiff_header(data))
			{
				w->has_libpng_exif = true;
				w->libpng_exif = data;
				w->libpng_exif_at = chunk_part(data, data_pos, data);
			}
		}
	}
	else if (type == LF_PNG_ACTL)
	{
		result->animated = true;
		if (w->inspect && length >= 8u && crc_matches(w, pos + 4, length))
		{
			w->has_frames = true;
			w->frames = lf_file_be32(w->f, data_pos);
		}
	}
	else if (type == LF_PNG_TEXT || type == LF_PNG_ZTXT || type == LF_PNG_ITXT)
	{
		const size_t buffer = (size_t)length + (type == LF_PNG_ZTXT ? 0u : 1u);
		if (buffer <= LF_PNG_CHUNK_MAX && crc_matches(w, pos + 4, length) && is_xmp_text_chunk(w, data_pos, length))
		{
			dd_view_u8 text;
			const dd_view_u8 data = chunk_data(w, data_pos, length);
			if (libpng_text_chunk(w, type, data, &text))
			{
				w->has_libpng_xmp = true;
				w->libpng_xmp = text;
				w->libpng_xmp_at = chunk_part(data, data_pos, text);
			}
		}
	}
	return DD_OK;
}

/* Handles a chunk's metadata, for a document and for the search of the walk. */
static dd_status handle_chunk_metadata(png_walk* w, uint64_t pos, uint64_t data_pos, uint32_t length, uint32_t type)
{
	dd_status status;

	if (w->document != NULL && (type == LF_PNG_TEXT || type == LF_PNG_ZTXT || type == LF_PNG_ITXT ||
	                            type == LF_PNG_IPTC || type == LF_PNG_IPSH || type == LF_PNG_PHYS))
	{
		status = working_bytes(w, length);
		if (status != DD_OK)
		{
			return status;
		}

		if (length <= LF_PNG_MAX_METADATA_CHUNK && crc_matches(w, pos + 4, length))
		{
			/* The document takes these bytes during the call, and nothing in it reads the file, so they are borrowed
			   rather than copied. */
			const dd_view_u8 data = lf_file_view(w->f, data_pos, length);
			if (!lf_file_ok(w->f))
			{
				return w->f->failed;
			}
			if (type == LF_PNG_TEXT || type == LF_PNG_ZTXT || type == LF_PNG_ITXT)
			{
				status = document_text(w, type, data);
				if (status != DD_OK)
				{
					return status;
				}
			}
			else if (type == LF_PNG_PHYS)
			{
				if (length == 9 && data.p[8] == 1)
				{
					w->document->result->info.has_resolution = 1u;
					w->document->result->info.pixels_per_meter_x = lf_load_be32(data.p);
					w->document->result->info.pixels_per_meter_y = lf_load_be32(data.p + 4);
				}
			}
			else
			{
				emit_metadata(w, type == LF_PNG_IPTC ? LF_DOCUMENT_METADATA_IPTC : LF_DOCUMENT_METADATA_PHOTOSHOP,
				              data);
			}
		}
	}

	if (w->searching && (type == LF_PNG_EXIF || type == LF_PNG_TEXT || type == LF_PNG_ZTXT || type == LF_PNG_ITXT))
	{
		if (length > LF_PNG_MAX_METADATA_CHUNK || !crc_matches(w, pos + 4, length))
		{
			w->searching = false;
		}
		else if (type == LF_PNG_EXIF)
		{
			const dd_view_u8 data = chunk_data(w, data_pos, length);
			const dd_view_u8 exif = walk_exif_payload(data);
			if (exif.len != 0)
			{
				w->has_walk_exif = true;
				w->walk_exif = exif;
				w->walk_exif_at = chunk_part(data, data_pos, exif);
			}
		}
		else if (is_xmp_text_chunk(w, data_pos, length))
		{
			dd_view_u8 text;
			const dd_view_u8 data = chunk_data(w, data_pos, length);
			if (walk_text_chunk(w, type, data, &text))
			{
				w->has_walk_xmp = true;
				w->walk_xmp = text;
				w->walk_xmp_at = chunk_part(data, data_pos, text);
			}
		}
	}
	return DD_OK;
}

static const char* colour_type_text(uint8_t color_type)
{
	switch (color_type)
	{
	case 0: return "grey";
	case 2: return "RGB";
	case 3: return "palette";
	case 4: return "grey and alpha";
	case 6: return "RGB and alpha";
	default: return NULL;
	}
}

/* The length of a snprintf result as the buffer holds it: a result cut short by the buffer's size is the buffer's
   text. */
static size_t fitted(int n, size_t capacity)
{
	if (n < 0)
	{
		return 0;
	}
	return (size_t)n < capacity ? (size_t)n : capacity - 1;
}

/* Adds one chunk type's row: its name, its count and bytes, and the id a display keeps the row open by. */
static void add_tally_row(dd_arena* arena, lf_rows_draft* rows, dd_string name, const png_chunk_tally* tally)
{
	char value[96];
	uint8_t id[64];
	lf_string_buf b;
	lf_row_draft* row;
	int n;

	if (tally->count == 1)
	{
		n = snprintf(value, sizeof value, "%" PRIu64 " bytes", tally->bytes);
	}
	else
	{
		n = snprintf(value, sizeof value, "%" PRIu64 " chunks, %" PRIu64 " bytes", tally->count, tally->bytes);
	}

	row = lf_rows_add(arena, rows, name, lf_string_make((const uint8_t*)value, fitted(n, sizeof value)));
	if (row == NULL)
	{
		return;
	}
	row->depth = 1;

	b = lf_string_buf_make(lf_slice_u8_make(id, sizeof id));
	lf_string_buf_add(&b, (dd_string)DD_STR("png.chunk."));
	lf_string_buf_add(&b, name);
	row->id = dd_arena_string(arena, lf_string_buf_text(&b));
}

/* The inspect listing of the walk: the header's fields, the colour chunks, and each chunk type with its count and
   bytes. */
static void populate_png_structure(png_walk* w, uint64_t file_size)
{
	dd_arena* arena = w->context->scratch;
	lf_rows_draft* rows = &w->out->structure;
	const dd_string none = dd_string_make(NULL, 0);
	char text[LF_HDR_TEXT_MAX * 2 + 64];
	char colour_text[16];
	size_t i;
	const char* colour_type;

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Summary"), (dd_string)DD_STR("png.summary"), true);
	{
		const int n = snprintf(text, sizeof text, "%" PRIu64 " bytes", file_size);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("File size"),
		                      lf_string_make((const uint8_t*)text, fitted(n, sizeof text)), none, none);
	}
	{
		const int n = snprintf(text, sizeof text, "%" PRIu32 " x %" PRIu32, w->out->width, w->out->height);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Dimensions"),
		                      lf_string_make((const uint8_t*)text, fitted(n, sizeof text)), none, none);
	}
	colour_type = colour_type_text(w->color_type);
	if (colour_type == NULL)
	{
		snprintf(colour_text, sizeof colour_text, "%" PRIu8, w->color_type);
		colour_type = colour_text;
	}
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Colour type"), dd_string_cstr(colour_type), none, none);
	{
		const int n = snprintf(text, sizeof text, "%" PRIu32 " bits %s", w->out->picture.bit_depth,
		                       w->color_type == 3 ? "an index" : "a sample");
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Bit depth"),
		                      lf_string_make((const uint8_t*)text, fitted(n, sizeof text)), none, none);
	}
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Interlace"),
	                      dd_string_cstr(w->interlace == 1 ? "Adam7" : "none"), none, none);
	{
		dd_string profile;
		if (w->out->icc.len != 0)
		{
			profile = (dd_string)DD_STR("ICC");
		}
		else if (w->have_cicp)
		{
			profile = (dd_string)DD_STR("cICP (coded primaries and transfer)");
		}
		else if (w->has_srgb)
		{
			profile = (dd_string)DD_STR("sRGB");
		}
		else
		{
			profile = (dd_string)DD_STR("none");
		}
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Colour profile"), profile, none, none);
	}

	if (w->has_cicp_values)
	{
		char primaries[LF_HDR_TEXT_MAX];
		char transfer[LF_HDR_TEXT_MAX];
		size_t primaries_len = lf_colour_primaries_text(w->cicp[0],
		                                                lf_slice_u8_make((uint8_t*)primaries, sizeof primaries));
		size_t transfer_len = lf_transfer_text(w->cicp[1], lf_slice_u8_make((uint8_t*)transfer, sizeof transfer));
		int n;
		primaries_len = primaries_len < sizeof primaries ? primaries_len : sizeof primaries;
		transfer_len = transfer_len < sizeof transfer ? transfer_len : sizeof transfer;
		n = snprintf(text, sizeof text, "%.*s, %.*s, %s range", (int)primaries_len, primaries, (int)transfer_len,
		             transfer, w->cicp[3] != 0 ? "full" : "limited");
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Colour"),
		                      lf_string_make((const uint8_t*)text, fitted(n, sizeof text)), none, none);
	}
	if (w->has_light_level)
	{
		char light[LF_HDR_TEXT_MAX * 2];
		size_t n = lf_light_level_text(w->light_level[0] / 10000.0, w->light_level[1] / 10000.0,
		                               lf_slice_u8_make((uint8_t*)light, sizeof light));
		n = n < sizeof light ? n : sizeof light;
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Content light level"),
		                      lf_string_make((const uint8_t*)light, n), none, none);
	}
	if (w->has_mastering)
	{
		char low[LF_HDR_TEXT_MAX];
		char high[LF_HDR_TEXT_MAX];
		size_t low_len = lf_nits_text(w->mastering[0] / 10000.0, lf_slice_u8_make((uint8_t*)low, sizeof low));
		size_t high_len = lf_nits_text(w->mastering[1] / 10000.0, lf_slice_u8_make((uint8_t*)high, sizeof high));
		int n;
		low_len = low_len < sizeof low ? low_len : sizeof low;
		high_len = high_len < sizeof high ? high_len : sizeof high;
		n = snprintf(text, sizeof text, "%.*s to %.*s", (int)low_len, low, (int)high_len, high);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Mastering display"),
		                      lf_string_make((const uint8_t*)text, fitted(n, sizeof text)), none, none);
	}
	if (w->has_frames)
	{
		const int n = snprintf(text, sizeof text, "%" PRIu32 " frames", w->frames);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Animation"),
		                      lf_string_make((const uint8_t*)text, fitted(n, sizeof text)), none, none);
	}

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Chunks"), (dd_string)DD_STR("png.chunks"), false);
	for (i = 0; i < w->chunk_count; ++i)
	{
		const uint8_t name[4] = {(uint8_t)(w->chunks[i].type >> 24), (uint8_t)(w->chunks[i].type >> 16),
		                         (uint8_t)(w->chunks[i].type >> 8), (uint8_t)w->chunks[i].type};
		add_tally_row(arena, rows, lf_string_make(name, sizeof name), &w->chunks[i]);
	}
	if (w->other_chunks.count != 0)
	{
		add_tally_row(arena, rows, (dd_string)DD_STR("others"), &w->other_chunks);
	}
	lf_rows_finish_sections(arena, rows);
}

/* Records a chunk of the listing: its type's tally, or the others' when the listing has no room for another type. */
static void tally_chunk(png_walk* w, uint32_t type, uint32_t length)
{
	size_t i;
	png_chunk_tally* tally = NULL;

	for (i = 0; i < w->chunk_count; ++i)
	{
		if (w->chunks[i].type == type)
		{
			tally = &w->chunks[i];
			break;
		}
	}
	if (tally == NULL && w->chunk_count < LF_PNG_MAX_LISTED_TYPES)
	{
		tally = &w->chunks[w->chunk_count++];
		memset(tally, 0, sizeof *tally);
		tally->type = type;
	}
	if (tally == NULL)
	{
		tally = &w->other_chunks;
	}

	++tally->count;
	tally->bytes += length;
}

/* The walk itself, for the scan and for a document. */
static dd_status png_walk_run(lf_scan_context* context, lf_document_decode* document)
{
	lf_file* f = context->file;
	lf_scan_draft* out = context->out;
	png_walk w;
	uint64_t pos;
	const uint64_t file_size = f->size;
	uint8_t head[8];
	dd_status status;

	memset(&w, 0, sizeof w);
	w.context = context;
	w.f = f;
	w.arena = context->scratch;
	w.out = out;
	w.document = document;
	w.inspect = context->intent == LF_SCAN_INTENT_INSPECT;
	w.searching = true;

	if (file_size < sizeof png_signature)
	{
		return malformed(&w, "invalid png header");
	}
	lf_file_read(f, 0, lf_slice_u8_make(head, sizeof head));
	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	if (memcmp(head, png_signature, sizeof png_signature) != 0)
	{
		return malformed(&w, "invalid png header");
	}

	pos = sizeof png_signature;

	for (;;)
	{
		uint32_t length;
		uint32_t type;
		uint64_t data_pos;
		bool chunk_fits;

		if (document != NULL)
		{
			status = lf_document_check_cancel(document);
			if (status != DD_OK)
			{
				return status;
			}
		}

		if (file_size - pos < (w.seen_idat ? 12u : 8u))
		{
			if (!w.seen_idat)
			{
				return malformed(&w, "png ends before its image data");
			}
			break;
		}

		length = lf_file_be32(f, pos);
		type = lf_file_be32(f, pos + 4);
		data_pos = pos + 8u;
		chunk_fits = length <= file_size - data_pos && file_size - data_pos - length >= 4u;
		if (!lf_file_ok(f))
		{
			return f->failed;
		}

		if (document != NULL && (type == LF_PNG_ICCP || type == LF_PNG_EXIF || type == LF_PNG_TEXT ||
		                         type == LF_PNG_ZTXT || type == LF_PNG_ITXT))
		{
			status = working_bytes(&w, length);
			if (status != DD_OK)
			{
				return status;
			}
		}

		if (w.inspect && is_valid_type(type))
		{
			tally_chunk(&w, type, length);
		}

		if (!w.seen_idat)
		{
			status = handle_pre_idat_chunk(&w, pos, data_pos, length, type, chunk_fits);
			if (status != DD_OK)
			{
				return status;
			}
		}
		if (!lf_file_ok(f))
		{
			return f->failed;
		}

		if (file_size - pos < 12u || !chunk_fits)
		{
			break;
		}

		status = handle_chunk_metadata(&w, pos, data_pos, length, type);
		if (status != DD_OK)
		{
			return status;
		}
		if (!lf_file_ok(f))
		{
			return f->failed;
		}

		pos = data_pos + length + 4u;
		if (type == LF_PNG_IEND || (w.seen_idat && !w.searching && document == NULL && !w.inspect))
		{
			break;
		}
	}

	if (w.has_walk_exif)
	{
		out->exif = w.walk_exif;
		out->located[LF_PART_EXIF] = w.walk_exif_at;
	}
	else if (w.has_libpng_exif)
	{
		out->exif = w.libpng_exif;
		out->located[LF_PART_EXIF] = w.libpng_exif_at;
	}

	if (w.has_walk_xmp)
	{
		out->xmp = w.walk_xmp;
		out->located[LF_PART_XMP] = w.walk_xmp_at;
	}
	else if (w.has_libpng_xmp)
	{
		out->xmp = w.libpng_xmp;
		out->located[LF_PART_XMP] = w.libpng_xmp_at;
	}

	if (w.inspect)
	{
		populate_png_structure(&w, file_size);
	}

	if (document != NULL)
	{
		/* The profile is the document's ICC unless it is an sRGB-tagged RGB profile, which the document calls source
		   ICC. */
		const bool source = out->icc.len < 20 || memcmp(out->icc.p + 16, "RGB ", 4) != 0;
		size_t k;

		for (k = 0; k < 3; ++k)
		{
			dd_view_u8 bytes;
			uint32_t kind;

			if (k == 0)
			{
				bytes = out->exif;
				kind = LF_DOCUMENT_METADATA_EXIF;
			}
			else if (k == 1)
			{
				bytes = out->xmp;
				kind = LF_DOCUMENT_METADATA_XMP;
			}
			else
			{
				bytes = out->icc;
				kind = source ? LF_DOCUMENT_METADATA_SOURCE_ICC : LF_DOCUMENT_METADATA_ICC;
			}

			if (bytes.len != 0)
			{
				status = working_bytes(&w, bytes.len);
				if (status != DD_OK)
				{
					return status;
				}
				emit_metadata(&w, kind, bytes);
			}
		}
		if (document->output != NULL && document->output->metadata_complete != NULL)
		{
			document->output->metadata_complete(document->output->ctx);
		}
	}
	return DD_OK;
}

dd_status lf_scan_png(lf_scan_context* context)
{
	return png_walk_run(context, NULL);
}

dd_status lf_scan_png_for_document(lf_scan_context* context, lf_document_decode* document)
{
	return png_walk_run(context, document);
}
