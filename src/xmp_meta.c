// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The packet: its instance, parsing into the tree, reading and changing properties with the XMP Toolkit's
// rules for paths, aliases, arrays and localized text, and listing the tree in the toolkit's order. A query or an edit
// that the toolkit would throw on answers false, with the reason kept in the packet's status (the first failure since
// the packet was made, parsed or cleared).

#include "xmp_internal.h"
#include "result_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* A parse finds the root of its RDF by walking the XML tree, which the XML parser keeps no deeper than 128 elements.
   Each level of that walk is one frame, plus the root's: a walk that would pass this bound finds no root. */
enum
{
	XMP_PICK_MAX_FRAMES = 136
};

/* The chunks a packet's tree grows in, and its namespaces': most packets fit in one of each. */
enum
{
	XMP_TREE_CHUNK_BYTES = 16384,
	XMP_NAMES_CHUNK_BYTES = 2048
};

/* A toolkit call's own status: the packet's status is cleared for the call, so the call's failure is the first one of
   the call. */
static void call_begin(lf_xmp_meta* meta, dd_error* saved)
{
	*saved = meta->status;
	meta->status.status = DD_OK;
	meta->status.text[0] = 0;
}

/* Ends a toolkit call. A failure from before the call is kept, as the first one; otherwise the call's own failure is
   kept, and when it made none, the status is as it was. */
static bool call_end(lf_xmp_meta* meta, const dd_error* saved, bool result)
{
	if (saved->status != DD_OK || meta->status.status == DD_OK)
	{
		meta->status = *saved;
	}
	return result;
}

/* A packet with no tree could not be made: the call fails with the allocation's failure. */
static bool has_tree(lf_xmp_meta* meta)
{
	if (meta->tree != NULL)
	{
		return true;
	}
	lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
	return false;
}

static bool push_child(lf_xmp_meta* meta, lf_xmp_node* parent, lf_xmp_node* child, size_t at)
{
	return lf_list_insert(meta, &parent->children, &parent->child_count, &parent->child_cap, at, child);
}

static bool push_qualifier(lf_xmp_meta* meta, lf_xmp_node* parent, lf_xmp_node* qual, size_t at)
{
	return lf_list_insert(meta, &parent->qualifiers, &parent->qualifier_count, &parent->qualifier_cap, at, qual);
}

/* Empties the packet: every node is freed at once, with the arena's chunks, and a fresh root is made. */
static void xmp_reset(lf_xmp_meta* meta)
{
	dd_arena_free(&meta->storage);
	meta->status.status = DD_OK;
	meta->status.text[0] = 0;
	meta->about = (dd_string){NULL, 0};
	meta->tree = NULL;
	meta->tree = lf_new_node(meta, NULL, (dd_string){NULL, 0}, (dd_string){NULL, 0}, 0);
}

