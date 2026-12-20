// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Properties: each block's values - EXIF, IPTC and XMP - reconciled by the one rule, read from a file whole
// and from a packed scan without reading it again, a recording's tags, and the result packed through the caller's pack
// with each allocation refused in turn.

#include "lf_test_support.h"

#include "libfiles/exif.h"
#include "libfiles/iptc.h"
#include "libfiles/properties.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <math.h>
#include <string.h>

static void build_tiff(lft_buf* tiff)
{
	const lft_tiff_entry ifd0[] = {lft_tag_ascii(0x010F, "Canon"), lft_tag_ascii(0x0110, "EOS R5"),
	                               lft_tag_short(0x0112, 6)};
	const lft_tiff_entry exif[] = {lft_tag_ascii(0x9003, "2024:05:06 07:08:09")};
	const lft_tiff_entries primary = {ifd0, sizeof ifd0 / sizeof ifd0[0]};
	const lft_tiff_entries sub = {exif, sizeof exif / sizeof exif[0]};
	const lft_tiff_entries none = {NULL, 0};
	lft_tiff(tiff, primary, sub, none);
}

static void build_xmp(lft_buf* xmp)
{
	lft_xmp_packet(xmp,
	               "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" "
	               "xmp:Rating=\"4\"",
	               "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">Harbour</rdf:li></rdf:Alt></dc:title>"
	               "<dc:subject><rdf:Bag><rdf:li>boats</rdf:li><rdf:li>sea</rdf:li></rdf:Bag></dc:subject>");
}

static void build_jpeg(dd_test* t, lft_buf* file)
{
	lft_buf tiff;
	lft_buf xmp;

	lft_buf_init(&tiff, t->alloc);
	lft_buf_init(&xmp, t->alloc);
	build_tiff(&tiff);
	build_xmp(&xmp);
	lft_jpeg_begin(file);
	lft_jpeg_exif(file, lft_buf_view(&tiff));
	lft_jpeg_xmp(file, lft_buf_view(&xmp));
	lft_jpeg_end(file, 64, 48);
	if (tiff.failed || xmp.failed)
	{
		file->failed = true;
	}
	lft_buf_free(&tiff);
	lft_buf_free(&xmp);
}

static void expect_photo(dd_test* t, const lf_properties_result* r)
{
	const lf_properties_data* p = &r->values;
	const lf_ref_list keywords = lf_block_ref_list(&r->block, p->keywords);

	DD_EXPECT(t, lf_properties_result_ok(r));
	DD_EXPECT_STR(t, "Canon", lft_block_text(&r->block, p->camera_make));
	DD_EXPECT_STR(t, "EOS R5", lft_block_text(&r->block, p->camera_model));
	DD_EXPECT_STR(t, "Harbour", lft_block_text(&r->block, p->title));
	DD_EXPECT(t, p->has_rating);
	DD_EXPECT_EQ_I64(t, 4, p->rating);
	DD_EXPECT(t, p->has_orientation);
	DD_EXPECT_EQ_U64(t, 6, p->orientation);
	DD_EXPECT(t, lf_date_valid(&p->created));
	DD_EXPECT_EQ_I64(t, 2024, p->year);
	if (DD_EXPECT_EQ_U64(t, 2, keywords.len))
	{
		DD_EXPECT_STR(t, "boats", lf_block_string_at(&r->block, keywords, 0));
		DD_EXPECT_STR(t, "sea", lf_block_string_at(&r->block, keywords, 1));
	}
	DD_EXPECT(t, lf_properties_states(p, LF_PROPERTY_RATING));
	DD_EXPECT(t, lf_properties_states(p, LF_PROPERTY_CAMERA_MAKE));
}

static void read_file(dd_test* t)
{
	lft_buf file;
	lft_file f;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_properties_result* r = NULL;

	lft_buf_init(&file, t->alloc);
	build_jpeg(t, &file);
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &file))
	{
		lft_file_init(&f, lft_buf_view(&file));
		if (DD_EXPECT_OK(t, lf_read_properties(&f.reader, NULL, &scratch, &pack, &r, NULL)))
		{
			DD_EXPECT_EQ_U64(t, LF_PROPERTIES_RESULT_MAGIC, r->block.magic);
			expect_photo(t, r);
			dd_block_free(&r->block, t->alloc);
		}
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	lft_buf_free(&file);
}

static void read_scanned(dd_test* t)
{
	lft_buf file;
	lft_file f;
	dd_arena scratch;
	dd_pack scan_pack = dd_pack_alloc(t->alloc);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_scan_parts* scan = NULL;
	const lf_properties_result* r = NULL;

	lft_buf_init(&file, t->alloc);
	build_jpeg(t, &file);
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &file))
	{
		lft_file_init(&f, lft_buf_view(&file));
		if (DD_EXPECT_OK(t, lf_scan_pack(&f.reader, NULL, &scratch, &scan_pack, &scan, NULL)))
		{
			/* The scan's record carries what the reconciled properties say. */
			DD_EXPECT_EQ_I64(t, 4, scan->record.rating);
			DD_EXPECT_STR(t, "Harbour", lf_short_text_string(&scan->record.title));
			if (DD_EXPECT_OK(t, lf_read_properties_scanned(scan, &scratch, &pack, &r, NULL)))
			{
				expect_photo(t, r);
				dd_block_free(&r->block, t->alloc);
			}
			dd_block_free(&scan->block, t->alloc);
		}
	}
	dd_arena_free(&scratch);
	lft_buf_free(&file);
}

static void blocks_overlaid(dd_test* t)
{
	lft_buf tiff;
	lft_buf xmp;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_exif_metadata* exif = NULL;
	const lf_properties_result* from_exif = NULL;
	const lf_properties_result* from_xmp = NULL;
	const lf_properties_result* both = NULL;

	lft_buf_init(&tiff, t->alloc);
	lft_buf_init(&xmp, t->alloc);
	build_tiff(&tiff);
	lft_xmp_packet(&xmp, "xmlns:tiff=\"http://ns.adobe.com/tiff/1.0/\" tiff:Make=\"Leica\"", "");
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &tiff) && lft_buf_ok(t, &xmp) &&
	    DD_EXPECT_OK(t, lf_read_exif(lft_buf_view(&tiff), &scratch, &pack, &exif, NULL)))
	{
		if (DD_EXPECT_OK(t, lf_properties_from_exif(exif, &scratch, &pack, &from_exif, NULL)) &&
		    DD_EXPECT_OK(t, lf_properties_from_xmp_bytes(lft_buf_view(&xmp), &scratch, &pack, &from_xmp, NULL)))
		{
			DD_EXPECT_STR(t, "Canon", lft_block_text(&from_exif->block, from_exif->values.camera_make));
			DD_EXPECT_STR(t, "Leica", lft_block_text(&from_xmp->block, from_xmp->values.camera_make));
			DD_EXPECT(t, !lf_properties_states(&from_xmp->values, LF_PROPERTY_CAMERA_MODEL));
			if (DD_EXPECT_OK(t, lf_properties_overlay(from_exif, from_xmp, &scratch, &pack, &both, NULL)))
			{
				/* What the packet states replaces EXIF's; what it does not state stays. */
				DD_EXPECT_STR(t, "Leica", lft_block_text(&both->block, both->values.camera_make));
				DD_EXPECT_STR(t, "EOS R5", lft_block_text(&both->block, both->values.camera_model));
				dd_block_free(&both->block, t->alloc);
			}
		}
		if (from_exif != NULL)
		{
			dd_block_free(&from_exif->block, t->alloc);
		}
		if (from_xmp != NULL)
		{
			dd_block_free(&from_xmp->block, t->alloc);
		}
		dd_block_free(&exif->block, t->alloc);
	}
	dd_arena_free(&scratch);
	lft_buf_free(&tiff);
	lft_buf_free(&xmp);
}

static void recording_tags(dd_test* t)
{
	static const char title[] = "Sea Song";
	/* Eight samples of 8-bit silence: a data chunk of no size runs to the end of the file, as FFmpeg reads it, and
	   would make the INFO list after it audio. */
	static const uint8_t silence[8] = {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
	lft_buf file;
	lft_file f;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_properties_result* r = NULL;
	size_t riff;
	size_t fmt;
	size_t list;

	lft_buf_init(&file, t->alloc);
	riff = lft_riff_begin(&file, "RIFF");
	lft_put_text(&file, "WAVE");
	fmt = lft_riff_begin(&file, "fmt ");
	lft_put_le16(&file, 1);
	lft_put_le16(&file, 1);
	lft_put_le32(&file, 8000);
	lft_put_le32(&file, 8000);
	lft_put_le16(&file, 1);
	lft_put_le16(&file, 8);
	lft_riff_end(&file, fmt);
	lft_riff_chunk(&file, "data", dd_view_u8_make(silence, sizeof silence));
	list = lft_riff_begin(&file, "LIST");
	lft_put_text(&file, "INFO");
	lft_riff_chunk(&file, "INAM", dd_view_u8_make((const uint8_t*)title, sizeof title));
	lft_riff_end(&file, list);
	lft_riff_end(&file, riff);
	lft_scratch_init(&scratch, t);
	if (lft_buf_ok(t, &file))
	{
		lft_file_init(&f, lft_buf_view(&file));
		if (DD_EXPECT_OK(t, lf_read_properties(&f.reader, NULL, &scratch, &pack, &r, NULL)))
		{
			DD_EXPECT_STR(t, title, lft_block_text(&r->block, r->values.title));
			/* A recording's container tags fill the properties but mark none stated, as they always have: only a packet
			   over them states. */
			DD_EXPECT(t, !lf_properties_states(&r->values, LF_PROPERTY_TITLE));
			dd_block_free(&r->block, t->alloc);
		}
	}
	dd_arena_free(&scratch);
	lft_buf_free(&file);
}

static void unreadable_packet_states_nothing(dd_test* t)
{
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_properties_result* r = NULL;

	lft_scratch_init(&scratch, t);
	if (DD_EXPECT_OK(t, lf_properties_from_xmp_bytes(lft_text("not xml at all"), &scratch, &pack, &r, NULL)))
	{
		DD_EXPECT_EQ_U64(t, 0, r->values.stated);
		DD_EXPECT(t, !r->values.has_rating);
		dd_block_free(&r->block, t->alloc);
	}
	dd_arena_free(&scratch);
}

static dd_status read_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const lft_buf* file = (const lft_buf*)ctx;
	lft_file f;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(alloc);
	const lf_properties_result* r = NULL;
	dd_status status;

	(void)t;
	lft_file_init(&f, lft_buf_view(file));
	dd_arena_init_growable(&scratch, alloc, 4096);
	status = lf_read_properties(&f.reader, NULL, &scratch, &pack, &r, NULL);
	dd_arena_free(&scratch);
	if (status == DD_OK)
	{
		dd_block_free(&r->block, alloc);
	}
	return status;
}

