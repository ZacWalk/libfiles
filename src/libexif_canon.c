// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Ported from libexif (libexif/canon): Copyright (c) 2001-2022 Lutz Mueller <lutz@users.sourceforge.net> and the
// libexif contributors, LGPL-2.0-or-later. The code is libexif's own, kept as close to it as C allows, so that what
// it renders reads as libexif's does.
//
// Purpose: libexif's canon maker note decoder: how it recognises the note, reads its entries and names, and renders
// each value.

#include "libexif_makernote.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// libexif/canon/mnote-canon-tag.h

/* mnote-canon-tag.h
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
	LF_LIBEXIF_MNOTE_CANON_TAG_UNKNOWN_0	= 0x0,
	LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1	= 0x1, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_FOCAL_LENGTH	= 0x2,
	LF_LIBEXIF_MNOTE_CANON_TAG_UNKNOWN_3	= 0x3,
	LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2	= 0x4, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_PANORAMA	= 0x5,
	LF_LIBEXIF_MNOTE_CANON_TAG_IMAGE_TYPE	= 0x6,
	LF_LIBEXIF_MNOTE_CANON_TAG_FIRMWARE	= 0x7,
	LF_LIBEXIF_MNOTE_CANON_TAG_IMAGE_NUMBER	= 0x8,
	LF_LIBEXIF_MNOTE_CANON_TAG_OWNER		= 0x9,
	LF_LIBEXIF_MNOTE_CANON_TAG_UNKNOWN_10	= 0xa,
	LF_LIBEXIF_MNOTE_CANON_TAG_SERIAL_NUMBER	= 0xc,
	LF_LIBEXIF_MNOTE_CANON_TAG_CAMERA_INFO	= 0xd,
	LF_LIBEXIF_MNOTE_CANON_TAG_FILE_LENGTH	= 0xe,
	LF_LIBEXIF_MNOTE_CANON_TAG_CUSTOM_FUNCS	= 0xf,
	LF_LIBEXIF_MNOTE_CANON_TAG_MODEL_ID	= 0x10,
	LF_LIBEXIF_MNOTE_CANON_TAG_MOVIE_INFO	= 0x11, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_AF_INFO		= 0x12, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_THUMBNAIL_VALID_AREA		= 0x13,
	LF_LIBEXIF_MNOTE_CANON_TAG_SERIAL_NUMBER_FORMAT		= 0x15,
	LF_LIBEXIF_MNOTE_CANON_TAG_SUPER_MACRO	= 0x1a,
	LF_LIBEXIF_MNOTE_CANON_TAG_DATE_STAMP_MODE	= 0x1c,
	LF_LIBEXIF_MNOTE_CANON_TAG_MY_COLORS	= 0x1d,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_FIRMWARE_REVISION	= 0x1e,
	LF_LIBEXIF_MNOTE_CANON_TAG_CATEGORIES	= 0x23,
	LF_LIBEXIF_MNOTE_CANON_TAG_FACEDETECT1	= 0x24,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_FACEDETECT2	= 0x25,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_AF_INFO2	= 0x26,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_CONTRAST_INFO	= 0x27,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_IMAGE_UNIQUE_ID	= 0x28,
	LF_LIBEXIF_MNOTE_CANON_TAG_WB_INFO		= 0x29,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_FACEDETECT3	= 0x2f,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_TIMEINFO	= 0x35,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_BATTERY_TYPE	= 0x38,
	LF_LIBEXIF_MNOTE_CANON_TAG_AF_INFO3	= 0x3c,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_RAW_DATA_OFFSET	= 0x81,
	LF_LIBEXIF_MNOTE_CANON_TAG_ORIGINAL_DECISION_DATA_OFFSET	= 0x83,
	LF_LIBEXIF_MNOTE_CANON_TAG_PERSONAL_FUNCTIONS		= 0x91,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_PERSONAL_FUNCTIONS_VALUES	= 0x92,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_FILE_INFO		= 0x93,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_LENS_MODEL		= 0x95,
	LF_LIBEXIF_MNOTE_CANON_TAG_CMOS_SERIAL		= 0x96,
	LF_LIBEXIF_MNOTE_CANON_TAG_DUST_REMOVAL_DATA	= 0x97,
	LF_LIBEXIF_MNOTE_CANON_TAG_CROP_INFO		= 0x98,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_CUSTOM_FUNCTIONS2	= 0x99,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_ASPECT_INFO		= 0x9a,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION	= 0xa0,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_TONE_CURVE_TABLE	= 0xa1,
	LF_LIBEXIF_MNOTE_CANON_TAG_SHARPNESS_TABLE		= 0xa2,
	LF_LIBEXIF_MNOTE_CANON_TAG_SHARPNESS_FREQ_TABLE	= 0xa3,
	LF_LIBEXIF_MNOTE_CANON_TAG_WHITEBALANCE_TABLE	= 0xa3,
	LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_BALANCE		= 0xa9,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_MEASURED_COLOR		= 0xaa,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_TEMPERATURE	= 0xae,
	LF_LIBEXIF_MNOTE_CANON_TAG_CANON_FLAGS		= 0xb0,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_MODIFIED_INFO		= 0xb1,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_TONECURVE_MATCHING	= 0xb2,
	LF_LIBEXIF_MNOTE_CANON_TAG_WHITEBALANCE_MATCHING	= 0xb3,
	LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_SPACE		= 0xb4,
	LF_LIBEXIF_MNOTE_CANON_TAG_PREVIEW_IMAGE_INFO	= 0xb6,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_VRD_OFFSET		= 0xd0,
	LF_LIBEXIF_MNOTE_CANON_TAG_SENSOR_INFO		= 0xe0,	/* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_WB_PACKET		= 0x4001, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFO		= 0x4003, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_FLAVOR			= 0x4005,
	LF_LIBEXIF_MNOTE_CANON_TAG_PICTURESTYLE_USERDEF	= 0x4008,
	LF_LIBEXIF_MNOTE_CANON_TAG_PICTURESTYLE_PC		= 0x4009,
	LF_LIBEXIF_MNOTE_CANON_TAG_CUSTOMPICTURE_STYLE_FN	= 0x4010,
	LF_LIBEXIF_MNOTE_CANON_TAG_AF_MICRO_ADJUST		= 0x4013, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_VIGNETTING_CORRECT	= 0x4015, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_VIGNETTING_CORRECT2	= 0x4016, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_LIGHTINGOPT		= 0x4018, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_LENS_INFO		= 0x4019, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_AMBIENCE_INFO		= 0x4020, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_MULTI_EXPOSURE		= 0x4021, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_FILTER_INFO		= 0x4024, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_HDR_INFO		= 0x4025, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_AF_CONFIG		= 0x4028, /* subtree */
	LF_LIBEXIF_MNOTE_CANON_TAG_RAW_BURST_INFO		= 0x403f  /* subtree */
};
typedef uint32_t lf_libexif_mnote_canon_tag;

static const char *lf_libexif_mnote_canon_tag_get_name        (lf_libexif_mnote_canon_tag);
static const char *lf_libexif_mnote_canon_tag_get_name_sub    (lf_libexif_mnote_canon_tag, uint32_t, lf_libexif_data_option);
static const char *lf_libexif_mnote_canon_tag_get_title       (lf_libexif_mnote_canon_tag);
static const char *lf_libexif_mnote_canon_tag_get_title_sub   (lf_libexif_mnote_canon_tag, uint32_t, lf_libexif_data_option);
static const char *lf_libexif_mnote_canon_tag_get_description (lf_libexif_mnote_canon_tag);

// libexif/canon/mnote-canon-entry.h

