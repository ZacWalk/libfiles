// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The pictures, encoders and readers lf_encode_support.h describes.

#include "lf_encode_support.h"

#include "libfiles/scan.h"

#include <math.h>
#include <string.h>

/* ---- Pictures
   ------------------------------------------------------------------------------------------------------- */

static uint32_t at_least_one(uint32_t v)
{
	return v > 1 ? v - 1 : 1;
}

lfe_picture lfe_gradient(uint32_t width, uint32_t height, dd_pixel_format format)
{
	lfe_picture p;
	uint32_t x;
	uint32_t y;

	memset(&p, 0, sizeof p);
	p.width = width;
	p.height = height;
	p.format = format;
	p.stride = (size_t)4 * width + 8;
	p.pixels = lft_dup(lft_fill(p.stride * height, 0x5A));
	for (y = 0; y < height && p.pixels.p != NULL; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			uint8_t* px = p.pixels.p + (size_t)y * p.stride + (size_t)4 * x;
			px[0] = (uint8_t)(x * 255 / at_least_one(width));
			px[1] = (uint8_t)(y * 255 / at_least_one(height));
			px[2] = (uint8_t)(128 + (x + y) % 64);
			px[3] = format == DD_PIXEL_BGRA8 ? (uint8_t)(64 + (x * 3 + y) % 192) : (uint8_t)0x11;
		}
	}
	return p;
}

lfe_picture lfe_nv12(uint32_t width, uint32_t height, uint32_t cb, uint32_t cr)
{
	lfe_picture p;
	uint32_t x;
	uint32_t y;

	memset(&p, 0, sizeof p);
	p.width = width;
	p.height = height;
	p.format = DD_PIXEL_NV12;
	p.stride = (size_t)width + 4;
	p.pixels = lft_dup(lft_zeros(p.stride * ((size_t)height + height / 2)));
	for (y = 0; y < height && p.pixels.p != NULL; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			p.pixels.p[(size_t)y * p.stride + x] = (uint8_t)(16 + (x * 200) / at_least_one(width));
		}
	}
	for (y = 0; y < height / 2 && p.pixels.p != NULL; ++y)
	{
		for (x = 0; x < width / 2; ++x)
		{
			p.pixels.p[(size_t)(height + y) * p.stride + 2 * x] = (uint8_t)cb;
			p.pixels.p[(size_t)(height + y) * p.stride + 2 * x + 1] = (uint8_t)cr;
		}
	}
	return p;
}

lfe_picture lfe_wide_gradient(uint32_t width, uint32_t height, dd_pixel_format format)
{
	lfe_picture p;
	uint32_t x;
	uint32_t y;

	memset(&p, 0, sizeof p);
	p.width = width;
	p.height = height;
	p.format = format;
	p.stride = (size_t)8 * width;
	p.pixels = lft_dup(lft_zeros(p.stride * height));
	for (y = 0; y < height && p.pixels.p != NULL; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			uint16_t px[4];
			px[0] = (uint16_t)(x * 3001 + 7);
			px[1] = (uint16_t)(y * 4093 + 1);
			px[2] = (uint16_t)(65535 - (x + y) * 257);
			px[3] = format == DD_PIXEL_RGBA16 ? (uint16_t)(1000 + x * y * 97) : (uint16_t)0xFFFF;
			memcpy(p.pixels.p + (size_t)y * p.stride + (size_t)8 * x, px, sizeof px);
		}
	}
	return p;
}

lfe_picture lfe_gray_ramp(uint32_t width, uint32_t height)
{
	lfe_picture p;
	uint32_t x;
	uint32_t y;

	memset(&p, 0, sizeof p);
	p.width = width;
	p.height = height;
	p.format = DD_PIXEL_GRAY8;
	p.stride = (size_t)width + 4;
	p.pixels = lft_dup(lft_fill(p.stride * height, 0x5A));
	for (y = 0; y < height && p.pixels.p != NULL; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			p.pixels.p[(size_t)y * p.stride + x] = (uint8_t)(x * 255 / at_least_one(width));
		}
	}
	return p;
}

