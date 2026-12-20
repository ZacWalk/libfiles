// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding an AVIF with libheif and its libaom encoder, as libheif's own heif-enc drives it: the pixels put
// into the RGB order libheif reads, at eight bits a sample or ten or twelve from sixteen; coded as YCbCr 4:2:0, or
// losslessly as RGB itself at 4:4:4; with the ICC profile, or sRGB - or an HDR picture's description, its colour box's
// code points and light levels; the orientation written as the image's rotation and mirror, which a HEIF reader turns
// the picture by, and the EXIF's made to agree; the EXIF and XMP as items of their own; and a gain map as libavif
// writes one, which scan_heif.c finishes. A fenced adapter to libheif, which allocates its own memory, and to libaom,
// which makes its own threads; the file is made in scratch and written whole once it is all made.

#include "libfiles/encode.h"

#include "encode_internal.h"
#include "hdr_internal.h"
#include "heif_internal.h"
#include "libfiles/exif.h"
#include "libfiles/hdr.h"
#include "pixels_internal.h"
#include "write_internal.h"

#include <libheif/heif.h>
#include <libheif/heif_items.h>
#include <libheif/heif_properties.h>

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

// As libjxl's encoder takes them: more workers mostly add each one's scratch memory, which a 32-bit process
// cannot spare.
static const uint32_t max_worker_threads = 8;

// A gain map's quality: it is small beside the picture, and every step of its loss is a step in the HDR
// rendition's brightness.
static const int32_t gain_map_quality = 90;

static const uint16_t tag_orientation = 0x0112;

static bool is_wide(dd_pixel_format format)
{
	return format == DD_PIXEL_RGBX16 || format == DD_PIXEL_RGBA16;
}

// The picture as libheif takes it: interleaved red, green and blue, and alpha where there is any - bytes from
// blue first, or the ten or twelve most significant bits of sixteen, little-endian, which give back exactly
// what a decode of ten or twelve widened. Null, with why set, when libheif refuses.
static heif_image* avif_to_heif_image(const dd_image_view* image, bool alpha, int32_t bits, const char** why)
{
	const bool wide = is_wide(image->format);
	const heif_chroma chroma = wide ? (alpha ? heif_chroma_interleaved_RRGGBBAA_LE : heif_chroma_interleaved_RRGGBB_LE)
	                                : (alpha ? heif_chroma_interleaved_RGBA : heif_chroma_interleaved_RGB);
	/* The encode checked the view, so its sizes are positive. */
	const uint32_t width = (uint32_t)image->width;
	const uint32_t height = (uint32_t)image->height;
	const size_t channels = alpha ? 4 : 3;
	const uint32_t shift = (uint32_t)(16 - bits);
	heif_image* out = NULL;
	uint8_t* plane;
	int heif_stride = 0;
	size_t stride;
	uint32_t y;

	if (heif_image_create((int)width, (int)height, heif_colorspace_RGB, chroma, &out).code != heif_error_Ok ||
	    heif_image_add_plane(out, heif_channel_interleaved, (int)width, (int)height, wide ? bits : 8).code !=
	        heif_error_Ok)
	{
		if (out != NULL)
		{
			heif_image_release(out);
		}
		*why = "libheif could not hold the image";
		return NULL;
	}

	plane = heif_image_get_plane(out, heif_channel_interleaved, &heif_stride);
	if (plane == NULL || heif_stride <= 0)
	{
		heif_image_release(out);
		*why = "libheif could not hold the image";
		return NULL;
	}
	stride = (size_t)heif_stride;

	for (y = 0; y < height; ++y)
	{
		const uint8_t* src = lf_row_of(image, y);
		uint8_t* dst = plane + stride * y;

		if (wide)
		{
			uint32_t x;
			for (x = 0; x < width; ++x)
			{
				size_t c;
				for (c = 0; c < channels; ++c, dst += 2)
				{
					uint16_t sample;
					uint16_t v;
					memcpy(&sample, src + ((size_t)x * 4 + c) * 2, 2);
					v = (uint16_t)(sample >> shift);
					dst[0] = (uint8_t)v;
					dst[1] = (uint8_t)(v >> 8);
				}
			}
		}
		else
		{
			uint32_t x;
			for (x = 0; x < width; ++x, src += 4, dst += channels)
			{
				dst[0] = src[2];
				dst[1] = src[1];
				dst[2] = src[0];
				if (alpha)
				{
					dst[3] = src[3];
				}
			}
		}
	}

	return out;
}

