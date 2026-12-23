// This file is part of libfiles.
// Copyright 1998-2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Native TIFF pages, palettes, strips, tiles and metadata through libtiff.

#include "document_internal.h"

#include "legacy.h"
#include "tiff_internal.h"
#include "write_internal.h"

#include "libfiles/exif.h"
#include "libfiles/icc.h"
#include "libfiles/scan.h"

#include <tiffio.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The most memory a size libtiff asks for may come to: half of what a size_t holds, more than an int can. */
static const uint64_t TIFF_SIZE_LIMIT = (uint64_t)(SIZE_MAX >> 1);

// What libtiff's read callbacks read through: the decode, and the next byte to read.
typedef struct tiff_input
{
	lf_document_decode* d;
	uint64_t position;
} tiff_input;

// libtiff's read: a read past what the file holds, or a stream that fails, is libtiff's short read, not the decode's
// failure. The file's failure is cleared, as the GIF reader does, so the pages read before it are kept.
static tmsize_t tiff_read(thandle_t handle, void* bytes, tmsize_t requested)
{
	tiff_input* source = (tiff_input*)handle;
	const uint64_t available = source->d->input->size - source->position;
	size_t count;

	if (requested <= 0)
	{
		return 0;
	}
	count = (uint64_t)requested < available ? (size_t)requested : (size_t)available;
	lf_file_read(source->d->input, source->position, lf_slice_u8_make((uint8_t*)bytes, count));
	if (!lf_file_ok(source->d->input))
	{
		if (source->d->input->failed == DD_LIMIT || source->d->input->failed == DD_NO_MEMORY)
		{
			source->d->result->resource_limit = true;
		}
		source->d->input->failed = DD_OK;
		return 0;
	}
	source->position += count;
	return (tmsize_t)count;
}

static tmsize_t tiff_write_stub(thandle_t handle, void* bytes, tmsize_t requested)
{
	(void)handle;
	(void)bytes;
	(void)requested;
	return 0;
}

static toff_t tiff_seek(thandle_t handle, toff_t offset, int whence)
{
	tiff_input* source = (tiff_input*)handle;
	const uint64_t size = source->d->input->size;
	const uint64_t base = whence == SEEK_CUR ? source->position : whence == SEEK_END ? size : 0;
	uint64_t position = 0;

	if (whence != SEEK_SET && offset > (uint64_t)INT64_MAX)
	{
		const uint64_t backwards = ~offset + 1;
		if (backwards > base)
		{
			return (toff_t)-1;
		}
		position = base - backwards;
	}
	else
	{
		if (offset > size - base)
		{
			return (toff_t)-1;
		}
		position = base + offset;
	}
	source->position = position;
	return position;
}

static int tiff_close_stub(thandle_t handle)
{
	(void)handle;
	return 0;
}

static toff_t tiff_size(thandle_t handle)
{
	return (toff_t)((tiff_input*)handle)->d->input->size;
}

static int tiff_map_stub(thandle_t handle, void** base, toff_t* size)
{
	(void)handle;
	(void)base;
	(void)size;
	return 0;
}

static void tiff_unmap_stub(thandle_t handle, void* base, toff_t size)
{
	(void)handle;
	(void)base;
	(void)size;
}

static int tiff_message(TIFF* tif, void* user, const char* module, const char* format, va_list args)
{
	lf_document_decode* d = (lf_document_decode*)user;
	char text[512];
	char message[1024];

	(void)tif;
	memset(text, 0, sizeof text);
	vsnprintf(text, sizeof text, format, args);
	snprintf(message, sizeof message, "%s: %s", module != NULL ? module : "TIFF", text);
	lf_document_warn(d, dd_string_cstr(message));
	return 1;
}

// A resolution, in pixels per metre, truncated to a signed 32-bit value; one outside that range is 0x80000000, what
// an x64 conversion gives it, with a warning.
static uint32_t tiff_density(lf_document_decode* d, float value, uint16_t unit)
{
	const double result = unit == RESUNIT_INCH ? ((double)value * 3937.0) / 100.0 : (double)value * 100.0;

	if (!isfinite(result) || result < INT32_MIN || result >= (double)INT32_MAX + 1)
	{
		lf_document_warn(d, dd_string_cstr("an unrepresentable TIFF resolution retained its legacy value"));
		return 0x80000000u;
	}
	return (uint32_t)(int32_t)result;
}

// The buffer a page reads into, reused from one page to the next: grown to need bytes when it holds fewer, and zeroed
// when zero is set.
static dd_status tiff_buffer(dd_arena* arena, dd_slice_u8* buffer, size_t need)
{
	if (buffer->len < need)
	{
		*buffer = dd_arena_bytes(arena, need);
		if (buffer->p == NULL && need != 0)
		{
			return DD_LIMIT;
		}
	}
	return DD_OK;
}

