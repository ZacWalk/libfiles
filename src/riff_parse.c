// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The RIFF chunk walker and the layout of a WAV's or AVI's forms, read by the scans and the writers alike: the
// 64-bit sizes of RF64 and BW64, the chunks in a range, the children of each form, and the packet chunk read_packet
// takes. The rules are riff_internal.h's.

#include "riff_internal.h"

#include <string.h>

static uint64_t riff_min_u64(uint64_t a, uint64_t b)
{
	return a < b ? a : b;
}

static dd_status riff_status(const lf_file* f)
{
	return lf_file_ok(f) ? DD_OK : f->failed;
}

static void riff_fault(lf_riff_layout* out, const char* why)
{
	if (out->fault == NULL)
	{
		out->fault = why;
	}
}

bool lf_riff_read_ds64(lf_file* f, uint64_t pos, dd_arena* arena, lf_riff_sizes_64* out)
{
	uint32_t size;
	uint64_t room;
	uint64_t stated;
	uint64_t count;
	size_t i;

	memset(out, 0, sizeof *out);
	if (!lf_file_contains(f, pos, 8) || lf_file_le32(f, pos) != LF_RIFF_DS64_ID)
	{
		return false;
	}

	size = lf_file_le32(f, pos + 4);
	if (size < 24 || !lf_file_contains(f, pos + 8, 24))
	{
		return false;
	}

	out->riff = riff_min_u64(lf_file_le64(f, pos + 8), LF_RIFF_MAX_SIZE_64);
	out->data = riff_min_u64(lf_file_le64(f, pos + 16), LF_RIFF_MAX_SIZE_64);
	out->samples = lf_file_le64(f, pos + 24);

	if (size >= 28 && lf_file_contains(f, pos + 32, 4))
	{
		/* At most 64 entries, and no more than the bytes the ds64 chunk and the file hold. */
		stated = lf_file_le32(f, pos + 32);
		room = (riff_min_u64(size, f->size - pos - 8) - 28) / 12;
		count = riff_min_u64(riff_min_u64(stated, room), 64);
		if (count != 0)
		{
			out->table = (lf_riff_size_entry*)dd_arena_array(arena, (size_t)count, sizeof *out->table,
			                                                 _Alignof(lf_riff_size_entry));
			if (out->table == NULL)
			{
				lf_file_fail(f, DD_LIMIT);
				return false;
			}
			out->table_count = (size_t)count;
			for (i = 0; i < out->table_count; ++i)
			{
				const uint64_t at = pos + 36 + (uint64_t)i * 12;
				out->table[i].id = lf_file_le32(f, at);
				out->table[i].size = riff_min_u64(lf_file_le64(f, at + 4), LF_RIFF_MAX_SIZE_64);
			}
		}
	}

	return true;
}

uint64_t lf_riff_chunk_size(uint32_t id, uint32_t size, const lf_riff_sizes_64* sizes)
{
	size_t i;
	if (sizes == NULL || size != LF_RIFF_SIZE_IN_DS64)
	{
		return size;
	}
	if (id == LF_RIFF_DATA_ID)
	{
		return sizes->data;
	}

	for (i = 0; i < sizes->table_count; ++i)
	{
		if (sizes->table[i].id == id)
		{
			return sizes->table[i].size;
		}
	}

	return size;
}

lf_riff_walk_end lf_riff_for_each_chunk(lf_file* f, uint64_t pos, uint64_t end, const lf_riff_sizes_64* sizes,
                                        lf_riff_chunk_visitor visit, void* ctx)
{
	end = riff_min_u64(end, f->size);

	while (end > pos && end - pos >= 8)
	{
		lf_riff_chunk c;
		bool whole;

		memset(&c, 0, sizeof c);
		c.start = pos;
		c.id = lf_file_le32(f, pos);
		c.size = lf_riff_chunk_size(c.id, lf_file_le32(f, pos + 4), sizes);
		if ((c.id == LF_RIFF_LIST_ID || c.id == LF_RIFF_RIFF_ID) && c.size >= 4 && end - pos >= 12)
		{
			c.type = lf_file_le32(f, pos + 8);
		}
		if (!lf_file_ok(f))
		{
			return LF_RIFF_WALK_STOPPED;
		}

		whole = lf_riff_fits(&c, end);
		if (!visit(ctx, &c))
		{
			return LF_RIFF_WALK_STOPPED;
		}
		if (!whole)
		{
			return LF_RIFF_WALK_CUT;
		}
		pos = lf_riff_chunk_end(&c);
	}

	return LF_RIFF_WALK_WHOLE;
}

