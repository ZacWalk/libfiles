// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Decoding the image a file holds into memory its caller provides. The caller owns the pixels, so a decode
// lands in its own surface - a texture's staging memory, a bitmap - with nothing copied between, and the caller decides
// what it can afford before a pixel is decoded. An HDR picture comes mapped to SDR, or - for a caller that keeps HDR -
// as its signal, with what says how it is coded.
//
// Two ways in. lf_decode_info says what a decode will write - its size and format - and lf_frame_layout how large that
// is, through dd_image_layout; lf_decode_into then writes it into the caller's dd_image_slice. Or lf_decode asks a sink
// for the memory as soon as the decoder knows the size, which is the way for a decoder that learns it only by decoding.
// What a decode did is a fixed record, lf_decode_outcome, written into the caller's memory; its warnings go to the sink
// as they are found. Nothing is allocated but through the caller's allocator: libfiles' own working memory comes from
// the scratch arena, and the codecs that take an allocator - libpng, libjxl - take the caller's.

#ifndef LF_DECODE_H
#define LF_DECODE_H

#include "dd.h"
#include "libfiles/identify.h"
#include "libfiles/pixels.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The transfer an HDR picture's signal is coded with: SMPTE ST 2084's perceptual quantizer, absolute light up to 10000
   nits, or BT.2100's hybrid log-gamma, light relative to the display it is shown on. Stored as uint32_t in records. */
typedef enum lf_hdr_transfer
{
	LF_HDR_TRANSFER_PQ = 0,
	LF_HDR_TRANSFER_HLG = 1
} lf_hdr_transfer;

/* The CIE xy chromaticities of a picture's red, green and blue primaries and of its white. A record. */
typedef struct lf_chromaticities
{
	double red_x;
	double red_y;
	double green_x;
	double green_y;
	double blue_x;
	double blue_y;
	double white_x;
	double white_y;
} lf_chromaticities;

/* BT.709's primaries and D65's white. */
static inline lf_chromaticities lf_chromaticities_bt709(void)
{
	lf_chromaticities c;
	c.red_x = 0.640;
	c.red_y = 0.330;
	c.green_x = 0.300;
	c.green_y = 0.600;
	c.blue_x = 0.150;
	c.blue_y = 0.060;
	c.white_x = 0.3127;
	c.white_y = 0.3290;
	return c;
}

/* The primaries an ITU-T H.273 colour-primaries code point names, for the ones HDR pictures use: BT.709 (1), BT.2020
   (9), DCI-P3 (11) and Display P3 (12). False for any other, which leaves out as it was. */
bool lf_chromaticities_of(uint32_t colour_primaries, lf_chromaticities* out);

/* The display an HDR picture was graded on: its primaries and white, and its brightest and darkest light, in nits. */
typedef struct lf_mastering_display
{
	lf_chromaticities primaries;
	double max_luminance;
	double min_luminance;
} lf_mastering_display;

/* What an HDR picture - PQ or HLG - says of its colour and its light, as a decode reads it and the AVIF, JPEG XL and
   PNG encoders write it back: their colour boxes' and chunks' code points, a HEIF's and a PNG's content light level and
   mastering display, and a JPEG XL's intensity target. A record: doubles, then uint32_t. */
typedef struct lf_hdr_description
{
	double max_cll;          /* the brightest pixel's light in nits, as a content light level states it; 0 where none */
	double max_fall;         /* the brightest frame's average, likewise */
	double intensity_target; /* a JPEG XL's: the light its brightest signal stands for, in nits; 0 where none */
	lf_chromaticities primaries;
	lf_mastering_display mastering; /* when has_mastering */
	uint32_t transfer;              /* an lf_hdr_transfer */
	/* The H.273 code point naming the primaries: 9 for BT.2020, 12 for Display P3; 2, unspecified, where the file gives
	   chromaticities of its own. primaries holds them either way. */
	uint32_t colour_primaries;
	uint32_t has_mastering;
	uint32_t pad;
} lf_hdr_description;

/* The default description: PQ, BT.2020's primaries and white, colour primaries 9, no light or mastering display
   stated. */
static inline lf_hdr_description lf_hdr_description_default(void)
{
	lf_hdr_description d;
	memset(&d, 0, sizeof d);
	d.transfer = (uint32_t)LF_HDR_TRANSFER_PQ;
	d.colour_primaries = 9;
	(void)lf_chromaticities_of(9, &d.primaries);
	return d;
}

/* The brightest light the picture holds, in nits, as the mapping to SDR reads it: max_cll, else the mastering display's
   peak, else the intensity target below 10000, which says nothing; 0 when there is none, which PQ takes as the 1000
   nits most of it is graded to. */
double lf_hdr_description_peak_nits(const lf_hdr_description* hdr);

