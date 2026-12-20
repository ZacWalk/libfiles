// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Ported from libexif (libexif/olympus): Copyright (c) 2001-2022 Lutz Mueller <lutz@users.sourceforge.net> and the
// libexif contributors, LGPL-2.0-or-later. The code is libexif's own, kept as close to it as C allows, so that what
// it renders reads as libexif's does.
//
// Purpose: libexif's olympus maker note decoder: how it recognises the note, reads its entries and names, and renders
// each value.

#include "libexif_makernote.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// libexif/olympus/mnote-olympus-tag.h

/* mnote-olympus-tag.h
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

	/* Nikon v.2 */
	LF_LIBEXIF_MNOTE_NIKON_TAG_FIRMWARE                = 0x0001,
	LF_LIBEXIF_MNOTE_NIKON_TAG_ISO                     = 0x0002,
	LF_LIBEXIF_MNOTE_NIKON_TAG_COLORMODE1              = 0x0003,
	LF_LIBEXIF_MNOTE_NIKON_TAG_QUALITY                 = 0x0004,
	LF_LIBEXIF_MNOTE_NIKON_TAG_WHITEBALANCE            = 0x0005,
	LF_LIBEXIF_MNOTE_NIKON_TAG_SHARPENING              = 0x0006,
	LF_LIBEXIF_MNOTE_NIKON_TAG_FOCUSMODE               = 0x0007,
	LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHSETTING            = 0x0008,
	LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHMODE               = 0x0009,
	LF_LIBEXIF_MNOTE_NIKON_TAG_WHITEBALANCEFINE        = 0x000b,
	LF_LIBEXIF_MNOTE_NIKON_TAG_WHITEBALANCERB          = 0x000c,
	LF_LIBEXIF_MNOTE_NIKON_TAG_PROGRAMSHIFT            = 0x000d,
	LF_LIBEXIF_MNOTE_NIKON_TAG_EXPOSUREDIFF            = 0x000e,
	LF_LIBEXIF_MNOTE_NIKON_TAG_ISOSELECTION            = 0x000f,
	LF_LIBEXIF_MNOTE_NIKON_TAG_PREVIEWIMAGE_IFD_POINTER= 0x0011,
	LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHEXPCOMPENSATION    = 0x0012,
	LF_LIBEXIF_MNOTE_NIKON_TAG_ISO2                    = 0x0013,
	LF_LIBEXIF_MNOTE_NIKON_TAG_IMAGEBOUNDARY           = 0x0016,
	LF_LIBEXIF_MNOTE_NIKON_TAG_EXTERNALFLASHEXPCOMPENSATION = 0x0017,
	LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHEXPOSUREBRACKETVAL = 0x0018,
	LF_LIBEXIF_MNOTE_NIKON_TAG_EXPOSUREBRACKETVAL      = 0x0019,
	LF_LIBEXIF_MNOTE_NIKON_TAG_CROPHISPEED      	= 0x001b,
	LF_LIBEXIF_MNOTE_NIKON_TAG_EXPOSURETUNING      	= 0x001c,
	LF_LIBEXIF_MNOTE_NIKON_TAG_SERIALNUMBER      	= 0x001d,
	LF_LIBEXIF_MNOTE_NIKON_TAG_COLORSPACE      	= 0x001e,
	LF_LIBEXIF_MNOTE_NIKON_TAG_VRINFO      		= 0x001f,
	LF_LIBEXIF_MNOTE_NIKON_TAG_IMAGEAUTHENTICATION 	= 0x0020,
	LF_LIBEXIF_MNOTE_NIKON_TAG_FACEDETECT 		= 0x0021,
	LF_LIBEXIF_MNOTE_NIKON_TAG_ACTIVEDLIGHTING 	= 0x0022,
	LF_LIBEXIF_MNOTE_NIKON_TAG_PICTURECONTROLDATA 	= 0x0023,
	LF_LIBEXIF_MNOTE_NIKON_TAG_WORLDTIME 		= 0x0024,
	LF_LIBEXIF_MNOTE_NIKON_TAG_ISOINFO 		= 0x0025,
	LF_LIBEXIF_MNOTE_NIKON_TAG_VIGNETTECONTROL 	= 0x002a,
	LF_LIBEXIF_MNOTE_NIKON_TAG_DISTORTINFO 		= 0x002b,
	LF_LIBEXIF_MNOTE_NIKON_TAG_SHUTTERMODE 		= 0x0034,
	LF_LIBEXIF_MNOTE_NIKON_TAG_HDRINFO 		= 0x0035,
	LF_LIBEXIF_MNOTE_NIKON_TAG_MECHANICALSHUTTERCOUNT 	= 0x0037,
	LF_LIBEXIF_MNOTE_NIKON_TAG_LOCATIONINFO 		= 0x0039,
	LF_LIBEXIF_MNOTE_NIKON_TAG_BLACKLEVEL 		= 0x003d,
	LF_LIBEXIF_MNOTE_NIKON_TAG_IMAGESIZERAW 		= 0x003e,
	LF_LIBEXIF_MNOTE_NIKON_TAG_CROPAREA 		= 0x0045,
	LF_LIBEXIF_MNOTE_NIKON_TAG_NIKONSETTINGS 		= 0x004e,
	LF_LIBEXIF_MNOTE_NIKON_TAG_COLORTEMPERATUREAUTO 	= 0x004f,
	LF_LIBEXIF_MNOTE_NIKON_TAG_IMAGEADJUSTMENT         = 0x0080,
	LF_LIBEXIF_MNOTE_NIKON_TAG_TONECOMPENSATION        = 0x0081,
	LF_LIBEXIF_MNOTE_NIKON_TAG_ADAPTER                 = 0x0082,
	LF_LIBEXIF_MNOTE_NIKON_TAG_LENSTYPE                = 0x0083,
	LF_LIBEXIF_MNOTE_NIKON_TAG_LENS                    = 0x0084,
	LF_LIBEXIF_MNOTE_NIKON_TAG_MANUALFOCUSDISTANCE     = 0x0085,
	LF_LIBEXIF_MNOTE_NIKON_TAG_DIGITALZOOM             = 0x0086,
	LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHUSED               = 0x0087,
	LF_LIBEXIF_MNOTE_NIKON_TAG_AFFOCUSPOSITION         = 0x0088,
	LF_LIBEXIF_MNOTE_NIKON_TAG_BRACKETING              = 0x0089,	/* shootingmode? */
	LF_LIBEXIF_MNOTE_NIKON_TAG_UNKNOWN_0X008A          = 0x008a,
	LF_LIBEXIF_MNOTE_NIKON_TAG_LENS_FSTOPS             = 0x008b,
	LF_LIBEXIF_MNOTE_NIKON_TAG_CURVE                   = 0x008c,
	LF_LIBEXIF_MNOTE_NIKON_TAG_COLORMODE               = 0x008d,
	LF_LIBEXIF_MNOTE_NIKON_TAG_LIGHTTYPE               = 0x0090,
	LF_LIBEXIF_MNOTE_NIKON_TAG_SHOTINFO                = 0x0091,
	LF_LIBEXIF_MNOTE_NIKON_TAG_HUE                     = 0x0092,
	LF_LIBEXIF_MNOTE_NIKON_TAG_SATURATION              = 0x0094,
	LF_LIBEXIF_MNOTE_NIKON_TAG_NOISEREDUCTION          = 0x0095,
	LF_LIBEXIF_MNOTE_NIKON_TAG_COLORBALANCE            = 0x0097,
	LF_LIBEXIF_MNOTE_NIKON_TAG_LENSDATA          	= 0x0098,
	LF_LIBEXIF_MNOTE_NIKON_TAG_SENSORPIXELSIZE         = 0x009a,
	LF_LIBEXIF_MNOTE_NIKON_TAG_UNKNOWN_0X009B          = 0x009b,
	LF_LIBEXIF_MNOTE_NIKON_TAG_RETOUCHHISTORY          = 0x009e,
	LF_LIBEXIF_MNOTE_NIKON_TAG_SERIALNUMBER2		= 0x00a0,
	LF_LIBEXIF_MNOTE_NIKON_TAG_IMAGE_DATASIZE          = 0x00a2,
	LF_LIBEXIF_MNOTE_NIKON_TAG_UNKNOWN_0X00A3          = 0x00a3,
	LF_LIBEXIF_MNOTE_NIKON_TAG_TOTALPICTURES           = 0x00a7,	/* shuttercount */
	LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHINFO          	= 0x00a8,
	LF_LIBEXIF_MNOTE_NIKON_TAG_OPTIMIZATION            = 0x00a9,
	LF_LIBEXIF_MNOTE_NIKON_TAG_SATURATION2             = 0x00aa,
	LF_LIBEXIF_MNOTE_NIKON_TAG_VARIPROGRAM             = 0x00ab,
	LF_LIBEXIF_MNOTE_NIKON_TAG_MULTIEXPOSURE           = 0x00b0,
	LF_LIBEXIF_MNOTE_NIKON_TAG_HIGHISONR           	= 0x00b1,
	LF_LIBEXIF_MNOTE_NIKON_TAG_TONINGEFFECT            = 0x00b3,
	LF_LIBEXIF_MNOTE_NIKON_TAG_POWERUPTIME             = 0x00b6,
	LF_LIBEXIF_MNOTE_NIKON_TAG_AFINFO2             	= 0x00b7,
	LF_LIBEXIF_MNOTE_NIKON_TAG_FILEINFO             	= 0x00b8,
	LF_LIBEXIF_MNOTE_NIKON_TAG_RETOUCHINFO            	= 0x00bb,
	LF_LIBEXIF_MNOTE_NIKON_TAG_CAPTUREEDITORDATA       = 0x0e01,
	LF_LIBEXIF_MNOTE_NIKON_TAG_CAPTUREEDITORVER	= 0x0e09,
	LF_LIBEXIF_MNOTE_NIKON_TAG_UNKNOWN_0X0E0E		= 0x0e0e,
	LF_LIBEXIF_MNOTE_NIKON_TAG_UNKNOWN_0X0E10		= 0x0e10,

	/* Nikon v1: real values + our proprietary base to distinguish from v2 */
	LF_LIBEXIF_MNOTE_NIKON1_TAG_BASE                   = 0x8000,
	LF_LIBEXIF_MNOTE_NIKON1_TAG_UNKNOWN_0X0002         = 0x0002 + LF_LIBEXIF_MNOTE_NIKON1_TAG_BASE,
	LF_LIBEXIF_MNOTE_NIKON1_TAG_QUALITY                = 0x0003 + LF_LIBEXIF_MNOTE_NIKON1_TAG_BASE,
	LF_LIBEXIF_MNOTE_NIKON1_TAG_COLORMODE              = 0x0004 + LF_LIBEXIF_MNOTE_NIKON1_TAG_BASE,
	LF_LIBEXIF_MNOTE_NIKON1_TAG_IMAGEADJUSTMENT        = 0x0005 + LF_LIBEXIF_MNOTE_NIKON1_TAG_BASE,
	LF_LIBEXIF_MNOTE_NIKON1_TAG_CCDSENSITIVITY         = 0x0006 + LF_LIBEXIF_MNOTE_NIKON1_TAG_BASE,
	LF_LIBEXIF_MNOTE_NIKON1_TAG_WHITEBALANCE           = 0x0007 + LF_LIBEXIF_MNOTE_NIKON1_TAG_BASE,
	LF_LIBEXIF_MNOTE_NIKON1_TAG_FOCUS                  = 0x0008 + LF_LIBEXIF_MNOTE_NIKON1_TAG_BASE,
	LF_LIBEXIF_MNOTE_NIKON1_TAG_UNKNOWN_0X0009         = 0x0009 + LF_LIBEXIF_MNOTE_NIKON1_TAG_BASE,
	LF_LIBEXIF_MNOTE_NIKON1_TAG_DIGITALZOOM            = 0x000a + LF_LIBEXIF_MNOTE_NIKON1_TAG_BASE,
	LF_LIBEXIF_MNOTE_NIKON1_TAG_CONVERTER              = 0x000b + LF_LIBEXIF_MNOTE_NIKON1_TAG_BASE,

	/* Olympus and some Sanyo */
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_THUMBNAILIMAGE	= 0x0100,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_MODE			= 0x0200,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_QUALITY		= 0x0201,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_MACRO			= 0x0202,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_BWMODE		= 0x0203,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_DIGIZOOM		= 0x0204,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FOCALPLANEDIAGONAL	= 0x0205,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_LENSDISTORTION	= 0x0206,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_VERSION		= 0x0207,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_INFO			= 0x0208,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_ID			= 0x0209,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_PRECAPTUREFRAMES	= 0x0300,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_WHITEBOARD		= 0x0301,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_ONETOUCHWB		= 0x0302,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_WHITEBALANCEBRACKET	= 0x0303,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_WHITEBALANCEBIAS	= 0x0304,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_DATADUMP		= 0x0f00,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_UNKNOWN_4		= 0x0f04,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SHUTTERSPEED		= 0x1000,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_ISOVALUE		= 0x1001,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_APERTUREVALUE		= 0x1002,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_BRIGHTNESSVALUE	= 0x1003,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FLASHMODE		= 0x1004,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FLASHDEVICE		= 0x1005,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_EXPOSURECOMP		= 0x1006,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SENSORTEMPERATURE	= 0x1007,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_LENSTEMPERATURE	= 0x1008,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_LIGHTCONDITION	= 0x1009,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FOCUSRANGE		= 0x100a,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_MANFOCUS		= 0x100b,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FOCUSDIST		= 0x100c,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_ZOOMSTEPCOUNT		= 0x100d,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FOCUSSTEPCOUNT	= 0x100e,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SHARPNESS		= 0x100f,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FLASHCHARGELEVEL	= 0x1010,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_COLORMATRIX		= 0x1011,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_BLACKLEVEL		= 0x1012,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_WBALANCE		= 0x1015,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_REDBALANCE		= 0x1017,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_BLUEBALANCE		= 0x1018,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_COLORMATRIXNUMBER	= 0x1019,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SERIALNUMBER2		= 0x101a,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FLASHEXPOSURECOMP	= 0x1023,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_INTERNALFLASHTABLE	= 0x1024,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_EXTERNALFLASHGVALUE	= 0x1025,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_EXTERNALFLASHBOUNCE	= 0x1026,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_EXTERNALFLASHZOOM	= 0x1027,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_EXTERNALFLASHMODE	= 0x1028,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_CONTRAST		= 0x1029,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SHARPNESSFACTOR	= 0x102a,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_COLORCONTROL		= 0x102b,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_IMAGEWIDTH		= 0x102e,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_IMAGEHEIGHT		= 0x102f,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SCENEDETECT		= 0x1030,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_COMPRESSIONRATIO	= 0x1034,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_PREVIEWIMAGEVALID	= 0x1035,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_AFRESULT		= 0x1038,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_CCDSCANMODE		= 0x1039,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_NOISEREDUCTION	= 0x103a,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_INFINITYLENSSTEP	= 0x103b,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_NEARLENSSTEP		= 0x103c,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_LIGHTVALUECENTER	= 0x103d,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_LIGHTVALUEPERIPHERY	= 0x103e,

	/* Epson */
	LF_LIBEXIF_MNOTE_EPSON_TAG_IMAGE_WIDTH		= 0x020b,
	LF_LIBEXIF_MNOTE_EPSON_TAG_IMAGE_HEIGHT		= 0x020c,
	LF_LIBEXIF_MNOTE_EPSON_TAG_SOFTWARE		= 0x020d,

	/* Sanyo */
	LF_LIBEXIF_MNOTE_SANYO_TAG_SEQUENTIALSHOT		= 0x020e,
	LF_LIBEXIF_MNOTE_SANYO_TAG_WIDERANGE		= 0x020f,
	LF_LIBEXIF_MNOTE_SANYO_TAG_COLORADJUSTMENTMODE	= 0x0210,
	LF_LIBEXIF_MNOTE_SANYO_TAG_FOCUSMODE		= 0x0212,
	LF_LIBEXIF_MNOTE_SANYO_TAG_QUICKSHOT		= 0x0213,
	LF_LIBEXIF_MNOTE_SANYO_TAG_SELFTIMER		= 0x0214,
	LF_LIBEXIF_MNOTE_SANYO_TAG_VOICEMEMO		= 0x0216,
	LF_LIBEXIF_MNOTE_SANYO_TAG_RECORDSHUTTERRELEASE	= 0x0217,
	LF_LIBEXIF_MNOTE_SANYO_TAG_FLICKERREDUCE		= 0x0218,
	LF_LIBEXIF_MNOTE_SANYO_TAG_OPTICALZOOM		= 0x0219,
	LF_LIBEXIF_MNOTE_SANYO_TAG_CCDSENSITIVITY		= 0x021a,
	LF_LIBEXIF_MNOTE_SANYO_TAG_DIGITALZOOM		= 0x021b,
	LF_LIBEXIF_MNOTE_SANYO_TAG_LIGHTSOURCESPECIAL	= 0x021d,
	LF_LIBEXIF_MNOTE_SANYO_TAG_RESAVED			= 0x021e,
	LF_LIBEXIF_MNOTE_SANYO_TAG_SCENESELECT		= 0x021f,
	LF_LIBEXIF_MNOTE_SANYO_TAG_MANUALFOCUSDISTANCE	= 0x0223,
	LF_LIBEXIF_MNOTE_SANYO_TAG_SEQUENCESHOTINTERVAL	= 0x0224
};
typedef uint32_t lf_libexif_mnote_olympus_tag;

