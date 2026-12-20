// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Decoding a PNG with libpng into memory the caller provides: as B8G8R8A8, every colour type and bit depth
// brought to 8 bits a channel with an alpha channel - opaque where the file has none - and corrected for an sRGB
// display when the file gives its gamma and no sRGB chunk, or an iCCP profile the decode maps; or, for a 16-bit PNG and
// a caller that takes sixteen bits, as R16G16B16A16. A PNG whose cICP chunk names PQ or HLG is an HDR still, mapped to
// SDR as hdr_internal.h describes, or kept as its signal, at sixteen bits, for a caller that keeps HDR. And a PNG as a
// native document, its stored samples kept. A fenced adapter to libpng: libpng allocates through the caller's
// allocator, and its fatal errors leave it by the longjmp libpng's own error handling is built on, to a setjmp guarding
// the call.

#include "decode_internal.h"

#include "codec_memory_internal.h"
#include "document_internal.h"
#include "hdr_internal.h"
#include "libfiles/exif.h"
#include "libfiles/icc.h"
#include "libfiles/scan.h"
#include "pixels_internal.h"
#include "scan_internal.h"

#include <png.h>

#include <setjmp.h>
#include <stdio.h>
#include <string.h>

static const uint8_t png_signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};

/* libpng's callbacks reach this through their pointers: the file, read forward from just past the signature, the decode
   or the document the warnings go to, the allocator libpng takes its memory from, and why a read or a warning stopped
   libpng. It lives in the scratch arena, so what a longjmp out of libpng leaves behind is read from memory the longjmp
   did not change. */
typedef struct png_source
{
	lf_file* file;
	uint64_t pos;
	lf_decode_context* context;
	lf_document_decode* document;
	dd_allocator alloc;
	char message[256];
	bool truncated;
	bool resource_limit;
} png_source;

/* What the display decode keeps across libpng's jump: the frame it describes and whether its rows were written. */
typedef struct png_decode_state
{
	lf_frame_info frame;
	bool wrote;
} png_decode_state;

static void png_message(png_source* source, const char* text)
{
	(void)snprintf(source->message, sizeof source->message, "%s", text);
}

static png_voidp PNGCBAPI png_take(png_structp png, png_alloc_size_t size)
{
	const png_source* source = (const png_source*)png_get_mem_ptr(png);
	return lf_codec_alloc(&source->alloc, (size_t)size);
}

static void PNGCBAPI png_give_back(png_structp png, png_voidp p)
{
	const png_source* source = (const png_source*)png_get_mem_ptr(png);
	lf_codec_free(&source->alloc, p);
}

/* libpng's fatal errors: the message is kept, and libpng's own jump returns to the setjmp the reader made. A refused
   allocation reaches here too, in libpng's words. */
static void PNGCBAPI png_on_error(png_structp png, png_const_charp message)
{
	png_source* source = (png_source*)png_get_error_ptr(png);
	png_message(source, message != NULL && *message != '\0' ? message : "libpng failed");
	png_longjmp(png, 1);
}

/* Benign errors arrive here too: a chunk whose CRC is wrong, say, which libpng then skips. */
static void PNGCBAPI png_on_warning(png_structp png, png_const_charp message)
{
	png_source* source = (png_source*)png_get_error_ptr(png);
	const dd_string text = dd_string_cstr(message != NULL ? message : "");

	if (source->context != NULL)
	{
		lf_decode_warn(source->context, text);
	}
	else
	{
		lf_document_warn(source->document, text);
	}
}

/* A read past what the file holds is the file cut short, which stops libpng's reader; a window the read could not take
   is a resource limit. */
static void PNGCBAPI png_on_read(png_structp png, png_bytep data, png_size_t length)
{
	png_source* source = (png_source*)png_get_io_ptr(png);

	lf_file_read(source->file, source->pos, lf_slice_u8_make(data, length));
	if (!lf_file_ok(source->file))
	{
		if (source->file->failed == DD_LIMIT || source->file->failed == DD_NO_MEMORY)
		{
			source->resource_limit = true;
			png_message(source, source->document != NULL ? "not enough memory to read the PNG" : "out of memory");
		}
		else
		{
			source->truncated = true;
			png_message(source, source->file->failed == DD_TRUNCATED   ? "read past the end of the file"
			                    : source->file->failed == DD_TOO_LARGE ? "read too large to hold"
			                                                           : "the file could not be read");
		}
		png_longjmp(png, 1);
	}
	source->pos += length;
}

