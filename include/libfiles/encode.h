// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding an image its caller holds in memory as a JPEG, a PNG, a WebP, a JPEG XL or an AVIF, with the
// metadata it carries - an HDR picture's description among it, and an AVIF's gain map - and native documents as BMP,
// GIF, JPEG, PNG and TIFF; turning a JPEG losslessly - what works on its coefficients rather than its pixels -
// repacking one as a JPEG XL that gives it back, finding, describing and attaching a JPEG's gain map, and reading how a
// WebP or a JPEG XL was compressed. The JPEG encoder and the lossless turn need libfiles built with libjpeg-turbo, the
// PNG encoder with libpng, the WebP encoder with libwebp, the JPEG XL encoder and the repacking with libjxl, and the
// AVIF encoder with libheif and libaom; a call this build lacks the codec for returns DD_UNSUPPORTED.
//
// Every encoder reads a dd_image_view and writes the file it makes through a dd_file_writer, from offset 0, and cuts it
// to its length where the writer can be resized: a dd_memory_file's writer for bytes in memory. A writer that fails is
// DD_IO; an encode that fails part way may have written part of a file, which is the caller's to discard, but for the
// native document encoders, which write only once the whole file is made. What an encoder notes on the way - libpng's
// warnings, a block the codec refused and left out - goes to a note sink as it is made. Working memory comes from the
// scratch arena, or one over alloc when scratch is null, restored before the call returns - so a dd_memory_file the
// writer writes into must not grow in that scratch; the codecs that take an allocator take alloc. lf_jpeg_encoder and
// lf_jpeg_transformer keep libjpeg's state between images: instances, one block each. The other encoders keep nothing
// between calls, and run on any number of threads at once.

#ifndef LF_ENCODE_H
#define LF_ENCODE_H

#include "dd.h"
#include "libfiles/decode.h"
#include "libfiles/document.h"
#include "libfiles/identify.h"
#include "libfiles/pixels.h"
#include "libfiles/scan.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Where a call's notes go as they are made: what a codec warned of, a block it refused and left out, a JPEG source
   whose tables could not be adopted. The text lives only during the call. The function must not throw. */
typedef struct lf_note_sink
{
	void (*note)(void* ctx, dd_string text);
	void* ctx;
} lf_note_sink;

/* What an encoder embeds beside the pixels: views of the blocks, read during the call. Any can be empty. Input only. */
typedef struct lf_embedded_metadata
{
	/* A TIFF stream, with or without the "Exif\0\0" signature a JPEG's APP1 begins with. */
	dd_view_u8 exif;
	dd_view_u8 xmp;
	/* IPTC-IIM records, which a JPEG carries among its Photoshop resources. */
	dd_view_u8 iptc;
	dd_view_u8 icc;
	/* Photoshop image resources other than the IPTC one, as 8BIM records. */
	dd_view_u8 photoshop;
	uint32_t pixels_per_meter_x;
	uint32_t pixels_per_meter_y;
	/* The pixels are an HDR picture's signal, coded as hdr says. The AVIF, JPEG XL and PNG encoders write it in place
	   of the ICC profile; the other encoders refuse it. */
	bool has_hdr;
	lf_hdr_description hdr;
} lf_embedded_metadata;

/* The blocks a packed scan holds, embedded as they are: views into scan, which must outlive their use. */
static inline lf_embedded_metadata lf_embedded_metadata_from_scan(const lf_scan_parts* scan)
{
	lf_embedded_metadata m;
	memset(&m, 0, sizeof m);
	m.exif = dd_block_bytes(&scan->block, scan->parts[LF_PART_EXIF]);
	m.xmp = dd_block_bytes(&scan->block, scan->parts[LF_PART_XMP]);
	m.iptc = dd_block_bytes(&scan->block, scan->parts[LF_PART_IPTC]);
	m.icc = dd_block_bytes(&scan->block, scan->parts[LF_PART_ICC]);
	m.photoshop = dd_block_bytes(&scan->block, scan->parts[LF_PART_PHOTOSHOP]);
	return m;
}

