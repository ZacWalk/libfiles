// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the encode suites share: pictures whose every pixel is known - gradients, NV12, sixteen-bit and gray -
// padded so a stride is not taken for a width; each encoder called into a memory file in the test's arena, with the
// notes it gave; how close a decode came to what was encoded; a PNG's chunks and a WebP's; what an inspect scan lists;
// and the HDR description the HDR cases write. Everything lives in the test's arena, between lft_begin and lft_end.

#ifndef LF_ENCODE_SUPPORT_H
#define LF_ENCODE_SUPPORT_H

#include "dd.h"
#include "dd_test.h"
#include "lf_pixels_support.h"
#include "lf_test_support.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Pictures
   ------------------------------------------------------------------------------------------------------- */

typedef struct lfe_picture
{
	uint32_t width;
	uint32_t height;
	size_t stride;
	dd_pixel_format format;
	dd_slice_u8 pixels;
} lfe_picture;

/* BGRX8 or BGRA8: blue a ramp across, green one down, red 128 plus a pattern, and alpha varying for BGRA8 - 0x11 in the
   byte BGRX8 ignores - each row eight bytes of 0x5A longer than its pixels. */
lfe_picture lfe_gradient(uint32_t width, uint32_t height, dd_pixel_format format);
/* NV12 whose luma is a ramp across and whose chroma is constant, each row four bytes longer than its pixels. */
lfe_picture lfe_nv12(uint32_t width, uint32_t height, uint32_t cb, uint32_t cr);
/* RGBX16 or RGBA16, red first, with odd values a byte-precision path could not carry; rows not padded. */
lfe_picture lfe_wide_gradient(uint32_t width, uint32_t height, dd_pixel_format format);
/* GRAY8, a ramp across, each row four bytes longer than its pixels. */
lfe_picture lfe_gray_ramp(uint32_t width, uint32_t height);
/* The picture's pixels shown as the orientation says. */
dd_image_view lfe_view(const lfe_picture* p, dd_orientation orientation);
/* The sixteen-bit sample c of pixel x, y of a wide picture. */
uint16_t lfe_wide_sample(const lfe_picture* p, uint32_t x, uint32_t y, uint32_t c);

/* ---- Encoding
   ------------------------------------------------------------------------------------------------------- */

enum
{
	LFE_NOTES_CAP = 2048
};

/* Notes an encoder gave: how many, the first whole, and all of them, each followed by a newline, as far as they fit. */
typedef struct lfe_notes
{
	uint32_t count;
	char first[256];
	char all[LFE_NOTES_CAP];
	lf_note_sink sink;
} lfe_notes;

/* What an encode wrote: its status, the file in the test's arena - empty where it refused - its error and its notes.
   It must not move while an encode writes it: its notes' sink points into it. */
typedef struct lfe_encoded
{
	dd_status status;
	dd_view_u8 data;
	dd_error error;
	lfe_notes notes;
	dd_memory_file file;
} lfe_encoded;

/* Readies out for an encode: zeroed, its notes' sink pointing at it, its file growing in the test's arena. */
void lfe_encoded_init(lfe_encoded* out);
/* The writer over out's file. */
dd_file_writer lfe_writer(lfe_encoded* out);
/* Records what the encode returned, and the file it wrote. */
void lfe_encoded_end(lfe_encoded* out, dd_status status);
bool lfe_noted(const lfe_notes* notes, const char* words);

/* Each encoder, with the test's allocator and no scratch of the test's, into out. metadata and options may be null. */
void lfe_encode_png(dd_test* t, const dd_image_view* image, const lf_embedded_metadata* metadata, lfe_encoded* out);
void lfe_encode_webp(dd_test* t, const dd_image_view* image, const lf_embedded_metadata* metadata,
                     const lf_webp_options* options, lfe_encoded* out);
void lfe_encode_jxl(dd_test* t, const dd_image_view* image, const lf_embedded_metadata* metadata,
                    const lf_jxl_options* options, lfe_encoded* out);
