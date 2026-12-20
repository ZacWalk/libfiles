// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Decoding a JPEG XL with libjxl into memory the caller provides: its first frame, as B8G8R8A8 with straight
// alpha where it has alpha and B8G8R8X8 where it has none - libjxl writes 255 in the fourth byte - or, for a picture of
// more than eight bits and a caller that takes sixteen, as R16G16B16A16; left unturned, its codestream's orientation
// reported. libjxl writes RGBA into the caller's rows and the red and blue are swapped there for bytes. A picture whose
// colour encoding is PQ or HLG is an HDR still, decoded at sixteen bits and mapped to SDR as hdr_internal.h describes,
// or kept as its signal for a caller that keeps HDR. The sink is asked for memory as soon as the size is known, or,
// where keeping HDR decides the format, once the colour encoding has said whether the picture is HDR. libjxl allocates
// through the caller's allocator, and spreads its work over the options' dispatch. A fenced adapter to libjxl.

#include "decode_internal.h"

#include "hdr_internal.h"
#include "jxl_internal.h"
#include "pixels_internal.h"
#include "scan_internal.h"

#include <jxl/decode.h>

#include <string.h>

/* RGBA, as libjxl writes it, to BGRA in place: the pixels of each row, and not its padding. */
static void jxl_swap_red_blue(const lf_frame_memory* pixels, uint32_t width, uint32_t height)
{
	uint32_t y;

	for (y = 0; y < height; ++y)
	{
		uint8_t* p = lf_frame_row(pixels, y);
		uint32_t x;

		for (x = 0; x < width; ++x, p += 4)
		{
			const uint8_t red = p[0];
			p[0] = p[2];
			p[2] = red;
		}
	}
}

/* The chromaticities of the colour encoding libjxl decodes to, by its enumerations or its own numbers. */
static lf_chromaticities jxl_chromaticities(const JxlColorEncoding* encoding)
{
	lf_chromaticities result;

	memset(&result, 0, sizeof result);
	if (encoding->primaries == JXL_PRIMARIES_2100)
	{
		(void)lf_chromaticities_of(9, &result);
	}
	else if (encoding->primaries == JXL_PRIMARIES_P3)
	{
		(void)lf_chromaticities_of(12, &result);
	}
	else if (encoding->primaries == JXL_PRIMARIES_CUSTOM)
	{
		result.red_x = encoding->primaries_red_xy[0];
		result.red_y = encoding->primaries_red_xy[1];
		result.green_x = encoding->primaries_green_xy[0];
		result.green_y = encoding->primaries_green_xy[1];
		result.blue_x = encoding->primaries_blue_xy[0];
		result.blue_y = encoding->primaries_blue_xy[1];
	}

	if (encoding->white_point == JXL_WHITE_POINT_DCI)
	{
		result.white_x = 0.314;
		result.white_y = 0.351;
	}
	else if (encoding->white_point == JXL_WHITE_POINT_E)
	{
		result.white_x = 1.0 / 3.0;
		result.white_y = 1.0 / 3.0;
	}
	else if (encoding->white_point == JXL_WHITE_POINT_CUSTOM)
	{
		result.white_x = encoding->white_point_xy[0];
		result.white_y = encoding->white_point_xy[1];
	}
	else
	{
		result.white_x = 0.3127;
		result.white_y = 0.3290;
	}
	return result;
}

/* The H.273 code point naming the encoding's primaries: 1 for sRGB's, 9 for BT.2100's, 12 for P3's on D65 and 11 for
   DCI-P3's own white; 2, unspecified, for primaries or a white given as numbers. */
static uint32_t jxl_colour_primaries_of(const JxlColorEncoding* encoding)
{
	const uint32_t unspecified = 2;
	const bool d65 = encoding->white_point == JXL_WHITE_POINT_D65;

	if (encoding->primaries == JXL_PRIMARIES_SRGB)
	{
		return d65 ? 1u : unspecified;
	}
	if (encoding->primaries == JXL_PRIMARIES_2100)
	{
		return d65 ? 9u : unspecified;
	}
	if (encoding->primaries == JXL_PRIMARIES_P3)
	{
		if (d65)
		{
			return 12;
		}
		return encoding->white_point == JXL_WHITE_POINT_DCI ? 11u : unspecified;
	}
	return unspecified;
}

/* What the decode has learned as libjxl's events come. */
typedef struct jxl_decode
{
	lf_frame_info frame;
	lf_frame_memory pixels;
	bool allocated;
	int32_t bits;
	bool has_alpha;
	double intensity_target;
	bool has_mapping;
	lf_hdr_mapping mapping;
	dd_slice_u8 signal;
} jxl_decode;

