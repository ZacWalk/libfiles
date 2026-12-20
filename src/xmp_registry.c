// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The packet's namespace table, the toolkit's standard aliases, path expansion, and the primitives that find,
// create and remove nodes. Every rule here follows the XMP Toolkit, because the paths and prefixes are what callers and
// serialized packets see. The standard namespaces and the aliases are constant tables every packet shares; what a
// packet registers, or meets in a packet it parses, is its own, in an arena of its own that its parses and clears keep.

#include "xmp_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const size_t XMP_NPOS = SIZE_MAX;

/* Returned by an index lookup that failed, as distinct from -1, which is "not found". */
enum
{
	XMP_INDEX_FAULT = -2
};

/* ---- The namespace table ---------------------------------------------------------------------------------------- */

/* The standard namespaces every packet knows, under their usual prefixes, colon and all. */
typedef struct xmp_standard
{
	const dd_string* uri;
	dd_string prefix;
} xmp_standard;

static const xmp_standard xmp_standard_namespaces[] = {
	{&LF_XMP_NS_XML, DD_STR("xml:")},
	{&LF_XMP_NS_RDF, DD_STR("rdf:")},
	{&LF_XMP_NS_DC, DD_STR("dc:")},
	{&LF_XMP_NS_XMP, DD_STR("xmp:")},
	{&LF_XMP_NS_PDF, DD_STR("pdf:")},
	{&LF_XMP_NS_PHOTOSHOP, DD_STR("photoshop:")},
	{&LF_XMP_NS_PS_ALBUM, DD_STR("album:")},
	{&LF_XMP_NS_EXIF, DD_STR("exif:")},
	{&LF_XMP_NS_EXIF_AUX, DD_STR("aux:")},
	{&LF_XMP_NS_EXIF_EX, DD_STR("exifEX:")},
	{&LF_XMP_NS_TIFF, DD_STR("tiff:")},
	{&LF_XMP_NS_PNG, DD_STR("png:")},
	{&LF_XMP_NS_JPEG, DD_STR("jpeg:")},
	{&LF_XMP_NS_JP2K, DD_STR("jp2k:")},
	{&LF_XMP_NS_CAMERA_RAW, DD_STR("crs:")},
	{&LF_XMP_NS_ASF, DD_STR("asf:")},
	{&LF_XMP_NS_WAV, DD_STR("wav:")},
	{&LF_XMP_NS_STOCK_PHOTO, DD_STR("bmsp:")},
	{&LF_XMP_NS_CREATOR_ATOM, DD_STR("creatorAtom:")},
	{&LF_XMP_NS_XMP_RIGHTS, DD_STR("xmpRights:")},
	{&LF_XMP_NS_XMP_MM, DD_STR("xmpMM:")},
	{&LF_XMP_NS_XMP_BJ, DD_STR("xmpBJ:")},
	{&LF_XMP_NS_XMP_NOTE, DD_STR("xmpNote:")},
	{&LF_XMP_NS_DM, DD_STR("xmpDM:")},
	{&LF_XMP_NS_SCRIPT, DD_STR("xmpScript:")},
	{&LF_XMP_NS_BWF, DD_STR("bext:")},
	{&LF_XMP_NS_AES_CART, DD_STR("AEScart:")},
	{&LF_XMP_NS_RIFF_INFO, DD_STR("riffinfo:")},
	{&LF_XMP_NS_XMP_TEXT, DD_STR("xmpT:")},
	{&LF_XMP_NS_XMP_PAGED_FILE, DD_STR("xmpTPg:")},
	{&LF_XMP_NS_XMP_GRAPHICS, DD_STR("xmpG:")},
	{&LF_XMP_NS_XMP_IMAGE, DD_STR("xmpGImg:")},
	{&LF_XMP_NS_XMP_FONT, DD_STR("stFnt:")},
	{&LF_XMP_NS_XMP_DIMENSIONS, DD_STR("stDim:")},
	{&LF_XMP_NS_XMP_RESOURCE_EVENT, DD_STR("stEvt:")},
	{&LF_XMP_NS_XMP_RESOURCE_REF, DD_STR("stRef:")},
	{&LF_XMP_NS_XMP_VERSION, DD_STR("stVer:")},
	{&LF_XMP_NS_XMP_JOB, DD_STR("stJob:")},
	{&LF_XMP_NS_XMP_MANIFEST_ITEM, DD_STR("stMfs:")},
	{&LF_XMP_NS_XMP_IDENTIFIER_QUAL, DD_STR("xmpidq:")},
	{&LF_XMP_NS_IPTC_CORE, DD_STR("Iptc4xmpCore:")},
	{&LF_XMP_NS_IPTC_EXT, DD_STR("Iptc4xmpExt:")},
	{&LF_XMP_NS_DICOM, DD_STR("DICOM:")},
	{&LF_XMP_NS_PLUS, DD_STR("plus:")},
	{&LF_XMP_NS_PDFA_SCHEMA, DD_STR("pdfaSchema:")},
	{&LF_XMP_NS_PDFA_PROPERTY, DD_STR("pdfaProperty:")},
	{&LF_XMP_NS_PDFA_TYPE, DD_STR("pdfaType:")},
	{&LF_XMP_NS_PDFA_FIELD, DD_STR("pdfaField:")},
	{&LF_XMP_NS_PDFA_ID, DD_STR("pdfaid:")},
	{&LF_XMP_NS_PDFA_EXTENSION, DD_STR("pdfaExtension:")},
	{&LF_XMP_NS_PDFX, DD_STR("pdfx:")},
	{&LF_XMP_NS_PDFX_ID, DD_STR("pdfxid:")},
	{&LF_XMP_NS_X, DD_STR("x:")},
	{&LF_XMP_NS_IX, DD_STR("iX:")},
	{&LF_XMP_NS_IXML, DD_STR("iXML:")},
	{&LF_XMP_NS_MICROSOFT_PHOTO, DD_STR("MicrosoftPhoto:")},
	{&LF_XMP_NS_GPANO, DD_STR("GPano:")},
};

/* The toolkit's standard aliases: the name a reader writes, and the actual property it names. A form, when there is
   one, is the array the actual is made in: an ordered array, or an alt-text array. */
typedef struct xmp_alias_def
{
	dd_string alias;
	const dd_string* schema;
	dd_string field;
	uint32_t form;
} xmp_alias_def;

