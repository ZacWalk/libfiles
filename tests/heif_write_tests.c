// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Writing a HEIF's metadata - its packet item and the EXIF item it holds - in files built box by box in each
// layout the writer meets: a packet item gained and then patched, an EXIF and packet patched where they lie and read
// whole however a patch is interrupted, items' data kept wherever an update moves it, a new item's id past every id the
// file gives, an orientation kept in the image's turn, and an image sequence's chunk offsets moved with its media.
// Needs no codec: what libheif reads of an updated file is in heif_write_libheif.c.

#include "lf_base.h"
#include "lf_test_support.h"
#include "lf_update_support.h"

#include "libfiles/exif.h"
#include "libfiles/identify.h"
#include "libfiles/properties.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <string.h>

enum
{
	ITEMS_CAP = 16,
	CHUNKS_CAP = 8
};

static const uint8_t sequence_samples[8] = {0xA1, 0xA2, 0xA3, 0xA4, 0xB1, 0xB2, 0xB3, 0xB4};

/* ---- Items, read by the test's own reader ---------------------------------------------------------------- */

/* Each item's data, by id, as the last meta box's item locations give it: a reader of the test's own, so that where the
   writer says data lies is checked by more than the parser it shares with the scan. */
typedef struct item_data
{
	uint32_t id;
	dd_view_u8 data;
} item_data;

typedef struct item_list
{
	item_data p[ITEMS_CAP];
	size_t len;
	bool readable;
} item_list;

typedef struct iloc_reader
{
	dd_view_u8 file;
	size_t pos;
} iloc_reader;

static uint64_t iloc_read(iloc_reader* r, uint64_t n)
{
	uint64_t v = 0;
	uint64_t i;

	for (i = 0; i < n && r->pos < r->file.len; ++i)
	{
		v = v << 8 | r->file.p[r->pos];
		r->pos += 1;
	}
	return v;
}

static void items_of(dd_view_u8 file, item_list* out)
{
	lfu_box_list top;
	lfu_box_list children;
	const lfu_box* meta;
	const lfu_box* iloc;
	const lfu_box* idat_box;
	iloc_reader r;
	uint64_t version;
	uint64_t sizes;
	uint64_t index_size;
	uint64_t count;
	uint64_t i;
	size_t idat = 0;

	memset(out, 0, sizeof *out);
	lfu_boxes_between(file, 0, file.len, &top);
	meta = lfu_last_box(&top, "meta");
	if (meta == NULL)
	{
		return;
	}
	lfu_boxes_between(file, meta->offset + meta->header + 4, meta->offset + meta->size, &children);
	idat_box = lfu_first_box(&children, "idat");
	iloc = lfu_first_box(&children, "iloc");
	if (idat_box != NULL)
	{
		idat = idat_box->offset + idat_box->header;
	}
	if (iloc == NULL)
	{
		return;
	}

	r.file = file;
	r.pos = iloc->offset + iloc->header;
	version = iloc_read(&r, 1);
	(void)iloc_read(&r, 3);
	sizes = iloc_read(&r, 2);
	index_size = version >= 1 ? (sizes & 15u) : 0;
	count = iloc_read(&r, version < 2 ? 2u : 4u);
	out->readable = true;
	for (i = 0; i < count; ++i)
	{
		const uint32_t id = (uint32_t)iloc_read(&r, version < 2 ? 2u : 4u);
		const uint64_t method = version >= 1 ? (iloc_read(&r, 2) & 15u) : 0;
		uint64_t base;
		uint64_t extents;
		uint64_t e;
		lft_buf data = lft_builder();

		(void)iloc_read(&r, 2);
		base = iloc_read(&r, sizes >> 4 & 15u);
		extents = iloc_read(&r, 2);
		for (e = 0; e < extents; ++e)
		{
			uint64_t offset;
			uint64_t length;
			uint64_t at;

			(void)iloc_read(&r, index_size);
			offset = iloc_read(&r, sizes >> 12 & 15u);
			length = iloc_read(&r, sizes >> 8 & 15u);
			at = (method == 1 ? idat : 0) + base + offset;
			if (at > file.len || length > file.len - at)
			{
				out->readable = false;
				out->len = 0;
				return;
			}
			lft_put(&data, dd_view_u8_make(file.p + at, (size_t)length));
		}
		if (out->len < ITEMS_CAP)
		{
			out->p[out->len].id = id;
			out->p[out->len].data = lft_buf_view(&data);
			out->len += 1;
		}
	}
}