/* ---- Native documents
   --------------------------------------------------------------------------------------------- */

/* What a native document encode takes. Input only. Use lf_document_encode_options_default for its defaults. */
typedef struct lf_document_encode_options
{
	int32_t quality;
	bool progressive;
	bool optimize;
	/* Selects the native writers' compatibility conventions: inch resolution, a JPEG's inch density, a TIFF's strip size
	   and page numbers and names, and a TIFF that does not carry the source's EXIF. reset_orientation_metadata opts TIFF
	   into standard EXIF carrying for upright saves. It never enables a lossy pixel conversion. */
	bool legacy_compatibility;
	/* The caller has physically made pixels upright: existing EXIF and XMP orientation and dimensions are corrected and
	   stale thumbnails unlinked. */
	bool reset_orientation_metadata;
	/* Used by JPEG when no document info resolution is present, and by the image form. */
	uint32_t pixels_per_meter_x;
	uint32_t pixels_per_meter_y;
	/* The most working memory the encode may hold besides its output: DD_LIMIT past it. */
	uint64_t maximum_working_bytes;
	/* Progress through the encode, and the caller's way to stop it: DD_CANCELLED, with nothing written. May be null.
	   Used during the call. */
	const dd_progress* progress;
} lf_document_encode_options;

/* The options a native document encode takes when it is given none: quality 85 and 256 MiB of working memory. */
static inline lf_document_encode_options lf_document_encode_options_default(void)
{
	lf_document_encode_options o;
	memset(&o, 0, sizeof o);
	o.quality = 85;
	o.maximum_working_bytes = UINT64_C(256) * 1024 * 1024;
	return o;
}

/* The native formats have no lossy colour conversion fallback: indexed and packed storage stays indexed or packed where
   the target format can represent it, and an unsupported layout is refused. True when this build encodes documents of
   this format. */
bool lf_can_encode_document(lf_image_format format);

/* Encodes a complete native document - its frames and metadata, read during the call - as format, into out, which is
   written only once the whole file is made, so a failed or cancelled encode never touches it. DD_INVALID_ARGUMENT for a
   document that does not hold what it describes, DD_UNSUPPORTED for a storage layout or a format the target cannot
   represent, DD_LIMIT past the working budget, DD_CANCELLED when progress asked to stop, DD_MALFORMED where a codec or
   a metadata block fails, DD_NO_MEMORY or DD_LIMIT where memory is refused, and the writer's failure where out fails.
   Warnings go to notes, which may be null. options may be null for the defaults. The file is made in scratch, or an
   arena over alloc; libpng and the JPEG encoder allocate through alloc, or in scratch when alloc is null. */
dd_status lf_encode_document(const lf_decoded_document* document, lf_image_format format,
                             const lf_document_encode_options* options, const dd_allocator* alloc, dd_arena* scratch,
                             const dd_file_writer* out, const lf_note_sink* notes, dd_error* error);

/* The image form, for one view: kept apart from the document form so callers cannot flatten a multi-page or indexed
   document into BGRA pixels by accident. The metadata is written as it is given, so the view's orientation is not: a
   native document says its orientation in its EXIF. info, metadata and options may each be null, for the defaults. */
dd_status lf_encode_document_image(const dd_image_view* image, lf_image_format format, const lf_document_info* info,
                                   const lf_embedded_metadata* metadata, const lf_document_encode_options* options,
                                   const dd_allocator* alloc, dd_arena* scratch, const dd_file_writer* out,
                                   const lf_note_sink* notes, dd_error* error);

/* ---- JPEG
   ---------------------------------------------------------------------------------------------------------- */

