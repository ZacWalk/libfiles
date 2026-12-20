// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What libfiles writes into a JPEG beside its pixels, needing no codec: a source's descriptive segments
// carried into its re-encoding, upright and of its new size, and its header read alone; a gain map attached after a
// primary, signalled as its own metadata asks and found there, the signal given up where scratch runs out; a JPEG
// marked a gain map as Ultra HDR does and its metadata read back in either scheme; and whether a scan says a JPEG
// carries one. The files are built byte by byte with lf_test_support's JPEG builders.

#include "gain_map_internal.h"
#include "lf_encode_support.h"
#include "lf_test_support.h"
#include "scan_internal.h"

#include "libfiles/encode.h"
#include "libfiles/scan.h"
#include "libfiles/xmp.h"

#include <string.h>

static const dd_string hdrgm_ns = DD_STR("http://ns.adobe.com/hdr-gain-map/1.0/");
static const dd_string container_ns = DD_STR("http://ns.google.com/photos/1.0/container/");
static const dd_string item_ns = DD_STR("http://ns.google.com/photos/1.0/container/item/");
/* The signatures with their terminating NULs, which are part of them. */
static const char mpf_signature[] = "MPF";
static const char iso_signature[] = "urn:iso:std:iso:ts:21496:-1";
static const char xmp_identifier[] = "http://ns.adobe.com/xap/1.0/";
static const char jfif_payload[] = "JFIF\0\x01\x02\0\0\x01\0\x01\0\0";

enum
{
	SEGMENTS_CAP = 64,
	MPF_SIGNATURE_BYTES = sizeof mpf_signature,
	ISO_SIGNATURE_BYTES = sizeof iso_signature,
	XMP_IDENTIFIER_BYTES = sizeof xmp_identifier,
	JFIF_PAYLOAD_BYTES = sizeof jfif_payload - 1,
	BUDGET_LEAST = 1024,
	BUDGET_MOST = 64 * 1024,
	BUDGET_STEP = 256
};

/* ---- Building and reading
   ------------------------------------------------------------------------------------------ */

/* A marker segment: 0xFF, the marker, a length that counts itself, the payload. */
static void put_segment(lft_buf* b, uint32_t marker, dd_view_u8 payload)
{
	lft_put_u8(b, 0xFF);
	lft_put_u8(b, marker);
	lft_put_be16(b, (uint32_t)(payload.len + 2));
	lft_put(b, payload);
}

static lft_segment segment_of(uint32_t marker, dd_view_u8 payload)
{
	lft_segment s;

	s.marker = marker;
	s.payload = payload;
	return s;
}

/* A JPEG of the segments, as lft_jpeg_of lays it out, with its usual fill, 0x11. */
static dd_view_u8 jpeg_of(const lft_segment* segments, size_t count)
{
	return lft_jpeg_of(segments, count, 0x11);
}

static dd_view_u8 jfif(void)
{
	return lft_lit(jfif_payload, JFIF_PAYLOAD_BYTES);
}

