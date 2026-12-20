// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Serializes the XMP tree as RDF/XML in the XMP Toolkit's layouts: the default form with every property an
// element, and the compact form file handlers embed, where simple properties are attributes. The packet wrapper and
// padding follow the toolkit, so a packet can be rewritten where it lies. The writer keeps an explicit stack of tasks
// rather than recursing: a task writes, or queues the tasks for the parts of an element in the order they are written.
// A failure is reported to the caller's error, never to the packet's status. The toolkit puts each alt-text array in
// order as it writes it; here that is done to a copy of the packet in the call's scratch, so the caller's packet is
// never changed by writing it.

#include "xmp_internal.h"
#include "result_internal.h"

#include <stdio.h>
#include <string.h>

static const char XMP_SER_PACKET_HEADER[] = "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>";
static const char XMP_SER_PACKET_TRAILER[] = "<?xpacket end=\"w\"?>";
static const char XMP_SER_XMPMETA_START[] = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"libfiles XMP 1.0\">";
static const char XMP_SER_XMPMETA_END[] = "</x:xmpmeta>";
static const char XMP_SER_RDF_START[] = "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">";
static const char XMP_SER_RDF_END[] = "</rdf:RDF>";

/* A growable output buffer, in the call's arena. */
typedef struct ser_buf
{
	uint8_t* p;
	size_t len;
	size_t cap;
} ser_buf;

/* Where the output goes, and the line break and indent it uses. */
typedef struct ser_writer
{
	ser_buf* out;
	dd_string newline;
	dd_string indent_str;
} ser_writer;

typedef enum ser_task_kind
{
	/* One property as an element: the node, its indent, and flag for whether it is written as rdf:value. */
	task_verbose,
	/* The children of the node from index, each written as a property element at indent. */
	task_verbose_children,
	/* The qualifiers of the node from index, each as a property element at indent; flag leaves the attribute qualifiers
	   out. */
	task_verbose_qualifiers,
	/* The children of the node from index that are not attributes, each as a compact element at indent. */
	task_compact_children,
	/* One compact element: the node, at indent. */
	task_compact_child,
	/* An array's start or end tag for the node: its options, its indent and size, and flag for the start tag. */
	task_array_tag,
	/* The alt-text array of the node put in order. */
	task_normalize,
	/* An element's end tag: its name, its indent, and flag for whether the tag is indented. */
	task_end_tag,
	/* A line of text at indent: the closing rdf:Description. */
	task_text_line,
} ser_task_kind;

typedef struct ser_task
{
	ser_task_kind kind;
	lf_xmp_node* node;
	size_t index;
	int32_t indent;
	uint32_t options;
	size_t size;
	bool flag;
	dd_string name;
} ser_task;

typedef struct ser_ctx
{
	dd_arena* arena;
	lf_xmp_meta*
		meta; /* the call's copy of the packet, changed as the toolkit changes it: an alt-text array is put in order */
	dd_error* error; /* the call's error, which may be null */
	bool failed;
	ser_task* tasks;
	size_t task_count;
	size_t task_cap;
} ser_ctx;

/* A decl_frame is one node whose children and qualifiers the namespace walk still visits. */
typedef struct decl_frame
{
	const lf_xmp_node* node;
	size_t next;
} decl_frame;

static const dd_string ser_empty = {NULL, 0};

static void ser_fail(ser_ctx* c, dd_status status, const char* message)
{
	if (c->failed)
	{
		return;
	}
	c->failed = true;
	if (c->error != NULL)
	{
		c->error->status = status;
		snprintf(c->error->text, sizeof c->error->text, "%s", message);
	}
}

static void buf_reserve(ser_ctx* c, ser_buf* b, size_t extra)
{
	if (c->failed)
	{
		return;
	}
	size_t need;
	if (!dd_add_size(b->len, extra, &need))
	{
		ser_fail(c, DD_NO_MEMORY, "Out of memory");
		return;
	}
	if (need <= b->cap)
	{
		return;
	}

	size_t next_cap = b->cap != 0 ? b->cap : 256;
	while (next_cap < need)
	{
		if (!dd_mul_size(next_cap, 2, &next_cap))
		{
			ser_fail(c, DD_NO_MEMORY, "Out of memory");
			return;
		}
	}

	uint8_t* grown = (uint8_t*)dd_arena_grow(c->arena, b->p, b->cap, next_cap, 1);
	if (grown == NULL)
	{
		ser_fail(c, DD_NO_MEMORY, "Out of memory");
		return;
	}
	b->p = grown;
	b->cap = next_cap;
}

static void buf_bytes(ser_ctx* c, ser_buf* b, const uint8_t* bytes, size_t n)
{
	buf_reserve(c, b, n);
	if (c->failed)
	{
		return;
	}
	if (n != 0)
	{
		memcpy(b->p + b->len, bytes, n);
	}
	b->len += n;
}