// A gain map as libheif takes it: one grey plane where every pixel's channels agree, as Apple's and libfiles'
// own maps are, else RGB. Null, with why set, when libheif refuses.
static heif_image* avif_gain_map_to_heif_image(const dd_image_view* map, const char** why)
{
	bool grey = true;
	heif_image* out = NULL;
	/* The gain map's view was checked, so its sizes are positive. */
	const uint32_t width = (uint32_t)map->width;
	const uint32_t height = (uint32_t)map->height;
	int heif_stride = 0;
	size_t stride;
	uint8_t* plane;
	uint32_t y;

	for (y = 0; y < height && grey; ++y)
	{
		const uint8_t* p = lf_row_of(map, y);
		uint32_t x;
		for (x = 0; x < width && grey; ++x, p += 4)
		{
			grey = p[0] == p[1] && p[1] == p[2];
		}
	}

	if (!grey)
	{
		return avif_to_heif_image(map, false, 8, why);
	}

	if (heif_image_create((int)width, (int)height, heif_colorspace_monochrome, heif_chroma_monochrome, &out).code !=
	        heif_error_Ok ||
	    heif_image_add_plane(out, heif_channel_Y, (int)width, (int)height, 8).code != heif_error_Ok)
	{
		if (out != NULL)
		{
			heif_image_release(out);
		}
		*why = "libheif could not hold the gain map";
		return NULL;
	}

	plane = heif_image_get_plane(out, heif_channel_Y, &heif_stride);
	if (plane == NULL || heif_stride <= 0)
	{
		heif_image_release(out);
		*why = "libheif could not hold the gain map";
		return NULL;
	}
	stride = (size_t)heif_stride;
	for (y = 0; y < height; ++y)
	{
		const uint8_t* src = lf_row_of(map, y);
		uint8_t* dst = plane + stride * y;
		uint32_t x;
		for (x = 0; x < width; ++x, src += 4)
		{
			dst[x] = src[1];
		}
	}

	return out;
}

// The TIFF stream libheif puts in its Exif item, without the signature a JPEG's APP1 begins with, its
// orientation the one the image's rotation and mirror give, which a HEIF reader follows whatever the EXIF says.
// Copied into arena; empty, with the arena failed, when it refuses.
static dd_view_u8 avif_exif_item(dd_arena* arena, dd_view_u8 exif, uint16_t orientation)
{
	dd_view_u8 tiff = exif;
	dd_slice_u8 copy;
	lf_exif_number number;
	lf_exif_number_list numbers;
	dd_view_u8 out = {NULL, 0};

	if (lf_is_exif_signature(exif))
	{
		tiff = lf_view_u8_from(exif, sizeof lf_encode_exif_signature);
	}
	copy = dd_arena_bytes(arena, tiff.len);
	if (copy.p == NULL)
	{
		return out;
	}
	if (tiff.len != 0)
	{
		memcpy(copy.p, tiff.p, tiff.len);
	}
	number.directory = LF_EXIF_DIRECTORY_PRIMARY;
	number.tag = tag_orientation;
	number.value = orientation;
	numbers.p = &number;
	numbers.len = 1;
	(void)lf_set_exif_numbers(copy, numbers);

	out.p = copy.p;
	out.len = copy.len;
	return out;
}

// A chromaticity as a colour volume holds it: units of 0.00002, from 0 to 50000.
static uint16_t avif_chromaticity(double v)
{
	int64_t value = (int64_t)lround(v / 0.00002);
	if (value < 0)
	{
		value = 0;
	}
	if (value > 50000)
	{
		value = 50000;
	}
	return (uint16_t)value;
}

// Light as a colour volume holds it: units of 0.0001 nits.
static uint32_t avif_luminance(double nits)
{
	int64_t value = (int64_t)llround(nits / 0.0001);
	if (value < 0)
	{
		value = 0;
	}
	if (value > UINT32_MAX)
	{
		value = UINT32_MAX;
	}
	return (uint32_t)value;
}

