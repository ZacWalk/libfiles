// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Ported from libexif (libexif/pentax): Copyright (c) 2001-2022 Lutz Mueller <lutz@users.sourceforge.net> and the
// libexif contributors, LGPL-2.0-or-later. The code is libexif's own, kept as close to it as C allows, so that what
// it renders reads as libexif's does.
//
// Purpose: libexif's pentax maker note decoder: how it recognises the note, reads its entries and names, and renders
// each value.

#include "libexif_makernote.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// libexif/pentax/mnote-pentax-tag.h

/* mnote-pentax-tag.h
 *
 * Copyright (c) 2002, 2003 Lutz Mueller <lutz@users.sourceforge.net>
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



/*
 * Missing features which are probably in the unknowns somewhere ...
 * 1/ AF Area (Wide, Spot, Free)
 * 2/ AE Metering (Multi segment, Centre-weighted, Spot)
 * 3/ 
 */

enum {
	LF_LIBEXIF_MNOTE_PENTAX_TAG_MODE		= 0x0001,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_QUALITY	= 0x0002,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_FOCUS		= 0x0003,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_FLASH		= 0x0004,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_05	= 0x0005,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_06	= 0x0006,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_WHITE_BALANCE	= 0x0007,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_08	= 0x0008,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_09	= 0x0009,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_ZOOM		= 0x000a,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_SHARPNESS	= 0x000b,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_CONTRAST	= 0x000c,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_SATURATION	= 0x000d,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_14	= 0x000e,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_15	= 0x000f,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_16	= 0x0010,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_17	= 0x0011,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_18	= 0x0012,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_19	= 0x0013,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_ISO_SPEED	= 0x0014,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_21	= 0x0015,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_COLOR		= 0x0017,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_24	= 0x0018,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_25	= 0x0019,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_PRINTIM	= 0x0e00,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_TZ_CITY	= 0x1000,
	LF_LIBEXIF_MNOTE_PENTAX_TAG_TZ_DST		= 0x1001,

	/* Pentax v2, v3: real values + our proprietary base to distinguish from v1 */
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE              = 0x4000,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_MODE		    = 0x0001 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_PREVIEW_SIZE      = 0x0002 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_PREVIEW_LENGTH    = 0x0003 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_PREVIEW_START     = 0x0004 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_MODEL_ID          = 0x0005 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_DATE              = 0x0006 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_TIME              = 0x0007 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_QUALITY           = 0x0008 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_IMAGE_SIZE        = 0x0009 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_PICTURE_MODE      = 0x000b + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_FLASH_MODE        = 0x000c + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_FOCUS_MODE        = 0x000d + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_AFPOINT_SELECTED  = 0x000e + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_AUTO_AFPOINT      = 0x000f + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_FOCUS_POSITION    = 0x0010 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_EXPOSURE_TIME     = 0x0012 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_FNUMBER           = 0x0013 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_ISO               = 0x0014 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_EXPOSURE_COMPENSATION = 0x0016 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_METERING_MODE     = 0x0017 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_AUTO_BRACKETING   = 0x0018 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_WHITE_BALANCE     = 0x0019 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_WHITE_BALANCE_MODE= 0x001a + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_BLUE_BALANCE      = 0x001b + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_RED_BALANCE       = 0x001c + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_FOCAL_LENGTH      = 0x001d + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_DIGITAL_ZOOM      = 0x001e + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_SATURATION        = 0x001f + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_CONTRAST          = 0x0020 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_SHARPNESS         = 0x0021 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_WORLDTIME_LOCATION = 0x0022 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_HOMETOWN_CITY     = 0x0023 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_DESTINATION_CITY  = 0x0024 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_HOMETOWN_DST      = 0x0025 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_DESTINATION_DST   = 0x0026 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_FRAME_NUMBER      = 0x0029 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_IMAGE_PROCESSING  = 0x0032 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_PICTURE_MODE2     = 0x0033 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_DRIVE_MODE        = 0x0034 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_COLOR_SPACE       = 0x0037 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_IMAGE_AREA_OFFSET = 0x0038 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_RAW_IMAGE_SIZE    = 0x0039 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_AFPOINTS_USED     = 0x003c + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_LENS_TYPE         = 0x003f + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_CAMERA_TEMPERATURE = 0x0047 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_NOISE_REDUCTION   = 0x0049 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_FLASH_EXPOSURE_COMP = 0x004d + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_IMAGE_TONE        = 0x004f + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_SHAKE_REDUCTION_INFO = 0x005c + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_BLACK_POINT       = 0x0200 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_WHITE_POINT       = 0x0201 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_AE_INFO           = 0x0206 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_LENS_INFO         = 0x0207 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_FLASH_INFO        = 0x0208 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_CAMERA_INFO       = 0x0215 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_BATTERY_INFO      = 0x0216 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_HOMETOWN_CITY_CODE = 0x1000 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_PENTAX2_TAG_DESTINATION_CITY_CODE = 0x1001 + LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,

	/* Casio v2: some Casio v2 tags match Pentax v2 tags */
	LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE               = LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_PREVIEW_START      = 0x2000 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_WHITE_BALANCE_BIAS = 0x2011 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_WHITE_BALANCE      = 0x2012 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_OBJECT_DISTANCE    = 0x2022 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_FLASH_DISTANCE     = 0x2034 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_RECORD_MODE        = 0x3000 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_SELF_TIMER         = 0x3001 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_QUALITY            = 0x3002 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_FOCUS_MODE         = 0x3003 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_TIME_ZONE          = 0x3006 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_BESTSHOT_MODE      = 0x3007 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_CCS_ISO_SENSITIVITY = 0x3014 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_COLOR_MODE         = 0x3015 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_ENHANCEMENT        = 0x3016 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE,
	LF_LIBEXIF_MNOTE_CASIO2_TAG_FINER              = 0x3017 + LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE
};
typedef uint32_t lf_libexif_mnote_pentax_tag;