/* What a JPEG encode takes. Input only. Use lf_jpeg_options_default for quality 85 and everything else off. */
typedef struct lf_jpeg_options
{
	int32_t quality;
	/* Rows given to lf_jpeg_encoder_write_rows have one byte a pixel. lf_jpeg_encoder_encode takes it from the view's
	   format instead: GRAY8. */
	bool grayscale;
	/* Rows given to lf_jpeg_encoder_write_rows have three bytes a pixel, blue first. */
	bool bgr24;
	bool progressive;
	bool optimize;
	/* Writes an inch-based JFIF density, at least one dot an inch, rather than libjpeg's default. */
	bool legacy_density;
	uint32_t pixels_per_meter_x;
	uint32_t pixels_per_meter_y;
	/* The JPEG an edit is being written back over, when there is one: its quantization tables and chroma sampling are
	   adopted. Empty for none. Read during lf_jpeg_encoder_start. */
	dd_view_u8 source;
} lf_jpeg_options;

static inline lf_jpeg_options lf_jpeg_options_default(void)
{
	lf_jpeg_options o;
	memset(&o, 0, sizeof o);
	o.quality = 85;
	return o;
}

/* Rows of pixels a caller holds, each at least as long as the image is wide: libjpeg reads them and writes none, and
   the call does not change the array. */
typedef struct lf_row_list
{
	uint8_t** p;
	size_t len;
} lf_row_list;

/* Encodes rows of four-byte pixels - blue, green, red and a fourth byte it ignores - as a JPEG, or rows of three-byte
   BGR or one-byte grayscale when the option says so. Long lived and reused for every image, because making libjpeg's
   compressor is not free; each use resets it first, so one that failed or was abandoned does not fail the next. One
   block, and the working memory each image needs grows through the allocator it was made with; libjpeg keeps its own,
   which close gives back. Not for two threads at once. */
typedef struct lf_jpeg_encoder lf_jpeg_encoder;

size_t lf_jpeg_encoder_size(void);
/* An encoder in block, at least lf_jpeg_encoder_size() bytes aligned to 8, its working memory growing through alloc,
   which must outlive it. DD_UNSUPPORTED without libjpeg-turbo. */
dd_status lf_jpeg_encoder_init(dd_slice_u8 block, const dd_allocator* alloc, lf_jpeg_encoder** out);
dd_status lf_jpeg_encoder_create(const dd_allocator* alloc, lf_jpeg_encoder** out);
/* Gives back what an encoder lf_jpeg_encoder_init made holds; its block is the caller's. Null is ignored. */
void lf_jpeg_encoder_close(lf_jpeg_encoder* encoder);
/* Closes an encoder lf_jpeg_encoder_create made, and frees its block. Null is ignored. */
void lf_jpeg_encoder_destroy(lf_jpeg_encoder* encoder, const dd_allocator* alloc);

/* Begins an image written to out, and writes its markers: the EXIF - or, when there is none, an EXIF holding only the
   orientation, unless that is upright or none - the IPTC and Photoshop resources, the XMP and the ICC profile. Every
   block is checked against the JPEG's limits first, so a refused image leaves the encoder ready for the next:
   DD_TOO_LARGE for a block past them, DD_UNSUPPORTED for an HDR signal, which a JPEG cannot say, DD_MALFORMED where
   libjpeg fails. The encoder holds out and notes (which may be null) until lf_jpeg_encoder_complete returns or another
   image starts; metadata and options are read during the call. */
dd_status lf_jpeg_encoder_start(lf_jpeg_encoder* encoder, uint32_t width, uint32_t height, dd_orientation orientation,
                                const lf_embedded_metadata* metadata, const lf_jpeg_options* options,
                                const dd_file_writer* out, const lf_note_sink* notes, dd_error* error);

/* Takes up to rows.len rows; libjpeg may take fewer, and lf_jpeg_encoder_next_row says where to resume. DD_MALFORMED
   where libjpeg fails and DD_IO where the writer does, which abandon the image. */
dd_status lf_jpeg_encoder_write_rows(lf_jpeg_encoder* encoder, lf_row_list rows, dd_error* error);
uint32_t lf_jpeg_encoder_next_row(const lf_jpeg_encoder* encoder);

/* Ends the image, writing the last of it and cutting out to its length. With can_abort, an image not every row of which
   was written is abandoned rather than finished, with DD_CANCELLED. *written, when not null, is the file's length. */
