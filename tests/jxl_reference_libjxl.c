// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The fenced file jxl_reference.h describes: libjxl's encoder called as its examples call it, its output taken
// a block at a time into the caller's buffer. libjxl keeps its own working memory, given back when the encoder is
// destroyed; the pixels it is given come from the caller's allocator.

#include "jxl_reference.h"

#include <string.h>

#include <jxl/decode.h>
#include <jxl/encode.h>

enum
{
	LFX_OUTPUT_BLOCK = 4096
};

lfx_spec lfx_spec_default(void)
{
	lfx_spec s;

	memset(&s, 0, sizeof s);
	s.width = 7;
	s.height = 5;
	s.orientation = 1;
	s.frames = 1;
	return s;
}

void lfx_source_pixel(uint32_t x, uint32_t y, uint32_t frame, bool alpha, uint8_t out[4])
{
	out[0] = (uint8_t)(x * 30 + frame * 7);
	out[1] = (uint8_t)(y * 40);
	out[2] = (uint8_t)(200 - x * y);
	out[3] = alpha ? (uint8_t)((x + y) % 3 == 0 ? 0 : 60 + x * 20) : (uint8_t)255;
}

/* What the encoder writes, a block at a time, appended to out. */
static bool take_output(JxlEncoder* encoder, lft_buf* out)
{
	uint8_t block[LFX_OUTPUT_BLOCK];
	JxlEncoderStatus status;

	do
	{
		uint8_t* next = block;
		size_t available = sizeof block;
		status = JxlEncoderProcessOutput(encoder, &next, &available);
		lft_put(out, dd_view_u8_make(block, (size_t)(next - block)));
	} while (status == JXL_ENC_NEED_MORE_OUTPUT);
	return status == JXL_ENC_SUCCESS && !out->failed;
}

/* Frame f's pixels, as the spec lays them out, into pixels. */
static void frame_pixels(const lfx_spec* s, uint32_t f, lft_buf* pixels)
{
	uint32_t x;
	uint32_t y;
	uint32_t c;

	pixels->len = 0;
	for (y = 0; y < s->height; ++y)
	{
		for (x = 0; x < s->width; ++x)
		{
			uint8_t p[4];
			lfx_source_pixel(x, y, f, s->alpha, p);
			if (s->premultiplied)
			{
				for (c = 0; c < 3; ++c)
				{
					p[c] = (uint8_t)(((uint32_t)p[c] * p[3] + 127) / 255);
				}
			}
			if (s->grey)
			{
				lft_put_u8(pixels, p[1]);
			}
			else
			{
				lft_put_u8(pixels, p[0]);
				lft_put_u8(pixels, p[1]);
				lft_put_u8(pixels, p[2]);
			}
			if (s->alpha)
			{
				lft_put_u8(pixels, p[3]);
			}
		}
	}
}

static bool write_frames(JxlEncoder* encoder, const lfx_spec* s, lft_buf* pixels)
{
	JxlEncoderFrameSettings* settings = JxlEncoderFrameSettingsCreate(encoder, NULL);
	JxlPixelFormat format;
	uint32_t f;

	if (settings == NULL || JxlEncoderSetFrameLossless(settings, JXL_TRUE) != JXL_ENC_SUCCESS)
	{
		return false;
	}
	memset(&format, 0, sizeof format);
	format.num_channels = (s->grey ? 1u : 3u) + (s->alpha ? 1u : 0u);
	format.data_type = JXL_TYPE_UINT8;
	format.endianness = JXL_NATIVE_ENDIAN;
	format.align = 0;
	for (f = 0; f < s->frames; ++f)
	{
		if (s->frames > 1)
		{
			JxlFrameHeader header;
			JxlEncoderInitFrameHeader(&header);
			header.duration = 1;
			if (JxlEncoderSetFrameHeader(settings, &header) != JXL_ENC_SUCCESS)
			{
				return false;
			}
		}
		frame_pixels(s, f, pixels);
		if (pixels->failed || JxlEncoderAddImageFrame(settings, &format, pixels->p, pixels->len) != JXL_ENC_SUCCESS)
		{
			return false;
		}
	}
	return true;
}

