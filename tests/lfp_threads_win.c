// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: lfp_run_on_threads on Windows' threads. Fenced: it calls the system.

#include "lfp_threads.h"

#include <windows.h>

typedef struct lfp_thread_start
{
	dd_task_fn* task;
	void* ctx;
	size_t index;
} lfp_thread_start;

static DWORD WINAPI lfp_thread_main(LPVOID parameter)
{
	const lfp_thread_start* start = (const lfp_thread_start*)parameter;

	start->task(start->ctx, start->index, (uint32_t)start->index);
	return 0;
}

bool lfp_run_on_threads(size_t count, dd_task_fn* task, void* ctx)
{
	lfp_thread_start starts[LFP_THREADS_MAX];
	HANDLE threads[LFP_THREADS_MAX];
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
		threads[i] = CreateThread(NULL, 0, lfp_thread_main, &starts[i], 0, NULL);
		if (threads[i] == NULL)
		{
			break;
		}
		made += 1;
	}
	if (made != 0)
	{
		/* An infinite wait for threads this call made ends only when all have returned. */
		(void)WaitForMultipleObjects((DWORD)made, threads, TRUE, INFINITE);
	}
	for (i = 0; i < made; ++i)
	{
		/* Closing a finished thread's handle cannot fail in a way the test could answer. */
		(void)CloseHandle(threads[i]);
	}
	return made == count;
}