static bool tiff_next_page(lf_document_decode* d, TIFF* file)
{
	if (TIFFLastDirectory(file) != 0)
	{
		return false;
	}
	if (TIFFReadDirectory(file) != 0)
	{
		return true;
	}
	lf_document_warn(d, dd_string_cstr("a later TIFF page could not be read; complete pages before it were kept"));
	return false;
}

/* Entry i of a grey palette of entries: opaque, from black to white, or from white to black where zero is white. */
static uint32_t tiff_grey(size_t i, size_t entries, bool zero_is_white)
{
	const uint32_t level = entries > 1 ? (uint32_t)(i * 255 / (entries - 1)) : 0;

	return 0xff000000u | (zero_is_white ? 255u - level : level) * 0x010101u;
}

/* A channel premultiplied by alpha, made straight: as it is at 255. */
static uint32_t tiff_unpremultiply(uint32_t channel, uint32_t alpha)
{
	const uint32_t value = alpha == 0 ? 0u : (channel * 255u + alpha / 2) / alpha;

	return value < 255u ? value : 255u;
}

/* libtiff unpacks compression and normalizes whole-byte samples to host order. Other depths
   stay packed most significant bit first, with padding at the end of each scanline. */
static uint32_t tiff_sample(const uint8_t* p, uint64_t index, uint16_t bits)
{
	if (bits == 16 || bits == 24 || bits == 32)
	{
		uint32_t value = 0;
		memcpy(&value, p + index * (bits / 8), bits / 8);
		return value;
	}
	const uint64_t start = index * bits;
	uint32_t value = 0;
	for (uint16_t i = 0; i < bits; ++i)
	{
		const uint32_t byte = p[(start + i) / 8];
		value = (value << 1) | ((byte >> (7 - (start + i) % 8)) & 1u);
	}
	return value;
}

static double tiff_double(const uint8_t* p, uint64_t index)
{
	double value;
	memcpy(&value, p + index * sizeof value, sizeof value);
	return value;
}

static dd_status tiff_sample_rows(lf_document_decode* d, TIFF* file, uint32_t width, uint32_t height, uint16_t bits,
                                  uint16_t samples, uint16_t photo, bool separate, dd_slice_u8* strip, dd_slice_u8* row)
{
	const uint64_t planes = separate ? samples : 1;
	const uint64_t line = ((uint64_t)width * bits * (separate ? 1 : samples) + 7) / 8;
	const uint64_t stride = (uint64_t)width * 4;
	const uint64_t maximum = bits == 64 ? 0 : (UINT64_C(1) << bits) - 1;
	double scale = 255.0;
	uint16_t* map[3] = {NULL, NULL, NULL};
	uint32_t rows = 0;
	TIFFGetFieldDefaulted(file, TIFFTAG_ROWSPERSTRIP, &rows);
	if (rows > height)
	{
		rows = height;
	}
	if (rows == 0 || TIFFScanlineSize64(file) != line || line > TIFF_SIZE_LIMIT / rows / planes ||
	    (photo == PHOTOMETRIC_PALETTE &&
	     (!TIFFGetField(file, TIFFTAG_COLORMAP, &map[0], &map[1], &map[2]) || !map[0] || !map[1] || !map[2])))
	{
		return lf_document_fail(d, DD_MALFORMED, "invalid TIFF sample strip layout");
	}
	const uint64_t plane_bytes = line * rows;
	dd_status status = lf_document_working_bytes(d, plane_bytes * planes + stride);
	if (status != DD_OK)
	{
		return status;
	}
	if (tiff_buffer(d->scratch, strip, (size_t)(plane_bytes * planes)) != DD_OK ||
	    tiff_buffer(d->scratch, row, (size_t)stride) != DD_OK)
	{
		return DD_LIMIT;
	}
	for (uint32_t first = 0; first < height;)
	{
		const uint32_t count = rows < height - first ? rows : height - first;
		const tmsize_t bytes = (tmsize_t)(line * count);
		for (uint16_t c = 0; c < planes; ++c)
		{
			const uint32_t number = TIFFComputeStrip(file, first, c);
			if (TIFFReadEncodedStrip(file, number, strip->p + plane_bytes * c, bytes) != bytes)
			{
				return lf_document_fail(d, DD_TRUNCATED, "incomplete TIFF sample strip");
			}
			/* Some scientific RGB rasters store byte levels as doubles rather than normalized colour.
			   Choose a single scale for the page, never a different one per strip or channel. */
			if (bits == 64 && first == 0)
			{
				for (uint64_t i = 0; i < (uint64_t)bytes / sizeof(double); ++i)
				{
					const double value = tiff_double(strip->p + plane_bytes * c, i);
					if (isfinite(value) && value > 1.0)
					{
						scale = 1.0;
						break;
					}
				}
			}
		}
		for (uint32_t y = 0; y < count; ++y)
		{
			const uint8_t* source = strip->p + line * y;
			for (uint32_t x = 0; x < width; ++x)
			{
				uint8_t* pixel = row->p + (size_t)x * 4;
				for (uint16_t c = 0; c < samples; ++c)
				{
					const uint8_t* plane = separate ? source + c * plane_bytes : source;
					const uint64_t index = separate ? x : (uint64_t)x * samples + c;
					if (bits == 64)
					{
						const double level = tiff_double(plane, index) * scale;
						pixel[2 - c] = !(level > 0.0) ? 0 : level >= 255.0 ? 255 : (uint8_t)(level + 0.5);
						continue;
					}
					const uint32_t value = tiff_sample(plane, index, bits);
					if (photo == PHOTOMETRIC_PALETTE)
					{
						for (uint32_t k = 0; k < 3; ++k)
						{
							pixel[2 - k] = (uint8_t)(map[k][value] >> 8);
						}
					}
					else
					{
						const uint8_t level = (uint8_t)((value * UINT64_C(255) + maximum / 2) / maximum);
						if (samples == 1)
						{
							memset(pixel, photo == PHOTOMETRIC_MINISWHITE ? 255 - level : level, 3);
						}
						else
						{
							pixel[2 - c] = level;
						}
					}
				}
				pixel[3] = 255;
			}
			status = lf_document_row(d, first + y, lf_view_u8_make(row->p, (size_t)stride));
			if (status != DD_OK)
			{
				return status;
			}
			lf_document_progress(d, first + y + 1, height);
		}
		first += count;
	}
	return DD_OK;
}