/* A gain map's metadata in ISO 21496-1's terms: how a map of values from 0 to 1 brightens the picture it goes with -
   the base rendition - into the alternate rendition, an HDR one where the base is SDR. A value v is the gain
   log2(alternate + alternate_offset) - log2(base + base_offset), in linear light, coded as pow((gain - gain_min) /
   (gain_max - gain_min), gamma). A display with headroom h - log2 of its peak over SDR white - applies the gain
   weighted by where h lies between the two renditions' headrooms. Arrays are red, green and blue, alike for a map that
   is one value for all three. A record. */
typedef struct lf_gain_map_metadata
{
	double base_headroom; /* log2 of each rendition's peak over SDR white: 0 for an SDR base */
	double alternate_headroom;
	double gain_min[3];
	double gain_max[3];
	double gamma[3];
	double base_offset[3];
	double alternate_offset[3];
	uint32_t use_base_colour_space; /* the gain is applied in the base rendition's primaries */
	uint32_t pad;
} lf_gain_map_metadata;

/* The metadata of a map that does nothing but its defaults: headroom 0 and 1, gains 0 to 1, gamma 1, offsets 1/64, the
   base colour space. */
static inline lf_gain_map_metadata lf_gain_map_metadata_default(void)
{
	lf_gain_map_metadata m;
	size_t c;
	memset(&m, 0, sizeof m);
	m.alternate_headroom = 1;
	for (c = 0; c < 3; ++c)
	{
		m.gain_max[c] = 1;
		m.gamma[c] = 1;
		m.base_offset[c] = 1.0 / 64;
		m.alternate_offset[c] = 1.0 / 64;
	}
	m.use_base_colour_space = 1;
	return m;
}

enum
{
	/* The longest decoder name lf_frame_info keeps, with its terminator. */
	LF_HEIF_DECODER_NAME_CAP = 32
};

/* The frame a decode writes: what the sink is told, what lf_decode_info answers and what an outcome keeps. A fixed
   record the caller holds. */
typedef struct lf_frame_info
{
	/* The image is HDR: how its signal is coded. Known when the sink is asked, where the decoder knows it by then. */
	lf_hdr_description hdr;
	/* HEIF, for lf_decode_options' heif_gain_map: how to apply the gain map decoded. */
	lf_gain_map_metadata gain_map;
	/* Memory the decoder holds besides the caller's while it decodes, where it is large enough to matter. */
	uint64_t working_bytes;
	/* The TIFF stream of the EXIF block orientation comes from; empty when there is none. It lies in the decoder's
	   memory, so it is there only while the sink is asked, and empty in an outcome and in lf_decode_info's answer. */
	dd_view_u8 exif;
	/* The image as the file stores it. A HEIF's as its item declares it, which a malformed file may make 0 by 0, or
	   other than the size its codec decodes. */
	uint32_t source_width;
	uint32_t source_height;
	/* What is written: a JPEG reduced by scale_denominator, rounded up; a WebP at the size lf_scaled_size_for gives; a
	   HEIF at the size its codec decodes; NV12 rounded down to even. */
	uint32_t width;
	uint32_t height;
	dd_pixel_format format;
	/* JPEG's reduction: 1, 2, 4 or 8. 1 for the other formats. */
	uint32_t scale_denominator;
	/* The orientation the file's EXIF gives the image, as stored; TOP_LEFT when it gives none. */
	dd_orientation orientation;
	/* NV12 only: the samples use BT.601's limited range, 16 to 235 for luma, as VP8 codes them, not JFIF's full
	   range. */
	bool limited_range;
	/* HEIF: libheif turns the image by its item's own rotation or mirror, so orientation is TOP_LEFT and an EXIF
	   orientation that describes the same turn must not be applied again. */
	bool transformed;
	/* The image is HDR and was mapped to SDR as libfiles shows such a still, with 203 nits as white. */
	bool tone_mapped;
	/* The image's ICC profile describes colours other than sRGB's, and they were mapped to sRGB. Known once written. */
	bool profile_mapped;
	bool has_hdr;
	bool has_gain_map;
	/* HEIF: the libheif decoder plugin the image is decoded with, NUL-terminated, where the caller named one that is
	   registered; empty where libheif chooses. */
	char heif_decoder[LF_HEIF_DECODER_NAME_CAP];
} lf_frame_info;

/* The pixels a decode wrote into slice, seen whole: the frame's size, format, range and orientation, as an encoder and
   the colour conversions read them. The view borrows slice's memory. */
dd_image_view lf_frame_info_view(const lf_frame_info* frame, dd_image_slice slice);

/* The least stride and the whole size, in bytes, of the memory the frame is written into, as dd_image_layout gives them
   for its format, width and height. False, with nothing written, for a frame of no size or one too large to hold. */