static const xmp_alias_def xmp_alias_defs[] = {
	{DD_STR("xmp:Author"), &LF_XMP_NS_DC, DD_STR("dc:creator"), LF_XMP_ARRAY_IS_ORDERED},
	{DD_STR("xmp:Authors"), &LF_XMP_NS_DC, DD_STR("dc:creator"), 0},
	{DD_STR("xmp:Description"), &LF_XMP_NS_DC, DD_STR("dc:description"), 0},
	{DD_STR("xmp:Format"), &LF_XMP_NS_DC, DD_STR("dc:format"), 0},
	{DD_STR("xmp:Keywords"), &LF_XMP_NS_DC, DD_STR("dc:subject"), 0},
	{DD_STR("xmp:Locale"), &LF_XMP_NS_DC, DD_STR("dc:language"), 0},
	{DD_STR("xmp:Title"), &LF_XMP_NS_DC, DD_STR("dc:title"), 0},
	{DD_STR("xmpRights:Copyright"), &LF_XMP_NS_DC, DD_STR("dc:rights"), 0},

	{DD_STR("pdf:Author"), &LF_XMP_NS_DC, DD_STR("dc:creator"), LF_XMP_ARRAY_IS_ORDERED},
	{DD_STR("pdf:BaseURL"), &LF_XMP_NS_XMP, DD_STR("xmp:BaseURL"), 0},
	{DD_STR("pdf:CreationDate"), &LF_XMP_NS_XMP, DD_STR("xmp:CreateDate"), 0},
	{DD_STR("pdf:Creator"), &LF_XMP_NS_XMP, DD_STR("xmp:CreatorTool"), 0},
	{DD_STR("pdf:ModDate"), &LF_XMP_NS_XMP, DD_STR("xmp:ModifyDate"), 0},
	{DD_STR("pdf:Subject"), &LF_XMP_NS_DC, DD_STR("dc:description"), LF_XMP_ARRAY_IS_ALT_TEXT},
	{DD_STR("pdf:Title"), &LF_XMP_NS_DC, DD_STR("dc:title"), LF_XMP_ARRAY_IS_ALT_TEXT},

	{DD_STR("photoshop:Author"), &LF_XMP_NS_DC, DD_STR("dc:creator"), LF_XMP_ARRAY_IS_ORDERED},
	{DD_STR("photoshop:Caption"), &LF_XMP_NS_DC, DD_STR("dc:description"), LF_XMP_ARRAY_IS_ALT_TEXT},
	{DD_STR("photoshop:Copyright"), &LF_XMP_NS_DC, DD_STR("dc:rights"), LF_XMP_ARRAY_IS_ALT_TEXT},
	{DD_STR("photoshop:Keywords"), &LF_XMP_NS_DC, DD_STR("dc:subject"), 0},
	{DD_STR("photoshop:Marked"), &LF_XMP_NS_XMP_RIGHTS, DD_STR("xmpRights:Marked"), 0},
	{DD_STR("photoshop:Title"), &LF_XMP_NS_DC, DD_STR("dc:title"), LF_XMP_ARRAY_IS_ALT_TEXT},
	{DD_STR("photoshop:WebStatement"), &LF_XMP_NS_XMP_RIGHTS, DD_STR("xmpRights:WebStatement"), 0},

	{DD_STR("tiff:Artist"), &LF_XMP_NS_DC, DD_STR("dc:creator"), LF_XMP_ARRAY_IS_ORDERED},
	{DD_STR("tiff:Copyright"), &LF_XMP_NS_DC, DD_STR("dc:rights"), 0},
	{DD_STR("tiff:DateTime"), &LF_XMP_NS_XMP, DD_STR("xmp:ModifyDate"), 0},
	{DD_STR("exif:DateTimeDigitized"), &LF_XMP_NS_XMP, DD_STR("xmp:CreateDate"), 0},
	{DD_STR("tiff:ImageDescription"), &LF_XMP_NS_DC, DD_STR("dc:description"), LF_XMP_ARRAY_IS_ALT_TEXT},
	{DD_STR("tiff:Software"), &LF_XMP_NS_XMP, DD_STR("xmp:CreatorTool"), 0},

	{DD_STR("png:Author"), &LF_XMP_NS_DC, DD_STR("dc:creator"), LF_XMP_ARRAY_IS_ORDERED},
	{DD_STR("png:Copyright"), &LF_XMP_NS_DC, DD_STR("dc:rights"), LF_XMP_ARRAY_IS_ALT_TEXT},
	{DD_STR("png:CreationTime"), &LF_XMP_NS_XMP, DD_STR("xmp:CreateDate"), 0},
	{DD_STR("png:Description"), &LF_XMP_NS_DC, DD_STR("dc:description"), LF_XMP_ARRAY_IS_ALT_TEXT},
	{DD_STR("png:ModificationTime"), &LF_XMP_NS_XMP, DD_STR("xmp:ModifyDate"), 0},
	{DD_STR("png:Software"), &LF_XMP_NS_XMP, DD_STR("xmp:CreatorTool"), 0},
	{DD_STR("png:Title"), &LF_XMP_NS_DC, DD_STR("dc:title"), LF_XMP_ARRAY_IS_ALT_TEXT},
};

static const dd_string xmp_empty = {NULL, 0};

static uint64_t hash_key(dd_string s, bool colon)
{
	uint64_t h = UINT64_C(1469598103934665603); /* FNV-1a */
	size_t i;
	for (i = 0; i < s.len; ++i)
	{
		h ^= s.p[i];
		h *= UINT64_C(1099511628211);
	}
	if (colon)
	{
		h ^= (uint8_t)':';
		h *= UINT64_C(1099511628211);
	}
	return h;
}

/* Whether the stored key is s, with a colon after it when colon is set. */
static bool key_equals(dd_string key, dd_string s, bool colon)
{
	const size_t n = s.len + (colon ? 1u : 0u);
	if (key.len != n)
	{
		return false;
	}
	if (s.len != 0 && memcmp(key.p, s.p, s.len) != 0)
	{
		return false;
	}
	return !colon || key.p[s.len] == ':';
}

static lf_xmp_ns_entry* map_find(const lf_xmp_ns_map* m, dd_string s, bool colon)
{
	uint64_t h;
	lf_xmp_ns_entry* e;

	if (m->buckets == NULL)
	{
		return NULL;
	}
	h = hash_key(s, colon);
	for (e = m->buckets[h & m->mask]; e != NULL; e = e->next)
	{
		if (e->hash == h && key_equals(e->key, s, colon))
		{
			return e;
		}
	}
	return NULL;
}

static bool map_grow(lf_xmp_namespaces* t, lf_xmp_ns_map* m)
{
	const size_t count = m->buckets != NULL ? (m->mask + 1) * 2 : 32;
	lf_xmp_ns_entry** buckets = (lf_xmp_ns_entry**)dd_arena_array(&t->storage, count, sizeof(lf_xmp_ns_entry*),
	                                                              _Alignof(lf_xmp_ns_entry*));
	size_t i;

	if (buckets == NULL)
	{
		return false;
	}
	for (i = 0; m->buckets != NULL && i <= m->mask; ++i)
	{
		lf_xmp_ns_entry* e = m->buckets[i];
		while (e != NULL)
		{
			lf_xmp_ns_entry* next = e->next;
			e->next = buckets[e->hash & (count - 1)];
			buckets[e->hash & (count - 1)] = e;
			e = next;
		}
	}
	m->buckets = buckets;
	m->mask = count - 1;
	return true;
}

/* Adds an entry for key, which the map does not hold yet. Key and value are copied into the table's arena. */
static lf_xmp_ns_entry* map_insert(lf_xmp_namespaces* t, lf_xmp_ns_map* m, dd_string key, dd_string value,
                                   int32_t suffix)
{
	lf_xmp_ns_entry* e;
	lf_xmp_ns_entry** slot;

	if (m->buckets == NULL || m->count > m->mask)
	{
		if (!map_grow(t, m))
		{
			return NULL;
		}
	}

	e = (lf_xmp_ns_entry*)dd_arena_alloc(&t->storage, sizeof *e, _Alignof(lf_xmp_ns_entry));
	if (e == NULL)
	{
		return NULL;
	}
	e->key = dd_arena_string(&t->storage, key);
	e->value = dd_arena_string(&t->storage, value);
	if (e->key.p == NULL || e->value.p == NULL)
	{
		return NULL;
	}
	e->hash = hash_key(key, false);
	e->suffix = suffix;
	slot = &m->buckets[e->hash & m->mask];
	e->next = *slot;
	*slot = e;
	++m->count;
	return e;
}

/* The concatenation of four pieces, in the arena; empty, with a null pointer, when the arena refuses. */
static dd_string concat4_in(dd_arena* arena, dd_string a, dd_string b, dd_string c, dd_string d)
{
	const dd_string parts[4] = {a, b, c, d};
	size_t total = 0;
	size_t at = 0;
	size_t i;
	dd_slice_u8 out;

	for (i = 0; i < 4; ++i)
	{
		total += parts[i].len;
	}
	out = dd_arena_bytes(arena, total);
	if (out.p == NULL && total != 0)
	{
		return xmp_empty;
	}
	for (i = 0; i < 4; ++i)
	{
		if (parts[i].len != 0)
		{
			memcpy(out.p + at, parts[i].p, parts[i].len);
		}
		at += parts[i].len;
	}
	return lf_string_make(out.p, total);
}

static bool is_name_start_char(const uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
}

static bool is_name_char(const uint8_t c)
{
	return is_name_start_char(c) || (c >= '0' && c <= '9') || c == '-' || c == '.';
}

static bool verify_simple_name(dd_string name)
{
	size_t i;
	if (name.len == 0 || !is_name_start_char(name.p[0]))
	{
		return false;
	}
	for (i = 0; i < name.len; ++i)
	{
		if (!is_name_char(name.p[i]))
		{
			return false;
		}
	}
	return true;
}

/* The standard namespace of a URI, or of a prefix - with its colon, or without when colon is set - or null. */
static const xmp_standard* standard_of_uri(dd_string uri)
{
	size_t i;
	for (i = 0; i < sizeof xmp_standard_namespaces / sizeof xmp_standard_namespaces[0]; ++i)
	{
		if (dd_string_eq(*xmp_standard_namespaces[i].uri, uri))
		{
			return &xmp_standard_namespaces[i];
		}
	}
	return NULL;
}

static const xmp_standard* standard_of_prefix(dd_string prefix, bool colon)
{
	size_t i;
	for (i = 0; i < sizeof xmp_standard_namespaces / sizeof xmp_standard_namespaces[0]; ++i)
	{
		if (key_equals(xmp_standard_namespaces[i].prefix, prefix, colon))
		{
			return &xmp_standard_namespaces[i];
		}
	}
	return NULL;
}

