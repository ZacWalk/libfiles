// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Camera raw files, through LibRaw and Adobe's DNG SDK: the image a raw file holds - its largest embedded
// preview a decoder can read, or its raw data developed - and what a scan reads of it without developing it: its
// metadata, an inspector's listing and a thumbnail. This file holds the drafts, the layout that packs a scan, and the
// previews and bitmap thumbnails written to the caller's sink and writer. LibRaw's C++ API is reached only through the
// fenced adapter raw_libraw.cpp (raw_internal.h). Built with LIBFILES_RAW; raw_none.c stands in without it.

#include "libfiles/raw.h"

#include "encode_internal.h"
#include "lf_base.h"
#include "photo_internal.h"
#include "pixels_internal.h"
#include "raw_internal.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

_Static_assert(sizeof(lf_raw_scan_result) == 200, "lf_raw_scan_result is 200 bytes: the block's layout depends on it");

/* The orientation the preview of a raw image is shown with: the image's own orientation, for the raw data's own shape,
   applied to the preview's size. */
static dd_orientation calc_orientation(const uint32_t preview_width, const uint32_t preview_height,
                                       const dd_orientation preview_orientation, const libraw_data_t* image_data)
{
	return lf_raw_preview_orientation(preview_width, preview_height, preview_orientation, image_data->sizes.width,
	                                  image_data->sizes.height, lf_raw_orientation_of_flip(image_data->sizes.flip));
}

/* Of a float, 0 unless it is normal; else rounded. */
static int32_t round_float(const float d)
{
	if (!isnormal(d))
	{
		return 0;
	}
	return (int32_t)lround((double)d);
}

static bool is_space(const char c)
{
	return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\v';
}

bool lf_raw_gps_position(const libraw_gps_info_t* gps, lf_gps_position* out)
{
	const double latitude = lf_raw_gps_degrees(gps->latitude);
	const double longitude = lf_raw_gps_degrees(gps->longitude);

	if (!lf_raw_gps_fix(gps->gpsparsed != 0, latitude, longitude))
	{
		return false;
	}

	out->latitude = gps->latref == 'S' ? -latitude : latitude;
	out->longitude = gps->longref == 'W' ? -longitude : longitude;
	return true;
}

/* ---- Text in the arena
   ------------------------------------------------------------------------------------------------ */

/* A character array's text, up to its first zero within cap, without the blanks at either end, in the arena. */
static dd_string text_trimmed(dd_arena* arena, const char* text, const size_t cap)
{
	size_t n = 0;
	size_t start = 0;
	size_t end;

	while (n < cap && text[n] != 0)
	{
		++n;
	}
	end = n;
	while (start < end && is_space(text[start]))
	{
		++start;
	}
	while (end > start && is_space(text[end - 1]))
	{
		--end;
	}
	return dd_arena_string(arena, dd_string_make((const uint8_t*)text + start, end - start));
}

/* ---- Drafts
   ----------------------------------------------------------------------------------------------------------- */

typedef struct raw_scan_draft
{
	bool success;
	bool has_created;
	lf_date created;
	bool has_gps;
	lf_gps_position gps;
	dd_view_u8 xmp;
	dd_view_u8 thumbnail_jpeg;
	dd_string pixel_format;
	dd_string camera_make;
	dd_string camera_model;
	dd_string comment;
	dd_string artist;
	lf_rows_draft listing;
	bool thumbnail_written;
	uint32_t thumbnail_width;
	uint32_t thumbnail_height;
	float exposure_time;
	float f_number;
	float focal_length;
	int32_t iso_speed;
	uint32_t width;
	uint32_t height;
	dd_orientation orientation;
	uint32_t image_width;
	uint32_t image_height;
	dd_orientation image_orientation;
} raw_scan_draft;

static void scan_draft_init(raw_scan_draft* d)
{
	memset(d, 0, sizeof *d);
	d->orientation = DD_ORIENTATION_TOP_LEFT;
	d->image_orientation = DD_ORIENTATION_TOP_LEFT;
}

static void frame_init(lf_frame_info* frame)
{
	memset(frame, 0, sizeof *frame);
	frame->scale_denominator = 1;
	frame->orientation = DD_ORIENTATION_TOP_LEFT;
}

/* ---- Reading what LibRaw parsed
   --------------------------------------------------------------------------------------- */

/* When the picture was taken, as the file's own EXIF states it: DateTimeOriginal, else DateTimeDigitized, each with its
   own fraction and zone - by the rules a photo's EXIF is read by, so a raw file files where its JPEG would. */