static void read_refuse_each(dd_test* t)
{
	lft_buf file;

	lft_buf_init(&file, t->alloc);
	build_jpeg(t, &file);
	if (lft_buf_ok(t, &file))
	{
		dd_test_refuse_each(t, read_with, &file);
	}
	lft_buf_free(&file);
}

/* ---- Each block - EXIF, IPTC, XMP - read into the same properties by its table with what it states, the values in
   them read by the photo rules, the rule blocks are reconciled by, and a file's properties read whole.
   ----------------------------------------------------------------------------------------------------------- */

/* A block a test builds field by field, as the library packs one: the root record first, then the text and arrays it
   refers to, each at an offset from the start of the block; text with a zero after it. */
typedef struct built_block
{
	lft_buf tail;
	size_t root_size;
} built_block;

static built_block built_begin(size_t root_size)
{
	built_block b;
	b.tail = lft_builder();
	b.root_size = root_size;
	return b;
}

/* The offset of the next byte from the block's start, after padding to align. */
static size_t built_aligned(built_block* b, size_t align)
{
	while ((b->root_size + b->tail.len) % align != 0 && !b->tail.failed)
	{
		lft_put_u8(&b->tail, 0);
	}
	return b->root_size + b->tail.len;
}

static dd_ref built_text(built_block* b, const char* text)
{
	const size_t off = built_aligned(b, 1);
	dd_ref r;
	lft_put_text(&b->tail, text);
	lft_put_u8(&b->tail, 0);
	r.off = (uint32_t)off;
	r.len = (uint32_t)strlen(text);
	return r;
}

static dd_span built_records(built_block* b, const void* items, size_t size, size_t count, size_t align)
{
	const size_t off = built_aligned(b, align);
	dd_span s;
	lft_put(&b->tail, dd_view_u8_make((const uint8_t*)items, size * count));
	s.off = (uint32_t)off;
	s.count = (uint32_t)count;
	return s;
}

static dd_span built_refs(built_block* b, const dd_ref* refs, size_t count)
{
	return built_records(b, refs, sizeof(dd_ref), count, _Alignof(dd_ref));
}

/* The finished block, in the test's arena: root's bytes with its header filled in, then the tail. Null when the arena
   refuses. */
static const void* built_finish(built_block* b, const void* root, uint32_t magic, uint32_t version)
{
	const size_t size = b->root_size + b->tail.len;
	uint8_t* out = (uint8_t*)dd_arena_alloc(lft_arena(), size, 8);
	dd_block header;

	if (out == NULL || b->tail.failed)
	{
		return NULL;
	}
	memcpy(out, root, b->root_size);
	if (b->tail.len != 0)
	{
		memcpy(out + b->root_size, b->tail.p, b->tail.len);
	}
	header.magic = magic;
	header.version = version;
	header.size = (uint32_t)size;
	header.tag = 0;
	memcpy(out, &header, sizeof header);
	return out;
}

static const lf_exif_metadata* built_exif(built_block* b, const lf_exif_metadata* root)
{
	return (const lf_exif_metadata*)built_finish(b, root, LF_EXIF_METADATA_MAGIC, LF_EXIF_METADATA_VERSION);
}

static const lf_iptc_fields* built_iptc(built_block* b, const lf_iptc_fields* root)
{
	return (const lf_iptc_fields*)built_finish(b, root, LF_IPTC_FIELDS_MAGIC, LF_IPTC_FIELDS_VERSION);
}

static const lf_properties_result* built_properties(built_block* b, const lf_properties_result* root)
{
	return (const lf_properties_result*)built_finish(b, root, LF_PROPERTIES_RESULT_MAGIC, LF_PROPERTIES_RESULT_VERSION);
}

/* What a call gives in place of the properties it could not make, the test failed: none, never null. */
static const lf_properties_result no_props = {0};

static const lf_properties_result* props_of_exif(dd_test* t, const lf_exif_metadata* exif)
{
	dd_pack pack = lft_pack();
	const lf_properties_result* out = NULL;
	return exif != NULL && DD_EXPECT_OK(t, lf_properties_from_exif(exif, lft_scratch(), &pack, &out, NULL)) &&
	               out != NULL
	           ? out
	           : &no_props;
}

static const lf_properties_result* props_of_iptc(dd_test* t, const lf_iptc_fields* iptc)
{
	dd_pack pack = lft_pack();
	const lf_properties_result* out = NULL;
	return iptc != NULL && DD_EXPECT_OK(t, lf_properties_from_iptc(iptc, lft_scratch(), &pack, &out, NULL)) &&
	               out != NULL
	           ? out
	           : &no_props;
}

static const lf_properties_result* props_of_packet(dd_test* t, lf_xmp_meta* packet)
{
	dd_pack pack = lft_pack();
	const lf_properties_result* out = NULL;
	return packet != NULL && DD_EXPECT_OK(t, lf_properties_from_xmp_meta(packet, lft_scratch(), &pack, &out, NULL)) &&
	               out != NULL
	           ? out
	           : &no_props;
}

static const lf_properties_result* props_of_bytes(dd_test* t, dd_view_u8 packet)
{
	dd_pack pack = lft_pack();
	const lf_properties_result* out = NULL;
	return DD_EXPECT_OK(t, lf_properties_from_xmp_bytes(packet, lft_scratch(), &pack, &out, NULL)) && out != NULL
	           ? out
	           : &no_props;
}

static const lf_properties_result* merge(dd_test* t, const lf_properties_result* into, const lf_properties_result* from)
{
	dd_pack pack = lft_pack();
	const lf_properties_result* out = NULL;
	return into != NULL && from != NULL &&
	               DD_EXPECT_OK(t, lf_properties_overlay(into, from, lft_scratch(), &pack, &out, NULL)) && out != NULL
	           ? out
	           : &no_props;
}

static const lf_properties_result* props_of_file(dd_test* t, const dd_file_reader* file)
{
	dd_pack pack = lft_pack();
	const lf_properties_result* out = NULL;
	return DD_EXPECT_OK(t, lf_read_properties(file, NULL, lft_scratch(), &pack, &out, NULL)) && out != NULL ? out
	                                                                                                        : &no_props;
}

static void put(lf_xmp_meta* m, dd_string schema, const char* path, const char* value)
{
	if (m != NULL)
	{
		(void)lf_xmp_set_property(m, schema, dd_string_cstr(path), dd_string_cstr(value), 0);
	}
}

static void localized(lf_xmp_meta* m, dd_string schema, const char* array, const char* specific, const char* value)
{
	if (m != NULL)
	{
		(void)lf_xmp_set_localized_text(m, schema, dd_string_cstr(array), dd_string_cstr(""), dd_string_cstr(specific),
		                                dd_string_cstr(value));
	}
}

static void append(lf_xmp_meta* m, dd_string schema, const char* array, lf_xmp_option array_options, const char* value)
{
	if (m != NULL)
	{
		(void)lf_xmp_append_array_item(m, schema, dd_string_cstr(array), array_options, dd_string_cstr(value), 0);
	}
}

static void composite(lf_xmp_meta* m, dd_string schema, const char* path, lf_xmp_option options)
{
	if (m != NULL)
	{
		(void)lf_xmp_set_composite(m, schema, dd_string_cstr(path), options);
	}
}

static lf_date day(int32_t year, int32_t month, int32_t d)
{
	lf_date out;
	memset(&out, 0, sizeof out);
	out.year = year;
	out.month = month;
	out.day = d;
	return out;
}

static lf_date at(lf_date d, int32_t hour, int32_t minute, int32_t second)
{
	d.has_time = 1;
	d.hour = hour;
	d.minute = minute;
	d.second = second;
	return d;
}

static lf_date zoned(lf_date d, int32_t offset_minutes)
{
	d.zone = (uint32_t)LF_TIME_ZONE_OFFSET;
	d.offset_minutes = offset_minutes;
	return d;
}

static lf_date utc(lf_date d)
{
	d.zone = (uint32_t)LF_TIME_ZONE_UTC;
	return d;
}

static bool same_date(const lf_date* a, const lf_date* b)
{
	return memcmp(a, b, sizeof *a) == 0;
}

static bool close_to(double a, double b)
{
	return fabs(a - b) < 1e-9;
}

static bool same_text(const dd_block* ba, dd_ref ra, const dd_block* bb, dd_ref rb)
{
	return dd_string_eq(lft_block_text(ba, ra), lft_block_text(bb, rb));
}

static bool same_texts(const dd_block* ba, dd_span a, const dd_block* bb, dd_span b)
{
	const lf_ref_list x = lf_block_ref_list(ba, a);
	const lf_ref_list y = lf_block_ref_list(bb, b);
	size_t i;
	if (x.len != y.len)
	{
		return false;
	}
	for (i = 0; i < x.len; ++i)
	{
		if (!dd_view_u8_eq(dd_block_bytes(ba, x.p[i]), dd_block_bytes(bb, y.p[i])))
		{
			return false;
		}
	}
	return true;
}

static bool same_comments(const dd_block* ba, dd_span a, const dd_block* bb, dd_span b)
{
	const lf_media_text_list x = lf_block_media_texts(ba, a);
	const lf_media_text_list y = lf_block_media_texts(bb, b);
	size_t i;
	if (x.len != y.len)
	{
		return false;
	}
	for (i = 0; i < x.len; ++i)
	{
		if (!same_text(ba, x.p[i].text, bb, y.p[i].text) || !same_text(ba, x.p[i].language, bb, y.p[i].language))
		{
			return false;
		}
	}
	return true;
}

static bool same_faces(const dd_block* ba, dd_span a, const dd_block* bb, dd_span b)
{
	const lf_face_region_list x = lf_block_face_regions(ba, a);
	const lf_face_region_list y = lf_block_face_regions(bb, b);
	size_t i;
	if (x.len != y.len)
	{
		return false;
	}
	for (i = 0; i < x.len; ++i)
	{
		const lf_face_region* f = &x.p[i];
		const lf_face_region* g = &y.p[i];
		if (!same_text(ba, f->name, bb, g->name) || (f->has_area != 0) != (g->has_area != 0) ||
		    f->area.left != g->area.left || f->area.top != g->area.top || f->area.width != g->area.width ||
		    f->area.height != g->area.height)
		{
			return false;
		}
	}
	return true;
}

