// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The one reader of an ID3v2 tag's structure, which the media scan, read_packet and the MP3
// writer share: the header, the extended header, the frame walk and the plain sizes iTunes wrote, how a
// frame's data lies behind its flags, the faults that make a tag unreadable to an update, and the rule
// for which frame holds a file's XMP packet.

#include "id3_internal.h"
#include "lf_base.h"
#include "lf_file.h"
#include "media_internal.h"
#include "zlib_internal.h"

#include <string.h>

/* The resynchronised stream is read in blocks of the file's own: a block is the unit its marks count in. */
static const uint64_t id3_resync_block = (uint64_t)64 * 1024;

/* Where a block of an unsynchronised tag starts in the file, how many bytes are kept before it, and whether the byte
   before it is an 0xFF, whose zero the block would begin with. */
struct lf_id3_block_mark
{
	uint64_t at;
	uint64_t kept;
	bool after_ff;
};

/* Ends a read that failed without ending the walk: the reader's failure is set back to what it was before. */
static void absorb_failure(lf_file* f, dd_status before)
{
	if (f->failed != before)
	{
		f->failed = before;
	}
}

/* Whether the bytes begin with prefix. */
static bool bytes_begin_with(dd_view_u8 bytes, dd_string prefix)
{
	return bytes.len >= prefix.len && (prefix.len == 0 || memcmp(bytes.p, prefix.p, prefix.len) == 0);
}

/* The first failure of a file or of the resynchronised stream read through it, or DD_OK. */
static dd_status first_failure(const lf_file* f, const lf_file* source)
{
	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	return lf_file_ok(source) ? DD_OK : source->failed;
}

uint32_t lf_id3_syncsafe(const uint8_t* p)
{
	return (uint32_t)p[0] << 21 | (uint32_t)p[1] << 14 | (uint32_t)p[2] << 7 | p[3];
}

bool lf_id3_parse_header(dd_view_u8 bytes, lf_id3_header* out)
{
	if (bytes.len < LF_ID3_HEADER_SIZE || bytes.p[0] != 'I' || bytes.p[1] != 'D' || bytes.p[2] != '3')
	{
		return false;
	}

	out->version = bytes.p[3];
	out->revision = bytes.p[4];
	out->flags = bytes.p[5];
	out->size_syncsafe = ((bytes.p[6] | bytes.p[7] | bytes.p[8] | bytes.p[9]) & 0x80) == 0;
	out->size = lf_id3_syncsafe(bytes.p + 6);
	return true;
}

uint64_t lf_leading_id3_size(dd_view_u8 head)
{
	uint64_t size;

	if (head.len < 10 || head.p[0] != 'I' || head.p[1] != 'D' || head.p[2] != '3')
	{
		return 0;
	}
	if (head.p[3] < 2 || head.p[3] > 4 || ((head.p[6] | head.p[7] | head.p[8] | head.p[9]) & 0x80))
	{
		return 0;
	}

	size = lf_id3_syncsafe(head.p + 6);
	return 10 + size + (head.p[3] == 4 && (head.p[5] & 0x10) ? 10 : 0);
}

bool lf_id3_frames_begin(lf_file* f, const lf_id3_header* header, uint64_t begin, uint64_t end, uint64_t* out)
{
	dd_view_u8 field;
	uint64_t length;

	if (!lf_id3_extended(header))
	{
		*out = begin;
		return true;
	}
	if (end < begin || end - begin < 4)
	{
		return false;
	}

	/* ID3v2.3 counts the extended header's size without its own four bytes; ID3v2.4 with them, syncsafe. */
	field = lf_file_view(f, begin, 4);
	if (!lf_file_ok(f))
	{
		return false;
	}

	length = header->version == 3 ? (uint64_t)lf_load_be32(field.p) + 4 : lf_id3_syncsafe(field.p);
	if (length < 4 || length > end - begin)
	{
		return false;
	}

	*out = begin + length;
	return true;
}

