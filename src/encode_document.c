// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The native document encoders' framework, and BMP's, which needs no codec; a document's JPEG, and one image's
// PNG and JPEG, through the public encoders. A file is made whole in scratch and written to the caller's writer only
// once it is made, so a failed or cancelled encode never touches it. Encoders consume libfiles' row and document types;
// they never flatten a native document through a display BGRA image merely to make an output fit. The PNG, GIF and TIFF
// documents are the fenced adapters encode_document_png.c, encode_document_gif.c and encode_document_tiff.c.

#include "encode_document_internal.h"

#include "legacy.h"
#include "lf_file.h"
#include "pixels_internal.h"
#include "tiff_internal.h"
#include "write_internal.h"
#include "xmp_internal.h"

#include "libfiles/document.h"
#include "libfiles/encode.h"
#include "libfiles/exif.h"
#include "libfiles/identify.h"
#include "libfiles/pixels.h"
#include "libfiles/version.h"
#include "libfiles/xmp.h"

#include <stdint.h>
#include <string.h>

/* The largest width or height a BMP header's signed fields hold. */
static const uint32_t doc_int32_limit = 0x7fffffffu;

/* ---- The helpers the formats share
   ----------------------------------------------------------------------------------- */

const char* lf_doc_join(dd_arena* arena, const char* prefix, dd_string text)
{
	const size_t prefix_len = strlen(prefix);
	size_t size;
	dd_slice_u8 s;

	if (!dd_add_size(prefix_len, text.len, &size) || !dd_add_size(size, 1, &size))
	{
		return prefix;
	}
	s = dd_arena_bytes(arena, size);
	if (s.p == NULL)
	{
		return prefix;
	}
	memcpy(s.p, prefix, prefix_len);
	if (text.len != 0)
	{
		memcpy(s.p + prefix_len, text.p, text.len);
	}
	s.p[prefix_len + text.len] = 0;
	return (const char*)s.p;
}

dd_view_u8 lf_doc_metadata_block(const lf_decoded_document* document, lf_document_metadata kind)
{
	dd_view_u8 result = dd_view_u8_make(NULL, 0);
	size_t i;

	for (i = 0; i < document->metadata.len; ++i)
	{
		if (document->metadata.p[i].kind == kind)
		{
			result = document->metadata.p[i].bytes;
		}
	}
	return result;
}

lf_embedded_metadata lf_doc_embedded(const lf_decoded_document* document)
{
	const size_t signature = sizeof lf_encode_photoshop_signature;
	lf_embedded_metadata result;

	memset(&result, 0, sizeof result);
	result.exif = lf_doc_metadata_block(document, LF_DOCUMENT_METADATA_EXIF);
	result.xmp = lf_doc_metadata_block(document, LF_DOCUMENT_METADATA_XMP);
	result.iptc = lf_doc_metadata_block(document, LF_DOCUMENT_METADATA_IPTC);
	result.icc = lf_doc_metadata_block(document, LF_DOCUMENT_METADATA_ICC);
	if (result.icc.len == 0)
	{
		result.icc = lf_doc_metadata_block(document, LF_DOCUMENT_METADATA_SOURCE_ICC);
	}
	result.photoshop = lf_doc_metadata_block(document, LF_DOCUMENT_METADATA_PHOTOSHOP);
	/* JPEG decoders retain a complete Photoshop APP13 block as opaque metadata. It must not be mistaken for raw
	   IPTC-IIM and wrapped a second time by the JPEG encoder. */
	if (result.photoshop.len == 0 && result.iptc.len >= signature &&
	    memcmp(result.iptc.p, lf_encode_photoshop_signature, signature) == 0)
	{
		result.photoshop = result.iptc;
		result.iptc = dd_view_u8_make(NULL, 0);
	}
	return result;
}

static dd_view_u8 doc_comment_block(const lf_decoded_document* document)
{
	return lf_doc_metadata_block(document, LF_DOCUMENT_METADATA_COMMENT);
}

/* Sets one number of an XMP packet where the packet already states it. */
static void doc_xmp_set_number(lf_xmp_meta* packet, dd_string ns, const char* name, uint32_t value, bool* changed)
{
	uint8_t digits[16];
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make(digits, sizeof digits));

	if (!lf_xmp_exists(packet, ns, dd_string_cstr(name)))
	{
		return;
	}
	lf_string_buf_add_u64(&b, value);
	(void)lf_xmp_set_property(packet, ns, dd_string_cstr(name), lf_string_buf_text(&b), 0);
	*changed = true;
}

/* The EXIF block, after its signature, with its orientation and pixel dimensions brought up to date and its stale
   thumbnail unlinked. The copy goes in the arena. False, with why set, when the block cannot be made to say it. */