static const char *lf_libexif_mnote_pentax_tag_get_name        (lf_libexif_mnote_pentax_tag tag);
static const char *lf_libexif_mnote_pentax_tag_get_title       (lf_libexif_mnote_pentax_tag tag);
static const char *lf_libexif_mnote_pentax_tag_get_description (lf_libexif_mnote_pentax_tag tag);

// libexif/pentax/mnote-pentax-entry.h

/* mnote-pentax-entry.h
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



typedef struct lf_libexif_mnote_pentax_entry        lf_libexif_mnote_pentax_entry;

struct lf_libexif_mnote_pentax_entry {
	lf_libexif_mnote_pentax_tag tag;
	lf_libexif_format format;
	uint32_t components;

	uint8_t *data;
	uint32_t size;

	lf_libexif_byte_order order;
};

static char *lf_libexif_mnote_pentax_entry_get_value (lf_libexif_mnote_pentax_entry *entry, char *val, uint32_t maxlen);

// libexif/pentax/exif-mnote-data-pentax.h

/* exif-mnote-data-pentax.h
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



typedef uint32_t PentaxVersion;
enum {pentaxV1 = 1, pentaxV2 = 2, pentaxV3 = 3, casioV2 = 4 };

typedef struct lf_libexif_mnote_data_pentax lf_libexif_mnote_data_pentax;

struct lf_libexif_mnote_data_pentax {
	lf_libexif_mnote_data parent;

	lf_libexif_mnote_pentax_entry *entries;
	uint32_t count;

	lf_libexif_byte_order order;
	uint32_t offset;

	PentaxVersion version;
};

/*! Detect if MakerNote is recognized as one handled by the Pentax module.
 * 
 * \param[in] ed image #ExifData to identify as as a Pentax type
 * \param[in] e #ExifEntry for EXIF_TAG_MAKER_NOTE, from within ed but
 *   duplicated here for convenience
 * \return 0 if not recognized, nonzero if recognized. The specific nonzero 
 *   value returned may identify a subtype unique within this module.
 */
int lf_libexif_mnote_data_pentax_identify (const lf_libexif_data *ed, const lf_libexif_entry *e);

lf_libexif_mnote_data *lf_libexif_mnote_data_pentax_new (lf_libexif_mem *);

// libexif/pentax/mnote-pentax-tag.c

