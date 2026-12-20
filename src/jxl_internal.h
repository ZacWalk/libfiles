// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What libfiles gives libjxl, shared by its decoder and its encoders: the caller's allocator as libjxl's
// memory manager, and a parallel runner that spreads libjxl's work over the application's dd_dispatch instead of
// threads of its own. A fenced adapter's header: it names libjxl's types.

#ifndef LF_JXL_INTERNAL_H
#define LF_JXL_INTERNAL_H

#include "lf_base.h"

#include <jxl/memory_manager.h>
#include <jxl/parallel_runner.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* What libjxl's memory manager is given: a copy of the caller's allocator, which must outlive the codec object made
   with it, so the manager's opaque pointer is never a const one cast. */
typedef struct lf_jxl_memory
{
	dd_allocator alloc;
	JxlMemoryManager manager;
} lf_jxl_memory;

/* Sets memory up over alloc: pass &memory->manager to JxlDecoderCreate or JxlEncoderCreate. */
void lf_jxl_memory_init(lf_jxl_memory* memory, const dd_allocator* alloc);

/* The runner's state: the dispatch its work goes through, which must outlive the codec object it is set on. */
typedef struct lf_jxl_runner
{
	const dd_dispatch* dispatch;
} lf_jxl_runner;

/* libjxl's JxlParallelRunner over a dd_dispatch, given an lf_jxl_runner as its runner_opaque: libjxl's init is told the
   dispatch's width, and each value of the range runs as one of its tasks, its worker as libjxl's thread. */
JxlParallelRetCode lf_jxl_run(void* runner_opaque, void* jpegxl_opaque, JxlParallelRunInit init,
                              JxlParallelRunFunction func, uint32_t start_range, uint32_t end_range);

#ifdef __cplusplus
}
#endif

#endif
