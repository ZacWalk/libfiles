// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What libheif reads of a HEIF libfiles updated: its own HEIC and AVIF examples decoded as they were, every
// other item's data kept and the packet written read as the scan reads it; the examples turned as an orientation turns
// them, thumbnails with them; a gain map turned with its picture, the tone map item that applies it left unturned; and
// every frame of a sequence libheif wrote played as it was once an update moved its media. Fenced: it calls libheif,
// and is built only with LIBFILES_HEIF. The examples are fixtures: run with --data at libheif's source folder.

#include "lf_encode_support.h"
#include "lf_pixels_support.h"
#include "lf_test_support.h"
#include "lf_update_support.h"

#include "libfiles/decode.h"
#include "libfiles/encode.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <string.h>

#include <libheif/heif.h>
#include <libheif/heif_items.h>
#include <libheif/heif_metadata.h>
#include <libheif/heif_properties.h>
#include <libheif/heif_sequences.h>

static const char* const examples[2] = {"examples/example.heic", "examples/example.avif"};

enum
{
	SHADES = 4,
	TRACK_FRAMES_CAP = 64
};

/* ---- What libheif reads
   ------------------------------------------------------------------------------------------- */

typedef struct libheif_item
{
	heif_item_id id;
	uint32_t type;
	bool rdf_xml;
	dd_view_u8 data;
} libheif_item;

/* What libheif reads of a file: every item's data as the file stores it, the primary image's packet and EXIF as it
   hands them to an application, and the primary image and its first thumbnail decoded. In the test's arena. */
typedef struct libheif_reading
{
	bool read;
	libheif_item* items;
	size_t item_count;
	dd_view_u8 xmp;
	dd_view_u8 exif;
	dd_view_u8 pixels;
	int width;
	int height;
	int thumbnail_width;
	int thumbnail_height;
} libheif_reading;

static void read_items(struct heif_context* ctx, libheif_reading* out)
{
	const int count = heif_context_get_number_of_items(ctx);
	heif_item_id* ids;
	int i;

	if (count <= 0)
	{
		return;
	}
	ids = (heif_item_id*)dd_arena_alloc(lft_arena(), (size_t)count * sizeof *ids, _Alignof(heif_item_id));
	out->items = (libheif_item*)dd_arena_alloc(lft_arena(), (size_t)count * sizeof *out->items, _Alignof(libheif_item));
	if (ids == NULL || out->items == NULL)
	{
		return;
	}
	(void)heif_context_get_list_of_item_IDs(ctx, ids, count);
	for (i = 0; i < count; ++i)
	{
		libheif_item* item = &out->items[out->item_count];
		const char* content_type = heif_item_get_mime_item_content_type(ctx, ids[i]);
		enum heif_metadata_compression compression = heif_metadata_compression_off;
		uint8_t* data = NULL;
		size_t size = 0;

		memset(item, 0, sizeof *item);
		item->id = ids[i];
		item->type = heif_item_get_item_type(ctx, ids[i]);
		item->rdf_xml = content_type != NULL && strcmp(content_type, "application/rdf+xml") == 0;
		if (heif_item_get_item_data(ctx, ids[i], &compression, &data, &size).code == heif_error_Ok && data != NULL)
		{
			item->data = lft_bytes(data, size);
		}
		heif_release_item_data(ctx, &data);
		out->item_count += 1;
	}
}

static void read_metadata(const struct heif_image_handle* handle, const char* filter, libheif_reading* out)
{
	const int blocks = heif_image_handle_get_number_of_metadata_blocks(handle, filter);
	heif_item_id ids[16];
	int n;
	int i;

	if (blocks <= 0)
	{
		return;
	}
	n = heif_image_handle_get_list_of_metadata_block_IDs(handle, filter, ids, blocks < 16 ? blocks : 16);
	for (i = 0; i < n; ++i)
	{
		const size_t size = heif_image_handle_get_metadata_size(handle, ids[i]);
		const char* content_type = heif_image_handle_get_metadata_content_type(handle, ids[i]);
		const dd_slice_u8 block = lft_dup(lft_zeros(size));

		if (block.p == NULL || heif_image_handle_get_metadata(handle, ids[i], block.p).code != heif_error_Ok)
		{
			continue;
		}
		if (strcmp(filter, "Exif") == 0)
		{
			out->exif = lft_view(block);
		}
		else if (content_type != NULL && strcmp(content_type, "application/rdf+xml") == 0)
		{
			out->xmp = lft_view(block);
		}
	}
}