/* Whether a prefix, colon and all, is taken: by a standard namespace or one the packet registered. */
static bool prefix_taken(const lf_xmp_namespaces* t, dd_string prefix)
{
	return standard_of_prefix(prefix, false) != NULL || map_find(&t->prefix_to_uri, prefix, false) != NULL;
}

/* Registers uri under suggested in the packet's table, or returns the prefix it already has. */
static dd_string define_namespace(lf_xmp_namespaces* t, dd_string uri, dd_string suggested)
{
	const xmp_standard* standard = standard_of_uri(uri);
	lf_xmp_ns_entry* found;
	dd_string base = suggested;
	dd_string unique;

	if (standard != NULL)
	{
		return standard->prefix;
	}
	found = map_find(&t->uri_to_prefix, uri, false);
	if (found != NULL)
	{
		return found->value;
	}

	if (base.len != 0 && base.p[base.len - 1] == ':')
	{
		base.len -= 1;
	}

	unique = concat4_in(&t->storage, base, xmp_empty, dd_string_cstr(":"), xmp_empty);
	if (unique.p == NULL)
	{
		return xmp_empty;
	}

	if (prefix_taken(t, unique))
	{
		/* Probing from 1 each time made a packet that declares one prefix for many URIs cost the square of their
		   number. */
		lf_xmp_ns_entry* last = map_find(&t->last_suffix, base, false);
		int32_t suffix = last != NULL ? last->suffix : 0;

		do
		{
			char digits[16];
			int n;
			dd_string number;

			++suffix;
			n = snprintf(digits, sizeof digits, "%" PRId32, suffix);
			number = lf_string_make((const uint8_t*)digits, n > 0 ? (size_t)n : 0);
			unique = concat4_in(&t->storage, base, dd_string_cstr("_"), number, dd_string_cstr("_:"));
			if (unique.p == NULL)
			{
				return xmp_empty;
			}
		} while (prefix_taken(t, unique));

		if (last != NULL)
		{
			last->suffix = suffix;
		}
		else if (map_insert(t, &t->last_suffix, base, xmp_empty, suffix) == NULL)
		{
			return xmp_empty;
		}
	}

	if (map_insert(t, &t->uri_to_prefix, uri, unique, 0) == NULL)
	{
		return xmp_empty;
	}
	if (map_insert(t, &t->prefix_to_uri, unique, uri, 0) == NULL)
	{
		return xmp_empty;
	}
	return unique;
}

void lf_xmp_namespaces_init(lf_xmp_namespaces* t, const dd_allocator* alloc)
{
	memset(t, 0, sizeof *t);
	dd_arena_init_growable(&t->storage, alloc, 4096);
}

void lf_xmp_namespaces_free(lf_xmp_namespaces* t)
{
	dd_arena_free(&t->storage);
	t->uri_to_prefix.buckets = NULL;
	t->prefix_to_uri.buckets = NULL;
	t->last_suffix.buckets = NULL;
}

bool lf_xmp_namespaces_copy(lf_xmp_namespaces* dst, const lf_xmp_namespaces* src)
{
	size_t i;
	const lf_xmp_ns_entry* e;

	for (i = 0; src->uri_to_prefix.buckets != NULL && i <= src->uri_to_prefix.mask; ++i)
	{
		for (e = src->uri_to_prefix.buckets[i]; e != NULL; e = e->next)
		{
			if (map_find(&dst->uri_to_prefix, e->key, false) != NULL || prefix_taken(dst, e->value))
			{
				continue;
			}
			if (map_insert(dst, &dst->uri_to_prefix, e->key, e->value, 0) == NULL ||
			    map_insert(dst, &dst->prefix_to_uri, e->value, e->key, 0) == NULL)
			{
				return false;
			}
		}
	}
	for (i = 0; src->last_suffix.buckets != NULL && i <= src->last_suffix.mask; ++i)
	{
		for (e = src->last_suffix.buckets[i]; e != NULL; e = e->next)
		{
			lf_xmp_ns_entry* mine = map_find(&dst->last_suffix, e->key, false);
			if (mine != NULL)
			{
				mine->suffix = mine->suffix > e->suffix ? mine->suffix : e->suffix;
			}
			else if (map_insert(dst, &dst->last_suffix, e->key, xmp_empty, e->suffix) == NULL)
			{
				return false;
			}
		}
	}
	return true;
}

dd_string lf_xmp_register_namespace(lf_xmp_meta* meta, dd_string uri, dd_string suggested_prefix)
{
	dd_string prefix = suggested_prefix;

	if (meta == NULL || uri.len == 0)
	{
		return xmp_empty;
	}
	if (prefix.len != 0 && prefix.p[prefix.len - 1] == ':')
	{
		prefix.len -= 1;
	}
	if (!verify_simple_name(prefix))
	{
		return xmp_empty;
	}
	return define_namespace(&meta->names, uri, prefix);
}

bool lf_registry_prefix(const lf_xmp_meta* meta, dd_string uri, dd_string* prefix)
{
	const xmp_standard* standard = standard_of_uri(uri);
	const lf_xmp_ns_entry* found;

	if (standard != NULL)
	{
		if (prefix != NULL)
		{
			*prefix = standard->prefix;
		}
		return true;
	}
	found = map_find(&meta->names.uri_to_prefix, uri, false);
	if (found != NULL && prefix != NULL)
	{
		*prefix = found->value;
	}
	return found != NULL;
}

bool lf_registry_uri(const lf_xmp_meta* meta, dd_string prefix, dd_string* uri)
{
	/* A prefix is looked up with its colon: one is taken as given when it has it, and added when it does not. */
	const bool add_colon = prefix.len == 0 || prefix.p[prefix.len - 1] != ':';
	const xmp_standard* standard = standard_of_prefix(prefix, add_colon);
	const lf_xmp_ns_entry* found;

	if (standard != NULL)
	{
		if (uri != NULL)
		{
			*uri = *standard->uri;
		}
		return true;
	}
	found = map_find(&meta->names.prefix_to_uri, prefix, add_colon);
	if (found != NULL && uri != NULL)
	{
		*uri = found->value;
	}
	return found != NULL;
}

bool lf_xmp_namespace_prefix(const lf_xmp_meta* meta, dd_string uri, dd_string* prefix)
{
	return meta != NULL && lf_registry_prefix(meta, uri, prefix);
}

bool lf_xmp_namespace_uri(const lf_xmp_meta* meta, dd_string prefix, dd_string* uri)
{
	return meta != NULL && lf_registry_uri(meta, prefix, uri);
}

bool lf_find_alias(dd_string alias_name, lf_alias_path* out)
{
	size_t i;

	for (i = 0; i < sizeof xmp_alias_defs / sizeof xmp_alias_defs[0]; ++i)
	{
		const xmp_alias_def* def = &xmp_alias_defs[i];
		if (!dd_string_eq(alias_name, def->alias))
		{
			continue;
		}
		if (out != NULL)
		{
			lf_path_step* steps = out->steps;
			size_t count = 2;

			steps[0].step = *def->schema;
			steps[0].options = LF_PATH_SCHEMA;
			steps[1].step = def->field;
			steps[1].options = LF_PATH_STRUCT_FIELD;
			steps[2].step = xmp_empty;
			steps[2].options = 0;
			if ((def->form & (uint32_t)LF_XMP_ARRAY_IS_ALT_TEXT) != 0)
			{
				steps[1].options |= (uint32_t)(LF_XMP_VALUE_IS_ARRAY | LF_XMP_ARRAY_IS_ORDERED |
				                               LF_XMP_ARRAY_IS_ALTERNATE | LF_XMP_ARRAY_IS_ALT_TEXT);
				steps[2].step = (dd_string)DD_STR("[?xml:lang=\"x-default\"]");
				steps[2].options = LF_PATH_QUAL_SELECTOR;
				count = 3;
			}
			else if ((def->form & (uint32_t)LF_XMP_ARRAY_IS_ORDERED) != 0)
			{
				steps[1].options |= (uint32_t)(LF_XMP_VALUE_IS_ARRAY | LF_XMP_ARRAY_IS_ORDERED);
				steps[2].step = (dd_string)DD_STR("[1]");
				steps[2].options = LF_PATH_ARRAY_INDEX;
				count = 3;
			}
			out->path.steps = steps;
			out->path.count = count;
		}
		return true;
	}
	return false;
}

/* ---- Failures, strings and nodes in the packet's arena
   ------------------------------------------------------------ */

