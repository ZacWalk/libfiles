// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Ported from libexif (exif-entry.c, exif-utils.c and exif-format.c): Copyright (c) 2001-2022 Lutz Mueller
// <lutz@users.sourceforge.net> and the libexif contributors, LGPL-2.0-or-later. The code is libexif's own, kept as
// close to it as C allows, so that what it renders reads as libexif's does.
//
// Purpose: How libexif renders an entry's value as text: its per-tag forms (exposure as a fraction of a second, the
// enumerations' names and versions, the Windows XP tags' UTF-16) and its generic form for the rest, by type. Its
// memory is the arena's, and its isprint is the C locale's.

#include "libexif_port.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The port's memory: a tree is built in an arena, which frees it whole. Allocation is zeroed, as libexif's calloc zeroes it. */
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

lf_libexif_sshort
lf_libexif_get_sshort (const uint8_t *buf, lf_libexif_byte_order order)
{
	if (!buf) return 0;
        switch (order) {
        case LF_LIBEXIF_BYTE_ORDER_MOTOROLA:
                return (((uint32_t)buf[0] << 8) | buf[1]);
        case LF_LIBEXIF_BYTE_ORDER_INTEL:
                return (((uint32_t)buf[1] << 8) | buf[0]);
        }

	/* Won't be reached */
	return (0);
}
lf_libexif_short
lf_libexif_get_short (const uint8_t *buf, lf_libexif_byte_order order)
{
	return (lf_libexif_get_sshort (buf, order) & 0xffff);
}
lf_libexif_slong
lf_libexif_get_slong (const uint8_t *b, lf_libexif_byte_order order)
{
	if (!b) return 0;
        switch (order) {
        case LF_LIBEXIF_BYTE_ORDER_MOTOROLA:
                return (((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | (uint32_t)b[3]);
        case LF_LIBEXIF_BYTE_ORDER_INTEL:
                return (((uint32_t)b[3] << 24) | ((uint32_t)b[2] << 16) | ((uint32_t)b[1] << 8) | (uint32_t)b[0]);
        }

	/* Won't be reached */
	return (0);
}
lf_libexif_long
lf_libexif_get_long (const uint8_t *buf, lf_libexif_byte_order order)
{
        return (lf_libexif_get_slong (buf, order) & 0xffffffff);
}
lf_libexif_srational
lf_libexif_get_srational (const uint8_t *buf, lf_libexif_byte_order order)
{
	lf_libexif_srational r;

	r.numerator   = buf ? lf_libexif_get_slong (buf, order) : 0;
	r.denominator = buf ? lf_libexif_get_slong (buf + 4, order) : 0;

	return (r);
}
lf_libexif_rational
lf_libexif_get_rational (const uint8_t *buf, lf_libexif_byte_order order)
{
	lf_libexif_rational r;

	r.numerator   = buf ? lf_libexif_get_long (buf, order) : 0;
	r.denominator = buf ? lf_libexif_get_long (buf + 4, order) : 0;

	return (r);
}
void
lf_libexif_convert_utf16_to_utf8 (char *out, uint32_t outlen, const uint8_t *in, uint32_t inlen)
{
	if (!outlen) {
		return;
	}
	for (;;) {
		lf_libexif_short v;
		if (inlen < 2)
			break;
		v = lf_libexif_get_short(in, LF_LIBEXIF_BYTE_ORDER_INTEL);
		if (!v)
			break;
		if (v < 0x80) {
			if (outlen > 1) {
				*out++ = (char)v;
				outlen--;
			} else {
				break;
			}
		} else if (v < 0x800) {
			if (outlen > 2) {
				*out++ = ((v >> 6) & 0x1F) | 0xC0;
				*out++ = (v & 0x3F) | 0x80;
				outlen -= 2;
			} else {
				break;
			}
		} else {
			if (outlen > 3) {
				*out++ = ((v >> 12) & 0x0F) | 0xE0;
				*out++ = ((v >> 6) & 0x3F) | 0x80;
				*out++ = (v & 0x3F) | 0x80;
				outlen -= 3;
			} else {
				break;
			}
		}
		in += 2;
		inlen -= 2;
	}
	*out = 0;
}
void
lf_libexif_set_sshort (uint8_t *b, lf_libexif_byte_order order, lf_libexif_sshort value)
{
	if (!b) return;
	switch (order) {
	case LF_LIBEXIF_BYTE_ORDER_MOTOROLA:
		b[0] = (uint8_t) (value >> 8);
		b[1] = (uint8_t) value;
		break;
	case LF_LIBEXIF_BYTE_ORDER_INTEL:
		b[0] = (uint8_t) value;
		b[1] = (uint8_t) (value >> 8);
		break;
	}
}
void
lf_libexif_set_short (uint8_t *b, lf_libexif_byte_order order, lf_libexif_short value)
{
	lf_libexif_set_sshort (b, order, value);
}
void
lf_libexif_set_slong (uint8_t *b, lf_libexif_byte_order order, lf_libexif_slong value)
{
	if (!b) return;
	switch (order) {
	case LF_LIBEXIF_BYTE_ORDER_MOTOROLA:
		b[0] = (uint8_t) (value >> 24);
		b[1] = (uint8_t) (value >> 16);
		b[2] = (uint8_t) (value >> 8);
		b[3] = (uint8_t) value;
		break;
	case LF_LIBEXIF_BYTE_ORDER_INTEL:
		b[3] = (uint8_t) (value >> 24);
		b[2] = (uint8_t) (value >> 16);
		b[1] = (uint8_t) (value >> 8);
		b[0] = (uint8_t) value;
		break;
	}
}
void
lf_libexif_set_long (uint8_t *b, lf_libexif_byte_order order, lf_libexif_long value)
{
	lf_libexif_set_slong (b, order, value);
}
void
lf_libexif_set_srational (uint8_t *buf, lf_libexif_byte_order order,
		    lf_libexif_srational value)
{
	if (!buf) return;
	lf_libexif_set_slong (buf, order, value.numerator);
	lf_libexif_set_slong (buf + 4, order, value.denominator);
}
void
lf_libexif_set_rational (uint8_t *buf, lf_libexif_byte_order order,
		   lf_libexif_rational value)
{
	if (!buf) return;
	lf_libexif_set_long (buf, order, value.numerator);
	lf_libexif_set_long (buf + 4, order, value.denominator);
}
void
lf_libexif_array_set_byte_order (lf_libexif_format f, uint8_t *b, uint32_t n,
		lf_libexif_byte_order o_orig, lf_libexif_byte_order o_new)
{
	uint32_t j;
	uint32_t fs = lf_libexif_format_get_size (f);
	lf_libexif_short s;
	lf_libexif_sshort ss;
	lf_libexif_long l;
	lf_libexif_slong sl;
	lf_libexif_rational r;
	lf_libexif_srational sr;

	if (!b || !n || !fs) return;

	switch (f) {
	case LF_LIBEXIF_FORMAT_SHORT:
		for (j = 0; j < n; j++) {
			s = lf_libexif_get_short (b + j * fs, o_orig);
			lf_libexif_set_short (b + j * fs, o_new, s);
		}
		break;
	case LF_LIBEXIF_FORMAT_SSHORT:
		for (j = 0; j < n; j++) {
			ss = lf_libexif_get_sshort (b + j * fs, o_orig);
			lf_libexif_set_sshort (b + j * fs, o_new, ss);
		}
		break;
	case LF_LIBEXIF_FORMAT_LONG:
		for (j = 0; j < n; j++) {
			l = lf_libexif_get_long (b + j * fs, o_orig);
			lf_libexif_set_long (b + j * fs, o_new, l);
		}
		break;
	case LF_LIBEXIF_FORMAT_RATIONAL:
		for (j = 0; j < n; j++) {
			r = lf_libexif_get_rational (b + j * fs, o_orig);
			lf_libexif_set_rational (b + j * fs, o_new, r);
		}
		break;
	case LF_LIBEXIF_FORMAT_SLONG:
		for (j = 0; j < n; j++) {
			sl = lf_libexif_get_slong (b + j * fs, o_orig);
			lf_libexif_set_slong (b + j * fs, o_new, sl);
		}
		break;
	case LF_LIBEXIF_FORMAT_SRATIONAL:
		for (j = 0; j < n; j++) {
			sr = lf_libexif_get_srational (b + j * fs, o_orig);
			lf_libexif_set_srational (b + j * fs, o_new, sr);
		}
		break;
	case LF_LIBEXIF_FORMAT_UNDEFINED:
	case LF_LIBEXIF_FORMAT_BYTE:
	case LF_LIBEXIF_FORMAT_ASCII:
	default:
		/* Nothing here. */
		break;
	}
}

static const struct {
        lf_libexif_format format;
	const char *name;
        uint8_t size;
} lf_libexif_format_table[] = {
        {LF_LIBEXIF_FORMAT_SHORT,     "Short",     2},
        {LF_LIBEXIF_FORMAT_RATIONAL,  "Rational",  8},
        {LF_LIBEXIF_FORMAT_SRATIONAL, "SRational", 8},
        {LF_LIBEXIF_FORMAT_UNDEFINED, "Undefined", 1},
        {LF_LIBEXIF_FORMAT_ASCII,     "ASCII",     1},
        {LF_LIBEXIF_FORMAT_LONG,      "Long",      4},
        {LF_LIBEXIF_FORMAT_BYTE,      "Byte",      1},
	{LF_LIBEXIF_FORMAT_SBYTE,     "SByte",     1},
	{LF_LIBEXIF_FORMAT_SSHORT,    "SShort",    2},
        {LF_LIBEXIF_FORMAT_SLONG,     "SLong",     4},
	{LF_LIBEXIF_FORMAT_FLOAT,     "Float",     4},
	{LF_LIBEXIF_FORMAT_DOUBLE,    "Double",    8},
        {0, NULL, 0}
};

const char *
lf_libexif_format_get_name (lf_libexif_format format)
{
	uint32_t i;


	for (i = 0; lf_libexif_format_table[i].name; i++)
		if (lf_libexif_format_table[i].format == format)
			return lf_libexif_format_table[i].name;
	return NULL;
}

uint8_t
lf_libexif_format_get_size (lf_libexif_format format)
{
	uint32_t i;

	for (i = 0; lf_libexif_format_table[i].size; i++)
		if (lf_libexif_format_table[i].format == format)
			return lf_libexif_format_table[i].size;
	return 0;
}

/*! Format the value of an ExifEntry for human display in a generic way.
 * The output is localized. The formatting is independent of the tag number
 * and is based entirely on the data type.
 * \pre The ExifEntry is already a member of an ExifData.
 * \param[in] e EXIF entry
 * \param[out] val buffer in which to store value
 * \param[in] maxlen the length of the buffer val
 */
static void
lf_libexif_entry_format_value(lf_libexif_entry *e, char *val, size_t maxlen)
{
	lf_libexif_byte v_byte;
	lf_libexif_short v_short;
	lf_libexif_sshort v_sshort;
	lf_libexif_long v_long;
	lf_libexif_rational v_rat;
	lf_libexif_srational v_srat;
	lf_libexif_slong v_slong;
	uint32_t i;
	size_t len;
	const lf_libexif_byte_order o = lf_libexif_data_get_byte_order (e->parent->parent);

	if (!e->size || !maxlen)
		return;
	switch (e->format) {
	case LF_LIBEXIF_FORMAT_UNDEFINED:
		snprintf (val, maxlen, "%" PRIu32 " bytes undefined data", e->size);
		break;
	case LF_LIBEXIF_FORMAT_BYTE:
	case LF_LIBEXIF_FORMAT_SBYTE:
		v_byte = e->data[0];
		snprintf (val, maxlen, "0x%02" PRIx32, v_byte);
		len = strlen (val);
		for (i = 1; i < e->components; i++) {
			v_byte = e->data[i];
			snprintf (val+len, maxlen-len, ", 0x%02" PRIx32, v_byte);
			len += strlen (val+len);
			if (len >= maxlen-1) break;
		}
		break;
	case LF_LIBEXIF_FORMAT_SHORT:
		v_short = lf_libexif_get_short (e->data, o);
		snprintf (val, maxlen, "%" PRIu32, v_short);
		len = strlen (val);
		for (i = 1; i < e->components; i++) {
			v_short = lf_libexif_get_short (e->data +
				(uint32_t)((uint64_t)lf_libexif_format_get_size (e->format) * i), o);
			snprintf (val+len, maxlen-len, ", %" PRIu32, v_short);
			len += strlen (val+len);
			if (len >= maxlen-1) break;
		}
		break;
	case LF_LIBEXIF_FORMAT_SSHORT:
		v_sshort = lf_libexif_get_sshort (e->data, o);
		snprintf (val, maxlen, "%" PRId16, v_sshort);
		len = strlen (val);
		for (i = 1; i < e->components; i++) {
			v_sshort = lf_libexif_get_short (e->data +
				(uint32_t)((uint64_t)lf_libexif_format_get_size (e->format) *
				i), o);
			snprintf (val+len, maxlen-len, ", %" PRId16, v_sshort);
			len += strlen (val+len);
			if (len >= maxlen-1) break;
		}
		break;
	case LF_LIBEXIF_FORMAT_LONG:
		v_long = lf_libexif_get_long (e->data, o);
		snprintf (val, maxlen, "%" PRIu32, (uint32_t) v_long);
		len = strlen (val);
		for (i = 1; i < e->components; i++) {
			v_long = lf_libexif_get_long (e->data +
				(uint32_t)((uint64_t)lf_libexif_format_get_size (e->format) *
				i), o);
			snprintf (val+len, maxlen-len, ", %" PRIu32, (uint32_t) v_long);
			len += strlen (val+len);
			if (len >= maxlen-1) break;
		}
		break;
	case LF_LIBEXIF_FORMAT_SLONG:
		v_slong = lf_libexif_get_slong (e->data, o);
		snprintf (val, maxlen, "%" PRId32, (int32_t) v_slong);
		len = strlen (val);
		for (i = 1; i < e->components; i++) {
			v_slong = lf_libexif_get_slong (e->data +
				(uint32_t)((uint64_t)lf_libexif_format_get_size (e->format) * i), o);
			snprintf (val+len, maxlen-len, ", %" PRId32, (int32_t) v_slong);
			len += strlen (val+len);
			if (len >= maxlen-1) break;
		}
		break;
	case LF_LIBEXIF_FORMAT_ASCII:
		strncpy (val, (char *) e->data, lf_libexif_min_size (maxlen-1, e->size));
		val[lf_libexif_min_size (maxlen-1, e->size)] = 0;
		break;
	case LF_LIBEXIF_FORMAT_RATIONAL:
		len = 0;
		for (i = 0; i < e->components; i++) {
			if (i > 0) {
				snprintf (val+len, maxlen-len, ", ");
				len += strlen (val+len);
			}
			v_rat = lf_libexif_get_rational (
				e->data + 8 * i, o);
			if (v_rat.denominator) {
				/*
				 * Choose the number of significant digits to
				 * display based on the size of the denominator.
				 * It is scaled so that denominators within the
				 * range 13..120 will show 2 decimal points.
				 */
				int decimals = (int)(log10(v_rat.denominator)-0.08+1.0);
				snprintf (val+len, maxlen-len, "%2.*f",
					  decimals,
					  (double) v_rat.numerator /
					  (double) v_rat.denominator);
			} else
				snprintf (val+len, maxlen-len, "%" PRIu32 "/%" PRIu32,
				  (uint32_t) v_rat.numerator,
				  (uint32_t) v_rat.denominator);
			len += strlen (val+len);
			if (len >= maxlen-1) break;
		}
		break;
	case LF_LIBEXIF_FORMAT_SRATIONAL:
		len = 0;
		for (i = 0; i < e->components; i++) {
			if (i > 0) {
				snprintf (val+len, maxlen-len, ", ");
				len += strlen (val+len);
			}
			v_srat = lf_libexif_get_srational (
				e->data + 8 * i, o);
			if (v_srat.denominator && v_srat.denominator > INT32_MIN) {
				int decimals = (int)(log10(abs(v_srat.denominator))-0.08+1.0);
				snprintf (val+len, maxlen-len, "%2.*f",
					  decimals,
					  (double) v_srat.numerator /
					  (double) v_srat.denominator);
			} else
				snprintf (val+len, maxlen-len, "%" PRId32 "/%" PRId32,
				  (int32_t) v_srat.numerator,
				  (int32_t) v_srat.denominator);
			len += strlen (val+len);
			if (len >= maxlen-1) break;
		}
		break;
	case LF_LIBEXIF_FORMAT_DOUBLE:
	case LF_LIBEXIF_FORMAT_FLOAT:
	default:
		snprintf (val, maxlen, "%" PRIu32 " bytes unsupported data type",
			  e->size);
		break;
	}
}


/*! Check if a string consists entirely of a single, repeated character.
 * Up to first n bytes are checked.
 * 
 * \param[in] data pointer of string to check
 * \param[in] ch character to match
 * \param[in] n maximum number of characters to match
 *
 * \return 0 if the string matches or is of zero length, nonzero otherwise
 */
static int
match_repeated_char(const uint8_t *data, uint8_t ch, size_t n)
{
	int i;
	for (i=n; i; --i, ++data) {
		if (*data == 0) {
			i = 0;	/* all bytes before NUL matched */
			break;
		}
		if (*data != ch)
			break;
	}
	return i;
}



static const struct {
	lf_libexif_tag tag;
	const char *strings[10];
} list[] = {
#ifndef NO_VERBOSE_TAG_DATA
  { LF_LIBEXIF_TAG_PLANAR_CONFIGURATION,
    { "Chunky format", "Planar format", NULL}},
  { LF_LIBEXIF_TAG_SENSING_METHOD,
    { "", "Not defined", "One-chip color area sensor",
      "Two-chip color area sensor", "Three-chip color area sensor",
      "Color sequential area sensor", "", "Trilinear sensor",
      "Color sequential linear sensor", NULL}},
  { LF_LIBEXIF_TAG_ORIENTATION,
    { "", "Top-left", "Top-right", "Bottom-right",
      "Bottom-left", "Left-top", "Right-top",
      "Right-bottom", "Left-bottom", NULL}},
  { LF_LIBEXIF_TAG_YCBCR_POSITIONING,
    { "", "Centered", "Co-sited", NULL}},
  { LF_LIBEXIF_TAG_PHOTOMETRIC_INTERPRETATION,
    { "Reversed mono", "Normal mono", "RGB", "Palette", "",
      "CMYK", "YCbCr", "", "CieLAB", NULL}},
  { LF_LIBEXIF_TAG_CUSTOM_RENDERED,
    { "Normal process", "Custom process", NULL}},
  { LF_LIBEXIF_TAG_EXPOSURE_MODE,
    { "Auto exposure", "Manual exposure", "Auto bracket", NULL}},
  { LF_LIBEXIF_TAG_WHITE_BALANCE,
    { "Auto white balance", "Manual white balance", NULL}},
  { LF_LIBEXIF_TAG_SCENE_CAPTURE_TYPE,
    { "Standard", "Landscape", "Portrait",
      "Night scene", NULL}},
  { LF_LIBEXIF_TAG_GAIN_CONTROL,
    { "Normal", "Low gain up", "High gain up",
      "Low gain down", "High gain down", NULL}},
  { LF_LIBEXIF_TAG_SATURATION,
    { "Normal", "Low saturation", "High saturation", NULL}},
  { LF_LIBEXIF_TAG_CONTRAST , {"Normal", "Soft", "Hard", NULL}},
  { LF_LIBEXIF_TAG_SHARPNESS, {"Normal", "Soft", "Hard", NULL}},
#endif
  { 0, {NULL}}
};

static const struct {
  lf_libexif_tag tag;
  struct {
    lf_libexif_short index;
    const char *values[4]; /*!< list of progressively shorter string
			    descriptions; the longest one that fits will be
			    selected */
  } elem[25];
} list2[] = {
#ifndef NO_VERBOSE_TAG_DATA
  { LF_LIBEXIF_TAG_METERING_MODE,
    { {  0, {"Unknown", NULL}},
      {  1, {"Average", "Avg", NULL}},
      {  2, {"Center-weighted average", "Center-weight", NULL}},
      {  3, {"Spot", NULL}},
      {  4, {"Multi spot", NULL}},
      {  5, {"Pattern", NULL}},
      {  6, {"Partial", NULL}},
      {255, {"Other", NULL}},
      {  0, {NULL}}}},
  { LF_LIBEXIF_TAG_COMPRESSION,
    { {1, {"Uncompressed", NULL}},
      {5, {"LZW compression", NULL}},
      {6, {"JPEG compression", NULL}},
      {7, {"JPEG compression", NULL}},
      {8, {"Deflate/ZIP compression", NULL}},
      {32773, {"PackBits compression", NULL}},
      {0, {NULL}}}},
  { LF_LIBEXIF_TAG_LIGHT_SOURCE,
    { {  0, {"Unknown", NULL}},
      {  1, {"Daylight", NULL}},
      {  2, {"Fluorescent", NULL}},
      {  3, {"Tungsten incandescent light", "Tungsten", NULL}},
      {  4, {"Flash", NULL}},
      {  9, {"Fine weather", NULL}},
      { 10, {"Cloudy weather", "Cloudy", NULL}},
      { 11, {"Shade", NULL}},
      { 12, {"Daylight fluorescent", NULL}},
      { 13, {"Day white fluorescent", NULL}},
      { 14, {"Cool white fluorescent", NULL}},
      { 15, {"White fluorescent", NULL}},
      { 17, {"Standard light A", NULL}},
      { 18, {"Standard light B", NULL}},
      { 19, {"Standard light C", NULL}},
      { 20, {"D55", NULL}},
      { 21, {"D65", NULL}},
      { 22, {"D75", NULL}},
      { 24, {"ISO studio tungsten",NULL}},
      {255, {"Other", NULL}},
      {  0, {NULL}}}},
  { LF_LIBEXIF_TAG_FOCAL_PLANE_RESOLUTION_UNIT,
    { {2, {"Inch", "in", NULL}},
      {3, {"Centimeter", "cm", NULL}},
      {0, {NULL}}}},
  { LF_LIBEXIF_TAG_RESOLUTION_UNIT,
    { {2, {"Inch", "in", NULL}},
      {3, {"Centimeter", "cm", NULL}}, 
      {0, {NULL}}}},
  { LF_LIBEXIF_TAG_EXPOSURE_PROGRAM,
    { {0, {"Not defined", NULL}},
      {1, {"Manual", NULL}},
      {2, {"Normal program", "Normal", NULL}},
      {3, {"Aperture priority", "Aperture", NULL}},
      {4, {"Shutter priority","Shutter", NULL}},
      {5, {"Creative program (biased toward depth of field)",
	   "Creative", NULL}},
      {6, {"Creative program (biased toward fast shutter speed)",
	   "Action", NULL}},
      {7, {"Portrait mode (for closeup photos with the background out "
	      "of focus)", "Portrait", NULL}},
      {8, {"Landscape mode (for landscape photos with the background "
	      "in focus)", "Landscape", NULL}},
      {0, {NULL}}}},
  { LF_LIBEXIF_TAG_SENSITIVITY_TYPE,
    { {0, {"Unknown", NULL}},
      {1, {"Standard output sensitivity (SOS)", NULL}},
      {2, {"Recommended exposure index (REI)", NULL}},
      {3, {"ISO speed", NULL}},
      {4, {"Standard output sensitivity (SOS) and recommended exposure index (REI)", NULL}},
      {5, {"Standard output sensitivity (SOS) and ISO speed", NULL}},
      {6, {"Recommended exposure index (REI) and ISO speed", NULL}},
      {7, {"Standard output sensitivity (SOS) and recommended exposure index (REI) and ISO speed", NULL}},
      {0, {NULL}}}},
  { LF_LIBEXIF_TAG_FLASH,
    { {0x0000, {"Flash did not fire", "No flash", NULL}},
      {0x0001, {"Flash fired", "Flash", "Yes", NULL}},
      {0x0005, {"Strobe return light not detected", "Without strobe",
		NULL}},
      {0x0007, {"Strobe return light detected", "With strobe", NULL}},
      {0x0008, {"Flash did not fire", NULL}}, /* Olympus E-330 */
      {0x0009, {"Flash fired, compulsory flash mode", NULL}},
      {0x000d, {"Flash fired, compulsory flash mode, return light "
		   "not detected", NULL}},
      {0x000f, {"Flash fired, compulsory flash mode, return light "
		   "detected", NULL}},
      {0x0010, {"Flash did not fire, compulsory flash mode", NULL}},
      {0x0018, {"Flash did not fire, auto mode", NULL}},
      {0x0019, {"Flash fired, auto mode", NULL}},
      {0x001d, {"Flash fired, auto mode, return light not detected",
		NULL}},
      {0x001f, {"Flash fired, auto mode, return light detected", NULL}},
      {0x0020, {"No flash function",NULL}},
      {0x0041, {"Flash fired, red-eye reduction mode", NULL}},
      {0x0045, {"Flash fired, red-eye reduction mode, return light "
		   "not detected", NULL}},
      {0x0047, {"Flash fired, red-eye reduction mode, return light "
		   "detected", NULL}},
      {0x0049, {"Flash fired, compulsory flash mode, red-eye reduction "
		   "mode", NULL}},
      {0x004d, {"Flash fired, compulsory flash mode, red-eye reduction "
		  "mode, return light not detected", NULL}},
      {0x004f, {"Flash fired, compulsory flash mode, red-eye reduction mode, "
		   "return light detected", NULL}},
      {0x0058, {"Flash did not fire, auto mode, red-eye reduction mode", NULL}},
      {0x0059, {"Flash fired, auto mode, red-eye reduction mode", NULL}},
      {0x005d, {"Flash fired, auto mode, return light not detected, "
		   "red-eye reduction mode", NULL}},
      {0x005f, {"Flash fired, auto mode, return light detected, "
		   "red-eye reduction mode", NULL}},
      {0x0000, {NULL}}}},
  { LF_LIBEXIF_TAG_SUBJECT_DISTANCE_RANGE, 
    { {0, {"Unknown", "?", NULL}},
      {1, {"Macro", NULL}},
      {2, {"Close view", "Close", NULL}},
      {3, {"Distant view", "Distant", NULL}},
      {0, {NULL}}}},
  { LF_LIBEXIF_TAG_COLOR_SPACE,
    { {1, {"sRGB", NULL}},
      {2, {"Adobe RGB", NULL}},
      {0xffff, {"Uncalibrated", NULL}},
      {0x0000, {NULL}}}},
  { LF_LIBEXIF_TAG_COMPOSITE_IMAGE,
    { {0, {"Unknown", NULL}},
      {1, {"Not a composite image", NULL}},
      {2, {"General composite image", NULL}},
      {3, {"Composite image captured while shooting", NULL}},
      {0, {NULL}}}},
#endif
  {0, { { 0, {NULL}}} }
};

const char *
lf_libexif_entry_get_value (lf_libexif_entry *e, char *val, uint32_t maxlen)
{
	uint32_t i, j, k;
	lf_libexif_short v_short, v_short2, v_short3, v_short4;
	lf_libexif_byte v_byte;
	lf_libexif_rational v_rat;
	lf_libexif_srational v_srat;
	char b[64];
	const char *c;
	lf_libexif_byte_order o;
	double d;
	lf_libexif_entry *entry;
	static const struct {
		char label[5];
		char major, minor;
	} versions[] = {
		{"0110", 1,  1},
		{"0120", 1,  2},
		{"0200", 2,  0},
		{"0210", 2,  1},
		{"0220", 2,  2},
		{"0221", 2, 21},
		{"0230", 2,  3},
		{"0231", 2, 31},
		{"0232", 2, 32},
		{""    , 0,  0}
	};


	if (!e || !e->parent || !e->parent->parent || !maxlen || !val)
		return val;

	/* make sure the returned string is zero terminated */
	/* FIXME: this is inefficient in the case of long buffers and should
	 * instead be taken care of on each write instead. */
	memset (val, 0, maxlen);

	/* We need the byte order */
	o = lf_libexif_data_get_byte_order (e->parent->parent);

	/* Sanity check */
	if (e->size != (uint32_t)((uint64_t)e->components * lf_libexif_format_get_size (e->format))) {
		snprintf (val, maxlen, "Invalid size of entry (%" PRIu32 ", "
			"expected %" PRIu32 " x %" PRIu8 ").", e->size, e->components,
				lf_libexif_format_get_size (e->format));
		return val;
	}

	switch (e->tag) {
	case LF_LIBEXIF_TAG_USER_COMMENT:

		/*
		 * The specification says UNDEFINED, but some
		 * manufacturers don't care and use ASCII. If this is the
		 * case here, only refuse to read it if there is no chance
		 * of finding readable data.
		 */
		if ((e->format != LF_LIBEXIF_FORMAT_ASCII) || 
		    (e->size <= 8) ||
		    ( memcmp (e->data, "ASCII\0\0\0"  , 8) &&
		      memcmp (e->data, "UNICODE\0"    , 8) &&
		      memcmp (e->data, "JIS\0\0\0\0\0", 8) &&
		      memcmp (e->data, "\0\0\0\0\0\0\0\0", 8)))
			{
			 if (e->format != LF_LIBEXIF_FORMAT_UNDEFINED) {
			  break;
			 }
			}

		/*
		 * Note that, according to the specification (V2.1, p 40),
		 * the user comment field does not have to be 
		 * NULL terminated.
		 */
		if ((e->size >= 8) && !memcmp (e->data, "ASCII\0\0\0", 8)) {
			strncpy (val, (char *) e->data + 8, lf_libexif_min_size (e->size - 8, maxlen-1));
			break;
		}
		if ((e->size >= 8) && !memcmp (e->data, "UNICODE\0", 8)) {
			strncpy (val, "Unsupported UNICODE string", maxlen-1);
		/* FIXME: use iconv to convert into the locale encoding.
		 * EXIF 2.2 implies (but does not say) that this encoding is
		 * UCS-2.
		 */
			break;
		}
		if ((e->size >= 8) && !memcmp (e->data, "JIS\0\0\0\0\0", 8)) {
			strncpy (val, "Unsupported JIS string", maxlen-1);
		/* FIXME: use iconv to convert into the locale encoding */
			break;
		}

		/* Check if there is really some information in the tag. */
		for (i = 0; (i < e->size) &&
			    (!e->data[i] || (e->data[i] == ' ')); i++);
		if (i == e->size) break;

		/*
		 * If we reach this point, the tag does not
 		 * comply with the standard but seems to contain data.
		 * Print as much as possible.
		 * Note: make sure we do not overwrite the final \0 at maxlen-1
		 */
 		for (j = 0; (i < e->size) && (j < maxlen-1); i++, j++) {
 			val[j] = lf_libexif_isprint (e->data[i]) ? e->data[i] : '.';
		}
		break;

	case LF_LIBEXIF_TAG_EXIF_VERSION:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_UNDEFINED) {
		  break;
		 }
		}
		{
		 if (e->components != 4) {
		  break;
		 }
		}
		strncpy (val, "Unknown Exif Version", maxlen-1);
		for (i = 0; *versions[i].label; i++) {
			if (!memcmp (e->data, versions[i].label, 4)) {
    				snprintf (val, maxlen,
					"Exif Version %d.%d",
					versions[i].major,
					versions[i].minor);
    				break;
			}
		}
		break;
	case LF_LIBEXIF_TAG_FLASH_PIX_VERSION:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_UNDEFINED) {
		  break;
		 }
		}
		{
		 if (e->components != 4) {
		  break;
		 }
		}
		if (!memcmp (e->data, "0100", 4))
			strncpy (val, "FlashPix Version 1.0", maxlen-1);
		else if (!memcmp (e->data, "0101", 4))
			strncpy (val, "FlashPix Version 1.01", maxlen-1);
		else
			strncpy (val, "Unknown FlashPix Version", maxlen-1);
		break;
	case LF_LIBEXIF_TAG_COPYRIGHT:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_ASCII) {
		  break;
		 }
		}

		/*
		 * First part: Photographer.
		 * Some cameras store a string like "   " here. Ignore it.
		 * Remember that a corrupted tag might not be NUL-terminated
		 */
		if (e->size && e->data && match_repeated_char(e->data, ' ', e->size))
			strncpy (val, (char *) e->data, lf_libexif_min_size (maxlen-1, e->size));
		else
			strncpy (val, "[None]", maxlen-1);
		strncat (val, " ", maxlen-1 - strlen (val));
		strncat (val, "(Photographer)", maxlen-1 - strlen (val));

		/* Second part: Editor. */
		strncat (val, " - ", maxlen-1 - strlen (val));
		k = 0;
		if (e->size && e->data) {
			const uint8_t *tagdata = memchr(e->data, 0, e->size);
			if (tagdata++) {
				uint32_t editor_ofs = tagdata - e->data;
				uint32_t remaining = e->size - editor_ofs;
				if (match_repeated_char(tagdata, ' ', remaining)) {
					strncat (val, (const char*)tagdata, lf_libexif_min_size (maxlen-1 - strlen (val), remaining));
					++k;
				}
			}
		}
		if (!k)
			strncat (val, "[None]", maxlen-1 - strlen (val));
		strncat (val, " ", maxlen-1 - strlen (val));
		strncat (val, "(Editor)", maxlen-1 - strlen (val));

		break;
	case LF_LIBEXIF_TAG_FNUMBER:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_RATIONAL) {
		  break;
		 }
		}
		{
		 if (e->components != 1) {
		  break;
		 }
		}
		v_rat = lf_libexif_get_rational (e->data, o);
		if (!v_rat.denominator) {
			lf_libexif_entry_format_value(e, val, maxlen);
			break;
		}
		d = (double) v_rat.numerator / (double) v_rat.denominator;
		snprintf (val, maxlen, "f/%.01f", d);
		break;
	case LF_LIBEXIF_TAG_APERTURE_VALUE:
	case LF_LIBEXIF_TAG_MAX_APERTURE_VALUE:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_RATIONAL) {
		  break;
		 }
		}
		{
		 if (e->components != 1) {
		  break;
		 }
		}
		v_rat = lf_libexif_get_rational (e->data, o);
		if (!v_rat.denominator || (0x80000000 == v_rat.numerator)) {
			lf_libexif_entry_format_value(e, val, maxlen);
			break;
		}
		d = (double) v_rat.numerator / (double) v_rat.denominator;
		snprintf (val, maxlen, "%.02f EV", d);
		snprintf (b, sizeof (b), " (f/%.01f)", pow (2, d / 2.));
		strncat (val, b, maxlen-1 - strlen (val));
		break;
	case LF_LIBEXIF_TAG_FOCAL_LENGTH:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_RATIONAL) {
		  break;
		 }
		}
		{
		 if (e->components != 1) {
		  break;
		 }
		}
		v_rat = lf_libexif_get_rational (e->data, o);
		if (!v_rat.denominator) {
			lf_libexif_entry_format_value(e, val, maxlen);
			break;
		}

		/*
		 * For calculation of the 35mm equivalent,
		 * Minolta cameras need a multiplier that depends on the
		 * camera model.
		 */
		d = 0.;
		entry = lf_libexif_content_get_entry (
			e->parent->parent->ifd[LF_LIBEXIF_IFD_0], LF_LIBEXIF_TAG_MAKE);
		if (entry && entry->data && entry->size >= 7 &&
		    !strncmp ((char *)entry->data, "Minolta", 7)) {
			entry = lf_libexif_content_get_entry (
					e->parent->parent->ifd[LF_LIBEXIF_IFD_0],
					LF_LIBEXIF_TAG_MODEL);
			if (entry && entry->data && entry->size >= 8) {
				if (!strncmp ((char *)entry->data, "DiMAGE 7", 8))
					d = 3.9;
				else if (!strncmp ((char *)entry->data, "DiMAGE 5", 8))
					d = 4.9;
			}
		}
		if (d)
			snprintf (b, sizeof (b), " (35 equivalent: %.0f mm)",
				  (d * (double) v_rat.numerator /
				       (double) v_rat.denominator));
		else
			b[0] = 0;

		d = (double) v_rat.numerator / (double) v_rat.denominator;
		snprintf (val, maxlen, "%.1f mm", d);
		strncat (val, b, maxlen-1 - strlen (val));
		break;
	case LF_LIBEXIF_TAG_SUBJECT_DISTANCE:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_RATIONAL) {
		  break;
		 }
		}
		{
		 if (e->components != 1) {
		  break;
		 }
		}
		v_rat = lf_libexif_get_rational (e->data, o);
		if (!v_rat.denominator) {
			lf_libexif_entry_format_value(e, val, maxlen);
			break;
		}
		d = (double) v_rat.numerator / (double) v_rat.denominator;
		snprintf (val, maxlen, "%.1f m", d);
		break;
	case LF_LIBEXIF_TAG_EXPOSURE_TIME:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_RATIONAL) {
		  break;
		 }
		}
		{
		 if (e->components != 1) {
		  break;
		 }
		}
		v_rat = lf_libexif_get_rational (e->data, o);
		if (!v_rat.denominator) {
			lf_libexif_entry_format_value(e, val, maxlen);
			break;
		}
		d = (double) v_rat.numerator / (double) v_rat.denominator;
		if (d < 1 && d)
			snprintf (val, maxlen, "1/%.0f", 1. / d);
		else
			snprintf (val, maxlen, "%.0f", d);
		strncat (val, " sec.", maxlen-1 - strlen (val));
		break;
	case LF_LIBEXIF_TAG_SHUTTER_SPEED_VALUE:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_SRATIONAL) {
		  break;
		 }
		}
		{
		 if (e->components != 1) {
		  break;
		 }
		}
		v_srat = lf_libexif_get_srational (e->data, o);
		if (!v_srat.denominator) {
			lf_libexif_entry_format_value(e, val, maxlen);
			break;
		}
		d = (double) v_srat.numerator / (double) v_srat.denominator;
		snprintf (val, maxlen, "%.02f EV", d);
		if (pow (2, d))
			d = 1. / pow (2, d);
		if (d < 1 && d)
		  snprintf (b, sizeof (b), " (1/%.0f sec.)", 1. / d);
		else
		  snprintf (b, sizeof (b), " (%.0f sec.)", d);
		strncat (val, b, maxlen-1 - strlen (val));
		break;
	case LF_LIBEXIF_TAG_BRIGHTNESS_VALUE:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_SRATIONAL) {
		  break;
		 }
		}
		{
		 if (e->components != 1) {
		  break;
		 }
		}
		v_srat = lf_libexif_get_srational (e->data, o);
		if (!v_srat.denominator) {
			lf_libexif_entry_format_value(e, val, maxlen);
			break;
		}
		d = (double) v_srat.numerator / (double) v_srat.denominator;
		snprintf (val, maxlen, "%.02f EV", d);
		snprintf (b, sizeof (b), " (%.02f cd/m^2)",
			1. / (3.14159265358979323846 * 0.3048 * 0.3048) * pow (2, d));
		strncat (val, b, maxlen-1 - strlen (val));
		break;
	case LF_LIBEXIF_TAG_FILE_SOURCE:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_UNDEFINED) {
		  break;
		 }
		}
		{
		 if (e->components != 1) {
		  break;
		 }
		}
		v_byte = e->data[0];
		if (v_byte == 3)
			strncpy (val, "DSC", maxlen-1);
		else
			snprintf (val, maxlen, "Internal error (unknown "
				  "value %" PRIu8 ")", v_byte);
		break;
	case LF_LIBEXIF_TAG_COMPONENTS_CONFIGURATION:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_UNDEFINED) {
		  break;
		 }
		}
		{
		 if (e->components != 4) {
		  break;
		 }
		}
		for (i = 0; i < 4; i++) {
			switch (e->data[i]) {
			case 0: c = "-"; break;
			case 1: c = "Y"; break;
			case 2: c = "Cb"; break;
			case 3: c = "Cr"; break;
			case 4: c = "R"; break;
			case 5: c = "G"; break;
			case 6: c = "B"; break;
			default: c = "Reserved"; break;
			}
			strncat (val, c, maxlen-1 - strlen (val));
			if (i < 3)
				strncat (val, " ", maxlen-1 - strlen (val));
		}
		break;
	case LF_LIBEXIF_TAG_EXPOSURE_BIAS_VALUE:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_SRATIONAL) {
		  break;
		 }
		}
		{
		 if (e->components != 1) {
		  break;
		 }
		}
		v_srat = lf_libexif_get_srational (e->data, o);
		if (!v_srat.denominator) {
			lf_libexif_entry_format_value(e, val, maxlen);
			break;
		}
		d = (double) v_srat.numerator / (double) v_srat.denominator;
		snprintf (val, maxlen, "%.02f EV", d);
		break;
	case LF_LIBEXIF_TAG_SCENE_TYPE:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_UNDEFINED) {
		  break;
		 }
		}
		{
		 if (e->components != 1) {
		  break;
		 }
		}
		v_byte = e->data[0];
		if (v_byte == 1)
			strncpy (val, "Directly photographed", maxlen-1);
		else
			snprintf (val, maxlen, "Internal error (unknown "
				  "value %" PRIu8 ")", v_byte);
		break;
	case LF_LIBEXIF_TAG_YCBCR_SUB_SAMPLING:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_SHORT) {
		  break;
		 }
		}
		{
		 if (e->components != 2) {
		  break;
		 }
		}
		v_short  = lf_libexif_get_short (e->data, o);
		v_short2 = lf_libexif_get_short (
			e->data + lf_libexif_format_get_size (e->format),
			o);
		if ((v_short == 2) && (v_short2 == 1))
			strncpy (val, "YCbCr4:2:2", maxlen-1);
		else if ((v_short == 2) && (v_short2 == 2))
			strncpy (val, "YCbCr4:2:0", maxlen-1);
		else
			snprintf (val, maxlen, "%" PRIu32 ", %" PRIu32, v_short, v_short2);
		break;
	case LF_LIBEXIF_TAG_SUBJECT_AREA:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_SHORT) {
		  break;
		 }
		}
		switch (e->components) {
		case 2:
			v_short  = lf_libexif_get_short (e->data, o);
			v_short2 = lf_libexif_get_short (e->data + 2, o);
			snprintf (val, maxlen, "(x,y) = (%" PRIu16 ",%" PRIu16 ")",
				  v_short, v_short2);
			break;
		case 3:
			v_short  = lf_libexif_get_short (e->data, o);
			v_short2 = lf_libexif_get_short (e->data + 2, o);
			v_short3 = lf_libexif_get_short (e->data + 4, o);
			snprintf (val, maxlen, "Within distance %" PRIu16 " of "
				"(x,y) = (%" PRIu16 ",%" PRIu16 ")", v_short3, v_short,
				v_short2);
			break;
		case 4:
			v_short  = lf_libexif_get_short (e->data, o);
			v_short2 = lf_libexif_get_short (e->data + 2, o);
			v_short3 = lf_libexif_get_short (e->data + 4, o);
			v_short4 = lf_libexif_get_short (e->data + 6, o);
			snprintf (val, maxlen, "Within rectangle "
				"(width %" PRIu16 ", height %" PRIu16 ") around "
				"(x,y) = (%" PRIu16 ",%" PRIu16 ")", v_short3, v_short4,
				v_short, v_short2);
			break;
		default:
			snprintf (val, maxlen, "Unexpected number "
				"of components (%" PRIu32 ", expected 2, 3, or 4).",
				e->components);	
		}
		break;
	case LF_LIBEXIF_TAG_GPS_VERSION_ID:
		/* This is only valid in the GPS IFD */
		{
		 if (e->format != LF_LIBEXIF_FORMAT_BYTE) {
		  break;
		 }
		}
		{
		 if (e->components != 4) {
		  break;
		 }
		}
		v_byte = e->data[0];
		snprintf (val, maxlen, "%" PRIu32, v_byte);
		for (i = 1; i < e->components; i++) {
			v_byte = e->data[i];
			snprintf (b, sizeof (b), ".%" PRIu32, v_byte);
			strncat (val, b, maxlen-1 - strlen (val));
		}
		break;
	case LF_LIBEXIF_TAG_INTEROPERABILITY_VERSION:
	/* a.k.a. case EXIF_TAG_GPS_LATITUDE: */
		/* This tag occurs in EXIF_IFD_INTEROPERABILITY */
		if (e->format == LF_LIBEXIF_FORMAT_UNDEFINED) {
			strncpy (val, (char *) e->data, lf_libexif_min_size (maxlen-1, e->size));
			break;
		}
		/* EXIF_TAG_GPS_LATITUDE is the same numerically as
		 * EXIF_TAG_INTEROPERABILITY_VERSION but in EXIF_IFD_GPS
		 */
		lf_libexif_entry_format_value(e, val, maxlen);
		break;
	case LF_LIBEXIF_TAG_GPS_ALTITUDE_REF:
		/* This is only valid in the GPS IFD */
		{
		 if (e->format != LF_LIBEXIF_FORMAT_BYTE) {
		  break;
		 }
		}
		{
		 if (e->components != 1) {
		  break;
		 }
		}
		v_byte = e->data[0];
		if (v_byte == 0)
			strncpy (val, "Sea level", maxlen-1);
		else if (v_byte == 1)
			strncpy (val, "Sea level reference", maxlen-1);
		else
			snprintf (val, maxlen, "Internal error (unknown "
				  "value %" PRIu8 ")", v_byte);
		break;
	case LF_LIBEXIF_TAG_GPS_TIME_STAMP:
		/* This is only valid in the GPS IFD */
		{
		 if (e->format != LF_LIBEXIF_FORMAT_RATIONAL) {
		  break;
		 }
		}
		{
		 if (e->components != 3) {
		  break;
		 }
		}

		v_rat  = lf_libexif_get_rational (e->data, o);
		if (!v_rat.denominator) {
			lf_libexif_entry_format_value(e, val, maxlen);
			break;
		}
		i = v_rat.numerator / v_rat.denominator;

		v_rat = lf_libexif_get_rational (e->data +
					     lf_libexif_format_get_size (e->format),
					   o);
		if (!v_rat.denominator) {
			lf_libexif_entry_format_value(e, val, maxlen);
			break;
		}
		j = v_rat.numerator / v_rat.denominator;

		v_rat = lf_libexif_get_rational (e->data +
					     (uint32_t)((uint64_t)2*lf_libexif_format_get_size (e->format)),
					     o);
		if (!v_rat.denominator) {
			lf_libexif_entry_format_value(e, val, maxlen);
			break;
		}
		d = (double) v_rat.numerator / (double) v_rat.denominator;
		snprintf (val, maxlen, "%02" PRIu32 ":%02" PRIu32 ":%05.2f", i, j, d);
		break;

	case LF_LIBEXIF_TAG_METERING_MODE:
	case LF_LIBEXIF_TAG_COMPRESSION:
	case LF_LIBEXIF_TAG_LIGHT_SOURCE:
	case LF_LIBEXIF_TAG_FOCAL_PLANE_RESOLUTION_UNIT:
	case LF_LIBEXIF_TAG_RESOLUTION_UNIT:
	case LF_LIBEXIF_TAG_EXPOSURE_PROGRAM:
	case LF_LIBEXIF_TAG_SENSITIVITY_TYPE:
	case LF_LIBEXIF_TAG_FLASH:
	case LF_LIBEXIF_TAG_SUBJECT_DISTANCE_RANGE:
	case LF_LIBEXIF_TAG_COLOR_SPACE:
	case LF_LIBEXIF_TAG_COMPOSITE_IMAGE:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_SHORT) {
		  break;
		 }
		}
		{
		 if (e->components != 1) {
		  break;
		 }
		}
		v_short = lf_libexif_get_short (e->data, o);

		/* Search the tag */
		for (i = 0; list2[i].tag && (list2[i].tag != e->tag); i++);
		if (!list2[i].tag) {
			snprintf (val, maxlen, "Internal error (unknown "
				  "value %" PRIu16 ")", v_short);
			break;
		}

		/* Find the value */
		for (j = 0; list2[i].elem[j].values[0] &&
			    (list2[i].elem[j].index < v_short); j++);
		if (list2[i].elem[j].index != v_short) {
			snprintf (val, maxlen, "Internal error (unknown "
				  "value %" PRIu16 ")", v_short);
			break;
		}

		/* Find a short enough value */
		memset (val, 0, maxlen);
		for (k = 0; list2[i].elem[j].values[k]; k++) {
			size_t l = strlen (list2[i].elem[j].values[k]);
			if ((maxlen > l) && (strlen (val) < l))
				strncpy (val, list2[i].elem[j].values[k], maxlen-1);
		}
		if (!val[0]) snprintf (val, maxlen, "%" PRIu16, v_short);

		break;

	case LF_LIBEXIF_TAG_PLANAR_CONFIGURATION:
	case LF_LIBEXIF_TAG_SENSING_METHOD:
	case LF_LIBEXIF_TAG_ORIENTATION:
	case LF_LIBEXIF_TAG_YCBCR_POSITIONING:
	case LF_LIBEXIF_TAG_PHOTOMETRIC_INTERPRETATION:
	case LF_LIBEXIF_TAG_CUSTOM_RENDERED:
	case LF_LIBEXIF_TAG_EXPOSURE_MODE:
	case LF_LIBEXIF_TAG_WHITE_BALANCE:
	case LF_LIBEXIF_TAG_SCENE_CAPTURE_TYPE:
	case LF_LIBEXIF_TAG_GAIN_CONTROL:
	case LF_LIBEXIF_TAG_SATURATION:
	case LF_LIBEXIF_TAG_CONTRAST:
	case LF_LIBEXIF_TAG_SHARPNESS:
		{
		 if (e->format != LF_LIBEXIF_FORMAT_SHORT) {
		  break;
		 }
		}
		{
		 if (e->components != 1) {
		  break;
		 }
		}
		v_short = lf_libexif_get_short (e->data, o);

		/* Search the tag */
		for (i = 0; list[i].tag && (list[i].tag != e->tag); i++);
		if (!list[i].tag) {
			snprintf (val, maxlen, "Internal error (unknown "
				  "value %" PRIu16 ")", v_short);
			break;
		}

		/* Find the value */
		for (j = 0; list[i].strings[j] && (j < v_short); j++);
		if (!list[i].strings[j])
			snprintf (val, maxlen, "%" PRIu16, v_short);
		else if (!*list[i].strings[j])
			snprintf (val, maxlen, "Unknown value %" PRIu16, v_short);
		else
			strncpy (val, list[i].strings[j], maxlen-1);
		break;

	case LF_LIBEXIF_TAG_XP_TITLE:
	case LF_LIBEXIF_TAG_XP_COMMENT:
	case LF_LIBEXIF_TAG_XP_AUTHOR:
	case LF_LIBEXIF_TAG_XP_KEYWORDS:
	case LF_LIBEXIF_TAG_XP_SUBJECT:
	{
		uint8_t *utf16;

		/* Sanity check the size to prevent overflow. Note EXIF files are 64kb at most. */
		if (e->size >= 65536 - sizeof(uint16_t)*2) break;

		/* The tag may not be U+0000-terminated , so make a local
		   U+0000-terminated copy before converting it */
		utf16 = lf_libexif_mem_alloc (e->priv->mem, e->size+sizeof(uint16_t)+1);
		if (!utf16) break;
		memcpy(utf16, e->data, e->size);

		/* NUL terminate the string. If the size is odd (which isn't possible
		 * for a valid UTF16 string), then this will overwrite the high byte of
		 * the final half word, plus add a full zero NUL word at the end.
		 */
		utf16[e->size] = 0;
		utf16[e->size+1] = 0;
		utf16[e->size+2] = 0;

		/* Warning! The texts are converted from UTF16 to UTF8 */
		/* FIXME: use iconv to convert into the locale encoding */
		lf_libexif_convert_utf16_to_utf8(val, maxlen, utf16, e->size+3);
		lf_libexif_mem_free(e->priv->mem, utf16);
		break;
	}

	default:
		/* Use a generic value formatting */
		lf_libexif_entry_format_value(e, val, maxlen);
	}

	return val;
}