/* A decoded picture's RGBA rows, without the plane's padding. */
static dd_view_u8 rgba_of(const struct heif_image* image, int* width, int* height)
{
	size_t stride = 0;
	const uint8_t* plane = heif_image_get_plane_readonly2(image, heif_channel_interleaved, &stride);
	lft_buf out = lft_builder();
	int y;

	*width = heif_image_get_width(image, heif_channel_interleaved);
	*height = heif_image_get_height(image, heif_channel_interleaved);
	if (plane == NULL || *width <= 0 || *height <= 0)
	{
		return dd_view_u8_make(NULL, 0);
	}
	for (y = 0; y < *height; ++y)
	{
		lft_put(&out, dd_view_u8_make(plane + (size_t)y * stride, (size_t)*width * 4));
	}
	return lft_buf_view(&out);
}

static libheif_reading read_with_libheif(dd_view_u8 file)
{
	libheif_reading out;
	struct heif_context* ctx = heif_context_alloc();
	struct heif_image_handle* handle = NULL;
	struct heif_image* image = NULL;
	struct heif_image_handle* thumbnail = NULL;
	struct heif_image* thumbnail_image = NULL;
	heif_item_id thumbnail_id = 0;

	memset(&out, 0, sizeof out);
	if (ctx == NULL || heif_context_read_from_memory_without_copy(ctx, file.p, file.len, NULL).code != heif_error_Ok ||
	    heif_context_get_primary_image_handle(ctx, &handle).code != heif_error_Ok)
	{
		heif_context_free(ctx);
		return out;
	}
	out.read = true;
	read_items(ctx, &out);
	read_metadata(handle, "mime", &out);
	read_metadata(handle, "Exif", &out);
	if (heif_decode_image(handle, &image, heif_colorspace_RGB, heif_chroma_interleaved_RGBA, NULL).code ==
	    heif_error_Ok)
	{
		out.pixels = rgba_of(image, &out.width, &out.height);
	}
	if (heif_image_handle_get_list_of_thumbnail_IDs(handle, &thumbnail_id, 1) == 1 &&
	    heif_image_handle_get_thumbnail(handle, thumbnail_id, &thumbnail).code == heif_error_Ok &&
	    heif_decode_image(thumbnail, &thumbnail_image, heif_colorspace_RGB, heif_chroma_interleaved_RGBA, NULL).code ==
	        heif_error_Ok)
	{
		out.thumbnail_width = heif_image_get_width(thumbnail_image, heif_channel_interleaved);
		out.thumbnail_height = heif_image_get_height(thumbnail_image, heif_channel_interleaved);
	}
	heif_image_release(thumbnail_image);
	heif_image_handle_release(thumbnail);
	heif_image_release(image);
	heif_image_handle_release(handle);
	heif_context_free(ctx);
	return out;
}

static bool is_metadata(const libheif_item* item)
{
	return item->type == heif_item_type_exif || (item->type == heif_item_type_mime && item->rdf_xml);
}

static const libheif_item* find_item(const libheif_reading* r, heif_item_id id)
{
	size_t i;

	for (i = 0; i < r->item_count; ++i)
	{
		if (r->items[i].id == id)
		{
			return &r->items[i];
		}
	}
	return NULL;
}

/* Every item before held is in after, of the same type, its data as it was unless it is metadata the update wrote. */
static bool items_kept(const libheif_reading* before, const libheif_reading* after)
{
	size_t i;

	for (i = 0; i < before->item_count; ++i)
	{
		const libheif_item* item = &before->items[i];
		const libheif_item* found = find_item(after, item->id);

		if (found == NULL || found->type != item->type || (!lft_same(found->data, item->data) && !is_metadata(item)))
		{
			return false;
		}
	}
	return true;
}

/* The pixels libheif decoded, turned as an EXIF orientation of 2, 6 or 8 turns them, in the test's arena. */
static dd_view_u8 turned_pixels(const libheif_reading* r, int orientation)
{
	const bool swap = orientation == 6 || orientation == 8;
	const int width = swap ? r->height : r->width;
	const int height = swap ? r->width : r->height;
	lft_buf out = lft_builder();
	int x;
	int y;

	if (r->pixels.len != (size_t)r->width * (size_t)r->height * 4)
	{
		return dd_view_u8_make(NULL, 0);
	}
	for (y = 0; y < height; ++y)
	{
		for (x = 0; x < width; ++x)
		{
			int sx = r->width - 1 - x;
			int sy = y;

			if (orientation == 6)
			{
				sx = y;
				sy = r->height - 1 - x;
			}
			if (orientation == 8)
			{
				sx = r->width - 1 - y;
				sy = x;
			}
			lft_put(&out, dd_view_u8_make(r->pixels.p + ((size_t)sy * (size_t)r->width + (size_t)sx) * 4, 4));
		}
	}
	return lft_buf_view(&out);
}