static bool doc_normalize_exif(lf_doc_job* j, dd_view_u8* exif, uint32_t width, uint32_t height, const char** why)
{
	const size_t offset = lf_is_exif_signature(*exif) ? sizeof lf_encode_exif_signature : 0;
	dd_view_u8 original;
	lf_file file;
	lf_tiff_editor editor;
	lf_replacement_list changes;
	dd_view_u8 normalized;
	dd_slice_u8 joined;

	if (exif->len <= offset)
	{
		*why = "EXIF metadata is empty after its signature";
		return false;
	}
	original = lf_view_u8_from(*exif, offset);
	lf_file_init_memory(&file, original);
	if (!lf_tiff_editor_open(&editor, &file, j->arena))
	{
		*why = "EXIF metadata cannot be normalized after an upright edit";
		return false;
	}
	if (lf_tiff_editor_has(&editor, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_ORIENTATION))
	{
		lf_tiff_editor_set_short(&editor, LF_TIFF_DIRECTORY_IFD0, LF_TIFF_TAG_ORIENTATION, 1);
	}
	if (lf_tiff_editor_has(&editor, LF_TIFF_DIRECTORY_EXIF, LF_TIFF_TAG_PIXEL_X_DIMENSION))
	{
		lf_tiff_editor_set_long(&editor, LF_TIFF_DIRECTORY_EXIF, LF_TIFF_TAG_PIXEL_X_DIMENSION, width);
	}
	if (lf_tiff_editor_has(&editor, LF_TIFF_DIRECTORY_EXIF, LF_TIFF_TAG_PIXEL_Y_DIMENSION))
	{
		lf_tiff_editor_set_long(&editor, LF_TIFF_DIRECTORY_EXIF, LF_TIFF_TAG_PIXEL_Y_DIMENSION, height);
	}
	changes = lf_tiff_editor_changes(&editor, original.len, j->arena);
	if (editor.refusal != NULL)
	{
		*why = editor.refusal;
		return false;
	}
	normalized = lf_apply_changes(original, changes, j->arena);
	/* The signature and the normalized stream, joined in one copy the thumbnail is unlinked in. */
	joined = dd_arena_bytes(j->arena, offset + normalized.len);
	if (j->arena->failed || joined.p == NULL)
	{
		*why = "out of memory";
		return false;
	}
	if (offset != 0)
	{
		memcpy(joined.p, exif->p, offset);
	}
	if (normalized.len != 0)
	{
		memcpy(joined.p + offset, normalized.p, normalized.len);
	}
	if (!lf_unlink_exif_thumbnail(lf_slice_u8_sub(joined, offset, normalized.len)))
	{
		*why = "the stale EXIF thumbnail cannot be removed after an upright edit";
		return false;
	}
	*exif = lf_slice_u8_view(joined);
	return true;
}

/* The XMP packet with its orientation and dimensions set where it states them, serialized into the arena when anything
   changed. The packet is made in the arena too. */
static bool doc_normalize_xmp(lf_doc_job* j, dd_view_u8* xmp, uint32_t width, uint32_t height, const char** why)
{
	const dd_allocator packet_memory = lf_arena_allocator(j->arena);
	lf_xmp_meta* packet = NULL;
	lf_xmp_serialize_options options;
	dd_string text = dd_string_make(NULL, 0);
	dd_error error;
	bool changed = false;
	bool ok = true;

	if (lf_xmp_meta_create(&packet_memory, &packet) != DD_OK)
	{
		*why = "out of memory";
		return false;
	}
	(void)lf_xmp_meta_parse(packet, dd_string_make(xmp->p, xmp->len));

	doc_xmp_set_number(packet, LF_XMP_NS_TIFF, "Orientation", 1, &changed);
	doc_xmp_set_number(packet, LF_XMP_NS_TIFF, "ImageWidth", width, &changed);
	doc_xmp_set_number(packet, LF_XMP_NS_TIFF, "ImageLength", height, &changed);
	doc_xmp_set_number(packet, LF_XMP_NS_EXIF, "PixelXDimension", width, &changed);
	doc_xmp_set_number(packet, LF_XMP_NS_EXIF, "PixelYDimension", height, &changed);

	error = lf_xmp_meta_status(packet);
	if (error.status != DD_OK)
	{
		*why = lf_doc_join(j->arena, "XMP orientation cannot be normalized: ", dd_string_cstr(error.text));
		ok = false;
	}
	else if (changed)
	{
		memset(&options, 0, sizeof options);
		memset(&error, 0, sizeof error);
		if (lf_toolkit_serialize(packet, &options, j->arena, &text, &error))
		{
			*xmp = dd_string_bytes(text);
		}
		else
		{
			*why = lf_doc_join(j->arena, "XMP orientation cannot be normalized: ", dd_string_cstr(error.text));
			ok = false;
		}
	}
	lf_xmp_meta_destroy(packet, &packet_memory);
	return ok;
}

bool lf_doc_normalize_metadata(lf_doc_job* j, lf_embedded_metadata* metadata, bool reset, uint32_t width,
                               uint32_t height, const char** why)
{
	if (!reset)
	{
		return true;
	}
	if (metadata->exif.len != 0 && !doc_normalize_exif(j, &metadata->exif, width, height, why))
	{
		return false;
	}
	return metadata->xmp.len == 0 || doc_normalize_xmp(j, &metadata->xmp, width, height, why);
}

