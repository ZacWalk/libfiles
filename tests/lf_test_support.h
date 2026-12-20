// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What libfiles' C tests share, so every field a test reads back is one it put there: a byte builder whose
// memory is the test's tally, files over bytes, and builders of the files and blocks the tests read - JPEG segments,
// PNG chunks, ISO boxes and HEIF files, JPEG XL codestreams and containers, RIFF chunks and WebP, TIFF directories, XMP
// packets, ICC profiles and the corpus the listing is held to, IPTC datasets, ID3 tags, MPEG audio frames, FLAC blocks,
// Vorbis comments and AIFF forms - each written byte by byte as its format lays it out; a writer that records each
// write, and every file an interruption could leave; and the round trip every writable format is held to.
//
// Two ways to build. An lft_buf grows from the allocator it is given, the test checks it once with lft_buf_ok and frees
// it. Or, between lft_begin(t) and lft_end(t), the lft_ functions that answer a dd_view_u8 make it in the test's own
// arena, which lft_end frees whole - so a test builds a file as one expression, as lft_cat(2, lft_iso_box("ftyp", ...),
// ...) - and lft_end fails the test if any of it was refused. Its scratch arena, lft_scratch(), is apart from it, so a
// call that restores its scratch never frees what the test built; lft_alloc() is an allocator over the test's arena
// that frees nothing, for packs and instances the test leaves to lft_end.

#ifndef LF_TEST_SUPPORT_H
#define LF_TEST_SUPPORT_H

#include "dd.h"
#include "dd_test.h"

#include "libfiles/exif.h"
#include "libfiles/identify.h"
#include "libfiles/media.h"
#include "libfiles/properties.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Bytes ------------------------------------------------------------------------------------------------------- */

/* A growing byte buffer from an allocator - the test's tally - freed with lft_buf_free. */
typedef struct lft_buf
{
	uint8_t* p;
	size_t len;
	size_t cap;
	const dd_allocator* alloc;
	bool failed;
} lft_buf;

void lft_buf_init(lft_buf* b, const dd_allocator* alloc);
void lft_buf_free(lft_buf* b);
/* True when every write so far fitted; a test checks it before using the bytes. */
bool lft_buf_ok(dd_test* t, const lft_buf* b);
dd_view_u8 lft_buf_view(const lft_buf* b);

void lft_put(lft_buf* b, dd_view_u8 bytes);
/* The text's bytes, without its terminator. */
void lft_put_text(lft_buf* b, const char* text);
void lft_put_u8(lft_buf* b, uint32_t v);
void lft_put_be16(lft_buf* b, uint32_t v);
void lft_put_le16(lft_buf* b, uint32_t v);
void lft_put_be24(lft_buf* b, uint32_t v);
void lft_put_be32(lft_buf* b, uint32_t v);
void lft_put_le32(lft_buf* b, uint32_t v);
void lft_put_be64(lft_buf* b, uint64_t v);
void lft_put_le64(lft_buf* b, uint64_t v);
void lft_put_zeros(lft_buf* b, size_t n);
void lft_patch_be32(lft_buf* b, size_t at, uint32_t v);
void lft_patch_le32(lft_buf* b, size_t at, uint32_t v);
void lft_patch_be16(lft_buf* b, size_t at, uint32_t v);

/* A C string's bytes, without its terminator. */
dd_view_u8 lft_text(const char* text);

/* The text a ref covers in a block; empty when it lies outside it. */
dd_string lft_block_text(const dd_block* block, dd_ref ref);

/* ---- Files and scratch ------------------------------------------------------------------------------------------- */

/* A read-only file over bytes the test holds. It must not move once lft_file_init has run. */
typedef struct lft_file
{
	dd_view_file view;
	dd_file_reader reader;
} lft_file;

void lft_file_init(lft_file* f, dd_view_u8 bytes);

/* Scratch that grows from the test's tally; freed with dd_arena_free. */
void lft_scratch_init(dd_arena* scratch, dd_test* t);

/* A reader that fails: every read past `good` bytes answers DD_IO, as a disk that fails part way does. */
typedef struct lft_failing_file
{
	dd_view_u8 bytes;
	uint64_t good;
	dd_file_reader reader;
} lft_failing_file;

void lft_failing_file_init(lft_failing_file* f, dd_view_u8 bytes, uint64_t good);

/* A reader that counts the reads made of it and the bytes they returned: what a scan costs over a network share. It
   must not move once lft_counting_file_init has run. */
typedef struct lft_counting_file
{
	dd_view_u8 bytes;
	uint64_t reads;
	uint64_t returned;
	dd_file_reader reader;
} lft_counting_file;

void lft_counting_file_init(lft_counting_file* f, dd_view_u8 bytes);

/* ---- JPEG -------------------------------------------------------------------------------------------------------- */

