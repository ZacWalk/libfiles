// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The C interface of the LibRaw adapter, and what raw.c and raw_listing.c share. LibRaw is a C++ library: the
// code that calls it is the fenced adapter src/raw_libraw.cpp, which catches every exception before it returns and
// exposes the session interface declared here; raw.c and raw_listing.c read what LibRaw parsed through its own C
// struct. Built with LIBFILES_RAW; raw_none.c stands in without it.

#ifndef LF_RAW_INTERNAL_H
#define LF_RAW_INTERNAL_H

#include "draft_internal.h"
#include "lf_base.h"
#include "raw_rules_internal.h"
#include "libfiles/decode.h"
#include "libfiles/raw.h"
#include "libfiles/scan.h"
#include "libraw/libraw_types.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* LibRaw's parsed GPS as a position, south and west negative, when it has a fix (raw.c). */
bool lf_raw_gps_position(const libraw_gps_info_t* gps, lf_gps_position* out);

/* The listing of what LibRaw parsed, as rows of the draft, in arena (raw_listing.c). */
void lf_raw_list(dd_arena* arena, const libraw_data_t* data, lf_rows_draft* rows);

/* ---- The adapter: raw_libraw.cpp
   -------------------------------------------------------------------------------------- Every function catches every
   exception and returns a status; none throws into C. A session is a LibRaw processor with its datastream over the
   caller's file - read through a window in the arena the run is given - and, for a load, the DNG SDK host. The
   processor and the host are made in that arena too, and live for the body a run calls; LibRaw and the DNG SDK allocate
   their own working memory, and give it back before the run returns. */

typedef struct lf_raw_session lf_raw_session;
typedef dd_status (*lf_raw_body)(lf_raw_session* session, void* ctx);

typedef struct lf_raw_run
{
	bool opened;      /* LibRaw opened the file, and the body ran */
	bool read_failed; /* the file failed a read while LibRaw had it open */
} lf_raw_run;

/* Opens the file as a scan does and runs body while it is open. DD_NO_MEMORY or DD_LIMIT where the arena or LibRaw
   refused memory; otherwise the body's status - DD_OK when LibRaw did not open the file, which run->opened says. */
dd_status lf_raw_run_scan(const dd_file_reader* file, dd_string name, dd_arena* arena, lf_raw_body body, void* ctx,
                          lf_raw_run* run);
/* Opens the file as a load does, on a processor set to develop with the DNG SDK, and runs body while it is open. */
dd_status lf_raw_run_load(const dd_file_reader* file, dd_string name, dd_arena* arena, lf_raw_body body, void* ctx,
                          lf_raw_run* run);

/* LibRaw's parse of the file, as its own C struct; valid until the body returns. */
const libraw_data_t* lf_raw_session_data(lf_raw_session* session);
/* The text of the entries of the file's own EXIF directory a capture time is read from - the first of each tag, as
   LibRaw's parse passed them on, without the NULs and spaces that end it - each empty where the file has none. LibRaw
   makes its own timestamp of these with the system's zone, which libfiles does not ask. Valid until the body
   returns. */
typedef struct lf_raw_exif_dates
{
	dd_string original;             /* DateTimeOriginal */
	dd_string original_sub_second;  /* SubSecTimeOriginal */
	dd_string original_offset;      /* OffsetTimeOriginal */
	dd_string digitized;            /* DateTimeDigitized */
	dd_string digitized_sub_second; /* SubSecTimeDigitized */
	dd_string digitized_offset;     /* OffsetTimeDigitized */
} lf_raw_exif_dates;
lf_raw_exif_dates lf_raw_session_exif_dates(lf_raw_session* session);
/* LibRaw's sizes from the file's header; false when it cannot read them. */
bool lf_raw_session_adjust_sizes(lf_raw_session* session);
/* The largest embedded thumbnail a decoder reads, unpacked for lf_raw_session_data; false when none unpacks. */
bool lf_raw_session_unpack_thumb(lf_raw_session* session);

/* A development's outcome: DD_OK when the image was written to the sink; DD_REFUSED when the sink refused it;
   DD_TOO_SMALL when the memory it gave cannot hold it; DD_CANCELLED when it asked to stop; DD_MALFORMED, with error,
   where LibRaw could not develop it; DD_NO_MEMORY where LibRaw or the arena could not get memory. */
typedef struct lf_raw_develop
{
	lf_frame_info frame;
	dd_status status;
	const char* error; /* static text */
} lf_raw_develop;

/* Develops the raw data into the sink: LibRaw's unpack and processing, LibRaw's auto-brightness rebuilt over the image,
   and the highlights past its white rolled off. Sixteen bits a channel when allow_16bit. The tone table is made in the
   run's arena. */
void lf_raw_session_develop(lf_raw_session* session, const lf_image_sink* sink, bool allow_16bit, lf_raw_develop* out);

/* LibRaw's name for a camera maker index, or null. */
const char* lf_raw_camera_maker(uint32_t maker_index);

#ifdef __cplusplus
}
#endif

#endif
