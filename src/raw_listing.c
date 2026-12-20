// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What LibRaw's parse of a raw file holds, listed by section for an inspector: identification,
// lens, shooting and exposure, temperatures, environment, GPS, colour, sizes, thumbnails and each maker's
// own. Its formats are printf's %g and %f: %g to one place is one significant digit, so a focal length of 100 mm lists
// as "1e+02 mm", and a value listed with a name for it lists without the name.

#include "raw_internal.h"

#include "scan_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct id2hr
{
	uint64_t id;
	const char* name;
} id2hr;

typedef struct num2str
{
	int32_t num_id;
	const char* str_id;
} num2str;

/* The listing being built: its rows, and the arena their strings live in. */
typedef struct listing
{
	dd_arena* arena;
	lf_rows_draft* rows;
} listing;

/* The most text a listing prints into one buffer: see printed_text. */
enum
{
	LISTING_TEXT_MAX = 512
};

static const id2hr mount_names[] = {
	{LIBRAW_MOUNT_Alpa, "Alpa"},
	{LIBRAW_MOUNT_C, "C-mount"},
	{LIBRAW_MOUNT_Canon_EF_M, "Canon EF-M"},
	{LIBRAW_MOUNT_Canon_EF_S, "Canon EF-S"},
	{LIBRAW_MOUNT_Canon_EF, "Canon EF"},
	{LIBRAW_MOUNT_Canon_RF, "Canon RF"},
	{LIBRAW_MOUNT_Contax_N, "Contax N"},
	{LIBRAW_MOUNT_Contax645, "Contax 645"},
	{LIBRAW_MOUNT_FT, "4/3"},
	{LIBRAW_MOUNT_mFT, "m4/3"},
	{LIBRAW_MOUNT_Fuji_GF, "Fuji G"},  /* Fujifilm G lenses, GFX cameras */
	{LIBRAW_MOUNT_Fuji_GX, "Fuji GX"}, /* GX680 */
	{LIBRAW_MOUNT_Fuji_X, "Fuji X"},
	{LIBRAW_MOUNT_Hasselblad_H, "Hasselblad H"}, /* Hn cameras, HC & HCD lenses */
	{LIBRAW_MOUNT_Hasselblad_V, "Hasselblad V"},
	{LIBRAW_MOUNT_Hasselblad_XCD, "Hasselblad XCD"}, /* Xn cameras, XCD lenses */
	{LIBRAW_MOUNT_Leica_M, "Leica M"},
	{LIBRAW_MOUNT_Leica_R, "Leica R"},
	{LIBRAW_MOUNT_Leica_S, "Leica S"},
	{LIBRAW_MOUNT_Leica_SL, "Leica SL"},     /* mounts on "L" throat */
	{LIBRAW_MOUNT_Leica_TL, "Leica TL"},     /* mounts on "L" throat */
	{LIBRAW_MOUNT_LPS_L, "LPS L-mount"},     /* throat, Leica / Panasonic / Sigma */
	{LIBRAW_MOUNT_Mamiya67, "Mamiya RZ/RB"}, /* Mamiya RB67, RZ67 */
	{LIBRAW_MOUNT_Mamiya645, "Mamiya 645"},
	{LIBRAW_MOUNT_Minolta_A, "Sony/Minolta A"},
	{LIBRAW_MOUNT_Nikon_CX, "Nikkor 1"},
	{LIBRAW_MOUNT_Nikon_F, "Nikkor F"},
	{LIBRAW_MOUNT_Nikon_Z, "Nikkor Z"},
	{LIBRAW_MOUNT_Pentax_645, "Pentax 645"},
	{LIBRAW_MOUNT_Pentax_K, "Pentax K"},
	{LIBRAW_MOUNT_Pentax_Q, "Pentax Q"},
	{LIBRAW_MOUNT_RicohModule, "Ricoh module"},
	{LIBRAW_MOUNT_Rollei_bayonet, "Rollei bayonet"}, /* Rollei Hy-6: Leaf AFi, Sinar Hy6- models */
	{LIBRAW_MOUNT_Samsung_NX_M, "Samsung NX-M"},
	{LIBRAW_MOUNT_Samsung_NX, "Samsung NX"},
	{LIBRAW_MOUNT_Sigma_X3F, "Sigma SA/X3F"},
	{LIBRAW_MOUNT_Sony_E, "Sony E"},
	/* generic formats: */
	{LIBRAW_MOUNT_LF, "Large format"},
	{LIBRAW_MOUNT_DigitalBack, "Digital Back"},
	{LIBRAW_MOUNT_FixedLens, "Fixed Lens"},
	{LIBRAW_MOUNT_IL_UM, "Interchangeable lens, mount unknown"},
	{LIBRAW_MOUNT_Unknown, "Undefined Mount or Fixed Lens"},
	{LIBRAW_MOUNT_TheLastOne, "The Last One"},
};

static const id2hr format_names[] = {
	{LIBRAW_FORMAT_1div2p3INCH, "1/2.3\""},
	{LIBRAW_FORMAT_1div1p7INCH, "1/1.7\""},
	{LIBRAW_FORMAT_1INCH, "1\""},
	{LIBRAW_FORMAT_FT, "4/3"},
	{LIBRAW_FORMAT_APSC, "APS-C"},          /* Canon: 22.3x14.9mm; Sony et al: 23.6-23.7x15.6mm */
	{LIBRAW_FORMAT_Leica_DMR, "Leica DMR"}, /* 26.4x 17.6mm */
	{LIBRAW_FORMAT_APSH, "APS-H"},          /* Canon: 27.9x18.6mm */
	{LIBRAW_FORMAT_FF, "FF 35mm"},
	{LIBRAW_FORMAT_CROP645, "645 crop 44x33mm"},
	{LIBRAW_FORMAT_LeicaS, "Leica S 45x30mm"},
	{LIBRAW_FORMAT_3648, "48x36mm"},
	{LIBRAW_FORMAT_645, "6x4.5"},
	{LIBRAW_FORMAT_66, "6x6"},
	{LIBRAW_FORMAT_67, "6x7"},
	{LIBRAW_FORMAT_68, "6x8"},
	{LIBRAW_FORMAT_69, "6x9"},
	{LIBRAW_FORMAT_SigmaAPSC, "Sigma APS-C"}, /* Sigma Foveon X3 orig: 20.7x13.8mm */
	{LIBRAW_FORMAT_SigmaMerrill, "Sigma Merrill"},
	{LIBRAW_FORMAT_SigmaAPSH, "Sigma APS-H"}, /* Sigma "H"26.7 x 17.9mm */
	{LIBRAW_FORMAT_MF, "Medium Format"},
	{LIBRAW_FORMAT_LF, "Large format"},
	{LIBRAW_FORMAT_Unknown, "Unknown"},
	{LIBRAW_FORMAT_TheLastOne, "The Last One"},
};

static const id2hr nikon_crops[] = {
	{0, "Uncropped"},     {1, "1.3x"},        {2, "DX"},       {3, "5:4"},         {4, "3:2"},
	{6, "16:9"},          {8, "2.7x"},        {9, "DX Movie"}, {10, "1.3x Movie"}, {11, "FX Uncropped"},
	{12, "DX Uncropped"}, {15, "1.5x Movie"}, {17, "1:1"},
};

static const id2hr fuji_crops[] = {
	{0, "Uncropped"},
	{1, "GFX FF"},
	{2, "Sports Finder Mode"},
	{4, "Electronic Shutter 1.25x Crop"},
};

static const id2hr fuji_drive_modes[] = {
	{0, "Single Frame"},
	{1, "Continuous Low"},
	{2, "Continuous High"},
};

