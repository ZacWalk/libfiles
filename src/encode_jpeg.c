// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding a JPEG with libjpeg-turbo, its metadata markers included, and turning one losslessly with
// libjpeg-turbo's transupp. A fenced adapter to libjpeg-turbo: libjpeg allocates its own working memory, which closing
// each object gives back; its fatal errors leave it by longjmp to a setjmp guarding the call in progress; and the JPEG
// is made in the encoder's memory and written whole once it is all made.

#include "libfiles/encode.h"

#include "encode_internal.h"
#include "libfiles/exif.h"
#include "photoshop_internal.h"
#include "pixels_internal.h"

#include <setjmp.h>
#include <stdio.h>
#include <string.h>

/* JPEG_INTERNAL_OPTIONS and TRANSFORMS_SUPPORTED, which libjpeg-turbo's transupp.h asks of a file that transforms as
   jpegtran does, are set for this file in cmake/pixels_sources.cmake. */
#include <jpeglib.h>
#include <transupp.h>

enum
{
	jpeg_write_buffer_size = 64 * 1024,
	/* The JPEG format limits a single marker segment to 65533 bytes of payload (the 2-byte length field is counted
	   within the 65535-byte segment). */
	jpeg_max_marker_payload = 65533,
	/* An ICC profile is split across APP2 segments, each carrying the "ICC_PROFILE\0" signature followed by a 1-based
	   sequence number and the total segment count. */
	jpeg_icc_seq_header_len = 2,
	jpeg_icc_max_chunk_len = jpeg_max_marker_payload - sizeof lf_encode_icc_signature - jpeg_icc_seq_header_len,
	jpeg_icc_max_segments = 255,
	/* Rows an encode of a view copies at a time into the rows libjpeg is given. */
	jpeg_encode_chunk = 16
};

enum
{
	JPEG_MARKER_XMP_EXIF = JPEG_APP0 + 1, /* EXIF marker / Adobe XMP marker */
	JPEG_MARKER_ICC = JPEG_APP0 + 2,      /* ICC profile marker */
	JPEG_MARKER_IPTC = JPEG_APP0 + 13     /* IPTC marker / BIM marker */
};

/* The error manager every libjpeg object of an encode uses: its messages and status are kept here, and its jump returns
   to the call in progress, which answers the status. Nothing between the setjmp and the longjmp has a destructor to
   skip. */
typedef struct lf_jpeg_error
{
	struct jpeg_error_mgr pub;
	jmp_buf* jump; /* the buffer of the call in progress, in its own frame */
	dd_status status;
	char message[JMSG_LENGTH_MAX];
} lf_jpeg_error;

/* A growable run of bytes in the arena: a JPEG as it is written. */
typedef struct jpeg_bytes
{
	uint8_t* p;
	size_t len;
	size_t cap;
} jpeg_bytes;

static void jpeg_output_message(j_common_ptr cinfo)
{
	/* Only purpose is to stop libjpeg writing warnings to stderr. Nothing consumes them, and encoding runs on several
	   threads at once, so there is no shared buffer here to race over. */
	(void)cinfo;
}

/* libjpeg's fatal errors leave it by a longjmp to the call in progress, which answers the status (DD_MALFORMED, in
   libjpeg's words). */
static void jpeg_error_exit(j_common_ptr cinfo)
{
	lf_jpeg_error* err = (lf_jpeg_error*)(void*)cinfo->err;
	(*cinfo->err->format_message)(cinfo, err->message);
	err->status = DD_MALFORMED;
	longjmp(*err->jump, 1);
}

/* Stops an encode from inside libjpeg or its marker writers with a status and its text of our own. */
_Noreturn static void jpeg_stop(lf_jpeg_error* err, dd_status status, const char* text)
{
	err->status = status;
	(void)snprintf(err->message, sizeof err->message, "%s", text);
	longjmp(*err->jump, 1);
}

/* libjpeg's source manager for a buffer offered whole: it never asks for more. */
static const JOCTET jpeg_fake_eoi[2] = {0xFF, JPEG_EOI};

static boolean jpeg_fill_input_buffer(j_decompress_ptr dinfo)
{
	dinfo->src->next_input_byte = jpeg_fake_eoi;
	dinfo->src->bytes_in_buffer = 2;
	return FALSE;
}

static void jpeg_skip_input_data(j_decompress_ptr dinfo, long num_bytes)
{
	/* libjpeg's callback spells num_bytes as long: it is converted at once. */
	const int64_t wanted = num_bytes;
	const int64_t available = (int64_t)dinfo->src->bytes_in_buffer;
	const int64_t skip = wanted < available ? wanted : available;

	if (skip <= 0)
	{
		return;
	}
	dinfo->src->next_input_byte += skip;
	dinfo->src->bytes_in_buffer -= (size_t)skip;
}

static void jpeg_source_noop(j_decompress_ptr dinfo)
{
	(void)dinfo;
}

/* The encoder: one block. What it notes lives in storage, restored to its mark at each start; the JPEG it writes lives
   in output, restored at each setup. Both grow through the allocator it was made with. */
struct lf_jpeg_encoder
{
	size_t size; /* the block's bytes */
	dd_arena storage;
	dd_arena_mark storage_mark;
	dd_arena output;
	dd_arena_mark output_mark;
	lf_jpeg_error err;
	struct jpeg_compress_struct cinfo;
	struct jpeg_destination_mgr jdms;
	bool created;
	jpeg_bytes result;
	uint32_t result_width;
	uint32_t result_height;
	lf_notes notes;
	const dd_file_writer* out; /* held from start to complete */
	uint8_t buffer[jpeg_write_buffer_size];
};

/* The transformer: one block. */
struct lf_jpeg_transformer
{
	size_t size;
	lf_jpeg_error err;
	struct jpeg_decompress_struct dinfo;
	struct jpeg_source_mgr mem_source;
	bool created;
};

/* Appends bytes to the JPEG being written, grown in the output arena. A refused allocation stops the encode. */
static void jpeg_append_output(lf_jpeg_encoder* enc, const uint8_t* bytes, size_t count)
{
	size_t need;
	size_t cap;
	uint8_t* grown;

	if (!dd_add_size(enc->result.len, count, &need))
	{
		jpeg_stop(&enc->err, DD_TOO_LARGE, "the JPEG is too large to hold");
	}
	if (need > enc->result.cap)
	{
		cap = enc->result.cap != 0 ? enc->result.cap : jpeg_write_buffer_size;
		while (cap < need)
		{
			if (!dd_mul_size(cap, 2, &cap))
			{
				jpeg_stop(&enc->err, DD_TOO_LARGE, "the JPEG is too large to hold");
			}
		}
		grown = (uint8_t*)dd_arena_grow(&enc->output, enc->result.p, enc->result.cap, cap, 1);
		if (grown == NULL)
		{
			jpeg_stop(&enc->err, DD_NO_MEMORY, "out of memory");
		}
		enc->result.p = grown;
		enc->result.cap = cap;
	}
	if (count != 0)
	{
		memcpy(enc->result.p + enc->result.len, bytes, count);
	}
	enc->result.len = need;
}

static void jpeg_init_destination(j_compress_ptr cinfo)
{
	lf_jpeg_encoder* enc = (lf_jpeg_encoder*)cinfo->client_data;
	cinfo->dest->next_output_byte = enc->buffer;
	cinfo->dest->free_in_buffer = sizeof enc->buffer;
}

static boolean jpeg_empty_output_buffer(j_compress_ptr cinfo)
{
	lf_jpeg_encoder* enc = (lf_jpeg_encoder*)cinfo->client_data;
	jpeg_append_output(enc, enc->buffer, sizeof enc->buffer);
	cinfo->dest->next_output_byte = enc->buffer;
	cinfo->dest->free_in_buffer = sizeof enc->buffer;
	return TRUE;
}

static void jpeg_term_destination(j_compress_ptr cinfo)
{
	lf_jpeg_encoder* enc = (lf_jpeg_encoder*)cinfo->client_data;
	jpeg_append_output(enc, enc->buffer, (size_t)(cinfo->dest->next_output_byte - enc->buffer));
}

size_t lf_jpeg_encoder_size(void)
{
	return (sizeof(struct lf_jpeg_encoder) + 7u) & ~(size_t)7u;
}