/* mnote-canon-entry.h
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



typedef struct lf_libexif_mnote_canon_entry        lf_libexif_mnote_canon_entry;

struct lf_libexif_mnote_canon_entry {
	lf_libexif_mnote_canon_tag tag;
	lf_libexif_format format;
	uint32_t components;

	uint8_t *data;
	uint32_t size;

	lf_libexif_byte_order order;
};

static uint32_t lf_libexif_mnote_canon_entry_count_values (const lf_libexif_mnote_canon_entry *);
static char        *lf_libexif_mnote_canon_entry_get_value    (const lf_libexif_mnote_canon_entry *, uint32_t t, char *val, uint32_t maxlen);

// libexif/canon/exif-mnote-data-canon.h

/* exif-mnote-data-canon.h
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



typedef struct lf_libexif_mnote_data_canon lf_libexif_mnote_data_canon;


struct lf_libexif_mnote_data_canon {
	lf_libexif_mnote_data parent;

	lf_libexif_mnote_canon_entry *entries;
	uint32_t count;

	lf_libexif_byte_order order;
	uint32_t offset;

	lf_libexif_data_option options;
};

/*! Detect if MakerNote is recognized as one handled by the Canon module.
 * 
 * \param[in] ed image #ExifData to identify as as a Canon type
 * \param[in] e #ExifEntry for EXIF_TAG_MAKER_NOTE, from within ed but
 *   duplicated here for convenience
 * \return 0 if not recognized, nonzero if recognized. The specific nonzero 
 *   value returned may identify a subtype unique within this module.
 */
int lf_libexif_mnote_data_canon_identify (const lf_libexif_data *ed, const lf_libexif_entry *e);

lf_libexif_mnote_data *lf_libexif_mnote_data_canon_new (lf_libexif_mem *mem, lf_libexif_data_option o);

// libexif/canon/mnote-canon-tag.c

/* mnote-canon-tag.c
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
	lf_libexif_mnote_canon_tag tag;
	const char *name;
	const char *title;
	const char *description;
} table[] = {
#ifndef NO_VERBOSE_TAG_STRINGS
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, "Settings1", "Settings (First Part)", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FOCAL_LENGTH, "FocalLength", "Focal Length", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, "Settings2", "Settings (Second Part)", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_PANORAMA, "Panorama", "Panorama", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_IMAGE_TYPE, "ImageType", "Image Type", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FIRMWARE, "FirmwareVersion", "Firmware Version", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_IMAGE_NUMBER, "ImageNumber", "Image Number", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_OWNER, "OwnerName", "Owner Name", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, "ColorInformation", "Color Information", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SERIAL_NUMBER, "SerialNumber", "Serial Number", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_CAMERA_INFO, "CameraInfo", "Camera Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FILE_LENGTH, "FileLength", "File Length", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_CUSTOM_FUNCS, "CustomFunctions", "Custom Functions", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_MODEL_ID,"ModelID", "Model ID", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_MOVIE_INFO,"MovieInfo", "Movie Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_AF_INFO,"AFInfo", "AF Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_THUMBNAIL_VALID_AREA,"ThumbnailValidArea", "Thumbnail Valid Area", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SERIAL_NUMBER_FORMAT,"SerialNumberFormat", "Serial Number Format", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SUPER_MACRO,"SuperMacro", "Super Macro", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_DATE_STAMP_MODE,"DateStampMode", "Date Stamp Mode", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_MY_COLORS,"MyColors", "My Colors", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FIRMWARE_REVISION,"FirmwareRevision", "Firmware Revision", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_CATEGORIES,"Categories", "Categories", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FACEDETECT1,"FaceDetect1", "Face Detect 1", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FACEDETECT2,"FaceDetect2", "Face Detect 2", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_AF_INFO2,"AFInfo2", "AF Info 2", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_CONTRAST_INFO,"ContrastInfo", "Contrast Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_IMAGE_UNIQUE_ID,"ImageUniqueID", "Image Unique ID", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_WB_INFO,"WBInfo", "WB Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FACEDETECT3,"FaceDetect3", "Face Detect 3", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_TIMEINFO,"TimeInfo", "Time Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_BATTERY_TYPE,"Battery Type", "Battery Type", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_AF_INFO3,"AFInfo3", "AF Info 3", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_RAW_DATA_OFFSET,"RawDataOffset", "Raw Data Offset", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_ORIGINAL_DECISION_DATA_OFFSET,"OriginalDecisionDataOffset", "Original Decision Data Offset", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_PERSONAL_FUNCTIONS,"PesonalFunctions", "Personal Functions", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_PERSONAL_FUNCTIONS_VALUES,"PersonalFunctionsValues", "Personal Functions Values", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FILE_INFO,"FileInfo", "File Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_LENS_MODEL,"LensModel", "Lens Model", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_CMOS_SERIAL,"CMOSSerialNumber", "CMOS Serial Number", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_DUST_REMOVAL_DATA,"DustRemovalData", "Dust Removal Data", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_CROP_INFO,"CropInfo", "Crop Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_CUSTOM_FUNCTIONS2,"CustomFunctions2", "Custom Functions 2", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_ASPECT_INFO,"AspectInfo", "Aspect Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_TONE_CURVE_TABLE,"ToneCurveTable", "Tone Curve Table", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SHARPNESS_TABLE,"SharpnessTable", "Sharpness Table", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SHARPNESS_FREQ_TABLE,"SharpnessFreqTable", "Sharpness Frequency Table", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_WHITEBALANCE_TABLE,"WhitebalanceTable", "Whitebalance Table", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_BALANCE,"ColorBalance", "Color Balance", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_MEASURED_COLOR,"MeasuredColor", "Measured Color", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_TEMPERATURE,"ColorTemperature", "Color Temperature", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_CANON_FLAGS,"CanonFlags", "Canon Flags", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_MODIFIED_INFO,"ModifiedInfo", "Modified Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_TONECURVE_MATCHING,"TonecurveMatching", "Tonecurve Matching", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_WHITEBALANCE_MATCHING,"WhitebalanceMatching", "Whitebalance Matching", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_SPACE,"ColorSpace", "Color Space", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_PREVIEW_IMAGE_INFO,"PreviewImageInfo", "Preview Image Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_VRD_OFFSET,"VRDOffset", "VRD Offset", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SENSOR_INFO,"SensorInfo", "Sensor Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_WB_PACKET,"WBPacket", "WB Packet", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FLAVOR,"Flavor", "Flavor", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_PICTURESTYLE_USERDEF,"PictureStyleUserDef", "Picture Style Userdefined", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_PICTURESTYLE_PC,"PictureStylePC", "Picture Style PC", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_CUSTOMPICTURE_STYLE_FN,"CustomPictureStyleFN", "Custom Picture Style Filename", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_AF_MICRO_ADJUST,"AFMicroAdjust", "AF Micro Adjust", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_VIGNETTING_CORRECT,"VignettingCorrect", "Vignetting Correct", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_VIGNETTING_CORRECT2,"VignettingCorrect2", "Vignetting Correct 2", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_LIGHTINGOPT,"LightingOpt", "LightingOpt", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_LENS_INFO,"LensInfo", "Lens Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_AMBIENCE_INFO,"AmbienceInfo", "Ambience_Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_MULTI_EXPOSURE,"MultiExposure", "Multi Exposure", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FILTER_INFO,"FilterInfo", "Filter Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_HDR_INFO,"HDRInfo", "HDR Info", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_AF_CONFIG,"AFConfig", "AF Config", ""},
	{LF_LIBEXIF_MNOTE_CANON_TAG_RAW_BURST_INFO,"RawBurstInfo", "Raw Burst Info", ""},
#endif
	{0, NULL, NULL, NULL}
};

static const struct {
	lf_libexif_mnote_canon_tag tag;
	uint32_t subtag;
	const char *name;
} table_sub[] = {
#ifndef NO_VERBOSE_TAG_STRINGS
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1,  0, "Macro Mode"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1,  1, "Self-timer"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1,  2, "Quality"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1,  3, "Flash Mode"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1,  4, "Drive Mode"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1,  6, "Focus Mode"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1,  8, "Record Mode"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1,  9, "Image Size"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 10, "Easy Shooting Mode"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 11, "Digital Zoom"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 12, "Contrast"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 13, "Saturation"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 14, "Sharpness"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 15, "ISO"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 16, "Metering Mode"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 17, "Focus Range"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 18, "AF Point"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 19, "Exposure Mode"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 21, "Lens Type"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 22, "Long Focal Length of Lens"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 23, "Short Focal Length of Lens"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 24, "Focal Units per mm"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 25, "Maximal Aperture"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 26, "Minimal Aperture"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 27, "Flash Activity"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 28, "Flash Details"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 31, "Focus Mode"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 32, "AE Setting"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 33, "Image Stabilization"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 34, "Display Aperture"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 35, "Zoom Source Width"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 36, "Zoom Target Width"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 38, "Spot Metering Mode"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 39, "Photo Effect"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 40, "Manual Flash Output"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 41, "Color Tone"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1, 45, "SRAW Quality"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FOCAL_LENGTH, 0, "Focal Type"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FOCAL_LENGTH, 1, "Focal Length"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FOCAL_LENGTH, 2, "Focal Plane X Size"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_FOCAL_LENGTH, 3, "Focal Plane Y Size"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 0, "Auto ISO"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 1, "Shot ISO"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 2, "Measured EV"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 3, "Target Aperture"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 4, "Target Exposure Time"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 5, "Exposure Compensation"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 6, "White Balance"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 7, "Slow Shutter"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 8, "Sequence Number"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 9, "Optical Zoom Code"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 11, "Camera Temperature"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 12, "Flash Guide Number"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 13, "AF Point"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 14, "Flash Exposure Compensation"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 15, "AE Bracketing"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 16, "AE Bracket Value"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 17, "Control Mode"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 18, "Focus Distance Upper"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 19, "Focus Distance Lower"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 20, "F-Number"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 21, "Exposure Time"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 22, "Measured EV 2"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 23, "Bulb Duration"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 25, "Camera Type"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 26, "Auto Rotate"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 27, "ND Filter"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 28, "Self-timer"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2, 32, "Manual Flash Output"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_PANORAMA, 2, "Panorama Frame"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_PANORAMA, 5, "Panorama Direction"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, 0, "Tone Curve"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, 1, "Sharpness"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, 2, "Sharpness Frequency"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, 3, "Sensor Red Level"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, 4, "Sensor Blue Level"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, 5, "White Balance Red"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, 6, "White Balance Blue"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, 7, "White Balance"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, 8, "Color Temperature"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, 9, "Picture Style"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, 10, "Digital Gain"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, 11, "White Balance Shift AB"},
	{LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION, 12, "White Balance Shift GM"},
#endif
	{0, 0, NULL}
};

static const char *
lf_libexif_mnote_canon_tag_get_name (lf_libexif_mnote_canon_tag t)
{
	uint32_t i;

	for (i = 0; i < sizeof (table) / sizeof (table[0]); i++)
		if (table[i].tag == t) return table[i].name; /* do not translate */
	return NULL;
}

