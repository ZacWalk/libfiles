// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Internal types of the XMP implementation: the XMP node tree, the XML tree the parser builds, the namespace
// and alias tables, and expanded paths. Not part of the public API. A packet's nodes and strings live in the packet's
// own arena, grown through the allocator it was made with, which lf_xmp_meta_destroy frees whole; its namespaces in a
// second arena, which a parse or a clear keeps. Where the toolkit would throw, these functions return false and keep
// the reason in the packet's status, as xmp.h says.

#ifndef LF_XMP_INTERNAL_H
#define LF_XMP_INTERNAL_H

#include "lf_base.h"
#include "libfiles/result.h"
#include "libfiles/xmp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Options used only while building or searching the tree, never reported. */
enum
{
	LF_XMP_NEW_IMPLICIT_NODE = 0x00008000,
	LF_XMP_HAS_VALUE_ELEMENT = 0x10000000
};

/* The name of every array item node, as in the toolkit. */
static const dd_string LF_XMP_ARRAY_ITEM_NAME = DD_STR("[]");

/* A node of the packet's tree. A schema node's name is its namespace URI and its value its prefix. Properties and
   fields are named "prefix:local", array items "[]". Children and qualifiers are arrays of node pointers, which live in
   the packet's arena. */
typedef struct lf_xmp_node lf_xmp_node;
struct lf_xmp_node
{
	dd_string name;
	dd_string value;
	uint32_t options;
	lf_xmp_node* parent;
	lf_xmp_node** children;
	size_t child_count;
	size_t child_cap;
	lf_xmp_node** qualifiers;
	size_t qualifier_count;
	size_t qualifier_cap;
};

/* ---- Namespaces
   ------------------------------------------------------------------------------------------------------ */

/* One entry of a namespace map: a URI and its prefix, a prefix and its URI, or a suggested prefix and the last number
   given it. */
typedef struct lf_xmp_ns_entry lf_xmp_ns_entry;
struct lf_xmp_ns_entry
{
	dd_string key;
	dd_string value;
	uint64_t hash;
	int32_t suffix;
	lf_xmp_ns_entry* next;
};

/* A chained hash map of strings, grown as it fills, in the table's arena. */
typedef struct lf_xmp_ns_map
{
	lf_xmp_ns_entry** buckets; /* null until the first entry */
	size_t mask;               /* the bucket count less one, a power of two */
	size_t count;
} lf_xmp_ns_map;

/* The namespaces a packet knows beyond the standard ones, which every packet knows from a constant table: those
   registered on it, and those met in a packet it parsed. Per suggested prefix, the last numbered one given out:
   prefixes are never removed, so every number below it is taken and the next free one is found from here, as it would
   be from 1. */
typedef struct lf_xmp_namespaces
{
	dd_arena storage;
	lf_xmp_ns_map uri_to_prefix;
	lf_xmp_ns_map prefix_to_uri;
	lf_xmp_ns_map last_suffix;
} lf_xmp_namespaces;

void lf_xmp_namespaces_init(lf_xmp_namespaces* t, const dd_allocator* alloc);
void lf_xmp_namespaces_free(lf_xmp_namespaces* t);
/* Adds every namespace src has and dst lacks to dst. False when dst's memory refuses. */
bool lf_xmp_namespaces_copy(lf_xmp_namespaces* dst, const lf_xmp_namespaces* src);

/* The packet itself, opaque in xmp.h: the allocator it was made with, its arena (the nodes and strings), its
   namespaces, its tree, and the first failure since it was made. */
struct lf_xmp_meta
{
	const dd_allocator* alloc;
	dd_arena storage;
	lf_xmp_namespaces names;
	lf_xmp_node* tree;
	dd_error status;
	dd_string about;
};

/* A packet made in scratch, for a call that parses one and reads it back: its memory comes from scratch through an
   allocator kept in scratch, so it needs no destroy and is gone when scratch is restored past it. Null when scratch
   refuses. */
lf_xmp_meta* lf_xmp_meta_in_scratch(dd_arena* scratch);

/* ---- XML
   ------------------------------------------------------------------------------------------------------------ */

typedef enum lf_xml_kind
{
	LF_XML_ELEMENT,
	LF_XML_ATTRIBUTE,
	LF_XML_TEXT,
	LF_XML_PROCESSING_INSTRUCTION,
} lf_xml_kind;

