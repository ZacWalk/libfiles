// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Text rules shared by every reader and writer: whether bytes are UTF-8, what a Windows-1252 byte stands for,
// a code point written as UTF-8, UTF-16 read and written, and text as tags and blocks store it made UTF-8 - so that
// EXIF, IPTC, XMP and every container's tags decode the same bytes the same way. The functions that make text take the
// arena the text is made in; a text made here is a draft's, copied again when it is packed.

#ifndef LF_TEXT_INTERNAL_H
#define LF_TEXT_INTERNAL_H

#include "lf_base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Whether the bytes are well-formed UTF-8: no overlong forms, surrogates or code points past U+10FFFF, and no sequence
   cut short. */
bool lf_text_is_utf8(const uint8_t* p, size_t size);

/* The character a Windows-1252 byte stands for: from 0x80 to 0x9F the punctuation and letters Windows puts there, but
   for the five bytes it leaves undefined, which stay the C1 controls; every other byte is its Latin-1 character. */
uint32_t lf_text_windows_1252(uint8_t byte);

/* Writes code point cp as UTF-8 into out, which holds at least four bytes; returns how many it wrote. */
size_t lf_text_put_utf8(uint8_t* out, uint32_t cp);

/* UTF-16 code units as UTF-8, a lone surrogate becoming U+FFFD. Every unit is converted, a NUL included. Made in
   arena. */
dd_string lf_text_from_utf16_units(dd_arena* arena, const uint16_t* units, size_t count);

/* UTF-8 as UTF-16LE bytes, a malformed sequence becoming U+FFFD. No terminator. Made in arena. */
dd_view_u8 lf_text_utf16le(dd_arena* arena, dd_view_u8 text);

/* Bytes as they are when they are well-formed UTF-8, else each byte as Windows-1252 reads it: the rule for text that
   does not say how it is coded, IPTC's and many tags'. Every byte, a NUL included. */
dd_string lf_text_from_utf8_or_1252(dd_arena* arena, dd_view_u8 bytes);

/* Text as tags store it, made UTF-8. Each stops at the first NUL. A malformed sequence becomes U+FFFD. */
dd_string lf_text_from_windows_1252(dd_arena* arena, dd_view_u8 bytes);
dd_string lf_text_from_utf8(dd_arena* arena, dd_view_u8 bytes);
/* A byte-order mark, when there is one, overrides big_endian and is dropped. */
dd_string lf_text_from_utf16(dd_arena* arena, dd_view_u8 bytes, bool big_endian);
/* lf_text_from_utf8_or_1252 up to the first NUL: the rule for tags that do not say. */
dd_string lf_text_from_unknown(dd_arena* arena, dd_view_u8 bytes);

/* Leading and trailing spaces, tabs, line breaks and NULs removed. A view of text: nothing is copied. */
dd_string lf_text_trim(dd_string text);

/* A double (a float when single) as the shortest decimal that reads back as the same value, made in arena; defined in
   number_text.c */
dd_string lf_number_text(dd_arena* arena, double v, bool single);

#ifdef __cplusplus
}
#endif

#endif