static bool same_dates(const dd_block* ba, dd_span a, const dd_block* bb, dd_span b)
{
	const lf_dated_list x = lf_block_dates(ba, a);
	const lf_dated_list y = lf_block_dates(bb, b);
	size_t i;
	if (x.len != y.len)
	{
		return false;
	}
	for (i = 0; i < x.len; ++i)
	{
		if (!same_date(&x.p[i].when, &y.p[i].when) || x.p[i].source != y.p[i].source)
		{
			return false;
		}
	}
	return true;
}

/* Whether two properties hold the same values: each text as the text it is, and each list and date in order. */
static bool same_properties(const lf_properties_result* a, const lf_properties_result* b)
{
	const lf_properties_data* x = &a->values;
	const lf_properties_data* y = &b->values;
	const dd_block* ba = &a->block;
	const dd_block* bb = &b->block;

	return x->stated == y->stated && x->joined == y->joined && x->has_location == y->has_location &&
	       x->location.latitude == y->location.latitude && x->location.longitude == y->location.longitude &&
	       x->has_altitude == y->has_altitude && x->altitude == y->altitude && x->speed == y->speed &&
	       x->f_number == y->f_number && x->exposure_time == y->exposure_time && x->focal_length == y->focal_length &&
	       same_date(&x->created, &y->created) && same_date(&x->original_release, &y->original_release) &&
	       same_date(&x->digitized, &y->digitized) && same_date(&x->modified, &y->modified) &&
	       same_text(ba, x->title, bb, y->title) && same_text(ba, x->artist, bb, y->artist) &&
	       same_text(ba, x->album, bb, y->album) && same_text(ba, x->album_artist, bb, y->album_artist) &&
	       same_text(ba, x->composer, bb, y->composer) && same_text(ba, x->performer, bb, y->performer) &&
	       same_text(ba, x->genre, bb, y->genre) && same_text(ba, x->publisher, bb, y->publisher) &&
	       same_text(ba, x->copyright, bb, y->copyright) && same_text(ba, x->description, bb, y->description) &&
	       same_text(ba, x->synopsis, bb, y->synopsis) && same_text(ba, x->show, bb, y->show) &&
	       same_text(ba, x->encoder, bb, y->encoder) && same_text(ba, x->camera_make, bb, y->camera_make) &&
	       same_text(ba, x->camera_model, bb, y->camera_model) && same_text(ba, x->lens, bb, y->lens) &&
	       same_text(ba, x->city, bb, y->city) && same_text(ba, x->state, bb, y->state) &&
	       same_text(ba, x->country, bb, y->country) && same_text(ba, x->credit, bb, y->credit) &&
	       same_text(ba, x->source, bb, y->source) && same_text(ba, x->copyright_url, bb, y->copyright_url) &&
	       same_text(ba, x->label, bb, y->label) && same_text(ba, x->raw_file_name, bb, y->raw_file_name) &&
	       same_comments(ba, x->comments, bb, y->comments) && same_texts(ba, x->keywords, bb, y->keywords) &&
	       same_texts(ba, x->creators, bb, y->creators) && same_texts(ba, x->people, bb, y->people) &&
	       same_faces(ba, x->faces, bb, y->faces) && same_dates(ba, x->dates, bb, y->dates) &&
	       x->has_rating == y->has_rating && x->rating == y->rating && x->year == y->year && x->track == y->track &&
	       x->track_count == y->track_count && x->disc == y->disc && x->disc_count == y->disc_count &&
	       x->season == y->season && x->episode == y->episode && x->episode_count == y->episode_count &&
	       x->has_media_kind == y->has_media_kind && x->media_kind == y->media_kind &&
	       x->focal_length_35mm == y->focal_length_35mm && x->iso_speed == y->iso_speed &&
	       x->faces_width == y->faces_width && x->faces_height == y->faces_height &&
	       x->has_orientation == y->has_orientation && x->orientation == y->orientation && x->panorama == y->panorama;
}

/* Whether the dates' sources are these, in order. */
static bool sources_are(const dd_block* b, dd_span dates, const uint32_t* expected, size_t n)
{
	const lf_dated_list list = lf_block_dates(b, dates);
	size_t i;
	if (list.len != n)
	{
		return false;
	}
	for (i = 0; i < n; ++i)
	{
		if (list.p[i].source != expected[i])
		{
			return false;
		}
	}
	return true;
}

/* Whether the comments are one, of this text and language. */
static bool one_comment(const dd_block* b, dd_span comments, const char* text, const char* language)
{
	const lf_media_text_list list = lf_block_media_texts(b, comments);
	return list.len == 1 && dd_string_eq(lft_block_text(b, list.p[0].text), dd_string_cstr(text)) &&
	       dd_string_eq(lft_block_text(b, list.p[0].language), dd_string_cstr(language));
}

/* The date EXIF's DateTimeOriginal gives for the text; false where it gives none. */
static bool exif_date(dd_test* t, const char* text, lf_date* out)
{
	built_block e = built_begin(sizeof(lf_exif_metadata));
	lf_exif_metadata root;
	const lf_properties_result* p;
	lf_dated_list dates;

	memset(&root, 0, sizeof root);
	root.data.original.text = built_text(&e, text);
	p = props_of_exif(t, built_exif(&e, &root));
	dates = lf_block_dates(&p->block, p->values.dates);
	if (dates.len == 0)
	{
		return false;
	}
	*out = dates.p[0].when;
	return true;
}

static bool expect_exif_date(dd_test* t, const char* text, lf_date expected)
{
	lf_date d;
	return exif_date(t, text, &d) && same_date(&d, &expected);
}

static bool no_exif_date(dd_test* t, const char* text)
{
	lf_date d;
	return !exif_date(t, text, &d);
}

/* A packet of the rdf:Description body given, in the namespaces the face schemas are written in. */
static const lf_properties_result* props_of_face_packet(dd_test* t, const char* body)
{
	lf_xmp_meta* m = lft_xmp(t);
	const dd_string text = lft_concat(
		3,
		dd_string_cstr(
			"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
			"<rdf:Description rdf:about=\"\""
			" xmlns:mwg-rs=\"http://www.metadataworkinggroup.com/schemas/regions/\""
			" xmlns:stArea=\"http://ns.adobe.com/xmp/sType/Area#\""
			" xmlns:stDim=\"http://ns.adobe.com/xap/1.0/sType/Dimensions#\""
			" xmlns:MP=\"http://ns.microsoft.com/photo/1.2/\""
			" xmlns:MPRI=\"http://ns.microsoft.com/photo/1.2/t/RegionInfo#\""
			" xmlns:MPReg=\"http://ns.microsoft.com/photo/1.2/t/Region#\""
			" xmlns:Iptc4xmpExt=\"http://iptc.org/std/Iptc4xmpExt/2008-02-29/\">"),
		dd_string_cstr(body), dd_string_cstr("</rdf:Description></rdf:RDF></x:xmpmeta>"));
	DD_EXPECT(t, m != NULL && lf_xmp_meta_parse(m, text));
	return props_of_packet(t, m);
}

static bool near_area(const lf_face_region* f, double left, double top, double width, double height)
{
	return f->has_area != 0 && fabs(f->area.left - left) < 1e-9 && fabs(f->area.top - top) < 1e-9 &&
	       fabs(f->area.width - width) < 1e-9 && fabs(f->area.height - height) < 1e-9;
}

/* Every property of a block set, each to a value no other has, and stated. */
static void fill_every_property(built_block* b, lf_properties_result* root)
{
	lf_properties_data* v = &root->values;
	lf_media_text comment;
	dd_ref keywords[2];
	dd_ref creators[1];
	dd_ref people[2];
	lf_face_region face;
	lf_dated dated;
	uint32_t i;

	v->title = built_text(b, "title");
	v->artist = built_text(b, "artist");
	v->album = built_text(b, "album");
	v->album_artist = built_text(b, "album artist");
	v->composer = built_text(b, "composer");
	v->performer = built_text(b, "performer");
	v->genre = built_text(b, "genre");
	v->publisher = built_text(b, "publisher");
	v->copyright = built_text(b, "copyright");
	v->description = built_text(b, "description");
	v->synopsis = built_text(b, "synopsis");
	v->show = built_text(b, "show");
	v->encoder = built_text(b, "encoder");
	v->camera_make = built_text(b, "make");
	v->camera_model = built_text(b, "model");
	comment.text = built_text(b, "comment");
	comment.language = built_text(b, "eng");
	v->comments = built_records(b, &comment, sizeof comment, 1, _Alignof(lf_media_text));
	keywords[0] = built_text(b, "one");
	keywords[1] = built_text(b, "two");
	v->keywords = built_refs(b, keywords, 2);
	v->has_rating = 1;
	v->rating = 4;
	v->year = 2001;
	v->track = 2;
	v->track_count = 3;
	v->disc = 4;
	v->disc_count = 5;
	v->season = 6;
	v->episode = 7;
	v->episode_count = 8;
	v->has_media_kind = 1;
	v->media_kind = 9;
	v->original_release = day(1999, 1, 1);
	v->has_location = 1;
	v->location.latitude = 1.5;
	v->location.longitude = -2.5;
	v->has_altitude = 1;
	v->altitude = 30.0;
	v->speed = 12.5;
	v->lens = built_text(b, "lens");
	v->f_number = 2.8;
	v->exposure_time = 0.004;
	v->focal_length = 50.0;
	v->focal_length_35mm = 75;
	v->iso_speed = 200;
	v->has_orientation = 1;
	v->orientation = 6;
	v->city = built_text(b, "city");
	v->state = built_text(b, "state");
	v->country = built_text(b, "country");
	v->credit = built_text(b, "credit");
	v->source = built_text(b, "source");
	creators[0] = built_text(b, "creator");
	v->creators = built_refs(b, creators, 1);
	v->copyright_url = built_text(b, "url");
	v->label = built_text(b, "label");
	v->raw_file_name = built_text(b, "raw");
	v->panorama = (uint32_t)LF_PANORAMA_PROJECTION_CYLINDRICAL;
	memset(&face, 0, sizeof face);
	face.area.left = 0.1;
	face.area.top = 0.2;
	face.area.width = 0.3;
	face.area.height = 0.4;
	face.name = built_text(b, "face");
	face.has_area = 1;
	v->faces = built_records(b, &face, sizeof face, 1, _Alignof(lf_face_region));
	v->faces_width = 640;
	v->faces_height = 480;
	people[0] = built_text(b, "face");
	people[1] = built_text(b, "person");
	v->people = built_refs(b, people, 2);
	memset(&dated, 0, sizeof dated);
	dated.when = at(day(2001, 2, 3), 4, 5, 6);
	dated.source = (uint32_t)LF_DATE_SOURCE_EXIF_ORIGINAL;
	v->dates = built_records(b, &dated, sizeof dated, 1, _Alignof(lf_dated));
	v->created = at(day(2001, 2, 3), 4, 5, 6);

	for (i = 0; i <= (uint32_t)LF_PROPERTY_PEOPLE; ++i)
	{
		v->stated |= UINT64_C(1) << i;
	}
}