static bool item_with(const item_list* items, uint32_t id, dd_view_u8* data)
{
	size_t i;

	for (i = 0; i < items->len; ++i)
	{
		if (items->p[i].id == id)
		{
			*data = items->p[i].data;
			return true;
		}
	}
	return false;
}

/* Whether both files hold the item, its data the same. */
static bool same_item(const item_list* a, const item_list* b, uint32_t id)
{
	dd_view_u8 x;
	dd_view_u8 y;

	return item_with(a, id, &x) && item_with(b, id, &y) && lft_same(x, y);
}

/* ---- Files to update
   ---------------------------------------------------------------------------------------------- */

static void add_cdsc(lft_heif_spec* s, uint32_t from, uint32_t to)
{
	(void)lft_heif_add_reference(s, "cdsc", from, 1, to);
}

/* An image, its EXIF and a packet, each attached to the image. */
static void photo(lft_heif_spec* s)
{
	lft_simple_heic(s, 0, NULL);
	(void)lft_heif_add_item(s, lft_exif_item(2, 1));
	(void)lft_heif_add_item(s, lft_mime_item(3, "application/rdf+xml", "<x:xmpmeta xmlns:x='adobe:ns:meta/'/>"));
	add_cdsc(s, 2, 1);
	add_cdsc(s, 3, 1);
}

/* A packet serialized compact, with 2048 bytes of padding, as text. */
static const char* padded_packet(const lf_xmp_meta* meta)
{
	lf_xmp_serialize_options options;

	memset(&options, 0, sizeof options);
	options.use_compact_format = true;
	options.padding = 2048;
	return lfu_cstr(lft_serialized(meta, &options));
}

/* ---- Packets and EXIF
   --------------------------------------------------------------------------------------------- */

static void heif_gains_a_packet_item_attached_to_its_primary_image_as_libheif_adds_one_and_is_patched_after(dd_test* t)
{
	lft_heif_spec s;
	dd_view_u8 original;
	lfu_written first;
	lfu_written second;
	item_list before;
	item_list after;
	dd_view_u8 packet_item = dd_view_u8_make(NULL, 0);
	lf_metadata_update u;
	const lf_packet_result* packet;
	lft_views states;
	size_t i;

	DD_EXPECT(t, lf_can_update(LF_FILE_FORMAT_HEIF));
	lft_begin(t);
	lft_simple_heic(&s, 0, NULL);
	original = lft_make_heif(&s);
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_HEIF, (uint64_t)lf_detect_file_format(original));

	u = lfu_rating_update(t, 3);
	first = lfu_update(t, original, &u);
	lfu_planned_cleanly(t, &first);
	DD_EXPECT(t, !lf_write_plan_patchable(&first.plan));
	DD_EXPECT(t, lfu_scans_whole(t, first.file));
	DD_EXPECT_EQ_I64(t, 3, lfu_rating_of(t, first.file, NULL));
	DD_EXPECT_STR(t, "ftyp,meta,mdat", lfu_types_of(first.file));

	/* The image's data is as it was, and the packet item, the next id, holds the packet whole. */
	items_of(original, &before);
	items_of(first.file, &after);
	DD_EXPECT_EQ_U64(t, before.len + 1, after.len);
	DD_EXPECT(t, same_item(&before, &after, 1));
	DD_EXPECT(t, item_with(&after, 2, &packet_item) && lft_contains(packet_item, lft_str("Rating")));
	packet = lft_read_packet(t, first.file);
	DD_EXPECT(t, packet != NULL && packet->readable != 0 &&
	                 lft_same(dd_string_bytes(lft_block_text(&packet->block, packet->packet)), packet_item));

	/* The packet was given room, so the next edit is a patch, and an interrupted patch reads whole. */
	u = lfu_rating_update(t, 5);
	second = lfu_update(t, first.file, &u);
	DD_EXPECT(t, lf_write_plan_in_place(&second.plan));
	DD_EXPECT_EQ_U64(t, first.file.len, second.file.len);
	DD_EXPECT_EQ_I64(t, 5, lfu_rating_of(t, second.file, NULL));

	states = lft_patch_states(t, first.file, &second.plan);
	DD_EXPECT(t, states.len >= 2);
	DD_EXPECT(t, states.len != 0 && lft_same(states.p[states.len - 1], second.file));
	for (i = 0; i < states.len; ++i)
	{
		const int32_t rating = lfu_rating_of(t, states.p[i], NULL);

		DD_EXPECT(t, lfu_scans_whole(t, states.p[i]));
		DD_EXPECT(t, rating == 3 || rating == 5);
	}
	lft_end(t);
}

