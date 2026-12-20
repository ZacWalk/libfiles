// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The XMP data model - parse, query, edit, iterate and serialize XMP packets. It behaves as Adobe's XMP
// Toolkit (XMPCore) does for the surface image and media applications use: the same recovery from malformed packets,
// the same alias table, the same touch-ups of legacy forms, and the same rules for localized text and arrays. Where the
// toolkit throws, this answers: a query or an edit is false, the reason kept in the packet's status, and serialize says
// why in its status. Nothing here aborts: memory the packet's allocator refuses fails the call, with DD_NO_MEMORY kept
// in the packet's status.
//
// An lf_xmp_meta is an INSTANCE: made with lf_xmp_meta_create from the caller's allocator, which its nodes, strings and
// namespaces grow through, and freed whole with lf_xmp_meta_destroy. The strings a query gives point into the packet,
// and stay valid until the packet is next changed, parsed or destroyed. A listing (lf_xmp_list_properties) and
// serialized text (lf_xmp_serialize) are results: one block each, packed through the caller's dd_pack.
//
// Namespaces: each packet keeps its own table - the toolkit's standard namespaces, which every packet knows under their
// usual prefixes, and those registered on it or met in a packet it parsed - so packets share no state and nothing in
// libfiles changes behind a caller's back.
//
// Threads: a packet is used by one thread at a time - its queries too, which keep a failure in its status; different
// packets are used on different threads at once.

#ifndef LF_XMP_H
#define LF_XMP_H

#include "libfiles/base.h"
#include "libfiles/result.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The standard namespaces' URIs. Every packet knows each under its conventional prefix, so a packet that spells a known
   URI with another prefix still reads under the usual one. */