/* libjpeg's compressor made in the encoder, with its jump armed: a refused allocation returns here. */
static dd_status jpeg_encoder_create_codec(lf_jpeg_encoder* enc)
{
	jmp_buf jump;

	enc->cinfo.err = jpeg_std_error(&enc->err.pub);
	enc->err.pub.error_exit = jpeg_error_exit;
	enc->err.pub.output_message = jpeg_output_message;
	enc->err.jump = &jump;
	enc->err.status = DD_OK;
	enc->err.message[0] = '\0';
	if (setjmp(jump) != 0)
	{
		jpeg_destroy_compress(&enc->cinfo);
		enc->err.jump = NULL;
		return DD_NO_MEMORY;
	}
	jpeg_create_compress(&enc->cinfo);
	enc->created = true;
	enc->cinfo.dest = &enc->jdms;
	enc->cinfo.client_data = enc;
	enc->jdms.init_destination = jpeg_init_destination;
	enc->jdms.empty_output_buffer = jpeg_empty_output_buffer;
	enc->jdms.term_destination = jpeg_term_destination;
	enc->err.jump = NULL;
	return DD_OK;
}

dd_status lf_jpeg_encoder_init(dd_slice_u8 block, const dd_allocator* alloc, lf_jpeg_encoder** out)
{
	const size_t size = lf_jpeg_encoder_size();
	lf_jpeg_encoder* enc;
	dd_status status;

	if (block.p == NULL || block.len < size || ((uintptr_t)block.p & 7u) != 0 || alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(block.p, 0, size);
	enc = (lf_jpeg_encoder*)(void*)block.p;
	enc->size = size;
	dd_arena_init_growable(&enc->storage, alloc, 0);
	dd_arena_init_growable(&enc->output, alloc, 0);
	enc->storage_mark = dd_arena_save(&enc->storage);
	enc->output_mark = dd_arena_save(&enc->output);
	lf_notes_init(&enc->notes, &enc->storage, NULL);
	status = jpeg_encoder_create_codec(enc);
	if (status != DD_OK)
	{
		return status;
	}
	*out = enc;
	return DD_OK;
}

dd_status lf_jpeg_encoder_create(const dd_allocator* alloc, lf_jpeg_encoder** out)
{
	const size_t size = lf_jpeg_encoder_size();
	uint8_t* p;
	dd_status status;

	if (alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	p = (uint8_t*)dd_alloc(alloc, size);
	if (p == NULL)
	{
		return DD_NO_MEMORY;
	}
	status = lf_jpeg_encoder_init(dd_slice_u8_make(p, size), alloc, out);
	if (status != DD_OK)
	{
		dd_free(alloc, p, size);
	}
	return status;
}

void lf_jpeg_encoder_close(lf_jpeg_encoder* enc)
{
	if (enc == NULL)
	{
		return;
	}
	if (enc->created)
	{
		jpeg_destroy_compress(&enc->cinfo);
		enc->created = false;
	}
	dd_arena_free(&enc->output);
	dd_arena_free(&enc->storage);
}

void lf_jpeg_encoder_destroy(lf_jpeg_encoder* enc, const dd_allocator* alloc)
{
	if (enc == NULL)
	{
		return;
	}
	lf_jpeg_encoder_close(enc);
	dd_free(alloc, enc, enc->size);
}

/* The JPEG's density as JFIF gives it, in dots per inch rather than metres: one dpi at least. */
static uint16_t jpeg_density_of(uint32_t pixels_per_meter)
{
	const uint64_t scaled = (uint64_t)pixels_per_meter * 100;
	const uint64_t density = (scaled + 3937 / 2) / 3937;
	const uint64_t least = density < 1 ? 1 : density;
	return (uint16_t)(least > 65535 ? 65535 : least);
}

/* The decoder and its error state belong to the caller so they stay valid across a longjmp here. */
static bool jpeg_copy_source_guarded(j_compress_ptr cinfo, struct jpeg_decompress_struct* dinfo, lf_jpeg_error* jerr,
                                     struct jpeg_source_mgr* src, lf_notes* notes)
{
	jmp_buf jump;
	/* The encoder's handler would stop the encode, so its errors come here too while the tables are copied. */
	struct jpeg_error_mgr* const encoder_err = cinfo->err;
	JDIMENSION cx;
	JDIMENSION cy;

	jerr->jump = &jump;
	if (setjmp(jump) != 0)
	{
		cinfo->err = encoder_err;
		jerr->jump = NULL;
		lf_notes_add(notes, dd_string_cstr(jerr->message));
		return false;
	}
	jpeg_create_decompress(dinfo);
	dinfo->src = src;

	/* Only plain 8-bit YCbCr is adopted. Grayscale, CMYK and YCCK sources would also need the encoder's input
	   conversion to change, and a deeper precision would not fit this encoder. */
	if (JPEG_HEADER_OK != jpeg_read_header(dinfo, TRUE) || dinfo->jpeg_color_space != JCS_YCbCr ||
	    dinfo->num_components != 3 || dinfo->data_precision != 8)
	{
		jerr->jump = NULL;
		return false;
	}

	/* Copies tables, sampling and colorspace, but also the source's dimensions - the caller's output extent is the
	   edited one, so restore it along with the encoder's input format. */
	cx = cinfo->image_width;
	cy = cinfo->image_height;
	cinfo->err = &jerr->pub;
	jpeg_copy_critical_parameters(dinfo, cinfo);
	cinfo->err = encoder_err;
	cinfo->image_width = cx;
	cinfo->image_height = cy;
	cinfo->input_components = 4;
	cinfo->in_color_space = JCS_EXT_BGRX;
	jerr->jump = NULL;
	return true;
}

/* Adopts the source file's quantization tables and chroma sampling so a re-encode stays close to a fixed point instead
   of re-quantizing every block against the quality's tables, and so a 4:4:4 source is not silently reduced to 4:2:0.
   False when the source cannot be matched - or libjpeg fails on it, reading its header or copying its tables to the
   encoder, which is noted. */
static bool jpeg_copy_source(j_compress_ptr cinfo, dd_view_u8 source, lf_notes* notes)
{
	lf_jpeg_error jerr;
	struct jpeg_decompress_struct dinfo;
	struct jpeg_source_mgr src;
	bool copied;

	if (source.p == NULL || source.len == 0)
	{
		return false;
	}
	memset(&dinfo, 0, sizeof dinfo);
	memset(&src, 0, sizeof src);
	dinfo.err = jpeg_std_error(&jerr.pub);
	jerr.pub.error_exit = jpeg_error_exit;
	jerr.pub.output_message = jpeg_output_message;
	jerr.jump = NULL;
	jerr.status = DD_OK;
	jerr.message[0] = '\0';

	src.init_source = jpeg_source_noop;
	src.fill_input_buffer = jpeg_fill_input_buffer;
	src.skip_input_data = jpeg_skip_input_data;
	src.resync_to_restart = jpeg_resync_to_restart;
	src.term_source = jpeg_source_noop;
	src.bytes_in_buffer = source.len;
	src.next_input_byte = source.p;

	copied = jpeg_copy_source_guarded(cinfo, &dinfo, &jerr, &src, notes);
	jpeg_destroy_decompress(&dinfo);
	return copied;
}

/* Sets the encoder up for an image of width by height, its options applied. Called inside the caller's setjmp. */
static void jpeg_encoder_setup(lf_jpeg_encoder* enc, uint32_t width, uint32_t height, const lf_jpeg_options* options)
{
	j_compress_ptr cinfo = &enc->cinfo;

	/* The encoder is a long-lived object reused for every image, and jpeg_error_exit leaves libjpeg mid-scan when a
	   compress is abandoned. A compress left at CSTATE_SCANNING makes the jpeg_set_defaults below fail for the rest of
	   the session. Safe to call in any state. */
	jpeg_abort_compress(cinfo);

	dd_arena_restore(&enc->output, enc->output_mark);
	enc->result.p = NULL;
	enc->result.len = 0;
	enc->result.cap = 0;

	cinfo->image_width = width;
	cinfo->image_height = height;
	cinfo->input_components = options->grayscale ? 1 : options->bgr24 ? 3 : 4;
	cinfo->in_color_space = options->grayscale ? JCS_GRAYSCALE : options->bgr24 ? JCS_EXT_BGR : JCS_EXT_BGRX;

	if (options->grayscale || options->bgr24 || !jpeg_copy_source(cinfo, options->source, &enc->notes))
	{
		jpeg_set_defaults(cinfo);
		jpeg_set_quality(cinfo, (int)options->quality, TRUE);
		jpeg_set_colorspace(cinfo, options->grayscale ? JCS_GRAYSCALE : JCS_YCbCr);
	}

	/* Last, because jpeg_set_defaults resets it and the copy above runs it internally. */
	cinfo->dct_method = JDCT_ISLOW;
	cinfo->optimize_coding = options->optimize ? TRUE : FALSE;
	if (options->progressive)
	{
		jpeg_simple_progression(cinfo);
	}
	if (options->legacy_density)
	{
		/* Inch density, at least one dot an inch, so a source that states no resolution is written as 1 dpi. Without
		   legacy_density, libjpeg's defaults stand. */
		cinfo->density_unit = 1;
		cinfo->X_density = jpeg_density_of(options->pixels_per_meter_x);
		cinfo->Y_density = jpeg_density_of(options->pixels_per_meter_y);
	}
}

/* The JPEG format limits a single marker segment's payload; an oversized block is reported rather than dropped, since
   writing the image without the tags, ratings or edit history it arrived with would lose user data with nothing said
   about it. */
static void jpeg_check_payload(lf_jpeg_encoder* enc, size_t len, const char* what)
{
	char text[256];
	if (len > jpeg_max_marker_payload)
	{
		(void)snprintf(text, sizeof text, "the %s block is %zu bytes, over the %zu byte JPEG marker limit", what, len,
		               (size_t)jpeg_max_marker_payload);
		jpeg_stop(&enc->err, DD_TOO_LARGE, text);
	}
}

/* A marker of the code - an APPn or COM, a byte libjpeg takes as an int - holding the payload, once it is checked to fit
   one, which an unsigned int holds. */
static void jpeg_write_marker_checked(lf_jpeg_encoder* enc, uint32_t marker_code, dd_view_u8 payload)
{
	jpeg_check_payload(enc, payload.len, "metadata");
	jpeg_write_marker(&enc->cinfo, (int)marker_code, payload.p, (unsigned int)payload.len);
}

/* The IPTC records as Photoshop's 8BIM resource 0x0404, padded to an even length: empty for none. In arena. */
static dd_view_u8 jpeg_iptc_resource(lf_jpeg_encoder* enc, dd_arena* arena, dd_view_u8 iptc)
{
	static const uint8_t resource_header[8] = {'8', 'B', 'I', 'M', 0x04, 0x04, 0, 0};
	size_t total;
	uint8_t* p;
	uint32_t len;

	if (iptc.len == 0)
	{
		return dd_view_u8_make(NULL, 0);
	}
	if (!dd_size_to_u32(iptc.len, &len))
	{
		jpeg_stop(&enc->err, DD_TOO_LARGE, "IPTC block is too large");
	}
	if (!dd_add_size(12, iptc.len + (iptc.len & 1), &total))
	{
		jpeg_stop(&enc->err, DD_TOO_LARGE, "IPTC block is too large");
	}
	p = (uint8_t*)dd_arena_alloc_uninit(arena, total, 1);
	if (p == NULL)
	{
		jpeg_stop(&enc->err, DD_NO_MEMORY, "out of memory");
	}
	memcpy(p, resource_header, sizeof resource_header);
	p[8] = (uint8_t)(len >> 24);
	p[9] = (uint8_t)(len >> 16);
	p[10] = (uint8_t)(len >> 8);
	p[11] = (uint8_t)len;
	memcpy(p + 12, iptc.p, iptc.len);
	if ((iptc.len & 1) != 0)
	{
		p[12 + iptc.len] = 0;
	}
	return dd_view_u8_make(p, total);
}

/* A Photoshop resource as the JPEG carries it: a last one that lacks its pad byte gains it. */
typedef struct jpeg_record
{
	dd_view_u8 bytes;
	bool pad;
} jpeg_record;

static size_t jpeg_record_size(const jpeg_record* record)
{
	return record->bytes.len + (record->pad ? 1 : 0);
}

typedef struct jpeg_records
{
	jpeg_record* items;
	size_t count;
	size_t cap;
} jpeg_records;

static void jpeg_push_record(lf_jpeg_encoder* enc, jpeg_records* list, dd_view_u8 bytes, bool pad)
{
	jpeg_record* slot = (jpeg_record*)lf_draft_push(&enc->storage, (void**)&list->items, &list->count, &list->cap,
	                                                sizeof(jpeg_record), _Alignof(jpeg_record));
	if (slot == NULL)
	{
		jpeg_stop(&enc->err, DD_NO_MEMORY, "out of memory");
	}
	slot->bytes = bytes;
	slot->pad = pad;
}

/* Every resource in a block of them, in order, as the JPEG carries them. The walk stops at the first that does not
   parse. */
static void jpeg_photoshop_records(lf_jpeg_encoder* enc, dd_view_u8 resources, jpeg_records* list)
{
	size_t pos;

	for (pos = 0; pos < resources.len;)
	{
		lf_photoshop_resource_header resource;
		if (!lf_read_photoshop_resource(lf_view_u8_from(resources, pos), resources.len - pos, &resource))
		{
			break;
		}
		jpeg_push_record(enc, list, lf_view_u8_sub(resources, pos, resource.size), lf_photoshop_lacks_pad(&resource));
		pos += resource.size;
	}
}

static void jpeg_write_photoshop_markers(lf_jpeg_encoder* enc, dd_view_u8 iptc, dd_view_u8 resources)
{
	const dd_view_u8 iptc_resource = jpeg_iptc_resource(enc, &enc->storage, iptc);
	jpeg_records records = {NULL, 0, 0};
	uint8_t* marker;
	size_t marker_len;
	size_t i;

	if (iptc_resource.len != 0)
	{
		jpeg_push_record(enc, &records, iptc_resource, false);
	}
	jpeg_photoshop_records(enc, resources, &records);

	marker = (uint8_t*)dd_arena_alloc_uninit(&enc->storage, jpeg_max_marker_payload, 1);
	if (marker == NULL)
	{
		jpeg_stop(&enc->err, DD_NO_MEMORY, "out of memory");
	}
	marker_len = sizeof lf_encode_photoshop_signature;
	memcpy(marker, lf_encode_photoshop_signature, marker_len);

	for (i = 0; i < records.count; ++i)
	{
		const jpeg_record* record = &records.items[i];
		const size_t size = jpeg_record_size(record);

		if (sizeof lf_encode_photoshop_signature + size > jpeg_max_marker_payload)
		{
			char text[128];
			(void)snprintf(text, sizeof text, "dropping oversized Photoshop resource (%zu bytes)", size);
			lf_notes_add(&enc->notes, dd_string_cstr(text));
			continue;
		}
		if (marker_len + size > jpeg_max_marker_payload)
		{
			jpeg_write_marker_checked(enc, JPEG_MARKER_IPTC, dd_view_u8_make(marker, marker_len));
			marker_len = sizeof lf_encode_photoshop_signature;
			memcpy(marker, lf_encode_photoshop_signature, marker_len);
		}
		if (record->bytes.len != 0)
		{
			memcpy(marker + marker_len, record->bytes.p, record->bytes.len);
		}
		marker_len += record->bytes.len;
		if (record->pad)
		{
			marker[marker_len++] = 0;
		}
	}
	if (marker_len > sizeof lf_encode_photoshop_signature)
	{
		jpeg_write_marker_checked(enc, JPEG_MARKER_IPTC, dd_view_u8_make(marker, marker_len));
	}
}

/* Writes an ICC profile as one or more APP2 segments, following the ICC-in-JPEG convention. */
static void jpeg_write_icc_marker(lf_jpeg_encoder* enc, dd_view_u8 icc)
{
	const size_t total_segments = (icc.len + jpeg_icc_max_chunk_len - 1) / jpeg_icc_max_chunk_len;
	uint8_t* marker = (uint8_t*)dd_arena_alloc_uninit(&enc->storage,
	                                                  sizeof lf_encode_icc_signature + jpeg_icc_seq_header_len +
	                                                      jpeg_icc_max_chunk_len,
	                                                  1);
	size_t seg;

	if (marker == NULL)
	{
		jpeg_stop(&enc->err, DD_NO_MEMORY, "out of memory");
	}
	for (seg = 0; seg < total_segments; ++seg)
	{
		const size_t offset = seg * jpeg_icc_max_chunk_len;
		const size_t chunk = icc.len - offset < jpeg_icc_max_chunk_len ? icc.len - offset : jpeg_icc_max_chunk_len;

		memcpy(marker, lf_encode_icc_signature, sizeof lf_encode_icc_signature);
		marker[sizeof lf_encode_icc_signature] = (uint8_t)(seg + 1);
		marker[sizeof lf_encode_icc_signature + 1] = (uint8_t)total_segments;
		memcpy(marker + sizeof lf_encode_icc_signature + jpeg_icc_seq_header_len, icc.p + offset, chunk);
		jpeg_write_marker(&enc->cinfo, JPEG_MARKER_ICC, marker,
		                  (unsigned int)(sizeof lf_encode_icc_signature + jpeg_icc_seq_header_len + chunk));
	}
}

/* Everything that cannot be embedded is rejected before compression begins, so a refused file leaves the encoder
   untouched and ready for the next one. */
static void jpeg_check_metadata_fits(lf_jpeg_encoder* enc, const lf_embedded_metadata* metadata)
{
	if (metadata->exif.len != 0)
	{
		jpeg_check_payload(enc,
		                   lf_is_exif_signature(metadata->exif) ? metadata->exif.len
		                                                        : sizeof lf_encode_exif_signature + metadata->exif.len,
		                   "exif");
	}
	if (metadata->iptc.len != 0 || metadata->photoshop.len != 0)
	{
		const dd_view_u8 iptc_resource = jpeg_iptc_resource(enc, &enc->storage, metadata->iptc);
		jpeg_records records = {NULL, 0, 0};
		size_t i;

		jpeg_photoshop_records(enc, metadata->photoshop, &records);
		for (i = 0; i < records.count; ++i)
		{
			const size_t size = jpeg_record_size(&records.items[i]);
			if (sizeof lf_encode_photoshop_signature + size > jpeg_max_marker_payload)
			{
				char text[128];
				(void)snprintf(text, sizeof text, "dropping oversized Photoshop resource (%zu bytes)", size);
				lf_notes_add(&enc->notes, dd_string_cstr(text));
			}
		}
		if (iptc_resource.len != 0)
		{
			jpeg_check_payload(enc, sizeof lf_encode_photoshop_signature + iptc_resource.len, "iptc");
		}
	}
	if (metadata->xmp.len != 0)
	{
		jpeg_check_payload(enc, sizeof lf_encode_xmp_signature + metadata->xmp.len, "xmp");
	}
	if (metadata->icc.len != 0)
	{
		const size_t icc_segments = (metadata->icc.len + jpeg_icc_max_chunk_len - 1) / jpeg_icc_max_chunk_len;

		if (icc_segments > jpeg_icc_max_segments)
		{
			char text[256];
			(void)snprintf(text, sizeof text,
			               "the icc profile is %zu bytes, needing %zu of the %zu APP2 segments JPEG allows",
			               metadata->icc.len, icc_segments, (size_t)jpeg_icc_max_segments);
			jpeg_stop(&enc->err, DD_TOO_LARGE, text);
		}
	}
}

/* The transform an orientation asks for: upright and none are no turn. */
static JXFORM_CODE jpeg_transform_of_orientation(dd_orientation orientation)
{
	switch (orientation)
	{
	case DD_ORIENTATION_NONE:
	case DD_ORIENTATION_TOP_LEFT: return JXFORM_NONE;
	case DD_ORIENTATION_TOP_RIGHT: return JXFORM_FLIP_H;
	case DD_ORIENTATION_BOTTOM_RIGHT: return JXFORM_ROT_180;
	case DD_ORIENTATION_BOTTOM_LEFT: return JXFORM_FLIP_V;
	case DD_ORIENTATION_LEFT_TOP: return JXFORM_TRANSPOSE;
	case DD_ORIENTATION_RIGHT_TOP: return JXFORM_ROT_90;
	case DD_ORIENTATION_RIGHT_BOTTOM: return JXFORM_TRANSVERSE;
	case DD_ORIENTATION_LEFT_BOTTOM: return JXFORM_ROT_270;
	}
	return JXFORM_NONE;
}

/* The transform a caller's choice of turn names, or false for one it does not name. */
static bool jpeg_transform_of(lf_jpeg_transform turn, JXFORM_CODE* out)
{
	switch (turn)
	{
	case LF_JPEG_TRANSFORM_NONE: *out = JXFORM_NONE; return true;
	case LF_JPEG_TRANSFORM_ROTATE90: *out = JXFORM_ROT_90; return true;
	case LF_JPEG_TRANSFORM_ROTATE180: *out = JXFORM_ROT_180; return true;
	case LF_JPEG_TRANSFORM_ROTATE270: *out = JXFORM_ROT_270; return true;
	case LF_JPEG_TRANSFORM_FLIP_HORIZONTAL: *out = JXFORM_FLIP_H; return true;
	case LF_JPEG_TRANSFORM_FLIP_VERTICAL: *out = JXFORM_FLIP_V; return true;
	case LF_JPEG_TRANSFORM_TRANSPOSE: *out = JXFORM_TRANSPOSE; return true;
	case LF_JPEG_TRANSFORM_TRANSVERSE: *out = JXFORM_TRANSVERSE; return true;
	}
	return false;
}

/* A copy of an EXIF block, "Exif\0\0" first, whose orientation is upright and whose sizes are the image's, written in
   place over the copy in out, which holds block's bytes: a turned image is already the way up the orientation asked
   for. */
static void jpeg_fix_dims(dd_view_u8 block, uint32_t width, uint32_t height, dd_slice_u8 out)
{
	lf_exif_number numbers[6];
	lf_exif_number_list list;

	LF_CHECK(out.len >= block.len);
	if (block.len != 0)
	{
		memcpy(out.p, block.p, block.len);
	}
	if (block.len <= sizeof lf_encode_exif_signature)
	{
		return;
	}
	numbers[0].directory = LF_EXIF_DIRECTORY_PRIMARY; /* Orientation */
	numbers[0].tag = 0x0112;
	numbers[0].value = 1;
	numbers[1].directory = LF_EXIF_DIRECTORY_THUMBNAIL;
	numbers[1].tag = 0x0112;
	numbers[1].value = 1;
	numbers[2].directory = LF_EXIF_DIRECTORY_EXIF; /* PixelXDimension */
	numbers[2].tag = 0xa002;
	numbers[2].value = width;
	numbers[3].directory = LF_EXIF_DIRECTORY_EXIF; /* PixelYDimension */
	numbers[3].tag = 0xa003;
	numbers[3].value = height;
	numbers[4].directory = LF_EXIF_DIRECTORY_INTEROPERABILITY; /* RelatedImageWidth */
	numbers[4].tag = 0x1001;
	numbers[4].value = width;
	numbers[5].directory = LF_EXIF_DIRECTORY_INTEROPERABILITY; /* RelatedImageLength */
	numbers[5].tag = 0x1002;
	numbers[5].value = height;
	list.p = numbers;
	list.len = 6;
	(void)lf_set_exif_numbers(lf_slice_u8_sub(out, sizeof lf_encode_exif_signature,
	                                          block.len - sizeof lf_encode_exif_signature),
	                          list);
}

/* The EXIF block a prefix and its body make, as one marker: a signature and the bytes after it. */
static void jpeg_write_prefixed(lf_jpeg_encoder* enc, uint32_t marker_code, dd_view_u8 prefix, dd_view_u8 body)
{
	size_t total;
	uint8_t* marker;

	if (!dd_add_size(prefix.len, body.len, &total))
	{
		jpeg_stop(&enc->err, DD_TOO_LARGE, "a metadata block is too large");
	}
	marker = (uint8_t*)dd_arena_alloc_uninit(&enc->storage, total, 1);
	if (marker == NULL)
	{
		jpeg_stop(&enc->err, DD_NO_MEMORY, "out of memory");
	}
	memcpy(marker, prefix.p, prefix.len);
	if (body.len != 0)
	{
		memcpy(marker + prefix.len, body.p, body.len);
	}
	jpeg_write_marker_checked(enc, marker_code, dd_view_u8_make(marker, total));
}

/* Writes the markers the image carries, after its header: its EXIF, Photoshop resources, XMP and ICC profile. Runs
   inside the caller's setjmp, which a refused block longjmps to. */
static void jpeg_begin(lf_jpeg_encoder* enc, uint32_t width, uint32_t height, dd_orientation orientation,
                       const lf_embedded_metadata* metadata, const lf_jpeg_options* options)
{
	j_compress_ptr cinfo = &enc->cinfo;
	const dd_view_u8 exif_signature = dd_view_u8_make(lf_encode_exif_signature, sizeof lf_encode_exif_signature);

	jpeg_check_metadata_fits(enc, metadata);
	jpeg_encoder_setup(enc, width, height, options);
	jpeg_start_compress(cinfo, TRUE);

	enc->result_width = cinfo->jpeg_width;
	enc->result_height = cinfo->jpeg_height;

	if (metadata->exif.len != 0)
	{
		if (lf_is_exif_signature(metadata->exif))
		{
			jpeg_write_marker_checked(enc, JPEG_MARKER_XMP_EXIF, metadata->exif);
		}
		else
		{
			jpeg_write_prefixed(enc, JPEG_MARKER_XMP_EXIF, exif_signature, metadata->exif);
		}
	}
	else if (orientation != DD_ORIENTATION_TOP_LEFT && orientation != DD_ORIENTATION_NONE)
	{
		const dd_view_u8 exif = lf_encode_orientation_exif(&enc->storage, lf_orientation_number(orientation));
		if (exif.p == NULL)
		{
			jpeg_stop(&enc->err, DD_NO_MEMORY, "out of memory");
		}
		jpeg_write_prefixed(enc, JPEG_MARKER_XMP_EXIF, exif_signature, exif);
	}
	if (metadata->iptc.len != 0 || metadata->photoshop.len != 0)
	{
		jpeg_write_photoshop_markers(enc, metadata->iptc, metadata->photoshop);
	}
	if (metadata->xmp.len != 0)
	{
		jpeg_write_prefixed(enc, JPEG_MARKER_XMP_EXIF,
		                    dd_view_u8_make(lf_encode_xmp_signature, sizeof lf_encode_xmp_signature), metadata->xmp);
	}
	if (metadata->icc.len != 0)
	{
		jpeg_write_icc_marker(enc, metadata->icc);
	}
}

dd_status lf_jpeg_encoder_start(lf_jpeg_encoder* enc, uint32_t width, uint32_t height, dd_orientation orientation,
                                const lf_embedded_metadata* metadata_in, const lf_jpeg_options* options_in,
                                const dd_file_writer* out, const lf_note_sink* notes, dd_error* error)
{
	const lf_jpeg_options defaults = lf_jpeg_options_default();
	/* volatile: kept in memory, so the longjmp back to the setjmp below cannot clobber them. */
	const lf_jpeg_options* volatile options = options_in != NULL ? options_in : &defaults;
	lf_embedded_metadata none;
	const lf_embedded_metadata* volatile metadata = metadata_in;
	jmp_buf jump;

	if (out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a writer is required");
	}
	if (metadata == NULL)
	{
		memset(&none, 0, sizeof none);
		metadata = &none;
	}
	dd_arena_restore(&enc->storage, enc->storage_mark);
	lf_notes_init(&enc->notes, &enc->storage, notes);
	enc->out = out;

	/* A JPEG says nothing of PQ or HLG, so a signal written as it is would show as SDR, washed out. */
	if (metadata->has_hdr)
	{
		return lf_fail(error, DD_UNSUPPORTED, "a JPEG cannot hold an HDR picture's signal: map it to SDR first");
	}

	enc->err.jump = &jump;
	if (setjmp(jump) != 0)
	{
		jpeg_abort_compress(&enc->cinfo);
		return lf_fail(error, enc->err.status, enc->err.message);
	}
	jpeg_begin(enc, width, height, orientation, metadata, options);
	return DD_OK;
}

dd_status lf_jpeg_encoder_write_rows(lf_jpeg_encoder* enc, lf_row_list rows, dd_error* error)
{
	jmp_buf jump;

	if (rows.len > UINT32_MAX)
	{
		rows.len = UINT32_MAX;
	}
	enc->err.jump = &jump;
	if (setjmp(jump) != 0)
	{
		jpeg_abort_compress(&enc->cinfo);
		return lf_fail(error, enc->err.status, enc->err.message);
	}
	/* jpeg_write_scanlines may consume fewer rows than offered; the caller resumes from lf_jpeg_encoder_next_row. */
	(void)jpeg_write_scanlines(&enc->cinfo, rows.p, (JDIMENSION)rows.len);
	return DD_OK;
}

uint32_t lf_jpeg_encoder_next_row(const lf_jpeg_encoder* enc)
{
	return enc->cinfo.next_scanline;
}

/* Finishes the image into out, its bytes in the output arena. The encode is abandoned, with DD_CANCELLED, when
   can_abort is set and the rows are not all in. */
static dd_status jpeg_complete(lf_jpeg_encoder* enc, bool can_abort, dd_view_u8* out, dd_error* error)
{
	jmp_buf jump;

	*out = dd_view_u8_make(NULL, 0);
	if (can_abort && enc->cinfo.next_scanline < enc->cinfo.image_height)
	{
		jpeg_abort_compress(&enc->cinfo);
		enc->result.p = NULL;
		enc->result.len = 0;
		enc->result.cap = 0;
		return lf_fail(error, DD_CANCELLED, "the JPEG was abandoned before its last row");
	}
	enc->err.jump = &jump;
	if (setjmp(jump) != 0)
	{
		jpeg_abort_compress(&enc->cinfo);
		enc->result.len = 0;
		return lf_fail(error, enc->err.status, enc->err.message);
	}
	jpeg_finish_compress(&enc->cinfo);
	*out = dd_view_u8_make(enc->result.p, enc->result.len);
	return DD_OK;
}

dd_status lf_jpeg_encoder_complete(lf_jpeg_encoder* enc, bool can_abort, uint64_t* written, dd_error* error)
{
	dd_view_u8 bytes;
	dd_status status;

	if (enc->out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "no image was started");
	}
	status = jpeg_complete(enc, can_abort, &bytes, error);
	if (status == DD_OK)
	{
		status = lf_encode_write(enc->out, bytes, error);
		if (status == DD_OK && written != NULL)
		{
			*written = (uint64_t)bytes.len;
		}
	}
	enc->result.len = 0;
	enc->out = NULL;
	enc->notes.sink = NULL;
	return status;
}

/* The view's rows, a chunk at a time copied into rows libjpeg may be handed. */
static dd_status jpeg_encode_rows(lf_jpeg_encoder* enc, const dd_image_view* image, dd_arena* arena, dd_error* error)
{
	const size_t row_bytes = lf_row_bytes(image);
	const uint32_t height = (uint32_t)image->height;
	uint8_t* chunk = (uint8_t*)dd_arena_array(arena, jpeg_encode_chunk, row_bytes, 8);
	uint8_t* rows[jpeg_encode_chunk];
	uint32_t i;

	if (chunk == NULL)
	{
		jpeg_abort_compress(&enc->cinfo);
		return lf_fail(error, lf_arena_status(arena), "out of memory");
	}
	for (i = 0; i < jpeg_encode_chunk; ++i)
	{
		rows[i] = chunk + (size_t)i * row_bytes;
	}
	while (enc->cinfo.next_scanline < height)
	{
		const uint32_t next = enc->cinfo.next_scanline;
		const uint32_t count = height - next < (uint32_t)jpeg_encode_chunk ? height - next
		                                                                   : (uint32_t)jpeg_encode_chunk;
		lf_row_list list;
		dd_status status;

		for (i = 0; i < count; ++i)
		{
			memcpy(rows[i], lf_row_of(image, next + i), row_bytes);
		}
		list.p = rows;
		list.len = count;
		status = lf_jpeg_encoder_write_rows(enc, list, error);
		if (status != DD_OK)
		{
			return status;
		}
		if (enc->cinfo.next_scanline == next)
		{
			jpeg_abort_compress(&enc->cinfo);
			return lf_fail(error, DD_MALFORMED, "libjpeg took no row");
		}
	}
	return DD_OK;
}

dd_status lf_jpeg_encoder_encode(lf_jpeg_encoder* enc, const dd_image_view* image, const lf_embedded_metadata* metadata,
                                 const lf_jpeg_options* options_in, dd_arena* scratch, const dd_file_writer* out,
                                 const lf_note_sink* notes, dd_error* error)
{
	const lf_jpeg_options defaults = lf_jpeg_options_default();
	const lf_jpeg_options* options = options_in != NULL ? options_in : &defaults;
	const bool gray = image->format == DD_PIXEL_GRAY8;
	lf_jpeg_options row_options;
	lf_scratch s;
	dd_status status;

	if (!gray && image->format != DD_PIXEL_BGRX8 && image->format != DD_PIXEL_BGRA8)
	{
		return lf_fail(error, DD_UNSUPPORTED, "a JPEG is written from bgrx8, bgra8 or gray8 pixels");
	}
	if (!lf_image_view_valid(image))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the view holds no picture to encode");
	}
	row_options = *options;
	row_options.grayscale = gray;
	row_options.bgr24 = false;

	status = lf_jpeg_encoder_start(enc, (uint32_t)image->width, (uint32_t)image->height, lf_orientation_of(image),
	                               metadata, &row_options, out, notes, error);
	if (status != DD_OK)
	{
		return status;
	}
	/* The rows' copies come from scratch, or from an arena over the encoder's own allocator. */
	lf_scratch_begin(&s, scratch, enc->output.alloc);
	status = jpeg_encode_rows(enc, image, s.arena, error);
	if (status == DD_OK)
	{
		status = lf_jpeg_encoder_complete(enc, true, NULL, error);
	}
	else
	{
		enc->out = NULL;
		enc->notes.sink = NULL;
	}
	lf_scratch_end(&s);
	return status;
}

