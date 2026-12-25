// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The XMP data model as an instance made from the test's allocator: parsing a packet and reading it - simple
// values, arrays, alt-text and aliases - editing and serializing it and parsing the text back, a packet's own
// namespaces, the status a failed call leaves, copying, and the listing and the text packed into a buffer or from an
// allocator, with each allocation refused in turn.

#include "lf_test_support.h"

#include "libfiles/xmp.h"

#include <string.h>

static const char sample_attributes[] = "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
										"xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmp:Rating=\"3\"";

static const char sample_body[] =
	"<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">Harbour</rdf:li>"
	"<rdf:li xml:lang=\"fr-FR\">Port</rdf:li></rdf:Alt></dc:title>"
	"<dc:subject><rdf:Bag><rdf:li>boats</rdf:li><rdf:li>sea</rdf:li></rdf:Bag></dc:subject>"
	"<dc:creator><rdf:Seq><rdf:li>Ann</rdf:li></rdf:Seq></dc:creator>";

/* A packet parsed from the sample, made from alloc; null, with the test failed, when it could not be. */
static lf_xmp_meta* parsed_sample(dd_test* t, const dd_allocator* alloc)
{
	lft_buf packet;
	lf_xmp_meta* meta = NULL;

	lft_buf_init(&packet, t->alloc);
	lft_xmp_packet(&packet, sample_attributes, sample_body);
	if (!lft_buf_ok(t, &packet) || !DD_EXPECT_OK(t, lf_xmp_meta_create(alloc, &meta)))
	{
		lft_buf_free(&packet);
		return NULL;
	}
	if (!DD_EXPECT(t, lf_xmp_meta_parse(meta, dd_string_of_bytes(lft_buf_view(&packet)))))
	{
		lf_xmp_meta_destroy(meta, alloc);
		meta = NULL;
	}
	lft_buf_free(&packet);
	return meta;
}

static void read_values(dd_test* t)
{
	lf_xmp_meta* meta = parsed_sample(t, t->alloc);
	dd_string value = {NULL, 0};
	dd_string lang = {NULL, 0};
	int32_t number = 0;
	lf_xmp_option options = 0;

	if (meta == NULL)
	{
		return;
	}
	DD_EXPECT(t, !lf_xmp_meta_empty(meta));
	DD_EXPECT(t, lf_xmp_get_property_int(meta, LF_XMP_NS_XMP, dd_string_cstr("Rating"), &number, NULL));
	DD_EXPECT_EQ_I64(t, 3, number);
	DD_EXPECT(t, lf_xmp_get_localized_text(meta, LF_XMP_NS_DC, dd_string_cstr("title"), dd_string_cstr(""),
	                                       dd_string_cstr("x-default"), &lang, &value, NULL));
	DD_EXPECT_STR(t, "Harbour", value);
	DD_EXPECT_STR(t, "x-default", lang);
	/* The fr-FR item is chosen, holding x-default's value: the toolkit mirrors a two-item alt-text array as it
	   parses. */
	DD_EXPECT(t, lf_xmp_get_localized_text(meta, LF_XMP_NS_DC, dd_string_cstr("title"), dd_string_cstr("fr"),
	                                       dd_string_cstr("fr-FR"), &lang, &value, NULL));
	DD_EXPECT_STR(t, "Harbour", value);
	DD_EXPECT_STR(t, "fr-FR", lang);
	DD_EXPECT_EQ_I64(t, 2, lf_xmp_count_array_items(meta, LF_XMP_NS_DC, dd_string_cstr("subject")));
	DD_EXPECT(t, lf_xmp_get_array_item(meta, LF_XMP_NS_DC, dd_string_cstr("subject"), 2, &value, &options));
	DD_EXPECT_STR(t, "sea", value);
	DD_EXPECT(t, lf_xmp_get_property(meta, LF_XMP_NS_DC, dd_string_cstr("subject"), NULL, &options));
	DD_EXPECT(t, lf_xmp_is_array(options) && !lf_xmp_is_ordered(options));
	DD_EXPECT(t, !lf_xmp_exists(meta, LF_XMP_NS_DC, dd_string_cstr("rights")));
	DD_EXPECT_STATUS(t, DD_OK, lf_xmp_meta_status(meta).status);
	lf_xmp_meta_destroy(meta, t->alloc);
}

/* A property read as an integer: decimal, or hexadecimal after "0x", wrapped to 32 bits the same on every platform,
   and nothing after it. */
static void integer_text_converts_as_the_toolkit_does_on_every_platform(dd_test* t)
{
	static const struct
	{
		const char* text;
		int32_t value;
	} good[] = {{"42", 42},
	            {" -7", -7},
	            {"+9", 9},
	            {"0x1F", 31},
	            {"0x-10", -16},
	            {"0x0x10", 16},
	            {"0xFFFFFFFF", -1},
	            {"4294967297", 1},
	            {"-2147483648", INT32_MIN},
	            {"2147483648", INT32_MIN}};
	static const char* const bad[] = {"12a", "", " ", "-", "0x", "0xG", "1 ", "0x1F z"};
	lf_xmp_meta* meta = NULL;
	size_t i;

	if (!DD_EXPECT_OK(t, lf_xmp_meta_create(t->alloc, &meta)))
	{
		return;
	}
	for (i = 0; i < sizeof good / sizeof good[0]; ++i)
	{
		int32_t value = 0;
		DD_EXPECT(t,
		          lf_xmp_set_property(meta, LF_XMP_NS_XMP, dd_string_cstr("Rating"), dd_string_cstr(good[i].text), 0));
		DD_EXPECT(t, lf_xmp_get_property_int(meta, LF_XMP_NS_XMP, dd_string_cstr("Rating"), &value, NULL));
		DD_EXPECT_EQ_I64(t, good[i].value, value);
	}
	DD_EXPECT_STATUS(t, DD_OK, lf_xmp_meta_status(meta).status);
	for (i = 0; i < sizeof bad / sizeof bad[0]; ++i)
	{
		int32_t value = 5;
		DD_EXPECT(t, lf_xmp_set_property(meta, LF_XMP_NS_XMP, dd_string_cstr("Rating"), dd_string_cstr(bad[i]), 0));
		DD_EXPECT(t, !lf_xmp_get_property_int(meta, LF_XMP_NS_XMP, dd_string_cstr("Rating"), &value, NULL));
		DD_EXPECT_EQ_I64(t, 5, value);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_xmp_meta_take_status(meta).status);
	}
	lf_xmp_meta_destroy(meta, t->alloc);
}

static void alias_reads_actual(dd_test* t)
{
	lf_xmp_meta* meta = parsed_sample(t, t->alloc);
	dd_string value = {NULL, 0};

	if (meta == NULL)
	{
		return;
	}
	/* tiff:Artist is dc:creator[1]. */
	DD_EXPECT(t, lf_xmp_get_property(meta, LF_XMP_NS_TIFF, dd_string_cstr("Artist"), &value, NULL));
	DD_EXPECT_STR(t, "Ann", value);
	lf_xmp_meta_destroy(meta, t->alloc);
}

