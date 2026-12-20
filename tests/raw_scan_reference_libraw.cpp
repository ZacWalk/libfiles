// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The fenced C++ file raw_scan_reference.h describes: LibRaw called as its own examples call it, its
// exceptions caught here so none crosses into C. Its processor, some hundreds of KiB, is made on the heap for the call
// and destroyed with it.

#include "raw_scan_reference.h"

#include "raw_internal.h"

// LibRaw redefines the DNG SDK's feature flags for its own headers; its values are the ones the SDK was built with, so
// the redefinition is only silenced.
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
	void copy_text(char* out, const std::size_t cap, const char* text)
	{
		std::size_t n = 0;
		while (text != nullptr && n + 1 < cap && text[n] != '\0')
		{
			out[n] = text[n];
			++n;
		}
		out[n] = '\0';
	}
}

lfrs_parsed lfrs_parse(const dd_view_u8 file)
{
	lfrs_parsed out{};
	try
	{
		const auto processor = std::make_unique<LibRaw>();
		out.read = processor->open_buffer(file.p, file.len) == LIBRAW_SUCCESS &&
		           processor->adjust_sizes_info_only() == LIBRAW_SUCCESS;
		const auto& d = processor->imgdata;
		out.width = d.sizes.width;
		out.height = d.sizes.height;
		copy_text(out.make, sizeof out.make, d.idata.make);
		copy_text(out.model, sizeof out.model, d.idata.model);
		copy_text(out.cdesc, sizeof out.cdesc, d.idata.cdesc);
		out.aperture = d.other.aperture;
		out.shutter = d.other.shutter;
		out.focal_length = d.other.focal_len;
		out.xmp_length = d.idata.xmplen;
	}
	catch (...)
	{
		out.read = false;
	}
	return out;
}

bool lfrs_gps_position(const bool parsed, const float latitude[3], const float longitude[3], const char latitude_ref,
                       const char longitude_ref, lf_gps_position* out)
{
	libraw_gps_info_t gps{};
	gps.gpsparsed = parsed ? 1 : 0;
	for (int i = 0; i < 3; ++i)
	{
		gps.latitude[i] = latitude[i];
		gps.longitude[i] = longitude[i];
	}
	gps.latref = latitude_ref;
	gps.longref = longitude_ref;
	return lf_raw_gps_position(&gps, out);
}
