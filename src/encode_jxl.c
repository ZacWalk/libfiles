// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding a JPEG XL with libjxl from packed or sixteen-bit pixels, as libjxl's own cjxl drives it: the
// pixels put into the RGB order libjxl reads, at their own depth, the ICC profile or sRGB - or an HDR picture's
// description, its colour encoding and intensity target - the orientation in the codestream, and the EXIF and XMP in
// boxes of their own. libjxl allocates through the caller's allocator and spreads its work over the caller's dispatch.
// A JPEG is repacked as one without loss, and given back from one, by libjxl's own JPEG transcoder; and how one was
// compressed is read from its header. A fenced adapter to libjxl.

#include "libfiles/encode.h"

#include "encode_internal.h"
#include "jxl_internal.h"
#include "libfiles/exif.h"
#include "pixels_internal.h"

#include <jxl/decode.h>
#include <jxl/encode.h>

#include <stdio.h>
#include <string.h>

static const uint16_t tag_orientation = 0x0112;

static bool is_wide(dd_pixel_format format)
{
	return format == DD_PIXEL_RGBX16 || format == DD_PIXEL_RGBA16;
}

// A growable run of bytes in the arena: what libjxl writes into, and what a decoder fills.
typedef struct jxl_bytes
{
	uint8_t* p;
	size_t len;
	size_t cap;
} jxl_bytes;

// Sets the length, growing the run in the arena when it must; the bytes it keeps are kept. False when the arena
// refuses.
static bool jxl_bytes_resize(dd_arena* arena, jxl_bytes* b, size_t len)
{
	if (len > b->cap)
	{
		uint8_t* grown = (uint8_t*)dd_arena_grow(arena, b->p, b->cap, len, 1);
		if (grown == NULL)
		{
			return false;
		}
		b->p = grown;
		b->cap = len;
	}
	b->len = len;
	return true;
}

static void jxl_note(lf_notes* notes, const char* text)
{
	lf_notes_add(notes, dd_string_cstr(text));
}

static const char* jxl_describe(JxlEncoderError error)
{
	switch (error)
	{
	case JXL_ENC_ERR_OK: return "no error";
	case JXL_ENC_ERR_GENERIC: return "a generic error";
	case JXL_ENC_ERR_OOM: return "out of memory";
	case JXL_ENC_ERR_JBRD: return "JPEG reconstruction data";
	case JXL_ENC_ERR_BAD_INPUT: return "bad input";
	case JXL_ENC_ERR_NOT_SUPPORTED: return "an unsupported request";
	case JXL_ENC_ERR_API_USAGE: return "an API misuse";
	}

	return "an unknown error";
}

static void jxl_fail(lf_notes* notes, JxlEncoder* enc, const char* step)
{
	char text[256];
	(void)snprintf(text, sizeof text, "libjxl failed to %s: %s", step, jxl_describe(JxlEncoderGetError(enc)));
	jxl_note(notes, text);
}

// libjxl reads red, green and blue in that order; bytes hold them blue first, sixteen-bit samples
// already red first, which are kept as they are, the opaque fourth channel dropped.
static dd_slice_u8 jxl_to_rgb(dd_arena* arena, const dd_image_view* image, size_t channels)
{
	const size_t width = (size_t)image->width;
	const size_t height = (size_t)image->height;
	dd_slice_u8 rgb;
	size_t y;

	if (is_wide(image->format))
	{
		// Each source pixel is four sixteen-bit samples; the first channels of them are copied as they lie.
		const size_t row_samples = width * channels;
		rgb.len = row_samples * 2 * height;
		rgb.p = (uint8_t*)dd_arena_alloc_uninit(arena, rgb.len, 16);
		if (rgb.p == NULL)
		{
			rgb.len = 0;
			return rgb;
		}
		for (y = 0; y < height; ++y)
		{
			const uint8_t* src = lf_row_of(image, (uint32_t)y);
			uint8_t* dst = rgb.p + row_samples * 2 * y;
			size_t x;

			for (x = 0; x < width; ++x, src += 8, dst += channels * 2)
			{
				memcpy(dst, src, channels * 2);
			}
		}

		return rgb;
	}

	{
		const size_t row_bytes = width * channels;
		rgb.len = row_bytes * height;
		rgb.p = (uint8_t*)dd_arena_alloc_uninit(arena, rgb.len, 16);
		if (rgb.p == NULL)
		{
			rgb.len = 0;
			return rgb;
		}
		for (y = 0; y < height; ++y)
		{
			const uint8_t* src = lf_row_of(image, (uint32_t)y);
			uint8_t* dst = rgb.p + row_bytes * y;
			size_t x;

			for (x = 0; x < width; ++x, src += 4, dst += channels)
			{
				dst[0] = src[2];
				dst[1] = src[1];
				dst[2] = src[0];
				if (channels == 4)
				{
					dst[3] = src[3];
				}
			}
		}
	}

	return rgb;
}