/* mnote-pentax-tag.c:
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
	lf_libexif_mnote_pentax_tag tag;
	const char *name;
	const char *title;
	const char *description;
} table[] = {
#ifndef NO_VERBOSE_TAG_STRINGS
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_MODE, "Mode", "Capture Mode", ""},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_QUALITY, "Quality", "Quality Level", ""},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_FOCUS, "Focus", "Focus Mode", ""},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_FLASH, "Flash", "Flash Mode", ""},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_05, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_06, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_WHITE_BALANCE, "WhiteBalance", "White Balance", ""},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_08, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_09, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_ZOOM, "Zoom", "Zoom", NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_SHARPNESS, "Sharpness", "Sharpness", ""},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_CONTRAST, "Contrast", "Contrast", ""},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_SATURATION, "Saturation", "Saturation", ""},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_14, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_15, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_16, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_17, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_18, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_19, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_ISO_SPEED, "ISOSpeed", "ISO Speed", ""},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_21, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_COLOR, "Color", "Colors", ""},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_24, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_UNKNOWN_25, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_PRINTIM, "PrintIM", "PrintIM Settings", ""},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_TZ_CITY, "TimeZone", "Time Zone", ""},
	{LF_LIBEXIF_MNOTE_PENTAX_TAG_TZ_DST, "DaylightSavings", "Daylight Savings", ""},

	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_MODE, "Mode", "Capture Mode", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_PREVIEW_SIZE, "PentaxPreviewSize", "Preview Size", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_PREVIEW_LENGTH, "PentaxPreviewLength", "Preview Length", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_PREVIEW_START, "PentaxPreviewStart", "Preview Start", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_MODEL_ID, "ModelID", "Model Identification", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_DATE, "Date", "Date", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_TIME, "Time", "Time", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_QUALITY, "Quality", "Quality Level", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_IMAGE_SIZE, "ImageSize", "Image Size", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_PICTURE_MODE, "PictureMode", "Picture Mode", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_FLASH_MODE, "FlashMode", "Flash Mode", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_FOCUS_MODE, "FocusMode", "Focus Mode", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_AFPOINT_SELECTED, "AFPointSelected", "AF Point Selected", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_AUTO_AFPOINT, "AutoAFPoint", "Auto AF Point", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_FOCUS_POSITION, "FocusPosition", "Focus Position", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_EXPOSURE_TIME, "ExposureTime", "Exposure Time", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_FNUMBER, "FNumber", "F-Number", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_ISO, "ISO", "ISO Number", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_EXPOSURE_COMPENSATION, "ExposureCompensation", "Exposure Compensation", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_METERING_MODE, "MeteringMode", "Metering Mode", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_AUTO_BRACKETING, "AutoBracketing", "Auto Bracketing", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_WHITE_BALANCE, "WhiteBalance", "White Balance", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_WHITE_BALANCE_MODE, "WhiteBalanceMode", "White Balance Mode", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_BLUE_BALANCE, "BlueBalance", "Blue Balance", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_RED_BALANCE, "RedBalance", "Red Balance", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_FOCAL_LENGTH, "FocalLength", "Focal Length", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_DIGITAL_ZOOM, "DigitalZoom", "Digital Zoom", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_SATURATION, "Saturation", "Saturation", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_CONTRAST, "Contrast", "Contrast", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_SHARPNESS, "Sharpness", "Sharpness", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_WORLDTIME_LOCATION, "WorldTimeLocation", "World Time Location", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_HOMETOWN_CITY, "HometownCity", "Hometown City", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_DESTINATION_CITY, "DestinationCity", "Destination City", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_HOMETOWN_DST, "HometownDST,", "Hometown DST", "Home Daylight Savings Time"},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_DESTINATION_DST, "DestinationDST", "Destination DST", "Destination Daylight Savings Time"},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_FRAME_NUMBER, "FrameNumber", "Frame Number", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_IMAGE_PROCESSING, "ImageProcessing", "Image Processing", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_PICTURE_MODE2, "PictureMode2", "Picture Mode (2)", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_DRIVE_MODE, "DriveMode", "Drive Mode", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_COLOR_SPACE, "ColorSpace", "Color Space", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_IMAGE_AREA_OFFSET, "ImageAreaOffset", "Image Area Offset", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_RAW_IMAGE_SIZE, "RawImageSize", "Raw Image Size", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_AFPOINTS_USED, "AfPointsUsed,", "Autofocus Points Used", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_LENS_TYPE, "LensType", "Lens Type", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_CAMERA_TEMPERATURE, "CameraTemperature", "Camera Temperature", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_NOISE_REDUCTION, "NoiseReduction", "Noise Reduction", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_FLASH_EXPOSURE_COMP, "FlashExposureComp", "Flash Exposure Compensation", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_IMAGE_TONE, "ImageTone", "Image Tone", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_SHAKE_REDUCTION_INFO, "ShakeReductionInfo,", "Shake Reduction Info", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_BLACK_POINT, "BlackPoint", "Black Point", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_WHITE_POINT, "WhitePoint", "White Point", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_AE_INFO, "AEInfo", "AE Info", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_LENS_INFO, "LensInfo", "Lens Info", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_FLASH_INFO, "FlashInfo", "Flash Info", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_CAMERA_INFO, "CameraInfo", "Camera Info", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_BATTERY_INFO, "BatteryInfo", "Battery Info", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_HOMETOWN_CITY_CODE, "HometownCityCode", "Hometown City Code", ""},
	{LF_LIBEXIF_MNOTE_PENTAX2_TAG_DESTINATION_CITY_CODE, "DestinationCityCode", "Destination City Code", ""},

	{LF_LIBEXIF_MNOTE_CASIO2_TAG_PREVIEW_START, "CasioPreviewStart", "Preview Start", ""},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_WHITE_BALANCE_BIAS, "WhiteBalanceBias", "White Balance Bias", ""},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_WHITE_BALANCE, "WhiteBalance", "White Balance", ""},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_OBJECT_DISTANCE, "ObjectDistance", "Object Distance", "Distance of photographed object in millimeters."},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_FLASH_DISTANCE, "FlashDistance", "Flash Distance", ""},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_RECORD_MODE, "RecordMode", "Record Mode", ""},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_SELF_TIMER, "SelfTimer", "Self-timer", ""},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_QUALITY, "CasioQuality", "Quality Level", ""},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_FOCUS_MODE, "CasioFocusMode", "Focus Mode", ""},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_TIME_ZONE, "TimeZone", "Time Zone", ""},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_BESTSHOT_MODE, "BestshotMode", "Bestshot Mode", ""},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_CCS_ISO_SENSITIVITY, "CCSISOSensitivity", "CCS ISO Sensitivity", ""},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_COLOR_MODE, "ColorMode", "Color Mode", ""},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_ENHANCEMENT, "Enhancement", "Enhancement", ""},
	{LF_LIBEXIF_MNOTE_CASIO2_TAG_FINER, "Finer", "Finer", ""},
#endif
	{0, NULL, NULL, NULL}
};

static const char *
lf_libexif_mnote_pentax_tag_get_name (lf_libexif_mnote_pentax_tag t)
{
	uint32_t i;

	for (i = 0; i < sizeof (table) / sizeof (table[0]); i++)
		if (table[i].tag == t) return (table[i].name);
	return NULL;
}

static const char *
lf_libexif_mnote_pentax_tag_get_title (lf_libexif_mnote_pentax_tag t)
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
lf_libexif_mnote_pentax_tag_get_description (lf_libexif_mnote_pentax_tag t)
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

// libexif/pentax/mnote-pentax-entry.c

/* mnote-pentax-entry.c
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
	lf_libexif_mnote_pentax_tag tag;
	struct {
		int index;
		const char *string;
	} elem[33];
} items[] = {
#ifndef NO_VERBOSE_TAG_DATA
  { LF_LIBEXIF_MNOTE_PENTAX_TAG_MODE,
    { {0, "Auto"},
      {1, "Night scene"},
      {2, "Manual"},
      {4, "Multi-exposure"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX_TAG_QUALITY,
    { {0, "Good"},
      {1, "Better"},
      {2, "Best"},{0,NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX_TAG_FOCUS,
    { {2, "Custom"},
      {3, "Auto"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX_TAG_FLASH,
    { {1, "Auto"},
      {2, "Flash on"},
      {4, "Flash off"},
      {6, "Red-eye reduction"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX_TAG_WHITE_BALANCE,
    { {0, "Auto"},
      {1, "Daylight"},
      {2, "Shade"},
      {3, "Tungsten"},
      {4, "Fluorescent"},
      {5, "Manual"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX_TAG_SHARPNESS,
    { {0, "Normal"},
      {1, "Soft"},
      {2, "Hard"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX_TAG_CONTRAST,
    { {0, "Normal"},
      {1, "Low"},
      {2, "High"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX_TAG_SATURATION,
    { {0, "Normal"},
      {1, "Low"},
      {2, "High"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX_TAG_ISO_SPEED,
    { {10,  "100"},
      {16,  "200"},
      {100, "100"},
      {200, "200"},
      { 0,  NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX_TAG_COLOR,
    { {1, "Full"},
      {2, "Black & white"},
      {3, "Sepia"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX2_TAG_MODE,
    { {0, "Auto"},
      {1, "Night scene"},
      {2, "Manual"},
      {4, "Multi-exposure"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX2_TAG_QUALITY,
    { {0, "Good"},
      {1, "Better"},
      {2, "Best"},
      {3, "TIFF"},
      {4, "RAW"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX2_TAG_IMAGE_SIZE,
    { {0, "640x480"},
      {1, "Full"},
      {2, "1024x768"},
      {3, "1280x960"},
      {4, "1600x1200"},
      {5, "2048x1536"},
      {8, "2560x1920 or 2304x1728"},
      {9, "3072x2304"},
      {10, "3264x2448"},
      {19, "320x240"},
      {20, "2288x1712"},
      {21, "2592x1944"},
      {22, "2304x1728 or 2592x1944"},
      {23, "3056x2296"},
      {25, "2816x2212 or 2816x2112"},
      {27, "3648x2736"},
      {36, "3008x2008"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX2_TAG_PICTURE_MODE,
    { {0, "Program"},
      {2, "Program AE"},
      {3, "Manual"},
      {5, "Portrait"},
      {6, "Landscape"},
      {8, "Sport"},
      {9, "Night scene"},
      {11, "Soft"},
      {12, "Surf & snow"},
      {13, "Sunset or candlelight"},
      {14, "Autumn"},
      {15, "Macro"},
      {17, "Fireworks"},
      {18, "Text"},
      {19, "Panorama"},
      {30, "Self portrait"},
      {31, "Illustrations"},
      {33, "Digital filter"},
      {37, "Museum"},
      {38, "Food"},
      {40, "Green mode"},
      {49, "Light pet"},
      {50, "Dark pet"},
      {51, "Medium pet"},
      {53, "Underwater"},
      {54, "Candlelight"},
      {55, "Natural skin tone"},
      {56, "Synchro sound record"},
      {58, "Frame composite"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX2_TAG_FLASH_MODE,
    { {0x0000, "Auto, did not fire"},
      {0x0001, "Off"},
      {0x0003, "Auto, did not fire, red-eye reduction"},
      {0x0100, "Auto, fired"},
      {0x0102, "On"},
      {0x0103, "Auto, fired, red-eye reduction"},
      {0x0104, "On, red-eye reduction"},
      {0x0105, "On, wireless"},
      {0x0108, "On, soft"},
      {0x0109, "On, slow-sync"},
      {0x010a, "On, slow-sync, red-eye reduction"},
      {0x010b, "On, trailing-curtain sync"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX2_TAG_FOCUS_MODE,
    { {0, "Normal"},
      {1, "Macro"},
      {2, "Infinity"},
      {3, "Manual"},
      {5, "Pan focus"},
      {16, "AF-S"},
      {17, "AF-C"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX2_TAG_AFPOINT_SELECTED,
    { {1, "Upper-left"},
      {2, "Top"},
      {3, "Upper-right"},
      {4, "Left"},
      {5, "Mid-left"},
      {6, "Center"},
      {7, "Mid-right"},
      {8, "Right"},
      {9, "Lower-left"},
      {10, "Bottom"},
      {11, "Lower-right"},
      {0xfffe, "Fixed center"},
      {0xffff, "Auto"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX2_TAG_AUTO_AFPOINT,
    { {0, "Multiple"},
      {1, "Top-left"},
      {2, "Top-center"},
      {3, "Top-right"},
      {4, "Left"},
      {5, "Center"},
      {6, "Right"},
      {7, "Bottom-left"},
      {8, "Bottom-center"},
      {9, "Bottom-right"},
      {0xffff, "None"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX2_TAG_WHITE_BALANCE,
    { {0, "Auto"},
      {1, "Daylight"},
      {2, "Shade"},
      {3, "Fluorescent"},
      {4, "Tungsten"},
      {5, "Manual"},
      {6, "Daylight fluorescent"},
      {7, "Day white fluorescent"},
      {8, "White fluorescent"},
      {9, "Flash"},
      {10, "Cloudy"},
      {0xfffe, "Unknown"},
      {0xffff, "User selected"},
      {0, NULL}}},
  {LF_LIBEXIF_MNOTE_CASIO2_TAG_BESTSHOT_MODE, 
    { {0, "Off"},
      {1, "On"},
      {0, NULL}}},
#endif
  {0, {{0, NULL}}}
};

/* Two-component values */
static const struct {
	lf_libexif_mnote_pentax_tag tag;
	struct {
		int index1, index2;
		const char *string;
	} elem[39];
} items2[] = {
#ifndef NO_VERBOSE_TAG_DATA
  { LF_LIBEXIF_MNOTE_PENTAX2_TAG_IMAGE_SIZE,
    { {0, 0, "2304x1728"},
      {4, 0, "1600x1200"},
      {5, 0, "2048x1536"},
      {8, 0, "2560x1920"},
      {34, 0, "1536x1024"},
      {36, 0, "3008x2008 or 3040x2024"},
      {37, 0, "3008x2000"},
      {35, 1, "2400x1600"},
      {32, 2, "960x480"},
      {33, 2, "1152x768"},
      {34, 2, "1536x1024"},
      {0,  0, NULL}}},
  { LF_LIBEXIF_MNOTE_PENTAX2_TAG_PICTURE_MODE,
    { {0,   0, "Auto"},
      {5,   0, "Portrait"},
      {53,  0, "Underwater"},
      {255, 0, "Digital filter?"},
      {5,   1, "Portrait"},
      {9,   1, "Night scene"},
      {13,  1, "Candlelight"},
      {15,  1, "Macro"},
      {53,  1, "Underwater"},
      {0,   2, "Program AE"},
      {5,   2, "Portrait"},
      {6,   2, "Landscape"},
      {0,   0, NULL}}},
#endif
  {0, {{0, 0, NULL}}}
};