static void edit_serialize_parse(dd_test* t)
{
	lf_xmp_meta* meta = NULL;
	lf_xmp_meta* back = NULL;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_xmp_text* text = NULL;
	dd_string value = {NULL, 0};

	lft_scratch_init(&scratch, t);
	if (!DD_EXPECT_OK(t, lf_xmp_meta_create(t->alloc, &meta)))
	{
		dd_arena_free(&scratch);
		return;
	}
	DD_EXPECT(t, lf_xmp_meta_empty(meta));
	DD_EXPECT(t, lf_xmp_set_localized_text(meta, LF_XMP_NS_DC, dd_string_cstr("title"), dd_string_cstr(""),
	                                       dd_string_cstr("x-default"), dd_string_cstr("Lighthouse")));
	DD_EXPECT(t, lf_xmp_append_array_item(meta, LF_XMP_NS_DC, dd_string_cstr("subject"), LF_XMP_VALUE_IS_ARRAY,
	                                      dd_string_cstr("light"), 0));
	DD_EXPECT(t, lf_xmp_set_property_int(meta, LF_XMP_NS_XMP, dd_string_cstr("Rating"), 5, 0));
	DD_EXPECT(t, lf_xmp_set_property(meta, LF_XMP_NS_PHOTOSHOP, dd_string_cstr("City"), dd_string_cstr("Brest"), 0));
	DD_EXPECT(t, lf_xmp_delete_property(meta, LF_XMP_NS_PHOTOSHOP, dd_string_cstr("City")));

	if (DD_EXPECT_OK(t, lf_xmp_serialize(meta, NULL, &scratch, &pack, &text, NULL)))
	{
		const dd_string serialized = lft_block_text(&text->block, text->text);
		DD_EXPECT(t, pack.allocated);
		DD_EXPECT(t, serialized.len > 100);
		DD_EXPECT(t, serialized.len >= 2048);
		if (DD_EXPECT_OK(t, lf_xmp_meta_create(t->alloc, &back)))
		{
			int32_t rating = 0;
			DD_EXPECT(t, lf_xmp_meta_parse(back, serialized));
			DD_EXPECT(t, lf_xmp_get_localized_text(back, LF_XMP_NS_DC, dd_string_cstr("title"), dd_string_cstr(""),
			                                       dd_string_cstr("x-default"), NULL, &value, NULL));
			DD_EXPECT_STR(t, "Lighthouse", value);
			DD_EXPECT(t, lf_xmp_get_array_item(back, LF_XMP_NS_DC, dd_string_cstr("subject"), 1, &value, NULL));
			DD_EXPECT_STR(t, "light", value);
			DD_EXPECT(t, lf_xmp_get_property_int(back, LF_XMP_NS_XMP, dd_string_cstr("Rating"), &rating, NULL));
			DD_EXPECT_EQ_I64(t, 5, rating);
			DD_EXPECT(t, !lf_xmp_exists(back, LF_XMP_NS_PHOTOSHOP, dd_string_cstr("City")));
			lf_xmp_meta_destroy(back, t->alloc);
		}
		dd_block_free(&text->block, t->alloc);
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	lf_xmp_meta_destroy(meta, t->alloc);
	dd_arena_free(&scratch);
}

static void sidecar_without_wrapper(dd_test* t)
{
	lf_xmp_meta* meta = parsed_sample(t, t->alloc);
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_xmp_text* text = NULL;
	lf_xmp_serialize_options options;

	if (meta == NULL)
	{
		return;
	}
	memset(&options, 0, sizeof options);
	options.omit_packet_wrapper = true;
	lft_scratch_init(&scratch, t);
	if (DD_EXPECT_OK(t, lf_xmp_serialize(meta, &options, &scratch, &pack, &text, NULL)))
	{
		const dd_string s = lft_block_text(&text->block, text->text);
		DD_EXPECT(t, s.len > 12 && memcmp(s.p, "<x:xmpmeta", 10) == 0);
		dd_block_free(&text->block, t->alloc);
	}

	/* An exact length the packet does not fit in. */
	options.omit_packet_wrapper = false;
	options.exact_packet_length = true;
	options.padding = 64;
	DD_EXPECT_STATUS(t, DD_TOO_LARGE, lf_xmp_serialize(meta, &options, &scratch, &pack, &text, NULL));
	dd_arena_free(&scratch);
	lf_xmp_meta_destroy(meta, t->alloc);
}

static void namespaces_per_packet(dd_test* t)
{
	static const char uri_a[] = "http://example.com/a/";
	static const char uri_b[] = "http://example.com/b/";
	lf_xmp_meta* one = NULL;
	lf_xmp_meta* two = NULL;
	dd_string prefix = {NULL, 0};
	dd_string uri = {NULL, 0};

	if (!DD_EXPECT_OK(t, lf_xmp_meta_create(t->alloc, &one)) || !DD_EXPECT_OK(t, lf_xmp_meta_create(t->alloc, &two)))
	{
		lf_xmp_meta_destroy(one, t->alloc);
		return;
	}
	DD_EXPECT_STR(t, "ex:", lf_xmp_register_namespace(one, dd_string_cstr(uri_a), dd_string_cstr("ex")));
	/* The same URI again keeps its prefix; another URI for the prefix is numbered. */
	DD_EXPECT_STR(t, "ex:", lf_xmp_register_namespace(one, dd_string_cstr(uri_a), dd_string_cstr("other")));
	DD_EXPECT_STR(t, "ex_1_:", lf_xmp_register_namespace(one, dd_string_cstr(uri_b), dd_string_cstr("ex:")));
	DD_EXPECT(t, lf_xmp_namespace_uri(one, dd_string_cstr("ex_1_"), &uri));
	DD_EXPECT_STR(t, uri_b, uri);
	/* A standard namespace keeps its prefix, and a prefix that is not an XML name is refused. */
	DD_EXPECT_STR(t, "dc:", lf_xmp_register_namespace(one, LF_XMP_NS_DC, dd_string_cstr("dublin")));
	DD_EXPECT_EQ_U64(t, 0, lf_xmp_register_namespace(one, dd_string_cstr(uri_b), dd_string_cstr("1x")).len);

	/* The other packet knows only the standard namespaces. */
	DD_EXPECT(t, !lf_xmp_namespace_prefix(two, dd_string_cstr(uri_a), &prefix));
	DD_EXPECT(t, lf_xmp_namespace_prefix(two, LF_XMP_NS_EXIF, &prefix));
	DD_EXPECT_STR(t, "exif:", prefix);
	DD_EXPECT_STR(t, "ex:", lf_xmp_register_namespace(two, dd_string_cstr(uri_b), dd_string_cstr("ex")));

	/* A property in a registered namespace can be set and read back; one in an unknown namespace cannot. */
	DD_EXPECT(t, lf_xmp_set_property(one, dd_string_cstr(uri_a), dd_string_cstr("Note"), dd_string_cstr("kept"), 0));
	DD_EXPECT(t, !lf_xmp_set_property(two, dd_string_cstr(uri_a), dd_string_cstr("Note"), dd_string_cstr("lost"), 0));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_xmp_meta_status(two).status);

	/* Clearing a packet keeps its namespaces. */
	lf_xmp_meta_clear(one);
	DD_EXPECT(t, lf_xmp_namespace_prefix(one, dd_string_cstr(uri_a), &prefix));
	DD_EXPECT_STR(t, "ex:", prefix);
	lf_xmp_meta_destroy(one, t->alloc);
	lf_xmp_meta_destroy(two, t->alloc);
}

static void failed_query_keeps_status(dd_test* t)
{
	lf_xmp_meta* meta = parsed_sample(t, t->alloc);
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const lf_xmp_text* text = NULL;
	dd_error status;

	if (meta == NULL)
	{
		return;
	}
	DD_EXPECT(t, !lf_xmp_get_property(meta, dd_string_cstr("http://unregistered.example/"), dd_string_cstr("x"), NULL,
	                                  NULL));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_xmp_meta_status(meta).status);

	/* A packet whose status is a failure is not serialized. */
	lft_scratch_init(&scratch, t);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_xmp_serialize(meta, NULL, &scratch, &pack, &text, NULL));

	status = lf_xmp_meta_take_status(meta);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, status.status);
	DD_EXPECT(t, status.text[0] != 0);
	DD_EXPECT_STATUS(t, DD_OK, lf_xmp_meta_status(meta).status);
	if (DD_EXPECT_OK(t, lf_xmp_serialize(meta, NULL, &scratch, &pack, &text, NULL)))
	{
		dd_block_free(&text->block, t->alloc);
	}
	dd_arena_free(&scratch);
	lf_xmp_meta_destroy(meta, t->alloc);
}

static void copy_takes_namespaces(dd_test* t)
{
	lf_xmp_meta* meta = parsed_sample(t, t->alloc);
	lf_xmp_meta* copy = NULL;
	dd_string value = {NULL, 0};
	dd_string prefix = {NULL, 0};

	if (meta == NULL)
	{
		return;
	}
	(void)lf_xmp_register_namespace(meta, dd_string_cstr("http://example.com/c/"), dd_string_cstr("cc"));
	DD_EXPECT(t, lf_xmp_set_property(meta, dd_string_cstr("http://example.com/c/"), dd_string_cstr("Mark"),
	                                 dd_string_cstr("m"), 0));
	if (DD_EXPECT_OK(t, lf_xmp_meta_create(t->alloc, &copy)))
	{
		DD_EXPECT_OK(t, lf_xmp_meta_copy(copy, meta));
		DD_EXPECT(t, lf_xmp_namespace_prefix(copy, dd_string_cstr("http://example.com/c/"), &prefix));
		DD_EXPECT_STR(t, "cc:", prefix);
		DD_EXPECT(t, lf_xmp_get_property(copy, dd_string_cstr("http://example.com/c/"), dd_string_cstr("Mark"), &value,
		                                 NULL));
		DD_EXPECT_STR(t, "m", value);
		DD_EXPECT(t, lf_xmp_get_array_item(copy, LF_XMP_NS_DC, dd_string_cstr("subject"), 1, &value, NULL));
		DD_EXPECT_STR(t, "boats", value);
		lf_xmp_meta_destroy(copy, t->alloc);
	}
	lf_xmp_meta_destroy(meta, t->alloc);
}

static void listing_packed(dd_test* t)
{
	lf_xmp_meta* meta = parsed_sample(t, t->alloc);
	dd_arena scratch;
	uint64_t small[4];
	dd_pack pack;
	const lf_xmp_property_listing* listing = NULL;

	if (meta == NULL)
	{
		return;
	}
	lft_scratch_init(&scratch, t);
	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)small, sizeof small));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, lf_xmp_list_properties(meta, &scratch, &pack, &listing, NULL));
	DD_EXPECT(t, pack.needed > sizeof small);

	pack = dd_pack_alloc(t->alloc);
	if (DD_EXPECT_OK(t, lf_xmp_list_properties(meta, &scratch, &pack, &listing, NULL)))
	{
		const lf_xmp_property_info_list items = lf_xmp_property_listing_items(listing);
		size_t i;
		bool found_sea = false;

		DD_EXPECT(t, items.len >= 8);
		if (items.len != 0)
		{
			DD_EXPECT(t, lf_xmp_is_schema(items.p[0].options));
			DD_EXPECT_EQ_U64(t, 0, lft_block_text(&listing->block, items.p[0].path).len);
		}
		for (i = 0; i < items.len; ++i)
		{
			const dd_string path = lft_block_text(&listing->block, items.p[i].path);
			if (dd_string_eq(path, dd_string_cstr("dc:subject[2]")))
			{
				found_sea = dd_string_eq(lft_block_text(&listing->block, items.p[i].value), dd_string_cstr("sea"));
			}
		}
		DD_EXPECT(t, found_sea);
		dd_block_free(&listing->block, t->alloc);
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	lf_xmp_meta_destroy(meta, t->alloc);
}

static dd_status parse_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const lft_buf* packet = (const lft_buf*)ctx;
	lf_xmp_meta* meta = NULL;
	dd_status status;

	(void)t;
	status = lf_xmp_meta_create(alloc, &meta);
	if (status != DD_OK)
	{
		return status;
	}
	if (!lf_xmp_meta_parse(meta, dd_string_of_bytes(lft_buf_view(packet))))
	{
		status = lf_xmp_meta_status(meta).status;
	}
	lf_xmp_meta_destroy(meta, alloc);
	return status;
}

static void parse_refuse_each(dd_test* t)
{
	lft_buf packet;

	lft_buf_init(&packet, t->alloc);
	lft_xmp_packet(&packet, sample_attributes, sample_body);
	if (lft_buf_ok(t, &packet))
	{
		dd_test_refuse_each(t, parse_with, &packet);
	}
	lft_buf_free(&packet);
}