// The 'Exif' box's contents: the offset of the TIFF header within what follows, here none, then the
// TIFF stream without the signature a JPEG's APP1 begins with. Its orientation is made the
// codestream's, which a JPEG XL reader follows whatever the EXIF says.
static dd_slice_u8 jxl_exif_box(dd_arena* arena, dd_view_u8 exif, uint16_t orientation)
{
	dd_view_u8 tiff = exif;
	dd_slice_u8 box;
	lf_exif_number number;
	lf_exif_number_list numbers;

	if (lf_is_exif_signature(exif))
	{
		tiff = lf_view_u8_from(exif, sizeof lf_encode_exif_signature);
	}
	box = dd_arena_bytes(arena, 4 + tiff.len);
	if (box.p == NULL)
	{
		return box;
	}
	if (tiff.len != 0)
	{
		memcpy(box.p + 4, tiff.p, tiff.len);
	}
	number.directory = LF_EXIF_DIRECTORY_PRIMARY;
	number.tag = tag_orientation;
	number.value = orientation;
	numbers.p = &number;
	numbers.len = 1;
	(void)lf_set_exif_numbers(lf_slice_u8_sub(box, 4, box.len - 4), numbers);
	return box;
}

// An HDR picture's description as libjxl's colour encoding: its primaries by name where JPEG XL has one for
// them, else as numbers, with its white, and its transfer.
static void jxl_encoding_of(const lf_hdr_description* hdr, JxlColorEncoding* e)
{
	memset(e, 0, sizeof *e);
	e->color_space = JXL_COLOR_SPACE_RGB;
	e->rendering_intent = JXL_RENDERING_INTENT_RELATIVE;
	e->transfer_function = hdr->transfer == (uint32_t)LF_HDR_TRANSFER_HLG ? JXL_TRANSFER_FUNCTION_HLG
	                                                                      : JXL_TRANSFER_FUNCTION_PQ;
	e->white_point = JXL_WHITE_POINT_D65;

	switch (hdr->colour_primaries)
	{
	case 1: e->primaries = JXL_PRIMARIES_SRGB; break;
	case 9: e->primaries = JXL_PRIMARIES_2100; break;
	case 11:
		e->primaries = JXL_PRIMARIES_P3;
		e->white_point = JXL_WHITE_POINT_DCI;
		break;
	case 12: e->primaries = JXL_PRIMARIES_P3; break;
	default:
	{
		const lf_chromaticities* p = &hdr->primaries;
		e->primaries = JXL_PRIMARIES_CUSTOM;
		e->primaries_red_xy[0] = (float)p->red_x;
		e->primaries_red_xy[1] = (float)p->red_y;
		e->primaries_green_xy[0] = (float)p->green_x;
		e->primaries_green_xy[1] = (float)p->green_y;
		e->primaries_blue_xy[0] = (float)p->blue_x;
		e->primaries_blue_xy[1] = (float)p->blue_y;
		e->white_point = JXL_WHITE_POINT_CUSTOM;
		e->white_point_xy[0] = (float)p->white_x;
		e->white_point_xy[1] = (float)p->white_y;
		break;
	}
	}
}