void lf_xmp_fail(lf_xmp_meta* meta, dd_status status, const char* message)
{
	/* Within a toolkit call the status starts clear, so the first failure of the call is the one kept. */
	if (meta->status.status != DD_OK)
	{
		return;
	}
	meta->status.status = status;
	const size_t n = strlen(message);
	const size_t take = n < sizeof meta->status.text - 1 ? n : sizeof meta->status.text - 1;
	memcpy(meta->status.text, message, take);
	meta->status.text[take] = 0;
}

/* A copy of s in the packet's arena; empty, with the failure recorded, when the arena refuses. */
static dd_string copy_into(lf_xmp_meta* meta, dd_string s)
{
	const dd_string copy = dd_arena_string(&meta->storage, s);
	if (copy.p == NULL)
	{
		lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
		return xmp_empty;
	}
	return copy;
}

lf_xmp_node* lf_new_node(lf_xmp_meta* meta, lf_xmp_node* parent, dd_string name, dd_string value, uint32_t options)
{
	lf_xmp_node* n = (lf_xmp_node*)dd_arena_alloc(&meta->storage, sizeof *n, _Alignof(lf_xmp_node));
	if (n == NULL)
	{
		lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
		return NULL;
	}
	n->name = copy_into(meta, name);
	if (n->name.p == NULL)
	{
		return NULL;
	}
	n->value = copy_into(meta, value);
	if (n->value.p == NULL)
	{
		return NULL;
	}
	n->parent = parent;
	n->options = options;
	return n;
}

bool lf_list_insert(lf_xmp_meta* meta, lf_xmp_node*** items, size_t* count, size_t* cap, size_t at, lf_xmp_node* node)
{
	if (*count == *cap)
	{
		const size_t next_cap = *cap != 0 ? *cap * 2 : 4;
		lf_xmp_node** grown = (lf_xmp_node**)dd_arena_grow(&meta->storage, *items, *cap * sizeof(lf_xmp_node*),
		                                                   next_cap * sizeof(lf_xmp_node*), _Alignof(lf_xmp_node*));
		if (grown == NULL)
		{
			lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
			return false;
		}
		*items = grown;
		*cap = next_cap;
	}
	if (at < *count)
	{
		memmove(&(*items)[at + 1], &(*items)[at], (*count - at) * sizeof(lf_xmp_node*));
	}
	(*items)[at] = node;
	++*count;
	return true;
}

void lf_list_erase(lf_xmp_node** items, size_t* count, size_t at)
{
	if (at + 1 < *count)
	{
		memmove(&items[at], &items[at + 1], (*count - at - 1) * sizeof(lf_xmp_node*));
	}
	--*count;
}

/* ---- Paths ------------------------------------------------------------------------------------------------------- */

/* Appends a step to a path being expanded. The step's text is the caller's or the arena's, both alive for the call. */
static bool steps_push(lf_xmp_meta* meta, lf_path_step** steps, size_t* count, size_t* cap, dd_string step,
                       uint32_t options)
{
	if (*count == *cap)
	{
		const size_t next_cap = *cap != 0 ? *cap * 2 : 8;
		lf_path_step* grown = (lf_path_step*)dd_arena_grow(&meta->storage, *steps, *cap * sizeof(lf_path_step),
		                                                   next_cap * sizeof(lf_path_step), _Alignof(lf_path_step));
		if (grown == NULL)
		{
			lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
			return false;
		}
		*steps = grown;
		*cap = next_cap;
	}
	(*steps)[*count].step = step;
	(*steps)[*count].options = options;
	++*count;
	return true;
}

/* The index of the first byte of s, from `from` on, that is one of the bytes in set; XMP_NPOS when there is none. */
static size_t find_one_of(dd_string s, size_t from, const char* set)
{
	for (size_t i = from; i < s.len; ++i)
	{
		for (const char* c = set; *c != 0; ++c)
		{
			if (s.p[i] == (uint8_t)*c)
			{
				return i;
			}
		}
	}
	return XMP_NPOS;
}

static size_t find_byte(dd_string s, size_t from, uint8_t c)
{
	for (size_t i = from; i < s.len; ++i)
	{
		if (s.p[i] == c)
		{
			return i;
		}
	}
	return XMP_NPOS;
}

/* Checks a qualified name, "prefix:local", whose prefix must be registered. */
static bool check_qualified_name(lf_xmp_meta* meta, dd_string name)
{
	if (name.len == 0)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Empty qualified name");
		return false;
	}
	const size_t c = find_byte(name, 0, ':');
	if (c == 0 || c == XMP_NPOS)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Ill-formed qualified name");
		return false;
	}
	if (!verify_simple_name(lf_string_sub(name, 0, c)) ||
	    !verify_simple_name(lf_string_sub(name, c + 1, name.len - c - 1)))
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Bad XML name");
		return false;
	}
	if (!lf_registry_uri(meta, lf_string_sub(name, 0, c + 1), NULL))
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Unknown namespace prefix for qualified name");
		return false;
	}
	return true;
}

/* The steps of a path in a schema, in the packet's arena. False, with the reason in the status, when the path cannot
   name a property. */