/* The file has an iCCP profile, and the decode is to map the colours it describes to sRGB. */
static bool png_mapped_profile(png_structp png, png_infop info, dd_arena* scratch)
{
	png_charp name = NULL;
	int compression = 0;
	png_bytep profile = NULL;
	png_uint_32 length = 0;

	return png_get_iCCP(png, info, &name, &compression, &profile, &length) != 0 && profile != NULL && length > 0 &&
	       lf_icc_maps_to_srgb(lf_view_u8_make(profile, length), scratch);
}

/* What a cICP chunk naming PQ or HLG says of an HDR still, with its cLLI and mDCV: false for a PNG without one. */
static bool png_describe_hdr(png_structp png, png_infop info, lf_hdr_description* hdr)
{
	png_byte primaries = 0;
	png_byte transfer = 0;
	png_byte matrix = 0;
	png_byte full_range = 0;
	lf_hdr_transfer hdr_transfer = LF_HDR_TRANSFER_PQ;
	double max_cll = 0.0;
	double max_fall = 0.0;
	double wx = 0;
	double wy = 0;
	double rx = 0;
	double ry = 0;
	double gx = 0;
	double gy = 0;
	double bx = 0;
	double by = 0;
	double max_lum = 0;
	double min_lum = 0;

	if (png_get_cICP(png, info, &primaries, &transfer, &matrix, &full_range) == 0 ||
	    !lf_hdr_transfer_of((uint32_t)transfer, &hdr_transfer))
	{
		return false;
	}
	memset(hdr, 0, sizeof *hdr);
	hdr->transfer = (uint32_t)hdr_transfer;
	hdr->colour_primaries = primaries;
	/* Primaries it does not name are taken as BT.709's, as they always were. */
	if (!lf_chromaticities_of(primaries, &hdr->primaries))
	{
		memset(&hdr->primaries, 0, sizeof hdr->primaries);
	}
	if (png_get_cLLI(png, info, &max_cll, &max_fall) != 0)
	{
		hdr->max_cll = max_cll;
		hdr->max_fall = max_fall;
	}
	if (png_get_mDCV(png, info, &wx, &wy, &rx, &ry, &gx, &gy, &bx, &by, &max_lum, &min_lum) != 0)
	{
		hdr->has_mastering = 1;
		hdr->mastering.primaries.red_x = rx;
		hdr->mastering.primaries.red_y = ry;
		hdr->mastering.primaries.green_x = gx;
		hdr->mastering.primaries.green_y = gy;
		hdr->mastering.primaries.blue_x = bx;
		hdr->mastering.primaries.blue_y = by;
		hdr->mastering.primaries.white_x = wx;
		hdr->mastering.primaries.white_y = wy;
		hdr->mastering.max_luminance = max_lum;
		hdr->mastering.min_luminance = min_lum;
	}
	return true;
}

/* The decode proper: the header, the transformations that bring the samples to the sink's format, and the rows libpng
   reads into the sink's memory. Errors leave libpng by its longjmp to the setjmp in lf_decode_png. */
