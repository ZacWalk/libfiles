# This file is part of libfiles.
# Copyright 2026  Zac Walker
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The code this writes, and the maker note interface and dispatch it carries, are ported from libexif:
# Copyright (c) 2001-2022 Lutz Mueller <lutz@users.sourceforge.net> and the libexif contributors,
# LGPL-2.0-or-later.

"""Ports libexif's presentation code into libfiles as C: its tag names, titles and descriptions, its value text, and
its maker note decoders, as src/libexif_tags.c, libexif_values.c, libexif_makernote.c and libexif_{canon,fuji,olympus,
pentax}.c.

    python tools/port_libexif.py <libexif source tree>/libexif

The port is libexif's own C, renamed to libfiles' prefixes (ExifX as lf_libexif_x, EXIF_X as LF_LIBEXIF_X, exif_x as
lf_libexif_x, and the maker note names as lf_libexif_mnote_*), and changed in these ways only:

- gettext's _() and N_() are removed, and so is bindtextdomain;
- libexif's log calls are removed: the port does not log;
- exif_mem_alloc and exif_mem_realloc become the arena's, and realloc is given the size of the buffer it grows;
  exif_mem_free and the reference counts go, since the arena frees everything whole;
- the function-like macros of the maker note decoders are expanded in place, as the preprocessor would, because they
  leave the switch they are used in with break; MIN is lf_libexif_min_size, and the integer constants libexif
  #defines are enumerators;
- its integer types, literals and printf formats are fixed-width;
- a maker note's tags, and the versions its decoder tells apart, are uint32_t numbers, as a tag read from a file is,
  their enumerators naming the values.

Names are changed only where they are code, never in a string or a comment. Functions the headers do not declare are
static. libexif_port.h and libexif_makernote.h are hand-maintained C in src/: this writes only the .c files, and checks
that every function the headers declare is defined in one of them. Being libexif's code, the files it writes build
apart from libfiles' own C, at their own level, as the codecs do (libfiles_libexif in CMakeLists.txt).
"""
import re
import sys
import textwrap
from pathlib import Path

LIBEXIF = Path(sys.argv[1]) if len(sys.argv) > 1 else None
OUT = Path(__file__).resolve().parent.parent / 'src'
VENDORS = ('canon', 'olympus', 'pentax', 'fuji')

TAGS_PURPOSE = ("libexif's tag table: the name, English title and description its table gives a tag in each directory "
                "it records it in. A tag number can mean different things in different directories, so it can have more "
                "than one row.")
VALUES_PURPOSE = ("How libexif renders an entry's value as text: its per-tag forms (exposure as a fraction of a second, "
                  "the enumerations' names and versions, the Windows XP tags' UTF-16) and its generic form for the rest, "
                  "by type. Its memory is the arena's, and its isprint is the C locale's.")
MNOTE_PURPOSE = ("libexif's maker note dispatch, and its choice of decoder: Olympus' family first, then Canon's, Fuji's "
                 "and last Pentax's, whose test is the most general.")
VENDOR_PURPOSE = ("libexif's {vendor} maker note decoder: how it recognises the note, reads its entries and names, and "
                  "renders each value.")

# The port's memory and its isprint. Allocation is zeroed, as libexif's calloc was; nothing is freed piece by piece.
MEMORY_C = '''/* The port's memory: a tree is built in an arena, which frees it whole. Allocation is zeroed, as libexif's calloc was. */
void* lf_libexif_mem_alloc(lf_libexif_mem* mem, lf_libexif_long size)
{
	if (mem == NULL || mem->arena == NULL) return NULL;
	return dd_arena_alloc(mem->arena, size, _Alignof(void*));
}

void* lf_libexif_mem_realloc(lf_libexif_mem* mem, void* pointer, lf_libexif_long old_size, lf_libexif_long size)
{
	if (pointer == NULL) return lf_libexif_mem_alloc(mem, size);
	if (mem == NULL || mem->arena == NULL) return NULL;
	if (size <= old_size) return pointer;
	return dd_arena_grow(mem->arena, pointer, old_size, size, _Alignof(void*));
}

void lf_libexif_mem_free(lf_libexif_mem* mem, void* pointer)
{
	(void)mem;
	(void)pointer;
}

/* libexif's isprint in the C locale: the printable ASCII bytes. The port does not read the process's locale. */
static int lf_libexif_isprint(int c)
{
	return c >= 0x20 && c <= 0x7e;
}
'''

# libexif's maker note dispatch, written here rather than taken from libexif: the decoder for a block's maker note.
INTERPRET_C = '''
lf_libexif_mnote_data* lf_libexif_interpret_maker_note(lf_libexif_data* data, lf_libexif_mem* mem, uint32_t offset,
                                                       const uint8_t* d, uint32_t ds,
                                                       lf_libexif_data_option options)
{
	lf_libexif_entry* e = lf_libexif_data_get_entry(data, LF_LIBEXIF_TAG_MAKER_NOTE);
	lf_libexif_mnote_data* md = NULL;

	if (e == NULL) return NULL;

	if (lf_libexif_mnote_data_olympus_identify(data, e) != 0) md = lf_libexif_mnote_data_olympus_new(mem);
	else if (lf_libexif_mnote_data_canon_identify(data, e) != 0) md = lf_libexif_mnote_data_canon_new(mem, options);
	else if (lf_libexif_mnote_data_fuji_identify(data, e) != 0) md = lf_libexif_mnote_data_fuji_new(mem);
	else if (lf_libexif_mnote_data_pentax_identify(data, e) != 0) md = lf_libexif_mnote_data_pentax_new(mem);

	if (md != NULL)
	{
		lf_libexif_mnote_data_set_byte_order(md, data->order);
		lf_libexif_mnote_data_set_offset(md, offset);
		lf_libexif_mnote_data_load(md, d, ds);
	}

	return md;
}
'''

# The statements whose removal is the port's: libexif's log, and the reference counts that exist for its sake.
LOG_STATEMENTS = ('exif_log', 'exif_entry_log', 'EXIF_LOG_NO_MEMORY', 'exif_log_ref', 'exif_log_unref', 'exif_mem_ref',
                  'exif_mem_unref')

# The names whose libfiles spelling is not the rule's.
FIXED_NAMES = {
    'ExifSByte': 'lf_libexif_sbyte',
    'ExifSShort': 'lf_libexif_sshort',
    'ExifSLong': 'lf_libexif_slong',
    'ExifSRational': 'lf_libexif_srational',
    'M_PI': '3.14159265358979323846',
    'isprint': 'lf_libexif_isprint',
}