static bool write_with(JxlEncoder* encoder, const lfx_spec* s, lft_buf* pixels, lft_buf* out)
{
	JxlBasicInfo info;
	JxlColorEncoding colour;

	JxlEncoderInitBasicInfo(&info);
	info.xsize = s->width;
	info.ysize = s->height;
	info.bits_per_sample = 8;
	info.num_color_channels = s->grey ? 1 : 3;
	info.num_extra_channels = s->alpha ? 1 : 0;
	info.alpha_bits = s->alpha ? 8 : 0;
	info.alpha_premultiplied = s->premultiplied ? JXL_TRUE : JXL_FALSE;
	info.uses_original_profile = JXL_TRUE;
	info.orientation = (JxlOrientation)s->orientation;
	if (s->frames > 1)
	{
		info.have_animation = JXL_TRUE;
		info.animation.tps_numerator = 10;
		info.animation.tps_denominator = 1;
	}
	JxlColorEncodingSetToSRGB(&colour, s->grey ? JXL_TRUE : JXL_FALSE);

	/* Boxes make the file a container; without them it is a bare codestream. */
	if ((s->exif.len != 0 && JxlEncoderUseBoxes(encoder) != JXL_ENC_SUCCESS) ||
	    JxlEncoderSetBasicInfo(encoder, &info) != JXL_ENC_SUCCESS ||
	    JxlEncoderSetColorEncoding(encoder, &colour) != JXL_ENC_SUCCESS)
	{
		return false;
	}
	if (s->exif.len != 0)
	{
		if (JxlEncoderAddBox(encoder, "Exif", s->exif.p, s->exif.len, JXL_FALSE) != JXL_ENC_SUCCESS)
		{
			return false;
		}
		JxlEncoderCloseBoxes(encoder);
	}
	if (!write_frames(encoder, s, pixels))
	{
		return false;
	}
	JxlEncoderCloseInput(encoder);
	return take_output(encoder, out);
}

bool lfx_write(const lfx_spec* s, lft_buf* out)
{
	JxlEncoder* encoder = JxlEncoderCreate(NULL);
	lft_buf pixels;
	bool ok;

	if (encoder == NULL)
	{
		return false;
	}
	lft_buf_init(&pixels, out->alloc);
	ok = write_with(encoder, s, &pixels, out);
	lft_buf_free(&pixels);
	JxlEncoderDestroy(encoder);
	return ok;
}

static bool write16_with(JxlEncoder* encoder, const uint16_t* rgb, size_t count, bool pq, lft_buf* out)
{
	JxlBasicInfo info;
	JxlColorEncoding colour;
	JxlEncoderFrameSettings* settings;
	JxlPixelFormat format;

	JxlEncoderInitBasicInfo(&info);
	info.xsize = (uint32_t)(count / 3);
	info.ysize = 1;
	info.bits_per_sample = 16;
	info.num_color_channels = 3;
	info.uses_original_profile = JXL_TRUE;
	JxlColorEncodingSetToSRGB(&colour, JXL_FALSE);
	if (pq)
	{
		colour.primaries = JXL_PRIMARIES_2100;
		colour.transfer_function = JXL_TRANSFER_FUNCTION_PQ;
	}
	if (JxlEncoderSetBasicInfo(encoder, &info) != JXL_ENC_SUCCESS ||
	    JxlEncoderSetColorEncoding(encoder, &colour) != JXL_ENC_SUCCESS)
	{
		return false;
	}
	settings = JxlEncoderFrameSettingsCreate(encoder, NULL);
	if (settings == NULL || JxlEncoderSetFrameLossless(settings, JXL_TRUE) != JXL_ENC_SUCCESS)
	{
		return false;
	}
	memset(&format, 0, sizeof format);
	format.num_channels = 3;
	format.data_type = JXL_TYPE_UINT16;
	format.endianness = JXL_NATIVE_ENDIAN;
	if (JxlEncoderAddImageFrame(settings, &format, rgb, count * sizeof rgb[0]) != JXL_ENC_SUCCESS)
	{
		return false;
	}
	JxlEncoderCloseInput(encoder);
	return take_output(encoder, out);
}

bool lfx_write16(const uint16_t* rgb, size_t count, bool pq, lft_buf* out)
{
	JxlEncoder* encoder = JxlEncoderCreate(NULL);
	bool ok;

	if (encoder == NULL)
	{
		return false;
	}
	ok = write16_with(encoder, rgb, count, pq, out);
	JxlEncoderDestroy(encoder);
	return ok;
}

static bool icc_with(JxlDecoder* decoder, dd_view_u8 jxl, lft_buf* out)
{
	size_t size = 0;
	size_t at;

	if (JxlDecoderSubscribeEvents(decoder, JXL_DEC_COLOR_ENCODING) != JXL_DEC_SUCCESS ||
	    JxlDecoderSetInput(decoder, jxl.p, jxl.len) != JXL_DEC_SUCCESS)
	{
		return false;
	}
	JxlDecoderCloseInput(decoder);
	if (JxlDecoderProcessInput(decoder) != JXL_DEC_COLOR_ENCODING ||
	    JxlDecoderGetICCProfileSize(decoder, JXL_COLOR_PROFILE_TARGET_ORIGINAL, &size) != JXL_DEC_SUCCESS || size == 0)
	{
		return false;
	}
	at = out->len;
	lft_put_zeros(out, size);
	if (out->failed)
	{
		return false;
	}
	return JxlDecoderGetColorAsICCProfile(decoder, JXL_COLOR_PROFILE_TARGET_ORIGINAL, out->p + at, size) ==
	       JXL_DEC_SUCCESS;
}

bool lfx_icc_of(dd_view_u8 jxl, lft_buf* out)
{
	JxlDecoder* decoder = JxlDecoderCreate(NULL);
	bool ok;

	if (decoder == NULL)
	{
		return false;
	}
	ok = icc_with(decoder, jxl, out);
	JxlDecoderDestroy(decoder);
	return ok;
}
