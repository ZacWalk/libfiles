// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The folder scan: N files into the caller's N records, in batches, on a dispatch's workers each in its own
// arena, with progress between batches and a stop that leaves the files not scanned cancelled. The files are the
// test's, opened by a source that counts its opens and closes.

#include "lf_test_support.h"

#include "libfiles/identify.h"
#include "libfiles/scan.h"

#include <string.h>

enum
{
	FOLDER_MAX = 8
};

typedef struct folder
{
	dd_view_u8 bytes[FOLDER_MAX];
	lft_file files[FOLDER_MAX];
	size_t count;
	size_t missing;    /* the index open refuses, or FOLDER_MAX for none */
	dd_status refusal; /* what open says for it */
	uint32_t opened;
	uint32_t closed;
	uint32_t workers_seen; /* bit w: a task ran on worker w */
} folder;

static dd_status folder_open(void* ctx, size_t index, dd_file_reader* out)
{
	folder* f = (folder*)ctx;
	if (index >= f->count)
	{
		return DD_NOT_FOUND;
	}
	if (index == f->missing)
	{
		return f->refusal;
	}
	lft_file_init(&f->files[index], f->bytes[index]);
	*out = f->files[index].reader;
	++f->opened;
	return DD_OK;
}

static void folder_close(void* ctx, size_t index, const dd_file_reader* file)
{
	folder* f = (folder*)ctx;
	(void)index;
	(void)file;
	++f->closed;
}

static lf_scan_source source_of(folder* f)
{
	lf_scan_source s;
	s.open = folder_open;
	s.close = folder_close;
	s.ctx = f;
	return s;
}

static void build_jpeg(lft_buf* b, uint32_t width, uint32_t height)
{
	lft_jpeg_begin(b);
	lft_jpeg_end(b, width, height);
}

typedef struct files
{
	lft_buf jpeg;
	lft_buf small_jpeg;
	lft_buf wav;
} files;

static bool files_init(dd_test* t, files* fs)
{
	lft_buf_init(&fs->jpeg, t->alloc);
	lft_buf_init(&fs->small_jpeg, t->alloc);
	lft_buf_init(&fs->wav, t->alloc);
	build_jpeg(&fs->jpeg, 640, 480);
	build_jpeg(&fs->small_jpeg, 16, 8);
	lft_wav(&fs->wav, 8000, 1, 8, 8000);
	return lft_buf_ok(t, &fs->jpeg) && lft_buf_ok(t, &fs->small_jpeg) && lft_buf_ok(t, &fs->wav);
}

static void files_free(files* fs)
{
	lft_buf_free(&fs->jpeg);
	lft_buf_free(&fs->small_jpeg);
	lft_buf_free(&fs->wav);
}

/* Six files: JPEG, WAV, a short one, the small JPEG, JPEG, WAV. */
static void folder_of_six(folder* f, const files* fs)
{
	static const uint8_t short_bytes[] = {0xFF, 0xD8, 0xFF};
	memset(f, 0, sizeof *f);
	f->missing = FOLDER_MAX;
	f->refusal = DD_NOT_FOUND;
	f->bytes[0] = lft_buf_view(&fs->jpeg);
	f->bytes[1] = lft_buf_view(&fs->wav);
	f->bytes[2] = dd_view_u8_make(short_bytes, sizeof short_bytes);
	f->bytes[3] = lft_buf_view(&fs->small_jpeg);
	f->bytes[4] = lft_buf_view(&fs->jpeg);
	f->bytes[5] = lft_buf_view(&fs->wav);
	f->count = 6;
}

static void in_order(dd_test* t)
{
	files fs;
	folder f;
	lf_scan_source source;
	dd_arena scratch;
	lf_scan_record records[6];
	const lf_arena_slice arenas = {&scratch, 1};
	const lf_scan_record_slice out = {records, 6};

	if (files_init(t, &fs))
	{
		folder_of_six(&f, &fs);
		source = source_of(&f);
		lft_scratch_init(&scratch, t);
		if (DD_EXPECT_OK(t, lf_scan_folder(&source, NULL, NULL, NULL, arenas, out, NULL)))
		{
			DD_EXPECT_STATUS(t, DD_OK, dd_status_from_u32(records[0].status));
			DD_EXPECT_EQ_U64(t, 640, records[0].width);
			DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_WAV, records[1].media_format);
			DD_EXPECT_NEAR(t, 1.0, records[1].duration, 0.001);
			DD_EXPECT_STATUS(t, DD_TRUNCATED, dd_status_from_u32(records[2].status));
			DD_EXPECT_EQ_U64(t, 16, records[3].width);
			DD_EXPECT_EQ_U64(t, 8, records[3].height);
			DD_EXPECT_EQ_U64(t, 480, records[4].height);
			DD_EXPECT_EQ_U64(t, LF_FILE_TYPE_WAV, records[5].type);
			DD_EXPECT_EQ_U64(t, 6, f.opened);
			DD_EXPECT_EQ_U64(t, 6, f.closed);
		}
		DD_EXPECT_EQ_U64(t, 0, scratch.used);
		dd_arena_free(&scratch);
	}
	files_free(&fs);
}

