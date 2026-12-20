// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Decoding a HEIF or AVIF with libheif into memory the caller provides, as B8G8R8A8 with straight alpha where
// the image has alpha and B8G8R8X8 where it has none - or, for an image of 10 or 12 bits and a caller that takes
// sixteen, as R16G16B16A16 - the primary image, its first thumbnail item, or its gain map. An image described as PQ or
// HLG is an HDR still, mapped to SDR as hdr_internal.h describes, or kept as its signal for a caller that keeps HDR.
// The gain map is the input of an ISO 21496-1 tone map item that takes the primary, else Apple's HDR gain map auxiliary
// image, whose values are rewritten in ISO 21496-1's terms. libheif applies the item's own rotation and mirror;
// otherwise the orientation is the primary's EXIF. An HEVC image can be steered to a decoder the caller names -
// Diffractor's FFmpeg plugin. The sink accepts the size the item declares before libheif decodes, and allocates the
// size decoded. A fenced adapter to libheif, which allocates its own memory and has no hook to take the caller's.

#include "decode_internal.h"

#include "gain_map_internal.h"
#include "hdr_internal.h"
#include "libfiles/hdr.h"
#include "libfiles/scan.h"
#include "pixels_internal.h"
#include "scan_internal.h"

#include <libheif/heif.h>
#include <libheif/heif_aux_images.h>
#include <libheif/heif_items.h>
#include <libheif/heif_metadata.h>
#include <libheif/heif_properties.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* What libheif reads through: the file, from a position it moves. */
typedef struct hdec_stream
{
	lf_file* file;
	uint64_t pos;
} hdec_stream;

static int64_t hdec_get_position(void* userdata)
{
	return (int64_t)((const hdec_stream*)userdata)->pos;
}

/* A count libheif returns as an int, as a size: none for a negative one. */
static size_t hdec_count(int count)
{
	return count > 0 ? (size_t)count : 0;
}

static int hdec_read(void* data, size_t size, void* userdata)
{
	hdec_stream* s = (hdec_stream*)userdata;

	if (s->pos > s->file->size || (uint64_t)size > s->file->size - s->pos)
	{
		return heif_error_Usage_error;
	}
	lf_file_read(s->file, s->pos, lf_slice_u8_make((uint8_t*)data, size));
	if (!lf_file_ok(s->file))
	{
		return heif_error_Usage_error;
	}
	s->pos += size;
	return heif_error_Ok;
}

static int hdec_seek(int64_t position, void* userdata)
{
	hdec_stream* s = (hdec_stream*)userdata;

	if (position < 0 || (uint64_t)position > s->file->size)
	{
		return heif_error_Usage_error;
	}
	s->pos = (uint64_t)position;
	return heif_error_Ok;
}

static enum heif_reader_grow_status hdec_wait_for_file_size(int64_t target_size, void* userdata)
{
	const hdec_stream* s = (const hdec_stream*)userdata;

	if (target_size < 0 || (uint64_t)target_size > s->file->size)
	{
		return heif_reader_grow_status_size_beyond_eof;
	}
	return heif_reader_grow_status_size_reached;
}

/* libheif's message is valid only until its next call, and the context is freed before the decode is reported, so the
   text is copied into the scratch arena. */
static const char* hdec_text(lf_decode_context* context, const char* message)
{
	const dd_string copy = dd_arena_string(context->scratch, dd_string_cstr(message));
	return copy.p != NULL ? (const char*)copy.p : "libheif could not read the file";
}

static dd_status hdec_fail(lf_decode_context* context, heif_error error)
{
	const bool truncated = error.subcode == heif_suberror_End_of_data;
	const char* text = error.message != NULL && *error.message != '\0' ? hdec_text(context, error.message)
	                                                                   : "libheif could not read the file";

	context->out->truncated = truncated;
	return lf_decode_fail(context, truncated ? DD_TRUNCATED : DD_MALFORMED, text);
}

/* Whether an item's pixels are HEVC: an hvc1 item, or a grid, overlay or identity image derived from one. Only these
   are steered to a named decoder, because a named decoder is used for whatever the item holds - a JPEG or AV1 item
   named to FFmpeg would change decoder too, and an uncompressed one would not decode at all. */