static void heifs_exif_and_packet_that_fit_are_patched_where_they_lie_each_old_or_new_when_interrupted(dd_test* t)
{
	lft_heif_spec s;
	lf_metadata_update first_edit;
	lf_metadata_update second_edit;
	lfu_written first;
	lfu_written second;
	lft_views states;
	size_t i;

	lft_begin(t);
	lft_simple_heic(&s, 0, NULL);
	(void)lft_heif_add_item(&s, lft_exif_item(2, 1));
	add_cdsc(&s, 2, 1);

	first_edit = lfu_rating_update(t, 1);
	first_edit.legacy.has_rating = true;
	first_edit.legacy.rating = 1;
	first = lfu_update(t, lft_make_heif(&s), &first_edit);
	lfu_planned_cleanly(t, &first);
	DD_EXPECT_EQ_I64(t, 1, lfu_rating_of(t, first.file, NULL));
	DD_EXPECT_EQ_I64(t, 1, lfu_exif_rating(t, first.file, NULL));

	second_edit = lfu_rating_update(t, 5);
	second_edit.legacy.has_rating = true;
	second_edit.legacy.rating = 5;
	second = lfu_update(t, first.file, &second_edit);
	DD_EXPECT(t, lf_write_plan_in_place(&second.plan));
	DD_EXPECT_EQ_I64(t, 5, lfu_rating_of(t, second.file, NULL));
	DD_EXPECT_EQ_I64(t, 5, lfu_exif_rating(t, second.file, NULL));

	states = lft_patch_states(t, first.file, &second.plan);
	DD_EXPECT(t, states.len >= 4);
	for (i = 0; i < states.len; ++i)
	{
		const int32_t packet = lfu_rating_of(t, states.p[i], NULL);
		const int32_t exif = lfu_exif_rating(t, states.p[i], NULL);

		DD_EXPECT(t, lfu_scans_whole(t, states.p[i]));
		DD_EXPECT(t, packet == 1 || packet == 5);
		DD_EXPECT(t, exif == 1 || exif == 5);
	}
	lft_end(t);
}

static void heif_metadata_update_keeps_another_item_that_shares_its_idat_bytes(dd_test* t)
{
	lft_heif_spec s;
	lft_heif_item* item;
	const char* packet;
	dd_view_u8 original;
	dd_view_u8 shared_packet = dd_view_u8_make(NULL, 0);
	dd_view_u8 shared_copy = dd_view_u8_make(NULL, 0);
	item_list before;
	item_list after;
	lf_metadata_update u;
	lfu_written edited;

	lft_begin(t);
	lft_simple_heic(&s, 0, NULL);
	packet = padded_packet(lfu_rated(t, 1, dd_string_make(NULL, 0)));
	item = lft_heif_add_item(&s, lft_mime_item(2, "application/rdf+xml", packet));
	item->in_idat = true;
	add_cdsc(&s, 2, 1);
	/* Another item whose location is the packet's own bytes in the idat. */
	item = lft_heif_add_item(&s, lft_mime_item(3, "application/octet-stream", packet));
	item->in_idat = true;
	item->has_idat_offset = true;
	item->idat_offset = 0;

	original = lft_make_heif(&s);
	items_of(original, &before);
	DD_EXPECT(t, item_with(&before, 2, &shared_packet) && item_with(&before, 3, &shared_copy) &&
	                 lft_same(shared_packet, shared_copy));
	u = lfu_rating_update(t, 5);
	edited = lfu_update(t, original, &u);
	lfu_planned_cleanly(t, &edited);
	DD_EXPECT(t, !lf_write_plan_in_place(&edited.plan));
	DD_EXPECT_EQ_I64(t, 5, lfu_rating_of(t, edited.file, NULL));
	items_of(edited.file, &after);
	DD_EXPECT(t, same_item(&before, &after, 3));
	lft_end(t);
}