static dd_status serialize_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const lft_buf* packet = (const lft_buf*)ctx;
	lf_xmp_meta* meta = NULL;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(alloc);
	const lf_xmp_text* text = NULL;
	dd_status status;

	(void)t;
	status = lf_xmp_meta_create(alloc, &meta);
	if (status != DD_OK)
	{
		return status;
	}
	dd_arena_init_growable(&scratch, alloc, 2048);
	if (!lf_xmp_meta_parse(meta, dd_string_of_bytes(lft_buf_view(packet))))
	{
		status = lf_xmp_meta_status(meta).status;
	}
	else
	{
		status = lf_xmp_serialize(meta, NULL, &scratch, &pack, &text, NULL);
		if (status == DD_OK)
		{
			dd_block_free(&text->block, alloc);
		}
	}
	dd_arena_free(&scratch);
	lf_xmp_meta_destroy(meta, alloc);
	return status;
}

static void serialize_refuse_each(dd_test* t)
{
	lft_buf packet;

	lft_buf_init(&packet, t->alloc);
	lft_xmp_packet(&packet, sample_attributes, sample_body);
	if (lft_buf_ok(t, &packet))
	{
		dd_test_refuse_each(t, serialize_with, &packet);
	}
	lft_buf_free(&packet);
}

static void malformed_keeps_prefix(dd_test* t)
{
	static const char cut[] =
		"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
		"xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description rdf:about=\"\" "
		"xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmp:Rating=\"2\"><xmp:Label>Red</xmp:Lab";
	lf_xmp_meta* meta = NULL;
	int32_t rating = 0;

	if (!DD_EXPECT_OK(t, lf_xmp_meta_create(t->alloc, &meta)))
	{
		return;
	}
	/* A packet cut short is not an error: what came before the fault is kept. */
	DD_EXPECT(t, lf_xmp_meta_parse(meta, dd_string_cstr(cut)));
	DD_EXPECT(t, lf_xmp_get_property_int(meta, LF_XMP_NS_XMP, dd_string_cstr("Rating"), &rating, NULL));
	DD_EXPECT_EQ_I64(t, 2, rating);
	/* Text with no RDF leaves the packet empty. */
	DD_EXPECT(t, lf_xmp_meta_parse(meta, dd_string_cstr("<a>no rdf here</a>")));
	DD_EXPECT(t, lf_xmp_meta_empty(meta));
	lf_xmp_meta_destroy(meta, t->alloc);
}

/* ---- Packets parsed, edited and written as the toolkit does ------------------------------------------------------ */

static dd_string packet_of(dd_string body)
{
	return lft_concat(3,
	                  dd_string_cstr(
						  "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>"
						  "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
						  "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
						  "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
						  "xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmlns:exif=\"http://ns.adobe.com/exif/1.0/\" "
						  "xmlns:tiff=\"http://ns.adobe.com/tiff/1.0/\" "
						  "xmlns:photoshop=\"http://ns.adobe.com/photoshop/1.0/\" "
						  "xmlns:xmpDM=\"http://ns.adobe.com/xmp/1.0/DynamicMedia/\">"),
	                  body, dd_string_cstr("</rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>"));
}

static dd_string packet(const char* body)
{
	return packet_of(dd_string_cstr(body));
}

static lf_xmp_meta* parsed(dd_test* t, const char* text)
{
	return lft_xmp_parsed(t, dd_string_cstr(text));
}

static dd_status status_of(const lf_xmp_meta* m)
{
	return m != NULL ? lf_xmp_meta_status(m).status : DD_NO_MEMORY;
}