// What the encoder writes once its input is closed, into memory doubled as it fills. False, with nothing
// written to out, when libjxl fails or the arena refuses.
static bool jxl_drain(JxlEncoder* enc, dd_arena* arena, size_t first_size, dd_view_u8* out)
{
	jxl_bytes b;
	uint8_t* next;
	size_t available;
	JxlEncoderStatus status;

	out->p = NULL;
	out->len = 0;
	memset(&b, 0, sizeof b);
	if (!jxl_bytes_resize(arena, &b, first_size))
	{
		return false;
	}
	next = b.p;
	available = b.len;

	while ((status = JxlEncoderProcessOutput(enc, &next, &available)) == JXL_ENC_NEED_MORE_OUTPUT)
	{
		const size_t written = (size_t)(next - b.p);
		size_t doubled;
		if (!dd_mul_size(b.len, 2, &doubled) || !jxl_bytes_resize(arena, &b, doubled))
		{
			return false;
		}
		next = b.p + written;
		available = b.len - written;
	}

	if (status != JXL_ENC_SUCCESS)
	{
		return false;
	}
	out->p = b.p;
	out->len = (size_t)(next - b.p);
	return true;
}

// What an encode takes beside its options: the view, its RGB samples, the EXIF box, the runner and where its notes go.
typedef struct jxl_input
{
	const dd_image_view* image;
	const lf_embedded_metadata* metadata;
	const lf_jxl_options* options;
	size_t channels;
	dd_view_u8 rgb;
	dd_view_u8 exif;
	JxlOrientation orientation;
	lf_jxl_runner* runner;
	lf_jxl_memory* memory;
	lf_notes* notes;
	dd_arena* arena;
} jxl_input;

typedef struct jxl_attempt
{
	dd_view_u8 data;
	// The ICC profile, not the image, was what libjxl refused.
	bool icc_refused;
} jxl_attempt;