void lf_id3_walker_init(lf_id3_frame_walker* walker, lf_file* file, uint32_t version, uint64_t begin, uint64_t end,
                        lf_id3_sizes sizes)
{
	walker->file = file;
	walker->version = version;
	walker->position = begin;
	walker->end = end;
	walker->sizes = sizes;
	walker->overran = false;
	walker->stray = false;
}

bool lf_id3_walker_next(lf_id3_frame_walker* walker, lf_id3_frame* out)
{
	const size_t header = walker->version == 2 ? 6 : 10;
	dd_view_u8 h;
	uint64_t size;
	size_t i;

	if (walker->position > walker->end || walker->end - walker->position < header)
	{
		return false;
	}

	h = lf_file_view(walker->file, walker->position, header);
	if (!lf_file_ok(walker->file))
	{
		return false;
	}
	if (h.p[0] == 0)
	{
		return false;
	}

	memset(out, 0, sizeof *out);
	out->id_length = walker->version == 2 ? 3 : 4;

	for (i = 0; i < out->id_length; ++i)
	{
		const uint8_t c = h.p[i];

		if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
		{
			walker->stray = true;
			return false;
		}

		out->id[i] = (char)c;
	}

	if (walker->version == 2)
	{
		size = (uint64_t)h.p[3] << 16 | (uint64_t)h.p[4] << 8 | h.p[5];
	}
	else if (walker->version == 3 || walker->sizes == LF_ID3_SIZES_PLAIN ||
	         ((h.p[4] | h.p[5] | h.p[6] | h.p[7]) & 0x80))
	{
		size = lf_load_be32(h.p + 4);
	}
	else
	{
		size = lf_id3_syncsafe(h.p + 4);
	}

	out->size = size;
	if (size > walker->end - walker->position - header)
	{
		walker->overran = true;
		return false;
	}

	if (walker->version != 2)
	{
		out->flags = (uint16_t)(h.p[8] << 8 | h.p[9]);
	}
	out->offset = walker->position;
	out->header_size = header;
	walker->position += header + size;
	return true;
}

bool lf_id3_walks_with_plain_sizes(lf_file* f, uint64_t offset, const lf_id3_header* tag)
{
	const dd_status before = f->failed;
	const uint64_t end = offset + lf_id3_end(tag) < f->size ? offset + lf_id3_end(tag) : f->size;
	uint64_t first = 0;
	lf_id3_frame_walker frames;
	lf_id3_frame frame;

	/* A read that fails here makes the walk answer false, with the reader's failure set back so the file reads on. */
	if (!lf_id3_frames_begin(f, tag, offset + LF_ID3_HEADER_SIZE, end, &first))
	{
		absorb_failure(f, before);
		return false;
	}

	lf_id3_walker_init(&frames, f, tag->version, first, end, LF_ID3_SIZES_PLAIN);
	while (lf_id3_walker_next(&frames, &frame))
	{
		/* The walk only counts the frames. */
	}

	if (!lf_file_ok(f))
	{
		absorb_failure(f, before);
		return false;
	}

	return !frames.overran && !frames.stray;
}

bool lf_id3_retry_with_plain_sizes(lf_file* f, uint64_t offset, const lf_id3_header* tag, bool standard_walk_damaged)
{
	return standard_walk_damaged && tag->version == 4 && lf_id3_walks_with_plain_sizes(f, offset, tag);
}

const char* lf_id3_fault(const lf_id3_header* tag, uint64_t offset, uint64_t file_size)
{
	if (!lf_id3_known_version(tag))
	{
		return "the ID3 tag's version is not one libfiles writes";
	}
	if (!tag->size_syncsafe)
	{
		return "the ID3 tag's size is damaged";
	}
	if (lf_id3_compressed(tag))
	{
		return "a compressed ID3v2.2 tag cannot be updated";
	}
	if (offset > file_size || lf_id3_total(tag) > file_size - offset)
	{
		return "the ID3 tag runs past the end of the file";
	}
	return NULL;
}

/* The unsynchronised bytes' size, counted when the reader was made. */
static uint64_t id3_resync_size(void* ctx)
{
	return ((const lf_id3_resynchronised*)ctx)->size;
}