/* The status's words, copied into the test's arena. */
static dd_string message_of(const lf_xmp_meta* m)
{
	dd_error e;
	if (m == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	e = lf_xmp_meta_status(m);
	return dd_string_of_bytes(lft_str(e.text));
}

static bool empty_of(const lf_xmp_meta* m)
{
	return m != NULL && lf_xmp_meta_empty(m);
}

static dd_string about_of(const lf_xmp_meta* m)
{
	return m != NULL ? lf_xmp_meta_about(m) : dd_string_cstr("<absent>");
}

static bool exists(lf_xmp_meta* m, dd_string schema, const char* path)
{
	return m != NULL && lf_xmp_exists(m, schema, dd_string_cstr(path));
}

static int32_t count_items(lf_xmp_meta* m, dd_string schema, const char* array)
{
	return m != NULL ? lf_xmp_count_array_items(m, schema, dd_string_cstr(array)) : -1;
}

static bool option_of(lf_xmp_meta* m, dd_string schema, const char* path, lf_xmp_option* options)
{
	return m != NULL && lf_xmp_get_property(m, schema, dd_string_cstr(path), NULL, options);
}

/* A value the API gives: a view into the packet, valid only until the packet changes; "<absent>" where there is
   none. */
static dd_string get(lf_xmp_meta* m, dd_string schema, const char* path)
{
	dd_string value = dd_string_make(NULL, 0);
	if (m == NULL || !lf_xmp_get_property(m, schema, dd_string_cstr(path), &value, NULL))
	{
		return dd_string_cstr("<absent>");
	}
	return value;
}

static bool item_text(lf_xmp_meta* m, dd_string schema, const char* array, int32_t index, dd_string* value)
{
	return m != NULL && lf_xmp_get_array_item(m, schema, dd_string_cstr(array), index, value, NULL);
}

static bool localized_text(lf_xmp_meta* m, dd_string schema, const char* array, const char* generic,
                           const char* specific, dd_string* lang, dd_string* value)
{
	return m != NULL && lf_xmp_get_localized_text(m, schema, dd_string_cstr(array), dd_string_cstr(generic),
	                                              dd_string_cstr(specific), lang, value, NULL);
}

static dd_string x_default(lf_xmp_meta* m, dd_string schema, const char* array)
{
	dd_string lang = dd_string_make(NULL, 0);
	dd_string value = dd_string_make(NULL, 0);
	return localized_text(m, schema, array, "", "x-default", &lang, &value) ? value : dd_string_cstr("<absent>");
}

static bool set_text(lf_xmp_meta* m, dd_string schema, const char* path, const char* value, lf_xmp_option options)
{
	return m != NULL && lf_xmp_set_property(m, schema, dd_string_cstr(path), dd_string_cstr(value), options);
}

static bool set_int(lf_xmp_meta* m, dd_string schema, const char* path, int32_t value)
{
	return m != NULL && lf_xmp_set_property_int(m, schema, dd_string_cstr(path), value, 0);
}

static bool set_localized_text(lf_xmp_meta* m, dd_string schema, const char* array, const char* generic,
                               const char* specific, const char* value)
{
	return m != NULL && lf_xmp_set_localized_text(m, schema, dd_string_cstr(array), dd_string_cstr(generic),
	                                              dd_string_cstr(specific), dd_string_cstr(value));
}

static bool set_composite(lf_xmp_meta* m, dd_string schema, const char* path, lf_xmp_option options)
{
	return m != NULL && lf_xmp_set_composite(m, schema, dd_string_cstr(path), options);
}

static bool append_item(lf_xmp_meta* m, dd_string schema, const char* array, lf_xmp_option array_options,
                        const char* value)
{
	return m != NULL &&
	       lf_xmp_append_array_item(m, schema, dd_string_cstr(array), array_options, dd_string_cstr(value), 0);
}

static bool delete_node(lf_xmp_meta* m, dd_string schema, const char* path)
{
	return m != NULL && lf_xmp_delete_property(m, schema, dd_string_cstr(path));
}

static dd_string register_namespace(lf_xmp_meta* m, dd_string uri, const char* suggested)
{
	return m != NULL ? lf_xmp_register_namespace(m, uri, dd_string_cstr(suggested)) : dd_string_make(NULL, 0);
}

/* Every node of a packet in document order, packed into the test's arena. */
static const lf_xmp_property_listing* properties_of(dd_test* t, const lf_xmp_meta* m)
{
	dd_pack pack = lft_pack();
	const lf_xmp_property_listing* out = NULL;
	if (m == NULL || !DD_EXPECT_OK(t, lf_xmp_list_properties(m, lft_scratch(), &pack, &out, NULL)))
	{
		return NULL;
	}
	return out;
}

/* Every node but the schemas, as "path=value;" or "path;". */
static dd_string dump(dd_test* t, const lf_xmp_meta* m)
{
	const lf_xmp_property_listing* l = properties_of(t, m);
	lft_buf out = lft_builder();
	size_t i;

	if (l != NULL)
	{
		const lf_xmp_property_info_list items = lf_xmp_property_listing_items(l);
		for (i = 0; i < items.len; ++i)
		{
			const dd_string path = lft_block_text(&l->block, items.p[i].path);
			const dd_string value = lft_block_text(&l->block, items.p[i].value);
			if (path.len == 0)
			{
				continue;
			}
			lft_put(&out, dd_string_bytes(path));
			if (value.len != 0)
			{
				lft_put_text(&out, "=");
				lft_put(&out, dd_string_bytes(value));
			}
			lft_put_text(&out, ";");
		}
	}
	return dd_string_of_bytes(lft_buf_view(&out));
}

static bool has_text(dd_string hay, const char* needle)
{
	return lft_contains(dd_string_bytes(hay), lft_text(needle));
}

static size_t find_text(dd_string hay, const char* needle)
{
	const size_t n = strlen(needle);
	size_t i;
	for (i = 0; n != 0 && i + n <= hay.len; ++i)
	{
		if (memcmp(hay.p + i, needle, n) == 0)
		{
			return i;
		}
	}
	return SIZE_MAX;
}

static bool begins_with(dd_string s, const char* prefix)
{
	const size_t n = strlen(prefix);
	return s.len >= n && (n == 0 || memcmp(s.p, prefix, n) == 0);
}

static bool ends_with(dd_string s, const char* suffix)
{
	const size_t n = strlen(suffix);
	return s.len >= n && (n == 0 || memcmp(s.p + s.len - n, suffix, n) == 0);
}

/* The text cut where needle begins, plus extra bytes. */
static dd_string cut_at(dd_string text, const char* needle, size_t extra)
{
	const size_t at = find_text(text, needle);
	return at == SIZE_MAX ? text : dd_string_make(text.p, at + extra < text.len ? at + extra : text.len);
}

static void same_dump(dd_test* t, const lf_xmp_meta* expected, const lf_xmp_meta* actual)
{
	DD_EXPECT_BYTES(t, dd_string_bytes(dump(t, expected)), dd_string_bytes(dump(t, actual)));
}

static void xmp_parses_element_and_attribute_properties(dd_test* t)
{
	lf_xmp_meta* m;
	lf_xmp_meta* attrs;
	int32_t rating = 0;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<xmp:Rating>4</xmp:Rating><xmp:Label>Red</xmp:Label>"));
	DD_EXPECT_STR(t, "4", get(m, LF_XMP_NS_XMP, "Rating"));
	DD_EXPECT_STR(t, "Red", get(m, LF_XMP_NS_XMP, "Label"));

	attrs = parsed(
		t, "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
		   "<rdf:Description rdf:about='' xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmp:Rating='5' xmp:Label='Blue'/>"
		   "</rdf:RDF></x:xmpmeta>");
	DD_EXPECT_STR(t, "5", get(attrs, LF_XMP_NS_XMP, "Rating"));
	DD_EXPECT_STR(t, "Blue", get(attrs, LF_XMP_NS_XMP, "Label"));

	DD_EXPECT(t,
	          attrs != NULL && lf_xmp_get_property_int(attrs, LF_XMP_NS_XMP, dd_string_cstr("Rating"), &rating, NULL));
	DD_EXPECT_EQ_I64(t, 5, rating);
	lft_end(t);
}

static void xmp_reads_a_packet_without_x_xmpmeta_or_a_wrapper(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = parsed(t,
	           "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
	           "<rdf:Description xmlns:xmp='http://ns.adobe.com/xap/1.0/'><xmp:Rating>2</xmp:Rating></rdf:Description>"
	           "</rdf:RDF>");
	DD_EXPECT_STR(t, "2", get(m, LF_XMP_NS_XMP, "Rating"));
	lft_end(t);
}

static void xmp_keeps_what_precedes_a_truncation(dd_test* t)
{
	dd_string text;
	dd_string cdata;
	lf_xmp_meta* m;

	lft_begin(t);
	text = cut_at(packet("<xmp:Rating>3</xmp:Rating><xmp:Label>Green</xmp:Label>"), "<xmp:Label>", 6);
	m = lft_xmp_parsed(t, text);
	DD_EXPECT_STR(t, "3", get(m, LF_XMP_NS_XMP, "Rating"));
	DD_EXPECT_STR(t, "<absent>", get(m, LF_XMP_NS_XMP, "Label"));

	/* Expat delivers an unterminated CDATA section's content. A "]" that could still begin "]]>" is held back, but the
	   space the toolkit appends to 8-bit input settles it as text. */
	cdata = cut_at(packet("<xmp:Label>a<![CDATA[bc]]></xmp:Label>"), "]]>", 1);
	DD_EXPECT_STR(t, "abc] ", get(lft_xmp_parsed(t, cdata), LF_XMP_NS_XMP, "Label"));
	lft_end(t);
}

static void xmp_leaves_an_object_empty_for_text_with_no_rdf(dd_test* t)
{
	lft_begin(t);
	DD_EXPECT(t, empty_of(parsed(t, "")));
	DD_EXPECT(t, empty_of(parsed(t, "not xml at all")));
	DD_EXPECT(t, empty_of(parsed(t, "<x:xmpmeta xmlns:x='adobe:ns:meta/'/>")));
	DD_EXPECT(t,
	          empty_of(parsed(t, "<?xpacket begin=''?><x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF "
	                             "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'><rdf:Description/></rdf:RDF>"
	                             "</x:xmpmeta>")));
	lft_end(t);
}

static void xmp_stops_at_junk_after_the_root_but_keeps_the_root(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = lft_xmp_parsed(t, lft_concat(2, packet("<xmp:Rating>1</xmp:Rating>"), dd_string_cstr("<junk/>")));
	DD_EXPECT_STR(t, "1", get(m, LF_XMP_NS_XMP, "Rating"));
	lft_end(t);
}

static void xmp_keeps_what_precedes_nesting_no_writer_makes_rather_than_run_out_of_stack(dd_test* t)
{
	lft_buf deep;
	lft_buf bare;
	lft_buf nested;
	lf_xmp_meta* m;
	lf_xmp_meta* ordinary;
	int i;

	lft_begin(t);
	/* Each level of the walk after the parse, and of the tree's destruction, is a call: ten thousand levels, closed or
	   not, ran a thread out of stack. A cap stops there and keeps what came before. */
	deep = lft_builder();
	lft_put_text(&deep, "<xmp:Rating>2</xmp:Rating><p:a xmlns:p='urn:p'>");
	for (i = 0; i < 10000; ++i)
	{
		lft_put_text(&deep, "<p:a>");
	}
	m = lft_xmp_parsed(t, packet_of(dd_string_of_bytes(lft_buf_view(&deep))));
	DD_EXPECT_STR(t, "2", get(m, LF_XMP_NS_XMP, "Rating"));

	bare = lft_builder();
	for (i = 0; i < 10000; ++i)
	{
		lft_put_text(&bare, "<a>");
	}
	DD_EXPECT(t, empty_of(lft_xmp_parsed(t, dd_string_of_bytes(lft_buf_view(&bare)))));

	/* A packet as deep as real ones go reads whole. */
	nested = lft_builder();
	lft_put_text(&nested, "<p:s xmlns:p='urn:p' rdf:parseType='Resource'>");
	for (i = 0; i < 20; ++i)
	{
		lft_put_text(&nested, "<p:s rdf:parseType='Resource'>");
	}
	lft_put_text(&nested, "<p:v>leaf</p:v>");
	for (i = 0; i < 21; ++i)
	{
		lft_put_text(&nested, "</p:s>");
	}
	lft_put_text(&nested, "<xmp:Label>Red</xmp:Label>");
	ordinary = lft_xmp_parsed(t, packet_of(dd_string_of_bytes(lft_buf_view(&nested))));
	DD_EXPECT_STR(t, "Red", get(ordinary, LF_XMP_NS_XMP, "Label"));
	lft_end(t);
}

static void xmp_turns_simple_dublin_core_values_into_arrays(dd_test* t)
{
	lf_xmp_meta* m;
	lf_xmp_option options = 0;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<dc:title>Lisbon</dc:title><dc:subject>tram</dc:subject><dc:creator>Ana</dc:creator>"
	                             "<dc:rights/>"));

	DD_EXPECT(t, option_of(m, LF_XMP_NS_DC, "title", &options));
	DD_EXPECT(t, lf_xmp_is_alt_text(options));
	DD_EXPECT_STR(t, "Lisbon", x_default(m, LF_XMP_NS_DC, "title"));

	DD_EXPECT(t, option_of(m, LF_XMP_NS_DC, "subject", &options));
	DD_EXPECT(t, lf_xmp_is_array(options) && !lf_xmp_is_ordered(options));
	DD_EXPECT_EQ_I64(t, 1, count_items(m, LF_XMP_NS_DC, "subject"));
	DD_EXPECT_STR(t, "tram", get(m, LF_XMP_NS_DC, "subject[1]"));

	DD_EXPECT(t, option_of(m, LF_XMP_NS_DC, "creator", &options));
	DD_EXPECT(t, lf_xmp_is_ordered(options));

	/* An empty value is an empty array, not an array holding an empty item. */
	DD_EXPECT(t, exists(m, LF_XMP_NS_DC, "rights"));
	DD_EXPECT_EQ_I64(t, 0, count_items(m, LF_XMP_NS_DC, "rights"));
	lft_end(t);
}

static void xmp_keeps_an_empty_subject_bag_as_an_explicit_empty_list(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<dc:subject><rdf:Bag/></dc:subject>"));
	DD_EXPECT(t, exists(m, LF_XMP_NS_DC, "subject"));
	DD_EXPECT_EQ_I64(t, 0, count_items(m, LF_XMP_NS_DC, "subject"));
	lft_end(t);
}

static void xmp_moves_explicit_aliases_to_their_actual_properties(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<tiff:Artist>Ann</tiff:Artist><photoshop:Caption>Quay</photoshop:Caption>"
	                             "<exif:DateTimeDigitized>2020-01-02T03:04:05</exif:DateTimeDigitized>"));

	DD_EXPECT_STR(t, "Ann", get(m, LF_XMP_NS_DC, "creator[1]"));
	DD_EXPECT_STR(t, "Quay", x_default(m, LF_XMP_NS_DC, "description"));
	DD_EXPECT_STR(t, "2020-01-02T03:04:05", get(m, LF_XMP_NS_XMP, "CreateDate"));

	/* Reading through an alias reaches the actual property. */
	DD_EXPECT_STR(t, "2020-01-02T03:04:05", get(m, LF_XMP_NS_EXIF, "DateTimeDigitized"));
	DD_EXPECT_STR(t, "Ann", get(m, LF_XMP_NS_TIFF, "Artist"));

	DD_EXPECT(t, !has_text(dump(t, m), "tiff:"));
	DD_EXPECT(t, !has_text(dump(t, m), "exif:DateTimeDigitized"));
	lft_end(t);
}

static void xmp_drops_an_alias_whose_actual_property_exists(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<xmp:CreateDate>2021-05-05</xmp:CreateDate>"
	                             "<exif:DateTimeDigitized>1999-09-09</exif:DateTimeDigitized>"));
	DD_EXPECT_STR(t, "2021-05-05", get(m, LF_XMP_NS_XMP, "CreateDate"));
	DD_EXPECT_STR(t, "2021-05-05", get(m, LF_XMP_NS_EXIF, "DateTimeDigitized"));
	lft_end(t);
}