// An HDR picture's description, as the colour box, content light level and mastering display hold it: its
// matrix BT.2020's for BT.2020 primaries, BT.709's for any other, identity for RGB coded losslessly.
static void avif_describe_hdr(heif_image* picture, heif_color_profile_nclx* nclx, const lf_hdr_description* hdr,
                              bool lossless)
{
	nclx->color_primaries = (heif_color_primaries)hdr->colour_primaries;
	nclx->transfer_characteristics = (heif_transfer_characteristics)lf_code_point_of(
		hdr->transfer == (uint32_t)LF_HDR_TRANSFER_HLG ? LF_HDR_TRANSFER_HLG : LF_HDR_TRANSFER_PQ);
	nclx->matrix_coefficients = lossless ? heif_matrix_coefficients_RGB_GBR
	                            : hdr->colour_primaries == 9
	                                ? heif_matrix_coefficients_ITU_R_BT_2020_2_non_constant_luminance
	                                : heif_matrix_coefficients_ITU_R_BT_709_5;
	nclx->full_range_flag = 1;
	heif_image_set_nclx_color_profile(picture, nclx);

	if (hdr->max_cll > 0.0 || hdr->max_fall > 0.0)
	{
		heif_content_light_level level;
		int64_t cll = (int64_t)lround(hdr->max_cll);
		int64_t fall = (int64_t)lround(hdr->max_fall);
		memset(&level, 0, sizeof level);
		level.max_content_light_level = (uint16_t)(cll < 0 ? 0 : cll > 65535 ? 65535 : cll);
		level.max_pic_average_light_level = (uint16_t)(fall < 0 ? 0 : fall > 65535 ? 65535 : fall);
		heif_image_set_content_light_level(picture, &level);
	}

	if (hdr->has_mastering != 0)
	{
		// Green, blue, red, as HEVC's SEI lists them.
		const lf_chromaticities* p = &hdr->mastering.primaries;
		heif_mastering_display_colour_volume volume;
		memset(&volume, 0, sizeof volume);
		volume.display_primaries_x[0] = avif_chromaticity(p->green_x);
		volume.display_primaries_y[0] = avif_chromaticity(p->green_y);
		volume.display_primaries_x[1] = avif_chromaticity(p->blue_x);
		volume.display_primaries_y[1] = avif_chromaticity(p->blue_y);
		volume.display_primaries_x[2] = avif_chromaticity(p->red_x);
		volume.display_primaries_y[2] = avif_chromaticity(p->red_y);
		volume.white_point_x = avif_chromaticity(p->white_x);
		volume.white_point_y = avif_chromaticity(p->white_y);
		volume.max_display_mastering_luminance = avif_luminance(hdr->mastering.max_luminance);
		volume.min_display_mastering_luminance = avif_luminance(hdr->mastering.min_luminance);
		heif_image_set_mastering_display_colour_volume(picture, &volume);
	}
}

static void put_be32(uint8_t* out, uint32_t v)
{
	out[0] = (uint8_t)(v >> 24);
	out[1] = (uint8_t)(v >> 16);
	out[2] = (uint8_t)(v >> 8);
	out[3] = (uint8_t)v;
}

// The gain map's tone map item and the item of the gain map's own image, as they were added.
typedef struct avif_gain_map
{
	heif_item_id tone_map;
	heif_item_id image;
} avif_gain_map;

// What an encode takes beside its options, and where its failures go: its own text when it has some, else its notes.
typedef struct avif_job
{
	const dd_image_view* image;
	const lf_embedded_metadata* metadata;
	const lf_avif_options* options;
	bool alpha;
	int32_t bits;
	uint16_t turn;
	const lf_gain_map_image* gain_map; // null when none is written
	lf_notes* notes;
	dd_arena* arena;
	dd_error* direct;
} avif_job;

static dd_status avif_direct(avif_job* job, dd_status status, const char* text)
{
	return lf_fail(job->direct, status, text);
}

