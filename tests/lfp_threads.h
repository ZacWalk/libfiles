// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Tasks run at once, each on a thread of its own, for the tests of what must hold across threads. The threads
// are the system's, so the runner is fenced: lfp_threads_win.c and lfp_threads_posix.c, chosen in CMake.

#ifndef LFP_THREADS_H
#define LFP_THREADS_H

#include "dd.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	LFP_THREADS_MAX = 16
};

/* Runs count tasks - at most LFP_THREADS_MAX - at once, each on a thread of its own, as task(ctx, i, i), and returns
   once every one has finished. False when a thread could not be made, or count is too many; every task that was started
   has finished. */
bool lfp_run_on_threads(size_t count, dd_task_fn* task, void* ctx);

#ifdef __cplusplus
}
#endif

#endif