/* Text in the test's arena, terminated, for the builders that take a C string. */
static const char* cstr_of(dd_string s)
{
	lft_buf b = lft_builder();

	lft_put(&b, dd_string_bytes(s));
	lft_put_u8(&b, 0);
	return b.p != NULL ? (const char*)b.p : "";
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

typedef struct segment_list
{
	lft_segment p[SEGMENTS_CAP];
	size_t len;
} segment_list;

static void segments_of(dd_view_u8 jpeg, segment_list* out)
{
	const size_t count = lft_jpeg_segments(jpeg, out->p, SEGMENTS_CAP);

	out->len = count < SEGMENTS_CAP ? count : SEGMENTS_CAP;
}

/* The APP2 segments a JPEG holds that begin with a signature: how many, and the first. */
static size_t app2_segments(dd_view_u8 jpeg, const char* signature, size_t n, dd_view_u8* first)
{
	segment_list segments;
	size_t found = 0;
	size_t i;

	segments_of(jpeg, &segments);
	for (i = 0; i < segments.len; ++i)
	{
		if (segments.p[i].marker == 0xE2 && lfe_starts_with(segments.p[i].payload, signature, n))
		{
			if (found == 0 && first != NULL)
			{
				*first = segments.p[i].payload;
			}
			found += 1;
		}
	}
	return found;
}

/* What a call wrote into a memory file in the test's arena, whatever it returned. */
typedef struct written
{
	dd_status status;
	dd_view_u8 data;
	dd_error error;
} written;

static void write_begin(dd_memory_file* file, dd_file_writer* writer, written* out)
{
	memset(out, 0, sizeof *out);
	dd_memory_file_growable(file, lft_arena());
	*writer = dd_memory_file_writer(file);
}

static void write_end(const dd_memory_file* file, dd_status status, written* out)
{
	out->status = status;
	out->data = dd_memory_file_bytes(file);
}

/* What a call wrote where it succeeded; empty where it failed. */
static dd_view_u8 written_ok(const written* w)
{
	return w->status == DD_OK ? w->data : dd_view_u8_make(NULL, 0);
}

static dd_view_u8 header_of(dd_test* t, dd_view_u8 jpeg)
{
	dd_memory_file file;
	dd_file_writer writer;
	written out;

	write_begin(&file, &writer, &out);
	write_end(&file, lf_read_jpeg_header(lft_reader(jpeg), t->alloc, NULL, &writer, &out.error), &out);
	return written_ok(&out);
}

static written carry_with(dd_test* t, dd_view_u8 source, dd_view_u8 encoded, uint32_t width, uint32_t height,
                          dd_arena* scratch)
{
	dd_memory_file file;
	dd_file_writer writer;
	written out;

	write_begin(&file, &writer, &out);
	write_end(&file, lf_carry_jpeg_metadata(source, encoded, width, height, t->alloc, scratch, &writer, &out.error),
	          &out);
	return out;
}

static dd_view_u8 carry(dd_test* t, dd_view_u8 source, dd_view_u8 encoded, uint32_t width, uint32_t height)
{
	const written out = carry_with(t, source, encoded, width, height, NULL);

	return written_ok(&out);
}

static written attach_with(dd_test* t, dd_view_u8 primary, dd_view_u8 gain_map, dd_arena* scratch)
{
	dd_memory_file file;
	dd_file_writer writer;
	written out;

	write_begin(&file, &writer, &out);
	write_end(&file, lf_attach_jpeg_gain_map(primary, gain_map, t->alloc, scratch, &writer, &out.error), &out);
	return out;
}

static dd_view_u8 attach_gain_map(dd_test* t, dd_view_u8 primary, dd_view_u8 gain_map)
{
	const written out = attach_with(t, primary, gain_map, NULL);

	return written_ok(&out);
}

static dd_view_u8 mark_gain_map(dd_test* t, dd_view_u8 jpeg, const lf_gain_map_metadata* metadata)
{
	dd_memory_file file;
	dd_file_writer writer;
	written out;

	write_begin(&file, &writer, &out);
	write_end(&file, lf_mark_jpeg_gain_map(jpeg, metadata, t->alloc, NULL, &writer, &out.error), &out);
	return written_ok(&out);
}

static bool read_gain_map(dd_view_u8 jpeg, lf_gain_map_metadata* out)
{
	*out = lf_gain_map_metadata_default();
	return lf_read_jpeg_gain_map_metadata(jpeg, lft_scratch(), out);
}

static bool same_gain_map(const lf_gain_map_metadata* a, const lf_gain_map_metadata* b)
{
	size_t c;

	if (a->base_headroom != b->base_headroom || a->alternate_headroom != b->alternate_headroom ||
	    a->use_base_colour_space != b->use_base_colour_space)
	{
		return false;
	}
	for (c = 0; c < 3; ++c)
	{
		if (a->gain_min[c] != b->gain_min[c] || a->gain_max[c] != b->gain_max[c] || a->gamma[c] != b->gamma[c] ||
		    a->base_offset[c] != b->base_offset[c] || a->alternate_offset[c] != b->alternate_offset[c])
		{
			return false;
		}
	}
	return true;
}

/* The XMP packet a JPEG's primary carries, parsed; an empty packet where it has none. */
static lf_xmp_meta* primary_packet(dd_test* t, dd_view_u8 jpeg)
{
	const lf_packet_result* packet = lft_read_packet(t, jpeg);
	const dd_string text = packet != NULL ? lft_block_text(&packet->block, packet->packet) : dd_string_make(NULL, 0);

	return lft_xmp_parsed(t, text);
}

static bool exists(lf_xmp_meta* meta, dd_string schema, const char* path)
{
	return meta != NULL && lf_xmp_exists(meta, schema, dd_string_cstr(path));
}

/* A field of the item-th entry of a Container directory, with the packet's own prefixes. */
static dd_string directory_field(lf_xmp_meta* meta, uint64_t item, const char* field)
{
	dd_string container;
	dd_string item_prefix;
	dd_string value = dd_string_make(NULL, 0);
	lft_buf path = lft_builder();

	if (meta == NULL)
	{
		return value;
	}
	container = lf_xmp_register_namespace(meta, container_ns, (dd_string)DD_STR("Container"));
	item_prefix = lf_xmp_register_namespace(meta, item_ns, (dd_string)DD_STR("Item"));
	lft_put_text(&path, "Directory[");
	lft_put(&path, dd_string_bytes(lft_u64_text(item)));
	lft_put_text(&path, "]/");
	lft_put(&path, dd_string_bytes(container));
	lft_put_text(&path, "Item/");
	lft_put(&path, dd_string_bytes(item_prefix));
	lft_put_text(&path, field);
	(void)lf_xmp_get_property(meta, container_ns, dd_string_of_bytes(lft_buf_view(&path)), &value, NULL);
	return value;
}

/* The primary's XMP payload; false where it has no XMP. */
static bool xmp_payload_of(dd_view_u8 jpeg, dd_view_u8* out)
{
	segment_list segments;
	size_t i;

	segments_of(jpeg, &segments);
	for (i = 0; i < segments.len; ++i)
	{
		if (segments.p[i].marker == 0xE1 &&
		    lfe_starts_with(segments.p[i].payload, xmp_identifier, XMP_IDENTIFIER_BYTES))
		{
			*out = segments.p[i].payload;
			return true;
		}
	}
	return false;
}

/* The attached JPEG with its gain map's XMP signal left out: the primary's packet as it was, or none where it had
   none. Every other segment, and the picture, is as the attach wrote it. */
static dd_view_u8 without_signal(dd_view_u8 attached, bool has_original, dd_view_u8 original)
{
	lft_buf out = lft_builder();
	size_t at = 2;

	lft_put_u8(&out, 0xFF);
	lft_put_u8(&out, 0xD8);
	while (at + 4 <= attached.len && attached.p[at] == 0xFF && attached.p[at + 1] != 0xDA)
	{
		const size_t length = (size_t)attached.p[at + 2] << 8 | attached.p[at + 3];
		const bool is_xmp = attached.p[at + 1] == 0xE1 && length >= 2 + XMP_IDENTIFIER_BYTES &&
		                    at + 4 + XMP_IDENTIFIER_BYTES <= attached.len &&
		                    memcmp(attached.p + at + 4, xmp_identifier, XMP_IDENTIFIER_BYTES) == 0;

		if (!is_xmp)
		{
			lft_put(&out, lft_cut(lft_from(attached, at), 2 + length));
		}
		else if (has_original)
		{
			put_segment(&out, 0xE1, original);
		}
		at += 2 + length;
	}
	lft_put(&out, lft_from(attached, at));
	return lft_buf_view(&out);
}

/* The attached JPEG as the attach writes it with the gain map's XMP signal not made: the signal left out, and the
   multi-picture index recomputed for the layout that remains. The index's size does not change, so it is patched where
   it lies. */
static dd_view_u8 unsignalled_attach(dd_test* t, dd_view_u8 attached, dd_view_u8 gain_map, bool has_original,
                                     dd_view_u8 original)
{
	const dd_slice_u8 out = lft_dup(without_signal(attached, has_original, original));
	const size_t index = find(lft_view(out), lft_lit(mpf_signature, MPF_SIGNATURE_BYTES));
	dd_view_u8 payload;
	size_t at;
	size_t length;

	if (!DD_EXPECT(t, index != SIZE_MAX && index >= 2))
	{
		return lft_view(out);
	}
	at = index + MPF_SIGNATURE_BYTES;
	payload = lf_make_mpf_payload(out.len - gain_map.len, gain_map.len, at, lft_scratch());
	length = ((size_t)out.p[at - 6] << 8 | out.p[at - 5]) - 2;
	if (DD_EXPECT_EQ_U64(t, length, payload.len) && index + payload.len <= out.len)
	{
		memcpy(out.p + index, payload.p, payload.len);
	}
	return lft_view(out);
}

/* A carry or an attach, made in fixed scratches. */
typedef struct budget_call
{
	bool carry;
	dd_view_u8 first;
	dd_view_u8 second;
} budget_call;

/* The call in fixed scratches of 1 KB to 64 KB, 256 bytes apart. Each refuses - DD_LIMIT, nothing written - or writes
   the whole file, or the file without the gain map's optional signal; and some budget, too little for the signal and
   enough for the rest, writes it without. The sweep finds such budgets whatever the scratch's use. */
static void expect_signal_given_up(dd_test* t, const budget_call* call, dd_view_u8 whole, dd_view_u8 unsignalled)
{
	uint8_t* memory = (uint8_t*)dd_alloc(t->alloc, BUDGET_MOST);
	size_t budget;
	uint64_t given_up = 0;
	uint64_t unexpected = 0;

	if (!DD_EXPECT(t, memory != NULL))
	{
		return;
	}
	for (budget = BUDGET_LEAST; budget <= BUDGET_MOST; budget += BUDGET_STEP)
	{
		dd_arena scratch;
		written out;

		dd_arena_init(&scratch, dd_slice_u8_make(memory, budget));
		out = call->carry ? carry_with(t, call->first, call->second, 640, 480, &scratch)
		                  : attach_with(t, call->first, call->second, &scratch);
		if (out.status == DD_OK && lft_same(out.data, unsignalled))
		{
			given_up += 1;
		}
		else if (!(out.status == DD_OK && lft_same(out.data, whole)) && !(out.status == DD_LIMIT && out.data.len == 0))
		{
			unexpected += 1;
		}
	}
	dd_free(t->alloc, memory, BUDGET_MOST);
	DD_EXPECT_EQ_U64(t, 0, unexpected);
	DD_EXPECT(t, given_up != 0);
}

/* A file that remembers how far into it anything was read. */
typedef struct furthest_reader
{
	dd_view_u8 data;
	uint64_t furthest;
	dd_file_reader reader;
} furthest_reader;

static uint64_t furthest_size(void* ctx)
{
	return (uint64_t)((const furthest_reader*)ctx)->data.len;
}

static dd_status furthest_read(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	furthest_reader* r = (furthest_reader*)ctx;
	size_t n = 0;

	if (offset < r->data.len)
	{
		const size_t left = r->data.len - (size_t)offset;
		n = out.len < left ? out.len : left;
		memcpy(out.p, r->data.p + offset, n);
		if (offset + n > r->furthest)
		{
			r->furthest = offset + n;
		}
	}
	*got = n;
	return DD_OK;
}

static void furthest_reader_init(furthest_reader* r, dd_view_u8 data)
{
	r->data = data;
	r->furthest = 0;
	r->reader.size = furthest_size;
	r->reader.read_at = furthest_read;
	r->reader.ctx = r;
}

/* Whether a scan at an intent says the file carries a gain map. */
static bool scan_says_gain_map(dd_test* t, dd_view_u8 file, lf_scan_intent intent)
{
	const lf_scan_options options = lft_options(intent);

	return (lft_scan(t, file, &options).flags & LF_SCAN_GAIN_MAP) != 0;
}

/* The same through blocks of 16 bytes, with how far the scan read. */
static bool scan_in_blocks_says_gain_map(dd_test* t, dd_view_u8 file, uint64_t* furthest)
{
	furthest_reader r;
	lf_scan_record record;
	dd_error error;

	furthest_reader_init(&r, file);
	memset(&record, 0, sizeof record);
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, lf_scan_with_block_size(&r.reader, 16, NULL, lft_scratch(), &record, &error));
	*furthest = r.furthest;
	return (record.flags & LF_SCAN_GAIN_MAP) != 0;
}

