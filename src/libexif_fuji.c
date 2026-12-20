// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Ported from libexif (libexif/fuji): Copyright (c) 2001-2022 Lutz Mueller <lutz@users.sourceforge.net> and the
// libexif contributors, LGPL-2.0-or-later. The code is libexif's own, kept as close to it as C allows, so that what
// it renders reads as libexif's does.
//
// Purpose: libexif's fuji maker note decoder: how it recognises the note, reads its entries and names, and renders
// each value.

#include "libexif_makernote.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// libexif/fuji/mnote-fuji-tag.h

/* mnote-fuji-tag.h
 *
 * Copyright (c) 2002 Lutz Mueller <lutz@users.sourceforge.net>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful, 
 * but WITHOUT ANY WARRANTY; without even the implied warranty of 
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details. 
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301  USA.
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */




enum {
	LF_LIBEXIF_MNOTE_FUJI_TAG_VERSION                  = 0x0000,
	LF_LIBEXIF_MNOTE_FUJI_TAG_SERIAL_NUMBER            = 0x0010,
	LF_LIBEXIF_MNOTE_FUJI_TAG_QUALITY                  = 0x1000,
	LF_LIBEXIF_MNOTE_FUJI_TAG_SHARPNESS                = 0x1001,
	LF_LIBEXIF_MNOTE_FUJI_TAG_WHITE_BALANCE            = 0x1002,
	LF_LIBEXIF_MNOTE_FUJI_TAG_COLOR                    = 0x1003,
	LF_LIBEXIF_MNOTE_FUJI_TAG_TONE                     = 0x1004,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1006             = 0x1006,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1007             = 0x1007,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1008             = 0x1008,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1009             = 0x1009,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_100A             = 0x100A,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_100B             = 0x100B,
	LF_LIBEXIF_MNOTE_FUJI_TAG_FLASH_MODE               = 0x1010,
	LF_LIBEXIF_MNOTE_FUJI_TAG_FLASH_STRENGTH           = 0x1011,
	LF_LIBEXIF_MNOTE_FUJI_TAG_MACRO                    = 0x1020,
	LF_LIBEXIF_MNOTE_FUJI_TAG_FOCUS_MODE               = 0x1021,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1022             = 0x1022,
	LF_LIBEXIF_MNOTE_FUJI_TAG_FOCUS_POINT              = 0x1023,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1024             = 0x1024,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1025             = 0x1025,
	LF_LIBEXIF_MNOTE_FUJI_TAG_SLOW_SYNC                = 0x1030,
	LF_LIBEXIF_MNOTE_FUJI_TAG_PICTURE_MODE             = 0x1031,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1032             = 0x1032,
	LF_LIBEXIF_MNOTE_FUJI_TAG_CONT_TAKING              = 0x1100,
	LF_LIBEXIF_MNOTE_FUJI_TAG_SEQUENCE_NUMBER          = 0x1101,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1200             = 0x1200,
	LF_LIBEXIF_MNOTE_FUJI_TAG_FINEPIX_COLOR            = 0x1210,
	LF_LIBEXIF_MNOTE_FUJI_TAG_BLUR_CHECK               = 0x1300,
	LF_LIBEXIF_MNOTE_FUJI_TAG_FOCUS_CHECK              = 0x1301,
	LF_LIBEXIF_MNOTE_FUJI_TAG_AUTO_EXPOSURE_CHECK      = 0x1302,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1303             = 0x1303,
	LF_LIBEXIF_MNOTE_FUJI_TAG_DYNAMIC_RANGE            = 0x1400,
	LF_LIBEXIF_MNOTE_FUJI_TAG_FILM_MODE                = 0x1401,
	LF_LIBEXIF_MNOTE_FUJI_TAG_DYNAMIC_RANGE_SETTING    = 0x1402,
	LF_LIBEXIF_MNOTE_FUJI_TAG_DEV_DYNAMIC_RANGE_SETTING= 0x1403,
	LF_LIBEXIF_MNOTE_FUJI_TAG_MIN_FOCAL_LENGTH         = 0x1404,
	LF_LIBEXIF_MNOTE_FUJI_TAG_MAX_FOCAL_LENGTH         = 0x1405,
	LF_LIBEXIF_MNOTE_FUJI_TAG_MAX_APERT_AT_MIN_FOC     = 0x1406,
	LF_LIBEXIF_MNOTE_FUJI_TAG_MAX_APERT_AT_MAX_FOC     = 0x1407,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1408             = 0x1408,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1409             = 0x1409,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_140A             = 0x140A,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1410             = 0x1410,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_1421             = 0x1421,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_4100             = 0x4100,
	LF_LIBEXIF_MNOTE_FUJI_TAG_UNKNOWN_4800             = 0x4800,
	LF_LIBEXIF_MNOTE_FUJI_TAG_FILE_SOURCE              = 0x8000,
	LF_LIBEXIF_MNOTE_FUJI_TAG_ORDER_NUMBER             = 0x8002,
	LF_LIBEXIF_MNOTE_FUJI_TAG_FRAME_NUMBER             = 0x8003
};
typedef uint32_t lf_libexif_mnote_fuji_tag;