static const dd_string LF_XMP_NS_XML = DD_STR("http://www.w3.org/XML/1998/namespace");
static const dd_string LF_XMP_NS_RDF = DD_STR("http://www.w3.org/1999/02/22-rdf-syntax-ns#");
static const dd_string LF_XMP_NS_X = DD_STR("adobe:ns:meta/");
static const dd_string LF_XMP_NS_DC = DD_STR("http://purl.org/dc/elements/1.1/");
static const dd_string LF_XMP_NS_XMP = DD_STR("http://ns.adobe.com/xap/1.0/");
static const dd_string LF_XMP_NS_XMP_RIGHTS = DD_STR("http://ns.adobe.com/xap/1.0/rights/");
static const dd_string LF_XMP_NS_XMP_MM = DD_STR("http://ns.adobe.com/xap/1.0/mm/");
static const dd_string LF_XMP_NS_XMP_BJ = DD_STR("http://ns.adobe.com/xap/1.0/bj/");
static const dd_string LF_XMP_NS_XMP_NOTE = DD_STR("http://ns.adobe.com/xmp/note/");
static const dd_string LF_XMP_NS_XMP_TEXT = DD_STR("http://ns.adobe.com/xap/1.0/t/");
static const dd_string LF_XMP_NS_XMP_PAGED_FILE = DD_STR("http://ns.adobe.com/xap/1.0/t/pg/");
static const dd_string LF_XMP_NS_XMP_GRAPHICS = DD_STR("http://ns.adobe.com/xap/1.0/g/");
static const dd_string LF_XMP_NS_XMP_IMAGE = DD_STR("http://ns.adobe.com/xap/1.0/g/img/");
static const dd_string LF_XMP_NS_XMP_FONT = DD_STR("http://ns.adobe.com/xap/1.0/sType/Font#");
static const dd_string LF_XMP_NS_XMP_DIMENSIONS = DD_STR("http://ns.adobe.com/xap/1.0/sType/Dimensions#");
static const dd_string LF_XMP_NS_XMP_RESOURCE_EVENT = DD_STR("http://ns.adobe.com/xap/1.0/sType/ResourceEvent#");
static const dd_string LF_XMP_NS_XMP_RESOURCE_REF = DD_STR("http://ns.adobe.com/xap/1.0/sType/ResourceRef#");
static const dd_string LF_XMP_NS_XMP_VERSION = DD_STR("http://ns.adobe.com/xap/1.0/sType/Version#");
static const dd_string LF_XMP_NS_XMP_JOB = DD_STR("http://ns.adobe.com/xap/1.0/sType/Job#");
static const dd_string LF_XMP_NS_XMP_MANIFEST_ITEM = DD_STR("http://ns.adobe.com/xap/1.0/sType/ManifestItem#");
static const dd_string LF_XMP_NS_XMP_IDENTIFIER_QUAL = DD_STR("http://ns.adobe.com/xmp/Identifier/qual/1.0/");
static const dd_string LF_XMP_NS_PDF = DD_STR("http://ns.adobe.com/pdf/1.3/");
static const dd_string LF_XMP_NS_PDFX = DD_STR("http://ns.adobe.com/pdfx/1.3/");
static const dd_string LF_XMP_NS_PDFX_ID = DD_STR("http://www.npes.org/pdfx/ns/id/");
static const dd_string LF_XMP_NS_PDFA_SCHEMA = DD_STR("http://www.aiim.org/pdfa/ns/schema#");
static const dd_string LF_XMP_NS_PDFA_PROPERTY = DD_STR("http://www.aiim.org/pdfa/ns/property#");
static const dd_string LF_XMP_NS_PDFA_TYPE = DD_STR("http://www.aiim.org/pdfa/ns/type#");
static const dd_string LF_XMP_NS_PDFA_FIELD = DD_STR("http://www.aiim.org/pdfa/ns/field#");
static const dd_string LF_XMP_NS_PDFA_ID = DD_STR("http://www.aiim.org/pdfa/ns/id/");
static const dd_string LF_XMP_NS_PDFA_EXTENSION = DD_STR("http://www.aiim.org/pdfa/ns/extension/");
static const dd_string LF_XMP_NS_PHOTOSHOP = DD_STR("http://ns.adobe.com/photoshop/1.0/");
static const dd_string LF_XMP_NS_PS_ALBUM = DD_STR("http://ns.adobe.com/album/1.0/");
static const dd_string LF_XMP_NS_EXIF = DD_STR("http://ns.adobe.com/exif/1.0/");
static const dd_string LF_XMP_NS_EXIF_AUX = DD_STR("http://ns.adobe.com/exif/1.0/aux/");
static const dd_string LF_XMP_NS_EXIF_EX = DD_STR("http://cipa.jp/exif/1.0/");
static const dd_string LF_XMP_NS_TIFF = DD_STR("http://ns.adobe.com/tiff/1.0/");
static const dd_string LF_XMP_NS_PNG = DD_STR("http://ns.adobe.com/png/1.0/");
static const dd_string LF_XMP_NS_JPEG = DD_STR("http://ns.adobe.com/jpeg/1.0/");
static const dd_string LF_XMP_NS_JP2K = DD_STR("http://ns.adobe.com/jp2k/1.0/");
static const dd_string LF_XMP_NS_CAMERA_RAW = DD_STR("http://ns.adobe.com/camera-raw-settings/1.0/");
static const dd_string LF_XMP_NS_DM = DD_STR("http://ns.adobe.com/xmp/1.0/DynamicMedia/");
static const dd_string LF_XMP_NS_SCRIPT = DD_STR("http://ns.adobe.com/xmp/1.0/Script/");
static const dd_string LF_XMP_NS_ASF = DD_STR("http://ns.adobe.com/asf/1.0/");
static const dd_string LF_XMP_NS_WAV = DD_STR("http://ns.adobe.com/xmp/wav/1.0/");
static const dd_string LF_XMP_NS_BWF = DD_STR("http://ns.adobe.com/bwf/bext/1.0/");
static const dd_string LF_XMP_NS_AES_CART = DD_STR("http://ns.adobe.com/aes/cart/");
static const dd_string LF_XMP_NS_RIFF_INFO = DD_STR("http://ns.adobe.com/riff/info/");
static const dd_string LF_XMP_NS_IXML = DD_STR("http://ns.adobe.com/ixml/1.0/");
static const dd_string LF_XMP_NS_STOCK_PHOTO = DD_STR("http://ns.adobe.com/StockPhoto/1.0/");
static const dd_string LF_XMP_NS_CREATOR_ATOM = DD_STR("http://ns.adobe.com/creatorAtom/1.0/");
static const dd_string LF_XMP_NS_IPTC_CORE = DD_STR("http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/");
static const dd_string LF_XMP_NS_IPTC_EXT = DD_STR("http://iptc.org/std/Iptc4xmpExt/2008-02-29/");
static const dd_string LF_XMP_NS_DICOM = DD_STR("http://ns.adobe.com/DICOM/");
static const dd_string LF_XMP_NS_PLUS = DD_STR("http://ns.useplus.org/ldf/xmp/1.0/");
static const dd_string LF_XMP_NS_IX = DD_STR("http://ns.adobe.com/iX/1.0/");
static const dd_string LF_XMP_NS_MICROSOFT_PHOTO = DD_STR("http://ns.microsoft.com/photo/1.0/");
/* Google's photo sphere schema, which phones' panorama modes and most stitchers write. */
static const dd_string LF_XMP_NS_GPANO = DD_STR("http://ns.google.com/photos/1.0/panorama/");