/* The mean difference between two pictures' bytes; a picture of another size is as different as can be. */
static double mean_difference(dd_view_u8 a, dd_view_u8 b)
{
	uint64_t total = 0;
	size_t i;

	if (a.len != b.len || a.len == 0)
	{
		return 255.0;
	}
	for (i = 0; i < a.len; ++i)
	{
		total += a.p[i] > b.p[i] ? (uint64_t)(a.p[i] - b.p[i]) : (uint64_t)(b.p[i] - a.p[i]);
	}
	return (double)total / (double)a.len;
}

/* ---- The examples, updated -------------------------------------------------------------------------------------- */

static void libheif_decodes_a_heif_as_it_did_after_an_update_keeps_every_other_items_data_and_reads_the_packet_written(
	dd_test* t)
{
	size_t k;

	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		dd_view_u8 original;
		libheif_reading before;
		libheif_reading after;
		libheif_reading patched;
		lf_metadata_update edit;
		lf_metadata_update again;
		lfu_written edited;
		lfu_written second;

		if (!lft_fixture(t, examples[k], &original))
		{
			break;
		}
		DD_EXPECT(t, original.len > 1000);
		before = read_with_libheif(original);
		DD_EXPECT(t, before.read && before.pixels.len != 0);

		edit = lfu_packet_update(lfu_rated(t, 4, dd_string_cstr("Edited")));
		edit.legacy.has_rating = true;
		edit.legacy.rating = 4;
		edit.legacy.has_date_original = true;
		edit.legacy.date_original = dd_string_cstr("2021-06-15T10:20:30");
		edited = lfu_update(t, original, &edit);
		if (!lfu_planned_cleanly(t, &edited))
		{
			dd_test_note(t, examples[k]);
			continue;
		}

		after = read_with_libheif(edited.file);
		DD_EXPECT(t, after.read);
		DD_EXPECT_BYTES(t, before.pixels, after.pixels);
		DD_EXPECT_EQ_I64(t, 4, lfu_rating_of(t, edited.file, NULL));

		/* libheif takes the packet the scan takes; and the EXIF the update rewrote, where there was one. */
		DD_EXPECT(t, after.xmp.len != 0 && lft_same(after.xmp, lfu_packet_of(t, edited.file, NULL)));
		if (before.exif.len != 0)
		{
			DD_EXPECT(t, after.exif.len != 0 && !lft_same(after.exif, before.exif));
		}

		/* Every item it held is there with its data, but the metadata the update wrote, and one packet item at most is
		   new. */
		DD_EXPECT(t, after.item_count == before.item_count || after.item_count == before.item_count + 1);
		DD_EXPECT(t, items_kept(&before, &after));

		/* A second edit fits the room the first gave the packet, and libheif reads the patched file the same. */
		again = lfu_packet_update(lfu_rated(t, 2, dd_string_cstr("Edited")));
		second = lfu_update(t, edited.file, &again);
		DD_EXPECT(t, lf_write_plan_in_place(&second.plan));
		patched = read_with_libheif(second.file);
		DD_EXPECT(t, patched.read && lft_same(patched.pixels, before.pixels));
		DD_EXPECT_EQ_I64(t, 2, lfu_rating_of(t, second.file, NULL));
	}
	lft_end(t);
}

static lfu_written turn(dd_test* t, dd_view_u8 file, int32_t orientation)
{
	lf_metadata_update u;

	memset(&u, 0, sizeof u);
	u.legacy.has_orientation = true;
	u.legacy.orientation = orientation;
	return lfu_update(t, file, &u);
}

/* An orientation turns the picture libheif decodes, its thumbnail with it: a rotation added where the image had none,
   then turned back where it lies; and a mirror. Every item's data stays as it was. libheif turns a picture before it
   takes its chroma to RGB, so a turned picture is the turned decode but for the chroma's rounding. */