static dd_status png_read_frame(lf_decode_context* context, png_structp png, png_infop info, png_source* source,
                                png_decode_state* state)
{
	const lf_decode_options* options = context->options;
	lf_frame_info* frame = &state->frame;
	uint32_t width;
	uint32_t height;
	int bit_depth = 0;
	int color_type = 0;
	lf_hdr_description hdr;
	bool have_hdr;
	bool has_alpha;
	bool keep;
	bool wide;
	bool read_wide;
	lf_frame_memory pixels;
	double file_gamma = 0.0;
	size_t signal_stride;
	dd_slice_u8 signal = dd_slice_u8_make(NULL, 0);
	uint8_t** rows;
	uint32_t y;
	png_uint_32 w = 0;
	png_uint_32 h = 0;
	dd_status status;

	png_set_read_fn(png, source, png_on_read);
	png_set_sig_bytes(png, (int)sizeof png_signature);
	png_read_info(png, info);
	(void)png_get_IHDR(png, info, &w, &h, &bit_depth, &color_type, NULL, NULL, NULL);
	width = w;
	height = h;

	/* A cICP chunk naming PQ or HLG makes the PNG an HDR still, which is mapped to SDR, or kept as its signal for a
	   caller that keeps HDR. It takes precedence over gAMA, as the PNG specification has it. */
	memset(&hdr, 0, sizeof hdr);
	have_hdr = png_describe_hdr(png, info, &hdr);
	has_alpha = (color_type & PNG_COLOR_MASK_ALPHA) != 0 || png_get_valid(png, info, PNG_INFO_tRNS) != 0;
	keep = have_hdr && options->keep_hdr;
	wide = (bit_depth == 16 && options->allow_16bit) || keep;

	frame->source_width = width;
	frame->source_height = height;
	frame->width = width;
	frame->height = height;
	/* Bytes come as B8G8R8A8 whether or not the file has alpha, as they always have. */
	frame->format = wide ? lf_output_format(16, has_alpha, options, keep) : DD_PIXEL_BGRA8;
	frame->tone_mapped = have_hdr && !keep;
	frame->has_hdr = have_hdr;
	frame->hdr = hdr;

	/* Asked as soon as the header has given the size, before anything more is read: a caller that cannot afford the
	   image refuses it from the header alone. */
	status = lf_decode_allocate(context, frame, &pixels);
	frame->exif = dd_view_u8_make(NULL, 0);
	if (status != DD_OK)
	{
		return status;
	}

	/* Sixteen bits are read where they are kept or mapped; otherwise the samples come down to bytes. */
	read_wide = wide || have_hdr;
	if (read_wide)
	{
		if (bit_depth < 16)
		{
			png_set_expand_16(png);
		}
		png_set_swap(png);
	}
	else if (bit_depth == 16)
	{
		png_set_scale_16(png);
	}

	/* A PNG that declares its own transfer function has to be converted for an sRGB display, or it shows washed out or
	   over-contrasted. Without gAMA the file is already taken to be sRGB. An iCCP profile the decode is to map takes
	   precedence over gAMA, as the PNG specification has it. */
	if (!have_hdr && png_get_valid(png, info, PNG_INFO_sRGB) == 0 &&
	    !(options->map_to_srgb && png_mapped_profile(png, info, context->scratch)) &&
	    png_get_gAMA(png, info, &file_gamma) != 0 && file_gamma > 0.0)
	{
		png_set_gamma(png, 2.2, file_gamma);
	}

	if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8)
	{
		png_set_expand_gray_1_2_4_to_8(png);
	}
	if (color_type == PNG_COLOR_TYPE_PALETTE)
	{
		png_set_palette_to_rgb(png);
	}
	if (png_get_valid(png, info, PNG_INFO_tRNS) != 0)
	{
		png_set_tRNS_to_alpha(png);
	}
	if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_GRAY_ALPHA)
	{
		png_set_gray_to_rgb(png);
	}

	/* The filler is a fourth channel for a colour type without alpha, so every image comes out as four channels a
	   pixel. */
	if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_RGB || color_type == PNG_COLOR_TYPE_PALETTE)
	{
		png_set_filler(png, read_wide ? 0xFFFFu : 0xFFu, PNG_FILLER_AFTER);
	}

	/* Bytes go straight into the sink, blue first; sixteen bits are read red first and written to it. */
	if (!read_wide)
	{
		png_set_bgr(png);
	}
	png_read_update_info(png, info);

	signal_stride = (size_t)8 * width;
	if (png_get_channels(png, info) != 4 || png_get_rowbytes(png, info) > (read_wide ? signal_stride : pixels.stride))
	{
		return lf_decode_fail(context, DD_MALFORMED, "a decoded PNG row is not the size the image was given");
	}

	if (read_wide)
	{
		signal = dd_arena_bytes(context->scratch, signal_stride * height);
		if (signal.p == NULL)
		{
			return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
		}
	}
	rows = (uint8_t**)dd_arena_array(context->scratch, height, sizeof(uint8_t*), _Alignof(uint8_t*));
	if (rows == NULL)
	{
		return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
	}
	for (y = 0; y < height; ++y)
	{
		rows[y] = read_wide ? signal.p + signal_stride * y : lf_frame_row(&pixels, y);
	}

	/* The sink is asked between rows. An interlaced file is read in one call, after asking once, with libpng's
	   interlace handling turned on there rather than before png_read_update_info, which libpng puts right and warns
	   of. */
	if (png_get_interlace_type(png, info) == PNG_INTERLACE_NONE)
	{
		for (y = 0; y < height; ++y)
		{
			if (lf_decode_cancelled(context))
			{
				return DD_CANCELLED;
			}
			png_read_row(png, rows[y], NULL);
		}
	}
	else
	{
		if (lf_decode_cancelled(context))
		{
			return DD_CANCELLED;
		}
		png_read_image(png, rows);
	}

	if (read_wide)
	{
		lf_hdr_mapping mapping;
		bool have_mapping = false;
		dd_image_slice target = pixels.slice;

		target.width = (int32_t)width;
		target.height = (int32_t)height;
		memset(&mapping, 0, sizeof mapping);
		if (have_hdr && !keep)
		{
			if (!lf_hdr_mapping_init(&mapping, &hdr, context->scratch))
			{
				return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
			}
			have_mapping = true;
		}
		lf_write_wide_rows(signal.p, signal_stride, 65535, width, height, false, have_mapping ? &mapping : NULL,
		                   target);
	}

	state->wrote = true;
	return DD_OK;
}