static const char *
lf_libexif_mnote_canon_tag_get_name_sub (lf_libexif_mnote_canon_tag t, uint32_t s, lf_libexif_data_option o)
{
	uint32_t i;
	int tag_found = 0;

	for (i = 0; i < sizeof (table_sub) / sizeof (table_sub[0]); i++) {
		if (table_sub[i].tag == t) {
			if (table_sub[i].subtag == s)
				return table_sub[i].name;
			tag_found = 1;
		}
	}
	if (!tag_found || !(o & LF_LIBEXIF_DATA_OPTION_IGNORE_UNKNOWN_TAGS))
		return lf_libexif_mnote_canon_tag_get_name (t);
	else
		return NULL;
}

static const char *
lf_libexif_mnote_canon_tag_get_title (lf_libexif_mnote_canon_tag t)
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
lf_libexif_mnote_canon_tag_get_title_sub (lf_libexif_mnote_canon_tag t, uint32_t s, lf_libexif_data_option o)
{
	uint32_t i;
	int tag_found = 0;

	for (i = 0; i < sizeof (table_sub) / sizeof (table_sub[0]); i++) {
		if (table_sub[i].tag == t) {
			if (table_sub[i].subtag == s) {
				if (!table_sub[i].name)
					return NULL;
				return table_sub[i].name;
			}
			tag_found = 1;
		}
	}
	if (!tag_found || !(o & LF_LIBEXIF_DATA_OPTION_IGNORE_UNKNOWN_TAGS))
		return lf_libexif_mnote_canon_tag_get_title (t);
	else
		return NULL;
}

static const char *
lf_libexif_mnote_canon_tag_get_description (lf_libexif_mnote_canon_tag t)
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

// libexif/canon/mnote-canon-entry.c