static dd_status tiff_decode(lf_document_decode* d, TIFF* file)
{
	lf_document_info* info = &d->result->info;
	dd_slice_u8 tile_buffer = {NULL, 0};
	dd_slice_u8 strip = {NULL, 0};
	dd_slice_u8 row = {NULL, 0};
	dd_slice_u32 raster = {NULL, 0};
	dd_status status;

	for (;;)
	{
		uint32_t width = 0;
		uint32_t height = 0;
		uint16_t compression = 0;
		uint16_t bits = 0;
		uint16_t samples = 0;
		uint16_t photometric = 0;
		uint16_t planar = 0;
		uint16_t orientation = 0;
		uint16_t extras = 0;
		uint16_t* extra_types = NULL;
		bool grey;
		bool grey_extra;
		bool has_alpha;
		bool rgba;
		uint32_t length = 0;
		void* data = NULL;
		bool complete_exif = false;
		uint64_t metadata_directory = 0;
		char* date_time = NULL;
		lf_document_frame frame;
		uint32_t palette[256];
		size_t entries;
		float x = 0;
		float y = 0;
		uint16_t unit = RESUNIT_NONE;
		size_t stride;
		size_t i;

		status = lf_document_check_cancel(d);
		if (status != DD_OK)
		{
			return status;
		}
		TIFFGetField(file, TIFFTAG_IMAGEWIDTH, &width);
		TIFFGetField(file, TIFFTAG_IMAGELENGTH, &height);
		TIFFGetFieldDefaulted(file, TIFFTAG_COMPRESSION, &compression);
		TIFFGetFieldDefaulted(file, TIFFTAG_BITSPERSAMPLE, &bits);
		TIFFGetFieldDefaulted(file, TIFFTAG_SAMPLESPERPIXEL, &samples);
		TIFFGetFieldDefaulted(file, TIFFTAG_PHOTOMETRIC, &photometric);
		if (width == 0 || height == 0 || width > INT32_MAX || height > INT32_MAX || bits == 0 || samples == 0)
		{
			if (info->frames == 0)
			{
				return lf_document_fail(d, DD_MALFORMED, "invalid TIFF dimensions or sample layout");
			}
			lf_document_warn(d, dd_string_cstr("a later TIFF page has an invalid layout; complete pages were kept"));
			break;
		}
		if (info->frames == 0)
		{
			info->bits_per_pixel = (uint32_t)bits * samples;
			info->encoding = compression;
			info->color_model = photometric;
		}
		TIFFGetFieldDefaulted(file, TIFFTAG_PLANARCONFIG, &planar);
		TIFFGetFieldDefaulted(file, TIFFTAG_ORIENTATION, &orientation);
		TIFFGetField(file, TIFFTAG_EXTRASAMPLES, &extras, &extra_types);
		grey = photometric == PHOTOMETRIC_MINISWHITE || photometric == PHOTOMETRIC_MINISBLACK;
		has_alpha = extras != 0 && extra_types != NULL &&
		            (extra_types[0] == EXTRASAMPLE_ASSOCALPHA || extra_types[0] == EXTRASAMPLE_UNASSALPHA);
		uint16_t sample_format = 0;
		TIFFGetFieldDefaulted(file, TIFFTAG_SAMPLEFORMAT, &sample_format);
		const bool integer_rows = sample_format == SAMPLEFORMAT_UINT && bits <= 32 &&
		                          ((grey && samples == 1 && bits != 1 && bits != 2 && bits != 4 && bits != 8 &&
		                            bits != 16) ||
		                           (photometric == PHOTOMETRIC_RGB && samples == 3 && bits != 8 && bits != 16) ||
		                           (photometric == PHOTOMETRIC_PALETTE && samples == 1 && bits == 16));
		const bool double_rgb = sample_format == SAMPLEFORMAT_IEEEFP && bits == 64 && photometric == PHOTOMETRIC_RGB &&
		                        samples == 3;
		const bool sample_rows = !TIFFIsTiled(file) && orientation == ORIENTATION_TOPLEFT && extras == 0 &&
		                         (integer_rows || double_rgb);
		rgba = sample_rows || TIFFIsTiled(file) != 0 || bits > 8 || planar == PLANARCONFIG_SEPARATE ||
		       photometric == PHOTOMETRIC_LOGL || photometric == PHOTOMETRIC_LOGLUV ||
		       orientation != ORIENTATION_TOPLEFT || photometric == PHOTOMETRIC_SEPARATED ||
		       photometric == PHOTOMETRIC_YCBCR ||
		       (extras != 0 && extra_types != NULL && extra_types[0] == EXTRASAMPLE_ASSOCALPHA);
		/* A grey strip with a sample beside its level is read through libtiff's raster too. */
		grey_extra = !rgba && grey && samples > 1;
		rgba = rgba || grey_extra;

		if (TIFFGetField(file, TIFFTAG_PHOTOSHOP, &length, &data) != 0 && data != NULL && length != 0)
		{
			const lf_photoshop_blocks* blocks = NULL;
			dd_error error;
			dd_view_u8 resources = lf_view_u8_make((const uint8_t*)data, length);
			dd_pack pack = dd_pack_into(dd_slice_u8_make(NULL, 0));

			status = lf_document_working_bytes(d, length);
			if (status != DD_OK)
			{
				return status;
			}
			/* Packed into the scratch arena, given back with it: measured, then made. */
			status = lf_parse_photoshop_resources(resources, false, d->scratch, &pack, &blocks, &error);
			if (status == DD_TOO_SMALL)
			{
				uint8_t* buffer = (uint8_t*)dd_arena_alloc(d->scratch, pack.needed, 8);
				if (buffer == NULL)
				{
					return lf_document_out_of_memory(d);
				}
				pack = dd_pack_into(dd_slice_u8_make(buffer, pack.needed));
				status = lf_parse_photoshop_resources(resources, false, d->scratch, &pack, &blocks, &error);
			}
			if (status != DD_OK)
			{
				return DD_LIMIT;
			}
			if (dd_block_bytes(&blocks->block, blocks->iptc).len != 0 && d->output->metadata != NULL)
			{
				d->output->metadata(d->output->ctx, LF_DOCUMENT_METADATA_IPTC,
				                    dd_block_bytes(&blocks->block, blocks->iptc));
			}
			if (dd_block_bytes(&blocks->block, blocks->photoshop).len != 0 && d->output->metadata != NULL)
			{
				d->output->metadata(d->output->ctx, LF_DOCUMENT_METADATA_PHOTOSHOP,
				                    dd_block_bytes(&blocks->block, blocks->photoshop));
			}
		}
		if (TIFFGetField(file, TIFFTAG_XMLPACKET, &length, &data) != 0 && data != NULL && length != 0)
		{
			status = lf_document_working_bytes(d, length);
			if (status != DD_OK)
			{
				return status;
			}
			if (d->output->metadata != NULL)
			{
				d->output->metadata(d->output->ctx, LF_DOCUMENT_METADATA_XMP,
				                    lf_view_u8_make((const uint8_t*)data, length));
			}
		}

		if (info->frames == 0 && (TIFFGetField(file, TIFFTAG_EXIFIFD, &metadata_directory) != 0 ||
		                          TIFFGetField(file, TIFFTAG_GPSIFD, &metadata_directory) != 0 ||
		                          TIFFGetField(file, TIFFTAG_DATETIME, &date_time) != 0))
		{
			dd_view_u8 exif = lf_tiff_editor_empty_stream(d->scratch);
			lf_file header;
			lf_tiff_editor metadata;
			lf_replacement_list changes;
			dd_view_u8 applied;

			if (exif.p == NULL)
			{
				return DD_LIMIT;
			}
			lf_file_init_memory(&header, exif);
			if (!lf_tiff_editor_open(&metadata, &header, d->scratch))
			{
				return lf_document_fail(d, DD_MALFORMED, "could not initialize TIFF metadata");
			}
			if (lf_tiff_editor_import_metadata(&metadata, d->input, true))
			{
				changes = lf_tiff_editor_changes(&metadata, exif.len, d->scratch);
				if (metadata.refusal == NULL)
				{
					applied = lf_apply_changes(exif, changes, d->scratch);
					if (d->scratch->failed)
					{
						return DD_LIMIT;
					}
					exif = applied;
					status = lf_document_working_bytes(d, exif.len);
					if (status != DD_OK)
					{
						return status;
					}
					if (d->output->metadata != NULL)
					{
						d->output->metadata(d->output->ctx, LF_DOCUMENT_METADATA_EXIF, exif);
					}
					complete_exif = true;
				}
			}
			if (!complete_exif && metadata.refusal != NULL)
			{
				/* The warning gives the reason the parser gave for the EXIF block it could not keep. */
				char text[256];
				dd_string warning;

				snprintf(text, sizeof text, "TIFF metadata could not be preserved: %s", metadata.refusal);
				warning = dd_arena_string(d->scratch, dd_string_cstr(text));
				if (warning.p == NULL)
				{
					return DD_LIMIT;
				}
				lf_document_warn(d, warning);
			}
			else if (!complete_exif && d->scratch->failed)
			{
				return DD_LIMIT;
			}
		}
		if (!complete_exif)
		{
			lf_exif_fields fields;
			const char* text = NULL;
			memset(&fields, 0, sizeof fields);
			if (TIFFGetField(file, TIFFTAG_MAKE, &text) != 0 && text != NULL)
			{
				fields.camera_make = dd_string_cstr(text);
			}
			if (TIFFGetField(file, TIFFTAG_MODEL, &text) != 0 && text != NULL)
			{
				fields.camera_model = dd_string_cstr(text);
			}
			if (TIFFGetField(file, TIFFTAG_IMAGEDESCRIPTION, &text) != 0 && text != NULL)
			{
				fields.description = dd_string_cstr(text);
			}
			if (TIFFGetField(file, TIFFTAG_ARTIST, &text) != 0 && text != NULL)
			{
				fields.artist = dd_string_cstr(text);
			}
			if (TIFFGetField(file, TIFFTAG_COPYRIGHT, &text) != 0 && text != NULL)
			{
				fields.copyright = dd_string_cstr(text);
			}
			if (fields.camera_make.len != 0 || fields.camera_model.len != 0 || fields.description.len != 0 ||
			    fields.artist.len != 0 || fields.copyright.len != 0 || (orientation > 1 && orientation <= 8))
			{
				dd_error error;
				size_t made = 0;
				dd_slice_u8 block;
				if (orientation >= 1 && orientation <= 8)
				{
					fields.has_orientation = true;
					fields.orientation = orientation;
				}
				/* Bounded: sized by a first call with nothing to write into, then made in scratch. */
				status = lf_make_exif(&fields, d->scratch, dd_slice_u8_make(NULL, 0), &made, &error);
				if (status != DD_OK && status != DD_TOO_SMALL)
				{
					return status;
				}
				block = dd_arena_bytes(d->scratch, made);
				if (block.p == NULL && made != 0)
				{
					return lf_document_out_of_memory(d);
				}
				status = lf_make_exif(&fields, d->scratch, block, &made, &error);
				if (status != DD_OK)
				{
					return status;
				}
				if (d->output->metadata != NULL)
				{
					d->output->metadata(d->output->ctx, LF_DOCUMENT_METADATA_EXIF, lf_view_u8_make(block.p, made));
				}
			}
		}
		if (d->output->metadata_complete != NULL)
		{
			d->output->metadata_complete(d->output->ctx);
		}
		if (TIFFGetField(file, TIFFTAG_ICCPROFILE, &length, &data) != 0)
		{
			bool rgb;
			dd_view_u8 profile;

			if (data == NULL || length == 0)
			{
				return lf_document_fail(d, DD_MALFORMED, "invalid TIFF colour profile");
			}
			status = lf_document_working_bytes(d, length);
			if (status != DD_OK)
			{
				return status;
			}
			profile = lf_view_u8_make((const uint8_t*)data, length);
			rgb = lf_icc_declares_rgb(profile);
			if (d->output->metadata != NULL)
			{
				d->output->metadata(d->output->ctx, rgb ? LF_DOCUMENT_METADATA_ICC : LF_DOCUMENT_METADATA_SOURCE_ICC,
				                    profile);
			}
			if (!rgb)
			{
				lf_document_warn(
					d,
					dd_string_cstr(
						"The source TIFF colour profile is retained as opaque metadata, not attached to RGB pixels."));
			}
		}

		memset(&frame, 0, sizeof frame);
		frame.sequential = true;
		frame.width = width;
		frame.height = height;
		/* Grey in strips is one sample of up to 8 bits, indexed through a grey ramp below 8 and GRAY8 at 8: an alpha it
		   declares has no sample of its own. Legacy storage keeps a grey strip's alpha sample in BGRX's ignored byte, as
		   it keeps a colour strip's. */
		if (grey_extra && d->options->legacy_tiff_storage)
		{
			frame.storage = LF_DOCUMENT_STORAGE_BGRX32;
		}
		else if (rgba || (has_alpha && !grey && !d->options->legacy_tiff_storage))
		{
			frame.storage = LF_DOCUMENT_STORAGE_BGRA32;
		}
		else if (grey && bits == 8)
		{
			frame.storage = LF_DOCUMENT_STORAGE_GRAY8;
		}
		else
		{
			frame.storage = lf_storage_from_bits((uint32_t)samples * bits);
		}
		memset(palette, 0, sizeof palette);
		entries = lf_palette_entries(frame.storage);
		for (i = 0; i < entries; ++i)
		{
			palette[i] = tiff_grey(i, entries, photometric == PHOTOMETRIC_MINISWHITE);
		}
		if (!rgba)
		{
			const bool rgb = photometric == PHOTOMETRIC_RGB && bits == 8 && (samples == 3 || samples == 4);
			const bool indexed = photometric == PHOTOMETRIC_PALETTE && samples == 1 &&
			                     (bits == 1 || bits == 2 || bits == 4 || bits == 8);
			const bool lab = (photometric == PHOTOMETRIC_CIELAB || photometric == PHOTOMETRIC_ICCLAB ||
			                  photometric == PHOTOMETRIC_ITULAB) &&
			                 bits == 8 && samples == 3;
			const bool levels = grey && samples == 1 && (bits == 1 || bits == 2 || bits == 4 || bits == 8);
			if (!rgb && !indexed && !lab && !levels)
			{
				return lf_document_fail(d, DD_MALFORMED, "unsupported TIFF sample layout");
			}
		}
		if (!rgba && photometric == PHOTOMETRIC_PALETTE)
		{
			uint16_t* red = NULL;
			uint16_t* green = NULL;
			uint16_t* blue = NULL;
			if (TIFFGetField(file, TIFFTAG_COLORMAP, &red, &green, &blue) != 0 && red != NULL && green != NULL &&
			    blue != NULL)
			{
				const uint32_t colors = 1u << bits;
				bool wide = false;
				uint32_t c;
				for (c = 0; c < colors; ++c)
				{
					wide = wide || red[c] >= 256 || green[c] >= 256 || blue[c] >= 256;
				}
				for (i = 0; i < entries; ++i)
				{
					const uint32_t r = wide ? (uint32_t)red[i] * 255 / 65535 : red[i];
					const uint32_t g = wide ? (uint32_t)green[i] * 255 / 65535 : green[i];
					const uint32_t b = wide ? (uint32_t)blue[i] * 255 / 65535 : blue[i];
					palette[i] = 0xff000000u | (r << 16) | (g << 8) | b;
				}
			}
		}
		frame.palette.p = palette;
		frame.palette.len = entries;
		info->width = width;
		info->height = height;
		info->storage = frame.storage;
		info->has_resolution = 0;
		TIFFGetField(file, TIFFTAG_RESOLUTIONUNIT, &unit);
		if (TIFFGetField(file, TIFFTAG_XRESOLUTION, &x) != 0 && TIFFGetField(file, TIFFTAG_YRESOLUTION, &y) != 0 &&
		    (unit == RESUNIT_INCH || unit == RESUNIT_CENTIMETER))
		{
			info->has_resolution = 1;
			info->pixels_per_meter_x = tiff_density(d, x, unit);
			info->pixels_per_meter_y = tiff_density(d, y, unit);
		}

		if (!d->options->pixels)
		{
			++info->frames;
			if (!tiff_next_page(d, file))
			{
				break;
			}
			continue;
		}
		status = lf_document_begin(d, &frame);
		if (status != DD_OK)
		{
			return status;
		}
		stride = lf_document_row_bytes(width, frame.storage);
		if (sample_rows)
		{
			status = tiff_sample_rows(d, file, width, height, bits, samples, photometric,
			                          planar == PLANARCONFIG_SEPARATE, &strip, &row);
			if (status != DD_OK)
			{
				return status;
			}
		}
		else if (rgba)
		{
			/* libtiff's raster is premultiplied, but for contiguous grey with unassociated alpha, which it gives as the
			   file holds it: straight. */
			const bool straight = grey && planar != PLANARCONFIG_SEPARATE && extras != 0 && extra_types != NULL &&
			                      extra_types[0] == EXTRASAMPLE_UNASSALPHA;
			uint32_t line;
			const uint64_t pixels = (uint64_t)width * height;
			uint64_t tile_bytes = 0;
			bool exact_tiles;
			bool complete;

			status = lf_document_working_bytes(d, (uint64_t)width * height * 4);
			if (status != DD_OK)
			{
				return status;
			}
			raster.p = (uint32_t*)dd_arena_array(d->scratch, (size_t)pixels, sizeof(uint32_t), _Alignof(uint32_t));
			raster.len = (size_t)pixels;
			if (raster.p == NULL)
			{
				return DD_LIMIT;
			}
			exact_tiles = TIFFIsTiled(file) != 0 && compression == COMPRESSION_NONE;
			if (exact_tiles)
			{
				tile_bytes = (uint64_t)TIFFTileSize(file);
				if ((tmsize_t)tile_bytes <= 0)
				{
					return lf_document_fail(d, DD_MALFORMED, "invalid TIFF tile size");
				}
				status = lf_document_working_bytes(d, tile_bytes);
				if (status != DD_OK)
				{
					return status;
				}
				tile_buffer = dd_arena_bytes(d->scratch, (size_t)tile_bytes);
				if (tile_buffer.p == NULL)
				{
					return DD_LIMIT;
				}
				if (TIFFReadBufferSetup(file, tile_buffer.p, (tmsize_t)tile_bytes) == 0)
				{
					return DD_LIMIT;
				}
			}
			complete = TIFFReadRGBAImageOriented(file, width, height, raster.p, ORIENTATION_TOPLEFT, 1) != 0;
			if (exact_tiles && TIFFReadBufferSetup(file, NULL, (tmsize_t)tile_bytes) == 0)
			{
				return DD_LIMIT;
			}
			if (!complete)
			{
				return lf_document_fail(d, DD_MALFORMED, "the TIFF raster could not be decoded");
			}
			for (line = 0; line < height; ++line)
			{
				uint32_t* pixels_row = raster.p + (size_t)line * width;
				uint32_t column;
				for (column = 0; column < width; ++column)
				{
					const uint32_t value = pixels_row[column];
					const uint32_t alpha = TIFFGetA(value);
					const uint32_t by = straight ? 255u : alpha;
					pixels_row[column] = (alpha << 24) | (tiff_unpremultiply(TIFFGetR(value), by) << 16) |
					                     (tiff_unpremultiply(TIFFGetG(value), by) << 8) |
					                     tiff_unpremultiply(TIFFGetB(value), by);
				}
				status = lf_document_row(d, line, lf_view_u8_make((const uint8_t*)pixels_row, stride));
				if (status != DD_OK)
				{
					return status;
				}
				lf_document_progress(d, line + 1, height);
			}
		}
		else
		{
			uint32_t rows_per_strip = 0;
			const tmsize_t strip_size = TIFFStripSize(file);
			const tmsize_t scanline = TIFFScanlineSize(file);
			uint32_t rows;
			uint64_t read_bytes;
			uint64_t row_bytes;
			uint32_t first;

			TIFFGetFieldDefaulted(file, TIFFTAG_ROWSPERSTRIP, &rows_per_strip);
			if (rows_per_strip == UINT32_MAX)
			{
				rows_per_strip = height;
			}
			if (rows_per_strip == 0 || strip_size <= 0 || scanline <= 0 ||
			    (uint64_t)strip_size > d->options->maximum_working_bytes / 4)
			{
				return lf_document_fail(d, DD_MALFORMED, "invalid TIFF strip or scanline size");
			}
			rows = rows_per_strip < height ? rows_per_strip : height;
			read_bytes = ((uint64_t)rows * (uint64_t)scanline > (uint64_t)strip_size
			                  ? (uint64_t)rows * (uint64_t)scanline
			                  : (uint64_t)strip_size) +
			             stride;
			row_bytes = (uint64_t)stride > (uint64_t)width * 4 ? (uint64_t)stride : (uint64_t)width * 4;
			status = lf_document_working_bytes(d, read_bytes + row_bytes);
			if (status != DD_OK)
			{
				return status;
			}
			status = tiff_buffer(d->scratch, &strip, (size_t)read_bytes);
			if (status != DD_OK)
			{
				return status;
			}
			if (row.len < row_bytes)
			{
				row = dd_arena_bytes(d->scratch, (size_t)row_bytes);
				if (row.p == NULL)
				{
					return DD_LIMIT;
				}
			}
			memset(row.p, 0, (size_t)row_bytes);
			for (first = 0; first < height;)
			{
				const uint32_t count = rows_per_strip < height - first ? rows_per_strip : height - first;
				const uint64_t wanted = (uint64_t)count * (uint64_t)scanline;
				tmsize_t expected;
				uint32_t line;

				if (wanted > TIFF_SIZE_LIMIT)
				{
					return lf_document_fail(d, DD_TOO_LARGE, "a TIFF strip exceeds the codec's size limit");
				}
				expected = (tmsize_t)wanted;
				if (TIFFReadEncodedStrip(file, TIFFComputeStrip(file, first, 0), strip.p, expected) != expected)
				{
					return lf_document_fail(d, DD_TRUNCATED, "the TIFF strip is incomplete");
				}
				for (line = 0; line < count; ++line)
				{
					const uint8_t* pixels = strip.p + (size_t)line * (size_t)scanline;
					if (photometric == PHOTOMETRIC_RGB)
					{
						uint32_t column;
						if (samples == 4)
						{
							for (column = 0; column < width; ++column)
							{
								const uint32_t at = column * 4;
								row.p[at] = pixels[at + 2];
								row.p[at + 1] = pixels[at + 1];
								row.p[at + 2] = pixels[at];
								row.p[at + 3] = pixels[at + 3];
							}
						}
						else
						{
							for (column = 0; column < width; ++column)
							{
								const uint32_t at = column * 3;
								row.p[at] = pixels[at + 2];
								row.p[at + 1] = pixels[at + 1];
								row.p[at + 2] = pixels[at];
							}
						}
						status = lf_document_row(d, first + line, lf_view_u8_make(row.p, stride));
						if (status != DD_OK)
						{
							return status;
						}
					}
					else if (photometric == PHOTOMETRIC_CIELAB || photometric == PHOTOMETRIC_ICCLAB ||
					         photometric == PHOTOMETRIC_ITULAB)
					{
						uint32_t column;
						if (bits != 8 || samples != 3)
						{
							return lf_document_fail(d, DD_MALFORMED, "unsupported TIFF Lab sample layout");
						}
						for (column = 0; column < width; ++column)
						{
							lf_native_lab_to_bgr(pixels[column * 3], pixels[column * 3 + 1], pixels[column * 3 + 2],
							                     lf_slice_u8_sub(row, (size_t)column * 3, 3));
						}
						status = lf_document_row(d, first + line, lf_view_u8_make(row.p, stride));
						if (status != DD_OK)
						{
							return status;
						}
					}
					else if (photometric == PHOTOMETRIC_MINISWHITE && bits == 8)
					{
						/* Grey's bytes are its levels, turned over where zero is white; below 8 bits, the palette
						   turns them over. */
						uint32_t column;
						for (column = 0; column < width; ++column)
						{
							row.p[column] = (uint8_t)(255u - pixels[column]);
						}
						status = lf_document_row(d, first + line, lf_view_u8_make(row.p, stride));
						if (status != DD_OK)
						{
							return status;
						}
					}
					else if (photometric == PHOTOMETRIC_PALETTE || grey)
					{
						status = lf_document_row(d, first + line, lf_view_u8_make(pixels, stride));
						if (status != DD_OK)
						{
							return status;
						}
					}
					else
					{
						return lf_document_fail(d, DD_UNSUPPORTED, "unsupported TIFF photometric interpretation");
					}
				}
				first += count;
			}
		}
		status = lf_document_end(d);
		if (status != DD_OK)
		{
			return status;
		}
		if (!tiff_next_page(d, file))
		{
			break;
		}
	}
	if (d->result->resource_limit)
	{
		return lf_document_fail(d, DD_LIMIT, "not enough memory to decode the TIFF image");
	}
	return DD_OK;
}