dd_status lf_xmp_meta_create(const dd_allocator* alloc, lf_xmp_meta** out)
{
	lf_xmp_meta* meta;

	if (alloc == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	meta = (lf_xmp_meta*)dd_alloc(alloc, sizeof *meta);
	if (meta == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(meta, 0, sizeof *meta);
	meta->alloc = alloc;
	dd_arena_init_growable(&meta->storage, alloc, XMP_TREE_CHUNK_BYTES);
	lf_xmp_namespaces_init(&meta->names, alloc);
	meta->names.storage.chunk_size = XMP_NAMES_CHUNK_BYTES;
	xmp_reset(meta);
	if (meta->tree == NULL)
	{
		dd_arena_free(&meta->storage);
		lf_xmp_namespaces_free(&meta->names);
		dd_free(alloc, meta, sizeof *meta);
		return DD_NO_MEMORY;
	}
	*out = meta;
	return DD_OK;
}

void lf_xmp_meta_destroy(lf_xmp_meta* meta, const dd_allocator* alloc)
{
	if (meta == NULL)
	{
		return;
	}
	dd_arena_free(&meta->storage);
	lf_xmp_namespaces_free(&meta->names);
	dd_free(alloc != NULL ? alloc : meta->alloc, meta, sizeof *meta);
}

lf_xmp_meta* lf_xmp_meta_in_scratch(dd_arena* scratch)
{
	dd_allocator* alloc = (dd_allocator*)dd_arena_alloc(scratch, sizeof *alloc, _Alignof(dd_allocator));
	lf_xmp_meta* meta = NULL;

	if (alloc == NULL)
	{
		return NULL;
	}
	*alloc = lf_arena_allocator(scratch);
	return lf_xmp_meta_create(alloc, &meta) == DD_OK ? meta : NULL;
}

dd_status lf_xmp_meta_copy(lf_xmp_meta* dst, const lf_xmp_meta* src)
{
	dd_error src_status;

	if (dst == src)
	{
		return DD_OK;
	}

	/* dst takes src's namespaces whole, as its tree's names are spelled with src's prefixes. */
	src_status = src->status;
	dd_arena_free(&dst->storage);
	lf_xmp_namespaces_free(&dst->names);
	lf_xmp_namespaces_init(&dst->names, dst->alloc);
	dst->names.storage.chunk_size = XMP_NAMES_CHUNK_BYTES;
	dst->status.status = DD_OK;
	dst->status.text[0] = 0;
	dst->about = (dd_string){NULL, 0};
	dst->tree = NULL;
	if (!lf_xmp_namespaces_copy(&dst->names, &src->names))
	{
		xmp_reset(dst);
		dst->status.status = DD_NO_MEMORY;
		return DD_NO_MEMORY;
	}
	dst->tree = lf_clone_node(dst, src->tree, NULL);
	if (dst->tree == NULL)
	{
		xmp_reset(dst);
		dst->status.status = DD_NO_MEMORY;
		return DD_NO_MEMORY;
	}
	dst->status = src_status;
	return DD_OK;
}

bool lf_xmp_meta_parse(lf_xmp_meta* meta, dd_string text)
{
	return lf_toolkit_parse(meta, text);
}

bool lf_xmp_meta_empty(const lf_xmp_meta* meta)
{
	return meta->tree == NULL || meta->tree->child_count == 0;
}

void lf_xmp_meta_clear(lf_xmp_meta* meta)
{
	xmp_reset(meta);
}

dd_error lf_xmp_meta_status(const lf_xmp_meta* meta)
{
	return meta->status;
}

dd_error lf_xmp_meta_take_status(lf_xmp_meta* meta)
{
	const dd_error failure = meta->status;
	meta->status.status = DD_OK;
	meta->status.text[0] = 0;
	return failure;
}

dd_string lf_xmp_meta_about(const lf_xmp_meta* meta)
{
	return meta->tree != NULL ? meta->tree->name : (dd_string){NULL, 0};
}

/* ---- Strings the toolkit reads ----------------------------------------------------------------------------------- */

static bool is_xmpmeta(const lf_xml_node* n)
{
	return n->kind == LF_XML_ELEMENT && (dd_string_eq(n->name, (dd_string)DD_STR("x:xmpmeta")) ||
	                                     dd_string_eq(n->name, (dd_string)DD_STR("x:xapmeta")));
}

/* The first child of a node that is an x:xmpmeta element, or null. */
static const lf_xml_node* first_xmpmeta(const lf_xml_node* parent)
{
	for (size_t i = 0; i < parent->content_count; ++i)
	{
		if (is_xmpmeta(parent->content[i]))
		{
			return parent->content[i];
		}
	}
	return NULL;
}

/* The first child of a node that is an rdf:RDF element, or null. */
static const lf_xml_node* first_rdf_element(const lf_xml_node* parent)
{
	for (size_t i = 0; i < parent->content_count; ++i)
	{
		const lf_xml_node* child = parent->content[i];
		if (child->kind == LF_XML_ELEMENT && dd_string_eq(child->name, (dd_string)DD_STR("rdf:RDF")))
		{
			return child;
		}
	}
	return NULL;
}

/* The first x:xmpmeta among several candidate roots, else the first bare rdf:RDF, searching breadth first so a higher
   candidate beats a deeper one written earlier. Walks the tree with its own stack: a call is a frame, and a call that
   asks for the children of its node in turn waits for each. */
static const lf_xml_node* pick_best_root(const lf_xml_node* start)
{
	typedef enum pick_phase
	{
		pick_first, /* the x:xmpmeta children, then the rdf:RDF child */
		pick_scan,  /* each child in turn, deeper */
	} pick_phase;

	typedef struct pick_frame
	{
		const lf_xml_node* node;
		pick_phase phase;
		size_t next;
	} pick_frame;

	pick_frame frames[XMP_PICK_MAX_FRAMES];
	size_t depth = 0;
	const lf_xml_node* result = NULL;

	frames[depth].node = start;
	frames[depth].phase = pick_first;
	frames[depth].next = 0;
	++depth;

	while (depth != 0)
	{
		pick_frame* f = &frames[depth - 1];

		if (f->phase == pick_first)
		{
			/* The first x:xmpmeta candidate decides the call, even when it finds nothing: the call becomes that
			   candidate. */
			const lf_xml_node* candidate = first_xmpmeta(f->node);
			if (candidate != NULL)
			{
				f->node = candidate;
				continue;
			}

			const lf_xml_node* rdf = first_rdf_element(f->node);
			if (rdf != NULL)
			{
				result = rdf;
				depth = 0;
				continue;
			}

			f->phase = pick_scan;
			f->next = 0;
		}

		if (f->next < f->node->content_count)
		{
			if (depth == XMP_PICK_MAX_FRAMES)
			{
				return NULL;
			}
			const lf_xml_node* child = f->node->content[f->next++];
			frames[depth].node = child;
			frames[depth].phase = pick_first;
			frames[depth].next = 0;
			++depth;
			continue;
		}

		/* Nothing below this node: its call returns null, and the caller carries on with its next child. */
		result = NULL;
		--depth;
	}

	return result;
}

/* ---- Set and convert --------------------------------------------------------------------------------------------- */

/* Sets a node's value, or leaves its value to its composite form, as the toolkit's shared set does. value is null for a
   composite. */
static bool set_node(lf_xmp_meta* meta, lf_xmp_node* n, const dd_string* value, uint32_t options)
{
	if (options & LF_XMP_DELETE_EXISTING)
	{
		options &= ~(uint32_t)LF_XMP_DELETE_EXISTING;
		n->options = options;
		n->value = (dd_string){NULL, 0};
		n->child_count = 0;
		n->qualifier_count = 0;
	}

	n->options |= options;

	if (value != NULL)
	{
		if (n->options & LF_XMP_COMPOSITE_MASK)
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Composite nodes can't have values");
			return false;
		}
		lf_set_node_value(meta, n, *value);
		return meta->status.status == DD_OK;
	}

	if (n->value.len != 0)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Composite nodes can't have values");
		return false;
	}
	if ((n->options & LF_XMP_COMPOSITE_MASK) &&
	    (options & LF_XMP_COMPOSITE_MASK) != (n->options & LF_XMP_COMPOSITE_MASK))
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Requested and existing composite form mismatch");
		return false;
	}
	n->child_count = 0;
	return true;
}

typedef enum lang_match
{
	lang_no_values,
	lang_specific,
	lang_single_generic,
	lang_multiple_generic,
	lang_x_default,
	lang_first_item,
} lang_match;

/* Whether a language is the generic one, or one of its subtags: "en" matches "en" and "en-us", not "eng". */
static bool matches_generic(dd_string lang, dd_string generic)
{
	return lang.len >= generic.len && (generic.len == 0 || memcmp(lang.p, generic.p, generic.len) == 0) &&
	       (lang.len == generic.len || lang.p[generic.len] == '-');
}