/* Reads from the unsynchronised bytes: the block the offset lies in is found by its mark, and the bytes are read
   through the file's window, block by block, until dst is full or the tag ends. DD_IO when the file fails under it. */
static dd_status id3_resync_read(void* ctx, uint64_t offset, dd_slice_u8 dst, size_t* got)
{
	lf_id3_resynchronised* s = (lf_id3_resynchronised*)ctx;
	size_t lo = 0;
	size_t hi = s->mark_count;
	size_t mark_index;
	uint64_t skip;
	bool after_ff;
	uint64_t at;
	size_t copied = 0;

	*got = 0;
	if (offset >= s->size || dst.len == 0)
	{
		return DD_OK;
	}

	/* The first mark whose kept count exceeds offset: the mark before it is the last that starts at or before the
	   offset. */
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (s->marks[mid].kept > offset)
		{
			hi = mid;
		}
		else
		{
			lo = mid + 1;
		}
	}

	mark_index = lo - 1;
	skip = offset - s->marks[mark_index].kept;
	after_ff = s->marks[mark_index].after_ff;

	for (at = s->marks[mark_index].at; at < s->end && copied < dst.len; at += id3_resync_block)
	{
		const uint64_t chunk = s->end - at < id3_resync_block ? s->end - at : id3_resync_block;
		const dd_view_u8 bytes = lf_file_view(s->file, at, (size_t)chunk);
		size_t k;

		for (k = 0; k < bytes.len; ++k)
		{
			const uint8_t b = bytes.p[k];
			const bool kept = !after_ff || b != 0;

			after_ff = b == 0xFF;
			if (!kept)
			{
				continue;
			}

			if (skip > 0)
			{
				--skip;
				continue;
			}

			dst.p[copied++] = b;
			if (copied == dst.len)
			{
				break;
			}
		}
	}

	*got = copied;
	return lf_file_ok(s->file) ? DD_OK : DD_IO;
}

bool lf_id3_resynchronised_init(lf_id3_resynchronised* s, lf_file* file, uint64_t begin, uint64_t end, dd_arena* arena)
{
	uint64_t count = 0;
	uint64_t at;
	uint64_t size = 0;
	bool after_ff = false;
	size_t i;
	struct lf_id3_block_mark* marks;

	s->reader.ctx = s;
	s->reader.size = id3_resync_size;
	s->reader.read_at = id3_resync_read;
	s->file = file;
	s->end = end;
	s->size = 0;
	s->marks = NULL;
	s->mark_count = 0;

	/* One mark for each block of the tag, which is known before the bytes are read. */
	if (end > begin)
	{
		count = (end - begin + id3_resync_block - 1) / id3_resync_block;
	}
	marks = (struct lf_id3_block_mark*)dd_arena_array(arena, (size_t)count, sizeof *marks,
	                                                  _Alignof(struct lf_id3_block_mark));
	if (marks == NULL && count != 0)
	{
		return false;
	}
	s->marks = marks;
	s->mark_count = (size_t)count;

	/* One pass counts what the bytes come to, marking where each block of them starts. */
	for (i = 0, at = begin; at < end; at += id3_resync_block, ++i)
	{
		const uint64_t chunk = end - at < id3_resync_block ? end - at : id3_resync_block;
		const dd_view_u8 bytes = lf_file_view(file, at, (size_t)chunk);
		size_t k;

		marks[i].at = at;
		marks[i].kept = size;
		marks[i].after_ff = after_ff;

		if (!lf_file_ok(file))
		{
			return false;
		}

		for (k = 0; k < bytes.len; ++k)
		{
			const uint8_t b = bytes.p[k];
			if (!after_ff || b != 0)
			{
				++size;
			}
			after_ff = b == 0xFF;
		}
	}

	s->size = size;
	return true;
}

size_t lf_id3_resynchronise(dd_slice_u8 bytes)
{
	size_t kept = 0;
	bool after_ff = false;
	size_t i;

	for (i = 0; i < bytes.len; ++i)
	{
		const uint8_t b = bytes.p[i];
		if (!after_ff || b != 0)
		{
			bytes.p[kept++] = b;
		}
		after_ff = b == 0xFF;
	}

	return kept;
}