static bool read_capture_date(const lf_raw_exif_dates* dates, lf_date* out)
{
	return lf_photo_exif_date(dates->original, dates->original_sub_second, dates->original_offset, out) ||
	       lf_photo_exif_date(dates->digitized, dates->digitized_sub_second, dates->digitized_offset, out);
}

static void read_index(dd_arena* arena, const libraw_data_t* data, const lf_raw_exif_dates* dates, raw_scan_draft* d)
{
	d->width = data->sizes.width;
	d->height = data->sizes.height;
	d->orientation = lf_raw_orientation_of_flip(data->sizes.flip);

	if (data->idata.xmpdata != NULL && data->idata.xmplen > 0)
	{
		d->xmp = dd_string_bytes(
			dd_arena_string(arena, dd_string_make((const uint8_t*)data->idata.xmpdata, data->idata.xmplen)));
	}

	d->has_created = read_capture_date(dates, &d->created);

	if (data->idata.cdesc[0] != '\0')
	{
		d->pixel_format = text_trimmed(arena, data->idata.cdesc, sizeof data->idata.cdesc);
	}
	if (data->idata.make[0] != '\0')
	{
		d->camera_make = text_trimmed(arena, data->idata.make, sizeof data->idata.make);
	}
	if (data->idata.model[0] != '\0')
	{
		d->camera_model = text_trimmed(arena, data->idata.model, sizeof data->idata.model);
	}
	if (data->other.desc[0] != '\0')
	{
		d->comment = text_trimmed(arena, data->other.desc, sizeof data->other.desc);
	}
	if (data->other.artist[0] != '\0')
	{
		d->artist = text_trimmed(arena, data->other.artist, sizeof data->other.artist);
	}

	d->iso_speed = round_float(data->other.iso_speed);
	d->exposure_time = data->other.shutter;
	d->f_number = data->other.aperture;
	d->focal_length = data->other.focal_len;

	if (lf_raw_gps_position(&data->other.parsed_gps, &d->gps))
	{
		d->has_gps = true;
	}
}

/* A bitmap thumbnail - grey, RGB or RGBA - written to the sink as BGRX8, the fourth byte 0 or the alpha, turned as
   calc_orientation says. DD_UNSUPPORTED for any other channel count, no size, or a buffer too short for its size;
   DD_REFUSED when the sink refuses it, DD_TOO_SMALL when what it gives cannot hold it. *frame is the frame asked
   for. */
static dd_status write_bitmap(const libraw_thumbnail_t* thumbnail, const libraw_data_t* image_data,
                              const lf_image_sink* sink, lf_frame_info* frame)
{
	const uint32_t colors = thumbnail->tcolors > 0 ? (uint32_t)thumbnail->tcolors : 0;
	const uint32_t width = thumbnail->twidth;
	const uint32_t height = thumbnail->theight;
	dd_image_slice pixels;
	uint64_t expected_size;
	uint32_t y;
	uint32_t x;

	frame_init(frame);
	if (colors != 1 && colors != 3 && colors != 4)
	{
		return DD_UNSUPPORTED;
	}
	if (width == 0 || height == 0)
	{
		return DD_UNSUPPORTED;
	}

	/* 64-bit, so the product of two file-supplied 16-bit dimensions cannot wrap past the check. */
	expected_size = (uint64_t)height * width * colors;
	if (expected_size > thumbnail->tlength)
	{
		return DD_UNSUPPORTED;
	}

	frame->source_width = width;
	frame->source_height = height;
	frame->width = width;
	frame->height = height;
	frame->format = DD_PIXEL_BGRX8;
	frame->orientation = calc_orientation(width, height, DD_ORIENTATION_TOP_LEFT, image_data);

	/* Its size is known before anything is written, so the sink is asked for memory alone, not to accept it first. */
	pixels = sink->allocate(sink->ctx, frame);
	if (pixels.pixels == NULL)
	{
		return DD_REFUSED;
	}
	if (!lf_image_slice_fits(&pixels, DD_PIXEL_BGRX8, width, height))
	{
		return DD_TOO_SMALL;
	}

	for (y = 0; y < height; ++y)
	{
		const uint8_t* src = (const uint8_t*)thumbnail->thumb + (size_t)y * width * colors;
		uint8_t* dst = pixels.pixels + pixels.stride * (ptrdiff_t)y;

		if (sink->cancelled != NULL && sink->cancelled(sink->ctx))
		{
			return DD_CANCELLED;
		}
		for (x = 0; x < width; ++x)
		{
			if (colors == 1)
			{
				dst[0] = src[0];
				dst[1] = src[0];
				dst[2] = src[0];
				dst[3] = 0;
			}
			else
			{
				dst[0] = src[2];
				dst[1] = src[1];
				dst[2] = src[0];
				dst[3] = colors == 4 ? src[3] : 0;
			}
			src += colors;
			dst += 4;
		}
	}
	return DD_OK;
}