/* SOI. */
void lft_jpeg_begin(lft_buf* b);
/* A marker segment: 0xFF, marker, a length that counts itself, then the payload. */
void lft_jpeg_segment(lft_buf* b, uint32_t marker, dd_view_u8 payload);
/* An APP1 with "Exif\0\0" and the TIFF block. */
void lft_jpeg_exif(lft_buf* b, dd_view_u8 tiff);
/* An APP1 with XMP's namespace header and the packet. */
void lft_jpeg_xmp(lft_buf* b, dd_view_u8 packet);
/* An APP2 with "ICC_PROFILE\0", the chunk's number (1 first) and the count, then the chunk. */
void lft_jpeg_icc(lft_buf* b, dd_view_u8 chunk, uint32_t number, uint32_t count);
/* Tables, a baseline frame of width by height with three components, a scan, its entropy-coded data with a stuffed byte
   and a restart, and EOI. */
void lft_jpeg_end(lft_buf* b, uint32_t width, uint32_t height);

/* ---- PNG --------------------------------------------------------------------------------------------------------- */

/* The signature and IHDR: 8 bits a sample, no interlace. */
void lft_png_begin(lft_buf* b, uint32_t width, uint32_t height, uint32_t colour_type);
/* A chunk: length, type, data and its CRC. */
void lft_png_chunk(lft_buf* b, const char* type, dd_view_u8 data);
/* A one-byte IDAT and IEND. */
void lft_png_end(lft_buf* b);
/* A zlib stream of data in stored deflate blocks, as an encoder that does not compress writes it. */
void lft_zlib_stored(lft_buf* b, dd_view_u8 data);

/* ---- ISO boxes, RIFF chunks -------------------------------------------------------------------------------------- */

/* Opens a box of type: its size, patched by lft_box_end, then its type. Returns where it begins. */
size_t lft_box_begin(lft_buf* b, const char* type);
void lft_box_end(lft_buf* b, size_t begin);
/* A whole box: size, type, payload. */
void lft_box(lft_buf* b, const char* type, dd_view_u8 payload);
/* A full box: a box whose payload starts with a version and 24 bits of flags. */
size_t lft_full_box_begin(lft_buf* b, const char* type, uint32_t version, uint32_t flags);

/* Opens a RIFF chunk of id - its little-endian size patched by lft_riff_end, which pads it to even. */
size_t lft_riff_begin(lft_buf* b, const char* id);
void lft_riff_end(lft_buf* b, size_t begin);
void lft_riff_chunk(lft_buf* b, const char* id, dd_view_u8 data);

/* ---- TIFF -------------------------------------------------------------------------------------------------------- */

enum
{
	LFT_TIFF_BYTE = 1,
	LFT_TIFF_ASCII = 2,
	LFT_TIFF_SHORT = 3,
	LFT_TIFF_LONG = 4,
	LFT_TIFF_RATIONAL = 5,
	LFT_TIFF_UNDEFINED = 7,
	LFT_TIFF_SRATIONAL = 10
};

/* One directory entry: its value is the bytes in small (count's worth, little-endian) or, when long.len is not zero,
   long. */
typedef struct lft_tiff_entry
{
	uint32_t tag;
	uint32_t type;
	uint32_t count;
	uint8_t small[8];
	dd_view_u8 long_value;
} lft_tiff_entry;

lft_tiff_entry lft_tag_short(uint32_t tag, uint32_t value);
lft_tiff_entry lft_tag_long(uint32_t tag, uint32_t value);
/* ASCII, the text and its terminator; the text must outlive the entry. */
lft_tiff_entry lft_tag_ascii(uint32_t tag, const char* text);
lft_tiff_entry lft_tag_rational(uint32_t tag, uint32_t numerator, uint32_t denominator);
lft_tiff_entry lft_tag_undefined(uint32_t tag, dd_view_u8 value);

typedef struct lft_tiff_entries
{
	const lft_tiff_entry* p;
	size_t len;
} lft_tiff_entries;

/* A little-endian TIFF block: IFD0's entries in the order given - which must be by tag - then, when exif.len is not
   zero, an Exif IFD the 0x8769 pointer IFD0 is given points at, and when gps.len is not zero, a GPS IFD 0x8825 points
   at. Each value over four bytes follows its directory. */
void lft_tiff(lft_buf* b, lft_tiff_entries ifd0, lft_tiff_entries exif, lft_tiff_entries gps);

/* ---- XMP, ICC, IPTC ---------------------------------------------------------------------------------------------- */

/* An XMP packet: x:xmpmeta, rdf:RDF and one rdf:Description with the attributes given - namespace declarations among
   them - and the body inside it. */
void lft_xmp_packet(lft_buf* b, const char* attributes, const char* body);

/* The 132-byte header and empty tag table of an RGB display profile with D50's illuminant, as a scanner checks one. */
void lft_icc_rgb_profile(lft_buf* b);
/* The same with a copyright tag: a textType of the text. */
void lft_icc_rgb_profile_with_copyright(lft_buf* b, const char* copyright);