typedef struct lf_xml_node lf_xml_node;
struct lf_xml_node
{
	uint32_t kind;
	/* The namespace URI; empty when the name has none. */
	dd_string ns;
	/* "prefix:local" with the registered prefix, or a bare name. */
	dd_string name;
	/* Attribute value, character data, or processing instruction data. */
	dd_string value;
	lf_xml_node* parent;
	lf_xml_node** attrs;
	size_t attr_count;
	lf_xml_node** content;
	size_t content_count;
};

typedef struct lf_xml_document
{
	/* An unnamed element holding the document's top-level content. */
	lf_xml_node root;
	const lf_xml_node* last_rdf;
	size_t rdf_count;
} lf_xml_document;

/* Builds the XML tree for an XMP packet, in arena, with names resolved against the packet's namespaces and the
   namespaces the text declares registered in them. Like the toolkit's Expat adapter, it stops at the first fault and
   keeps everything built before it, so it never fails - except when the arena or the packet's namespace memory refuses,
   which the caller sees as their failure. */
void lf_parse_xml(lf_xmp_meta* meta, dd_string bytes, dd_arena* arena, lf_xml_document* doc);

bool lf_xml_node_is_whitespace(const lf_xml_node* node);

/* ---- Namespaces and aliases
   ----------------------------------------------------------------------------------------- */

/* The prefix a namespace URI is registered under in the packet, or the URI a prefix is; false for one the packet does
   not know. The strings live as long as the packet. */
bool lf_registry_prefix(const lf_xmp_meta* meta, dd_string uri, dd_string* prefix);
bool lf_registry_uri(const lf_xmp_meta* meta, dd_string prefix, dd_string* uri);

/* The kind of a path step, and the alias flag, held in a step's options. */
typedef enum lf_path_step_kind
{
	LF_PATH_SCHEMA = 0,
	LF_PATH_STRUCT_FIELD = 1,
	LF_PATH_QUALIFIER = 2,
	LF_PATH_ARRAY_INDEX = 3,
	LF_PATH_ARRAY_LAST = 4,
	LF_PATH_QUAL_SELECTOR = 5,
	LF_PATH_FIELD_SELECTOR = 6,
} lf_path_step_kind;

enum
{
	LF_PATH_STEP_KIND_MASK = 0x0F,
	LF_PATH_STEP_IS_ALIAS = 0x10
};

typedef struct lf_path_step
{
	dd_string step;
	/* The step kind, the alias flag, and for an alias's actual the array form. */
	uint32_t options;
} lf_path_step;

typedef struct lf_expanded_path
{
	lf_path_step* steps;
	size_t count;
} lf_expanded_path;

static inline uint32_t lf_path_step_kind_of(const lf_path_step* s)
{
	return s->options & (uint32_t)LF_PATH_STEP_KIND_MASK;
}

/* The actual path of an alias, held by the caller: its schema, its property, and for an array form the item. */
typedef struct lf_alias_path
{
	lf_path_step steps[3];
	lf_expanded_path path;
} lf_alias_path;

/* Whether a name is one of the toolkit's aliases; when it is and out is not null, out takes the actual path it names.
   Both are "prefix:local" names, and every alias names a standard namespace, so the answer is the same for every
   packet. */
bool lf_find_alias(dd_string alias_name, lf_alias_path* out);

/* The steps of a path in a schema, in arena. False when the path cannot name a property. */
bool lf_expand_path(lf_xmp_meta* meta, dd_string schema, dd_string path, lf_expanded_path* out);

/* "array[index]" for an array item, in arena. */
dd_string lf_compose_array_item_path(lf_xmp_meta* meta, dd_string schema, dd_string array, int32_t index);

/* ---- The tree
   ------------------------------------------------------------------------------------------------------- */

lf_xmp_node* lf_find_schema(lf_xmp_meta* meta, dd_string uri, bool create);
lf_xmp_node* lf_find_child(lf_xmp_meta* meta, lf_xmp_node* parent, dd_string name, bool create);
lf_xmp_node* lf_find_qualifier(lf_xmp_meta* meta, lf_xmp_node* parent, dd_string name, bool create);
int32_t lf_lookup_lang_item(const lf_xmp_node* array, dd_string lang);
lf_xmp_node* lf_find_node(lf_xmp_meta* meta, const lf_expanded_path* path, bool create, uint32_t leaf_options);
void lf_delete_node(lf_xmp_node* node);
void lf_delete_empty_schema(lf_xmp_node* schema);

/* A copy of the node and its subtree, in the packet's arena. Null when the arena refuses. */
lf_xmp_node* lf_clone_node(lf_xmp_meta* meta, const lf_xmp_node* node, lf_xmp_node* new_parent);

