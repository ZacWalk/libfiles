// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What an application working on an HDR photo needs beside lf_decode and the encoders: an HDR picture's signal
// shown as SDR, as lf_decode shows it, and PQ's light and BT.2390's roll-off it is shown by; an edit made to that SDR
// rendition carried into the signal; a gain map made from the two; ISO 21496-1's gain map metadata read and written;
// and Apple's HDR gain map said in ISO 21496-1's terms.
//
// Pixels are written into a dd_image_slice the caller supplies, after lf_make_gain_map_size says how big it must be.
// Metadata bytes are written into a buffer the caller supplies.

#ifndef LF_HDR_H
#define LF_HDR_H

#include "libfiles/base.h"
#include "libfiles/decode.h"
#include "libfiles/result.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* SMPTE ST 2084's PQ: a signal, 0 to 1, as absolute light in nits, and light as the signal. With BT.2390's EETF between
   PQ signals - below the knee a signal passes untouched, so midtones and reference white keep their brightness; above
   it a Hermite spline rolls the highlights into target_peak rather than clipping them - they are what lf_map_hdr_to_sdr
   shows a PQ still by. */
double lf_pq_to_nits(double signal);
double lf_pq_from_nits(double nits);
double lf_bt2390_eetf(double signal, double source_peak, double target_peak);

/* HDR signal - RGBX16 or RGBA16, as lf_decode gives it with keep_hdr - mapped to SDR as lf_decode maps an HDR still,
   into out in out's format: BGRX8 or BGRA8, or RGBX16 or RGBA16 for sixteen bits, of the signal's size. Alpha goes
   where both have it, and an opaque format's fourth channel is full. Nothing is written where it fails: DD_UNSUPPORTED
   for other formats, DD_INVALID_ARGUMENT for a signal that is not valid, or an out of another size or too narrow a
   stride, and scratch's refusal. The mapping's tables are made in scratch, which must not be null; it is restored
   before the call returns. */
dd_status lf_map_hdr_to_sdr(const dd_image_view* signal, const lf_hdr_description* hdr, dd_arena* scratch,
                            dd_image_slice out, dd_error* error);

/* An edit made to an HDR picture's SDR rendition, carried into its signal: each pixel's light scaled, channel by
   channel in the signal's own primaries, by how far the edit moved the rendition's light - with ISO 21496-1's offset of
   1/64 of SDR white on each side, so near black the edit is added rather than multiplied. A pixel the edit left as it
   was comes back as it was. signal is RGBX16 or RGBA16, and out takes the same, its alpha the signal's; before - what
   lf_map_hdr_to_sdr gave - and after are BGRX8, BGRA8, RGBX16 or RGBA16, both of the signal's size. Nothing is written
   where it fails: DD_UNSUPPORTED for a signal of another format, DD_INVALID_ARGUMENT where the views and out do not
   fit. Its tables are made in scratch, as lf_map_hdr_to_sdr's are. */
dd_status lf_carry_sdr_edit(const dd_image_view* signal, const lf_hdr_description* hdr, const dd_image_view* before,
                            const dd_image_view* after, dd_arena* scratch, dd_image_slice out, dd_error* error);

/* The most bytes lf_write_gain_map_metadata writes: its five-byte header, two headrooms, and three channels of five
   values, each a numerator and a denominator. */
enum
{
	LF_GAIN_MAP_METADATA_MAX = 141
};

/* ISO 21496-1's GainMapMetadata: what follows a JPEG APP2's identifier, and a HEIF tone map item's version. Each value
   is written as a fraction over 10^6 - a headroom or an offset over 10^7 where it fits - and the channels as one where
   all three agree. Written into out, their length in *size; *size is the length whether or not it fit, and
   DD_TOO_SMALL, writing nothing, says out is shorter - LF_GAIN_MAP_METADATA_MAX bytes always hold it.
   DD_INVALID_ARGUMENT, writing nothing, when a value cannot be written: a headroom below 0, a gamma not above 0, or a
   magnitude past what 32 bits hold. */
dd_status lf_write_gain_map_metadata(const lf_gain_map_metadata* metadata, dd_slice_u8 out, size_t* size,
                                     dd_error* error);

/* False when the data is cut short, its minimum version is not 0, which is all there is, or a denominator is 0. */
bool lf_read_gain_map_metadata(dd_view_u8 data, lf_gain_map_metadata* out);

/* The size of the gain map lf_make_gain_map makes for a signal, its base and a scale: the signal's size over the scale,
   rounded up. DD_INVALID_ARGUMENT when the views do not fit, or scale is 0. */
dd_status lf_make_gain_map_size(const dd_image_view* signal, const dd_image_view* base, uint32_t scale, uint32_t* width,
                                uint32_t* height);

/* A gain map made for an HDR picture and the SDR rendition it is to be the gain map of: one grey value a block of scale
   by scale pixels, the block's light ratio in log2 - its luminance in BT.709, offset by 1/64 as ISO 21496-1 offsets it
   - spread over the map's range, which runs from the smallest gain to the largest. Written as BGRX8, its value in every
   channel, into out, whose stride holds a row of width pixels; the metadata applies it to the SDR rendition, whose
   headroom is 0, to make the HDR picture, whose headroom is its brightest pixel's. out is BGRX8 of the size
   lf_make_gain_map_size gives. DD_INVALID_ARGUMENT when the views or out do not fit. Its tables and the block ratios
   are made in scratch, which must not be null; it is restored before the call returns. */
dd_status lf_make_gain_map(const dd_image_view* signal, const lf_hdr_description* hdr, const dd_image_view* base,
                           uint32_t scale, dd_arena* scratch, dd_image_slice out, lf_gain_map_metadata* metadata,
                           dd_error* error);

/* Apple's HDR gain map - grey values coded by BT.709's transfer, each multiplying the photo's linear light by 1 +
   (headroom - 1) * value - rewritten in place, BGRX8 pixels, as the values ISO 21496-1's metadata, returned, applies to
   the same effect: log2 of that factor over log2 of the headroom. A headroom of 1 or less brightens nothing, and leaves
   the map 0. A slice that is not BGRX8 is left as it is. */
lf_gain_map_metadata lf_convert_apple_gain_map(dd_image_slice pixels, double headroom);

/* The headroom - peak over SDR white - Apple's metadata gives its HDR gain map: the gain map's XMP's
   HDRGainMap:HDRGainMapHeadroom, else the photo's EXIF maker note's tags 33 and 48 by Apple's formula. False when
   neither says, or what they say is not a number above 1. The XMP is parsed in scratch, which is restored before the
   call returns; with a null scratch only the maker note is read. */
bool lf_apple_gain_map_headroom(dd_view_u8 gain_map_xmp, dd_view_u8 exif, dd_arena* scratch, double* out);

#ifdef __cplusplus
}
#endif

#endif