// One encode through a fresh encoder: a refused profile leaves it in a state nothing promises to recover from, so a
// retry without one starts again.
static jxl_attempt jxl_encode_with(JxlEncoder* enc, const jxl_input* in, bool use_icc)
{
	jxl_attempt result;
	const dd_image_view* image = in->image;
	const lf_embedded_metadata* metadata = in->metadata;
	const lf_jxl_options* options = in->options;
	const size_t channels = in->channels;
	const bool use_boxes = in->exif.len != 0 || metadata->xmp.len != 0;
	const int32_t effort = options->effort < 1 ? 1 : options->effort > 9 ? 9 : options->effort;
	const int32_t clamped_quality = options->quality < 1 ? 1 : options->quality > 100 ? 100 : options->quality;
	const float quality = (float)clamped_quality;
	JxlEncoderFrameSettings* settings;
	JxlBasicInfo info;
	JxlPixelFormat format;
	JxlColorEncoding encoding;
	JxlColorEncoding srgb;
	float distance_from_quality;
	float distance;
	int level;
	const bool bits_wide = is_wide(image->format);
	const uint32_t bits = bits_wide ? 16u : 8u;

	result.data.p = NULL;
	result.data.len = 0;
	result.icc_refused = false;

	if (in->runner->dispatch != NULL && JxlEncoderSetParallelRunner(enc, lf_jxl_run, in->runner) != JXL_ENC_SUCCESS)
	{
		jxl_fail(in->notes, enc, "take its thread runner");
		return result;
	}

	settings = JxlEncoderFrameSettingsCreate(enc, NULL);
	if (settings == NULL)
	{
		jxl_fail(in->notes, enc, "create its frame settings");
		return result;
	}

	// Quality 100 maps to distance 0, which libjxl reads as lossless; lossy stops just short.
	distance_from_quality = JxlEncoderDistanceFromQuality(quality);
	distance = distance_from_quality < 0.1f ? 0.1f : distance_from_quality;

	if (JxlEncoderFrameSettingsSetOption(settings, JXL_ENC_FRAME_SETTING_EFFORT, effort) != JXL_ENC_SUCCESS ||
	    (!options->lossless && JxlEncoderSetFrameDistance(settings, distance) != JXL_ENC_SUCCESS))
	{
		jxl_fail(in->notes, enc, "take its settings");
		return result;
	}

	if (JxlEncoderUseContainer(enc, use_boxes ? JXL_TRUE : JXL_FALSE) != JXL_ENC_SUCCESS)
	{
		jxl_fail(in->notes, enc, "use a container");
		return result;
	}

	JxlEncoderInitBasicInfo(&info);
	info.xsize = (uint32_t)image->width;
	info.ysize = (uint32_t)image->height;
	info.bits_per_sample = bits;
	info.exponent_bits_per_sample = 0;
	info.num_color_channels = 3;
	info.num_extra_channels = channels == 4 ? 1 : 0;
	info.alpha_bits = channels == 4 ? bits : 0;
	// Lossless keeps the pixels as they are; lossy turns them into libjxl's own colour space first.
	info.uses_original_profile = options->lossless ? JXL_TRUE : JXL_FALSE;
	info.orientation = in->orientation;
	// The light the brightest signal stands for, where the picture says: libjxl's own default otherwise.
	if (metadata->has_hdr && lf_hdr_description_peak_nits(&metadata->hdr) > 0.0)
	{
		info.intensity_target = (float)lf_hdr_description_peak_nits(&metadata->hdr);
	}

	if (JxlEncoderSetBasicInfo(enc, &info) != JXL_ENC_SUCCESS)
	{
		jxl_fail(in->notes, enc, "take the image's size");
		return result;
	}

	level = JxlEncoderGetRequiredCodestreamLevel(enc);

	if (level < 0 || (level == 10 && JxlEncoderSetCodestreamLevel(enc, 10) != JXL_ENC_SUCCESS))
	{
		jxl_fail(in->notes, enc, "find a codestream level for the image's size");
		return result;
	}

	if (options->lossless)
	{
		if (JxlEncoderSetFrameLossless(settings, JXL_TRUE) != JXL_ENC_SUCCESS)
		{
			jxl_fail(in->notes, enc, "encode losslessly");
			return result;
		}
	}
	else if (channels == 4 && JxlEncoderSetExtraChannelDistance(settings, 0, 0.0f) != JXL_ENC_SUCCESS)
	{
		jxl_fail(in->notes, enc, "keep alpha lossless");
		return result;
	}

	if (metadata->has_hdr)
	{
		// The description says what the pixels are, in place of a profile.
		jxl_encoding_of(&metadata->hdr, &encoding);

		if (JxlEncoderSetColorEncoding(enc, &encoding) != JXL_ENC_SUCCESS)
		{
			jxl_fail(in->notes, enc, "take the HDR colour encoding");
			return result;
		}
	}
	else if (use_icc)
	{
		if (JxlEncoderSetICCProfile(enc, metadata->icc.p, metadata->icc.len) != JXL_ENC_SUCCESS)
		{
			result.icc_refused = true;
			return result;
		}
	}
	else
	{
		JxlColorEncodingSetToSRGB(&srgb, JXL_FALSE);

		if (JxlEncoderSetColorEncoding(enc, &srgb) != JXL_ENC_SUCCESS)
		{
			jxl_fail(in->notes, enc, "take the sRGB colour encoding");
			return result;
		}
	}

	if (use_boxes)
	{
		if (JxlEncoderUseBoxes(enc) != JXL_ENC_SUCCESS)
		{
			jxl_fail(in->notes, enc, "use metadata boxes");
			return result;
		}

		if (in->exif.len != 0 && JxlEncoderAddBox(enc, "Exif", in->exif.p, in->exif.len, JXL_FALSE) != JXL_ENC_SUCCESS)
		{
			jxl_fail(in->notes, enc, "add the EXIF box");
			return result;
		}

		if (metadata->xmp.len != 0 &&
		    JxlEncoderAddBox(enc, "xml ", metadata->xmp.p, metadata->xmp.len, JXL_FALSE) != JXL_ENC_SUCCESS)
		{
			jxl_fail(in->notes, enc, "add the XMP box");
			return result;
		}

		JxlEncoderCloseBoxes(enc);
	}

	format.num_channels = (uint32_t)channels;
	format.data_type = bits_wide ? JXL_TYPE_UINT16 : JXL_TYPE_UINT8;
	format.endianness = JXL_NATIVE_ENDIAN;
	format.align = 0;

	if (JxlEncoderAddImageFrame(settings, &format, in->rgb.p, in->rgb.len) != JXL_ENC_SUCCESS)
	{
		jxl_fail(in->notes, enc, "take the image");
		return result;
	}

	JxlEncoderCloseInput(enc);

	{
		const size_t first = in->rgb.len / 8 > 64 * 1024 ? in->rgb.len / 8 : 64 * 1024;
		if (!jxl_drain(enc, in->arena, first, &result.data))
		{
			jxl_fail(in->notes, enc, "encode the image");
		}
	}

	return result;
}