dd_view_u8 lf_doc_tiff_photoshop(dd_arena* arena, const lf_embedded_metadata* metadata)
{
	static const uint8_t iptc_head[4] = {'8', 'B', 'I', 'M'};
	const size_t signature = sizeof lf_encode_photoshop_signature;
	dd_view_u8 opaque = metadata->photoshop;
	lf_byte_list result = {NULL, 0, 0};

	if (opaque.len >= signature && memcmp(opaque.p, lf_encode_photoshop_signature, signature) == 0)
	{
		opaque = lf_view_u8_from(opaque, signature);
	}
	lf_byte_list_put(arena, &result, opaque);
	if (metadata->iptc.len != 0)
	{
		const size_t size = metadata->iptc.len;
		uint8_t head[12];

		memcpy(head, iptc_head, sizeof iptc_head);
		head[4] = 4;
		head[5] = 0;
		head[6] = 0;
		head[7] = 0;
		head[8] = (uint8_t)(size >> 24);
		head[9] = (uint8_t)(size >> 16);
		head[10] = (uint8_t)(size >> 8);
		head[11] = (uint8_t)size;
		lf_byte_list_put(arena, &result, lf_view_u8_make(head, sizeof head));
		lf_byte_list_put(arena, &result, metadata->iptc);
		if ((size & 1) != 0)
		{
			lf_byte_list_put_u8(arena, &result, 0);
		}
	}
	return lf_byte_list_view(&result);
}

uint32_t lf_doc_resolution_x(const lf_decoded_document* document, const lf_document_encode_options* options)
{
	return document->info.has_resolution != 0 ? document->info.pixels_per_meter_x : options->pixels_per_meter_x;
}

uint32_t lf_doc_resolution_y(const lf_decoded_document* document, const lf_document_encode_options* options)
{
	return document->info.has_resolution != 0 ? document->info.pixels_per_meter_y : options->pixels_per_meter_y;
}

uint32_t lf_doc_index_at(const lf_decoded_frame* frame, const uint8_t* row, uint32_t x)
{
	switch (frame->storage)
	{
	case LF_DOCUMENT_STORAGE_INDEXED1: return ((uint32_t)row[x >> 3] >> (7u - (x & 7u))) & 1u;
	case LF_DOCUMENT_STORAGE_INDEXED2: return ((uint32_t)row[x >> 2] >> (6u - 2u * (x & 3u))) & 3u;
	case LF_DOCUMENT_STORAGE_INDEXED4: return (x & 1) != 0 ? (row[x >> 1] & 0x0fu) : (uint32_t)(row[x >> 1] >> 4);
	case LF_DOCUMENT_STORAGE_INDEXED8:
	case LF_DOCUMENT_STORAGE_INDEXED8_ALPHA: return row[x];
	case LF_DOCUMENT_STORAGE_GRAY8:
	case LF_DOCUMENT_STORAGE_BGR555:
	case LF_DOCUMENT_STORAGE_BGR565:
	case LF_DOCUMENT_STORAGE_BGR24:
	case LF_DOCUMENT_STORAGE_BGRX32:
	case LF_DOCUMENT_STORAGE_BGRA32: return 0;
	}
	return 0;
}

size_t lf_doc_find_nul(dd_view_u8 bytes, size_t from)
{
	size_t i;
	for (i = from; i < bytes.len; ++i)
	{
		if (bytes.p[i] == 0)
		{
			return i;
		}
	}
	return bytes.len;
}

static bool doc_valid_frame(const lf_decoded_frame* frame, const char** error)
{
	const size_t row = lf_document_row_bytes(frame->width, frame->storage);
	const size_t entries = lf_palette_entries(frame->storage);

	if (frame->width == 0 || frame->height == 0 || frame->stride < row || frame->stride % 4 != 0 ||
	    frame->stride > frame->pixels.len / frame->height)
	{
		*error = "invalid native frame rows";
		return false;
	}
	if (entries != 0 && frame->palette.len < entries)
	{
		*error = "native frame palette is too short";
		return false;
	}
	return true;
}

bool lf_doc_valid_document(const lf_decoded_document* document, lf_image_format format, const char** error)
{
	size_t i;

	if (document->frames.len == 0)
	{
		*error = "the native document has no frames";
		return false;
	}
	if (document->info.width == 0 || document->info.height == 0)
	{
		*error = "the native document has no canvas";
		return false;
	}
	for (i = 0; i < document->frames.len; ++i)
	{
		const lf_decoded_frame* frame = &document->frames.p[i];
		if (!doc_valid_frame(frame, error))
		{
			return false;
		}
		if (format != LF_IMAGE_FORMAT_GIF && (frame->left != 0 || frame->top != 0))
		{
			*error = "the target format does not have frame offsets";
			return false;
		}
		if (frame->left < 0 || frame->top < 0 || (uint64_t)frame->left + frame->width > document->info.width ||
		    (uint64_t)frame->top + frame->height > document->info.height)
		{
			*error = "native frame lies outside its canvas";
			return false;
		}
	}
	return true;
}

/* ---- BMP --------------------------------------------------------------------------------------------------------- */