static void heif_reads_back_the_edits_it_keeps_outside_the_packet_and_keeps_its_orientation_in_its_images_turn(
	dd_test* t)
{
	lft_heif_spec s;
	dd_view_u8 with_exif;
	lf_metadata_update turned_edit;
	lfu_written edited;

	lft_begin(t);
	/* Nothing but the packet in a HEIF without EXIF; it does not gain one. */
	lft_simple_heic(&s, 0, NULL);
	lft_check_round_trip(t, "heif", lft_make_heif(&s), 0);

	/* One that holds EXIF keeps what a JPEG XL's EXIF keeps. The orientation is the image's rotation and mirror, which
	   libheif turns the picture by, and the EXIF's is made the one they come to. */
	lft_simple_heic(&s, 0, NULL);
	(void)lft_heif_add_item(&s, lft_exif_item(2, 3));
	add_cdsc(&s, 2, 1);
	with_exif = lft_make_heif(&s);
	lft_check_round_trip(t, "heif with exif", with_exif,
	                     LFT_FIELD_COMMENT | LFT_FIELD_COPYRIGHT | LFT_FIELD_CREATORS | LFT_FIELD_DESCRIPTION |
	                         LFT_FIELD_DIGITIZED | LFT_FIELD_KEYWORDS | LFT_FIELD_LOCATION | LFT_FIELD_ORIENTATION |
	                         LFT_FIELD_RATING | LFT_FIELD_TAKEN | LFT_FIELD_TITLE | LFT_FIELD_YEAR);

	memset(&turned_edit, 0, sizeof turned_edit);
	turned_edit.legacy.has_orientation = true;
	turned_edit.legacy.orientation = 6;
	turned_edit.legacy.has_rating = true;
	turned_edit.legacy.rating = 2;
	edited = lfu_update(t, with_exif, &turned_edit);
	lfu_planned_cleanly(t, &edited);
	DD_EXPECT_EQ_I64(t, 6, lfu_exif_orientation(t, edited.file, NULL));
	DD_EXPECT_EQ_I64(t, 2, lfu_exif_rating(t, edited.file, NULL));
	DD_EXPECT(t, lfu_scan_says(t, edited.file, LF_SCAN_CONTAINER_TRANSFORM));
	lft_end(t);
}

/* ---- Layouts ---------------------------------------------------------------------------------------------------- */

/* A layout an update must keep every item's data in: its name, how the file is laid out, and the boxes it has after. */
typedef struct layout_case
{
	const char* name;
	lft_heif_spec spec;
	const char* types;
} layout_case;

enum
{
	LAYOUTS = 10
};

