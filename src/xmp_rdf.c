// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Builds the XMP tree from the RDF in an XML tree, then normalizes it: Dublin Core arrays written as simple
// values, explicit aliases, and the special cases the XMP Toolkit repairs. Every RDF fault is recovered the way the
// toolkit recovers it, by skipping the offending construct. The walk keeps an explicit stack of frames rather than
// recursing, so an element's nesting costs no call frames.

#include "xmp_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const size_t RDF_NPOS = SIZE_MAX;

/* Each element of the XML tree opens at most two frames: its children's walk, and the work that follows it. The XML
   parser keeps the tree no deeper than 128 elements, so this bound is never reached by a packet it accepts; a walk that
   would pass it is refused as malformed. */
enum
{
	RDF_MAX_FRAMES = 2 * 128 + 8
};

typedef enum rdf_term
{
	term_other = 0,
	term_rdf = 1,
	term_id = 2,
	term_about = 3,
	term_parse_type = 4,
	term_resource = 5,
	term_node_id = 6,
	term_datatype = 7,
	term_description = 8,
	term_li = 9,
	term_about_each = 10,
	term_about_each_prefix = 11,
	term_bag_id = 12,
} rdf_term;

typedef enum rdf_frame_kind
{
	/* The children of the rdf:RDF element, each a node element. */
	frame_node_list,
	/* The property elements of one element, under a parent node. */
	frame_property_list,
	/* What follows a resource property's children: its value's fix-up, or its alt-text check. */
	frame_resource_done,
	/* What follows a parseType="Resource" property's children: its value's fix-up. */
	frame_parse_type_done,
} rdf_frame_kind;

typedef struct rdf_frame
{
	rdf_frame_kind kind;
	lf_xmp_node* parent;    /* the node the children go under, or the compound node the frame finishes */
	const lf_xml_node* xml; /* the element whose children are walked */
	size_t next;            /* the next child to visit */
	bool top;
} rdf_frame;

typedef struct rdf_walker
{
	lf_xmp_meta* meta;
	rdf_frame frames[RDF_MAX_FRAMES];
	size_t depth;
} rdf_walker;

/* The date a stamp or a date tag reads as: the toolkit's ISO 8601 reader, with its silent clamping of out-of-range
   parts. */
typedef struct date_time
{
	int32_t year, month, day, hour, minute, second;
	int32_t nanosecond;
	int32_t tz_sign, tz_hour, tz_minute;
	bool has_time_zone;
	bool has_time;
} date_time;

static const dd_string rdf_empty = {NULL, 0};

static rdf_term term_of(dd_string name)
{
	if (name.len <= 4 || memcmp(name.p, "rdf:", 4) != 0)
	{
		return term_other;
	}
	if (dd_string_eq(name, (dd_string)DD_STR("rdf:li")))
	{
		return term_li;
	}
	if (dd_string_eq(name, (dd_string)DD_STR("rdf:parseType")))
	{
		return term_parse_type;
	}
	if (dd_string_eq(name, (dd_string)DD_STR("rdf:Description")))
	{
		return term_description;
	}
	if (dd_string_eq(name, (dd_string)DD_STR("rdf:about")))
	{
		return term_about;
	}
	if (dd_string_eq(name, (dd_string)DD_STR("rdf:resource")))
	{
		return term_resource;
	}
	if (dd_string_eq(name, (dd_string)DD_STR("rdf:RDF")))
	{
		return term_rdf;
	}
	if (dd_string_eq(name, (dd_string)DD_STR("rdf:ID")))
	{
		return term_id;
	}
	if (dd_string_eq(name, (dd_string)DD_STR("rdf:nodeID")))
	{
		return term_node_id;
	}
	if (dd_string_eq(name, (dd_string)DD_STR("rdf:datatype")))
	{
		return term_datatype;
	}
	if (dd_string_eq(name, (dd_string)DD_STR("rdf:aboutEach")))
	{
		return term_about_each;
	}
	if (dd_string_eq(name, (dd_string)DD_STR("rdf:aboutEachPrefix")))
	{
		return term_about_each_prefix;
	}
	if (dd_string_eq(name, (dd_string)DD_STR("rdf:bagID")))
	{
		return term_bag_id;
	}
	return term_other;
}

static bool is_core_syntax_term(rdf_term t)
{
	return t >= term_rdf && t <= term_datatype;
}

static bool is_old_term(rdf_term t)
{
	return t >= term_about_each && t <= term_bag_id;
}

static bool is_property_element_name(rdf_term t)
{
	if (t == term_description || is_old_term(t))
	{
		return false;
	}
	return !is_core_syntax_term(t);
}

static bool is_numbered_array_item_name(dd_string name)
{
	if (name.len <= 5 || memcmp(name.p, "rdf:_", 5) != 0)
	{
		return false;
	}
	for (size_t i = 5; i < name.len; ++i)
	{
		if (name.p[i] < '0' || name.p[i] > '9')
		{
			return false;
		}
	}
	return true;
}

/* A copy of s in the packet's arena, for a name or a value the tree keeps; false, with the failure recorded, when the
   arena refuses. */
static bool rdf_copy(lf_xmp_meta* meta, dd_string s, dd_string* out)
{
	const dd_string copy = dd_arena_string(&meta->storage, s);
	if (copy.p == NULL)
	{
		lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
		return false;
	}
	*out = copy;
	return true;
}

static bool rdf_push_child(lf_xmp_meta* meta, lf_xmp_node* parent, lf_xmp_node* child, size_t at)
{
	return lf_list_insert(meta, &parent->children, &parent->child_count, &parent->child_cap, at, child);
}

/* The index of the first byte c of s, or RDF_NPOS. */
static size_t find_byte_rdf(dd_string s, uint8_t c)
{
	for (size_t i = 0; i < s.len; ++i)
	{
		if (s.p[i] == c)
		{
			return i;
		}
	}
	return RDF_NPOS;
}

/* The index of the first occurrence of needle in hay, or RDF_NPOS. */
static size_t find_substring_rdf(dd_string hay, dd_string needle)
{
	if (needle.len > hay.len)
	{
		return RDF_NPOS;
	}
	for (size_t i = 0; i + needle.len <= hay.len; ++i)
	{
		if (memcmp(hay.p + i, needle.p, needle.len) == 0)
		{
			return i;
		}
	}
	return RDF_NPOS;
}

static bool rdf_push_qualifier(lf_xmp_meta* meta, lf_xmp_node* parent, lf_xmp_node* qual, size_t at)
{
	return lf_list_insert(meta, &parent->qualifiers, &parent->qualifier_count, &parent->qualifier_cap, at, qual);
}

static void rdf_remove_children(lf_xmp_node* n)
{
	n->child_count = 0;
}

static void rdf_remove_qualifiers(lf_xmp_node* n)
{
	n->qualifier_count = 0;
	n->options &= ~(uint32_t)(LF_XMP_HAS_QUALIFIERS | LF_XMP_HAS_LANG | LF_XMP_HAS_TYPE);
}

/* A qualifier's node, named and valued, with the qualifier flag. */
static lf_xmp_node* new_qualifier(lf_xmp_meta* meta, lf_xmp_node* owner, dd_string name, dd_string value)
{
	return lf_new_node(meta, owner, name, value, LF_XMP_IS_QUALIFIER);
}

/* Adds a qualifier, the language first among them and the type after it. Returns the qualifier, or null when
   refused. */
