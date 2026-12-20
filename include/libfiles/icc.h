// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Reading an ICC colour profile, for a person and for pixels. Listing it for what it says: a summary a person
// reads - the profile's name, its colour space and primaries, its tone response, white point and rendering intent -
// then its header whole, and every tag in its directory with its type and size, a tag it cannot read named as such with
// the reason. And mapping the pixels an RGB or grey display profile describes to sRGB, and an edit made to that sRGB
// rendition back into them.

#ifndef LF_ICC_H
#define LF_ICC_H

#include "libfiles/base.h"
#include "libfiles/result.h"
#include "libfiles/types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Reads only the data-colour-space signature in the header, not profile validity. */
bool lf_icc_declares_rgb(dd_view_u8 profile);

enum
{
	LF_ICC_SUMMARY_MAGIC = 0x4C464953, /* 'LFIS' */
	LF_ICC_SUMMARY_VERSION = 2
};

/* What a profile says it is, as a person asks: the summary lf_list_icc opens with, field by field, in the listing's own
   words. Text is UTF-8; what the profile does not state is empty. One block, packed through the caller's dd_pack. */
typedef struct lf_icc_summary
{
	dd_block block;
	dd_ref name; /* the profile's name, its 'desc' tag: "sRGB IEC61966-2.1", "Display P3" */
	dd_ref device_model;
	dd_ref device_manufacturer;
	dd_ref copyright;
	dd_ref colour_space; /* the data colour space, by its signature and what it means */
	dd_ref primaries;    /* "approximately sRGB", "approximately Display P3" or "custom"; empty without colorants */
	dd_ref tone_response;
	dd_ref white_point;
	dd_ref rendering_intent;
} lf_icc_summary;

/* A block that is not a profile - shorter than its 128-byte header, without the 'acsp' signature, declaring a size it
   does not have, or more than 1,000 tags - is DD_MALFORMED with no result. Never fails for a malformed profile
   otherwise. The summary is packed into *out through pack, freed with dd_block_free(&(*out)->block, pack->alloc) when
   pack->allocated says so; DD_TOO_SMALL with pack->needed for a buffer too small and no allocator. scratch must not be
   null; error may be. */
dd_status lf_summarize_icc(dd_view_u8 profile, dd_arena* scratch, dd_pack* pack, const lf_icc_summary** out,
                           dd_error* error);

/* A profile as an inspector lists it: the containers "Summary" (id "icc.summary"), "Header" ("icc.header"), "Tags (n)"
   ("icc.tags") and, when any tag could not be read, "Unread tags (n)" ("icc.unread"), each followed by its rows at
   depth 1. A tag's row is keyed by its signature, has the id "icc.tag." and the signature, and holds the tag's first
   4,096 bytes as its detail. A block that is not a profile lists nothing: DD_MALFORMED with no result. The listing is
   packed into *out through pack, as lf_summarize_icc packs. */
dd_status lf_list_icc(dd_view_u8 profile, dd_arena* scratch, dd_pack* pack, const lf_structure_listing** out,
                      dd_error* error);

/* What lf_map_icc_to_srgb makes of the colours a profile describes. */
typedef enum lf_srgb_mapping
{
	/* Nothing: a profile of lookup tables alone, a CMYK, Lab or named-colour one, or a block that is no profile. */
	LF_SRGB_MAPPING_UNMAPPED = 0,
	/* Nothing, as there is nothing to do: sRGB's own colours, or so near them that mapping would move none as much as
	   half a level. */
	LF_SRGB_MAPPING_SRGB = 1,
	/* sRGB's: the colours of an RGB profile of colorants and tone curves - Display P3's, Adobe RGB (1998)'s, ProPhoto
	   RGB's, as display, camera and working-space profiles are - or of a grey one of another tone curve. */
	LF_SRGB_MAPPING_MAPPED = 2
} lf_srgb_mapping;

/* What lf_map_icc_to_srgb makes of the profile's colours, into *out. The profile is read in scratch, which must not be
   null: DD_OK, or scratch's refusal - DD_NO_MEMORY or DD_LIMIT - with *out untouched. */
dd_status lf_icc_srgb_mapping(dd_view_u8 profile, dd_arena* scratch, lf_srgb_mapping* out);

/* True when pixels this profile describes show other than sRGB's would, and libfiles can map them to sRGB:
   lf_icc_srgb_mapping is LF_SRGB_MAPPING_MAPPED. False too when scratch refuses. */
bool lf_icc_maps_to_srgb(dd_view_u8 profile, dd_arena* scratch);

/* Pixels in the colours a profile lf_icc_maps_to_srgb takes describes, mapped to sRGB, white to white - the colours
   decode_options::map_to_srgb shows: each made linear by its own tone curve, taken into sRGB's primaries, and one sRGB
   cannot show clipped channel by channel, as colour-managed viewers show such a profile's colours (relative
   colorimetric), before sRGB's curve encodes it. pixels and out are BGRX8, BGRA8, RGBX16 or RGBA16, the same format and
   size, and may be the same memory; the fourth channel is left as it was. Nothing is written where it fails:
   DD_UNSUPPORTED for another format or a profile lf_icc_maps_to_srgb refuses, DD_INVALID_ARGUMENT for pixels that are
   not valid or an out of another format, size or too narrow a stride, and scratch's refusal. The mapping's tables are
   made in scratch, which must not be null; it is restored before the call returns. */
dd_status lf_map_icc_to_srgb(const dd_image_view* pixels, dd_view_u8 profile, dd_arena* scratch, dd_image_slice out,
                             dd_error* error);

/* An edit made to pixels' sRGB rendition - what lf_map_icc_to_srgb gave - carried back into pixels, in the colours the
   profile describes, as lf_carry_sdr_edit carries one into an HDR signal: each pixel's light scaled, channel by channel
   in the profile's own primaries, by how far the edit moved the rendition's, with ISO 21496-1's offset of 1/64 of white
   on each side, so near black the edit is added rather than multiplied. A pixel the edit left as it was comes back
   exactly as it was, and a colour outside sRGB keeps what of its gamut the edit does not take. pixels and out are
   BGRX8, BGRA8, RGBX16 or RGBA16, the same format and size, and may be the same memory; before and after are any of
   those four, of pixels' size. Nothing is written where it fails: DD_UNSUPPORTED as lf_map_icc_to_srgb is,
   DD_INVALID_ARGUMENT where the images do not fit. */
dd_status lf_carry_srgb_edit(const dd_image_view* pixels, dd_view_u8 profile, const dd_image_view* before,
                             const dd_image_view* after, dd_arena* scratch, dd_image_slice out, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