static bool hdec_is_hevc_item(const struct heif_context* ctx, heif_item_id id, uint32_t depth)
{
	const uint32_t type = heif_item_get_item_type(ctx, id);
	bool derived;
	uint32_t index;

	if (type == heif_fourcc('h', 'v', 'c', '1'))
	{
		return true;
	}
	derived = type == heif_fourcc('g', 'r', 'i', 'd') || type == heif_fourcc('i', 'o', 'v', 'l') ||
	          type == heif_fourcc('i', 'd', 'e', 'n');
	if (!derived || depth >= 4)
	{
		return false;
	}

	/* A derived image's 'dimg' reference lists its inputs, which share one codec in every writer that exists, so the
	   first stands for the rest. */
	for (index = 0; index < 16; ++index)
	{
		uint32_t reference_type = 0;
		heif_item_id* references = NULL;
		const size_t count = heif_context_get_item_references(ctx, id, (int)index, &reference_type, &references);
		const heif_item_id first = count > 0 ? references[0] : 0;

		heif_release_item_references(ctx, &references);
		if (count == 0)
		{
			return false;
		}
		if (reference_type == heif_fourcc('d', 'i', 'm', 'g'))
		{
			return hdec_is_hevc_item(ctx, first, depth + 1);
		}
	}
	return false;
}

/* The registered HEVC decoder of this id - its name as libheif keeps it - or null. */
static const char* hdec_registered_decoder(dd_string id)
{
	const heif_decoder_descriptor* descriptors[16];
	size_t count;
	size_t i;

	if (id.len == 0)
	{
		return NULL;
	}
	memset((void*)descriptors, 0, sizeof descriptors);
	count = hdec_count(heif_get_decoder_descriptors(heif_compression_HEVC, descriptors,
	                                                (int)(sizeof descriptors / sizeof descriptors[0])));
	if (count > sizeof descriptors / sizeof descriptors[0])
	{
		count = sizeof descriptors / sizeof descriptors[0];
	}
	for (i = 0; i < count; ++i)
	{
		const char* name = heif_decoder_descriptor_get_id_name(descriptors[i]);
		if (name != NULL && strlen(name) == id.len && memcmp(name, id.p, id.len) == 0)
		{
			return name;
		}
	}
	return NULL;
}

static bool hdec_has_orientation_transform(const struct heif_context* context, const heif_image_handle* image_handle)
{
	const heif_item_id item_id = heif_image_handle_get_item_id(image_handle);

	return heif_item_get_properties_of_type(context, item_id, heif_item_property_type_transform_rotation, NULL, 0) >
	           0 ||
	       heif_item_get_properties_of_type(context, item_id, heif_item_property_type_transform_mirror, NULL, 0) > 0;
}

/* The item's first EXIF block, its offset to the TIFF header and any JPEG signature removed. libheif filters the blocks
   by type, so the XMP, IPTC and often large ICC blocks are not read. A view in the arena, empty where there is none. */
static dd_view_u8 hdec_extract_exif(const heif_image_handle* handle, dd_arena* arena)
{
	heif_item_id id = 0;
	size_t size;
	uint8_t* raw;

	if (heif_image_handle_get_list_of_metadata_block_IDs(handle, "Exif", &id, 1) != 1)
	{
		return dd_view_u8_make(NULL, 0);
	}
	size = heif_image_handle_get_metadata_size(handle, id);
	if (size == 0)
	{
		return dd_view_u8_make(NULL, 0);
	}
	raw = (uint8_t*)dd_arena_alloc(arena, size, 1);
	if (raw == NULL || heif_image_handle_get_metadata(handle, id, raw).code != heif_error_Ok)
	{
		return dd_view_u8_make(NULL, 0);
	}
	return lf_strip_exif_offset(lf_view_u8_make(raw, size));
}

/* RGBA as libheif gives it, rows heif_stride apart, written as BGRA - straight alpha where it was premultiplied, each
   channel c * 255 / alpha rounded, and 0 where alpha is. */
