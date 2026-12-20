// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Editing the metadata photos hold outside their XMP packet: EXIF directories, IPTC-IIM
// datasets and Photoshop image resources, and the mapping from a semantic edit onto them. Shared by
// the JPEG, TIFF and PSD writers.

#ifndef LF_LEGACY_INTERNAL_H
#define LF_LEGACY_INTERNAL_H

#include "date_internal.h"
#include "lf_base.h"
#include "lf_file.h"
#include "text_internal.h"
#include "tiff_internal.h"
#include "write_internal.h"

#include "libfiles/write.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* MD5 (RFC 1321) of data, as 16 bytes. Photoshop stores the MD5 of the IPTC block beside it. */
void lf_md5(dd_view_u8 data, uint8_t digest[16]);

/* ---- The TIFF stream editor
   ----------------------------------------------------------------------------------------- */

/* The directories of a TIFF stream the editor reads and writes: the IFD0 the header points to, and the Exif, GPS and
   Interoperability directories its pointers lead to. */
typedef enum lf_tiff_directory
{
	LF_TIFF_DIRECTORY_IFD0,
	LF_TIFF_DIRECTORY_EXIF,
	LF_TIFF_DIRECTORY_GPS,
	LF_TIFF_DIRECTORY_INTEROPERABILITY,
} lf_tiff_directory;

enum
{
	LF_TIFF_DIRECTORY_COUNT = 4
};

/* A numerator over a denominator, as a TIFF rational is written. */
typedef struct lf_rational
{
	uint32_t numerator;
	uint32_t denominator;
} lf_rational;

/* One twelve-byte entry of a directory, as read. */
typedef struct lf_tiff_entry
{
	uint16_t tag;
	uint16_t type;
	uint32_t count;
	uint8_t value[4];
	/* Where the entry lies in the stream. */
	uint64_t at;
} lf_tiff_entry;

/* One directory as read: where it lies, its entries in file order, and the link to the next directory. */
typedef struct lf_tiff_ifd
{
	bool present;
	uint64_t offset;
	lf_tiff_entry* entries;
	size_t count;
	uint32_t next;
} lf_tiff_ifd;

/* An edit to one entry, keyed by its directory and tag: a value to write, or a removal. */
typedef struct lf_tiff_edit
{
	uint32_t directory;
	uint16_t tag;
	bool remove;
	uint16_t type;
	uint32_t count;
	dd_view_u8 value;
} lf_tiff_edit;

/* A TIFF stream - a whole TIFF file, or the EXIF block of a JPEG or PSD - edited without moving anything it already
   holds. A changed value is written where it lies when it fits; what does not fit, and any directory that gains or
   loses an entry, is appended at the end, and the pointer to it is repointed. Every offset already in the stream, a
   MakerNote's included, stays valid. An editor is an instance: its entries and edits live in the arena it was opened
   in. */
typedef struct lf_tiff_editor
{
	dd_arena* arena;
	bool little_endian;
	uint64_t size;
	lf_tiff_ifd ifds[LF_TIFF_DIRECTORY_COUNT];
	lf_tiff_edit* edits;
	size_t edit_count;
	size_t edit_cap;
	/* Why an import or a change list was refused: null when none, and when the arena or a read failed. */
	const char* refusal;
} lf_tiff_editor;

/* Reads the header and the IFD0, Exif and GPS directories into the editor. False if the stream is not classic TIFF or
   IFD0 cannot be read. */
bool lf_tiff_editor_open(lf_tiff_editor* e, lf_file* f, dd_arena* arena);

/* A stream with an empty IFD0, for a file that has no EXIF yet, in arena. */
dd_view_u8 lf_tiff_editor_empty_stream(dd_arena* arena);

bool lf_tiff_editor_has(const lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag);

/* Where a value lies in the stream as read: inline in its entry or out of line. False for one that would lie over the
   header or a directory, as only a damaged entry says. */
bool lf_tiff_editor_value_range(const lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag, lf_byte_range* out);

/* The value as the stream stores it, in its byte order. */
void lf_tiff_editor_set(lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag, uint16_t type, uint32_t count,
                        dd_view_u8 value);
void lf_tiff_editor_set_ascii(lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag, dd_string text);
void lf_tiff_editor_set_short(lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag, uint16_t value);
void lf_tiff_editor_set_long(lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag, uint32_t value);
void lf_tiff_editor_set_rationals(lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag, const lf_rational* values,
                                  size_t count);
void lf_tiff_editor_remove(lf_tiff_editor* e, lf_tiff_directory d, uint16_t tag);

/* Copies descriptive fields through the shared TIFF parser, not pixel-layout fields. Values change byte order where
   needed; opaque maker-note bytes remain untouched. False when the source's metadata cannot be kept whole: refusal then
   holds the parser's reason. */
bool lf_tiff_editor_import_metadata(lf_tiff_editor* e, lf_file* source, bool include_orientation);

bool lf_tiff_editor_changed(const lf_tiff_editor* e);

