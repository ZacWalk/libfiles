// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The XML layer of the XMP parser. Decodes UTF-8, UTF-16 and UTF-32 input, repairs 8-bit text the way the XMP
// Toolkit does (Windows-1252 bytes and ASCII controls), and builds an XML tree with namespaces resolved against the
// packet's namespace table. Like the toolkit's Expat adapter it stops at the first fault and keeps everything built
// before it. The tree and the parser's own buffers live in the arena it is given. The walk keeps an explicit stack of
// open elements, so nesting costs no call frames.

#include "xmp_internal.h"
#include "text_internal.h"

#include <string.h>

static const uint32_t XML_INVALID_CHAR = 0xFFFFFFFFu;

/* The "not found" index of the search helpers below. */
static const size_t XMP_NPOS_XML = SIZE_MAX;
/* Deeper than any packet a writer makes - a struct in an array in a struct is a dozen - and shallow enough for what
   walks the tree after: the RDF reading and the choice of root each walk it level by level. A crafted packet ten
   thousand deep would otherwise run out of memory for the walk. One level too deep is a fault like any other: what was
   built so far is kept. */
enum
{
	XML_MAX_ELEMENT_DEPTH = 128
};

typedef enum input_encoding
{
	ENC_UTF8,
	ENC_UTF16_BIG,
	ENC_UTF16_LITTLE,
	ENC_UTF32_BIG,
	ENC_UTF32_LITTLE,
} input_encoding;

/* A growable list of nodes in the arena, which keeps its capacity so it can grow by doubling. */
typedef struct xml_list
{
	lf_xml_node** items;
	size_t count;
	size_t cap;
} xml_list;

/* A growable byte buffer in the arena. */
typedef struct xml_buf
{
	uint8_t* p;
	size_t len;
	size_t cap;
} xml_buf;

typedef struct xml_binding
{
	dd_string prefix; /* empty for the default namespace */
	dd_string uri;
} xml_binding;

typedef struct open_element
{
	lf_xml_node* node;
	dd_string qname; /* as written, to match the end tag */
	size_t bindings; /* namespace bindings this element declared */
	xml_list kids;
} open_element;

typedef struct raw_attribute
{
	dd_string qname;
	xml_buf value;
} raw_attribute;

typedef struct xml_parser
{
	lf_xmp_meta* meta; /* whose namespace table the names are resolved against, and the declarations registered in */
	dd_string text;
	size_t pos;
	dd_arena* arena;
	lf_xml_document* doc;
	xml_list root_kids;
	xml_binding* bindings;
	size_t binding_count;
	size_t binding_cap;
	open_element* stack;
	size_t stack_count;
	size_t stack_cap;
	xml_buf pending_text;
} xml_parser;

static const dd_string xml_empty = {NULL, 0};

/* The index of the first byte c of s, or XMP_NPOS_XML. */
static size_t find_byte_xml(dd_string s, uint8_t c)
{
	for (size_t i = 0; i < s.len; ++i)
	{
		if (s.p[i] == c)
		{
			return i;
		}
	}
	return XMP_NPOS_XML;
}

/* The index of the first '<' or '&' of s at or after from, or XMP_NPOS_XML. */
static size_t find_markup_xml(dd_string s, size_t from)
{
	for (size_t i = from; i < s.len; ++i)
	{
		if (s.p[i] == '<' || s.p[i] == '&')
		{
			return i;
		}
	}
	return XMP_NPOS_XML;
}