static void layouts(layout_case* cases)
{
	size_t i;

	for (i = 0; i < LAYOUTS; ++i)
	{
		photo(&cases[i].spec);
		cases[i].types = "ftyp,meta,mdat";
	}
	cases[0].name = "locations with bases";
	cases[1].name = "version 0 from the start of the file";
	cases[1].spec.iloc_version = 0;
	cases[1].spec.iloc_bases = false;
	cases[2].name = "version 2";
	cases[2].spec.iloc_version = 2;
	cases[3].name = "mdat first";
	cases[3].spec.mdat_first = true;
	cases[3].types = "ftyp,mdat,meta";
	cases[4].name = "mdat to the end";
	cases[4].spec.mdat_to_end = true;
	cases[5].name = "64-bit meta size";
	cases[5].spec.large_meta_header = true;
	cases[6].name = "free boxes";
	cases[6].spec.before_meta = lft_iso_box("free", lft_zeros(16));
	cases[6].spec.meta_boxes[0] = lft_iso_box("free", lft_zeros(4));
	cases[6].spec.meta_box_count = 1;
	cases[6].types = "ftyp,free,meta,mdat";
	cases[7].name = "items in pieces";
	cases[7].spec.items[0].extents = 3;
	cases[7].spec.items[2].extents = 2;
	cases[8].name = "a packet in idat";
	cases[8].spec.items[2].in_idat = true;
	/* A motion photo's video stays the last thing in the file, where its directory says it is. */
	cases[9].name = "a video after";
	cases[9].spec.after_mdat = lft_iso_box("mpvd", lft_fill(100, 0x22));
	cases[9].types = "ftyp,meta,mdat,mpvd";
}

/* The edit every layout is given: a packet past the room any had, a rating and a longer description. */
static lf_metadata_update layout_edit(dd_test* t, int32_t rating, bool describe)
{
	lf_metadata_update u = lfu_packet_update(lfu_rated(t, rating, dd_string_of_bytes(lft_fill(3000, 'T'))));

	u.legacy.has_rating = true;
	u.legacy.rating = rating;
	if (describe)
	{
		u.legacy.has_description = true;
		u.legacy.description = dd_string_cstr("A description long enough to grow the EXIF block");
	}
	return u;
}

static void expect_layout_kept(dd_test* t, const layout_case* c)
{
	const dd_view_u8 original = lft_make_heif(&c->spec);
	const lf_metadata_update edit = layout_edit(t, 4, true);
	const lf_metadata_update again = layout_edit(t, 2, false);
	lfu_written edited;
	lfu_written patched;
	item_list before;
	item_list after;
	dd_view_u8 packet_item = dd_view_u8_make(NULL, 0);
	bool kept = true;

	kept = DD_EXPECT_STR(t, "", lft_scan_fault(t, original)) && kept;
	edited = lfu_update(t, original, &edit);
	kept = lfu_planned_cleanly(t, &edited) && kept;
	kept = DD_EXPECT_STR(t, "", lft_scan_fault(t, edited.file)) && kept;
	kept = DD_EXPECT_STR(t, c->types, lfu_types_of(edited.file)) && kept;
	kept = DD_EXPECT_EQ_I64(t, 4, lfu_rating_of(t, edited.file, NULL)) && kept;
	kept = DD_EXPECT_EQ_I64(t, 4, lfu_exif_rating(t, edited.file, NULL)) && kept;
	kept = DD_EXPECT_STR(t, "A description long enough to grow the EXIF block",
	                     lfu_exif_description(t, edited.file, NULL)) &&
	       kept;

	items_of(original, &before);
	items_of(edited.file, &after);
	kept = DD_EXPECT_EQ_U64(t, before.len, after.len) && kept;
	kept = DD_EXPECT(t, same_item(&before, &after, 1)) && kept;
	kept = DD_EXPECT(t, item_with(&after, 3, &packet_item) &&
	                        lft_same(packet_item, lfu_packet_of(t, edited.file, NULL))) &&
	       kept;
	if (c->spec.after_mdat.len != 0)
	{
		kept = DD_EXPECT(t, edited.file.len >= c->spec.after_mdat.len &&
		                        lft_same(lft_from(edited.file, edited.file.len - c->spec.after_mdat.len),
		                                 c->spec.after_mdat)) &&
		       kept;
	}

	/* And again, now that the packet has room and the EXIF its fields: a patch. */
	patched = lfu_update(t, edited.file, &again);
	kept = DD_EXPECT(t, lf_write_plan_in_place(&patched.plan)) && kept;
	kept = DD_EXPECT_EQ_I64(t, 2, lfu_rating_of(t, patched.file, NULL)) && kept;
	if (!kept)
	{
		dd_test_note(t, c->name);
	}
}