static lf_xmp_node* add_qualifier_node(lf_xmp_meta* meta, lf_xmp_node* parent, dd_string name, dd_string value)
{
	const bool is_lang = dd_string_eq(name, (dd_string)DD_STR("xml:lang"));
	const bool is_type = dd_string_eq(name, (dd_string)DD_STR("rdf:type"));

	lf_xmp_node* qual = lf_new_node(meta, parent, name, value, LF_XMP_IS_QUALIFIER);
	if (qual == NULL)
	{
		return NULL;
	}

	if (!(is_lang || is_type))
	{
		if (!rdf_push_qualifier(meta, parent, qual, parent->qualifier_count))
		{
			return NULL;
		}
	}
	else if (is_lang)
	{
		if (!rdf_push_qualifier(meta, parent, qual, 0))
		{
			return NULL;
		}
		parent->options |= LF_XMP_HAS_LANG;
	}
	else
	{
		size_t at = 0;
		if (parent->qualifier_count != 0 && (parent->options & LF_XMP_HAS_LANG))
		{
			++at;
		}
		if (!rdf_push_qualifier(meta, parent, qual, at))
		{
			return NULL;
		}
		parent->options |= LF_XMP_HAS_TYPE;
	}

	parent->options |= LF_XMP_HAS_QUALIFIERS;
	return qual;
}

/* A qualifier from an attribute, which needs a namespace. */
static lf_xmp_node* add_qualifier_from(lf_xmp_meta* meta, lf_xmp_node* parent, const lf_xml_node* attr)
{
	if (attr->ns.len == 0)
	{
		return NULL;
	}
	return add_qualifier_node(meta, parent, attr->name, attr->value);
}

/* The index of the qualifier with the name, -1 when there is none. */
static int32_t find_qualifier_named(const lf_xmp_node* parent, dd_string name)
{
	for (size_t i = 0; i < parent->qualifier_count; ++i)
	{
		if (dd_string_eq(parent->qualifiers[i]->name, name))
		{
			return (int32_t)i;
		}
	}
	return -1;
}

/* The parent is a pseudo-struct holding an rdf:value: the value node's form, value and children are the real ones, and
   the other fields are qualifiers. */
static bool fixup_qualified_node(lf_xmp_meta* meta, lf_xmp_node* parent)
{
	if (parent->child_count == 0)
	{
		return meta->status.status == DD_OK;
	}

	lf_xmp_node* value_node = parent->children[0];
	/* The other fields: the children after the value. The array's memory stays as it is until the children are replaced
	   below. */
	lf_xmp_node** others = parent->children + 1;
	const size_t other_count = parent->child_count - 1;
	parent->child_count = 0;

	size_t first = 0;

	if (value_node->options & LF_XMP_HAS_LANG)
	{
		if ((parent->options & LF_XMP_HAS_LANG) && parent->qualifier_count != 0)
		{
			lf_list_erase(parent->qualifiers, &parent->qualifier_count, 0); /* The rdf:value's language wins. */
		}

		lf_xmp_node* lang = value_node->qualifiers[0];
		lang->parent = parent;
		parent->options |= LF_XMP_HAS_LANG;
		value_node->options &= ~(uint32_t)LF_XMP_HAS_LANG;
		if (!rdf_push_qualifier(meta, parent, lang, 0))
		{
			return false;
		}
		first = 1;
	}

	for (size_t i = first; i < value_node->qualifier_count; ++i)
	{
		lf_xmp_node* qual = value_node->qualifiers[i];
		const int32_t existing = find_qualifier_named(parent, qual->name);

		if (existing >= 0)
		{
			lf_list_erase(parent->qualifiers, &parent->qualifier_count, (size_t)existing);
		}

		qual->parent = parent;
		if (!rdf_push_qualifier(meta, parent, qual, parent->qualifier_count))
		{
			return false;
		}
	}

	value_node->qualifier_count = 0;

	for (size_t i = 0; i < other_count; ++i)
	{
		lf_xmp_node* qual = others[i];
		const bool is_lang = dd_string_eq(qual->name, (dd_string)DD_STR("xml:lang"));

		if (find_qualifier_named(parent, qual->name) >= 0)
		{
			continue; /* A duplicate qualifier is dropped. */
		}

		qual->options |= LF_XMP_IS_QUALIFIER;
		qual->parent = parent;

		if (is_lang)
		{
			parent->options |= LF_XMP_HAS_LANG;
		}
		else if (dd_string_eq(qual->name, (dd_string)DD_STR("rdf:type")))
		{
			parent->options |= LF_XMP_HAS_TYPE;
		}

		const size_t at = (!is_lang || parent->qualifier_count == 0) ? parent->qualifier_count : 0;
		if (!rdf_push_qualifier(meta, parent, qual, at))
		{
			return false;
		}
	}

	if (parent->qualifier_count != 0)
	{
		parent->options |= LF_XMP_HAS_QUALIFIERS;
	}

	parent->options &= ~((uint32_t)LF_XMP_VALUE_IS_STRUCT | (uint32_t)LF_XMP_HAS_VALUE_ELEMENT);
	parent->options |= value_node->options;
	parent->value = value_node->value;
	parent->children = value_node->children;
	parent->child_count = value_node->child_count;
	parent->child_cap = value_node->child_cap;

	for (size_t i = 0; i < parent->child_count; ++i)
	{
		parent->children[i]->parent = parent;
	}
	return true;
}

/* Whether the element's text children are all text: a literal, not a resource. */
static bool all_content_is_text(const lf_xml_node* xml)
{
	for (size_t i = 0; i < xml->content_count; ++i)
	{
		if (xml->content[i]->kind != LF_XML_TEXT)
		{
			return false;
		}
	}
	return true;
}

/* The child of the RDF tree an XML element becomes, under parent. Null when the element is not one the toolkit
   keeps. */
static lf_xmp_node* add_child_node(lf_xmp_meta* meta, lf_xmp_node* parent, const lf_xml_node* xml, dd_string value,
                                   bool top)
{
	if (xml->ns.len == 0)
	{
		return NULL; /* Every element and attribute needs a namespace. */
	}

	const bool is_array_parent = lf_xmp_is_array(parent->options);
	bool is_array_item = dd_string_eq(xml->name, (dd_string)DD_STR("rdf:li"));
	const bool is_value_node = dd_string_eq(xml->name, (dd_string)DD_STR("rdf:value"));
	uint32_t child_options = 0;
	dd_string child_name = xml->name;

	if (top)
	{
		lf_xmp_node* schema = lf_find_schema(meta, xml->ns, true);
		if (schema == NULL)
		{
			return NULL;
		}
		schema->options &= ~(uint32_t)LF_XMP_NEW_IMPLICIT_NODE;
		parent = schema;

		if (lf_find_alias(xml->name, NULL))
		{
			child_options |= LF_XMP_IS_ALIAS;
			meta->tree->options |= LF_XMP_HAS_ALIASES;
		}
	}

	if (is_array_item)
	{
		if (!is_array_parent)
		{
			return NULL; /* Misplaced rdf:li. */
		}
		child_name = LF_XMP_ARRAY_ITEM_NAME;
	}
	else if (is_array_parent)
	{
		if (!is_numbered_array_item_name(xml->name))
		{
			return NULL; /* Arrays hold only items. */
		}
		child_name = LF_XMP_ARRAY_ITEM_NAME;
		is_array_item = true;
	}

	if (!(is_array_item || is_value_node))
	{
		if (parent->options & (LF_XMP_SCHEMA_NODE | LF_XMP_VALUE_IS_STRUCT))
		{
			for (size_t i = 0; i < parent->child_count; ++i)
			{
				if (dd_string_eq(parent->children[i]->name, child_name))
				{
					return NULL; /* A duplicate property or field. */
				}
			}
		}
	}

	if (is_value_node)
	{
		if (top || !(parent->options & LF_XMP_VALUE_IS_STRUCT))
		{
			return NULL; /* A misplaced rdf:value. */
		}
		parent->options |= LF_XMP_HAS_VALUE_ELEMENT;
	}

	lf_xmp_node* child = lf_new_node(meta, parent, child_name, value, child_options);
	if (child == NULL)
	{
		return NULL;
	}

	if (!is_value_node || parent->child_count == 0)
	{
		if (!rdf_push_child(meta, parent, child, parent->child_count))
		{
			return NULL;
		}
	}
	else
	{
		if (!rdf_push_child(meta, parent, child, 0))
		{
			return NULL;
		}
	}

	return child;
}

