// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The fuzzing harness: every reader libfiles has run over one input - identification, the scan, each part it
// locates read back, the packed scan, properties, the media scan and its properties, a decode bounded in size and
// memory, and the input as an EXIF, IPTC, ICC or XMP block - each with memory from a tally that must be empty again
// when the input is done. libFuzzer's entry; fuzz_standalone_main.c runs it over files without libFuzzer.

#include "dd.h"
#include "dd_test.h"

#include "libfiles/decode.h"
#include "libfiles/document.h"
#include "libfiles/exif.h"
#include "libfiles/exif_listing.h"
#include "libfiles/icc.h"
#include "libfiles/identify.h"
#include "libfiles/iptc.h"
#include "libfiles/media.h"
#include "libfiles/properties.h"
#include "libfiles/raw.h"
#include "libfiles/scan.h"
#include "libfiles/xmp.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

/* The most a decode may write, so that a header claiming a huge image cannot exhaust the fuzzer's memory. */
enum
{
	FUZZ_MAX_DIMENSION = 2048,
	FUZZ_MAX_BYTES = 2 * 1024 * 1024
};

/* A sink that takes a frame only when it is small, into one block from the tally. */
typedef struct fuzz_sink
{
	const dd_allocator* alloc;
	uint8_t* pixels;
	size_t size;
} fuzz_sink;

static bool fuzz_frame_fits(const lf_frame_info* frame, size_t* stride, size_t* size)
{
	if (frame->width == 0 || frame->height == 0 || frame->width > FUZZ_MAX_DIMENSION ||
	    frame->height > FUZZ_MAX_DIMENSION || frame->working_bytes > FUZZ_MAX_BYTES)
	{
		return false;
	}
	return lf_frame_layout(frame, stride, size) && *size != 0 && *size <= FUZZ_MAX_BYTES;
}

static bool fuzz_accept(void* ctx, const lf_frame_info* frame)
{
	size_t stride = 0;
	size_t size = 0;
	(void)ctx;
	return fuzz_frame_fits(frame, &stride, &size);
}

static dd_image_slice fuzz_allocate(void* ctx, const lf_frame_info* frame)
{
	fuzz_sink* sink = (fuzz_sink*)ctx;
	dd_image_slice slice;
	size_t stride = 0;
	size_t size = 0;

	memset(&slice, 0, sizeof slice);
	if (sink->pixels != NULL || !fuzz_frame_fits(frame, &stride, &size))
	{
		return slice;
	}
	sink->pixels = (uint8_t*)dd_alloc(sink->alloc, size);
	if (sink->pixels == NULL)
	{
		return slice;
	}
	sink->size = size;
	memset(sink->pixels, 0, size);
	slice.pixels = sink->pixels;
	slice.stride = (ptrdiff_t)stride;
	slice.width = (int32_t)frame->width;
	slice.height = (int32_t)frame->height;
	slice.format = frame->format;
	return slice;
}

/* Decodes as a viewer would - reduced towards a thumbnail's size, NV12 and 16 bits allowed, mapped to sRGB - into the
   small sink. */
static void fuzz_decode(const dd_file_reader* file, const dd_allocator* alloc, dd_arena* scratch)
{
	lf_decoder* decoder = NULL;
	lf_decode_options options = lf_decode_options_default();
	lf_decode_outcome outcome;
	lf_image_sink sink;
	fuzz_sink target;

	if (lf_decoder_create(alloc, &decoder) != DD_OK)
	{
		return;
	}
	target.alloc = alloc;
	target.pixels = NULL;
	target.size = 0;
	sink.ctx = &target;
	sink.accept = fuzz_accept;
	sink.allocate = fuzz_allocate;
	sink.cancelled = NULL;
	sink.warning = NULL;
	options.target_width = 256;
	options.target_height = 256;
	options.allow_nv12 = true;
	options.allow_16bit = true;
	options.map_to_srgb = true;
	(void)lf_decoder_decode(decoder, file, &options, alloc, scratch, &sink, &outcome, NULL);
	if (target.pixels != NULL)
	{
		dd_free(alloc, target.pixels, target.size);
	}
	lf_decoder_destroy(decoder, alloc);
}