static void xmp_rejects_an_alias_to_x_default_that_has_its_own_language(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = lft_xmp(t);
	if (m != NULL)
	{
		DD_EXPECT(t, !lf_xmp_meta_parse(m, packet("<photoshop:Caption xml:lang='fr'>Quai</photoshop:Caption>")));
		DD_EXPECT(t, empty_of(m));
		DD_EXPECT_STATUS(t, DD_MALFORMED, status_of(m));
		DD_EXPECT(t, message_of(m).len != 0);

		/* A packet parsed whole, or a clear, starts the packet's status anew. */
		DD_EXPECT(t, lf_xmp_meta_parse(m, packet("<dc:format>image/png</dc:format>")));
		DD_EXPECT_STATUS(t, DD_OK, status_of(m));
		DD_EXPECT(t, !lf_xmp_meta_parse(m, packet("<photoshop:Caption xml:lang='fr'>Quai</photoshop:Caption>")));
		lf_xmp_meta_clear(m);
		DD_EXPECT_STATUS(t, DD_OK, status_of(m));
	}
	lft_end(t);
}

static void xmp_writes_through_an_alias(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = lft_xmp(t);
	(void)set_text(m, LF_XMP_NS_EXIF, "DateTimeDigitized", "2022-02-02T02:02:02", 0);
	DD_EXPECT_STR(t, "2022-02-02T02:02:02", get(m, LF_XMP_NS_XMP, "CreateDate"));

	(void)set_text(m, LF_XMP_NS_TIFF, "ImageDescription", "Harbour", 0);
	DD_EXPECT_STR(t, "Harbour", x_default(m, LF_XMP_NS_DC, "description"));
	lft_end(t);
}

static void xmp_chooses_localized_text_as_the_toolkit_does(dd_test* t)
{
	lf_xmp_meta* m;
	dd_string lang = dd_string_make(NULL, 0);
	dd_string value = dd_string_make(NULL, 0);

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<dc:title><rdf:Alt><rdf:li xml:lang='fr'>Quai</rdf:li>"
	                             "<rdf:li xml:lang='en-us'>Quay</rdf:li></rdf:Alt></dc:title>"));

	DD_EXPECT(t, localized_text(m, LF_XMP_NS_DC, "title", "", "x-default", &lang, &value));
	DD_EXPECT_STR(t, "fr", lang);
	DD_EXPECT_STR(t, "Quai", value);

	DD_EXPECT(t, localized_text(m, LF_XMP_NS_DC, "title", "en", "en-GB", &lang, &value));
	DD_EXPECT_STR(t, "en-US", lang);
	DD_EXPECT_STR(t, "Quay", value);
	lft_end(t);
}

static void xmp_puts_x_default_first_and_mirrors_a_two_item_array(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<dc:title><rdf:Alt><rdf:li xml:lang='de'>Kai</rdf:li>"
	                             "<rdf:li xml:lang='x-default'>Quay</rdf:li></rdf:Alt></dc:title>"));

	DD_EXPECT_STR(t, "x-default", get(m, LF_XMP_NS_DC, "title[1]/?xml:lang"));
	DD_EXPECT_STR(t, "Quay", get(m, LF_XMP_NS_DC, "title[1]"));
	DD_EXPECT_STR(t, "Quay", get(m, LF_XMP_NS_DC, "title[2]"));
	lft_end(t);
}

static void xmp_sets_localized_text_as_the_toolkit_does(dd_test* t)
{
	lf_xmp_meta* m;
	lf_xmp_meta* other;

	lft_begin(t);
	m = lft_xmp(t);
	(void)set_localized_text(m, LF_XMP_NS_DC, "title", "", "x-default", "One");
	DD_EXPECT_EQ_I64(t, 1, count_items(m, LF_XMP_NS_DC, "title"));
	DD_EXPECT_STR(t, "One", x_default(m, LF_XMP_NS_DC, "title"));

	(void)set_localized_text(m, LF_XMP_NS_DC, "title", "", "x-default", "Two");
	DD_EXPECT_EQ_I64(t, 1, count_items(m, LF_XMP_NS_DC, "title"));
	DD_EXPECT_STR(t, "Two", x_default(m, LF_XMP_NS_DC, "title"));

	/* A specific language gets its own item; x-default, the only item until now, follows it. */
	(void)set_localized_text(m, LF_XMP_NS_DC, "title", "", "fr", "Deux");
	DD_EXPECT_EQ_I64(t, 2, count_items(m, LF_XMP_NS_DC, "title"));
	DD_EXPECT_STR(t, "Deux", x_default(m, LF_XMP_NS_DC, "title"));

	other = lft_xmp_parsed(t, packet("<dc:title><rdf:Alt><rdf:li xml:lang='fr'>Quai</rdf:li></rdf:Alt></dc:title>"));
	(void)set_localized_text(other, LF_XMP_NS_DC, "title", "", "x-default", "Quay");
	DD_EXPECT_EQ_I64(t, 2, count_items(other, LF_XMP_NS_DC, "title"));
	DD_EXPECT_STR(t, "x-default", get(other, LF_XMP_NS_DC, "title[1]/?xml:lang"));
	DD_EXPECT_STR(t, "Quai", get(other, LF_XMP_NS_DC, "title[2]"));
	lft_end(t);
}

static void xmp_appends_and_counts_array_items(dd_test* t)
{
	lf_xmp_meta* m;
	dd_string value = dd_string_make(NULL, 0);
	lf_xmp_option options = 0;

	lft_begin(t);
	m = lft_xmp(t);
	(void)append_item(m, LF_XMP_NS_DC, "subject", LF_XMP_VALUE_IS_ARRAY, "a");
	(void)append_item(m, LF_XMP_NS_DC, "subject", LF_XMP_VALUE_IS_ARRAY, "b");
	DD_EXPECT_EQ_I64(t, 2, count_items(m, LF_XMP_NS_DC, "subject"));

	DD_EXPECT(t, item_text(m, LF_XMP_NS_DC, "subject", 2, &value));
	DD_EXPECT_STR(t, "b", value);
	DD_EXPECT(t, !item_text(m, LF_XMP_NS_DC, "subject", 3, &value));
	DD_EXPECT_STATUS(t, DD_OK, status_of(m));
	/* An index the toolkit throws for is kept in the status, as a failed edit is. */
	DD_EXPECT(t, !item_text(m, LF_XMP_NS_DC, "subject", 0, &value));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, status_of(m));
	if (m != NULL)
	{
		lf_xmp_meta_clear(m);
	}

	(void)set_composite(m, LF_XMP_NS_DC, "creator", LF_XMP_ARRAY_IS_ORDERED);
	DD_EXPECT(t, option_of(m, LF_XMP_NS_DC, "creator", &options));
	DD_EXPECT(t, lf_xmp_is_ordered(options));
	DD_EXPECT_EQ_I64(t, 0, count_items(m, LF_XMP_NS_DC, "creator"));
	DD_EXPECT(t, !append_item(m, LF_XMP_NS_DC, "description", 0, "x"));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, status_of(m));
	lft_end(t);
}

static void xmp_refuses_a_value_for_a_composite_and_replaces_with_delete_existing(dd_test* t)
{
	lf_xmp_meta* m;
	dd_string first;
	dd_pack pack;
	const lf_xmp_text* refused = NULL;
	dd_error refused_error;

	lft_begin(t);
	memset(&refused_error, 0, sizeof refused_error);
	m = lft_xmp_parsed(t, packet("<tiff:Orientation>6</tiff:Orientation><dc:title>T</dc:title>"));
	DD_EXPECT(t, !set_text(m, LF_XMP_NS_DC, "title", "plain", 0));
	first = message_of(m);
	DD_EXPECT(t, first.len != 0);

	DD_EXPECT(t, set_text(m, LF_XMP_NS_TIFF, "Orientation", "1", LF_XMP_DELETE_EXISTING));
	DD_EXPECT_STR(t, "1", get(m, LF_XMP_NS_TIFF, "Orientation"));

	/* The status keeps the first failure, through later edits that succeed or fail. */
	DD_EXPECT(t, !set_text(m, dd_string_cstr("http://unregistered.example/"), "x", "y", 0));
	DD_EXPECT(t, status_of(m) != DD_OK);
	DD_EXPECT_BYTES(t, dd_string_bytes(first), dd_string_bytes(message_of(m)));

	/* Nor is the packet serialized as though the edit were made. */
	pack = lft_pack();
	DD_EXPECT(t, m != NULL && lf_xmp_serialize(m, NULL, lft_scratch(), &pack, &refused, &refused_error) != DD_OK);
	DD_EXPECT_BYTES(t, dd_string_bytes(first), lft_text(refused_error.text));
	lft_end(t);
}

static void xmp_deletes_a_property_and_an_emptied_schema(dd_test* t)
{
	lf_xmp_meta* m;
	const lf_xmp_property_listing* l;
	size_t i;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<xmp:Label>Red</xmp:Label><dc:title>T</dc:title>"));
	(void)delete_node(m, LF_XMP_NS_XMP, "Label");
	DD_EXPECT(t, !exists(m, LF_XMP_NS_XMP, "Label"));

	l = properties_of(t, m);
	if (l != NULL)
	{
		const lf_xmp_property_info_list items = lf_xmp_property_listing_items(l);
		DD_EXPECT(t, items.len != 0);
		for (i = 0; i < items.len; ++i)
		{
			DD_EXPECT(t, !dd_string_eq(lft_block_text(&l->block, items.p[i].schema), LF_XMP_NS_XMP));
		}
	}

	/* Deleting what is gone is no fault. */
	(void)delete_node(m, LF_XMP_NS_XMP, "Label");
	DD_EXPECT_STATUS(t, DD_OK, status_of(m));
	lft_end(t);
}