/* mnote-canon-entry.c
 *
 * Copyright (c) 2002 Lutz Mueller <lutz@users.sourceforge.net>
 * Copyright (c) 2003 Matthieu Castet <mat-c@users.sourceforge.net>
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






enum
{
	LF_LIBEXIF_UNDEFINED = 0xFF
};
    
static const struct canon_entry_table_t {
  uint32_t subtag;
  lf_libexif_short value;
  const char *name;
} entries_settings_1 [] = {
#ifndef NO_VERBOSE_TAG_DATA
  { 0,  1, "Macro"},
  { 0,  2, "Normal"},
  { 2,  1, "Economy"},
  { 2,  2, "Normal"},  
  { 2,  3, "Fine"},
  { 2,  4, "RAW"},
  { 2,  5, "Superfine"},
  { 3,  0, "Off"},
  { 3,  1, "Auto"},
  { 3,  2, "On"},
  { 3,  3, "Red-eye reduction"},
  { 3,  4, "Slow synchro"},
  { 3,  5, "Auto, red-eye reduction"},
  { 3,  6, "On, red-eye reduction"},
  { 3, 16, "External flash"},
  { 4,  0, "Single"},
  { 4,  1, "Continuous"},
  { 4,  2, "Movie"},
  { 4,  3, "Continuous, speed priority"},
  { 4,  4, "Continuous, low"},
  { 4,  5, "Continuous, high"},
  { 6,  0, "One-shot AF"},
  { 6,  1, "AI servo AF"},
  { 6,  2, "AI focus AF"},
  { 6,  3, "Manual focus"},
  { 6,  4, "Single"},
  { 6,  5, "Continuous"},
  { 6,  6, "Manual focus"},
  { 6,  16, "Pan focus"},
  { 8,  1, "JPEG"},
  { 8,  2, "CRW+THM"},
  { 8,  3, "AVI+THM"},
  { 8,  4, "TIF"},
  { 8,  5, "TIF+JPEG"},
  { 8,  6, "CR2"},
  { 8,  7, "CR2+JPEG"},
  { 9,  0, "Large"},
  { 9,  1, "Medium"},
  { 9,  2, "Small"},
  { 9,  5, "Medium 1"},
  { 9,  6, "Medium 2"},
  { 9,  7, "Medium 3"},
  { 9,  8, "Postcard"},
  { 9,  9, "Widescreen"},
  {10,  0, "Full auto"},
  {10,  1, "Manual"},
  {10,  2, "Landscape"},
  {10,  3, "Fast shutter"},
  {10,  4, "Slow shutter"},
  {10,  5, "Night"},
  {10,  6, "Grayscale"},
  {10,  7, "Sepia"},
  {10,  8, "Portrait"},
  {10,  9, "Sports"},
  {10, 10, "Macro"},
  {10, 11, "Black & white"},
  {10, 12, "Pan focus"},
  {10, 13, "Vivid"},
  {10, 14, "Neutral"},
  {10, 15, "Flash off"},
  {10, 16, "Long shutter"},
  {10, 17, "Super macro"},
  {10, 18, "Foliage"},
  {10, 19, "Indoor"},
  {10, 20, "Fireworks"},
  {10, 21, "Beach"},
  {10, 22, "Underwater"},
  {10, 23, "Snow"},
  {10, 24, "Kids & pets"},
  {10, 25, "Night snapshot"},
  {10, 26, "Digital macro"},
  {10, 27, "My colors"},
  {10, 28, "Still image"},
  {10, 30, "Color accent"},
  {10, 31, "Color swap"},
  {10, 32, "Aquarium"},
  {10, 33, "ISO 3200"},
  {11, 0, "None"},
  {11, 1, "2x"},
  {11, 2, "4x"},
  {11, 3, "Other"},
  {12, 0x0000, "Normal"},
  {12, 0x0001, "High"},
  {12, 0xffff, "Low"},
  {13, 0x0000, "Normal"},
  {13, 0x0001, "High"},
  {13, 0xffff, "Low"},
  {14, 0x0000, "Normal"},
  {14, 0x0001, "High"},
  {14, 0xffff, "Low"},
  {15, 14, "Auto high"},
  {15, 15, "Auto"},
  {15, 16, "50"},
  {15, 17, "100"},
  {15, 18, "200"},
  {15, 19, "400"},
  {15, 20, "800"},
  {16,  0, "Default"},
  {16,  1, "Spot"},
  {16,  2, "Average"},	
  {16,  3, "Evaluative"},
  {16,  4, "Partial"},
  {16,  5, "Center-weighted average"},
  {17,  0, "Manual"},
  {17,  1, "Auto"},
  {17,  2, "Not known"},
  {17,  3, "Macro"},
  {17,  4, "Very close"},
  {17,  5, "Close"},
  {17,  6, "Middle range"},
  {17,  7, "Far range"},
  {17,  8, "Pan focus"},
  {17,  9, "Super macro"},
  {17,  10, "Infinity"},
  {18, 0x2005, "Manual AF point selection"},
  {18, 0x3000, "None (MF)"},
  {18, 0x3001, "Auto-selected"},
  {18, 0x3002, "Right"},
  {18, 0x3003, "Center"},
  {18, 0x3004, "Left"},
  {18, 0x4001, "Auto AF point selection"},
  {19,  0, "Easy shooting"},
  {19,  1, "Program"},
  {19,  2, "Tv-priority"},
  {19,  3, "Av-priority"},
  {19,  4, "Manual"},
  {19,  5, "A-DEP"},
  {19,  6, "M-DEP"},
  {21,   1, "Canon EF 50mm f/1.8"},
  {21,   2, "Canon EF 28mm f/2.8"},
  {21,   4, "Sigma UC Zoom 35-135mm f/4-5.6"},
  {21,   6, "Tokina AF193-2 19-35mm f/3.5-4.5"},
  {21,   7, "Canon EF 100-300mm F5.6L"},
  {21,  10, "Sigma 50mm f/2.8 EX or 28mm f/1.8"},
  {21,  11, "Canon EF 35mm f/2"},
  {21,  13, "Canon EF 15mm f/2.8"},
  {21,  21, "Canon EF 80-200mm f/2.8L"},
  {21,  22, "Tokina AT-X280AF PRO 28-80mm F2.8 Aspherical"},
  {21,  26, "Cosina 100mm f/3.5 Macro AF"},
  {21,  28, "Tamron AF Aspherical 28-200mm f/3.8-5.6"},
  {21,  29, "Canon EF 50mm f/1.8 MkII"},
  {21,  31, "Tamron SP AF 300mm f/2.8 LD IF"},
  {21,  32, "Canon EF 24mm f/2.8 or Sigma 15mm f/2.8 EX Fisheye"},
  {21,  37, "Canon EF 35-80mm f/4-5.6"},
  {21,  39, "Canon EF 75-300mm f/4-5.6"},
  {21,  40, "Canon EF 28-80mm f/3.5-5.6"},
  {21,  43, "Canon EF 28-105mm f/4-5.6"},
  {21,  45, "Canon EF-S 18-55mm f/3.5-5.6"},
  {21,  52, "Canon EF-S 18-55mm f/3.5-5.6 IS II"},
  {21, 124, "Canon MP-E 65mm f/2.8 1-5x Macro Photo"},
  {21, 125, "Canon TS-E 24mm f/3.5L"},
  {21, 126, "Canon TS-E 45mm f/2.8"},
  {21, 127, "Canon TS-E 90mm f/2.8"},
  {21, 130, "Canon EF 50mm f/1.0L"},
  {21, 131, "Sigma 17-35mm f2.8-4 EX Aspherical HSM"},
  {21, 134, "Canon EF 600mm f/4L IS"},
  {21, 135, "Canon EF 200mm f/1.8L"},
  {21, 136, "Canon EF 300mm f/2.8L"},
  {21, 137, "Canon EF 85mm f/1.2L"},
  {21, 139, "Canon EF 400mm f/2.8L"},
  {21, 141, "Canon EF 500mm f/4.5L"},
  {21, 142, "Canon EF 300mm f/2.8L IS"},
  {21, 143, "Canon EF 500mm f/4L IS"},
  {21, 149, "Canon EF 100mm f/2"},
  {21, 150, "Sigma 20mm EX f/1.8"},
  {21, 151, "Canon EF 200mm f/2.8L"},
  {21, 152, "Sigma 10-20mm F4-5.6 or 12-24mm f/4.5-5.6 or 14mm f/2.8"},
  {21, 153, "Canon EF 35-350mm f/3.5-5.6L"},
  {21, 155, "Canon EF 85mm f/1.8 USM"},
  {21, 156, "Canon EF 28-105mm f/3.5-4.5 USM"},
  {21, 160, "Canon EF 20-35mm f/3.5-4.5 USM"},
  {21, 161, "Canon EF 28-70mm f/2.8L or Sigma 24-70mm EX f/2.8"},
  {21, 165, "Canon EF 70-200mm f/2.8 L"},
  {21, 166, "Canon EF 70-200mm f/2.8 L + x1.4"},
  {21, 167, "Canon EF 70-200mm f/2.8 L + x2"},
  {21, 168, "Canon EF 28mm f/1.8 USM"},
  {21, 169, "Sigma 15-30mm f/3.5-4.5 EX DG Aspherical"},
  {21, 170, "Canon EF 200mm f/2.8L II"},
  {21, 173, "Canon EF 180mm Macro f/3.5L or Sigma 180mm EX HSM Macro f/3.5"},
  {21, 174, "Canon EF 135mm f/2L"},
  {21, 176, "Canon EF 24-85mm f/3.5-4.5 USM"},
  {21, 177, "Canon EF 300mm f/4L IS"},
  {21, 178, "Canon EF 28-135mm f/3.5-5.6 IS"},
  {21, 180, "Canon EF 35mm f/1.4L"},
  {21, 181, "Canon EF 100-400mm f/4.5-5.6L IS + x1.4"},
  {21, 182, "Canon EF 100-400mm f/4.5-5.6L IS + x2"},
  {21, 183, "Canon EF 100-400mm f/4.5-5.6L IS"},
  {21, 184, "Canon EF 400mm f/2.8L + x2"},
  {21, 186, "Canon EF 70-200mm f/4L"},
  {21, 190, "Canon EF 100mm f/2.8 Macro"},
  {21, 191, "Canon EF 400mm f/4 DO IS"},
  {21, 197, "Canon EF 75-300mm f/4-5.6 IS"},
  {21, 198, "Canon EF 50mm f/1.4"},
  {21, 202, "Canon EF 28-80 f/3.5-5.6 USM IV"},
  {21, 211, "Canon EF 28-200mm f/3.5-5.6"},
  {21, 213, "Canon EF 90-300mm f/4.5-5.6"},
  {21, 214, "Canon EF-S 18-55mm f/3.5-4.5 USM"},
  {21, 224, "Canon EF 70-200mm f/2.8L IS USM"},
  {21, 225, "Canon EF 70-200mm f/2.8L IS USM + x1.4"},
  {21, 226, "Canon EF 70-200mm f/2.8L IS USM + x2"},
  {21, 229, "Canon EF 16-35mm f/2.8L"},
  {21, 230, "Canon EF 24-70mm f/2.8L"},
  {21, 231, "Canon EF 17-40mm f/4L"},
  {21, 232, "Canon EF 70-300mm f/4.5-5.6 DO IS USM"},
  {21, 234, "Canon EF-S 17-85mm f4-5.6 IS USM"},
  {21, 235, "Canon EF-S10-22mm F3.5-4.5 USM"},
  {21, 236, "Canon EF-S60mm F2.8 Macro USM"},
  {21, 237, "Canon EF 24-105mm f/4L IS"},
  {21, 238, "Canon EF 70-300mm F4-5.6 IS USM"},
  {21, 241, "Canon EF 50mm F1.2L USM"},
  {21, 242, "Canon EF 70-200mm f/4L IS USM"},
  {21, 251, "Canon EF 70-200mm f/2.8L IS II USM"},
  {28, 0, "Manual"},
  {28, 1, "TTL"},
  {28, 2, "A-TTL"},
  {28, 3, "E-TTL"},
  {28, 4, "FP sync enabled"},
  {28, 7, "2nd-curtain sync used"},
  {28, 11, "FP sync used"},
  {28, 13, "Internal"},
  {28, 14, "External"},
  {31,  0, "Single"},
  {31,  1, "Continuous"},
  {32, 0, "Normal AE"},
  {32, 1, "Exposure compensation"},
  {32, 2, "AE lock"},
  {32, 3, "AE lock + exposure compensation"},
  {32, 4, "No AE"},
  {33, 0, "Off"},
  {33, 1, "On"},
  {33, 2, "On, shot only"},
  {39, 0, "Off"},
  {39, 1, "Vivid"},
  {39, 2, "Neutral"},
  {39, 3, "Smooth"},
  {39, 4, "Sepia"},
  {39, 5, "Black & white"},
  {39, 6, "Custom"},
  {39, 100, "My color data"},
  {40, 0, "Off"},
  {40, 0x0500, "Full"},
  {40, 0x0502, "2/3"},
  {40, 0x0504, "1/3"},
#endif
  { 0,  0, NULL}
},
entries_focal_length [] = {
#ifndef NO_VERBOSE_TAG_DATA
	{0, 1, "Fixed"},
	{0, 2, "Zoom"},
#endif
	{0, 0, NULL}
},
entries_settings_2 [] = {
#ifndef NO_VERBOSE_TAG_DATA
  { 6,  0, "Auto"},
  { 6,  1, "Sunny"},
  { 6,  2, "Cloudy"},
  { 6,  3, "Tungsten"},
  { 6,  4, "Fluorescent"},
  { 6,  5, "Flash"},
  { 6,  6, "Custom"},
  { 6,  7, "Black & white"},
  { 6,  8, "Shade"},
  { 6,  9, "Manual temperature (Kelvin)"},
  { 6,  10, "PC set 1"},
  { 6,  11, "PC set 2"},
  { 6,  12, "PC set 3"},
  { 6,  14, "Daylight fluorescent"},
  { 6,  15, "Custom 1"},
  { 6,  16, "Custom 2"},
  { 6,  17, "Underwater"},
  { 7,  0, "Off"},
  { 7,  1, "Night scene"},
  { 7,  2, "On"},
  { 7,  3, "None"},
  { 13,  0x3000, "None (MF)"},
  { 13,  0x3001, "Right"},
  { 13,  0x3002, "Center"},
  { 13,  0x3003, "Center-right"},
  { 13,  0x3004, "Left"},
  { 13,  0x3005, "Left-right"},
  { 13,  0x3006, "Left-center"},
  { 13,  0x3007, "All"},
  { 15,  0, "Off"},
  { 15,  1, "On (shot 1)"},
  { 15,  2, "On (shot 2)"},
  { 15,  3, "On (shot 3)"},
  { 15,  0xffff, "On"},
  { 25,  248, "EOS high-end"},
  { 25,  250, "Compact"},
  { 25,  252, "EOS mid-range"},
  { 26,  0, "None"},
  { 26,  1, "Rotate 90 CW"},
  { 26,  2, "Rotate 180"},
  { 26,  3, "Rotate 270 CW"},
  { 26,  0xffff, "Rotated by software"},
  { 27,  0, "Off"},
  { 27,  1, "On"}, 
  { 32,  0, "Off"},
  { 32,  0x0014, "1/3"},
  { 32,  0x008c, "2/3"},
  { 32,  0x07d0, "Full"},
#endif
  {0, 0, NULL}
},
entries_panorama [] = {
#ifndef NO_VERBOSE_TAG_DATA
	{0, 0, "Left to right"},
	{0, 1, "Right to left"},
	{0, 2, "Bottom to top"},
	{0, 3, "Top to bottom"},
	{0, 4, "2x2 matrix (clockwise)"},
#endif
	{0, 0, NULL}
},
color_information [] = {
#ifndef NO_VERBOSE_TAG_DATA
  {0, 0, "Standard"},
  {0, 1, "Manual"},
  {0, 2, "Custom"},
  {2, 0, "N/A"},
  {2, 1, "Lowest"},
  {2, 2, "Low"},
  {2, 3, "Standard"},
  {2, 4, "High"},
  {2, 5, "Highest"},
  {7,  0, "Auto"},
  {7,  1, "Daylight"},
  {7,  2, "Cloudy"},
  {7,  3, "Tungsten"},
  {7,  4, "Fluorescent"},
  {7,  5, "Flash"},
  {7,  6, "Custom"},
  {7,  7, "Black & white"},
  {7,  8, "Shade"},
  {7,  9, "Manual temperature (Kelvin)"},
  {7, 10, "PC set 1"},
  {7, 11, "PC set 2"},
  {7, 12, "PC set 3"},
  {7, 14, "Daylight fluorescent"},
  {7, 15, "Custom 1"},
  {7, 16, "Custom 2"},
  {7, 17, "Underwater"},
  {9, 0x00, "None"},
  {9, 0x01, "Standard"},
  {9, 0x02, "Set 1"},
  {9, 0x03, "Set 2"},
  {9, 0x04, "Set 3"},
  {9, 0x21, "User def. 1"},
  {9, 0x22, "User def. 2"},
  {9, 0x23, "User def. 3"},
  {9, 0x41, "External 1"},
  {9, 0x42, "External 2"},
  {9, 0x43, "External 3"},
  {9, 0x81, "Standard"},
  {9, 0x82, "Portrait"},
  {9, 0x83, "Landscape"},
  {9, 0x84, "Neutral"},
  {9, 0x85, "Faithful"},
  {9, 0x86, "Monochrome"},
#endif
  {0, 0, NULL}
};

static void
canon_search_table_value (const struct canon_entry_table_t table[],
    uint32_t t, lf_libexif_short vs, char *val, uint32_t maxlen)
{
	uint32_t j;

	/* Search the table for the first matching subtag and value. */
	for (j = 0; table[j].name && ((table[j].subtag < t) ||
			((table[j].subtag == t) && table[j].value <= vs)); j++) {
		if ((table[j].subtag == t) && (table[j].value == vs)) {
			break;
		}
	}
	if ((table[j].subtag == t) && (table[j].value == vs) && table[j].name) {
		/* Matching subtag and value found. */
		strncpy (val, table[j].name, maxlen);
	} else {
		/* No matching subtag and/or value found. */
		snprintf (val, maxlen, "0x%04" PRIx32, vs);
	}
}