/* A node element's attributes, which need no walk of their own. */
static void node_element_attrs(lf_xmp_meta* meta, lf_xmp_node* parent, const lf_xml_node* xml, bool top)
{
	uint32_t exclusive = 0;
	const uint32_t exclusive_mask = (1u << term_id) | (1u << term_node_id) | (1u << term_about);

	for (size_t i = 0; i < xml->attr_count; ++i)
	{
		const lf_xml_node* attr = xml->attrs[i];
		const rdf_term term = term_of(attr->name);

		switch (term)
		{
		case term_id:
		case term_node_id:
		case term_about:
			if (exclusive & exclusive_mask)
			{
				continue; /* About, ID and nodeID exclude each other. */
			}
			exclusive |= 1u << term;

			if (top && term == term_about && meta->tree->name.len == 0)
			{
				dd_string name = rdf_empty;
				if (rdf_copy(meta, attr->value, &name))
				{
					meta->tree->name = name;
				}
			}
			break;

		case term_other: (void)add_child_node(meta, parent, attr, attr->value, top); break;

		case term_rdf:
		case term_parse_type:
		case term_resource:
		case term_datatype:
		case term_description:
		case term_li:
		case term_about_each:
		case term_about_each_prefix:
		case term_bag_id: continue; /* Not a node element attribute. */
		}
	}
}

static bool rdf_push_frame(rdf_walker* w, rdf_frame frame)
{
	if (w->depth == RDF_MAX_FRAMES)
	{
		lf_xmp_fail(w->meta, DD_MALFORMED, "RDF nests too deeply");
		return false;
	}
	w->frames[w->depth++] = frame;
	return true;
}

/* A node element, its attributes now and its property elements through a frame. */
static bool node_element(rdf_walker* w, lf_xmp_node* parent, const lf_xml_node* xml, bool top)
{
	const rdf_term term = term_of(xml->name);
	if (term != term_description && term != term_other)
	{
		return true; /* Not a node element. */
	}
	if (top && term == term_other)
	{
		return true; /* A typed node at the top level. */
	}

	node_element_attrs(w->meta, parent, xml, top);

	rdf_frame frame = {frame_property_list, parent, xml, 0, top};
	return rdf_push_frame(w, frame);
}

/* A resource property: a struct, an array or a typed node, whose children are walked by a frame. Returns false when the
   walk stops. */
static bool resource_property_element(rdf_walker* w, lf_xmp_node* parent, const lf_xml_node* xml, bool top)
{
	lf_xmp_meta* meta = w->meta;

	if (top && dd_string_eq(xml->name, (dd_string)DD_STR("iX:changes")))
	{
		return true; /* Old "punchcard" chaff. */
	}

	lf_xmp_node* compound = add_child_node(meta, parent, xml, rdf_empty, top);
	if (compound == NULL)
	{
		return true;
	}

	for (size_t i = 0; i < xml->attr_count; ++i)
	{
		if (dd_string_eq(xml->attrs[i]->name, (dd_string)DD_STR("xml:lang")))
		{
			if (add_qualifier_from(meta, compound, xml->attrs[i]) == NULL && meta->status.status != DD_OK)
			{
				return false;
			}
		}
	}

	size_t child = 0;
	while (child < xml->content_count && xml->content[child]->kind == LF_XML_TEXT &&
	       lf_xml_node_is_whitespace(xml->content[child]))
	{
		++child;
	}

	/* With no element child the property stays as it was added: simple and empty. */
	if (child == xml->content_count)
	{
		return true;
	}
	if (xml->content[child]->kind != LF_XML_ELEMENT)
	{
		return true;
	}

	const lf_xml_node* inner = xml->content[child];

	if (dd_string_eq(inner->name, (dd_string)DD_STR("rdf:Bag")))
	{
		compound->options |= LF_XMP_VALUE_IS_ARRAY;
	}
	else if (dd_string_eq(inner->name, (dd_string)DD_STR("rdf:Seq")))
	{
		compound->options |= LF_XMP_VALUE_IS_ARRAY | LF_XMP_ARRAY_IS_ORDERED;
	}
	else if (dd_string_eq(inner->name, (dd_string)DD_STR("rdf:Alt")))
	{
		compound->options |= LF_XMP_VALUE_IS_ARRAY | LF_XMP_ARRAY_IS_ORDERED | LF_XMP_ARRAY_IS_ALTERNATE;
	}
	else
	{
		if (!dd_string_eq(inner->name, (dd_string)DD_STR("rdf:Description")))
		{
			/* A typed node, recorded as an rdf:type qualifier holding the type's URI. */
			const size_t colon = find_byte_rdf(inner->name, ':');
			if (colon == RDF_NPOS)
			{
				return true;
			}

			/* The type's URI: the element's namespace, then its local name. A refused slice's len is 0, so the
			   refusal is told by the length asked for. */
			const size_t local_len = inner->name.len - colon - 1;
			const size_t type_len = inner->ns.len + local_len;
			const dd_slice_u8 type_bytes = dd_arena_bytes(&meta->storage, type_len);
			if (type_bytes.p == NULL && type_len != 0)
			{
				lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
				return false;
			}
			if (inner->ns.len != 0)
			{
				memcpy(type_bytes.p, inner->ns.p, inner->ns.len);
			}
			if (local_len != 0)
			{
				memcpy(type_bytes.p + inner->ns.len, inner->name.p + colon + 1, local_len);
			}

			lf_xmp_node* type = add_qualifier_node(meta, compound, (dd_string)DD_STR("rdf:type"),
			                                       lf_string_make(type_bytes.p, type_bytes.len));
			if (type == NULL)
			{
				return false;
			}
			type->options |= LF_XMP_VALUE_IS_URI;
		}

		compound->options |= LF_XMP_VALUE_IS_STRUCT;
	}

	/* node_element(compound, inner, false): the inner element's own attributes now, its properties through the
	   frames. */
	const rdf_term inner_term = term_of(inner->name);
	if (inner_term != term_description && inner_term != term_other)
	{
		/* Not a node element: nothing below it, so the work after it runs now. */
		if (compound->options & LF_XMP_HAS_VALUE_ELEMENT)
		{
			if (!fixup_qualified_node(meta, compound))
			{
				return false;
			}
		}
		else if (compound->options & LF_XMP_ARRAY_IS_ALTERNATE)
		{
			lf_detect_alt_text(meta, compound);
		}
		return meta->status.status == DD_OK;
	}

	node_element_attrs(meta, compound, inner, false);

	rdf_frame done = {frame_resource_done, compound, NULL, 0, false};
	if (!rdf_push_frame(w, done))
	{
		return false;
	}
	rdf_frame children = {frame_property_list, compound, inner, 0, false};
	return rdf_push_frame(w, children);
}

/* A property with a literal value, its language kept as a qualifier. */
static bool literal_property_element(lf_xmp_meta* meta, lf_xmp_node* parent, const lf_xml_node* xml, bool top)
{
	lf_xmp_node* child = add_child_node(meta, parent, xml, rdf_empty, top);
	if (child == NULL)
	{
		return meta->status.status == DD_OK;
	}

	for (size_t i = 0; i < xml->attr_count; ++i)
	{
		if (dd_string_eq(xml->attrs[i]->name, (dd_string)DD_STR("xml:lang")))
		{
			if (add_qualifier_from(meta, child, xml->attrs[i]) == NULL && meta->status.status != DD_OK)
			{
				return false;
			}
		}
	}

	size_t size = 0;
	for (size_t i = 0; i < xml->content_count; ++i)
	{
		size += xml->content[i]->value.len;
	}

	const dd_slice_u8 value = dd_arena_bytes(&meta->storage, size);
	if (value.p == NULL && size != 0)
	{
		lf_xmp_fail(meta, DD_NO_MEMORY, "Out of memory");
		return false;
	}
	size_t at = 0;
	for (size_t i = 0; i < xml->content_count; ++i)
	{
		const dd_string part = xml->content[i]->value;
		if (part.len != 0)
		{
			memcpy(value.p + at, part.p, part.len);
		}
		at += part.len;
	}
	child->value = lf_string_make(value.p, value.len);
	return meta->status.status == DD_OK;
}

