// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: LibRaw as the raw scan tests' reference, behind a C interface: what LibRaw itself parses of a file, sized as
// a scan sizes it, and the GPS block it parses, built from its fields and read by libfiles.
// raw_scan_reference_libraw.cpp is the fenced C++ file that calls it: nothing it calls throws past it.

#ifndef LF_RAW_SCAN_REFERENCE_H
#define LF_RAW_SCAN_REFERENCE_H

#include "dd.h"
#include "libfiles/types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* What LibRaw parses of a file opened from memory and sized with adjust_sizes_info_only. Its texts are terminated, and
   cut to fit. */
typedef struct lfrs_parsed
{
	bool read;
	int32_t width;
	int32_t height;
	char make[64];
	char model[64];
	char cdesc[8];
	float aperture;
	float shutter;
	float focal_length;
	uint32_t xmp_length;
} lfrs_parsed;

lfrs_parsed lfrs_parse(dd_view_u8 file);

/* LibRaw's GPS block, parsed or not, with these degrees, minutes and seconds and hemispheres, as libfiles reads it into
   a position: lf_raw_gps_position. */
bool lfrs_gps_position(bool parsed, const float latitude[3], const float longitude[3], char latitude_ref,
                       char longitude_ref, lf_gps_position* out);

#ifdef __cplusplus
}
#endif

#endif
