// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: How libfiles says why. No call aborts for what a file holds, for a reader or a codec that fails, or for a
// request it cannot meet: a call returns a dd_status, and where it has more to say - a codec's words, the file's fault
// - it fills the dd_error the caller passes (which may be null). A result that records why part of it could not be read
// keeps a status and its words inside its block, as an lf_error_record.

#ifndef LF_RESULT_H
#define LF_RESULT_H

#include "libfiles/base.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A status and its words inside a block. Block record: twelve bytes. text is empty when there is nothing more to say
   than the status. */
typedef struct lf_error_record
{
	uint32_t status; /* a dd_status */
	dd_ref text;
} lf_error_record;

/* The status a block's error record holds; DD_MALFORMED for a number that is no status. */
static inline dd_status lf_error_record_status(const lf_error_record* e)
{
	return dd_status_from_u32(e->status);
}

#ifdef __cplusplus
}
#endif

#endif