/* Don't use these definitions. They are here for compatibility only. */
enum
{
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_UNKNOWN_1 = LF_LIBEXIF_MNOTE_OLYMPUS_TAG_BWMODE,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_UNKNOWN_2 = LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FOCALPLANEDIAGONAL,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_UNKNOWN_3 = LF_LIBEXIF_MNOTE_OLYMPUS_TAG_LENSDISTORTION,
	LF_LIBEXIF_MNOTE_OLYMPUS_TAG_UNKNOWN_5 = LF_LIBEXIF_MNOTE_OLYMPUS_TAG_DATADUMP,
	LF_LIBEXIF_MNOTE_NIKON_TAG_PREVIEWIMAGE = LF_LIBEXIF_MNOTE_NIKON_TAG_PREVIEWIMAGE_IFD_POINTER
};

/*! Return a textual name of the given tag within the Olympus-style MakerNote.
 * The name is a short, unique, non-localized text string containing only
 * US-ASCII alphanumeric characters.
 *
 * \param[in] tag Olympus-style MakerNote tag
 * \return textual name of the tag, or NULL if the tag is unknown
 */
static const char *lf_libexif_mnote_olympus_tag_get_name        (lf_libexif_mnote_olympus_tag tag);

/*! Return a textual title of the given tag within the Olympus-style MakerNote.
 * The title is a short, localized description of the tag.
 *
 * \param[in] tag Olympus-style MakerNote tag
 * \return textual title of the tag, or NULL if the tag is unknown
 */
static const char *lf_libexif_mnote_olympus_tag_get_title       (lf_libexif_mnote_olympus_tag tag);

/*! Return a verbose textual description of the given tag within the
 * Olympus-style MakerNote.
 * The description is a verbose, localized description of the tag.
 *
 * \param[in] tag EXIF tag
 * \return textual description of the tag, or NULL if the tag is unknown
 */
static const char *lf_libexif_mnote_olympus_tag_get_description (lf_libexif_mnote_olympus_tag tag);

// libexif/olympus/mnote-olympus-entry.h

/* mnote-olympus-entry.h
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



typedef struct lf_libexif_mnote_olympus_entry        lf_libexif_mnote_olympus_entry;

struct lf_libexif_mnote_olympus_entry {
	lf_libexif_mnote_olympus_tag tag;
	lf_libexif_format format;
	uint32_t components;

	uint8_t *data;
	uint32_t size;

	lf_libexif_byte_order order;
};

static char *lf_libexif_mnote_olympus_entry_get_value (lf_libexif_mnote_olympus_entry *entry, char *val, uint32_t maxlen);

// libexif/olympus/exif-mnote-data-olympus.h

/* mnote-olympus-data.h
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



typedef uint32_t OlympusVersion;
enum {
	unrecognized = 0,
	nikonV1 = 1,
	nikonV2 = 2,
	olympusV1 = 3,
	olympusV2 = 4,
	sanyoV1 = 5,
	epsonV1 = 6,
	nikonV0 = 7
};


typedef struct lf_libexif_mnote_data_olympus lf_libexif_mnote_data_olympus;

struct lf_libexif_mnote_data_olympus {
	lf_libexif_mnote_data parent;

	lf_libexif_mnote_olympus_entry *entries;
	uint32_t count;

	lf_libexif_byte_order order;
	uint32_t offset;
	OlympusVersion version;
};

/*! Detect if MakerNote is recognized as one handled by the Olympus module.
 * 
 * \param[in] ed image #ExifData to identify as as an Olympus type
 * \param[in] e #ExifEntry for EXIF_TAG_MAKER_NOTE, from within ed but
 *   duplicated here for convenience
 * \return 0 if not recognized, nonzero if recognized. The specific nonzero 
 *   value returned may identify a subtype unique within this module.
 */
int lf_libexif_mnote_data_olympus_identify (const lf_libexif_data *ed, const lf_libexif_entry *e);

lf_libexif_mnote_data *lf_libexif_mnote_data_olympus_new (lf_libexif_mem *);

// libexif/olympus/mnote-olympus-tag.c

