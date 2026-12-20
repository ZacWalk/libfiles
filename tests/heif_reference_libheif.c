// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The fenced file heif_reference.h describes: libheif's encoder, through its uncompressed codec, and its
// decoder, called as its examples call them. libheif returns its errors as values and keeps its own memory, given back
// as each object is released.

#include "heif_reference.h"

#include <string.h>

#include <libheif/heif.h>
#include <libheif/heif_aux_images.h>
#include <libheif/heif_brands.h>
#include <libheif/heif_entity_groups.h>
#include <libheif/heif_items.h>
#include <libheif/heif_metadata.h>
#include <libheif/heif_properties.h>

lfh_spec lfh_spec_default(void)
{
	lfh_spec s;

	memset(&s, 0, sizeof s);
	s.width = 7;
	s.height = 5;
	s.orientation = 1;
	return s;
}

void lfh_source_pixel(int32_t x, int32_t y, bool alpha, uint8_t out[4])
{
	out[0] = (uint8_t)(x * 30);
	out[1] = (uint8_t)(y * 40);
	out[2] = (uint8_t)(200 - x * y);
	out[3] = alpha ? (uint8_t)((x + y) % 3 == 0 ? 0 : 60 + x * 20) : (uint8_t)255;
}

static struct heif_error write_to(struct heif_context* ctx, const void* data, size_t size, void* userdata)
{
	struct heif_error ok;

	(void)ctx;
	lft_put((lft_buf*)userdata, dd_view_u8_make((const uint8_t*)data, size));
	ok.code = heif_error_Ok;
	ok.subcode = heif_suberror_Unspecified;
	ok.message = "";
	return ok;
}

/* The image's interleaved plane, each pixel lfh_source_pixel's. */
static bool fill(struct heif_image* image, const lfh_spec* s)
{
	const size_t channels = s->alpha ? 4 : 3;
	int stride = 0;
	uint8_t* plane;
	int32_t x;
	int32_t y;

	if (heif_image_add_plane(image, heif_channel_interleaved, s->width, s->height, 8).code != heif_error_Ok)
	{
		return false;
	}
	plane = heif_image_get_plane(image, heif_channel_interleaved, &stride);
	if (plane == NULL)
	{
		return false;
	}
	for (y = 0; y < s->height; ++y)
	{
		for (x = 0; x < s->width; ++x)
		{
			uint8_t p[4];
			lfh_source_pixel(x, y, s->alpha, p);
			memcpy(plane + (size_t)y * (size_t)stride + (size_t)x * channels, p, channels);
		}
	}
	if (s->premultiplied)
	{
		heif_image_set_premultiplied_alpha(image, 1);
	}
	return true;
}

/* What libheif holds while it writes, released newest first, skipping what was never made. */
typedef struct heif_writing
{
	struct heif_image* image;
	struct heif_context* ctx;
	struct heif_encoder* encoder;
	struct heif_encoding_options* options;
	struct heif_image_handle* handle;
} heif_writing;

static void writing_close(heif_writing* w)
{
	if (w->handle != NULL)
	{
		heif_image_handle_release(w->handle);
	}
	if (w->options != NULL)
	{
		heif_encoding_options_free(w->options);
	}
	if (w->encoder != NULL)
	{
		heif_encoder_release(w->encoder);
	}
	if (w->image != NULL)
	{
		heif_image_release(w->image);
	}
	if (w->ctx != NULL)
	{
		heif_context_free(w->ctx);
	}
}

static bool write_with(heif_writing* w, const lfh_spec* s, lft_buf* out)
{
	struct heif_writer writer;

	if (heif_image_create(s->width, s->height, heif_colorspace_RGB,
	                      s->alpha ? heif_chroma_interleaved_RGBA : heif_chroma_interleaved_RGB, &w->image)
	            .code != heif_error_Ok ||
	    !fill(w->image, s))
	{
		return false;
	}
	w->ctx = heif_context_alloc();
	if (w->ctx == NULL ||
	    heif_context_get_encoder_for_format(w->ctx, heif_compression_uncompressed, &w->encoder).code != heif_error_Ok)
	{
		return false;
	}
	w->options = heif_encoding_options_alloc();
	if (w->options == NULL)
	{
		return false;
	}
	w->options->image_orientation = (enum heif_orientation)s->orientation;
	if (heif_context_encode_image(w->ctx, w->image, w->encoder, w->options, &w->handle).code != heif_error_Ok)
	{
		return false;
	}
	if (s->exif.len != 0 &&
	    heif_context_add_exif_metadata(w->ctx, w->handle, s->exif.p, (int)s->exif.len).code != heif_error_Ok)
	{
		return false;
	}
	if (s->thumbnail)
	{
		struct heif_image_handle* thumbnail = NULL;
		const bool made = heif_context_encode_thumbnail(w->ctx, w->image, w->handle, w->encoder, w->options, 4,
		                                                &thumbnail)
		                      .code == heif_error_Ok;
		if (thumbnail != NULL)
		{
			heif_image_handle_release(thumbnail);
		}
		if (!made)
		{
			return false;
		}
	}
	memset(&writer, 0, sizeof writer);
	writer.writer_api_version = 1;
	writer.write = write_to;
	return heif_context_write(w->ctx, &writer, out).code == heif_error_Ok && !out->failed;
}