static dd_status jxl_on_basic_info(lf_decode_context* context, JxlDecoder* decoder, jxl_decode* d)
{
	const lf_decode_options* options = context->options;
	JxlBasicInfo info;

	memset(&info, 0, sizeof info);
	if (JxlDecoderGetBasicInfo(decoder, &info) != JXL_DEC_SUCCESS)
	{
		return lf_decode_fail(context, DD_MALFORMED, "libjxl could not read the image's header");
	}
	if (info.xsize == 0 || info.ysize == 0 || info.xsize > LF_MAX_IMAGE_DIMENSION ||
	    info.ysize > LF_MAX_IMAGE_DIMENSION)
	{
		return lf_decode_fail(context, DD_UNSUPPORTED,
		                      "the JPEG XL's image is larger than libfiles decodes, or has no size");
	}

	d->frame.source_width = info.xsize;
	d->frame.source_height = info.ysize;
	d->frame.width = info.xsize;
	d->frame.height = info.ysize;
	d->bits = (int32_t)info.bits_per_sample;
	d->has_alpha = info.alpha_bits > 0;
	/* JxlOrientation numbers its turns as EXIF does. */
	d->frame.orientation = lf_orientation_or_upright((uint32_t)info.orientation);
	/* The light the brightest signal stands for, which a PQ picture's highlights roll off from where it is below 10000,
	   a bound that says nothing. */
	d->intensity_target = info.intensity_target > 0.0f ? (double)info.intensity_target : 0.0;

	/* The sink is asked for memory as soon as the size is known - unless the colour encoding, which says whether the
	   picture is HDR, is still to decide its format: for a caller that keeps HDR, of a picture the header alone would
	   not decode at sixteen bits. */
	if (!options->keep_hdr || (d->bits > 8 && options->allow_16bit))
	{
		dd_status status;
		d->frame.format = lf_output_format(d->bits, d->has_alpha, options, options->keep_hdr);
		status = lf_decode_allocate(context, &d->frame, &d->pixels);
		if (status != DD_OK)
		{
			return status;
		}
		d->allocated = true;
	}
	return DD_OK;
}

static dd_status jxl_on_colour_encoding(lf_decode_context* context, JxlDecoder* decoder, jxl_decode* d)
{
	const lf_decode_options* options = context->options;
	JxlColorEncoding encoding;
	lf_hdr_transfer transfer;
	bool keep;

	/* The pixels' own colour encoding - for an XYB codestream, what libjxl decodes it to - which says whether the
	   picture is HDR. It follows the header, before any pixel. */
	memset(&encoding, 0, sizeof encoding);
	if (JxlDecoderGetColorAsEncodedProfile(decoder, JXL_COLOR_PROFILE_TARGET_DATA, &encoding) == JXL_DEC_SUCCESS &&
	    encoding.color_space != JXL_COLOR_SPACE_XYB &&
	    lf_hdr_transfer_of((uint32_t)encoding.transfer_function, &transfer))
	{
		lf_hdr_description described;
		memset(&described, 0, sizeof described);
		described.transfer = (uint32_t)transfer;
		described.colour_primaries = jxl_colour_primaries_of(&encoding);
		described.primaries = jxl_chromaticities(&encoding);
		described.intensity_target = d->intensity_target;
		d->frame.has_hdr = true;
		d->frame.hdr = described;
	}

	keep = d->frame.has_hdr && options->keep_hdr;
	d->frame.tone_mapped = d->frame.has_hdr && !keep;
	if (d->frame.tone_mapped)
	{
		if (!lf_hdr_mapping_init(&d->mapping, &d->frame.hdr, context->scratch))
		{
			return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
		}
		d->has_mapping = true;
	}

	if (!d->allocated)
	{
		dd_status status;
		d->frame.format = lf_output_format(d->bits, d->has_alpha, options, keep);
		status = lf_decode_allocate(context, &d->frame, &d->pixels);
		if (status != DD_OK)
		{
			return status;
		}
		d->allocated = true;
	}
	context->out->frame = d->frame;
	return DD_OK;
}

static dd_status jxl_on_need_buffer(lf_decode_context* context, JxlDecoder* decoder, jxl_decode* d)
{
	JxlPixelFormat format;
	uint8_t* out;
	size_t stride;
	size_t size;
	const bool wide = d->frame.format == DD_PIXEL_RGBA16 || d->frame.format == DD_PIXEL_RGBX16;

	if (!d->allocated)
	{
		return lf_decode_fail(context, DD_MALFORMED, "libjxl asked for the image before it gave its size");
	}

	format.num_channels = 4;
	format.data_type = wide || d->has_mapping ? JXL_TYPE_UINT16 : JXL_TYPE_UINT8;
	format.endianness = JXL_NATIVE_ENDIAN;
	out = d->pixels.pixels;
	stride = d->pixels.stride;

	if (d->has_mapping)
	{
		/* Mapped as the frame completes: the signal goes into memory of its own first. */
		stride = (size_t)8 * d->frame.width;
		d->signal = dd_arena_bytes(context->scratch, stride * d->frame.height);
		if (d->signal.p == NULL)
		{
			return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
		}
		out = d->signal.p;
	}

	/* RGBA rows stride apart, written where the sink or the signal wants them; the last row needs no padding after
	   it. */
	format.align = stride;
	size = stride * (d->frame.height - 1) +
	       (format.data_type == JXL_TYPE_UINT16 ? (size_t)8 : (size_t)4) * (size_t)d->frame.width;
	if (JxlDecoderSetImageOutBuffer(decoder, &format, out, size) != JXL_DEC_SUCCESS)
	{
		return lf_decode_fail(context, DD_MALFORMED, "libjxl refused the image's memory");
	}
	return DD_OK;
}