/* Frees a block a pack gave, when the call made one. */
static void release(const dd_block* block, dd_status status, const dd_allocator* alloc)
{
	if (status == DD_OK && block != NULL)
	{
		dd_block_free(block, alloc);
	}
}

/* Reads back each stored part the record locates, into a buffer of the size its locator gives. */
static void read_parts(const dd_file_reader* file, const lf_scan_record* record, const dd_allocator* alloc)
{
	size_t i;

	for (i = 0; i < LF_PART_COUNT; ++i)
	{
		const lf_locator* part = &record->parts[i];
		const size_t n = (size_t)part->stored;
		uint8_t* p;

		if (!lf_locator_stored(part) || part->stored > record->file_size || n == 0)
		{
			continue;
		}
		p = (uint8_t*)dd_alloc(alloc, n);
		if (p != NULL)
		{
			(void)lf_read_part(file, part, dd_slice_u8_make(p, n), NULL, NULL);
			dd_free(alloc, p, n);
		}
	}
}

static void fuzz_file(const dd_file_reader* file, const dd_allocator* alloc, dd_arena* scratch)
{
	lf_scan_options options;
	lf_scan_record record;
	dd_pack pack = dd_pack_alloc(alloc);
	const lf_scan_parts* parts = NULL;
	const lf_properties_result* properties = NULL;
	const lf_media_scan_result* media = NULL;
	dd_status status;

	(void)lf_identify_file(file);
	if (lf_scan(file, NULL, scratch, &record, NULL) == DD_OK)
	{
		read_parts(file, &record, alloc);
	}

	options.intent = LF_SCAN_INTENT_INSPECT;
	options.limits = lf_scan_limits_default();
	status = lf_scan_pack(file, &options, scratch, &pack, &parts, NULL);
	if (status == DD_OK)
	{
		const lf_properties_result* scanned = NULL;
		const dd_status read = lf_read_properties_scanned(parts, scratch, &pack, &scanned, NULL);
		release(read == DD_OK ? &scanned->block : NULL, read, alloc);
		release(&parts->block, status, alloc);
	}

	status = lf_read_properties(file, NULL, scratch, &pack, &properties, NULL);
	release(status == DD_OK ? &properties->block : NULL, status, alloc);

	status = lf_scan_media(file, &options, scratch, &pack, &media, NULL);
	if (status == DD_OK)
	{
		const lf_properties_result* scanned = NULL;
		const dd_status read = lf_read_properties_media_scanned(media, scratch, &pack, &scanned, NULL);
		release(read == DD_OK ? &scanned->block : NULL, read, alloc);
		release(&media->block, status, alloc);
	}
}

static bool fuzz_begin_page(void* ctx, const lf_document_frame* frame)
{
	bool* started = ctx;
	if (*started || frame->width > FUZZ_MAX_DIMENSION || frame->height > FUZZ_MAX_DIMENSION ||
	    (uint64_t)frame->width * frame->height > FUZZ_MAX_BYTES / 4)
	{
		return false;
	}
	*started = true;
	return true;
}

static void fuzz_row(void* ctx, uint32_t y, dd_view_u8 bytes)
{
	(void)ctx;
	if (y >= FUZZ_MAX_DIMENSION || bytes.len == 0 || bytes.p == NULL)
	{
		abort();
	}
}