static void hdec_write_bgra(const uint8_t* source, size_t heif_stride, const lf_frame_memory* pixels, uint32_t width,
                            uint32_t height, bool unpremultiply)
{
	uint32_t y;

	for (y = 0; y < height; ++y)
	{
		const uint8_t* src = source + heif_stride * y;
		uint8_t* dst = lf_frame_row(pixels, y);
		uint32_t x;

		for (x = 0; x < width; ++x, src += 4, dst += 4)
		{
			dst[0] = src[2];
			dst[1] = src[1];
			dst[2] = src[0];
			dst[3] = src[3];
			if (unpremultiply)
			{
				const uint32_t alpha = dst[3];
				size_t channel;

				for (channel = 0; channel < 3; ++channel)
				{
					if (alpha == 0)
					{
						dst[channel] = 0;
					}
					else
					{
						const uint32_t value = ((uint32_t)dst[channel] * 255u + alpha / 2u) / alpha;
						dst[channel] = (uint8_t)(value < 255u ? value : 255u);
					}
				}
			}
		}
	}
}

/* What the item's colour box says of an HDR picture, when its transfer is PQ or HLG. libheif converts the item's YCbCr
   to R'G'B' by the same description, so the planes it gives are the signal. The light levels are the decoded image's,
   added once it is decoded. */
static bool hdec_describe_hdr(const heif_image_handle* item, lf_hdr_description* hdr)
{
	heif_color_profile_nclx* nclx = NULL;
	lf_hdr_transfer transfer = LF_HDR_TRANSFER_PQ;
	bool described = false;

	if (heif_image_handle_get_nclx_color_profile(item, &nclx).code != heif_error_Ok || nclx == NULL)
	{
		return false;
	}
	if (lf_hdr_transfer_of((uint32_t)nclx->transfer_characteristics, &transfer))
	{
		memset(hdr, 0, sizeof *hdr);
		hdr->transfer = (uint32_t)transfer;
		hdr->colour_primaries = (uint32_t)nclx->color_primaries;
		hdr->primaries.red_x = (double)nclx->color_primary_red_x;
		hdr->primaries.red_y = (double)nclx->color_primary_red_y;
		hdr->primaries.green_x = (double)nclx->color_primary_green_x;
		hdr->primaries.green_y = (double)nclx->color_primary_green_y;
		hdr->primaries.blue_x = (double)nclx->color_primary_blue_x;
		hdr->primaries.blue_y = (double)nclx->color_primary_blue_y;
		hdr->primaries.white_x = (double)nclx->color_primary_white_x;
		hdr->primaries.white_y = (double)nclx->color_primary_white_y;
		described = true;
	}
	heif_nclx_color_profile_free(nclx);
	return described;
}

/* The picture's content light level and mastering display, which libheif gives with the decoded image. */
static void hdec_add_light_levels(const heif_image* image, lf_hdr_description* hdr)
{
	if (heif_image_has_content_light_level(image) != 0)
	{
		struct heif_content_light_level level;

		memset(&level, 0, sizeof level);
		heif_image_get_content_light_level(image, &level);
		hdr->max_cll = level.max_content_light_level;
		hdr->max_fall = level.max_pic_average_light_level;
	}

	if (heif_image_has_mastering_display_colour_volume(image) != 0)
	{
		struct heif_mastering_display_colour_volume volume;
		struct heif_decoded_mastering_display_colour_volume display;

		memset(&volume, 0, sizeof volume);
		memset(&display, 0, sizeof display);
		heif_image_get_mastering_display_colour_volume(image, &volume);
		if (heif_mastering_display_colour_volume_decode(&volume, &display).code == heif_error_Ok)
		{
			/* The box lists the display's primaries green, blue, red, as HEVC's SEI does. */
			hdr->mastering.primaries.red_x = (double)display.display_primaries_x[2];
			hdr->mastering.primaries.red_y = (double)display.display_primaries_y[2];
			hdr->mastering.primaries.green_x = (double)display.display_primaries_x[0];
			hdr->mastering.primaries.green_y = (double)display.display_primaries_y[0];
			hdr->mastering.primaries.blue_x = (double)display.display_primaries_x[1];
			hdr->mastering.primaries.blue_y = (double)display.display_primaries_y[1];
			hdr->mastering.primaries.white_x = (double)display.white_point_x;
			hdr->mastering.primaries.white_y = (double)display.white_point_y;
			hdr->mastering.max_luminance = display.max_display_mastering_luminance;
			hdr->mastering.min_luminance = display.min_display_mastering_luminance;
			hdr->has_mastering = 1;
		}
	}
}