/* Whether s holds needle. */
static bool xml_contains(dd_string s, dd_string needle)
{
	if (needle.len == 0)
	{
		return true;
	}
	for (size_t i = 0; i + needle.len <= s.len; ++i)
	{
		if (memcmp(s.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

static bool xml_is_space(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static bool xml_is_name_start(uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
}

static bool xml_is_name_char(uint8_t c)
{
	return xml_is_name_start(c) || (c >= '0' && c <= '9') || c == '-' || c == '.';
}

/* The `dc` namespace early Flash wrote into SWF files. */
static dd_string fix_dc_uri(dd_string uri)
{
	return dd_string_eq(uri, (dd_string)DD_STR("http://purl.org/dc/1.1/")) ? LF_XMP_NS_DC : uri;
}

/* The toolkit's guess, which needs only the first bytes: the first character must be U+FEFF or ASCII, and U+0000 is not
   allowed. */
static input_encoding determine_encoding(dd_view_u8 bytes)
{
	const uint8_t* b = bytes.p;
	const size_t length = bytes.len;
	if (length < 2)
	{
		return ENC_UTF8;
	}

	if (b[0] == 0)
	{
		if (length < 4 || b[1] != 0)
		{
			return ENC_UTF16_BIG;
		}
		return ENC_UTF32_BIG;
	}

	if (b[0] < 0x80)
	{
		if (b[1] != 0)
		{
			return ENC_UTF8;
		}
		if (length < 4 || b[2] != 0)
		{
			return ENC_UTF16_LITTLE;
		}
		return ENC_UTF32_LITTLE;
	}

	if (b[0] == 0xEF)
	{
		return ENC_UTF8;
	}
	if (b[0] == 0xFE)
	{
		return ENC_UTF16_BIG;
	}
	if (length < 4 || b[2] != 0)
	{
		return ENC_UTF16_LITTLE;
	}
	return ENC_UTF32_LITTLE;
}

/* A growable buffer's storage for n more bytes, grown in the arena; false when it is refused. */
static bool xml_buf_reserve(dd_arena* arena, xml_buf* buf, size_t extra)
{
	size_t need;
	if (!dd_add_size(buf->len, extra, &need))
	{
		return false;
	}
	if (need <= buf->cap)
	{
		return true;
	}

	size_t next_cap = buf->cap != 0 ? buf->cap : 32;
	while (next_cap < need)
	{
		if (!dd_mul_size(next_cap, 2, &next_cap))
		{
			return false;
		}
	}

	uint8_t* grown = (uint8_t*)dd_arena_grow(arena, buf->p, buf->cap, next_cap, 1);
	if (grown == NULL)
	{
		return false;
	}
	buf->p = grown;
	buf->cap = next_cap;
	return true;
}

static bool xml_buf_add(dd_arena* arena, xml_buf* buf, const uint8_t* bytes, size_t n)
{
	if (!xml_buf_reserve(arena, buf, n))
	{
		return false;
	}
	if (n != 0)
	{
		memcpy(buf->p + buf->len, bytes, n);
	}
	buf->len += n;
	return true;
}

static bool xml_buf_add_char(dd_arena* arena, xml_buf* buf, uint8_t c)
{
	return xml_buf_add(arena, buf, &c, 1);
}

static bool xml_buf_add_cp(dd_arena* arena, xml_buf* buf, uint32_t cp)
{
	uint8_t encoded[4];
	const size_t n = lf_text_put_utf8(encoded, cp);
	return xml_buf_add(arena, buf, encoded, n);
}

static bool xml_list_push(dd_arena* arena, xml_list* list, lf_xml_node* node)
{
	if (list->count == list->cap)
	{
		const size_t next_cap = list->cap != 0 ? list->cap * 2 : 4;
		lf_xml_node** grown = (lf_xml_node**)dd_arena_grow(arena, list->items, list->cap * sizeof(lf_xml_node*),
		                                                   next_cap * sizeof(lf_xml_node*), _Alignof(lf_xml_node*));
		if (grown == NULL)
		{
			return false;
		}
		list->items = grown;
		list->cap = next_cap;
	}
	list->items[list->count++] = node;
	return true;
}

/* The list's nodes as an array of exactly its size in the arena; null when it is empty. */
static lf_xml_node** xml_list_finish(dd_arena* arena, const xml_list* list, size_t* count, bool* ok)
{
	*count = list->count;
	if (list->count == 0)
	{
		return NULL;
	}
	lf_xml_node** array = (lf_xml_node**)dd_arena_array(arena, list->count, sizeof(lf_xml_node*),
	                                                    _Alignof(lf_xml_node*));
	if (array == NULL)
	{
		*ok = false;
		return NULL;
	}
	memcpy(array, list->items, list->count * sizeof(lf_xml_node*));
	return array;
}

/* Decodes one UTF-8 sequence strictly, as Expat reads its input. Returns XML_INVALID_CHAR for a malformed one, which
   leaves i where it was. */
static uint32_t decode_utf8(const uint8_t* b, size_t size, size_t* i)
{
	const size_t at = *i;
	const uint8_t c = b[at];

	if (c < 0x80)
	{
		*i = at + 1;
		return c;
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
		return XML_INVALID_CHAR;
	}

	if (count > size - at)
	{
		return XML_INVALID_CHAR;
	}

	for (size_t k = 1; k < count; ++k)
	{
		const uint8_t cc = b[at + k];
		if ((cc & 0xC0) != 0x80)
		{
			return XML_INVALID_CHAR;
		}
		cp = (cp << 6) | (cc & 0x3F);
	}

	static const uint32_t minimum[] = {0, 0, 0x80, 0x800, 0x10000};
	if (cp < minimum[count] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
	{
		return XML_INVALID_CHAR;
	}

	*i = at + count;
	return cp;
}

static bool is_xml_char(uint32_t cp)
{
	if (cp < 0x20)
	{
		return cp == 0x09 || cp == 0x0A || cp == 0x0D;
	}
	if (cp <= 0xD7FF)
	{
		return true;
	}
	if (cp < 0xE000)
	{
		return false;
	}
	if (cp <= 0xFFFD)
	{
		return true;
	}
	return cp >= 0x10000 && cp <= 0x10FFFF;
}

/* Expat stops at the first character that is not legal XML. Data before it is still delivered, so cutting the text
   there gives the same tree. The length of the text before that character. */
static size_t legal_prefix_length(dd_string text)
{
	size_t i = 0;

	while (i < text.len)
	{
		const uint8_t c = text.p[i];

		if (c >= 0x20 && c < 0x80)
		{
			++i;
			continue;
		}

		const size_t start = i;
		const uint32_t cp = decode_utf8(text.p, text.len, &i);
		if (cp == XML_INVALID_CHAR || !is_xml_char(cp))
		{
			return start;
		}
	}

	return text.len;
}

/* The character a UTF-16 unit at i stands for, with the byte order it is written in. */
static uint32_t unit_at(const uint8_t* b, size_t i, bool big)
{
	return big ? (uint32_t)((b[i] << 8) | b[i + 1]) : (uint32_t)(b[i] | (b[i + 1] << 8));
}

/* UTF-16 and UTF-32 reach Expat unrepaired, so a malformed unit ends the document there. The result is in the arena. */
static dd_string transcode_wide(dd_arena* arena, dd_view_u8 bytes, input_encoding encoding, bool* ok)
{
	const size_t size = bytes.len;
	const uint8_t* b = bytes.p;
	size_t cap;
	if (!dd_mul_size(size, 2, &cap) || !dd_add_size(cap, 4, &cap))
	{
		*ok = false;
		return xml_empty;
	}

	uint8_t* out = (uint8_t*)dd_arena_alloc_uninit(arena, cap, 1);
	if (out == NULL)
	{
		*ok = false;
		return xml_empty;
	}

	size_t n = 0;

	if (encoding == ENC_UTF16_BIG || encoding == ENC_UTF16_LITTLE)
	{
		const bool big = encoding == ENC_UTF16_BIG;

		for (size_t i = 0; i + 1 < size; i += 2)
		{
			uint32_t cp = unit_at(b, i, big);

			if (cp >= 0xD800 && cp <= 0xDBFF)
			{
				if (i + 3 >= size)
				{
					break;
				}
				const uint32_t low = unit_at(b, i + 2, big);
				if (low < 0xDC00 || low > 0xDFFF)
				{
					break;
				}
				cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
				i += 2;
			}
			else if (cp >= 0xDC00 && cp <= 0xDFFF)
			{
				break;
			}

			n += lf_text_put_utf8(out + n, cp);
		}
	}
	else
	{
		const bool big = encoding == ENC_UTF32_BIG;

		for (size_t i = 0; i + 3 < size; i += 4)
		{
			const uint32_t cp = big ? ((uint32_t)b[i] << 24) | ((uint32_t)b[i + 1] << 16) | ((uint32_t)b[i + 2] << 8) |
			                              b[i + 3]
			                        : b[i] | ((uint32_t)b[i + 1] << 8) | ((uint32_t)b[i + 2] << 16) |
			                              ((uint32_t)b[i + 3] << 24);
			if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
			{
				break;
			}
			n += lf_text_put_utf8(out + n, cp);
		}
	}

	return lf_string_make(out, n);
}

/* Counts a multi-byte sequence the toolkit's loose way: high bits of the lead byte, then that many continuation bytes.
   Zero for an invalid sequence, negative for one cut off by the end. */
static int32_t count_utf8(const uint8_t* b, size_t i, size_t size)
{
	const uint8_t lead_byte = b[i];
	if ((lead_byte & 0xC0) != 0xC0)
	{
		return 0;
	}

	int32_t count = 2;
	for (uint8_t lead = (uint8_t)(lead_byte << 2); (lead & 0x80) != 0; lead = (uint8_t)(lead << 1))
	{
		++count;
	}

	if ((size_t)count > size - i)
	{
		return -count;
	}

	for (int32_t k = 1; k < count; ++k)
	{
		if ((b[i + (size_t)k] & 0xC0) != 0x80)
		{
			return 0;
		}
	}

	return count;
}

/* "&#x1F;" style escapes of the controls Expat refuses. Returns their length, 0 for anything else. The toolkit also
   blanks two-digit escapes of ordinary characters, so "&#xA9;" reads as a space there; only real controls are replaced
   here. */
static size_t count_control_escape(const uint8_t* b, size_t i, size_t size)
{
	if (size - i < 5)
	{
		return 0;
	}
	if (b[i + 1] != '#' || b[i + 2] != 'x')
	{
		return 0;
	}

	uint32_t value = 0;
	size_t p = i + 3;

	for (uint32_t digits = 0; digits < 2 && p < size; ++digits)
	{
		const uint8_t c = b[p];
		if (c >= '0' && c <= '9')
		{
			value = (value << 4) + (uint32_t)(c - '0');
		}
		else if (c >= 'A' && c <= 'F')
		{
			value = (value << 4) + (uint32_t)(c - 'A' + 10);
		}
		else if (c >= 'a' && c <= 'f')
		{
			value = (value << 4) + (uint32_t)(c - 'a' + 10);
		}
		else
		{
			break;
		}
		++p;
	}

	if (p >= size || b[p] != ';')
	{
		return 0;
	}
	const size_t length = p - i + 1;
	if (length < 5)
	{
		return 0;
	}
	if (value == 0x09 || value == 0x0A || value == 0x0D)
	{
		return 0;
	}
	if (value >= 0x20 && value != 0x7F)
	{
		return 0;
	}
	return length;
}

/* 8-bit input may be Latin-1 rather than UTF-8 and may hold raw ASCII controls, neither of which XML allows. Invalid
   UTF-8 bytes are taken as Windows-1252, controls other than tab, LF and CR become spaces, as do numeric escapes of
   them. The toolkit ends the input with a space, which can show up at the end of a truncated value. */
static dd_string repair_utf8(dd_arena* arena, dd_view_u8 bytes, bool* ok)
{
	const size_t size = bytes.len;
	const uint8_t* b = bytes.p;
	/* A byte taken as Windows-1252 can become three bytes of UTF-8 (0x80 is U+20AC), and a space ends the text. */
	size_t cap;
	if (!dd_mul_size(size, 3, &cap) || !dd_add_size(cap, 1, &cap))
	{
		*ok = false;
		return xml_empty;
	}

	uint8_t* out = (uint8_t*)dd_arena_alloc_uninit(arena, cap, 1);
	if (out == NULL)
	{
		*ok = false;
		return xml_empty;
	}

	size_t n = 0;
	size_t i = 0;

	while (i < size)
	{
		const uint8_t c = b[i];

		if (c >= 0x20 && c <= 0x7E && c != '&')
		{
			out[n++] = c;
			++i;
		}
		else if (c >= 0x80)
		{
			const int32_t length = count_utf8(b, i, size);

			if (length > 0)
			{
				memcpy(out + n, b + i, (size_t)length);
				n += (size_t)length;
				i += (size_t)length;
			}
			else
			{
				uint32_t cp = lf_text_windows_1252(c);
				if (cp >= 0x80 && cp < 0xA0)
				{
					cp = ' ';
				}
				n += lf_text_put_utf8(out + n, cp);
				++i;
			}
		}
		else if (c < 0x20 || c == 0x7F)
		{
			out[n++] = (c == 0x09 || c == 0x0A || c == 0x0D) ? c : ' ';
			++i;
		}
		else
		{
			const size_t escape = count_control_escape(b, i, size);

			if (escape > 0)
			{
				out[n++] = ' ';
				i += escape;
			}
			else
			{
				out[n++] = '&';
				++i;
			}
		}
	}

	out[n++] = ' ';
	return lf_string_make(out, n);
}

/* ---- The parser -------------------------------------------------------------------------------------------------- */

static bool parser_at_end(const xml_parser* p)
{
	return p->pos >= p->text.len;
}

static bool parser_starts_with(const xml_parser* p, const char* s)
{
	const size_t n = strlen(s);
	return p->text.len - p->pos >= n && memcmp(p->text.p + p->pos, s, n) == 0;
}

/* The index of the first occurrence of s at or after from, or XMP_NPOS. */
static size_t parser_find(const xml_parser* p, const char* s, size_t from)
{
	const size_t n = strlen(s);
	if (n == 0 || p->text.len < n)
	{
		return XMP_NPOS_XML;
	}
	for (size_t i = from; i + n <= p->text.len; ++i)
	{
		if (p->text.p[i] == (uint8_t)s[0] && memcmp(p->text.p + i, s, n) == 0)
		{
			return i;
		}
	}
	return XMP_NPOS_XML;
}

static size_t parser_find_byte(const xml_parser* p, uint8_t c, size_t from)
{
	for (size_t i = from; i < p->text.len; ++i)
	{
		if (p->text.p[i] == c)
		{
			return i;
		}
	}
	return XMP_NPOS_XML;
}

static void parser_skip_space(xml_parser* p)
{
	while (!parser_at_end(p) && xml_is_space(p->text.p[p->pos]))
	{
		++p->pos;
	}
}

static open_element* parser_top(xml_parser* p)
{
	return p->stack_count != 0 ? &p->stack[p->stack_count - 1] : NULL;
}

static lf_xml_node* parser_current(xml_parser* p)
{
	const open_element* top = parser_top(p);
	return top != NULL ? top->node : &p->doc->root;
}

static bool parser_current_add(xml_parser* p, lf_xml_node* child)
{
	open_element* top = parser_top(p);
	return xml_list_push(p->arena, top != NULL ? &top->kids : &p->root_kids, child);
}

static lf_xml_node* parser_new_node(xml_parser* p, uint32_t kind, lf_xml_node* parent)
{
	lf_xml_node* node = (lf_xml_node*)dd_arena_alloc(p->arena, sizeof *node, _Alignof(lf_xml_node));
	if (node == NULL)
	{
		return NULL;
	}
	node->kind = kind;
	node->parent = parent;
	return node;
}

/* A string of the arena's bytes, a copy of the text. */
static bool parser_copy(xml_parser* p, dd_string s, dd_string* out)
{
	const dd_string copy = dd_arena_string(p->arena, s);
	if (copy.p == NULL)
	{
		return false;
	}
	*out = copy;
	return true;
}

static bool parser_flush_text(xml_parser* p)
{
	if (p->pending_text.len == 0)
	{
		return true;
	}

	lf_xml_node* parent_node = parser_current(p);
	lf_xml_node* text = parser_new_node(p, LF_XML_TEXT, parent_node);
	if (text == NULL)
	{
		return false;
	}
	if (!parser_copy(p, lf_string_make(p->pending_text.p, p->pending_text.len), &text->value))
	{
		return false;
	}
	if (!parser_current_add(p, text))
	{
		return false;
	}
	p->pending_text.len = 0;
	return true;
}

/* Before the root: an XML declaration, comments, processing instructions, a DOCTYPE and white space. */
static bool parser_comment(xml_parser* p)
{
	const size_t start = p->pos + 4;
	const size_t end = parser_find(p, "--", start);
	if (end == XMP_NPOS_XML)
	{
		return false;
	}
	if (end + 2 >= p->text.len || p->text.p[end + 2] != '>')
	{
		return false; /* "--" inside a comment. */
	}
	p->pos = end + 3;
	return true;
}

static bool parser_processing_instruction(xml_parser* p, bool in_content)
{
	size_t cur = p->pos + 2;
	const size_t target_start = cur;
	if (cur >= p->text.len || !xml_is_name_start(p->text.p[cur]))
	{
		return false;
	}
	while (cur < p->text.len && (xml_is_name_char(p->text.p[cur]) || p->text.p[cur] == ':'))
	{
		++cur;
	}
	const dd_string target = lf_string_sub(p->text, target_start, cur - target_start);

	/* A reserved target, or a misplaced XML declaration. */
	if (target.len == 3 && (target.p[0] | 0x20) == 'x' && (target.p[1] | 0x20) == 'm' && (target.p[2] | 0x20) == 'l')
	{
		return false;
	}

	const size_t end = parser_find(p, "?>", cur);
	if (end == XMP_NPOS_XML)
	{
		return false;
	}

	size_t data_start = cur;
	if (data_start < end)
	{
		if (!xml_is_space(p->text.p[data_start]))
		{
			return false;
		}
		while (data_start < end && xml_is_space(p->text.p[data_start]))
		{
			++data_start;
		}
	}

	p->pos = end + 2;

	if (dd_string_eq(target, (dd_string)DD_STR("xpacket")))
	{
		if (in_content && !parser_flush_text(p))
		{
			return false;
		}
		lf_xml_node* parent_node = parser_current(p);
		lf_xml_node* pi = parser_new_node(p, LF_XML_PROCESSING_INSTRUCTION, parent_node);
		if (pi == NULL)
		{
			return false;
		}
		pi->name = (dd_string)DD_STR("xpacket");
		pi->value = lf_string_sub(p->text, data_start, end - data_start);
		if (!parser_current_add(p, pi))
		{
			return false;
		}
	}

	return true;
}

/* The DOCTYPE and any internal subset are skipped. Entities they declare are therefore undefined, a difference from
   Expat that no XMP writer is known to exercise. */
static bool parser_doctype(xml_parser* p)
{
	size_t cur = p->pos + 9;
	int32_t depth = 0;

	while (cur < p->text.len)
	{
		const uint8_t c = p->text.p[cur];

		if (c == '"' || c == '\'')
		{
			const size_t close = parser_find_byte(p, c, cur + 1);
			if (close == XMP_NPOS_XML)
			{
				return false;
			}
			cur = close + 1;
			continue;
		}

		if (c == '[')
		{
			++depth;
		}
		else if (c == ']')
		{
			--depth;
		}
		else if (c == '>' && depth <= 0)
		{
			p->pos = cur + 1;
			return true;
		}

		++cur;
	}

	return false;
}

/* The prolog: an XML declaration, comments, processing instructions, a DOCTYPE and white space, up to the root
   element. */
static bool parser_prolog(xml_parser* p)
{
	if (parser_starts_with(p, "<?xml") && p->pos + 5 < p->text.len && xml_is_space(p->text.p[p->pos + 5]))
	{
		const size_t end = parser_find(p, "?>", p->pos);
		if (end == XMP_NPOS_XML)
		{
			return false;
		}
		p->pos = end + 2;
	}

	while (true)
	{
		parser_skip_space(p);
		if (parser_at_end(p))
		{
			return false; /* No element found. */
		}
		if (parser_starts_with(p, "<!--"))
		{
			if (!parser_comment(p))
			{
				return false;
			}
		}
		else if (parser_starts_with(p, "<?"))
		{
			if (!parser_processing_instruction(p, false))
			{
				return false;
			}
		}
		else if (parser_starts_with(p, "<!DOCTYPE"))
		{
			if (!parser_doctype(p))
			{
				return false;
			}
		}
		else if (p->text.p[p->pos] == '<')
		{
			return true;
		}
		else
		{
			return false; /* Text before the root. */
		}
	}
}

/* A qualified name: a name, and at most one colon, which must be followed by a name. The name is a view of the text. */
static bool parser_read_qname(xml_parser* p, dd_string* qname)
{
	const size_t start = p->pos;
	if (parser_at_end(p) || !xml_is_name_start(p->text.p[p->pos]))
	{
		return false;
	}
	uint32_t colons = 0;

	while (!parser_at_end(p))
	{
		const uint8_t c = p->text.p[p->pos];
		if (c == ':')
		{
			++colons;
			++p->pos;
			if (parser_at_end(p) || !xml_is_name_start(p->text.p[p->pos]))
			{
				return false;
			}
			continue;
		}
		if (!xml_is_name_char(c))
		{
			break;
		}
		++p->pos;
	}

	if (colons > 1)
	{
		return false;
	}
	*qname = lf_string_sub(p->text, start, p->pos - start);
	return true;
}

/* Character and entity references. Only the five predefined entities exist. Appends what the reference stands for to
   out. */
static bool parser_read_reference(xml_parser* p, xml_buf* out)
{
	const size_t end = parser_find_byte(p, ';', p->pos);
	if (end == XMP_NPOS_XML)
	{
		return false;
	}
	const dd_string body = lf_string_sub(p->text, p->pos + 1, end - p->pos - 1);
	p->pos = end + 1;

	if (body.len != 0 && body.p[0] == '#')
	{
		uint32_t cp = 0;
		const bool hex = body.len > 1 && body.p[1] == 'x';
		const dd_string digits = lf_string_sub(body, hex ? 2 : 1, body.len - (hex ? 2 : 1));
		if (digits.len == 0 || digits.len > 8)
		{
			return false;
		}

		for (size_t i = 0; i < digits.len; ++i)
		{
			const uint8_t c = digits.p[i];
			uint32_t d;
			if (c >= '0' && c <= '9')
			{
				d = (uint32_t)(c - '0');
			}
			else if (hex && c >= 'a' && c <= 'f')
			{
				d = (uint32_t)(c - 'a' + 10);
			}
			else if (hex && c >= 'A' && c <= 'F')
			{
				d = (uint32_t)(c - 'A' + 10);
			}
			else
			{
				return false;
			}
			cp = cp * (hex ? 16u : 10u) + d;
			if (cp > 0x10FFFF)
			{
				return false;
			}
		}

		if (!is_xml_char(cp))
		{
			return false;
		}
		return xml_buf_add_cp(p->arena, out, cp);
	}

	uint8_t c;
	if (dd_string_eq(body, (dd_string)DD_STR("lt")))
	{
		c = '<';
	}
	else if (dd_string_eq(body, (dd_string)DD_STR("gt")))
	{
		c = '>';
	}
	else if (dd_string_eq(body, (dd_string)DD_STR("amp")))
	{
		c = '&';
	}
	else if (dd_string_eq(body, (dd_string)DD_STR("apos")))
	{
		c = '\'';
	}
	else if (dd_string_eq(body, (dd_string)DD_STR("quot")))
	{
		c = '"';
	}
	else
	{
		return false;
	}

	return xml_buf_add_char(p->arena, out, c);
}

/* An attribute's quoted value, its references decoded and its white space made spaces, into out. */
static bool parser_read_attribute_value(xml_parser* p, xml_buf* out)
{
	if (parser_at_end(p))
	{
		return false;
	}
	const uint8_t quote = p->text.p[p->pos];
	if (quote != '"' && quote != '\'')
	{
		return false;
	}
	++p->pos;

	while (true)
	{
		if (parser_at_end(p))
		{
			return false;
		}
		const uint8_t c = p->text.p[p->pos];

		if (c == quote)
		{
			++p->pos;
			return true;
		}

		if (c == '<')
		{
			return false;
		}

		if (c == '&')
		{
			if (!parser_read_reference(p, out))
			{
				return false;
			}
			continue;
		}

		if (c == '\r')
		{
			if (!xml_buf_add_char(p->arena, out, ' '))
			{
				return false;
			}
			++p->pos;
			if (!parser_at_end(p) && p->text.p[p->pos] == '\n')
			{
				++p->pos;
			}
			continue;
		}

		if (!xml_buf_add_char(p->arena, out, (c == '\n' || c == '\t') ? ' ' : c))
		{
			return false;
		}
		++p->pos;
	}
}

/* The namespace URI a prefix is bound to, the last binding of it; null when there is none. */
static const dd_string* parser_lookup_binding(const xml_parser* p, dd_string prefix)
{
	for (size_t i = p->binding_count; i-- > 0;)
	{
		if (dd_string_eq(p->bindings[i].prefix, prefix))
		{
			return &p->bindings[i].uri;
		}
	}
	return NULL;
}

/* The toolkit names nodes by the registered prefix of their URI, not the prefix in the text. */
static bool parser_set_qualified_name(xml_parser* p, lf_xml_node* node, dd_string uri, dd_string local)
{
	node->ns = fix_dc_uri(uri);
	dd_string prefix = xml_empty;
	(void)lf_registry_prefix(p->meta, node->ns, &prefix);

	if (prefix.len == 0)
	{
		node->name = local;
		return true;
	}

	const dd_slice_u8 name = dd_arena_bytes(p->arena, prefix.len + local.len);
	if (name.p == NULL && prefix.len + local.len != 0)
	{
		return false;
	}
	if (prefix.len != 0)
	{
		memcpy(name.p, prefix.p, prefix.len);
	}
	if (local.len != 0)
	{
		memcpy(name.p + prefix.len, local.p, local.len);
	}
	node->name = lf_string_make(name.p, name.len);
	return true;
}

/* A compatibility hack the toolkit applies: an unqualified "about" or "ID" under rdf:Description is rdf:about or
   rdf:ID. */
static void parser_qualify_rdf_description_term(lf_xml_node* node, const lf_xml_node* parent)
{
	if (parent == NULL || !dd_string_eq(parent->name, (dd_string)DD_STR("rdf:Description")))
	{
		return;
	}

	if (dd_string_eq(node->name, (dd_string)DD_STR("about")))
	{
		node->ns = LF_XMP_NS_RDF;
		node->name = (dd_string)DD_STR("rdf:about");
	}
	else if (dd_string_eq(node->name, (dd_string)DD_STR("ID")))
	{
		node->ns = LF_XMP_NS_RDF;
		node->name = (dd_string)DD_STR("rdf:ID");
	}
}

/* Splits a qualified name into its prefix (empty when it has none) and its local name. */
static void split_qname(dd_string name, dd_string* prefix, dd_string* local)
{
	const size_t colon = find_byte_xml(name, ':');
	if (colon == XMP_NPOS_XML)
	{
		*prefix = xml_empty;
		*local = name;
	}
	else
	{
		*prefix = lf_string_sub(name, 0, colon);
		*local = lf_string_sub(name, colon + 1, name.len - colon - 1);
	}
}

static bool parser_unwind(xml_parser* p, size_t bindings_before)
{
	p->binding_count = bindings_before;
	return false;
}

static bool parser_push_binding(xml_parser* p, dd_string prefix, dd_string uri)
{
	if (p->binding_count == p->binding_cap)
	{
		const size_t next_cap = p->binding_cap != 0 ? p->binding_cap * 2 : 8;
		xml_binding* grown = (xml_binding*)dd_arena_grow(p->arena, p->bindings, p->binding_cap * sizeof(xml_binding),
		                                                 next_cap * sizeof(xml_binding), _Alignof(xml_binding));
		if (grown == NULL)
		{
			return false;
		}
		p->bindings = grown;
		p->binding_cap = next_cap;
	}
	p->bindings[p->binding_count].prefix = prefix;
	p->bindings[p->binding_count].uri = uri;
	++p->binding_count;
	return true;
}

static bool parser_push_element(xml_parser* p, open_element entry)
{
	if (p->stack_count == p->stack_cap)
	{
		const size_t next_cap = p->stack_cap != 0 ? p->stack_cap * 2 : 16;
		open_element* grown = (open_element*)dd_arena_grow(p->arena, p->stack, p->stack_cap * sizeof(open_element),
		                                                   next_cap * sizeof(open_element), _Alignof(open_element));
		if (grown == NULL)
		{
			return false;
		}
		p->stack = grown;
		p->stack_cap = next_cap;
	}
	p->stack[p->stack_count++] = entry;
	return true;
}

/* An attribute's raw form, before the element's namespaces are known: its name and its decoded value. */
static bool parser_start_tag(xml_parser* p)
{
	/* One level too deep is a fault like any other: what was built so far is kept. */
	if (p->stack_count >= XML_MAX_ELEMENT_DEPTH)
	{
		return false;
	}

	++p->pos; /* '<' */
	dd_string qname = xml_empty;
	if (!parser_read_qname(p, &qname))
	{
		return false;
	}

	raw_attribute* raw = NULL;
	size_t raw_count = 0;
	size_t raw_cap = 0;
	bool self_closing = false;

	while (true)
	{
		const size_t before_space = p->pos;
		parser_skip_space(p);
		if (parser_at_end(p))
		{
			return false;
		}

		if (p->text.p[p->pos] == '>')
		{
			++p->pos;
			break;
		}

		if (parser_starts_with(p, "/>"))
		{
			p->pos += 2;
			self_closing = true;
			break;
		}

		if (p->pos == before_space)
		{
			return false; /* Attributes need white space between them. */
		}

		if (raw_count == raw_cap)
		{
			const size_t next_cap = raw_cap != 0 ? raw_cap * 2 : 4;
			raw_attribute* grown = (raw_attribute*)dd_arena_grow(p->arena, raw, raw_cap * sizeof *raw,
			                                                     next_cap * sizeof *raw, _Alignof(raw_attribute));
			if (grown == NULL)
			{
				return false;
			}
			raw = grown;
			raw_cap = next_cap;
		}

		raw_attribute* attr = &raw[raw_count];
		memset(attr, 0, sizeof *attr);
		if (!parser_read_qname(p, &attr->qname))
		{
			return false;
		}
		parser_skip_space(p);
		if (parser_at_end(p) || p->text.p[p->pos] != '=')
		{
			return false;
		}
		++p->pos;
		parser_skip_space(p);
		if (!parser_read_attribute_value(p, &attr->value))
		{
			return false;
		}

		for (size_t i = 0; i < raw_count; ++i)
		{
			if (dd_string_eq(raw[i].qname, attr->qname))
			{
				return false;
			}
		}

		++raw_count;
	}

	/* The start tag is complete, so this is the point where Expat reports it: namespace declarations first, in order,
	   then the element. */
	const size_t bindings_before = p->binding_count;

	for (size_t i = 0; i < raw_count; ++i)
	{
		const raw_attribute* attr = &raw[i];
		const dd_string value = lf_string_make(attr->value.p, attr->value.len);
		dd_string prefix = xml_empty;

		if (dd_string_eq(attr->qname, (dd_string)DD_STR("xmlns")))
		{
			prefix = xml_empty;
		}
		else if (attr->qname.len >= 6 && memcmp(attr->qname.p, "xmlns:", 6) == 0)
		{
			prefix = lf_string_sub(attr->qname, 6, attr->qname.len - 6);
			if (value.len == 0)
			{
				return false; /* A prefix cannot be undeclared. */
			}
			if (dd_string_eq(prefix, (dd_string)DD_STR("xmlns")))
			{
				return false;
			}
			if (dd_string_eq(prefix, (dd_string)DD_STR("xml")) && !dd_string_eq(value, LF_XMP_NS_XML))
			{
				return false;
			}
		}
		else
		{
			continue;
		}

		if (!parser_push_binding(p, prefix, value))
		{
			return false;
		}

		if (value.len != 0)
		{
			(void)lf_xmp_register_namespace(p->meta, fix_dc_uri(value),
			                                prefix.len == 0 ? (dd_string)DD_STR("_dflt_") : prefix);
		}
	}

	lf_xml_node* parent_node = parser_current(p);
	lf_xml_node* element = parser_new_node(p, LF_XML_ELEMENT, parent_node);
	if (element == NULL)
	{
		return false;
	}

	dd_string prefix = xml_empty;
	dd_string local = xml_empty;
	split_qname(qname, &prefix, &local);

	if (prefix.len != 0)
	{
		if (dd_string_eq(prefix, (dd_string)DD_STR("xmlns")))
		{
			return parser_unwind(p, bindings_before);
		}
		const dd_string* uri = parser_lookup_binding(p, prefix);
		if (uri == NULL)
		{
			return parser_unwind(p, bindings_before);
		}
		if (!parser_set_qualified_name(p, element, *uri, local))
		{
			return false;
		}
	}
	else
	{
		const dd_string* uri = parser_lookup_binding(p, xml_empty);
		if (uri != NULL && uri->len != 0)
		{
			if (!parser_set_qualified_name(p, element, *uri, local))
			{
				return false;
			}
		}
		else
		{
			element->name = local;
			parser_qualify_rdf_description_term(element, parent_node);
		}
	}

	/* The attributes, each with its expanded name, which two may not share. */
	xml_list attrs = {NULL, 0, 0};
	dd_string* seen_ns = NULL;
	dd_string* seen_name = NULL;
	size_t seen_count = 0;
	size_t seen_cap = 0;

	for (size_t i = 0; i < raw_count; ++i)
	{
		raw_attribute* attr = &raw[i];
		if (dd_string_eq(attr->qname, (dd_string)DD_STR("xmlns")) ||
		    (attr->qname.len >= 6 && memcmp(attr->qname.p, "xmlns:", 6) == 0))
		{
			continue;
		}

		lf_xml_node* node = parser_new_node(p, LF_XML_ATTRIBUTE, element);
		if (node == NULL)
		{
			return false;
		}

		split_qname(attr->qname, &prefix, &local);

		if (prefix.len != 0)
		{
			const dd_string* uri = parser_lookup_binding(p, prefix);
			if (uri == NULL)
			{
				return parser_unwind(p, bindings_before);
			}
			if (!parser_set_qualified_name(p, node, *uri, local))
			{
				return false;
			}
		}
		else
		{
			node->name = local;
			parser_qualify_rdf_description_term(node, element);
		}

		for (size_t k = 0; k < seen_count; ++k)
		{
			if (dd_string_eq(seen_ns[k], node->ns) && dd_string_eq(seen_name[k], node->name))
			{
				return parser_unwind(p, bindings_before);
			}
		}

		if (seen_count == seen_cap)
		{
			const size_t next_cap = seen_cap != 0 ? seen_cap * 2 : 4;
			dd_string* grown_ns = (dd_string*)dd_arena_grow(p->arena, seen_ns, seen_cap * sizeof(dd_string),
			                                                next_cap * sizeof(dd_string), _Alignof(dd_string));
			dd_string* grown_name = (dd_string*)dd_arena_grow(p->arena, seen_name, seen_cap * sizeof(dd_string),
			                                                  next_cap * sizeof(dd_string), _Alignof(dd_string));
			if (grown_ns == NULL || grown_name == NULL)
			{
				return false;
			}
			seen_ns = grown_ns;
			seen_name = grown_name;
			seen_cap = next_cap;
		}
		seen_ns[seen_count] = node->ns;
		seen_name[seen_count] = node->name;
		++seen_count;

		/* The value: its language normalized in the attribute's own buffer, which then becomes the value. */
		if (dd_string_eq(node->name, (dd_string)DD_STR("xml:lang")) && attr->value.len != 0)
		{
			lf_normalize_lang_bytes(attr->value.p, attr->value.len);
		}
		node->value = lf_string_make(attr->value.p, attr->value.len);

		if (!xml_list_push(p->arena, &attrs, node))
		{
			return false;
		}
	}

	bool ok = true;
	element->attrs = xml_list_finish(p->arena, &attrs, &element->attr_count, &ok);
	if (!ok)
	{
		return false;
	}

	if (!parser_current_add(p, element))
	{
		return false;
	}

	if (dd_string_eq(element->name, (dd_string)DD_STR("rdf:RDF")))
	{
		p->doc->last_rdf = element;
		++p->doc->rdf_count;
	}

	if (self_closing)
	{
		p->binding_count = bindings_before;
	}
	else
	{
		open_element entry;
		memset(&entry, 0, sizeof entry);
		entry.node = element;
		entry.qname = qname;
		entry.bindings = p->binding_count - bindings_before;
		if (!parser_push_element(p, entry))
		{
			return false;
		}
	}

	return true;
}

static bool parser_end_tag(xml_parser* p)
{
	p->pos += 2;
	dd_string qname = xml_empty;
	if (!parser_read_qname(p, &qname))
	{
		return false;
	}
	parser_skip_space(p);
	if (parser_at_end(p) || p->text.p[p->pos] != '>')
	{
		return false;
	}
	++p->pos;

	open_element* top = parser_top(p);
	if (top == NULL || !dd_string_eq(top->qname, qname))
	{
		return false;
	}

	p->binding_count -= top->bindings;
	bool ok = true;
	top->node->content = xml_list_finish(p->arena, &top->kids, &top->node->content_count, &ok);
	if (!ok)
	{
		return false;
	}
	--p->stack_count;
	return true;
}

static bool parser_append_text(xml_parser* p, dd_string text);

static bool parser_cdata_section(xml_parser* p)
{
	const size_t start = p->pos + 9;
	const size_t end = parser_find(p, "]]>", start);

	if (end == XMP_NPOS_XML)
	{
		/* Expat delivers an unterminated section's content before it fails, all but a trailing "]" or "]]" that could
		   still have begun the terminator. */
		const size_t from = start < p->text.len ? start : p->text.len;
		dd_string content = lf_string_sub(p->text, from, p->text.len - from);
		for (uint32_t i = 0; i < 2 && content.len != 0 && content.p[content.len - 1] == ']'; ++i)
		{
			content.len -= 1;
		}
		(void)parser_append_text(p, content);
		return false;
	}

	if (!parser_append_text(p, lf_string_sub(p->text, start, end - start)))
	{
		return false;
	}
	p->pos = end + 3;
	return true;
}

/* Line ends are normalized to LF, as XML requires of character data. */
static bool parser_append_text(xml_parser* p, dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '\r')
		{
			if (!xml_buf_add_char(p->arena, &p->pending_text, '\n'))
			{
				return false;
			}
			if (i + 1 < text.len && text.p[i + 1] == '\n')
			{
				++i;
			}
		}
		else
		{
			if (!xml_buf_add_char(p->arena, &p->pending_text, text.p[i]))
			{
				return false;
			}
		}
	}
	return true;
}

static bool parser_fail_with_text(xml_parser* p)
{
	(void)parser_flush_text(p);
	return false;
}

static bool parser_root_and_content(xml_parser* p)
{
	if (!parser_start_tag(p))
	{
		return false;
	}

	while (p->stack_count != 0)
	{
		if (parser_at_end(p))
		{
			(void)parser_flush_text(p);
			return false; /* Unclosed elements. */
		}

		const uint8_t c = p->text.p[p->pos];

		if (c == '<')
		{
			if (parser_starts_with(p, "</"))
			{
				if (!parser_flush_text(p))
				{
					return false;
				}
				if (!parser_end_tag(p))
				{
					return false;
				}
			}
			else if (parser_starts_with(p, "<!--"))
			{
				if (!parser_comment(p))
				{
					return parser_fail_with_text(p);
				}
			}
			else if (parser_starts_with(p, "<![CDATA["))
			{
				if (!parser_cdata_section(p))
				{
					return parser_fail_with_text(p);
				}
			}
			else if (parser_starts_with(p, "<?"))
			{
				if (!parser_processing_instruction(p, true))
				{
					return parser_fail_with_text(p);
				}
			}
			else
			{
				if (!parser_flush_text(p))
				{
					return false;
				}
				if (!parser_start_tag(p))
				{
					return false;
				}
			}
		}
		else if (c == '&')
		{
			if (!parser_read_reference(p, &p->pending_text))
			{
				return parser_fail_with_text(p);
			}
		}
		else
		{
			const size_t next = find_markup_xml(p->text, p->pos);
			const size_t run_end = next == XMP_NPOS_XML ? p->text.len : next;
			const dd_string run = lf_string_sub(p->text, p->pos, run_end - p->pos);
			if (xml_contains(run, (dd_string)DD_STR("]]>")))
			{
				return parser_fail_with_text(p);
			}
			if (!parser_append_text(p, run))
			{
				return false;
			}
			p->pos = run_end;
		}
	}

	return true;
}

/* After the root only white space, comments and processing instructions may follow. */
static void parser_epilog(xml_parser* p)
{
	while (true)
	{
		parser_skip_space(p);
		if (parser_at_end(p))
		{
			return;
		}
		if (parser_starts_with(p, "<!--"))
		{
			if (!parser_comment(p))
			{
				return;
			}
		}
		else if (parser_starts_with(p, "<?"))
		{
			if (!parser_processing_instruction(p, false))
			{
				return;
			}
		}
		else
		{
			return; /* Junk after the document element. */
		}
	}
}

static void parser_run(xml_parser* p)
{
	/* A UTF-8 byte-order mark is not content. */
	if (p->text.len >= 3 && memcmp(p->text.p, "\xEF\xBB\xBF", 3) == 0)
	{
		p->pos = 3;
	}

	if (!parser_prolog(p))
	{
		return;
	}
	if (!parser_root_and_content(p))
	{
		return;
	}
	parser_epilog(p);
}

bool lf_xml_node_is_whitespace(const lf_xml_node* node)
{
	if (node->kind != LF_XML_TEXT)
	{
		return false;
	}

	for (size_t i = 0; i < node->value.len; ++i)
	{
		if (!xml_is_space(node->value.p[i]))
		{
			return false;
		}
	}

	return true;
}

void lf_parse_xml(lf_xmp_meta* meta, dd_string bytes, dd_arena* arena, lf_xml_document* doc)
{
	memset(doc, 0, sizeof *doc);
	doc->root.kind = LF_XML_ELEMENT;

	const input_encoding encoding = determine_encoding(dd_string_bytes(bytes));
	bool ok = true;
	dd_string text;

	if (encoding == ENC_UTF8)
	{
		text = repair_utf8(arena, dd_string_bytes(bytes), &ok);
	}
	else
	{
		text = transcode_wide(arena, dd_string_bytes(bytes), encoding, &ok);
		if (ok && text.len >= 3 && memcmp(text.p, "\xEF\xBB\xBF", 3) == 0)
		{
			text = lf_string_sub(text, 3, text.len - 3);
		}
	}

	if (!ok)
	{
		return;
	}

	xml_parser parser;
	memset(&parser, 0, sizeof parser);
	parser.meta = meta;
	parser.text = lf_string_make(text.p, legal_prefix_length(text));
	parser.arena = arena;
	parser.doc = doc;
	/* The xml prefix is bound before any element, as the XML namespace always is, so xml:lang is never an unbound
	   prefix. */
	if (!parser_push_binding(&parser, (dd_string)DD_STR("xml"), LF_XMP_NS_XML))
	{
		return;
	}
	parser_run(&parser);

	/* What is still open keeps what it built, as the toolkit keeps it. */
	for (size_t i = parser.stack_count; i-- > 0;)
	{
		bool finished = true;
		parser.stack[i].node->content = xml_list_finish(arena, &parser.stack[i].kids,
		                                                &parser.stack[i].node->content_count, &finished);
	}
	doc->root.content = xml_list_finish(arena, &parser.root_kids, &doc->root.content_count, &ok);
}