/* A reader of the PNG, its callbacks reaching source; null when libpng could not be given the memory for one. */
static png_structp png_reader(png_source* source, png_infop* info)
{
	png_structp png = png_create_read_struct_2(PNG_LIBPNG_VER_STRING, source, png_on_error, png_on_warning, source,
	                                           png_take, png_give_back);
	*info = NULL;
	if (png != NULL)
	{
		*info = png_create_info_struct(png);
		if (*info == NULL)
		{
			png_destroy_read_struct(&png, NULL, NULL);
			return NULL;
		}
		png_set_benign_errors(png, 1);
	}
	return png;
}

/* The decode with its reader made: libpng's errors return to the setjmp here. */
static dd_status png_decode_with(lf_decode_context* context, png_structp png, png_infop info, png_source* source,
                                 png_decode_state* state)
{
	if (setjmp(png_jmpbuf(png)) != 0)
	{
		/* A read the file cut short keeps the warnings given before it: the failure is the decode's to report, not the
		   file's. An allocation a read made is the decode's failure too. */
		if (source->truncated)
		{
			context->file->failed = DD_OK;
			context->out->truncated = true;
			return lf_decode_fail(context, DD_TRUNCATED, "the file is cut short");
		}
		if (source->resource_limit)
		{
			context->file->failed = DD_OK;
			return lf_decode_fail(context, DD_LIMIT, source->message);
		}
		return lf_decode_fail(context, DD_MALFORMED, source->message);
	}
	{
		const dd_status status = png_read_frame(context, png, info, source, state);
		if (status == DD_OK && !state->wrote)
		{
			return DD_MALFORMED;
		}
		return status;
	}
}

