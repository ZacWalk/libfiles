// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The GIF and BMP scanners. GIF's logical screen gives the dimensions, and its block chain
// is walked for the "XMP DataXMP" application extension and for a second image, which makes it an
// animation. BMP has only its info header to read.

#include "scan_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	LF_GIF_HEADER_LEN = 6,
	LF_GIF_APP_ID_LEN = 11,
	LF_GIF_IMAGE_DESCRIPTOR_LEN = 9
};

/* A GIF XMP extension stores the packet raw, followed by a 258-byte magic trailer that begins
   0x01 0xFF. The search for that trailer is bounded so a packet without one cannot walk the
   whole file a byte at a time. */
enum
{
	LF_GIF_MAX_XMP_BYTES = (UINT64_C(8) * 1024 * 1024)
};

enum
{
	LF_GIF_IMAGE_DESCRIPTOR = 0x2C,
	LF_GIF_EXTENSION = 0x21
};

enum
{
	LF_BMP_FILE_HEADER_LEN = 14u,
	LF_BMP_INFO_HEADER_LEN = 40u
};

static const char lf_gif_xmp_id[LF_GIF_APP_ID_LEN + 1] = "XMP DataXMP";
static const char lf_xmp_end_tag[] = "</x:xmpmeta>";

/* The offset of needle in text, or SIZE_MAX when it is not there. */
static size_t find_bytes(dd_view_u8 text, const char* needle, size_t needle_len)
{
	size_t i;
	if (needle_len > text.len)
	{
		return SIZE_MAX;
	}
	for (i = 0; i + needle_len <= text.len; ++i)
	{
		if (memcmp(text.p + i, needle, needle_len) == 0)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

/* Walks the GIF block chain looking for the XMP extension, and for a second image, which makes the GIF an animation.
   Every read is guarded against the end of the file, so a read that fails is the stream's own failure, which ends the
   walk. */
static void scan_gif_blocks(lf_scan_context* context, uint64_t offset)
{
	lf_file* f = context->file;
	lf_scan_draft* out = context->out;
	const uint64_t size = f->size;
	uint32_t images = 0;

	while (offset + 1 < size)
	{
		uint8_t block_type;
		if (!lf_file_ok(f))
		{
			return;
		}

		block_type = lf_file_u8(f, offset);
		offset += 1;

		if (block_type == LF_GIF_IMAGE_DESCRIPTOR)
		{
			uint8_t fields;
			uint8_t sub_block_size;

			if (offset + LF_GIF_IMAGE_DESCRIPTOR_LEN > size)
			{
				break;
			}

			/* A decode gives the first image alone, whether the rest are frames or tiles of one picture. */
			if (++images > 1)
			{
				out->animated = true;
			}

			/* Left, top, width and height, two bytes each, then the packed fields. */
			fields = lf_file_u8(f, offset + 8);
			offset += LF_GIF_IMAGE_DESCRIPTOR_LEN;

			/* Skip the local colour table. */
			if (fields & 0x80)
			{
				offset += ((uint64_t)1 << ((fields & 0x07) + 1)) * 3u;
			}

			/* The LZW minimum code size. */
			offset += 1;

			if (offset >= size)
			{
				break;
			}

			sub_block_size = lf_file_u8(f, offset);
			offset += 1;

			/* Strictly less than: the loop reads at offset after advancing, so the last
			   sub-block must leave the following size byte inside the file. */
			while (sub_block_size != 0 && offset + sub_block_size < size)
			{
				offset += sub_block_size;
				sub_block_size = lf_file_u8(f, offset);
				offset += 1;
			}
		}
		else if (block_type == LF_GIF_EXTENSION)
		{
			uint8_t label;
			uint8_t sub_block_size;

			if (offset + 2u > size)
			{
				break;
			}

			label = lf_file_u8(f, offset);
			sub_block_size = lf_file_u8(f, offset + 1);

			offset += 2;

			if (label == 0xFF && sub_block_size == LF_GIF_APP_ID_LEN && offset + LF_GIF_APP_ID_LEN < size)
			{
				const dd_view_u8 id = lf_file_view(f, offset, LF_GIF_APP_ID_LEN);
				if (!lf_file_ok(f))
				{
					return;
				}

				if (memcmp(id.p, lf_gif_xmp_id, LF_GIF_APP_ID_LEN) == 0)
				{
					uint8_t first_byte;

					offset += LF_GIF_APP_ID_LEN;
					first_byte = lf_file_u8(f, offset);
					if (!lf_file_ok(f))
					{
						return;
					}

					if (first_byte == '<')
					{
						const uint64_t start = offset;
						const uint64_t search_end = size < start + LF_GIF_MAX_XMP_BYTES ? size
						                                                                : start + LF_GIF_MAX_XMP_BYTES;

						while (offset < search_end && lf_file_ok(f) && lf_file_u8(f, offset) != 0xff)
						{
							offset += 1;
						}
						if (!lf_file_ok(f))
						{
							return;
						}

						if (offset < search_end)
						{
							const dd_view_u8 packet = lf_file_copy(f, start, (size_t)(offset - start - 1),
							                                       context->scratch);
							size_t xmp_size;
							size_t pos;
							if (!lf_file_ok(f))
							{
								return;
							}

							/* Trim anything after the closing tag. find() cannot report a partial match,
							   so a payload shorter than the tag keeps its full length. */
							pos = find_bytes(packet, lf_xmp_end_tag, sizeof lf_xmp_end_tag - 1);
							xmp_size = pos == SIZE_MAX ? packet.len : pos + (sizeof lf_xmp_end_tag - 1);

							out->xmp = lf_view_u8_sub(packet, 0, xmp_size);
							lf_scan_locate_stored(out, LF_PART_XMP, start, xmp_size);
						}

						/* The packet and its magic trailer read as a chain of sub-blocks that ends where the
						   extension does - which is how a GIF reader steps over them - from its first byte. */
						offset = start + 1;
						sub_block_size = first_byte;
					}
					else
					{
						uint8_t* joined = NULL;
						size_t joined_len = 0;

						sub_block_size = first_byte;
						offset += 1;

						/* The packet may be split over several sub-blocks, so they are joined. Each is set in the
						   packet as it is read, so a read that fails part-way leaves the packet as far as it got. */
						out->xmp.p = NULL;
						out->xmp.len = 0;

						while (sub_block_size != 0 && offset + sub_block_size < size)
						{
							dd_view_u8 block;
							size_t grown;

							/* A packet past the ceiling is dropped rather than cut short: half an XMP
							   packet parses to nothing. */
							if (joined_len + sub_block_size > LF_GIF_MAX_XMP_BYTES)
							{
								joined_len = 0;
								break;
							}

							block = lf_file_view(f, offset, sub_block_size);
							if (!lf_file_ok(f))
							{
								return;
							}
							if (!dd_add_size(joined_len, sub_block_size, &grown))
							{
								return;
							}

							joined = (uint8_t*)dd_arena_grow(context->scratch, joined, joined_len, grown, 1);
							if (joined == NULL)
							{
								return;
							}
							memcpy(joined + joined_len, block.p, sub_block_size);
							joined_len = grown;
							out->xmp.p = joined;
							out->xmp.len = joined_len;

							offset += sub_block_size;
							sub_block_size = lf_file_u8(f, offset);
							offset += 1;
						}

						out->xmp.p = joined;
						out->xmp.len = joined_len;
					}
				}
			}

			/* What is left of the extension is stepped over - all of one the scan does not read, the rest of an
			   XMP packet's chain - so the walk goes on to the frames after it. */
			while (sub_block_size != 0 && offset + sub_block_size < size)
			{
				offset += sub_block_size;
				sub_block_size = lf_file_u8(f, offset);
				offset += 1;
			}
		}
		else
		{
			/* The trailer, or a block that is not GIF. */
			break;
		}
	}
}

dd_status lf_scan_gif(lf_scan_context* context)
{
	lf_file* f = context->file;
	lf_scan_draft* out = context->out;
	uint8_t head[11];
	uint8_t fields;
	uint32_t table_size;
	uint64_t offset;
	lf_optional_mark mark;

	lf_file_read(f, 0, lf_slice_u8_make(head, sizeof head));
	if (!lf_file_ok(f))
	{
		return f->failed;
	}

	if (memcmp(head, "GIF87a", LF_GIF_HEADER_LEN) != 0 && memcmp(head, "GIF89a", LF_GIF_HEADER_LEN) != 0)
	{
		out->error_text = (dd_string)DD_STR("no gif header");
		return DD_MALFORMED;
	}

	out->width = lf_load_le16(head + 6);
	out->height = lf_load_le16(head + 8);
	out->pixel_format = (dd_string)DD_STR("pal8");

	/* The logical screen descriptor: width, height, packed fields, background colour and aspect
	   ratio, then the global colour table if the packed fields declare one. */
	fields = head[10];
	table_size = (fields & 0x80) ? (1u << ((fields & 0x07) + 1)) * 3u : 0u;
	offset = LF_GIF_HEADER_LEN + 7u + table_size;

	/* An index into the global table has its size's bits; frames with tables of their own may differ. */
	out->picture.chroma = LF_CHROMA_FORMAT_RGB;
	out->picture.palette = 1;
	if (fields & 0x80)
	{
		out->picture.bit_depth = (uint32_t)((fields & 0x07) + 1);
	}

	/* The XMP is optional; the dimensions are not, and they are already read. A failed read or a refused allocation
	   ends the walk where it fails: what the walk found stands, and the scan reports its dimensions. The walk reads
	   nothing after it, so its failures are set back here. */
	mark = lf_optional_begin(f, context->scratch);
	scan_gif_blocks(context, offset);
	(void)lf_optional_discard(f, context->scratch, mark);

	/* A truncated or corrupt GIF must not read as a successful 0x0 image. */
	out->success = out->width != 0 && out->height != 0;
	return DD_OK;
}

/* The magnitude of a signed 32-bit field, in 64 bits, where INT32_MIN's fits. */
static int64_t signed_magnitude(const uint32_t field)
{
	const int64_t value = (int32_t)field;
	return value < 0 ? -value : value;
}

dd_status lf_scan_bmp(lf_scan_context* context)
{
	lf_file* f = context->file;
	lf_scan_draft* out = context->out;
	uint8_t info[LF_BMP_INFO_HEADER_LEN];
	uint32_t header_size;
	int64_t width;
	int64_t height;
	uint16_t bit_count;
	char name[32];
	int named;

	/* The signature guarantees only "BM", so the file must be long enough for the info header. */
	if (f->size < LF_BMP_FILE_HEADER_LEN + LF_BMP_INFO_HEADER_LEN)
	{
		return DD_OK;
	}

	lf_file_read(f, LF_BMP_FILE_HEADER_LEN, lf_slice_u8_make(info, sizeof info));
	if (!lf_file_ok(f))
	{
		return f->failed;
	}

	header_size = lf_load_le32(info);

	/* The dimensions are signed, and a negative height means a top-down bitmap. The magnitude is
	   taken in 64 bits: the magnitude of INT32_MIN does not fit 32. */
	width = signed_magnitude(lf_load_le32(info + 4));
	height = signed_magnitude(lf_load_le32(info + 8));
	bit_count = lf_load_le16(info + 14);

	if (header_size < LF_BMP_INFO_HEADER_LEN || width <= 0 || height <= 0 || width > LF_MAX_IMAGE_DIMENSION ||
	    height > LF_MAX_IMAGE_DIMENSION)
	{
		return DD_OK;
	}

	out->width = (uint32_t)width;
	out->height = (uint32_t)height;

	named = snprintf(name, sizeof name, "RGB%" PRIu16, bit_count);
	if (named <= 0)
	{
		return DD_MALFORMED;
	}
	out->pixel_format = dd_arena_string(context->scratch, lf_string_make((const uint8_t*)name, (size_t)named));
	if (out->pixel_format.p == NULL)
	{
		return DD_LIMIT;
	}

	/* A pixel of up to 8 bits is a palette index; one of 16 packs 5 or 6 bits a sample, as its masks say. */
	if (bit_count >= 1 && bit_count <= 8)
	{
		out->picture.chroma = LF_CHROMA_FORMAT_RGB;
		out->picture.bit_depth = bit_count;
		out->picture.alpha = 0;
		out->picture.palette = 1;
	}
	else if (bit_count == 24 || bit_count == 32)
	{
		out->picture.chroma = LF_CHROMA_FORMAT_RGB;
		out->picture.bit_depth = 8;
	}
	else if (bit_count == 16)
	{
		out->picture.chroma = LF_CHROMA_FORMAT_RGB;
	}

	out->success = true;
	return DD_OK;
}