static void heifs_items_keep_their_data_in_every_layout_wherever_an_update_moves_it(dd_test* t)
{
	layout_case* cases;
	lft_heif_spec no_mdat;
	lf_metadata_update edit;
	dd_view_u8 original;
	lfu_written edited;
	item_list before;
	item_list after;
	size_t i;

	lft_begin(t);
	/* The layouts' specs, in the test's arena: on the stack they would make this frame larger than dd's docs/c.md
	   allows. */
	cases = (layout_case*)dd_arena_array(lft_arena(), LAYOUTS, sizeof *cases, _Alignof(layout_case));
	if (!DD_EXPECT(t, cases != NULL))
	{
		lft_end(t);
		return;
	}
	layouts(cases);
	for (i = 0; i < LAYOUTS; ++i)
	{
		expect_layout_kept(t, &cases[i]);
	}

	/* A file whose items are all in idat is given an mdat after its meta box. */
	photo(&no_mdat);
	for (i = 0; i < no_mdat.item_count; ++i)
	{
		no_mdat.items[i].in_idat = true;
	}
	original = lft_make_heif(&no_mdat);
	original = lft_cut(original, original.len - 8);
	DD_EXPECT_STR(t, "ftyp,meta", lfu_types_of(original));
	DD_EXPECT_STR(t, "", lft_scan_fault(t, original));

	edit = layout_edit(t, 4, true);
	edited = lfu_update(t, original, &edit);
	lfu_planned_cleanly(t, &edited);
	DD_EXPECT_STR(t, "ftyp,meta,mdat", lfu_types_of(edited.file));
	DD_EXPECT_EQ_I64(t, 4, lfu_rating_of(t, edited.file, NULL));
	items_of(original, &before);
	items_of(edited.file, &after);
	DD_EXPECT(t, same_item(&before, &after, 1));
	lft_end(t);
}

static void heifs_new_packet_item_takes_an_id_after_every_id_its_items_references_and_groups_give(dd_test* t)
{
	lft_heif_spec s;
	lf_metadata_update u;
	lfu_written edited;
	item_list items;
	dd_view_u8 data;

	lft_begin(t);
	lft_simple_heic(&s, 0, NULL);
	(void)lft_heif_add_item(&s, lft_exif_item(7, 1));
	add_cdsc(&s, 7, 1);
	s.meta_boxes[0] = lft_iso_box("grpl",
	                              lft_iso_full_box("altr", 0, 0, lft_cat(3, lft_be32(40), lft_be32(1), lft_be32(1))));
	s.meta_box_count = 1;

	u = lfu_rating_update(t, 2);
	edited = lfu_update(t, lft_make_heif(&s), &u);
	lfu_planned_cleanly(t, &edited);
	items_of(edited.file, &items);
	DD_EXPECT(t, item_with(&items, 41, &data));
	DD_EXPECT_EQ_I64(t, 2, lfu_rating_of(t, edited.file, NULL));
	lft_end(t);
}

/* ---- Image sequences -------------------------------------------------------------------------------------------- */

/* A movie box whose one track's sample table puts its chunks at these offsets, in four-byte fields or eight. */
static dd_view_u8 movie_with_chunks(const uint64_t* offsets, size_t n, bool wide)
{
	lft_buf table = lft_builder();
	dd_view_u8 stbl;
	dd_view_u8 mdia;
	dd_view_u8 trak;
	size_t i;

	lft_put_be32(&table, (uint32_t)n);
	for (i = 0; i < n; ++i)
	{
		if (wide)
		{
			lft_put_be32(&table, (uint32_t)(offsets[i] >> 32));
		}
		lft_put_be32(&table, (uint32_t)offsets[i]);
	}
	stbl = lft_iso_box("stbl", lft_iso_full_box(wide ? "co64" : "stco", 0, 0, lft_buf_view(&table)));
	mdia = lft_iso_box("mdia", lft_cat(2, lft_iso_full_box("mdhd", 0, 0, lft_zeros(20)), lft_iso_box("minf", stbl)));
	trak = lft_iso_box("trak", lft_cat(2, lft_iso_full_box("tkhd", 0, 0, lft_zeros(80)), mdia));
	return lft_iso_box("moov", lft_cat(2, lft_iso_box("mvhd", lft_zeros(100)), trak));
}