dd_status lf_decode_png(lf_decode_context* context)
{
	lf_file* file = context->file;
	uint8_t signature[sizeof png_signature];
	lf_scan_limits limits;
	lf_scan_draft scan_draft;
	lf_scan_context scan_context;
	lf_exif_summary summary;
	png_decode_state* state;
	png_source* source;
	png_structp png;
	png_infop info = NULL;
	dd_status status;

	memset(signature, 0, sizeof signature);
	if (file->size >= sizeof signature)
	{
		lf_file_read(file, 0, lf_slice_u8_make(signature, sizeof signature));
		if (!lf_file_ok(file))
		{
			return file->failed;
		}
	}
	if (memcmp(signature, png_signature, sizeof png_signature) != 0)
	{
		return lf_decode_fail(context, DD_MALFORMED, "the PNG signature is missing or damaged");
	}

	state = (png_decode_state*)dd_arena_alloc(context->scratch, sizeof *state, _Alignof(png_decode_state));
	source = (png_source*)dd_arena_alloc(context->scratch, sizeof *source, _Alignof(png_source));
	if (state == NULL || source == NULL)
	{
		return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
	}

	/* The orientation comes from the scan indexing uses: the last EXIF in the file, which may follow the image data,
	   beyond what libpng reads before the pixels. A scan that cannot read the file is swallowed, as the scanner has
	   always been: the picture is then read as far as the file goes. */
	limits = lf_scan_limits_default();
	memset(&scan_draft, 0, sizeof scan_draft);
	scan_context.file = file;
	scan_context.intent = LF_SCAN_INTENT_INDEX;
	scan_context.limits = &limits;
	scan_context.scratch = context->scratch;
	scan_context.out = &scan_draft;
	(void)lf_scan_png(&scan_context);
	if (!lf_file_ok(file))
	{
		file->failed = DD_OK;
	}
	summary = lf_summarize_exif(scan_draft.exif);
	memset(&state->frame, 0, sizeof state->frame);
	state->frame.scale_denominator = 1;
	state->frame.orientation = summary.has_orientation ? lf_orientation_or_upright(summary.orientation)
	                                                   : DD_ORIENTATION_TOP_LEFT;
	state->frame.exif = scan_draft.exif;
	state->wrote = false;

	source->file = file;
	source->pos = sizeof png_signature;
	source->context = context;
	source->document = NULL;
	source->alloc = *context->alloc;
	source->truncated = false;
	source->resource_limit = false;

	png = png_reader(source, &info);
	if (png == NULL)
	{
		return lf_decode_fail(context, DD_NO_MEMORY, "could not create a PNG reader");
	}
	status = png_decode_with(context, png, info, source, state);
	png_destroy_read_struct(&png, &info, NULL);
	state->frame.exif = dd_view_u8_make(NULL, 0);
	context->out->frame = state->frame;
	return status;
}

/* ---- The native document reader ---------------------------------------------------------------------------------- */

/* The palette of an indexed PNG, its transparency as alpha, into palette; the frame told of it. */
static void png_document_palette(png_structp png, png_infop info, uint32_t palette[256], lf_document_frame* frame)
{
	png_colorp colors = NULL;
	int count = 0;
	size_t entries;
	size_t i;

	(void)png_get_PLTE(png, info, &colors, &count);
	entries = lf_palette_entries(frame->storage);
	for (i = 0; i < (size_t)(count > 0 ? count : 0) && i < entries; ++i)
	{
		palette[i] = 0xff000000u | ((uint32_t)colors[i].red << 16) | ((uint32_t)colors[i].green << 8) |
		             (uint32_t)colors[i].blue;
	}
	if (png_get_valid(png, info, PNG_INFO_tRNS) != 0)
	{
		png_bytep alpha = NULL;
		png_color_16p transparent = NULL;
		int count_alpha = 0;

		(void)png_get_tRNS(png, info, &alpha, &count_alpha, &transparent);
		for (i = 0; i < (size_t)(count_alpha > 0 ? count_alpha : 0) && i < entries; ++i)
		{
			palette[i] = (palette[i] & 0xffffffu) | ((uint32_t)alpha[i] << 24);
			if (alpha[i] == 0 && !frame->has_transparent)
			{
				frame->has_transparent = true;
				frame->transparent = (uint32_t)i;
			}
		}
		if (frame->storage == LF_DOCUMENT_STORAGE_INDEXED8)
		{
			frame->storage = LF_DOCUMENT_STORAGE_INDEXED8_ALPHA;
		}
	}
	frame->palette.p = palette;
	frame->palette.len = entries;
}