/* The events libjxl's decode gives, to the first frame's end: DD_OK once it is written. */
static dd_status jxl_decode_with(lf_decode_context* context, JxlDecoder* decoder, lf_jxl_runner* runner,
                                 dd_view_u8 file)
{
	jxl_decode d;
	dd_status status;

	/* The pixels as the codestream stores them, its orientation reported rather than applied, so the size decoded is
	   the size a scan reports; and alpha made straight where it is premultiplied. */
	if (JxlDecoderSubscribeEvents(decoder, JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FULL_IMAGE) !=
	        JXL_DEC_SUCCESS ||
	    JxlDecoderSetKeepOrientation(decoder, JXL_TRUE) != JXL_DEC_SUCCESS ||
	    JxlDecoderSetUnpremultiplyAlpha(decoder, JXL_TRUE) != JXL_DEC_SUCCESS ||
	    (runner->dispatch != NULL && JxlDecoderSetParallelRunner(decoder, lf_jxl_run, runner) != JXL_DEC_SUCCESS))
	{
		return lf_decode_fail(context, DD_MALFORMED, "libjxl refused the decoder's options");
	}
	if (JxlDecoderSetInput(decoder, file.p, file.len) != JXL_DEC_SUCCESS)
	{
		return lf_decode_fail(context, DD_MALFORMED, "libjxl refused the file's bytes");
	}
	JxlDecoderCloseInput(decoder);

	memset(&d, 0, sizeof d);
	d.frame.scale_denominator = 1;
	d.bits = 8;
	for (;;)
	{
		const JxlDecoderStatus event = JxlDecoderProcessInput(decoder);

		if (event == JXL_DEC_BASIC_INFO)
		{
			status = jxl_on_basic_info(context, decoder, &d);
		}
		else if (event == JXL_DEC_COLOR_ENCODING)
		{
			status = jxl_on_colour_encoding(context, decoder, &d);
		}
		else if (event == JXL_DEC_NEED_IMAGE_OUT_BUFFER)
		{
			status = jxl_on_need_buffer(context, decoder, &d);
		}
		else if (event == JXL_DEC_FULL_IMAGE)
		{
			/* The first frame is the still image. */
			if (d.has_mapping)
			{
				lf_write_wide_rows(d.signal.p, (size_t)8 * d.frame.width, 65535, d.frame.width, d.frame.height, false,
				                   &d.mapping, d.pixels.slice);
			}
			else if (d.frame.format == DD_PIXEL_BGRA8 || d.frame.format == DD_PIXEL_BGRX8)
			{
				jxl_swap_red_blue(&d.pixels, d.frame.width, d.frame.height);
			}
			context->out->frame = d.frame;
			return DD_OK;
		}
		else
		{
			/* Done without a frame, or an error. Its input closed, libjxl reports a file cut short as an error too, so
			   the two are not told apart. */
			return lf_decode_fail(context, DD_MALFORMED,
			                      "libjxl could not decode the image, which is malformed or cut short");
		}
		if (status != DD_OK)
		{
			return status;
		}
	}
}

dd_status lf_decode_jxl(lf_decode_context* context)
{
	dd_view_u8 file = lf_file_resident(context->file);
	lf_jxl_memory memory;
	lf_jxl_runner runner;
	JxlDecoder* decoder;
	dd_status status;

	if (file.len == 0 && context->file->size != 0)
	{
		const uint64_t size = context->file->size;
		dd_slice_u8 copy;

		if (size > (uint64_t)SIZE_MAX)
		{
			return lf_decode_fail(context, DD_TOO_LARGE, "the JPEG XL is too large to hold");
		}
		copy = dd_arena_bytes(context->scratch, (size_t)size);
		if (copy.p == NULL)
		{
			return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
		}
		lf_file_read(context->file, 0, copy);
		if (!lf_file_ok(context->file))
		{
			return context->file->failed;
		}
		file = lf_slice_u8_view(copy);
	}

	lf_jxl_memory_init(&memory, context->alloc);
	runner.dispatch = context->options->dispatch;
	decoder = JxlDecoderCreate(&memory.manager);
	if (decoder == NULL)
	{
		return lf_decode_fail(context, DD_NO_MEMORY, "could not create a libjxl decoder");
	}
	status = jxl_decode_with(context, decoder, &runner, file);
	JxlDecoderDestroy(decoder);
	return status;
}