/* mnote-olympus-tag.c:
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
	lf_libexif_mnote_olympus_tag tag;
	const char *name;
	const char *title;
	const char *description;
} table[] = {
#ifndef NO_VERBOSE_TAG_STRINGS
	/* Nikon v2 */
	{LF_LIBEXIF_MNOTE_NIKON_TAG_FIRMWARE,     "Firmware", "Firmware Version", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_ISO,          "ISO", "ISO Setting", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_COLORMODE1,   "ColorMode1", "Color Mode (?)", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_QUALITY,      "Quality", "Quality", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_WHITEBALANCE, "WhiteBalance", "White Balance", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_SHARPENING,   "Sharpening",   "Image Sharpening", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_FOCUSMODE,    "FocusMode",   "Focus Mode", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHSETTING, "FlashSetting",   "Flash Setting", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHMODE,    "FlashMode",    "Flash Mode", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_WHITEBALANCEFINE,"WhiteBalanceFine","White Balance Fine Adjustment", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_WHITEBALANCERB,  "WhiteBalanceRB", "White Balance RB", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_PROGRAMSHIFT,  "ProgramShift", "Program Shift", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_ISOSELECTION,    "ISOSelection", "ISO Selection", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_PREVIEWIMAGE_IFD_POINTER, "PreviewImage", "Preview Image IFD", "Offset of the preview image directory (IFD) inside the file."},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_EXPOSUREDIFF,    "ExposureDiff", "Exposurediff ?", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHEXPCOMPENSATION, "FlashExpCompensation", "Flash Exposure Compensation", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_ISO2,            "ISO", "ISO Setting", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_IMAGEBOUNDARY,   "ImageBoundary", "Image Boundary", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_EXTERNALFLASHEXPCOMPENSATION,  "ExternalFlashExpCompensation", "External Flash Exposure Compensation", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHEXPOSUREBRACKETVAL,  "FlashExposureBracketVal", "Flash Exposure Bracket Value", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_EXPOSUREBRACKETVAL,  "ExposureBracketVal", "Exposure Bracket Value", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_IMAGEADJUSTMENT, "ImageAdjustment", "Image Adjustment", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_TONECOMPENSATION, "ToneCompensation", "Tone Compensation", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_ADAPTER,         "Adapter", "Adapter", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_LENSTYPE,        "LensType", "Lens Type", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_LENS,            "Lens", "Lens", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_MANUALFOCUSDISTANCE, "ManualFocusDistance", "Manual Focus Distance", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_DIGITALZOOM,     "DigitalZoom", "Digital Zoom", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHUSED,       "FlashUsed", "Flash Used", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_AFFOCUSPOSITION, "AFFocusPosition", "AF Focus Position", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_BRACKETING,      "Bracketing", "Bracketing", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_UNKNOWN_0X008A,  NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_LENS_FSTOPS,     "LensFStops", "Lens F Stops", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_CURVE,           "Curve,", "Contrast Curve", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_COLORMODE,       "ColorMode,", "Color Mode", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_LIGHTTYPE,       "LightType,", "Light Type", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_SHOTINFO,	  "ShotInfo", "Shot Info", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_HUE,             "Hue", "Hue Adjustment", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_SATURATION,      "Saturation", "Saturation", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_NOISEREDUCTION,  "NoiseReduction,", "Noise Reduction", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_COLORBALANCE,    "ColorBalance", "Color Balance", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_LENSDATA,        "LensData", "Lens Data", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_SENSORPIXELSIZE, "SensorPixelSize", "Sensor Pixel Size", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_UNKNOWN_0X009B,  NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_RETOUCHHISTORY,  "RetouchHistory", "Retouch History", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_SERIALNUMBER,    "SerialNumber", "Serial Number", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_IMAGE_DATASIZE,  "ImageDataSize", "Image Data Size", "Size of compressed image data in bytes."},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_UNKNOWN_0X00A3,  NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_TOTALPICTURES,   "TotalPictures,", "Total Number of Pictures Taken", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHINFO,       "FlashInfo", "Flash Info", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_OPTIMIZATION,    "Optimization,", "Optimize Image", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_SATURATION,      "Saturation", "Saturation", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_VARIPROGRAM,     "VariProgram", "Vari Program", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_CAPTUREEDITORDATA, "CaptureEditorData", "Capture Editor Data", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_CAPTUREEDITORVER, "CaptureEditorVer", "Capture Editor Version", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_UNKNOWN_0X0E0E,  NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_UNKNOWN_0X0E10,  NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_CROPHISPEED,    "CropHiSpeed", "Crop HiSpeed", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_EXPOSURETUNING, "ExposureTuning", "Exposure Tuning", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_COLORSPACE,     "ColorSpace", "Color Space", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_VRINFO,         "VRInfo", "VR Info", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_IMAGEAUTHENTICATION, "ImageAuthentication", "Image Authentication", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_FACEDETECT,     "FaceDetect", "Face Detect", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_ACTIVEDLIGHTING,"ActiveDLighting", "Active DLighting", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_PICTURECONTROLDATA, "PictureControlData", "Picture Control Data", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_WORLDTIME,      "WorldTime", "World Time", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_ISOINFO,        "ISOInfo", "ISO Info", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_VIGNETTECONTROL,"VignetteControl", "Vignette Control", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_DISTORTINFO,    "DistortInfo", "Distort Info", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_SHUTTERMODE,    "ShutterMode", "Shutter Mode", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_HDRINFO,        "HDRInfo", "HDR Info", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_MECHANICALSHUTTERCOUNT, "MechanicalShutterCount", "Mechanical Shutter Count", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_LOCATIONINFO,   "LocationInfo", "MNOTE_NIKON_TAG_LOCATIONINFO", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_BLACKLEVEL,     "BlackLevel", "Black Level", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_IMAGESIZERAW,   "ImageSizeRaw", "Image Size Raw", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_CROPAREA,       "CropArea", "Crop Area", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_NIKONSETTINGS,  "NikonSettings", "Nikon Settings", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_COLORTEMPERATUREAUTO, "ColorTemperatureAuto", "Color Temperature Auto", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_SERIALNUMBER2,  "SerialNumber2", "Serial Number 2", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_SATURATION2,    "Saturation2", "Saturation 2", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_MULTIEXPOSURE,  "MultiExposure", "Multi Exposure", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_HIGHISONR,      "HighISONr", "High ISO Noise Reduction", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_TONINGEFFECT,   "ToningEffect", "Toning Effect", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_POWERUPTIME,    "PowerupTime", "Powerup Time", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_AFINFO2,        "AFInfo2", "AF Info 2", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_FILEINFO,       "FileInfo", "File Info", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_RETOUCHINFO,    "RetouchInfo", "Retouch Info", ""},
	{LF_LIBEXIF_MNOTE_NIKON_TAG_PREVIEWIMAGE,   "PreviewImage", "Preview Image", ""},
	{LF_LIBEXIF_MNOTE_NIKON1_TAG_UNKNOWN_0X0002, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_NIKON1_TAG_QUALITY,        "Quality", "Quality", ""},
	{LF_LIBEXIF_MNOTE_NIKON1_TAG_COLORMODE,      "ColorMode,", "Color Mode", ""},
	{LF_LIBEXIF_MNOTE_NIKON1_TAG_IMAGEADJUSTMENT, "ImageAdjustment", "Image Adjustment", ""},
	{LF_LIBEXIF_MNOTE_NIKON1_TAG_CCDSENSITIVITY, "CCDSensitivity", "CCD Sensitivity", ""},
	{LF_LIBEXIF_MNOTE_NIKON1_TAG_WHITEBALANCE,   "WhiteBalance", "White Balance", ""},
	{LF_LIBEXIF_MNOTE_NIKON1_TAG_FOCUS,          "Focus", "Focus", ""},
	{LF_LIBEXIF_MNOTE_NIKON1_TAG_UNKNOWN_0X0009, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_NIKON1_TAG_DIGITALZOOM,    "DigitalZoom", "Digital Zoom", ""},
	{LF_LIBEXIF_MNOTE_NIKON1_TAG_CONVERTER,      "Converter", "Converter", ""},

	/* Olympus & some Sanyo */
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_THUMBNAILIMAGE, "ThumbnailImage", "Thumbnail Image", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_MODE, "Mode", "Speed/Sequence/Panorama Direction", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_QUALITY, "Quality", "Quality", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_MACRO, "Macro", "Macro", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_BWMODE, "BWMode", "Black & White Mode", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_DIGIZOOM, "DigiZoom", "Digital Zoom", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FOCALPLANEDIAGONAL, "FocalPlaneDiagonal", "Focal Plane Diagonal", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_LENSDISTORTION, "LensDistortionParams", "Lens Distortion Parameters", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_VERSION, "FirmwareVersion", "Firmware Version", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_INFO, "Info", "Info", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_ID, "CameraID", "Camera ID", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_PRECAPTUREFRAMES, "PreCaptureFrames", "Precapture Frames", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_WHITEBOARD, "WhiteBoard", "White Board", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_ONETOUCHWB, "OneTouchWB", "One Touch White Balance", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_WHITEBALANCEBRACKET, "WhiteBalanceBracket", "White Balance Bracket", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_WHITEBALANCEBIAS, "WhiteBalanceBias", "White Balance Bias", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_DATADUMP, "DataDump", "Data Dump", NULL},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_UNKNOWN_4, NULL, NULL, NULL},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SHUTTERSPEED, "ShutterSpeed", "Shutter Speed", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_ISOVALUE, "ISOValue", "ISO Value", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_APERTUREVALUE, "ApertureValue", "Aperture Value", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_BRIGHTNESSVALUE, "BrightnessValue", "Brightness Value", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FLASHMODE, "FlashMode", "Flash Mode", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FLASHDEVICE, "FlashDevice", "Flash Device", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_EXPOSURECOMP, "ExposureCompensation", "Exposure Compensation", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SENSORTEMPERATURE, "SensorTemperature", "Sensor Temperature", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_LENSTEMPERATURE, "LensTemperature", "Lens Temperature", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_LIGHTCONDITION, "LightCondition", "Light Condition", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FOCUSRANGE, "FocusRange", "Focus Range", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_MANFOCUS, "FocusMode", "Focus Mode", "Automatic or manual focusing mode"},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FOCUSDIST, "ManualFocusDistance", "Manual Focus Distance", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_ZOOMSTEPCOUNT, "ZoomStepCount", "Zoom Step Count", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FOCUSSTEPCOUNT, "FocusStepCount", "Focus Step Count", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SHARPNESS, "Sharpness", "Sharpness Setting", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FLASHCHARGELEVEL, "FlashChargeLevel", "Flash Charge Level", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_COLORMATRIX, "ColorMatrix", "Color Matrix", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_BLACKLEVEL, "BlackLevel", "Black Level", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_WBALANCE, "WhiteBalance", "White Balance Setting", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_REDBALANCE, "RedBalance", "Red Balance", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_BLUEBALANCE, "BlueBalance", "Blue Balance", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_COLORMATRIXNUMBER, "ColorMatrixNumber", "Color Matrix Number", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SERIALNUMBER2, "SerialNumber", "Serial Number", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FLASHEXPOSURECOMP, "FlashExposureComp", "Flash Exposure Comp", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_INTERNALFLASHTABLE, "InternalFlashTable", "Internal Flash Table", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_EXTERNALFLASHGVALUE, "ExternalFlashGValue", "External Flash G Value", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_EXTERNALFLASHBOUNCE, "ExternalFlashBounce", "External Flash Bounce", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_EXTERNALFLASHZOOM, "ExternalFlashZoom", "External Flash Zoom", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_EXTERNALFLASHMODE, "ExternalFlashMode", "External Flash Mode", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_CONTRAST, "Contrast", "Contrast Setting", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SHARPNESSFACTOR, "SharpnessFactor", "Sharpness Factor", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_COLORCONTROL, "ColorControl", "Color Control", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_IMAGEWIDTH, "OlympusImageWidth", "Olympus Image Width", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_IMAGEHEIGHT, "OlympusImageHeight", "Olympus Image Height", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SCENEDETECT, "SceneDetect", "Scene Detect", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_COMPRESSIONRATIO, "CompressionRatio", "Compression Ratio", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_PREVIEWIMAGEVALID, "PreviewImageValid", "Preview Image Valid", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_AFRESULT, "AFResult", "AF Result", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_CCDSCANMODE, "CCDScanMode", "CCD Scan Mode", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_NOISEREDUCTION, "NoiseReduction", "Noise Reduction", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_INFINITYLENSSTEP, "InfinityLensStep", "Infinity Lens Step", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_NEARLENSSTEP, "NearLensStep", "Near Lens Step", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_LIGHTVALUECENTER, "LightValueCenter", "Light Value Center", ""},
	{LF_LIBEXIF_MNOTE_OLYMPUS_TAG_LIGHTVALUEPERIPHERY, "LightValuePeriphery", "Light Value Periphery", ""},

	/* Sanyo */
	{LF_LIBEXIF_MNOTE_SANYO_TAG_SEQUENTIALSHOT, "SequentialShot", "Sequential Shot", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_WIDERANGE, "WideRange", "Wide Range", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_COLORADJUSTMENTMODE, "ColorAdjustmentMode", "Color Adjustment Mode", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_FOCUSMODE, "FocusMode", "Focus Mode", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_QUICKSHOT, "QuickShot", "Quick Shot", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_SELFTIMER, "SelfTimer", "Self-timer", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_VOICEMEMO, "VoiceMemo", "Voice Memo", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_RECORDSHUTTERRELEASE, "RecordShutterRelease", "Record Shutter Release", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_FLICKERREDUCE, "FlickerReduce", "Flicker Reduce", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_OPTICALZOOM, "OpticalZoom", "Optical Zoom", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_DIGITALZOOM, "DigitalZoom", "Digital Zoom", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_LIGHTSOURCESPECIAL, "LightSourceSpecial", "Light Source Special", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_RESAVED, "Resaved", "Resaved", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_CCDSENSITIVITY, "CCDSensitivity", "CCD Sensitivity", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_SCENESELECT, "SceneSelect", "Scene Select", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_MANUALFOCUSDISTANCE, "ManualFocusDistance", "Manual Focus Distance", ""},
	{LF_LIBEXIF_MNOTE_SANYO_TAG_SEQUENCESHOTINTERVAL, "SequenceShotInterval", "Sequence Shot Interval", ""},

	/* Epson */
	{LF_LIBEXIF_MNOTE_EPSON_TAG_IMAGE_WIDTH, "EpsonImageWidth", "Epson Image Width", ""},
	{LF_LIBEXIF_MNOTE_EPSON_TAG_IMAGE_HEIGHT, "EpsonImageHeight", "Epson Image Height", ""},
	{LF_LIBEXIF_MNOTE_EPSON_TAG_SOFTWARE, "EpsonSoftware", "Epson Software Version", ""},