static char *
lf_libexif_mnote_pentax_entry_get_value (lf_libexif_mnote_pentax_entry *entry,
			      char *val, uint32_t maxlen)
{
	lf_libexif_long vl;
	lf_libexif_slong vsl;
	lf_libexif_short vs, vs2;
	lf_libexif_sshort vss;
	int i = 0, j = 0;

	if (!entry) return (NULL);
	if (maxlen < 1) return (NULL);

	memset (val, 0, maxlen);
	maxlen--;

	switch (entry->tag) {
	  case LF_LIBEXIF_MNOTE_PENTAX_TAG_MODE:
	  case LF_LIBEXIF_MNOTE_PENTAX_TAG_QUALITY:
	  case LF_LIBEXIF_MNOTE_PENTAX_TAG_FOCUS:
	  case LF_LIBEXIF_MNOTE_PENTAX_TAG_FLASH:
	  case LF_LIBEXIF_MNOTE_PENTAX_TAG_WHITE_BALANCE:
	  case LF_LIBEXIF_MNOTE_PENTAX_TAG_SHARPNESS:
	  case LF_LIBEXIF_MNOTE_PENTAX_TAG_CONTRAST:
	  case LF_LIBEXIF_MNOTE_PENTAX_TAG_SATURATION:
	  case LF_LIBEXIF_MNOTE_PENTAX_TAG_ISO_SPEED:
	  case LF_LIBEXIF_MNOTE_PENTAX_TAG_COLOR:
	  case LF_LIBEXIF_MNOTE_PENTAX2_TAG_MODE:
	  case LF_LIBEXIF_MNOTE_PENTAX2_TAG_QUALITY:
	  case LF_LIBEXIF_MNOTE_PENTAX2_TAG_FLASH_MODE:
	  case LF_LIBEXIF_MNOTE_PENTAX2_TAG_FOCUS_MODE:
	  case LF_LIBEXIF_MNOTE_PENTAX2_TAG_AFPOINT_SELECTED:
	  case LF_LIBEXIF_MNOTE_PENTAX2_TAG_AUTO_AFPOINT:
	  case LF_LIBEXIF_MNOTE_PENTAX2_TAG_WHITE_BALANCE:
	  case LF_LIBEXIF_MNOTE_PENTAX2_TAG_PICTURE_MODE:
	  case LF_LIBEXIF_MNOTE_PENTAX2_TAG_IMAGE_SIZE:
	  case LF_LIBEXIF_MNOTE_CASIO2_TAG_BESTSHOT_MODE:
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
		 if ((entry->components != 1) && (entry->components != 2)) {
		  snprintf (val, maxlen,
		   "Invalid number of components (%i, "
		   "expected %i or %i).", (int) entry->components,
		   (int) 1, (int) 2);
		  break;
		 }
		}
		if (entry->components == 1) {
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
		} else {
			/* Two-component values */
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
			 if ((entry->components != 1) && (entry->components != 2)) {
			  snprintf (val, maxlen,
			   "Invalid number of components (%i, "
			   "expected %i or %i).", (int) entry->components,
			   (int) 1, (int) 2);
			  break;
			 }
			}
			vs = lf_libexif_get_short (entry->data, entry->order);
			vs2 = ((uint32_t)lf_libexif_get_short (entry->data+2, entry->order)) << 16;

			/* search the tag */
			for (i = 0; (items2[i].tag && items2[i].tag != entry->tag); i++);
			if (!items2[i].tag) {
				snprintf (val, maxlen,
					  "Internal error (unknown value %" PRIu16 " %" PRIu16 ")", vs, vs2);
			  	break;
			}

			/* find the value */
			for (j = 0; items2[i].elem[j].string && ((items2[i].elem[j].index2 < vs2)
				|| ((items2[i].elem[j].index2 == vs2) && (items2[i].elem[j].index1 < vs))); j++);
			if ((items2[i].elem[j].index1 != vs) || (items2[i].elem[j].index2 != vs2)) {
				snprintf (val, maxlen,
					  "Internal error (unknown value %" PRId16 " %" PRId16 ")", vs, vs2);
				break;
			}
			strncpy (val, items2[i].elem[j].string, maxlen);
		}
		break;

	case LF_LIBEXIF_MNOTE_PENTAX_TAG_ZOOM:
		{
		 if (entry->format != LF_LIBEXIF_FORMAT_LONG) {
		  snprintf (val, maxlen,
		   "Invalid format '%s', "
		   "expected '%s'.",
		   lf_libexif_format_get_name (entry->format),
		   lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_LONG));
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
		vl = lf_libexif_get_long (entry->data, entry->order);
		snprintf (val, maxlen, "%" PRIu32, (uint32_t) vl);
		break;
	case LF_LIBEXIF_MNOTE_PENTAX_TAG_PRINTIM:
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
		 if (entry->components != 124) {
		  snprintf (val, maxlen,
		   "Invalid number of components (%i, "
		   "expected %i).", (int) entry->components, (int) 124);
		  break;
		 }
		}
		snprintf (val, maxlen, "%" PRIu32 " bytes unknown data",
			entry->size);
		break;
	case LF_LIBEXIF_MNOTE_PENTAX_TAG_TZ_CITY:
	case LF_LIBEXIF_MNOTE_PENTAX_TAG_TZ_DST:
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
		strncpy (val, (char*)entry->data, lf_libexif_min_size(maxlen, entry->size));
		break;
	case LF_LIBEXIF_MNOTE_PENTAX2_TAG_DATE:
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
		/* Note: format is UNDEFINED, not SHORT -> order is fixed: MOTOROLA */
		vs = lf_libexif_get_short (entry->data, LF_LIBEXIF_BYTE_ORDER_MOTOROLA);
		snprintf (val, maxlen, "%" PRId16 ":%02" PRIu8 ":%02" PRIu8, vs, entry->data[2], entry->data[3]);
		break;
	case LF_LIBEXIF_MNOTE_PENTAX2_TAG_TIME:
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
		 if ((entry->components != 3) && (entry->components != 4)) {
		  snprintf (val, maxlen,
		   "Invalid number of components (%i, "
		   "expected %i or %i).", (int) entry->components,
		   (int) 3, (int) 4);
		  break;
		 }
		}
		snprintf (val, maxlen, "%02" PRIu8 ":%02" PRIu8 ":%02" PRIu8, entry->data[0], entry->data[1], entry->data[2]);
		break;
	default:
		switch (entry->format) {
		case LF_LIBEXIF_FORMAT_ASCII:
		  strncpy (val, (char *)entry->data, lf_libexif_min_size(maxlen, entry->size));
		  break;
		case LF_LIBEXIF_FORMAT_SHORT:
		  {
			const uint8_t *data = entry->data;
			size_t k, len = strlen(val), sizeleft;

			sizeleft = entry->size;
			for(k=0; k<entry->components; k++) {
				if (sizeleft < 2)
					break;
				vs = lf_libexif_get_short (data, entry->order);
				snprintf (val+len, maxlen-len, "%" PRIu16 " ", vs);
				len = strlen(val);
				data += 2;
				sizeleft -= 2;
			}
		  }
		  break;
		case LF_LIBEXIF_FORMAT_SSHORT:
		  {
			const uint8_t *data = entry->data;
			size_t k, len = strlen(val), sizeleft;

			sizeleft = entry->size;
			for(k=0; k<entry->components; k++) {
				if (sizeleft < 2)
					break;
				vss = lf_libexif_get_sshort (data, entry->order);
				snprintf (val+len, maxlen-len, "%" PRId16 " ", vss);
				len = strlen(val);
				data += 2;
				sizeleft -= 2;
			}
		  }
		  break;
		case LF_LIBEXIF_FORMAT_LONG:
		  {
			const uint8_t *data = entry->data;
			size_t k, len = strlen(val), sizeleft;

			sizeleft = entry->size;
			for(k=0; k<entry->components; k++) {
				if (sizeleft < 4)
					break;
				vl = lf_libexif_get_long (data, entry->order);
				snprintf (val+len, maxlen-len, "%" PRIu32 " ", (uint32_t) vl);
				len = strlen(val);
				data += 4;
				sizeleft -= 4;
			}
		  }
		  break;
		case LF_LIBEXIF_FORMAT_SLONG:
		  {
			const uint8_t *data = entry->data;
			size_t k, len = strlen(val), sizeleft;

			sizeleft = entry->size;
			for(k=0; k<entry->components; k++) {
				if (sizeleft < 4)
					break;
				vsl = lf_libexif_get_slong (data, entry->order);
				snprintf (val+len, maxlen-len, "%" PRId32 " ", (int32_t) vsl);
				len = strlen(val);
				data += 4;
				sizeleft -= 4;
			}
		  }
		  break;
		case LF_LIBEXIF_FORMAT_UNDEFINED:
		default:
		  snprintf (val, maxlen, "%" PRIu32 " bytes unknown data",
			  entry->size);
		  break;
		}
		break;
	}

	return val;
}