static bool bmp_storage(lf_document_storage storage)
{
	switch (storage)
	{
	case LF_DOCUMENT_STORAGE_INDEXED1:
	case LF_DOCUMENT_STORAGE_INDEXED2:
	case LF_DOCUMENT_STORAGE_INDEXED4:
	case LF_DOCUMENT_STORAGE_INDEXED8:
	case LF_DOCUMENT_STORAGE_INDEXED8_ALPHA:
	case LF_DOCUMENT_STORAGE_GRAY8:
	case LF_DOCUMENT_STORAGE_BGR555:
	case LF_DOCUMENT_STORAGE_BGR565:
	case LF_DOCUMENT_STORAGE_BGR24:
	case LF_DOCUMENT_STORAGE_BGRX32:
	case LF_DOCUMENT_STORAGE_BGRA32: return true;
	}
	return false;
}

static lf_doc_result encode_bmp_document(lf_doc_job* j, const lf_decoded_document* document)
{
	const char* why = NULL;
	const lf_decoded_frame* frame;
	lf_embedded_metadata meta;
	lf_byte_list out = {NULL, 0, 0};
	dd_arena* arena = j->arena;
	uint32_t bits;
	uint32_t colors;
	bool bitfields;
	bool has_resolution;
	size_t row;
	uint64_t header_size;
	uint64_t pixel_size;
	uint32_t y;
	uint32_t i;

	if (!lf_doc_valid_document(document, LF_IMAGE_FORMAT_BMP, &why))
	{
		return lf_doc_fail(DD_INVALID_ARGUMENT, why);
	}
	if (document->frames.len != 1)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "BMP has one image frame");
	}
	frame = &document->frames.p[0];
	if (!bmp_storage(frame->storage))
	{
		return lf_doc_fail(DD_UNSUPPORTED, "BMP does not represent this native storage");
	}

	bits = lf_storage_bits(frame->storage);
	colors = frame->storage == LF_DOCUMENT_STORAGE_GRAY8 ? 256u : (uint32_t)lf_palette_entries(frame->storage);
	bitfields = frame->storage == LF_DOCUMENT_STORAGE_BGR555 || frame->storage == LF_DOCUMENT_STORAGE_BGR565;
	row = lf_document_row_bytes(frame->width, frame->storage);
	header_size = 14 + 40 + (uint64_t)colors * 4 + (bitfields ? 12 : 0);
	if (frame->width > doc_int32_limit || frame->height > doc_int32_limit || (uint64_t)row > UINT64_MAX / frame->height)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "BMP dimensions or raster are too large");
	}
	pixel_size = (uint64_t)row * frame->height;
	if (header_size > UINT32_MAX || pixel_size > UINT32_MAX - header_size ||
	    (uint64_t)(size_t)(header_size + pixel_size) != header_size + pixel_size)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "BMP output is too large");
	}

	has_resolution = document->info.has_resolution != 0;
	lf_byte_list_put_le16(arena, &out, 0x4D42);
	lf_byte_list_put_le32(arena, &out, (uint32_t)(header_size + pixel_size));
	lf_byte_list_put_le16(arena, &out, 0);
	lf_byte_list_put_le16(arena, &out, 0);
	lf_byte_list_put_le32(arena, &out, (uint32_t)header_size);
	lf_byte_list_put_le32(arena, &out, 40);
	lf_byte_list_put_le32(arena, &out, frame->width);
	lf_byte_list_put_le32(arena, &out, frame->height);
	lf_byte_list_put_le16(arena, &out, 1);
	lf_byte_list_put_le16(arena, &out, (uint16_t)bits);
	lf_byte_list_put_le32(arena, &out, bitfields ? 3u : 0u);
	lf_byte_list_put_le32(arena, &out, (uint32_t)pixel_size);
	lf_byte_list_put_le32(arena, &out, has_resolution ? document->info.pixels_per_meter_x : 0);
	lf_byte_list_put_le32(arena, &out, has_resolution ? document->info.pixels_per_meter_y : 0);
	lf_byte_list_put_le32(arena, &out, colors);
	lf_byte_list_put_le32(arena, &out, colors);

	if (bitfields)
	{
		lf_byte_list_put_le32(arena, &out, frame->storage == LF_DOCUMENT_STORAGE_BGR565 ? 0xf800u : 0x7c00u);
		lf_byte_list_put_le32(arena, &out, frame->storage == LF_DOCUMENT_STORAGE_BGR565 ? 0x07e0u : 0x03e0u);
		lf_byte_list_put_le32(arena, &out, 0x001fu);
	}

	if (colors != 0)
	{
		for (i = 0; i < colors; ++i)
		{
			const uint32_t value = frame->storage == LF_DOCUMENT_STORAGE_GRAY8 ? 0xff000000u | i * 0x010101u
			                                                                   : frame->palette.p[i];
			lf_byte_list_put_le32(arena, &out, value);
		}
		if (frame->storage == LF_DOCUMENT_STORAGE_INDEXED8_ALPHA || frame->has_transparent)
		{
			lf_doc_warn(j, "BMP stores palette alpha and transparency only in its reserved palette byte");
		}
	}
	if (frame->storage == LF_DOCUMENT_STORAGE_BGRA32)
	{
		lf_doc_warn(j, "BMP BI_RGB readers may ignore the BGRA alpha byte");
	}
	meta = lf_doc_embedded(document);
	if (meta.exif.len != 0 || meta.xmp.len != 0 || meta.iptc.len != 0 || meta.icc.len != 0 || meta.photoshop.len != 0 ||
	    doc_comment_block(document).len != 0)
	{
		lf_doc_warn(j, "BMP has no standard metadata blocks; native metadata was not embedded");
	}

	for (y = 0; y < frame->height; ++y)
	{
		const uint8_t* source;

		if (j->stopped)
		{
			return lf_doc_cancelled();
		}
		source = frame->pixels.p + (size_t)(frame->height - 1 - y) * frame->stride;
		lf_byte_list_put(arena, &out, lf_view_u8_make(source, row));
		lf_doc_progress(j, y + 1, frame->height);
	}
	if (j->stopped)
	{
		return lf_doc_cancelled();
	}
	return lf_doc_made(lf_byte_list_view(&out));
}