#endif
	{0, NULL, NULL, NULL}
};

static const char *
lf_libexif_mnote_olympus_tag_get_name (lf_libexif_mnote_olympus_tag t)
{
	uint32_t i;

	for (i = 0; i < sizeof (table) / sizeof (table[0]); i++)
		if (table[i].tag == t) return (table[i].name);
	return NULL;
}

static const char *
lf_libexif_mnote_olympus_tag_get_title (lf_libexif_mnote_olympus_tag t)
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
lf_libexif_mnote_olympus_tag_get_description (lf_libexif_mnote_olympus_tag t)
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

// libexif/olympus/mnote-olympus-entry.c

/* mnote-olympus-entry.c
 *
 * Copyright (c) 2002-2009 Lutz Mueller <lutz@users.sourceforge.net> et. al.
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
	lf_libexif_mnote_olympus_tag tag;
	lf_libexif_format fmt;
	struct {
		int index;
		const char *string;
	} elem[24];
} items[] = {
#ifndef NO_VERBOSE_TAG_DATA
  { LF_LIBEXIF_MNOTE_NIKON_TAG_LENSTYPE, LF_LIBEXIF_FORMAT_BYTE,
    { {0, "AF non D lens"},
      {1, "Manual"},
      {2, "AF-D or AF-S lens"},
      {6, "AF-D G lens"},
      {10, "AF-D VR lens"},
      {14, "AF-D G VR lens"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHUSED, LF_LIBEXIF_FORMAT_BYTE,
    { {0, "Flash did not fire"},
      {4, "Flash unit unknown"},
      {7, "Flash is external"},
      {9, "Flash is on camera"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_NIKON1_TAG_QUALITY, LF_LIBEXIF_FORMAT_SHORT,
    { {1, "VGA basic"},
      {2, "VGA normal"},
      {3, "VGA fine"},
      {4, "SXGA basic"},
      {5, "SXGA normal"},
      {6, "SXGA fine"},
      {10, "2 Mpixel basic"},
      {11, "2 Mpixel normal"},
      {12, "2 Mpixel fine"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_NIKON1_TAG_COLORMODE, LF_LIBEXIF_FORMAT_SHORT,
    { {1, "Color"},
      {2, "Monochrome"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_NIKON1_TAG_IMAGEADJUSTMENT, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "Normal"},
      {1, "Bright+"},
      {2, "Bright-"},
      {3, "Contrast+"},
      {4, "Contrast-"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_NIKON1_TAG_CCDSENSITIVITY, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "ISO 80"},
      {2, "ISO 160"},
      {4, "ISO 320"},
      {5, "ISO 100"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_NIKON1_TAG_WHITEBALANCE, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "Auto"},
      {1, "Preset"},
      {2, "Daylight"},
      {3, "Incandescence"},
      {4, "Fluorescence"},
      {5, "Cloudy"},
      {6, "SpeedLight"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_NIKON1_TAG_CONVERTER, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "No fisheye"},
      {1, "Fisheye on"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_OLYMPUS_TAG_QUALITY, LF_LIBEXIF_FORMAT_SHORT,
    { {1, "Normal, SQ"},
      {2, "Normal, HQ"},
      {3, "Normal, SHQ"},
      {4, "Normal, RAW"},
      {5, "Normal, SQ1"},
      {6, "Normal, SQ2"},
      {7, "Normal, super high"},
      {17, "Normal, standard"},
      {0x101, "Fine, SQ"},
      {0x102, "Fine, HQ"},
      {0x103, "Fine, SHQ"},
      {0x104, "Fine, RAW"},
      {0x105, "Fine, SQ1"},
      {0x106, "Fine, SQ2"},
      {0x107, "Fine, super high"},
      {0x201, "Super fine, SQ"},
      {0x202, "Super fine, HQ"},
      {0x203, "Super fine, SHQ"},
      {0x204, "Super fine, RAW"},
      {0x205, "Super fine, SQ1"},
      {0x206, "Super fine, SQ2"},
      {0x207, "Super fine, super high"},
      {0x211, "Super fine, high"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_OLYMPUS_TAG_MACRO, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "No"},
      {1, "Yes"},
      {2, "Super macro"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_OLYMPUS_TAG_BWMODE, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "No"},
      {1, "Yes"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_OLYMPUS_TAG_ONETOUCHWB, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "Off"},
      {1, "On"},
      {2, "On (Preset)"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FLASHMODE, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "Auto"},
      {1, "Red-eye reduction"},
      {2, "Fill"},
      {3, "Off"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FLASHDEVICE, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "None"},
      {1, "Internal"},
      {4, "External"},
      {5, "Internal + external"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FOCUSRANGE, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "Normal"},
      {1, "Macro"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_OLYMPUS_TAG_MANFOCUS, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "Auto"},
      {1, "Manual"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SHARPNESS, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "Normal"},
      {1, "Hard"},
      {2, "Soft"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_OLYMPUS_TAG_EXTERNALFLASHBOUNCE, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "No"},
      {1, "Yes"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_OLYMPUS_TAG_CONTRAST, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "Hard"},
      {1, "Normal"},
      {2, "Soft"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_OLYMPUS_TAG_PREVIEWIMAGEVALID, LF_LIBEXIF_FORMAT_LONG,
    { {0, "No"},
      {1, "Yes"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_OLYMPUS_TAG_CCDSCANMODE, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "Interlaced"},
      {1, "Progressive"},
      {0, NULL}}},

  { LF_LIBEXIF_MNOTE_SANYO_TAG_SEQUENTIALSHOT, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "None"},
      {1, "Standard"},
      {2, "Best"},
      {3, "Adjust exposure"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_SANYO_TAG_FOCUSMODE, LF_LIBEXIF_FORMAT_SHORT,
    { {1, "Spot focus"},
      {2, "Normal focus"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_SANYO_TAG_RECORDSHUTTERRELEASE, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "Record while down"},
      {1, "Press start, press stop"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_SANYO_TAG_RESAVED, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "No"},
      {1, "Yes"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_SANYO_TAG_CCDSENSITIVITY, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "Auto"},
      {1, "ISO 50"},
      {3, "ISO 100"},
      {4, "ISO 200"},
      {5, "ISO 400"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_SANYO_TAG_SCENESELECT, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "Off"},
      {1, "Sport"},
      {2, "TV"},
      {3, "Night"},
      {4, "User 1"},
      {5, "User 2"},
      {6, "Lamp"},
      {0, NULL}}},
  { LF_LIBEXIF_MNOTE_SANYO_TAG_SEQUENCESHOTINTERVAL, LF_LIBEXIF_FORMAT_SHORT,
    { {0, "5 frames/sec"},
      {1, "10 frames/sec"},
      {2, "15 frames/sec"},
      {3, "20 frames/sec"},
      {0, NULL}}},
#endif
  { 0, 0, { { 0, NULL } } }
};

static char *
lf_libexif_mnote_olympus_entry_get_value (lf_libexif_mnote_olympus_entry *entry, char *v, uint32_t maxlen)
{
	char         buf[30];
	lf_libexif_long     vl;
	lf_libexif_slong    vsl;
	lf_libexif_short    vs = 0;
	lf_libexif_sshort   vss = 0;
	lf_libexif_rational vr, vr2;
	lf_libexif_srational vsr;
	int          i, j;
	double       r, b;

	if (!entry)
		return (NULL);
	if (maxlen < 1)
		return NULL;

	memset (v, 0, maxlen);
	maxlen--;

	if ((!entry->data) && (entry->components > 0)) 
		return (v);

	if ((!entry->data) && (entry->size > 0))
		return NULL;  /* internal inconsistency error */

	switch (entry->tag) {
	
	/* Nikon */
	case LF_LIBEXIF_MNOTE_NIKON_TAG_FIRMWARE:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_UNDEFINED) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_UNDEFINED));
				break;
			}
		}
		{
			if (entry->components != 4) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 4);
				break;
			}
		}
		vl = lf_libexif_get_long (entry->data, LF_LIBEXIF_BYTE_ORDER_INTEL);
		if ((vl & 0xF0F0F0F0) == 0x30303030) {
			memcpy (v, entry->data, lf_libexif_min_size (maxlen, 4));
		} else {
			snprintf (v, maxlen, "%04" PRIx32, (uint32_t) vl);
		}
		break;
	case LF_LIBEXIF_MNOTE_NIKON_TAG_ISO:
                {
                	if (entry->format != LF_LIBEXIF_FORMAT_SHORT) {
                		snprintf (v, maxlen,
                			"Invalid format '%s', "
                			"expected '%s'.",
                			lf_libexif_format_get_name (entry->format),
                			lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SHORT));
                		break;
                	}
                }
                {
                	if (entry->components != 2) {
                		snprintf (v, maxlen,
                			"Invalid number of components (%i, "
                			"expected %i).", (int) entry->components, (int) 2);
                		break;
                	}
                }
                /*vs = exif_get_short (entry->data, entry->order);*/
                vs = lf_libexif_get_short (entry->data + 2, entry->order);
                snprintf (v, maxlen, "ISO %" PRId16, vs);
                break;
	case LF_LIBEXIF_MNOTE_NIKON_TAG_ISO2:
                {
                	if (entry->format != LF_LIBEXIF_FORMAT_SHORT) {
                		snprintf (v, maxlen,
                			"Invalid format '%s', "
                			"expected '%s'.",
                			lf_libexif_format_get_name (entry->format),
                			lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SHORT));
                		break;
                	}
                }
                {
                	if (entry->components != 2) {
                		snprintf (v, maxlen,
                			"Invalid number of components (%i, "
                			"expected %i).", (int) entry->components, (int) 2);
                		break;
                	}
                }
                /*vs = exif_get_short (entry->data, entry->order);*/
                vs = lf_libexif_get_short (entry->data + 2, entry->order);
                snprintf (v, maxlen, "ISO2 %" PRId16, vs);
                break;
	case LF_LIBEXIF_MNOTE_NIKON_TAG_QUALITY:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_COLORMODE:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_COLORMODE1:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_WHITEBALANCE:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_SHARPENING:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_FOCUSMODE:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHSETTING:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_ISOSELECTION:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHMODE:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_IMAGEADJUSTMENT:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_ADAPTER:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_SATURATION2:
	case LF_LIBEXIF_MNOTE_EPSON_TAG_SOFTWARE:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_ASCII) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_ASCII));
				break;
			}
		}
		memcpy(v, entry->data, lf_libexif_min_size (maxlen, entry->size));
		break;
	case LF_LIBEXIF_MNOTE_NIKON_TAG_TOTALPICTURES:
	case LF_LIBEXIF_MNOTE_EPSON_TAG_IMAGE_WIDTH:
	case LF_LIBEXIF_MNOTE_EPSON_TAG_IMAGE_HEIGHT:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_LONG) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_LONG));
				break;
			}
		}
		{
			if (entry->components != 1) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 1);
				break;
			}
		}
		vl =  lf_libexif_get_long (entry->data, entry->order);
		snprintf (v, maxlen, "%" PRIu32,  (uint32_t) vl );
		break;
	case LF_LIBEXIF_MNOTE_NIKON_TAG_LENS_FSTOPS:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_EXPOSUREDIFF: {
		uint8_t h,m,l;
		{
			if (entry->format != LF_LIBEXIF_FORMAT_UNDEFINED) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_UNDEFINED));
				break;
			}
		}
		{
			if (entry->components != 4) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 4);
				break;
			}
		}
		vl =  lf_libexif_get_long (entry->data, entry->order);
		h = (vl>>24)&0xff; m = (vl>>16)&0xff; l = (vl>>8)&0xff;
		snprintf (v, maxlen, "%.1f",  l?(double)h*((double)m/(double)l):0 );
		break;
	}
	case LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHEXPCOMPENSATION:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHEXPOSUREBRACKETVAL:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_UNDEFINED) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_UNDEFINED));
				break;
			}
		}
		{
			if (entry->components != 4) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 4);
				break;
			}
		}
		vl =  lf_libexif_get_long (entry->data, entry->order);
		snprintf (v, maxlen, "%.1f",  ((uint32_t) vl>>24)/6.0 );
		break;
	case LF_LIBEXIF_MNOTE_NIKON_TAG_SATURATION:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_WHITEBALANCEFINE:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_HUE:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SENSORTEMPERATURE:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_LENSTEMPERATURE:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_SSHORT) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SSHORT));
				break;
			}
		}
		{
			if (entry->components != 1) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 1);
				break;
			}
		}
		vs = lf_libexif_get_short (entry->data, entry->order);
		snprintf (v, maxlen, "%" PRId16, vs);
		break;
	case LF_LIBEXIF_MNOTE_NIKON_TAG_WHITEBALANCERB:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_RATIONAL) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_RATIONAL));
				break;
			}
		}
		{
			if (entry->components != 4) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 4);
				break;
			}
		}
		vr = lf_libexif_get_rational (entry->data, entry->order);
		r =  ((vr).denominator ? (double)(vr).numerator/(vr).denominator : 0.0);
		vr = lf_libexif_get_rational (entry->data+8, entry->order);
		b =  ((vr).denominator ? (double)(vr).numerator/(vr).denominator : 0.0);
		snprintf (v, maxlen, "Red Correction %f, blue Correction %f", r,b);
		break;
	case LF_LIBEXIF_MNOTE_NIKON_TAG_MANUALFOCUSDISTANCE:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_RATIONAL) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_RATIONAL));
				break;
			}
		}
		{
			if (entry->components != 1) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 1);
				break;
			}
		}
		vr = lf_libexif_get_rational (entry->data, entry->order);
		if (!vr.numerator || !vr.denominator) {
			strncpy (v, "No manual focus selection", maxlen);
		} else {
			r =  ((vr).denominator ? (double)(vr).numerator/(vr).denominator : 0.0);
			snprintf (v, maxlen, "%2.2f meters", r);
		}
		break;
	case LF_LIBEXIF_MNOTE_NIKON_TAG_SENSORPIXELSIZE:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_RATIONAL) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_RATIONAL));
				break;
			}
		}
		{
			if (entry->components != 2) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 2);
				break;
			}
		}
		vr = lf_libexif_get_rational (entry->data, entry->order);
		vr2 = lf_libexif_get_rational (entry->data+8, entry->order);
		r =  ((vr).denominator ? (double)(vr).numerator/(vr).denominator : 0.0);
		b =  ((vr2).denominator ? (double)(vr2).numerator/(vr2).denominator : 0.0);
		snprintf (v, maxlen, "%2.2f x %2.2f um", r, b);
		break;
	case LF_LIBEXIF_MNOTE_NIKON_TAG_BRACKETING:
		{
			if ((entry->format != LF_LIBEXIF_FORMAT_BYTE) && (entry->format != LF_LIBEXIF_FORMAT_SHORT)) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s' or '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_BYTE),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SHORT));
				break;
			}
		}
		{
			if (entry->components != 1) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 1);
				break;
			}
		}
		if (LF_LIBEXIF_FORMAT_SHORT == entry->format) {
			vs = lf_libexif_get_short (entry->data, entry->order);
		} else {
			vs = entry->data[0];
		}
		snprintf (v, maxlen, "%" PRId16, vs);
		break;
	case LF_LIBEXIF_MNOTE_NIKON_TAG_AFFOCUSPOSITION:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_UNDEFINED) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_UNDEFINED));
				break;
			}
		}
		{
			if (entry->components != 4) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 4);
				break;
			}
		}
		switch (  *( entry->data+1)  ) {
		  	case  0: strncpy (v, "AF position: center", maxlen); break;
		  	case  1: strncpy (v, "AF position: top", maxlen); break;
		  	case  2: strncpy (v, "AF position: bottom", maxlen); break;
		  	case  3: strncpy (v, "AF position: left", maxlen); break;
		  	case  4: strncpy (v, "AF position: right", maxlen); break;
			case  5: strncpy (v, "AF position: upper-left", maxlen); break;
		  	case  6: strncpy (v, "AF position: upper-right", maxlen); break;
		  	case  7: strncpy (v, "AF position: lower-left", maxlen); break;
		  	case  8: strncpy (v, "AF position: lower-right", maxlen); break;
		  	case  9: strncpy (v, "AF position: far left", maxlen); break;
		  	case  10: strncpy (v, "AF position: far right", maxlen); break;
		  	default: strncpy (v, "Unknown AF position", maxlen);
		}     
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FLASHDEVICE:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_SHORT) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SHORT));
				break;
			}
		}
		{
			if (entry->components != 2) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 2);
				break;
			}
		}
		vs = lf_libexif_get_short(entry->data, entry->order);
		/* search for the tag */
		for (i = 0; (items[i].tag && items[i].tag != entry->tag); i++)
			;
		if (!items[i].tag) {
		  	snprintf (v, maxlen, "Internal error (unknown value %" PRId16 ")", vs);
		  	break;
		}
		{
			if (entry->format != items[i].fmt) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (items[i].fmt));
				break;
			}
		}
		/* find the value */
		for (j = 0; items[i].elem[j].string &&
			    (items[i].elem[j].index < vs); j++);
		if (items[i].elem[j].index != vs) {
			snprintf (v, maxlen, "Unknown value %" PRId16, vs);
			break;
		}
		strncpy (v, items[i].elem[j].string, maxlen);
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_DIGIZOOM:
		if (entry->format == LF_LIBEXIF_FORMAT_RATIONAL) {
			{
				if (entry->components != 1) {
					snprintf (v, maxlen,
						"Invalid number of components (%i, "
						"expected %i).", (int) entry->components, (int) 1);
					break;
				}
			}
			vr = lf_libexif_get_rational (entry->data, entry->order);
			if (!vr.numerator || !vr.denominator) {
				strncpy (v, "None", maxlen);
			} else {
				r =  ((vr).denominator ? (double)(vr).numerator/(vr).denominator : 0.0);
				snprintf (v, maxlen, "%2.2f", r);
			}
			break;
		}
		/* to handle SHORT version of this tag, */
		/* fall through */
	case LF_LIBEXIF_MNOTE_NIKON_TAG_LENSTYPE:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_FLASHUSED:
	case LF_LIBEXIF_MNOTE_NIKON1_TAG_QUALITY:
	case LF_LIBEXIF_MNOTE_NIKON1_TAG_COLORMODE:
	case LF_LIBEXIF_MNOTE_NIKON1_TAG_IMAGEADJUSTMENT:
	case LF_LIBEXIF_MNOTE_NIKON1_TAG_CCDSENSITIVITY:
	case LF_LIBEXIF_MNOTE_NIKON1_TAG_WHITEBALANCE:
	case LF_LIBEXIF_MNOTE_NIKON1_TAG_CONVERTER:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_QUALITY:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_MACRO:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_BWMODE:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_ONETOUCHWB:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FLASHMODE:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FOCUSRANGE:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_MANFOCUS:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SHARPNESS:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_EXTERNALFLASHBOUNCE:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_CONTRAST:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_PREVIEWIMAGEVALID:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_CCDSCANMODE:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_SEQUENTIALSHOT:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_FOCUSMODE:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_RECORDSHUTTERRELEASE:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_RESAVED:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_CCDSENSITIVITY:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_SCENESELECT:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_SEQUENCESHOTINTERVAL:
		{
			if (entry->components != 1) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 1);
				break;
			}
		}
		switch (entry->format) {
		case LF_LIBEXIF_FORMAT_BYTE:
		case LF_LIBEXIF_FORMAT_UNDEFINED:
			vs = entry->data[0];
			break;
		case LF_LIBEXIF_FORMAT_SHORT:
			vs = lf_libexif_get_short(entry->data, entry->order);
			break;
		default:
			vs = 0;
			break;
		}
		/* search for the tag */
		for (i = 0; (items[i].tag && items[i].tag != entry->tag); i++)
			;
		if (!items[i].tag) {
		  	snprintf (v, maxlen, "Internal error (unknown value %" PRId16 ")", vs);
		  	break;
		}
		{
			if (entry->format != items[i].fmt) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (items[i].fmt));
				break;
			}
		}
		/* find the value */
		for (j = 0; items[i].elem[j].string &&
			    (items[i].elem[j].index < vs); j++);
		if (items[i].elem[j].index != vs) {
			snprintf (v, maxlen, "Unknown value %" PRId16, vs);
			break;
		}
		strncpy (v, items[i].elem[j].string, maxlen);
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_NOISEREDUCTION:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_WIDERANGE:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_COLORADJUSTMENTMODE:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_QUICKSHOT:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_VOICEMEMO:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_FLICKERREDUCE:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_OPTICALZOOM:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_DIGITALZOOM:
	case LF_LIBEXIF_MNOTE_SANYO_TAG_LIGHTSOURCESPECIAL:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_SHORT) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SHORT));
				break;
			}
		}
		{
			if (entry->components != 1) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 1);
				break;
			}
		}
		vs = lf_libexif_get_short (entry->data, entry->order);
		switch (vs) {
		case 0:
			strncpy (v, "Off", maxlen);
			break;
		case 1:
			strncpy (v, "On", maxlen);
			break;
		default:
			sprintf (buf, "Unknown %" PRIu16, vs);
			strncat (v, buf, maxlen - strlen (v));
			break;
		}
		break;
	case LF_LIBEXIF_MNOTE_SANYO_TAG_SELFTIMER:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_SHORT) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SHORT));
				break;
			}
		}
		{
			if (entry->components != 1) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 1);
				break;
			}
		}
		vs = lf_libexif_get_short (entry->data, entry->order);
		switch (vs) {
		case 0:
			strncpy (v, "Off", maxlen);
			break;
		case 1:
			strncpy (v, "On", maxlen);
			break;
		case 2:
			strncpy (v, "2 sec.", maxlen);
			break;
		default:
			sprintf (buf, "Unknown %" PRIu16, vs);
			strncat (v, buf, maxlen - strlen (v));
			break;
		}
		break;
	case LF_LIBEXIF_MNOTE_NIKON_TAG_LENS:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_RATIONAL) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_RATIONAL));
				break;
			}
		}
		{
			if (entry->components != 4) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 4);
				break;
			}
		}
		{
			double ao,ac;
			uint32_t fs,fl;
			vr = lf_libexif_get_rational (entry->data, entry->order);
			fs =  ((vr).denominator ? (uint32_t)(vr).numerator/(vr).denominator : 0);
			vr = lf_libexif_get_rational (entry->data+8, entry->order);
			fl =  ((vr).denominator ? (uint32_t)(vr).numerator/(vr).denominator : 0);
			vr = lf_libexif_get_rational (entry->data+16, entry->order);
			ao =  ((vr).denominator ? (double)(vr).numerator/(vr).denominator : 0.0);
			vr = lf_libexif_get_rational (entry->data+24, entry->order);
			ac =  ((vr).denominator ? (double)(vr).numerator/(vr).denominator : 0.0);
			snprintf (v, maxlen, "%" PRIu32 "-%" PRIu32 "mm 1:%3.1f - %3.1f",fs,fl,ao,ac);
		}
		break;

	/* Olympus */
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_MODE:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_LONG) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_LONG));
				break;
			}
		}
		{
			if (entry->components != 3) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 3);
				break;
			}
		}
		vl = lf_libexif_get_long (entry->data, entry->order);
		switch (vl) {
		case 0:
			strncpy (v, "Normal", maxlen);
			break;
		case 1:
			strncpy (v, "Unknown", maxlen);
			break;
		case 2:
			strncpy (v, "Fast", maxlen);
			break;
		case 3:
			strncpy (v, "Panorama", maxlen);
			break;
		default:
			snprintf (v, maxlen, "%" PRId32, (int32_t) vl);
		}
		vl = lf_libexif_get_long (entry->data + 4, entry->order);
		snprintf (buf, sizeof (buf), "/%" PRId32 "/", (int32_t) vl);
		strncat (v, buf, maxlen - strlen (v));
		vl = lf_libexif_get_long (entry->data + 8, entry->order);
		switch (vl) {
		case 1:
			strncat (v, "Left to right", maxlen - strlen (v));
			break;
		case 2:
			strncat (v, "Right to left", maxlen - strlen (v));
			break;
		case 3:
			strncat (v, "Bottom to top", maxlen - strlen (v));
			break;
		case 4:
			strncat (v, "Top to bottom", maxlen - strlen (v));
			break;
		default:
			snprintf (buf, sizeof (buf), "%" PRId32,
				  (int32_t) vl);
			strncat (v, buf, maxlen - strlen (v));
		}
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_LENSDISTORTION:
		if (entry->format == LF_LIBEXIF_FORMAT_SHORT) {
			/* Epson uses a single SHORT here */
			{
				if (entry->components != 1) {
					snprintf (v, maxlen,
						"Invalid number of components (%i, "
						"expected %i).", (int) entry->components, (int) 1);
					break;
				}
			}
			vs = lf_libexif_get_short (entry->data, entry->order);
			sprintf (buf, "%" PRIu16, vs);
			strncat (v, buf, maxlen - strlen (v));
		} else {
			/* Others use an array of SSHORT here */
			{
				if (entry->components != 6) {
					snprintf (v, maxlen,
						"Invalid number of components (%i, "
						"expected %i).", (int) entry->components, (int) 6);
					break;
				}
			}
			{
				if (entry->format != LF_LIBEXIF_FORMAT_SSHORT) {
					snprintf (v, maxlen,
						"Invalid format '%s', "
						"expected '%s'.",
						lf_libexif_format_get_name (entry->format),
						lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SSHORT));
					break;
				}
			}
			for (i=0; i < (int)entry->components; ++i) {
				vss = lf_libexif_get_sshort (entry->data+2*i, entry->order);
				sprintf (buf, "%" PRId16 " ", vss);
				strncat (v, buf, maxlen - strlen (v));
			}
		}
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_COLORCONTROL:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_SHORT) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SHORT));
				break;
			}
		}
		{
			if (entry->components != 6) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 6);
				break;
			}
		}
		for (i=0; i < (int)entry->components; ++i) {
			vs = lf_libexif_get_short (entry->data+2*i, entry->order);
			sprintf (buf, "%" PRIu16 " ", vs);
			strncat (v, buf, maxlen - strlen (v));
		}
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_VERSION:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_ASCII) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_ASCII));
				break;
			}
		}
		{
		 if ((entry->components < 5) || (entry->components > 8)) {
		  snprintf (v, maxlen,
		   "Invalid number of components (%i, "
		   "expected %i or %i).", (int) entry->components,
		   (int) 5, (int) 8);
		  break;
		 }
		}
		strncpy (v, (char *)entry->data, lf_libexif_min_size (maxlen, entry->size));
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_SERIALNUMBER2:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_ASCII) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_ASCII));
				break;
			}
		}
		strncpy (v, (char *)entry->data, lf_libexif_min_size (maxlen, entry->size));
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_INFO:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_ASCII) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_ASCII));
				break;
			}
		}
		{
		 if ((entry->components < 52) || (entry->components > 60)) {
		  snprintf (v, maxlen,
		   "Invalid number of components (%i, "
		   "expected %i or %i).", (int) entry->components,
		   (int) 52, (int) 60);
		  break;
		 }
		}
		strncpy (v, (char *)entry->data, lf_libexif_min_size (maxlen, entry->size));
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_ID:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_UNDEFINED) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_UNDEFINED));
				break;
			}
		}
		{
			if (entry->components != 32) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 32);
				break;
			}
		}
		strncpy (v, (char *)entry->data, lf_libexif_min_size (maxlen, entry->size));
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_UNKNOWN_4:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_LONG) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_LONG));
				break;
			}
		}
		{
			if (entry->components != 30) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 30);
				break;
			}
		}
		for (i=0; i < (int)entry->components; ++i) {
			vl = lf_libexif_get_long (entry->data+4*i, entry->order);
			sprintf (buf, "%" PRIu32 " ", (uint32_t)vl);
			strncat (v, buf, maxlen - strlen (v));
		}
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FOCUSDIST:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_RATIONAL) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_RATIONAL));
				break;
			}
		}
		{
			if (entry->components != 1) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 1);
				break;
			}
		}
		vr = lf_libexif_get_rational (entry->data, entry->order);
		if (!vr.numerator || !vr.denominator) {
			strncpy (v, "Unknown", maxlen);
		}
		else {
			uint32_t tmp = vr.numerator / vr.denominator;
			snprintf (v, maxlen, "%" PRIu32 " mm", tmp);
		}
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_WBALANCE:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_SHORT) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SHORT));
				break;
			}
		}
		{
			if (entry->components != 2) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 2);
				break;
			}
		}
		vs = lf_libexif_get_short (entry->data, entry->order);
		switch (vs) {
		case 1:
			strncpy (v, "Automatic", maxlen);
			break;
		case 2:
			{
				lf_libexif_short v2 = lf_libexif_get_short (entry->data + 2, entry->order);
				uint32_t colorTemp = 0;
				switch (v2) {
				case 2:
					colorTemp = 3000;
					break;
				case 3:
					colorTemp = 3700;
					break;
				case 4:
					colorTemp = 4000;
					break;
				case 5:
					colorTemp = 4500;
					break;
				case 6:
					colorTemp = 5500;
					break;
				case 7:
					colorTemp = 6500;
					break;
				case 9:
					colorTemp = 7500;
					break;
				}
				if (colorTemp) {
					snprintf (v, maxlen, "Manual: %" PRIu32 "K", colorTemp);
				}
				else {
					strncpy (v, "Manual: unknown", maxlen);
				}

			}
			break;
		case 3:
			strncpy (v, "One-touch", maxlen);
			break;
		default:
			strncpy (v, "Unknown", maxlen);
			break;
		}
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_REDBALANCE:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_BLUEBALANCE:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_SHORT) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SHORT));
				break;
			}
		}
		{
			if (entry->components != 2) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 2);
				break;
			}
		}
		vs = lf_libexif_get_short (entry->data, entry->order);
		snprintf (v, maxlen, "%" PRIu16 " ", vs);
		vs = lf_libexif_get_short (entry->data + 2, entry->order);
		sprintf (buf, "%" PRIu16, vs);
		strncat (v, buf, maxlen - strlen (v));
		break;
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_BLACKLEVEL:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_IMAGEBOUNDARY:
		{
			if (entry->components != 4) {
				snprintf (v, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 4);
				break;
			}
		}
		/* Fall through to COLORMATRIX */
		/* fall through */
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_COLORMATRIX:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_SHORT) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_SHORT));
				break;
			}
		}
		if (entry->tag == LF_LIBEXIF_MNOTE_OLYMPUS_TAG_COLORMATRIX)
			{
				if (entry->components != 9) {
					snprintf (v, maxlen,
						"Invalid number of components (%i, "
						"expected %i).", (int) entry->components, (int) 9);
					break;
				}
			}
		for (i=0; i < (int)entry->components; ++i) {
			vs = lf_libexif_get_short (entry->data+2*i, entry->order);
			sprintf (buf, "%" PRIu16 " ", vs);
			strncat (v, buf, maxlen - strlen (v));
		}
		break;
	case LF_LIBEXIF_MNOTE_NIKON1_TAG_FOCUS:
	case LF_LIBEXIF_MNOTE_NIKON_TAG_DIGITALZOOM:
	case LF_LIBEXIF_MNOTE_NIKON1_TAG_DIGITALZOOM:
	case LF_LIBEXIF_MNOTE_OLYMPUS_TAG_FOCALPLANEDIAGONAL:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_RATIONAL) {
				snprintf (v, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_RATIONAL));
				break;
			}
		}
		/* Fall through to default handler for display */
		/* fall through */
	default:
		switch (entry->format) {
		case LF_LIBEXIF_FORMAT_ASCII:
			strncpy (v, (char *)entry->data, lf_libexif_min_size (maxlen, entry->size));
			break;
		case LF_LIBEXIF_FORMAT_SHORT:
			{
				if (entry->components != 1) {
					snprintf (v, maxlen,
						"Invalid number of components (%i, "
						"expected %i).", (int) entry->components, (int) 1);
					break;
				}
			}
			vs = lf_libexif_get_short (entry->data, entry->order);
			snprintf (v, maxlen, "%" PRIu16, vs);
			break;
		case LF_LIBEXIF_FORMAT_SSHORT:
			{
				if (entry->components != 1) {
					snprintf (v, maxlen,
						"Invalid number of components (%i, "
						"expected %i).", (int) entry->components, (int) 1);
					break;
				}
			}
			vss = lf_libexif_get_sshort (entry->data, entry->order);
			snprintf (v, maxlen, "%" PRId16, vss);
			break;
		case LF_LIBEXIF_FORMAT_LONG:
			{
				if (entry->components != 1) {
					snprintf (v, maxlen,
						"Invalid number of components (%i, "
						"expected %i).", (int) entry->components, (int) 1);
					break;
				}
			}
			vl = lf_libexif_get_long (entry->data, entry->order);
			snprintf (v, maxlen, "%" PRIu32, (uint32_t) vl);
			break;
		case LF_LIBEXIF_FORMAT_SLONG:
			{
				if (entry->components != 1) {
					snprintf (v, maxlen,
						"Invalid number of components (%i, "
						"expected %i).", (int) entry->components, (int) 1);
					break;
				}
			}
			vsl = lf_libexif_get_slong (entry->data, entry->order);
			snprintf (v, maxlen, "%" PRId32, (int32_t) vsl);
			break;
		case LF_LIBEXIF_FORMAT_RATIONAL:
			{
				if (entry->components != 1) {
					snprintf (v, maxlen,
						"Invalid number of components (%i, "
						"expected %i).", (int) entry->components, (int) 1);
					break;
				}
			}
			vr = lf_libexif_get_rational (entry->data, entry->order);
			if (!vr.denominator) {
				strncpy (v, "Infinite", maxlen);
			} else {
				r =  ((vr).denominator ? (double)(vr).numerator/(vr).denominator : 0.0);
				snprintf (v, maxlen, "%2.3f", r);
			}
			break;
		case LF_LIBEXIF_FORMAT_SRATIONAL:
			{
				if (entry->components != 1) {
					snprintf (v, maxlen,
						"Invalid number of components (%i, "
						"expected %i).", (int) entry->components, (int) 1);
					break;
				}
			}
			vsr = lf_libexif_get_srational (entry->data, entry->order);
			if (!vsr.denominator) {
				strncpy (v, "Infinite", maxlen);
			} else {
				r =  ((vsr).denominator ? (double)(vsr).numerator/(vsr).denominator : 0.0);
				snprintf (v, maxlen, "%2.3f", r);
			}
			break;
		case LF_LIBEXIF_FORMAT_UNDEFINED:
		default:
			snprintf (v, maxlen, "%" PRIu32 " bytes unknown data: ",
				  entry->size);
			for (i = 0; i < (int)entry->size; i++) {
				sprintf (buf, "%02" PRIx32, entry->data[i]);
				strncat (v, buf, maxlen - strlen (v));
			}
			break;
		}
		break;
	}

	return (v);
}