/* The chunk offsets of a file's first track, as its movie box gives them: how many, at most CHUNKS_CAP written. */
static size_t chunk_offsets(dd_view_u8 file, uint64_t* out)
{
	static const char* const path[4] = {"trak", "mdia", "minf", "stbl"};
	lfu_box_list boxes;
	lfu_box at;
	const lfu_box* found;
	size_t n = 0;
	size_t i;

	lfu_boxes_between(file, 0, file.len, &boxes);
	found = lfu_last_box(&boxes, "moov");
	for (i = 0; i < 4 && found != NULL; ++i)
	{
		at = *found;
		lfu_boxes_between(file, at.offset + at.header, at.offset + at.size, &boxes);
		found = lfu_first_box(&boxes, path[i]);
	}
	if (found == NULL)
	{
		return 0;
	}
	at = *found;
	lfu_boxes_between(file, at.offset + at.header, at.offset + at.size, &boxes);
	for (i = 0; i < boxes.len; ++i)
	{
		const lfu_box* table = &boxes.p[i];
		const bool wide = strcmp(table->type, "co64") == 0;
		const uint8_t* p = file.p + table->offset + table->header;
		uint32_t count;
		uint32_t k;

		if (!wide && strcmp(table->type, "stco") != 0)
		{
			continue;
		}
		count = lf_load_be32(p + 4);
		for (k = 0; k < count && n < CHUNKS_CAP; ++k)
		{
			const uint8_t* entry = p + 8 + (size_t)k * (wide ? 8 : 4);

			out[n] = wide ? (uint64_t)lf_load_be32(entry) << 32 | lf_load_be32(entry + 4) : lf_load_be32(entry);
			n += 1;
		}
	}
	return n;
}