static lf_doc_result encode_bmp_image(lf_doc_job* j, const dd_image_view* view, const lf_document_info* info)
{
	const uint32_t width = (uint32_t)view->width;
	const uint32_t height = (uint32_t)view->height;
	lf_byte_list out = {NULL, 0, 0};
	dd_arena* arena = j->arena;
	uint64_t row;
	uint64_t pixels;
	uint64_t header;
	uint32_t y;

	if (view->format != DD_PIXEL_BGRX8 && view->format != DD_PIXEL_BGRA8)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "BMP row encoding accepts only four-byte BGR rows");
	}
	if (width > doc_int32_limit || height > doc_int32_limit)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "BMP dimensions are too large");
	}
	row = (uint64_t)width * 4;
	if (height != 0 && row > UINT64_MAX / height)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "BMP raster is too large");
	}
	pixels = row * height;
	header = 14 + 40;
	if (pixels > UINT32_MAX - header || (uint64_t)(size_t)(header + pixels) != header + pixels)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "BMP output is too large");
	}

	lf_byte_list_put_le16(arena, &out, 0x4D42);
	lf_byte_list_put_le32(arena, &out, (uint32_t)(header + pixels));
	lf_byte_list_put_le16(arena, &out, 0);
	lf_byte_list_put_le16(arena, &out, 0);
	lf_byte_list_put_le32(arena, &out, (uint32_t)header);
	lf_byte_list_put_le32(arena, &out, 40);
	lf_byte_list_put_le32(arena, &out, width);
	lf_byte_list_put_le32(arena, &out, height);
	lf_byte_list_put_le16(arena, &out, 1);
	lf_byte_list_put_le16(arena, &out, 32);
	lf_byte_list_put_le32(arena, &out, 0);
	lf_byte_list_put_le32(arena, &out, (uint32_t)pixels);
	lf_byte_list_put_le32(arena, &out,
	                      info->has_resolution != 0 ? info->pixels_per_meter_x : j->options->pixels_per_meter_x);
	lf_byte_list_put_le32(arena, &out,
	                      info->has_resolution != 0 ? info->pixels_per_meter_y : j->options->pixels_per_meter_y);
	lf_byte_list_put_le32(arena, &out, 0);
	lf_byte_list_put_le32(arena, &out, 0);
	if (view->format == DD_PIXEL_BGRA8)
	{
		lf_doc_warn(j, "BMP BI_RGB readers may ignore the BGRA alpha byte");
	}
	for (y = 0; y < height; ++y)
	{
		if (j->stopped)
		{
			return lf_doc_cancelled();
		}
		lf_byte_list_put(arena, &out, lf_view_u8_make(lf_row_of(view, height - 1 - y), (size_t)row));
		lf_doc_progress(j, y + 1, height);
	}
	if (j->stopped)
	{
		return lf_doc_cancelled();
	}
	return lf_doc_made(lf_byte_list_view(&out));
}

/* ---- JPEG, through the JPEG encoder ---------------------------------------------------------------------------- */

/* Rows of pixels - row_bytes each, as the options say they are laid out - as a JPEG made in a memory file in the job's
   arena, a row at a time so progress can stop it. Each row is copied into a row of the arena first: libjpeg takes rows
   it may write. */