// One encode from a fresh encoder, which is destroyed when it is done.
static jxl_attempt jxl_attempt_once(const jxl_input* in, bool use_icc)
{
	jxl_attempt result;
	JxlEncoder* enc = JxlEncoderCreate(&in->memory->manager);

	if (enc == NULL)
	{
		result.data.p = NULL;
		result.data.len = 0;
		result.icc_refused = false;
		jxl_note(in->notes, "could not create a libjxl encoder");
		return result;
	}

	result = jxl_encode_with(enc, in, use_icc);
	JxlEncoderDestroy(enc);
	return result;
}

dd_status lf_encode_jxl(const dd_image_view* image, const lf_embedded_metadata* metadata,
                        const lf_jxl_options* options_in, const dd_allocator* alloc, dd_arena* scratch,
                        const dd_file_writer* out, const lf_note_sink* note_sink, dd_error* error)
{
	const lf_jxl_options defaults = lf_jxl_options_default();
	const lf_jxl_options* options = options_in != NULL ? options_in : &defaults;
	const bool wide = is_wide(image->format);
	const size_t pixel_bytes = wide ? 8 : 4;
	const size_t channels = image->format == DD_PIXEL_BGRA8 || image->format == DD_PIXEL_RGBA16 ? 4 : 3;
	lf_embedded_metadata none;
	lf_scratch s;
	lf_notes notes;
	jxl_input in;
	jxl_attempt encoded;
	dd_slice_u8 rgb;
	dd_slice_u8 exif_box = dd_slice_u8_make(NULL, 0);
	lf_jxl_runner runner;
	lf_jxl_memory memory;
	dd_status status;

	if (image->format != DD_PIXEL_BGRX8 && image->format != DD_PIXEL_BGRA8 && !wide)
	{
		return lf_fail(error, DD_UNSUPPORTED,
		               "libfiles encodes JPEG XL from bgrx8, bgra8, rgbx16 or rgba16 pixels only");
	}
	if (!lf_image_view_valid(image) || alloc == NULL || out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the image has no pixels to encode, or nothing takes them");
	}
	if ((size_t)image->height > SIZE_MAX / ((size_t)image->width * channels * pixel_bytes))
	{
		return lf_fail(error, DD_TOO_LARGE, "the image is too large to encode as JPEG XL here");
	}
	if (metadata == NULL)
	{
		memset(&none, 0, sizeof none);
		metadata = &none;
	}

	lf_scratch_begin(&s, scratch, alloc);
	lf_notes_init(&notes, s.arena, note_sink);
	rgb = jxl_to_rgb(s.arena, image, channels);
	if (metadata->exif.len != 0)
	{
		exif_box = jxl_exif_box(s.arena, metadata->exif, lf_orientation_number(lf_orientation_of(image)));
	}
	if (s.arena->failed)
	{
		status = lf_arena_status(s.arena);
		lf_scratch_end(&s);
		return lf_fail(error, status, "not enough memory to encode the JPEG XL");
	}

	runner.dispatch = options->dispatch;
	lf_jxl_memory_init(&memory, alloc);
	in.image = image;
	in.metadata = metadata;
	in.options = options;
	in.channels = channels;
	in.rgb = dd_slice_u8_view(rgb);
	in.exif = dd_slice_u8_view(exif_box);
	/* JxlOrientation numbers its turns as EXIF does. */
	in.orientation = (JxlOrientation)lf_orientation_number(lf_orientation_of(image));
	in.runner = &runner;
	in.memory = &memory;
	in.notes = &notes;
	in.arena = s.arena;

	encoded = jxl_attempt_once(&in, metadata->icc.len != 0);
	if (encoded.icc_refused)
	{
		/* A profile libjxl cannot read, or one for other pixels - CMYK or grey - than the RGB here. */
		jxl_note(&notes, "libjxl refused the ICC profile, so the image is written as sRGB");
		encoded = jxl_attempt_once(&in, false);
	}

	if (s.arena->failed)
	{
		status = lf_fail(error, lf_arena_status(s.arena), "not enough memory to encode the JPEG XL");
	}
	else if (encoded.data.len == 0)
	{
		const dd_string joined = lf_encode_join_notes(s.arena, lf_notes_list(&notes));
		status = dd_fail(error, DD_MALFORMED, joined);
	}
	else
	{
		status = lf_encode_write(out, encoded.data, error);
	}
	lf_scratch_end(&s);
	return status;
}

