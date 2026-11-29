// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Internal types of the XMP implementation: the XMP node tree, the XML tree the parser
// builds, the namespace and alias tables, and expanded paths. Not part of the public API.

#pragma once

#include "libfiles/result.h"
#include "libfiles/xmp.h"

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace libfiles::xmp::detail
{
	// How the data model's own code abandons a call it cannot make - a path that names nothing, a form the tree
	// does not have, a packet the toolkit rejects whole - as the toolkit throws. Never past libfiles: each public
	// call catches it and answers as xmp.h says, its kind and text in meta::status() or the result.
	class fault : public std::runtime_error
	{
	public:
		explicit fault(const std::string& what, const libfiles::error kind = libfiles::error::invalid_argument) :
			std::runtime_error(what), _kind(kind)
		{
		}

		libfiles::error kind() const noexcept { return _kind; }

	private:
		libfiles::error _kind;
	};

	// Options used only while building or searching the tree, never reported.
	inline constexpr option_bits new_implicit_node = 0x00008000;
	inline constexpr option_bits has_value_element = 0x10000000;

	// The name of every array item node, as in the toolkit.
	inline constexpr std::string_view array_item_name = "[]";

	struct node
	{
		node(node* parent_node, std::string node_name, std::string node_value, const option_bits node_options) :
			name(std::move(node_name)), value(std::move(node_value)), options(node_options), parent(parent_node)
		{
		}

		// A schema node's name is its namespace URI and its value its prefix. Properties and fields are
		// named "prefix:local", array items "[]".
		std::string name;
		std::string value;
		option_bits options = 0;
		node* parent = nullptr;
		std::vector<std::unique_ptr<node>> children;
		std::vector<std::unique_ptr<node>> qualifiers;

		std::unique_ptr<node> clone(node* new_parent) const;
		void remove_children() { children.clear(); }
		void remove_qualifiers();
	};

	// ---------------------------------------------------------------------------------------------
	// XML

	enum class xml_kind : unsigned char
	{
		element,
		attribute,
		text,
		processing_instruction,
	};

	struct xml_node
	{
		xml_kind kind = xml_kind::element;
		std::string ns;    // The namespace URI; empty when the name has none.
		std::string name;  // "prefix:local" with the registered prefix, or a bare name.
		std::string value; // Attribute value, character data, or processing instruction data.
		xml_node* parent = nullptr;
		std::vector<std::unique_ptr<xml_node>> attrs;
		std::vector<std::unique_ptr<xml_node>> content;

		bool is_whitespace() const;
	};

	struct xml_document
	{
		xml_node root; // An unnamed element holding the document's top-level content.
		const xml_node* last_rdf = nullptr;
		std::size_t rdf_count = 0;
	};

	// Builds the XML tree for an XMP packet. Like the toolkit's Expat adapter, it stops at the first
	// fault and keeps everything built before it, so it never fails.
	void parse_xml(std::string_view bytes, xml_document& doc);

	// ---------------------------------------------------------------------------------------------
	// Namespaces and aliases

	bool registry_prefix(std::string_view uri, std::string* prefix);
	bool registry_uri(std::string_view prefix, std::string* uri);

	enum step_kind : unsigned
	{
		schema_step = 0,
		struct_field_step = 1,
		qualifier_step = 2,
		array_index_step = 3,
		array_last_step = 4,
		qual_selector_step = 5,
		field_selector_step = 6,
		step_kind_mask = 0x0F,
		step_is_alias = 0x10,
	};

	struct path_step
	{
		std::string step;
		option_bits options = 0; // The step kind, the alias flag, and for an alias's actual the array form.
	};

	using expanded_path = std::vector<path_step>;

	inline unsigned kind_of(const path_step& s)
	{
		return s.options & step_kind_mask;
	}

	// The actual path an alias names, or null for a name that is not an alias. Both are
	// "prefix:local" names.
	const expanded_path* find_alias(std::string_view alias_name);

	expanded_path expand_path(std::string_view schema, std::string_view path);
	std::string compose_array_item_path(std::string_view schema, std::string_view array, int index);

	node* find_schema(node* tree, std::string_view uri, bool create);
	node* find_child(node* parent, std::string_view name, bool create);
	node* find_qualifier(node* parent, std::string_view name, bool create);
	int lookup_lang_item(const node* array, std::string_view lang);
	node* find_node(node* tree, const expanded_path& path, bool create, option_bits leaf_options = 0);
	const node* find_const_node(const node* tree, const expanded_path& path);
	void delete_node(node* n);
	void delete_empty_schema(node* schema);

	void normalize_lang_value(std::string& value);
	void normalize_lang_array(node* array);
	void detect_alt_text(node* array);
	option_bits verify_set_options(option_bits options, bool has_value);
	void set_node_value(node* n, std::string_view value);

	// RDF to XMP, then the toolkit's normalization of the result.
	void process_rdf(node& tree, const xml_node& rdf);
	void normalize_parsed(meta& owner);
}

// The data model's calls as the toolkit makes them, throwing fault where meta's own answer false and keep a status.
// meta's calls are these, caught; libfiles' own code that emulates the toolkit - the DNG SDK's XMP backend - calls
// these.
namespace libfiles::xmp::detail::toolkit
{
	void parse(meta& m, std::string_view text);
	bool get_property(const meta& m, std::string_view schema, std::string_view path, std::string* value = nullptr,
	                  option_bits* options = nullptr);
	bool exists(const meta& m, std::string_view schema, std::string_view path);
	bool get_property_int(const meta& m, std::string_view schema, std::string_view path, std::int32_t* value,
	                      option_bits* options = nullptr);
	int count_array_items(const meta& m, std::string_view schema, std::string_view array);
	bool get_array_item(const meta& m, std::string_view schema, std::string_view array, int index,
	                    std::string* value = nullptr, option_bits* options = nullptr);
	bool get_localized_text(const meta& m, std::string_view schema, std::string_view array,
	                        std::string_view generic_lang, std::string_view specific_lang, std::string* actual_lang,
	                        std::string* value, option_bits* options = nullptr);
	void set_property(meta& m, std::string_view schema, std::string_view path, std::string_view value,
	                  option_bits options = 0);
	void set_composite(meta& m, std::string_view schema, std::string_view path, option_bits options);
	void set_localized_text(meta& m, std::string_view schema, std::string_view array, std::string_view generic_lang,
	                        std::string_view specific_lang, std::string_view value);
	void append_array_item(meta& m, std::string_view schema, std::string_view array, option_bits array_options,
	                       std::string_view value, option_bits item_options = 0);
	void delete_property(meta& m, std::string_view schema, std::string_view path);
	std::string serialize(const meta& m, const serialize_options& options);
}