static const char hdec_apple_gain_map_type[] = "urn:com:apple:photo:2020:aux:hdrgainmap";

/* The gain map a decode takes: the handle of the image that holds it, and the metadata ISO 21496-1 applies it with -
   or, for Apple's map, the headroom Apple's metadata gives it, above 1. */
typedef struct hdec_gain_map
{
	heif_image_handle* handle;
	lf_gain_map_metadata metadata;
	double apple_headroom;
} hdec_gain_map;

/* The 'dimg' reference of a tone map item, when it takes the primary and a gain map: the gain map's id, or 0. */
static heif_item_id hdec_tone_map_input(struct heif_context* ctx, heif_item_id tone_map, heif_item_id primary_id)
{
	heif_item_id gain_map = 0;
	uint32_t index;

	/* Its 'dimg' reference lists the base image, then the gain map. */
	for (index = 0; index < 16; ++index)
	{
		uint32_t type = 0;
		heif_item_id* to = NULL;
		const size_t n = heif_context_get_item_references(ctx, tone_map, (int)index, &type, &to);

		if (type == heif_fourcc('d', 'i', 'm', 'g') && n == 2 && to[0] == primary_id)
		{
			gain_map = to[1];
		}
		heif_release_item_references(ctx, &to);
		if (n == 0 || gain_map != 0)
		{
			break;
		}
	}
	return gain_map;
}

/* The primary image's gain map: the input an ISO 21496-1 tone map item takes beside the primary, with the metadata the
   item holds. */
static bool hdec_find_iso_gain_map(struct heif_context* ctx, const heif_image_handle* primary, dd_arena* arena,
                                   hdec_gain_map* found)
{
	const heif_item_id primary_id = heif_image_handle_get_item_id(primary);
	const int items = heif_context_get_number_of_items(ctx);
	const size_t count = hdec_count(items);
	heif_item_id* ids;
	size_t listed;
	size_t i;

	if (count == 0)
	{
		return false;
	}
	ids = (heif_item_id*)dd_arena_array(arena, count, sizeof *ids, _Alignof(heif_item_id));
	if (ids == NULL)
	{
		return false;
	}
	listed = hdec_count(heif_context_get_list_of_item_IDs(ctx, ids, items));
	if (listed > count)
	{
		listed = count;
	}

	for (i = 0; i < listed; ++i)
	{
		const heif_item_id id = ids[i];
		heif_item_id gain_map;
		uint8_t* data = NULL;
		size_t size = 0;
		lf_gain_map_metadata metadata;
		bool have_metadata = false;
		heif_image_handle* handle = NULL;

		if (heif_item_get_item_type(ctx, id) != heif_fourcc('t', 'm', 'a', 'p'))
		{
			continue;
		}
		gain_map = hdec_tone_map_input(ctx, id, primary_id);
		if (gain_map == 0)
		{
			continue;
		}

		memset(&metadata, 0, sizeof metadata);
		if (heif_item_get_item_data(ctx, id, NULL, &data, &size).code == heif_error_Ok && data != NULL && size > 1 &&
		    data[0] == 0)
		{
			have_metadata = lf_read_gain_map_metadata(lf_view_u8_make(data + 1, size - 1), &metadata);
		}
		heif_release_item_data(ctx, &data);
		if (!have_metadata || heif_context_get_image_handle(ctx, gain_map, &handle).code != heif_error_Ok)
		{
			continue;
		}

		found->handle = handle;
		found->metadata = metadata;
		found->apple_headroom = 0;
		return true;
	}
	return false;
}