/* What open says is that file's alone, even a status the call's own failures share: the rest are still scanned. */
static void open_failure(dd_test* t)
{
	static const dd_status refusals[] = {DD_NOT_FOUND, DD_NO_MEMORY, DD_INVALID_ARGUMENT};
	files fs;
	folder f;
	lf_scan_source source;
	dd_arena scratch;
	lf_scan_record records[6];
	const lf_arena_slice arenas = {&scratch, 1};
	const lf_scan_record_slice out = {records, 6};
	size_t r;

	if (files_init(t, &fs))
	{
		lft_scratch_init(&scratch, t);
		for (r = 0; r < sizeof refusals / sizeof refusals[0]; ++r)
		{
			folder_of_six(&f, &fs);
			f.missing = 1;
			f.refusal = refusals[r];
			source = source_of(&f);
			if (DD_EXPECT_OK(t, lf_scan_folder(&source, NULL, NULL, NULL, arenas, out, NULL)))
			{
				DD_EXPECT_STATUS(t, refusals[r], dd_status_from_u32(records[1].status));
				DD_EXPECT(t, records[1].error.bytes[0] != 0);
				DD_EXPECT_STATUS(t, DD_OK, dd_status_from_u32(records[0].status));
				DD_EXPECT_STATUS(t, DD_OK, dd_status_from_u32(records[5].status));
				DD_EXPECT_EQ_U64(t, 5, f.opened);
				DD_EXPECT_EQ_U64(t, f.opened, f.closed);
			}
		}
		dd_arena_free(&scratch);
	}
	files_free(&fs);
}

typedef struct progress_log
{
	uint64_t calls;
	uint64_t last_done;
	uint64_t last_total;
	uint64_t stop_at; /* asks to stop once done reaches it; 0: never */
} progress_log;

static bool log_progress(void* ctx, uint64_t done, uint64_t total)
{
	progress_log* log = (progress_log*)ctx;
	++log->calls;
	log->last_done = done;
	log->last_total = total;
	return log->stop_at == 0 || done < log->stop_at;
}

static void progress_between_batches(dd_test* t)
{
	files fs;
	folder f;
	lf_scan_source source;
	dd_arena scratch;
	lf_scan_record records[6];
	const lf_arena_slice arenas = {&scratch, 1};
	const lf_scan_record_slice out = {records, 6};
	progress_log log = {0, 0, 0, 0};
	dd_progress progress;

	progress.report = log_progress;
	progress.ctx = &log;
	if (files_init(t, &fs))
	{
		folder_of_six(&f, &fs);
		source = source_of(&f);
		lft_scratch_init(&scratch, t);
		if (DD_EXPECT_OK(t, lf_scan_folder(&source, NULL, NULL, &progress, arenas, out, NULL)))
		{
			/* Before each batch of four, and once at the end. */
			DD_EXPECT_EQ_U64(t, 3, log.calls);
			DD_EXPECT_EQ_U64(t, 6, log.last_done);
			DD_EXPECT_EQ_U64(t, 6, log.last_total);
		}
		dd_arena_free(&scratch);
	}
	files_free(&fs);
}

