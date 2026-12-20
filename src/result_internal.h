// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The one way a call that fails says why: its status, and a line of text in the error the caller gave it.

#ifndef LF_RESULT_INTERNAL_H
#define LF_RESULT_INTERNAL_H

#include "libfiles/result.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Fills error, when the caller gave one, with status and text - a NUL-terminated string, cut to fit - and returns
   status, so a failing call can end with `return lf_fail(error, status, "...");`. */
static inline dd_status lf_fail(dd_error* error, dd_status status, const char* text)
{
	return dd_fail(error, status, dd_string_cstr(text));
}

#ifdef __cplusplus
}
#endif

#endif