// The gain map, encoded as an image of its own, and the tone map item that applies it to the picture. The item takes
// the picture's extent as stored, as libavif writes it, and no turn of its own: its inputs are turned. Returns false,
// with what was refused noted, when the gain map is left out.
static bool avif_add_gain_map(heif_context* context, heif_encoder* encoder, heif_image_handle* primary,
                              const lf_gain_map_image* gain_map, const dd_image_view* picture, uint16_t turn,
                              lf_notes* notes, dd_arena* arena, avif_gain_map* added)
{
	const dd_image_view* map = &gain_map->image;
	uint8_t metadata_bytes[LF_GAIN_MAP_METADATA_MAX];
	size_t metadata_size = 0;
	dd_error metadata_error;
	dd_slice_u8 payload;
	const char* why = NULL;
	heif_image* image = NULL;
	heif_encoding_options* encoding = NULL;
	heif_image_handle* handle = NULL;
	heif_error encoded;
	heif_item_id inputs[2];
	uint8_t ispe[12];
	bool ok = false;

	if (map->format != DD_PIXEL_BGRX8 || !lf_image_view_valid(map) || map->width > picture->width ||
	    map->height > picture->height)
	{
		lf_notes_add(notes, (dd_string)DD_STR("the gain map is not bgrx8 within the picture's size, and is left out"));
		return false;
	}

	metadata_error.status = DD_OK;
	metadata_error.text[0] = '\0';
	if (lf_write_gain_map_metadata(&gain_map->metadata, dd_slice_u8_make(metadata_bytes, sizeof metadata_bytes),
	                               &metadata_size, &metadata_error) != DD_OK)
	{
		lf_notes_add(notes,
		             (dd_string)DD_STR("the gain map's metadata cannot be written, and the gain map is left out"));
		return false;
	}

	// The tone map item's payload begins with its version byte, which is zero.
	payload = dd_arena_bytes(arena, metadata_size + 1);
	if (payload.p == NULL)
	{
		return false;
	}
	payload.p[0] = 0;
	if (metadata_size != 0)
	{
		memcpy(payload.p + 1, metadata_bytes, metadata_size);
	}

	image = avif_gain_map_to_heif_image(map, &why);
	if (image == NULL)
	{
		lf_notes_add(notes, dd_string_cstr(why));
		return false;
	}

	if (heif_encoder_set_lossless(encoder, 0).code != heif_error_Ok ||
	    heif_encoder_set_lossy_quality(encoder, gain_map_quality).code != heif_error_Ok ||
	    heif_encoder_set_parameter_string(encoder, "chroma", "444").code != heif_error_Ok)
	{
		lf_notes_add(notes,
		             (dd_string)DD_STR("libheif's AV1 encoder refused the gain map's settings, and it is left out"));
		heif_image_release(image);
		return false;
	}

	encoding = heif_encoding_options_alloc();
	if (encoding == NULL)
	{
		heif_image_release(image);
		return false;
	}
	encoding->image_orientation = (heif_orientation)turn;

	encoded = heif_context_encode_image(context, image, encoder, encoding, &handle);
	if (encoded.code != heif_error_Ok)
	{
		char text[256];
		(void)snprintf(text, sizeof text, "libheif could not encode the gain map, which is left out: %s",
		               encoded.message != NULL ? encoded.message : "");
		lf_notes_add(notes, dd_string_cstr(text));
	}
	else
	{
		const int payload_len = payload.len <= (size_t)INT_MAX ? (int)payload.len : -1;

		added->image = heif_image_handle_get_item_id(handle);
		inputs[0] = heif_image_handle_get_item_id(primary);
		inputs[1] = added->image;

		memset(ispe, 0, sizeof ispe);
		put_be32(ispe + 4, (uint32_t)picture->width);
		put_be32(ispe + 8, (uint32_t)picture->height);

		if (payload_len < 0 ||
		    heif_context_add_item(context, "tmap", payload.p, payload_len, &added->tone_map).code != heif_error_Ok ||
		    heif_context_add_item_references(context, heif_fourcc('d', 'i', 'm', 'g'), added->tone_map, inputs, 2)
		            .code != heif_error_Ok ||
		    heif_item_add_raw_property(context, added->tone_map, heif_fourcc('i', 's', 'p', 'e'), NULL, ispe,
		                               sizeof ispe, 0, NULL)
		            .code != heif_error_Ok ||
		    heif_context_set_primary_image(context, primary).code != heif_error_Ok)
		{
			lf_notes_add(notes, (dd_string)DD_STR("libheif refused the gain map's tone map item"));
		}
		else
		{
			heif_context_add_compatible_brand(context, heif_fourcc_to_brand("tmap"));
			ok = true;
		}
	}

	if (handle != NULL)
	{
		heif_image_handle_release(handle);
	}
	heif_encoding_options_free(encoding);
	heif_image_release(image);
	return ok;
}