lf_id3_frame_layout lf_id3_layout_of(const lf_id3_header* tag, const lf_id3_frame* f)
{
	lf_id3_frame_layout l;
	const uint8_t format = (uint8_t)f->flags;

	memset(&l, 0, sizeof l);

	if (tag->version == 3)
	{
		/* The decompressed size, the encryption method and the group, in the order of their flags. */
		l.compressed = (format & 0x80) != 0;
		l.encrypted = (format & 0x40) != 0;
		l.prefix = (l.compressed ? 4u : 0u) + (l.encrypted ? 1u : 0u) + ((format & 0x20) ? 1u : 0u);
	}
	else if (tag->version == 4)
	{
		/* The group, the encryption method and the data length, which compression requires. */
		l.compressed = (format & 0x08) != 0;
		l.encrypted = (format & 0x04) != 0;
		l.unsynchronised = (format & 0x02) != 0 || lf_id3_unsynchronised(tag);
		l.prefix = ((format & 0x40) ? 1u : 0u) + (l.encrypted ? 1u : 0u) + ((format & 0x01) || l.compressed ? 4u : 0u);
	}

	return l;
}

bool lf_id3_frame_data(lf_file* source, const lf_id3_frame* f, const lf_id3_frame_layout* l, size_t max_size,
                       dd_arena* arena, dd_view_u8* out)
{
	size_t length;
	dd_slice_u8 bytes;
	dd_view_u8 data;

	if (l->encrypted || f->size > max_size)
	{
		return false;
	}

	length = (size_t)f->size;
	bytes = dd_arena_bytes(arena, length);
	if (length != 0 && bytes.p == NULL)
	{
		return false;
	}

	lf_file_read(source, lf_id3_frame_body(f), bytes);
	if (!lf_file_ok(source))
	{
		return false;
	}

	if (l->unsynchronised)
	{
		length = lf_id3_resynchronise(lf_slice_u8_make(bytes.p, length));
	}
	if (length < l->prefix)
	{
		return false;
	}

	data = lf_view_u8_from(lf_view_u8_make(bytes.p, length), (size_t)l->prefix);
	if (!l->compressed)
	{
		*out = data;
		return true;
	}

	return lf_zlib_inflate(data, arena, max_size, out);
}

bool lf_id3_owned_payload(dd_view_u8 data, dd_string owner, dd_view_u8* out)
{
	if (data.len <= owner.len || !bytes_begin_with(data, owner) || data.p[owner.len] != 0)
	{
		return false;
	}
	*out = lf_view_u8_from(data, owner.len + 1);
	return true;
}

bool lf_id3_xmp_payload(dd_view_u8 data, dd_view_u8* out)
{
	dd_view_u8 packet;

	if (!lf_id3_owned_payload(data, dd_string_cstr("XMP"), &packet))
	{
		return false;
	}

	while (packet.len != 0 && packet.p[packet.len - 1] == 0)
	{
		packet.len -= 1;
	}
	*out = packet;
	return true;
}

bool lf_is_id3_private_frame(const char* id, size_t id_length)
{
	/* PRV is the MP3 writer's name for a packet frame in ID3v2.2, which defined none. */
	const dd_string name = dd_string_make((const uint8_t*)id, id_length);
	return dd_string_eq(name, dd_string_cstr("PRIV")) || dd_string_eq(name, dd_string_cstr("PRV"));
}

/* Walks the frames of a tag in [first, stop), taking the first XMP packet found, and records the walk's faults. A walk
   that reaches the frame limit stops, counting no fault. */