bool lfh_write(const lfh_spec* s, lft_buf* out)
{
	heif_writing w;
	bool ok;

	memset(&w, 0, sizeof w);
	ok = write_with(&w, s, out);
	writing_close(&w);
	return ok;
}

void lfh_decode_bgra(dd_view_u8 file, lft_buf* out)
{
	struct heif_context* ctx = heif_context_alloc();
	struct heif_image_handle* handle = NULL;
	struct heif_image* image = NULL;

	if (ctx != NULL && heif_context_read_from_memory_without_copy(ctx, file.p, file.len, NULL).code == heif_error_Ok &&
	    heif_context_get_primary_image_handle(ctx, &handle).code == heif_error_Ok &&
	    heif_decode_image(handle, &image, heif_colorspace_RGB, heif_chroma_interleaved_RGBA, NULL).code ==
	        heif_error_Ok)
	{
		int stride = 0;
		const uint8_t* plane = heif_image_get_plane_readonly(image, heif_channel_interleaved, &stride);
		const int width = heif_image_get_width(image, heif_channel_interleaved);
		const int height = heif_image_get_height(image, heif_channel_interleaved);
		int x;
		int y;

		for (y = 0; y < height && plane != NULL; ++y)
		{
			for (x = 0; x < width; ++x)
			{
				const uint8_t* p = plane + (size_t)y * (size_t)stride + (size_t)x * 4;
				lft_put_u8(out, p[2]);
				lft_put_u8(out, p[1]);
				lft_put_u8(out, p[0]);
				lft_put_u8(out, p[3]);
			}
		}
	}
	if (image != NULL)
	{
		heif_image_release(image);
	}
	if (handle != NULL)
	{
		heif_image_handle_release(handle);
	}
	if (ctx != NULL)
	{
		heif_context_free(ctx);
	}
}

/* ---- Gain maps
   -------------------------------------------------------------------------------------------------------- */

static uint32_t fourcc_of(const char* code)
{
	return (uint32_t)(uint8_t)code[0] << 24 | (uint32_t)(uint8_t)code[1] << 16 | (uint32_t)(uint8_t)code[2] << 8 |
	       (uint32_t)(uint8_t)code[3];
}

bool lfh_has_brand(dd_view_u8 file, const char* brand)
{
	return file.len <= (size_t)INT32_MAX && heif_has_compatible_brand(file.p, (int)file.len, brand) == 1;
}

bool lfh_layout_of(dd_view_u8 file, lfh_layout* out)
{
	struct heif_context* ctx = heif_context_alloc();
	struct heif_entity_group* altr = NULL;
	heif_item_id primary = 0;
	int groups = 0;
	bool ok = false;

	memset(out, 0, sizeof *out);
	out->tmap_brand = lfh_has_brand(file, "tmap");
	if (ctx != NULL && heif_context_read_from_memory_without_copy(ctx, file.p, file.len, NULL).code == heif_error_Ok &&
	    heif_context_get_primary_image_ID(ctx, &primary).code == heif_error_Ok)
	{
		out->top_level_images = heif_context_get_number_of_top_level_images(ctx);
		altr = heif_context_get_entity_groups(ctx, fourcc_of("altr"), 0, &groups);
		out->altr_groups = groups;
		if (altr != NULL && groups >= 1)
		{
			out->altr_entities = (uint32_t)altr[0].num_entities;
			out->second_is_primary = altr[0].num_entities >= 2 && altr[0].entities[1] == primary;
			out->first_is_tone_map = altr[0].num_entities >= 1 &&
			                         heif_item_get_item_type(ctx, altr[0].entities[0]) == fourcc_of("tmap");
		}
		if (altr != NULL)
		{
			heif_entity_groups_release(altr, groups);
		}
		ok = true;
	}
	if (ctx != NULL)
	{
		heif_context_free(ctx);
	}
	return ok;
}

/* A monochrome image of one grey; null where libheif cannot make it. */
static struct heif_image* grey_image(int width, int height, uint8_t value)
{
	struct heif_image* image = NULL;
	uint8_t* plane = NULL;
	int stride = 0;
	int y;