static const char *lf_libexif_mnote_fuji_tag_get_name        (lf_libexif_mnote_fuji_tag tag);
static const char *lf_libexif_mnote_fuji_tag_get_title       (lf_libexif_mnote_fuji_tag tag);
static const char *lf_libexif_mnote_fuji_tag_get_description (lf_libexif_mnote_fuji_tag tag);

// libexif/fuji/mnote-fuji-entry.h

/* mnote-fuji-entry.h
 *
 * Copyright (c) 2002 Lutz Mueller <lutz@users.sourceforge.net>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful, 
 * but WITHOUT ANY WARRANTY; without even the implied warranty of 
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details. 
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301  USA.
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */



typedef struct lf_libexif_mnote_fuji_entry        lf_libexif_mnote_fuji_entry;
typedef struct lf_libexif_mnote_fuji_entry_private lf_libexif_mnote_fuji_entry_private;


struct lf_libexif_mnote_fuji_entry {
	lf_libexif_mnote_fuji_tag tag;
	lf_libexif_format format;
	uint32_t components;

	uint8_t *data;
	uint32_t size;

	lf_libexif_byte_order order;
};

static char *lf_libexif_mnote_fuji_entry_get_value (lf_libexif_mnote_fuji_entry *entry, char *val, uint32_t maxlen);

// libexif/fuji/exif-mnote-data-fuji.h

/* exif-mnote-data-fuji.h
 *
 * Copyright (c) 2002 Lutz Mueller <lutz@users.sourceforge.net>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful, 
 * but WITHOUT ANY WARRANTY; without even the implied warranty of 
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details. 
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301  USA.
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */



typedef struct lf_libexif_mnote_data_fuji        lf_libexif_mnote_data_fuji;

struct lf_libexif_mnote_data_fuji {
	lf_libexif_mnote_data parent;

	lf_libexif_mnote_fuji_entry *entries;
	uint32_t count;

	lf_libexif_byte_order order;
	uint32_t offset;
};

/*! Detect if MakerNote is recognized as one handled by the Fuji module.
 * 
 * \param[in] ed image #ExifData to identify as as a Fuji type
 * \param[in] e #ExifEntry for EXIF_TAG_MAKER_NOTE, from within ed but
 *   duplicated here for convenience
 * \return 0 if not recognized, nonzero if recognized. The specific nonzero 
 *   value returned may identify a subtype unique within this module.
 */
int lf_libexif_mnote_data_fuji_identify (const lf_libexif_data *ed, const lf_libexif_entry *e);

lf_libexif_mnote_data *lf_libexif_mnote_data_fuji_new (lf_libexif_mem *);

// libexif/fuji/mnote-fuji-tag.c

/* mnote-fuji-tag.c
 *
 * Copyright (c) 2002 Lutz Mueller <lutz@users.sourceforge.net>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful, 
 * but WITHOUT ANY WARRANTY; without even the implied warranty of 
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details. 
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301  USA.
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */





static const struct {
	lf_libexif_mnote_fuji_tag tag;
	const char *name;
	const char *title;
	const char *description;
} table[] = {
#ifndef NO_VERBOSE_TAG_STRINGS
	{LF_LIBEXIF_MNOTE_FUJI_TAG_VERSION, "Version", "Maker Note Version", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_SERIAL_NUMBER, "SerialNumber", "Serial Number", "This number is unique and based on the date of manufacture."},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_QUALITY, "Quality", "Quality", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_SHARPNESS, "Sharpness", "Sharpness", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_WHITE_BALANCE, "WhiteBalance", "White Balance", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_COLOR, "ChromaticitySaturation", "Chromaticity Saturation", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_TONE, "Contrast", "Contrast", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_FLASH_MODE, "FlashMode", "Flash Mode", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_FLASH_STRENGTH, "FlashStrength", "Flash Firing Strength Compensation", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_MACRO, "MacroMode", "Macro Mode", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_FOCUS_MODE, "FocusingMode", "Focusing Mode", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_FOCUS_POINT, "FocusPoint", "Focus Point", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_SLOW_SYNC, "SlowSynchro", "Slow Synchro Mode", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_PICTURE_MODE, "PictureMode", "Picture Mode", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_CONT_TAKING, "ContinuousTaking", "Continuous Taking", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_SEQUENCE_NUMBER, "ContinuousSequence", "Continuous Sequence Number", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_FINEPIX_COLOR, "FinePixColor", "FinePix Color", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_BLUR_CHECK, "BlurCheck", "Blur Check", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_FOCUS_CHECK, "AutoFocusCheck", "Auto Focus Check", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_AUTO_EXPOSURE_CHECK, "AutoExposureCheck", "Auto Exposure Check", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_DYNAMIC_RANGE, "DynamicRange", "Dynamic Range", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_FILM_MODE, "FilmMode", "Film Simulation Mode", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_DYNAMIC_RANGE_SETTING, "DRangeMode", "Dynamic Range Wide Mode", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_DEV_DYNAMIC_RANGE_SETTING, "DevDRangeMode", "Development Dynamic Range Wide Mode", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_MIN_FOCAL_LENGTH, "MinFocalLen", "Minimum Focal Length", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_MAX_FOCAL_LENGTH, "MaxFocalLen", "Maximum Focal Length", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_MAX_APERT_AT_MIN_FOC, "MaxApertAtMinFoc", "Maximum Aperture at Minimum Focal", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_MAX_APERT_AT_MAX_FOC, "MaxApertAtMaxFoc", "Maximum Aperture at Maximum Focal", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_FILE_SOURCE, "FileSource", "File Source", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_ORDER_NUMBER, "OrderNumber", "Order Number", ""},
	{LF_LIBEXIF_MNOTE_FUJI_TAG_FRAME_NUMBER, "FrameNumber", "Frame Number", ""},
#endif
	{0, NULL, NULL, NULL}
};

static const char *
lf_libexif_mnote_fuji_tag_get_name (lf_libexif_mnote_fuji_tag t)
{
	uint32_t i;

	for (i = 0; i < sizeof (table) / sizeof (table[0]); i++)
		if (table[i].tag == t) return (table[i].name);
	return NULL;
}

static const char *
lf_libexif_mnote_fuji_tag_get_title (lf_libexif_mnote_fuji_tag t)
{
	uint32_t i;

	for (i = 0; i < sizeof (table) / sizeof (table[0]); i++)
		if (table[i].tag == t) {
			if (!table[i].title)
				return NULL;
			return table[i].title;
		}
	return NULL;
}

static const char *
lf_libexif_mnote_fuji_tag_get_description (lf_libexif_mnote_fuji_tag t)
{
	uint32_t i;

	for (i = 0; i < sizeof (table) / sizeof (table[0]); i++)
		if (table[i].tag == t) {
			if (!table[i].description || !*table[i].description)
				return "";
			return table[i].description;
		}
	return NULL;
}

// libexif/fuji/mnote-fuji-entry.c

/* mnote-fuji-entry.c
 *
 * Copyright (c) 2002 Lutz Mueller <lutz@users.sourceforge.net>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful, 
 * but WITHOUT ANY WARRANTY; without even the implied warranty of 
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details. 
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301  USA.
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */







static const struct {
	lf_libexif_mnote_fuji_tag tag;
	struct {
		int index;
		const char *string;
	} elem[22];
} items[] = {
#ifndef NO_VERBOSE_TAG_DATA
  { LF_LIBEXIF_MNOTE_FUJI_TAG_SHARPNESS,
    { {1, "Softest"},
      {2, "Soft"},
      {3, "Normal"},
      {4, "Hard"},
      {5, "Hardest"},
      {0x0082, "Medium soft"},
      {0x0084, "Medium hard"},
      {0x8000, "Film simulation mode"},
      {0xFFFF, "Off"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_WHITE_BALANCE,
    { {0, "Auto"},
      {0x100, "Daylight"},
      {0x200, "Cloudy"},
      {0x300, "Daylight fluorescent"},
      {0x301, "Day white fluorescent"},
      {0x302, "White fluorescent"},
      {0x400, "Incandescent"},
      {0x500, "Flash"},
      {0xF00, "Custom"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_COLOR,
    { {0, "Standard"},
      {0x0080, "Medium high"},
      {0x0100, "High"},
      {0x0180, "Medium low"},
      {0x0200, "Original"},
      {0x0300, "Black & white"},
      {0x8000, "Film simulation mode"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_TONE,
    { {0, "Standard"},
      {0x0080, "Medium hard"},
      {0x0100, "Hard"},
      {0x0180, "Medium soft"},
      {0x0200, "Original"},
      {0x8000, "Film simulation mode"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_FLASH_MODE,
    { {0, "Auto"},
      {1, "On"},
      {2, "Off"},
      {3, "Red-eye reduction"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_MACRO,
    { {0, "Off"},
      {1, "On"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_FOCUS_MODE,
    { {0, "Auto"},
      {1, "Manual"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_SLOW_SYNC,
    { {0, "Off"},
      {1, "On"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_PICTURE_MODE,
    { {0, "Auto"},
      {1, "Portrait"},
      {2, "Landscape"},
      {4, "Sports"},
      {5, "Night"},
      {6, "Program AE"},
      {7, "Natural photo"},
      {8, "Vibration reduction"},
      {0x000A, "Sunset"},
      {0x000B, "Museum"},
      {0x000C, "Party"},
      {0x000D, "Flower"},
      {0x000E, "Text"},
      {0x000F, "NP & flash"},
      {0x0010, "Beach"},
      {0x0011, "Snow"},
      {0x0012, "Fireworks"},
      {0x0013, "Underwater"},
      {0x0100, "Aperture priority AE"},
      {0x0200, "Shutter priority AE"},
      {0x0300, "Manual exposure"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_CONT_TAKING,
    { {0, "Off"},
      {1, "On"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_FINEPIX_COLOR,
    { {0x00, "F-Standard"},
      {0x10, "F-Chrome"},
      {0x30, "F-B&W"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_BLUR_CHECK,
    { {0, "No blur"},
      {1, "Blur warning"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_FOCUS_CHECK,
    { {0, "Focus good"},
      {1, "Out of focus"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_AUTO_EXPOSURE_CHECK,
    { {0, "AE good"},
      {1, "Over exposed"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_DYNAMIC_RANGE,
    { {1, "Standard"},
      {3, "Wide"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_FILM_MODE,
    { {0, "F0/Standard"},
      {0x0100, "F1/Studio portrait"},
      {0x0110, "F1a/Professional portrait"},
      {0x0120, "F1b/Professional portrait"},
      {0x0130, "F1c/Professional portrait"},
      {0x0200, "F2/Fujichrome"},
      {0x0300, "F3/Studio portrait Ex"},
      {0x0400, "F4/Velvia"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_FUJI_TAG_DYNAMIC_RANGE_SETTING,
    { {0, "Auto (100-400%)"},
      {1, "RAW"},
      {0x0100, "Standard (100%)"},
      {0x0200, "Wide1 (230%)"},
      {0x0201, "Wide2 (400%)"},
      {0x8000, "Film simulation mode"},
      {0, NULL}}},
#endif
  {0, {{0, NULL}}}
};


static char *
lf_libexif_mnote_fuji_entry_get_value (lf_libexif_mnote_fuji_entry *entry,
			      char *val, uint32_t maxlen)
{
	lf_libexif_long  vl;
	lf_libexif_slong vsl;
	lf_libexif_short vs, vs2;
	lf_libexif_sshort vss;
	lf_libexif_rational vr;
	lf_libexif_srational vsr;
	int i, j;

	if (!entry) return (NULL);
	if (maxlen < 1) return NULL;

	memset (val, 0, maxlen);
	maxlen--;

	switch (entry->tag) {
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_VERSION:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_UNDEFINED) {
				snprintf (val, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_UNDEFINED));
				break;
			}
		}
		{
			if (entry->components != 4) {
				snprintf (val, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 4);
				break;
			}
		}
		memcpy (val, entry->data, lf_libexif_min_size(maxlen, entry->size));
		break;
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_SHARPNESS:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_WHITE_BALANCE:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_COLOR:
  	  case LF_LIBEXIF_MNOTE_FUJI_TAG_TONE:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_FLASH_MODE:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_MACRO:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_FOCUS_MODE:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_SLOW_SYNC:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_PICTURE_MODE:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_CONT_TAKING:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_FINEPIX_COLOR:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_BLUR_CHECK:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_FOCUS_CHECK:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_AUTO_EXPOSURE_CHECK:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_DYNAMIC_RANGE:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_FILM_MODE:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_DYNAMIC_RANGE_SETTING:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_SHORT) {
				snprintf (val, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SHORT));
				break;
			}
		}
		{
			if (entry->components != 1) {
				snprintf (val, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 1);
				break;
			}
		}
		vs = lf_libexif_get_short (entry->data, entry->order);

		/* search the tag */
		for (i = 0; (items[i].tag && items[i].tag != entry->tag); i++);
		if (!items[i].tag) {
			snprintf (val, maxlen,
				  "Internal error (unknown value %" PRIu16 ")", vs);
		  	break;
		}

		/* find the value */
		for (j = 0; items[i].elem[j].string &&
		    (items[i].elem[j].index < vs); j++);
		if (items[i].elem[j].index != vs) {
			snprintf (val, maxlen,
				  "Internal error (unknown value %" PRIu16 ")", vs);
			break;
		}
		strncpy (val, items[i].elem[j].string, maxlen);
		break;
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_FOCUS_POINT:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_SHORT) {
				snprintf (val, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SHORT));
				break;
			}
		}
		{
			if (entry->components != 2) {
				snprintf (val, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 2);
				break;
			}
		}
		vs = lf_libexif_get_short (entry->data, entry->order);
		vs2 = lf_libexif_get_short (entry->data+2, entry->order);
		snprintf (val, maxlen, "%" PRIu16 ", %" PRIu16, vs, vs2);
		break;
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_MIN_FOCAL_LENGTH:
	  case LF_LIBEXIF_MNOTE_FUJI_TAG_MAX_FOCAL_LENGTH:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_RATIONAL) {
				snprintf (val, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_RATIONAL));
				break;
			}
		}
		{
			if (entry->components != 1) {
				snprintf (val, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 1);
				break;
			}
		}
		vr = lf_libexif_get_rational (entry->data, entry->order);
		if (!vr.denominator) break;
		snprintf (val, maxlen, "%2.2f mm", (double) vr.numerator /
			  vr.denominator);
		break;

	default:
		switch (entry->format) {
		case LF_LIBEXIF_FORMAT_ASCII:
		  strncpy (val, (char *)entry->data, lf_libexif_min_size(maxlen, entry->size));
		  break;
		case LF_LIBEXIF_FORMAT_SHORT:
		  vs = lf_libexif_get_short (entry->data, entry->order);
		  snprintf (val, maxlen, "%" PRIu16, vs);
		  break;
		case LF_LIBEXIF_FORMAT_SSHORT:
		  vss = lf_libexif_get_sshort (entry->data, entry->order);
		  snprintf (val, maxlen, "%" PRId16, vss);
		  break;
		case LF_LIBEXIF_FORMAT_LONG:
		  vl = lf_libexif_get_long (entry->data, entry->order);
		  snprintf (val, maxlen, "%" PRIu32, (uint32_t) vl);
		  break;
		case LF_LIBEXIF_FORMAT_SLONG:
		  vsl = lf_libexif_get_slong (entry->data, entry->order);
		  snprintf (val, maxlen, "%" PRId32, (int32_t) vsl);
		  break;
		case LF_LIBEXIF_FORMAT_RATIONAL:
		  vr = lf_libexif_get_rational (entry->data, entry->order);
		  if (!vr.denominator) break;
		  snprintf (val, maxlen, "%2.4f", (double) vr.numerator /
						    vr.denominator);
		  break;
		case LF_LIBEXIF_FORMAT_SRATIONAL:
		  vsr = lf_libexif_get_srational (entry->data, entry->order);
		  if (!vsr.denominator) break;
		  snprintf (val, maxlen, "%2.4f", (double) vsr.numerator /
			  vsr.denominator);
		  break;
		case LF_LIBEXIF_FORMAT_UNDEFINED:
		default:
		  snprintf (val, maxlen, "%" PRIu32 " bytes unknown data",
 			  entry->size);
		  break;
		}
		break;
	}

	return (val);
}

// libexif/fuji/exif-mnote-data-fuji.c

/* exif-mnote-data-fuji.c
 *
 * Copyright (c) 2002 Lutz Mueller <lutz@users.sourceforge.net>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful, 
 * but WITHOUT ANY WARRANTY; without even the implied warranty of 
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details. 
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301  USA.
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */






struct lf_libexif_mnote_fuji_data_private {
	lf_libexif_byte_order order;
};

static void
lf_libexif_mnote_data_fuji_clear (lf_libexif_mnote_data_fuji *n)
{
	lf_libexif_mnote_data *d = (lf_libexif_mnote_data *) n;
	uint32_t i;

	if (!n) return;

	if (n->entries) {
		for (i = 0; i < n->count; i++)
			if (n->entries[i].data) {
				lf_libexif_mem_free (d->mem, n->entries[i].data);
				n->entries[i].data = NULL;
			}
		lf_libexif_mem_free (d->mem, n->entries);
		n->entries = NULL;
		n->count = 0;
	}
}

static void
lf_libexif_mnote_data_fuji_free (lf_libexif_mnote_data *n)
{
	if (!n) return;

	lf_libexif_mnote_data_fuji_clear ((lf_libexif_mnote_data_fuji *) n);
}

static char *
lf_libexif_mnote_data_fuji_get_value (lf_libexif_mnote_data *d, uint32_t i, char *val, uint32_t maxlen)
{
	lf_libexif_mnote_data_fuji *n = (lf_libexif_mnote_data_fuji *) d;

	if (!d || !val) return NULL;
	if (i >= n->count) return NULL;
/*
	exif_log (d->log, EXIF_LOG_CODE_DEBUG, "ExifMnoteDataFuji",
		  "Querying value for tag '%s'...",
		  mnote_fuji_tag_get_name (n->entries[i].tag));
*/
	return lf_libexif_mnote_fuji_entry_get_value (&n->entries[i], val, maxlen);
}

static void
lf_libexif_mnote_data_fuji_save (lf_libexif_mnote_data *ne, uint8_t **buf,
			   uint32_t *buf_size)
{
	lf_libexif_mnote_data_fuji *n = (lf_libexif_mnote_data_fuji *) ne;
	size_t i, o, s, doff;
	uint8_t *t;
	size_t ts;

	if (!n || !buf || !buf_size) return;

	/*
	 * Allocate enough memory for all entries and the number
	 * of entries.
	 */
	*buf_size = 8 + 4 + 2 + n->count * 12 + 4;
	*buf = lf_libexif_mem_alloc (ne->mem, *buf_size);
	if (!*buf) {
		*buf_size = 0;
		return;
	}

	/*
	 * Header: "FUJIFILM" and 4 bytes offset to the first entry.
	 * As the first entry will start right thereafter, the offset is 12.
	 */
	memcpy (*buf, "FUJIFILM", 8);
	lf_libexif_set_long (*buf + 8, n->order, 12);

	/* Save the number of entries */
	lf_libexif_set_short (*buf + 8 + 4, n->order, (lf_libexif_short) n->count);
	
	/* Save each entry */
	for (i = 0; i < n->count; i++) {
		o = 8 + 4 + 2 + i * 12;
		lf_libexif_set_short (*buf + o + 0, n->order, (lf_libexif_short) n->entries[i].tag);
		lf_libexif_set_short (*buf + o + 2, n->order, (lf_libexif_short) n->entries[i].format);
		lf_libexif_set_long  (*buf + o + 4, n->order, n->entries[i].components);
		o += 8;
		s = (uint32_t)((uint64_t)lf_libexif_format_get_size (n->entries[i].format) *
						n->entries[i].components);
		if (s > 65536) {
			/* Corrupt data: EXIF data size is limited to the
			 * maximum size of a JPEG segment (64 kb).
			 */
			continue;
		}
		if (s > 4) {
			ts = *buf_size + s;

			/* Ensure even offsets. Set padding bytes to 0. */
			if (s & 1) ts += 1;
			t = lf_libexif_mem_realloc (ne->mem, *buf, *buf_size, ts);
			if (!t) {
				return;
			}
			*buf = t;
			*buf_size = ts;
			doff = *buf_size - s;
			if (s & 1) { doff--; *(*buf + *buf_size - 1) = '\0'; }
			lf_libexif_set_long (*buf + o, n->order, doff);
		} else
			doff = o;

		/*
		 * Write the data. Fill unneeded bytes with 0. Do not
		 * crash if data is NULL.
		 */
		if (!n->entries[i].data) memset (*buf + doff, 0, s);
		else memcpy (*buf + doff, n->entries[i].data, s);
	}
}

static void
lf_libexif_mnote_data_fuji_load (lf_libexif_mnote_data *en,
	const uint8_t *buf, uint32_t buf_size)
{
	lf_libexif_mnote_data_fuji *n = (lf_libexif_mnote_data_fuji*) en;
	lf_libexif_long c;
	size_t i, tcount, o, datao;

	if (!n) return;

	if (!buf || !buf_size) {
		return;
	}
	if ( (( (n->offset) >= (buf_size)) || ((6+8+4) > (buf_size)) || ((n->offset) > (buf_size) - (6+8+4) ))) {
		return;
	}
	datao = 6 + n->offset;

	n->order = LF_LIBEXIF_BYTE_ORDER_INTEL;

	datao += lf_libexif_get_long (buf + datao + 8, LF_LIBEXIF_BYTE_ORDER_INTEL);
	if ( (( (datao) >= (buf_size)) || ((2) > (buf_size)) || ((datao) > (buf_size) - (2) ))) {
		return;
	}

	/* Read the number of tags */
	c = lf_libexif_get_short (buf + datao, LF_LIBEXIF_BYTE_ORDER_INTEL);
	datao += 2;

	/* Just use an arbitrary max tag limit here to avoid needing to much memory or time. There are 50 named tags currently.
	 * Fuji XT2 had 56 entries or so, GFX500 has 68. 150 seems a safe upper bound currently.
	 * The format allows specifying the same range of memory as often as it can, so this multiplies quickly. */
	if (c > 150) {
		return;
	}

	/* Remove any old entries */
	lf_libexif_mnote_data_fuji_clear (n);

	/* Reserve enough space for all the possible MakerNote tags */
	n->entries = lf_libexif_mem_alloc (en->mem, sizeof (lf_libexif_mnote_fuji_entry) * c);
	if (!n->entries) {
		return;
	}

	/* Parse all c entries, storing ones that are successfully parsed */
	tcount = 0;
	for (i = c, o = datao; i; --i, o += 12) {
		size_t s;

		memset(&n->entries[tcount], 0, sizeof(lf_libexif_mnote_fuji_entry));
		if ( (( (o) >= (buf_size)) || ((12) > (buf_size)) || ((o) > (buf_size) - (12) ))) {
			break;
		}

		n->entries[tcount].tag        = lf_libexif_get_short (buf + o, n->order);
		n->entries[tcount].format     = lf_libexif_get_short (buf + o + 2, n->order);
		n->entries[tcount].components = lf_libexif_get_long (buf + o + 4, n->order);
		n->entries[tcount].order      = n->order;


		/* Check if we overflow the multiplication. Use buf_size as the max size for integer overflow detection,
		 * we will check the buffer sizes closer later. */
		if (	lf_libexif_format_get_size (n->entries[tcount].format) &&
			buf_size / lf_libexif_format_get_size (n->entries[tcount].format) < n->entries[tcount].components
		) {
			continue;
		}
		/*
		 * Size? If bigger than 4 bytes, the actual data is not
		 * in the entry but somewhere else (offset).
		 */
		s = (uint32_t)((uint64_t)lf_libexif_format_get_size (n->entries[tcount].format) * n->entries[tcount].components);
		n->entries[tcount].size = s;
		if (s) {
			size_t dataofs = o + 8;
			if (s > 4)
				/* The data in this case is merely a pointer */
				dataofs = lf_libexif_get_long (buf + dataofs, n->order) + 6 + n->offset;

			if ( (( (dataofs) >= (buf_size)) || ((s) > (buf_size)) || ((dataofs) > (buf_size) - (s) ))) {
				continue;
			}

			n->entries[tcount].data = lf_libexif_mem_alloc (en->mem, s);
			if (!n->entries[tcount].data) {
				continue;
			}
			memcpy (n->entries[tcount].data, buf + dataofs, s);
		}

		/* Tag was successfully parsed */
		++tcount;
	}
	/* Store the count of successfully parsed tags */
	n->count = tcount;
}

static uint32_t
lf_libexif_mnote_data_fuji_count (lf_libexif_mnote_data *n)
{
	return n ? ((lf_libexif_mnote_data_fuji *) n)->count : 0;
}

static uint32_t
lf_libexif_mnote_data_fuji_get_id (lf_libexif_mnote_data *d, uint32_t n)
{
	lf_libexif_mnote_data_fuji *note = (lf_libexif_mnote_data_fuji *) d;

	if (!note) return 0;
	if (note->count <= n) return 0;
	return note->entries[n].tag;
}

static const char *
lf_libexif_mnote_data_fuji_get_name (lf_libexif_mnote_data *d, uint32_t i)
{
	lf_libexif_mnote_data_fuji *n = (lf_libexif_mnote_data_fuji *) d;

	if (!n) return NULL;
	if (i >= n->count) return NULL;
	return lf_libexif_mnote_fuji_tag_get_name (n->entries[i].tag);
}

static const char *
lf_libexif_mnote_data_fuji_get_title (lf_libexif_mnote_data *d, uint32_t i)
{
	lf_libexif_mnote_data_fuji *n = (lf_libexif_mnote_data_fuji *) d;
	
	if (!n) return NULL;
	if (i >= n->count) return NULL;
        return lf_libexif_mnote_fuji_tag_get_title (n->entries[i].tag);
}

static const char *
lf_libexif_mnote_data_fuji_get_description (lf_libexif_mnote_data *d, uint32_t i)
{
	lf_libexif_mnote_data_fuji *n = (lf_libexif_mnote_data_fuji *) d;
	
	if (!n) return NULL;
	if (i >= n->count) return NULL;
        return lf_libexif_mnote_fuji_tag_get_description (n->entries[i].tag);
}

static void
lf_libexif_mnote_data_fuji_set_byte_order (lf_libexif_mnote_data *d, lf_libexif_byte_order o)
{
	lf_libexif_byte_order o_orig;
	lf_libexif_mnote_data_fuji *n = (lf_libexif_mnote_data_fuji *) d;
	uint32_t i;

	if (!n) return;

	o_orig = n->order;
	n->order = o;
	for (i = 0; i < n->count; i++) {
		if (n->entries[i].components && (n->entries[i].size/n->entries[i].components < lf_libexif_format_get_size (n->entries[i].format)))
			continue;
		n->entries[i].order = o;
		lf_libexif_array_set_byte_order (n->entries[i].format, n->entries[i].data,
				n->entries[i].components, o_orig, o);
	}
}

static void
lf_libexif_mnote_data_fuji_set_offset (lf_libexif_mnote_data *n, uint32_t o)
{
	if (n) ((lf_libexif_mnote_data_fuji *) n)->offset = o;
}

int
lf_libexif_mnote_data_fuji_identify (const lf_libexif_data *ed, const lf_libexif_entry *e)
{
	(void) ed;  /* unused */
	return ((e->size >= 12) && !memcmp (e->data, "FUJIFILM", 8));
}

lf_libexif_mnote_data *
lf_libexif_mnote_data_fuji_new (lf_libexif_mem *mem)
{
	lf_libexif_mnote_data *d;

	if (!mem) return NULL;

	d = lf_libexif_mem_alloc (mem, sizeof (lf_libexif_mnote_data_fuji));
	if (!d) return NULL;

	lf_libexif_mnote_data_construct (d, mem);

	/* Set up function pointers */
	d->methods.free            = lf_libexif_mnote_data_fuji_free;
	d->methods.set_byte_order  = lf_libexif_mnote_data_fuji_set_byte_order;
	d->methods.set_offset      = lf_libexif_mnote_data_fuji_set_offset;
	d->methods.load            = lf_libexif_mnote_data_fuji_load;
	d->methods.save            = lf_libexif_mnote_data_fuji_save;
	d->methods.count           = lf_libexif_mnote_data_fuji_count;
	d->methods.get_id          = lf_libexif_mnote_data_fuji_get_id;
	d->methods.get_name        = lf_libexif_mnote_data_fuji_get_name;
	d->methods.get_title       = lf_libexif_mnote_data_fuji_get_title;
	d->methods.get_description = lf_libexif_mnote_data_fuji_get_description;
	d->methods.get_value       = lf_libexif_mnote_data_fuji_get_value;

	return d;
}