dd_status lf_jpeg_encoder_complete(lf_jpeg_encoder* encoder, bool can_abort, uint64_t* written, dd_error* error);

/* Start, every row and complete: a view of BGRX8 or BGRA8 pixels - the alpha not written - as colour, or GRAY8 as a
   grayscale JPEG, with the view's orientation. DD_UNSUPPORTED for another format, DD_INVALID_ARGUMENT for a view that
   is not valid. */
dd_status lf_jpeg_encoder_encode(lf_jpeg_encoder* encoder, const dd_image_view* image,
                                 const lf_embedded_metadata* metadata, const lf_jpeg_options* options,
                                 dd_arena* scratch, const dd_file_writer* out, const lf_note_sink* notes,
                                 dd_error* error);

/* The size the image started last is written at. */
uint32_t lf_jpeg_encoder_width(const lf_jpeg_encoder* encoder);
uint32_t lf_jpeg_encoder_height(const lf_jpeg_encoder* encoder);

/* What a lossless turn or transform found: written whatever the status, into the caller's memory. The status says
   whether the turned JPEG was written; these say why not, where a caller must tell the reasons apart. */
typedef struct lf_lossless_turn
{
	int64_t workspace_bytes; /* what turning it holds, for a caller's log */
	uint64_t written;        /* the turned JPEG's length, with DD_OK */
	uint32_t width;          /* the source's size once its header was read */
	uint32_t height;
	/* The turn could have been lossless, but its workspace would not fit the budget: a refusal a caller must not answer
	   with a re-encode, which would hold more. DD_LIMIT. */
	bool over_budget;
	/* The source cannot be turned losslessly - a partial MCU at an edge - or is not a transformable JPEG: the caller
	   may re-encode instead. DD_UNSUPPORTED. */
	bool unsupported;
	/* libjpeg or transupp rejected the source: DD_MALFORMED, or DD_TRUNCATED when the stream ends before its
	   coefficients do, which also sets truncated. */
	bool invalid;
	bool truncated;
	/* Memory was refused: DD_NO_MEMORY. */
	bool out_of_memory;
	/* The caller asked to stop: DD_CANCELLED. */
	bool cancelled;
} lf_lossless_turn;

typedef enum lf_jpeg_transform
{
	LF_JPEG_TRANSFORM_NONE = 0,
	LF_JPEG_TRANSFORM_ROTATE90 = 1,
	LF_JPEG_TRANSFORM_ROTATE180 = 2,
	LF_JPEG_TRANSFORM_ROTATE270 = 3,
	LF_JPEG_TRANSFORM_FLIP_HORIZONTAL = 4,
	LF_JPEG_TRANSFORM_FLIP_VERTICAL = 5,
	LF_JPEG_TRANSFORM_TRANSPOSE = 6,
	LF_JPEG_TRANSFORM_TRANSVERSE = 7
} lf_jpeg_transform;

typedef enum lf_jpeg_transform_policy
{
	/* Refuse a turn when an edge is a partial iMCU, so every turn made is exact. */
	LF_JPEG_TRANSFORM_POLICY_PERFECT = 0,
	/* Turn an image whose edge is a partial iMCU too, leaving those edge blocks where transupp leaves them, as jpegtran
	   does without -perfect. No trim is enabled. */
	LF_JPEG_TRANSFORM_POLICY_PARTIAL_BLOCKS = 1
} lf_jpeg_transform_policy;

typedef enum lf_jpeg_density_unit
{
	LF_JPEG_DENSITY_UNIT_ASPECT_RATIO = 0,
	LF_JPEG_DENSITY_UNIT_INCHES = 1,
	LF_JPEG_DENSITY_UNIT_CENTIMETRES = 2
} lf_jpeg_density_unit;

typedef struct lf_jpeg_density
{
	lf_jpeg_density_unit unit;
	uint16_t x;
	uint16_t y;
} lf_jpeg_density;