/* Option bits describing a node: lf_xmp_option_flag bits, and LF_XMP_SCHEMA_NODE. The values are those of the XMP
   Toolkit, so code written against it reads naturally. */
typedef uint32_t lf_xmp_option;

typedef enum lf_xmp_option_flag
{
	LF_XMP_VALUE_IS_URI = 0x00000002,
	LF_XMP_HAS_QUALIFIERS = 0x00000010,
	LF_XMP_IS_QUALIFIER = 0x00000020,
	LF_XMP_HAS_LANG = 0x00000040,
	LF_XMP_HAS_TYPE = 0x00000080,
	LF_XMP_VALUE_IS_STRUCT = 0x00000100,
	LF_XMP_VALUE_IS_ARRAY = 0x00000200,
	LF_XMP_ARRAY_IS_ORDERED = 0x00000400,
	LF_XMP_ARRAY_IS_ALTERNATE = 0x00000800,
	LF_XMP_ARRAY_IS_ALT_TEXT = 0x00001000,
	LF_XMP_IS_ALIAS = 0x00010000,
	LF_XMP_HAS_ALIASES = 0x00020000,
	LF_XMP_DELETE_EXISTING = 0x20000000,
	LF_XMP_COMPOSITE_MASK = 0x00000300, /* VALUE_IS_STRUCT | VALUE_IS_ARRAY */
	LF_XMP_ARRAY_FORM_MASK = 0x00001E00 /* VALUE_IS_ARRAY | ARRAY_IS_ORDERED | ARRAY_IS_ALTERNATE | ARRAY_IS_ALT_TEXT */
} lf_xmp_option_flag;

/* A schema node, as iteration reports one: past what an enumeration constant holds. */
static const lf_xmp_option LF_XMP_SCHEMA_NODE = 0x80000000u;

static inline bool lf_xmp_is_array(lf_xmp_option o)
{
	return (o & (lf_xmp_option)LF_XMP_VALUE_IS_ARRAY) != 0;
}

static inline bool lf_xmp_is_struct(lf_xmp_option o)
{
	return (o & (lf_xmp_option)LF_XMP_VALUE_IS_STRUCT) != 0;
}

static inline bool lf_xmp_is_simple(lf_xmp_option o)
{
	return (o & (lf_xmp_option)LF_XMP_COMPOSITE_MASK) == 0;
}

static inline bool lf_xmp_is_ordered(lf_xmp_option o)
{
	return (o & (lf_xmp_option)LF_XMP_ARRAY_IS_ORDERED) != 0;
}

static inline bool lf_xmp_is_alternate(lf_xmp_option o)
{
	return (o & (lf_xmp_option)LF_XMP_ARRAY_IS_ALTERNATE) != 0;
}

static inline bool lf_xmp_is_alt_text(lf_xmp_option o)
{
	return (o & (lf_xmp_option)LF_XMP_ARRAY_IS_ALT_TEXT) != 0;
}

static inline bool lf_xmp_is_qualifier_node(lf_xmp_option o)
{
	return (o & (lf_xmp_option)LF_XMP_IS_QUALIFIER) != 0;
}

static inline bool lf_xmp_is_schema(lf_xmp_option o)
{
	return (o & LF_XMP_SCHEMA_NODE) != 0;
}

/* ---- Listings and text: results ---------------------------------------------------------------------------------- */

/* One node of the tree, as iteration reports it. Block record: its strings are refs into the listing's block. */
typedef struct lf_xmp_property_info
{
	dd_ref schema; /* the namespace URI of the top-level property */
	dd_ref path;   /* empty for the schema node itself, otherwise "dc:subject[1]" and so on */
	dd_ref value;  /* empty for arrays and structs */
	uint32_t options;
	uint32_t pad;
} lf_xmp_property_info;

enum
{
	LF_XMP_PROPERTIES_MAGIC = 0x4C465850, /* 'LFXP' */
	LF_XMP_PROPERTIES_VERSION = 2
};

/* Every node of a packet in document order, as one block. */
typedef struct lf_xmp_property_listing
{
	dd_block block;
	dd_span items; /* an array of lf_xmp_property_info */
} lf_xmp_property_listing;

typedef struct lf_xmp_property_info_list
{
	const lf_xmp_property_info* p;
	size_t len;
} lf_xmp_property_info_list;