/* One form's children, collected as the walk reads them, and passed on to the layout's visitor. */
typedef struct riff_form_build
{
	dd_arena* arena;
	lf_riff_layout_visitor visit;
	void* ctx;
	size_t index;
	uint64_t end;
	lf_riff_chunk* children;
	size_t count;
	size_t cap;
	bool failed;
} riff_form_build;

static bool riff_form_child(void* ctx, const lf_riff_chunk* c)
{
	riff_form_build* b = (riff_form_build*)ctx;
	lf_riff_chunk* slot = (lf_riff_chunk*)lf_draft_push(b->arena, (void**)&b->children, &b->count, &b->cap,
	                                                    sizeof *b->children, _Alignof(lf_riff_chunk));
	if (slot == NULL)
	{
		b->failed = true;
		return false;
	}
	*slot = *c;
	return b->visit(b->ctx, b->index, c, b->end);
}

dd_status lf_riff_walk_layout(lf_file* f, dd_arena* arena, lf_riff_layout_visitor visit, void* ctx, lf_riff_layout* out)
{
	const uint64_t size = f->size;
	size_t form_cap = 0;
	uint64_t pos = 0;

	memset(out, 0, sizeof *out);

	while (pos <= size && size - pos >= 12)
	{
		lf_riff_form form;
		riff_form_build build;
		lf_riff_form* slot;
		const lf_riff_sizes_64* sizes;
		uint64_t form_size;
		bool cut;
		lf_riff_walk_end ended;

		memset(&form, 0, sizeof form);
		form.header.start = pos;
		form.header.id = lf_file_le32(f, pos);
		form.header.type = lf_file_le32(f, pos + 8);
		form_size = lf_file_le32(f, pos + 4);
		if (!lf_file_ok(f))
		{
			return f->failed;
		}

		if (out->form_count == 0)
		{
			if (form.header.id == LF_RIFF_RF64_ID || form.header.id == LF_RIFF_BW64_ID)
			{
				/* The writer keeps to 32-bit sizes. */
				riff_fault(out, "the file is not a RIFF file");
				out->has_sizes = lf_riff_read_ds64(f, pos + 12, arena, &out->sizes);
				if (out->has_sizes && form_size == LF_RIFF_SIZE_IN_DS64)
				{
					form_size = out->sizes.riff;
				}
			}
			else if (form.header.id != LF_RIFF_RIFF_ID)
			{
				break;
			}

			if (form.header.type != LF_RIFF_WAVE_TYPE && form.header.type != LF_RIFF_AVI_TYPE)
			{
				riff_fault(out, "the RIFF file is neither WAV nor AVI");
				return riff_status(f);
			}

			out->avi = form.header.type == LF_RIFF_AVI_TYPE;
		}
		else if (form.header.id != LF_RIFF_RIFF_ID || !out->avi || form.header.type != LF_RIFF_AVIX_TYPE)
		{
			break;
		}

		if (!lf_file_ok(f))
		{
			return f->failed;
		}

		form.header.size = form_size;
		form.end = lf_riff_form_data_end(&form);
		cut = form_size < 4 || form_size > size - pos - 8;

		if (cut)
		{
			riff_fault(out, "a RIFF form runs past the end of the file");
			form.end = size;
		}

		sizes = out->form_count == 0 && out->has_sizes ? &out->sizes : NULL;
		memset(&build, 0, sizeof build);
		build.arena = arena;
		build.visit = visit;
		build.ctx = ctx;
		build.index = out->form_count;
		build.end = form.end;
		ended = lf_riff_for_each_chunk(f, pos + 12, form.end, sizes, riff_form_child, &build);

		if (!lf_file_ok(f))
		{
			return f->failed;
		}
		if (build.failed)
		{
			return DD_LIMIT;
		}
		if (ended == LF_RIFF_WALK_CUT)
		{
			riff_fault(out, "a RIFF chunk runs past the end of its form");
		}

		form.children = build.children;
		form.child_count = build.count;
		slot = (lf_riff_form*)lf_draft_push(arena, (void**)&out->forms, &out->form_count, &form_cap, sizeof *out->forms,
		                                    _Alignof(lf_riff_form));
		if (slot == NULL)
		{
			return DD_LIMIT;
		}
		*slot = form;

		if (cut || ended != LF_RIFF_WALK_WHOLE)
		{
			break;
		}
		pos = form.end + (form_size & 1);
	}

	if (out->form_count == 0)
	{
		riff_fault(out, "the file is not a RIFF file");
		return riff_status(f);
	}

	{
		size_t i;
		for (i = 0; i < out->forms[0].child_count; ++i)
		{
			const lf_riff_chunk* c = &out->forms[0].children[i];
			if (c->id == LF_RIFF_LIST_ID && c->type == LF_RIFF_MOVI_TYPE)
			{
				out->movi_end = lf_riff_chunk_end(c);
				break;
			}
		}
	}

	if (out->avi && out->movi_end == 0)
	{
		riff_fault(out, "the AVI has no movie data");
	}
	return riff_status(f);
}