/* libjxl's JPEG repacking, with the notes of what it failed at. */
static dd_status jxl_transcode_with(JxlEncoder* enc, lf_jxl_runner* runner, dd_view_u8 jpeg, int32_t effort,
                                    lf_notes* notes, dd_view_u8* out)
{
	JxlEncoderFrameSettings* settings = JxlEncoderFrameSettingsCreate(enc, NULL);
	const int64_t clamped = effort < 1 ? 1 : effort > 9 ? 9 : effort;

	/* The box that gives the JPEG back needs a container. The boxes it is given back from are written plain, as
	   lf_encode_jxl writes its own, so a reader without Brotli finds them. */
	if ((runner->dispatch != NULL && JxlEncoderSetParallelRunner(enc, lf_jxl_run, runner) != JXL_ENC_SUCCESS) ||
	    settings == NULL || JxlEncoderUseContainer(enc, JXL_TRUE) != JXL_ENC_SUCCESS ||
	    JxlEncoderStoreJPEGMetadata(enc, JXL_TRUE) != JXL_ENC_SUCCESS ||
	    JxlEncoderFrameSettingsSetOption(settings, JXL_ENC_FRAME_SETTING_EFFORT, clamped) != JXL_ENC_SUCCESS ||
	    JxlEncoderFrameSettingsSetOption(settings, JXL_ENC_FRAME_SETTING_JPEG_COMPRESS_BOXES, 0) != JXL_ENC_SUCCESS)
	{
		jxl_fail(notes, enc, "take its settings");
		return DD_MALFORMED;
	}
	if (JxlEncoderAddJPEGFrame(settings, jpeg.p, jpeg.len) != JXL_ENC_SUCCESS)
	{
		/* CMYK, arithmetic-coded, of 12 bits, or damaged: a JPEG libjxl cannot keep. */
		jxl_fail(notes, enc, "read the JPEG");
		return DD_UNSUPPORTED;
	}
	/* Level 5 holds no more than 2^28 pixels; a larger JPEG needs level 10. */
	{
		const int level = JxlEncoderGetRequiredCodestreamLevel(enc);

		if (level < 0 || (level == 10 && JxlEncoderSetCodestreamLevel(enc, 10) != JXL_ENC_SUCCESS))
		{
			jxl_fail(notes, enc, "find a codestream level for the JPEG's size");
			return DD_UNSUPPORTED;
		}
	}
	JxlEncoderCloseInput(enc);
	{
		const size_t first = jpeg.len > 64 * 1024 ? jpeg.len : 64 * 1024;
		if (!jxl_drain(enc, notes->arena, first, out))
		{
			jxl_fail(notes, enc, "repack the JPEG");
		}
	}
	return DD_OK;
}