/* An element with parseType="Resource": a struct whose property elements are walked by a frame. */
static bool parse_type_resource_property_element(rdf_walker* w, lf_xmp_node* parent, const lf_xml_node* xml, bool top)
{
	lf_xmp_meta* meta = w->meta;
	lf_xmp_node* structure = add_child_node(meta, parent, xml, rdf_empty, top);
	if (structure == NULL)
	{
		return meta->status.status == DD_OK;
	}
	structure->options |= LF_XMP_VALUE_IS_STRUCT;

	for (size_t i = 0; i < xml->attr_count; ++i)
	{
		if (dd_string_eq(xml->attrs[i]->name, (dd_string)DD_STR("xml:lang")))
		{
			if (add_qualifier_from(meta, structure, xml->attrs[i]) == NULL && meta->status.status != DD_OK)
			{
				return false;
			}
		}
	}

	rdf_frame done = {frame_parse_type_done, structure, NULL, 0, false};
	if (!rdf_push_frame(w, done))
	{
		return false;
	}
	rdf_frame children = {frame_property_list, structure, xml, 0, false};
	return rdf_push_frame(w, children);
}

/* <ns:Prop1/>, <ns:Prop2 rdf:resource="URI"/>, <ns:Prop3 rdf:value="..." ns:Qual="..."/> and <ns:Prop4 ns:Field1="..."
   ns:Field2="..."/>. */
static bool empty_property_element(lf_xmp_meta* meta, lf_xmp_node* parent, const lf_xml_node* xml, bool top)
{
	bool has_property_attrs = false;
	bool has_resource_attr = false;
	bool has_node_id_attr = false;
	bool has_value_attr = false;
	const lf_xml_node* value_node = NULL;

	if (xml->content_count != 0)
	{
		return true; /* Nested content is not allowed here. */
	}

	for (size_t i = 0; i < xml->attr_count; ++i)
	{
		const lf_xml_node* attr = xml->attrs[i];

		switch (term_of(attr->name))
		{
		case term_id: break;

		case term_resource:
			if (has_node_id_attr || has_value_attr)
			{
				return true;
			}
			has_resource_attr = true;
			value_node = attr;
			break;

		case term_node_id:
			if (has_resource_attr)
			{
				return true;
			}
			has_node_id_attr = true;
			break;

		case term_other:
			if (dd_string_eq(attr->name, (dd_string)DD_STR("rdf:value")))
			{
				if (has_resource_attr)
				{
					return true;
				}
				has_value_attr = true;
				value_node = attr;
			}
			else if (!dd_string_eq(attr->name, (dd_string)DD_STR("xml:lang")))
			{
				has_property_attrs = true;
			}
			break;

		case term_rdf:
		case term_about:
		case term_parse_type:
		case term_datatype:
		case term_description:
		case term_li:
		case term_about_each:
		case term_about_each_prefix:
		case term_bag_id: return true; /* An unrecognized attribute. */
		}
	}

	lf_xmp_node* child = add_child_node(meta, parent, xml, rdf_empty, top);
	if (child == NULL)
	{
		return meta->status.status == DD_OK;
	}
	bool child_is_struct = false;

	if (has_value_attr || has_resource_attr)
	{
		dd_string value = rdf_empty;
		if (!rdf_copy(meta, value_node->value, &value))
		{
			return false;
		}
		child->value = value;
		if (!has_value_attr)
		{
			child->options |= LF_XMP_VALUE_IS_URI;
		}
	}
	else if (has_property_attrs)
	{
		child->options |= LF_XMP_VALUE_IS_STRUCT;
		child_is_struct = true;
	}

	for (size_t i = 0; i < xml->attr_count; ++i)
	{
		const lf_xml_node* attr = xml->attrs[i];
		if (attr == value_node)
		{
			continue;
		}

		switch (term_of(attr->name))
		{
		case term_id:
		case term_node_id: break;

		case term_resource:
			if (add_qualifier_from(meta, child, attr) == NULL && meta->status.status != DD_OK)
			{
				return false;
			}
			break;

		case term_other:
			if (!child_is_struct || dd_string_eq(attr->name, (dd_string)DD_STR("xml:lang")))
			{
				if (add_qualifier_from(meta, child, attr) == NULL && meta->status.status != DD_OK)
				{
					return false;
				}
			}
			else
			{
				(void)add_child_node(meta, child, attr, attr->value, false);
			}
			break;

		case term_rdf:
		case term_about:
		case term_parse_type:
		case term_datatype:
		case term_description:
		case term_li:
		case term_about_each:
		case term_about_each_prefix:
		case term_bag_id: break;
		}
	}

	return meta->status.status == DD_OK;
}

/* One property element under parent: what it is decides its form, and a resource or a parseType="Resource" property
   walks its children through frames. */
static bool property_element(rdf_walker* w, lf_xmp_node* parent, const lf_xml_node* xml, bool top)
{
	lf_xmp_meta* meta = w->meta;

	if (!is_property_element_name(term_of(xml->name)))
	{
		return true;
	}

	if (xml->attr_count > 3)
	{
		/* Only an empty property element can have more than three attributes. */
		return empty_property_element(meta, parent, xml, top);
	}

	const lf_xml_node* deciding = NULL;

	for (size_t i = 0; i < xml->attr_count; ++i)
	{
		const lf_xml_node* attr = xml->attrs[i];
		if (!dd_string_eq(attr->name, (dd_string)DD_STR("xml:lang")) &&
		    !dd_string_eq(attr->name, (dd_string)DD_STR("rdf:ID")))
		{
			deciding = attr;
			break;
		}
	}

	if (deciding != NULL)
	{
		if (dd_string_eq(deciding->name, (dd_string)DD_STR("rdf:datatype")))
		{
			return literal_property_element(meta, parent, xml, top);
		}
		if (!dd_string_eq(deciding->name, (dd_string)DD_STR("rdf:parseType")))
		{
			return empty_property_element(meta, parent, xml, top);
		}
		if (dd_string_eq(deciding->value, (dd_string)DD_STR("Resource")))
		{
			return parse_type_resource_property_element(w, parent, xml, top);
		}

		/* parseType Literal, Collection and anything else are not XMP. */
		return true;
	}

	if (xml->content_count == 0)
	{
		return empty_property_element(meta, parent, xml, top);
	}

	if (all_content_is_text(xml))
	{
		return literal_property_element(meta, parent, xml, top);
	}

	return resource_property_element(w, parent, xml, top);
}

/* The element's children, in order: each property element walked, and each node element at the top. The walk works
   through frames. */