# Names that must not survive into the port's code.
UNPORTED = re.compile(r'_?Exif|EXIF_|exif_|_?M[Nn]ote|MNOTE_|mnote_')


def banner(sources, purpose):
    notice = textwrap.fill(
        f'Ported from libexif ({sources}): Copyright (c) 2001-2022 Lutz Mueller <lutz@users.sourceforge.net> and the '
        "libexif contributors, LGPL-2.0-or-later. The code is libexif's own, kept as close to it as C allows, so that "
        'what it renders reads as it did.',
        width=118, initial_indent='// ', subsequent_indent='// ', break_on_hyphens=False, break_long_words=False)
    why = textwrap.fill(f'Purpose: {purpose}', width=118, initial_indent='// ', subsequent_indent='// ',
                        break_on_hyphens=False, break_long_words=False)
    return ('// This file is part of libfiles.\n'
            '// Copyright 2026  Zac Walker\n'
            '// SPDX-License-Identifier: LGPL-2.1-or-later\n'
            '//\n' + notice + '\n//\n' + why + '\n')


def read(name):
    return (LIBEXIF / name).read_text(encoding='utf-8', errors='strict').replace('\r\n', '\n')


def function(src, name, signature_tail):
    """The text of a top-level C function: its return-type line, its name line and its body to the closing brace in
    column 0."""
    lines = src.split('\n')
    for i, line in enumerate(lines):
        if line.startswith(name) and signature_tail in line:
            start = i - 1
            for j in range(i, len(lines)):
                if lines[j] == '}':
                    return '\n'.join(lines[start:j + 1]) + '\n'
    raise ValueError(f'{name} not found')


def tag_numbers():
    header = read('exif-tag.h')
    body = header[header.index('typedef enum {'):header.index('} ExifTag;')]
    entries = re.findall(r'^\s*(EXIF_TAG_\w+)\s*=\s*(0x[0-9a-fA-F]+)', body, re.M)
    defines = re.findall(r'^#define\s+(EXIF_TAG_\w+)\s+(0x[0-9a-fA-F]+|EXIF_TAG_\w+)', header, re.M)
    return {name: int(value, 16) for name, value in entries}, defines


def c_string(literals):
    """The text of adjacent C string literals, as libexif returns it: N_() and _() are identities."""
    out = []
    for literal in literals:
        body = literal[1:-1]
        i = 0
        while i < len(body):
            c = body[i]
            if c == '\\':
                nxt = body[i + 1]
                if nxt in '"\\\'':
                    out.append(nxt)
                elif nxt == 'n':
                    out.append('\n')
                else:
                    raise ValueError(f'escape \\{nxt} in {literal}')
                i += 2
            else:
                out.append(c)
                i += 1
    return ''.join(out)


def string_argument(text, pos):
    """The string argument at pos - a comma, then adjacent literals, perhaps inside N_() - and the position after it."""
    pos = re.compile(r'\s*,\s*').match(text, pos).end()
    wrapped = re.compile(r'N_\s*\(\s*').match(text, pos)
    if wrapped:
        pos = wrapped.end()
    literals = []
    literal = re.compile(r'\s*("(?:[^"\\]|\\.)*")')
    while m := literal.match(text, pos):
        literals.append(m.group(1))
        pos = m.end()
    if not literals:
        raise ValueError(f'no string at {text[pos:pos + 40]!r}')
    if wrapped:
        pos = re.compile(r'\s*\)').match(text, pos).end()
    return c_string(literals), pos


def c_literal(text, indent, width=100):
    """text as C string literals, split at spaces into adjacent literals of about width characters."""
    escaped = text.replace('\\', '\\\\').replace('"', '\\"').replace('\n', '\\n')
    if len(escaped) <= width:
        return f'"{escaped}"'
    pieces = []
    while len(escaped) > width:
        cut = escaped.rfind(' ', 0, width)
        if cut <= 0 or escaped[cut - 1] == '\\':
            cut = width
        pieces.append(escaped[:cut + 1])
        escaped = escaped[cut + 1:]
    pieces.append(escaped)
    return ('\n' + indent).join(f'"{piece}"' for piece in pieces if piece)


def tag_table(values, defines):
    src = read('exif-tag.c')
    start = src.index('ExifTagTable[] = {')
    end = src.index('{0, NULL, NULL, NULL', start)
    body = src[start:end]
    alias = {}
    for name, value in defines:
        alias[name] = int(value, 16) if value.startswith('0x') else None
    starts = [m for m in re.finditer(r'\{\s*(EXIF_TAG_\w+)\s*,\s*"([^"]*)"', body)]
    rows = []
    ifd_count = 5
    for k, m in enumerate(starts):
        chunk = body[m.end():starts[k + 1].start() if k + 1 < len(starts) else len(body)]
        tag_name, name = m.group(1), m.group(2)
        tag = values.get(tag_name, alias.get(tag_name))
        if tag is None:
            raise ValueError(tag_name)
        title, pos = string_argument(chunk, 0)
        description, pos = string_argument(chunk, pos)
        tuple_match = re.search(r'\{\s*(ESL_\w+)\s*,\s*(ESL_\w+)\s*,\s*(ESL_\w+)\s*,\s*(ESL_\w+)\s*,\s*(ESL_\w+)\s*\}\s*\}', chunk)
        if tuple_match:
            codes = [c[4:] for c in tuple_match.groups()]
        elif re.search(r'\bESL_GPS\s*\}', chunk):
            codes = ['NNNN', 'NNNN', 'NNNN', 'OOOO', 'NNNN']
        elif re.search(r'\bESL_UNKNOWN\s*\}', chunk):
            codes = ['UUUU'] * ifd_count
        else:
            raise ValueError(f'support levels of {tag_name}')
        mask = 0
        for i, code in enumerate(codes):
            if code != 'NNNN':
                mask |= 1 << i
        rows.append((tag, name, title, description, mask))
    return rows