/* Whether an auxiliary image is Apple's gain map, and the headroom its metadata gives it. */
static bool hdec_apple_gain_map_headroom(heif_image_handle* handle, dd_view_u8 exif, dd_arena* arena, double* headroom)
{
	const char* type = NULL;
	bool is_gain_map;
	dd_view_u8 xmp = dd_view_u8_make(NULL, 0);
	heif_item_id blocks[8];
	size_t listed;
	size_t i;

	if (heif_image_handle_get_auxiliary_type(handle, &type).code != heif_error_Ok)
	{
		return false;
	}
	is_gain_map = type != NULL && strcmp(type, hdec_apple_gain_map_type) == 0;
	heif_image_handle_release_auxiliary_type(handle, &type);
	if (!is_gain_map)
	{
		return false;
	}

	/* The headroom is in the gain map's own XMP, or the photo's maker note. */
	memset(blocks, 0, sizeof blocks);
	listed = hdec_count(heif_image_handle_get_list_of_metadata_block_IDs(handle, "mime", blocks, 8));
	if (listed > 8)
	{
		listed = 8;
	}
	for (i = 0; i < listed && xmp.len == 0; ++i)
	{
		const char* content = heif_image_handle_get_metadata_content_type(handle, blocks[i]);
		size_t size;
		uint8_t* data;

		if (content == NULL || strcmp(content, "application/rdf+xml") != 0)
		{
			continue;
		}
		/* An empty block leaves the XMP empty, as a block that libheif fails to give does. */
		size = heif_image_handle_get_metadata_size(handle, blocks[i]);
		if (size == 0)
		{
			continue;
		}
		data = (uint8_t*)dd_arena_alloc(arena, size, 1);
		if (data == NULL)
		{
			return false;
		}
		if (heif_image_handle_get_metadata(handle, blocks[i], data).code == heif_error_Ok)
		{
			xmp = lf_view_u8_make(data, size);
		}
	}
	return lf_apple_gain_map_headroom(xmp, exif, arena, headroom);
}

/* Apple's HDR gain map: the auxiliary image of the primary whose type names it, with the headroom Apple's metadata
   gives it. */
static bool hdec_find_apple_gain_map(const heif_image_handle* primary, dd_view_u8 exif, dd_arena* arena,
                                     hdec_gain_map* found)
{
	const int filter = LIBHEIF_AUX_IMAGE_FILTER_OMIT_ALPHA | LIBHEIF_AUX_IMAGE_FILTER_OMIT_DEPTH;
	const int images = heif_image_handle_get_number_of_auxiliary_images(primary, filter);
	const size_t count = hdec_count(images);
	heif_item_id* ids;
	size_t listed;
	size_t i;

	if (count == 0)
	{
		return false;
	}
	ids = (heif_item_id*)dd_arena_array(arena, count, sizeof *ids, _Alignof(heif_item_id));
	if (ids == NULL)
	{
		return false;
	}
	listed = hdec_count(heif_image_handle_get_list_of_auxiliary_image_IDs(primary, filter, ids, images));
	if (listed > count)
	{
		listed = count;
	}

	for (i = 0; i < listed; ++i)
	{
		heif_image_handle* handle = NULL;
		double headroom = 0;

		if (heif_image_handle_get_auxiliary_image_handle(primary, ids[i], &handle).code != heif_error_Ok)
		{
			continue;
		}
		if (hdec_apple_gain_map_headroom(handle, exif, arena, &headroom))
		{
			found->handle = handle;
			memset(&found->metadata, 0, sizeof found->metadata);
			found->apple_headroom = headroom;
			return true;
		}
		heif_image_handle_release(handle);
	}
	return false;
}

/* What a decode holds of libheif's, released together, newest first, whatever the decode did. The reader libheif reads
   through lives here too, as long as the context does. */
typedef struct hdec_held
{
	hdec_stream stream;
	heif_reader reader;
	struct heif_context* ctx;
	heif_image_handle* primary;
	heif_image_handle* thumbnail;
	hdec_gain_map gain_map;
	heif_decoding_options* decoding_options;
	heif_image* image;
} hdec_held;