static lf_doc_result doc_jpeg_encode(lf_doc_job* j, uint32_t width, uint32_t height, const uint8_t* pixels,
                                     size_t stride, size_t row_bytes, const lf_embedded_metadata* metadata,
                                     const lf_jpeg_options* jpeg)
{
	const dd_slice_u8 row = dd_arena_bytes(j->arena, row_bytes);
	lf_jpeg_encoder* encoder = NULL;
	dd_memory_file file;
	dd_file_writer writer;
	uint8_t* rows[1];
	lf_row_list list;
	dd_error error;
	dd_status status;
	bool cancelled = false;

	if (row.p == NULL)
	{
		return lf_doc_out_of_memory(j);
	}
	memset(&error, 0, sizeof error);
	status = lf_jpeg_encoder_create(j->alloc, &encoder);
	if (status == DD_UNSUPPORTED)
	{
		return lf_doc_fail(status, "libfiles was built without JPEG encoding");
	}
	if (status != DD_OK)
	{
		return lf_doc_fail(status, "not enough memory for JPEG output");
	}

	dd_memory_file_growable(&file, j->arena);
	writer = dd_memory_file_writer(&file);
	status = lf_jpeg_encoder_start(encoder, width, height, DD_ORIENTATION_TOP_LEFT, metadata, jpeg, &writer, j->notes,
	                               &error);
	rows[0] = row.p;
	list.p = rows;
	list.len = 1;
	while (status == DD_OK && lf_jpeg_encoder_next_row(encoder) < height)
	{
		if (j->stopped)
		{
			cancelled = true;
			break;
		}
		memcpy(row.p, pixels + (size_t)lf_jpeg_encoder_next_row(encoder) * stride, row_bytes);
		status = lf_jpeg_encoder_write_rows(encoder, list, &error);
		lf_doc_progress(j, lf_jpeg_encoder_next_row(encoder), height);
	}
	if (status == DD_OK)
	{
		status = lf_jpeg_encoder_complete(encoder, cancelled || j->stopped, NULL, &error);
	}
	lf_jpeg_encoder_destroy(encoder, j->alloc);

	if (cancelled || j->stopped || status == DD_CANCELLED)
	{
		return lf_doc_cancelled();
	}
	if (status == DD_NO_MEMORY || status == DD_LIMIT)
	{
		return lf_doc_fail(status, "not enough memory for JPEG output");
	}
	if (status != DD_OK)
	{
		return lf_doc_fail(status, lf_doc_join(j->arena, "", dd_string_cstr(error.text)));
	}
	if (file.len == 0)
	{
		return lf_doc_fail(DD_MALFORMED, "JPEG encoder produced no data");
	}
	return lf_doc_made(dd_memory_file_bytes(&file));
}

static lf_jpeg_options doc_jpeg_options(const lf_doc_job* j)
{
	lf_jpeg_options jpeg = lf_jpeg_options_default();
	jpeg.quality = j->options->quality;
	jpeg.progressive = j->options->progressive;
	jpeg.optimize = j->options->optimize;
	jpeg.legacy_density = j->options->legacy_compatibility;
	return jpeg;
}

static lf_doc_result encode_jpeg_document(lf_doc_job* j, const lf_decoded_document* document)
{
	const char* why = NULL;
	const lf_decoded_frame* frame;
	lf_embedded_metadata metadata;
	lf_jpeg_options jpeg;
	size_t bytes_per_pixel;

	if (!lf_doc_valid_document(document, LF_IMAGE_FORMAT_JPEG, &why))
	{
		return lf_doc_fail(DD_INVALID_ARGUMENT, why);
	}
	if (document->frames.len != 1)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "JPEG has one image frame");
	}
	frame = &document->frames.p[0];
	if (frame->storage != LF_DOCUMENT_STORAGE_GRAY8 && frame->storage != LF_DOCUMENT_STORAGE_BGR24 &&
	    frame->storage != LF_DOCUMENT_STORAGE_BGRX32 && frame->storage != LF_DOCUMENT_STORAGE_BGRA32)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "JPEG does not represent indexed or packed native storage");
	}

	jpeg = doc_jpeg_options(j);
	jpeg.pixels_per_meter_x = lf_doc_resolution_x(document, j->options);
	jpeg.pixels_per_meter_y = lf_doc_resolution_y(document, j->options);
	jpeg.grayscale = frame->storage == LF_DOCUMENT_STORAGE_GRAY8;
	jpeg.bgr24 = frame->storage == LF_DOCUMENT_STORAGE_BGR24;
	bytes_per_pixel = jpeg.grayscale ? 1 : jpeg.bgr24 ? 3 : 4;
	metadata = lf_doc_embedded(document);
	if (!lf_doc_normalize_metadata(j, &metadata, j->options->reset_orientation_metadata, frame->width, frame->height,
	                               &why))
	{
		return lf_doc_fail(DD_MALFORMED, why);
	}
	return doc_jpeg_encode(j, frame->width, frame->height, frame->pixels.p, frame->stride,
	                       (size_t)frame->width * bytes_per_pixel, &metadata, &jpeg);
}

static lf_doc_result encode_jpeg_image(lf_doc_job* j, const dd_image_view* view, const lf_document_info* info,
                                       const lf_embedded_metadata* metadata)
{
	lf_embedded_metadata normalized = *metadata;
	const char* why = NULL;
	lf_jpeg_options jpeg;
	lf_doc_result r;

	if (view->format != DD_PIXEL_BGRX8 && view->format != DD_PIXEL_BGRA8)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "JPEG row encoding accepts BGRX8 or BGRA8");
	}
	if (!lf_doc_normalize_metadata(j, &normalized, j->options->reset_orientation_metadata, (uint32_t)view->width,
	                               (uint32_t)view->height, &why))
	{
		return lf_doc_fail(DD_MALFORMED, why);
	}

	jpeg = doc_jpeg_options(j);
	jpeg.pixels_per_meter_x = info->has_resolution != 0 ? info->pixels_per_meter_x : j->options->pixels_per_meter_x;
	jpeg.pixels_per_meter_y = info->has_resolution != 0 ? info->pixels_per_meter_y : j->options->pixels_per_meter_y;

	r = doc_jpeg_encode(j, (uint32_t)view->width, (uint32_t)view->height, view->pixels, (size_t)view->stride,
	                    (size_t)view->width * 4, &normalized, &jpeg);
	if (r.status == DD_OK && view->format == DD_PIXEL_BGRA8)
	{
		lf_doc_warn(j, "JPEG does not carry alpha; the colour channels were encoded");
	}
	return r;
}