/* An IPTC-IIM dataset: 0x1C, record, dataset, a two-byte length and the data. */
void lft_iptc_dataset(lft_buf* b, uint32_t record, uint32_t dataset, const char* text);

/* ---- Audio ------------------------------------------------------------------------------------------------------- */

/* A RIFF WAVE of PCM: fmt, then a data chunk of data_bytes zero bytes. */
void lft_wav(lft_buf* b, uint32_t sample_rate, uint32_t channels, uint32_t bits, uint32_t data_bytes);
/* Opens an ID3v2.3 tag; lft_id3_end patches its syncsafe size. */
size_t lft_id3_begin(lft_buf* b);
/* A text frame: ISO-8859-1 encoding, the text. */
void lft_id3_text(lft_buf* b, const char* id, const char* text);
void lft_id3_end(lft_buf* b, size_t begin);
/* count MPEG-1 Layer III frames, 128 kbit/s at 44.1 kHz, stereo: 417 bytes each, zeros after the header. */
void lft_mp3_frames(lft_buf* b, size_t count);

/* ---- A test's own memory
   ------------------------------------------------------------------------------------------ */

/* Opens the test's arena, its scratch and an allocator over the arena; one test at a time. */
void lft_begin(dd_test* t);
/* Frees them, failing the test when the arena or the scratch refused anything. */
void lft_end(dd_test* t);
dd_arena* lft_arena(void);
dd_arena* lft_scratch(void);
const dd_allocator* lft_alloc(void);
/* A pack into the test's arena: dd_pack_alloc(lft_alloc()). Its blocks need no free. */
dd_pack lft_pack(void);
/* A view of an array of views, made in the test's arena. */
typedef struct lft_views
{
	dd_view_u8* p;
	size_t len;
} lft_views;

/* ---- Bytes in the test's arena
   ------------------------------------------------------------------------------------ */

dd_view_u8 lft_bytes(const void* p, size_t n);
/* A C string's bytes, without its terminator. */
dd_view_u8 lft_str(const char* text);
/* n bytes of text, NULs and all: lft_lit("Exif\0\0", 6). */
dd_view_u8 lft_lit(const char* text, size_t n);
/* n bytes, each given as an int. */
dd_view_u8 lft_u8s(size_t n, ...);
dd_view_u8 lft_zeros(size_t n);
dd_view_u8 lft_fill(size_t n, uint32_t value);
dd_view_u8 lft_be16(uint32_t v);
dd_view_u8 lft_be24(uint32_t v);
dd_view_u8 lft_be32(uint32_t v);
dd_view_u8 lft_be64(uint64_t v);
dd_view_u8 lft_le16(uint32_t v);
dd_view_u8 lft_le32(uint32_t v);
dd_view_u8 lft_le64(uint64_t v);
/* n views, joined. */
dd_view_u8 lft_cat(size_t n, ...);
dd_view_u8 lft_join(const dd_view_u8* parts, size_t n);
/* The first n bytes, or what there is; and the bytes from at on. Views, not copies. */
dd_view_u8 lft_cut(dd_view_u8 v, size_t n);
dd_view_u8 lft_from(dd_view_u8 v, size_t at);
/* A copy the test may change, and its view. */
dd_slice_u8 lft_dup(dd_view_u8 v);
dd_view_u8 lft_view(dd_slice_u8 s);
/* Writes into a copy: big-endian 32 and 16 bits, and one byte. Nothing past its end. */
void lft_poke_be32(dd_slice_u8 s, size_t at, uint32_t v);
void lft_poke_be16(dd_slice_u8 s, size_t at, uint32_t v);
void lft_poke_le32(dd_slice_u8 s, size_t at, uint32_t v);
void lft_poke(dd_slice_u8 s, size_t at, uint32_t v);
/* A copy with one byte set. */
dd_view_u8 lft_with_byte(dd_view_u8 v, size_t at, uint32_t value);
bool lft_same(dd_view_u8 a, dd_view_u8 b);
/* Whether needle occurs in hay. */
bool lft_contains(dd_view_u8 hay, dd_view_u8 needle);
/* A number as decimal text, and n texts joined, in the test's arena. */
dd_string lft_u64_text(uint64_t v);
dd_string lft_concat(size_t n, ...);
/* n texts, as a dd_view_string in the test's arena: a legacy edit's creators or keywords. */
dd_view_string lft_strings(size_t n, ...);
/* A builder whose memory is the test's arena: lft_buf_free is not needed. */
lft_buf lft_builder(void);

/* ---- Blocks, files and fixtures
   ----------------------------------------------------------------------------------- */

/* The texts an array of refs in a block holds, compared with n expected C strings, in order. */
bool lft_texts_are(dd_test* t, const dd_block* block, dd_span refs, size_t n, ...);
bool lft_texts_are_list(dd_test* t, const dd_block* block, dd_span refs, const char* const* expected, size_t n);
/* A reader over bytes, the file kept in the test's arena. */
const dd_file_reader* lft_reader(dd_view_u8 bytes);