bool lf_expand_path(lf_xmp_meta* meta, dd_string schema, dd_string path, lf_expanded_path* out)
{
	lf_path_step* steps = NULL;
	size_t count = 0;
	size_t cap = 0;
	out->steps = NULL;
	out->count = 0;

	if (schema.len == 0)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Schema namespace URI is required");
		return false;
	}
	if (path.len == 0)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Empty property name");
		return false;
	}

	size_t step_end = find_one_of(path, 0, "/[*");
	const dd_string root = lf_string_sub(path, 0, step_end == XMP_NPOS ? path.len : step_end);
	if (root.len == 0)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Empty initial XPath step");
		return false;
	}
	if (root.p[0] == '?' || root.p[0] == '@')
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Top level name must not be a qualifier");
		return false;
	}

	dd_string schema_prefix = xmp_empty;
	if (!lf_registry_prefix(meta, schema, &schema_prefix))
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Unregistered schema namespace URI");
		return false;
	}

	const size_t colon = find_byte(root, 0, ':');
	if (!verify_simple_name(lf_string_sub(root, 0, colon == XMP_NPOS ? root.len : colon)))
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Bad XML name");
		return false;
	}

	if (!steps_push(meta, &steps, &count, &cap, schema, LF_PATH_SCHEMA))
	{
		return false;
	}

	if (colon == XMP_NPOS)
	{
		/* The schema's registered prefix joined to the name. */
		const dd_string joined = concat4_in(&meta->storage, schema_prefix, root, xmp_empty, xmp_empty);
		if (joined.p == NULL)
		{
			lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
			return false;
		}
		if (!steps_push(meta, &steps, &count, &cap, joined, LF_PATH_STRUCT_FIELD))
		{
			return false;
		}
	}
	else
	{
		if (!verify_simple_name(lf_string_sub(root, colon + 1, root.len - colon - 1)))
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Bad XML name");
			return false;
		}
		if (!dd_string_eq(lf_string_sub(root, 0, colon + 1), schema_prefix))
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Schema namespace URI and prefix mismatch");
			return false;
		}
		if (!steps_push(meta, &steps, &count, &cap, root, LF_PATH_STRUCT_FIELD))
		{
			return false;
		}
	}

	if (lf_find_alias(steps[1].step, NULL))
	{
		steps[1].options |= (uint32_t)LF_PATH_STEP_IS_ALIAS;
	}

	while (step_end != XMP_NPOS && step_end < path.len)
	{
		size_t step_begin = step_end;
		if (path.p[step_begin] == '/')
		{
			++step_begin;
		}

		if (step_begin < path.len && path.p[step_begin] == '*')
		{
			++step_begin;
			if (step_begin >= path.len || path.p[step_begin] != '[')
			{
				lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Missing '[' after '*'");
				return false;
			}
		}

		step_end = step_begin;
		uint32_t kind = LF_PATH_SCHEMA;
		dd_string qual_name = xmp_empty;

		if (step_begin >= path.len)
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Empty XPath step");
			return false;
		}

		if (path.p[step_begin] != '[')
		{
			while (step_end < path.len && path.p[step_end] != '/' && path.p[step_end] != '[' && path.p[step_end] != '*')
			{
				++step_end;
			}
			qual_name = lf_string_sub(path, step_begin, step_end - step_begin);
			kind = LF_PATH_STRUCT_FIELD;
		}
		else
		{
			++step_end;

			if (step_end < path.len && path.p[step_end] >= '0' && path.p[step_end] <= '9')
			{
				while (step_end < path.len && path.p[step_end] >= '0' && path.p[step_end] <= '9')
				{
					++step_end;
				}
				if (step_end >= path.len || path.p[step_end] != ']')
				{
					lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Missing ']' for integer array index");
					return false;
				}
				kind = LF_PATH_ARRAY_INDEX;
			}
			else
			{
				while (step_end < path.len && path.p[step_end] != ']' && path.p[step_end] != '=')
				{
					++step_end;
				}
				if (step_end >= path.len)
				{
					lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Missing ']' or '=' for array index");
					return false;
				}

				if (path.p[step_end] == ']')
				{
					if (!dd_string_eq(lf_string_sub(path, step_begin, step_end - step_begin),
					                  (dd_string)DD_STR("[last()")))
					{
						lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Invalid non-numeric array index");
						return false;
					}
					kind = LF_PATH_ARRAY_LAST;
				}
				else
				{
					qual_name = lf_string_sub(path, step_begin + 1, step_end - step_begin - 1);
					++step_end;
					if (step_end >= path.len)
					{
						lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Invalid quote in array selector");
						return false;
					}
					const uint8_t quote = path.p[step_end];
					if (quote != '\'' && quote != '"')
					{
						lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Invalid quote in array selector");
						return false;
					}
					++step_end;

					while (step_end < path.len)
					{
						if (path.p[step_end] == quote)
						{
							if (step_end + 1 >= path.len || path.p[step_end + 1] != quote)
							{
								break;
							}
							++step_end;
						}
						++step_end;
					}

					if (step_end >= path.len)
					{
						lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "No terminating quote for array selector");
						return false;
					}
					++step_end;
					kind = LF_PATH_FIELD_SELECTOR;
				}
			}

			if (step_end >= path.len || path.p[step_end] != ']')
			{
				lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Missing ']' for array index");
				return false;
			}
			++step_end;
		}

		if (step_end == step_begin)
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Empty XPath step");
			return false;
		}

		/* The step is copied, since its '@' may become a '?'. */
		const dd_slice_u8 owned_bytes = dd_arena_bytes(&meta->storage, step_end - step_begin);
		if (owned_bytes.p == NULL)
		{
			lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
			return false;
		}
		lf_slice_u8_copy(owned_bytes, dd_string_bytes(lf_string_sub(path, step_begin, step_end - step_begin)));
		const dd_string owned = lf_string_make(owned_bytes.p, owned_bytes.len);

		if (kind == LF_PATH_STRUCT_FIELD)
		{
			if (owned_bytes.p[0] == '@')
			{
				owned_bytes.p[0] = '?';
				if (!dd_string_eq(owned, (dd_string)DD_STR("?xml:lang")))
				{
					lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Only xml:lang allowed with '@'");
					return false;
				}
			}

			if (owned_bytes.p[0] == '?')
			{
				qual_name = lf_string_sub(qual_name, 1, qual_name.len - 1);
				kind = LF_PATH_QUALIFIER;
			}

			if (!check_qualified_name(meta, qual_name))
			{
				return false;
			}
		}
		else if (kind == LF_PATH_FIELD_SELECTOR)
		{
			if (owned_bytes.len > 1 && owned_bytes.p[1] == '@')
			{
				owned_bytes.p[1] = '?';
				if (!(owned.len >= 11 && memcmp(owned.p, "[?xml:lang=", 11) == 0))
				{
					lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Only xml:lang allowed with '@'");
					return false;
				}
			}

			if (owned_bytes.len > 1 && owned_bytes.p[1] == '?')
			{
				qual_name = lf_string_sub(qual_name, 1, qual_name.len - 1);
				kind = LF_PATH_QUAL_SELECTOR;
			}

			if (!check_qualified_name(meta, qual_name))
			{
				return false;
			}
		}

		if (!steps_push(meta, &steps, &count, &cap, owned, kind))
		{
			return false;
		}
	}

	out->steps = steps;
	out->count = count;
	return true;
}

dd_string lf_compose_array_item_path(lf_xmp_meta* meta, dd_string schema, dd_string array, int32_t index)
{
	if (index < 0)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Array index out of bounds");
		return xmp_empty;
	}
	if (schema.len == 0)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Schema namespace URI is required");
		return xmp_empty;
	}
	char digits[16];
	const int n = snprintf(digits, sizeof digits, "%" PRId32, index);
	return concat4_in(&meta->storage, array, dd_string_cstr("["),
	                  lf_string_make((const uint8_t*)digits, n > 0 ? (size_t)n : 0), dd_string_cstr("]"));
}

/* ---- The tree ---------------------------------------------------------------------------------------------------- */

/* The index of a node in a list, or -1 when it is not there. */
static int32_t index_in(lf_xmp_node* const* items, size_t count, const lf_xmp_node* node)
{
	for (size_t i = 0; i < count; ++i)
	{
		if (items[i] == node)
		{
			return (int32_t)i;
		}
	}
	return -1;
}

lf_xmp_node* lf_find_schema(lf_xmp_meta* meta, dd_string uri, bool create)
{
	lf_xmp_node* tree = meta->tree;
	for (size_t i = 0; i < tree->child_count; ++i)
	{
		if (dd_string_eq(tree->children[i]->name, uri))
		{
			return tree->children[i];
		}
	}

	if (!create)
	{
		return NULL;
	}

	dd_string prefix = xmp_empty;
	(void)lf_registry_prefix(meta, uri, &prefix);
	lf_xmp_node* schema = lf_new_node(meta, tree, uri, prefix, LF_XMP_SCHEMA_NODE | LF_XMP_NEW_IMPLICIT_NODE);
	if (schema == NULL)
	{
		return NULL;
	}
	if (!lf_list_insert(meta, &tree->children, &tree->child_count, &tree->child_cap, tree->child_count, schema))
	{
		return NULL;
	}
	return schema;
}

lf_xmp_node* lf_find_child(lf_xmp_meta* meta, lf_xmp_node* parent, dd_string name, bool create)
{
	if (!(parent->options & (LF_XMP_SCHEMA_NODE | LF_XMP_VALUE_IS_STRUCT)))
	{
		if (!(parent->options & LF_XMP_NEW_IMPLICIT_NODE))
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Named children only allowed for schemas and structs");
			return NULL;
		}
		if (parent->options & LF_XMP_VALUE_IS_ARRAY)
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Named children not allowed for arrays");
			return NULL;
		}
		if (!create)
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Parent is new implicit node, but createNodes is false");
			return NULL;
		}
		parent->options |= LF_XMP_VALUE_IS_STRUCT;
	}

	for (size_t i = 0; i < parent->child_count; ++i)
	{
		if (dd_string_eq(parent->children[i]->name, name))
		{
			return parent->children[i];
		}
	}

	if (!create)
	{
		return NULL;
	}

	lf_xmp_node* child = lf_new_node(meta, parent, name, xmp_empty, LF_XMP_NEW_IMPLICIT_NODE);
	if (child == NULL)
	{
		return NULL;
	}
	if (!lf_list_insert(meta, &parent->children, &parent->child_count, &parent->child_cap, parent->child_count, child))
	{
		return NULL;
	}
	return child;
}

lf_xmp_node* lf_find_qualifier(lf_xmp_meta* meta, lf_xmp_node* parent, dd_string name, bool create)
{
	for (size_t i = 0; i < parent->qualifier_count; ++i)
	{
		if (dd_string_eq(parent->qualifiers[i]->name, name))
		{
			return parent->qualifiers[i];
		}
	}

	if (!create)
	{
		return NULL;
	}

	lf_xmp_node* qual = lf_new_node(meta, parent, name, xmp_empty,
	                                (uint32_t)LF_XMP_IS_QUALIFIER | (uint32_t)LF_XMP_NEW_IMPLICIT_NODE);
	if (qual == NULL)
	{
		return NULL;
	}
	parent->options |= LF_XMP_HAS_QUALIFIERS;

	const bool is_lang = dd_string_eq(name, (dd_string)DD_STR("xml:lang"));
	const bool is_type = dd_string_eq(name, (dd_string)DD_STR("rdf:type"));

	if (is_lang)
	{
		parent->options |= LF_XMP_HAS_LANG;
	}
	else if (is_type)
	{
		parent->options |= LF_XMP_HAS_TYPE;
	}

	/* The language comes first among the qualifiers, and the type after it. */
	size_t at = parent->qualifier_count;
	if (parent->qualifier_count != 0 && (is_lang || is_type))
	{
		at = 0;
		if (is_type && (parent->options & LF_XMP_HAS_LANG))
		{
			++at;
		}
	}
	if (!lf_list_insert(meta, &parent->qualifiers, &parent->qualifier_count, &parent->qualifier_cap, at, qual))
	{
		return NULL;
	}
	return qual;
}

