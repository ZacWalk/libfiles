// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The inflate and CRC-32 that PNG needs, which the foundation converts with the core. A zlib stream is read
// whole or in part; the inflate writes into an arena-backed buffer the caller gives, bounded.

#ifndef LF_ZLIB_INTERNAL_H
#define LF_ZLIB_INTERNAL_H

#include "lf_base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Inflates a zlib stream (RFC 1950): the whole stream, its Adler-32 checked, into at most max_output bytes. *out is
   those bytes, allocated in arena and living until the arena is freed or restored. False for anything malformed,
   truncated or larger; *out is then empty. */
bool lf_zlib_inflate(dd_view_u8 in, dd_arena* arena, size_t max_output, dd_view_u8* out);

/* Inflates only the first `length` bytes of a zlib stream, as libpng reads a colour profile: what follows them, the
   Adler-32 included, is never examined. *out holds those bytes. False if the stream fails or ends first; input_ended,
   when non-null, tells whether it failed only by running out of input. */
bool lf_zlib_inflate_prefix(dd_view_u8 in, dd_arena* arena, size_t length, dd_view_u8* out, bool* input_ended);

/* The CRC-32 of ISO 3309, as PNG and zip use it. Pass 0 to start, or the value so far to continue. */
uint32_t lf_crc32(uint32_t crc, dd_view_u8 data);

#ifdef __cplusplus
}
#endif

#endif