uint32_t lf_jpeg_encoder_width(const lf_jpeg_encoder* enc)
{
	return enc->result_width;
}

uint32_t lf_jpeg_encoder_height(const lf_jpeg_encoder* enc)
{
	return enc->result_height;
}

/* ---- The transformer
   ---------------------------------------------------------------------------------------------- */

size_t lf_jpeg_transformer_size(void)
{
	return (sizeof(struct lf_jpeg_transformer) + 7u) & ~(size_t)7u;
}

dd_status lf_jpeg_transformer_init(dd_slice_u8 block, lf_jpeg_transformer** out)
{
	const size_t size = lf_jpeg_transformer_size();
	lf_jpeg_transformer* t;
	jmp_buf jump;

	if (block.p == NULL || block.len < size || ((uintptr_t)block.p & 7u) != 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(block.p, 0, size);
	t = (lf_jpeg_transformer*)(void*)block.p;
	t->size = size;
	t->dinfo.err = jpeg_std_error(&t->err.pub);
	t->err.pub.error_exit = jpeg_error_exit;
	t->err.pub.output_message = jpeg_output_message;
	t->err.jump = &jump;
	t->err.status = DD_OK;
	t->err.message[0] = '\0';
	if (setjmp(jump) != 0)
	{
		jpeg_destroy_decompress(&t->dinfo);
		return DD_NO_MEMORY;
	}
	jpeg_create_decompress(&t->dinfo);
	t->created = true;
	t->dinfo.src = &t->mem_source;
	t->mem_source.init_source = jpeg_source_noop;
	t->mem_source.fill_input_buffer = jpeg_fill_input_buffer;
	t->mem_source.skip_input_data = jpeg_skip_input_data;
	t->mem_source.resync_to_restart = jpeg_resync_to_restart;
	t->mem_source.term_source = jpeg_source_noop;
	t->mem_source.bytes_in_buffer = 0;
	t->mem_source.next_input_byte = NULL;
	t->err.jump = NULL;
	*out = t;
	return DD_OK;
}

dd_status lf_jpeg_transformer_create(const dd_allocator* alloc, lf_jpeg_transformer** out)
{
	const size_t size = lf_jpeg_transformer_size();
	uint8_t* p;
	dd_status status;

	if (alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	p = (uint8_t*)dd_alloc(alloc, size);
	if (p == NULL)
	{
		return DD_NO_MEMORY;
	}
	status = lf_jpeg_transformer_init(dd_slice_u8_make(p, size), out);
	if (status != DD_OK)
	{
		dd_free(alloc, p, size);
	}
	return status;
}

void lf_jpeg_transformer_close(lf_jpeg_transformer* t)
{
	if (t != NULL && t->created)
	{
		jpeg_destroy_decompress(&t->dinfo);
		t->created = false;
	}
}

void lf_jpeg_transformer_destroy(lf_jpeg_transformer* t, const dd_allocator* alloc)
{
	if (t == NULL)
	{
		return;
	}
	lf_jpeg_transformer_close(t);
	dd_free(alloc, t, t->size);
}

dd_status lf_jpeg_transformer_read_header(lf_jpeg_transformer* t, dd_view_u8 jpeg, dd_error* error)
{
	jmp_buf jump;

	/* The object is reused for every image. A stream that suspended part way through its header, or a turn that failed,
	   leaves parse state behind that this read would otherwise resume into. */
	jpeg_abort_decompress(&t->dinfo);
	t->mem_source.bytes_in_buffer = jpeg.len;
	t->mem_source.next_input_byte = jpeg.p;
	t->dinfo.src = &t->mem_source;

	t->err.jump = &jump;
	if (setjmp(jump) != 0)
	{
		return lf_fail(error, t->err.status, t->err.message);
	}
	/* Every byte is offered at once, so a header that is not whole has been cut short. */
	if (jpeg_read_header(&t->dinfo, TRUE) != JPEG_HEADER_OK)
	{
		return lf_fail(error, DD_TRUNCATED, "the JPEG ends before its header does");
	}
	return DD_OK;
}

uint32_t lf_jpeg_transformer_width(const lf_jpeg_transformer* t)
{
	return t->dinfo.image_width;
}

uint32_t lf_jpeg_transformer_height(const lf_jpeg_transformer* t)
{
	return t->dinfo.image_height;
}

static int64_t jpeg_round_up(int64_t value, int64_t to)
{
	return to > 0 ? (value + to - 1) / to * to : value;
}

int64_t lf_jpeg_transformer_coefficient_bytes(const lf_jpeg_transformer* t)
{
	const struct jpeg_decompress_struct* dinfo = &t->dinfo;
	int64_t result = 0;
	size_t components;
	size_t ci;

	/* In lossless mode a data unit is one sample rather than an 8x8 block, so width_in_blocks is the image width and no
	   coefficient array of this shape exists. block_size carries the data unit from the first SOF and is not touched by
	   the IDCT scaling jdmaster applies later. */
	if (dinfo->comp_info == NULL || dinfo->num_components <= 0 || dinfo->block_size != DCTSIZE)
	{
		return 0;
	}
	/* Both jdcoefct and transupp pad the array to a whole number of sampling blocks each way. */
	components = (size_t)dinfo->num_components;
	for (ci = 0; ci < components; ++ci)
	{
		const jpeg_component_info* comp = &dinfo->comp_info[ci];

		result += jpeg_round_up((int64_t)comp->width_in_blocks, comp->h_samp_factor) *
		          jpeg_round_up((int64_t)comp->height_in_blocks, comp->v_samp_factor) * (int64_t)sizeof(JBLOCK);
	}
	return result;
}

/* What a turn or a transform found, as a draft: its status and its text, and the JPEG it made. */
typedef struct jpeg_turn_draft
{
	lf_lossless_turn turn;
	dd_view_u8 data;
	dd_status status;
	char text[256];
} jpeg_turn_draft;

static void jpeg_turn_text(jpeg_turn_draft* d, dd_status status, const char* text)
{
	d->status = status;
	(void)snprintf(d->text, sizeof d->text, "%s", text);
}

/* Replaces an EXIF block's copy in the transformer's pool with one whose orientation is upright and whose sizes are
   width by height. */
static void jpeg_replace_exif(lf_jpeg_transformer* t, jpeg_saved_marker_ptr marker, uint32_t width, uint32_t height)
{
	const size_t len = marker->data_length;
	const dd_view_u8 block = dd_view_u8_make(marker->data, len);
	uint8_t* fixed = (uint8_t*)t->dinfo.mem->alloc_large((j_common_ptr)&t->dinfo, JPOOL_IMAGE, len);

	jpeg_fix_dims(block, width, height, dd_slice_u8_make(fixed, len));
	marker->data = fixed;
	marker->original_length = (unsigned int)len;
	marker->data_length = (unsigned int)len;
}

/* Finishes the encoder's image into out, its bytes in the output arena. The caller's jump must be armed. */
static void jpeg_finish_into(lf_jpeg_encoder* enc, dd_view_u8* out)
{
	jpeg_finish_compress(&enc->cinfo);
	*out = dd_view_u8_make(enc->result.p, enc->result.len);
}

static void jpeg_transform_setup(jpeg_transform_info* transformoption, JXFORM_CODE transform, bool perfect, bool trim,
                                 bool force_grayscale)
{
	memset(transformoption, 0, sizeof *transformoption);
	transformoption->perfect = perfect ? TRUE : FALSE;
	transformoption->slow_hflip = FALSE;
	transformoption->transform = transform;
	transformoption->trim = trim ? TRUE : FALSE;
	transformoption->force_grayscale = force_grayscale ? TRUE : FALSE;
	transformoption->crop = FALSE;
	transformoption->crop_width_set = JCROP_UNSET;
	transformoption->crop_height_set = JCROP_UNSET;
	transformoption->crop_xoffset_set = JCROP_UNSET;
	transformoption->crop_yoffset_set = JCROP_UNSET;
}

/* The turn itself: the JPEG's coefficients, rotated, written by the encoder. Called with both jumps armed. */
static void jpeg_turn_run(lf_jpeg_transformer* t, dd_view_u8 jpeg, lf_jpeg_encoder* encoder, dd_orientation orientation,
                          uint64_t budget, jpeg_turn_draft* d)
{
	const lf_jpeg_options encode_options = lf_jpeg_options_default();
	jpeg_transform_info transformoption;
	jvirt_barray_ptr* src_coef_arrays;
	jvirt_barray_ptr* dst_coef_arrays;
	jpeg_saved_marker_ptr marker;
	j_compress_ptr cinfo;

	t->mem_source.bytes_in_buffer = jpeg.len;
	t->mem_source.next_input_byte = jpeg.p;

	/* perfect refuses a turn that would land on a partial MCU. The alternative, trimming, drops up to 15 edge pixels
	   the user could see in the preview; the caller re-encodes those instead. */
	jpeg_transform_setup(&transformoption, jpeg_transform_of_orientation(orientation), true, false, false);

	/* Enable saving of extra markers that we want to copy */
	jcopy_markers_setup(&t->dinfo, JCOPYOPT_ALL);
	if (JPEG_HEADER_OK != jpeg_read_header(&t->dinfo, TRUE))
	{
		d->turn.invalid = true;
		d->turn.truncated = true;
		jpeg_turn_text(d, DD_TRUNCATED, "the JPEG header is incomplete");
		return;
	}
	d->turn.width = t->dinfo.image_width;
	d->turn.height = t->dinfo.image_height;

	/* Any space needed by a transform option must be requested before jpeg_read_coefficients so that memory allocation
	   will be done right. Requesting it allocates nothing yet, so the budget below still comes before anything
	   large. */
	if (jtransform_request_workspace(&t->dinfo, &transformoption) == FALSE)
	{
		/* Refused as imperfect: the caller takes the re-encode path. */
		d->turn.unsupported = true;
		jpeg_turn_text(d, DD_UNSUPPORTED, "the JPEG transform would move a partial MCU");
		return;
	}

	/* jpeg_read_coefficients holds every coefficient of the full-resolution image, and transupp requests a workspace
	   array the same size for every transform but a plain horizontal flip. Neither shrinks the way a decode does, so
	   the scaled budget a decode applies says nothing about a turn - and without this a hundred-megapixel photograph
	   reached libjpeg asking for gigabytes. Asked after the perfect test, so the caller is told why only for a turn
	   that could have been lossless: re-encoding that instead would hold the decoded picture and a turned copy, more
	   than this was refused for, and lose quality besides. */
	d->turn.workspace_bytes = lf_jpeg_transformer_coefficient_bytes(t) * 2;
	if ((uint64_t)d->turn.workspace_bytes > budget)
	{
		d->turn.over_budget = true;
		jpeg_turn_text(d, DD_LIMIT, "the JPEG coefficient transform exceeds its memory budget");
		return;
	}

	jpeg_encoder_setup(encoder, t->dinfo.image_width, t->dinfo.image_height, &encode_options);
	src_coef_arrays = jpeg_read_coefficients(&t->dinfo);
	/* Null means libjpeg suspended. The source manager offers the whole file at once, so that only happens when the
	   entropy data ends early, and transupp indexes this array unchecked. */
	if (src_coef_arrays == NULL)
	{
		d->turn.invalid = true;
		d->turn.truncated = true;
		jpeg_turn_text(d, DD_TRUNCATED, "the JPEG coefficient stream is incomplete");
		return;
	}

	cinfo = &encoder->cinfo;
	jpeg_copy_critical_parameters(&t->dinfo, cinfo);
	dst_coef_arrays = jtransform_adjust_parameters(&t->dinfo, cinfo, src_coef_arrays, &transformoption);
	jpeg_write_coefficients(cinfo, dst_coef_arrays);

	/* Example of code that also updates thumbnail: https://github.com/kraxel/fbida/blob/master/jpegtools.c */
	for (marker = t->dinfo.marker_list; marker != NULL; marker = marker->next)
	{
		const dd_view_u8 block = dd_view_u8_make(marker->data, marker->data_length);
		if (marker->marker == JPEG_MARKER_XMP_EXIF && lf_is_exif_signature(block))
		{
			jpeg_replace_exif(t, marker, cinfo->image_width, cinfo->image_height);
		}
	}
	jcopy_markers_execute(&t->dinfo, cinfo, JCOPYOPT_ALL);
	jtransform_execute_transform(&t->dinfo, cinfo, src_coef_arrays, &transformoption);
	jpeg_finish_into(encoder, &d->data);
	jpeg_finish_decompress(&t->dinfo);
}

/* What a libjpeg failure in a turn or a transform answers: the status of whichever object failed, its text, and no
   data. */
static void jpeg_turn_failed(jpeg_turn_draft* d, const lf_jpeg_transformer* t, const lf_jpeg_encoder* encoder)
{
	const lf_jpeg_error* err = t->err.status != DD_OK ? &t->err : &encoder->err;
	const bool memory = err->status == DD_NO_MEMORY || err->status == DD_LIMIT;

	d->data = dd_view_u8_make(NULL, 0);
	d->turn.out_of_memory = memory;
	d->turn.invalid = !memory;
	jpeg_turn_text(d, err->status, memory ? "not enough memory for the JPEG coefficient transform" : err->message);
}

/* Clears what a turn or a transform leaves in either codec, so the next use starts clean. */
static void jpeg_reset_codecs(lf_jpeg_transformer* t, lf_jpeg_encoder* encoder)
{
	jpeg_abort_decompress(&t->dinfo);
	jpeg_abort_compress(&encoder->cinfo);
}

/* What a turn or a transform answers: its outcome in *turn, its JPEG written to out when it made one. */
static dd_status jpeg_turn_finish(jpeg_turn_draft* d, const dd_file_writer* out, lf_lossless_turn* turn,
                                  dd_error* error)
{
	dd_status status = d->status;

	if (status == DD_OK && d->data.len == 0)
	{
		jpeg_turn_text(d, DD_MALFORMED, "the JPEG transform made nothing");
		status = DD_MALFORMED;
	}
	if (status == DD_OK)
	{
		status = lf_encode_write(out, d->data, error);
		if (status == DD_OK)
		{
			d->turn.written = (uint64_t)d->data.len;
		}
	}
	else
	{
		(void)lf_fail(error, status, d->text);
	}
	*turn = d->turn;
	return status;
}

/* The turn with both objects' jumps armed. Both are long-lived, and every libjpeg call can stop: a failure in either
   returns here, and the caller leaves both reset, so one unreadable file cannot leave the decoder or the encoder
   mid-operation. */
static void jpeg_turn_guarded(lf_jpeg_transformer* t, dd_view_u8 jpeg, lf_jpeg_encoder* encoder,
                              dd_orientation orientation, uint64_t budget, jpeg_turn_draft* d)
{
	jmp_buf transformer_jump;
	jmp_buf encoder_jump;

	t->err.jump = &transformer_jump;
	encoder->err.jump = &encoder_jump;
	if (setjmp(transformer_jump) != 0)
	{
		jpeg_turn_failed(d, t, encoder);
	}
	else if (setjmp(encoder_jump) != 0)
	{
		jpeg_turn_failed(d, t, encoder);
	}
	else
	{
		jpeg_turn_run(t, jpeg, encoder, orientation, budget, d);
	}
	t->err.jump = NULL;
	encoder->err.jump = NULL;
}

dd_status lf_jpeg_transformer_turn(lf_jpeg_transformer* t, dd_view_u8 jpeg, lf_jpeg_encoder* encoder,
                                   dd_orientation orientation, uint64_t budget, const dd_file_writer* out,
                                   lf_lossless_turn* turn, dd_error* error)
{
	jpeg_turn_draft d;

	memset(&d, 0, sizeof d);
	memset(turn, 0, sizeof *turn);
	if (out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a writer is required");
	}
	d.status = DD_OK;
	jpeg_reset_codecs(t, encoder);
	t->err.status = DD_OK;
	encoder->err.status = DD_OK;
	jpeg_turn_guarded(t, jpeg, encoder, orientation, budget, &d);
	jpeg_reset_codecs(t, encoder);
	return jpeg_turn_finish(&d, out, turn, error);
}

/* Reports progress, step of four, and whether the caller has asked the transform to stop. */
static bool jpeg_transform_stop(const lf_jpeg_transform_options* options, uint32_t step, jpeg_turn_draft* d)
{
	if (!dd_progress_report(options->progress, step, 4))
	{
		d->turn.cancelled = true;
		jpeg_turn_text(d, DD_CANCELLED, "JPEG transformation was cancelled");
		return true;
	}
	return false;
}

/* The explicit transform with the caller's choices. Called with both jumps armed. */
static void jpeg_transform_run(lf_jpeg_transformer* t, dd_view_u8 jpeg, lf_jpeg_encoder* encoder,
                               const lf_jpeg_transform_options* options, jpeg_turn_draft* d)
{
	const lf_jpeg_options encode_options = lf_jpeg_options_default();
	JXFORM_CODE transform;
	jpeg_transform_info transformoption;
	jvirt_barray_ptr* source_coefficients;
	jvirt_barray_ptr* destination_coefficients;
	jpeg_saved_marker_ptr marker;
	j_compress_ptr destination;
	int64_t coefficients;

	if (jpeg.len < 2 || jpeg.p[0] != 0xff || jpeg.p[1] != 0xd8)
	{
		d->turn.unsupported = true;
		jpeg_turn_text(d, DD_UNSUPPORTED, "the input is not a JPEG");
		return;
	}
	if (!jpeg_transform_of(options->transform, &transform))
	{
		d->turn.unsupported = true;
		jpeg_turn_text(d, DD_UNSUPPORTED, "the JPEG transform is not supported");
		return;
	}
	if (jpeg_transform_stop(options, 0, d))
	{
		return;
	}

	t->mem_source.bytes_in_buffer = jpeg.len;
	t->mem_source.next_input_byte = jpeg.p;
	jpeg_transform_setup(&transformoption, transform,
	                     options->policy == LF_JPEG_TRANSFORM_POLICY_PERFECT && !options->trim, options->trim,
	                     options->force_grayscale);

	jcopy_markers_setup(&t->dinfo, JCOPYOPT_ALL);
	if (JPEG_HEADER_OK != jpeg_read_header(&t->dinfo, TRUE))
	{
		d->turn.invalid = true;
		jpeg_turn_text(d, DD_MALFORMED, "the JPEG header is incomplete");
		return;
	}
	d->turn.width = t->dinfo.image_width;
	d->turn.height = t->dinfo.image_height;
	if (jpeg_transform_stop(options, 1, d))
	{
		return;
	}

	if (jtransform_request_workspace(&t->dinfo, &transformoption) == FALSE)
	{
		d->turn.unsupported = true;
		jpeg_turn_text(d, DD_UNSUPPORTED, "the JPEG transform would move a partial MCU");
		return;
	}
	coefficients = lf_jpeg_transformer_coefficient_bytes(t);
	if (coefficients <= 0 || coefficients > INT64_MAX / 2)
	{
		d->turn.unsupported = true;
		jpeg_turn_text(d, DD_UNSUPPORTED, "the JPEG has no transformable DCT coefficient array");
		return;
	}
	d->turn.workspace_bytes = coefficients * 2;
	if ((uint64_t)d->turn.workspace_bytes > options->maximum_bytes)
	{
		d->turn.over_budget = true;
		jpeg_turn_text(d, DD_LIMIT, "the JPEG coefficient transform exceeds its memory budget");
		return;
	}

	jpeg_encoder_setup(encoder, t->dinfo.image_width, t->dinfo.image_height, &encode_options);
	source_coefficients = jpeg_read_coefficients(&t->dinfo);
	if (source_coefficients == NULL)
	{
		d->turn.invalid = true;
		d->turn.truncated = true;
		jpeg_turn_text(d, DD_TRUNCATED, "the JPEG coefficient stream is incomplete");
		return;
	}
	if (jpeg_transform_stop(options, 2, d))
	{
		return;
	}

	destination = &encoder->cinfo;
	jpeg_copy_critical_parameters(&t->dinfo, destination);
	destination->optimize_coding = options->optimize_coding ? TRUE : FALSE;
	if (options->progressive)
	{
		jpeg_simple_progression(destination);
	}
	destination_coefficients = jtransform_adjust_parameters(&t->dinfo, destination, source_coefficients,
	                                                        &transformoption);
	if (options->has_density)
	{
		destination->density_unit = (UINT8)options->density.unit;
		destination->X_density = options->density.x;
		destination->Y_density = options->density.y;
	}
	jpeg_write_coefficients(destination, destination_coefficients);

	for (marker = t->dinfo.marker_list; marker != NULL; marker = marker->next)
	{
		const dd_view_u8 block = dd_view_u8_make(marker->data, marker->data_length);
		if (marker->marker == JPEG_MARKER_XMP_EXIF && lf_is_exif_signature(block))
		{
			jpeg_replace_exif(t, marker, destination->image_width, destination->image_height);
		}
	}
	jcopy_markers_execute(&t->dinfo, destination, JCOPYOPT_ALL);
	jtransform_execute_transform(&t->dinfo, destination, source_coefficients, &transformoption);
	if (jpeg_transform_stop(options, 3, d))
	{
		return;
	}
	jpeg_finish_into(encoder, &d->data);
	jpeg_finish_decompress(&t->dinfo);
	(void)dd_progress_report(options->progress, 4, 4);
}

/* The transform with both objects' jumps armed, as the turn's are. */
static void jpeg_transform_guarded(lf_jpeg_transformer* t, dd_view_u8 jpeg, lf_jpeg_encoder* encoder,
                                   const lf_jpeg_transform_options* options, jpeg_turn_draft* d)
{
	jmp_buf transformer_jump;
	jmp_buf encoder_jump;

	t->err.jump = &transformer_jump;
	encoder->err.jump = &encoder_jump;
	if (setjmp(transformer_jump) != 0)
	{
		jpeg_turn_failed(d, t, encoder);
	}
	else if (setjmp(encoder_jump) != 0)
	{
		jpeg_turn_failed(d, t, encoder);
	}
	else
	{
		jpeg_transform_run(t, jpeg, encoder, options, d);
	}
	t->err.jump = NULL;
	encoder->err.jump = NULL;
}

dd_status lf_jpeg_transformer_transform(lf_jpeg_transformer* t, dd_view_u8 jpeg, lf_jpeg_encoder* encoder,
                                        const lf_jpeg_transform_options* options_in, const dd_file_writer* out,
                                        lf_lossless_turn* turn, dd_error* error)
{
	const lf_jpeg_transform_options defaults = lf_jpeg_transform_options_default();
	const lf_jpeg_transform_options* options = options_in != NULL ? options_in : &defaults;
	jpeg_turn_draft d;

	memset(&d, 0, sizeof d);
	memset(turn, 0, sizeof *turn);
	if (out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a writer is required");
	}
	d.status = DD_OK;

	/* A density the JFIF header cannot hold, or a unit it does not name, is refused before anything is read. */
	if (options->has_density &&
	    ((uint32_t)options->density.unit > 2 || options->density.x == 0 || options->density.y == 0))
	{
		d.turn.invalid = true;
		jpeg_turn_text(&d, DD_INVALID_ARGUMENT, "invalid JFIF output density");
	}
	else
	{
		jpeg_reset_codecs(t, encoder);
		t->err.status = DD_OK;
		encoder->err.status = DD_OK;
		jpeg_transform_guarded(t, jpeg, encoder, options, &d);
		jpeg_reset_codecs(t, encoder);
	}
	return jpeg_turn_finish(&d, out, turn, error);
}