// libexif/olympus/exif-mnote-data-olympus.c

/* exif-mnote-data-olympus.c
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




/* Uncomment this to fix a problem with Sanyo MakerNotes. It's probably best
 * not to in most cases because it seems to only affect the thumbnail tag
 * which is duplicated in IFD 1, and fixing the offset could actually cause
 * problems with other software that expects the broken form.
 */
/*#define EXIF_OVERCOME_SANYO_OFFSET_BUG */


static OlympusVersion
lf_libexif_mnote_data_olympus_identify_variant (const uint8_t *buf,
		uint32_t buf_size);


static void
lf_libexif_mnote_data_olympus_clear (lf_libexif_mnote_data_olympus *n)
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
lf_libexif_mnote_data_olympus_free (lf_libexif_mnote_data *n)
{
	if (!n) return;

	lf_libexif_mnote_data_olympus_clear ((lf_libexif_mnote_data_olympus *) n);
}

static char *
lf_libexif_mnote_data_olympus_get_value (lf_libexif_mnote_data *d, uint32_t i, char *val, uint32_t maxlen)
{
	lf_libexif_mnote_data_olympus *n = (lf_libexif_mnote_data_olympus *) d;

	if (!d || !val) return NULL;
	if (i >= n->count) return NULL;
/*
	exif_log (d->log, EXIF_LOG_CODE_DEBUG, "ExifMnoteDataOlympus",
		  "Querying value for tag '%s'...",
		  mnote_olympus_tag_get_name (n->entries[i].tag));
*/
	return lf_libexif_mnote_olympus_entry_get_value (&n->entries[i], val, maxlen);
}