	if (heif_image_create(width, height, heif_colorspace_monochrome, heif_chroma_monochrome, &image).code !=
	    heif_error_Ok)
	{
		return NULL;
	}
	if (heif_image_add_plane(image, heif_channel_Y, width, height, 8).code == heif_error_Ok)
	{
		plane = heif_image_get_plane(image, heif_channel_Y, &stride);
	}
	if (plane == NULL)
	{
		heif_image_release(image);
		return NULL;
	}
	for (y = 0; y < height; ++y)
	{
		memset(plane + (size_t)stride * (size_t)y, value, (size_t)width);
	}
	return image;
}

/* What libheif holds while it writes an Apple-style picture, released newest first, skipping what was never made. */
typedef struct apple_writing
{
	struct heif_context* ctx;
	struct heif_encoder* encoder;
	struct heif_image* photo;
	struct heif_image* map;
	struct heif_image_handle* primary;
	struct heif_image_handle* aux;
} apple_writing;

static void apple_close(apple_writing* w)
{
	if (w->aux != NULL)
	{
		heif_image_handle_release(w->aux);
	}
	if (w->primary != NULL)
	{
		heif_image_handle_release(w->primary);
	}
	if (w->map != NULL)
	{
		heif_image_release(w->map);
	}
	if (w->photo != NULL)
	{
		heif_image_release(w->photo);
	}
	if (w->encoder != NULL)
	{
		heif_encoder_release(w->encoder);
	}
	if (w->ctx != NULL)
	{
		heif_context_free(w->ctx);
	}
}

static bool apple_with(apple_writing* w, uint32_t map_value, const char* headroom, lft_buf* packet, lft_buf* out)
{
	static const char aux_type[] = "urn:com:apple:photo:2020:aux:hdrgainmap";
	uint8_t auxc[4 + sizeof aux_type];
	struct heif_writer writer;
	heif_item_id aux_id;

	w->ctx = heif_context_alloc();
	if (w->ctx == NULL ||
	    heif_context_get_encoder_for_format(w->ctx, heif_compression_AV1, &w->encoder).code != heif_error_Ok ||
	    heif_encoder_set_lossless(w->encoder, 1).code != heif_error_Ok)
	{
		return false;
	}
	w->photo = grey_image(32, 16, 0x60);
	w->map = grey_image(16, 8, (uint8_t)map_value);
	if (w->photo == NULL || w->map == NULL ||
	    heif_context_encode_image(w->ctx, w->photo, w->encoder, NULL, &w->primary).code != heif_error_Ok ||
	    heif_context_encode_image(w->ctx, w->map, w->encoder, NULL, &w->aux).code != heif_error_Ok ||
	    heif_context_set_primary_image(w->ctx, w->primary).code != heif_error_Ok)
	{
		return false;
	}

	aux_id = heif_image_handle_get_item_id(w->aux);
	memset(auxc, 0, 4);
	memcpy(auxc + 4, aux_type, sizeof aux_type);
	if (heif_context_add_item_reference(w->ctx, fourcc_of("auxl"), aux_id, heif_image_handle_get_item_id(w->primary))
	            .code != heif_error_Ok ||
	    heif_item_add_raw_property(w->ctx, aux_id, fourcc_of("auxC"), NULL, auxc, sizeof auxc, 0, NULL).code !=
	        heif_error_Ok)
	{
		return false;
	}

	lft_put_text(packet, "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
	                     "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description rdf:about=\"\" "
	                     "xmlns:HDRGainMap=\"http://ns.apple.com/HDRGainMap/1.0/\" "
	                     "HDRGainMap:HDRGainMapVersion=\"65536\" HDRGainMap:HDRGainMapHeadroom=\"");
	lft_put_text(packet, headroom);
	lft_put_text(packet, "\"/></rdf:RDF></x:xmpmeta>");
	if (packet->failed ||
	    heif_context_add_XMP_metadata(w->ctx, w->aux, packet->p, (int)packet->len).code != heif_error_Ok)
	{
		return false;
	}

	memset(&writer, 0, sizeof writer);
	writer.writer_api_version = 1;
	writer.write = write_to;
	return heif_context_write(w->ctx, &writer, out).code == heif_error_Ok && !out->failed;
}

bool lfh_apple_style(uint32_t map_value, const char* headroom, lft_buf* out)
{
	apple_writing w;
	lft_buf packet;
	bool ok;

	memset(&w, 0, sizeof w);
	lft_buf_init(&packet, out->alloc);
	ok = apple_with(&w, map_value, headroom, &packet, out);
	apple_close(&w);
	lft_buf_free(&packet);
	return ok;
}