static inline lf_xmp_property_info_list lf_xmp_property_listing_items(const lf_xmp_property_listing* listing)
{
	lf_xmp_property_info_list list;
	size_t count = 0;
	list.p = (const lf_xmp_property_info*)dd_block_array(&listing->block, listing->items, sizeof(lf_xmp_property_info),
	                                                     4, &count);
	list.len = count;
	return list;
}

enum
{
	LF_XMP_TEXT_MAGIC = 0x4C465854, /* 'LFXT' */
	LF_XMP_TEXT_VERSION = 2
};

/* A packet as text, serialized. */
typedef struct lf_xmp_text
{
	dd_block block;
	dd_ref text;
} lf_xmp_text;

/* How a packet is serialized. Input only; zero is the toolkit's default layout. */
typedef struct lf_xmp_serialize_options
{
	/* No <?xpacket?> header, padding or trailer: a sidecar. */
	bool omit_packet_wrapper;
	/* end="r" and no padding. */
	bool read_only_packet;
	/* Simple unqualified properties become attributes. */
	bool use_compact_format;
	/* Pad the whole packet to exactly `padding` bytes. */
	bool exact_packet_length;
	/* No newlines or indentation. */
	bool omit_all_formatting;
	/* Bytes of padding, 0 for the 2048 default. */
	uint32_t padding;
	/* Empty for LF; the indent defaults to three spaces, or one for the compact form. */
	dd_string newline;
	dd_string indent;
	int32_t base_indent;
} lf_xmp_serialize_options;

/* ---- The packet: an instance ------------------------------------------------------------------------------------- */

/* One XMP packet: its tree, its status, its namespaces and their memory. Opaque; made with lf_xmp_meta_create. */
typedef struct lf_xmp_meta lf_xmp_meta;

/* Makes an empty packet: one block from alloc, and the memory it grows in from alloc too, which must outlive it.
   DD_NO_MEMORY when alloc refuses, with *out untouched. */
dd_status lf_xmp_meta_create(const dd_allocator* alloc, lf_xmp_meta** out);
/* Frees the packet and all its memory, given back to alloc, the allocator it was made with. Null is ignored. */
void lf_xmp_meta_destroy(lf_xmp_meta* meta, const dd_allocator* alloc);

/* Makes dst the same packet as src, status and namespaces included. Its strings are copied into dst's own memory; dst's
   own namespaces are replaced by src's, so the prefixes its registrations returned before end with the copy.
   DD_NO_MEMORY, leaving dst empty, when its memory refuses. */
dd_status lf_xmp_meta_copy(lf_xmp_meta* dst, const lf_xmp_meta* src);

/* Replaces the content with the packet in text, which may be UTF-8, UTF-16 or UTF-32, with or without a byte-order mark
   or packet wrapper. A malformed packet is not an error: whatever precedes the first fault is kept, as the toolkit
   keeps it. Text with no rdf:RDF element leaves the object empty. False only for a packet the toolkit rejects whole -
   an alias to x-default that carries its own language - which leaves the meta empty and its status malformed, so the
   packet's emptiness is never mistaken for the file's and written over it. */
bool lf_xmp_meta_parse(lf_xmp_meta* meta, dd_string text);

bool lf_xmp_meta_empty(const lf_xmp_meta* meta);

/* Empties the packet, and its status. */
void lf_xmp_meta_clear(lf_xmp_meta* meta);

/* The first failure since the packet was made, parsed or cleared - each call where the toolkit would have thrown: a
   parse that rejected the packet whole, a query whose path cannot name a property, an edit that could not be made. A
   caller that reads and edits a packet checks once, after them all; and lf_xmp_serialize, and lf_plan_update (write.h),
   refuse a packet whose status is a failure. */
dd_error lf_xmp_meta_status(const lf_xmp_meta* meta);

/* Returns the packet's status and clears it, so a failure a caller has handled does not refuse what the packet is
   written as next: the DNG SDK's XMP backend carries on past a fault, as the SDK carries on past an exception the
   toolkit throws. The content is left as the failed call left it. */
dd_error lf_xmp_meta_take_status(lf_xmp_meta* meta);

/* The value of rdf:about, which names the resource the packet describes: a view into the packet. */
dd_string lf_xmp_meta_about(const lf_xmp_meta* meta);

/* Paths name a top-level property in `schema` and may continue into it: "creator[2]", "title[?xml:lang='x-default']",
   "Flash/exif:Fired", "subject[last()]". A top-level alias such as tiff:Artist resolves to its actual property,
   dc:creator[1]. A query is false - or counts none - where the property is not there; and where the path cannot name
   one - malformed, in a namespace never registered, or into a form the property does not have - when the reason is kept
   in the status too, as an edit's is. A value is a view into the packet, valid until the packet changes; value and
   options may each be null. */