/* Picks the item of an alt-text array for a language: *item is its index among the array's children, but for
   lang_no_values. A fault is left in the status, and the match returned is lang_no_values. */
static lang_match choose_localized_text(lf_xmp_meta* meta, const lf_xmp_node* array, dd_string generic_lang,
                                        dd_string specific_lang, size_t* item)
{
	*item = 0;

	if (!(lf_xmp_is_alt_text(array->options) || (array->child_count == 0 && lf_xmp_is_alternate(array->options))))
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Localized text array is not alt-text");
		return lang_no_values;
	}

	if (array->child_count == 0)
	{
		return lang_no_values;
	}

	for (size_t i = 0; i < array->child_count; ++i)
	{
		const lf_xmp_node* c = array->children[i];
		if (c->options & LF_XMP_COMPOSITE_MASK)
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Alt-text array item is not simple");
			return lang_no_values;
		}
		if (c->qualifier_count == 0 || !dd_string_eq(c->qualifiers[0]->name, (dd_string)DD_STR("xml:lang")))
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Alt-text array item has no language qualifier");
			return lang_no_values;
		}
	}

	for (size_t i = 0; i < array->child_count; ++i)
	{
		if (dd_string_eq(array->children[i]->qualifiers[0]->value, specific_lang))
		{
			*item = i;
			return lang_specific;
		}
	}

	if (generic_lang.len != 0)
	{
		size_t i = 0;
		for (; i < array->child_count; ++i)
		{
			if (matches_generic(array->children[i]->qualifiers[0]->value, generic_lang))
			{
				*item = i;
				break;
			}
		}

		if (i < array->child_count)
		{
			for (++i; i < array->child_count; ++i)
			{
				if (matches_generic(array->children[i]->qualifiers[0]->value, generic_lang))
				{
					return lang_multiple_generic;
				}
			}

			return lang_single_generic;
		}
	}

	for (size_t i = 0; i < array->child_count; ++i)
	{
		if (dd_string_eq(array->children[i]->qualifiers[0]->value, (dd_string)DD_STR("x-default")))
		{
			*item = i;
			return lang_x_default;
		}
	}

	*item = 0;
	return lang_first_item;
}

/* Adds an item with a language to an alt-text array: the x-default item first, the rest after it. */
static bool append_lang_item(lf_xmp_meta* meta, lf_xmp_node* array, dd_string lang, dd_string value)
{
	lf_xmp_node* item = lf_new_node(meta, array, LF_XMP_ARRAY_ITEM_NAME, (dd_string){NULL, 0},
	                                LF_XMP_HAS_QUALIFIERS | LF_XMP_HAS_LANG);
	if (item == NULL)
	{
		return false;
	}
	lf_xmp_node* lang_qual = lf_new_node(meta, item, (dd_string)DD_STR("xml:lang"), (dd_string){NULL, 0},
	                                     LF_XMP_IS_QUALIFIER);
	if (lang_qual == NULL)
	{
		return false;
	}

	lf_set_node_value(meta, item, value);
	if (meta->status.status != DD_OK)
	{
		return false;
	}
	lf_set_node_value(meta, lang_qual, lang);
	if (meta->status.status != DD_OK)
	{
		return false;
	}

	const bool is_default = dd_string_eq(lang_qual->value, (dd_string)DD_STR("x-default"));
	if (!push_qualifier(meta, item, lang_qual, item->qualifier_count))
	{
		return false;
	}

	if (array->child_count == 0 || !is_default)
	{
		return push_child(meta, array, item, array->child_count);
	}
	return push_child(meta, array, item, 0);
}

/* A digit's value in base 16, or 16 for a byte that is not one. */
static uint32_t hex_digit_value(const uint8_t c)
{
	if (c >= '0' && c <= '9')
	{
		return (uint32_t)(c - '0');
	}
	if (c >= 'a' && c <= 'f')
	{
		return (uint32_t)(c - 'a') + 10;
	}
	if (c >= 'A' && c <= 'F')
	{
		return (uint32_t)(c - 'A') + 10;
	}
	return 16;
}

/* The toolkit's integer conversion: decimal, or hexadecimal after "0x", with nothing after - its string ends at a NUL.
   Blanks may lead, then a sign, then, in hexadecimal, a second "0x" as C's conversion takes. A number too large for 32
   bits keeps its low 32, as the toolkit's hexadecimal conversion does, on every platform. */
static bool convert_to_int(lf_xmp_meta* meta, dd_string text, int32_t* value)
{
	const uint8_t* nul = text.len > 0 ? memchr(text.p, 0, text.len) : NULL;
	const size_t len = nul != NULL ? (size_t)(nul - text.p) : text.len;
	size_t i = 0;
	uint32_t base = 10;
	uint32_t magnitude = 0;
	size_t digits = 0;
	bool negative = false;

	if (len == 0)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Empty convert-from string");
		return false;
	}

	if (len >= 2 && text.p[0] == '0' && text.p[1] == 'x')
	{
		i = 2;
		base = 16;
	}
	while (i < len && (text.p[i] == ' ' || text.p[i] == '\t' || text.p[i] == '\n' || text.p[i] == '\r' ||
	                   text.p[i] == '\f' || text.p[i] == '\v'))
	{
		++i;
	}
	if (i < len && (text.p[i] == '+' || text.p[i] == '-'))
	{
		negative = text.p[i] == '-';
		++i;
	}
	if (base == 16 && i + 2 < len && text.p[i] == '0' && (text.p[i + 1] == 'x' || text.p[i + 1] == 'X') &&
	    hex_digit_value(text.p[i + 2]) < 16)
	{
		i += 2;
	}
	for (; i < len; ++i)
	{
		const uint32_t digit = hex_digit_value(text.p[i]);
		if (digit >= base)
		{
			break;
		}
		magnitude = magnitude * base + digit;
		++digits;
	}
	if (digits == 0 || i != len)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Invalid integer string");
		return false;
	}

	if (negative)
	{
		magnitude = UINT32_MAX - magnitude + 1;
	}
	/* The low 32 bits, as two's complement. */
	*value = magnitude <= (uint32_t)INT32_MAX ? (int32_t)magnitude : -(int32_t)(UINT32_MAX - magnitude) - 1;
	return true;
}