/* ---- One image's PNG, through the PNG encoder
   ---------------------------------------------------------------------- */

/* A row image as a PNG, by the PNG encoder, into a memory file in the job's arena. Its orientation is the EXIF's,
   written as it is given. The encoder works in scratch of its own over the job's allocator, so what it gives back is
   not what the file holds. */
static lf_doc_result encode_png_image(lf_doc_job* j, const dd_image_view* view, const lf_document_info* info,
                                      const lf_embedded_metadata* metadata)
{
	lf_embedded_metadata row_metadata = *metadata;
	const char* why = NULL;
	dd_image_view upright;
	dd_memory_file file;
	dd_file_writer writer;
	dd_error error;
	dd_status status;

	if (!lf_doc_normalize_metadata(j, &row_metadata, j->options->reset_orientation_metadata, (uint32_t)view->width,
	                               (uint32_t)view->height, &why))
	{
		return lf_doc_fail(DD_MALFORMED, why);
	}
	row_metadata.pixels_per_meter_x = info->has_resolution != 0 ? info->pixels_per_meter_x
	                                                            : j->options->pixels_per_meter_x;
	row_metadata.pixels_per_meter_y = info->has_resolution != 0 ? info->pixels_per_meter_y
	                                                            : j->options->pixels_per_meter_y;

	upright = *view;
	upright.orientation = DD_ORIENTATION_TOP_LEFT;
	dd_memory_file_growable(&file, j->arena);
	writer = dd_memory_file_writer(&file);
	memset(&error, 0, sizeof error);
	status = lf_encode_png(&upright, &row_metadata, j->alloc, NULL, &writer, j->notes, &error);
	if (status != DD_OK)
	{
		return lf_doc_fail(status, lf_doc_join(j->arena, "", dd_string_cstr(error.text)));
	}
	if (row_metadata.iptc.len != 0 || row_metadata.photoshop.len != 0)
	{
		lf_doc_warn(j, "PNG row encoding does not carry IPTC or Photoshop resources");
	}
	if (file.len == 0)
	{
		return lf_doc_fail(DD_MALFORMED, "PNG encoder produced no data");
	}
	lf_doc_progress(j, (uint64_t)view->height, (uint64_t)view->height);
	if (j->stopped)
	{
		return lf_doc_cancelled();
	}
	return lf_doc_made(dd_memory_file_bytes(&file));
}

/* ---- Dispatch ---------------------------------------------------------------------------------------------------- */

static lf_doc_result doc_encode_document(lf_doc_job* j, const lf_decoded_document* document, lf_image_format format)
{
	lf_doc_progress(j, 0, 0);
	if (j->stopped)
	{
		return lf_doc_cancelled();
	}
	switch (format)
	{
	case LF_IMAGE_FORMAT_BMP: return encode_bmp_document(j, document);
	case LF_IMAGE_FORMAT_JPEG: return encode_jpeg_document(j, document);
	case LF_IMAGE_FORMAT_PNG: return lf_doc_png_encode(j, document);
	case LF_IMAGE_FORMAT_GIF: return lf_doc_gif_encode(j, document);
	case LF_IMAGE_FORMAT_TIFF: return lf_doc_tiff_encode(j, document);
	case LF_IMAGE_FORMAT_UNKNOWN:
	case LF_IMAGE_FORMAT_WEBP:
	case LF_IMAGE_FORMAT_PSD:
	case LF_IMAGE_FORMAT_HEIF:
	case LF_IMAGE_FORMAT_JXL:
	case LF_IMAGE_FORMAT_PCX:
	case LF_IMAGE_FORMAT_WPG: break;
	}
	return lf_doc_fail(DD_UNSUPPORTED, "libfiles has no native encoder for this format");
}

/* A row image, encoded in the format. Formats other than these take a native document, which the row form never
   makes. */
static lf_doc_result doc_encode_image(lf_doc_job* j, const dd_image_view* view, lf_image_format format,
                                      const lf_document_info* info, const lf_embedded_metadata* metadata)
{
	if (view->format == DD_PIXEL_NV12 || view->format == DD_PIXEL_P010)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "native row encoding does not accept this pixel format");
	}
	if (!lf_image_view_valid(view))
	{
		return lf_doc_fail(DD_INVALID_ARGUMENT, "invalid image rows");
	}
	lf_doc_progress(j, 0, 0);
	if (j->stopped)
	{
		return lf_doc_cancelled();
	}

	switch (format)
	{
	case LF_IMAGE_FORMAT_BMP: return encode_bmp_image(j, view, info);
	case LF_IMAGE_FORMAT_JPEG: return encode_jpeg_image(j, view, info, metadata);
	case LF_IMAGE_FORMAT_PNG: return encode_png_image(j, view, info, metadata);
	case LF_IMAGE_FORMAT_TIFF: return lf_doc_tiff_encode_image(j, view, info, metadata);
	case LF_IMAGE_FORMAT_GIF: return lf_doc_fail(DD_UNSUPPORTED, "GIF row encoding requires an indexed document frame");
	case LF_IMAGE_FORMAT_UNKNOWN:
	case LF_IMAGE_FORMAT_WEBP:
	case LF_IMAGE_FORMAT_PSD:
	case LF_IMAGE_FORMAT_HEIF:
	case LF_IMAGE_FORMAT_JXL:
	case LF_IMAGE_FORMAT_PCX:
	case LF_IMAGE_FORMAT_WPG: break;
	}
	if (view->format != DD_PIXEL_BGRX8 && view->format != DD_PIXEL_BGRA8)
	{
		return lf_doc_fail(DD_UNSUPPORTED, "native row encoding accepts BGRX8 or BGRA8 for this format");
	}
	return lf_doc_fail(DD_UNSUPPORTED, "libfiles has no native encoder for this format");
}