/* A primary whose multi-picture index lists second after it, as Apple writes one, saying nothing more itself. */
static dd_view_u8 listing_after(dd_view_u8 second)
{
	lft_segment index = segment_of(0xE2, lf_make_mpf_payload(0, second.len, 10, lft_scratch()));
	const dd_view_u8 first = jpeg_of(&index, 1);

	index.payload = lf_make_mpf_payload(first.len, second.len, 10, lft_scratch());
	return lft_cat(2, jpeg_of(&index, 1), second);
}

/* A gain map with Adobe's XMP and ISO 21496-1's metadata. */
static dd_view_u8 adobe_and_iso_gain_map(void)
{
	lft_segment segments[2];

	segments[0] = segment_of(0xE1, lft_xmp_app1(lft_gain_map_description));
	segments[1] = segment_of(0xE2, lft_iso_gain_map_app2(lft_u8s(7, 0, 0, 0, 1, 7, 7, 7)));
	return lft_jpeg_of(segments, 2, 0x22);
}

/* The description with text put in before a marker in it, terminated. */
static const char* insert_before(dd_string description, const char* marker, const char* text)
{
	const dd_view_u8 whole = dd_string_bytes(description);
	const size_t at = find(whole, lft_str(marker));
	lft_buf b = lft_builder();

	if (at == SIZE_MAX)
	{
		return cstr_of(description);
	}
	lft_put(&b, lft_cut(whole, at));
	lft_put_text(&b, text);
	lft_put(&b, lft_from(whole, at));
	lft_put_u8(&b, 0);
	return b.p != NULL ? (const char*)b.p : "";
}

/* ---- Carrying segments into a re-encoding
   ------------------------------------------------------------------------- */