def tags_c(rows):
    indent = '\t\t'
    table = '\n'.join(
        f'\t{{0x{tag:04x}, "{name}", {c_literal(title, indent)},\n{indent}{c_literal(description, indent)},\n'
        f'{indent}0x{mask:02x}}},'
        for tag, name, title, description, mask in rows)
    return banner('exif-tag.c', TAGS_PURPOSE) + '''
#include "libexif_port.h"

/* One row of libexif's table: a tag, with its name, title and description, and the directories it is recorded in. */
typedef struct lf_libexif_tag_row
{
	uint16_t tag;
	const char* name;
	const char* title;
	/* Empty where libexif's table gives none. */
	const char* description;
	/* Bit i set where libexif records the tag in directory i: IFD0, IFD1, Exif, GPS, Interop. */
	uint8_t recorded;
} lf_libexif_tag_row;

static const lf_libexif_tag_row lf_libexif_tag_table[] = {
''' + table + '''
};

static const lf_libexif_tag_row* lf_libexif_tag_table_end(void)
{
	return lf_libexif_tag_table + sizeof lf_libexif_tag_table / sizeof lf_libexif_tag_table[0];
}

/* The first row for a tag, in table order, or the table's end. */
static const lf_libexif_tag_row* lf_libexif_first_row(uint32_t tag)
{
	const lf_libexif_tag_row* row;
	for (row = lf_libexif_tag_table; row != lf_libexif_tag_table_end(); ++row)
	{
		if (row->tag == tag) return row;
		if (row->tag > tag) break;
	}

	return lf_libexif_tag_table_end();
}

/* The first row for a tag that libexif records in a directory, or none. */
static const lf_libexif_tag_row* lf_libexif_recorded_row(uint32_t tag, lf_libexif_ifd ifd)
{
	const lf_libexif_tag_row* row;
	if (ifd >= LF_LIBEXIF_IFD_COUNT) return NULL;
	for (row = lf_libexif_first_row(tag); row != lf_libexif_tag_table_end() && row->tag == tag; ++row)
	{
		if (row->recorded & 1u << ifd) return row;
	}

	return NULL;
}

const char* lf_libexif_tag_get_name(lf_libexif_tag tag)
{
	const lf_libexif_tag_row* row = lf_libexif_first_row(tag);
	return row != lf_libexif_tag_table_end() ? row->name : NULL;
}

const char* lf_libexif_tag_get_name_in_ifd(lf_libexif_tag tag, lf_libexif_ifd ifd)
{
	const lf_libexif_tag_row* row = lf_libexif_recorded_row(tag, ifd);
	return row != NULL ? row->name : NULL;
}

const char* lf_libexif_tag_get_title_in_ifd(lf_libexif_tag tag, lf_libexif_ifd ifd)
{
	const lf_libexif_tag_row* row = lf_libexif_recorded_row(tag, ifd);
	return row != NULL ? row->title : NULL;
}

const char* lf_libexif_tag_get_description_in_ifd(lf_libexif_tag tag, lf_libexif_ifd ifd)
{
	const lf_libexif_tag_row* row = lf_libexif_recorded_row(tag, ifd);
	return row != NULL ? row->description : NULL;
}

lf_libexif_entry* lf_libexif_content_get_entry(lf_libexif_content* content, lf_libexif_tag tag)
{
	uint32_t i;
	if (content == NULL) return NULL;
	for (i = 0; i < content->count; i++)
	{
		if (content->entries[i]->tag == tag) return content->entries[i];
	}

	return NULL;
}

lf_libexif_ifd lf_libexif_content_get_ifd(lf_libexif_content* content)
{
	static const lf_libexif_ifd order[5] = {LF_LIBEXIF_IFD_EXIF, LF_LIBEXIF_IFD_0, LF_LIBEXIF_IFD_1, LF_LIBEXIF_IFD_GPS,
	                                        LF_LIBEXIF_IFD_INTEROPERABILITY};
	size_t i;
	if (content == NULL || content->parent == NULL) return LF_LIBEXIF_IFD_COUNT;
	for (i = 0; i < 5; ++i)
	{
		if (content->parent->ifd[order[i]] == content) return order[i];
	}

	return LF_LIBEXIF_IFD_COUNT;
}
'''


def strip_header(text):
    lines = text.split('\n')
    for i, line in enumerate(lines):
        m = re.match(r'#ifndef (\w+)$', line)
        if m and i + 1 < len(lines) and lines[i + 1].strip() == f'#define {m.group(1)}':
            del lines[i:i + 2]
            break
    for i in range(len(lines) - 1, -1, -1):
        if lines[i].startswith('#endif'):
            del lines[i]
            break
    return '\n'.join(lines)


# The rewriting below works on tokens, so a name changes only where it is code: not in a string, a comment or a
# conditional's text that is not a name of the port.
WS, COMMENT, PP, STRING, CHAR, IDENT, NUMBER, PUNCT = range(8)
SKIPPED = (WS, COMMENT, PP)

_WS = re.compile(r'[ \t\r\n\f\v]+')
_COMMENT = re.compile(r'/\*.*?\*/|//[^\n]*', re.S)
_PP = re.compile(r'#(?:\\.|[^\\\n])*', re.S)
_STRING = re.compile(r'"(?:[^"\\\n]|\\.)*"', re.S)
_CHAR = re.compile(r"'(?:[^'\\\n]|\\.)*'", re.S)
_IDENT = re.compile(r'[A-Za-z_]\w*')
_NUMBER = re.compile(r'\.?\d(?:[eEpP][+-]|[\w.])*')
_WORD = re.compile(r'\b[A-Za-z_]\w*\b')
_DEFINE = re.compile(r'#\s*define\s+(\w+)(\(([^)]*)\))?')


def only_blank_before(text, pos):
    i = pos - 1
    while i >= 0 and text[i] in ' \t':
        i -= 1
    return i < 0 or text[i] == '\n'


def tokenize(text):
    """(kind, start, end) for each token of text, in order: they join back to text."""
    tokens = []
    pos = 0
    while pos < len(text):
        c = text[pos]
        if c in ' \t\r\n\f\v':
            kind, m = WS, _WS.match(text, pos)
        elif text.startswith(('/*', '//'), pos):
            kind, m = COMMENT, _COMMENT.match(text, pos)
        elif c == '#' and only_blank_before(text, pos):
            kind, m = PP, _PP.match(text, pos)
        elif c == '"':
            kind, m = STRING, _STRING.match(text, pos)
        elif c == "'":
            kind, m = CHAR, _CHAR.match(text, pos)
        elif c == '_' or (c.isascii() and c.isalpha()):
            kind, m = IDENT, _IDENT.match(text, pos)
        elif c.isdigit() or (c == '.' and text[pos + 1:pos + 2].isdigit()):
            kind, m = NUMBER, _NUMBER.match(text, pos)
        else:
            kind, m = PUNCT, None
        if m is None:
            kind, end = PUNCT, pos + 1
        else:
            end = m.end()
        tokens.append((kind, pos, end))
        pos = end
    return tokens


def significant(text, tokens):
    return [t for t in tokens if t[0] not in SKIPPED]