static void rdf_walk(rdf_walker* w, const lf_xml_node* rdf)
{
	lf_xmp_meta* meta = w->meta;
	rdf_frame top = {frame_node_list, meta->tree, rdf, 0, true};
	if (!rdf_push_frame(w, top))
	{
		return;
	}

	while (w->depth != 0 && meta->status.status == DD_OK)
	{
		rdf_frame* f = &w->frames[w->depth - 1];

		switch (f->kind)
		{
		case frame_node_list:
		{
			size_t i = f->next;
			while (i < f->xml->content_count &&
			       (f->xml->content[i]->kind == LF_XML_TEXT && lf_xml_node_is_whitespace(f->xml->content[i])))
			{
				++i;
			}
			if (i >= f->xml->content_count)
			{
				--w->depth;
				break;
			}
			f->next = i + 1;
			const lf_xml_node* child = f->xml->content[i];
			lf_xmp_node* tree_parent = f->parent;
			(void)node_element(w, tree_parent, child, true);
			break;
		}

		case frame_property_list:
		{
			size_t i = f->next;
			while (i < f->xml->content_count && f->xml->content[i]->kind != LF_XML_ELEMENT)
			{
				++i;
			}
			if (i >= f->xml->content_count)
			{
				--w->depth;
				break;
			}
			f->next = i + 1;
			const lf_xml_node* child = f->xml->content[i];
			lf_xmp_node* parent_node = f->parent;
			const bool child_top = f->top;
			(void)property_element(w, parent_node, child, child_top);
			break;
		}

		case frame_resource_done:
		{
			lf_xmp_node* compound = f->parent;
			--w->depth;
			if (compound->options & LF_XMP_HAS_VALUE_ELEMENT)
			{
				(void)fixup_qualified_node(meta, compound);
			}
			else if (compound->options & LF_XMP_ARRAY_IS_ALTERNATE)
			{
				lf_detect_alt_text(meta, compound);
			}
			break;
		}

		case frame_parse_type_done:
		{
			lf_xmp_node* structure = f->parent;
			--w->depth;
			if (structure->options & LF_XMP_HAS_VALUE_ELEMENT)
			{
				(void)fixup_qualified_node(meta, structure);
			}
			break;
		}
		}
	}
}

/* ---- Dates: the toolkit's ISO 8601 reader and its one output form.
   ---------------------------------------------------- */

static bool gather_int(dd_string s, size_t* pos, int32_t* value)
{
	const size_t start = *pos;
	int64_t v = 0;

	while (*pos < s.len && s.p[*pos] >= '0' && s.p[*pos] <= '9')
	{
		v = v * 10 + (s.p[*pos] - '0');
		if (v > 0x7FFFFFFF)
		{
			return false;
		}
		++*pos;
	}

	*value = (int32_t)v;
	return *pos != start;
}

/* The character at i, or a NUL past the end, as the toolkit's reader sees it. */
static uint8_t date_at(dd_string s, size_t i)
{
	return i < s.len ? s.p[i] : 0;
}

static int32_t min_int(int32_t a, int32_t b)
{
	return a < b ? a : b;
}

/* The toolkit's ISO 8601 reader, including its silent clamping of out-of-range parts. */
static bool convert_to_date(dd_string s, date_time* d)
{
	if (s.len == 0)
	{
		return false;
	}
	*d = (date_time){0};
	size_t pos = 0;
	int32_t temp = 0;

	const bool time_only = s.p[0] == 'T' || (s.len >= 2 && s.p[1] == ':') || (s.len >= 3 && s.p[2] == ':');

	if (!time_only)
	{
		if (s.p[0] == '-')
		{
			pos = 1;
		}
		if (!gather_int(s, &pos, &temp))
		{
			return false;
		}
		if (date_at(s, pos) != 0 && date_at(s, pos) != '-')
		{
			return false;
		}
		d->year = s.p[0] == '-' ? -temp : temp;
		if (date_at(s, pos) == 0)
		{
			return true;
		}

		++pos;
		if (!gather_int(s, &pos, &temp))
		{
			return false;
		}
		if (date_at(s, pos) != 0 && date_at(s, pos) != '-')
		{
			return false;
		}
		if (d->year != 0 && temp < 1)
		{
			temp = 1;
		}
		if (temp > 12)
		{
			temp = 12;
		}
		d->month = temp;
		if (date_at(s, pos) == 0)
		{
			return true;
		}

		++pos;
		if (!gather_int(s, &pos, &temp))
		{
			return false;
		}
		if (date_at(s, pos) != 0 && date_at(s, pos) != 'T')
		{
			return false;
		}
		if (temp > 31)
		{
			temp = 31;
		}
		d->day = temp;
		if (date_at(s, pos) == 0)
		{
			return true;
		}

		if (d->year != 0 || d->month != 0 || d->day != 0)
		{
			if (d->month < 1)
			{
				d->month = 1;
			}
			if (d->day < 1)
			{
				d->day = 1;
			}
		}
	}

	if (date_at(s, pos) == 'T')
	{
		++pos;
	}
	else if (!time_only)
	{
		return false;
	}

	d->has_time = true;

	if (!gather_int(s, &pos, &temp) || date_at(s, pos) != ':')
	{
		return false;
	}
	d->hour = min_int(temp, 23);

	++pos;
	if (!gather_int(s, &pos, &temp))
	{
		return false;
	}
	if (date_at(s, pos) != ':' && date_at(s, pos) != 'Z' && date_at(s, pos) != '+' && date_at(s, pos) != '-' &&
	    date_at(s, pos) != 0)
	{
		return false;
	}
	d->minute = min_int(temp, 59);

	if (date_at(s, pos) == ':')
	{
		++pos;
		if (!gather_int(s, &pos, &temp))
		{
			return false;
		}
		if (date_at(s, pos) != '.' && date_at(s, pos) != 'Z' && date_at(s, pos) != '+' && date_at(s, pos) != '-' &&
		    date_at(s, pos) != 0)
		{
			return false;
		}
		d->second = min_int(temp, 59);

		if (date_at(s, pos) == '.')
		{
			++pos;
			const size_t digits_start = pos;
			if (!gather_int(s, &pos, &temp))
			{
				return false;
			}
			if (date_at(s, pos) != 'Z' && date_at(s, pos) != '+' && date_at(s, pos) != '-' && date_at(s, pos) != 0)
			{
				return false;
			}
			size_t digits = pos - digits_start;
			for (; digits > 9; --digits)
			{
				temp /= 10;
			}
			for (; digits < 9; ++digits)
			{
				temp *= 10;
			}
			if (temp >= 1000000000)
			{
				return false;
			}
			d->nanosecond = temp;
		}
	}

	if (date_at(s, pos) == 0)
	{
		return true;
	}

	d->has_time_zone = true;

	if (date_at(s, pos) == 'Z')
	{
		++pos;
	}
	else
	{
		if (date_at(s, pos) == '+')
		{
			d->tz_sign = 1;
		}
		else if (date_at(s, pos) == '-')
		{
			d->tz_sign = -1;
		}
		else
		{
			return false;
		}

		++pos;
		if (!gather_int(s, &pos, &temp) || date_at(s, pos) != ':' || temp > 23)
		{
			return false;
		}
		d->tz_hour = temp;
		++pos;
		if (!gather_int(s, &pos, &temp) || temp > 59)
		{
			return false;
		}
		d->tz_minute = temp;
	}

	return date_at(s, pos) == 0;
}

/* Formats a full date and time, which is the only form the GPS touch-up produces. Writes into buffer, which holds at
   least 64 bytes; returns the length written. */
static size_t format_date_time(const date_time* d, char* buffer, size_t cap)
{
	int n;

	if (d->nanosecond == 0)
	{
		n = snprintf(buffer, cap, "%.4" PRId32 "-%02" PRId32 "-%02" PRId32 "T%02" PRId32 ":%02" PRId32 ":%02" PRId32,
		             d->year, d->month, d->day, d->hour, d->minute, d->second);
	}
	else
	{
		n = snprintf(buffer, cap,
		             "%.4" PRId32 "-%02" PRId32 "-%02" PRId32 "T%02" PRId32 ":%02" PRId32 ":%02" PRId32 ".%09" PRId32,
		             d->year, d->month, d->day, d->hour, d->minute, d->second, d->nanosecond);
	}

	size_t length = n > 0 ? (size_t)n : 0;

	/* The fraction's trailing zeros go. A nonzero nanosecond keeps a digit that is not zero, so the loop ends inside
	   the fraction. */
	if (d->nanosecond != 0)
	{
		while (buffer[length - 1] == '0')
		{
			buffer[--length] = 0;
		}
	}

	if (d->has_time_zone)
	{
		if (d->tz_sign == 0)
		{
			buffer[length++] = 'Z';
		}
		else
		{
			n = snprintf(buffer + length, cap - length, "%c%02" PRId32 ":%02" PRId32, d->tz_sign < 0 ? '-' : '+',
			             d->tz_hour, d->tz_minute);
			if (n > 0)
			{
				length += (size_t)n;
			}
		}
	}

	return length;
}