dd_image_view lfe_view(const lfe_picture* p, dd_orientation orientation)
{
	return lft_view_of(p->pixels.p, p->stride, p->width, p->height, p->format, orientation);
}

uint16_t lfe_wide_sample(const lfe_picture* p, uint32_t x, uint32_t y, uint32_t c)
{
	uint16_t v = 0;

	memcpy(&v, p->pixels.p + (size_t)y * p->stride + (size_t)8 * x + (size_t)2 * c, sizeof v);
	return v;
}

/* ---- Encoding
   ------------------------------------------------------------------------------------------------------- */

static void note(void* ctx, dd_string text)
{
	lfe_notes* n = (lfe_notes*)ctx;
	const size_t used = strlen(n->all);
	size_t take = text.len;

	if (n->count == 0)
	{
		const size_t first = text.len < sizeof n->first - 1 ? text.len : sizeof n->first - 1;
		if (first != 0)
		{
			memcpy(n->first, text.p, first);
		}
		n->first[first] = '\0';
	}
	n->count += 1;
	if (used + 2 >= sizeof n->all)
	{
		return;
	}
	if (take > sizeof n->all - used - 2)
	{
		take = sizeof n->all - used - 2;
	}
	if (take != 0)
	{
		memcpy(n->all + used, text.p, take);
	}
	n->all[used + take] = '\n';
	n->all[used + take + 1] = '\0';
}

void lfe_encoded_init(lfe_encoded* out)
{
	memset(out, 0, sizeof *out);
	out->notes.sink.note = note;
	out->notes.sink.ctx = &out->notes;
	dd_memory_file_growable(&out->file, lft_arena());
}

dd_file_writer lfe_writer(lfe_encoded* out)
{
	return dd_memory_file_writer(&out->file);
}

void lfe_encoded_end(lfe_encoded* out, dd_status status)
{
	out->status = status;
	out->data = status == DD_OK ? dd_memory_file_bytes(&out->file) : dd_view_u8_make(NULL, 0);
}

bool lfe_noted(const lfe_notes* notes, const char* words)
{
	return words[0] != '\0' && strstr(notes->all, words) != NULL;
}

void lfe_encode_png(dd_test* t, const dd_image_view* image, const lf_embedded_metadata* metadata, lfe_encoded* out)
{
	dd_file_writer writer;

	lfe_encoded_init(out);
	writer = lfe_writer(out);
	lfe_encoded_end(out, lf_encode_png(image, metadata, t->alloc, NULL, &writer, &out->notes.sink, &out->error));
}

void lfe_encode_webp(dd_test* t, const dd_image_view* image, const lf_embedded_metadata* metadata,
                     const lf_webp_options* options, lfe_encoded* out)
{
	dd_file_writer writer;

	lfe_encoded_init(out);
	writer = lfe_writer(out);
	lfe_encoded_end(out,
	                lf_encode_webp(image, metadata, options, t->alloc, NULL, &writer, &out->notes.sink, &out->error));
}

void lfe_encode_jxl(dd_test* t, const dd_image_view* image, const lf_embedded_metadata* metadata,
                    const lf_jxl_options* options, lfe_encoded* out)
{
	dd_file_writer writer;

	lfe_encoded_init(out);
	writer = lfe_writer(out);
	lfe_encoded_end(out,
	                lf_encode_jxl(image, metadata, options, t->alloc, NULL, &writer, &out->notes.sink, &out->error));
}

void lfe_encode_avif(dd_test* t, const dd_image_view* image, const lf_embedded_metadata* metadata,
                     const lf_avif_options* options, lfe_encoded* out)
{
	dd_file_writer writer;

	lfe_encoded_init(out);
	writer = lfe_writer(out);
	lfe_encoded_end(out,
	                lf_encode_avif(image, metadata, options, t->alloc, NULL, &writer, &out->notes.sink, &out->error));
}