/* ---- The toolkit's calls ----------------------------------------------------------------------------------------- */

/* The value and options of the property a path names. False when it names none, or a fault (which the status
   records). */
static bool get_property(lf_xmp_meta* meta, dd_string schema, dd_string path, dd_string* value, uint32_t* options)
{
	lf_expanded_path expanded;
	if (!lf_expand_path(meta, schema, path, &expanded))
	{
		return false;
	}
	const lf_xmp_node* n = lf_find_node(meta, &expanded, false, 0);
	if (n == NULL)
	{
		return false;
	}
	if (value != NULL)
	{
		*value = n->value;
	}
	if (options != NULL)
	{
		*options = n->options;
	}
	return true;
}

static bool set_property(lf_xmp_meta* meta, dd_string schema, dd_string path, dd_string value, uint32_t options)
{
	if (!lf_verify_set_options(meta, options, true, &options))
	{
		return false;
	}
	lf_expanded_path expanded;
	if (!lf_expand_path(meta, schema, path, &expanded))
	{
		return false;
	}
	lf_xmp_node* n = lf_find_node(meta, &expanded, true, options);
	if (n == NULL)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Specified property does not exist");
		return false;
	}
	return set_node(meta, n, &value, options);
}

static bool set_composite(lf_xmp_meta* meta, dd_string schema, dd_string path, uint32_t options)
{
	if (!lf_verify_set_options(meta, options, false, &options))
	{
		return false;
	}
	lf_expanded_path expanded;
	if (!lf_expand_path(meta, schema, path, &expanded))
	{
		return false;
	}
	lf_xmp_node* n = lf_find_node(meta, &expanded, true, options);
	if (n == NULL)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Specified property does not exist");
		return false;
	}
	return set_node(meta, n, NULL, options);
}

static bool set_localized_text(lf_xmp_meta* meta, dd_string schema, dd_string array, dd_string generic_in,
                               dd_string specific_in, dd_string value)
{
	const dd_string generic = lf_normalize_lang_value(meta, generic_in);
	if (generic.p == NULL && generic_in.len != 0)
	{
		return false;
	}
	const dd_string specific = lf_normalize_lang_value(meta, specific_in);
	if (specific.p == NULL && specific_in.len != 0)
	{
		return false;
	}

	lf_expanded_path expanded;
	if (!lf_expand_path(meta, schema, array, &expanded))
	{
		return false;
	}

	lf_xmp_node* n = lf_find_node(meta, &expanded, true,
	                              LF_XMP_VALUE_IS_ARRAY | LF_XMP_ARRAY_IS_ORDERED | LF_XMP_ARRAY_IS_ALTERNATE);
	if (n == NULL)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Failed to find or create array node");
		return false;
	}

	if (!lf_xmp_is_alt_text(n->options))
	{
		if (n->child_count == 0 && lf_xmp_is_alternate(n->options))
		{
			n->options |= LF_XMP_ARRAY_IS_ALT_TEXT;
		}
		else
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Localized text array is not alt-text");
			return false;
		}
	}

	/* The x-default item, if any, goes first. */
	lf_xmp_node* xd_item = NULL;
	bool have_x_default = false;

	for (size_t i = 0; i < n->child_count; ++i)
	{
		lf_xmp_node* c = n->children[i];
		if (c->qualifier_count == 0 || !dd_string_eq(c->qualifiers[0]->name, (dd_string)DD_STR("xml:lang")))
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Language qualifier must be first");
			return false;
		}

		if (dd_string_eq(c->qualifiers[0]->value, (dd_string)DD_STR("x-default")))
		{
			xd_item = c;
			have_x_default = true;
			if (i != 0)
			{
				lf_xmp_node* first = n->children[0];
				n->children[0] = n->children[i];
				n->children[i] = first;
			}
			break;
		}
	}

	size_t chosen = 0;
	const lang_match match = choose_localized_text(meta, n, generic, specific, &chosen);
	if (meta->status.status != DD_OK)
	{
		return false;
	}
	lf_xmp_node* item = match != lang_no_values ? n->children[chosen] : NULL;
	const bool specific_x_default = dd_string_eq(specific, (dd_string)DD_STR("x-default"));

	switch (match)
	{
	case lang_no_values:
		if (!append_lang_item(meta, n, (dd_string)DD_STR("x-default"), value))
		{
			return false;
		}
		have_x_default = true;
		if (!specific_x_default && !append_lang_item(meta, n, specific, value))
		{
			return false;
		}
		break;

	case lang_specific:
		if (!specific_x_default)
		{
			if (xd_item != NULL && have_x_default && xd_item != item && dd_string_eq(xd_item->value, item->value))
			{
				lf_set_node_value(meta, xd_item, value);
				if (meta->status.status != DD_OK)
				{
					return false;
				}
			}
			lf_set_node_value(meta, item, value);
			if (meta->status.status != DD_OK)
			{
				return false;
			}
		}
		else
		{
			/* x-default matched, so xd_item was found. */
			const dd_string old_default = xd_item->value;

			for (size_t i = 0; i < n->child_count; ++i)
			{
				lf_xmp_node* c = n->children[i];
				if (c == xd_item || !dd_string_eq(c->value, old_default))
				{
					continue;
				}
				lf_set_node_value(meta, c, value);
				if (meta->status.status != DD_OK)
				{
					return false;
				}
			}

			lf_set_node_value(meta, xd_item, value);
			if (meta->status.status != DD_OK)
			{
				return false;
			}
		}
		break;

	case lang_single_generic:
		/* A generic match is one of the array's items. */
		if (xd_item != NULL && have_x_default && xd_item != item && dd_string_eq(xd_item->value, item->value))
		{
			lf_set_node_value(meta, xd_item, value);
			if (meta->status.status != DD_OK)
			{
				return false;
			}
		}
		lf_set_node_value(meta, item, value);
		if (meta->status.status != DD_OK)
		{
			return false;
		}
		break;

	case lang_multiple_generic:
		if (!append_lang_item(meta, n, specific, value))
		{
			return false;
		}
		if (specific_x_default)
		{
			have_x_default = true;
		}
		break;

	case lang_x_default:
		if (n->child_count == 1)
		{
			lf_set_node_value(meta, xd_item, value);
			if (meta->status.status != DD_OK)
			{
				return false;
			}
		}
		if (!append_lang_item(meta, n, specific, value))
		{
			return false;
		}
		break;

	case lang_first_item:
		if (!append_lang_item(meta, n, specific, value))
		{
			return false;
		}
		if (specific_x_default)
		{
			have_x_default = true;
		}
		break;
	}

	if (!have_x_default && n->child_count == 1)
	{
		if (!append_lang_item(meta, n, (dd_string)DD_STR("x-default"), value))
		{
			return false;
		}
	}

	return true;
}

