// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The fenced C++ file raw_reference.h describes: LibRaw and the DNG SDK called as their own examples call
// them, each call's exceptions caught here so none crosses into C, and what is handed back copied into memory from the
// caller's allocator. LibRaw's processor, some hundreds of KiB, and the SDK's host are made on the heap for the call
// and destroyed with it.

#include "raw_reference.h"

#include "dng_host.h"
#include "dng_memory.h"
#include "dng_string.h"
#include "dng_xmp.h"

// LibRaw redefines the DNG SDK's feature flags for its own headers; its values are the ones the SDK above was built
// with, so the redefinition is only silenced.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4005)
#endif
#include <libraw/libraw.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <cstring>
#include <memory>

namespace
{
	// LibRaw with a DNG host, so that it can hand a DNG to the SDK. The host is made first and destroyed last.
	struct processor_with_host
	{
		dng_host host;
		LibRaw raw;

		processor_with_host() { raw.set_dng_host(&host); }
	};

	// A copy of n bytes in memory from alloc; false when alloc refuses.
	bool copy_out(const void* data, const std::size_t n, lfr_image* out)
	{
		out->rgb = static_cast<std::uint8_t*>(dd_alloc(out->alloc, n));
		if (out->rgb == nullptr)
		{
			return false;
		}
		if (n != 0)
		{
			std::memcpy(out->rgb, data, n);
		}
		out->size = n;
		return true;
	}

	bool develop_into(LibRaw& processor, const dd_view_u8 file, lfr_image* out)
	{
		processor.imgdata.params.use_camera_wb = 1;
		// libfiles blends clipped channels towards white, which changes the development before any curve.
		processor.imgdata.params.highlight = 2;
		if (processor.open_buffer(file.p, file.len) != LIBRAW_SUCCESS || processor.unpack() != LIBRAW_SUCCESS ||
		    processor.dcraw_process() != LIBRAW_SUCCESS)
		{
			return false;
		}

		out->flip = processor.imgdata.sizes.flip;
		int error = 0;
		auto* const image = processor.dcraw_make_mem_image(&error);
		if (image == nullptr)
		{
			return false;
		}

		bool ok = false;
		if (image->bits == 8)
		{
			out->width = image->width;
			out->height = image->height;
			out->colors = image->colors;
			ok = copy_out(image->data, image->data_size, out);
		}
		LibRaw::dcraw_clear_mem(image);
		processor.recycle();
		return ok;
	}

	bool thumbnail_into(LibRaw& processor, const dd_view_u8 file, lfr_image* out)
	{
		if (processor.open_buffer(file.p, file.len) != LIBRAW_SUCCESS || processor.unpack_thumb() != LIBRAW_SUCCESS)
		{
			return false;
		}

		const auto& thumbnail = processor.imgdata.thumbnail;
		if (thumbnail.tformat != LIBRAW_THUMBNAIL_BITMAP || thumbnail.tcolors != 3 || thumbnail.thumb == nullptr)
		{
			return false;
		}

		out->width = thumbnail.twidth;
		out->height = thumbnail.theight;
		out->colors = thumbnail.tcolors;
		const auto n = static_cast<std::size_t>(thumbnail.twidth) * thumbnail.theight * 3;
		return n <= thumbnail.tlength && copy_out(thumbnail.thumb, n, out);
	}
}

extern "C" lfr_developed lfr_develop_half(const dd_view_u8 file)
{
	lfr_developed d{};

	try
	{
		const auto p = std::make_unique<processor_with_host>();
		auto& processor = p->raw;

		d.opened = processor.open_buffer(file.p, file.len) == LIBRAW_SUCCESS;
		if (!d.opened)
		{
			return d;
		}
		d.dng = processor.imgdata.idata.dng_version != 0;
		d.unpacked = processor.unpack() == LIBRAW_SUCCESS;
		if (!d.unpacked)
		{
			return d;
		}

		processor.imgdata.params.half_size = 1;
		d.processed = processor.dcraw_process() == LIBRAW_SUCCESS;
		if (!d.processed)
		{
			return d;
		}

		int error = 0;
		if (auto* const image = processor.dcraw_make_mem_image(&error))
		{
			d.width = image->width;
			d.height = image->height;
			d.colors = image->colors;
			LibRaw::dcraw_clear_mem(image);
		}
		processor.recycle();
	}
	catch (...)
	{
		d.processed = false;
	}
	return d;
}

extern "C" bool lfr_develop_reference(const dd_view_u8 file, const dd_allocator* const alloc, lfr_image* const out)
{
	*out = lfr_image{};
	out->alloc = alloc;
	try
	{
		const auto p = std::make_unique<processor_with_host>();
		if (develop_into(p->raw, file, out))
		{
			return true;
		}
	}
	catch (...)
	{
	}
	lfr_image_free(out);
	return false;
}

extern "C" bool lfr_bitmap_thumbnail(const dd_view_u8 file, const dd_allocator* const alloc, lfr_image* const out)
{
	*out = lfr_image{};
	out->alloc = alloc;
	try
	{
		const auto p = std::make_unique<processor_with_host>();
		if (thumbnail_into(p->raw, file, out))
		{
			return true;
		}
	}
	catch (...)
	{
	}
	lfr_image_free(out);
	return false;
}

extern "C" void lfr_image_free(lfr_image* const image)
{
	if (image->rgb != nullptr)
	{
		dd_free(image->alloc, image->rgb, image->size);
	}
	image->rgb = nullptr;
	image->size = 0;
}

extern "C" bool lfr_dng_xmp_round_trip(const dd_view_u8 packet, const char* const model,
                                       const dd_allocator* const alloc, char* const make, const std::size_t make_cap,
                                       std::uint8_t** const out, std::size_t* const out_size)
{
	*out = nullptr;
	*out_size = 0;
	if (make_cap != 0)
	{
		make[0] = '\0';
	}

	try
	{
		dng_host host;
		dng_xmp xmp(host.Allocator());
		xmp.Parse(host, packet.p, static_cast<uint32>(packet.len));

		dng_string value;
		if (!xmp.GetString(XMP_NS_TIFF, "Make", value) || make_cap == 0)
		{
			return false;
		}
		const auto n = std::strlen(value.Get()) < make_cap - 1 ? std::strlen(value.Get()) : make_cap - 1;
		std::memcpy(make, value.Get(), n);
		make[n] = '\0';

		dng_string written;
		written.Set(model);
		xmp.SetString(XMP_NS_TIFF, "Model", written);

		const std::unique_ptr<dng_memory_block> block(xmp.Serialize());
		if (block == nullptr)
		{
			return false;
		}
		const auto size = static_cast<std::size_t>(block->LogicalSize());
		auto* const bytes = static_cast<std::uint8_t*>(dd_alloc(alloc, size));
		if (bytes == nullptr)
		{
			return false;
		}
		std::memcpy(bytes, block->Buffer_char(), size);
		*out = bytes;
		*out_size = size;
		return true;
	}
	catch (...)
	{
		return false;
	}
}

extern "C" bool lfr_optimised(void)
{
#ifdef NDEBUG
	return true;
#else
	return false;
#endif
}