bool lf_xmp_get_property(lf_xmp_meta* meta, dd_string schema, dd_string path, dd_string* value, lf_xmp_option* options);
bool lf_xmp_exists(lf_xmp_meta* meta, dd_string schema, dd_string path);
bool lf_xmp_get_property_int(lf_xmp_meta* meta, dd_string schema, dd_string path, int32_t* value,
                             lf_xmp_option* options);

/* Arrays are one-based, as in XPath. A missing array counts zero items. */
int32_t lf_xmp_count_array_items(lf_xmp_meta* meta, dd_string schema, dd_string array);
bool lf_xmp_get_array_item(lf_xmp_meta* meta, dd_string schema, dd_string array, int32_t index, dd_string* value,
                           lf_xmp_option* options);

/* Picks an item of an alt-text array: the specific language, then the generic one, then x-default, then the first item.
   actual_lang and value are views into the packet; either may be null, as may options. */
bool lf_xmp_get_localized_text(lf_xmp_meta* meta, dd_string schema, dd_string array, dd_string generic_lang,
                               dd_string specific_lang, dd_string* actual_lang, dd_string* value,
                               lf_xmp_option* options);

/* An edit is true where it was made. False where the toolkit would throw - a malformed path, an unregistered namespace,
   options that contradict each other, or a property of another form than the edit needs, as a dc:title stored as plain
   text rather than an alt-text array - with the reason kept in the status when it is the first failure, and the packet
   otherwise as the toolkit leaves it. */
bool lf_xmp_set_property(lf_xmp_meta* meta, dd_string schema, dd_string path, dd_string value, lf_xmp_option options);
/* Creates, or empties, an array or struct. */
bool lf_xmp_set_composite(lf_xmp_meta* meta, dd_string schema, dd_string path, lf_xmp_option options);
bool lf_xmp_set_property_int(lf_xmp_meta* meta, dd_string schema, dd_string path, int32_t value, lf_xmp_option options);
bool lf_xmp_set_localized_text(lf_xmp_meta* meta, dd_string schema, dd_string array, dd_string generic_lang,
                               dd_string specific_lang, dd_string value);
bool lf_xmp_append_array_item(lf_xmp_meta* meta, dd_string schema, dd_string array, lf_xmp_option array_options,
                              dd_string value, lf_xmp_option item_options);
bool lf_xmp_delete_property(lf_xmp_meta* meta, dd_string schema, dd_string path);

/* Every node in document order: each schema, then each property followed by its qualifiers and then its children. The
   listing is packed into *out through pack: in its buffer when it fits, else from its allocator, freed with
   dd_block_free(&(*out)->block, pack->alloc) when pack->allocated says so; DD_TOO_SMALL with pack->needed for a buffer
   too small and no allocator. scratch must not be null; error may be. */
dd_status lf_xmp_list_properties(const lf_xmp_meta* meta, dd_arena* scratch, dd_pack* pack,
                                 const lf_xmp_property_listing** out, dd_error* error);

/* The packet as text, serialized. Fails, as lf_xmp_meta_status does where that is a failure, so what a rejected parse
   or a failed call left is never written as though it were the whole packet; and, as the toolkit throws, for a tree RDF
   cannot say - malformed - options that contradict each other - DD_INVALID_ARGUMENT - and a packet that does not fit
   the exact length asked - DD_TOO_LARGE. The text is packed into *out through pack, as lf_xmp_list_properties packs.
   options may be null, for the toolkit's default layout; scratch must not be null; error may be. */
dd_status lf_xmp_serialize(const lf_xmp_meta* meta, const lf_xmp_serialize_options* options, dd_arena* scratch,
                           dd_pack* pack, const lf_xmp_text** out, dd_error* error);

/* The packet's namespace table, as the toolkit's registry behaves within it. Registering a URI that is already known
   returns its existing prefix; a prefix already taken by another URI is made unique with a numeric suffix. Prefixes are
   returned with their trailing colon; empty for an empty URI, a prefix that is not an XML name, or a packet whose
   memory refused it. The strings returned live as long as the packet: clearing or parsing it keeps its namespaces. */
dd_string lf_xmp_register_namespace(lf_xmp_meta* meta, dd_string uri, dd_string suggested_prefix);
bool lf_xmp_namespace_prefix(const lf_xmp_meta* meta, dd_string uri, dd_string* prefix);
bool lf_xmp_namespace_uri(const lf_xmp_meta* meta, dd_string prefix, dd_string* uri);

#ifdef __cplusplus
}
#endif

#endif