static bool append_array_item(lf_xmp_meta* meta, dd_string schema, dd_string array, uint32_t array_options,
                              dd_string value, uint32_t item_options)
{
	if (!lf_verify_set_options(meta, array_options, false, &array_options))
	{
		return false;
	}
	if (array_options & ~(uint32_t)LF_XMP_ARRAY_FORM_MASK)
	{
		lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Only array form flags allowed for arrayOptions");
		return false;
	}

	lf_expanded_path path;
	if (!lf_expand_path(meta, schema, array, &path))
	{
		return false;
	}
	lf_xmp_node* n = lf_find_node(meta, &path, false, 0);

	if (n != NULL)
	{
		if (!lf_xmp_is_array(n->options))
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "The named property is not an array");
			return false;
		}
	}
	else
	{
		if (meta->status.status != DD_OK)
		{
			return false; /* a fault, which the status records */
		}
		if (array_options == 0)
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Explicit arrayOptions required to create new array");
			return false;
		}
		n = lf_find_node(meta, &path, true, array_options);
		if (n == NULL)
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Failure creating array node");
			return false;
		}
	}

	uint32_t options = 0;
	if (!lf_verify_set_options(meta, item_options, true, &options))
	{
		return false;
	}
	lf_xmp_node* item = lf_new_node(meta, n, LF_XMP_ARRAY_ITEM_NAME, (dd_string){NULL, 0}, 0);
	if (item == NULL)
	{
		return false;
	}
	if (!push_child(meta, n, item, n->child_count))
	{
		return false;
	}
	return set_node(meta, item, &value, options);
}

static bool delete_property(lf_xmp_meta* meta, dd_string schema, dd_string path)
{
	lf_expanded_path expanded;
	if (!lf_expand_path(meta, schema, path, &expanded))
	{
		return false;
	}
	lf_xmp_node* n = lf_find_node(meta, &expanded, false, 0);
	if (n == NULL)
	{
		return meta->status.status == DD_OK; /* Nothing to delete is no failure; a fault is. */
	}

	lf_xmp_node* parent = n->parent;
	const bool qualifier = (n->options & LF_XMP_IS_QUALIFIER) != 0;
	lf_delete_node(n);
	if (!qualifier)
	{
		lf_delete_empty_schema(parent);
	}
	return true;
}

bool lf_toolkit_parse(lf_xmp_meta* meta, dd_string text)
{
	/* The text is copied first: it may be the packet's own text, which the reset frees. */
	dd_arena xml_arena;
	dd_arena_init_growable(&xml_arena, meta->alloc, 0);
	const dd_string owned = dd_arena_string(&xml_arena, text);
	xmp_reset(meta);
	meta->names.storage.failed = false;

	if (!has_tree(meta) || owned.p == NULL)
	{
		if (owned.p == NULL)
		{
			lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
		}
		dd_arena_free(&xml_arena);
		const dd_error fault = meta->status;
		xmp_reset(meta);
		meta->status = fault;
		return false;
	}

	if (owned.len != 0)
	{
		lf_xml_document doc;
		lf_parse_xml(meta, owned, &xml_arena, &doc);

		if (xml_arena.failed || meta->names.storage.failed)
		{
			lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
		}
		else
		{
			const lf_xml_node* root = doc.last_rdf;
			if (doc.rdf_count > 1)
			{
				root = pick_best_root(&doc.root);
			}

			if (root != NULL)
			{
				lf_process_rdf(meta, meta->tree, root);
				if (meta->status.status == DD_OK)
				{
					lf_normalize_parsed(meta);
				}
			}
		}
	}

	dd_arena_free(&xml_arena);

	/* The touch-ups swallow their faults as the toolkit does, but a refusal is no fault of the packet: it leaves the
	   tree's arena failed, and the tree short of what the packet holds. */
	if (meta->status.status == DD_OK && meta->storage.failed)
	{
		lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
	}

	if (meta->status.status == DD_OK)
	{
		return true;
	}

	/* A parse that fails leaves the packet empty, with the failure as its status. */
	const dd_error fault = meta->status;
	xmp_reset(meta);
	meta->status = fault;
	return false;
}

bool lf_toolkit_get_property(lf_xmp_meta* meta, dd_string schema, dd_string path, dd_string* value, uint32_t* options)
{
	dd_error saved;
	const dd_arena_mark mark = dd_arena_save(&meta->storage);
	call_begin(meta, &saved);
	const bool found = has_tree(meta) && get_property(meta, schema, path, value, options);
	dd_arena_restore(&meta->storage, mark);
	return call_end(meta, &saved, found);
}

