// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Runs the fuzzing harness over the files named on the command line, for a build without libFuzzer: a corpus,
// or a crash a fuzzer found, read whole and given to LLVMFuzzerTestOneInput.

#include "dd.h"
#include "dd_test.h"

#include <stdio.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

/* The whole of a file, in memory from the C runtime, as a tool's own input; null when it cannot be read. */
static uint8_t* read_whole(const char* path, size_t* size)
{
	FILE* f = dd_test_open(path, "rb");
	uint8_t* bytes = NULL;
	size_t cap = 0;
	size_t len = 0;

	*size = 0;
	if (f == NULL)
	{
		return NULL;
	}
	for (;;)
	{
		size_t got;
		if (len == cap)
		{
			if (cap > SIZE_MAX / 2)
			{
				free(bytes);
				(void)fclose(f);
				return NULL;
			}
			const size_t grown = cap == 0 ? (size_t)65536 : cap * 2;
			uint8_t* bigger = (uint8_t*)realloc(bytes, grown);
			if (bigger == NULL)
			{
				free(bytes);
				(void)fclose(f);
				return NULL;
			}
			bytes = bigger;
			cap = grown;
		}
		got = fread(bytes + len, 1, cap - len, f);
		len += got;
		if (got == 0)
		{
			if (ferror(f))
			{
				free(bytes);
				(void)fclose(f);
				return NULL;
			}
			break;
		}
	}
	(void)fclose(f);
	*size = len;
	return bytes;
}

int main(int argc, char** argv)
{
	int i;
	int failed = 0;

	if (argc < 2)
	{
		(void)fprintf(stderr, "expected at least one input file\n");
		return 1;
	}
	for (i = 1; i < argc; ++i)
	{
		size_t size = 0;
		(void)fprintf(stderr, "RUN   %s\n", argv[i]);
		(void)fflush(stderr);
		uint8_t* bytes = read_whole(argv[i], &size);
		if (bytes == NULL)
		{
			(void)fprintf(stderr, "cannot read %s\n", argv[i]);
			failed = 1;
			continue;
		}
		(void)LLVMFuzzerTestOneInput(bytes, size);
		free(bytes);
	}
	return failed;
}