static void fuzz_index_decoders(dd_view_u8 bytes, const dd_file_reader* file, const dd_allocator* alloc,
                                dd_arena* scratch)
{
	const lf_file_type type = lf_identify(bytes);
	if (type == LF_FILE_TYPE_TIFF || type == LF_FILE_TYPE_PSD)
	{
		bool started = false;
		lf_document_sink sink = {0};
		lf_document_options options = lf_document_options_default();
		lf_document_outcome outcome;
		options.maximum_working_bytes = FUZZ_MAX_BYTES;
		sink.ctx = &started;
		sink.begin_frame = fuzz_begin_page;
		sink.row = fuzz_row;
		(void)lf_decode_document(file, type == LF_FILE_TYPE_TIFF ? LF_IMAGE_FORMAT_TIFF : LF_IMAGE_FORMAT_PSD, &options,
		                         alloc, scratch, &sink, &outcome, NULL);
	}
	const bool x3f = bytes.len >= 4 && memcmp(bytes.p, "FOVb", 4) == 0;
	if (x3f || type == LF_FILE_TYPE_TIFF)
	{
		dd_pack pack = dd_pack_alloc(alloc);
		const lf_raw_scan_result* raw = NULL;
		const dd_status status = lf_scan_raw(file, dd_string_cstr(x3f ? "input.x3f" : "input.dng"),
		                                     LF_SCAN_INTENT_INDEX, alloc, scratch, NULL, &pack, &raw, NULL);
		release(status == DD_OK ? &raw->block : NULL, status, alloc);
	}
}

static void fuzz_blocks(dd_view_u8 bytes, const dd_allocator* alloc, dd_arena* scratch)
{
	dd_pack pack = dd_pack_alloc(alloc);
	const lf_exif_metadata* exif = NULL;
	const lf_exif_listing* listing = NULL;
	const lf_iptc_fields* iptc = NULL;
	const lf_iptc_listing* iptc_listing = NULL;
	const lf_icc_summary* icc = NULL;
	const lf_structure_listing* icc_listing = NULL;
	const lf_xmp_text* text = NULL;
	lf_xmp_meta* meta = NULL;
	lf_srgb_mapping mapping;
	dd_status status;

	status = lf_read_exif(bytes, scratch, &pack, &exif, NULL);
	release(status == DD_OK ? &exif->block : NULL, status, alloc);
	status = lf_list_exif(bytes, NULL, scratch, &pack, &listing, NULL);
	release(status == DD_OK ? &listing->block : NULL, status, alloc);
	status = lf_read_iptc(bytes, scratch, &pack, &iptc, NULL);
	release(status == DD_OK ? &iptc->block : NULL, status, alloc);
	status = lf_list_iptc(bytes, scratch, &pack, &iptc_listing, NULL);
	release(status == DD_OK ? &iptc_listing->block : NULL, status, alloc);
	status = lf_summarize_icc(bytes, scratch, &pack, &icc, NULL);
	release(status == DD_OK ? &icc->block : NULL, status, alloc);
	status = lf_list_icc(bytes, scratch, &pack, &icc_listing, NULL);
	release(status == DD_OK ? &icc_listing->block : NULL, status, alloc);
	(void)lf_icc_srgb_mapping(bytes, scratch, &mapping);
	(void)lf_summarize_exif(bytes);

	if (lf_xmp_meta_create(alloc, &meta) == DD_OK)
	{
		if (lf_xmp_meta_parse(meta, dd_string_of_bytes(bytes)))
		{
			status = lf_xmp_serialize(meta, NULL, scratch, &pack, &text, NULL);
			release(status == DD_OK ? &text->block : NULL, status, alloc);
		}
		lf_xmp_meta_destroy(meta, alloc);
	}
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
	dd_tally tally;
	dd_arena scratch;
	dd_view_file view;
	dd_file_reader file;

	dd_tally_init(&tally);
	dd_arena_init_growable(&scratch, &tally.alloc, 65536);
	view.bytes = dd_view_u8_make(data, size);
	file = dd_view_file_reader(&view);

	fuzz_file(&file, &tally.alloc, &scratch);
	fuzz_decode(&file, &tally.alloc, &scratch);
	fuzz_index_decoders(view.bytes, &file, &tally.alloc, &scratch);
	fuzz_blocks(view.bytes, &tally.alloc, &scratch);

	dd_arena_free(&scratch);
	if (tally.live_count != 0 || tally.bad_frees != 0)
	{
		abort();
	}
	return 0;
}