static void
canon_search_table_bitfield (const struct canon_entry_table_t table[],
    uint32_t t, lf_libexif_short vs, char *val, uint32_t maxlen)
{
	uint32_t j;

	/* Search the table for the first matching subtag. */
	for (j = 0; table[j].name && (table[j].subtag <= t); j++) {
		if (table[j].subtag == t) {
			break;
		}
	}
	if ((table[j].subtag == t) && table[j].name) {
		uint32_t i, bit, lastbit = 0;

		/*
		 * Search the table for the last matching bit, because
		 * that one needs no additional comma appended.
		 */
		for (i = j; table[i].name && (table[i].subtag == t); i++) {
			bit = table[i].value;
			if ((vs >> bit) & 1) {
				lastbit = bit;
			}
		}
		/* Search the table for all matching bits. */
		for (i = j; table[i].name && (table[i].subtag == t); i++) {
			bit = table[i].value;
			if ((vs >> bit) & 1) {
				strncat(val, table[i].name, maxlen - strlen (val));
				if (bit != lastbit) 
					strncat (val, ", ", maxlen - strlen (val));
			}
		}
	} else {
		/* No matching subtag found. */
		snprintf (val, maxlen, "0x%04" PRIx32, vs);
	}
}

static uint32_t
lf_libexif_mnote_canon_entry_count_values (const lf_libexif_mnote_canon_entry *entry)
{
	uint32_t  val;

	if (!entry) return 0;

	switch (entry->tag) {
	case LF_LIBEXIF_MNOTE_CANON_TAG_FOCAL_LENGTH:
	case LF_LIBEXIF_MNOTE_CANON_TAG_PANORAMA:
		return entry->components;
	case LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1:
	case LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2:
	case LF_LIBEXIF_MNOTE_CANON_TAG_CUSTOM_FUNCS:
	case LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION:
		if (entry->format != LF_LIBEXIF_FORMAT_SHORT) return 0;

		val = lf_libexif_get_short (entry->data, entry->order);
		/* val is buffer size, i.e. # of values plus 1 */
		return lf_libexif_min_size (entry->size - 2, val) / 2;
	default:
		return 1;
	}
}