void lfe_encode_avif(dd_test* t, const dd_image_view* image, const lf_embedded_metadata* metadata,
                     const lf_avif_options* options, lfe_encoded* out);
/* A JPEG by an encoder the caller holds, or by one of its own. */
void lfe_encode_jpeg_with(dd_test* t, lf_jpeg_encoder* encoder, const dd_image_view* image,
                          const lf_embedded_metadata* metadata, const lf_jpeg_options* options, lfe_encoded* out);
void lfe_encode_jpeg(dd_test* t, const dd_image_view* image, const lf_embedded_metadata* metadata,
                     const lf_jpeg_options* options, lfe_encoded* out);
/* The JPEG of the picture shown as the orientation says, or empty where the encoder refused. */
dd_view_u8 lfe_jpeg_of(dd_test* t, const lfe_picture* p, dd_orientation orientation,
                       const lf_embedded_metadata* metadata, const lf_jpeg_options* options);
void lfe_transcode_jpeg_to_jxl(dd_test* t, dd_view_u8 jpeg, lfe_encoded* out);

/* ---- Decoding and comparing
   ----------------------------------------------------------------------------------------- */

/* lf_decode of the bytes into a sink of no padding, with the options given (null for the defaults); the caller frees
   the sink. */
dd_status lfe_decode(dd_test* t, dd_view_u8 bytes, const lf_decode_options* options, lfp_sink* sink,
                     lf_decode_outcome* outcome);
/* The mean and the largest difference of the colour channels between an 8-bit picture and what decoded into the
   sink. */
double lfe_mean_difference(const lfe_picture* encoded, const lfp_sink* decoded);
uint32_t lfe_largest_difference(const lfe_picture* encoded, const lfp_sink* decoded);
/* The largest difference between a gray picture and each colour channel of what decoded. */
uint32_t lfe_largest_gray_difference(const lfe_picture* encoded, const lfp_sink* decoded);

/* ---- Files' parts
   --------------------------------------------------------------------------------------------------- */

/* The payload of the n-th PNG chunk of a type (0 the first), and how many of that type a PNG has. */
dd_view_u8 lfe_png_chunk(dd_view_u8 png, const char* type, size_t n);
size_t lfe_png_chunk_count(dd_view_u8 png, const char* type);
/* A PNG's chunk types in order, comma-separated, in the test's arena. */
dd_string lfe_png_chunk_types(dd_view_u8 png);
/* A WebP's top-level chunks' fourccs in order, comma-separated, in the test's arena. */
dd_string lfe_webp_chunk_types(dd_view_u8 webp);
/* The payload of a WebP's first top-level chunk of a fourcc; empty when it has none. */
dd_view_u8 lfe_webp_chunk(dd_view_u8 webp, const char* fourcc);
/* What an inspect scan's listing says in its first row of this key, or "(none)" where it has none. */
dd_string lfe_listed(dd_test* t, dd_view_u8 file, const char* key);
/* Whether the bytes begin with n bytes of text. */
bool lfe_starts_with(dd_view_u8 bytes, const char* text, size_t n);

/* ---- HDR
   -------------------------------------------------------------------------------------------------------------- */

/* An HLG picture in Display P3, with the light levels and mastering display a HEIF and a PNG keep. */
lf_hdr_description lfe_hlg_p3(void);
bool lfe_same_primaries(const lf_chromaticities* a, const lf_chromaticities* b);
/* The light level and mastering display a description holds, as a HEIF's and a PNG's boxes and chunks give them back -
   a HEIF's chromaticities to 0.00002 and its luminance to 0.0001. */
bool lfe_same_light(const lf_hdr_description* a, const lf_hdr_description* b);
/* A big-endian TIFF stream whose IFD0 holds an orientation and nothing else. */
dd_view_u8 lfe_tiff_with_orientation(uint32_t orientation);

#endif