/* A JPEG with its XMP segment's payload replaced; the other segments are kept in order. */
static dd_view_u8 with_xmp_payload(dd_view_u8 file, dd_view_u8 payload)
{
	lft_segment segments[32];
	const size_t count = lft_jpeg_segments(file, segments, 32);
	const dd_view_u8 signature = lft_lit("http://ns.adobe.com/xap/1.0/\0", 29);
	lft_buf out = lft_builder();
	size_t tail = 2;
	size_t i;

	for (i = 0; i < count; ++i)
	{
		tail += 4 + segments[i].payload.len;
	}
	lft_put_u8(&out, 0xFF);
	lft_put_u8(&out, 0xD8);
	for (i = 0; i < count; ++i)
	{
		const bool xmp = segments[i].marker == 0xE1 && lft_same(lft_cut(segments[i].payload, signature.len), signature);
		lft_jpeg_segment(&out, segments[i].marker, xmp ? payload : segments[i].payload);
	}
	lft_put(&out, lft_from(file, tail));
	return lft_buf_view(&out);
}

static void exif_reads_into_properties_by_the_table_with_what_it_states(dd_test* t)
{
	static const uint32_t date_sources[4] = {LF_DATE_SOURCE_EXIF_ORIGINAL, LF_DATE_SOURCE_EXIF_DIGITIZED,
	                                         LF_DATE_SOURCE_EXIF_MODIFIED, LF_DATE_SOURCE_EXIF_GPS};
	static const lf_property stated[7] = {LF_PROPERTY_TITLE,      LF_PROPERTY_KEYWORDS, LF_PROPERTY_RATING,
	                                      LF_PROPERTY_LOCATION,   LF_PROPERTY_ALTITUDE, LF_PROPERTY_SPEED,
	                                      LF_PROPERTY_ORIENTATION};
	built_block e;
	built_block no_fix;
	built_block none;
	lf_exif_metadata root;
	lf_exif_data* d = &root.data;
	const lf_properties_result* p;
	const lf_properties_data* v;
	const dd_block* b;
	const lf_properties_result* altitude_only;
	const lf_properties_result* nothing;
	lf_date original;
	lf_dated_list dates;
	size_t i;

	lft_begin(t);
	e = built_begin(sizeof root);
	memset(&root, 0, sizeof root);
	d->title = built_text(&e, "XP title");
	d->artist = built_text(&e, "Ann Author");
	d->copyright = built_text(&e, "(c) Ann");
	d->description = built_text(&e, "A description");
	d->comment = built_text(&e, "A comment");
	d->keywords = built_text(&e, "alpha; New York;;gamma ");
	d->has_rating = 1;
	d->rating = 3;
	d->software = built_text(&e, "Editor 2");
	d->camera_make = built_text(&e, "Make");
	d->camera_model = built_text(&e, "Model");
	d->lens = built_text(&e, "50mm");
	d->f_number = 2.0f;
	d->exposure_time = 0.5f;
	d->focal_length = 50.0f;
	d->focal_length_35mm = 75;
	d->iso_speed = 400;
	d->has_orientation = 1;
	d->orientation = 8;
	d->original.text = built_text(&e, "2020:05:06 07:08:09");
	d->original.offset = built_text(&e, "+02:00");
	d->original.sub_second = built_text(&e, "12");
	d->digitized.text = built_text(&e, "2020:05:06 07:08:10");
	d->modified.text = built_text(&e, "2021:01:02 03:04:05");
	d->has_latitude = 1;
	d->latitude = 51.5;
	d->has_longitude = 1;
	d->longitude = -0.125;
	d->altitude = -12.0f;
	d->speed = 30.0f;
	d->gps_date = built_text(&e, "2020:05:06");
	d->has_gps_time = 1;
	d->gps_time[0] = 5.0;
	d->gps_time[1] = 7.0;
	d->gps_time[2] = 9.5;

	p = props_of_exif(t, built_exif(&e, &root));
	b = &p->block;
	v = &p->values;

	DD_EXPECT_STR(t, "XP title", lft_block_text(b, v->title));
	DD_EXPECT_STR(t, "Ann Author", lft_block_text(b, v->artist));
	DD_EXPECT_STR(t, "(c) Ann", lft_block_text(b, v->copyright));
	DD_EXPECT_STR(t, "A description", lft_block_text(b, v->description));
	DD_EXPECT(t, one_comment(b, v->comments, "A comment", ""));
	/* XPKeywords holds keywords separated by semicolons, each kept whole. */
	(void)lft_texts_are(t, b, v->keywords, 3, "alpha", "New York", "gamma");
	DD_EXPECT(t, v->has_rating != 0 && v->rating == 3);
	DD_EXPECT_STR(t, "Editor 2", lft_block_text(b, v->encoder));
	DD_EXPECT_STR(t, "Make", lft_block_text(b, v->camera_make));
	DD_EXPECT_STR(t, "Model", lft_block_text(b, v->camera_model));
	DD_EXPECT_STR(t, "50mm", lft_block_text(b, v->lens));
	DD_EXPECT(t, close_to(v->f_number, 2.0) && close_to(v->exposure_time, 0.5) && close_to(v->focal_length, 50.0));
	DD_EXPECT_EQ_I64(t, 75, v->focal_length_35mm);
	DD_EXPECT_EQ_I64(t, 400, v->iso_speed);
	DD_EXPECT(t, v->has_orientation != 0 && v->orientation == 8);
	DD_EXPECT(t, v->has_location != 0 && v->location.latitude == 51.5 && v->location.longitude == -0.125);
	DD_EXPECT(t, v->has_altitude != 0 && v->altitude == -12.0);
	DD_EXPECT(t, close_to(v->speed, 30.0));

	/* Each date with its tag, the fraction of a second SubSecTime gives and the zone OffsetTime does; and the GPS
	   stamp, in UTC, to the whole second. */
	original = zoned(at(day(2020, 5, 6), 7, 8, 9), 120);
	original.nanoseconds = 120000000;
	dates = lf_block_dates(b, v->dates);
	DD_EXPECT(t, sources_are(b, v->dates, date_sources, 4));
	if (DD_EXPECT_EQ_U64(t, 4, dates.len))
	{
		const lf_date gps = utc(at(day(2020, 5, 6), 5, 7, 9));
		DD_EXPECT(t, same_date(&dates.p[0].when, &original));
		DD_EXPECT(t, same_date(&dates.p[3].when, &gps));
	}
	DD_EXPECT(t, same_date(&v->created, &original));
	{
		const lf_date digitized = at(day(2020, 5, 6), 7, 8, 10);
		const lf_date modified = at(day(2021, 1, 2), 3, 4, 5);
		DD_EXPECT(t, same_date(&v->digitized, &digitized));
		DD_EXPECT(t, same_date(&v->modified, &modified));
	}
	DD_EXPECT_EQ_I64(t, 2020, v->year);

	for (i = 0; i < 7; ++i)
	{
		DD_EXPECT(t, lf_properties_states(v, stated[i]));
	}
	DD_EXPECT(t, !lf_properties_states(v, LF_PROPERTY_YEAR) && !lf_properties_states(v, LF_PROPERTY_CITY) &&
	                 !lf_properties_joins(v, LF_PROPERTY_KEYWORDS));

	/* An altitude is a reading whether or not a position is beside it; a position is never one EXIF does not state. */
	no_fix = built_begin(sizeof root);
	memset(&root, 0, sizeof root);
	root.data.altitude = 100.0f;
	altitude_only = props_of_exif(t, built_exif(&no_fix, &root));
	DD_EXPECT_EQ_U64(t, 0, altitude_only->values.has_location);
	DD_EXPECT(t, altitude_only->values.has_altitude != 0 && altitude_only->values.altitude == 100.0);

	none = built_begin(sizeof root);
	memset(&root, 0, sizeof root);
	nothing = props_of_exif(t, built_exif(&none, &root));
	DD_EXPECT(t, same_properties(nothing, props_of_bytes(t, dd_view_u8_make(NULL, 0))));
	lft_end(t);
}

static void a_photo_s_date_reads_in_the_forms_cameras_and_editors_write_and_a_clock_never_set_reads_as_none(dd_test* t)
{
	lft_begin(t);
	DD_EXPECT(t, expect_exif_date(t, "2006:01:14 15:51:31", at(day(2006, 1, 14), 15, 51, 31)));
	DD_EXPECT(t, expect_exif_date(t, "2006-01-14 15:51:31", at(day(2006, 1, 14), 15, 51, 31)));
	DD_EXPECT(t, expect_exif_date(t, "2006-01-14T15:51:31", at(day(2006, 1, 14), 15, 51, 31)));
	DD_EXPECT(t, expect_exif_date(t, "20060114T155131", at(day(2006, 1, 14), 15, 51, 31)));
	DD_EXPECT(t, expect_exif_date(t, "20060114155131", at(day(2006, 1, 14), 15, 51, 31)));
	DD_EXPECT(t, expect_exif_date(t, "2006-01-14", day(2006, 1, 14)));
	DD_EXPECT(t, expect_exif_date(t, "2006-jan-14", day(2006, 1, 14)));
	DD_EXPECT(t, expect_exif_date(t, "THU OCT 26 16:46:04 2006", at(day(2006, 10, 26), 16, 46, 4)));
	DD_EXPECT(t, expect_exif_date(t, "Mon Mar 3 09:44:56 2008", at(day(2008, 3, 3), 9, 44, 56)));

	/* Seconds are a real number, rounded down unless within a tenth of the next. */
	DD_EXPECT(t, expect_exif_date(t, "2006:01:14 15:51:31.5", at(day(2006, 1, 14), 15, 51, 31)));
	DD_EXPECT(t, expect_exif_date(t, "2006:01:14 15:51:31.95", at(day(2006, 1, 14), 15, 51, 32)));

	/* A month or a day of 0 is none, and the date stands as the calendar takes it. */
	DD_EXPECT(t, expect_exif_date(t, "2006:00:00 10:00:00", at(day(2006, 0, 0), 10, 0, 0)));

	DD_EXPECT(t, no_exif_date(t, "2011"));
	DD_EXPECT(t, no_exif_date(t, "0000:00:00 00:00:00"));
	DD_EXPECT(t, no_exif_date(t, "2006:02:30 10:00:00"));
	DD_EXPECT(t, no_exif_date(t, "2006:13:01 10:00:00"));
	DD_EXPECT(t, no_exif_date(t, "2006:01:14 24:00:00"));
	DD_EXPECT(t, no_exif_date(t, "2006:01:14 15:51:59.95"));
	DD_EXPECT(t, no_exif_date(t, "1799:12:31 23:59:59"));
	DD_EXPECT(t, no_exif_date(t, "1970:01:01 12:00:00"));
	DD_EXPECT(t, no_exif_date(t, "1904:01:01 00:00:00"));
	DD_EXPECT(t, no_exif_date(t, "THU XYZ 26 16:46:04 2006"));
	DD_EXPECT(t, expect_exif_date(t, "1970:01:02 00:00:00", at(day(1970, 1, 2), 0, 0, 0)));
	lft_end(t);
}