/* The index of the language item; -1 when there is none, and -2 when the array is not an array, which the caller
   reports. */
int32_t lf_lookup_lang_item(const lf_xmp_node* array, dd_string lang)
{
	if (!lf_xmp_is_array(array->options))
	{
		return -2;
	}

	for (size_t i = 0; i < array->child_count; ++i)
	{
		const lf_xmp_node* item = array->children[i];
		if (item->qualifier_count == 0 || !dd_string_eq(item->qualifiers[0]->name, (dd_string)DD_STR("xml:lang")))
		{
			continue;
		}
		if (dd_string_eq(item->qualifiers[0]->value, lang))
		{
			return i > (size_t)INT32_MAX ? -1 : (int32_t)i;
		}
	}

	return -1;
}

typedef struct node_position
{
	lf_xmp_node* parent;
	bool is_qualifier;
	size_t index;
} node_position;

/* What a walk down a path made: the topmost node it created, which is removed again if the path does not reach its
   leaf. */
typedef struct walk_roots
{
	lf_xmp_node* new_root;
	node_position new_root_position;
} walk_roots;

/* Notes that the walk reached n. An implicit node is one the walk made; the first of them is the new root. */
static bool note_new(walk_roots* roots, lf_xmp_node* n, node_position at)
{
	if (!(n->options & LF_XMP_NEW_IMPLICIT_NODE))
	{
		return false;
	}
	n->options &= ~(uint32_t)LF_XMP_NEW_IMPLICIT_NODE;
	if (roots->new_root == NULL)
	{
		roots->new_root = n;
		roots->new_root_position = at;
	}
	return true;
}

/* The index of the item a path step names in an array: -1 when it is not there, XMP_INDEX_FAULT for a fault the status
   records. */
static int32_t find_indexed_item(lf_xmp_meta* meta, lf_xmp_node* array, dd_string step, bool create)
{
	int64_t index = 0;

	for (size_t i = 1; i + 1 < step.len; ++i)
	{
		index = index * 10 + (step.p[i] - '0');
		if (index > 0x7FFFFFFF)
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Array index overflow");
			return XMP_INDEX_FAULT;
		}
	}

	--index;
	if (index < 0)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Array index must be larger than zero");
		return XMP_INDEX_FAULT;
	}

	if (index == (int64_t)array->child_count && create)
	{
		lf_xmp_node* item = lf_new_node(meta, array, LF_XMP_ARRAY_ITEM_NAME, xmp_empty, LF_XMP_NEW_IMPLICIT_NODE);
		if (item == NULL)
		{
			return XMP_INDEX_FAULT;
		}
		if (!lf_list_insert(meta, &array->children, &array->child_count, &array->child_cap, array->child_count, item))
		{
			return XMP_INDEX_FAULT;
		}
	}

	if (index >= (int64_t)array->child_count)
	{
		return -1;
	}
	return (int32_t)index;
}

/* Splits a selector step, "[name='value']" or "[?name='value']", into its name and its value. A doubled quote stands
   for one. The value is copied into the packet's arena. */
static bool split_name_and_value(lf_xmp_meta* meta, dd_string step, dd_string* name, dd_string* value)
{
	size_t p = 1;
	if (step.p[p] == '?')
	{
		++p;
	}
	const size_t equals = find_byte(step, p, '=');
	if (equals == XMP_NPOS || equals + 1 >= step.len)
	{
		return false;
	}

	*name = copy_into(meta, lf_string_sub(step, p, equals - p));
	if (name->p == NULL)
	{
		return false;
	}

	const uint8_t quote = step.p[equals + 1];
	const size_t value_end = step.len - 2;
	const size_t value_start = equals + 2;
	const size_t raw_len = value_end > value_start ? value_end - value_start : 0;
	const dd_slice_u8 buf = dd_arena_bytes(&meta->storage, raw_len);
	if (buf.p == NULL && raw_len != 0)
	{
		lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
		return false;
	}
	size_t n = 0;
	for (size_t i = value_start; i < value_end; ++i)
	{
		if (step.p[i] == quote && i + 1 < value_end && step.p[i + 1] == quote)
		{
			++i;
		}
		buf.p[n++] = step.p[i];
	}
	*value = lf_string_make(buf.p, n);
	return true;
}

/* The index of the item whose field has the given name and value: -1 when none does, XMP_INDEX_FAULT where an item is
   not a struct. */
static int32_t lookup_field_selector(lf_xmp_meta* meta, const lf_xmp_node* array, dd_string field_name,
                                     dd_string field_value)
{
	for (size_t i = 0; i < array->child_count; ++i)
	{
		const lf_xmp_node* item = array->children[i];
		if (!lf_xmp_is_struct(item->options))
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Field selector must be used on array of struct");
			return XMP_INDEX_FAULT;
		}

		for (size_t f = 0; f < item->child_count; ++f)
		{
			const lf_xmp_node* field = item->children[f];
			if (dd_string_eq(field->name, field_name) && dd_string_eq(field->value, field_value))
			{
				return (int32_t)i;
			}
		}
	}

	return -1;
}

/* The index of the item with the qualifier: for xml:lang, the item whose language is the normalized value. -1 when none
   does. */
static int32_t lookup_qual_selector(lf_xmp_meta* meta, const lf_xmp_node* array, dd_string qual_name,
                                    dd_string qual_value)
{
	if (dd_string_eq(qual_name, (dd_string)DD_STR("xml:lang")))
	{
		const dd_string lang = lf_normalize_lang_value(meta, qual_value);
		if (lang.p == NULL && qual_value.len != 0)
		{
			return XMP_INDEX_FAULT;
		}
		const int32_t index = lf_lookup_lang_item(array, lang);
		if (index == -2)
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Language item must be used on array");
			return XMP_INDEX_FAULT;
		}
		return index;
	}

	for (size_t i = 0; i < array->child_count; ++i)
	{
		const lf_xmp_node* item = array->children[i];
		for (size_t q = 0; q < item->qualifier_count; ++q)
		{
			const lf_xmp_node* qual = item->qualifiers[q];
			if (dd_string_eq(qual->name, qual_name) && dd_string_eq(qual->value, qual_value))
			{
				return (int32_t)i;
			}
		}
	}

	return -1;
}

/* One step of a path: the child, qualifier or item it names, made where create is set. NULL for a path that names
   nothing, or a fault. */
static lf_xmp_node* follow_step(lf_xmp_meta* meta, lf_xmp_node* parent, const lf_expanded_path* path, size_t step_index,
                                bool create, node_position* position, bool aliased_array_item)
{
	lf_xmp_node* next = NULL;
	const lf_path_step* step = &path->steps[step_index];
	const uint32_t kind = lf_path_step_kind_of(step);

	if (kind == LF_PATH_STRUCT_FIELD)
	{
		next = lf_find_child(meta, parent, step->step, create);
		if (next != NULL && position != NULL)
		{
			position->parent = parent;
			position->is_qualifier = false;
			position->index = (size_t)index_in(parent->children, parent->child_count, next);
		}
	}
	else if (kind == LF_PATH_QUALIFIER)
	{
		next = lf_find_qualifier(meta, parent, lf_string_sub(step->step, 1, step->step.len - 1), create);
		if (next != NULL && position != NULL)
		{
			position->parent = parent;
			position->is_qualifier = true;
			position->index = (size_t)index_in(parent->qualifiers, parent->qualifier_count, next);
		}
	}
	else
	{
		if (!lf_xmp_is_array(parent->options))
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Indexing applied to non-array");
			return NULL;
		}

		int32_t index = -1;

		if (kind == LF_PATH_ARRAY_INDEX)
		{
			index = find_indexed_item(meta, parent, step->step, create);
		}
		else if (kind == LF_PATH_ARRAY_LAST)
		{
			index = (int32_t)parent->child_count - 1;
		}
		else if (kind == LF_PATH_FIELD_SELECTOR || kind == LF_PATH_QUAL_SELECTOR)
		{
			dd_string name = xmp_empty;
			dd_string value = xmp_empty;
			if (!split_name_and_value(meta, step->step, &name, &value))
			{
				if (meta->status.status == DD_OK)
				{
					lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Invalid array selector");
				}
				return NULL;
			}
			index = kind == LF_PATH_FIELD_SELECTOR ? lookup_field_selector(meta, parent, name, value)
			                                       : lookup_qual_selector(meta, parent, name, value);
		}

		if (index == XMP_INDEX_FAULT)
		{
			return NULL;
		}

		if (index >= 0 && index < (int32_t)parent->child_count)
		{
			next = parent->children[(size_t)index];
		}

		if (index == -1 && create && aliased_array_item && kind == LF_PATH_QUAL_SELECTOR)
		{
			/* An alias to the x-default item of an alt-text array: setting it through the alias creates the item. */
			lf_xmp_node* item = lf_new_node(meta, parent, LF_XMP_ARRAY_ITEM_NAME, xmp_empty,
			                                (uint32_t)LF_XMP_HAS_QUALIFIERS | (uint32_t)LF_XMP_HAS_LANG |
			                                    (uint32_t)LF_XMP_NEW_IMPLICIT_NODE);
			if (item == NULL)
			{
				return NULL;
			}
			lf_xmp_node* lang = lf_new_node(meta, item, (dd_string)DD_STR("xml:lang"), (dd_string)DD_STR("x-default"),
			                                LF_XMP_IS_QUALIFIER);
			if (lang == NULL)
			{
				return NULL;
			}
			if (!lf_list_insert(meta, &item->qualifiers, &item->qualifier_count, &item->qualifier_cap, 0, lang))
			{
				return NULL;
			}
			if (!lf_list_insert(meta, &parent->children, &parent->child_count, &parent->child_cap, 0, item))
			{
				return NULL;
			}
			next = item;
			index = 0;
		}

		if (next != NULL && position != NULL)
		{
			position->parent = parent;
			position->is_qualifier = false;
			position->index = (size_t)index;
		}
	}

	if (next != NULL && (next->options & LF_XMP_NEW_IMPLICIT_NODE))
	{
		next->options |= step->options & LF_XMP_ARRAY_FORM_MASK;
	}

	return next;
}