/* Some writers store exif:GPSTimeStamp as a time only. The date comes from the capture date. */
static void fix_gps_time_stamp(lf_xmp_meta* meta, lf_xmp_node* exif_schema, lf_xmp_node* gps)
{
	date_time stamp;
	if (!convert_to_date(gps->value, &stamp))
	{
		return;
	}
	if (stamp.year != 0 || stamp.month != 0 || stamp.day != 0)
	{
		return;
	}

	lf_xmp_node* other = NULL;
	for (size_t i = 0; i < exif_schema->child_count; ++i)
	{
		if (dd_string_eq(exif_schema->children[i]->name, (dd_string)DD_STR("exif:DateTimeOriginal")))
		{
			other = exif_schema->children[i];
		}
	}

	if (other == NULL)
	{
		for (size_t i = 0; i < exif_schema->child_count; ++i)
		{
			if (dd_string_eq(exif_schema->children[i]->name, (dd_string)DD_STR("exif:DateTimeDigitized")))
			{
				other = exif_schema->children[i];
			}
		}
	}

	if (other == NULL)
	{
		return;
	}

	date_time other_date;
	if (!convert_to_date(other->value, &other_date))
	{
		return;
	}

	stamp.year = other_date.year;
	stamp.month = other_date.month;
	stamp.day = other_date.day;

	/* The toolkit fixes up an out-of-range month or day before formatting. */
	if (stamp.month == 0)
	{
		stamp.month = 1;
	}
	if (stamp.day == 0)
	{
		stamp.day = 1;
	}

	char buffer[96];
	const size_t length = format_date_time(&stamp, buffer, sizeof buffer);
	dd_string value = rdf_empty;
	if (!rdf_copy(meta, lf_string_make((const uint8_t*)buffer, length), &value))
	{
		return;
	}
	gps->value = value;
}

/* ---- Normalization
   ------------------------------------------------------------------------------------------------- */

/* Dublin Core arrays written as simple values become arrays. */
static void normalize_dc_arrays(lf_xmp_meta* meta, lf_xmp_node* tree)
{
	lf_xmp_node* dc = lf_find_schema(meta, LF_XMP_NS_DC, false);
	if (dc == NULL)
	{
		return;
	}

	for (size_t i = 0; i < dc->child_count; ++i)
	{
		lf_xmp_node* prop = dc->children[i];
		if (!lf_xmp_is_simple(prop->options))
		{
			continue;
		}

		uint32_t form = 0;
		const dd_string name = prop->name;

		if (dd_string_eq(name, (dd_string)DD_STR("dc:creator")) || dd_string_eq(name, (dd_string)DD_STR("dc:date")))
		{
			form = LF_XMP_ARRAY_IS_ORDERED;
		}
		else if (dd_string_eq(name, (dd_string)DD_STR("dc:description")) ||
		         dd_string_eq(name, (dd_string)DD_STR("dc:rights")) ||
		         dd_string_eq(name, (dd_string)DD_STR("dc:title")))
		{
			form = LF_XMP_ARRAY_IS_ALT_TEXT;
		}
		else if (dd_string_eq(name, (dd_string)DD_STR("dc:contributor")) ||
		         dd_string_eq(name, (dd_string)DD_STR("dc:language")) ||
		         dd_string_eq(name, (dd_string)DD_STR("dc:publisher")) ||
		         dd_string_eq(name, (dd_string)DD_STR("dc:relation")) ||
		         dd_string_eq(name, (dd_string)DD_STR("dc:subject")) ||
		         dd_string_eq(name, (dd_string)DD_STR("dc:type")))
		{
			form = LF_XMP_VALUE_IS_ARRAY;
		}

		if (form == 0)
		{
			continue;
		}

		if (!lf_verify_set_options(meta, form, false, &form))
		{
			return;
		}
		lf_xmp_node* array = lf_new_node(meta, dc, name, rdf_empty, form);
		if (array == NULL)
		{
			return;
		}

		/* An empty value becomes an empty array, not an array holding an empty item. */
		if (prop->value.len != 0)
		{
			lf_xmp_node* item = prop;
			item->parent = array;
			item->name = LF_XMP_ARRAY_ITEM_NAME;

			if (lf_xmp_is_alt_text(form) && !(item->options & LF_XMP_HAS_LANG))
			{
				lf_xmp_node* lang = new_qualifier(meta, item, (dd_string)DD_STR("xml:lang"),
				                                  (dd_string)DD_STR("x-default"));
				if (lang == NULL)
				{
					return;
				}
				if (!rdf_push_qualifier(meta, item, lang, 0))
				{
					return;
				}
				item->options |= LF_XMP_HAS_QUALIFIERS | LF_XMP_HAS_LANG;
			}

			if (!rdf_push_child(meta, array, item, array->child_count))
			{
				return;
			}
		}

		dc->children[i] = array;
	}
	(void)tree;
}

/* Moves an alias written in an array property's place into the array, as its first item. Returns false, with the status
   set, when the toolkit would throw. */
static bool transplant_array_item_alias(lf_xmp_meta* meta, lf_xmp_node* old_schema, size_t index,
                                        lf_xmp_node* new_parent)
{
	lf_xmp_node* child = old_schema->children[index];
	lf_list_erase(old_schema->children, &old_schema->child_count, index);

	if (lf_xmp_is_alt_text(new_parent->options))
	{
		if (child->options & LF_XMP_HAS_LANG)
		{
			lf_xmp_fail(meta, DD_MALFORMED, "Alias to x-default already has a language qualifier");
			return false;
		}

		child->options |= LF_XMP_HAS_QUALIFIERS | LF_XMP_HAS_LANG;
		lf_xmp_node* lang = new_qualifier(meta, child, (dd_string)DD_STR("xml:lang"), (dd_string)DD_STR("x-default"));
		if (lang == NULL)
		{
			return false;
		}
		if (!rdf_push_qualifier(meta, child, lang, 0))
		{
			return false;
		}
	}

	child->name = LF_XMP_ARRAY_ITEM_NAME;
	child->parent = new_parent;
	return rdf_push_child(meta, new_parent, child, 0);
}

/* An alias written explicitly moves to its actual property, unless the actual already exists, in which case the alias
   is dropped. */