// The number of threads libaom is given: libheif's own default, which is the hardware's count, clamped to the range
// libfiles has always used. Read through the encoder so libfiles makes no system call of its own.
static uint32_t avif_threads(heif_encoder* encoder, uint32_t asked)
{
	int value = 0;
	uint32_t threads;

	if (asked != 0)
	{
		return asked < max_worker_threads ? asked : max_worker_threads;
	}
	if (heif_encoder_get_parameter_integer(encoder, "threads", &value).code != heif_error_Ok || value < 1)
	{
		return 1;
	}
	threads = (uint32_t)value;
	return threads > max_worker_threads ? max_worker_threads : threads;
}

static dd_status avif_configure(avif_job* job, heif_encoder* encoder)
{
	const lf_avif_options* options = job->options;
	const uint32_t threads = avif_threads(encoder, options->threads);
	const int32_t speed = options->speed < 0 ? 0 : options->speed > 9 ? 9 : options->speed;
	const int32_t quality = options->quality < 0 ? 0 : options->quality > 100 ? 100 : options->quality;
	bool configured;

	/* threads is at most max_worker_threads, which an int holds. */
	configured = heif_encoder_set_parameter_integer(encoder, "speed", speed).code == heif_error_Ok &&
	             heif_encoder_set_parameter_integer(encoder, "threads", (int)threads).code == heif_error_Ok &&
	             (options->lossless
	                  ? heif_encoder_set_lossless(encoder, 1).code == heif_error_Ok &&
	                        heif_encoder_set_parameter_string(encoder, "chroma", "444").code == heif_error_Ok
	                  : heif_encoder_set_lossy_quality(encoder, quality).code == heif_error_Ok);

	if (!configured)
	{
		lf_notes_add(job->notes, (dd_string)DD_STR("libheif's AV1 encoder refused its settings"));
		return DD_MALFORMED;
	}
	return DD_OK;
}

// Encodes the picture into the context, and sets handle to its image. Everything it made is released before it returns.
static dd_status avif_encode_picture(avif_job* job, heif_context* context, heif_encoder* encoder,
                                     heif_image_handle** handle)
{
	const lf_embedded_metadata* metadata = job->metadata;
	const lf_avif_options* options = job->options;
	const char* why = NULL;
	heif_image* picture;
	heif_encoding_options* encoding;
	heif_color_profile_nclx* nclx;
	heif_error encoded;
	dd_status status = DD_OK;

	picture = avif_to_heif_image(job->image, job->alpha, job->bits, &why);
	if (picture == NULL)
	{
		lf_notes_add(job->notes, dd_string_cstr(why));
		return DD_MALFORMED;
	}

	encoding = heif_encoding_options_alloc();
	nclx = heif_nclx_color_profile_alloc();
	if (encoding == NULL)
	{
		if (nclx != NULL)
		{
			heif_nclx_color_profile_free(nclx);
		}
		heif_image_release(picture);
		return avif_direct(job, DD_NO_MEMORY, "not enough memory to encode the AVIF");
	}
	encoding->image_orientation = (heif_orientation)job->turn;

	if (metadata->has_hdr)
	{
		// The description says what the pixels are, in place of a profile.
		if (nclx == NULL)
		{
			heif_encoding_options_free(encoding);
			heif_image_release(picture);
			lf_notes_add(job->notes, (dd_string)DD_STR("libheif could not describe the HDR picture"));
			return DD_MALFORMED;
		}

		avif_describe_hdr(picture, nclx, &metadata->hdr, options->lossless);
		encoding->output_nclx_profile = nclx;
	}
	else
	{
		if (metadata->icc.len != 0 &&
		    heif_image_set_raw_color_profile(picture, "prof", metadata->icc.p, metadata->icc.len).code != heif_error_Ok)
		{
			lf_notes_add(job->notes,
			             (dd_string)DD_STR("libheif refused the ICC profile, so the image is written as sRGB"));
		}

		// Lossless is RGB itself: an identity matrix, which turns no sample into another.
		if (options->lossless && nclx != NULL)
		{
			nclx->color_primaries = heif_color_primaries_ITU_R_BT_709_5;
			nclx->transfer_characteristics = heif_transfer_characteristic_IEC_61966_2_1;
			nclx->matrix_coefficients = heif_matrix_coefficients_RGB_GBR;
			nclx->full_range_flag = 1;
			encoding->output_nclx_profile = nclx;
		}
	}

	encoded = heif_context_encode_image(context, picture, encoder, encoding, handle);
	if (encoded.code != heif_error_Ok)
	{
		char text[256];
		(void)snprintf(text, sizeof text, "libheif could not encode the image: %s",
		               encoded.message != NULL ? encoded.message : "");
		lf_notes_add(job->notes, dd_string_cstr(text));
		status = DD_MALFORMED;
	}

	if (nclx != NULL)
	{
		heif_nclx_color_profile_free(nclx);
	}
	heif_encoding_options_free(encoding);
	heif_image_release(picture);
	return status;
}