static void hdec_close(hdec_held* h)
{
	if (h->image != NULL)
	{
		heif_image_release(h->image);
	}
	if (h->decoding_options != NULL)
	{
		heif_decoding_options_free(h->decoding_options);
	}
	if (h->gain_map.handle != NULL)
	{
		heif_image_handle_release(h->gain_map.handle);
	}
	if (h->thumbnail != NULL)
	{
		heif_image_handle_release(h->thumbnail);
	}
	if (h->primary != NULL)
	{
		heif_image_handle_release(h->primary);
	}
	if (h->ctx != NULL)
	{
		heif_context_free(h->ctx);
	}
}

/* The item a decode reads: the primary, its first thumbnail or its gain map, as the options ask. */
static dd_status hdec_choose_item(lf_decode_context* context, hdec_held* h, dd_view_u8 exif,
                                  const heif_image_handle** item)
{
	const lf_decode_options* options = context->options;
	heif_error err;

	*item = h->primary;
	if (options->heif_thumbnail)
	{
		heif_item_id thumbnail_id = 0;

		if (heif_image_handle_get_list_of_thumbnail_IDs(h->primary, &thumbnail_id, 1) <= 0)
		{
			return lf_decode_fail(context, DD_UNSUPPORTED, "the HEIF has no thumbnail item");
		}
		err = heif_image_handle_get_thumbnail(h->primary, thumbnail_id, &h->thumbnail);
		if (err.code != heif_error_Ok)
		{
			return hdec_fail(context, err);
		}
		*item = h->thumbnail;
	}
	else if (options->heif_gain_map)
	{
		bool found = hdec_find_iso_gain_map(h->ctx, h->primary, context->scratch, &h->gain_map);
		if (!found)
		{
			found = hdec_find_apple_gain_map(h->primary, exif, context->scratch, &h->gain_map);
		}
		if (context->scratch->failed)
		{
			return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
		}
		if (!found)
		{
			return lf_decode_fail(context, DD_UNSUPPORTED, "the HEIF has no gain map");
		}
		*item = h->gain_map.handle;
	}
	return DD_OK;
}

/* The pixels libheif decoded, written into the sink's memory: as they are, mapped to SDR, or widened. */
static dd_status hdec_write(lf_decode_context* context, const heif_image_handle* item, const heif_image* image,
                            const uint8_t* plane, size_t heif_stride, const lf_frame_info* frame,
                            const lf_frame_memory* pixels, bool decode_wide, bool keep, double apple_headroom)
{
	const bool has_alpha = !frame->has_gain_map && heif_image_handle_has_alpha_channel(item) != 0;
	const bool premultiplied = has_alpha && heif_image_handle_is_premultiplied_alpha(item) != 0;
	dd_image_slice target = pixels->slice;
	lf_hdr_mapping mapping;
	bool have_mapping = false;

	target.width = (int32_t)frame->width;
	target.height = (int32_t)frame->height;
	if (!decode_wide && !frame->has_hdr)
	{
		hdec_write_bgra(plane, heif_stride, pixels, frame->width, frame->height, premultiplied);
		if (apple_headroom > 0.0)
		{
			(void)lf_convert_apple_gain_map(target, apple_headroom);
		}
		return DD_OK;
	}

	/* Mapped to SDR unless the caller keeps the signal. */
	memset(&mapping, 0, sizeof mapping);
	if (frame->has_hdr && !keep)
	{
		if (!lf_hdr_mapping_init(&mapping, &frame->hdr, context->scratch))
		{
			return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
		}
		have_mapping = true;
	}

	if (decode_wide)
	{
		const int bits = heif_image_get_bits_per_pixel_range(image, heif_channel_interleaved);
		const uint32_t max_value = bits > 0 && bits <= 16 ? (1u << (uint32_t)bits) - 1u : 65535u;

		lf_write_wide_rows(plane, heif_stride, max_value, frame->width, frame->height, premultiplied,
		                   have_mapping ? &mapping : NULL, target);
	}
	else
	{
		/* An 8-bit HDR item: its bytes widened, row by row, to the signal the mapping reads or the caller keeps. */
		const size_t row_count = (size_t)4 * frame->width;
		uint16_t* row = (uint16_t*)dd_arena_array(context->scratch, row_count, sizeof *row, _Alignof(uint16_t));
		uint32_t y;

		if (row == NULL)
		{
			return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
		}
		for (y = 0; y < frame->height; ++y)
		{
			const uint8_t* source = plane + heif_stride * y;
			dd_image_slice one = target;
			size_t i;

			one.pixels = lf_frame_row(pixels, y);
			one.height = 1;
			for (i = 0; i < row_count; ++i)
			{
				row[i] = (uint16_t)((uint32_t)source[i] * 257u);
			}
			lf_write_wide_rows((const uint8_t*)row, row_count * 2, 65535, frame->width, 1, premultiplied,
			                   have_mapping ? &mapping : NULL, one);
		}
	}
	return DD_OK;
}