static void iptc_reads_into_properties_by_the_table_joining_its_keywords_and_by_lines(dd_test* t)
{
	static const uint32_t date_sources[2] = {LF_DATE_SOURCE_IPTC_CREATED, LF_DATE_SOURCE_IPTC_DIGITIZED};
	built_block i;
	built_block bad;
	lf_iptc_fields f;
	dd_ref bylines[4];
	dd_ref keywords[3];
	const lf_properties_result* p;
	const lf_properties_result* none;
	const lf_properties_data* v;
	const dd_block* b;
	lf_dated_list dates;

	lft_begin(t);
	i = built_begin(sizeof f);
	memset(&f, 0, sizeof f);
	f.object_name = built_text(&i, " Object ");
	f.caption = built_text(&i, "Caption\nsecond line");
	bylines[0] = built_text(&i, "One");
	bylines[1] = built_text(&i, " ");
	bylines[2] = built_text(&i, "Two");
	bylines[3] = built_text(&i, "one");
	f.bylines = built_refs(&i, bylines, 4);
	f.copyright = built_text(&i, "IPTC copyright");
	keywords[0] = built_text(&i, "k2");
	keywords[1] = built_text(&i, "");
	keywords[2] = built_text(&i, "k1");
	f.keywords = built_refs(&i, keywords, 3);
	f.city = built_text(&i, "Cardiff");
	f.state = built_text(&i, "Wales");
	f.country = built_text(&i, "UK");
	f.credit = built_text(&i, "Agency");
	f.source = built_text(&i, "Archive");
	f.date_created = built_text(&i, "20190807");
	f.time_created = built_text(&i, "101112+0130");
	f.digital_creation_date = built_text(&i, "20190808");

	p = props_of_iptc(t, built_iptc(&i, &f));
	b = &p->block;
	v = &p->values;

	/* Text as the dataset holds it; keywords sorted and each once; by-lines each once, whole, in their order. */
	DD_EXPECT_STR(t, " Object ", lft_block_text(b, v->title));
	DD_EXPECT_STR(t, "Caption\nsecond line", lft_block_text(b, v->description));
	DD_EXPECT_STR(t, "One; Two", lft_block_text(b, v->artist));
	DD_EXPECT_STR(t, "IPTC copyright", lft_block_text(b, v->copyright));
	(void)lft_texts_are(t, b, v->keywords, 2, "k1", "k2");
	DD_EXPECT_STR(t, "Cardiff", lft_block_text(b, v->city));
	DD_EXPECT_STR(t, "Wales", lft_block_text(b, v->state));
	DD_EXPECT_STR(t, "UK", lft_block_text(b, v->country));
	DD_EXPECT_STR(t, "Agency", lft_block_text(b, v->credit));
	DD_EXPECT_STR(t, "Archive", lft_block_text(b, v->source));
	DD_EXPECT(t, sources_are(b, v->dates, date_sources, 2));
	dates = lf_block_dates(b, v->dates);
	{
		const lf_date created = zoned(at(day(2019, 8, 7), 10, 11, 12), 90);
		const lf_date digitized = day(2019, 8, 8);
		DD_EXPECT(t, dates.len == 2 && same_date(&dates.p[0].when, &created));
		DD_EXPECT(t, same_date(&v->digitized, &digitized));
	}
	DD_EXPECT_EQ_I64(t, 2019, v->year);
	DD_EXPECT(t, lf_properties_joins(v, LF_PROPERTY_KEYWORDS) && lf_properties_joins(v, LF_PROPERTY_ARTIST) &&
	                 lf_properties_states(v, LF_PROPERTY_KEYWORDS));
	DD_EXPECT(t, !lf_properties_joins(v, LF_PROPERTY_TITLE) && lf_properties_states(v, LF_PROPERTY_TITLE));

	/* A time with no day says nothing, and a day of other than eight digits is none. */
	bad = built_begin(sizeof f);
	memset(&f, 0, sizeof f);
	f.time_created = built_text(&bad, "101112");
	f.date_created = built_text(&bad, "2019087");
	none = props_of_iptc(t, built_iptc(&bad, &f));
	DD_EXPECT_EQ_U64(t, 0, lf_block_dates(&none->block, none->values.dates).len);
	lft_end(t);
}