dd_status lf_transcode_jpeg_to_jxl(dd_view_u8 jpeg, int32_t effort, const dd_dispatch* dispatch,
                                   const dd_allocator* alloc, dd_arena* scratch, const dd_file_writer* out,
                                   const lf_note_sink* note_sink, dd_error* error)
{
	lf_scratch s;
	lf_notes notes;
	dd_view_u8 data = dd_view_u8_make(NULL, 0);
	lf_jxl_runner runner;
	lf_jxl_memory memory;
	JxlEncoder* enc;
	dd_status status;

	if (alloc == NULL || out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "an allocator and a writer are required");
	}
	lf_scratch_begin(&s, scratch, alloc);
	lf_notes_init(&notes, s.arena, note_sink);
	lf_jxl_memory_init(&memory, alloc);
	runner.dispatch = dispatch;

	enc = JxlEncoderCreate(&memory.manager);
	if (enc == NULL)
	{
		lf_scratch_end(&s);
		return lf_fail(error, DD_NO_MEMORY, "could not create a libjxl encoder");
	}
	status = jxl_transcode_with(enc, &runner, jpeg, effort, &notes, &data);
	JxlEncoderDestroy(enc);

	if (s.arena->failed)
	{
		status = lf_fail(error, lf_arena_status(s.arena), "not enough memory to repack the JPEG");
	}
	else if (status != DD_OK || data.len == 0)
	{
		const dd_string joined = lf_encode_join_notes(s.arena, lf_notes_list(&notes));
		status = dd_fail(error, status == DD_OK ? DD_MALFORMED : status, joined);
	}
	else
	{
		status = lf_encode_write(out, data, error);
	}
	lf_scratch_end(&s);
	return status;
}

/* Gives a JPEG back from a JPEG XL repacked from one. False, with nothing in out, for a file that cannot give one
   back. */
static bool jxl_reconstruct_with(JxlDecoder* decoder, dd_view_u8 jxl, dd_arena* arena, dd_view_u8* out)
{
	jxl_bytes jpeg;
	bool reconstructing = false;
	uint64_t want;
	uint64_t cap;
	size_t limit;

	memset(&jpeg, 0, sizeof jpeg);
	if (JxlDecoderSubscribeEvents(decoder, JXL_DEC_JPEG_RECONSTRUCTION | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS ||
	    JxlDecoderSetInput(decoder, jxl.p, jxl.len) != JXL_DEC_SUCCESS)
	{
		return false;
	}
	JxlDecoderCloseInput(decoder);

	/* A JPEG is given back from little more than the file repacked from it; a crafted file could otherwise ask for
	   memory without end. */
	want = (uint64_t)jxl.len * 8 + ((uint64_t)16 << 20);
	cap = (uint64_t)(SIZE_MAX / 2);
	limit = (size_t)(want < cap ? want : cap);

	for (;;)
	{
		const JxlDecoderStatus event = JxlDecoderProcessInput(decoder);

		if (event == JXL_DEC_JPEG_RECONSTRUCTION)
		{
			const size_t wanted = jxl.len + jxl.len / 2 > 64 * 1024 ? jxl.len + jxl.len / 2 : 64 * 1024;
			reconstructing = true;
			if (!jxl_bytes_resize(arena, &jpeg, wanted) ||
			    JxlDecoderSetJPEGBuffer(decoder, jpeg.p, jpeg.len) != JXL_DEC_SUCCESS)
			{
				return false;
			}
		}
		else if (event == JXL_DEC_JPEG_NEED_MORE_OUTPUT)
		{
			const size_t used = jpeg.len - JxlDecoderReleaseJPEGBuffer(decoder);
			if (!reconstructing || jpeg.len > limit / 2 || !jxl_bytes_resize(arena, &jpeg, jpeg.len * 2) ||
			    JxlDecoderSetJPEGBuffer(decoder, jpeg.p + used, jpeg.len - used) != JXL_DEC_SUCCESS)
			{
				return false;
			}
		}
		else if (event == JXL_DEC_FULL_IMAGE)
		{
			size_t released;
			if (!reconstructing)
			{
				return false;
			}
			released = JxlDecoderReleaseJPEGBuffer(decoder);
			if (released > jpeg.len)
			{
				return false;
			}
			jpeg.len -= released;
			*out = dd_view_u8_make(jpeg.p, jpeg.len);
			return true;
		}
		else
		{
			/* A file with nothing to give a JPEG back from asks for memory for its picture instead. Or the file is
			   damaged or cut short, or its boxes no longer fit the JPEG's segments. */
			return false;
		}
	}
}

dd_status lf_reconstruct_jpeg(dd_view_u8 jxl, const dd_allocator* alloc, dd_arena* scratch, const dd_file_writer* out,
                              dd_error* error)
{
	lf_scratch s;
	lf_jxl_memory memory;
	dd_view_u8 jpeg = dd_view_u8_make(NULL, 0);
	JxlDecoder* decoder;
	bool given;
	dd_status status;

	if (alloc == NULL || out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "an allocator and a writer are required");
	}
	lf_scratch_begin(&s, scratch, alloc);
	lf_jxl_memory_init(&memory, alloc);
	decoder = JxlDecoderCreate(&memory.manager);
	if (decoder == NULL)
	{
		lf_scratch_end(&s);
		return lf_fail(error, DD_NO_MEMORY, "could not create a libjxl decoder");
	}
	given = jxl_reconstruct_with(decoder, jxl, s.arena, &jpeg);
	JxlDecoderDestroy(decoder);

	if (s.arena->failed)
	{
		status = lf_fail(error, lf_arena_status(s.arena), "out of memory");
	}
	else if (!given || jpeg.len == 0)
	{
		status = lf_fail(error, DD_UNSUPPORTED, "the JPEG XL gives no JPEG back");
	}
	else
	{
		status = lf_encode_write(out, jpeg, error);
	}
	lf_scratch_end(&s);
	return status;
}