static const id2hr canon_record_modes[] = {
	/* clang-format off */
	{LIBRAW_Canon_RecordMode_JPEG, "JPEG"},
	{LIBRAW_Canon_RecordMode_CRW_THM, "CRW+THM"},
	{LIBRAW_Canon_RecordMode_AVI_THM, "AVI+THM"},
	{LIBRAW_Canon_RecordMode_TIF, "TIF"},
	{LIBRAW_Canon_RecordMode_TIF_JPEG, "TIF+JPEG"},
	{LIBRAW_Canon_RecordMode_CR2, "CR2"},
	{LIBRAW_Canon_RecordMode_CR2_JPEG, "CR2+JPEG"},
	{LIBRAW_Canon_RecordMode_UNKNOWN, "Unknown"},
	{LIBRAW_Canon_RecordMode_MOV, "MOV"},
	{LIBRAW_Canon_RecordMode_MP4, "MP4"},
	{LIBRAW_Canon_RecordMode_CRM, "CRM"},
	{LIBRAW_Canon_RecordMode_CR3, "CR3"},
	{LIBRAW_Canon_RecordMode_CR3_JPEG, "CR3+JPEG"},
	{LIBRAW_Canon_RecordMode_HEIF, "HEIF"},
	{LIBRAW_Canon_RecordMode_CR3_HEIF, "CR3+HEIF"},
	/* clang-format on */
};

static const num2str colour_space_names[] = {
	{LIBRAW_COLORSPACE_NotFound, "Not Found"},
	{LIBRAW_COLORSPACE_sRGB, "sRGB"},
	{LIBRAW_COLORSPACE_AdobeRGB, "Adobe RGB"},
	{LIBRAW_COLORSPACE_WideGamutRGB, "Wide Gamut RGB"},
	{LIBRAW_COLORSPACE_ProPhotoRGB, "ProPhoto RGB"},
	{LIBRAW_COLORSPACE_ICC, "ICC profile (embedded)"},
	{LIBRAW_COLORSPACE_Uncalibrated, "Uncalibrated"},
	{LIBRAW_COLORSPACE_CameraLinearUniWB, "Camera Linear, no WB"},
	{LIBRAW_COLORSPACE_CameraLinear, "Camera Linear"},
	{LIBRAW_COLORSPACE_CameraGammaUniWB, "Camera non-Linear, no WB"},
	{LIBRAW_COLORSPACE_CameraGamma, "Camera non-Linear"},
	{LIBRAW_COLORSPACE_MonochromeLinear, "Monochrome Linear"},
	{LIBRAW_COLORSPACE_MonochromeGamma, "Monochrome non-Linear"},
	{LIBRAW_COLORSPACE_Unknown, "Unknown"},
};

/* ---- Text
   ---------------------------------------------------------------------------------------------------------- */

/* The bytes at p, up to the first zero within cap, copied into the arena with a zero after them: text for the listing,
   which a printf conversion may also read. Empty when the arena refuses. */
static dd_string arena_text(listing* l, const char* p, size_t n)
{
	dd_slice_u8 out = dd_arena_bytes(l->arena, n + 1);
	dd_string text = lf_string_make((const uint8_t*)"", 0);

	if (out.p == NULL)
	{
		return text;
	}
	memcpy(out.p, p, n);
	out.p[n] = 0;
	text = lf_string_make(out.p, n);
	return text;
}

/* A fixed-size character array as text: its length is the first zero within the array. */
static dd_string array_text(listing* l, const char* p, size_t cap)
{
	const char* zero = memchr(p, 0, cap);
	return arena_text(l, p, zero != NULL ? (size_t)(zero - p) : cap);
}

/* A NUL-terminated copy of a fixed-size character array, for a printf conversion. */
static const char* array_cstr(listing* l, const char* p, size_t cap)
{
	return (const char*)array_text(l, p, cap).p;
}

static const char* cstr(dd_string s)
{
	return (const char*)s.p;
}

/* The text a snprintf into a listing buffer wrote, copied into the arena. n is snprintf's count. Every text the listing
   prints is under LISTING_TEXT_MAX bytes: a number under 24, a LibRaw name under its array's 64 or 128, a real number
   under 320, and a line of at most four of these. A longer text would be cut, so that stops the process as a broken
   bound rather than list a cut text. */
static dd_string printed_text(listing* l, const char* buf, int n)
{
	if (n < 0)
	{
		return lf_string_make((const uint8_t*)"", 0);
	}
	LF_CHECK((size_t)n < LISTING_TEXT_MAX);
	return arena_text(l, buf, (size_t)n);
}

/* A real number under the conversion, %g or %f, to prec places, in width columns, zero-filled when zero is set.
   Infinities and NaNs read "inf" and "nan" with their sign, padded with spaces even when zero is set. */
static dd_string real_text(listing* l, char conversion, uint32_t width, bool zero, uint32_t prec, double value)
{
	char buffer[512];
	/* As printf takes a width and a precision; each is a few columns. */
	const int pad = (int)width;
	const int places = (int)prec;
	int n;

	if (isnan(value) || isinf(value))
	{
		const char* word = isinf(value) ? (value < 0 ? "-inf" : "inf") : (signbit(value) ? "-nan" : "nan");
		n = snprintf(buffer, sizeof buffer, "%*s", pad, word);
		return printed_text(l, buffer, n);
	}

	/* Each conversion's format is a literal, the width and precision given as arguments: a width of 0 pads nothing. */
	if (conversion == 'g')
	{
		n = zero ? snprintf(buffer, sizeof buffer, "%0*.*g", pad, places, value)
		         : snprintf(buffer, sizeof buffer, "%*.*g", pad, places, value);
	}
	else
	{
		n = zero ? snprintf(buffer, sizeof buffer, "%0*.*f", pad, places, value)
		         : snprintf(buffer, sizeof buffer, "%*.*f", pad, places, value);
	}
	return n < 0 ? lf_string_make((const uint8_t*)"", 0) : printed_text(l, buffer, n);
}

/* A float as a whole number, cut toward zero as a cast cuts one, held to an int32_t's range; 0 for NaN. */
static int32_t whole_number(float value)
{
	if (isnan(value))
	{
		return 0;
	}
	if (value >= 2147483647.0f)
	{
		return INT32_MAX;
	}
	if (value <= -2147483648.0f)
	{
		return INT32_MIN;
	}
	return (int32_t)value;
}

/* ---- Rows
   ---------------------------------------------------------------------------------------------------------- */

/* A leaf row, listed when it has a name and a value. */
static void add_metadata(listing* l, dd_string name, dd_string value)
{
	if (name.len != 0 && value.len != 0)
	{
		lf_row_draft* row = lf_rows_add(l->arena, l->rows, name, value);
		if (row != NULL)
		{
			row->depth = 1;
		}
	}
}

/* A leaf row whose value is quoted when it holds a colon, a space, a tab or a quote. The row shows the value alone: the
   name a second value would give it is left out, as the recorded listings have it. */
static void add_metadata_quoted(listing* l, dd_string name, dd_string value)
{
	dd_string quoted = value;

	if (value.len != 0)
	{
		const char* text = cstr(value);
		const bool has_space_or_colon = strpbrk(text, ": \t'\"") != NULL;
		if (has_space_or_colon)
		{
			char buf[LISTING_TEXT_MAX];
			if (strchr(text, '"') == NULL)
			{
				quoted = printed_text(l, buf, snprintf(buf, sizeof buf, "\"%s\"", text));
			}
			else if (strchr(text, '\'') == NULL)
			{
				quoted = printed_text(l, buf, snprintf(buf, sizeof buf, "'%s'", text));
			}
		}
	}

	add_metadata(l, name, quoted);
}

/* A section heading, a container row, whose id is raw.<name>. */
static void add_section(listing* l, dd_string name)
{
	dd_slice_u8 id = dd_arena_bytes(l->arena, name.len + 5);
	if (id.p == NULL)
	{
		return;
	}
	memcpy(id.p, "raw.", 4);
	memcpy(id.p + 4, name.p, name.len);
	id.p[name.len + 4] = 0;
	lf_rows_add_section(l->arena, l->rows, name, lf_string_make(id.p, name.len + 4), false);
}

/* The table's name for an id, or null. */
static const id2hr* lookup_id2hr(const uint64_t id, const id2hr* table, const size_t entries)
{
	size_t k;
	for (k = 0; k < entries; k++)
	{
		if (id == table[k].id)
		{
			return &table[k];
		}
	}
	return NULL;
}