/* The largest thumbnail a decoder reads: a JPEG one's bytes, when the raw image has a size, and a bitmap one written to
   the sink; and the raw image a JPEG one is turned against once decoded. */
static void read_thumbnail(dd_arena* arena, lf_raw_session* session, const lf_image_sink* sink, raw_scan_draft* d)
{
	const libraw_data_t* data;
	const libraw_thumbnail_t* thumbnail;

	if (!lf_raw_session_unpack_thumb(session))
	{
		return;
	}

	data = lf_raw_session_data(session);
	thumbnail = &data->thumbnail;
	d->image_width = data->sizes.width;
	d->image_height = data->sizes.height;
	d->image_orientation = lf_raw_orientation_of_flip(data->sizes.flip);

	if (LIBRAW_THUMBNAIL_JPEG == thumbnail->tformat && thumbnail->tlength > 0 && data->sizes.width > 0 &&
	    data->sizes.height > 0)
	{
		d->thumbnail_jpeg = dd_string_bytes(
			dd_arena_string(arena, dd_string_make((const uint8_t*)thumbnail->thumb, thumbnail->tlength)));
	}
	else if (LIBRAW_THUMBNAIL_BITMAP == thumbnail->tformat && thumbnail->tlength > 0 && sink != NULL)
	{
		lf_frame_info frame;
		if (write_bitmap(thumbnail, data, sink, &frame) == DD_OK)
		{
			d->thumbnail_written = true;
			d->thumbnail_width = frame.width;
			d->thumbnail_height = frame.height;
		}
	}
}

/* ---- Runs
   ------------------------------------------------------------------------------------------------------------- */

typedef struct scan_run
{
	dd_arena* arena;
	raw_scan_draft* draft;
	const lf_image_sink* thumbnail_sink;
	bool inspect;
} scan_run;

typedef struct load_run
{
	dd_arena* arena;
	const lf_image_sink* sink;
	const dd_file_writer* preview;
	bool prefer_preview;
	bool allow_16bit;
	lf_raw_load_outcome* out;
	const char* error; /* static text for a status that needs it */
	dd_error write_error;
} load_run;

static dd_status scan_body(lf_raw_session* session, void* context)
{
	scan_run* run = (scan_run*)context;

	if (lf_raw_session_adjust_sizes(session))
	{
		const libraw_data_t* data = lf_raw_session_data(session);
		const lf_raw_exif_dates dates = lf_raw_session_exif_dates(session);
		read_index(run->arena, data, &dates, run->draft);
		if (run->inspect)
		{
			lf_raw_list(run->arena, data, &run->draft->listing);
		}
		run->draft->success = true;
	}
	if (run->thumbnail_sink != NULL)
	{
		read_thumbnail(run->arena, session, run->thumbnail_sink, run->draft);
	}
	return DD_OK;
}

/* A JPEG preview, written as it is to the preview writer when it scans as an image of some size, as a caller that
   decodes it later would find it; false when it does not. */
static dd_status take_jpeg_preview(load_run* run, const libraw_thumbnail_t* thumbnail, const libraw_data_t* image_data,
                                   bool* taken)
{
	dd_view_file view;
	dd_file_reader reader;
	lf_scan_record scanned;
	dd_orientation stated;
	dd_status status;

	*taken = false;
	if (thumbnail->tlength <= 16)
	{
		return DD_OK;
	}
	view.bytes = dd_view_u8_make((const uint8_t*)thumbnail->thumb, thumbnail->tlength);
	reader = dd_view_file_reader(&view);
	if (lf_scan(&reader, NULL, run->arena, &scanned, NULL) != DD_OK ||
	    scanned.image_format == LF_IMAGE_FORMAT_UNKNOWN || scanned.width == 0 || scanned.height == 0)
	{
		return DD_OK;
	}

	/* Taken by its low byte, as an application that holds an orientation in a byte takes one: only a damaged EXIF states
	   one past 255, and that one is shown upright. */
	stated = dd_orientation_from_u32(lf_scan_has(&scanned, LF_SCAN_HAS_ORIENTATION) ? (scanned.orientation & 0xFFu)
	                                                                                : 1);
	if (stated == DD_ORIENTATION_NONE)
	{
		stated = DD_ORIENTATION_TOP_LEFT;
	}
	status = lf_encode_write(run->preview, view.bytes, &run->write_error);
	if (status != DD_OK)
	{
		return status;
	}
	run->out->jpeg_bytes = view.bytes.len;
	run->out->orientation = calc_orientation(scanned.width, scanned.height, stated, image_data);
	*taken = true;
	return DD_OK;
}