/* A file in memory a test reads and writes, growing in the test's arena from a copy of its first contents. It must not
   move once lft_mfile_init has run. */
typedef struct lft_mfile
{
	dd_memory_file memory;
	dd_file_reader reader;
	dd_file_writer writer;
} lft_mfile;

void lft_mfile_init(lft_mfile* f, dd_view_u8 contents);
dd_view_u8 lft_mfile_bytes(const lft_mfile* f);

/* The bytes of the fixture name in the --data folder. False, with the test skipped, when the run has no data folder;
   false, with the test failed, when it cannot read the file. */
bool lft_fixture(dd_test* t, const char* name, dd_view_u8* out);

/* ---- Scans, packets and properties, packed into the test's arena
   -------------------------------------------------- */

lf_scan_options lft_options(lf_scan_intent intent);
/* The scan's record; the test fails, and the record is zero, when the call itself fails. */
lf_scan_record lft_scan(dd_test* t, dd_view_u8 file, const lf_scan_options* options);
/* The packed scan, or null with the test failed. */
const lf_scan_parts* lft_scan_pack(dd_test* t, dd_view_u8 file, const lf_scan_options* options);
const lf_media_scan_result* lft_scan_media(dd_test* t, dd_view_u8 file, const lf_scan_options* options);
const lf_properties_result* lft_read_properties(dd_test* t, dd_view_u8 file);
/* The XMP packet lf_read_packet finds in a file, with whether the file's structure could be read. */
const lf_packet_result* lft_read_packet(dd_test* t, dd_view_u8 file);
/* The packet lf_read_packet finds in a file; empty, with the test failed, when the call fails. */
dd_view_u8 lft_packet_bytes(dd_test* t, dd_view_u8 file);

/* ---- Media scans, never null
   ---------------------------------------------------------------------------------------- */

/* The media scan of a file at intent; an empty result, with the test failed, when the call itself fails. */
const lf_media_scan_result* lft_media(dd_test* t, dd_view_u8 file, lf_scan_intent intent);
/* A text of a media scan's block. */
dd_string lft_media_text(const lf_media_scan_result* m, dd_ref ref);
/* The stream at index; an empty one when the scan found fewer, so a check fails rather than crashes. */
const lf_media_stream* lft_media_stream(const lf_media_scan_result* m, size_t index);
/* The value of the first container tag of the key, or of a stream's; empty when there is none. */
dd_string lft_media_tag(const lf_media_scan_result* m, const char* key);
dd_string lft_stream_tag(const lf_media_scan_result* m, const lf_media_stream* stream, const char* key);
/* How many container tags have the key. */
size_t lft_media_tag_count(const lf_media_scan_result* m, const char* key);
/* Whether two numbers are within a millionth of each other. */
bool lft_near(double a, double b);
/* A packet made from lft_alloc(): it needs no destroy. Null, with the test failed, when it cannot be made. */
lf_xmp_meta* lft_xmp(dd_test* t);
/* A packet parsed from text; its status says how the parse went. */
lf_xmp_meta* lft_xmp_parsed(dd_test* t, dd_string text);
/* A packet serialized, or empty where it cannot be. options may be null. */
dd_string lft_serialized(const lf_xmp_meta* meta, const lf_xmp_serialize_options* options);
/* A view of pixels, from the unsigned sizes tests count in. */
dd_image_view lft_view_of(const void* pixels, size_t stride, uint32_t width, uint32_t height, dd_pixel_format format,
                          dd_orientation orientation);
/* The text as UTF-16LE bytes, by libfiles' own conversion: a malformed sequence becomes U+FFFD; no terminator. */
dd_view_u8 lft_utf16le(const char* text);

/* ---- Still images: JPEG, PNG, WebP, XMP, ICC
   ---------------------------------------------------------------------- */

/* A JPEG marker segment, as lft_jpeg_of lays them out and lft_jpeg_segments reads them back. */
typedef struct lft_segment
{
	uint32_t marker;
	dd_view_u8 payload;
} lft_segment;

/* A JPEG of the segments given, then tables, a frame and a scan whose entropy-coded data holds a stuffed byte and a
   restart, as an encoder writes them: SOI, the segments, "tables" in a DQT, "frame" in an SOF0, "scan" in an SOS, then
   fill, 0xFF 0x00, fill, RST0, fill, EOI. fill tells one picture's data from another's: 0x11 for the default
   picture. */
dd_view_u8 lft_jpeg_of(const lft_segment* segments, size_t count, uint32_t fill);
/* The segments before a JPEG's first scan, each marker and its payload; their count, of which at most cap are
   written. */
size_t lft_jpeg_segments(dd_view_u8 jpeg, lft_segment* out, size_t cap);

/* A PNG chunk: length, type, data and CRC, the CRC damaged when damage is set; IHDR's 13 bytes at 8 bits a sample; the
   signature. */