static bool riff_accept(void* ctx, size_t form_index, const lf_riff_chunk* chunk, uint64_t form_end)
{
	(void)ctx;
	(void)form_index;
	(void)chunk;
	(void)form_end;
	return true;
}

dd_status lf_riff_read_layout(lf_file* f, dd_arena* arena, lf_riff_layout* out)
{
	const dd_status status = lf_riff_walk_layout(f, arena, riff_accept, NULL, out);
	if (status != DD_OK)
	{
		return status;
	}
	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	return out->fault != NULL ? DD_MALFORMED : DD_OK;
}

/* The children a range holds, as the writer takes them: the ones that lie whole before end. */
typedef struct riff_children_build
{
	dd_arena* arena;
	uint64_t end;
	lf_riff_chunk* items;
	size_t count;
	size_t cap;
	bool failed;
} riff_children_build;

static bool riff_collect_child(void* ctx, const lf_riff_chunk* c)
{
	riff_children_build* b = (riff_children_build*)ctx;
	if (lf_riff_fits(c, b->end))
	{
		lf_riff_chunk* slot = (lf_riff_chunk*)lf_draft_push(b->arena, (void**)&b->items, &b->count, &b->cap,
		                                                    sizeof *b->items, _Alignof(lf_riff_chunk));
		if (slot == NULL)
		{
			b->failed = true;
			return false;
		}
		*slot = *c;
	}
	return true;
}

bool lf_riff_parse_children(lf_file* f, uint64_t pos, uint64_t end, dd_arena* arena, lf_riff_chunk** out, size_t* count)
{
	riff_children_build b;
	lf_riff_walk_end ended;

	*out = NULL;
	*count = 0;
	memset(&b, 0, sizeof b);
	b.arena = arena;
	b.end = riff_min_u64(end, f->size);

	ended = lf_riff_for_each_chunk(f, pos, b.end, NULL, riff_collect_child, &b);
	if (b.failed)
	{
		lf_file_fail(f, DD_LIMIT);
	}
	if (!lf_file_ok(f) || ended == LF_RIFF_WALK_CUT)
	{
		return false;
	}

	*out = b.items;
	*count = b.count;
	return true;
}

const lf_riff_chunk* lf_riff_current_packet(const lf_riff_layout* layout)
{
	const lf_riff_chunk* last = NULL;
	size_t i;
	size_t j;

	if (layout->form_count == 0)
	{
		return NULL;
	}

	for (i = 0; i < layout->forms[0].child_count; ++i)
	{
		const lf_riff_chunk* c = &layout->forms[0].children[i];
		if (c->id != LF_RIFF_PMX_ID)
		{
			continue;
		}
		if (layout->avi && c->start >= layout->movi_end)
		{
			return c;
		}
		last = c;
	}

	if (layout->avi)
	{
		for (i = 1; i < layout->form_count; ++i)
		{
			for (j = 0; j < layout->forms[i].child_count; ++j)
			{
				const lf_riff_chunk* c = &layout->forms[i].children[j];
				if (c->id == LF_RIFF_PMX_ID)
				{
					last = c;
				}
			}
		}
	}

	return last;
}

dd_view_u8 lf_riff_read_current_packet(lf_file* f, const lf_riff_layout* layout, dd_arena* arena)
{
	dd_view_u8 empty = {NULL, 0};
	dd_view_u8 packet;
	const lf_riff_chunk* c = lf_riff_current_packet(layout);
	size_t len;

	if (c == NULL)
	{
		return empty;
	}
	if (c->size > SIZE_MAX)
	{
		lf_file_fail(f, DD_LIMIT);
		return empty;
	}

	packet = lf_file_copy(f, lf_riff_chunk_payload(c), (size_t)c->size, arena);
	if (!lf_file_ok(f))
	{
		return empty;
	}

	/* The NULs that may end the chunk are not part of the packet. */
	len = packet.len;
	while (len != 0 && packet.p[len - 1] == 0)
	{
		--len;
	}
	return lf_view_u8_sub(packet, 0, len);
}