bool lf_toolkit_exists(lf_xmp_meta* meta, dd_string schema, dd_string path)
{
	dd_error saved;
	const dd_arena_mark mark = dd_arena_save(&meta->storage);
	call_begin(meta, &saved);
	bool found = false;
	if (has_tree(meta))
	{
		lf_expanded_path expanded;
		if (lf_expand_path(meta, schema, path, &expanded))
		{
			found = lf_find_node(meta, &expanded, false, 0) != NULL;
		}
	}
	dd_arena_restore(&meta->storage, mark);
	return call_end(meta, &saved, found);
}

bool lf_toolkit_get_property_int(lf_xmp_meta* meta, dd_string schema, dd_string path, int32_t* value, uint32_t* options)
{
	dd_error saved;
	const dd_arena_mark mark = dd_arena_save(&meta->storage);
	call_begin(meta, &saved);
	bool ok = false;

	if (has_tree(meta))
	{
		dd_string text = {NULL, 0};
		uint32_t found_options = 0;
		if (get_property(meta, schema, path, &text, &found_options))
		{
			if (found_options & LF_XMP_COMPOSITE_MASK)
			{
				lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Property must be simple");
			}
			else
			{
				int32_t parsed = 0;
				if (convert_to_int(meta, text, &parsed))
				{
					if (value != NULL)
					{
						*value = parsed;
					}
					if (options != NULL)
					{
						*options = found_options;
					}
					ok = true;
				}
			}
		}
	}

	dd_arena_restore(&meta->storage, mark);
	return call_end(meta, &saved, ok);
}

int32_t lf_toolkit_count_array_items(lf_xmp_meta* meta, dd_string schema, dd_string array)
{
	dd_error saved;
	const dd_arena_mark mark = dd_arena_save(&meta->storage);
	call_begin(meta, &saved);
	int32_t count = 0;

	if (has_tree(meta))
	{
		lf_expanded_path expanded;
		if (lf_expand_path(meta, schema, array, &expanded))
		{
			const lf_xmp_node* n = lf_find_node(meta, &expanded, false, 0);
			if (n != NULL)
			{
				if (!lf_xmp_is_array(n->options))
				{
					lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "The named property is not an array");
				}
				else
				{
					count = n->child_count > (size_t)INT32_MAX ? INT32_MAX : (int32_t)n->child_count;
				}
			}
		}
	}

	dd_arena_restore(&meta->storage, mark);
	call_end(meta, &saved, true);
	return count;
}

bool lf_toolkit_get_array_item(lf_xmp_meta* meta, dd_string schema, dd_string array, int32_t index, dd_string* value,
                               uint32_t* options)
{
	dd_error saved;
	const dd_arena_mark mark = dd_arena_save(&meta->storage);
	call_begin(meta, &saved);
	bool found = false;

	if (has_tree(meta))
	{
		if (index <= 0)
		{
			lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Array index must be larger than zero");
		}
		else
		{
			const dd_string path = lf_compose_array_item_path(meta, schema, array, index);
			if (meta->status.status == DD_OK)
			{
				found = get_property(meta, schema, path, value, options);
			}
		}
	}

	dd_arena_restore(&meta->storage, mark);
	return call_end(meta, &saved, found);
}

bool lf_toolkit_get_localized_text(lf_xmp_meta* meta, dd_string schema, dd_string array, dd_string generic_lang,
                                   dd_string specific_lang, dd_string* actual_lang, dd_string* value, uint32_t* options)
{
	dd_error saved;
	const dd_arena_mark mark = dd_arena_save(&meta->storage);
	call_begin(meta, &saved);
	bool found = false;

	if (has_tree(meta))
	{
		const dd_string generic = lf_normalize_lang_value(meta, generic_lang);
		const dd_string specific = lf_normalize_lang_value(meta, specific_lang);

		if (meta->status.status == DD_OK)
		{
			lf_expanded_path expanded;
			if (lf_expand_path(meta, schema, array, &expanded))
			{
				const lf_xmp_node* n = lf_find_node(meta, &expanded, false, 0);
				if (n != NULL)
				{
					size_t chosen = 0;
					const lang_match match = choose_localized_text(meta, n, generic, specific, &chosen);
					if (meta->status.status == DD_OK && match != lang_no_values)
					{
						const lf_xmp_node* item = n->children[chosen];
						if (actual_lang != NULL)
						{
							*actual_lang = item->qualifiers[0]->value;
						}
						if (value != NULL)
						{
							*value = item->value;
						}
						if (options != NULL)
						{
							*options = item->options;
						}
						found = true;
					}
				}
			}
		}
	}

	dd_arena_restore(&meta->storage, mark);
	return call_end(meta, &saved, found);
}

bool lf_toolkit_set_property(lf_xmp_meta* meta, dd_string schema, dd_string path, dd_string value, uint32_t options)
{
	dd_error saved;
	call_begin(meta, &saved);
	const bool ok = has_tree(meta) && set_property(meta, schema, path, value, options);
	return call_end(meta, &saved, ok);
}

bool lf_toolkit_set_composite(lf_xmp_meta* meta, dd_string schema, dd_string path, uint32_t options)
{
	dd_error saved;
	call_begin(meta, &saved);
	const bool ok = has_tree(meta) && set_composite(meta, schema, path, options);
	return call_end(meta, &saved, ok);
}

bool lf_toolkit_set_localized_text(lf_xmp_meta* meta, dd_string schema, dd_string array, dd_string generic_lang,
                                   dd_string specific_lang, dd_string value)
{
	dd_error saved;
	call_begin(meta, &saved);
	const bool ok = has_tree(meta) && set_localized_text(meta, schema, array, generic_lang, specific_lang, value);
	return call_end(meta, &saved, ok);
}