def spelled(text, tok):
    return text[tok[1]:tok[2]]


def apply_edits(text, edits):
    """text with each (start, end, replacement) applied. The edits must not overlap."""
    last = len(text)
    for start, end, replacement in sorted(edits, reverse=True):
        if end > last:
            raise ValueError('overlapping edits')
        text = text[:start] + replacement + text[end:]
        last = start
    return text


def closing(text, sig, open_index):
    """The index in sig of the ')' that closes the '(' at sig[open_index]."""
    depth = 0
    for i in range(open_index, len(sig)):
        s = spelled(text, sig[i])
        if s == '(':
            depth += 1
        elif s == ')':
            depth -= 1
            if depth == 0:
                return i
    raise ValueError('unbalanced parentheses')


def top_level_commas(text, sig, open_index, close_index):
    """The indices in sig of the commas between sig[open_index] and sig[close_index] that are at their depth."""
    commas, depth = [], 0
    for k in range(open_index + 1, close_index):
        s = spelled(text, sig[k])
        if s in ('(', '[', '{'):
            depth += 1
        elif s in (')', ']', '}'):
            depth -= 1
        elif s == ',' and depth == 0:
            commas.append(k)
    return commas


def arguments(text, sig, open_index, close_index):
    if close_index == open_index + 1:
        return []
    bounds = [open_index] + top_level_commas(text, sig, open_index, close_index) + [close_index]
    return [text[sig[bounds[k] + 1][1]:sig[bounds[k + 1] - 1][2]] for k in range(len(bounds) - 1)]


def substitute(body, params, args):
    out = []
    for kind, start, end in tokenize(body):
        word = body[start:end]
        out.append(args[params.index(word)] if kind == IDENT and word in params else word)
    return ''.join(out)