dd_status lf_document_tiff(lf_document_decode* d)
{
	tiff_input source;
	TIFFOpenOptions* options;
	TIFF* file;
	dd_status status;

	status = lf_document_working_bytes(d, 1);
	if (status != DD_OK)
	{
		return status;
	}
	source.d = d;
	source.position = 0;
	options = TIFFOpenOptionsAlloc();
	if (options == NULL)
	{
		return DD_LIMIT;
	}
	TIFFOpenOptionsSetErrorHandlerExtR(options, tiff_message, d);
	TIFFOpenOptionsSetWarningHandlerExtR(options, tiff_message, d);
	const tmsize_t limit = (tmsize_t)(d->options->maximum_working_bytes < TIFF_SIZE_LIMIT
	                                      ? d->options->maximum_working_bytes
	                                      : TIFF_SIZE_LIMIT);
	TIFFOpenOptionsSetMaxSingleMemAlloc(options, limit);
	TIFFOpenOptionsSetMaxCumulatedMemAlloc(options, limit);
	file = TIFFClientOpenExt("MemSource", "r", &source, tiff_read, tiff_write_stub, tiff_seek, tiff_close_stub,
	                         tiff_size, tiff_map_stub, tiff_unmap_stub, options);
	if (file == NULL)
	{
		TIFFOpenOptionsFree(options);
		return lf_document_fail(d, DD_MALFORMED, "the TIFF header could not be read");
	}
	status = tiff_decode(d, file);
	TIFFClose(file);
	TIFFOpenOptionsFree(options);
	return status;
}
