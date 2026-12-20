// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: A build without libjxl has no Brotli decoder of its own: a JPEG XL box kept compressed is read only with the
// decompressor a caller gives. Chosen by CMake against brotli.c.

#include "scan_internal.h"

const lf_brotli_decompressor* lf_default_brotli_decompressor(void)
{
	return NULL;
}