static void xmp_reads_into_properties_by_the_table_a_property_present_stating_it_even_empty(dd_test* t)
{
	static const uint32_t date_sources[4] = {LF_DATE_SOURCE_XMP_PHOTOSHOP_CREATED, LF_DATE_SOURCE_XMP_CREATE,
	                                         LF_DATE_SOURCE_XMP_MODIFY, LF_DATE_SOURCE_XMP_EXIF_DIGITIZED};
	lf_xmp_meta* m;
	lf_xmp_meta* bare;
	lf_xmp_meta* pano;
	lf_xmp_meta* empty_packet;
	const lf_properties_result* p;
	const lf_properties_result* q;
	const lf_properties_result* year_alone;
	const lf_properties_result* from_bytes;
	const lf_properties_data* v;
	const dd_block* b;

	lft_begin(t);
	m = lft_xmp(t);
	localized(m, LF_XMP_NS_DC, "title", "x-default", "Packet title");
	localized(m, LF_XMP_NS_DC, "description", "x-default", "Packet description");
	localized(m, LF_XMP_NS_DC, "rights", "x-default", "Packet rights");
	append(m, LF_XMP_NS_DC, "creator", LF_XMP_ARRAY_IS_ORDERED, "First");
	append(m, LF_XMP_NS_DC, "creator", LF_XMP_ARRAY_IS_ORDERED, "Second Person");
	append(m, LF_XMP_NS_DC, "subject", LF_XMP_VALUE_IS_ARRAY, "red");
	append(m, LF_XMP_NS_DC, "subject", LF_XMP_VALUE_IS_ARRAY, "green");
	put(m, LF_XMP_NS_DM, "album", "Album");
	put(m, LF_XMP_NS_DM, "albumArtist", "Band");
	put(m, LF_XMP_NS_DM, "genre", "Jazz");
	put(m, LF_XMP_NS_DM, "show", "Show");
	put(m, LF_XMP_NS_DM, "synopsis", "Synopsis");
	put(m, LF_XMP_NS_DM, "logComment", "Logged");
	localized(m, LF_XMP_NS_EXIF, "UserComment", "x-default", "Under the log");
	put(m, LF_XMP_NS_DM, "trackNumber", "3/12");
	put(m, LF_XMP_NS_DM, "discNumber", "1");
	put(m, LF_XMP_NS_DM, "episode", "4/10");
	put(m, LF_XMP_NS_DM, "season", "2");
	put(m, LF_XMP_NS_XMP, "Rating", "4.0");
	put(m, LF_XMP_NS_XMP, "Label", "Red");
	put(m, LF_XMP_NS_XMP, "CreateDate", "2018-03-04T05:06:07Z");
	put(m, LF_XMP_NS_XMP, "ModifyDate", "2018-03-05");
	put(m, LF_XMP_NS_PHOTOSHOP, "DateCreated", "2018-03-03T01:02:03.250+01:00");
	put(m, LF_XMP_NS_PHOTOSHOP, "City", " Paris ");
	put(m, LF_XMP_NS_PHOTOSHOP, "State", "IDF");
	put(m, LF_XMP_NS_PHOTOSHOP, "Country", "France");
	put(m, LF_XMP_NS_PHOTOSHOP, "Credit", "Credit");
	put(m, LF_XMP_NS_PHOTOSHOP, "Source", "Source");
	put(m, LF_XMP_NS_XMP_RIGHTS, "WebStatement", "https://example.com/rights");
	put(m, LF_XMP_NS_TIFF, "Make", "Make");
	put(m, LF_XMP_NS_TIFF, "Model", "Model");
	put(m, LF_XMP_NS_TIFF, "Orientation", "6");
	put(m, LF_XMP_NS_EXIF, "GPSLatitude", "51,30.5N");
	put(m, LF_XMP_NS_EXIF, "GPSLongitude", "0,7,30w");
	put(m, LF_XMP_NS_EXIF, "FNumber", "28/10");
	put(m, LF_XMP_NS_EXIF, "ExposureTime", "1/250");
	put(m, LF_XMP_NS_EXIF, "FocalLength", "50");
	put(m, LF_XMP_NS_EXIF, "FocalLengthIn35mmFilm", "75");
	put(m, LF_XMP_NS_EXIF_AUX, "Lens", "Lens");
	put(m, LF_XMP_NS_CAMERA_RAW, "RawFileName", "IMG_1.CR2");
	put(m, LF_XMP_NS_GPANO, "ProjectionType", " Equirectangular ");

	p = props_of_packet(t, m);
	b = &p->block;
	v = &p->values;

	DD_EXPECT_STR(t, "Packet title", lft_block_text(b, v->title));
	DD_EXPECT_STR(t, "Packet description", lft_block_text(b, v->description));
	DD_EXPECT_STR(t, "Packet rights", lft_block_text(b, v->copyright));
	(void)lft_texts_are(t, b, v->creators, 2, "First", "Second Person");
	DD_EXPECT(t, lft_block_text(b, v->artist).len == 0 && !lf_properties_states(v, LF_PROPERTY_ARTIST));
	(void)lft_texts_are(t, b, v->keywords, 2, "red", "green");
	DD_EXPECT_STR(t, "Album", lft_block_text(b, v->album));
	DD_EXPECT_STR(t, "Band", lft_block_text(b, v->album_artist));
	DD_EXPECT_STR(t, "Jazz", lft_block_text(b, v->genre));
	DD_EXPECT_STR(t, "Show", lft_block_text(b, v->show));
	DD_EXPECT_STR(t, "Synopsis", lft_block_text(b, v->synopsis));
	DD_EXPECT(t, one_comment(b, v->comments, "Logged", ""));
	DD_EXPECT(t, v->track == 3 && v->track_count == 12 && v->disc == 1 && v->disc_count == 0);
	DD_EXPECT(t, v->episode == 4 && v->episode_count == 10 && v->season == 2);
	DD_EXPECT(t, v->has_rating != 0 && v->rating == 4);
	DD_EXPECT_STR(t, "Red", lft_block_text(b, v->label));
	DD_EXPECT_STR(t, "https://example.com/rights", lft_block_text(b, v->copyright_url));
	DD_EXPECT_STR(t, "IMG_1.CR2", lft_block_text(b, v->raw_file_name));
	DD_EXPECT_EQ_U64(t, LF_PANORAMA_PROJECTION_EQUIRECTANGULAR, v->panorama);

	/* Each date with its tag and the zone its text ends in; Date Created, then the packet's own creation date, which is
	   the date digitized - and which exif:DateTimeDigitized, its alias, reads too. */
	DD_EXPECT(t, sources_are(b, v->dates, date_sources, 4));
	{
		const lf_date created = zoned(at(day(2018, 3, 3), 1, 2, 3), 60);
		const lf_date digitized = utc(at(day(2018, 3, 4), 5, 6, 7));
		const lf_date modified = day(2018, 3, 5);
		DD_EXPECT(t, same_date(&v->created, &created));
		DD_EXPECT(t, same_date(&v->digitized, &digitized));
		DD_EXPECT(t, same_date(&v->modified, &modified));
	}
	DD_EXPECT_EQ_I64(t, 2018, v->year);
	DD_EXPECT(t, !lf_properties_states(v, LF_PROPERTY_YEAR));

	/* Text as the packet holds it. */
	DD_EXPECT_STR(t, " Paris ", lft_block_text(b, v->city));
	DD_EXPECT_STR(t, "IDF", lft_block_text(b, v->state));
	DD_EXPECT_STR(t, "France", lft_block_text(b, v->country));
	DD_EXPECT_STR(t, "Credit", lft_block_text(b, v->credit));
	DD_EXPECT_STR(t, "Source", lft_block_text(b, v->source));
	DD_EXPECT_STR(t, "Make", lft_block_text(b, v->camera_make));
	DD_EXPECT_STR(t, "Model", lft_block_text(b, v->camera_model));
	DD_EXPECT(t, v->has_orientation != 0 && v->orientation == 6);
	DD_EXPECT(t, v->has_location != 0 && close_to(v->location.latitude, 51.5 + 0.5 / 60) &&
	                 close_to(v->location.longitude, -(7.0 / 60 + 30.0 / 3600)));
	DD_EXPECT_EQ_U64(t, 0, v->has_altitude);
	DD_EXPECT(t, close_to(v->f_number, 2.8) && close_to(v->exposure_time, 0.004) && close_to(v->focal_length, 50.0));
	DD_EXPECT_EQ_I64(t, 75, v->focal_length_35mm);
	DD_EXPECT_STR(t, "Lens", lft_block_text(b, v->lens));

	/* dm:artist is the artist; a property present but empty states it empty, and clears what is before it. */
	put(m, LF_XMP_NS_DM, "artist", "Performer");
	put(m, LF_XMP_NS_PHOTOSHOP, "Country", "");
	q = props_of_packet(t, m);
	DD_EXPECT_STR(t, "Performer", lft_block_text(&q->block, q->values.artist));
	DD_EXPECT(t, lf_properties_states(&q->values, LF_PROPERTY_COUNTRY) &&
	                 lft_block_text(&q->block, q->values.country).len == 0);

	/* An xmp:CreateDate that is a year alone is the year, and no date; Windows' rating is a percent read in fifths,
	   rounded up. */
	bare = lft_xmp(t);
	put(bare, LF_XMP_NS_XMP, "CreateDate", "2011");
	put(bare, LF_XMP_NS_MICROSOFT_PHOTO, "Rating", "50");
	year_alone = props_of_packet(t, bare);
	DD_EXPECT(t, lf_block_dates(&year_alone->block, year_alone->values.dates).len == 0 &&
	                 !lf_date_valid(&year_alone->values.created));
	DD_EXPECT(t, lf_properties_states(&year_alone->values, LF_PROPERTY_YEAR) && year_alone->values.year == 2011);
	DD_EXPECT_EQ_I64(t, 3, year_alone->values.rating);

	/* A panorama a writer declares without naming its projection. */
	pano = lft_xmp(t);
	put(pano, LF_XMP_NS_GPANO, "UsePanoramaViewer", "True");
	DD_EXPECT_EQ_U64(t, LF_PANORAMA_PROJECTION_UNSPECIFIED, props_of_packet(t, pano)->values.panorama);
	empty_packet = lft_xmp(t);
	DD_EXPECT(t, same_properties(props_of_packet(t, empty_packet), props_of_bytes(t, dd_view_u8_make(NULL, 0))));

	/* A packet's bytes, after the signature a JPEG segment gives them. */
	from_bytes = props_of_bytes(t, lft_cat(2, lft_lit("http://ns.adobe.com/xap/1.0/\0", 29),
	                                       dd_string_bytes(lft_serialized(m, NULL))));
	DD_EXPECT_STR(t, "Performer", lft_block_text(&from_bytes->block, from_bytes->values.artist));
	lft_end(t);
}

static void
a_packet_s_property_in_another_form_than_its_schema_gives_reads_as_none_and_the_rest_of_the_packet_still_reads(
	dd_test* t)
{
	lf_xmp_meta* m;
	lf_xmp_meta* parsed;
	const lf_properties_result* p;
	const lf_properties_result* from_file;
	const lf_properties_data* v;
	const dd_block* b;

	lft_begin(t);
	/* A simple value where the schema has an array or alt-text, as some writers put them, and a struct where it has
	   either. */
	m = lft_xmp(t);
	put(m, LF_XMP_NS_DC, "subject", "red");
	put(m, LF_XMP_NS_EXIF, "UserComment", "A simple comment");
	composite(m, LF_XMP_NS_DC, "title", LF_XMP_VALUE_IS_STRUCT);
	composite(m, LF_XMP_NS_DC, "creator", LF_XMP_VALUE_IS_STRUCT);
	put(m, LF_XMP_NS_PHOTOSHOP, "City", "Paris");
	put(m, LF_XMP_NS_XMP, "Rating", "3");

	p = props_of_packet(t, m);
	b = &p->block;
	v = &p->values;
	DD_EXPECT(t, lf_block_media_texts(b, v->comments).len == 0 && !lf_properties_states(v, LF_PROPERTY_COMMENTS));
	DD_EXPECT(t, lft_block_text(b, v->title).len == 0 && !lf_properties_states(v, LF_PROPERTY_TITLE));
	DD_EXPECT(t, lf_block_ref_list(b, v->keywords).len == 0 && !lf_properties_states(v, LF_PROPERTY_KEYWORDS));
	DD_EXPECT(t, lf_block_ref_list(b, v->creators).len == 0 && !lf_properties_states(v, LF_PROPERTY_CREATORS));
	DD_EXPECT_STR(t, "Paris", lft_block_text(b, v->city));
	DD_EXPECT(t, v->has_rating != 0 && v->rating == 3);

	/* As a file holds them: an alias of an alt-text item given a struct, which parsing moves into the array as it is,
	   as the toolkit moves it. */
	parsed = lft_xmp(t);
	DD_EXPECT(t, parsed != NULL &&
	                 lf_xmp_meta_parse(
						 parsed, dd_string_cstr(
									 "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
									 "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
									 "<rdf:Description rdf:about=\"\" "
									 "xmlns:photoshop=\"http://ns.adobe.com/photoshop/1.0/\" photoshop:City=\"Lyon\">"
									 "<photoshop:Caption rdf:parseType=\"Resource\"><photoshop:Credit>inside"
									 "</photoshop:Credit></photoshop:Caption>"
									 "</rdf:Description></rdf:RDF></x:xmpmeta>")));
	from_file = props_of_packet(t, parsed);
	DD_EXPECT(t, lft_block_text(&from_file->block, from_file->values.description).len == 0 &&
	                 !lf_properties_states(&from_file->values, LF_PROPERTY_DESCRIPTION));
	DD_EXPECT_STR(t, "Lyon", lft_block_text(&from_file->block, from_file->values.city));
	lft_end(t);
}

static void a_packet_s_numbers_read_as_far_as_sscanf_reads_them_and_a_rating_past_the_scale_as_its_end(dd_test* t)
{
	lf_xmp_meta* m;
	lf_xmp_meta* negative;
	const lf_properties_result* large;
	const lf_properties_result* small;

	lft_begin(t);
	m = lft_xmp(t);
	put(m, LF_XMP_NS_EXIF, "FocalLengthIn35mmFilm", "1e10");
	put(m, LF_XMP_NS_EXIF, "FNumber", "28/10 ");
	put(m, LF_XMP_NS_EXIF, "FocalLength", "50/0");
	put(m, LF_XMP_NS_EXIF, "ExposureTime", " 1/ 4");
	put(m, LF_XMP_NS_XMP, "Rating", "1e300");

	large = props_of_packet(t, m);
	DD_EXPECT_EQ_I64(t, 1, large->values.focal_length_35mm);
	DD_EXPECT(t, !lf_properties_states(&large->values, LF_PROPERTY_F_NUMBER) &&
	                 !lf_properties_states(&large->values, LF_PROPERTY_FOCAL_LENGTH));
	DD_EXPECT(t, close_to(large->values.exposure_time, 0.25));
	DD_EXPECT_EQ_I64(t, 1, large->values.rating);

	negative = lft_xmp(t);
	put(negative, LF_XMP_NS_EXIF, "FocalLengthIn35mmFilm", "-35");
	put(negative, LF_XMP_NS_XMP, "Rating", "-7");
	put(negative, LF_XMP_NS_DM, "trackNumber", "-3/12");

	small = props_of_packet(t, negative);
	DD_EXPECT(t, lf_properties_states(&small->values, LF_PROPERTY_FOCAL_LENGTH_35MM) &&
	                 small->values.focal_length_35mm == 0);
	DD_EXPECT_EQ_I64(t, -1, small->values.rating);
	DD_EXPECT(t, small->values.track == 0 && small->values.track_count == 12);
	lft_end(t);
}