/* What a transform takes. Input only. Use lf_jpeg_transform_options_default for no turn, perfect edges and 256 MiB. */
typedef struct lf_jpeg_transform_options
{
	lf_jpeg_transform transform;
	lf_jpeg_transform_policy policy;
	/* Explicitly permits transupp to discard partial edge iMCUs. False never trims. */
	bool trim;
	bool force_grayscale;
	bool optimize_coding;
	bool progressive;
	/* Unset preserves the source JFIF density. An override is in the output's axis order. */
	bool has_density;
	lf_jpeg_density density;
	uint64_t maximum_bytes;
	/* Progress in four steps, and the caller's way to stop the transform. May be null. Used during the call. */
	const dd_progress* progress;
} lf_jpeg_transform_options;

static inline lf_jpeg_transform_options lf_jpeg_transform_options_default(void)
{
	lf_jpeg_transform_options o;
	memset(&o, 0, sizeof o);
	o.maximum_bytes = UINT64_C(256) * 1024 * 1024;
	return o;
}

/* A JPEG's header, and its lossless turns. Long lived and reused for every image, and reset before and after each use.
   One block; libjpeg keeps its own memory, which close gives back. Not for two threads at once. */
typedef struct lf_jpeg_transformer lf_jpeg_transformer;

size_t lf_jpeg_transformer_size(void);
/* A transformer in block, at least lf_jpeg_transformer_size() bytes aligned to 8. DD_UNSUPPORTED without
   libjpeg-turbo. */
dd_status lf_jpeg_transformer_init(dd_slice_u8 block, lf_jpeg_transformer** out);
dd_status lf_jpeg_transformer_create(const dd_allocator* alloc, lf_jpeg_transformer** out);
void lf_jpeg_transformer_close(lf_jpeg_transformer* transformer);
void lf_jpeg_transformer_destroy(lf_jpeg_transformer* transformer, const dd_allocator* alloc);

/* Reads the JPEG's header, for width, height and coefficient_bytes. DD_TRUNCATED for a stream that ends before its
   header does, and DD_MALFORMED, in libjpeg's words, for one libjpeg cannot read. */
dd_status lf_jpeg_transformer_read_header(lf_jpeg_transformer* transformer, dd_view_u8 jpeg, dd_error* error);
/* The size of the stream whose header was read last. */
uint32_t lf_jpeg_transformer_width(const lf_jpeg_transformer* transformer);
uint32_t lf_jpeg_transformer_height(const lf_jpeg_transformer* transformer);
/* Bytes libjpeg holds in one whole-image DCT coefficient array for the stream whose header was read last - the full
   resolution always, which a lossless turn holds twice. Zero for a lossless stream. */
int64_t lf_jpeg_transformer_coefficient_bytes(const lf_jpeg_transformer* transformer);

/* Turns jpeg as the orientation asks - RIGHT_TOP a quarter turn clockwise - with encoder writing the result to out,
   every marker kept and the EXIF's sizes and orientation brought up to date. Upright and none are no turn. The
   coefficients it holds are judged against budget, in bytes. turn is written whatever the status. */
dd_status lf_jpeg_transformer_turn(lf_jpeg_transformer* transformer, dd_view_u8 jpeg, lf_jpeg_encoder* encoder,
                                   dd_orientation orientation, uint64_t budget, const dd_file_writer* out,
                                   lf_lossless_turn* turn, dd_error* error);

/* An explicit coefficient-only transform. It never recompresses; trimming requires trim. turn is written whatever the
   status. options may be null for the defaults. */
dd_status lf_jpeg_transformer_transform(lf_jpeg_transformer* transformer, dd_view_u8 jpeg, lf_jpeg_encoder* encoder,
                                        const lf_jpeg_transform_options* options, const dd_file_writer* out,
                                        lf_lossless_turn* turn, dd_error* error);

/* A re-encoded JPEG, written to out, with the descriptive segments of the JPEG it was made from in place of its own:
   EXIF, XMP, IPTC, comments, vendor segments and an RGB ICC profile, copied byte for byte but for what re-encoding
   invalidated - the EXIF and XMP orientation becomes upright, for the new pixels are, the EXIF pixel dimensions become
   width by height, and the EXIF and JFIF thumbnails are dropped. Segments describing the old encoding or pointing into
   the old file are dropped, and so is an EXIF block too malformed to correct. The re-encoding holds no gain map, so
   what says one follows is dropped too. source need hold only its header. DD_MALFORMED when either is not a well-formed
   JPEG. Needs no codec. */