void lfe_encode_jpeg_with(dd_test* t, lf_jpeg_encoder* encoder, const dd_image_view* image,
                          const lf_embedded_metadata* metadata, const lf_jpeg_options* options, lfe_encoded* out)
{
	const lf_jpeg_options defaults = lf_jpeg_options_default();
	dd_file_writer writer;

	(void)t;
	lfe_encoded_init(out);
	writer = lfe_writer(out);
	lfe_encoded_end(out, lf_jpeg_encoder_encode(encoder, image, metadata, options != NULL ? options : &defaults, NULL,
	                                            &writer, &out->notes.sink, &out->error));
}

void lfe_encode_jpeg(dd_test* t, const dd_image_view* image, const lf_embedded_metadata* metadata,
                     const lf_jpeg_options* options, lfe_encoded* out)
{
	lf_jpeg_encoder* encoder = NULL;
	const dd_status made = lf_jpeg_encoder_create(t->alloc, &encoder);

	if (!DD_EXPECT_OK(t, made))
	{
		lfe_encoded_init(out);
		lfe_encoded_end(out, made);
		return;
	}
	lfe_encode_jpeg_with(t, encoder, image, metadata, options, out);
	lf_jpeg_encoder_destroy(encoder, t->alloc);
}

dd_view_u8 lfe_jpeg_of(dd_test* t, const lfe_picture* p, dd_orientation orientation,
                       const lf_embedded_metadata* metadata, const lf_jpeg_options* options)
{
	const dd_image_view view = lfe_view(p, orientation);
	lfe_encoded out;

	lfe_encode_jpeg(t, &view, metadata, options, &out);
	return out.data;
}

void lfe_transcode_jpeg_to_jxl(dd_test* t, dd_view_u8 jpeg, lfe_encoded* out)
{
	dd_file_writer writer;

	lfe_encoded_init(out);
	writer = lfe_writer(out);
	lfe_encoded_end(out,
	                lf_transcode_jpeg_to_jxl(jpeg, 7, NULL, t->alloc, NULL, &writer, &out->notes.sink, &out->error));
}

/* ---- Decoding and comparing
   ----------------------------------------------------------------------------------------- */

dd_status lfe_decode(dd_test* t, dd_view_u8 bytes, const lf_decode_options* options, lfp_sink* sink,
                     lf_decode_outcome* outcome)
{
	dd_error error;

	lfp_sink_init(sink, t);
	memset(&error, 0, sizeof error);
	return lfp_decode(t, bytes, options, sink, outcome, &error);
}

static uint32_t channel_difference(const lfe_picture* encoded, const lfp_sink* decoded, uint32_t x, uint32_t y,
                                   uint32_t c)
{
	const uint8_t a = encoded->pixels.p[(size_t)y * encoded->stride + (size_t)4 * x + c];
	const uint8_t b = lfp_sink_row(decoded, y)[(size_t)4 * x + c];
	return a > b ? (uint32_t)(a - b) : (uint32_t)(b - a);
}

static bool comparable(const lfe_picture* encoded, const lfp_sink* decoded)
{
	return decoded->memory != NULL && encoded->pixels.p != NULL && decoded->frame.width >= encoded->width &&
	       decoded->frame.height >= encoded->height && decoded->stride >= (size_t)4 * encoded->width;
}

double lfe_mean_difference(const lfe_picture* encoded, const lfp_sink* decoded)
{
	double total = 0.0;
	uint32_t x;
	uint32_t y;
	uint32_t c;

	if (!comparable(encoded, decoded) || encoded->width == 0 || encoded->height == 0)
	{
		return 1e9;
	}
	for (y = 0; y < encoded->height; ++y)
	{
		for (x = 0; x < encoded->width; ++x)
		{
			for (c = 0; c < 3; ++c)
			{
				total += (double)channel_difference(encoded, decoded, x, y, c);
			}
		}
	}
	return total / (3.0 * (double)encoded->width * (double)encoded->height);
}