void lf_normalize_lang_array(lf_xmp_meta* meta, lf_xmp_node* array);
void lf_detect_alt_text(lf_xmp_meta* meta, lf_xmp_node* array);

/* The options a set may carry, checked: false with the packet's status set where they contradict each other or name no
   form. out takes the options the set uses. */
bool lf_verify_set_options(lf_xmp_meta* meta, uint32_t options, bool has_value, uint32_t* out);

/* Sets a node's value, in arena. */
void lf_set_node_value(lf_xmp_meta* meta, lf_xmp_node* node, dd_string value);

/* A language value, normalized to the toolkit's form, in arena. */
dd_string lf_normalize_lang_value(lf_xmp_meta* meta, dd_string value);

/* RDF to XMP, then the toolkit's normalization of the result. */
void lf_process_rdf(lf_xmp_meta* meta, lf_xmp_node* tree, const lf_xml_node* rdf);
void lf_normalize_parsed(lf_xmp_meta* meta);

/* ---- The toolkit's calls
   ---------------------------------------------------------------------------------------------- The data model's calls
   as the toolkit makes them: each returns false, with the reason in the packet's status, where the toolkit would throw.
   The public calls in xmp.h answer through these. */

bool lf_toolkit_parse(lf_xmp_meta* meta, dd_string text);
/* The queries take the meta mutably, since a query records its failure in the packet's status. */
bool lf_toolkit_get_property(lf_xmp_meta* meta, dd_string schema, dd_string path, dd_string* value, uint32_t* options);
bool lf_toolkit_exists(lf_xmp_meta* meta, dd_string schema, dd_string path);
bool lf_toolkit_get_property_int(lf_xmp_meta* meta, dd_string schema, dd_string path, int32_t* value,
                                 uint32_t* options);
int32_t lf_toolkit_count_array_items(lf_xmp_meta* meta, dd_string schema, dd_string array);
bool lf_toolkit_get_array_item(lf_xmp_meta* meta, dd_string schema, dd_string array, int32_t index, dd_string* value,
                               uint32_t* options);
bool lf_toolkit_get_localized_text(lf_xmp_meta* meta, dd_string schema, dd_string array, dd_string generic_lang,
                                   dd_string specific_lang, dd_string* actual_lang, dd_string* value,
                                   uint32_t* options);
bool lf_toolkit_set_property(lf_xmp_meta* meta, dd_string schema, dd_string path, dd_string value, uint32_t options);
bool lf_toolkit_set_composite(lf_xmp_meta* meta, dd_string schema, dd_string path, uint32_t options);
bool lf_toolkit_set_localized_text(lf_xmp_meta* meta, dd_string schema, dd_string array, dd_string generic_lang,
                                   dd_string specific_lang, dd_string value);
bool lf_toolkit_append_array_item(lf_xmp_meta* meta, dd_string schema, dd_string array, uint32_t array_options,
                                  dd_string value, uint32_t item_options);
bool lf_toolkit_delete_property(lf_xmp_meta* meta, dd_string schema, dd_string path);
/* The packet as text, in arena: false when the tree cannot be said in RDF. The reason goes to error, the serializer's
   own channel, and the packet's status is left alone. The alt-text arrays are put in order as the toolkit puts them,
   so the packet is changed here, as the toolkit changes it. */
bool lf_toolkit_serialize(const lf_xmp_meta* meta, const lf_xmp_serialize_options* options, dd_arena* arena,
                          dd_string* out, dd_error* error);

/* Records a failure the toolkit would throw. Within a toolkit call the status is clear until a fault sets it. */
void lf_xmp_fail(lf_xmp_meta* meta, dd_status status, const char* message);
/* A node in the packet's arena, with copies of name and value; null, with the failure recorded, when refused. */
lf_xmp_node* lf_new_node(lf_xmp_meta* meta, lf_xmp_node* parent, dd_string name, dd_string value, uint32_t options);
/* Inserts node at index in a node's children or qualifiers, growing the list in the arena; false when refused. */
bool lf_list_insert(lf_xmp_meta* meta, lf_xmp_node*** items, size_t* count, size_t* cap, size_t at, lf_xmp_node* node);
/* Removes the entry at index, keeping the order of the rest. */
void lf_list_erase(lf_xmp_node** items, size_t* count, size_t at);
/* The language normalization in place, for the XML parser, which builds in an arena of its own. */
void lf_normalize_lang_bytes(uint8_t* value, size_t len);

#ifdef __cplusplus
}
#endif

#endif