dd_status lf_carry_jpeg_metadata(dd_view_u8 source, dd_view_u8 encoded, uint32_t width, uint32_t height,
                                 const dd_allocator* alloc, dd_arena* scratch, const dd_file_writer* out,
                                 dd_error* error);

/* The gain map of an Ultra HDR, Adobe, Apple or ISO 21496-1 JPEG: the JPEG after its primary that says how much
   brighter than the primary each part of the scene is shown on an HDR display. Empty when there is none. A view into
   jpeg. Needs no codec. */
dd_view_u8 lf_find_jpeg_gain_map(dd_view_u8 jpeg);

/* primary, to its EOI, with gain_map after it and signalled as the gain map's own metadata asks, written to out. An
   empty gain_map leaves the primary with none of that. DD_MALFORMED when either is not a well-formed JPEG. */
dd_status lf_attach_jpeg_gain_map(dd_view_u8 primary, dd_view_u8 gain_map, const dd_allocator* alloc, dd_arena* scratch,
                                  const dd_file_writer* out, dd_error* error);

/* What a JPEG gain map's own segments say of applying it, in ISO 21496-1's terms: its ISO 21496-1 APP2, else Adobe's
   hdrgm XMP, which is parsed in scratch and given back. False for one whose base rendition is HDR, for Apple's, for a
   JPEG that is no gain map, or for an hdrgm packet scratch cannot hold. scratch must not be null. Needs no codec. */
bool lf_read_jpeg_gain_map_metadata(dd_view_u8 gain_map, dd_arena* scratch, lf_gain_map_metadata* out);

/* A JPEG made a gain map, written to out: given the metadata that applies it as Ultra HDR writes it, after its SOI and
   any JFIF APP0. DD_MALFORMED when the JPEG is not well formed, DD_INVALID_ARGUMENT when the metadata cannot be
   written. */
dd_status lf_mark_jpeg_gain_map(dd_view_u8 gain_map, const lf_gain_map_metadata* metadata, const dd_allocator* alloc,
                                dd_arena* scratch, const dd_file_writer* out, dd_error* error);

/* SOI and the marker segments before a JPEG's first scan, read no further, written to out. DD_MALFORMED when the file
   is not a JPEG or its header is malformed, DD_TOO_LARGE when its header is larger than a photo's (32 MiB). */
dd_status lf_read_jpeg_header(const dd_file_reader* input, const dd_allocator* alloc, dd_arena* scratch,
                              const dd_file_writer* out, dd_error* error);

/* ---- PNG
   ----------------------------------------------------------------------------------------------------------- */

/* Encodes BGRX8 as an RGB PNG and BGRA8 as RGBA - straight alpha - RGBX16 and RGBA16 the same at sixteen bits a
   channel, and GRAY8 as a grayscale PNG, with the ICC profile - or an HDR picture's cICP, cLLI and mDCV chunks in its
   place - the XMP and the EXIF, or an EXIF holding only the view's orientation when there is none and the orientation
   is not upright. DD_UNSUPPORTED for another format, DD_INVALID_ARGUMENT for a view that is not valid, DD_MALFORMED
   where libpng fails; libpng's warnings are notes. libpng allocates through alloc. metadata may be null. */
dd_status lf_encode_png(const dd_image_view* image, const lf_embedded_metadata* metadata, const dd_allocator* alloc,
                        dd_arena* scratch, const dd_file_writer* out, const lf_note_sink* notes, dd_error* error);

/* ---- WebP
   ---------------------------------------------------------------------------------------------------------- */

/* What a WebP encode takes. Input only. Use lf_webp_options_default for lossy at quality 70 with libfiles' own
   effort. */