static void jpeg_carries_its_descriptive_segments_into_its_re_encoding_upright_and_of_its_new_size(dd_test* t)
{
	/* Orientation 6, in IFD0 alone; and XMP stating it twice over. */
	static const char exif_text[] = "Exif\0\0II*\0\x08\0\0\0\x01\0\x12\x01\x03\0\x01\0\0\0\x06\0\0\0\0\0\0\0";
	dd_view_u8 exif;
	dd_view_u8 xmp_id;
	dd_view_u8 xmp_body;
	dd_view_u8 upright_body;
	dd_view_u8 source_scan;
	dd_view_u8 scan;
	lft_buf source;
	lft_buf encoded;
	lft_buf expected;
	dd_slice_u8 upright;
	dd_view_u8 header;

	lft_begin(t);
	exif = lft_lit(exif_text, sizeof exif_text - 1);
	xmp_id = lft_lit(xmp_identifier, XMP_IDENTIFIER_BYTES);
	xmp_body = lft_str("<x:xmpmeta tiff:Orientation=\"6\"><tiff:Orientation>8</tiff:Orientation></x:xmpmeta>");
	upright_body = lft_str("<x:xmpmeta tiff:Orientation=\"1\"><tiff:Orientation>1</tiff:Orientation></x:xmpmeta>");
	source_scan = lft_u8s(8, 0xFF, 0xDA, 0x00, 0x02, 0x11, 0x22, 0xFF, 0xD9);
	scan = lft_u8s(8, 0xFF, 0xDA, 0x00, 0x02, 0x33, 0x44, 0xFF, 0xD9);
	source = lft_builder();
	lft_put_u8(&source, 0xFF);
	lft_put_u8(&source, 0xD8);
	put_segment(&source, 0xE0, lft_lit("JFIF\0\x01\x02\x01\0\x48\0\x48\x02\x01RGBRGB", 20));
	put_segment(&source, 0xE1, exif);
	put_segment(&source, 0xE1, lft_cat(2, xmp_id, xmp_body));
	put_segment(&source, 0xE2, lft_lit("MPF\0index", 9));
	put_segment(&source, 0xEE, lft_lit("Adobe\0\x64", 7));
	put_segment(&source, 0xFE, lft_str("A comment"));
	put_segment(&source, 0xDB, lft_str("old tables"));
	lft_put(&source, source_scan);

	encoded = lft_builder();
	lft_put_u8(&encoded, 0xFF);
	lft_put_u8(&encoded, 0xD8);
	put_segment(&encoded, 0xE0, lft_lit("JFIF\0\x01\x01\0\0\x01\0\x01\0\0", 14));
	put_segment(&encoded, 0xDB, lft_str("new tables"));
	put_segment(&encoded, 0xC0, lft_str("frame"));
	lft_put(&encoded, scan);

	/* The header alone, read no further than the scan. */
	header = header_of(t, lft_buf_view(&source));
	DD_EXPECT_BYTES(t, lft_cut(lft_buf_view(&source), source.len - source_scan.len), header);

	/* The source's segments - JFIF without its thumbnail, EXIF and XMP upright, the comment - and the encoding's own
	   tables, frame and scan; the old encoding's Adobe segment and tables, and the multi-picture index, gone. */
	upright = lft_dup(exif);
	lft_poke(upright, 24, 1);
	expected = lft_builder();
	lft_put_u8(&expected, 0xFF);
	lft_put_u8(&expected, 0xD8);
	put_segment(&expected, 0xE0, lft_lit("JFIF\0\x01\x02\x01\0\x48\0\x48\0\0", 14));
	put_segment(&expected, 0xE1, lft_view(upright));
	put_segment(&expected, 0xE1, lft_cat(2, xmp_id, upright_body));
	put_segment(&expected, 0xFE, lft_str("A comment"));
	put_segment(&expected, 0xDB, lft_str("new tables"));
	put_segment(&expected, 0xC0, lft_str("frame"));
	lft_put(&expected, scan);

	DD_EXPECT_BYTES(t, lft_buf_view(&expected), carry(t, header, lft_buf_view(&encoded), 640, 480));
	DD_EXPECT_BYTES(t, lft_buf_view(&expected), carry(t, lft_buf_view(&source), lft_buf_view(&encoded), 640, 480));

	/* Not JPEGs, a header cut short, and no size: nothing. */
	DD_EXPECT_EQ_U64(t, 0, carry(t, header, scan, 640, 480).len);
	DD_EXPECT_EQ_U64(t, 0, carry(t, header, lft_buf_view(&encoded), 0, 480).len);
	DD_EXPECT_EQ_U64(t, 0, header_of(t, lft_cut(lft_buf_view(&source), 30)).len);
	DD_EXPECT_EQ_U64(t, 0, header_of(t, scan).len);
	lft_end(t);
}

static void jpeg_carry_that_runs_out_of_memory_writes_nothing_and_says_so(dd_test* t)
{
	/* A comment of 30000 bytes, which the carry copies into its scratch: 16 KB cannot hold the copy. */
	const size_t size = (size_t)16 * 1024;
	dd_view_u8 source;
	dd_view_u8 encoded;
	uint8_t* memory;

	lft_begin(t);
	source = lft_cat(3, lft_u8s(6, 0xFF, 0xD8, 0xFF, 0xFE, 0x75, 0x32), lft_fill(30000, 'c'),
	                 lft_u8s(8, 0xFF, 0xDA, 0x00, 0x02, 0x11, 0x22, 0xFF, 0xD9));
	encoded = lft_u8s(19, 0xFF, 0xD8, 0xFF, 0xC0, 0x00, 0x07, 'f', 'r', 'a', 'm', 'e', 0xFF, 0xDA, 0x00, 0x02, 0x33,
	                  0x44, 0xFF, 0xD9);

	/* With memory to spare, the comment is carried. */
	DD_EXPECT(t, carry(t, source, encoded, 640, 480).len > 30000);

	/* With 16 KB the carry is refused whole: nothing is written, and the call says why. */
	memory = (uint8_t*)dd_alloc(t->alloc, size);
	if (DD_EXPECT(t, memory != NULL))
	{
		dd_arena scratch;
		written out;

		dd_arena_init(&scratch, dd_slice_u8_make(memory, size));
		out = carry_with(t, source, encoded, 640, 480, &scratch);
		DD_EXPECT_STATUS(t, DD_LIMIT, out.status);
		DD_EXPECT_STR(t, "out of memory", dd_string_cstr(out.error.text));
		DD_EXPECT_EQ_U64(t, 0, out.data.len);
		dd_free(t->alloc, memory, size);
	}
	lft_end(t);
}

/* ---- Gain maps
   ---------------------------------------------------------------------------------------------------- */