static void cancelled(dd_test* t)
{
	files fs;
	folder f;
	lf_scan_source source;
	dd_arena scratch;
	lf_scan_record records[6];
	const lf_arena_slice arenas = {&scratch, 1};
	const lf_scan_record_slice out = {records, 6};
	progress_log log = {0, 0, 0, 4};
	dd_progress progress;
	dd_error error;

	progress.report = log_progress;
	progress.ctx = &log;
	if (files_init(t, &fs))
	{
		folder_of_six(&f, &fs);
		source = source_of(&f);
		lft_scratch_init(&scratch, t);
		DD_EXPECT_STATUS(t, DD_CANCELLED, lf_scan_folder(&source, NULL, NULL, &progress, arenas, out, &error));
		DD_EXPECT_STATUS(t, DD_CANCELLED, error.status);
		DD_EXPECT_STATUS(t, DD_OK, dd_status_from_u32(records[3].status));
		DD_EXPECT_STATUS(t, DD_CANCELLED, dd_status_from_u32(records[4].status));
		DD_EXPECT_STATUS(t, DD_CANCELLED, dd_status_from_u32(records[5].status));
		DD_EXPECT_EQ_U64(t, 4, f.opened);
		DD_EXPECT_EQ_U64(t, 4, f.closed);
		dd_arena_free(&scratch);
	}
	files_free(&fs);
}

/* A dispatch of two workers that runs its tasks in order on this thread, as task i on worker i % 2. */
typedef struct two_workers
{
	uint32_t seen;
} two_workers;

static void run_two(void* ctx, size_t count, dd_task_fn* task, void* task_ctx)
{
	two_workers* w = (two_workers*)ctx;
	size_t i;
	for (i = 0; i < count; ++i)
	{
		const uint32_t worker = (uint32_t)(i % 2);
		w->seen |= 1u << worker;
		task(task_ctx, i, worker);
	}
}

static void dispatched(dd_test* t)
{
	files fs;
	folder f;
	lf_scan_source source;
	dd_arena scratch[2];
	lf_scan_record records[6];
	const lf_arena_slice one = {scratch, 1};
	const lf_arena_slice both = {scratch, 2};
	const lf_scan_record_slice out = {records, 6};
	two_workers workers = {0};
	dd_dispatch dispatch;

	dispatch.run = run_two;
	dispatch.ctx = &workers;
	dispatch.width = 2;
	if (files_init(t, &fs))
	{
		folder_of_six(&f, &fs);
		source = source_of(&f);
		lft_scratch_init(&scratch[0], t);
		lft_scratch_init(&scratch[1], t);

		/* Too few arenas for the dispatch's workers. */
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, lf_scan_folder(&source, NULL, &dispatch, NULL, one, out, NULL));
		DD_EXPECT_EQ_U64(t, 0, f.opened);

		if (DD_EXPECT_OK(t, lf_scan_folder(&source, NULL, &dispatch, NULL, both, out, NULL)))
		{
			DD_EXPECT_EQ_U64(t, 3, workers.seen);
			DD_EXPECT_EQ_U64(t, 640, records[4].width);
			DD_EXPECT_EQ_U64(t, 16, records[3].width);
			DD_EXPECT_STATUS(t, DD_TRUNCATED, dd_status_from_u32(records[2].status));
		}
		dd_arena_free(&scratch[0]);
		dd_arena_free(&scratch[1]);
	}
	files_free(&fs);
}

static void scratch_refused(dd_test* t)
{
	files fs;
	folder f;
	lf_scan_source source;
	uint64_t memory[16];
	dd_arena scratch;
	lf_scan_record records[6];
	const lf_arena_slice arenas = {&scratch, 1};
	const lf_scan_record_slice out = {records, 6};

	if (files_init(t, &fs))
	{
		folder_of_six(&f, &fs);
		source = source_of(&f);
		dd_arena_init(&scratch, dd_slice_u8_make((uint8_t*)memory, sizeof memory));
		DD_EXPECT_STATUS(t, DD_LIMIT, lf_scan_folder(&source, NULL, NULL, NULL, arenas, out, NULL));
		DD_EXPECT_STATUS(t, DD_LIMIT, dd_status_from_u32(records[0].status));
		DD_EXPECT_STATUS(t, DD_LIMIT, dd_status_from_u32(records[5].status));
		DD_EXPECT_EQ_U64(t, f.opened, f.closed);
	}
	files_free(&fs);
}

static const dd_test_case scan_folder_cases[] = {
	{"in_order", in_order},   {"open_failure", open_failure}, {"progress_between_batches", progress_between_batches},
	{"cancelled", cancelled}, {"dispatched", dispatched},     {"scratch_refused", scratch_refused},
};

const dd_test_suite lf_scan_folder_suite = {"scan_folder", scan_folder_cases,
                                            sizeof scan_folder_cases / sizeof scan_folder_cases[0]};