// The bytes libheif writes its file to, grown in the arena.
typedef struct avif_output
{
	dd_arena* arena;
	lf_byte_list bytes;
} avif_output;

static heif_error avif_write_bytes(heif_context* context, const void* data, size_t size, void* userdata)
{
	avif_output* output = (avif_output*)userdata;
	heif_error err;

	(void)context;
	err.code = heif_error_Ok;
	err.subcode = heif_suberror_Unspecified;
	err.message = "";
	if (!lf_byte_list_append(output->arena, &output->bytes, lf_view_u8_make((const uint8_t*)data, size)))
	{
		err.code = heif_error_Memory_allocation_error;
		err.message = "out of memory";
	}
	return err;
}

// Encodes the image as libheif's file, with its metadata items and gain map, into data. Failures are noted, or set in
// the job's own error when they have their own text.
static dd_status avif_write(avif_job* job, dd_view_u8* data)
{
	heif_context* context = heif_context_alloc();
	heif_encoder* encoder = NULL;
	heif_image_handle* handle = NULL;
	dd_status status;
	avif_gain_map gain = {0, 0};
	bool added = false;
	avif_output output;
	heif_writer writer;

	if (context == NULL ||
	    heif_context_get_encoder_for_format(context, heif_compression_AV1, &encoder).code != heif_error_Ok)
	{
		if (context != NULL)
		{
			heif_context_free(context);
		}
		return avif_direct(job, DD_UNSUPPORTED, "libheif has no AV1 encoder");
	}

	status = avif_configure(job, encoder);
	if (status == DD_OK)
	{
		status = avif_encode_picture(job, context, encoder, &handle);
	}

	if (status == DD_OK)
	{
		const lf_embedded_metadata* metadata = job->metadata;

		if (metadata->exif.len != 0)
		{
			const dd_view_u8 exif = avif_exif_item(job->arena, metadata->exif, job->turn);
			if (exif.p == NULL || exif.len > (size_t)INT_MAX ||
			    heif_context_add_exif_metadata(context, handle, exif.p, (int)exif.len).code != heif_error_Ok)
			{
				lf_notes_add(job->notes, (dd_string)DD_STR("libheif refused the EXIF, which is left out"));
			}
		}

		if (metadata->xmp.len != 0 &&
		    (metadata->xmp.len > (size_t)INT_MAX ||
		     heif_context_add_XMP_metadata(context, handle, metadata->xmp.p, (int)metadata->xmp.len).code !=
		         heif_error_Ok))
		{
			lf_notes_add(job->notes, (dd_string)DD_STR("libheif refused the XMP, which is left out"));
		}

		if (job->gain_map != NULL)
		{
			added = avif_add_gain_map(context, encoder, handle, job->gain_map, job->image, job->turn, job->notes,
			                          job->arena, &gain);
		}

		memset(&output, 0, sizeof output);
		output.arena = job->arena;
		memset(&writer, 0, sizeof writer);
		writer.writer_api_version = 1;
		writer.write = avif_write_bytes;

		if (heif_context_write(context, &writer, &output).code != heif_error_Ok)
		{
			data->p = NULL;
			data->len = 0;
			lf_notes_add(job->notes, (dd_string)DD_STR("libheif could not write the AVIF"));
		}
		else
		{
			data->p = output.bytes.p;
			data->len = output.bytes.len;

			if (added)
			{
				// libheif's file, with the gain map's tone map item made as libavif writes one.
				dd_error finish_error;
				dd_view_u8 finished = {NULL, 0};
				finish_error.status = DD_OK;
				finish_error.text[0] = '\0';
				if (lf_heif_finish_gain_map(lf_byte_list_view(&output.bytes), gain.tone_map, gain.image, job->arena,
				                            &finished, &finish_error) != DD_OK)
				{
					char text[320];
					(void)snprintf(text, sizeof text, "the AVIF could not be encoded: %s", finish_error.text);
					status = avif_direct(job, DD_MALFORMED, text);
				}
				else
				{
					*data = finished;
				}
			}
		}
	}

	if (handle != NULL)
	{
		heif_image_handle_release(handle);
	}
	if (encoder != NULL)
	{
		heif_encoder_release(encoder);
	}
	heif_context_free(context);
	return status;
}