uint32_t lfe_largest_difference(const lfe_picture* encoded, const lfp_sink* decoded)
{
	uint32_t largest = 0;
	uint32_t x;
	uint32_t y;
	uint32_t c;

	if (!comparable(encoded, decoded))
	{
		return UINT32_MAX;
	}
	for (y = 0; y < encoded->height; ++y)
	{
		for (x = 0; x < encoded->width; ++x)
		{
			for (c = 0; c < 3; ++c)
			{
				const uint32_t d = channel_difference(encoded, decoded, x, y, c);
				largest = d > largest ? d : largest;
			}
		}
	}
	return largest;
}

uint32_t lfe_largest_gray_difference(const lfe_picture* encoded, const lfp_sink* decoded)
{
	uint32_t largest = 0;
	uint32_t x;
	uint32_t y;
	uint32_t c;

	if (!comparable(encoded, decoded))
	{
		return UINT32_MAX;
	}
	for (y = 0; y < encoded->height; ++y)
	{
		for (x = 0; x < encoded->width; ++x)
		{
			const uint8_t a = encoded->pixels.p[(size_t)y * encoded->stride + x];
			for (c = 0; c < 3; ++c)
			{
				const uint8_t b = lfp_sink_row(decoded, y)[(size_t)4 * x + c];
				const uint32_t d = a > b ? (uint32_t)(a - b) : (uint32_t)(b - a);
				largest = d > largest ? d : largest;
			}
		}
	}
	return largest;
}

/* ---- Files' parts
   --------------------------------------------------------------------------------------------------- */

