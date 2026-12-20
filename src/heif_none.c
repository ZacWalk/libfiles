// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The HEIF decoder in a build without libheif (LIBFILES_HEIF off): answers DD_UNSUPPORTED.

#include "decode_internal.h"

dd_status lf_decode_heif(lf_decode_context* context)
{
	return lf_decode_fail(context, DD_UNSUPPORTED, "libfiles was built without HEIF");
}
