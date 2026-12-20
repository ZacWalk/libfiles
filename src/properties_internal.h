// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What properties.c offers the rest of libfiles beside its public calls: a still's or a recording's parts
// reconciled into a draft in scratch, for the scan's record, and the properties of an EXIF record that lies in a block
// the caller holds - a packed scan's own TIFF directories - which the round-trip tests read a file's own values
// through.

#ifndef LF_PROPERTIES_INTERNAL_H
#define LF_PROPERTIES_INTERNAL_H

#include "draft_internal.h"
#include "libfiles/properties.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A read's answer before it is packed: its values, and the status and text of why a block could not be read. */
typedef struct lf_properties_outcome
{
	lf_properties_draft values;
	dd_status status;
	dd_string text;
} lf_properties_outcome;

/* What a still's scan holds that its properties are read from: its parts' bytes, a TIFF file's own directories - the
   block that holds them and their record, or nulls - and the orientation the scan found. */
typedef struct lf_still_parts
{
	dd_view_u8 exif;
	dd_view_u8 iptc;
	dd_view_u8 xmp;
	const dd_block* tiff_block;
	const lf_exif_data* tiff_metadata;
	bool has_orientation;
	uint32_t orientation;
} lf_still_parts;

/* The parts' properties reconciled into o, as lf_read_properties_scanned reconciles them: EXIF - or the TIFF file's own
   directories - then IPTC, then the packet. Everything it makes is in arena; o->status and o->text say why a packet the
   toolkit rejects whole cannot be read. DD_OK, or the arena's failure. */
dd_status lf_properties_of_still(dd_arena* arena, const lf_still_parts* parts, lf_properties_outcome* o);

/* A recording's tags, read into tags by its scanner, with its packet over them, into o. */
dd_status lf_properties_of_media(dd_arena* arena, const lf_properties_draft* tags, dd_view_u8 xmp,
                                 lf_properties_outcome* o);

/* Reads the properties one EXIF record gives, whose text lies in block. Packed as lf_properties_from_exif packs one.
   scratch must not be null. */
dd_status lf_properties_from_exif_record(const dd_block* block, const lf_exif_data* data, dd_arena* scratch,
                                         dd_pack* pack, const lf_properties_result** out, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