static void libheif_decodes_a_heif_turned_as_its_orientation_turns_it_its_thumbnail_with_it(dd_test* t)
{
	size_t k;

	lft_begin(t);
	for (k = 0; k < 2; ++k)
	{
		dd_view_u8 original;
		libheif_reading before;
		libheif_reading turned;
		libheif_reading upright;
		libheif_reading flipped;
		lfu_written clockwise;
		lfu_written back;
		lfu_written mirrored;

		if (!lft_fixture(t, examples[k], &original))
		{
			break;
		}
		before = read_with_libheif(original);
		DD_EXPECT(t, before.read && before.pixels.len != 0);

		clockwise = turn(t, original, 6);
		lfu_planned_cleanly(t, &clockwise);
		turned = read_with_libheif(clockwise.file);
		DD_EXPECT(t, turned.read && turned.width == before.height && turned.height == before.width);
		DD_EXPECT(t, mean_difference(turned.pixels, turned_pixels(&before, 6)) < 2.0);
		DD_EXPECT(t, mean_difference(turned.pixels, turned_pixels(&before, 8)) > 10.0);
		DD_EXPECT(t, turned.thumbnail_width == before.thumbnail_height &&
		                 turned.thumbnail_height == before.thumbnail_width);
		DD_EXPECT(t, lfu_scan_says(t, clockwise.file, LF_SCAN_CONTAINER_TRANSFORM));
		if (before.exif.len != 0)
		{
			DD_EXPECT_EQ_I64(t, 6, lfu_exif_orientation(t, clockwise.file, NULL));
		}
		DD_EXPECT(t, items_kept(&before, &turned));

		back = turn(t, clockwise.file, 8);
		lfu_planned_cleanly(t, &back);
		DD_EXPECT(t, lf_write_plan_in_place(&back.plan));
		upright = read_with_libheif(back.file);
		DD_EXPECT(t, upright.read && lft_same(upright.pixels, before.pixels));
		if (before.exif.len != 0)
		{
			DD_EXPECT_EQ_I64(t, 1, lfu_exif_orientation(t, back.file, NULL));
		}

		mirrored = turn(t, original, 2);
		lfu_planned_cleanly(t, &mirrored);
		flipped = read_with_libheif(mirrored.file);
		DD_EXPECT(t, flipped.read && mean_difference(flipped.pixels, turned_pixels(&before, 2)) < 2.0);
		DD_EXPECT(t, mean_difference(flipped.pixels, before.pixels) > 10.0);
	}
	lft_end(t);
}

#if LF_HAS_AVIF_ENCODE
/* ---- Gain maps
   ---------------------------------------------------------------------------------------------------- */

/* libavif turns a picture that has an ISO 21496-1 gain map by the rotation and mirror of the picture and of its gain
   map, and none of the tone map item that takes both, whose inputs are turned already: a turn written to such a file
   turns the gain map with the picture. */
static void heifs_gain_map_turns_with_its_picture_and_the_tone_map_item_that_applies_it_stays_unturned(dd_test* t)
{
	lf_gain_map_metadata metadata = lf_gain_map_metadata_default();
	lf_avif_options options = lf_avif_options_default();
	lf_decode_options for_map = lf_decode_options_default();
	dd_image_view picture;
	lfe_encoded avif;
	lfu_written clockwise;
	lfp_sink shown;
	lfp_sink gain_map;
	lf_decode_outcome outcome;
	struct heif_context* ctx;
	int tone_maps = 0;
	size_t c;

	lft_begin(t);
	metadata.alternate_headroom = 2.0;
	for (c = 0; c < 3; ++c)
	{
		metadata.gain_max[c] = 2.0;
	}
	options.has_gain_map = true;
	options.gain_map.image = lft_view_of(lft_fill((size_t)4 * 16 * 8, 0x80).p, 64, 16, 8, DD_PIXEL_BGRX8,
	                                     DD_ORIENTATION_TOP_LEFT);
	options.gain_map.metadata = metadata;
	picture = lft_view_of(lft_fill((size_t)4 * 32 * 16, 0x60).p, (size_t)4 * 32, 32, 16, DD_PIXEL_BGRX8,
	                      DD_ORIENTATION_TOP_LEFT);
	lfe_encode_avif(t, &picture, NULL, &options, &avif);
	if (!DD_EXPECT_OK(t, avif.status))
	{
		lft_end(t);
		return;
	}

	clockwise = turn(t, avif.data, 6);
	lfu_planned_cleanly(t, &clockwise);

	if (DD_EXPECT_OK(t, lfe_decode(t, clockwise.file, NULL, &shown, &outcome)))
	{
		DD_EXPECT(t, shown.frame.width == 16 && shown.frame.height == 32);
	}
	lfp_sink_free(&shown);
	for_map.heif_gain_map = true;
	if (DD_EXPECT_OK(t, lfe_decode(t, clockwise.file, &for_map, &gain_map, &outcome)))
	{
		DD_EXPECT(t, gain_map.frame.width == 8 && gain_map.frame.height == 16);
	}
	lfp_sink_free(&gain_map);

	ctx = heif_context_alloc();
	if (DD_EXPECT(t, ctx != NULL &&
	                     heif_context_read_from_memory_without_copy(ctx, clockwise.file.p, clockwise.file.len, NULL)
	                             .code == heif_error_Ok))
	{
		const int count = heif_context_get_number_of_items(ctx);
		heif_item_id ids[64];
		int n = heif_context_get_list_of_item_IDs(ctx, ids, count < 64 ? count : 64);
		int i;

		for (i = 0; i < n; ++i)
		{
			if (heif_item_get_item_type(ctx, ids[i]) != heif_fourcc('t', 'm', 'a', 'p'))
			{
				continue;
			}
			tone_maps += 1;
			DD_EXPECT_EQ_I64(t, 0,
			                 heif_item_get_properties_of_type(ctx, ids[i], heif_item_property_type_transform_rotation,
			                                                  NULL, 0));
		}
	}
	DD_EXPECT_EQ_I64(t, 1, tone_maps);
	heif_context_free(ctx);
	lft_end(t);
}
#endif