/* The PNG as a native document: its header and chunks, its rows kept whole, and its palette, transparency and density
   as they are stored. */
static dd_status png_read_document(lf_document_decode* d, png_structp png, png_infop info, png_source* source)
{
	lf_document_info* properties = &d->result->info;
	uint32_t palette[256];
	lf_document_frame frame;
	int depth = 0;
	int color = 0;
	png_uint_32 w = 0;
	png_uint_32 h = 0;
	uint32_t passes;
	uint32_t channels;
	size_t stride;
	size_t row_bytes;
	uint8_t* rows;
	uint32_t pass;
	uint32_t y;
	dd_status status;

	memset(palette, 0, sizeof palette);
	png_set_read_fn(png, source, png_on_read);
	png_set_sig_bytes(png, (int)sizeof png_signature);
	png_read_info(png, info);
	(void)png_get_IHDR(png, info, &w, &h, &depth, &color, NULL, NULL, NULL);
	properties->width = (uint32_t)w;
	properties->height = (uint32_t)h;
	properties->bits_per_pixel = (uint32_t)depth * (uint32_t)png_get_channels(png, info);

	/* Native documents keep their stored samples, not the display decoder's gamma mapping. */
	png_set_strip_16(png);
	if (color == PNG_COLOR_TYPE_GRAY && depth < 8)
	{
		png_set_expand_gray_1_2_4_to_8(png);
	}
	if (color == PNG_COLOR_TYPE_GRAY || color == PNG_COLOR_TYPE_GRAY_ALPHA)
	{
		png_set_gray_to_rgb(png);
	}
	png_set_bgr(png);
	passes = (uint32_t)png_set_interlace_handling(png);
	properties->interlace_passes = passes;
	png_read_update_info(png, info);
	channels = (uint32_t)png_get_channels(png, info);
	properties->storage = (uint32_t)lf_storage_from_bits((uint32_t)png_get_bit_depth(png, info) * channels);

	memset(&frame, 0, sizeof frame);
	frame.width = (uint32_t)w;
	frame.height = (uint32_t)h;
	frame.storage = lf_storage_from_bits((uint32_t)png_get_bit_depth(png, info) * channels);
	frame.sequential = passes == 1;

	if (color == PNG_COLOR_TYPE_PALETTE && png_get_valid(png, info, PNG_INFO_PLTE) != 0)
	{
		png_document_palette(png, info, palette, &frame);
	}
	else if (color == PNG_COLOR_TYPE_RGB_ALPHA || color == PNG_COLOR_TYPE_GRAY_ALPHA)
	{
		frame.storage = LF_DOCUMENT_STORAGE_BGRA32;
	}
	properties->storage = (uint32_t)frame.storage;

	{
		png_uint_32 density_x = 0;
		png_uint_32 density_y = 0;
		int unit = 0;
		if (png_get_pHYs(png, info, &density_x, &density_y, &unit) != 0 && unit == PNG_RESOLUTION_METER)
		{
			properties->has_resolution = 1;
			properties->pixels_per_meter_x = density_x;
			properties->pixels_per_meter_y = density_y;
		}
	}
	stride = lf_document_row_bytes(frame.width, frame.storage);
	if (png_get_rowbytes(png, info) > stride)
	{
		return lf_document_fail(d, DD_MALFORMED, "invalid PNG row layout");
	}
	status = lf_document_working_bytes(d, (uint64_t)stride * (passes == 1 ? 1u : (uint64_t)h));
	if (status != DD_OK)
	{
		return status;
	}
	status = lf_document_begin(d, &frame);
	if (status != DD_OK)
	{
		return status;
	}
	row_bytes = stride * (passes == 1 ? (size_t)1 : (size_t)h);
	rows = (uint8_t*)dd_arena_alloc(d->scratch, row_bytes, 1);
	if (rows == NULL && row_bytes != 0)
	{
		return lf_document_out_of_memory(d);
	}
	for (pass = 0; pass < passes; ++pass)
	{
		for (y = 0; y < (uint32_t)h; ++y)
		{
			uint8_t* row = rows + (passes == 1 ? (size_t)0 : (size_t)y * stride);
			png_read_row(png, row, NULL);
			status = lf_document_row(d, y, lf_view_u8_make(row, stride));
			if (status != DD_OK)
			{
				return status;
			}
			lf_document_progress(d, pass * (uint32_t)h + y, passes * (uint32_t)h);
		}
	}
	status = lf_document_end(d);
	if (status != DD_OK)
	{
		return status;
	}
	png_read_end(png, info);
	return DD_OK;
}