/*
 * For reference, see Exif 2.1 specification (Appendix C), 
 * or http://en.wikipedia.org/wiki/APEX_system
 */
static double
apex_value_to_aperture (double x)
{
	return pow (2, x / 2.);
}

static double
apex_value_to_shutter_speed(double x)
{
	return 1.0 / pow (2, x);
}

static double
apex_value_to_iso_speed (double x)
{
	return 3.125 * pow (2, x);
}

static char *
lf_libexif_mnote_canon_entry_get_value (const lf_libexif_mnote_canon_entry *entry, uint32_t t, char *val, uint32_t maxlen)
{
	char buf[128];
	lf_libexif_long vl;
	lf_libexif_slong vsl;
	lf_libexif_short vs, n;
	lf_libexif_sshort vss;
	uint8_t *data;
	size_t	size;
	double d;

	if (!entry) 
		return NULL;
	if (maxlen < 1)
		return NULL;

	data = entry->data;
	size = entry->size;

	memset (val, 0, maxlen);
	maxlen--;

	switch (entry->tag) {
	case LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_1:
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

		if (size < 2) return NULL;
		n = lf_libexif_get_short (data, entry->order) / 2;
		if (t >= n) return NULL;

		{
			if (entry->components != n) {
				snprintf (val, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) n);
				break;
			}
		}

		if (size < 2 + t*2 + 2) return NULL;
		vs = lf_libexif_get_short (data + 2 + t * 2, entry->order);
		switch (t) {
		case 1:
			if (!vs) {
				strncpy(val, "Off", maxlen);
				break;
			}
			snprintf (val, maxlen, "%i (ms)", vs * 100);
			break;
		case 15:
			if (((vs & 0xC000) == 0x4000) && (vs != 0x7FFF)) {
				/* Canon S3 IS - directly specified value */
				snprintf (val, maxlen, "%i", vs & ~0x4000);
			} else {
				/* Standard Canon - index into lookup table */
				canon_search_table_value (entries_settings_1, t, vs, val, maxlen);
			}
			break;
		case 22:
		case 23:
		case 24:
			snprintf (val, maxlen, "%" PRIu32, vs);
			break;
		case 25:
		case 26:
			snprintf (val, maxlen, "%.2f", apex_value_to_aperture (vs / 32.0));
			break;
		case 28:
			canon_search_table_bitfield(entries_settings_1, t, vs, val, maxlen);
			break;
		case 34:
			snprintf (val, maxlen, "%.2f", vs / 10.0);
			break;
		case 35:
		case 36:
			snprintf (val, maxlen, "%" PRIu32, vs);
			break;
		default:
			canon_search_table_value (entries_settings_1, t, vs, val, maxlen);
		}
		break;

	case LF_LIBEXIF_MNOTE_CANON_TAG_FOCAL_LENGTH:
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
		if (size < t*2 + 2) return NULL;
		vs = lf_libexif_get_short (data + t * 2, entry->order);
		switch (t) {
		case 1:
			snprintf (val, maxlen, "%" PRIu32, vs);
			break;
		case 2:
		case 3:
			snprintf (val, maxlen, "%.2f mm", vs * 25.4 / 1000);
			break;
		default:
			canon_search_table_value (entries_focal_length, t, vs, val, maxlen);
		}
		break;

	case LF_LIBEXIF_MNOTE_CANON_TAG_SETTINGS_2:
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
		if (size < 2) return NULL;
		n = lf_libexif_get_short (data, entry->order) / 2;
		if (t >= n) return NULL;
		{
			if (entry->components != n) {
				snprintf (val, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) n);
				break;
			}
		}
		if (size < 2 + t*2 + 2) return NULL;
		vss = lf_libexif_get_sshort (data + 2 + t * 2, entry->order);
		switch (t) {
		case 0:
			snprintf (val, maxlen, "%.3f", pow (2, vss / 32.0));
			break;
		case 1:
			snprintf (val, maxlen, "%.0f", apex_value_to_iso_speed (vss / 32.0));
			break;
		case 2:
		case 5:
		case 14:
		case 16:
			snprintf (val, maxlen, "%.2f EV", vss / 32.0);
			break;
		case 3:
		case 20:
			snprintf (val, maxlen, "%.2f", apex_value_to_aperture (vss / 32.0));
			break;
		case 4:
		case 21:
			d = apex_value_to_shutter_speed (vss / 32.0);
			if (d < 1)
				snprintf (val, maxlen, "1/%.0f", 1.0 / d);
			else
				snprintf (val, maxlen, "%.0f", d);
			break;
		case 8:
			snprintf (val, maxlen, "%" PRIu32, vss);
			break;
		case 12:
			snprintf (val, maxlen, "%.2f", vss / 32.0);
			break;
		case 18:
		case 19:
			snprintf (val, maxlen, "%" PRIu32 " mm", vss);
			break;
		case 28:
			if (vss <= 0) {
				strncpy(val, "Off", maxlen);
				break;
			}
			snprintf (val, maxlen, "%i (ms)", vss * 100);
			break;
		default:
			canon_search_table_value (entries_settings_2, t, vss, val, maxlen);
		}
		break;

	case LF_LIBEXIF_MNOTE_CANON_TAG_PANORAMA:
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
		if (size < t*2 + 2) return NULL;
		vs = lf_libexif_get_short (data + t * 2, entry->order);
		canon_search_table_value (entries_panorama, t, vs, val, maxlen);
		break;

	case LF_LIBEXIF_MNOTE_CANON_TAG_OWNER:
		{
			if (entry->components != 32) {
				snprintf (val, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) 32);
				break;
			}
		}
		/* Fall through; ImageType can have many sizes */
		/* fall through */
	case LF_LIBEXIF_MNOTE_CANON_TAG_IMAGE_TYPE:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_ASCII) {
				snprintf (val, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_ASCII));
				break;
			}
		}
		strncpy (val, (char *)data, lf_libexif_min_size (entry->size, maxlen));
		break;

	case LF_LIBEXIF_MNOTE_CANON_TAG_FIRMWARE:
		{
			if (entry->format != LF_LIBEXIF_FORMAT_ASCII) {
				snprintf (val, maxlen,
					"Invalid format '%s', "
					"expected '%s'.",
					lf_libexif_format_get_name (entry->format),
					lf_libexif_format_get_name (LF_LIBEXIF_FORMAT_ASCII));
				break;
			}
		}