static void jpeg_gain_map_is_attached_after_its_primary_signalled_as_its_own_metadata_asks_and_found_there(dd_test* t)
{
	lft_segment segments[4];
	lf_mpf_index index;
	lf_xmp_meta* meta;
	dd_view_u8 gain_map;
	dd_view_u8 primary;
	dd_view_u8 attached;
	dd_view_u8 found;
	dd_view_u8 index_payload = dd_view_u8_make(NULL, 0);
	dd_view_u8 version = dd_view_u8_make(NULL, 0);
	dd_view_u8 other;
	dd_view_u8 again;
	dd_view_u8 bare;
	dd_view_u8 iso_only;
	dd_view_u8 with_iso;
	dd_view_u8 with_plain;
	lft_buf late;
	dd_view_u8 late_attached;
	size_t tables;

	lft_begin(t);
	gain_map = adobe_and_iso_gain_map();

	/* A re-encoded primary, still saying what its source said: a gain map of another length, a version segment and an
	   index into the old file. */
	segments[0] = segment_of(0xE0, jfif());
	segments[1] = segment_of(0xE1, lft_xmp_app1(cstr_of(lft_ultra_hdr_primary_description(12345))));
	segments[2] = segment_of(0xE2, lft_iso_gain_map_app2(lft_u8s(4, 0, 0, 0, 0)));
	segments[3] = segment_of(0xE2, lft_lit("MPF\0stale", 9));
	primary = jpeg_of(segments, 4);
	DD_EXPECT_EQ_U64(t, 0, lf_find_jpeg_gain_map(primary).len);

	attached = attach_gain_map(t, primary, gain_map);
	DD_EXPECT(t, attached.len != 0);
	found = lf_find_jpeg_gain_map(attached);
	DD_EXPECT_BYTES(t, gain_map, found);
	DD_EXPECT(t, attached.len >= gain_map.len && found.p == attached.p + (attached.len - gain_map.len));

	/* One index, by which the primary ends where the gain map begins, and one version segment: the gain map's. */
	DD_EXPECT_EQ_U64(t, 1, app2_segments(attached, mpf_signature, MPF_SIGNATURE_BYTES, &index_payload));
	memset(&index, 0, sizeof index);
	if (DD_EXPECT(t, index_payload.len > MPF_SIGNATURE_BYTES &&
	                     lf_read_mpf_index(lft_from(index_payload, MPF_SIGNATURE_BYTES), lft_scratch(), &index)) &&
	    DD_EXPECT_EQ_U64(t, 2, index.count))
	{
		const size_t index_at = find(attached, index_payload) + MPF_SIGNATURE_BYTES;

		DD_EXPECT_EQ_U64(t, attached.len - gain_map.len, index.entries[0].size);
		DD_EXPECT_EQ_U64(t, gain_map.len, index.entries[1].size);
		DD_EXPECT_EQ_U64(t, attached.len - gain_map.len, index_at + index.entries[1].offset);
	}
	DD_EXPECT_EQ_U64(t, 1, app2_segments(attached, iso_signature, ISO_SIGNATURE_BYTES, &version));
	DD_EXPECT_BYTES(t, lft_iso_gain_map_app2(lft_u8s(4, 0, 0, 0, 1)), version);

	/* The primary's packet gives the gain map's own length, and its tables, frame and scan are its own. */
	meta = primary_packet(t, attached);
	DD_EXPECT(t, exists(meta, hdrgm_ns, "Version"));
	DD_EXPECT_STR(t, "Primary", directory_field(meta, 1, "Semantic"));
	DD_EXPECT_BYTES(t, dd_string_bytes(lft_u64_text(gain_map.len)),
	                dd_string_bytes(directory_field(meta, 2, "Length")));
	tables = find(primary, lft_u8s(2, 0xFF, 0xDB));
	if (DD_EXPECT(t, tables != SIZE_MAX))
	{
		const dd_view_u8 tail = lft_from(primary, tables);

		DD_EXPECT(t, attached.len >= gain_map.len + tail.len);
		if (attached.len >= gain_map.len + tail.len)
		{
			DD_EXPECT_BYTES(t, tail, lft_cut(lft_from(attached, attached.len - gain_map.len - tail.len), tail.len));
		}
	}

	/* Attached again, the new gain map takes the old one's place, with no version segment: it has no ISO metadata. */
	segments[0] = segment_of(0xE1, lft_xmp_app1(lft_gain_map_description));
	other = lft_jpeg_of(segments, 1, 0x33);
	again = attach_gain_map(t, attached, other);
	found = lf_find_jpeg_gain_map(again);
	DD_EXPECT_BYTES(t, other, found);
	DD_EXPECT(t, again.len >= other.len && found.p == again.p + (again.len - other.len));
	DD_EXPECT_EQ_U64(t, 1, app2_segments(again, mpf_signature, MPF_SIGNATURE_BYTES, NULL));
	DD_EXPECT_EQ_U64(t, 0, app2_segments(again, iso_signature, ISO_SIGNATURE_BYTES, NULL));

	/* A primary with no XMP is given one saying an Adobe gain map follows; an ISO 21496-1 gain map needs only the
	   version segment. */
	bare = jpeg_of(NULL, 0);
	DD_EXPECT(t, exists(primary_packet(t, attach_gain_map(t, bare, gain_map)), hdrgm_ns, "Version"));
	segments[0] = segment_of(0xE2, lft_iso_gain_map_app2(lft_u8s(7, 0, 0, 0, 0, 1, 2, 3)));
	iso_only = lft_jpeg_of(segments, 1, 0x44);
	with_iso = attach_gain_map(t, bare, iso_only);
	DD_EXPECT_BYTES(t, iso_only, lf_find_jpeg_gain_map(with_iso));
	meta = primary_packet(t, with_iso);
	DD_EXPECT(t, meta != NULL && lf_xmp_meta_empty(meta));
	DD_EXPECT_EQ_U64(t, 1, app2_segments(with_iso, iso_signature, ISO_SIGNATURE_BYTES, NULL));

	/* A picture after the primary that is not a gain map is not found as one. */
	with_plain = attach_gain_map(t, bare, lft_jpeg_of(NULL, 0, 0x55));
	DD_EXPECT_EQ_U64(t, 0, lf_find_jpeg_gain_map(with_plain).len);

	/* Signalling a writer left after the tables is replaced there too. */
	late = lft_builder();
	lft_put_u8(&late, 0xFF);
	lft_put_u8(&late, 0xD8);
	put_segment(&late, 0xDB, lft_str("tables"));
	put_segment(&late, 0xE2, lft_lit("MPF\0stale", 9));
	put_segment(&late, 0xE2, lft_iso_gain_map_app2(lft_u8s(4, 0, 0, 0, 0)));
	put_segment(&late, 0xC0, lft_str("frame"));
	put_segment(&late, 0xDA, lft_str("scan"));
	lft_put(&late, lft_u8s(3, 0x11, 0xFF, 0xD9));
	late_attached = attach_gain_map(t, lft_buf_view(&late), gain_map);
	DD_EXPECT_BYTES(t, gain_map, lf_find_jpeg_gain_map(late_attached));
	DD_EXPECT_EQ_U64(t, 1, app2_segments(late_attached, mpf_signature, MPF_SIGNATURE_BYTES, NULL));
	DD_EXPECT_EQ_U64(t, 1, app2_segments(late_attached, iso_signature, ISO_SIGNATURE_BYTES, NULL));
	lft_end(t);
}