bool lf_toolkit_append_array_item(lf_xmp_meta* meta, dd_string schema, dd_string array, uint32_t array_options,
                                  dd_string value, uint32_t item_options)
{
	dd_error saved;
	call_begin(meta, &saved);
	const bool ok = has_tree(meta) && append_array_item(meta, schema, array, array_options, value, item_options);
	return call_end(meta, &saved, ok);
}

bool lf_toolkit_delete_property(lf_xmp_meta* meta, dd_string schema, dd_string path)
{
	dd_error saved;
	call_begin(meta, &saved);
	const bool ok = has_tree(meta) && delete_property(meta, schema, path);
	return call_end(meta, &saved, ok);
}

/* ---- The public calls -------------------------------------------------------------------------------------------- */

bool lf_xmp_get_property(lf_xmp_meta* meta, dd_string schema, dd_string path, dd_string* value, lf_xmp_option* options)
{
	return lf_toolkit_get_property(meta, schema, path, value, options);
}

bool lf_xmp_exists(lf_xmp_meta* meta, dd_string schema, dd_string path)
{
	return lf_toolkit_exists(meta, schema, path);
}

bool lf_xmp_get_property_int(lf_xmp_meta* meta, dd_string schema, dd_string path, int32_t* value,
                             lf_xmp_option* options)
{
	return lf_toolkit_get_property_int(meta, schema, path, value, options);
}

int32_t lf_xmp_count_array_items(lf_xmp_meta* meta, dd_string schema, dd_string array)
{
	return lf_toolkit_count_array_items(meta, schema, array);
}

bool lf_xmp_get_array_item(lf_xmp_meta* meta, dd_string schema, dd_string array, int32_t index, dd_string* value,
                           lf_xmp_option* options)
{
	return lf_toolkit_get_array_item(meta, schema, array, index, value, options);
}

bool lf_xmp_get_localized_text(lf_xmp_meta* meta, dd_string schema, dd_string array, dd_string generic_lang,
                               dd_string specific_lang, dd_string* actual_lang, dd_string* value,
                               lf_xmp_option* options)
{
	return lf_toolkit_get_localized_text(meta, schema, array, generic_lang, specific_lang, actual_lang, value, options);
}

bool lf_xmp_set_property(lf_xmp_meta* meta, dd_string schema, dd_string path, dd_string value, lf_xmp_option options)
{
	return lf_toolkit_set_property(meta, schema, path, value, options);
}

bool lf_xmp_set_composite(lf_xmp_meta* meta, dd_string schema, dd_string path, lf_xmp_option options)
{
	return lf_toolkit_set_composite(meta, schema, path, options);
}

bool lf_xmp_set_property_int(lf_xmp_meta* meta, dd_string schema, dd_string path, int32_t value, lf_xmp_option options)
{
	char digits[16];
	const int n = snprintf(digits, sizeof digits, "%" PRId32, value);
	return lf_toolkit_set_property(meta, schema, path, lf_string_make((const uint8_t*)digits, n > 0 ? (size_t)n : 0),
	                               options);
}

bool lf_xmp_set_localized_text(lf_xmp_meta* meta, dd_string schema, dd_string array, dd_string generic_lang,
                               dd_string specific_lang, dd_string value)
{
	return lf_toolkit_set_localized_text(meta, schema, array, generic_lang, specific_lang, value);
}

bool lf_xmp_append_array_item(lf_xmp_meta* meta, dd_string schema, dd_string array, lf_xmp_option array_options,
                              dd_string value, lf_xmp_option item_options)
{
	return lf_toolkit_append_array_item(meta, schema, array, array_options, value, item_options);
}

bool lf_xmp_delete_property(lf_xmp_meta* meta, dd_string schema, dd_string path)
{
	return lf_toolkit_delete_property(meta, schema, path);
}

/* ---- Listing ----------------------------------------------------------------------------------------------------- */

/* One listed node, as the draft holds it: its strings are in the scratch arena. */
typedef struct listing_item
{
	dd_string schema;
	dd_string path;
	dd_string value;
	uint32_t options;
} listing_item;

typedef struct listing_draft
{
	listing_item* items;
	size_t count;
	size_t cap;
} listing_draft;

/* One node whose children and qualifiers the listing still walks: its path, and how far it has got through its
   qualifiers then children. */
typedef struct listing_frame
{
	const lf_xmp_node* node;
	dd_string path;
	size_t next;
} listing_frame;

static bool listing_push(dd_arena* scratch, listing_draft* draft, dd_string schema, dd_string path, dd_string value,
                         uint32_t options)
{
	if (draft->count == draft->cap)
	{
		const size_t next_cap = draft->cap != 0 ? draft->cap * 2 : 32;
		listing_item* grown = (listing_item*)dd_arena_grow(scratch, draft->items, draft->cap * sizeof *draft->items,
		                                                   next_cap * sizeof *draft->items, _Alignof(listing_item));
		if (grown == NULL)
		{
			return false;
		}
		draft->items = grown;
		draft->cap = next_cap;
	}
	draft->items[draft->count].schema = schema;
	draft->items[draft->count].path = path;
	draft->items[draft->count].value = value;
	draft->items[draft->count].options = options;
	++draft->count;
	return true;
}

/* The path of a node's qualifier, or of a node's child: the toolkit's own forms. Returns an empty string when the arena
   refuses. */
static dd_string listing_join(dd_arena* scratch, dd_string a, dd_string b, dd_string c, dd_string d)
{
	const size_t total = a.len + b.len + c.len + d.len;
	const dd_slice_u8 out = dd_arena_bytes(scratch, total);
	if (out.p == NULL && total != 0)
	{
		return (dd_string){NULL, 0};
	}
	size_t at = 0;
	const dd_string parts[4] = {a, b, c, d};
	for (size_t i = 0; i < 4; ++i)
	{
		if (parts[i].len != 0)
		{
			memcpy(out.p + at, parts[i].p, parts[i].len);
		}
		at += parts[i].len;
	}
	return lf_string_make(out.p, total);
}