/*		CC2 (entry->components, 24, 32, val, maxlen); Can also be 22 */
		strncpy (val, (char *)data, lf_libexif_min_size (entry->size, maxlen));
		break;

	case LF_LIBEXIF_MNOTE_CANON_TAG_IMAGE_NUMBER:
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
		if (size < 4) return NULL;
		vl = lf_libexif_get_long (data, entry->order);
		snprintf (val, maxlen, "%03" PRIu32 "-%04" PRIu32,
				(uint32_t) vl/10000,
				(uint32_t) vl%10000);
		break;

	case LF_LIBEXIF_MNOTE_CANON_TAG_SERIAL_NUMBER:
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
		if (size < 4) return NULL;
		vl = lf_libexif_get_long (data, entry->order);
		snprintf (val, maxlen, "%04X-%05d", (int)vl>>16,(int)vl&0xffff);
		break;

	case LF_LIBEXIF_MNOTE_CANON_TAG_CUSTOM_FUNCS:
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
		if (size < 2) return NULL;
		n = lf_libexif_get_short (data, entry->order) / 2;
		if (t >= n) return NULL;
		{
			if (entry->components != n) {
				snprintf (val, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) n);
				break;
			}
		}
		if (size < 2 + t*2 + 2) return NULL;
		vs = lf_libexif_get_short (data + 2 + t * 2, entry->order);
		snprintf (buf, sizeof (buf), "%" PRIu32, vs);
		strncat (val, buf, maxlen - strlen (val));
		break;

	case LF_LIBEXIF_MNOTE_CANON_TAG_COLOR_INFORMATION:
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
		if (size < 2) return NULL;
		n = lf_libexif_get_short (data, entry->order) / 2;
		if (t >= n) return NULL;
		{
			if (entry->components != n) {
				snprintf (val, maxlen,
					"Invalid number of components (%i, "
					"expected %i).", (int) entry->components, (int) n);
				break;
			}
		}
		if (size < 2 + t*2 + 2) return NULL;
		vs = lf_libexif_get_short (data + 2 + t * 2, entry->order);
		canon_search_table_value (color_information, t, vs, val, maxlen);
		break;

	default:
		switch (entry->format) {
		case LF_LIBEXIF_FORMAT_SHORT:
		  {
			size_t i, len = strlen(val);
			for(i=0; i<entry->components; i++) {
				if (size < 2)
					break;
				vs = lf_libexif_get_short (data, entry->order);
				snprintf (val+len, maxlen-len, "%" PRIu16 " ", vs);
				len = strlen(val);
				data += 2;
				size -= 2;
			}
		  }
		  break;
		case LF_LIBEXIF_FORMAT_SSHORT:
		  {
			size_t i, len = strlen(val);
			for(i=0; i<entry->components; i++) {
				if (size < 2)
					break;
				vss = lf_libexif_get_sshort (data, entry->order);
				snprintf (val+len, maxlen-len, "%" PRId16 " ", vss);
				data += 2;
				size -= 2;
			}
		  }
		  break;
		case LF_LIBEXIF_FORMAT_LONG:
		  {
			size_t i, len = strlen(val);
			for(i=0; i<entry->components; i++) {
				if (size < 4)
					break;
				vl = lf_libexif_get_long (data, entry->order);
				snprintf (val+len, maxlen-len, "%" PRIu32 " ", (uint32_t) vl);
				data += 4;
				size -= 4;
			}
		  }
		  break;
		case LF_LIBEXIF_FORMAT_SLONG:
		  {
			size_t i, len = strlen(val);
			for(i=0; i<entry->components; i++) {
				if (size < 4)
					break;
				vsl = lf_libexif_get_slong (data, entry->order);
				snprintf (val+len, maxlen-len, "%" PRId32 " ", (int32_t) vsl);
				data += 4;
				size -= 4;
			}
		  }
		  break;
		case LF_LIBEXIF_FORMAT_ASCII:
			strncpy (val, (char *)data, lf_libexif_min_size (entry->size, maxlen));
			break;
		default:
		  snprintf (val, maxlen, "%" PRIu32 " bytes unknown data",
			  entry->size);
		  break;
		}
		break;
	}
	return val;
}

// libexif/canon/exif-mnote-data-canon.c

/* exif-mnote-data-canon.c
 *
 * Copyright (c) 2002, 2003 Lutz Mueller <lutz@users.sourceforge.net>
 * Copyright (c) 2003 Matthieu Castet <mat-c@users.sourceforge.net>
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





/* Total size limit to prevent abuse by DoS */
enum
{
	LF_LIBEXIF_FAILSAFE_SIZE_MAX = 1000000
};

static void
lf_libexif_mnote_data_canon_clear (lf_libexif_mnote_data_canon *n)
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
lf_libexif_mnote_data_canon_free (lf_libexif_mnote_data *n)
{
	if (!n) return;

	lf_libexif_mnote_data_canon_clear ((lf_libexif_mnote_data_canon *) n);
}

static void
lf_libexif_mnote_data_canon_get_tags (lf_libexif_mnote_data_canon *dc, uint32_t n,
		uint32_t *m, uint32_t *s)
{
	uint32_t from = 0, to;

	if (s) *s = 0;

	if (!dc || !m) return;
	for (*m = 0; *m < dc->count; (*m)++) {
		to = from + lf_libexif_mnote_canon_entry_count_values (&dc->entries[*m]);
		if (to > n) {
			if (s) *s = n - from;
			break;
		}
		from = to;
	}
}

static char *
lf_libexif_mnote_data_canon_get_value (lf_libexif_mnote_data *note, uint32_t n, char *val, uint32_t maxlen)
{
	lf_libexif_mnote_data_canon *dc = (lf_libexif_mnote_data_canon *) note;
	uint32_t m, s;

	if (!dc) return NULL;
	lf_libexif_mnote_data_canon_get_tags (dc, n, &m, &s);
	if (m >= dc->count) return NULL;
	return lf_libexif_mnote_canon_entry_get_value (&dc->entries[m], s, val, maxlen);
}

static void
lf_libexif_mnote_data_canon_set_byte_order (lf_libexif_mnote_data *d, lf_libexif_byte_order o)
{
	lf_libexif_byte_order o_orig;
	lf_libexif_mnote_data_canon *n = (lf_libexif_mnote_data_canon *) d;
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
lf_libexif_mnote_data_canon_set_offset (lf_libexif_mnote_data *n, uint32_t o)
{
	if (n) ((lf_libexif_mnote_data_canon *) n)->offset = o;
}

static void
lf_libexif_mnote_data_canon_save (lf_libexif_mnote_data *ne, 
	uint8_t **buf, uint32_t *buf_size)
{
	lf_libexif_mnote_data_canon *n = (lf_libexif_mnote_data_canon *) ne;
	size_t i, o, s, doff;
	uint8_t *t;
	size_t ts;

	if (!n || !buf || !buf_size) return;

	/*
	 * Allocate enough memory for all entries and the number
	 * of entries.
	 */
	*buf_size = 2 + n->count * 12 + 4;
	*buf = lf_libexif_mem_alloc (ne->mem, sizeof (char) * *buf_size);
	if (!*buf) {
		return;
	}

	/* Save the number of entries */
	lf_libexif_set_short (*buf, n->order, (lf_libexif_short) n->count);
	
	/* Save each entry */
	for (i = 0; i < n->count; i++) {
		o = 2 + i * 12;
		lf_libexif_set_short (*buf + o + 0, n->order, (lf_libexif_short) n->entries[i].tag);
		lf_libexif_set_short (*buf + o + 2, n->order, (lf_libexif_short) n->entries[i].format);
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
			ts = *buf_size + s;

			/* Ensure even offsets. Set padding bytes to 0. */
			if (s & 1) ts += 1;
			t = lf_libexif_mem_realloc (ne->mem, *buf,
						 *buf_size, sizeof (char) * ts);
			if (!t) {
				return;
			}
			*buf = t;
			*buf_size = ts;
			doff = *buf_size - s;
			if (s & 1) { doff--; *(*buf + *buf_size - 1) = '\0'; }
			lf_libexif_set_long (*buf + o, n->order, n->offset + doff);
		} else
			doff = o;

		/*
		 * Write the data. Fill unneeded bytes with 0. Do not
		 * crash if data is NULL.
		 */
		if (!n->entries[i].data) memset (*buf + doff, 0, s);
		else memcpy (*buf + doff, n->entries[i].data, s);
		if (s < 4) memset (*buf + doff + s, 0, (4 - s));
	}
}