dd_view_u8 lft_png_chunk_of(const char* type, dd_view_u8 data, bool damage);
dd_view_u8 lft_png_ihdr(uint32_t width, uint32_t height, uint32_t colour_type);
dd_view_u8 lft_png_signature(void);

/* A RIFF chunk - fourcc, little-endian size, data, a pad byte for an odd size - and a RIFF WEBP form around a body. */
dd_view_u8 lft_riff_chunk_of(const char* fourcc, dd_view_u8 data);
dd_view_u8 lft_finish_riff(dd_view_u8 body);
/* A VP8 key frame header for width by height, then 200 zeros; a VP8L header; a VP8X chunk's payload. */
dd_view_u8 lft_vp8_frame(uint32_t width, uint32_t height);
dd_view_u8 lft_vp8l_frame(uint32_t width, uint32_t height, bool alpha);
dd_view_u8 lft_vp8x(uint32_t flags, uint32_t width, uint32_t height);

/* An XMP packet of the rdf:Description given - x:xmpmeta, rdf:RDF, then it - and the APP1 payload that holds one. */
dd_view_u8 lft_xmp_packet_of(const char* description);
dd_view_u8 lft_xmp_app1(const char* description);
/* What an Ultra HDR primary's XMP says of the gain map after it, stated at length bytes. */
dd_string lft_ultra_hdr_primary_description(size_t length);
/* A gain map's own XMP, in Adobe's scheme. */
extern const char lft_gain_map_description[];
/* ISO 21496-1's APP2: its identifier, then the metadata. */
dd_view_u8 lft_iso_gain_map_app2(dd_view_u8 metadata);
/* A big-endian TIFF stream with one IFD0 orientation entry. */
dd_view_u8 lft_big_endian_orientation_tiff(uint32_t orientation);

/* An RGB display profile's 132-byte header and empty tag table; the same with a copyright tag, builders.h's text. */
dd_view_u8 lft_icc_rgb(void);
dd_view_u8 lft_icc_rgb_with_copyright(void);

/* ---- ISO base media and HEIF
   -------------------------------------------------------------------------------------- */

dd_view_u8 lft_iso_box(const char* type, dd_view_u8 payload);
dd_view_u8 lft_iso_full_box(const char* type, uint32_t version, uint32_t flags, dd_view_u8 payload);
dd_view_u8 lft_ispe(uint32_t width, uint32_t height);
/* An hvcC: chroma format 0 to 3, and the luma and chroma bit depths, 8 for builders.h's defaults. */
dd_view_u8 lft_hvcc(uint32_t chroma, uint32_t luma_bits, uint32_t chroma_bits);

enum
{
	LFT_HEIF_MAX = 16
};

/* One item of a HEIF built by lft_make_heif: its id and type - four characters, "XMP" the older XMP item's, whose
   fourth is its NUL - its data - in the mdat or, in_idat, in the idat - split over extents, its properties by ipco
   index from 1, each essential or not, and an iloc offset that overrides where its data lies. */
typedef struct lft_heif_item
{
	uint32_t id;
	const char* type;
	dd_view_u8 data;
	bool hidden;
	const char* content_type;
	const char* content_encoding;
	bool in_idat;
	size_t extents;
	uint32_t property_index[LFT_HEIF_MAX];
	bool property_essential[LFT_HEIF_MAX];
	size_t property_count;
	bool has_idat_offset;
	uint32_t idat_offset;
} lft_heif_item;

typedef struct lft_heif_reference
{
	const char* type;
	uint32_t from;
	uint32_t to[LFT_HEIF_MAX];
	size_t to_count;
} lft_heif_reference;

/* A HEIF file as lft_make_heif lays it out: ftyp, boxes before the meta box, the meta box - hdlr, pitm, iinf, iloc,
   iprp, iref, idat, then meta_boxes - and the mdat, after it or before it, then after_mdat. iloc version 0 has no
   construction method, 2 has four-byte item ids; without bases each extent's offset is from the start of the file. */
typedef struct lft_heif_spec
{
	const char* major;
	const char* brands[LFT_HEIF_MAX];
	size_t brand_count;
	uint32_t primary;
	dd_view_u8 properties[2 * LFT_HEIF_MAX];
	size_t property_count;
	lft_heif_item items[LFT_HEIF_MAX];
	size_t item_count;
	lft_heif_reference references[LFT_HEIF_MAX];
	size_t reference_count;
	dd_view_u8 meta_boxes[LFT_HEIF_MAX];
	size_t meta_box_count;
	dd_view_u8 before_meta;
	dd_view_u8 after_mdat;
	bool mdat_first;
	bool large_meta_header;
	bool mdat_to_end;
	uint32_t iloc_version;
	bool iloc_bases;
} lft_heif_spec;