static void xmp_iterates_schemas_properties_qualifiers_and_children_in_order(dd_test* t)
{
	lf_xmp_meta* m;
	const lf_xmp_property_listing* l;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<dc:title><rdf:Alt><rdf:li xml:lang='x-default'>T</rdf:li></rdf:Alt></dc:title>"
	                             "<dc:subject><rdf:Bag><rdf:li>a</rdf:li><rdf:li>b</rdf:li></rdf:Bag></dc:subject>"
	                             "<exif:Flash rdf:parseType='Resource'><exif:Fired>True</exif:Fired></exif:Flash>"));

	DD_EXPECT_STR(t,
	              "dc:title;dc:title[1]=T;dc:title[1]/?xml:lang=x-default;dc:subject;dc:subject[1]=a;"
	              "dc:subject[2]=b;exif:Flash;exif:Flash/exif:Fired=True;",
	              dump(t, m));

	l = properties_of(t, m);
	if (l != NULL)
	{
		const lf_xmp_property_info_list items = lf_xmp_property_listing_items(l);
		DD_EXPECT(t, items.len != 0);
		if (items.len != 0)
		{
			DD_EXPECT(t, lft_block_text(&l->block, items.p[0].path).len == 0 && lf_xmp_is_schema(items.p[0].options));
			DD_EXPECT(t, dd_string_eq(LF_XMP_NS_DC, lft_block_text(&l->block, items.p[0].schema)));
		}
	}
	lft_end(t);
}

static void xmp_names_nodes_by_the_registered_prefix(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = parsed(t, "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
	              "<rdf:Description xmlns:d='http://purl.org/dc/elements/1.1/'><d:format>image/jpeg</d:format>"
	              "</rdf:Description></rdf:RDF>");
	DD_EXPECT_STR(t, "dc:format=image/jpeg;", dump(t, m));
	lft_end(t);
}

static void xmp_registers_unknown_namespaces_and_keeps_prefixes_unique(dd_test* t)
{
	lf_xmp_meta* m;
	dd_string prefix = dd_string_make(NULL, 0);

	lft_begin(t);
	m = parsed(
		t, "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
		   "<rdf:Description xmlns:dc='http://example.com/not-dc/'><dc:thing>x</dc:thing></rdf:Description></rdf:RDF>");

	DD_EXPECT(t, m != NULL && lf_xmp_namespace_prefix(m, dd_string_cstr("http://example.com/not-dc/"), &prefix));
	DD_EXPECT_STR(t, "dc_1_:", prefix);
	DD_EXPECT_STR(t, "x", get(m, dd_string_cstr("http://example.com/not-dc/"), "thing"));
	DD_EXPECT_STR(t, "GPano:", register_namespace(m, LF_XMP_NS_GPANO, "GPano"));
	lft_end(t);
}

/* Each URI declared under a prefix already taken probed every numbered prefix from 1, so a packet declaring one prefix
   for many URIs cost the square of their number. The numbering found from where the last probe stopped is the same, a
   number taken in between included. */
static void xmp_numbers_a_prefix_declared_for_many_namespaces_as_before_without_probing_from_1(dd_test* t)
{
	lf_xmp_meta* m;
	dd_string kept[8];
	dd_string last = dd_string_make(NULL, 0);
	uint64_t n;

	lft_begin(t);
	memset(kept, 0, sizeof kept);
	m = lft_xmp(t);
	DD_EXPECT_STR(t, "lfprobe_3_:", register_namespace(m, dd_string_cstr("urn:libfiles-probe:taken"), "lfprobe_3_"));

	for (n = 0; n < 50000; ++n)
	{
		const dd_string uri = lft_concat(2, dd_string_cstr("urn:libfiles-probe:"), lft_u64_text(n));
		last = register_namespace(m, uri, "lfprobe");
		if (n < 8)
		{
			kept[n] = last;
		}
	}

	DD_EXPECT_STR(t, "lfprobe:", kept[0]);
	DD_EXPECT_STR(t, "lfprobe_1_:", kept[1]);
	DD_EXPECT_STR(t, "lfprobe_2_:", kept[2]);
	DD_EXPECT_STR(t, "lfprobe_4_:", kept[3]);
	DD_EXPECT_STR(t, "lfprobe_50000_:", last);
	DD_EXPECT_BYTES(t, dd_string_bytes(kept[7]),
	                dd_string_bytes(register_namespace(m, dd_string_cstr("urn:libfiles-probe:7"), "lfprobe")));
	lft_end(t);
}

static void xmp_reads_qualified_values_written_with_rdf_value(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<dc:format rdf:parseType='Resource'><rdf:value>image/png</rdf:value>"
	                             "<xmp:Label>q</xmp:Label></dc:format>"));
	DD_EXPECT_STR(t, "image/png", get(m, LF_XMP_NS_DC, "format"));
	DD_EXPECT_STR(t, "q", get(m, LF_XMP_NS_DC, "format/?xmp:Label"));
	lft_end(t);
}

static void xmp_reads_structs_written_as_nested_descriptions_and_as_attributes(dd_test* t)
{
	lf_xmp_meta* nested;
	lf_xmp_meta* attributes;
	lf_xmp_meta* uri;
	lf_xmp_option options = 0;

	lft_begin(t);
	nested = lft_xmp_parsed(t, packet("<exif:Flash><rdf:Description><exif:Fired>False</exif:Fired>"
	                                  "<exif:Mode>2</exif:Mode></rdf:Description></exif:Flash>"));
	DD_EXPECT_STR(t, "False", get(nested, LF_XMP_NS_EXIF, "Flash/exif:Fired"));
	DD_EXPECT_STR(t, "2", get(nested, LF_XMP_NS_EXIF, "Flash/exif:Mode"));

	attributes = lft_xmp_parsed(t, packet("<exif:Flash exif:Fired='True' exif:Mode='1'/>"));
	DD_EXPECT_STR(t, "True", get(attributes, LF_XMP_NS_EXIF, "Flash/exif:Fired"));

	uri = lft_xmp_parsed(t, packet("<xmp:BaseURL rdf:resource='http://example.com/'/>"));
	DD_EXPECT(t, option_of(uri, LF_XMP_NS_XMP, "BaseURL", &options));
	DD_EXPECT(t, (options & (lf_xmp_option)LF_XMP_VALUE_IS_URI) != 0);
	lft_end(t);
}

static void xmp_repairs_latin_1_bytes_and_controls_in_8_bit_input(dd_test* t)
{
	lf_xmp_meta* m;
	lf_xmp_meta* copyright;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<xmp:Label>caf\xE9\x01x &#x1F;y \x80</xmp:Label>"));
	DD_EXPECT_STR(t, "caf\xC3\xA9 x  y \xE2\x82\xAC", get(m, LF_XMP_NS_XMP, "Label"));

	/* The toolkit blanks any two-digit hex reference; libfiles blanks only controls. */
	copyright = lft_xmp_parsed(t, packet("<xmp:Label>&#xA9; Ann</xmp:Label>"));
	DD_EXPECT_STR(t, "\xC2\xA9 Ann", get(copyright, LF_XMP_NS_XMP, "Label"));
	lft_end(t);
}

/* Each byte taken as Windows-1252 can take three of UTF-8, more than the packet's markup leaves room for. */
static void xmp_repairs_a_long_run_of_windows_1252_bytes(dd_test* t)
{
	enum
	{
		run = 1000
	};
	static char body[run + 32];
	static char expected[run * 3 + 1];
	lf_xmp_meta* m;
	size_t n = 0;

	lft_begin(t);
	memcpy(body, "<xmp:Label>", 11);
	n = 11;
	memset(body + n, 0x80, run);
	n += run;
	memcpy(body + n, "</xmp:Label>", 13);
	for (size_t i = 0; i < run; ++i)
	{
		memcpy(expected + i * 3, "\xE2\x82\xAC", 3);
	}
	expected[run * 3] = '\0';

	m = lft_xmp_parsed(t, packet(body));
	DD_EXPECT_STR(t, expected, get(m, LF_XMP_NS_XMP, "Label"));
	lft_end(t);
}

/* UTF-8 of up to three bytes a character, as UTF-16LE after its byte-order mark. */
static dd_string utf16_of(dd_string utf8)
{
	lft_buf out = lft_builder();
	size_t i;

	lft_put_u8(&out, 0xFF);
	lft_put_u8(&out, 0xFE);
	for (i = 0; i < utf8.len; ++i)
	{
		const uint32_t c = utf8.p[i];
		uint32_t cp = c;
		if (c >= 0xC0 && c < 0xE0 && i + 1 < utf8.len)
		{
			cp = ((c & 0x1Fu) << 6) | (utf8.p[i + 1] & 0x3Fu);
			i += 1;
		}
		else if (c >= 0xE0 && i + 2 < utf8.len)
		{
			cp = ((c & 0x0Fu) << 12) | ((utf8.p[i + 1] & 0x3Fu) << 6) | (utf8.p[i + 2] & 0x3Fu);
			i += 2;
		}
		lft_put_le16(&out, cp);
	}
	return dd_string_of_bytes(lft_buf_view(&out));
}

static void xmp_decodes_utf_16_input(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = lft_xmp_parsed(t, utf16_of(packet("<xmp:Label>Gr\xC3\xBCn</xmp:Label>")));
	DD_EXPECT_STR(t, "Gr\xC3\xBCn", get(m, LF_XMP_NS_XMP, "Label"));
	lft_end(t);
}

static void xmp_decodes_references_cdata_and_line_ends(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<xmp:Label>a &amp; b &lt;&#x41;&#66;<![CDATA[<c>]]>\r\nd</xmp:Label>"));
	DD_EXPECT_STR(t, "a & b <AB<c>\nd", get(m, LF_XMP_NS_XMP, "Label"));
	lft_end(t);
}

static void xmp_skips_a_doctype(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = parsed(t, "<?xml version='1.0'?><!DOCTYPE x [<!ELEMENT x ANY>]>"
	              "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
	              "<rdf:Description xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmp:Rating='1'/></rdf:RDF>");
	DD_EXPECT_STR(t, "1", get(m, LF_XMP_NS_XMP, "Rating"));
	lft_end(t);
}