static bool move_explicit_aliases(lf_xmp_meta* meta, lf_xmp_node* tree)
{
	tree->options &= ~(uint32_t)LF_XMP_HAS_ALIASES;

	size_t schema_index = 0;

	while (schema_index < tree->child_count)
	{
		lf_xmp_node* schema = tree->children[schema_index];
		size_t prop_index = 0;

		while (prop_index < schema->child_count)
		{
			lf_xmp_node* prop = schema->children[prop_index];

			if (!(prop->options & LF_XMP_IS_ALIAS))
			{
				++prop_index;
				continue;
			}

			prop->options &= ~(uint32_t)LF_XMP_IS_ALIAS;

			lf_alias_path alias;
			if (!lf_find_alias(prop->name, &alias))
			{
				lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Unknown alias");
				return false;
			}
			const lf_expanded_path* base = &alias.path;
			const uint32_t array_options = base->steps[1].options & LF_XMP_ARRAY_FORM_MASK;

			lf_xmp_node* base_schema = lf_find_schema(meta, base->steps[0].step, true);
			if (base_schema == NULL)
			{
				return false;
			}
			base_schema->options &= ~(uint32_t)LF_XMP_NEW_IMPLICIT_NODE;

			lf_xmp_node* base_node = NULL;
			for (size_t c = 0; c < base_schema->child_count; ++c)
			{
				if (dd_string_eq(base_schema->children[c]->name, base->steps[1].step))
				{
					base_node = base_schema->children[c];
					break;
				}
			}

			if (base_node == NULL)
			{
				if (base->count == 2)
				{
					lf_xmp_node* moved = schema->children[prop_index];
					lf_list_erase(schema->children, &schema->child_count, prop_index);
					moved->name = base->steps[1].step;
					moved->parent = base_schema;
					if (!rdf_push_child(meta, base_schema, moved, base_schema->child_count))
					{
						return false;
					}
				}
				else
				{
					lf_xmp_node* created = lf_new_node(meta, base_schema, base->steps[1].step, rdf_empty,
					                                   array_options);
					if (created == NULL)
					{
						return false;
					}
					if (!rdf_push_child(meta, base_schema, created, base_schema->child_count))
					{
						return false;
					}
					if (!transplant_array_item_alias(meta, schema, prop_index, created))
					{
						return false;
					}
				}
			}
			else if (base->count == 2)
			{
				lf_list_erase(schema->children, &schema->child_count, prop_index);
			}
			else
			{
				lf_xmp_node* item = NULL;

				if (array_options & LF_XMP_ARRAY_IS_ALT_TEXT)
				{
					const int32_t index = lf_lookup_lang_item(base_node, (dd_string)DD_STR("x-default"));
					if (index == -2)
					{
						lf_xmp_fail(meta, DD_INVALID_ARGUMENT, "Language item must be used on array");
						return false;
					}
					if (index != -1)
					{
						item = base_node->children[(size_t)index];
					}
				}
				else if (base_node->child_count != 0)
				{
					item = base_node->children[0];
				}

				if (item == NULL)
				{
					if (!transplant_array_item_alias(meta, schema, prop_index, base_node))
					{
						return false;
					}
				}
				else
				{
					lf_list_erase(schema->children, &schema->child_count, prop_index);
				}
			}
		}

		if (schema->child_count != 0)
		{
			++schema_index;
		}
		else
		{
			lf_list_erase(tree->children, &tree->child_count, schema_index);
		}
	}

	return true;
}

/* The copyright migration, as the toolkit's touch-up makes it. */
static bool migrate_audio_copyright_body(lf_xmp_meta* meta, lf_xmp_node* dm_copyright);

/* Early WAV support put a legacy copyright in xmpDM:copyright. It belongs in dc:rights['x-default'], after a double
   linefeed. A malformed dc:rights must not stop the other touch-ups, so a fault here is swallowed, as the toolkit
   swallowed it: the packet's status is left as it was, and the rest of the touch-ups go on. A refused allocation is not
   swallowed: it leaves the tree's arena failed, and the parse reports it. */
static void migrate_audio_copyright(lf_xmp_meta* meta, lf_xmp_node* dm_copyright)
{
	const dd_error saved = meta->status;
	(void)migrate_audio_copyright_body(meta, dm_copyright);
	meta->status = saved;
}

static bool migrate_audio_copyright_body(lf_xmp_meta* meta, lf_xmp_node* dm_copyright)
{
	const dd_string double_lf = DD_STR("\n\n");
	dd_string dm_value = rdf_empty;
	if (!rdf_copy(meta, dm_copyright->value, &dm_value))
	{
		return false;
	}

	lf_xmp_node* dc = lf_find_schema(meta, LF_XMP_NS_DC, true);
	if (dc == NULL)
	{
		return false;
	}

	lf_xmp_node* rights = NULL;
	for (size_t i = 0; i < dc->child_count; ++i)
	{
		if (dd_string_eq(dc->children[i]->name, (dd_string)DD_STR("dc:rights")))
		{
			rights = dc->children[i];
		}
	}

	if (rights == NULL || rights->child_count == 0)
	{
		/* dm_value with the double line feed in front of it. Each slice below is at least the line feeds long, so a
		   null is a refusal. */
		const dd_slice_u8 with_break = dd_arena_bytes(&meta->storage, double_lf.len + dm_value.len);
		if (with_break.p == NULL)
		{
			return false;
		}
		memcpy(with_break.p, double_lf.p, double_lf.len);
		if (dm_value.len != 0)
		{
			memcpy(with_break.p + double_lf.len, dm_value.p, dm_value.len);
		}

		/* The toolkit puts the line feeds in front of xmpDM:copyright's own value before it sets dc:rights. Where
		   dc:rights is no alt-text array, that throws, and xmpDM:copyright is kept, line feeds and all. */
		dm_copyright->value = lf_string_make(with_break.p, with_break.len);
		const dd_error saved = meta->status;
		const bool set = lf_toolkit_set_localized_text(meta, LF_XMP_NS_DC, (dd_string)DD_STR("rights"), rdf_empty,
		                                               (dd_string)DD_STR("x-default"),
		                                               lf_string_make(with_break.p, with_break.len));
		meta->status = saved;
		if (!set)
		{
			return false;
		}
	}
	else
	{
		const int32_t found = lf_lookup_lang_item(rights, (dd_string)DD_STR("x-default"));
		if (found == -2)
		{
			return false; /* Language item must be used on array: a throw, swallowed. */
		}
		int32_t index = found;

		if (index < 0)
		{
			const dd_string first = rights->children[0]->value;
			dd_string first_copy = rdf_empty;
			if (!rdf_copy(meta, first, &first_copy))
			{
				return false;
			}
			const dd_error saved = meta->status;
			(void)lf_toolkit_set_localized_text(meta, LF_XMP_NS_DC, (dd_string)DD_STR("rights"), rdf_empty,
			                                    (dd_string)DD_STR("x-default"), first_copy);
			meta->status = saved;
			index = lf_lookup_lang_item(rights, (dd_string)DD_STR("x-default"));
			if (index < 0)
			{
				return false; /* The toolkit indexed past the array here: no default to fix, so the touch-up stops. */
			}
		}

		lf_xmp_node* item = rights->children[(size_t)index];
		const dd_string default_value = item->value;

		size_t lf = find_substring_rdf(default_value, double_lf);
		if (lf == RDF_NPOS)
		{
			if (!dd_string_eq(dm_value, default_value))
			{
				/* The default value, then the double line feed, then the copyright. */
				const dd_slice_u8 joined = dd_arena_bytes(&meta->storage,
				                                          default_value.len + double_lf.len + dm_value.len);
				if (joined.p == NULL)
				{
					return false;
				}
				memcpy(joined.p, default_value.p, default_value.len);
				memcpy(joined.p + default_value.len, double_lf.p, double_lf.len);
				if (dm_value.len != 0)
				{
					memcpy(joined.p + default_value.len + double_lf.len, dm_value.p, dm_value.len);
				}
				item->value = lf_string_make(joined.p, joined.len);
			}
		}
		else if (!dd_string_eq(lf_string_sub(default_value, lf + 2, default_value.len - lf - 2), dm_value))
		{
			/* Everything after the double line feed is replaced by the copyright. */
			const size_t kept = lf + 2;
			const dd_slice_u8 replaced = dd_arena_bytes(&meta->storage, kept + dm_value.len);
			if (replaced.p == NULL)
			{
				return false;
			}
			memcpy(replaced.p, default_value.p, kept);
			if (dm_value.len != 0)
			{
				memcpy(replaced.p + kept, dm_value.p, dm_value.len);
			}
			item->value = lf_string_make(replaced.p, replaced.len);
		}
	}

	const dd_error saved = meta->status;
	(void)lf_toolkit_delete_property(meta, LF_XMP_NS_DM, (dd_string)DD_STR("copyright"));
	meta->status = saved;
	return true;
}