static dd_status hdec_decode(lf_decode_context* context, hdec_held* h)
{
	const lf_decode_options* options = context->options;
	const heif_image_handle* item = NULL;
	dd_view_u8 exif = dd_view_u8_make(NULL, 0);
	lf_frame_info frame;
	lf_hdr_description hdr;
	lf_frame_memory pixels;
	heif_error err;
	const uint8_t* plane;
	int heif_stride = 0;
	int32_t luma_bits;
	int plane_width;
	int plane_height;
	bool have_gain_map;
	bool apple;
	bool has_alpha;
	bool have_hdr;
	bool keep;
	bool decode_wide;
	dd_status status;

	h->stream.file = context->file;
	h->reader.reader_api_version = 1;
	h->reader.get_position = hdec_get_position;
	h->reader.read = hdec_read;
	h->reader.seek = hdec_seek;
	h->reader.wait_for_file_size = hdec_wait_for_file_size;
	memset(&frame, 0, sizeof frame);
	memset(&hdr, 0, sizeof hdr);

	h->ctx = heif_context_alloc();
	if (h->ctx == NULL)
	{
		return lf_decode_fail(context, DD_NO_MEMORY, "could not create a libheif context");
	}
	err = heif_context_read_from_reader(h->ctx, &h->reader, &h->stream, NULL);
	if (err.code != heif_error_Ok)
	{
		return hdec_fail(context, err);
	}
	err = heif_context_get_primary_image_handle(h->ctx, &h->primary);
	if (err.code != heif_error_Ok)
	{
		return hdec_fail(context, err);
	}

	/* The primary's EXIF, which an Apple gain map's headroom may come from, and the orientation besides. */
	if (!options->heif_thumbnail)
	{
		exif = hdec_extract_exif(h->primary, context->scratch);
		if (context->scratch->failed)
		{
			return lf_decode_fail(context, lf_arena_status(context->scratch), "out of memory");
		}
	}
	status = hdec_choose_item(context, h, exif, &item);
	if (status != DD_OK)
	{
		return status;
	}

	have_gain_map = options->heif_gain_map;
	/* A gain map's values are not a picture's colours, and no alpha goes with them. */
	has_alpha = !have_gain_map && heif_image_handle_has_alpha_channel(item) != 0;
	luma_bits = heif_image_handle_get_luma_bits_per_pixel(item);
	apple = have_gain_map && h->gain_map.apple_headroom > 0.0;

	/* An item described as PQ or HLG is an HDR still: mapped to SDR as hdr_internal.h describes, or kept as its signal
	   for a caller that keeps HDR. */
	have_hdr = !have_gain_map && hdec_describe_hdr(item, &hdr);
	keep = have_hdr && options->keep_hdr;

	/* libheif gives the item's 32-bit 'ispe' extent as an int; the cast restores it. */
	frame.scale_denominator = 1;
	frame.orientation = DD_ORIENTATION_TOP_LEFT;
	frame.source_width = (uint32_t)heif_image_handle_get_width(item);
	frame.source_height = (uint32_t)heif_image_handle_get_height(item);
	frame.width = frame.source_width;
	frame.height = frame.source_height;
	/* Apple's map is rewritten a byte at a time, as it is coded. */
	frame.format = apple ? DD_PIXEL_BGRX8 : lf_output_format(luma_bits, has_alpha, options, keep);
	frame.transformed = hdec_has_orientation_transform(h->ctx, item);
	frame.has_hdr = have_hdr;
	frame.hdr = hdr;
	if (have_gain_map)
	{
		frame.has_gain_map = true;
		frame.gain_map = apple ? lf_apple_gain_map_metadata(h->gain_map.apple_headroom) : h->gain_map.metadata;
	}

	{
		const char* decoder_id = hdec_registered_decoder(options->heif_hevc_decoder);

		if (decoder_id != NULL && hdec_is_hevc_item(h->ctx, heif_image_handle_get_item_id(item), 0))
		{
			h->decoding_options = heif_decoding_options_alloc();
			if (h->decoding_options != NULL)
			{
				h->decoding_options->decoder_id = decoder_id;
				(void)snprintf(frame.heif_decoder, sizeof frame.heif_decoder, "%s", decoder_id);
			}
		}
	}

	/* libheif has already turned the pixels for the item's own 'irot'/'imir', so the EXIF orientation that describes
	   the same turn would turn the image twice. A thumbnail item's orientation is its own transform alone. A gain map
	   lines up with the primary as the file stores both, so it takes the primary's EXIF orientation where it is not
	   turned by its own. */
	if (!options->heif_thumbnail)
	{
		frame.exif = exif;
		if (!frame.transformed)
		{
			const lf_exif_summary summary = lf_summarize_exif(exif);
			frame.orientation = summary.has_orientation ? lf_orientation_or_upright(summary.orientation)
			                                            : DD_ORIENTATION_TOP_LEFT;
		}
	}

	/* The sink judges the size the item declares before libheif decodes anything, whatever that size is: a malformed
	   file may declare none, or one its codec does not decode to. */
	if (!lf_decode_accept(context, &frame))
	{
		return DD_REFUSED;
	}

	/* Sixteen bits are decoded where they are kept or mapped. An 8-bit HDR item - rare - is widened when written. */
	decode_wide = (lf_hdr_is_wide(frame.format) || have_hdr) && luma_bits > 8;
	err = heif_decode_image(item, &h->image, heif_colorspace_RGB,
	                        decode_wide ? heif_chroma_interleaved_RRGGBBAA_LE : heif_chroma_interleaved_RGBA,
	                        h->decoding_options);
	if (err.code != heif_error_Ok)
	{
		return hdec_fail(context, err);
	}

	/* The plane about to be read, not the item: the two may differ, and trusting the item's extent would read past the
	   end of libheif's buffer. */
	plane_width = heif_image_get_width(h->image, heif_channel_interleaved);
	plane_height = heif_image_get_height(h->image, heif_channel_interleaved);
	if (plane_width <= 0 || plane_height <= 0 || plane_width > LF_MAX_IMAGE_DIMENSION ||
	    plane_height > LF_MAX_IMAGE_DIMENSION)
	{
		return lf_decode_fail(context, DD_UNSUPPORTED,
		                      "the decoded HEIF image is larger than libfiles decodes, or has no size");
	}
	plane = heif_image_get_plane_readonly(h->image, heif_channel_interleaved, &heif_stride);
	if (plane == NULL || heif_stride <= 0 ||
	    (size_t)heif_stride < (decode_wide ? (size_t)8 : (size_t)4) * (size_t)plane_width)
	{
		return lf_decode_fail(context, DD_MALFORMED, "libheif gave no interleaved plane");
	}

	if (have_hdr)
	{
		hdec_add_light_levels(h->image, &hdr);
	}
	frame.width = (uint32_t)plane_width;
	frame.height = (uint32_t)plane_height;
	frame.has_hdr = have_hdr;
	frame.hdr = hdr;
	frame.tone_mapped = have_hdr && !keep;

	status = lf_decode_allocate(context, &frame, &pixels);
	if (status != DD_OK)
	{
		return status;
	}
	return hdec_write(context, item, h->image, plane, (size_t)heif_stride, &frame, &pixels, decode_wide, keep,
	                  apple ? h->gain_map.apple_headroom : 0.0);
}

dd_status lf_decode_heif(lf_decode_context* context)
{
	hdec_held held;
	dd_status status;

	memset(&held, 0, sizeof held);
	status = hdec_decode(context, &held);
	hdec_close(&held);
	return status;
}