static void buf_str(ser_ctx* c, ser_buf* b, dd_string s)
{
	buf_bytes(c, b, s.p, s.len);
}

static void buf_lit(ser_ctx* c, ser_buf* b, const char* s)
{
	buf_bytes(c, b, (const uint8_t*)s, strlen(s));
}

static void buf_char(ser_ctx* c, ser_buf* b, char ch)
{
	buf_bytes(c, b, (const uint8_t*)&ch, 1);
}

static void buf_spaces(ser_ctx* c, ser_buf* b, size_t n)
{
	buf_reserve(c, b, n);
	if (c->failed)
	{
		return;
	}
	if (n != 0)
	{
		memset(b->p + b->len, ' ', n);
	}
	b->len += n;
}

/* Whether b holds needle. */
static bool buf_contains(const ser_buf* b, dd_string needle)
{
	if (needle.len == 0)
	{
		return true;
	}
	for (size_t i = 0; i + needle.len <= b->len; ++i)
	{
		if (memcmp(b->p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

static void write_newline(ser_ctx* c, ser_writer* w)
{
	buf_str(c, w->out, w->newline);
}

static void write_indent(ser_ctx* c, ser_writer* w, int32_t level)
{
	for (; level > 0; --level)
	{
		buf_str(c, w->out, w->indent_str);
	}
}

/* Escapes &, <, > and the controls below a space, and also " inside an attribute. */
static void write_value(ser_ctx* c, ser_writer* w, dd_string value, bool for_attribute)
{
	static const char hex[] = "0123456789ABCDEF";

	for (size_t i = 0; i < value.len; ++i)
	{
		const uint8_t u = value.p[i];

		if (u < 0x20)
		{
			buf_lit(c, w->out, "&#x");
			buf_char(c, w->out, hex[u & 0xF]);
			buf_char(c, w->out, ';');
		}
		else if (u == '&')
		{
			buf_lit(c, w->out, "&amp;");
		}
		else if (u == '<')
		{
			buf_lit(c, w->out, "&lt;");
		}
		else if (u == '>')
		{
			buf_lit(c, w->out, "&gt;");
		}
		else if (u == '"' && for_attribute)
		{
			buf_lit(c, w->out, "&quot;");
		}
		else
		{
			buf_char(c, w->out, (char)u);
		}
	}
}

static bool can_be_attribute(const lf_xmp_node* n)
{
	if (n->name.len != 0 && n->name.p[0] == '[')
	{
		return false;
	}
	if (n->qualifier_count != 0)
	{
		return false;
	}
	if (n->options & LF_XMP_VALUE_IS_URI)
	{
		return false;
	}
	if (n->options & LF_XMP_COMPOSITE_MASK)
	{
		return false;
	}
	return true;
}

static bool is_attribute_qualifier(dd_string name)
{
	return dd_string_eq(name, (dd_string)DD_STR("xml:lang")) || dd_string_eq(name, (dd_string)DD_STR("rdf:resource")) ||
	       dd_string_eq(name, (dd_string)DD_STR("rdf:ID")) || dd_string_eq(name, (dd_string)DD_STR("rdf:bagID")) ||
	       dd_string_eq(name, (dd_string)DD_STR("rdf:nodeID"));
}

/* An array's start tag, or its end tag, which is written only when the array has items. */
static void write_array_tag(ser_ctx* c, ser_writer* w, uint32_t form, int32_t indent, size_t size, bool start)
{
	if (!start && size == 0)
	{
		return;
	}

	write_indent(c, w, indent);
	buf_lit(c, w->out, start ? "<rdf:" : "</rdf:");

	if (form & LF_XMP_ARRAY_IS_ALTERNATE)
	{
		buf_lit(c, w->out, "Alt");
	}
	else if (form & LF_XMP_ARRAY_IS_ORDERED)
	{
		buf_lit(c, w->out, "Seq");
	}
	else
	{
		buf_lit(c, w->out, "Bag");
	}

	if (start && size == 0)
	{
		buf_char(c, w->out, '/');
	}
	buf_char(c, w->out, '>');
	write_newline(c, w);
}

static void push_task(ser_ctx* c, ser_task task)
{
	if (c->failed)
	{
		return;
	}
	if (c->task_count == c->task_cap)
	{
		const size_t next_cap = c->task_cap != 0 ? c->task_cap * 2 : 64;
		ser_task* grown = (ser_task*)dd_arena_grow(c->arena, c->tasks, c->task_cap * sizeof *c->tasks,
		                                           next_cap * sizeof *c->tasks, _Alignof(ser_task));
		if (grown == NULL)
		{
			ser_fail(c, DD_NO_MEMORY, "Out of memory");
			return;
		}
		c->tasks = grown;
		c->task_cap = next_cap;
	}
	c->tasks[c->task_count++] = task;
}

static ser_task make_task(ser_task_kind kind, lf_xmp_node* node, int32_t indent)
{
	ser_task t;
	memset(&t, 0, sizeof t);
	t.kind = kind;
	t.node = node;
	t.indent = indent;
	return t;
}

/* Queues an element's end tag, which follows everything queued after it. */
static void queue_end_tag(ser_ctx* c, lf_xmp_node* n, dd_string name, int32_t indent, bool indented)
{
	ser_task end = make_task(task_end_tag, n, indent);
	end.name = name;
	end.flag = indented;
	push_task(c, end);
}

/* Queues an array's end tag, and the items before it, and the alt-text normalization before them when it applies. */
static void queue_array_body(ser_ctx* c, lf_xmp_node* n, int32_t indent, ser_task_kind items, dd_string name)
{
	queue_end_tag(c, n, name, indent, true);

	ser_task close = make_task(task_array_tag, n, indent + 1);
	close.options = n->options;
	close.size = n->child_count;
	close.flag = false;
	push_task(c, close);

	ser_task list = make_task(items, n, indent + 2);
	push_task(c, list);

	if (lf_xmp_is_alt_text(n->options))
	{
		push_task(c, make_task(task_normalize, n, indent));
	}
}

/* The toolkit puts an alt-text array's x-default item first as it writes it, so the packet is changed here as the
   toolkit changes it. A failure in doing so is the call's own, and the packet's status is left as it was. */
static void ser_normalize(ser_ctx* c, lf_xmp_node* array)
{
	lf_xmp_meta* meta = c->meta;
	lf_normalize_lang_array(meta, array);
	if (meta->status.status != DD_OK)
	{
		ser_fail(c, meta->status.status, meta->status.text);
		meta->status.status = DD_OK;
		meta->status.text[0] = 0;
	}
}

/* ---- Verbose elements -------------------------------------------------------------------------------------------- */

/* Writes the start of a property as an element, and queues what follows it: its qualifiers and children, then its end
   tag. */
static void verbose_begin(ser_ctx* c, ser_writer* w, lf_xmp_node* n, int32_t indent, bool as_rdf_value)
{
	bool emit_end_tag = true;
	bool indent_end_tag = true;
	const uint32_t form = n->options & LF_XMP_COMPOSITE_MASK;

	dd_string element_name = n->name;
	if (as_rdf_value)
	{
		element_name = (dd_string)DD_STR("rdf:value");
	}
	else if (n->name.len != 0 && n->name.p[0] == '[')
	{
		element_name = (dd_string)DD_STR("rdf:li");
	}

	write_indent(c, w, indent);
	buf_char(c, w->out, '<');
	buf_str(c, w->out, element_name);

	bool has_general_qualifiers = false;
	bool has_resource_qualifier = false;

	for (size_t q = 0; q < n->qualifier_count; ++q)
	{
		lf_xmp_node* qual = n->qualifiers[q];
		if (!is_attribute_qualifier(qual->name))
		{
			has_general_qualifiers = true;
		}
		else
		{
			if (dd_string_eq(qual->name, (dd_string)DD_STR("rdf:resource")))
			{
				has_resource_qualifier = true;
			}
			if (!as_rdf_value)
			{
				buf_char(c, w->out, ' ');
				buf_str(c, w->out, qual->name);
				buf_lit(c, w->out, "=\"");
				write_value(c, w, qual->value, true);
				buf_char(c, w->out, '"');
			}
		}
	}

	if (has_general_qualifiers && !as_rdf_value)
	{
		if (has_resource_qualifier)
		{
			ser_fail(c, DD_MALFORMED, "Can't mix rdf:resource and general qualifiers");
			return;
		}

		buf_lit(c, w->out, " rdf:parseType=\"Resource\">");
		write_newline(c, w);

		/* The value as rdf:value first, then the general qualifiers, then the end tag. */
		queue_end_tag(c, n, element_name, indent, true);
		ser_task quals = make_task(task_verbose_qualifiers, n, indent + 1);
		quals.flag = true;
		push_task(c, quals);
		ser_task value = make_task(task_verbose, n, indent + 1);
		value.flag = true;
		push_task(c, value);
		return;
	}

	if (form == 0)
	{
		if (n->options & LF_XMP_VALUE_IS_URI)
		{
			buf_lit(c, w->out, " rdf:resource=\"");
			write_value(c, w, n->value, true);
			buf_lit(c, w->out, "\"/>");
			write_newline(c, w);
			emit_end_tag = false;
		}
		else if (n->value.len == 0)
		{
			buf_lit(c, w->out, "/>");
			write_newline(c, w);
			emit_end_tag = false;
		}
		else
		{
			buf_char(c, w->out, '>');
			write_value(c, w, n->value, false);
			indent_end_tag = false;
		}
	}
	else if (form & LF_XMP_VALUE_IS_ARRAY)
	{
		buf_char(c, w->out, '>');
		write_newline(c, w);
		write_array_tag(c, w, n->options, indent + 1, n->child_count, true);
		queue_array_body(c, n, indent, task_verbose_children, element_name);
		return;
	}
	else if (!has_resource_qualifier)
	{
		if (n->child_count == 0)
		{
			buf_lit(c, w->out, " rdf:parseType=\"Resource\"/>");
			write_newline(c, w);
			emit_end_tag = false;
		}
		else
		{
			buf_lit(c, w->out, " rdf:parseType=\"Resource\">");
			write_newline(c, w);
			queue_end_tag(c, n, element_name, indent, true);
			push_task(c, make_task(task_verbose_children, n, indent + 1));
			return;
		}
	}
	else
	{
		for (size_t k = 0; k < n->child_count; ++k)
		{
			lf_xmp_node* child = n->children[k];
			if (!can_be_attribute(child))
			{
				ser_fail(c, DD_MALFORMED, "Can't mix rdf:resource and complex fields");
				return;
			}
			write_newline(c, w);
			write_indent(c, w, indent + 1);
			buf_char(c, w->out, ' ');
			buf_str(c, w->out, child->name);
			buf_lit(c, w->out, "=\"");
			write_value(c, w, child->value, true);
			buf_char(c, w->out, '"');
		}

		buf_lit(c, w->out, "/>");
		write_newline(c, w);
		emit_end_tag = false;
	}

	if (emit_end_tag)
	{
		queue_end_tag(c, n, element_name, indent, indent_end_tag);
	}
}

/* ---- Compact elements -------------------------------------------------------------------------------------------- */

/* The attributes of the compact form: each child that can be one, written into the start tag. Returns whether every
   child was one. */
static bool compact_attr_props(ser_ctx* c, ser_writer* w, lf_xmp_node* parent, int32_t indent)
{
	bool all_are_attrs = true;

	for (size_t i = 0; i < parent->child_count; ++i)
	{
		lf_xmp_node* prop = parent->children[i];
		if (!can_be_attribute(prop))
		{
			all_are_attrs = false;
			continue;
		}

		write_newline(c, w);
		write_indent(c, w, indent);
		buf_str(c, w->out, prop->name);
		buf_lit(c, w->out, "=\"");
		write_value(c, w, prop->value, true);
		buf_char(c, w->out, '"');
	}

	return all_are_attrs;
}

/* One child of a compact element list, written as an element, and what follows it queued. */
static void compact_child_begin(ser_ctx* c, ser_writer* w, lf_xmp_node* n, int32_t indent)
{
	bool emit_end_tag = true;
	bool indent_end_tag = true;
	const uint32_t form = n->options & LF_XMP_COMPOSITE_MASK;

	dd_string element_name = n->name;
	if (n->name.len != 0 && n->name.p[0] == '[')
	{
		element_name = (dd_string)DD_STR("rdf:li");
	}

	write_indent(c, w, indent);
	buf_char(c, w->out, '<');
	buf_str(c, w->out, element_name);

	bool has_general_qualifiers = false;
	bool has_resource_qualifier = false;

	for (size_t q = 0; q < n->qualifier_count; ++q)
	{
		lf_xmp_node* qual = n->qualifiers[q];
		if (!is_attribute_qualifier(qual->name))
		{
			has_general_qualifiers = true;
		}
		else
		{
			if (dd_string_eq(qual->name, (dd_string)DD_STR("rdf:resource")))
			{
				has_resource_qualifier = true;
			}
			buf_char(c, w->out, ' ');
			buf_str(c, w->out, qual->name);
			buf_lit(c, w->out, "=\"");
			write_value(c, w, qual->value, true);
			buf_char(c, w->out, '"');
		}
	}

	if (has_general_qualifiers)
	{
		buf_lit(c, w->out, " rdf:parseType=\"Resource\">");
		write_newline(c, w);

		queue_end_tag(c, n, element_name, indent, true);
		size_t first = 0;
		if (n->options & LF_XMP_HAS_LANG)
		{
			first = 1;
		}
		ser_task quals = make_task(task_verbose_qualifiers, n, indent + 1);
		quals.index = first;
		quals.flag = false;
		push_task(c, quals);
		ser_task value = make_task(task_verbose, n, indent + 1);
		value.flag = true;
		push_task(c, value);
		return;
	}

	if (form == 0)
	{
		if (n->options & LF_XMP_VALUE_IS_URI)
		{
			buf_lit(c, w->out, " rdf:resource=\"");
			write_value(c, w, n->value, true);
			buf_lit(c, w->out, "\"/>");
			write_newline(c, w);
			emit_end_tag = false;
		}
		else if (n->value.len == 0)
		{
			buf_lit(c, w->out, "/>");
			write_newline(c, w);
			emit_end_tag = false;
		}
		else
		{
			buf_char(c, w->out, '>');
			write_value(c, w, n->value, false);
			indent_end_tag = false;
		}
	}
	else if (form & LF_XMP_VALUE_IS_ARRAY)
	{
		buf_char(c, w->out, '>');
		write_newline(c, w);
		write_array_tag(c, w, n->options, indent + 1, n->child_count, true);
		queue_array_body(c, n, indent, task_compact_children, element_name);
		return;
	}
	else
	{
		bool has_attr_fields = false;
		bool has_elem_fields = false;

		for (size_t k = 0; k < n->child_count; ++k)
		{
			if (can_be_attribute(n->children[k]))
			{
				has_attr_fields = true;
			}
			else
			{
				has_elem_fields = true;
			}
		}

		if (has_resource_qualifier && has_elem_fields)
		{
			ser_fail(c, DD_MALFORMED, "Can't mix rdf:resource qualifier and element fields");
			return;
		}

		if (n->child_count == 0)
		{
			buf_lit(c, w->out, " rdf:parseType=\"Resource\"/>");
			write_newline(c, w);
			emit_end_tag = false;
		}
		else if (!has_elem_fields)
		{
			(void)compact_attr_props(c, w, n, indent + 1);
			buf_lit(c, w->out, "/>");
			write_newline(c, w);
			emit_end_tag = false;
		}
		else if (!has_attr_fields)
		{
			buf_lit(c, w->out, " rdf:parseType=\"Resource\">");
			write_newline(c, w);
			queue_end_tag(c, n, element_name, indent, true);
			push_task(c, make_task(task_compact_children, n, indent + 1));
			return;
		}
		else
		{
			buf_char(c, w->out, '>');
			write_newline(c, w);
			write_indent(c, w, indent + 1);
			buf_lit(c, w->out, "<rdf:Description");
			(void)compact_attr_props(c, w, n, indent + 2);
			buf_char(c, w->out, '>');
			write_newline(c, w);

			queue_end_tag(c, n, element_name, indent, true);
			ser_task close = make_task(task_text_line, n, indent + 1);
			close.name = (dd_string)DD_STR("</rdf:Description>");
			push_task(c, close);
			push_task(c, make_task(task_compact_children, n, indent + 1));
			return;
		}
	}

	if (emit_end_tag)
	{
		queue_end_tag(c, n, element_name, indent, indent_end_tag);
	}
}

/* ---- The task loop ----------------------------------------------------------------------------------------------- */

/* Queues the rest of a list, then the item on top of it, so the item is written before the rest. */
static void queue_list_item(ser_ctx* c, ser_task list, lf_xmp_node* item, size_t next, ser_task_kind item_kind,
                            int32_t indent, bool flag)
{
	list.index = next;
	push_task(c, list);
	ser_task body = make_task(item_kind, item, indent);
	body.flag = flag;
	push_task(c, body);
}

static void run_tasks(ser_ctx* c, ser_writer* w)
{
	while (c->task_count != 0 && !c->failed)
	{
		const ser_task t = c->tasks[--c->task_count];

		switch (t.kind)
		{
		case task_verbose: verbose_begin(c, w, t.node, t.indent, t.flag); break;

		case task_verbose_children:
			if (t.index < t.node->child_count)
			{
				queue_list_item(c, t, t.node->children[t.index], t.index + 1, task_verbose, t.indent, false);
			}
			break;

		case task_verbose_qualifiers:
		{
			size_t i = t.index;
			while (i < t.node->qualifier_count && t.flag && is_attribute_qualifier(t.node->qualifiers[i]->name))
			{
				++i;
			}
			if (i < t.node->qualifier_count)
			{
				queue_list_item(c, t, t.node->qualifiers[i], i + 1, task_verbose, t.indent, false);
			}
			break;
		}

		case task_compact_children:
		{
			size_t i = t.index;
			while (i < t.node->child_count && can_be_attribute(t.node->children[i]))
			{
				++i;
			}
			if (i < t.node->child_count)
			{
				queue_list_item(c, t, t.node->children[i], i + 1, task_compact_child, t.indent, false);
			}
			break;
		}

		case task_compact_child: compact_child_begin(c, w, t.node, t.indent); break;

		case task_array_tag: write_array_tag(c, w, t.options, t.indent, t.size, t.flag); break;

		case task_normalize: ser_normalize(c, t.node); break;

		case task_end_tag:
			if (t.flag)
			{
				write_indent(c, w, t.indent);
			}
			buf_lit(c, w->out, "</");
			buf_str(c, w->out, t.name);
			buf_char(c, w->out, '>');
			write_newline(c, w);
			break;

		case task_text_line:
			write_indent(c, w, t.indent);
			buf_str(c, w->out, t.name);
			write_newline(c, w);
			break;
		}
	}
}

/* ---- Namespaces the output declares
   ------------------------------------------------------------------------------- */

/* Declares a namespace on the outer description, once: "xmlns:prefix=" with the URI as its value. The used prefixes are
   kept as ":prefix:" pieces, so a prefix that is the end of another's never matches it. */
static void declare_one_namespace(ser_ctx* c, ser_writer* w, ser_buf* used, dd_string prefix, dd_string uri,
                                  int32_t indent)
{
	/* ":" + prefix, which the used prefixes are searched for. The prefix already ends with its colon. */
	const dd_slice_u8 bounded = dd_arena_bytes(c->arena, prefix.len + 1);
	if (bounded.p == NULL)
	{
		ser_fail(c, DD_NO_MEMORY, "Out of memory");
		return;
	}
	bounded.p[0] = ':';
	if (prefix.len != 0)
	{
		memcpy(bounded.p + 1, prefix.p, prefix.len);
	}
	if (buf_contains(used, lf_string_make(bounded.p, bounded.len)))
	{
		return;
	}

	write_newline(c, w);
	write_indent(c, w, indent);
	buf_lit(c, w->out, "xmlns:");
	buf_str(c, w->out, prefix);
	if (w->out->len != 0 && w->out->p[w->out->len - 1] == ':')
	{
		w->out->p[w->out->len - 1] = '=';
	}
	else
	{
		buf_char(c, w->out, '=');
	}
	buf_char(c, w->out, '"');
	/* Escaped as any attribute value: the parser decodes one taken from an xmlns attribute. */
	write_value(c, w, uri, true);
	buf_char(c, w->out, '"');

	buf_str(c, used, prefix);
}

static void declare_element_namespace(ser_ctx* c, ser_writer* w, ser_buf* used, dd_string name, int32_t indent)
{
	size_t colon = 0;
	bool found = false;
	for (size_t i = 0; i < name.len; ++i)
	{
		if (name.p[i] == ':')
		{
			colon = i;
			found = true;
			break;
		}
	}
	if (!found)
	{
		return;
	}

	const dd_string prefix = lf_string_sub(name, 0, colon + 1);
	dd_string uri = ser_empty;
	if (!lf_registry_uri(c->meta, prefix, &uri))
	{
		ser_fail(c, DD_MALFORMED, "Unknown namespace prefix in serialization");
		return;
	}
	declare_one_namespace(c, w, used, prefix, uri, indent);
}

/* A node's own namespace declarations: a schema's, or those of a struct's fields. */
static void declare_node_namespaces(ser_ctx* c, ser_writer* w, ser_buf* used, const lf_xmp_node* n, int32_t indent)
{
	if (n->options & LF_XMP_SCHEMA_NODE)
	{
		declare_one_namespace(c, w, used, n->value, n->name, indent);
	}
	else if (n->options & LF_XMP_VALUE_IS_STRUCT)
	{
		for (size_t i = 0; i < n->child_count && !c->failed; ++i)
		{
			declare_element_namespace(c, w, used, n->children[i]->name, indent);
		}
	}
}

/* Pushes a node on the namespace walk's stack, growing it in the arena. */
static bool decl_push(ser_ctx* c, decl_frame** frames, size_t* depth, size_t* cap, const lf_xmp_node* node)
{
	if (*depth == *cap)
	{
		const size_t next_cap = *cap != 0 ? *cap * 2 : 16;
		decl_frame* grown = (decl_frame*)dd_arena_grow(c->arena, *frames, *cap * sizeof **frames,
		                                               next_cap * sizeof **frames, _Alignof(decl_frame));
		if (grown == NULL)
		{
			ser_fail(c, DD_NO_MEMORY, "Out of memory");
			return false;
		}
		*frames = grown;
		*cap = next_cap;
	}
	(*frames)[*depth].node = node;
	(*frames)[*depth].next = 0;
	++*depth;
	return true;
}

/* The namespaces a tree uses, declared in document order: each node's own, then its children's, then its qualifiers'.
   The walk keeps an explicit stack, so the depth of the tree costs no call frames. */
static void declare_used_namespaces(ser_ctx* c, ser_writer* w, ser_buf* used, const lf_xmp_node* root, int32_t indent)
{
	decl_frame* frames = NULL;
	size_t depth = 0;
	size_t cap = 0;

	declare_node_namespaces(c, w, used, root, indent);
	if (!decl_push(c, &frames, &depth, &cap, root))
	{
		return;
	}

	while (depth != 0 && !c->failed)
	{
		decl_frame* f = &frames[depth - 1];
		const lf_xmp_node* n = f->node;
		const size_t total = n->child_count + n->qualifier_count;

		if (f->next >= total)
		{
			--depth;
			continue;
		}

		const size_t k = f->next++;
		const lf_xmp_node* next;

		if (k < n->child_count)
		{
			next = n->children[k];
		}
		else
		{
			next = n->qualifiers[k - n->child_count];
			declare_element_namespace(c, w, used, next->name, indent);
		}

		declare_node_namespaces(c, w, used, next, indent);
		if (!decl_push(c, &frames, &depth, &cap, next))
		{
			return;
		}
	}
}

/* ---- Output ------------------------------------------------------------------------------------------------------ */

/* The outer description's opening tag, and the namespaces each schema uses. */
static void start_outer_description(ser_ctx* c, ser_writer* w, lf_xmp_node* tree, int32_t base_indent)
{
	write_indent(c, w, base_indent + 2);
	buf_lit(c, w->out, "<rdf:Description rdf:about=\"");
	write_value(c, w, tree->name, true);
	buf_char(c, w->out, '"');

	ser_buf used = {NULL, 0, 0};
	buf_lit(c, &used, ":xml:rdf:");
	for (size_t i = 0; i < tree->child_count && !c->failed; ++i)
	{
		declare_used_namespaces(c, w, &used, tree->children[i], base_indent + 4);
	}
}

/* The description's schemas and their properties, in the form asked, and the description's closing tag. */
static void serialize_schemas(ser_ctx* c, ser_writer* w, lf_xmp_node* tree, int32_t base_indent, bool compact)
{
	start_outer_description(c, w, tree, base_indent);
	if (c->failed)
	{
		return;
	}

	if (compact)
	{
		bool all_are_attrs = true;
		for (size_t i = 0; i < tree->child_count; ++i)
		{
			all_are_attrs = compact_attr_props(c, w, tree->children[i], base_indent + 3) && all_are_attrs;
		}

		if (all_are_attrs)
		{
			buf_lit(c, w->out, "/>");
			write_newline(c, w);
			return;
		}

		buf_char(c, w->out, '>');
		write_newline(c, w);
	}
	else
	{
		if (tree->child_count == 0)
		{
			buf_lit(c, w->out, "/>");
			write_newline(c, w);
			return;
		}

		buf_char(c, w->out, '>');
		write_newline(c, w);
	}

	/* The closing line goes last, so it is queued first. The schemas' items go on top of it, in document order. */
	ser_task close = make_task(task_text_line, tree, base_indent + 2);
	close.name = (dd_string)DD_STR("</rdf:Description>");
	push_task(c, close);

	for (size_t i = tree->child_count; i-- > 0;)
	{
		lf_xmp_node* schema = tree->children[i];
		if (compact)
		{
			push_task(c, make_task(task_compact_children, schema, base_indent + 3));
		}
		else
		{
			for (size_t k = schema->child_count; k-- > 0;)
			{
				push_task(c, make_task(task_verbose, schema->children[k], base_indent + 3));
			}
		}
	}

	run_tasks(c, w);
}

/* Adds count spaces, and nothing else, to the output. */
static void add_spaces(ser_ctx* c, ser_buf* b, size_t count)
{
	buf_spaces(c, b, count);
}

bool lf_toolkit_serialize(const lf_xmp_meta* meta, const lf_xmp_serialize_options* options, dd_arena* arena,
                          dd_string* out, dd_error* error)
{
	static const lf_xmp_serialize_options no_options = {0};
	const lf_xmp_serialize_options* o = options != NULL ? options : &no_options;

	dd_string newline = o->newline;
	dd_string indent = o->indent;

	if (o->omit_all_formatting)
	{
		newline = (dd_string)DD_STR(" ");
		indent = ser_empty;
	}
	else
	{
		if (newline.len == 0)
		{
			newline = (dd_string)DD_STR("\n");
		}
		if (indent.len == 0)
		{
			indent = o->use_compact_format ? (dd_string)DD_STR(" ") : (dd_string)DD_STR("   ");
		}
	}

	size_t padding = o->padding;

	ser_ctx ctx;
	memset(&ctx, 0, sizeof ctx);
	ctx.arena = arena;
	ctx.error = error;
	ser_ctx* c = &ctx;

	/* The packet written is a copy in arena, which the alt-text arrays are put in order in. */
	ctx.meta = lf_xmp_meta_in_scratch(arena);
	if (ctx.meta == NULL || lf_xmp_meta_copy(ctx.meta, meta) != DD_OK)
	{
		ser_fail(c, lf_arena_status(arena), "Out of memory");
		return false;
	}
	meta = ctx.meta;

	if (o->exact_packet_length)
	{
		if (o->omit_packet_wrapper)
		{
			ser_fail(c, DD_INVALID_ARGUMENT, "Inconsistent options for exact size serialize");
			return false;
		}
	}
	else if (o->read_only_packet || o->omit_packet_wrapper)
	{
		padding = 0;
	}
	else if (padding == 0)
	{
		padding = 2048;
	}

	if (meta->tree == NULL)
	{
		ser_fail(c, DD_NO_MEMORY, "Out of memory");
		return false;
	}

	ser_buf rdf = {NULL, 0, 0};
	ser_writer rdf_writer = {&rdf, newline, indent};
	buf_lit(c, &rdf, XMP_SER_RDF_START);
	write_newline(c, &rdf_writer);
	serialize_schemas(c, &rdf_writer, meta->tree, o->base_indent, o->use_compact_format);
	write_indent(c, &rdf_writer, o->base_indent + 1);
	buf_lit(c, &rdf, XMP_SER_RDF_END);
	if (c->failed)
	{
		return false;
	}

	ser_buf result = {NULL, 0, 0};
	ser_writer head = {&result, newline, indent};

	if (!o->omit_packet_wrapper)
	{
		write_indent(c, &head, o->base_indent);
		buf_lit(c, &result, XMP_SER_PACKET_HEADER);
		write_newline(c, &head);
	}
	write_indent(c, &head, o->base_indent);
	buf_lit(c, &result, XMP_SER_XMPMETA_START);
	write_newline(c, &head);
	write_indent(c, &head, o->base_indent + 1);
	buf_str(c, &result, lf_string_make(rdf.p, rdf.len));
	write_newline(c, &head);
	write_indent(c, &head, o->base_indent);
	buf_lit(c, &result, XMP_SER_XMPMETA_END);
	write_newline(c, &head);

	ser_buf tail = {NULL, 0, 0};
	if (!o->omit_packet_wrapper)
	{
		ser_writer tail_writer = {&tail, newline, indent};
		write_indent(c, &tail_writer, o->base_indent);
		buf_lit(c, &tail, XMP_SER_PACKET_TRAILER);
		if (o->read_only_packet && tail.len >= 4)
		{
			tail.p[tail.len - 4] = 'r';
		}
	}
	if (c->failed)
	{
		return false;
	}

	if (o->exact_packet_length)
	{
		const size_t minimum = result.len + tail.len;
		if (minimum > padding)
		{
			ser_fail(c, DD_TOO_LARGE, "Can't fit into specified packet size");
			return false;
		}
		padding -= minimum;
	}

	if (padding < newline.len)
	{
		add_spaces(c, &result, padding);
	}
	else if (padding > 0)
	{
		padding -= newline.len;
		while (padding >= 100 + newline.len)
		{
			add_spaces(c, &result, 100);
			buf_str(c, &result, newline);
			padding -= 100 + newline.len;
		}
		add_spaces(c, &result, padding);
		buf_str(c, &result, newline);
	}

	buf_str(c, &result, lf_string_make(tail.p, tail.len));
	if (c->failed)
	{
		return false;
	}

	*out = lf_string_make(result.p, result.len);
	return true;
}

/* The packet's text, packed as the block's string. */
static void layout_text(dd_packer* p, const void* draft)
{
	const dd_string* text = (const dd_string*)draft;
	lf_xmp_text* r = (lf_xmp_text*)dd_packer_at(p, dd_pack_space(p, sizeof *r, _Alignof(lf_xmp_text)));
	const dd_ref ref = dd_pack_string(p, *text);
	if (r != NULL)
	{
		r->text = ref;
	}
}

dd_status lf_xmp_serialize(const lf_xmp_meta* meta, const lf_xmp_serialize_options* options, dd_arena* scratch,
                           dd_pack* pack, const lf_xmp_text** out, dd_error* error)
{
	dd_arena_mark mark;
	dd_string text = {NULL, 0};
	const dd_block* block = NULL;
	dd_error err;
	dd_status status;

	if (meta == NULL || scratch == NULL || pack == NULL || out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the packet, scratch, pack and out must not be null");
	}

	/* What a rejected parse or a failed edit left is never written as though it were the whole packet. */
	if (meta->status.status != DD_OK)
	{
		if (error != NULL)
		{
			*error = meta->status;
		}
		return meta->status.status;
	}

	mark = dd_arena_save(scratch);
	memset(&err, 0, sizeof err);
	if (!lf_toolkit_serialize(meta, options, scratch, &text, &err))
	{
		dd_arena_restore(scratch, mark);
		if (error != NULL)
		{
			*error = err;
		}
		return err.status != DD_OK ? err.status : DD_MALFORMED;
	}

	status = dd_pack_make(layout_text, &text, LF_XMP_TEXT_MAGIC, LF_XMP_TEXT_VERSION, pack, &block);
	dd_arena_restore(scratch, mark);
	if (status != DD_OK)
	{
		return lf_fail(error, status, "the XMP text could not be packed");
	}
	*out = (const lf_xmp_text*)block;
	return DD_OK;
}