/* Lists a schema's properties, each followed by its qualifiers and children, in document order. Walks with an explicit
   stack of frames. */
static bool listing_walk(dd_arena* scratch, listing_draft* draft, const lf_xmp_node* schema)
{
	const dd_string schema_name = schema->name;
	listing_frame* frames = NULL;
	size_t depth = 0;
	size_t cap = 0;
	bool ok = true;

	/* The schema's own entry, then its properties. A schema's children are its properties, named by their own names. */
	ok = listing_push(scratch, draft, schema_name, (dd_string){NULL, 0}, (dd_string){NULL, 0}, schema->options);
	if (!ok)
	{
		return false;
	}

	listing_frame root = {schema, (dd_string){NULL, 0}, 0};
	if (depth == cap)
	{
		const size_t next_cap = cap != 0 ? cap * 2 : 16;
		frames = (listing_frame*)dd_arena_grow(scratch, frames, cap * sizeof *frames, next_cap * sizeof *frames,
		                                       _Alignof(listing_frame));
		if (frames == NULL)
		{
			return false;
		}
		cap = next_cap;
	}
	frames[depth++] = root;

	while (depth != 0 && ok)
	{
		listing_frame* f = &frames[depth - 1];
		const lf_xmp_node* node = f->node;
		const size_t qualifiers = node->qualifier_count;
		const size_t total = qualifiers + node->child_count;

		if (f->next >= total)
		{
			--depth;
			continue;
		}

		const size_t k = f->next++;
		const dd_string path = f->path;
		lf_xmp_node* child;
		dd_string child_path;

		if (k < qualifiers)
		{
			child = node->qualifiers[k];
			child_path = listing_join(scratch, path, (dd_string)DD_STR("/?"), child->name, (dd_string){NULL, 0});
		}
		else
		{
			child = node->children[k - qualifiers];
			if (lf_xmp_is_array(node->options))
			{
				char index[24];
				const int n = snprintf(index, sizeof index, "[%zu]", k - qualifiers + 1);
				child_path = listing_join(scratch, path, lf_string_make((const uint8_t*)index, n > 0 ? (size_t)n : 0),
				                          (dd_string){NULL, 0}, (dd_string){NULL, 0});
			}
			else
			{
				child_path = listing_join(scratch, path,
				                          lf_xmp_is_struct(node->options) ? (dd_string)DD_STR("/")
				                                                          : (dd_string){NULL, 0},
				                          child->name, (dd_string){NULL, 0});
			}
		}

		/* A refused join is an empty path: the arena's flag tells it. */
		if (scratch->failed)
		{
			return false;
		}

		const dd_string value = (child->options & LF_XMP_COMPOSITE_MASK) == 0 ? child->value : (dd_string){NULL, 0};
		ok = listing_push(scratch, draft, schema_name, child_path, value, child->options);
		if (!ok)
		{
			break;
		}

		if (depth == cap)
		{
			const size_t next_cap = cap * 2;
			listing_frame* grown = (listing_frame*)dd_arena_grow(scratch, frames, cap * sizeof *frames,
			                                                     next_cap * sizeof *frames, _Alignof(listing_frame));
			if (grown == NULL)
			{
				return false;
			}
			frames = grown;
			cap = next_cap;
		}
		frames[depth].node = child;
		frames[depth].path = child_path;
		frames[depth].next = 0;
		++depth;
	}

	return ok;
}

static void layout_listing(dd_packer* p, const void* draft)
{
	const listing_draft* d = (const listing_draft*)draft;
	lf_xmp_property_listing* r = (lf_xmp_property_listing*)
		dd_packer_at(p, dd_pack_space(p, sizeof *r, _Alignof(lf_xmp_property_listing)));

	const dd_span items = dd_pack_array(p, d->count, sizeof(lf_xmp_property_info), _Alignof(lf_xmp_property_info));
	lf_xmp_property_info* out = (lf_xmp_property_info*)dd_packer_records(p, items);

	for (size_t i = 0; i < d->count; ++i)
	{
		const dd_ref schema = dd_pack_string(p, d->items[i].schema);
		const dd_ref path = dd_pack_string(p, d->items[i].path);
		const dd_ref value = dd_pack_string(p, d->items[i].value);
		if (out != NULL)
		{
			out[i].schema = schema;
			out[i].path = path;
			out[i].value = value;
			out[i].options = d->items[i].options;
			out[i].pad = 0;
		}
	}

	if (r != NULL)
	{
		r->items = items;
	}
}

dd_status lf_xmp_list_properties(const lf_xmp_meta* meta, dd_arena* scratch, dd_pack* pack,
                                 const lf_xmp_property_listing** out, dd_error* error)
{
	dd_arena_mark mark;
	listing_draft draft = {NULL, 0, 0};
	const dd_block* block = NULL;
	dd_status status;
	bool ok = true;
	size_t i;

	if (meta == NULL || scratch == NULL || pack == NULL || out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the packet, scratch, pack and out must not be null");
	}
	mark = dd_arena_save(scratch);
	if (meta->tree != NULL)
	{
		for (i = 0; ok && i < meta->tree->child_count; ++i)
		{
			ok = listing_walk(scratch, &draft, meta->tree->children[i]);
		}
	}
	if (!ok || scratch->failed)
	{
		status = lf_arena_status(scratch);
		dd_arena_restore(scratch, mark);
		return lf_fail(error, status, "the XMP listing's scratch ran out");
	}

	status = dd_pack_make(layout_listing, &draft, LF_XMP_PROPERTIES_MAGIC, LF_XMP_PROPERTIES_VERSION, pack, &block);
	dd_arena_restore(scratch, mark);
	if (status != DD_OK)
	{
		return lf_fail(error, status, "the XMP listing could not be packed");
	}
	*out = (const lf_xmp_property_listing*)block;
	return DD_OK;
}