/* How a JPEG XL's header says it was compressed. False, with nothing in out, for a file whose header cannot be read. */
static bool jxl_compression_with(JxlDecoder* decoder, dd_view_u8 jxl, lf_jxl_compression* out)
{
	bool found = false;

	if (JxlDecoderSubscribeEvents(decoder, JXL_DEC_BASIC_INFO | JXL_DEC_JPEG_RECONSTRUCTION | JXL_DEC_FRAME) !=
	        JXL_DEC_SUCCESS ||
	    JxlDecoderSetInput(decoder, jxl.p, jxl.len) != JXL_DEC_SUCCESS)
	{
		return false;
	}
	JxlDecoderCloseInput(decoder);

	for (;;)
	{
		const JxlDecoderStatus event = JxlDecoderProcessInput(decoder);

		if (event == JXL_DEC_BASIC_INFO)
		{
			JxlBasicInfo info;
			memset(&info, 0, sizeof info);
			if (JxlDecoderGetBasicInfo(decoder, &info) != JXL_DEC_SUCCESS)
			{
				return false;
			}
			out->lossless = info.uses_original_profile == JXL_TRUE;
			found = true;
		}
		else if (event == JXL_DEC_JPEG_RECONSTRUCTION)
		{
			if (found)
			{
				out->lossless = false;
			}
			return found;
		}
		else
		{
			/* The first frame's header, which comes after what a JPEG is given back from; or the end of what can be
			   read. */
			return found;
		}
	}
}

bool lf_read_jxl_compression(dd_view_u8 jxl, const dd_allocator* alloc, lf_jxl_compression* out)
{
	lf_jxl_memory memory;
	JxlDecoder* decoder;
	bool found;

	lf_jxl_memory_init(&memory, alloc);
	decoder = JxlDecoderCreate(&memory.manager);
	if (decoder == NULL)
	{
		return false;
	}
	found = jxl_compression_with(decoder, jxl, out);
	JxlDecoderDestroy(decoder);
	return found;
}
