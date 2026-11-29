// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The words for each of result.h's errors.

#include "libfiles/result.h"

namespace libfiles
{
	const char* describe(const error e) noexcept
	{
		switch (e)
		{
		case error::none: return "No error.";
		case error::unsupported: return "The format, pixel format, layout or option is not one this build handles.";
		case error::malformed: return "The data breaks its format's rules.";
		case error::truncated: return "The data ends before what it describes.";
		case error::too_large: return "The data is more than the format can hold.";
		case error::resource_limit: return "The work needs more memory than its budget allows.";
		case error::refused: return "The image was refused.";
		case error::cancelled: return "The work was cancelled.";
		case error::read_failed: return "The file could not be read.";
		case error::write_failed: return "The file could not be written.";
		case error::changed: return "The file changed after the work was planned.";
		case error::invalid_argument: return "The call was given what it cannot take.";
		case error::codec_failed: return "The codec failed.";
		}

		return "An unknown error.";
	}
}