/* ---- Sequences
   ---------------------------------------------------------------------------------------------------- */

/* A picture libheif encodes, every byte of it one shade of grey. */
static struct heif_image* flat_image(int width, int height, uint8_t shade)
{
	struct heif_image* image = NULL;
	size_t stride = 0;
	uint8_t* plane;
	int y;

	if (heif_image_create(width, height, heif_colorspace_RGB, heif_chroma_interleaved_RGB, &image).code !=
	        heif_error_Ok ||
	    heif_image_add_plane(image, heif_channel_interleaved, width, height, 8).code != heif_error_Ok)
	{
		heif_image_release(image);
		return NULL;
	}
	plane = heif_image_get_plane2(image, heif_channel_interleaved, &stride);
	for (y = 0; plane != NULL && y < height; ++y)
	{
		memset(plane + (size_t)y * stride, shade, (size_t)width * 3);
	}
	return image;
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

/* A HEIF libheif writes with its own uncompressed codec: a still primary image, and a track of frames, one of each
   shade; empty where libheif could not write it. */
static dd_view_u8 libheif_sequence(const uint8_t* shades, size_t n)
{
	struct heif_context* ctx = heif_context_alloc();
	struct heif_encoder* encoder = NULL;
	struct heif_track* track = NULL;
	struct heif_image* still;
	struct heif_writer writer;
	lft_buf file = lft_builder();
	bool ok;
	size_t i;

	if (ctx == NULL ||
	    heif_context_get_encoder_for_format(ctx, heif_compression_uncompressed, &encoder).code != heif_error_Ok)
	{
		heif_context_free(ctx);
		return dd_view_u8_make(NULL, 0);
	}
	still = flat_image(16, 8, 0x40);
	ok = still != NULL && heif_context_encode_image(ctx, still, encoder, NULL, NULL).code == heif_error_Ok;
	heif_image_release(still);

	heif_context_set_sequence_timescale(ctx, 30);
	ok = ok &&
	     heif_context_add_visual_sequence_track(ctx, 16, 8, heif_track_type_image_sequence, NULL, NULL, &track).code ==
	         heif_error_Ok;
	for (i = 0; i < n; ++i)
	{
		struct heif_image* frame = flat_image(16, 8, shades[i]);

		if (frame != NULL)
		{
			heif_image_set_duration(frame, 1);
		}
		ok = ok && frame != NULL && heif_track_encode_sequence_image(track, frame, encoder, NULL).code == heif_error_Ok;
		heif_image_release(frame);
	}
	ok = ok && heif_track_encode_end_of_sequence(track, encoder).code == heif_error_Ok;
	heif_track_release(track);
	heif_encoder_release(encoder);

	memset(&writer, 0, sizeof writer);
	writer.writer_api_version = 1;
	writer.write = write_to;
	ok = ok && heif_context_write(ctx, &writer, &file).code == heif_error_Ok && !file.failed;
	heif_context_free(ctx);
	return ok ? lft_buf_view(&file) : dd_view_u8_make(NULL, 0);
}

/* The shade of each frame libheif decodes from a file's first track, played once through; how many, at most cap. */
static size_t track_shades(dd_view_u8 file, uint8_t* out, size_t cap)
{
	struct heif_context* ctx = heif_context_alloc();
	size_t n = 0;

	if (ctx != NULL && heif_context_read_from_memory_without_copy(ctx, file.p, file.len, NULL).code == heif_error_Ok &&
	    heif_context_number_of_sequence_tracks(ctx) > 0)
	{
		uint32_t ids[8];
		struct heif_track* track;
		struct heif_decoding_options* options = heif_decoding_options_alloc();
		struct heif_image* frame = NULL;

		if (heif_context_number_of_sequence_tracks(ctx) <= 8)
		{
			heif_context_get_track_ids(ctx, ids);
			track = heif_context_get_track(ctx, ids[0]);
			if (options != NULL)
			{
				options->ignore_sequence_editlist = 1;
			}
			while (
				track != NULL && n < cap &&
				heif_track_decode_next_image(track, &frame, heif_colorspace_RGB, heif_chroma_interleaved_RGB, options)
						.code == heif_error_Ok)
			{
				size_t stride = 0;
				const uint8_t* plane = heif_image_get_plane_readonly2(frame, heif_channel_interleaved, &stride);

				out[n] = plane != NULL ? plane[0] : 0;
				n += 1;
				heif_image_release(frame);
				frame = NULL;
			}
			heif_track_release(track);
		}
		heif_decoding_options_free(options);
	}
	heif_context_free(ctx);
	return n;
}

static void libheif_plays_every_frame_of_a_heif_sequence_as_it_did_after_an_update_moves_its_media(dd_test* t)
{
	static const uint8_t shades[SHADES] = {0x20, 0x60, 0xA0, 0xE0};
	uint8_t played[TRACK_FRAMES_CAP];
	lf_metadata_update u;
	dd_view_u8 sequence;
	lfu_written edited;
	size_t n;

	lft_begin(t);
	sequence = libheif_sequence(shades, SHADES);
	if (!DD_EXPECT(t, sequence.len != 0))
	{
		lft_end(t);
		return;
	}
	n = track_shades(sequence, played, TRACK_FRAMES_CAP);
	DD_EXPECT(t, n == SHADES && memcmp(played, shades, SHADES) == 0);

	/* A first packet: the file is rewritten, its media moved to make room. */
	u = lfu_rating_update(t, 3);
	edited = lfu_update(t, sequence, &u);
	lfu_planned_cleanly(t, &edited);
	DD_EXPECT(t, !lf_write_plan_patchable(&edited.plan));
	DD_EXPECT_EQ_I64(t, 3, lfu_rating_of(t, edited.file, NULL));
	n = track_shades(edited.file, played, TRACK_FRAMES_CAP);
	DD_EXPECT(t, n == SHADES && memcmp(played, shades, SHADES) == 0);
	DD_EXPECT_BYTES(t, read_with_libheif(sequence).pixels, read_with_libheif(edited.file).pixels);
	lft_end(t);
}

static const dd_test_case heif_write_libheif_cases[] = {
	{"libheif_decodes_a_heif_as_it_did_after_an_update_keeps_every_other_items_data_and_reads_the_packet_written",
     libheif_decodes_a_heif_as_it_did_after_an_update_keeps_every_other_items_data_and_reads_the_packet_written},
	{"libheif_decodes_a_heif_turned_as_its_orientation_turns_it_its_thumbnail_with_it",
     libheif_decodes_a_heif_turned_as_its_orientation_turns_it_its_thumbnail_with_it},
#if LF_HAS_AVIF_ENCODE
	{"heifs_gain_map_turns_with_its_picture_and_the_tone_map_item_that_applies_it_stays_unturned",
     heifs_gain_map_turns_with_its_picture_and_the_tone_map_item_that_applies_it_stays_unturned},
#endif
	{"libheif_plays_every_frame_of_a_heif_sequence_as_it_did_after_an_update_moves_its_media",
     libheif_plays_every_frame_of_a_heif_sequence_as_it_did_after_an_update_moves_its_media},
};

const dd_test_suite lf_heif_write_libheif_suite = {"heif_write_libheif", heif_write_libheif_cases,
                                                   sizeof heif_write_libheif_cases /
                                                       sizeof heif_write_libheif_cases[0]};