/** 
 * @brief save the MnoteData from ne to buf
 * 
 * @param ne extract the data from this structure 
 * @param *buf write the mnoteData to this buffer (buffer will be allocated)
 * @param buf_size the size of the buffer
 */
static void
lf_libexif_mnote_data_olympus_save (lf_libexif_mnote_data *ne,
		uint8_t **buf, uint32_t *buf_size)
{
	lf_libexif_mnote_data_olympus *n = (lf_libexif_mnote_data_olympus *) ne;
	size_t i, o, s, doff, base = 0, o2 = 6 + 2;
	size_t datao = 0;
	uint8_t *t;
	size_t ts;

	if (!n || !buf || !buf_size) return;

	/*
	 * Allocate enough memory for all entries and the number of entries.
	 */
	*buf_size = 6 + 2 + 2 + n->count * 12;
	switch (n->version) {
	case olympusV1:
	case sanyoV1:
	case epsonV1:
		*buf = lf_libexif_mem_alloc (ne->mem, *buf_size);
		if (!*buf) {
			return;
		}

		/* Write the header and the number of entries. */
		strcpy ((char *)*buf, n->version==sanyoV1?"SANYO":
					(n->version==epsonV1?"EPSON":"OLYMP"));
		lf_libexif_set_short (*buf + 6, n->order, (lf_libexif_short) 1);
		datao = n->offset;
		break;

	case olympusV2:
		*buf_size += 8-6 + 4;
		*buf = lf_libexif_mem_alloc (ne->mem, *buf_size);
		if (!*buf) {
			return;
		}

		/* Write the header and the number of entries. */
		strcpy ((char *)*buf, "OLYMPUS");
		lf_libexif_set_short (*buf + 8, n->order, (lf_libexif_short) (
			(n->order == LF_LIBEXIF_BYTE_ORDER_INTEL) ?
			('I' << 8) | 'I' :
			('M' << 8) | 'M'));
		lf_libexif_set_short (*buf + 10, n->order, (lf_libexif_short) 3);
		o2 += 4;
		break;

	case nikonV1: 
		base = LF_LIBEXIF_MNOTE_NIKON1_TAG_BASE;

		/* v1 has offsets based to main IFD, not makernote IFD */
		datao += n->offset + 10;
		/* subtract the size here, so the increment in the next case will not harm us */
		*buf_size -= 8 + 2;
		/* fall through */
	/* Fall through to nikonV2 handler */
	case nikonV2: 
	/* Write out V0 files in V2 format */
	case nikonV0: 
		*buf_size += 8 + 2;
		*buf_size += 4; /* Next IFD pointer */
		*buf = lf_libexif_mem_alloc (ne->mem, *buf_size);
		if (!*buf) {
			return;
		}

		/* Write the header and the number of entries. */
		strcpy ((char *)*buf, "Nikon");
		(*buf)[6] = (uint8_t)n->version;

		if (n->version != nikonV1) {
			lf_libexif_set_short (*buf + 10, n->order, (lf_libexif_short) (
				(n->order == LF_LIBEXIF_BYTE_ORDER_INTEL) ?
				('I' << 8) | 'I' :
				('M' << 8) | 'M'));
			lf_libexif_set_short (*buf + 12, n->order, (lf_libexif_short) 0x2A);
			lf_libexif_set_long (*buf + 14, n->order, (lf_libexif_short) 8);
			o2 += 2 + 8;
		}
		datao -= 10;
		/* Reset next IFD pointer */
		lf_libexif_set_long (*buf + o2 + 2 + n->count * 12, n->order, 0);
		break;

	default:
		return;
	}

	lf_libexif_set_short (*buf + o2, n->order, (lf_libexif_short) n->count);
	o2 += 2;

	/* Save each entry */
	for (i = 0; i < n->count; i++) {
		o = o2 + i * 12;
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
			doff = *buf_size;
			ts = *buf_size + s;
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
}

static void
lf_libexif_mnote_data_olympus_load (lf_libexif_mnote_data *en,
			      const uint8_t *buf, uint32_t buf_size)
{
	lf_libexif_mnote_data_olympus *n = (lf_libexif_mnote_data_olympus *) en;
	lf_libexif_short c;
	size_t i, tcount, o, o2, datao = 6, base = 0;

	if (!n) return;

	if (!buf || !buf_size) {
		return;
	}
	o2 = 6 + n->offset; /* Start of interesting data */
	if ( (( (o2) >= (buf_size)) || ((10) > (buf_size)) || ((o2) > (buf_size) - (10) ))) {
		return;
	}

	/*
	 * Olympus headers start with "OLYMP" and need to have at least
	 * a size of 22 bytes (6 for 'OLYMP', 2 other bytes, 2 for the
	 * number of entries, and 12 for one entry.
	 *
	 * Sanyo format is identical and uses identical tags except that
	 * header starts with "SANYO".
	 *
	 * Epson format is identical and uses identical tags except that
	 * header starts with "EPSON".
	 *
	 * Nikon headers start with "Nikon" (6 bytes including '\0'), 
	 * version number (1 or 2).
	 * 
	 * Version 1 continues with 0, 1, 0, number_of_tags,
	 * or just with number_of_tags (models D1H, D1X...).
	 * 
	 * Version 2 continues with an unknown byte (0 or 10),
	 * two unknown bytes (0), "MM" or "II", another byte 0 and 
	 * lastly 0x2A.
	 */
	n->version = lf_libexif_mnote_data_olympus_identify_variant(buf+o2, buf_size-o2);
	switch (n->version) {
	case olympusV1:
	case sanyoV1:
	case epsonV1:

		/* The number of entries is at position 8. */
		if (buf[o2 + 6] == 1)
			n->order = LF_LIBEXIF_BYTE_ORDER_INTEL;
		else if (buf[o2 + 6 + 1] == 1)
			n->order = LF_LIBEXIF_BYTE_ORDER_MOTOROLA;
		o2 += 8;
		c = lf_libexif_get_short (buf + o2, n->order);
		if ((!(c & 0xFF)) && (c > 0x500)) {
			if (n->order == LF_LIBEXIF_BYTE_ORDER_INTEL) {
				n->order = LF_LIBEXIF_BYTE_ORDER_MOTOROLA;
			} else {
				n->order = LF_LIBEXIF_BYTE_ORDER_INTEL;
			}
		}
		break;

	case olympusV2:
		/* Olympus S760, S770 */
		datao = o2;
		o2 += 8;
		if ( (( (o2) >= (buf_size)) || ((4) > (buf_size)) || ((o2) > (buf_size) - (4) ))) return;

		if ((buf[o2] == 'I') && (buf[o2 + 1] == 'I'))
			n->order = LF_LIBEXIF_BYTE_ORDER_INTEL;
		else if ((buf[o2] == 'M') && (buf[o2 + 1] == 'M'))
			n->order = LF_LIBEXIF_BYTE_ORDER_MOTOROLA;

		/* The number of entries is at position 8+4. */
		o2 += 4;
		break;

	case nikonV1:
		o2 += 6;

		/* Skip version number */
		o2 += 1;

		/* Skip an unknown byte (00 or 0A). */
		o2 += 1;

		base = LF_LIBEXIF_MNOTE_NIKON1_TAG_BASE;
		/* Fix endianness, if needed */
		c = lf_libexif_get_short (buf + o2, n->order);
		if ((!(c & 0xFF)) && (c > 0x500)) {
			if (n->order == LF_LIBEXIF_BYTE_ORDER_INTEL) {
				n->order = LF_LIBEXIF_BYTE_ORDER_MOTOROLA;
			} else {
				n->order = LF_LIBEXIF_BYTE_ORDER_INTEL;
			}
		}
		break;

	case nikonV2:
		o2 += 6;
		if ( (( (o2) >= (buf_size)) || ((12) > (buf_size)) || ((o2) > (buf_size) - (12) ))) return;

		/* Skip version number */
		o2 += 1;

		/* Skip an unknown byte (00 or 0A). */
		o2 += 1;

		/* Skip 2 unknown bytes (00 00). */
		o2 += 2;

		/*
		 * Byte order. From here the data offset
		 * gets calculated.
		 */
		datao = o2;
		if (!strncmp ((char *)&buf[o2], "II", 2))
			n->order = LF_LIBEXIF_BYTE_ORDER_INTEL;
		else if (!strncmp ((char *)&buf[o2], "MM", 2))
			n->order = LF_LIBEXIF_BYTE_ORDER_MOTOROLA;
		else {
			return;
		}
		o2 += 2;

		/* Skip 2 unknown bytes (00 2A). */
		o2 += 2;

		/* Go to where the number of entries is. */
		if ( (( (o2) >= (buf_size)) || ((lf_libexif_get_long (buf + o2, n->order)) > (buf_size)) || ((o2) > (buf_size) - (lf_libexif_get_long (buf + o2, n->order)) ))) return;
		o2 = datao + lf_libexif_get_long (buf + o2, n->order);
		break;

	case nikonV0:
		/* 00 1b is # of entries in Motorola order - the rest should also be in MM order */
		n->order = LF_LIBEXIF_BYTE_ORDER_MOTOROLA;
		break;

	default:
		return;
	}

	/* Sanity check the offset */
	if ( (( (o2) >= (buf_size)) || ((2) > (buf_size)) || ((o2) > (buf_size) - (2) ))) {
		return;
	}

	/* Read the number of tags */
	c = lf_libexif_get_short (buf + o2, n->order);
	o2 += 2;

	/* Just use an arbitrary max tag limit here to avoid needing to much memory or time. There are 150 named tags currently.
	 * The format allows specifying the same range of memory as often as it can, so this multiplies quickly. */
	if (c > 300) {
		return;
	}

	/* Remove any old entries */
	lf_libexif_mnote_data_olympus_clear (n);

	/* Reserve enough space for all the possible MakerNote tags */
	n->entries = lf_libexif_mem_alloc (en->mem, sizeof (lf_libexif_mnote_olympus_entry) * c);
	if (!n->entries) {
		return;
	}

	/* Parse all c entries, storing ones that are successfully parsed */
	tcount = 0;
	for (i = c, o = o2; i; --i, o += 12) {
		size_t s;
		memset(&n->entries[tcount], 0, sizeof(lf_libexif_mnote_olympus_entry));
		if ( (( (o) >= (buf_size)) || ((12) > (buf_size)) || ((o) > (buf_size) - (12) ))) {
			break;
		}

	    n->entries[tcount].tag        = lf_libexif_get_short (buf + o, n->order) + base;
	    n->entries[tcount].format     = lf_libexif_get_short (buf + o + 2, n->order);
	    n->entries[tcount].components = lf_libexif_get_long (buf + o + 4, n->order);
	    n->entries[tcount].order      = n->order;

/*	    exif_log (en->log, EXIF_LOG_CODE_DEBUG, "ExifMnoteOlympus",
			    "0x%x %d %ld*(%d)",
		    n->entries[tcount].tag,
		    n->entries[tcount].format,
		    n->entries[tcount].components,
		    (int)exif_format_get_size(n->entries[tcount].format)); */

	    /* Check if we overflow the multiplication. Use buf_size as the max size for integer overflow detection,
	     * we will check the buffer sizes closer later. */
	    if (lf_libexif_format_get_size (n->entries[tcount].format) &&
		buf_size / lf_libexif_format_get_size (n->entries[tcount].format) < n->entries[tcount].components
	    ) {
		continue;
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
			if (s > 4) {
				/* The data in this case is merely a pointer */
				dataofs = lf_libexif_get_long (buf + dataofs, n->order) + datao;
#ifdef LF_LIBEXIF_OVERCOME_SANYO_OFFSET_BUG
				/* Some Sanyo models (e.g. VPC-C5, C40) suffer from a bug when
				 * writing the offset for the MNOTE_OLYMPUS_TAG_THUMBNAILIMAGE
				 * tag in its MakerNote. The offset is actually the absolute
				 * position in the file instead of the position within the IFD.
				 */
			    if (dataofs > (buf_size - s) && n->version == sanyoV1) {
					/* fix pointer */
					dataofs -= datao + 6;
			    }
#endif
			}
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
lf_libexif_mnote_data_olympus_count (lf_libexif_mnote_data *n)
{
	return n ? ((lf_libexif_mnote_data_olympus *) n)->count : 0;
}

static uint32_t
lf_libexif_mnote_data_olympus_get_id (lf_libexif_mnote_data *d, uint32_t n)
{
	lf_libexif_mnote_data_olympus *note = (lf_libexif_mnote_data_olympus *) d;

	if (!note) return 0;
	if (note->count <= n) return 0;
	return note->entries[n].tag;
}

static const char *
lf_libexif_mnote_data_olympus_get_name (lf_libexif_mnote_data *d, uint32_t i)
{
	lf_libexif_mnote_data_olympus *n = (lf_libexif_mnote_data_olympus *) d;

	if (!n) return NULL;
	if (i >= n->count) return NULL;
	return lf_libexif_mnote_olympus_tag_get_name (n->entries[i].tag);
}

static const char *
lf_libexif_mnote_data_olympus_get_title (lf_libexif_mnote_data *d, uint32_t i)
{
	lf_libexif_mnote_data_olympus *n = (lf_libexif_mnote_data_olympus *) d;
	
	if (!n) return NULL;
	if (i >= n->count) return NULL;
        return lf_libexif_mnote_olympus_tag_get_title (n->entries[i].tag);
}

static const char *
lf_libexif_mnote_data_olympus_get_description (lf_libexif_mnote_data *d, uint32_t i)
{
	lf_libexif_mnote_data_olympus *n = (lf_libexif_mnote_data_olympus *) d;
	
	if (!n) return NULL;
	if (i >= n->count) return NULL;
        return lf_libexif_mnote_olympus_tag_get_description (n->entries[i].tag);
}

static void
lf_libexif_mnote_data_olympus_set_byte_order (lf_libexif_mnote_data *d, lf_libexif_byte_order o)
{
	lf_libexif_byte_order o_orig;
	lf_libexif_mnote_data_olympus *n = (lf_libexif_mnote_data_olympus *) d;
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
lf_libexif_mnote_data_olympus_set_offset (lf_libexif_mnote_data *n, uint32_t o)
{
	if (n) ((lf_libexif_mnote_data_olympus *) n)->offset = o;
}

static OlympusVersion
lf_libexif_mnote_data_olympus_identify_variant (const uint8_t *buf,
		uint32_t buf_size)
{
	/* Olympus, Nikon, Sanyo, Epson */
	if (buf_size >= 8) {
		/* Match the terminating NUL character, too */
		if (!memcmp (buf, "OLYMPUS", 8))
			   return olympusV2;
		else if (!memcmp (buf, "OLYMP", 6))
			   return olympusV1;
		else if (!memcmp (buf, "SANYO", 6))
			   return sanyoV1;
		else if (!memcmp (buf, "EPSON", 6))
			   return epsonV1;
		else if (!memcmp (buf, "Nikon", 6)) {
			switch (buf[6]) {
				case 1:  return nikonV1;
				case 2:  return nikonV2;
				default: return 0; /* Unrecognized Nikon variant */
			}
		}
	}

	/* Another variant of Nikon */
	if ((buf_size >= 2) && (buf[0] == 0x00) && (buf[1] == 0x1b)) {
		return nikonV0;
	}

	return unrecognized;
}

int
lf_libexif_mnote_data_olympus_identify (const lf_libexif_data *ed, const lf_libexif_entry *e)
{
	int variant = lf_libexif_mnote_data_olympus_identify_variant(e->data, e->size);

	if (variant == nikonV0) {
		/* This variant needs some extra checking with the Make */
		char value[5];
		lf_libexif_entry *em = lf_libexif_data_get_entry (ed, LF_LIBEXIF_TAG_MAKE);
		variant = unrecognized;

		if (em) {
			const char *v = lf_libexif_entry_get_value (em, value, sizeof(value));
			if (v && (!strncmp (v, "Nikon", sizeof(value)) || 
					  !strncmp (v, "NIKON", sizeof(value)) ))
				/* When saved, this variant will be written out like the
				 * alternative nikonV2 form above instead
				 */
				variant = nikonV0;
		}
	}

	return variant;
}


lf_libexif_mnote_data *
lf_libexif_mnote_data_olympus_new (lf_libexif_mem *mem)
{
	lf_libexif_mnote_data *d;

	if (!mem) return NULL;
	
	d = lf_libexif_mem_alloc (mem, sizeof (lf_libexif_mnote_data_olympus));
	if (!d) return NULL;

	lf_libexif_mnote_data_construct (d, mem);

	/* Set up function pointers */
	d->methods.free            = lf_libexif_mnote_data_olympus_free;
	d->methods.set_byte_order  = lf_libexif_mnote_data_olympus_set_byte_order;
	d->methods.set_offset      = lf_libexif_mnote_data_olympus_set_offset;
	d->methods.load            = lf_libexif_mnote_data_olympus_load;
	d->methods.save            = lf_libexif_mnote_data_olympus_save;
	d->methods.count           = lf_libexif_mnote_data_olympus_count;
	d->methods.get_id          = lf_libexif_mnote_data_olympus_get_id;
	d->methods.get_name        = lf_libexif_mnote_data_olympus_get_name;
	d->methods.get_title       = lf_libexif_mnote_data_olympus_get_title;
	d->methods.get_description = lf_libexif_mnote_data_olympus_get_description;
	d->methods.get_value       = lf_libexif_mnote_data_olympus_get_value;

	return d;
}