typedef struct lf_webp_options
{
	bool lossless;
	int32_t quality;
	/* The alpha plane at the colour's quality rather than lossless. */
	bool lossy_alpha;
	/* Trades a few percent of size for a several-times cheaper encode, for output nothing reads back. */
	bool fast;
	/* Keeps the colour under fully transparent pixels. */
	bool exact;
	/* libwebp's effort, 0 to 6; or -1 for libfiles' own: 6, or 2 when fast. */
	int32_t method;
	/* For tests: the chunk - "ICCP", "EXIF" or "XMP " - whose insertion is made to fail, as a mux out of memory would.
	   Empty for none. */
	dd_string refuse_chunk;
} lf_webp_options;

static inline lf_webp_options lf_webp_options_default(void)
{
	lf_webp_options o;
	memset(&o, 0, sizeof o);
	o.quality = 70;
	o.method = -1;
	return o;
}

/* Encodes BGRX8 or BGRA8, or NV12 lossily when its sides are even, as a WebP, with the ICC profile, the EXIF - or one
   holding only the view's orientation when there is none and the orientation is not upright - and the XMP.
   DD_UNSUPPORTED for another format or an HDR signal, DD_INVALID_ARGUMENT for a view that is not valid or options
   libwebp refuses, DD_MALFORMED where libwebp fails, its error in the message. metadata and options may be null. */
dd_status lf_encode_webp(const dd_image_view* image, const lf_embedded_metadata* metadata,
                         const lf_webp_options* options, const dd_allocator* alloc, dd_arena* scratch,
                         const dd_file_writer* out, const lf_note_sink* notes, dd_error* error);

/* How a still WebP was compressed - losslessly, or lossily at about this quality, 0 to 100, as libwebp estimates it
   from the quantizers its VP8 header holds. */
typedef struct lf_webp_compression
{
	bool lossless;
	int32_t quality;
} lf_webp_compression;

/* False for an animation, or a file that is not a WebP whose image header can be read. */
bool lf_read_webp_compression(dd_view_u8 webp, lf_webp_compression* out);

/* ---- JPEG XL
   ------------------------------------------------------------------------------------------------------- */

/* What a JPEG XL encode takes. Input only. Use lf_jxl_options_default for lossy at quality 90 and effort 7. */
typedef struct lf_jxl_options
{
	/* Bit for bit, alpha and all. Otherwise only the colour is lossy; alpha stays lossless. */
	bool lossless;
	/* 1 to 100, read as libjpeg reads its quality and mapped to libjxl's distance: 90 is libjxl's default, visually
	   lossless. */
	int32_t quality;
	/* libjxl's effort, 1 the fastest to 9 the smallest; 7 is its default. */
	int32_t effort;
	/* Where libjxl spreads the encode over threads: the application's pool. Null encodes on the calling thread. */
	const dd_dispatch* dispatch;
} lf_jxl_options;

static inline lf_jxl_options lf_jxl_options_default(void)
{
	lf_jxl_options o;
	memset(&o, 0, sizeof o);
	o.quality = 90;
	o.effort = 7;
	return o;
}

/* Encodes BGRX8 and RGBX16 as RGB and BGRA8 and RGBA16 as RGBA - straight alpha - as a JPEG XL of 8 or 16 bits a
   sample. The view's orientation goes in the codestream, and an EXIF's orientation is brought into line with it. The
   ICC profile describes the pixels - or, for an HDR picture's signal, its description does; the EXIF and the XMP go in
   boxes of their own, uncompressed. IPTC and Photoshop resources have no place in the format and are left out.
   DD_UNSUPPORTED for another format, DD_INVALID_ARGUMENT for a view that is not valid, DD_MALFORMED where libjxl fails.
   libjxl allocates through alloc. metadata and options may be null. */
dd_status lf_encode_jxl(const dd_image_view* image, const lf_embedded_metadata* metadata, const lf_jxl_options* options,
                        const dd_allocator* alloc, dd_arena* scratch, const dd_file_writer* out,
                        const lf_note_sink* notes, dd_error* error);