static void add_id2hr_metadata(listing* l, dd_string name, const uint64_t id, const id2hr* table, const size_t entries)
{
	const id2hr* entry = lookup_id2hr(id, table, entries);
	char buf[LISTING_TEXT_MAX];
	if (entry != NULL)
	{
		add_metadata(l, name, dd_string_cstr(entry->name));
	}
	else
	{
		add_metadata(l, name, printed_text(l, buf, snprintf(buf, sizeof buf, "%" PRIu64, id)));
	}
}

static dd_string find_name_by_num(const num2str* table, const size_t entries, const int32_t id)
{
	size_t i;
	for (i = 0; i < entries; i++)
	{
		if (table[i].num_id == id)
		{
			return dd_string_cstr(table[i].str_id);
		}
	}
	return lf_string_make((const uint8_t*)"", 0);
}

/* The leaf sections that gathered nothing are removed rather than shown as empty headings; the survivors report how
   much they hold. */
static bool is_empty_text(const char* text)
{
	return text == NULL || text[0] == 0;
}

/* Whitespace and NUL trimmed from both ends. */
static dd_string trim_text(listing* l, const char* text, size_t cap)
{
	const char* zero = memchr(text, 0, cap);
	const size_t n = zero != NULL ? (size_t)(zero - text) : cap;
	size_t start = 0;
	size_t end = n;
	const char* whitespace = " \n\r\t\f\v";

	while (start < end && (strchr(whitespace, text[start]) != NULL || text[start] == 0))
	{
		++start;
	}
	while (end > start && (strchr(whitespace, text[end - 1]) != NULL || text[end - 1] == 0))
	{
		--end;
	}
	return arena_text(l, text + start, end - start);
}

/* Whether the texts agree, ASCII letters of either case alike, to their first count characters or to where both end. */
static bool same_ascii_ignoring_case(const char* const a, const char* const b, const size_t count)
{
	size_t i;
	for (i = 0; i < count; ++i)
	{
		const uint8_t ca = (uint8_t)(a[i] >= 'A' && a[i] <= 'Z' ? a[i] - 'A' + 'a' : a[i]);
		const uint8_t cb = (uint8_t)(b[i] >= 'A' && b[i] <= 'Z' ? b[i] - 'A' + 'a' : b[i]);
		if (ca != cb)
		{
			return false;
		}
		if (ca == 0)
		{
			return true;
		}
	}

	return true;
}

/* The colour filter array LibRaw inferred, spelled from the 2x2 repeat of the filters mask. */
static dd_string cfa_pattern(listing* l, const libraw_iparams_t* P1)
{
	dd_string empty = lf_string_make((const uint8_t*)"", 0);
	char pattern[5];
	uint32_t row;
	uint32_t col;
	size_t n = 0;

	if (P1->filters == 0)
	{
		return empty;
	}
	if (P1->filters == 9)
	{
		return dd_string_cstr("X-Trans (6x6)");
	}
	if (P1->filters == 1)
	{
		return dd_string_cstr("monochrome or variable");
	}

	for (row = 0; row < 2; ++row)
	{
		for (col = 0; col < 2; ++col)
		{
			pattern[n++] = P1->cdesc[(P1->filters >> (((row << 1 & 14) + (col & 1)) << 1)) & 3];
		}
	}

	pattern[n] = 0;
	return arena_text(l, pattern, n);
}

static void list_camera_maker(const libraw_data_t* data, dd_string* maker)
{
	const char* name = lf_raw_camera_maker(data->idata.maker_index);
	*maker = name != NULL ? dd_string_cstr(name) : lf_string_make((const uint8_t*)"", 0);
}

/* ---- The listing
   --------------------------------------------------------------------------------------------------- */