/* XXX
 * FIXME: exif_mnote_data_canon_load() may fail and there is no
 *        semantics to express that.
 *        See bug #1054323 for details, especially the comment by liblit
 *        after it has supposedly been fixed:
 *
 *        https://sourceforge.net/tracker/?func=detail&aid=1054323&group_id=12272&atid=112272
 *        Unfortunately, the "return" statements aren't commented at
 *        all, so it isn't trivial to find out what is a normal
 *        return, and what is a reaction to an error condition.
 */

static void
lf_libexif_mnote_data_canon_load (lf_libexif_mnote_data *ne,
	const uint8_t *buf, uint32_t buf_size)
{
	lf_libexif_mnote_data_canon *n = (lf_libexif_mnote_data_canon *) ne;
	lf_libexif_short c;
	size_t i, tcount, o, datao;
	int64_t failsafe_size = 0;

	if (!n) return;

	if (!buf || !buf_size) {
		return;
	}
	if ( (( (n->offset) >= (buf_size)) || ((8) > (buf_size)) || ((n->offset) > (buf_size) - (8) ))) {
		return;
	}
	datao = 6 + n->offset;

	/* Read the number of tags */
	c = lf_libexif_get_short (buf + datao, n->order);
	datao += 2;
	/* Just use an arbitrary max tag limit here to avoid needing to much memory or time. There are 24 named tags currently.
	 * current 2020 camera EOS M6 Mark 2 had 156 entries.
	 * The format allows specifying the same range of memory as often as it can, so this multiplies quickly. */
	if (c > 250) {
		return;
	}

	/* Remove any old entries */
	lf_libexif_mnote_data_canon_clear (n);

	/* Reserve enough space for all the possible MakerNote tags */
	n->entries = lf_libexif_mem_alloc (ne->mem, sizeof (lf_libexif_mnote_canon_entry) * c);
	if (!n->entries) {
		return;
	}

	/* Parse the entries */
	tcount = 0;
	for (i = c, o = datao; i; --i, o += 12) {
		size_t s;

		memset(&n->entries[tcount], 0, sizeof(lf_libexif_mnote_canon_entry));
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
		s = (uint32_t)((uint64_t)lf_libexif_format_get_size (n->entries[tcount].format) * 
								  n->entries[tcount].components);
		n->entries[tcount].size = s;
		if (!s) {
			continue;

		} else {
			size_t dataofs = o + 8;
			if (s > 4) dataofs = lf_libexif_get_long (buf + dataofs, n->order) + 6;

			if ( (( (dataofs) >= (buf_size)) || ((s) > (buf_size)) || ((dataofs) > (buf_size) - (s) ))) {
				continue;
			}

			n->entries[tcount].data = lf_libexif_mem_alloc (ne->mem, s);
			if (!n->entries[tcount].data) {
				continue;
			}
			memcpy (n->entries[tcount].data, buf + dataofs, s);
		}

		/* Track the size of decoded tag data. A malicious file could
		 * be crafted to cause extremely large values here without
		 * tripping any buffer range checks.  This is especially bad
		 * with the libexif representation of Canon MakerNotes because
		 * some arrays are turned into individual tags that the
		 * application must loop around. */
		failsafe_size += lf_libexif_mnote_canon_entry_count_values(&n->entries[tcount]);

		if (failsafe_size > LF_LIBEXIF_FAILSAFE_SIZE_MAX) {
			/* Abort if the total size of the data in the tags extraordinarily large, */
			lf_libexif_mem_free (ne->mem, n->entries[tcount].data);
			break;
		}

		/* Tag was successfully parsed */
		++tcount;
	}
	/* Store the count of successfully parsed tags */
	n->count = tcount;
}

static uint32_t
lf_libexif_mnote_data_canon_count (lf_libexif_mnote_data *n)
{
	lf_libexif_mnote_data_canon *dc = (lf_libexif_mnote_data_canon *) n;
	uint32_t i, c;

	for (i = c = 0; dc && (i < dc->count); i++)
		c += lf_libexif_mnote_canon_entry_count_values (&dc->entries[i]);
	return c;
}

static uint32_t
lf_libexif_mnote_data_canon_get_id (lf_libexif_mnote_data *d, uint32_t i)
{
	lf_libexif_mnote_data_canon *dc = (lf_libexif_mnote_data_canon *) d;
	uint32_t m;

	if (!dc) return 0;
	lf_libexif_mnote_data_canon_get_tags (dc, i, &m, NULL);
	if (m >= dc->count) return 0;
	return dc->entries[m].tag;
}

static const char *
lf_libexif_mnote_data_canon_get_name (lf_libexif_mnote_data *note, uint32_t i)
{
	lf_libexif_mnote_data_canon *dc = (lf_libexif_mnote_data_canon *) note;
	uint32_t m, s;

	if (!dc) return NULL;
	lf_libexif_mnote_data_canon_get_tags (dc, i, &m, &s);
	if (m >= dc->count) return NULL;
	return lf_libexif_mnote_canon_tag_get_name_sub (dc->entries[m].tag, s, dc->options);
}

static const char *
lf_libexif_mnote_data_canon_get_title (lf_libexif_mnote_data *note, uint32_t i)
{
	lf_libexif_mnote_data_canon *dc = (lf_libexif_mnote_data_canon *) note;
	uint32_t m, s;

	if (!dc) return NULL;
	lf_libexif_mnote_data_canon_get_tags (dc, i, &m, &s);
	if (m >= dc->count) return NULL;
	return lf_libexif_mnote_canon_tag_get_title_sub (dc->entries[m].tag, s, dc->options);
}

static const char *
lf_libexif_mnote_data_canon_get_description (lf_libexif_mnote_data *note, uint32_t i)
{
	lf_libexif_mnote_data_canon *dc = (lf_libexif_mnote_data_canon *) note;
	uint32_t m;

	if (!dc) return NULL;
	lf_libexif_mnote_data_canon_get_tags (dc, i, &m, NULL);
	if (m >= dc->count) return NULL;
	return lf_libexif_mnote_canon_tag_get_description (dc->entries[m].tag);
}

int
lf_libexif_mnote_data_canon_identify (const lf_libexif_data *ed, const lf_libexif_entry *e)
{
	char value[8];

	lf_libexif_entry *em = lf_libexif_data_get_entry (ed, LF_LIBEXIF_TAG_MAKE);
	if (!em) 
		return 0;

	(void) e;  /* unused */
	return !strcmp (lf_libexif_entry_get_value (em, value, sizeof (value)), "Canon");
}

lf_libexif_mnote_data *
lf_libexif_mnote_data_canon_new (lf_libexif_mem *mem, lf_libexif_data_option o)
{
	lf_libexif_mnote_data *d;
	lf_libexif_mnote_data_canon *dc;

	if (!mem) return NULL;

	d = lf_libexif_mem_alloc (mem, sizeof (lf_libexif_mnote_data_canon));
	if (!d)
		return NULL;

	lf_libexif_mnote_data_construct (d, mem);

	/* Set up function pointers */
	d->methods.free            = lf_libexif_mnote_data_canon_free;
	d->methods.set_byte_order  = lf_libexif_mnote_data_canon_set_byte_order;
	d->methods.set_offset      = lf_libexif_mnote_data_canon_set_offset;
	d->methods.load            = lf_libexif_mnote_data_canon_load;
	d->methods.save            = lf_libexif_mnote_data_canon_save;
	d->methods.count           = lf_libexif_mnote_data_canon_count;
	d->methods.get_id          = lf_libexif_mnote_data_canon_get_id;
	d->methods.get_name        = lf_libexif_mnote_data_canon_get_name;
	d->methods.get_title       = lf_libexif_mnote_data_canon_get_title;
	d->methods.get_description = lf_libexif_mnote_data_canon_get_description;
	d->methods.get_value       = lf_libexif_mnote_data_canon_get_value;

	dc = (lf_libexif_mnote_data_canon*)d;
	dc->options = o;
	return d;
}