static uint32_t be32_at(const uint8_t* p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

static uint32_t le32_at(const uint8_t* p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

dd_view_u8 lfe_png_chunk(dd_view_u8 png, const char* type, size_t n)
{
	size_t i = 8;
	size_t seen = 0;

	while (i + 12 <= png.len)
	{
		const size_t length = be32_at(png.p + i);
		if (length > png.len - i - 12)
		{
			break;
		}
		if (memcmp(png.p + i + 4, type, 4) == 0)
		{
			if (seen == n)
			{
				return dd_view_u8_make(png.p + i + 8, length);
			}
			seen += 1;
		}
		i += 12 + length;
	}
	return dd_view_u8_make(NULL, 0);
}

size_t lfe_png_chunk_count(dd_view_u8 png, const char* type)
{
	size_t i = 8;
	size_t count = 0;

	while (i + 12 <= png.len)
	{
		const size_t length = be32_at(png.p + i);
		if (length > png.len - i - 12)
		{
			break;
		}
		if (memcmp(png.p + i + 4, type, 4) == 0)
		{
			count += 1;
		}
		i += 12 + length;
	}
	return count;
}

dd_string lfe_png_chunk_types(dd_view_u8 png)
{
	lft_buf b = lft_builder();
	size_t i = 8;

	while (i + 12 <= png.len)
	{
		const size_t length = be32_at(png.p + i);
		if (length > png.len - i - 12)
		{
			break;
		}
		if (b.len != 0)
		{
			lft_put_u8(&b, ',');
		}
		lft_put(&b, dd_view_u8_make(png.p + i + 4, 4));
		i += 12 + length;
	}
	return dd_string_make(b.p, b.len);
}

dd_string lfe_webp_chunk_types(dd_view_u8 webp)
{
	lft_buf b = lft_builder();
	size_t i = 12;

	while (i + 8 <= webp.len)
	{
		const size_t length = le32_at(webp.p + i + 4);
		if (b.len != 0)
		{
			lft_put_u8(&b, ',');
		}
		lft_put(&b, dd_view_u8_make(webp.p + i, 4));
		if (length > webp.len - i - 8)
		{
			break;
		}
		i += 8 + length + (length & 1);
	}
	return dd_string_make(b.p, b.len);
}

dd_view_u8 lfe_webp_chunk(dd_view_u8 webp, const char* fourcc)
{
	size_t i = 12;

	while (i + 8 <= webp.len)
	{
		const size_t length = le32_at(webp.p + i + 4);
		if (length > webp.len - i - 8)
		{
			break;
		}
		if (memcmp(webp.p + i, fourcc, 4) == 0)
		{
			return dd_view_u8_make(webp.p + i + 8, length);
		}
		i += 8 + length + (length & 1);
	}
	return dd_view_u8_make(NULL, 0);
}

dd_string lfe_listed(dd_test* t, dd_view_u8 file, const char* key)
{
	const lf_scan_options options = lft_options(LF_SCAN_INTENT_INSPECT);
	const lf_scan_parts* scanned = lft_scan_pack(t, file, &options);
	lf_structure_row_list rows;
	size_t i;

	if (scanned == NULL)
	{
		return (dd_string)DD_STR("(none)");
	}
	rows = lf_scan_parts_structure(scanned);
	for (i = 0; i < rows.len; ++i)
	{
		if (dd_string_eq(lft_block_text(&scanned->block, rows.p[i].key), dd_string_cstr(key)))
		{
			return lft_block_text(&scanned->block, rows.p[i].value);
		}
	}
	return (dd_string)DD_STR("(none)");
}

bool lfe_starts_with(dd_view_u8 bytes, const char* text, size_t n)
{
	return bytes.len >= n && (n == 0 || memcmp(bytes.p, text, n) == 0);
}

/* ---- HDR
   -------------------------------------------------------------------------------------------------------------- */

lf_hdr_description lfe_hlg_p3(void)
{
	lf_hdr_description hdr;

	memset(&hdr, 0, sizeof hdr);
	hdr.transfer = (uint32_t)LF_HDR_TRANSFER_HLG;
	hdr.colour_primaries = 12;
	(void)lf_chromaticities_of(12, &hdr.primaries);
	hdr.max_cll = 1200;
	hdr.max_fall = 300;
	hdr.has_mastering = 1;
	(void)lf_chromaticities_of(12, &hdr.mastering.primaries);
	hdr.mastering.max_luminance = 1000.0;
	hdr.mastering.min_luminance = 0.005;
	return hdr;
}

bool lfe_same_primaries(const lf_chromaticities* a, const lf_chromaticities* b)
{
	return a->red_x == b->red_x && a->red_y == b->red_y && a->green_x == b->green_x && a->green_y == b->green_y &&
	       a->blue_x == b->blue_x && a->blue_y == b->blue_y && a->white_x == b->white_x && a->white_y == b->white_y;
}

bool lfe_same_light(const lf_hdr_description* a, const lf_hdr_description* b)
{
	const lf_mastering_display* m = &a->mastering;
	const lf_mastering_display* n = &b->mastering;

	if (a->max_cll != b->max_cll || a->max_fall != b->max_fall || a->has_mastering != b->has_mastering)
	{
		return false;
	}
	if (a->has_mastering == 0)
	{
		return true;
	}
	return fabs(m->max_luminance - n->max_luminance) < 1e-3 && fabs(m->min_luminance - n->min_luminance) < 1e-3 &&
	       fabs(m->primaries.red_x - n->primaries.red_x) < 1e-4 &&
	       fabs(m->primaries.green_y - n->primaries.green_y) < 1e-4 &&
	       fabs(m->primaries.blue_x - n->primaries.blue_x) < 1e-4 &&
	       fabs(m->primaries.white_y - n->primaries.white_y) < 1e-4;
}

dd_view_u8 lfe_tiff_with_orientation(uint32_t orientation)
{
	return lft_u8s(26, 'M', 'M', 0, 42, 0, 0, 0, 8, 0, 1, 0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, (int)orientation, 0, 0, 0, 0,
	               0, 0);
}
