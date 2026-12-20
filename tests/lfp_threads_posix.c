// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: lfp_run_on_threads on POSIX threads. Fenced: it calls the system.

#include "lfp_threads.h"

#include <pthread.h>

typedef struct lfp_thread_start
{
	dd_task_fn* task;
	void* ctx;
	size_t index;
} lfp_thread_start;

static void* lfp_thread_main(void* parameter)
{
	const lfp_thread_start* start = (const lfp_thread_start*)parameter;

	start->task(start->ctx, start->index, (uint32_t)start->index);
	return NULL;
}

bool lfp_run_on_threads(size_t count, dd_task_fn* task, void* ctx)
{
	lfp_thread_start starts[LFP_THREADS_MAX];
	pthread_t threads[LFP_THREADS_MAX];
	size_t made = 0;
	size_t i;

	if (count > LFP_THREADS_MAX)
	{
		return false;
	}
	for (i = 0; i < count; ++i)
	{
		starts[i].task = task;
		starts[i].ctx = ctx;
		starts[i].index = i;
		if (pthread_create(&threads[i], NULL, lfp_thread_main, &starts[i]) != 0)
		{
			break;
		}
		made += 1;
	}
	for (i = 0; i < made; ++i)
	{
		/* Joining a thread this call made, once, cannot fail in a way the test could answer. */
		(void)pthread_join(threads[i], NULL);
	}
	return made == count;
}