/* builders.h's defaults: "heic" with brands mif1 and heic, primary item 1, iloc version 1 with bases. */
void lft_heif_spec_init(lft_heif_spec* s);
/* Adds a property box; returns its ipco index, from 1. */
uint32_t lft_heif_add_property(lft_heif_spec* s, dd_view_u8 box);
/* Adds an item; returns it, to give properties. */
lft_heif_item* lft_heif_add_item(lft_heif_spec* s, lft_heif_item item);
void lft_heif_item_property(lft_heif_item* item, uint32_t index, bool essential);
/* A reference of type from one item to n others (uint32_t ids). */
lft_heif_reference* lft_heif_add_reference(lft_heif_spec* s, const char* type, uint32_t from, size_t n, ...);
/* An image item of 32 bytes of 0x55; an Exif item with the offset header, "Exif\0\0" and a big-endian TIFF of the
   orientation; a mime item of the content type and text. */
lft_heif_item lft_image_item(uint32_t id, const char* type);
lft_heif_item lft_exif_item(uint32_t id, uint32_t orientation);
lft_heif_item lft_mime_item(uint32_t id, const char* content_type, const char* text);
/* A HEVC still: one image of 640 x 480, 4:2:0 - item 1, hvc1, ispe and an essential hvcC - with n extra properties
   after them, each of the item's, not essential. */
void lft_simple_heic(lft_heif_spec* s, size_t n_extra, const dd_view_u8* extra);
dd_view_u8 lft_make_heif_meta(const lft_heif_spec* s, uint32_t mdat_payload);
dd_view_u8 lft_make_heif(const lft_heif_spec* s);

/* ---- JPEG XL
   ------------------------------------------------------------------------------------------------------- */

/* Bits written least significant first, as a JPEG XL codestream holds them, in the test's arena. */
typedef struct lft_bits
{
	lft_buf b;
	size_t bits;
} lft_bits;

void lft_bits_init(lft_bits* w);
void lft_bits_put(lft_bits* w, uint64_t value, uint32_t count);
void lft_bits_pad(lft_bits* w);
dd_view_u8 lft_bits_view(const lft_bits* w);

/* A codestream's header as lft_codestream writes it: builders.h's jxl_header. */
typedef struct lft_jxl_header
{
	uint32_t width;
	uint32_t height;
	uint32_t orientation;
	bool grey;
	bool alpha;
	bool premultiplied;
	bool small;
	/* Alpha channels with names of name_length bytes, in place of the one alpha says. */
	uint32_t named_channels;
	uint32_t name_length;
} lft_jxl_header;

/* 64 x 48, orientation 1, names of 48 bytes. */
lft_jxl_header lft_jxl_header_default(void);
/* A codestream: its signature, size header, image metadata and transform data, then 48 bytes of 0x5A standing for the
   frames. */
dd_view_u8 lft_codestream(const lft_jxl_header* h);
dd_view_u8 lft_jxl_signature(void);
dd_view_u8 lft_jxl_ftyp(void);
dd_view_u8 lft_jxlp(uint32_t index, bool last, dd_view_u8 part);
/* A stand-in for Brotli: "brob" holding the type, "Z", then the bytes as they are; and the decompressor that undoes it,
   with lf_brotli_decompressor's signature. */
dd_view_u8 lft_brob(const char* type, dd_view_u8 contents);
bool lft_fake_brotli(void* ctx, dd_view_u8 compressed, dd_string box_type, size_t max_size, dd_arena* arena,
                     dd_view_u8* out);
lf_scan_limits lft_with_brotli(void);
/* A container: the signature box, ftyp, then n boxes. */
dd_view_u8 lft_container(size_t n, ...);

/* ---- Codec headers: bits most significant first, and NAL units --------------------------------------------------- */

/* Bits written most significant first, as video and audio codec headers hold them, in the test's arena. */
typedef struct lft_msb
{
	lft_buf b;
	size_t count;
} lft_msb;

lft_msb lft_msb_begin(void);
/* The low n bits of value, the highest first. */
void lft_msb_put(lft_msb* w, uint64_t value, uint32_t n);
/* An unsigned Exp-Golomb code: ue(v). */
void lft_msb_ue(lft_msb* w, uint32_t value);
/* Zeros to the next byte. */
void lft_msb_align(lft_msb* w);
/* rbsp_trailing_bits: a one, then zeros to the next byte. */
void lft_msb_trailing(lft_msb* w);
dd_view_u8 lft_msb_view(const lft_msb* w);
/* A NAL unit after a four-byte start code, with emulation prevention bytes put in. */
dd_view_u8 lft_annexb(dd_view_u8 nal);

/* ---- Audio: ID3, MPEG audio, FLAC, Vorbis comments, AIFF
   ---------------------------------------------------------- */

/* A frame: its size syncsafe in ID3v2.4 unless plain_size, as iTunes wrote some, plain in ID3v2.3, and 24 bits in
   ID3v2.2, which has no flags. */