/* Repacks a JPEG as a JPEG XL without loss, as libjxl's cjxl does by default, written to out. effort is libjxl's, 1 to
   9. DD_UNSUPPORTED where libjxl cannot keep the JPEG - CMYK, arithmetic-coded, of 12 bits or damaged - and the message
   says why. dispatch may be null. */
dd_status lf_transcode_jpeg_to_jxl(dd_view_u8 jpeg, int32_t effort, const dd_dispatch* dispatch,
                                   const dd_allocator* alloc, dd_arena* scratch, const dd_file_writer* out,
                                   const lf_note_sink* notes, dd_error* error);

/* The JPEG a JPEG XL repacked from one gives back, written to out: byte for byte the JPEG it was made from, but for the
   EXIF and XMP its boxes hold now. DD_UNSUPPORTED for a JPEG XL made from pixels, or one whose boxes no longer fit the
   segments the JPEG had. */
dd_status lf_reconstruct_jpeg(dd_view_u8 jxl, const dd_allocator* alloc, dd_arena* scratch, const dd_file_writer* out,
                              dd_error* error);

/* How a JPEG XL was compressed, so that one written again as itself can be written as it was. */
typedef struct lf_jxl_compression
{
	bool lossless;
} lf_jxl_compression;

/* False for a file whose header cannot be read. alloc is what libjxl allocates through. */
bool lf_read_jxl_compression(dd_view_u8 jxl, const dd_allocator* alloc, lf_jxl_compression* out);

/* ---- AVIF
   ---------------------------------------------------------------------------------------------------------- */

/* A gain map written with a picture: its pixels, BGRX8 - a grey map, its value in every channel, is written as one
   channel - and the metadata that applies it to the picture. Its view's orientation is not read: a gain map is turned
   as its picture is. Input only. */
typedef struct lf_gain_map_image
{
	dd_image_view image;
	lf_gain_map_metadata metadata;
} lf_gain_map_image;

/* What an AVIF encode takes. Input only. Use lf_avif_options_default for lossy at quality 75, speed 6, ten bits and no
   gain map. */
typedef struct lf_avif_options
{
	/* Bit for bit: RGB itself at 4:4:4, alpha and all. Otherwise YCbCr 4:2:0, alpha lossy too. */
	bool lossless;
	/* 0 to 100, as libheif reads it for libaom's tuning for images: 75 is high, 100 near lossless. */
	int32_t quality;
	/* libaom's speed, 0 the slowest and smallest to 9 the fastest; 6 is libheif's default. */
	int32_t speed;
	/* Bits a sample written from sixteen-bit pixels: 10, or 12, which takes AV1's professional profile. */
	int32_t bit_depth;
	/* The threads libaom makes for itself: at most this many; 0 for libheif's default, at most eight. */
	uint32_t threads;
	/* Written as ISO 21496-1 has a gain map in a HEIF, as libavif writes one. Not written with an HDR picture's
	   signal. */
	bool has_gain_map;
	lf_gain_map_image gain_map;
} lf_avif_options;

static inline lf_avif_options lf_avif_options_default(void)
{
	lf_avif_options o;
	memset(&o, 0, sizeof o);
	o.quality = 75;
	o.speed = 6;
	o.bit_depth = 10;
	return o;
}

/* Encodes BGRX8 and RGBX16 as RGB and BGRA8 and RGBA16 as RGBA - straight alpha - as an AVIF with libheif and libaom,
   at eight bits a sample, or ten or twelve from sixteen. The view's orientation is written as the image's rotation and
   mirror, and an EXIF's orientation is brought into line with it. DD_UNSUPPORTED for another format or without libheif,
   DD_INVALID_ARGUMENT for a view that is not valid, DD_MALFORMED where libheif or libaom fails. metadata and options
   may be null. */
dd_status lf_encode_avif(const dd_image_view* image, const lf_embedded_metadata* metadata,
                         const lf_avif_options* options, const dd_allocator* alloc, dd_arena* scratch,
                         const dd_file_writer* out, const lf_note_sink* notes, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