static void jpeg_attach_whose_scratch_runs_out_at_the_gain_maps_xmp_writes_the_picture_without_the_signal(dd_test* t)
{
	lft_segment segments[2];
	budget_call call;
	dd_view_u8 whole;
	dd_view_u8 original = dd_view_u8_make(NULL, 0);
	dd_view_u8 expected;
	bool has_original;

	lft_begin(t);
	segments[0] = segment_of(0xE0, jfif());
	segments[1] = segment_of(0xE1, lft_xmp_app1(cstr_of(lft_ultra_hdr_primary_description(12345))));
	call.carry = false;
	call.first = jpeg_of(segments, 2);
	call.second = adobe_and_iso_gain_map();
	whole = attach_gain_map(t, call.first, call.second);
	has_original = xmp_payload_of(call.first, &original);
	DD_EXPECT(t, has_original);
	expected = unsignalled_attach(t, whole, call.second, has_original, original);
	DD_EXPECT(t, !lft_same(expected, whole));

	/* A scratch too small for the signal the primary's packet is given, and enough for the picture (8 KB, say): the
	   attempt is given back. */
	expect_signal_given_up(t, &call, whole, expected);
	lft_end(t);
}

static void jpeg_attach_whose_scratch_cannot_make_the_gain_maps_xmp_writes_the_picture_without_it(dd_test* t)
{
	lft_segment segments[1];
	budget_call call;
	dd_view_u8 whole;
	dd_view_u8 expected;

	lft_begin(t);
	segments[0] = segment_of(0xE0, jfif());
	call.carry = false;
	call.first = jpeg_of(segments, 1);
	call.second = adobe_and_iso_gain_map();
	whole = attach_gain_map(t, call.first, call.second);
	expected = unsignalled_attach(t, whole, call.second, false, dd_view_u8_make(NULL, 0));
	DD_EXPECT(t, !lft_same(expected, whole));

	/* A scratch too small for the XMP the gain map's signal makes, and enough for the picture (6 KB, say): the XMP is
	   not made. */
	expect_signal_given_up(t, &call, whole, expected);
	lft_end(t);
}

static void jpeg_carry_whose_scratch_cannot_take_the_gain_maps_signal_keeps_its_xmp_as_it_was(dd_test* t)
{
	lft_segment segments[2];
	budget_call call;
	dd_view_u8 whole;
	dd_view_u8 original = dd_view_u8_make(NULL, 0);
	dd_view_u8 expected;
	bool has_original;

	lft_begin(t);
	segments[0] = segment_of(0xE0, jfif());
	segments[1] = segment_of(0xE1, lft_xmp_app1(cstr_of(lft_ultra_hdr_primary_description(12345))));
	call.carry = true;
	call.first = jpeg_of(segments, 2);
	call.second = lft_jpeg_of(segments, 1, 0x33);
	whole = carry(t, call.first, call.second, 640, 480);
	has_original = xmp_payload_of(call.first, &original);
	DD_EXPECT(t, has_original);
	expected = without_signal(whole, has_original, original);
	DD_EXPECT(t, !lft_same(expected, whole));

	/* A scratch too small for the signal the packet is given, and enough for the rest of the carry (4 KB, say): the
	   packet keeps its own. */
	expect_signal_given_up(t, &call, whole, expected);
	lft_end(t);
}

static void jpeg_primary_is_left_saying_no_gain_map_follows_when_none_is_attached(dd_test* t)
{
	static const char motion_photo[] =
		"<rdf:Description rdf:about=\"\" xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" "
		"xmlns:Container=\"http://ns.google.com/photos/1.0/container/\" "
		"xmlns:Item=\"http://ns.google.com/photos/1.0/container/item/\" hdrgm:Version=\"1.0\">"
		"<Container:Directory><rdf:Seq>"
		"<rdf:li rdf:parseType=\"Resource\">"
		"<Container:Item Item:Semantic=\"Primary\" Item:Mime=\"image/jpeg\"/></rdf:li>"
		"<rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"GainMap\" Item:Mime=\"image/jpeg\" "
		"Item:Length=\"100\"/></rdf:li>"
		"<rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"MotionPhoto\" Item:Mime=\"video/mp4\" "
		"Item:Length=\"2000\"/></rdf:li>"
		"</rdf:Seq></Container:Directory></rdf:Description>";
	static const char plain_description[] =
		"<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
		"<dc:format>image/jpeg</dc:format></rdf:Description>";
	const dd_view_u8 none = dd_view_u8_make(NULL, 0);
	lft_segment segments[3];
	dd_view_u8 alone;
	dd_view_u8 plain;
	lf_xmp_meta* meta;

	lft_begin(t);
	segments[0] = segment_of(0xE1, lft_xmp_app1(motion_photo));
	segments[1] = segment_of(0xE2, lft_iso_gain_map_app2(lft_u8s(4, 0, 0, 0, 0)));
	segments[2] = segment_of(0xE2, lft_lit("MPF\0stale", 9));
	alone = attach_gain_map(t, jpeg_of(segments, 3), none);
	DD_EXPECT(t, alone.len != 0);
	DD_EXPECT_EQ_U64(t, 0, app2_segments(alone, mpf_signature, MPF_SIGNATURE_BYTES, NULL));
	DD_EXPECT_EQ_U64(t, 0, app2_segments(alone, iso_signature, ISO_SIGNATURE_BYTES, NULL));

	/* The motion photo the directory also lists stays in it. */
	meta = primary_packet(t, alone);
	DD_EXPECT(t, meta != NULL && !exists(meta, hdrgm_ns, "Version"));
	DD_EXPECT(t, meta != NULL && lf_xmp_count_array_items(meta, container_ns, (dd_string)DD_STR("Directory")) == 2);
	DD_EXPECT_STR(t, "MotionPhoto", directory_field(meta, 2, "Semantic"));

	/* One with nothing to say of a gain map comes back as it was; what is not a JPEG, not at all. */
	segments[0] = segment_of(0xE1, lft_xmp_app1(plain_description));
	plain = jpeg_of(segments, 1);
	DD_EXPECT_BYTES(t, plain, attach_gain_map(t, plain, none));
	DD_EXPECT_EQ_U64(t, 0, attach_gain_map(t, lft_u8s(3, 1, 2, 3), none).len);
	DD_EXPECT_EQ_U64(t, 0, attach_gain_map(t, plain, lft_u8s(3, 1, 2, 3)).len);
	DD_EXPECT_EQ_U64(t, 0, lf_find_jpeg_gain_map(lft_u8s(3, 1, 2, 3)).len);
	lft_end(t);
}