dd_view_u8 lft_id3_frame(uint32_t version, const char* id, dd_view_u8 body, uint32_t flags, bool plain_size);
/* A text frame in Latin-1. */
dd_view_u8 lft_id3_text_frame(uint32_t version, const char* id, const char* text);
/* A PRIV frame - PRV in ID3v2.2 - of an owner and its data. */
dd_view_u8 lft_id3_private_frame(uint32_t version, const char* owner, dd_view_u8 data, uint32_t flags);
/* A tag of frames and padding; its header's flags: 0x80 unsynchronisation, 0x40 an extended header, 0x10 a footer. */
dd_view_u8 lft_id3_tag(uint32_t version, const dd_view_u8* frames, size_t count, size_t padding, uint32_t flags);
/* The same, the frames given after their count. */
dd_view_u8 lft_id3_tag_of(uint32_t version, size_t padding, uint32_t flags, size_t count, ...);
/* The bytes with an 0x00 after each 0xFF, as ID3 unsynchronisation stores them. */
dd_view_u8 lft_unsynchronised(dd_view_u8 in);
/* A zlib stream that stores its data uncompressed in one block. */
dd_view_u8 lft_zlib_stored_block(dd_view_u8 data);
/* An ID3v2.3 frame compressed as its flags say: the inflated size, then a zlib stream. */
dd_view_u8 lft_id3_compressed_frame(const char* id, dd_view_u8 data);

/* MPEG-1 Layer III at 128 kbit/s and 48 kHz, joint stereo: 384 bytes and 1152 samples a frame. */
static const uint32_t LFT_MP3_FRAME_HEADER = 0xFFFB9440u;
enum
{
	LFT_MP3_FRAME_SIZE = 384
};
dd_view_u8 lft_mpeg_frames(size_t count);

dd_view_u8 lft_flac_streaminfo(uint32_t rate, uint32_t channels, uint32_t bits, uint64_t total);
dd_view_u8 lft_flac_block(uint32_t type, dd_view_u8 data, bool last);
/* A Vorbis comment block's body: the vendor - "libfiles test" when null - then the fields. */
dd_view_u8 lft_vorbis_comment_block(const char* const* fields, size_t count, const char* vendor);

dd_view_u8 lft_aiff_chunk(const char* id, dd_view_u8 payload);
dd_view_u8 lft_aiff_form(const char* type, const dd_view_u8* chunks, size_t count);
/* The COMM chunk: channels, sample frames, sample size, and the rate as an 80-bit extended number. */
dd_view_u8 lft_aiff_comm(uint32_t channels, uint32_t frames, uint32_t bits, double rate);
/* The toolkit's packet chunk: APPL signed "XMP ". */
dd_view_u8 lft_aiff_xmp_chunk(const char* packet);

/* ---- ICC profiles: the corpus the listing is held to
   -------------------------------------------------------------- */

/* A tag's payload starts with its type and four reserved bytes. */
dd_view_u8 lft_icc_typed(uint32_t type);
/* A textDescriptionType of len bytes and a terminator, its count the length and terminator unless count is given (not
   0xFFFFFFFF). */
dd_view_u8 lft_icc_desc(const char* text, size_t len, uint32_t count);
dd_view_u8 lft_icc_text(const char* value, size_t len, bool terminated);
/* A multiLocalizedUnicodeType: one record per text, each UTF-16BE of the given units, at offsets from the start of the
   tag. */
dd_view_u8 lft_icc_mluc(const uint16_t* const* texts, const size_t* lengths, size_t count, uint32_t record_size);
dd_view_u8 lft_icc_xyz(double x, double y, double z);
dd_view_u8 lft_icc_curve(const uint16_t* points, size_t count);
dd_view_u8 lft_icc_parametric(uint32_t function, const double* parameters, size_t count);
dd_view_u8 lft_icc_opaque(uint32_t type, size_t size, uint32_t seed);

/* A profile's header fields, with the defaults lft_icc_header_default gives. */
typedef struct lft_icc_header
{
	uint32_t cmm;
	uint32_t version;
	uint32_t device_class;
	uint32_t colour_space;
	uint32_t connection_space;
	uint32_t created[6];
	uint32_t signature;
	uint32_t platform;
	uint32_t flags;
	uint32_t manufacturer;
	uint32_t model;
	uint64_t attributes;
	uint32_t intent;
	double illuminant[3];
	uint32_t creator;
} lft_icc_header;

/* A tag: its signature and payload, or - shares not -1 - an earlier tag's region, by its index. */
typedef struct lft_icc_tag
{
	uint32_t signature;
	dd_view_u8 payload;
	int32_t shares;
} lft_icc_tag;

lft_icc_header lft_icc_header_default(void);
/* A profile laid out as the spec has it: the header, the tag count and directory, then the payloads, each on a
   four-byte boundary, with the size field the profile's length. */
dd_view_u8 lft_icc_profile(const lft_icc_header* h, const lft_icc_tag* tags, size_t count);
/* Where a profile's directory entry starts. */
size_t lft_icc_entry(size_t index);
/* The corpus: each profile takes a branch of the reader or of the descriptions. */
lft_views lft_icc_profiles(void);
/* Display P3 as the corpus has it, whose colours move; sRGB as its IEC colorants and parametric curve state it, whose
   do not. */