def reindent(text, indent):
    """text with its second and later lines moved to indent, and the indentation they carry made of tabs."""
    lines = text.split('\n')
    out = [lines[0]]
    for line in lines[1:]:
        body = line.lstrip(' \t')
        if not body:
            out.append('')
            continue
        width = len(line) - len(body)
        out.append(indent + '\t' * (width // 8) + ' ' * (width % 8) + body)
    return '\n'.join(out)


def expand_invocations(text, functions):
    for _ in range(16):
        sig = significant(text, tokenize(text))
        edits = []
        i = 0
        while i < len(sig):
            name = spelled(text, sig[i])
            if sig[i][0] == IDENT and name in functions and i + 1 < len(sig) and spelled(text, sig[i + 1]) == '(':
                close = closing(text, sig, i + 1)
                params, body = functions[name]
                args = arguments(text, sig, i + 1, close)
                if len(args) != len(params):
                    raise ValueError(f'{name} takes {len(params)} arguments, not {len(args)}')
                line_start = text.rfind('\n', 0, sig[i][1]) + 1
                line_end = text.find('\n', line_start)
                line = text[line_start:line_end if line_end >= 0 else len(text)]
                indent = line[:len(line) - len(line.lstrip(' \t'))]
                edits.append((sig[i][1], sig[close][2], reindent(substitute(body, params, args), indent)))
                i = close + 1
            else:
                i += 1
        if not edits:
            return text
        text = apply_edits(text, edits)
    raise ValueError('macro expansion does not end')


def expand_macros(text):
    """text with its function-like macros expanded in place, as the preprocessor would, and their definitions removed.
    Object-like macros are kept: they name constants."""
    functions, edits = {}, []
    for kind, start, end in tokenize(text):
        if kind != PP:
            continue
        m = _DEFINE.match(text, start, end)
        if m is None or m.group(2) is None:
            continue
        raw = text[start:end].split('\n')
        lines = []
        for k, line in enumerate(raw):
            line = line.rstrip()
            if k < len(raw) - 1 and line.endswith('\\'):
                line = line[:-1].rstrip()
            lines.append(line)
        head = lines[0][m.end() - start:]
        body = '\n'.join([head] + lines[1:]).strip('\n')
        params = [p.strip() for p in m.group(3).split(',')] if m.group(3).strip() else []
        functions[m.group(1)] = (params, body)
        edits.append((start, end + (1 if text[end:end + 1] == '\n' else 0), ''))
    if not functions:
        return text
    return expand_invocations(apply_edits(text, edits), functions)


def unwrap_translations(text):
    """text with gettext's _(x) and N_(x) replaced by x."""
    sig = significant(text, tokenize(text))
    edits = []
    for i, tok in enumerate(sig):
        if tok[0] == IDENT and spelled(text, tok) in ('_', 'N_') and i + 1 < len(sig) and spelled(text, sig[i + 1]) == '(':
            close = closing(text, sig, i + 1)
            edits.append((tok[1], sig[i + 1][2], ''))
            edits.append((sig[close][1], sig[close][2], ''))
    return apply_edits(text, edits)


def remove_statements(text, heads):
    """text without its statements that call one of heads, which must each stand alone as a statement."""
    sig = significant(text, tokenize(text))
    edits = []
    for i, tok in enumerate(sig):
        if tok[0] != IDENT or spelled(text, tok) not in heads:
            continue
        # A statement can follow a case or default label's colon, but no other colon.
        before = spelled(text, sig[i - 1]) if i else ';'
        if before not in (';', '{', '}', ':'):
            raise ValueError(f'{spelled(text, tok)} follows {before!r}, not a statement boundary')
        if i + 1 >= len(sig) or spelled(text, sig[i + 1]) != '(':
            raise ValueError(f'{spelled(text, tok)} is not called')
        close = closing(text, sig, i + 1)
        if spelled(text, sig[close + 1]) != ';':
            raise ValueError(f'{spelled(text, tok)} is not a statement')
        start, end = tok[1], sig[close + 1][2]
        line_start = text.rfind('\n', 0, start) + 1
        after = end
        while after < len(text) and text[after] in ' \t':
            after += 1
        if text[line_start:start].strip(' \t') == '' and (after == len(text) or text[after] == '\n'):
            start, end = line_start, min(after + 1, len(text))
        edits.append((start, end, ''))
    return apply_edits(text, edits)


def add_old_size(text, old_size):
    """text with the size of the buffer each exif_mem_realloc grows inserted as its third argument: the arena's realloc
    copies that much."""
    sig = significant(text, tokenize(text))
    edits = []
    for i, tok in enumerate(sig):
        if tok[0] == IDENT and spelled(text, tok) == 'exif_mem_realloc':
            if old_size is None:
                raise ValueError('exif_mem_realloc needs the size of the buffer it grows')
            close = closing(text, sig, i + 1)
            commas = top_level_commas(text, sig, i + 1, close)
            if len(commas) != 2:
                raise ValueError('exif_mem_realloc takes three arguments')
            at = sig[commas[1] + 1][1]
            edits.append((at, at, old_size + ', '))
    return apply_edits(text, edits)


def rename(word, objects):
    """libfiles' name for a libexif name, or the name itself when libexif's is not one of the port's."""
    if word in objects:
        return objects[word]
    if word in FIXED_NAMES:
        return FIXED_NAMES[word]
    if word == 'MIN':
        return 'lf_libexif_min_size'
    m = re.fullmatch(r'_?Exif([A-Z]\w*)', word)
    if m:
        return 'lf_libexif_' + snake(m.group(1))
    m = re.fullmatch(r'_?M[Nn]ote([A-Z]\w*)', word)
    if m:
        return 'lf_libexif_mnote_' + snake(m.group(1))
    if word.startswith('EXIF_'):
        return 'LF_LIBEXIF_' + word[5:]
    if word.startswith('MNOTE_'):
        return 'LF_LIBEXIF_MNOTE_' + word[6:]
    if word.startswith('exif_'):
        return 'lf_libexif_' + word[5:]
    if word.startswith('mnote_'):
        return 'lf_libexif_mnote_' + word[6:]
    return word


def snake(camel):
    return re.sub(r'(?<=[a-z0-9])(?=[A-Z])', '_', camel).lower()


def rename_identifiers(text):
    objects = {}
    for kind, start, end in tokenize(text):
        if kind == PP:
            m = _DEFINE.match(text, start, end)
            if m and m.group(2) is None:
                name = m.group(1)
                objects[name] = name if name.startswith('LF_LIBEXIF_') else 'LF_LIBEXIF_' + name
    edits = []
    for kind, start, end in tokenize(text):
        if kind == IDENT:
            word = text[start:end]
            new = rename(word, objects)
            if new != word:
                edits.append((start, end, new))
        elif kind == PP:
            pp = text[start:end]
            new = _WORD.sub(lambda m: rename(m.group(0), objects), pp)
            if new != pp:
                edits.append((start, end, new))
    return apply_edits(text, edits)


def function_name(words):
    """The name of the function a top-level declaration, given as its words, defines; None for anything else."""
    if not words or words[0] == 'typedef' or '=' in words or words[-1] != ')' or '(' not in words:
        return None
    k = words.index('(')
    if k == 0 or not re.fullmatch(r'[A-Za-z_]\w*', words[k - 1]):
        return None
    return words[k - 1]


def static_functions(text, declared):
    """text with static before each function it defines, or declares ahead of its definition, that the headers do
    not declare: C takes a static definition after a plain declaration as a conflict."""
    sig = significant(text, tokenize(text))
    edits, depth, run, in_function = [], 0, 0, False
    for i, tok in enumerate(sig):
        word = spelled(text, tok)
        if word in ('{', ';') and depth == 0:
            words = [spelled(text, t) for t in sig[run:i]]
            name = function_name(words)
            if name is not None and name not in declared and words[0] != 'static':
                edits.append((sig[run][1], sig[run][1], 'static '))
            if word == '{':
                in_function = name is not None
        if word == '{':
            depth += 1
        elif word == '}':
            depth -= 1
            if depth == 0 and in_function:
                in_function = False
                run = i + 1
        elif word == ';' and depth == 0:
            run = i + 1
    return apply_edits(text, edits)


def check_port(text):
    for kind, start, end in significant(text, tokenize(text)):
        word = text[start:end]
        if kind == IDENT and (word in ('_', 'N_') or UNPORTED.match(word)):
            raise ValueError(f'libexif name not ported: {word}')
    if re.search(r'^\s*#\s*define\s+\w+\(', text, re.M):
        raise ValueError('a function-like macro is left')


# The integer types the port writes are fixed-width, so a value has one width on every platform. libexif's long is 32
# bits, the width of the values it reads from a file, except the failsafe count, which sums past 32 bits. A product of
# a format's size and an entry's count is taken in 64 bits and truncated to 32, the width libexif's products had on
# Windows. A conversion prints a fixed-width value with its inttypes.h macro.
INTEGER_WORDS = ('unsigned', 'signed', 'short', 'long', 'int', 'char')
WIDE_LONG_NAMES = {'failsafe_size'}
PRODUCT_OPEN = '(uint32_t)((uint64_t)'
OPERAND_BREAKS = ('!', '~', '&', '*', '/', '%', ')', ']', '.')
_FORMAT_SPEC = re.compile(r'%(?P<flags>[-+ #0]*)(?P<width>\*|\d+)?(?:\.(?P<prec>\*|\d+))?'
                          r'(?P<length>hh|h|ll|l|z)?(?P<conv>[diouxXeEfFgGaAcspn%])')
_INT_LITERAL = re.compile(r'(0[xX][0-9A-Fa-f]+|\d+)([uUlL]*)')
_PP_LITERAL = re.compile(r'\b(0[xX][0-9A-Fa-f]+|\d+)([uUlL]+)\b')
# The printf arguments the port has decided, by their text. A fixed-width value is listed with its width in bits and
# whether it is unsigned: a conversion of it prints at that width. An int is listed in INT_ARGUMENTS: its plain conversion
# stays. Any other plain argument stops the port until it is listed.
FIXED_ARGUMENTS = {
    'e->size': (32, True),
    'entry->size': (32, True),
    'e->components': (32, True),
    'fs': (32, True),
    'fl': (32, True),
    'tmp': (32, True),
    'colorTemp': (32, True),
    'vs': (16, True),
    'vs2': (16, True),
    'v_short': (16, True),
    'v_short2': (16, True),
    'v_short3': (16, True),
    'v_short4': (16, True),
    'vss': (16, False),
    'v_sshort': (16, False),
    'v_byte': (8, True),
    'entry->data[0]': (8, True),
    'entry->data[1]': (8, True),
    'entry->data[2]': (8, True),
    'entry->data[3]': (8, True),
    'entry->data[i]': (8, True),
    'lf_libexif_format_get_size (e->format)': (8, True),
    'i': (32, True),
    'j': (32, True),
}
INT_ARGUMENTS = {'vs * 100', 'vs & ~0x4000', 'vss * 100', 'versions[i].major', 'versions[i].minor'}
UNDECIDED = object()
UNDECIDED_ARGUMENTS = set()


def matching(text, sig, open_index):
    """The index in sig of the bracket of the same kind that closes the one at sig[open_index]."""
    closer = {'(': ')', '[': ']', '{': '}'}[spelled(text, sig[open_index])]
    depth = 0
    for i in range(open_index, len(sig)):
        s = spelled(text, sig[i])
        if s == spelled(text, sig[open_index]):
            depth += 1
        elif s == closer:
            depth -= 1
            if depth == 0:
                return i
    raise ValueError('unbalanced brackets')


def fixed_type(words, name):
    """The fixed-width type spelled by a run of C integer keywords, which declares name when a name follows it."""
    unsigned = 'unsigned' in words
    if 'char' in words:
        return 'uint8_t' if unsigned else 'int8_t'
    if 'short' in words:
        return 'uint16_t' if unsigned else 'int16_t'
    if words.count('long') == 2:
        return 'uint64_t' if unsigned else 'int64_t'
    if 'long' in words:
        bits = 64 if name in WIDE_LONG_NAMES else 32
        return f'uint{bits}_t' if unsigned else f'int{bits}_t'
    return 'uint32_t' if unsigned else 'int32_t'


def declared_name(text, sig, end):
    """The name a declaration gives after the type that ends before sig[end], past any pointer stars; None otherwise."""
    k = end
    while k < len(sig) and spelled(text, sig[k]) == '*':
        k += 1
    return spelled(text, sig[k]) if k < len(sig) and sig[k][0] == IDENT else None


def format_macro(spec, argument):
    """The inttypes.h macro that prints one of a conversion's arguments, or None where the conversion stays: a size_t keeps
    its %zu, and an int keeps its plain conversion. A conversion with a length prints at that length, with the signedness
    of its conversion, except that a long prints an unsigned value unsigned. An unsigned conversion without a length
    reads 32 bits, as it always did, so a signed value prints the bits it printed. UNDECIDED for an argument not yet
    decided."""
    conv, length = spec.group('conv'), spec.group('length')
    if conv not in 'diouxX' or length == 'z':
        return None
    key = ' '.join(argument.split())
    if length in ('h', 'hh'):
        return f"PRI{'d' if conv in 'di' else conv}{8 if length == 'hh' else 16}"
    if length is None and (key.startswith('(int)') or key in INT_ARGUMENTS):
        return None
    if key in FIXED_ARGUMENTS:
        bits, unsigned = FIXED_ARGUMENTS[key]
        if length is None and conv in 'ouxX':
            bits = 32
    elif length in ('l', 'll') and re.match(r'\([^()]*\blong\b[^()]*\)', key):
        bits, unsigned = (64 if length == 'll' else 32), conv in 'ouxX'
    else:
        return UNDECIDED
    letter = conv if conv in 'ouxX' else ('u' if unsigned else 'd')
    return f'PRI{letter}{bits}'


def int_literal(digits, suffix):
    """The integer literal made fixed-width: UINT64_C or INT64_C for a long long, a bare literal for a long, or None
    where the suffix has no l."""
    lower = suffix.lower()
    if 'l' not in lower:
        return None
    if lower.count('l') == 2:
        return f"{'UINT64_C' if 'u' in lower else 'INT64_C'}({digits})"
    value = int(digits, 16) if digits[:2].lower() == '0x' else int(digits)
    if value > 0xFFFFFFFF:
        raise ValueError(f'{digits}{suffix} does not fit in 32 bits')
    return digits + ('u' if 'u' in lower else '')


def fixed_formats(text):
    """text with each snprintf and sprintf format's conversions made to match their fixed-width arguments."""
    sig = significant(text, tokenize(text))
    edits = []
    for i, tok in enumerate(sig):
        if tok[0] != IDENT or spelled(text, tok) not in ('snprintf', 'sprintf') or i + 1 >= len(sig) \
                or spelled(text, sig[i + 1]) != '(':
            continue
        close = closing(text, sig, i + 1)
        bounds = [i + 1] + top_level_commas(text, sig, i + 1, close) + [close]
        args = [sig[bounds[k] + 1:bounds[k + 1]] for k in range(len(bounds) - 1)]
        fmt = 2 if spelled(text, tok) == 'snprintf' else 1
        values = [text[a[0][1]:a[-1][2]] if a else '' for a in args[fmt + 1:]]
        number = 0
        for part in args[fmt]:
            if part[0] != STRING:
                continue
            body, parts, pos, changed = spelled(text, part)[1:-1], [], 0, False
            for m in _FORMAT_SPEC.finditer(body):
                if m.group('conv') == '%':
                    continue
                number += (m.group('width') == '*') + (m.group('prec') == '*')
                argument = values[number] if number < len(values) else ''
                number += 1
                macro = format_macro(m, argument)
                if macro is UNDECIDED:
                    UNDECIDED_ARGUMENTS.add(' '.join(argument.split()))
                    continue
                if macro is None:
                    continue
                head = '%' + m.group('flags') + (m.group('width') or '')
                if m.group('prec') is not None:
                    head += '.' + m.group('prec')
                parts += [(True, body[pos:m.start()] + head), (False, macro)]
                pos, changed = m.end(), True
            if changed:
                parts.append((True, body[pos:]))
                edits.append((part[1], part[2], ' '.join(f'"{s}"' if literal else s for literal, s in parts if s)))
    return apply_edits(text, edits)


def fixed_types(text):
    """text with its C integer keywords made fixed-width, and its integer literals made UINT64_C or INT64_C where 64-bit,
    or bare where 32-bit."""
    sig = significant(text, tokenize(text))
    edits, i = [], 0
    while i < len(sig):
        kind, start, end = sig[i]
        if kind == IDENT and text[start:end] in ('unsigned', 'signed', 'short', 'long'):
            j, words = i, []
            while j < len(sig) and sig[j][0] == IDENT and spelled(text, sig[j]) in INTEGER_WORDS:
                words.append(spelled(text, sig[j]))
                j += 1
            edits.append((start, sig[j - 1][2], fixed_type(words, declared_name(text, sig, j))))
            i = j
            continue
        m = _INT_LITERAL.fullmatch(text[start:end]) if kind == NUMBER else None
        new = int_literal(m.group(1), m.group(2)) if m else None
        if new is not None:
            edits.append((start, end, new))
        i += 1
    for kind, start, end in tokenize(text):
        if kind == PP:
            pp = text[start:end]
            new = _PP_LITERAL.sub(lambda m: int_literal(m.group(1), m.group(2)) or m.group(0), pp)
            if new != pp:
                edits.append((start, end, new))
    return apply_edits(text, edits)


def arrow(text, sig, k):
    """Whether sig[k] and sig[k + 1] spell ->: the tokenizer gives each punctuation mark its own token."""
    return k + 1 < len(sig) and spelled(text, sig[k]) == '-' and spelled(text, sig[k + 1]) == '>' \
        and sig[k][2] == sig[k + 1][1]


def chain_start(text, sig, k):
    """The index of the first token of the operand that ends at sig[k]: a number, or a name reached through . and ->."""
    if sig[k][0] == NUMBER:
        return k
    if sig[k][0] != IDENT:
        raise ValueError(f'a product operand ends at {spelled(text, sig[k])!r}')
    while True:
        if k >= 2 and spelled(text, sig[k - 1]) == '.' and sig[k - 2][0] == IDENT:
            k -= 2
        elif k >= 3 and arrow(text, sig, k - 2) and sig[k - 3][0] == IDENT:
            k -= 3
        else:
            return k


def chain_end(text, sig, k):
    """The index just past the operand starting at sig[k]: a number, or a name reached through . -> and subscripts."""
    if sig[k][0] == NUMBER:
        return k + 1
    if sig[k][0] != IDENT:
        raise ValueError(f'a product operand starts at {spelled(text, sig[k])!r}')
    k += 1
    while k < len(sig):
        s = spelled(text, sig[k])
        if s == '.' and k + 1 < len(sig) and sig[k + 1][0] == IDENT:
            k += 2
        elif arrow(text, sig, k) and k + 2 < len(sig) and sig[k + 2][0] == IDENT:
            k += 3
        elif s == '[':
            k = matching(text, sig, k) + 1
        else:
            break
    if k < len(sig) and spelled(text, sig[k]) == '(':
        raise ValueError('a product operand is a call')
    return k


def breaks_product(text, sig, k):
    """Whether the token at sig[k], beside a product, takes the product's operand or binds tighter than it: a prefix
    operator, a cast's close, or a multiplicative operator."""
    s = spelled(text, sig[k])
    if s in ('-', '+'):
        return k == 0 or (spelled(text, sig[k - 1]) not in (')', ']') and sig[k - 1][0] not in (IDENT, NUMBER))
    return s in OPERAND_BREAKS


def fixed_products(text):
    """text with each product of a format's size and a count taken in 64 bits and truncated to 32, as on Windows. The
    product is the format's call and the operand beside it, and nothing else may bind to it."""
    sig = significant(text, tokenize(text))
    edits = []
    for i, tok in enumerate(sig):
        if tok[0] != IDENT or spelled(text, tok) != 'lf_libexif_format_get_size' or i + 1 >= len(sig) \
                or spelled(text, sig[i + 1]) != '(':
            continue
        close = closing(text, sig, i + 1)
        after = spelled(text, sig[close + 1]) if close + 1 < len(sig) else ''
        before = spelled(text, sig[i - 1]) if i else ''
        if after == '*':
            end = chain_end(text, sig, close + 2)
            if (i and breaks_product(text, sig, i - 1)) \
                    or (end < len(sig) and spelled(text, sig[end]) in ('*', '/', '%')):
                raise ValueError('a product of a format size binds with a neighbouring operator')
            edits += [(tok[1], tok[1], PRODUCT_OPEN), (sig[end - 1][2], sig[end - 1][2], ')')]
        elif before == '*':
            if i < 2:
                raise ValueError('a product of a format size starts the file')
            start = chain_start(text, sig, i - 2)
            if (start and breaks_product(text, sig, start - 1)) \
                    or (close + 1 < len(sig) and spelled(text, sig[close + 1]) in ('*', '/', '%')):
                raise ValueError('a product of a format size binds with a neighbouring operator')
            edits += [(sig[start][1], sig[start][1], PRODUCT_OPEN), (sig[close][2], sig[close][2], ')')]
    return apply_edits(text, edits)


def fixed_widths(text):
    """text with its printf formats, integer types, literals and products made fixed-width, in that order: a format's
    long conversion reads the cast it has, before the cast is retyped."""
    return fixed_products(fixed_types(fixed_formats(text)))


def check_fixed_widths(text):
    """Raises if a C integer keyword, a long literal, or a short or long integer conversion is left in the port."""
    for kind, start, end in tokenize(text):
        word = text[start:end]
        if kind == IDENT and word in ('unsigned', 'signed', 'short', 'long'):
            raise ValueError(f'a C integer keyword is left: {word}')
        if kind in (NUMBER, PP) and re.search(r'\b(unsigned|signed|short|long)\b|[0-9][uUlL]*[lL]', word):
            raise ValueError(f'a C integer keyword or long literal is left: {word}')
        if kind == STRING:
            for m in _FORMAT_SPEC.finditer(word):
                if m.group('length') in ('h', 'hh', 'l', 'll') and m.group('conv') in 'diouxX':
                    raise ValueError(f'a short or long integer conversion is left: {word}')


def defines_to_enums(text):
    """text with each run of the integer constants libexif #defines as one anonymous enum, since libfiles' C has no
    macro but its two: a constant is an enumerator."""
    define = re.compile(r'^#define[ \t]+(LF_LIBEXIF_\w+)[ \t]+(0x[0-9A-Fa-f]+|[0-9]+|LF_LIBEXIF_\w+)[ \t]*$')
    lines = text.split('\n')
    out, run = [], []
    for line in lines + ['']:
        m = define.match(line)
        if m:
            run.append(f'\t{m.group(1)} = {m.group(2)}')
            continue
        if run:
            out.extend(['enum', '{', ',\n'.join(run), '};'])
            run = []
        out.append(line)
    return '\n'.join(out[:-1])


def port_body(text, declared, realloc_old_size=None):
    text = expand_macros(text)
    text = unwrap_translations(text)
    text = remove_statements(text, LOG_STATEMENTS)
    text = add_old_size(text, realloc_old_size)
    text = rename_identifiers(text)
    text = defines_to_enums(text)
    text = fixed_widths(text)
    text = static_functions(text, declared)
    check_port(text)
    return text


def declared_functions():
    """The functions the two hand-maintained headers declare: each is defined in one of the .c files."""
    names = set()
    for header in ('libexif_port.h', 'libexif_makernote.h'):
        text = (OUT / header).read_text(encoding='utf-8')
        text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
        text = re.sub(r'//[^\n]*', '', text)
        names.update(re.findall(r'\b(lf_libexif_\w+)\s*\([^;{}]*\)\s*;', text))
    return names


def check_declared(declared, text):
    missing = sorted(n for n in declared if not re.search(rf'\b{n}\s*\([^;{{}}]*\)\s*\{{', text))
    if missing:
        raise ValueError('declared but not defined: ' + ', '.join(missing))


def values_c(declared):
    entry = read('exif-entry.c')
    lines = entry.split('\n')
    # From exif_entry_format_value's comment to the end of exif_entry_get_value, without exif_entry_dump.
    first = next(i for i, l in enumerate(lines) if l.startswith('exif_entry_format_value(ExifEntry *e'))
    while not lines[first].startswith('/*!'):
        first -= 1
    get_value = next(i for i, l in enumerate(lines) if l.startswith('exif_entry_get_value (ExifEntry *e'))
    last = next(j for j in range(get_value, len(lines)) if lines[j] == '}')
    text = '\n'.join(lines[first:last + 1]) + '\n'
    text = text.replace(function(entry, 'exif_entry_dump', '(ExifEntry *e, unsigned int indent)'), '')
    text, removed = re.subn(r'^[ \t]*\(void\)\s*bindtextdomain\s*\([^)]*\);[ \t]*\n', '', text, flags=re.M)
    assert removed == 1, removed

    utils = read('exif-utils.c')
    helpers = ''.join(function(utils, n, '(') for n in (
        'exif_get_sshort', 'exif_get_short', 'exif_get_slong', 'exif_get_long', 'exif_get_srational',
        'exif_get_rational', 'exif_convert_utf16_to_utf8', 'exif_set_sshort', 'exif_set_short', 'exif_set_slong',
        'exif_set_long', 'exif_set_srational', 'exif_set_rational', 'exif_array_set_byte_order'))

    fmt = read('exif-format.c')
    format_code = fmt[fmt.index('static const struct {'):]
    format_code, removed = re.subn(r'^[ \t]*\(void\)\s*bindtextdomain\s*\([^)]*\);[ \t]*\n', '', format_code, flags=re.M)
    assert removed == 1, removed

    body = port_body(helpers + '\n' + format_code + '\n' + text, declared)
    return (banner('exif-entry.c, exif-utils.c and exif-format.c', VALUES_PURPOSE)
            + '\n#include "libexif_port.h"\n\n#include <inttypes.h>\n#include <math.h>\n#include <stdio.h>\n'
              '#include <stdlib.h>\n#include <string.h>\n\n' + MEMORY_C + '\n' + body)


def mnote_c(declared):
    base = read('exif-mnote-data.c')
    body = port_body(base[base.index('struct _ExifMnoteDataPriv'):], declared)
    return (banner('exif-mnote-data.c and exif-data.c', MNOTE_PURPOSE)
            + '\n#include "libexif_makernote.h"\n\n#include <string.h>\n\n' + body + INTERPRET_C)


def number_enums(body):
    """A maker note's tags, and the versions its decoder tells apart, as numbers: a tag comes from the file, so it is
    held as a uint32_t and switched on as a number, its enumerators naming the values a switch's cases test. Each named
    enum becomes an anonymous one beside a uint32_t typedef of its name; a tag enum's own typedef is that typedef."""
    tags = set(re.findall(r'^typedef enum (_Mnote\w+) Mnote\w+;', body, flags=re.M))
    body = re.sub(r'^typedef enum (_Mnote\w+) (Mnote\w+);', r'typedef uint32_t \2;', body, flags=re.M)
    for named in re.findall(r'^enum (\w+) \{', body, flags=re.M):
        if named in tags:
            body = re.sub(rf'^enum {named} \{{', 'enum {', body, flags=re.M)
        else:
            body = re.sub(rf'^enum {named} \{{', f'typedef uint32_t {named};\nenum {{', body, flags=re.M)
            body = re.sub(rf'\benum {named}\b', named, body)
    return body


def vendor_c(vendor, declared):
    folder = LIBEXIF / vendor
    names = [f'mnote-{vendor}-tag.h', f'mnote-{vendor}-entry.h', f'exif-mnote-data-{vendor}.h',
             f'mnote-{vendor}-tag.c', f'mnote-{vendor}-entry.c', f'exif-mnote-data-{vendor}.c']
    parts = []
    for name in names:
        text = (folder / name).read_text(encoding='utf-8', errors='strict').replace('\r\n', '\n')
        if name.endswith('.h'):
            text = strip_header(text)
        text = re.sub(r'^#include .*\n', '', text, flags=re.M)
        text = re.sub(r'#ifdef __cplusplus[ \t]*\nextern "C" \{[^\n]*\n#endif[^\n]*\n', '', text)
        text = re.sub(r'#ifdef __cplusplus[ \t]*\n\}[^\n]*\n#endif[^\n]*\n', '', text)
        text = re.sub(r'^[ \t]*\(void\)\s*bindtextdomain\s*\([^)]*\);[ \t]*\n', '', text, flags=re.M)
        parts.append(f'// libexif/{vendor}/{name}\n\n' + text.strip() + '\n')
    body = number_enums('\n'.join(parts))
    body = port_body(body, declared, realloc_old_size='*buf_size')
    return (banner(f'libexif/{vendor}', VENDOR_PURPOSE.format(vendor=vendor))
            + '\n#include "libexif_makernote.h"\n\n#include <inttypes.h>\n#include <math.h>\n#include <stdio.h>\n'
              '#include <stdlib.h>\n#include <string.h>\n\n' + body)


def main():
    if LIBEXIF is None or not (LIBEXIF / 'exif-entry.c').exists():
        sys.exit('usage: port_libexif.py <libexif source tree>/libexif')
    values, defines = tag_numbers()
    rows = tag_table(values, defines)
    declared = declared_functions()
    outputs = {'libexif_tags.c': tags_c(rows), 'libexif_values.c': values_c(declared),
               'libexif_makernote.c': mnote_c(declared)}
    for vendor in VENDORS:
        outputs[f'libexif_{vendor}.c'] = vendor_c(vendor, declared)
    check_declared(declared, '\n'.join(outputs.values()))
    if UNDECIDED_ARGUMENTS:
        sys.exit('printf arguments whose type is not decided (list each in INT_ARGUMENTS or FIXED_ARGUMENTS):\n  '
                 + '\n  '.join(sorted(UNDECIDED_ARGUMENTS)))
    for text in outputs.values():
        check_fixed_widths(text)
    for name, text in outputs.items():
        (OUT / name).write_text(text.replace('\n', '\r\n'), encoding='utf-8', newline='')
    print(len(rows), 'tag rows,', len(values), 'tags,', len(defines), 'defines')


if __name__ == '__main__':
    main()