/* The document read with its reader made: libpng's errors return to the setjmp here. */
static dd_status png_document_with(lf_document_decode* d, png_structp png, png_infop info, png_source* source)
{
	if (setjmp(png_jmpbuf(png)) != 0)
	{
		d->result->truncated = source->truncated;
		d->result->resource_limit = source->resource_limit;
		/* An allocation a read made is the decode's failure, not the file's: the file's failure is set back for the
		   framework to report it. */
		if (source->resource_limit)
		{
			d->input->failed = DD_OK;
		}
		return lf_document_fail(d,
		                        source->truncated        ? DD_TRUNCATED
		                        : source->resource_limit ? DD_LIMIT
		                                                 : DD_MALFORMED,
		                        source->message);
	}
	return png_read_document(d, png, info, source);
}

/* The PNG's metadata, as the scanner's document walk reports it to the sink. */
static dd_status png_document_metadata(lf_document_decode* d, lf_scan_draft* scan_draft)
{
	lf_scan_limits limits = lf_scan_limits_default();
	lf_scan_context scan_context;
	dd_status status;

	memset(scan_draft, 0, sizeof *scan_draft);
	scan_context.file = d->input;
	scan_context.intent = LF_SCAN_INTENT_INDEX;
	scan_context.limits = &limits;
	scan_context.scratch = d->scratch;
	scan_context.out = scan_draft;
	status = lf_scan_png_for_document(&scan_context, d);
	if (status != DD_OK && !lf_file_ok(d->input))
	{
		return d->input->failed;
	}
	if (status == DD_MALFORMED)
	{
		return lf_document_fail(d, DD_MALFORMED, (const char*)scan_draft->error_text.p);
	}
	return status;
}

dd_status lf_document_png(lf_document_decode* d)
{
	lf_scan_draft scan_draft;
	uint8_t signature[sizeof png_signature];
	png_source* source;
	png_structp png;
	png_infop info = NULL;
	dd_status status;

	if (!d->options->pixels)
	{
		status = png_document_metadata(d, &scan_draft);
		if (status != DD_OK)
		{
			return status;
		}
		if (!scan_draft.success)
		{
			return lf_document_fail(d, DD_MALFORMED, "the PNG metadata header could not be read");
		}
		d->result->info.width = scan_draft.width;
		d->result->info.height = scan_draft.height;
		d->result->info.frames = 1;
		return DD_OK;
	}

	lf_file_read(d->input, 0, lf_slice_u8_make(signature, sizeof signature));
	if (!lf_file_ok(d->input))
	{
		return d->input->failed;
	}
	if (memcmp(signature, png_signature, sizeof png_signature) != 0)
	{
		return lf_document_fail(d, DD_MALFORMED, "invalid PNG signature");
	}

	source = (png_source*)dd_arena_alloc(d->scratch, sizeof *source, _Alignof(png_source));
	if (source == NULL)
	{
		return lf_document_out_of_memory(d);
	}
	source->file = d->input;
	source->pos = sizeof png_signature;
	source->context = NULL;
	source->document = d;
	source->alloc = *d->alloc;
	source->truncated = false;
	source->resource_limit = false;

	png = png_reader(source, &info);
	if (png == NULL)
	{
		return lf_document_out_of_memory(d);
	}
	status = png_document_with(d, png, info, source);
	png_destroy_read_struct(&png, &info, NULL);
	if (status != DD_OK)
	{
		return status;
	}

	/* The metadata the scan finds follows the pixels, as the native reader has always reported it. A read the file cut
	   short, a malformed chunk, a cancel and the budget fail the decode. */
	return png_document_metadata(d, &scan_draft);
}
