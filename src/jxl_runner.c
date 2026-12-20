// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: libjxl's memory manager over the caller's allocator, and its parallel runner over the application's
// dispatch. A fenced adapter to libjxl.

#include "jxl_internal.h"

#include "codec_memory_internal.h"

#include <string.h>

static void* jxl_memory_alloc(void* opaque, size_t size)
{
	const lf_jxl_memory* memory = (const lf_jxl_memory*)opaque;
	return lf_codec_alloc(&memory->alloc, size);
}

static void jxl_memory_free(void* opaque, void* address)
{
	const lf_jxl_memory* memory = (const lf_jxl_memory*)opaque;
	lf_codec_free(&memory->alloc, address);
}

void lf_jxl_memory_init(lf_jxl_memory* memory, const dd_allocator* alloc)
{
	memory->alloc = *alloc;
	memory->manager.opaque = memory;
	memory->manager.alloc = jxl_memory_alloc;
	memory->manager.free = jxl_memory_free;
}

/* One run of libjxl's work: its function and the start of its range. */
typedef struct jxl_job
{
	void* opaque;
	JxlParallelRunFunction func;
	uint32_t start;
} jxl_job;

static void jxl_task(void* ctx, size_t index, uint32_t worker)
{
	const jxl_job* job = (const jxl_job*)ctx;
	job->func(job->opaque, job->start + (uint32_t)index, (size_t)worker);
}

JxlParallelRetCode lf_jxl_run(void* runner_opaque, void* jpegxl_opaque, JxlParallelRunInit init,
                              JxlParallelRunFunction func, uint32_t start_range, uint32_t end_range)
{
	const lf_jxl_runner* runner = (const lf_jxl_runner*)runner_opaque;
	jxl_job job;

	if (init(jpegxl_opaque, (size_t)dd_dispatch_width(runner->dispatch)) != 0)
	{
		return -1;
	}
	if (end_range <= start_range)
	{
		return 0;
	}
	job.opaque = jpegxl_opaque;
	job.func = func;
	job.start = start_range;
	dd_dispatch_run(runner->dispatch, (size_t)(end_range - start_range), jxl_task, &job);
	return 0;
}