static void jpeg_re_encoding_does_not_carry_what_says_a_gain_map_follows(dd_test* t)
{
	lft_segment segments[3];
	dd_view_u8 carried;
	lf_xmp_meta* meta;

	lft_begin(t);
	segments[0] = segment_of(0xE1, lft_xmp_app1(insert_before(lft_ultra_hdr_primary_description(500), "hdrgm:Version",
	                                                          "xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" "
	                                                          "xmp:Rating=\"3\" ")));
	segments[1] = segment_of(0xE2, lft_iso_gain_map_app2(lft_u8s(4, 0, 0, 0, 0)));
	segments[2] = segment_of(0xE2, lft_lit("MPF\0index", 9));
	carried = carry(t, jpeg_of(segments, 3), lft_jpeg_of(NULL, 0, 0x33), 8, 8);
	DD_EXPECT(t, carried.len != 0);

	meta = primary_packet(t, carried);
	DD_EXPECT(t, exists(meta, LF_XMP_NS_XMP, "Rating"));
	DD_EXPECT(t, !exists(meta, hdrgm_ns, "Version"));
	DD_EXPECT(t, !exists(meta, container_ns, "Directory"));
	DD_EXPECT_EQ_U64(t, 0, app2_segments(carried, iso_signature, ISO_SIGNATURE_BYTES, NULL));
	DD_EXPECT_EQ_U64(t, 0, app2_segments(carried, mpf_signature, MPF_SIGNATURE_BYTES, NULL));
	lft_end(t);
}

static void jpeg_is_marked_a_gain_map_as_ultra_hdr_does_and_its_metadata_read_back_in_either_scheme(dd_test* t)
{
	static const char hdr_base[] =
		"<rdf:Description rdf:about=\"\" xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" hdrgm:Version=\"1.0\" "
		"hdrgm:GainMapMax=\"2\" hdrgm:HDRCapacityMax=\"2\" hdrgm:BaseRenditionIsHDR=\"True\"/>";
	lf_gain_map_metadata m = lf_gain_map_metadata_default();
	lf_gain_map_metadata read;
	lft_segment segments[2];
	segment_list marked_segments;
	dd_view_u8 marked;
	dd_view_u8 ultra_hdr;
	dd_string image_2;

	lft_begin(t);
	m.alternate_headroom = 2.75;
	m.gain_min[0] = -0.5;
	m.gain_min[1] = -0.25;
	m.gain_min[2] = 0.0;
	m.gain_max[0] = 2.5;
	m.gain_max[1] = 2.75;
	m.gain_max[2] = 3.0;
	m.gamma[0] = 1.0;
	m.gamma[1] = 1.0;
	m.gamma[2] = 1.5;

	segments[0] = segment_of(0xE0, lft_lit("JFIF\0\1\1", 7));
	segments[1] = segment_of(0xE2, lft_iso_gain_map_app2(lft_u8s(5, 0, 0, 0, 0, 9)));
	marked = mark_gain_map(t, lft_jpeg_of(segments, 2, 0x66), &m);
	DD_EXPECT(t, marked.len != 0);

	/* Its XMP and ISO 21496-1's segment after the JFIF segment, in place of what it said before. */
	segments_of(marked, &marked_segments);
	DD_EXPECT(t, marked_segments.len >= 3 && marked_segments.p[0].marker == 0xE0 &&
	                 marked_segments.p[1].marker == 0xE1 && marked_segments.p[2].marker == 0xE2);
	DD_EXPECT_EQ_U64(t, 1, app2_segments(marked, iso_signature, ISO_SIGNATURE_BYTES, NULL));
	DD_EXPECT(t, read_gain_map(marked, &read) && same_gain_map(&read, &m));

	/* Adobe's XMP alone says the same. */
	if (marked_segments.len >= 3)
	{
		DD_EXPECT(t, read_gain_map(lft_jpeg_of(&marked_segments.p[1], 1, 0x66), &read) && same_gain_map(&read, &m));
	}

	/* Attached after a primary, it is found there, and the primary says one follows. */
	ultra_hdr = attach_gain_map(t, jpeg_of(NULL, 0), marked);
	DD_EXPECT_BYTES(t, marked, lf_find_jpeg_gain_map(ultra_hdr));
	DD_EXPECT(t, exists(primary_packet(t, ultra_hdr), hdrgm_ns, "Version"));
	/* The listing names it, and its image in the MPF index. */
	DD_EXPECT_STR(t, "Ultra HDR, image 2, up to 6.73 times SDR white (2.75 stops)",
	              lfe_listed(t, ultra_hdr, "Gain map"));
	image_2 = lfe_listed(t, ultra_hdr, "Image 2");
	DD_EXPECT(t, image_2.len >= 10 && memcmp(image_2.p, "gain map, ", 10) == 0);
	DD_EXPECT_STR(t, "(none)", lfe_listed(t, jpeg_of(NULL, 0), "Gain map"));

	/* One value for all three channels, and defaults for what Adobe's scheme leaves out. */
	segments[0] = segment_of(0xE1, lft_xmp_app1(lft_gain_map_description));
	DD_EXPECT(t, read_gain_map(jpeg_of(segments, 1), &read) && read.gain_max[0] == 2.5 && read.gain_max[2] == 2.5 &&
	                 read.gain_min[1] == 0.0 && read.gamma[1] == 1.0 && read.base_offset[2] == 1.0 / 64.0 &&
	                 read.alternate_headroom == 2.5);

	/* A base that is HDR, and a JPEG that is no gain map, say nothing libfiles applies. */
	segments[0] = segment_of(0xE1, lft_xmp_app1(hdr_base));
	DD_EXPECT(t, !read_gain_map(jpeg_of(segments, 1), &read));
	DD_EXPECT(t, !read_gain_map(jpeg_of(NULL, 0), &read));
	DD_EXPECT_EQ_U64(t, 0, mark_gain_map(t, lft_u8s(3, 1, 2, 3), &m).len);
	lft_end(t);
}