/* The edits as replacements of the stream, in arena. What is appended is one insertion at stream_size. An empty list
   with refusal set is a change the editor refuses, with its reason; an empty list with the arena failed is an
   allocation it refused. */
lf_replacement_list lf_tiff_editor_changes(lf_tiff_editor* e, uint64_t stream_size, dd_arena* arena);

/* The block with the changes made: what lf_tiff_editor_changes returned for it, applied in memory, in arena. */
dd_view_u8 lf_apply_changes(dd_view_u8 block, lf_replacement_list changes, dd_arena* arena);

/* ---- IPTC-IIM datasets and Photoshop image resources
   ----------------------------------------------------------------- */

/* One IPTC-IIM dataset. Its data is a view into the block it was read from, or into the arena it was copied to. */
typedef struct lf_iptc_dataset
{
	uint8_t record;
	uint8_t number;
	dd_view_u8 data;
} lf_iptc_dataset;

typedef struct lf_iptc_dataset_list
{
	lf_iptc_dataset* p;
	size_t len;
	size_t cap;
} lf_iptc_dataset_list;

/* The datasets of an IPTC block, in order, in arena. Unreadable trailing bytes end the list. */
bool lf_parse_iptc(dd_view_u8 block, dd_arena* arena, lf_iptc_dataset_list* out);
dd_view_u8 lf_serialize_iptc(const lf_iptc_dataset_list* datasets, dd_arena* arena);

/* One Photoshop image resource, its name kept as stored. */
typedef struct lf_photoshop_resource
{
	uint16_t id;
	/* The Pascal string with its padding. */
	dd_view_u8 name;
	dd_view_u8 data;
	/* Where the data starts in the block it was read from. */
	size_t data_offset;
} lf_photoshop_resource;

typedef struct lf_photoshop_resource_list
{
	lf_photoshop_resource* p;
	size_t len;
	size_t cap;
} lf_photoshop_resource_list;

/* False when the resources are malformed; what was read before the fault is kept. The resources live in arena. */
bool lf_read_photoshop_resources(dd_view_u8 block, dd_arena* arena, lf_photoshop_resource_list* out);

/* Photoshop image resources split as lf_parse_photoshop_resources splits them: IPTC, XMP, EXIF and the ICC profile as
   views of resources, each from the first resource of its kind that holds anything, and the rest, except the IPTC
   digest, copied into arena. well_formed is false where the resources were malformed, keeping what was read before the
   fault. */
typedef struct lf_photoshop_parts
{
	dd_view_u8 exif;
	dd_view_u8 xmp;
	dd_view_u8 iptc;
	dd_view_u8 icc;
	dd_view_u8 photoshop;
	bool well_formed;
} lf_photoshop_parts;

void lf_split_photoshop_resources(dd_view_u8 resources, bool has_photoshop_signature, dd_arena* arena,
                                  lf_photoshop_parts* out);
dd_view_u8 lf_serialize_photoshop_resources(const lf_photoshop_resource_list* resources, dd_arena* arena);

/* The resource with an id that the scans read and an edit changes: the first that holds anything, else the first. Null
   when there is none. */
lf_photoshop_resource* lf_find_photoshop_resource(lf_photoshop_resource_list* resources, uint16_t id);

/* Sets the IPTC resource and the MD5 digest Adobe readers check it against. */
bool lf_set_iptc_resources(lf_photoshop_resource_list* resources, dd_view_u8 iptc, dd_arena* arena);

/* ---- The photo's legacy blocks
   ---------------------------------------------------------------------------------------- */

/* What a photo's legacy blocks become after an edit. A caller sets exif to the editor it opened, leaves iptc unset when
   the block does not change, and sets windows_tags true unless the block has to keep its size. */
typedef struct lf_photo_legacy
{
	/* The EXIF edits; for a TIFF file, the file's own directories. */
	lf_tiff_editor* exif;
	/* The IPTC block, set when it changes. Unset means the file gains none. */
	bool has_iptc;
	dd_view_u8 iptc;
	/* Whether Windows' own tags - XPTitle, XPSubject, XPComment, XPKeywords - are written beside the fields they
	   repeat: a block that has to keep its size can have room for a field and none for Windows' tag beside it. */
	bool windows_tags;
} lf_photo_legacy;

/* Writes the edit's fields into the EXIF editor and, unless the file must not carry IPTC, into the IPTC block, creating
   one when a field it holds is written. existing_iptc is the file's block. */
void lf_apply_photo_legacy(const lf_legacy_edits* edits, dd_view_u8 existing_iptc, bool allow_iptc, dd_arena* arena,
                           lf_photo_legacy* out);

/* True when the edit sets a field EXIF holds. */
bool lf_touches_exif(const lf_legacy_edits* edits);

/* True when the edit sets a field EXIF holds besides Windows' own title and comment, so that an EXIF the writer cannot
   edit fails the edit. A title or comment alone leaves such an EXIF as it is, for the packet to hold. */
bool lf_needs_exif(const lf_legacy_edits* edits);

/* True when the edit sets a field IPTC holds. */
bool lf_touches_iptc(const lf_legacy_edits* edits);

#ifdef __cplusplus
}
#endif

#endif