static void xmp_prefers_the_x_xmpmeta_root_among_several(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = parsed(
		t, "<doc><rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
		   "<rdf:Description xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmp:Rating='1'/></rdf:RDF>"
		   "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
		   "<rdf:Description xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmp:Rating='2'/></rdf:RDF></x:xmpmeta></doc>");
	DD_EXPECT_STR(t, "2", get(m, LF_XMP_NS_XMP, "Rating"));
	lft_end(t);
}

static void xmp_applies_the_toolkit_s_touch_ups(dd_test* t)
{
	lf_xmp_meta* m;
	lf_xmp_meta* uuid;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<exif:UserComment>note</exif:UserComment>"
	                             "<exif:DateTimeOriginal>2019-03-04T10:00:00</exif:DateTimeOriginal>"
	                             "<exif:GPSTimeStamp>T12:30:00Z</exif:GPSTimeStamp>"
	                             "<xmpDM:copyright>(c) Ann</xmpDM:copyright>"));

	DD_EXPECT_STR(t, "note", x_default(m, LF_XMP_NS_EXIF, "UserComment"));
	DD_EXPECT_STR(t, "2019-03-04T12:30:00Z", get(m, LF_XMP_NS_EXIF, "GPSTimeStamp"));
	DD_EXPECT_STR(t, "\n\n(c) Ann", x_default(m, LF_XMP_NS_DC, "rights"));
	DD_EXPECT(t, !exists(m, LF_XMP_NS_DM, "copyright"));

	uuid = parsed(t, "<rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
	                 "<rdf:Description rdf:about='uuid:1234' xmlns:xmp='http://ns.adobe.com/xap/1.0/' xmp:Rating='1'/>"
	                 "</rdf:RDF>");
	DD_EXPECT_STR(t, "uuid:1234", get(uuid, LF_XMP_NS_XMP_MM, "InstanceID"));
	DD_EXPECT_STR(t, "", about_of(uuid));
	lft_end(t);
}

/* Where dc:rights is no alt-text array, the toolkit puts the double line feed in front of xmpDM:copyright, fails to set
   dc:rights, and keeps xmpDM:copyright as it then is. */
static void xmp_keeps_an_audio_copyright_where_dc_rights_is_no_alt_text(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<dc:rights><rdf:Bag/></dc:rights><xmpDM:copyright>Ann</xmpDM:copyright>"));
	DD_EXPECT_OK(t, status_of(m));
	DD_EXPECT_STR(t, "\n\nAnn", get(m, LF_XMP_NS_DM, "copyright"));
	DD_EXPECT_EQ_I64(t, 0, count_items(m, LF_XMP_NS_DC, "rights"));
	lft_end(t);
}

enum
{
	/* Letters past a chunk of a packet's tree, so that a copy of them is an allocation of its own. */
	LONG_LETTERS = 20000
};

/* A packet, in a builder, whose body is before, n letters - a to z over and over - and after; false when it did not
   fit. */
static bool long_packet(dd_test* t, lft_buf* out, const char* attributes, const char* before, size_t n,
                        const char* after)
{
	lft_buf body = lft_builder();
	size_t i;

	lft_put_text(&body, before);
	for (i = 0; i < n; ++i)
	{
		lft_put_u8(&body, (uint32_t)('a' + i % 26));
	}
	lft_put_text(&body, after);
	lft_put_u8(&body, 0);
	if (!lft_buf_ok(t, &body))
	{
		return false;
	}
	lft_xmp_packet(out, attributes, (const char*)body.p);
	return lft_buf_ok(t, out);
}

/* A typed node's type is its namespace, then its name: a long namespace makes the type an allocation of its own. */
static void xmp_records_a_long_type_with_each_allocation_refused(dd_test* t)
{
	lft_buf xml;
	lf_xmp_meta* m;

	lft_begin(t);
	xml = lft_builder();
	if (long_packet(t, &xml, "xmlns:ex=\"http://example.com/ex/\"", "<ex:Thing><ns:Type xmlns:ns=\"http://example.com/",
	                LONG_LETTERS, "/\"/></ex:Thing>"))
	{
		m = lft_xmp_parsed(t, dd_string_of_bytes(lft_buf_view(&xml)));
		DD_EXPECT_EQ_U64(t, strlen("http://example.com/") + LONG_LETTERS + strlen("/Type"),
		                 get(m, dd_string_cstr("http://example.com/ex/"), "Thing/?rdf:type").len);
		dd_test_refuse_each(t, parse_with, &xml);
	}
	lft_end(t);
}

/* A long audio copyright moved to dc:rights, after a double line feed: on its own, after a default with no line feeds,
   and in place of what follows them. Each makes new text an allocation of its own. */
static void xmp_moves_a_long_audio_copyright_with_each_allocation_refused(dd_test* t)
{
	static const struct
	{
		const char* before;
		size_t kept; /* the length of dc:rights' default before the copyright */
	} cases[] = {
		{"<xmpDM:copyright>", 2},
		{"<dc:rights><rdf:Alt><rdf:li xml:lang=\"x-default\">Harbour</rdf:li></rdf:Alt></dc:rights><xmpDM:copyright>",
	     9},
		{"<dc:rights><rdf:Alt><rdf:li xml:lang=\"x-default\">Harbour\n\nOld</rdf:li></rdf:Alt></dc:rights>"
	     "<xmpDM:copyright>",
	     9},
	};
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		lft_buf xml = lft_builder();
		lf_xmp_meta* m;

		if (!long_packet(t, &xml,
		                 "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
		                 "xmlns:xmpDM=\"http://ns.adobe.com/xmp/1.0/DynamicMedia/\"",
		                 cases[i].before, LONG_LETTERS, "</xmpDM:copyright>"))
		{
			break;
		}
		m = lft_xmp_parsed(t, dd_string_of_bytes(lft_buf_view(&xml)));
		DD_EXPECT_EQ_U64(t, cases[i].kept + LONG_LETTERS, x_default(m, LF_XMP_NS_DC, "rights").len);
		DD_EXPECT(t, !exists(m, LF_XMP_NS_DM, "copyright"));
		dd_test_refuse_each(t, parse_with, &xml);
	}
	lft_end(t);
}

static void xmp_normalizes_language_tags(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = lft_xmp_parsed(t, packet("<dc:title><rdf:Alt><rdf:li xml:lang='EN-gb-OXENDICT'>Colour</rdf:li></rdf:Alt>"
	                             "</dc:title>"));
	DD_EXPECT_STR(t, "en-GB-oxendict", get(m, LF_XMP_NS_DC, "title[1]/?xml:lang"));
	lft_end(t);
}

static void xmp_serializes_in_the_toolkit_s_layout(dd_test* t)
{
	lf_xmp_meta* m;
	lf_xmp_serialize_options sidecar_options;
	lf_xmp_serialize_options compact_options;
	lf_xmp_serialize_options exact_options;
	dd_string texts[4];
	size_t i;

	lft_begin(t);
	m = lft_xmp(t);
	(void)set_int(m, LF_XMP_NS_XMP, "Rating", 4);
	(void)set_localized_text(m, LF_XMP_NS_DC, "title", "", "x-default", "A & <B>");
	(void)append_item(m, LF_XMP_NS_DC, "subject", LF_XMP_VALUE_IS_ARRAY, "tag");

	memset(&sidecar_options, 0, sizeof sidecar_options);
	sidecar_options.omit_packet_wrapper = true;
	texts[0] = lft_serialized(m, &sidecar_options);
	DD_EXPECT(t, begins_with(texts[0], "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\""));
	DD_EXPECT(t, has_text(texts[0], "<xmp:Rating>4</xmp:Rating>"));
	DD_EXPECT(t, has_text(texts[0], "<rdf:li xml:lang=\"x-default\">A &amp; &lt;B&gt;</rdf:li>"));
	DD_EXPECT(t, !has_text(texts[0], "xpacket"));

	texts[1] = lft_serialized(m, NULL);
	DD_EXPECT(t, begins_with(texts[1], "<?xpacket begin=\"\xEF\xBB\xBF\""));
	DD_EXPECT(t, ends_with(texts[1], "<?xpacket end=\"w\"?>"));

	memset(&compact_options, 0, sizeof compact_options);
	compact_options.use_compact_format = true;
	texts[2] = lft_serialized(m, &compact_options);
	DD_EXPECT(t, has_text(texts[2], "xmp:Rating=\"4\""));

	memset(&exact_options, 0, sizeof exact_options);
	exact_options.exact_packet_length = true;
	exact_options.padding = 4096;
	texts[3] = lft_serialized(m, &exact_options);
	DD_EXPECT_EQ_U64(t, 4096, texts[3].len);

	for (i = 0; i < 4; ++i)
	{
		same_dump(t, m, lft_xmp_parsed(t, texts[i]));
	}
	lft_end(t);
}

static void xmp_round_trips_structs_qualifiers_and_uris(dd_test* t)
{
	lf_xmp_meta* original;
	lf_xmp_serialize_options options;
	int compact;

	lft_begin(t);
	original = lft_xmp_parsed(t,
	                          packet("<exif:Flash rdf:parseType='Resource'><exif:Fired>True</exif:Fired>"
	                                 "<exif:Mode>2</exif:Mode></exif:Flash><dc:format rdf:parseType='Resource'>"
	                                 "<rdf:value>image/png</rdf:value><xmp:Label>q</xmp:Label></dc:format>"
	                                 "<xmp:BaseURL rdf:resource='http://example.com/a?b&amp;c'/>"
	                                 "<dc:description><rdf:Alt><rdf:li xml:lang='x-default'>line one\nline two</rdf:li>"
	                                 "</rdf:Alt></dc:description>"));

	for (compact = 0; compact < 2; ++compact)
	{
		memset(&options, 0, sizeof options);
		options.use_compact_format = compact != 0;
		same_dump(t, original, lft_xmp_parsed(t, lft_serialized(original, &options)));
	}
	lft_end(t);
}