dd_status lf_encode_avif(const dd_image_view* image, const lf_embedded_metadata* metadata,
                         const lf_avif_options* options_in, const dd_allocator* alloc, dd_arena* scratch,
                         const dd_file_writer* out, const lf_note_sink* note_sink, dd_error* error)
{
	const lf_avif_options defaults = lf_avif_options_default();
	const lf_avif_options* options = options_in != NULL ? options_in : &defaults;
	const bool wide = is_wide(image->format);
	lf_scratch s;
	lf_notes notes;
	dd_error direct;
	avif_job job;
	dd_view_u8 data = {NULL, 0};
	lf_embedded_metadata none;
	dd_status status;

	if (image->format != DD_PIXEL_BGRX8 && image->format != DD_PIXEL_BGRA8 && !wide)
	{
		return lf_fail(error, DD_UNSUPPORTED, "libfiles encodes AVIF from bgrx8, bgra8, rgbx16 or rgba16 pixels only");
	}
	if (!lf_image_view_valid(image) || alloc == NULL || out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "the image has no pixels to encode, or nothing takes them");
	}
	if (metadata == NULL)
	{
		memset(&none, 0, sizeof none);
		metadata = &none;
	}

	lf_scratch_begin(&s, scratch, alloc);
	lf_notes_init(&notes, s.arena, note_sink);
	direct.status = DD_OK;
	direct.text[0] = '\0';

	job.image = image;
	job.metadata = metadata;
	job.options = options;
	job.alpha = image->format == DD_PIXEL_BGRA8 || image->format == DD_PIXEL_RGBA16;
	job.bits = options->bit_depth == 12 ? 12 : 10;
	job.turn = lf_orientation_number(lf_orientation_of(image));
	job.gain_map = options->has_gain_map && !metadata->has_hdr ? &options->gain_map : NULL;
	job.notes = &notes;
	job.arena = s.arena;
	job.direct = &direct;

	if (options->has_gain_map && metadata->has_hdr)
	{
		lf_notes_add(&notes,
		             (dd_string)DD_STR("an HDR picture's signal is written without the gain map given with it"));
	}

	status = avif_write(&job, &data);

	if (s.arena->failed)
	{
		status = lf_arena_status(s.arena);
		lf_scratch_end(&s);
		return lf_fail(error, status, "not enough memory to encode the AVIF");
	}

	if (status != DD_OK || data.len == 0)
	{
		if (direct.status != DD_OK)
		{
			status = lf_fail(error, direct.status, direct.text);
		}
		else
		{
			const dd_string joined = lf_encode_join_notes(s.arena, lf_notes_list(&notes));
			status = dd_fail(error, DD_MALFORMED, joined);
		}
		lf_scratch_end(&s);
		return status;
	}

	status = lf_encode_write(out, data, error);
	lf_scratch_end(&s);
	return status;
}