// libexif/pentax/exif-mnote-data-pentax.c

/* exif-mnote-data-pentax.c
 *
 * Copyright (c) 2002, 2003 Lutz Mueller <lutz@users.sourceforge.net>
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





static void
lf_libexif_mnote_data_pentax_clear (lf_libexif_mnote_data_pentax *n)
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
lf_libexif_mnote_data_pentax_free (lf_libexif_mnote_data *n)
{
	if (!n) return;

	lf_libexif_mnote_data_pentax_clear ((lf_libexif_mnote_data_pentax *) n);
}

static char *
lf_libexif_mnote_data_pentax_get_value (lf_libexif_mnote_data *d, uint32_t i, char *val, uint32_t maxlen)
{
	lf_libexif_mnote_data_pentax *n = (lf_libexif_mnote_data_pentax *) d;

	if (!n) return NULL;
	if (n->count <= i) return NULL;
	return lf_libexif_mnote_pentax_entry_get_value (&n->entries[i], val, maxlen);
}

/** 
 * @brief save the MnoteData from ne to buf
 * 
 * @param ne extract the data from this structure 
 * @param *buf write the mnoteData to this buffer (buffer will be allocated)
 * @param buf_size the final size of the buffer
 */
static void
lf_libexif_mnote_data_pentax_save (lf_libexif_mnote_data *ne,
		uint8_t **buf, uint32_t *buf_size)
{
	lf_libexif_mnote_data_pentax *n = (lf_libexif_mnote_data_pentax *) ne;
	size_t i, datao,
	  base = 0,	/* internal MakerNote tag number offset */
	  o2 = 4 + 2;  	/* offset to first tag entry, past header */

	if (!n || !buf || !buf_size) return;
	datao = n->offset; /* this MakerNote style uses offsets
			      based on main IFD, not makernote IFD */

	/*
	 * Allocate enough memory for header, the number of entries, entries,
	 * and next IFD pointer
	 */
	*buf_size = o2 + 2 + n->count * 12 + 4;
	switch (n->version) {
	case casioV2:
		base = LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE;
		*buf = lf_libexif_mem_alloc (ne->mem, *buf_size);
		if (!*buf) {
			return;
		}
		/* Write the magic header */
		strcpy ((char *)*buf, "QVC");
		lf_libexif_set_short (*buf + 4, n->order, (lf_libexif_short) 0);

		break;

	case pentaxV3:
		base = LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE;
		*buf = lf_libexif_mem_alloc (ne->mem, *buf_size);
		if (!*buf) {
			return;
		}

		/* Write the magic header */
		strcpy ((char *)*buf, "AOC");
		lf_libexif_set_short (*buf + 4, n->order, (lf_libexif_short) (
			(n->order == LF_LIBEXIF_BYTE_ORDER_INTEL) ?
			('I' << 8) | 'I' :
			('M' << 8) | 'M'));
		break;

	case pentaxV2:
		base = LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE;
		*buf = lf_libexif_mem_alloc (ne->mem, *buf_size);
		if (!*buf) {
			return;
		}

		/* Write the magic header */
		strcpy ((char *)*buf, "AOC");
		lf_libexif_set_short (*buf + 4, n->order, (lf_libexif_short) 0);
		break;

	case pentaxV1:
		/* It looks like this format doesn't have a magic header as
		 * such, just has a fixed number of entries equal to 0x001b */
		*buf_size -= 6;
		o2 -= 6;
		*buf = lf_libexif_mem_alloc (ne->mem, *buf_size);
		if (!*buf) {
			return;
		}
		break;

	default:
		/* internal error */
		return;
	}

	/* Write the number of entries. */
	lf_libexif_set_short (*buf + o2, n->order, (lf_libexif_short) n->count);
	o2 += 2;

	/* Save each entry */
	for (i = 0; i < n->count; i++) {
		size_t doff;	/* offset to current data portion of tag */
		size_t s;
		uint8_t *t;
		size_t o = o2 + i * 12;   /* current offset into output buffer */
		lf_libexif_set_short (*buf + o + 0, n->order,
				(lf_libexif_short) (n->entries[i].tag - base));
		lf_libexif_set_short (*buf + o + 2, n->order,
				(lf_libexif_short) n->entries[i].format);
		lf_libexif_set_long  (*buf + o + 4, n->order,
				n->entries[i].components);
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
			size_t ts = *buf_size + s;
			doff = *buf_size;
			t = lf_libexif_mem_realloc (ne->mem, *buf,
						 *buf_size, sizeof (char) * ts);
			if (!t) {
				return;
			}
			*buf = t;
			*buf_size = ts;
			lf_libexif_set_long (*buf + o, n->order, datao + doff);
		} else
			doff = o;

		/* Write the data. */
		if (n->entries[i].data) {
			memcpy (*buf + doff, n->entries[i].data, s);
		} else {
			/* Most certainly damaged input file */
			memset (*buf + doff, 0, s);
		}
	}

	/* Sanity check the buffer size */
	if (*buf_size < (o2 + n->count * 12 + 4)) {
	}

	/* Reset next IFD pointer */
	lf_libexif_set_long (*buf + o2 + n->count * 12, n->order, 0);
}