void lf_raw_list(dd_arena* arena, const libraw_data_t* data, lf_rows_draft* rows)
{
	listing l;
	const libraw_iparams_t* P1 = &data->idata;
	const libraw_imgother_t* P2 = &data->other;
	const libraw_metadata_common_t* P3 = &data->makernotes.common;
	const libraw_makernotes_lens_t* mnLens = &data->lens.makernotes;
	const libraw_lensinfo_t* exifLens = &data->lens;
	const libraw_shootinginfo_t* ShootingInfo = &data->shootinginfo;
	const libraw_image_sizes_t* S = &data->sizes;
	const libraw_colordata_t* C = &data->color;
	const libraw_thumbnail_t* T = &data->thumbnail;
	const libraw_canon_makernotes_t* Canon = &data->makernotes.canon;
	const libraw_hasselblad_makernotes_t* Hasselblad = &data->makernotes.hasselblad;
	const libraw_fuji_info_t* Fuji = &data->makernotes.fuji;
	const libraw_nikon_makernotes_t* Nikon = &data->makernotes.nikon;
	const libraw_sony_info_t* Sony = &data->makernotes.sony;
	dd_string cam_maker;
	dd_string color_space_name;
	dd_string cfa;
	int32_t i;
	char buf[LISTING_TEXT_MAX];
	l.arena = arena;
	l.rows = rows;

	list_camera_maker(data, &cam_maker);
	color_space_name = find_name_by_num(colour_space_names, sizeof colour_space_names / sizeof colour_space_names[0],
	                                    (int32_t)P3->ColorSpace);

	add_section(&l, dd_string_cstr("Identification"));

	if (!is_empty_text(C->OriginalRawFileName))
	{
		add_metadata(&l, dd_string_cstr("OriginalRawFileName"),
		             array_text(&l, C->OriginalRawFileName, sizeof C->OriginalRawFileName));
	}

	add_metadata(&l, dd_string_cstr("Timestamp"),
	             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRId64, (int64_t)P2->timestamp)));
	add_metadata(&l, dd_string_cstr("Camera"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%s %s ID: 0x%" PRIx64,
	                                   array_cstr(&l, P1->make, sizeof P1->make),
	                                   array_cstr(&l, P1->model, sizeof P1->model), (uint64_t)mnLens->CamID)));
	add_metadata(&l, dd_string_cstr("Normalized Make/Model"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%s/%s",
	                                   array_cstr(&l, P1->normalized_make, sizeof P1->normalized_make),
	                                   array_cstr(&l, P1->normalized_model, sizeof P1->normalized_model))));
	add_metadata(&l, dd_string_cstr("CamMaker ID"),
	             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)P1->maker_index)));

	if (cam_maker.len != 0)
	{
		add_metadata(&l, dd_string_cstr("CameraMaker"), cam_maker);
	}

	if (!is_empty_text(C->UniqueCameraModel))
	{
		add_metadata(&l, dd_string_cstr("UniqueCameraModel"),
		             array_text(&l, C->UniqueCameraModel, sizeof C->UniqueCameraModel));
	}
	if (!is_empty_text(C->LocalizedCameraModel))
	{
		add_metadata(&l, dd_string_cstr("LocalizedCameraModel"),
		             array_text(&l, C->LocalizedCameraModel, sizeof C->LocalizedCameraModel));
	}
	if (!is_empty_text(C->ImageUniqueID))
	{
		add_metadata(&l, dd_string_cstr("ImageUniqueID"), array_text(&l, C->ImageUniqueID, sizeof C->ImageUniqueID));
	}
	if (!is_empty_text(C->RawDataUniqueID))
	{
		add_metadata(&l, dd_string_cstr("RawDataUniqueID"),
		             array_text(&l, C->RawDataUniqueID, sizeof C->RawDataUniqueID));
	}

	if (!is_empty_text(ShootingInfo->BodySerial) && strcmp(ShootingInfo->BodySerial, "0") != 0)
	{
		add_metadata(&l, dd_string_cstr("Body#"),
		             trim_text(&l, ShootingInfo->BodySerial, sizeof ShootingInfo->BodySerial));
	}
	else if (C->model2[0] != '\0' && same_ascii_ignoring_case(P1->normalized_make, "Kodak", 5))
	{
		add_metadata(&l, dd_string_cstr("Body#"), trim_text(&l, C->model2, sizeof C->model2));
	}
	if (!is_empty_text(ShootingInfo->InternalBodySerial))
	{
		add_metadata(&l, dd_string_cstr("BodyAssy#"),
		             trim_text(&l, ShootingInfo->InternalBodySerial, sizeof ShootingInfo->InternalBodySerial));
	}
	if (!is_empty_text(exifLens->LensSerial))
	{
		add_metadata(&l, dd_string_cstr("Lens#"), trim_text(&l, exifLens->LensSerial, sizeof exifLens->LensSerial));
	}
	if (!is_empty_text(exifLens->InternalLensSerial))
	{
		add_metadata(&l, dd_string_cstr("LensAssy#"),
		             trim_text(&l, exifLens->InternalLensSerial, sizeof exifLens->InternalLensSerial));
	}
	if (!is_empty_text(P2->artist))
	{
		add_metadata(&l, dd_string_cstr("Owner"), trim_text(&l, P2->artist, sizeof P2->artist));
	}
	if (!is_empty_text(P1->software))
	{
		add_metadata(&l, dd_string_cstr("Software"), trim_text(&l, P1->software, sizeof P1->software));
	}
	if (!is_empty_text(P3->firmware))
	{
		add_metadata(&l, dd_string_cstr("Firmware"), trim_text(&l, P3->firmware, sizeof P3->firmware));
	}
	if (P2->shot_order != 0)
	{
		add_metadata(&l, dd_string_cstr("Shot order"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)P2->shot_order)));
	}
	if (P1->is_foveon != 0)
	{
		add_metadata(&l, dd_string_cstr("Foveon sensor"), dd_string_cstr("yes"));
	}

	if (P1->dng_version != 0)
	{
		dd_string version = lf_string_make((const uint8_t*)"", 0);
		for (i = 24; i >= 0; i -= 8)
		{
			const char separator = i != 0 ? '.' : ' ';
			version = printed_text(&l, buf,
			                       snprintf(buf, sizeof buf, "%s%" PRIu32 "%c", cstr(version),
			                                (uint32_t)((P1->dng_version >> i) & 255), separator));
		}

		add_metadata(&l, dd_string_cstr("DNG Version"), version);
	}

	add_section(&l, dd_string_cstr("Lens (Exif)"));
	add_metadata(&l, dd_string_cstr("MinFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%s mm",
	                                   cstr(real_text(&l, 'g', 0, false, 1, exifLens->MinFocal)))));
	add_metadata(&l, dd_string_cstr("MaxFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%s mm",
	                                   cstr(real_text(&l, 'g', 0, false, 1, exifLens->MaxFocal)))));
	add_metadata(&l, dd_string_cstr("MaxAp @MinFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "f/%s",
	                                   cstr(real_text(&l, 'g', 0, false, 1, exifLens->MaxAp4MinFocal)))));
	add_metadata(&l, dd_string_cstr("MaxAp @MaxFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "f/%s",
	                                   cstr(real_text(&l, 'g', 0, false, 1, exifLens->MaxAp4MaxFocal)))));
	add_metadata(&l, dd_string_cstr("CurFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%s mm",
	                                   cstr(real_text(&l, 'g', 0, false, 1, P2->focal_len)))));
	add_metadata(&l, dd_string_cstr("MaxAperture @CurFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "f/%s",
	                                   cstr(real_text(&l, 'g', 0, false, 1, exifLens->EXIF_MaxAp)))));
	add_metadata(&l, dd_string_cstr("FocalLengthIn35mmFormat"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%" PRIu32 " mm",
	                                   (uint32_t)exifLens->FocalLengthIn35mmFormat)));
	add_metadata(&l, dd_string_cstr("LensMake"), array_text(&l, exifLens->LensMake, sizeof exifLens->LensMake));
	add_metadata(&l, dd_string_cstr("Lens"), array_text(&l, exifLens->Lens, sizeof exifLens->Lens));

	add_section(&l, dd_string_cstr("Shooting"));
	add_metadata(&l, dd_string_cstr("DriveMode"),
	             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRId64, (int64_t)ShootingInfo->DriveMode)));
	add_metadata(&l, dd_string_cstr("FocusMode"),
	             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRId64, (int64_t)ShootingInfo->FocusMode)));
	add_metadata(&l, dd_string_cstr("MeteringMode"),
	             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRId64, (int64_t)ShootingInfo->MeteringMode)));
	add_metadata(&l, dd_string_cstr("AFPoint"),
	             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRId64, (int64_t)ShootingInfo->AFPoint)));
	add_metadata(&l, dd_string_cstr("ExposureMode"),
	             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRId64, (int64_t)ShootingInfo->ExposureMode)));
	add_metadata(&l, dd_string_cstr("ExposureProgram"),
	             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRId64, (int64_t)ShootingInfo->ExposureProgram)));
	add_metadata(&l, dd_string_cstr("ImageStabilization"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%" PRId64, (int64_t)ShootingInfo->ImageStabilization)));

	add_section(&l, dd_string_cstr("Lens (makernotes)"));

	if (!is_empty_text(mnLens->body))
	{
		add_metadata(&l, dd_string_cstr("Host Body"), array_text(&l, mnLens->body, sizeof mnLens->body));
	}

	if (!is_empty_text(Hasselblad->CaptureSequenceInitiator))
	{
		add_metadata(&l, dd_string_cstr("Initiator"),
		             array_text(&l, Hasselblad->CaptureSequenceInitiator, sizeof Hasselblad->CaptureSequenceInitiator));
	}
	if (!is_empty_text(Hasselblad->SensorUnitConnector))
	{
		add_metadata(&l, dd_string_cstr("SU Connector"),
		             array_text(&l, Hasselblad->SensorUnitConnector, sizeof Hasselblad->SensorUnitConnector));
	}

	add_id2hr_metadata(&l, dd_string_cstr("CameraFormat"), mnLens->CameraFormat, format_names,
	                   sizeof format_names / sizeof format_names[0]);

	if (same_ascii_ignoring_case(P1->make, "Nikon", 5) && Nikon->SensorHighSpeedCrop.cwidth != 0)
	{
		const id2hr* crop = lookup_id2hr(Nikon->HighSpeedCropFormat, nikon_crops,
		                                 sizeof nikon_crops / sizeof nikon_crops[0]);

		if (crop != NULL)
		{
			add_metadata(&l, dd_string_cstr("Nikon crop"),
			             printed_text(&l, buf,
			                          snprintf(buf, sizeof buf, "%" PRIu64 ": %s", (uint64_t)Nikon->HighSpeedCropFormat,
			                                   crop->name)));
		}
		else
		{
			add_metadata(&l, dd_string_cstr("Nikon crop"),
			             printed_text(&l, buf,
			                          snprintf(buf, sizeof buf, "%" PRIu64, (uint64_t)Nikon->HighSpeedCropFormat)));
		}

		add_metadata(&l, dd_string_cstr("Sensor used area"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf,
		                                   "%" PRId64 " x %" PRId64 "; crop from: %" PRId64 " x %" PRId64
		                                   " at top left pixel: (%" PRId64 ", %" PRId64 ")",
		                                   (int64_t)Nikon->SensorWidth, (int64_t)Nikon->SensorHeight,
		                                   (int64_t)Nikon->SensorHighSpeedCrop.cwidth,
		                                   (int64_t)Nikon->SensorHighSpeedCrop.cheight,
		                                   (int64_t)Nikon->SensorHighSpeedCrop.cleft,
		                                   (int64_t)Nikon->SensorHighSpeedCrop.ctop)));
	}

	add_id2hr_metadata(&l, dd_string_cstr("CameraMount"), mnLens->CameraMount, mount_names,
	                   sizeof mount_names / sizeof mount_names[0]);

	if (mnLens->LensID != 0xffffffff)
	{
		add_metadata(&l, dd_string_cstr("LensID"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%" PRIu64 " 0x%" PRIx64, (uint64_t)mnLens->LensID,
		                                   (uint64_t)mnLens->LensID)));
	}

	if (!is_empty_text(mnLens->Lens))
	{
		add_metadata(&l, dd_string_cstr("Lens"), array_text(&l, mnLens->Lens, sizeof mnLens->Lens));
	}

	add_id2hr_metadata(&l, dd_string_cstr("LensFormat"), mnLens->LensFormat, format_names,
	                   sizeof format_names / sizeof format_names[0]);

	add_id2hr_metadata(&l, dd_string_cstr("LensMount"), mnLens->LensMount, mount_names,
	                   sizeof mount_names / sizeof mount_names[0]);

	switch (mnLens->FocalType)
	{
	case LIBRAW_FT_UNDEFINED: add_metadata(&l, dd_string_cstr("FocalType"), dd_string_cstr("Undefined")); break;
	case LIBRAW_FT_PRIME_LENS: add_metadata(&l, dd_string_cstr("FocalType"), dd_string_cstr("Prime lens")); break;
	case LIBRAW_FT_ZOOM_LENS: add_metadata(&l, dd_string_cstr("FocalType"), dd_string_cstr("Zoom lens")); break;
	default:
		add_metadata(&l, dd_string_cstr("FocalType"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRId32, (int32_t)mnLens->FocalType)));
		break;
	}

	add_metadata(&l, dd_string_cstr("LensFeatures_pre"),
	             array_text(&l, mnLens->LensFeatures_pre, sizeof mnLens->LensFeatures_pre));
	add_metadata(&l, dd_string_cstr("LensFeatures_suf"),
	             array_text(&l, mnLens->LensFeatures_suf, sizeof mnLens->LensFeatures_suf));
	add_metadata(&l, dd_string_cstr("MinFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%s mm",
	                                   cstr(real_text(&l, 'g', 0, false, 1, mnLens->MinFocal)))));
	add_metadata(&l, dd_string_cstr("MaxFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%s mm",
	                                   cstr(real_text(&l, 'g', 0, false, 1, mnLens->MaxFocal)))));
	add_metadata(&l, dd_string_cstr("MaxAp @MinFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "f/%s",
	                                   cstr(real_text(&l, 'g', 0, false, 1, mnLens->MaxAp4MinFocal)))));
	add_metadata(&l, dd_string_cstr("MaxAp @MaxFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "f/%s",
	                                   cstr(real_text(&l, 'g', 0, false, 1, mnLens->MaxAp4MaxFocal)))));
	add_metadata(&l, dd_string_cstr("MinAp @MinFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "f/%s",
	                                   cstr(real_text(&l, 'g', 0, false, 1, mnLens->MinAp4MinFocal)))));
	add_metadata(&l, dd_string_cstr("MinAp @MaxFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "f/%s",
	                                   cstr(real_text(&l, 'g', 0, false, 1, mnLens->MinAp4MaxFocal)))));
	add_metadata(&l, dd_string_cstr("MaxAp"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "f/%s", cstr(real_text(&l, 'g', 0, false, 1, mnLens->MaxAp)))));
	add_metadata(&l, dd_string_cstr("MinAp"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "f/%s", cstr(real_text(&l, 'g', 0, false, 1, mnLens->MinAp)))));
	add_metadata(&l, dd_string_cstr("CurFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%s mm",
	                                   cstr(real_text(&l, 'g', 0, false, 1, mnLens->CurFocal)))));
	add_metadata(&l, dd_string_cstr("CurAp"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "f/%s", cstr(real_text(&l, 'g', 0, false, 1, mnLens->CurAp)))));
	add_metadata(&l, dd_string_cstr("MaxAp @CurFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "f/%s",
	                                   cstr(real_text(&l, 'g', 0, false, 1, mnLens->MaxAp4CurFocal)))));
	add_metadata(&l, dd_string_cstr("MinAp @CurFocal"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "f/%s",
	                                   cstr(real_text(&l, 'g', 0, false, 1, mnLens->MinAp4CurFocal)))));

	if (exifLens->makernotes.FocalLengthIn35mmFormat > 1.0f)
	{
		add_metadata(&l, dd_string_cstr("FocalLengthIn35mmFormat"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s mm",
		                                   cstr(real_text(&l, 'g', 0, false, 1,
		                                                  exifLens->makernotes.FocalLengthIn35mmFormat)))));
	}

	if (exifLens->nikon.EffectiveMaxAp > 0.1f)
	{
		add_metadata(&l, dd_string_cstr("EffectiveMaxAp"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "f/%s",
		                                   cstr(real_text(&l, 'g', 0, false, 1, exifLens->nikon.EffectiveMaxAp)))));
	}

	if (exifLens->makernotes.LensFStops > 0.1f)
	{
		add_metadata(&l, dd_string_cstr("LensFStops @CurFocal"),
		             real_text(&l, 'g', 0, false, 2, exifLens->makernotes.LensFStops));
	}

	add_metadata(&l, dd_string_cstr("TeleconverterID"),
	             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRIu64, (uint64_t)mnLens->TeleconverterID)));
	add_metadata(&l, dd_string_cstr("Teleconverter"),
	             array_text(&l, mnLens->Teleconverter, sizeof mnLens->Teleconverter));
	add_metadata(&l, dd_string_cstr("AdapterID"),
	             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRIu64, (uint64_t)mnLens->AdapterID)));
	add_metadata(&l, dd_string_cstr("Adapter"), array_text(&l, mnLens->Adapter, sizeof mnLens->Adapter));
	add_metadata(&l, dd_string_cstr("AttachmentID"),
	             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRIu64, (uint64_t)mnLens->AttachmentID)));
	add_metadata(&l, dd_string_cstr("Attachment"), array_text(&l, mnLens->Attachment, sizeof mnLens->Attachment));

	if (mnLens->MinFocusDistance > 0.f)
	{
		add_metadata(&l, dd_string_cstr("MinFocusDistance"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s m",
		                                   cstr(real_text(&l, 'g', 0, false, 2, mnLens->MinFocusDistance)))));
	}
	if (mnLens->FocusRangeIndex > 0.f)
	{
		add_metadata(&l, dd_string_cstr("FocusRangeIndex"), real_text(&l, 'g', 0, false, 2, mnLens->FocusRangeIndex));
	}
	if (mnLens->FocalUnits != 0)
	{
		add_metadata(&l, dd_string_cstr("FocalUnits"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%" PRIu32 " per mm", (uint32_t)mnLens->FocalUnits)));
	}

	add_section(&l, dd_string_cstr("Exposure"));
	add_metadata(&l, dd_string_cstr("ISO speed"),
	             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRId32, whole_number(P2->iso_speed))));
	if (P3->real_ISO > 0.1f)
	{
		add_metadata(&l, dd_string_cstr("real ISO speed"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRId32, whole_number(P3->real_ISO))));
	}

	if (P2->shutter > 0 && P2->shutter < 1)
	{
		add_metadata(&l, dd_string_cstr("Shutter"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "1/%s",
		                                   cstr(real_text(&l, 'g', 0, false, 1, 1.0f / P2->shutter)))));
	}
	else if (P2->shutter >= 1)
	{
		add_metadata(&l, dd_string_cstr("Shutter"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s sec",
		                                   cstr(real_text(&l, 'g', 0, false, 1, P2->shutter)))));
	}
	else
	{
		/* negative*/ add_metadata(&l, dd_string_cstr("Shutter"), dd_string_cstr("negative value"));
	}

	add_metadata(&l, dd_string_cstr("Aperture"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "f/%s", cstr(real_text(&l, 'g', 0, false, 1, P2->aperture)))));
	add_metadata(&l, dd_string_cstr("Focal length"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%s mm",
	                                   cstr(real_text(&l, 'g', 0, false, 1, P2->focal_len)))));

	if (P3->exifExposureIndex > 0.f)
	{
		add_metadata(&l, dd_string_cstr("Exposure index"), real_text(&l, 'g', 0, false, 1, P3->exifExposureIndex));
	}
	if (P3->ExposureCalibrationShift != 0.f)
	{
		add_metadata(&l, dd_string_cstr("Exposure calibration shift"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s EV",
		                                   cstr(real_text(&l, 'g', 0, false, 3, P3->ExposureCalibrationShift)))));
	}
	if (P3->FlashEC != 0.f)
	{
		add_metadata(&l, dd_string_cstr("Flash exposure compensation"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s EV",
		                                   cstr(real_text(&l, 'g', 0, false, 2, P3->FlashEC)))));
	}
	if (C->flash_used != 0.f)
	{
		add_metadata(&l, dd_string_cstr("Flash used"), real_text(&l, 'g', 0, false, 3, C->flash_used));
	}
	if (C->canon_ev != 0.f)
	{
		add_metadata(&l, dd_string_cstr("Canon EV"), real_text(&l, 'g', 0, false, 3, C->canon_ev));
	}
	if (P3->afcount > 0)
	{
		add_metadata(&l, dd_string_cstr("Autofocus records"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%d", P3->afcount)));
	}

	add_section(&l, dd_string_cstr("Temperature"));

	if (P3->exifAmbientTemperature > -273.15f)
	{
		add_metadata(&l, dd_string_cstr("Ambient temperature (exif data)"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf,
		                                   "%s\xC2\xB0"
		                                   "C",
		                                   cstr(real_text(&l, 'f', 0, false, 2, P3->exifAmbientTemperature)))));
	}
	if (P3->CameraTemperature > -273.15f)
	{
		add_metadata(&l, dd_string_cstr("Camera temperature"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf,
		                                   "%s\xC2\xB0"
		                                   "C",
		                                   cstr(real_text(&l, 'f', 0, false, 2, P3->CameraTemperature)))));
	}
	if (P3->SensorTemperature > -273.15f)
	{
		add_metadata(&l, dd_string_cstr("Sensor temperature"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf,
		                                   "%s\xC2\xB0"
		                                   "C",
		                                   cstr(real_text(&l, 'f', 0, false, 2, P3->SensorTemperature)))));
	}
	if (P3->SensorTemperature2 > -273.15f)
	{
		add_metadata(&l, dd_string_cstr("Sensor temperature2"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf,
		                                   "%s\xC2\xB0"
		                                   "C",
		                                   cstr(real_text(&l, 'f', 0, false, 2, P3->SensorTemperature2)))));
	}
	if (P3->LensTemperature > -273.15f)
	{
		add_metadata(&l, dd_string_cstr("Lens temperature"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf,
		                                   "%s\xC2\xB0"
		                                   "C",
		                                   cstr(real_text(&l, 'f', 0, false, 2, P3->LensTemperature)))));
	}
	if (P3->AmbientTemperature > -273.15f)
	{
		add_metadata(&l, dd_string_cstr("Ambient temperature"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf,
		                                   "%s\xC2\xB0"
		                                   "C",
		                                   cstr(real_text(&l, 'f', 0, false, 2, P3->AmbientTemperature)))));
	}
	if (P3->BatteryTemperature > -273.15f)
	{
		add_metadata(&l, dd_string_cstr("Battery temperature"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf,
		                                   "%s\xC2\xB0"
		                                   "C",
		                                   cstr(real_text(&l, 'f', 0, false, 2, P3->BatteryTemperature)))));
	}
	if (P3->FlashGN > 1.0f)
	{
		add_metadata(&l, dd_string_cstr("Flash Guide Number"), real_text(&l, 'f', 0, false, 2, P3->FlashGN));
	}

	add_section(&l, dd_string_cstr("Environment"));

	if (P3->exifHumidity > 0.f)
	{
		add_metadata(&l, dd_string_cstr("Humidity"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s %%",
		                                   cstr(real_text(&l, 'f', 0, false, 1, P3->exifHumidity)))));
	}
	if (P3->exifPressure > 0.f)
	{
		add_metadata(&l, dd_string_cstr("Pressure"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s hPa",
		                                   cstr(real_text(&l, 'f', 0, false, 1, P3->exifPressure)))));
	}
	if (P3->exifWaterDepth != 0.f)
	{
		add_metadata(&l, dd_string_cstr("Water depth"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s m",
		                                   cstr(real_text(&l, 'f', 0, false, 2, P3->exifWaterDepth)))));
	}
	if (P3->exifAcceleration != 0.f)
	{
		add_metadata(&l, dd_string_cstr("Acceleration"), real_text(&l, 'f', 0, false, 3, P3->exifAcceleration));
	}
	if (P3->exifCameraElevationAngle != 0.f)
	{
		add_metadata(&l, dd_string_cstr("Camera elevation angle"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s\xC2\xB0",
		                                   cstr(real_text(&l, 'f', 0, false, 2, P3->exifCameraElevationAngle)))));
	}

	add_section(&l, dd_string_cstr("GPS"));

	if (lf_raw_gps_fix(P2->parsed_gps.gpsparsed != 0, lf_raw_gps_degrees(P2->parsed_gps.latitude),
	                   lf_raw_gps_degrees(P2->parsed_gps.longitude)))
	{
		const libraw_gps_info_t* G = &P2->parsed_gps;
		add_metadata(&l, dd_string_cstr("Latitude"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s\xC2\xB0 %s' %s\" %c",
		                                   cstr(real_text(&l, 'f', 0, false, 0, G->latitude[0])),
		                                   cstr(real_text(&l, 'f', 0, false, 0, G->latitude[1])),
		                                   cstr(real_text(&l, 'f', 0, false, 2, G->latitude[2])),
		                                   G->latref != '\0' ? G->latref : '?')));
		add_metadata(&l, dd_string_cstr("Longitude"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s\xC2\xB0 %s' %s\" %c",
		                                   cstr(real_text(&l, 'f', 0, false, 0, G->longitude[0])),
		                                   cstr(real_text(&l, 'f', 0, false, 0, G->longitude[1])),
		                                   cstr(real_text(&l, 'f', 0, false, 2, G->longitude[2])),
		                                   G->longref != '\0' ? G->longref : '?')));
		add_metadata(&l, dd_string_cstr("Altitude"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s m%s",
		                                   cstr(real_text(&l, 'f', 0, false, 2, G->altitude)),
		                                   G->altref != 0 ? " (below sea level)" : "")));
		add_metadata(&l, dd_string_cstr("GPS timestamp"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s:%s:%s UTC",
		                                   cstr(real_text(&l, 'f', 2, true, 0, G->gpstimestamp[0])),
		                                   cstr(real_text(&l, 'f', 2, true, 0, G->gpstimestamp[1])),
		                                   cstr(real_text(&l, 'f', 5, true, 2, G->gpstimestamp[2])))));

		/* 'A' is an active fix; 'V' means the receiver reported the position as unreliable. */
		if (G->gpsstatus != '\0')
		{
			if (G->gpsstatus == 'A')
			{
				add_metadata(&l, dd_string_cstr("Fix status"), dd_string_cstr("A (active)"));
			}
			else
			{
				add_metadata(&l, dd_string_cstr("Fix status"),
				             printed_text(&l, buf, snprintf(buf, sizeof buf, "%c", G->gpsstatus)));
			}
		}
	}

	add_section(&l, dd_string_cstr("Color profile"));

	if (C->profile != NULL)
	{
		add_metadata(&l, dd_string_cstr("Embedded ICC profile"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "yes, %" PRIu32 " bytes", (uint32_t)C->profile_length)));
	}
	else
	{
		add_metadata(&l, dd_string_cstr("Embedded ICC profile"), dd_string_cstr("no"));
	}

	if (C->dng_levels.baseline_exposure > -999.f)
	{
		add_metadata(&l, dd_string_cstr("Baseline exposure"),
		             real_text(&l, 'f', 0, false, 3, C->dng_levels.baseline_exposure));
	}

	add_section(&l, dd_string_cstr("Raw image"));
	add_metadata(&l, dd_string_cstr("Number of raw images"),
	             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)P1->raw_count)));

	add_section(&l, dd_string_cstr("Fujifilm"));

	if (Fuji->DriveMode != -1)
	{
		add_id2hr_metadata(&l, dd_string_cstr("Fuji Drive Mode"), (uint64_t)(int64_t)Fuji->DriveMode, fuji_drive_modes,
		                   sizeof fuji_drive_modes / sizeof fuji_drive_modes[0]);
	}

	if (Fuji->CropMode != 0)
	{
		add_id2hr_metadata(&l, dd_string_cstr("Fuji Crop Mode"), Fuji->CropMode, fuji_crops,
		                   sizeof fuji_crops / sizeof fuji_crops[0]);
	}

	if (Fuji->WB_Preset != 0xffff)
	{
		add_metadata_quoted(&l, dd_string_cstr("Fuji WB preset"),
		                    printed_text(&l, buf,
		                                 snprintf(buf, sizeof buf, "0x%03" PRIx32, (uint32_t)Fuji->WB_Preset)));
	}
	if (Fuji->ExpoMidPointShift > -999.f) /* tag 0x9650 */
	{
		add_metadata(&l, dd_string_cstr("Fuji Exposure shift"),
		             real_text(&l, 'g', 4, false, 3, Fuji->ExpoMidPointShift));
	}
	if (Fuji->DynamicRange != 0xffff)
	{
		add_metadata_quoted(&l, dd_string_cstr("Fuji Dynamic Range (0x1400)"),
		                    printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)Fuji->DynamicRange)));
	}
	if (Fuji->FilmMode != 0xffff)
	{
		add_metadata_quoted(&l, dd_string_cstr("Fuji Film Mode (0x1401)"),
		                    printed_text(&l, buf, snprintf(buf, sizeof buf, "0x%03" PRIx32, (uint32_t)Fuji->FilmMode)));
	}
	if (Fuji->DynamicRangeSetting != 0xffff)
	{
		add_metadata_quoted(&l, dd_string_cstr("Fuji Dynamic Range Setting (0x1402)"),
		                    printed_text(&l, buf,
		                                 snprintf(buf, sizeof buf, "0x%04" PRIx32,
		                                          (uint32_t)Fuji->DynamicRangeSetting)));
	}
	if (Fuji->DevelopmentDynamicRange != 0xffff)
	{
		add_metadata(&l, dd_string_cstr("Fuji Development Dynamic Range (0x1403)"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)Fuji->DevelopmentDynamicRange)));
	}
	if (Fuji->AutoDynamicRange != 0xffff)
	{
		add_metadata(&l, dd_string_cstr("Fuji Auto Dynamic Range (0x140b)"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)Fuji->AutoDynamicRange)));
	}
	if (Fuji->DRangePriority != 0xffff)
	{
		add_metadata_quoted(&l, dd_string_cstr("Fuji Dynamic Range priority (0x1443)"),
		                    printed_text(&l, buf,
		                                 snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)Fuji->DRangePriority)));
	}
	if (Fuji->DRangePriorityAuto != 0)
	{
		add_metadata_quoted(&l, dd_string_cstr("Fuji Dynamic Range priority Auto (0x1444)"),
		                    printed_text(&l, buf,
		                                 snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)Fuji->DRangePriorityAuto)));
	}
	if (Fuji->DRangePriorityFixed != 0)
	{
		add_metadata_quoted(&l, dd_string_cstr("Fuji Dynamic Range priority Fixed (0x1445)"),
		                    printed_text(&l, buf,
		                                 snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)Fuji->DRangePriorityFixed)));
	}

	add_section(&l, dd_string_cstr("Sizes"));

	if (S->pixel_aspect != 1)
	{
		add_metadata(&l, dd_string_cstr("Pixel Aspect Ratio"), real_text(&l, 'g', 0, false, 6, S->pixel_aspect));
	}

	if (T->tlength != 0)
	{
		add_metadata(&l, dd_string_cstr("Thumb size"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%4" PRIu32 " x %" PRIu32, (uint32_t)T->twidth,
		                                   (uint32_t)T->theight)));
	}

	add_metadata(&l, dd_string_cstr("Full size"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%4" PRIu32 " x %" PRIu32, (uint32_t)S->raw_width,
	                                   (uint32_t)S->raw_height)));

	if (S->raw_inset_crops[0].cwidth != 0)
	{
		dd_string text = printed_text(&l, buf,
		                              snprintf(buf, sizeof buf, "%4" PRIu32 " x %" PRIu32,
		                                       (uint32_t)S->raw_inset_crops[0].cwidth,
		                                       (uint32_t)S->raw_inset_crops[0].cheight));

		if (S->raw_inset_crops[0].cleft != 0xffff)
		{
			text = printed_text(&l, buf,
			                    snprintf(buf, sizeof buf, "%s left %" PRIu32, cstr(text),
			                             (uint32_t)S->raw_inset_crops[0].cleft));
		}
		if (S->raw_inset_crops[0].ctop != 0xffff)
		{
			text = printed_text(&l, buf,
			                    snprintf(buf, sizeof buf, "%s top %" PRIu32, cstr(text),
			                             (uint32_t)S->raw_inset_crops[0].ctop));
		}

		add_metadata(&l, dd_string_cstr("Raw inset, width x height"), text);
	}

	add_metadata(&l, dd_string_cstr("Image size"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%4" PRIu32 " x %" PRIu32, (uint32_t)S->width,
	                                   (uint32_t)S->height)));
	add_metadata(&l, dd_string_cstr("Output size"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%4" PRIu32 " x %" PRIu32, (uint32_t)S->iwidth,
	                                   (uint32_t)S->iheight)));
	add_metadata(&l, dd_string_cstr("Image flip"), printed_text(&l, buf, snprintf(buf, sizeof buf, "%d", S->flip)));

	if (S->top_margin != 0 || S->left_margin != 0)
	{
		add_metadata(&l, dd_string_cstr("Active area margin"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "left %" PRIu32 ", top %" PRIu32, (uint32_t)S->left_margin,
		                                   (uint32_t)S->top_margin)));
	}
	if (S->raw_pitch != 0)
	{
		add_metadata(&l, dd_string_cstr("Raw row pitch"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRIu32 " bytes", (uint32_t)S->raw_pitch)));
	}
	if (S->raw_aspect != 0)
	{
		add_metadata(&l, dd_string_cstr("Raw aspect"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)S->raw_aspect)));
	}

	if (S->raw_inset_crops[1].cwidth != 0)
	{
		add_metadata(&l, dd_string_cstr("Raw inset 2, width x height"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%4" PRIu32 " x %" PRIu32,
		                                   (uint32_t)S->raw_inset_crops[1].cwidth,
		                                   (uint32_t)S->raw_inset_crops[1].cheight)));
	}

	if (C->dng_levels.default_crop[2] != 0 || C->dng_levels.default_crop[3] != 0)
	{
		add_metadata(&l, dd_string_cstr("DNG default crop"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%" PRIu32 " x %" PRIu32 " at (%" PRIu32 ", %" PRIu32 ")",
		                                   (uint32_t)C->dng_levels.default_crop[2],
		                                   (uint32_t)C->dng_levels.default_crop[3],
		                                   (uint32_t)C->dng_levels.default_crop[0],
		                                   (uint32_t)C->dng_levels.default_crop[1])));
	}

	add_section(&l, dd_string_cstr("Thumbnails"));

	if (T->tlength != 0)
	{
		add_metadata(&l, dd_string_cstr("Preferred thumbnail"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%" PRIu32 " x %" PRIu32 ", %" PRIu32 " bytes, %d colors",
		                                   (uint32_t)T->twidth, (uint32_t)T->theight, (uint32_t)T->tlength,
		                                   T->tcolors)));
	}

	for (i = 0; i < data->thumbs_list.thumbcount && i < LIBRAW_THUMBNAIL_MAXCOUNT; ++i)
	{
		const libraw_thumbnail_item_t* t = &data->thumbs_list.thumblist[i];
		dd_string name = printed_text(&l, buf, snprintf(buf, sizeof buf, "Thumbnail %" PRId32, i + 1));
		dd_string value = printed_text(&l, buf,
		                               snprintf(buf, sizeof buf,
		                                        "%" PRIu32 " x %" PRIu32 ", %" PRIu32 " bytes at offset %" PRId64,
		                                        (uint32_t)t->twidth, (uint32_t)t->theight, (uint32_t)t->tlength,
		                                        (int64_t)t->toffset));
		add_metadata(&l, name, value);
	}

	add_section(&l, dd_string_cstr("Canon"));

	if (Canon->RecordMode != 0)
	{
		add_id2hr_metadata(&l, dd_string_cstr("Canon record mode"), (uint64_t)(int64_t)Canon->RecordMode,
		                   canon_record_modes, sizeof canon_record_modes / sizeof canon_record_modes[0]);
	}
	if (Canon->SensorWidth != 0)
	{
		add_metadata(&l, dd_string_cstr("SensorWidth"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRId32, (int32_t)Canon->SensorWidth)));
	}
	if (Canon->SensorHeight != 0)
	{
		add_metadata(&l, dd_string_cstr("SensorHeight"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRId32, (int32_t)Canon->SensorHeight)));
	}

	add_section(&l, dd_string_cstr("Hasselblad"));

	if (Hasselblad->BaseISO != 0)
	{
		add_metadata(&l, dd_string_cstr("Hasselblad base ISO"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%d", Hasselblad->BaseISO)));
	}
	if (Hasselblad->Gain != 0.0)
	{
		add_metadata(&l, dd_string_cstr("Hasselblad gain"), real_text(&l, 'f', 0, false, 3, Hasselblad->Gain));
	}

	add_section(&l, dd_string_cstr("Raw color data"));
	add_metadata(&l, dd_string_cstr("Raw colors"), printed_text(&l, buf, snprintf(buf, sizeof buf, "%d", P1->colors)));
	add_metadata(&l, dd_string_cstr("Color description"), array_text(&l, P1->cdesc, sizeof P1->cdesc));

	cfa = cfa_pattern(&l, P1);
	if (cfa.len != 0)
	{
		add_metadata(&l, dd_string_cstr("CFA pattern"), cfa);
	}

	if (C->raw_bps != 0)
	{
		add_metadata(&l, dd_string_cstr("Bits per raw pixel"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)C->raw_bps)));
	}
	if (C->maximum != 0)
	{
		add_metadata(&l, dd_string_cstr("White level"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)C->maximum)));
	}
	if (C->data_maximum != 0)
	{
		add_metadata(&l, dd_string_cstr("Highest sampled value"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRIu32, (uint32_t)C->data_maximum)));
	}
	if (C->linear_max[0] != 0)
	{
		add_metadata(&l, dd_string_cstr("Linear maximum"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%" PRIu32 " %" PRIu32 " %" PRIu32 " %" PRIu32,
		                                   (uint32_t)C->linear_max[0], (uint32_t)C->linear_max[1],
		                                   (uint32_t)C->linear_max[2], (uint32_t)C->linear_max[3])));
	}

	if (C->cam_mul[0] > 0.f)
	{
		add_metadata(&l, dd_string_cstr("As shot white balance"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s %s %s %s",
		                                   cstr(real_text(&l, 'g', 0, false, 4, C->cam_mul[0])),
		                                   cstr(real_text(&l, 'g', 0, false, 4, C->cam_mul[1])),
		                                   cstr(real_text(&l, 'g', 0, false, 4, C->cam_mul[2])),
		                                   cstr(real_text(&l, 'g', 0, false, 4, C->cam_mul[3])))));
		add_metadata(&l, dd_string_cstr("White balance applied"),
		             dd_string_cstr(C->as_shot_wb_applied != 0 ? "yes" : "no"));
	}

	if (C->pre_mul[0] > 0.f)
	{
		add_metadata(&l, dd_string_cstr("Camera daylight multipliers"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s %s %s %s",
		                                   cstr(real_text(&l, 'g', 0, false, 4, C->pre_mul[0])),
		                                   cstr(real_text(&l, 'g', 0, false, 4, C->pre_mul[1])),
		                                   cstr(real_text(&l, 'g', 0, false, 4, C->pre_mul[2])),
		                                   cstr(real_text(&l, 'g', 0, false, 4, C->pre_mul[3])))));
	}

	if (C->dng_levels.asshotneutral[0] > 0.f)
	{
		add_metadata(&l, dd_string_cstr("DNG AsShotNeutral"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%s %s %s",
		                                   cstr(real_text(&l, 'g', 0, false, 4, C->dng_levels.asshotneutral[0])),
		                                   cstr(real_text(&l, 'g', 0, false, 4, C->dng_levels.asshotneutral[1])),
		                                   cstr(real_text(&l, 'g', 0, false, 4, C->dng_levels.asshotneutral[2])))));
	}

	if (C->dng_levels.LinearResponseLimit != 0.f && C->dng_levels.LinearResponseLimit != 1.f)
	{
		add_metadata(&l, dd_string_cstr("Linear response limit"),
		             real_text(&l, 'g', 0, false, 4, C->dng_levels.LinearResponseLimit));
	}

	if (C->ExifColorSpace != LIBRAW_COLORSPACE_Unknown)
	{
		add_metadata(&l, dd_string_cstr("Exif color space"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%d", C->ExifColorSpace)));
	}

	if (Canon->ChannelBlackLevel[0] != 0)
	{
		add_metadata(&l, dd_string_cstr("Canon makernotes, ChannelBlackLevel"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%d %d %d %d", Canon->ChannelBlackLevel[0],
		                                   Canon->ChannelBlackLevel[1], Canon->ChannelBlackLevel[2],
		                                   Canon->ChannelBlackLevel[3])));
	}

	if (C->black != 0)
	{
		add_metadata(&l, dd_string_cstr("black"),
		             printed_text(&l, buf, snprintf(buf, sizeof buf, "%" PRId64, (int64_t)C->black)));
	}

	add_metadata(&l, dd_string_cstr("Color space (makernotes)"),
	             printed_text(&l, buf,
	                          snprintf(buf, sizeof buf, "%" PRIu32 ", %s", (uint32_t)P3->ColorSpace,
	                                   cstr(color_space_name))));

	add_section(&l, dd_string_cstr("Sony"));

	if (Sony->PixelShiftGroupID != 0)
	{
		add_metadata(&l, dd_string_cstr("Sony PixelShiftGroupPrefix"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "0x%" PRIx32 " PixelShiftGroupID %" PRIu32,
		                                   (uint32_t)Sony->PixelShiftGroupPrefix, (uint32_t)Sony->PixelShiftGroupID)));

		if (Sony->numInPixelShiftGroup != '\0')
		{
			add_metadata(&l, dd_string_cstr("shot#"),
			             printed_text(&l, buf,
			                          snprintf(buf, sizeof buf, "%c (starts at 1) of total %c",
			                                   Sony->numInPixelShiftGroup, Sony->nShotsInPixelShiftGroup)));
		}
		else
		{
			add_metadata(&l, dd_string_cstr("shots in PixelShiftGroup"),
			             printed_text(&l, buf,
			                          snprintf(buf, sizeof buf, "%c, already ARQ", Sony->nShotsInPixelShiftGroup)));
		}
	}

	if (Sony->Sony0x9400_version != 0)
	{
		add_metadata(&l, dd_string_cstr("SONY Sequence data"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "tag 0x9400 version '%" PRIx32 "' ReleaseMode2: %" PRIu32,
		                                   (uint32_t)Sony->Sony0x9400_version,
		                                   (uint32_t)Sony->Sony0x9400_ReleaseMode2)));
		add_metadata(&l, dd_string_cstr("SequenceImageNumber"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%" PRIu32 " (starts at zero)",
		                                   (uint32_t)Sony->Sony0x9400_SequenceImageNumber)));
		add_metadata(&l, dd_string_cstr("SequenceLength1"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%" PRIu32 " shot(s)",
		                                   (uint32_t)Sony->Sony0x9400_SequenceLength1)));
		add_metadata(&l, dd_string_cstr("SequenceFileNumber"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%" PRIu32 " (starts at zero, exiftool starts at 1)",
		                                   (uint32_t)Sony->Sony0x9400_SequenceFileNumber)));
		add_metadata(&l, dd_string_cstr("SequenceLength2"),
		             printed_text(&l, buf,
		                          snprintf(buf, sizeof buf, "%" PRIu32 " file(s)",
		                                   (uint32_t)Sony->Sony0x9400_SequenceLength2)));
	}

	lf_rows_finish_sections(arena, rows);
}