static void jpeg_says_it_carries_a_gain_map_by_what_its_primary_says_and_else_by_its_listed_images_segments(dd_test* t)
{
	static const char apple_description[] =
		"<rdf:Description rdf:about=\"\" xmlns:apdi=\"http://ns.apple.com/pixeldatainfo/1.0/\" "
		"apdi:AuxiliaryImageType=\"urn:com:apple:photo:2020:aux:hdrgainmap\"/>";
	lft_segment segment;
	dd_view_u8 gain_map;
	dd_view_u8 ultra_hdr;
	dd_view_u8 apple_map;
	dd_view_u8 apple;
	dd_view_u8 no_map;
	uint64_t furthest = 0;

	lft_begin(t);
	/* Ultra HDR's primary says one follows, which attach writes, and an index scan reads no further to believe it. */
	segment = segment_of(0xE1, lft_xmp_app1(lft_gain_map_description));
	gain_map = lft_jpeg_of(&segment, 1, 0x22);
	ultra_hdr = attach_gain_map(t, jpeg_of(NULL, 0), gain_map);
	DD_EXPECT(t, scan_says_gain_map(t, ultra_hdr, LF_SCAN_INTENT_INDEX));
	DD_EXPECT(t, scan_says_gain_map(t, ultra_hdr, LF_SCAN_INTENT_INSPECT));
	DD_EXPECT(t, scan_in_blocks_says_gain_map(t, ultra_hdr, &furthest));
	DD_EXPECT(t, furthest <= ultra_hdr.len - gain_map.len);

	/* ISO 21496-1's primary says so by its versions alone. */
	segment = segment_of(0xE2, lft_iso_gain_map_app2(lft_u8s(7, 0, 0, 0, 0, 1, 2, 3)));
	DD_EXPECT(t, scan_says_gain_map(t, attach_gain_map(t, jpeg_of(NULL, 0), lft_jpeg_of(&segment, 1, 0x44)),
	                                LF_SCAN_INTENT_INDEX));

	/* Apple's says so in the gain map alone, so an index scan reads the head of the image the index lists. */
	segment = segment_of(0xE1, lft_xmp_app1(apple_description));
	apple_map = lft_jpeg_of(&segment, 1, 0x66);
	apple = listing_after(apple_map);
	DD_EXPECT(t, scan_says_gain_map(t, apple, LF_SCAN_INTENT_INDEX));
	DD_EXPECT(t, scan_says_gain_map(t, apple, LF_SCAN_INTENT_INSPECT));
	DD_EXPECT(t, scan_in_blocks_says_gain_map(t, apple, &furthest));
	DD_EXPECT(t, furthest > apple.len - apple_map.len);

	/* A second picture that is no gain map carries none, nor does a JPEG with no index - whatever its XMP says. */
	no_map = listing_after(lft_jpeg_of(NULL, 0, 0x55));
	DD_EXPECT(t, !scan_says_gain_map(t, no_map, LF_SCAN_INTENT_INDEX));
	DD_EXPECT(t, !scan_says_gain_map(t, no_map, LF_SCAN_INTENT_INSPECT));
	DD_EXPECT(t, !scan_says_gain_map(t, jpeg_of(NULL, 0), LF_SCAN_INTENT_INDEX));
	segment = segment_of(0xE1, lft_xmp_app1(cstr_of(lft_ultra_hdr_primary_description(100))));
	DD_EXPECT(t, !scan_says_gain_map(t, jpeg_of(&segment, 1), LF_SCAN_INTENT_INDEX));
	lft_end(t);
}

static const dd_test_case jpeg_carry_cases[] = {
	{"jpeg_carries_its_descriptive_segments_into_its_re_encoding_upright_and_of_its_new_size",
     jpeg_carries_its_descriptive_segments_into_its_re_encoding_upright_and_of_its_new_size},
	{"jpeg_carry_that_runs_out_of_memory_writes_nothing_and_says_so",
     jpeg_carry_that_runs_out_of_memory_writes_nothing_and_says_so},
	{"jpeg_gain_map_is_attached_after_its_primary_signalled_as_its_own_metadata_asks_and_found_there",
     jpeg_gain_map_is_attached_after_its_primary_signalled_as_its_own_metadata_asks_and_found_there},
	{"jpeg_attach_whose_scratch_runs_out_at_the_gain_maps_xmp_writes_the_picture_without_the_signal",
     jpeg_attach_whose_scratch_runs_out_at_the_gain_maps_xmp_writes_the_picture_without_the_signal},
	{"jpeg_attach_whose_scratch_cannot_make_the_gain_maps_xmp_writes_the_picture_without_it",
     jpeg_attach_whose_scratch_cannot_make_the_gain_maps_xmp_writes_the_picture_without_it},
	{"jpeg_carry_whose_scratch_cannot_take_the_gain_maps_signal_keeps_its_xmp_as_it_was",
     jpeg_carry_whose_scratch_cannot_take_the_gain_maps_signal_keeps_its_xmp_as_it_was},
	{"jpeg_primary_is_left_saying_no_gain_map_follows_when_none_is_attached",
     jpeg_primary_is_left_saying_no_gain_map_follows_when_none_is_attached},
	{"jpeg_re_encoding_does_not_carry_what_says_a_gain_map_follows",
     jpeg_re_encoding_does_not_carry_what_says_a_gain_map_follows},
	{"jpeg_is_marked_a_gain_map_as_ultra_hdr_does_and_its_metadata_read_back_in_either_scheme",
     jpeg_is_marked_a_gain_map_as_ultra_hdr_does_and_its_metadata_read_back_in_either_scheme},
	{"jpeg_says_it_carries_a_gain_map_by_what_its_primary_says_and_else_by_its_listed_images_segments",
     jpeg_says_it_carries_a_gain_map_by_what_its_primary_says_and_else_by_its_listed_images_segments},
};

const dd_test_suite lf_jpeg_carry_suite = {"jpeg_carry", jpeg_carry_cases,
                                           sizeof jpeg_carry_cases / sizeof jpeg_carry_cases[0]};