static size_t find(dd_view_u8 hay, dd_view_u8 needle)
{
	size_t i;

	for (i = 0; needle.len != 0 && i + needle.len <= hay.len; ++i)
	{
		if (memcmp(hay.p + i, needle.p, needle.len) == 0)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static void heif_holding_an_image_sequence_moves_its_tracks_chunk_offsets_with_the_media_they_locate(dd_test* t)
{
	static const uint64_t none[3] = {0, 0, 0};
	lft_heif_spec s;
	lf_metadata_update u;
	lfu_written refused;
	lfu_written fits;
	dd_view_u8 samples;
	int k;

	lft_begin(t);
	samples = lft_bytes(sequence_samples, sizeof sequence_samples);
	/* A track whose chunks lie in an mdat of its own after the movie box, and one inside an item's data in the mdat the
	   update puts its packet at the start of; each offset in four bytes, then in eight. */
	for (k = 0; k < 2; ++k)
	{
		const bool wide = k == 1;
		dd_view_u8 still;
		dd_view_u8 sequence;
		uint64_t in_items;
		uint64_t own;
		uint64_t offsets[3];
		uint64_t before[CHUNKS_CAP];
		uint64_t after[CHUNKS_CAP];
		size_t before_count;
		size_t after_count;
		size_t i;
		lfu_written edited;

		lft_simple_heic(&s, 0, NULL);
		(void)lft_heif_add_item(&s, lft_mime_item(2, "application/octet-stream", "QRSTUVWX"));
		still = lft_make_heif(&s);
		in_items = find(still, lft_str("QRSTUVWX"));
		own = still.len + movie_with_chunks(none, 3, wide).len + 8;
		offsets[0] = own;
		offsets[1] = own + 4;
		offsets[2] = in_items;
		s.after_mdat = lft_cat(2, movie_with_chunks(offsets, 3, wide), lft_iso_box("mdat", samples));
		sequence = lft_make_heif(&s);
		DD_EXPECT_STR(t, "", lft_scan_fault(t, sequence));
		DD_EXPECT(t, lfu_scan_says(t, sequence, LF_SCAN_ANIMATED));
		DD_EXPECT(t, !lfu_scan_says(t, still, LF_SCAN_ANIMATED));

		u = lfu_rating_update(t, 2);
		edited = lfu_update(t, sequence, &u);
		lfu_planned_cleanly(t, &edited);
		DD_EXPECT_EQ_I64(t, 2, lfu_rating_of(t, edited.file, NULL));

		before_count = chunk_offsets(sequence, before);
		after_count = chunk_offsets(edited.file, after);
		DD_EXPECT_EQ_U64(t, 3, before_count);
		DD_EXPECT_EQ_U64(t, before_count, after_count);
		for (i = 0; i < before_count && i < after_count; ++i)
		{
			DD_EXPECT(t, after[i] > before[i]);
			DD_EXPECT(t, after[i] + 4 <= edited.file.len && before[i] + 4 <= sequence.len &&
			                 memcmp(sequence.p + (size_t)before[i], edited.file.p + (size_t)after[i], 4) == 0);
		}
	}

	/* A fragmented one keeps its offsets in boxes an update does not read, and is refused a rewrite. */
	lft_simple_heic(&s, 0, NULL);
	s.after_mdat = lft_cat(3, movie_with_chunks(NULL, 0, false),
	                       lft_iso_box("moof",
	                                   lft_cat(2, lft_iso_full_box("mfhd", 0, 0, lft_zeros(4)),
	                                           lft_iso_box("traf", lft_iso_full_box("tfhd", 0, 0, lft_zeros(4))))),
	                       lft_iso_box("mdat", samples));
	u = lfu_rating_update(t, 2);
	refused = lfu_update(t, lft_make_heif(&s), &u);
	DD_EXPECT(t, !lf_write_plan_ok(&refused.plan));
	DD_EXPECT(t, strstr(refused.plan.error.text, "fragmented") != NULL);

	/* A packet that fits moves nothing, so it is patched. */
	lft_simple_heic(&s, 0, NULL);
	s.after_mdat = movie_with_chunks(NULL, 0, false);
	(void)lft_heif_add_item(&s, lft_mime_item(2, "application/rdf+xml",
	                                          padded_packet(lfu_rated(t, 1, dd_string_make(NULL, 0)))));
	add_cdsc(&s, 2, 1);
	u = lfu_rating_update(t, 5);
	fits = lfu_update(t, lft_make_heif(&s), &u);
	DD_EXPECT(t, lf_write_plan_in_place(&fits.plan));
	DD_EXPECT_EQ_I64(t, 5, lfu_rating_of(t, fits.file, NULL));
	lft_end(t);
}

static const dd_test_case heif_write_cases[] = {
	{"heif_gains_a_packet_item_attached_to_its_primary_image_as_libheif_adds_one_and_is_patched_after",
     heif_gains_a_packet_item_attached_to_its_primary_image_as_libheif_adds_one_and_is_patched_after},
	{"heifs_exif_and_packet_that_fit_are_patched_where_they_lie_each_old_or_new_when_interrupted",
     heifs_exif_and_packet_that_fit_are_patched_where_they_lie_each_old_or_new_when_interrupted},
	{"heif_metadata_update_keeps_another_item_that_shares_its_idat_bytes",
     heif_metadata_update_keeps_another_item_that_shares_its_idat_bytes},
	{"heif_reads_back_the_edits_it_keeps_outside_the_packet_and_keeps_its_orientation_in_its_images_turn",
     heif_reads_back_the_edits_it_keeps_outside_the_packet_and_keeps_its_orientation_in_its_images_turn},
	{"heifs_items_keep_their_data_in_every_layout_wherever_an_update_moves_it",
     heifs_items_keep_their_data_in_every_layout_wherever_an_update_moves_it},
	{"heifs_new_packet_item_takes_an_id_after_every_id_its_items_references_and_groups_give",
     heifs_new_packet_item_takes_an_id_after_every_id_its_items_references_and_groups_give},
	{"heif_holding_an_image_sequence_moves_its_tracks_chunk_offsets_with_the_media_they_locate",
     heif_holding_an_image_sequence_moves_its_tracks_chunk_offsets_with_the_media_they_locate},
};

const dd_test_suite lf_heif_write_suite = {"heif_write", heif_write_cases,
                                           sizeof heif_write_cases / sizeof heif_write_cases[0]};