/* The encode's end: an arena that refused makes the encode's failure that, and a file that was made is written. */
static dd_status doc_finish(const lf_doc_job* j, lf_doc_result r, const dd_file_writer* out, dd_error* error)
{
	if (j->arena->failed && r.status != DD_CANCELLED)
	{
		r = lf_doc_out_of_memory(j);
	}
	if (r.status != DD_OK)
	{
		return lf_fail(error, r.status, r.error);
	}
	return lf_encode_write(out, r.data, error);
}

static void doc_job_init(lf_doc_job* j, dd_arena* arena, const dd_allocator* alloc,
                         const lf_document_encode_options* options, const lf_note_sink* notes)
{
	j->arena = arena;
	j->alloc = alloc;
	j->options = options;
	j->notes = notes;
	j->stopped = false;
}

bool lf_can_encode_document(lf_image_format format)
{
	switch (format)
	{
	case LF_IMAGE_FORMAT_BMP: return true;
	case LF_IMAGE_FORMAT_JPEG: return LF_HAS_JPEG != 0;
	case LF_IMAGE_FORMAT_GIF: return LF_HAS_GIF != 0;
	case LF_IMAGE_FORMAT_PNG: return LF_HAS_PNG != 0;
	case LF_IMAGE_FORMAT_TIFF: return LF_HAS_TIFF != 0;
	case LF_IMAGE_FORMAT_UNKNOWN:
	case LF_IMAGE_FORMAT_WEBP:
	case LF_IMAGE_FORMAT_PSD:
	case LF_IMAGE_FORMAT_HEIF:
	case LF_IMAGE_FORMAT_JXL:
	case LF_IMAGE_FORMAT_PCX:
	case LF_IMAGE_FORMAT_WPG: return false;
	}
	return false;
}

dd_status lf_encode_document(const lf_decoded_document* document, lf_image_format format,
                             const lf_document_encode_options* options, const dd_allocator* alloc, dd_arena* scratch,
                             const dd_file_writer* out, const lf_note_sink* notes, dd_error* error)
{
	lf_document_encode_options defaults;
	lf_scratch s;
	dd_allocator over_scratch;
	lf_doc_job job;
	dd_status status;

	if (document == NULL || out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a document and a writer are required");
	}
	if (options == NULL)
	{
		defaults = lf_document_encode_options_default();
		options = &defaults;
	}
	lf_scratch_begin(&s, scratch, alloc);
	/* Without the caller's allocator the codecs allocate in scratch, and give nothing back before it is restored. */
	over_scratch = lf_arena_allocator(s.arena);
	doc_job_init(&job, s.arena, alloc != NULL ? alloc : &over_scratch, options, notes);
	status = doc_finish(&job, doc_encode_document(&job, document, format), out, error);
	lf_scratch_end(&s);
	return status;
}

dd_status lf_encode_document_image(const dd_image_view* image, lf_image_format format, const lf_document_info* info,
                                   const lf_embedded_metadata* metadata, const lf_document_encode_options* options,
                                   const dd_allocator* alloc, dd_arena* scratch, const dd_file_writer* out,
                                   const lf_note_sink* notes, dd_error* error)
{
	lf_document_encode_options defaults;
	lf_document_info no_info;
	lf_embedded_metadata no_metadata;
	lf_scratch s;
	dd_allocator over_scratch;
	lf_doc_job job;
	dd_status status;

	if (image == NULL || out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "an image and a writer are required");
	}
	if (options == NULL)
	{
		defaults = lf_document_encode_options_default();
		options = &defaults;
	}
	if (info == NULL)
	{
		memset(&no_info, 0, sizeof no_info);
		info = &no_info;
	}
	if (metadata == NULL)
	{
		memset(&no_metadata, 0, sizeof no_metadata);
		metadata = &no_metadata;
	}
	lf_scratch_begin(&s, scratch, alloc);
	over_scratch = lf_arena_allocator(s.arena);
	doc_job_init(&job, s.arena, alloc != NULL ? alloc : &over_scratch, options, notes);
	status = doc_finish(&job, doc_encode_image(&job, image, format, info, metadata), out, error);
	lf_scratch_end(&s);
	return status;
}