dd_view_u8 lft_icc_display_p3(void);
dd_view_u8 lft_icc_srgb_parametric(void);
/* A tag larger than the listing reads, in a profile large enough to hold it. */
dd_view_u8 lft_icc_oversized(void);
/* The profile whole; cut short; cut short with its size field following; with one byte inverted and one incremented. */
lft_views lft_icc_variants(dd_view_u8 profile, size_t parts);

/* ---- Interrupted writes
   ------------------------------------------------------------------------------------------- */

/* One write a recording took: where, what, and how many flushes came before it. */
typedef struct lft_write_record
{
	uint64_t offset;
	dd_view_u8 data;
	uint32_t flushes_before;
} lft_write_record;

/* A live file in the test's arena, recording each write and the flushes before it. Its reader and writer point back at
   it, so it must not move once lft_recording_init has run. */
typedef struct lft_recording
{
	lft_buf file;
	lft_write_record* writes;
	size_t write_count;
	size_t write_cap;
	uint32_t flushes;
	dd_file_reader reader;
	dd_file_writer writer;
} lft_recording;

void lft_recording_init(lft_recording* r, dd_view_u8 original);
dd_view_u8 lft_recording_bytes(const lft_recording* r);
/* Lays a write over a file being built, growing it with zeros to reach it. */
void lft_apply_write(lft_buf* file, const lft_write_record* w);
/* Every file an interruption could leave: each flushed step whole, and any subset of the next; the finished file last.
   Empty when a step holds more than twelve writes. */
lft_views lft_interrupted_states(dd_view_u8 original, const lft_write_record* writes, size_t count);
/* Every file an interruption could leave when the plan is patched into original where it lies; empty when the plan is
   not a patch. */
lft_views lft_patch_states(dd_test* t, dd_view_u8 original, const lf_write_plan* plan);

/* ---- The round trip every writable format is held to
   -------------------------------------------------------------- */

/* The fields a file's own blocks may hold as lft_every_edit wrote them, as bits. */
typedef enum lft_field
{
	LFT_FIELD_TITLE = 1 << 0,
	LFT_FIELD_DESCRIPTION = 1 << 1,
	LFT_FIELD_COPYRIGHT = 1 << 2,
	LFT_FIELD_CREATORS = 1 << 3,
	LFT_FIELD_ARTIST = 1 << 4,
	LFT_FIELD_KEYWORDS = 1 << 5,
	LFT_FIELD_RATING = 1 << 6,
	LFT_FIELD_TAKEN = 1 << 7,
	LFT_FIELD_DIGITIZED = 1 << 8,
	LFT_FIELD_RECORDED = 1 << 9,
	LFT_FIELD_YEAR = 1 << 10,
	LFT_FIELD_LOCATION = 1 << 11,
	LFT_FIELD_ORIENTATION = 1 << 12,
	LFT_FIELD_CITY = 1 << 13,
	LFT_FIELD_STATE = 1 << 14,
	LFT_FIELD_COUNTRY = 1 << 15,
	LFT_FIELD_CREDIT = 1 << 16,
	LFT_FIELD_SOURCE = 1 << 17,
	LFT_FIELD_ALBUM = 1 << 18,
	LFT_FIELD_ALBUM_ARTIST = 1 << 19,
	LFT_FIELD_GENRE = 1 << 20,
	LFT_FIELD_COMMENT = 1 << 21,
	LFT_FIELD_TRACK = 1 << 22,
	LFT_FIELD_DISC = 1 << 23
} lft_field;

/* The edits every writer is given, one of each kind a legacy edit has. Their text is static. */
lf_legacy_edits lft_every_edit(void);

/* The file each way of writing every edit gave: rewritten in one pass, and patched where it lies when the plan allows
   it; error says why the plan was refused. */
typedef struct lft_round_trip
{
	dd_view_u8 rewritten;
	dd_view_u8 patched;
	bool has_patched;
	dd_string error;
} lft_round_trip;

lft_round_trip lft_write_every_edit(dd_test* t, dd_view_u8 original, const lf_xmp_meta* packet);
/* The fields a file's own blocks hold as lft_every_edit wrote them: a recording's container tags, or a still's EXIF -
   its TIFF directories, else its EXIF block - with its IPTC over it. The packet is not read. */
uint32_t lft_fields_held(dd_test* t, dd_view_u8 file);
/* The fields' names, comma-separated, in the test's arena. */
dd_string lft_describe_fields(uint32_t fields);
/* Why a file does not scan whole; empty when it does. */
dd_string lft_scan_fault(dd_test* t, dd_view_u8 file);
/* Writes every edit to the file, both ways, and checks that its own blocks hold exactly the fields kept - no fewer, and
   none read back as something else - and that the file's properties take the packet's title over its own. The file must
   scan whole, before and after. label names the case in a failure. */
void lft_check_round_trip(dd_test* t, const char* label, dd_view_u8 original, uint32_t kept);

#endif