static void check_implicit_struct(lf_xmp_node* n, const lf_expanded_path* path, size_t step_index)
{
	if (step_index < path->count && (n->options & LF_XMP_COMPOSITE_MASK) == 0 &&
	    lf_path_step_kind_of(&path->steps[step_index]) == LF_PATH_STRUCT_FIELD)
	{
		n->options |= LF_XMP_VALUE_IS_STRUCT;
	}
}

static void remove_at(const node_position* position)
{
	if (position->is_qualifier)
	{
		lf_list_erase(position->parent->qualifiers, &position->parent->qualifier_count, position->index);
	}
	else
	{
		lf_list_erase(position->parent->children, &position->parent->child_count, position->index);
	}
}

/* The node a path names. Where create is set, the nodes it lacks are made, and removed again if the path does not reach
   its leaf. NULL for a path that names nothing, or a fault, which the status records. */
lf_xmp_node* lf_find_node(lf_xmp_meta* meta, const lf_expanded_path* path, bool create, uint32_t leaf_options)
{
	if (path->count < 2)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Empty XPath");
		return NULL;
	}

	walk_roots roots = {NULL, {NULL, false, 0}};
	lf_xmp_node* current = NULL;
	size_t step = 1;

	if (!(path->steps[1].options & LF_PATH_STEP_IS_ALIAS))
	{
		current = lf_find_schema(meta, path->steps[0].step, create);
		if (current == NULL)
		{
			return NULL;
		}
		node_position at = {meta->tree, false,
		                    (size_t)index_in(meta->tree->children, meta->tree->child_count, current)};
		(void)note_new(&roots, current, at);
	}
	else
	{
		step = 2;
		lf_alias_path alias;
		if (!lf_find_alias(path->steps[1].step, &alias))
		{
			return NULL;
		}
		const lf_expanded_path* actual = &alias.path;

		current = lf_find_schema(meta, actual->steps[0].step, create);
		if (current == NULL)
		{
			return NULL;
		}
		node_position at = {meta->tree, false,
		                    (size_t)index_in(meta->tree->children, meta->tree->child_count, current)};
		(void)note_new(&roots, current, at);

		node_position position = {NULL, false, 0};
		current = follow_step(meta, current, actual, 1, create, &position, false);
		if (current != NULL)
		{
			if (note_new(&roots, current, position))
			{
				check_implicit_struct(current, path, 2);
			}

			if (actual->steps[1].options & LF_XMP_ARRAY_FORM_MASK)
			{
				current = follow_step(meta, current, actual, 2, create, &position, true);
				if (current != NULL && note_new(&roots, current, position))
				{
					check_implicit_struct(current, path, 2);
				}
			}
		}

		if (current == NULL)
		{
			if (roots.new_root != NULL)
			{
				remove_at(&roots.new_root_position);
			}
			return NULL;
		}
	}

	node_position position = {NULL, false, 0};
	for (; step < path->count; ++step)
	{
		current = follow_step(meta, current, path, step, create, &position, false);
		if (current == NULL)
		{
			break;
		}
		if (note_new(&roots, current, position))
		{
			check_implicit_struct(current, path, step + 1);
		}
	}

	if (roots.new_root != NULL)
	{
		if (current != NULL)
		{
			current->options |= leaf_options;
		}
		else
		{
			remove_at(&roots.new_root_position);
		}
	}

	return current;
}

void lf_delete_node(lf_xmp_node* n)
{
	lf_xmp_node* parent = n->parent;

	if (!(n->options & LF_XMP_IS_QUALIFIER))
	{
		const int32_t at = index_in(parent->children, parent->child_count, n);
		if (at >= 0)
		{
			lf_list_erase(parent->children, &parent->child_count, (size_t)at);
		}
		return;
	}

	const bool is_lang = dd_string_eq(n->name, (dd_string)DD_STR("xml:lang"));
	const bool is_type = dd_string_eq(n->name, (dd_string)DD_STR("rdf:type"));
	const int32_t at = index_in(parent->qualifiers, parent->qualifier_count, n);
	if (at >= 0)
	{
		lf_list_erase(parent->qualifiers, &parent->qualifier_count, (size_t)at);
	}
	if (parent->qualifier_count == 0)
	{
		parent->options &= ~(uint32_t)LF_XMP_HAS_QUALIFIERS;
	}
	if (is_lang)
	{
		parent->options &= ~(uint32_t)LF_XMP_HAS_LANG;
	}
	else if (is_type)
	{
		parent->options &= ~(uint32_t)LF_XMP_HAS_TYPE;
	}
}

void lf_delete_empty_schema(lf_xmp_node* schema)
{
	if ((schema->options & LF_XMP_SCHEMA_NODE) && schema->child_count == 0)
	{
		const int32_t at = index_in(schema->parent->children, schema->parent->child_count, schema);
		if (at >= 0)
		{
			lf_list_erase(schema->parent->children, &schema->parent->child_count, (size_t)at);
		}
	}
}

/* A node pair the copy still has to fill in: the source node and the copy that takes its children and qualifiers. */
typedef struct clone_pair
{
	const lf_xmp_node* from;
	lf_xmp_node* to;
} clone_pair;

typedef struct clone_stack
{
	dd_arena* arena;
	clone_pair* items;
	size_t count;
	size_t cap;
} clone_stack;

static bool clone_stack_push(clone_stack* s, const lf_xmp_node* from, lf_xmp_node* to)
{
	if (s->count == s->cap)
	{
		const size_t next_cap = s->cap != 0 ? s->cap * 2 : 16;
		clone_pair* grown = (clone_pair*)dd_arena_grow(s->arena, s->items, s->cap * sizeof *s->items,
		                                               next_cap * sizeof *s->items, _Alignof(clone_pair));
		if (grown == NULL)
		{
			return false;
		}
		s->items = grown;
		s->cap = next_cap;
	}
	s->items[s->count].from = from;
	s->items[s->count].to = to;
	++s->count;
	return true;
}

/* Copies one node's children and qualifiers into the copy, in order, and queues each child pair for its own copy. */
static bool clone_children(lf_xmp_meta* meta, clone_stack* pending, const lf_xmp_node* from, lf_xmp_node* to)
{
	for (size_t i = 0; i < from->child_count; ++i)
	{
		const lf_xmp_node* c = from->children[i];
		lf_xmp_node* nc = lf_new_node(meta, to, c->name, c->value, c->options);
		if (nc == NULL || !lf_list_insert(meta, &to->children, &to->child_count, &to->child_cap, to->child_count, nc))
		{
			return false;
		}
		if (!clone_stack_push(pending, c, nc))
		{
			return false;
		}
	}

	for (size_t i = 0; i < from->qualifier_count; ++i)
	{
		const lf_xmp_node* q = from->qualifiers[i];
		lf_xmp_node* nq = lf_new_node(meta, to, q->name, q->value, q->options);
		if (nq == NULL ||
		    !lf_list_insert(meta, &to->qualifiers, &to->qualifier_count, &to->qualifier_cap, to->qualifier_count, nq))
		{
			return false;
		}
		if (!clone_stack_push(pending, q, nq))
		{
			return false;
		}
	}

	return true;
}