static dd_status load_body(lf_raw_session* session, void* context)
{
	load_run* run = (load_run*)context;
	lf_raw_load_outcome* out = run->out;

	/* The preview is often large enough, and costs a fraction of a development. */
	if (run->prefer_preview && lf_raw_session_unpack_thumb(session))
	{
		const libraw_data_t* data = lf_raw_session_data(session);
		const libraw_thumbnail_t* thumbnail = &data->thumbnail;

		if (thumbnail->tlength > 0 && LIBRAW_THUMBNAIL_JPEG == thumbnail->tformat && run->preview != NULL)
		{
			bool taken = false;
			const dd_status status = take_jpeg_preview(run, thumbnail, data, &taken);
			if (status != DD_OK || taken)
			{
				out->preview = taken;
				return status;
			}
		}
		else if (thumbnail->tlength > 0 && LIBRAW_THUMBNAIL_BITMAP == thumbnail->tformat && run->sink != NULL)
		{
			const dd_status status = write_bitmap(thumbnail, data, run->sink, &out->decoded.frame);
			if (status == DD_OK)
			{
				out->preview = true;
				out->orientation = out->decoded.frame.orientation;
				return DD_OK;
			}
			if (status != DD_UNSUPPORTED)
			{
				return status;
			}
		}
		frame_init(&out->decoded.frame);
	}

	if (run->sink == NULL)
	{
		run->error = "the raw file has no preview to write, and no sink takes its image";
		return DD_UNSUPPORTED;
	}
	{
		lf_raw_develop developed;

		lf_raw_session_develop(session, run->sink, run->allow_16bit, &developed);
		out->decoded.frame = developed.frame;
		out->decoded.frame.exif = dd_view_u8_make(NULL, 0);
		run->error = developed.error;
		if (developed.status == DD_OK)
		{
			out->orientation = developed.frame.orientation;
		}
		return developed.status;
	}
}

/* ---- The packed scan
   -------------------------------------------------------------------------------------------------- */

static void layout_scan(dd_packer* p, const void* draft)
{
	const raw_scan_draft* d = (const raw_scan_draft*)draft;
	lf_raw_scan_result* r = (lf_raw_scan_result*)dd_packer_at(p, dd_pack_space(p, sizeof *r,
	                                                                           _Alignof(lf_raw_scan_result)));
	const dd_ref xmp = dd_pack_bytes(p, d->xmp);
	const dd_ref thumbnail_jpeg = dd_pack_bytes(p, d->thumbnail_jpeg);
	const dd_ref pixel_format = dd_pack_string(p, d->pixel_format);
	const dd_ref camera_make = dd_pack_string(p, d->camera_make);
	const dd_ref camera_model = dd_pack_string(p, d->camera_model);
	const dd_ref comment = dd_pack_string(p, d->comment);
	const dd_ref artist = dd_pack_string(p, d->artist);
	const dd_span listing = lf_pack_structure_rows(p, &d->listing);

	if (r == NULL)
	{
		return;
	}

	r->gps = d->gps;
	r->created = d->created;
	r->xmp = xmp;
	r->thumbnail_jpeg = thumbnail_jpeg;
	r->pixel_format = pixel_format;
	r->camera_make = camera_make;
	r->camera_model = camera_model;
	r->comment = comment;
	r->artist = artist;
	r->listing = listing;
	r->exposure_time = d->exposure_time;
	r->f_number = d->f_number;
	r->focal_length = d->focal_length;
	r->width = d->width;
	r->height = d->height;
	r->orientation = (uint32_t)d->orientation;
	r->success = d->success ? 1u : 0u;
	r->has_created = d->has_created ? 1u : 0u;
	r->has_gps = d->has_gps ? 1u : 0u;
	r->iso_speed = d->iso_speed;
	r->image_width = d->image_width;
	r->image_height = d->image_height;
	r->image_orientation = (uint32_t)d->image_orientation;
	r->thumbnail_written = d->thumbnail_written ? 1u : 0u;
	r->thumbnail_width = d->thumbnail_width;
	r->thumbnail_height = d->thumbnail_height;
}