static void a_packet_s_face_regions_name_people_and_mark_where_each_face_is_on_the_picture_as_it_is_stored(dd_test* t)
{
	const lf_properties_result* p;
	const lf_properties_result* microsoft;
	const lf_properties_result* both;
	const lf_properties_result* cleared;
	lf_face_region_list faces;
	lf_face_region_list microsoft_faces;
	lf_face_region_list both_faces;
	const dd_block* b;

	lft_begin(t);
	/* Lightroom's form: each area's centre and size as fractions, or as pixels against the dimensions given beside
	   them; a pet's region among the faces; and the people PersonInImage names joining those the regions name, each
	   once whatever its case. */
	p = props_of_face_packet(
		t,
		"<mwg-rs:Regions rdf:parseType=\"Resource\">"
		"<mwg-rs:AppliedToDimensions stDim:w=\"4000\" stDim:h=\"3000\" stDim:unit=\"pixel\"/>"
		"<mwg-rs:RegionList><rdf:Bag>"
		"<rdf:li rdf:parseType=\"Resource\"><mwg-rs:Name> Jane Doe </mwg-rs:Name><mwg-rs:Type>Face</mwg-rs:Type>"
		"<mwg-rs:Area stArea:x=\"0.5\" stArea:y=\"0.25\" stArea:w=\"0.2\" stArea:h=\"0.1\" stArea:unit=\"normalized\"/>"
		"</rdf:li>"
		"<rdf:li rdf:parseType=\"Resource\"><mwg-rs:Name>Rex</mwg-rs:Name><mwg-rs:Type>Pet</mwg-rs:Type>"
		"<mwg-rs:Area stArea:x=\"0.1\" stArea:y=\"0.1\" stArea:w=\"0.1\" stArea:h=\"0.1\" stArea:unit=\"normalized\"/>"
		"</rdf:li>"
		"<rdf:li rdf:parseType=\"Resource\"><mwg-rs:Type>Face</mwg-rs:Type>"
		"<mwg-rs:Area stArea:x=\"2000\" stArea:y=\"1500\" stArea:w=\"400\" stArea:h=\"300\" stArea:unit=\"pixel\"/>"
		"</rdf:li>"
		"<rdf:li rdf:parseType=\"Resource\"><mwg-rs:Name>John Smith</mwg-rs:Name><mwg-rs:Type>Face</mwg-rs:Type>"
		"<mwg-rs:Area stArea:x=\"0.5\" stArea:y=\"0.5\" stArea:w=\"0\" stArea:h=\"0.1\"/></rdf:li>"
		"</rdf:Bag></mwg-rs:RegionList></mwg-rs:Regions>"
		"<Iptc4xmpExt:PersonInImage><rdf:Bag><rdf:li>jane doe</rdf:li><rdf:li> Ann Lee</rdf:li></rdf:Bag>"
		"</Iptc4xmpExt:PersonInImage>");
	b = &p->block;
	faces = lf_block_face_regions(b, p->values.faces);
	DD_EXPECT(t, lf_properties_states(&p->values, LF_PROPERTY_PEOPLE));
	(void)lft_texts_are(t, b, p->values.people, 3, "Jane Doe", "John Smith", "Ann Lee");
	if (DD_EXPECT_EQ_U64(t, 3, faces.len))
	{
		DD_EXPECT_STR(t, "Jane Doe", lft_block_text(b, faces.p[0].name));
		DD_EXPECT(t, near_area(&faces.p[0], 0.4, 0.2, 0.2, 0.1));
		DD_EXPECT(t, lft_block_text(b, faces.p[1].name).len == 0 && near_area(&faces.p[1], 0.45, 0.45, 0.1, 0.1));
		DD_EXPECT(t, dd_string_eq(lft_block_text(b, faces.p[2].name), dd_string_cstr("John Smith")) &&
		                 faces.p[2].has_area == 0);
	}
	DD_EXPECT(t, p->values.faces_width == 4000 && p->values.faces_height == 3000);

	/* Windows Photo Gallery's form, read where no Metadata Working Group face is: the left, the top, the width and the
	   height, with no dimensions beside them. */
	microsoft = props_of_face_packet(
		t, "<mwg-rs:Regions rdf:parseType=\"Resource\"><mwg-rs:RegionList><rdf:Bag>"
		   "<rdf:li rdf:parseType=\"Resource\"><mwg-rs:Name>Rex</mwg-rs:Name><mwg-rs:Type>Pet</mwg-rs:Type></rdf:li>"
		   "</rdf:Bag></mwg-rs:RegionList></mwg-rs:Regions>"
		   "<MP:RegionInfo rdf:parseType=\"Resource\"><MPRI:Regions><rdf:Bag>"
		   "<rdf:li MPReg:PersonDisplayName=\"Jane Doe\" MPReg:Rectangle=\"0.25, 0.5, 0.125, 0.25\"/>"
		   "<rdf:li MPReg:Rectangle=\"0.1,0.1,0.1\"/>"
		   "</rdf:Bag></MPRI:Regions></MP:RegionInfo>");
	microsoft_faces = lf_block_face_regions(&microsoft->block, microsoft->values.faces);
	(void)lft_texts_are(t, &microsoft->block, microsoft->values.people, 1, "Jane Doe");
	if (DD_EXPECT_EQ_U64(t, 2, microsoft_faces.len))
	{
		DD_EXPECT(t, near_area(&microsoft_faces.p[0], 0.25, 0.5, 0.125, 0.25));
		DD_EXPECT(t, lft_block_text(&microsoft->block, microsoft_faces.p[1].name).len == 0 &&
		                 microsoft_faces.p[1].has_area == 0);
	}
	DD_EXPECT(t, microsoft->values.faces_width == 0 && microsoft->values.faces_height == 0);

	/* A packet holding both says who is in the picture by the Metadata Working Group's regions alone. */
	both = props_of_face_packet(
		t,
		"<mwg-rs:Regions rdf:parseType=\"Resource\"><mwg-rs:RegionList><rdf:Bag>"
		"<rdf:li rdf:parseType=\"Resource\"><mwg-rs:Name>New Name</mwg-rs:Name><mwg-rs:Type>Face</mwg-rs:Type></rdf:li>"
		"</rdf:Bag></mwg-rs:RegionList></mwg-rs:Regions>"
		"<MP:RegionInfo rdf:parseType=\"Resource\"><MPRI:Regions><rdf:Bag>"
		"<rdf:li MPReg:PersonDisplayName=\"Old Name\" MPReg:Rectangle=\"0.25, 0.5, 0.125, 0.25\"/>"
		"</rdf:Bag></MPRI:Regions></MP:RegionInfo>");
	both_faces = lf_block_face_regions(&both->block, both->values.faces);
	(void)lft_texts_are(t, &both->block, both->values.people, 1, "New Name");
	DD_EXPECT(t, both_faces.len == 1 && both_faces.p[0].has_area == 0);

	/* Regions present but empty state that nobody is named; a packet without them states nothing. */
	cleared = props_of_face_packet(t, "<mwg-rs:Regions rdf:parseType=\"Resource\"><mwg-rs:RegionList><rdf:Bag/>"
	                                  "</mwg-rs:RegionList></mwg-rs:Regions>");
	DD_EXPECT(t, lf_properties_states(&cleared->values, LF_PROPERTY_PEOPLE) && cleared->values.faces.count == 0 &&
	                 lf_block_face_regions(&cleared->block, cleared->values.faces).len == 0 &&
	                 lf_block_ref_list(&cleared->block, cleared->values.people).len == 0);
	DD_EXPECT(t, !lf_properties_states(&props_of_face_packet(t, "")->values, LF_PROPERTY_PEOPLE));
	lft_end(t);
}

static void a_block_read_over_others_replaces_what_it_states_joins_what_it_joins_and_keeps_every_date(dd_test* t)
{
	static const uint32_t date_sources[3] = {LF_DATE_SOURCE_EXIF_ORIGINAL, LF_DATE_SOURCE_IPTC_CREATED,
	                                         LF_DATE_SOURCE_XMP_PHOTOSHOP_CREATED};
	built_block full_block;
	built_block empty_block;
	built_block first_block;
	built_block later_block;
	built_block exif_block;
	built_block iptc_block;
	lf_properties_result root;
	lf_exif_metadata exif;
	lf_iptc_fields iptc;
	dd_ref keywords[2];
	dd_ref bylines[2];
	const lf_properties_result* full;
	const lf_properties_result* empty;
	const lf_properties_result* first;
	const lf_properties_result* photo;
	const lf_properties_result* all;
	lf_xmp_meta* packet;

	lft_begin(t);
	full_block = built_begin(sizeof root);
	memset(&root, 0, sizeof root);
	fill_every_property(&full_block, &root);
	full = built_properties(&full_block, &root);

	empty_block = built_begin(sizeof root);
	memset(&root, 0, sizeof root);
	empty = merge(t, built_properties(&empty_block, &root), full);
	DD_EXPECT(t, full != NULL && same_properties(empty, full));

	/* What a later block states stands, even empty; what it does not state stays. */
	first_block = built_begin(sizeof root);
	memset(&root, 0, sizeof root);
	root.values.title = built_text(&first_block, "first title");
	root.values.album = built_text(&first_block, "first album");
	root.values.stated = (UINT64_C(1) << LF_PROPERTY_TITLE) | (UINT64_C(1) << LF_PROPERTY_ALBUM);
	first = built_properties(&first_block, &root);

	later_block = built_begin(sizeof root);
	memset(&root, 0, sizeof root);
	root.values.rating = 0;
	root.values.stated = (UINT64_C(1) << LF_PROPERTY_TITLE) | (UINT64_C(1) << LF_PROPERTY_RATING);
	first = merge(t, first, built_properties(&later_block, &root));
	DD_EXPECT(t, lft_block_text(&first->block, first->values.title).len == 0 &&
	                 lf_properties_states(&first->values, LF_PROPERTY_TITLE));
	DD_EXPECT_STR(t, "first album", lft_block_text(&first->block, first->values.album));
	DD_EXPECT_EQ_I64(t, 0, first->values.rating);

	/* IPTC's keywords join those before them, sorted and each once whatever its case; its by-lines join the artist's
	   names, after them. */
	exif_block = built_begin(sizeof exif);
	memset(&exif, 0, sizeof exif);
	exif.data.keywords = built_text(&exif_block, "beach;Holiday");
	exif.data.artist = built_text(&exif_block, "Jane Doe");
	exif.data.original.text = built_text(&exif_block, "2010:01:02 03:04:05");
	iptc_block = built_begin(sizeof iptc);
	memset(&iptc, 0, sizeof iptc);
	keywords[0] = built_text(&iptc_block, "holiday");
	keywords[1] = built_text(&iptc_block, "Alps");
	iptc.keywords = built_refs(&iptc_block, keywords, 2);
	bylines[0] = built_text(&iptc_block, "John Smith");
	bylines[1] = built_text(&iptc_block, "jane doe");
	iptc.bylines = built_refs(&iptc_block, bylines, 2);
	iptc.date_created = built_text(&iptc_block, "20110101");

	photo = merge(t, props_of_exif(t, built_exif(&exif_block, &exif)),
	              props_of_iptc(t, built_iptc(&iptc_block, &iptc)));
	(void)lft_texts_are(t, &photo->block, photo->values.keywords, 3, "Alps", "beach", "holiday");
	DD_EXPECT_STR(t, "Jane Doe; John Smith", lft_block_text(&photo->block, photo->values.artist));

	/* Every date is kept, and created settles on the first by the ladder, not on the block read last. */
	packet = lft_xmp(t);
	put(packet, LF_XMP_NS_PHOTOSHOP, "DateCreated", "2012-01-01T00:00:00");
	append(packet, LF_XMP_NS_DC, "subject", LF_XMP_VALUE_IS_ARRAY, "packet");
	all = merge(t, photo, props_of_packet(t, packet));
	DD_EXPECT(t, sources_are(&all->block, all->values.dates, date_sources, 3));
	{
		const lf_date created = at(day(2010, 1, 2), 3, 4, 5);
		DD_EXPECT(t, same_date(&all->values.created, &created));
	}
	DD_EXPECT_EQ_I64(t, 2010, all->values.year);
	(void)lft_texts_are(t, &all->block, all->values.keywords, 1, "packet");
	lft_end(t);
}