/* A copy of the node and its subtree, in the packet's arena. The walk keeps an explicit stack, so the depth of a tree
   costs no call frames. */
lf_xmp_node* lf_clone_node(lf_xmp_meta* meta, const lf_xmp_node* node, lf_xmp_node* new_parent)
{
	lf_xmp_node* copy = lf_new_node(meta, new_parent, node->name, node->value, node->options);
	if (copy == NULL)
	{
		return NULL;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, meta->alloc, 4096);
	clone_stack pending = {&scratch, NULL, 0, 0};
	bool ok = clone_stack_push(&pending, node, copy);

	while (ok && pending.count != 0)
	{
		--pending.count;
		const clone_pair top = pending.items[pending.count];
		ok = clone_children(meta, &pending, top.from, top.to);
	}

	dd_arena_free(&scratch);
	return ok ? copy : NULL;
}

/* The language is normalized in place to the toolkit's form: the primary subtag lower case, a two-letter second subtag
   upper case, and the rest lower case. */
static void lower_until_dash(uint8_t* value, size_t size, size_t* i)
{
	while (*i < size && value[*i] != '-')
	{
		if (value[*i] >= 'A' && value[*i] <= 'Z')
		{
			value[*i] = (uint8_t)(value[*i] + 0x20);
		}
		++*i;
	}
}

void lf_normalize_lang_bytes(uint8_t* value, size_t size)
{
	size_t i = 0;
	lower_until_dash(value, size, &i);
	if (i < size && value[i] == '-')
	{
		++i;
	}
	const size_t second = i;
	lower_until_dash(value, size, &i);

	if (i == second + 2)
	{
		for (size_t k = second; k < second + 2; ++k)
		{
			if (value[k] >= 'a' && value[k] <= 'z')
			{
				value[k] = (uint8_t)(value[k] - 0x20);
			}
		}
	}

	while (i < size)
	{
		if (value[i] == '-')
		{
			++i;
		}
		lower_until_dash(value, size, &i);
	}
}

dd_string lf_normalize_lang_value(lf_xmp_meta* meta, dd_string value)
{
	const dd_slice_u8 copy = dd_arena_bytes(&meta->storage, value.len);
	if (copy.p == NULL && value.len != 0)
	{
		lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
		return xmp_empty;
	}
	if (value.len != 0)
	{
		memcpy(copy.p, value.p, value.len);
	}
	lf_normalize_lang_bytes(copy.p, copy.len);
	return lf_string_make(copy.p, copy.len);
}

/* The language a set makes for an alt-text array's items: the array's items must each be simple and have a language,
   which the array's x-default item comes first among, and a two-item array's second item takes the first's value. */
void lf_normalize_lang_array(lf_xmp_meta* meta, lf_xmp_node* array)
{
	size_t item = 0;
	bool has_default = false;

	for (; item < array->child_count; ++item)
	{
		const lf_xmp_node* child = array->children[item];
		if (child->qualifier_count == 0 || !dd_string_eq(child->qualifiers[0]->name, (dd_string)DD_STR("xml:lang")))
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "AltText array items must have an xml:lang qualifier");
			return;
		}

		if (dd_string_eq(child->qualifiers[0]->value, (dd_string)DD_STR("x-default")))
		{
			has_default = true;
			break;
		}
	}

	if (has_default)
	{
		if (item != 0)
		{
			lf_xmp_node* first = array->children[0];
			array->children[0] = array->children[item];
			array->children[item] = first;
		}
		if (array->child_count == 2)
		{
			array->children[1]->value = array->children[0]->value;
		}
	}
}

void lf_detect_alt_text(lf_xmp_meta* meta, lf_xmp_node* array)
{
	size_t item = 0;

	for (; item < array->child_count; ++item)
	{
		const uint32_t options = array->children[item]->options;
		if ((options & LF_XMP_COMPOSITE_MASK) || !(options & LF_XMP_HAS_LANG))
		{
			break;
		}
	}

	if (array->child_count != 0 && item == array->child_count)
	{
		array->options |= LF_XMP_ARRAY_IS_ALT_TEXT;
		lf_normalize_lang_array(meta, array);
	}
}

bool lf_verify_set_options(lf_xmp_meta* meta, uint32_t options, bool has_value, uint32_t* out)
{
	if (options & LF_XMP_ARRAY_IS_ALT_TEXT)
	{
		options |= LF_XMP_ARRAY_IS_ALTERNATE;
	}
	if (options & LF_XMP_ARRAY_IS_ALTERNATE)
	{
		options |= LF_XMP_ARRAY_IS_ORDERED;
	}
	if (options & LF_XMP_ARRAY_IS_ORDERED)
	{
		options |= LF_XMP_VALUE_IS_ARRAY;
	}

	const uint32_t allowed = LF_XMP_VALUE_IS_URI | LF_XMP_VALUE_IS_STRUCT | LF_XMP_VALUE_IS_ARRAY |
	                         LF_XMP_ARRAY_IS_ORDERED | LF_XMP_ARRAY_IS_ALTERNATE | LF_XMP_ARRAY_IS_ALT_TEXT |
	                         LF_XMP_DELETE_EXISTING;

	if (options & ~allowed)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Unrecognized option flags");
		return false;
	}
	if ((options & LF_XMP_VALUE_IS_STRUCT) && (options & LF_XMP_VALUE_IS_ARRAY))
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "IsStruct and IsArray options are mutually exclusive");
		return false;
	}
	if ((options & LF_XMP_VALUE_IS_URI) && (options & LF_XMP_COMPOSITE_MASK))
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Structs and arrays can't have \"value\" options");
		return false;
	}
	if (has_value && (options & LF_XMP_COMPOSITE_MASK))
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Structs and arrays can't have string values");
		return false;
	}

	*out = options;
	return true;
}

/* The value a node takes: its text as the toolkit keeps it. The toolkit takes a C string, so a value stops at its first
   NUL. Controls other than tab, LF and CR become spaces; malformed UTF-8 and the noncharacters U+FFFE and U+FFFF are
   refused. */
void lf_set_node_value(lf_xmp_meta* meta, lf_xmp_node* n, dd_string value)
{
	size_t text_len = 0;
	while (text_len < value.len && value.p[text_len] != 0)
	{
		++text_len;
	}

	const dd_slice_u8 result = dd_arena_bytes(&meta->storage, text_len);
	if (result.p == NULL && text_len != 0)
	{
		lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
		return;
	}

	size_t n_out = 0;
	for (size_t i = 0; i < text_len;)
	{
		const uint8_t c = value.p[i];

		if (c < 0x80)
		{
			result.p[n_out++] = (c < 0x20 && c != 0x09 && c != 0x0A && c != 0x0D) || c == 0x7F ? ' ' : c;
			++i;
			continue;
		}

		size_t count;
		uint32_t cp;
		if ((c & 0xE0) == 0xC0)
		{
			count = 2;
			cp = c & 0x1F;
		}
		else if ((c & 0xF0) == 0xE0)
		{
			count = 3;
			cp = c & 0x0F;
		}
		else if ((c & 0xF8) == 0xF0)
		{
			count = 4;
			cp = c & 0x07;
		}
		else
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Invalid UTF-8 data byte");
			return;
		}

		if (i + count > text_len)
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Invalid UTF-8 data byte");
			return;
		}

		for (size_t k = 1; k < count; ++k)
		{
			const uint8_t cc = value.p[i + k];
			if ((cc & 0xC0) != 0x80)
			{
				lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Invalid UTF-8 data byte");
				return;
			}
			cp = (cp << 6) | (cc & 0x3F);
		}

		if (cp == 0xFFFE || cp == 0xFFFF)
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "U+FFFE and U+FFFF are not allowed in XML");
			return;
		}

		memcpy(result.p + n_out, value.p + i, count);
		n_out += count;
		i += count;
	}

	if ((n->options & LF_XMP_IS_QUALIFIER) && dd_string_eq(n->name, (dd_string)DD_STR("xml:lang")))
	{
		lf_normalize_lang_bytes(result.p, n_out);
	}
	n->value = lf_string_make(result.p, n_out);
}