/* ---- The public calls
   ------------------------------------------------------------------------------------------------- */

static const char* load_failure_text(dd_status status)
{
	if (status == DD_REFUSED)
	{
		return "the sink refused the image";
	}
	if (status == DD_CANCELLED)
	{
		return "the decode was cancelled";
	}
	if (status == DD_TOO_SMALL)
	{
		return "the sink's memory cannot hold the image";
	}
	if (status == DD_NO_MEMORY || status == DD_LIMIT)
	{
		return "out of memory";
	}
	if (status == DD_IO)
	{
		return "the file could not be read";
	}
	return "LibRaw could not develop the raw data";
}

dd_status lf_load_raw(const dd_file_reader* file, dd_string name, bool prefer_preview, bool allow_16bit,
                      const dd_allocator* alloc, dd_arena* scratch, const lf_image_sink* sink,
                      const dd_file_writer* preview, lf_raw_load_outcome* out, dd_error* error)
{
	lf_scratch s;
	load_run run;
	lf_raw_run found;
	dd_status status;

	memset(out, 0, sizeof *out);
	frame_init(&out->decoded.frame);
	out->orientation = DD_ORIENTATION_TOP_LEFT;
	if (file == NULL || (sink == NULL && preview == NULL))
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a file, and a sink or a preview writer, are required");
	}

	lf_scratch_begin(&s, scratch, alloc);
	memset(&run, 0, sizeof run);
	run.arena = s.arena;
	run.sink = sink;
	run.preview = preview;
	run.prefer_preview = prefer_preview || sink == NULL;
	run.allow_16bit = allow_16bit;
	run.out = out;
	memset(&found, 0, sizeof found);

	status = lf_raw_run_load(file, name, s.arena, load_body, &run, &found);
	if (found.read_failed)
	{
		/* A file that failed a read while LibRaw had it open leaves nothing of what LibRaw made of it, whatever LibRaw
		   then made of the bytes it was not given. */
		status = lf_fail(error, DD_IO, "the file could not be read");
	}
	else if (status == DD_OK && !found.opened)
	{
		status = lf_fail(error, DD_UNSUPPORTED, "LibRaw could not open the file");
	}
	else if (status != DD_OK && run.write_error.status != DD_OK)
	{
		if (error != NULL)
		{
			*error = run.write_error;
		}
	}
	else if (status != DD_OK)
	{
		(void)lf_fail(error, status, run.error != NULL ? run.error : load_failure_text(status));
	}
	lf_scratch_end(&s);
	return status;
}

dd_status lf_scan_raw(const dd_file_reader* file, dd_string name, lf_scan_intent intent, const dd_allocator* alloc,
                      dd_arena* scratch, const lf_image_sink* thumbnail_sink, dd_pack* pack,
                      const lf_raw_scan_result** out, dd_error* error)
{
	lf_scratch s;
	raw_scan_draft draft;
	scan_run run;
	lf_raw_run found;
	const dd_block* block = NULL;
	dd_status status;

	if (file == NULL || pack == NULL || out == NULL)
	{
		return lf_fail(error, DD_INVALID_ARGUMENT, "a file, a pack and an out are required");
	}
	lf_scratch_begin(&s, scratch, alloc);
	scan_draft_init(&draft);
	run.arena = s.arena;
	run.draft = &draft;
	run.thumbnail_sink = thumbnail_sink;
	run.inspect = intent == LF_SCAN_INTENT_INSPECT;
	memset(&found, 0, sizeof found);

	status = lf_raw_run_scan(file, name, s.arena, scan_body, &run, &found);

	/* A file that failed a read, while LibRaw had it open, leaves nothing of what LibRaw made of it. */
	if (status == DD_OK && found.read_failed)
	{
		scan_draft_init(&draft);
	}
	if (status == DD_OK && s.arena->failed)
	{
		status = lf_arena_status(s.arena);
	}

	if (status == DD_OK)
	{
		status = dd_pack_make(layout_scan, &draft, LF_RAW_SCAN_RESULT_MAGIC, LF_RAW_SCAN_RESULT_VERSION, pack, &block);
		if (status == DD_OK)
		{
			*out = (const lf_raw_scan_result*)block;
		}
		else
		{
			(void)lf_fail(error, status, status == DD_TOO_SMALL ? "the buffer cannot hold the scan" : "out of memory");
		}
	}
	else
	{
		(void)lf_fail(error, status, "out of memory");
	}
	lf_scratch_end(&s);
	return status;
}