static void xmp_keeps_a_value_s_control_characters_escaped(dd_test* t)
{
	lf_xmp_meta* m;

	lft_begin(t);
	m = lft_xmp(t);
	(void)set_text(m, LF_XMP_NS_XMP, "Label",
	               "a\tb\x01"
	               "c",
	               0);
	DD_EXPECT_STR(t, "a\tb c", get(m, LF_XMP_NS_XMP, "Label"));
	DD_EXPECT(t, has_text(lft_serialized(m, NULL), "a&#x9;b c"));
	lft_end(t);
}

/* The about name and the namespace URIs are read from attributes, so they may hold what an attribute escapes. Written
   back raw they broke the Description's start tag, and every property went with it. */
static void xmp_writes_its_about_name_and_namespace_uris_escaped(dd_test* t)
{
	lf_xmp_meta* original;
	lf_xmp_meta* back;
	lf_xmp_meta* exact;
	lf_xmp_serialize_options options;
	int compact;

	lft_begin(t);
	original = parsed(
		t, "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>"
		   "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
		   "<rdf:Description rdf:about=\"a?b=1&amp;c=&quot;2&quot;&lt;\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" "
		   "xmlns:lfesc=\"urn:libfiles-escape?x=1&amp;y=&quot;2&quot;\">"
		   "<xmp:Rating>3</xmp:Rating><lfesc:v>value</lfesc:v>"
		   "</rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>");
	DD_EXPECT_STR(t, "a?b=1&c=\"2\"<", about_of(original));
	DD_EXPECT_STR(t, "3", get(original, LF_XMP_NS_XMP, "Rating"));
	DD_EXPECT_STR(t, "value", get(original, dd_string_cstr("urn:libfiles-escape?x=1&y=\"2\""), "v"));

	for (compact = 0; compact < 2; ++compact)
	{
		memset(&options, 0, sizeof options);
		options.use_compact_format = compact != 0;
		back = lft_xmp_parsed(t, lft_serialized(original, &options));
		DD_EXPECT_BYTES(t, dd_string_bytes(about_of(original)), dd_string_bytes(about_of(back)));
		same_dump(t, original, back);
	}

	memset(&options, 0, sizeof options);
	options.exact_packet_length = true;
	options.padding = 4096;
	exact = lft_xmp_parsed(t, lft_serialized(original, &options));
	DD_EXPECT_BYTES(t, dd_string_bytes(about_of(original)), dd_string_bytes(about_of(exact)));
	same_dump(t, original, exact);
	lft_end(t);
}

static void xmp_refuses_malformed_paths_and_unregistered_schemas(dd_test* t)
{
	lf_xmp_meta* m;
	dd_pack pack;
	const lf_xmp_text* text = NULL;

	lft_begin(t);
	m = lft_xmp(t);
	DD_EXPECT(t, !exists(m, dd_string_cstr("http://unregistered.example/"), "x"));
	DD_EXPECT(t, !exists(m, LF_XMP_NS_DC, "title[x]"));
	DD_EXPECT(t, !exists(m, LF_XMP_NS_DC, ""));
	DD_EXPECT_EQ_I64(t, 0, count_items(m, LF_XMP_NS_DC, "title[x]"));
	/* The first is kept, so a packet read with a path that names nothing is not written as though it were whole. */
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, status_of(m));
	DD_EXPECT_STR(t, "Unregistered schema namespace URI", message_of(m));
	pack = lft_pack();
	DD_EXPECT(t, m != NULL && lf_xmp_serialize(m, NULL, lft_scratch(), &pack, &text, NULL) != DD_OK);
	lft_end(t);
}

static const dd_test_case xmp_cases[] = {
	{"read_values", read_values},
	{"integer_text_converts_as_the_toolkit_does_on_every_platform",
     integer_text_converts_as_the_toolkit_does_on_every_platform},
	{"alias_reads_actual", alias_reads_actual},
	{"edit_serialize_parse", edit_serialize_parse},
	{"sidecar_without_wrapper", sidecar_without_wrapper},
	{"namespaces_per_packet", namespaces_per_packet},
	{"failed_query_keeps_status", failed_query_keeps_status},
	{"copy_takes_namespaces", copy_takes_namespaces},
	{"listing_packed", listing_packed},
	{"parse_refuse_each", parse_refuse_each},
	{"serialize_refuse_each", serialize_refuse_each},
	{"malformed_keeps_prefix", malformed_keeps_prefix},
	{"xmp_parses_element_and_attribute_properties", xmp_parses_element_and_attribute_properties},
	{"xmp_reads_a_packet_without_x_xmpmeta_or_a_wrapper", xmp_reads_a_packet_without_x_xmpmeta_or_a_wrapper},
	{"xmp_keeps_what_precedes_a_truncation", xmp_keeps_what_precedes_a_truncation},
	{"xmp_leaves_an_object_empty_for_text_with_no_rdf", xmp_leaves_an_object_empty_for_text_with_no_rdf},
	{"xmp_stops_at_junk_after_the_root_but_keeps_the_root", xmp_stops_at_junk_after_the_root_but_keeps_the_root},
	{"xmp_keeps_what_precedes_nesting_no_writer_makes_rather_than_run_out_of_stack",
     xmp_keeps_what_precedes_nesting_no_writer_makes_rather_than_run_out_of_stack},
	{"xmp_turns_simple_dublin_core_values_into_arrays", xmp_turns_simple_dublin_core_values_into_arrays},
	{"xmp_keeps_an_empty_subject_bag_as_an_explicit_empty_list",
     xmp_keeps_an_empty_subject_bag_as_an_explicit_empty_list},
	{"xmp_moves_explicit_aliases_to_their_actual_properties", xmp_moves_explicit_aliases_to_their_actual_properties},
	{"xmp_drops_an_alias_whose_actual_property_exists", xmp_drops_an_alias_whose_actual_property_exists},
	{"xmp_rejects_an_alias_to_x_default_that_has_its_own_language",
     xmp_rejects_an_alias_to_x_default_that_has_its_own_language},
	{"xmp_writes_through_an_alias", xmp_writes_through_an_alias},
	{"xmp_chooses_localized_text_as_the_toolkit_does", xmp_chooses_localized_text_as_the_toolkit_does},
	{"xmp_puts_x_default_first_and_mirrors_a_two_item_array", xmp_puts_x_default_first_and_mirrors_a_two_item_array},
	{"xmp_sets_localized_text_as_the_toolkit_does", xmp_sets_localized_text_as_the_toolkit_does},
	{"xmp_appends_and_counts_array_items", xmp_appends_and_counts_array_items},
	{"xmp_refuses_a_value_for_a_composite_and_replaces_with_delete_existing",
     xmp_refuses_a_value_for_a_composite_and_replaces_with_delete_existing},
	{"xmp_deletes_a_property_and_an_emptied_schema", xmp_deletes_a_property_and_an_emptied_schema},
	{"xmp_iterates_schemas_properties_qualifiers_and_children_in_order",
     xmp_iterates_schemas_properties_qualifiers_and_children_in_order},
	{"xmp_names_nodes_by_the_registered_prefix", xmp_names_nodes_by_the_registered_prefix},
	{"xmp_registers_unknown_namespaces_and_keeps_prefixes_unique",
     xmp_registers_unknown_namespaces_and_keeps_prefixes_unique},
	{"xmp_numbers_a_prefix_declared_for_many_namespaces_as_before_without_probing_from_1",
     xmp_numbers_a_prefix_declared_for_many_namespaces_as_before_without_probing_from_1},
	{"xmp_reads_qualified_values_written_with_rdf_value", xmp_reads_qualified_values_written_with_rdf_value},
	{"xmp_reads_structs_written_as_nested_descriptions_and_as_attributes",
     xmp_reads_structs_written_as_nested_descriptions_and_as_attributes},
	{"xmp_repairs_latin_1_bytes_and_controls_in_8_bit_input", xmp_repairs_latin_1_bytes_and_controls_in_8_bit_input},
	{"xmp_repairs_a_long_run_of_windows_1252_bytes", xmp_repairs_a_long_run_of_windows_1252_bytes},
	{"xmp_decodes_utf_16_input", xmp_decodes_utf_16_input},
	{"xmp_decodes_references_cdata_and_line_ends", xmp_decodes_references_cdata_and_line_ends},
	{"xmp_skips_a_doctype", xmp_skips_a_doctype},
	{"xmp_prefers_the_x_xmpmeta_root_among_several", xmp_prefers_the_x_xmpmeta_root_among_several},
	{"xmp_applies_the_toolkit_s_touch_ups", xmp_applies_the_toolkit_s_touch_ups},
	{"xmp_keeps_an_audio_copyright_where_dc_rights_is_no_alt_text",
     xmp_keeps_an_audio_copyright_where_dc_rights_is_no_alt_text},
	{"xmp_records_a_long_type_with_each_allocation_refused", xmp_records_a_long_type_with_each_allocation_refused},
	{"xmp_moves_a_long_audio_copyright_with_each_allocation_refused",
     xmp_moves_a_long_audio_copyright_with_each_allocation_refused},
	{"xmp_normalizes_language_tags", xmp_normalizes_language_tags},
	{"xmp_serializes_in_the_toolkit_s_layout", xmp_serializes_in_the_toolkit_s_layout},
	{"xmp_round_trips_structs_qualifiers_and_uris", xmp_round_trips_structs_qualifiers_and_uris},
	{"xmp_keeps_a_value_s_control_characters_escaped", xmp_keeps_a_value_s_control_characters_escaped},
	{"xmp_writes_its_about_name_and_namespace_uris_escaped", xmp_writes_its_about_name_and_namespace_uris_escaped},
	{"xmp_refuses_malformed_paths_and_unregistered_schemas", xmp_refuses_malformed_paths_and_unregistered_schemas},
};

const dd_test_suite lf_xmp_suite = {"xmp", xmp_cases, sizeof xmp_cases / sizeof xmp_cases[0]};