/* The file planned with the update and written, in the test's arena; empty, with the test failed, where it could not
   be. */
static dd_view_u8 updated(dd_test* t, dd_view_u8 original, const lf_metadata_update* update)
{
	lf_write_plan plan;
	lft_mfile out;

	memset(&plan, 0, sizeof plan);
	(void)lf_plan_update(lft_reader(original), update, lft_alloc(), lft_scratch(), lft_arena(), &plan, NULL);
	if (!DD_EXPECT(t, lf_write_plan_ok(&plan)))
	{
		return dd_view_u8_make(NULL, 0);
	}
	lft_mfile_init(&out, dd_view_u8_make(NULL, 0));
	if (!DD_EXPECT_OK(t, lf_write_updated(lft_reader(original), &plan, lft_alloc(), lft_scratch(), &out.writer, NULL)))
	{
		return dd_view_u8_make(NULL, 0);
	}
	return lft_mfile_bytes(&out);
}

static void a_file_s_properties_are_what_its_exif_and_iptc_state_under_what_its_packet_states(dd_test* t)
{
	lft_buf j;
	lf_xmp_meta* packet;
	lf_metadata_update u;
	dd_view_u8 file;
	dd_view_u8 partial_file;
	dd_view_u8 mismatched_file;
	const lf_properties_result* p;
	const lf_properties_result* partial;
	const lf_properties_result* q;
	const lf_properties_result* not_read;
	const lf_properties_result* tiny;
	const lf_properties_result* failed;
	const lf_scan_parts* scanned = NULL;
	const lf_properties_result* from_scan = NULL;
	lft_failing_file unreadable;
	dd_pack pack;

	lft_begin(t);
	/* A JPEG whose edit wrote the packet and, beside it, EXIF and IPTC: each block holds one value of its own. */
	j = lft_builder();
	lft_put(&j, lft_u8s(2, 0xFF, 0xD8));
	lft_put(&j, lft_u8s(13, 0xFF, 0xC0, 0, 11, 8, 0, 48, 0, 64, 1, 1, 0x11, 0));
	lft_put(&j, lft_u8s(10, 0xFF, 0xDA, 0, 8, 1, 1, 0, 0, 63, 0));
	lft_put_zeros(&j, 16);
	lft_put(&j, lft_u8s(2, 0xFF, 0xD9));

	packet = lft_xmp(t);
	localized(packet, LF_XMP_NS_DC, "title", "x-default", "From the packet");

	memset(&u, 0, sizeof u);
	u.xmp = packet;
	u.legacy.has_title = true;
	u.legacy.title = dd_string_cstr("From the legacy blocks");
	u.legacy.has_description = true;
	u.legacy.description = dd_string_cstr("Only outside the packet");
	u.legacy.has_city = true;
	u.legacy.city = dd_string_cstr("Only in IPTC");

	file = updated(t, lft_buf_view(&j), &u);
	p = props_of_file(t, lft_reader(file));
	DD_EXPECT(t, lf_properties_result_ok(p));
	DD_EXPECT_STR(t, "From the packet", lft_block_text(&p->block, p->values.title));
	DD_EXPECT_STR(t, "Only outside the packet", lft_block_text(&p->block, p->values.description));
	DD_EXPECT_STR(t, "Only in IPTC", lft_block_text(&p->block, p->values.city));

	pack = lft_pack();
	if (DD_EXPECT_OK(t, lf_scan_pack(lft_reader(file), NULL, lft_scratch(), &pack, &scanned, NULL)) && scanned != NULL)
	{
		pack = lft_pack();
		DD_EXPECT(t, lf_read_properties_scanned(scanned, lft_scratch(), &pack, &from_scan, NULL) == DD_OK &&
		                 from_scan != NULL && same_properties(from_scan, p));
	}

	/* The same file with a malformed packet: the values the other blocks give are kept, and the packet's failure is the
	   result's error. */
	partial_file = with_xmp_payload(
		file, lft_xmp_app1("<rdf:Description rdf:about='' xmlns:photoshop='http://ns.adobe.com/photoshop/1.0/'>"
	                       "<photoshop:Caption xml:lang='fr'>Quai</photoshop:Caption></rdf:Description>"));
	partial = props_of_file(t, lft_reader(partial_file));
	DD_EXPECT(t, partial != &no_props && !lf_properties_result_ok(partial));
	DD_EXPECT_STATUS(t, DD_MALFORMED, lf_error_record_status(&partial->error));
	DD_EXPECT_STR(t, "Only in IPTC", lft_block_text(&partial->block, partial->values.city));

	/* A property the packet states in another form than its schema gives costs the file nothing else. */
	put(packet, LF_XMP_NS_DC, "subject", "simple");
	put(packet, LF_XMP_NS_EXIF, "UserComment", "A simple comment");
	mismatched_file = updated(t, lft_buf_view(&j), &u);
	q = props_of_file(t, lft_reader(mismatched_file));
	DD_EXPECT(t, lf_properties_result_ok(q));
	DD_EXPECT_STR(t, "From the packet", lft_block_text(&q->block, q->values.title));
	DD_EXPECT_STR(t, "Only outside the packet", lft_block_text(&q->block, q->values.description));
	DD_EXPECT_STR(t, "Only in IPTC", lft_block_text(&q->block, q->values.city));

	/* Not a file libfiles reads, and too short to be one: no properties. */
	not_read = props_of_file(t, lft_reader(lft_str("plain text, not a picture or a recording at all")));
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, lf_error_record_status(&not_read->error));
	tiny = props_of_file(t, lft_reader(lft_u8s(2, 0xFF, 0xD8)));
	DD_EXPECT_STATUS(t, DD_TRUNCATED, lf_error_record_status(&tiny->error));
	lft_failing_file_init(&unreadable, lft_zeros(64), 0);
	failed = props_of_file(t, &unreadable.reader);
	DD_EXPECT_STATUS(t, DD_IO, lf_error_record_status(&failed->error));
	lft_end(t);
}

static const dd_test_case properties_cases[] = {
	{"read_file", read_file},
	{"read_scanned", read_scanned},
	{"blocks_overlaid", blocks_overlaid},
	{"recording_tags", recording_tags},
	{"unreadable_packet_states_nothing", unreadable_packet_states_nothing},
	{"read_refuse_each", read_refuse_each},
	{"exif_reads_into_properties_by_the_table_with_what_it_states",
     exif_reads_into_properties_by_the_table_with_what_it_states},
	{"a_photo_s_date_reads_in_the_forms_cameras_and_editors_write_and_a_clock_never_set_reads_as_none",
     a_photo_s_date_reads_in_the_forms_cameras_and_editors_write_and_a_clock_never_set_reads_as_none},
	{"iptc_reads_into_properties_by_the_table_joining_its_keywords_and_by_lines",
     iptc_reads_into_properties_by_the_table_joining_its_keywords_and_by_lines},
	{"xmp_reads_into_properties_by_the_table_a_property_present_stating_it_even_empty",
     xmp_reads_into_properties_by_the_table_a_property_present_stating_it_even_empty},
	{"a_packet_s_property_in_another_form_than_its_schema_gives_reads_as_none_and_the_rest_of_the_packet_still_reads",
     a_packet_s_property_in_another_form_than_its_schema_gives_reads_as_none_and_the_rest_of_the_packet_still_reads},
	{"a_packet_s_numbers_read_as_far_as_sscanf_reads_them_and_a_rating_past_the_scale_as_its_end",
     a_packet_s_numbers_read_as_far_as_sscanf_reads_them_and_a_rating_past_the_scale_as_its_end},
	{"a_packet_s_face_regions_name_people_and_mark_where_each_face_is_on_the_picture_as_it_is_stored",
     a_packet_s_face_regions_name_people_and_mark_where_each_face_is_on_the_picture_as_it_is_stored},
	{"a_block_read_over_others_replaces_what_it_states_joins_what_it_joins_and_keeps_every_date",
     a_block_read_over_others_replaces_what_it_states_joins_what_it_joins_and_keeps_every_date},
	{"a_file_s_properties_are_what_its_exif_and_iptc_state_under_what_its_packet_states",
     a_file_s_properties_are_what_its_exif_and_iptc_state_under_what_its_packet_states},
};

const dd_test_suite lf_properties_suite = {"properties", properties_cases,
                                           sizeof properties_cases / sizeof properties_cases[0]};