/* Each item of an alt-text array must be simple and have a language. */
static void repair_alt_text(lf_xmp_meta* meta, lf_xmp_node* tree, dd_string schema_uri, dd_string array_name)
{
	lf_xmp_node* schema = lf_find_schema(meta, schema_uri, false);
	if (schema == NULL)
	{
		return;
	}

	lf_xmp_node* array = NULL;
	for (size_t i = 0; i < schema->child_count; ++i)
	{
		if (dd_string_eq(schema->children[i]->name, array_name))
		{
			array = schema->children[i];
		}
	}

	(void)tree;
	if (array == NULL || lf_xmp_is_alt_text(array->options))
	{
		return;
	}
	if (!lf_xmp_is_array(array->options))
	{
		return;
	}

	array->options |= LF_XMP_ARRAY_IS_ORDERED | LF_XMP_ARRAY_IS_ALTERNATE | LF_XMP_ARRAY_IS_ALT_TEXT;

	for (size_t k = array->child_count; k-- > 0;)
	{
		lf_xmp_node* child = array->children[k];

		if (!lf_xmp_is_simple(child->options))
		{
			lf_list_erase(array->children, &array->child_count, k);
		}
		else if (!(child->options & LF_XMP_HAS_LANG))
		{
			if (child->value.len == 0)
			{
				lf_list_erase(array->children, &array->child_count, k);
			}
			else
			{
				lf_xmp_node* repair = new_qualifier(meta, child, (dd_string)DD_STR("xml:lang"),
				                                    (dd_string)DD_STR("x-repair"));
				if (repair == NULL)
				{
					return;
				}
				if (!rdf_push_qualifier(meta, child, repair, 0))
				{
					return;
				}
				child->options |= LF_XMP_HAS_QUALIFIERS | LF_XMP_HAS_LANG;
			}
		}
	}
}

/* Whether a name is a UUID, as an old instance ID in rdf:about is written. */
static bool looks_like_uuid(dd_string name)
{
	if (name.len >= 5 && memcmp(name.p, "uuid:", 5) == 0)
	{
		return true;
	}
	if (name.len != 36)
	{
		return false;
	}

	for (size_t i = 0; i < 36; ++i)
	{
		const uint8_t c = name.p[i];
		if (c == '-')
		{
			if (i == 8 || i == 13 || i == 18 || i == 23)
			{
				continue;
			}
			return false;
		}
		if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z'))
		{
			continue;
		}
		return false;
	}

	return true;
}

static void touch_up_data_model(lf_xmp_meta* meta)
{
	lf_xmp_node* tree = meta->tree;

	lf_xmp_node* exif = lf_find_schema(meta, LF_XMP_NS_EXIF, false);
	if (exif != NULL)
	{
		lf_xmp_node* gps = NULL;
		lf_xmp_node* comment = NULL;

		for (size_t i = 0; i < exif->child_count; ++i)
		{
			lf_xmp_node* c = exif->children[i];
			if (dd_string_eq(c->name, (dd_string)DD_STR("exif:GPSTimeStamp")))
			{
				gps = c;
			}
			else if (dd_string_eq(c->name, (dd_string)DD_STR("exif:UserComment")))
			{
				comment = c;
			}
		}

		if (gps != NULL)
		{
			fix_gps_time_stamp(meta, exif, gps);
		}

		/* A simple exif:UserComment becomes the x-default item of an alt-text array. */
		if (comment != NULL && lf_xmp_is_simple(comment->options))
		{
			lf_xmp_node* item = lf_new_node(meta, comment, LF_XMP_ARRAY_ITEM_NAME, comment->value, comment->options);
			if (item == NULL)
			{
				return;
			}
			/* The item takes the comment's qualifiers, which the comment then does not have. */
			item->qualifiers = comment->qualifiers;
			item->qualifier_count = comment->qualifier_count;
			item->qualifier_cap = comment->qualifier_cap;
			comment->qualifiers = NULL;
			comment->qualifier_count = 0;
			comment->qualifier_cap = 0;
			for (size_t q = 0; q < item->qualifier_count; ++q)
			{
				item->qualifiers[q]->parent = item;
			}

			if (!(item->options & LF_XMP_HAS_LANG))
			{
				lf_xmp_node* lang = new_qualifier(meta, item, (dd_string)DD_STR("xml:lang"),
				                                  (dd_string)DD_STR("x-default"));
				if (lang == NULL)
				{
					return;
				}
				if (!rdf_push_qualifier(meta, item, lang, 0))
				{
					return;
				}
				item->options |= LF_XMP_HAS_QUALIFIERS | LF_XMP_HAS_LANG;
			}

			comment->value = rdf_empty;
			comment->options = LF_XMP_ARRAY_FORM_MASK;
			if (!rdf_push_child(meta, comment, item, comment->child_count))
			{
				return;
			}
		}
	}

	lf_xmp_node* dm = lf_find_schema(meta, LF_XMP_NS_DM, false);
	if (dm != NULL)
	{
		lf_xmp_node* copyright = NULL;
		for (size_t i = 0; i < dm->child_count; ++i)
		{
			if (dd_string_eq(dm->children[i]->name, (dd_string)DD_STR("xmpDM:copyright")))
			{
				copyright = dm->children[i];
			}
		}

		if (copyright != NULL)
		{
			migrate_audio_copyright(meta, copyright);
		}
	}

	lf_xmp_node* dc = lf_find_schema(meta, LF_XMP_NS_DC, false);
	if (dc != NULL)
	{
		for (size_t i = 0; i < dc->child_count; ++i)
		{
			lf_xmp_node* c = dc->children[i];
			if (dd_string_eq(c->name, (dd_string)DD_STR("dc:subject")))
			{
				c->options &= ~(uint32_t)(LF_XMP_ARRAY_IS_ORDERED | LF_XMP_ARRAY_IS_ALTERNATE |
				                          LF_XMP_ARRAY_IS_ALT_TEXT);
			}
		}
	}

	repair_alt_text(meta, tree, LF_XMP_NS_DC, (dd_string)DD_STR("dc:description"));
	repair_alt_text(meta, tree, LF_XMP_NS_DC, (dd_string)DD_STR("dc:rights"));
	repair_alt_text(meta, tree, LF_XMP_NS_DC, (dd_string)DD_STR("dc:title"));
	repair_alt_text(meta, tree, LF_XMP_NS_XMP_RIGHTS, (dd_string)DD_STR("xmpRights:UsageTerms"));
	repair_alt_text(meta, tree, LF_XMP_NS_EXIF, (dd_string)DD_STR("exif:UserComment"));

	/* An old instance ID in rdf:about moves to xmpMM:InstanceID. */
	if (tree->name.len != 0 && looks_like_uuid(tree->name))
	{
		lf_expanded_path path;
		if (!lf_expand_path(meta, LF_XMP_NS_XMP_MM, (dd_string)DD_STR("InstanceID"), &path))
		{
			return;
		}
		lf_xmp_node* id = lf_find_node(meta, &path, true, 0);
		if (id == NULL)
		{
			return;
		}
		id->options = 0;
		id->value = tree->name;
		rdf_remove_children(id);
		rdf_remove_qualifiers(id);
		tree->name = rdf_empty;
	}
}

/* ---- Entry points ------------------------------------------------------------------------------------------------ */

void lf_process_rdf(lf_xmp_meta* meta, lf_xmp_node* tree, const lf_xml_node* rdf)
{
	LF_CHECK(tree == meta->tree);
	rdf_walker walker;
	walker.meta = meta;
	walker.depth = 0;
	rdf_walk(&walker, rdf);
}

void lf_normalize_parsed(lf_xmp_meta* meta)
{
	lf_xmp_node* tree = meta->tree;

	normalize_dc_arrays(meta, tree);
	if (meta->status.status != DD_OK)
	{
		return;
	}
	if (tree->options & LF_XMP_HAS_ALIASES)
	{
		if (!move_explicit_aliases(meta, tree))
		{
			return;
		}
	}
	touch_up_data_model(meta);
	if (meta->status.status != DD_OK)
	{
		return;
	}

	size_t kept = 0;
	for (size_t i = 0; i < tree->child_count; ++i)
	{
		if (tree->children[i]->child_count != 0)
		{
			tree->children[kept++] = tree->children[i];
		}
	}
	tree->child_count = kept;
}