static void walk_packet(lf_file* source, const lf_id3_header* tag, uint64_t first, uint64_t stop, lf_id3_sizes sizes,
                        dd_arena* arena, bool* has_packet, dd_view_u8* packet, bool* overran, bool* stray)
{
	lf_id3_frame_walker frames;
	lf_id3_frame frame;
	dd_arena temp;
	dd_allocator temp_alloc;
	size_t count = 0;

	/* Each frame's body is read into temp and given back after the frame; only the XMP payload is kept, copied into
	   arena. */
	lf_temp_arena_init(&temp, arena, &temp_alloc, 0);
	lf_id3_walker_init(&frames, source, tag->version, first, stop, sizes);
	while (lf_id3_walker_next(&frames, &frame))
	{
		if (!*has_packet && frame.size != 0 && lf_is_id3_private_frame(frame.id, frame.id_length))
		{
			const lf_id3_frame_layout l = lf_id3_layout_of(tag, &frame);
			const dd_arena_mark mark = dd_arena_save(&temp);
			dd_view_u8 data = {NULL, 0};
			dd_view_u8 payload = {NULL, 0};

			if (lf_id3_frame_data(source, &frame, &l, LF_ID3_MAX_FRAME, &temp, &data) &&
			    lf_id3_xmp_payload(data, &payload))
			{
				const dd_slice_u8 kept = dd_arena_bytes(arena, payload.len);

				if (payload.len == 0 || kept.p != NULL)
				{
					if (payload.len != 0)
					{
						memcpy(kept.p, payload.p, payload.len);
					}
					*packet = lf_view_u8_make(kept.p, payload.len);
					*has_packet = true;
				}
			}

			lf_media_restore(&temp, mark);
		}

		if (++count == LF_ID3_MAX_FRAMES)
		{
			lf_media_free_temp(arena, &temp);
			*overran = false;
			*stray = false;
			return;
		}
	}

	lf_media_free_temp(arena, &temp);
	*overran = frames.overran;
	*stray = frames.stray;
}

dd_status lf_id3_packet(lf_file* f, uint64_t offset, dd_arena* arena, lf_id3_packet_reading* out)
{
	lf_id3_header tag;
	dd_view_u8 bytes;
	uint64_t end;
	uint64_t begin;
	uint64_t stop;
	lf_file* source = f;
	lf_id3_resynchronised whole;
	lf_file resynchronised;
	uint64_t first = 0;
	bool has_packet = false;
	dd_view_u8 packet = {NULL, 0};
	bool overran = false;
	bool stray = false;

	out->readable = true;
	out->packet.p = NULL;
	out->packet.len = 0;

	if (!lf_file_contains(f, offset, LF_ID3_HEADER_SIZE))
	{
		return DD_OK;
	}

	bytes = lf_file_view(f, offset, LF_ID3_HEADER_SIZE);
	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	if (!lf_id3_parse_header(bytes, &tag))
	{
		return DD_OK;
	}

	if (lf_id3_fault(&tag, offset, f->size) != NULL)
	{
		out->readable = false;
		return DD_OK;
	}

	end = offset + lf_id3_end(&tag);
	begin = offset + LF_ID3_HEADER_SIZE;
	stop = end;

	if (lf_id3_unsynchronised(&tag) && tag.version < 4)
	{
		if (!lf_id3_resynchronised_init(&whole, f, begin, end, arena))
		{
			return lf_file_ok(f) ? DD_LIMIT : f->failed;
		}

		lf_file_init_reader(&resynchronised, &whole.reader, arena, LF_FILE_BLOCK_SIZE);
		source = &resynchronised;
		begin = 0;
		stop = whole.size;
	}

	if (!lf_id3_frames_begin(source, &tag, begin, stop, &first))
	{
		if (first_failure(f, source) != DD_OK)
		{
			return first_failure(f, source);
		}
		out->readable = false;
		return DD_OK;
	}

	walk_packet(source, &tag, first, stop, LF_ID3_SIZES_STANDARD, arena, &has_packet, &packet, &overran, &stray);

	if (source == f && lf_id3_retry_with_plain_sizes(f, offset, &tag, overran || stray))
	{
		has_packet = false;
		packet.p = NULL;
		packet.len = 0;
		walk_packet(source, &tag, first, stop, LF_ID3_SIZES_PLAIN, arena, &has_packet, &packet, &overran, &stray);
	}

	if (first_failure(f, source) != DD_OK)
	{
		return first_failure(f, source);
	}

	if (overran)
	{
		out->readable = false;
		return DD_OK;
	}

	if (has_packet)
	{
		out->packet = packet;
	}
	return DD_OK;
}