static void
lf_libexif_mnote_data_pentax_load (lf_libexif_mnote_data *en,
		const uint8_t *buf, uint32_t buf_size)
{
	lf_libexif_mnote_data_pentax *n = (lf_libexif_mnote_data_pentax *) en;
	size_t i, tcount, o, datao, base = 0;
	lf_libexif_short c;

	if (!n) return;

	if (!buf || !buf_size) {
		return;
	}
	datao = 6 + n->offset;
	if ( (( (datao) >= (buf_size)) || ((8) > (buf_size)) || ((datao) > (buf_size) - (8) ))) {
		return;
	}

	/* Detect variant of Pentax/Casio MakerNote found */
	if (!memcmp(buf + datao, "AOC", 4)) {
		if ((buf[datao + 4] == 'I') && (buf[datao + 5] == 'I')) {
			n->version = pentaxV3;
			n->order = LF_LIBEXIF_BYTE_ORDER_INTEL;
		} else if ((buf[datao + 4] == 'M') && (buf[datao + 5] == 'M')) {
			n->version = pentaxV3;
			n->order = LF_LIBEXIF_BYTE_ORDER_MOTOROLA;
		} else {
			/* Uses Casio v2 tags */
			n->version = pentaxV2;
		}
		datao += 4 + 2;
		base = LF_LIBEXIF_MNOTE_PENTAX2_TAG_BASE;
	} else if (!memcmp(buf + datao, "QVC", 4)) {
		n->version = casioV2;
		base = LF_LIBEXIF_MNOTE_CASIO2_TAG_BASE;
		datao += 4 + 2;
	} else {
		/* probably assert(!memcmp(buf + datao, "\x00\x1b", 2)) */
		n->version = pentaxV1;
	}

	/* Read the number of tags */
	c = lf_libexif_get_short (buf + datao, n->order);
	datao += 2;

	/* Just use an arbitrary max tag limit here to avoid needing to much memory or time. There are 102 named tags currently.
	 * The format allows specifying the same range of memory as often as it can, so this multiplies quickly. */
	if (c > 200) {
		return;
	}


	/* Remove any old entries */
	lf_libexif_mnote_data_pentax_clear (n);

	/* Reserve enough space for all the possible MakerNote tags */
	n->entries = lf_libexif_mem_alloc (en->mem, sizeof (lf_libexif_mnote_pentax_entry) * c);
	if (!n->entries) {
		return;
	}

	/* Parse all c entries, storing ones that are successfully parsed */
	tcount = 0;
	for (i = c, o = datao; i; --i, o += 12) {
		size_t s;

		memset(&n->entries[tcount], 0, sizeof(lf_libexif_mnote_pentax_entry));
		if ( (( (o) >= (buf_size)) || ((12) > (buf_size)) || ((o) > (buf_size) - (12) ))) {
			break;
		}

		n->entries[tcount].tag        = lf_libexif_get_short (buf + o + 0, n->order) + base;
		n->entries[tcount].format     = lf_libexif_get_short (buf + o + 2, n->order);
		n->entries[tcount].components = lf_libexif_get_long  (buf + o + 4, n->order);
		n->entries[tcount].order      = n->order;


		/* Check if we overflow the multiplication. Use buf_size as the max size for integer overflow detection,
		 * we will check the buffer sizes closer later. */
		if (	lf_libexif_format_get_size (n->entries[tcount].format) &&
			buf_size / lf_libexif_format_get_size (n->entries[tcount].format) < n->entries[tcount].components
		) {
			break;
		}
		/*
		 * Size? If bigger than 4 bytes, the actual data is not
		 * in the entry but somewhere else (offset).
		 */
		s = (uint32_t)((uint64_t)lf_libexif_format_get_size (n->entries[tcount].format) *
                                      n->entries[tcount].components);
		n->entries[tcount].size = s;
		if (s) {
			size_t dataofs = o + 8;
			if (s > 4)
				/* The data in this case is merely a pointer */
			   	dataofs = lf_libexif_get_long (buf + dataofs, n->order) + 6;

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
lf_libexif_mnote_data_pentax_count (lf_libexif_mnote_data *n)
{
	return n ? ((lf_libexif_mnote_data_pentax *) n)->count : 0;
}

static uint32_t
lf_libexif_mnote_data_pentax_get_id (lf_libexif_mnote_data *d, uint32_t n)
{
	lf_libexif_mnote_data_pentax *note = (lf_libexif_mnote_data_pentax *) d;

	if (!note) return 0;
	if (note->count <= n) return 0;
	return note->entries[n].tag;
}

static const char *
lf_libexif_mnote_data_pentax_get_name (lf_libexif_mnote_data *d, uint32_t n)
{
	lf_libexif_mnote_data_pentax *note = (lf_libexif_mnote_data_pentax *) d;

	if (!note) return NULL;
	if (note->count <= n) return NULL;
	return lf_libexif_mnote_pentax_tag_get_name (note->entries[n].tag);
}

static const char *
lf_libexif_mnote_data_pentax_get_title (lf_libexif_mnote_data *d, uint32_t n)
{
	lf_libexif_mnote_data_pentax *note = (lf_libexif_mnote_data_pentax *) d;

	if (!note) return NULL;
	if (note->count <= n) return NULL;
	return lf_libexif_mnote_pentax_tag_get_title (note->entries[n].tag);
}

static const char *
lf_libexif_mnote_data_pentax_get_description (lf_libexif_mnote_data *d, uint32_t n)
{
	lf_libexif_mnote_data_pentax *note = (lf_libexif_mnote_data_pentax *) d;
	
	if (!note) return NULL;
	if (note->count <= n) return NULL;
	return lf_libexif_mnote_pentax_tag_get_description (note->entries[n].tag);
}

static void
lf_libexif_mnote_data_pentax_set_offset (lf_libexif_mnote_data *d, uint32_t o)
{
	if (d) ((lf_libexif_mnote_data_pentax *) d)->offset = o;
}

static void
lf_libexif_mnote_data_pentax_set_byte_order (lf_libexif_mnote_data *d, lf_libexif_byte_order o)
{
	lf_libexif_byte_order o_orig;
	lf_libexif_mnote_data_pentax *n = (lf_libexif_mnote_data_pentax *) d;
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

int
lf_libexif_mnote_data_pentax_identify (const lf_libexif_data *ed, const lf_libexif_entry *e)
{
	(void) ed;  /* unused */
	if ((e->size >= 8) && !memcmp (e->data, "AOC", 4)) {
		if (((e->data[4] == 'I') && (e->data[5] == 'I')) ||
		    ((e->data[4] == 'M') && (e->data[5] == 'M')))
			return pentaxV3;
		else
			/* Uses Casio v2 tags */
			return pentaxV2;
	}

	if ((e->size >= 8) && !memcmp (e->data, "QVC", 4))
		return casioV2;

	/* This isn't a very robust test, so make sure it's done last */
	/* Maybe we should additionally check for a make of Asahi or Pentax */
	if ((e->size >= 2) && (e->data[0] == 0x00) && (e->data[1] == 0x1b))
		return pentaxV1;

	return 0;
}

lf_libexif_mnote_data *
lf_libexif_mnote_data_pentax_new (lf_libexif_mem *mem)
{
	lf_libexif_mnote_data *d;

	if (!mem) return NULL;

	d = lf_libexif_mem_alloc (mem, sizeof (lf_libexif_mnote_data_pentax));
	if (!d) return NULL;

	lf_libexif_mnote_data_construct (d, mem);

	/* Set up function pointers */
	d->methods.free            = lf_libexif_mnote_data_pentax_free;
	d->methods.set_byte_order  = lf_libexif_mnote_data_pentax_set_byte_order;
	d->methods.set_offset      = lf_libexif_mnote_data_pentax_set_offset;
	d->methods.load            = lf_libexif_mnote_data_pentax_load;
	d->methods.save            = lf_libexif_mnote_data_pentax_save;
	d->methods.count           = lf_libexif_mnote_data_pentax_count;
	d->methods.get_id          = lf_libexif_mnote_data_pentax_get_id;
	d->methods.get_name        = lf_libexif_mnote_data_pentax_get_name;
	d->methods.get_title       = lf_libexif_mnote_data_pentax_get_title;
	d->methods.get_description = lf_libexif_mnote_data_pentax_get_description;
	d->methods.get_value       = lf_libexif_mnote_data_pentax_get_value;

	return d;
}