bool lf_frame_layout(const lf_frame_info* frame, size_t* stride, size_t* size);

/* Where lf_decode puts the image. accept is asked first, by a decoder that learns the size it writes only by decoding;
   allocate once, as soon as the decoder knows the size and before it writes a pixel. The decoder writes every byte of
   each row's pixels and nothing past them, so a row's padding stays the caller's. The functions receive ctx, and must
   not throw. */
typedef struct lf_image_sink
{
	void* ctx;
	/* Asked before anything is decoded by a decoder that learns the size it will write only by decoding: false refuses
	   the image. May be null, to accept. */
	bool (*accept)(void* ctx, const lf_frame_info* frame);
	/* Memory for the frame: frame->width by frame->height in frame->format, as lf_image_slice_fits holds it, which the
	   decode writes until it returns. Empty pixels refuse the image. Required. */
	dd_image_slice (*allocate)(void* ctx, const lf_frame_info* frame);
	/* Asked between rows by the decoders that write a row at a time - JPEG, PNG (an interlaced one once, before its
	   passes) and Photoshop; WebP, HEIF and JPEG XL decode in one call and do not ask: true stops the decode, which
	   returns DD_CANCELLED. May be null. */
	bool (*cancelled)(void* ctx);
	/* What the codec warned of - something it skipped or could not read, and went on past - as it is found, whether or
	   not the decode then fails. The text lives only during the call. May be null. */
	void (*warning)(void* ctx, dd_string text);
} lf_image_sink;

/* What a decode takes. Input only; zeroed and then set, but for smooth_chroma: use lf_decode_options_default. */
typedef struct lf_decode_options
{
	/* The size the caller will show the image at. A decoder that can reduce while it decodes does: JPEG's scaled
	   transform by the largest of 8, 4 and 2 that leaves the source at least this large in both dimensions; WebP's
	   scaler to the size within it that lf_scaled_size_for gives. 0 by 0 decodes at full size. */
	uint32_t target_width;
	uint32_t target_height;
	/* LF_IMAGE_FORMAT_UNKNOWN detects the container signature. A known format also accepts that codec's bare
	   bitstream. */
	lf_image_format source_format;
	/* HEIF: the libheif decoder plugin, by its id, that an HEVC image decodes with, when one of that id is registered.
	   Empty leaves libheif's choice. Read during the call. */
	dd_string heif_hevc_decoder;
	/* Where a codec that spreads its work over threads - libjxl's - runs it: the application's pool. Null runs it on
	   the calling thread. Used during the call. */
	const dd_dispatch* dispatch;
	/* The target is a box the image will be fitted within, aspect kept, rather than a size it must cover in both. */
	bool fit_within_target;
	/* The caller takes NV12 where the file holds YCbCr that can be written as NV12 without conversion, and the frame is
	   at least 2 by 2. */
	bool allow_nv12;
	/* Interpolates subsampled chroma rather than replicating it. True by default. NV12 leaves chroma to whoever samples
	   it. */
	bool smooth_chroma;
	/* HEIF: decodes the primary image's first thumbnail item rather than the primary image. */
	bool heif_thumbnail;
	/* WebP thumbnails may require rounding down into their bounds rather than the default nearest-pixel rule. */
	bool round_webp_size_down;
	/* The caller takes RGBX16 or RGBA16 where the image holds more than eight bits a channel. */
	bool allow_16bit;
	/* An HDR image comes as its signal rather than mapped to SDR: R'G'B' in its own primaries, as RGBX16 or RGBA16,
	   with the frame's hdr saying how it is coded. hdr.h's lf_map_hdr_to_sdr maps it as a decode would have. */
	bool keep_hdr;
	/* An image whose ICC profile describes colours other than sRGB's comes mapped to sRGB, as icc.h's
	   lf_map_icc_to_srgb maps it. */
	bool map_to_srgb;
	/* HEIF: decodes the primary image's gain map rather than the primary image, as BGRX8 with its value in every
	   channel. DD_UNSUPPORTED, with no allocate, when the image has none. */
	bool heif_gain_map;
} lf_decode_options;

/* The options a decode takes when it is given none: zeroed, with smooth_chroma set. */
static inline lf_decode_options lf_decode_options_default(void)
{
	lf_decode_options o;
	memset(&o, 0, sizeof o);
	o.smooth_chroma = true;
	return o;
}

/* What a decode did: written whatever the status, into memory the caller holds. */
typedef struct lf_decode_outcome
{
	/* The frame written, or the one the decode would have written: zeroed where the file's header could not be read. */
	lf_frame_info frame;
	/* Warnings the sink was given. */
	uint32_t warnings;
	/* The file ended before the image did. With DD_OK, the image was written as far as its data reached - a JPEG cut
	   short - and the rows it never reached cleared. */
	bool truncated;
} lf_decode_outcome;

/* True when this build decodes images of this format. */
bool lf_can_decode(lf_image_format format);

/* Decoder state, which keeps libjpeg's decompressor between images: one block. Not for two threads at once; give each
   thread its own. libjpeg allocates its own working memory, which lf_decoder_close gives back. */
typedef struct lf_decoder lf_decoder;

/* The bytes a decoder's block takes. */
size_t lf_decoder_size(void);
/* A decoder in block, at least lf_decoder_size() bytes aligned to 8, which it keeps until lf_decoder_close.
   DD_INVALID_ARGUMENT for a block too small or misaligned. */
dd_status lf_decoder_init(dd_slice_u8 block, lf_decoder** out);
/* A decoder in a block from alloc, freed with lf_decoder_destroy. */
dd_status lf_decoder_create(const dd_allocator* alloc, lf_decoder** out);
/* Gives back what the codecs hold for a decoder lf_decoder_init made; its block is the caller's. Null is ignored. */
void lf_decoder_close(lf_decoder* decoder);
/* Closes a decoder lf_decoder_create made, and frees its block to alloc. Null is ignored. */
void lf_decoder_destroy(lf_decoder* decoder, const dd_allocator* alloc);

/* Decodes the image in file into the memory sink allocates, with decoder's state. options may be null, for the
   defaults. alloc is where scratch grows from when scratch is null, and what libpng and libjxl allocate through;
   scratch is restored before the call returns. *out is written whatever the status. DD_OK: written, perhaps truncated.
   DD_REFUSED: the sink refused it. DD_CANCELLED: the sink asked to stop. DD_TOO_SMALL: the sink's memory cannot hold
   the frame; DD_INVALID_ARGUMENT: it is not in the frame's format. DD_MALFORMED, DD_TRUNCATED, DD_UNSUPPORTED: the
   file, with the reason in error. DD_NO_MEMORY, DD_LIMIT: memory was refused. DD_IO: the file could not be read. */
dd_status lf_decoder_decode(lf_decoder* decoder, const dd_file_reader* file, const lf_decode_options* options,
                            const dd_allocator* alloc, dd_arena* scratch, const lf_image_sink* sink,
                            lf_decode_outcome* out, dd_error* error);

/* lf_decoder_decode with a decoder of its own, made and closed in the call. */
dd_status lf_decode(const dd_file_reader* file, const lf_decode_options* options, const dd_allocator* alloc,
                    dd_arena* scratch, const lf_image_sink* sink, lf_decode_outcome* out, dd_error* error);

/* The frame a decode of file with these options will write - its size, format, scale and orientation - read from the
   file's header without decoding a pixel. For a HEIF, the size its item declares, which a malformed file may make other
   than what its codec decodes: lf_decode_into then answers DD_TOO_SMALL. tone_mapped and profile_mapped are known once
   written. Statuses as lf_decode's, but for DD_REFUSED, DD_CANCELLED and DD_TOO_SMALL. */
dd_status lf_decode_info(const dd_file_reader* file, const lf_decode_options* options, const dd_allocator* alloc,
                         dd_arena* scratch, lf_frame_info* out, dd_error* error);

/* Decodes the image in file into target, which lf_decode_info and lf_frame_layout sized: DD_TOO_SMALL, with no pixel
   written and out->frame the frame it needs, when target cannot hold it; DD_INVALID_ARGUMENT when target is not in the
   frame's format. Otherwise as lf_decode. target is written until the call returns. */
dd_status lf_decode_into(const dd_file_reader* file, const lf_decode_options* options, const dd_allocator* alloc,
                         dd_arena* scratch, dd_image_slice target, lf_decode_outcome* out, dd_error* error);

/* The reduction a decode applies to a JPEG for a target: the largest of 8, 4 and 2 that leaves the source at least
   target_width by target_height, else 1. */
uint32_t lf_scale_denominator_for(uint32_t source_width, uint32_t source_height, uint32_t target_width,
                                  uint32_t target_height);

typedef struct lf_image_size
{
	uint32_t width;
	uint32_t height;
} lf_image_size;

/* The size a decode writes a WebP at for a target: the largest that fits within target_width by target_height, aspect
   kept, when that is smaller than the source in either dimension; else the source, as it is when the target has a zero
   edge. Computed as Diffractor's ui::scale_dimensions computes it: the scale in steps of 1/100000, each step and edge
   rounded to the nearest, and no edge below 1. */
lf_image_size lf_scaled_size_for(uint32_t source_width, uint32_t source_height, uint32_t target_width,
                                 uint32_t target_height);

#ifdef __cplusplus
}
#endif

#endif
