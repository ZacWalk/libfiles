// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: How FLV's tags and script data are read, by the media scan and the writer alike: the header, each tag's
// header, and the AMF0 values a script tag holds, walked without trusting any length to lie inside the tag.

#ifndef LF_FLV_INTERNAL_H
#define LF_FLV_INTERNAL_H

#include "lf_base.h"
#include "lf_file.h"
#include "libfiles/result.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	LF_FLV_AUDIO_TAG = 8,
	LF_FLV_VIDEO_TAG = 9,
	LF_FLV_SCRIPT_TAG = 18,
	/* A tag's header: its type, data size, timestamp and stream id. */
	LF_FLV_TAG_HEADER = 11
};

/* The header's flags. */
enum
{
	LF_FLV_HAS_AUDIO = 4,
	LF_FLV_HAS_VIDEO = 1
};

typedef struct lf_flv_tag
{
	uint64_t start;
	/* The low five bits of the first byte; the bit above them marks a tag whose data is encrypted. */
	uint8_t type;
	bool filtered;
	uint32_t data_size;
	/* Milliseconds, the extension byte above the 24 bits. */
	uint32_t timestamp;
} lf_flv_tag;

static inline uint64_t lf_flv_tag_data(const lf_flv_tag* t)
{
	return t->start + LF_FLV_TAG_HEADER;
}

/* The tag and the size field that follows it. */
static inline uint64_t lf_flv_tag_end(const lf_flv_tag* t)
{
	return t->start + LF_FLV_TAG_HEADER + t->data_size + 4;
}

/* Where the first tag starts: after the header, and the size field that follows it. DD_TRUNCATED or DD_MALFORMED, with
   error's text, for a file too short to hold them or a header that points past its end; the reader's failure when the
   file cannot be read. */
dd_status lf_flv_first_tag(lf_file* f, uint64_t* out, dd_error* error);

/* The tag at pos, when its header, its data and the size field after them lie in the file. False otherwise. */
bool lf_flv_read_tag(lf_file* f, uint64_t pos, lf_flv_tag* out);

/* AMF0's value types. */
enum
{
	LF_AMF_NUMBER = 0,
	LF_AMF_BOOLEAN = 1,
	LF_AMF_STRING = 2,
	LF_AMF_OBJECT = 3,
	LF_AMF_NULL = 5,
	LF_AMF_UNDEFINED = 6,
	LF_AMF_REFERENCE = 7,
	LF_AMF_ECMA_ARRAY = 8,
	LF_AMF_OBJECT_END = 9,
	LF_AMF_STRICT_ARRAY = 10,
	LF_AMF_DATE = 11,
	LF_AMF_LONG_STRING = 12,
	LF_AMF_XML_DOCUMENT = 15,
	LF_AMF_TYPED_OBJECT = 16
};

/* A number, boolean, string, date or XML document the walk passes. Its key is a copy in the walker's arena. */
typedef struct lf_amf_value
{
	/* The name it is given; an element of a strict array has its array's. */
	dd_string key;
	uint8_t type;
	/* Its payload: a number's eight bytes, a boolean's byte, a string's bytes after its length, a date's eight bytes of
	   milliseconds and two of time zone. */
	uint64_t at;
	uint64_t length;
	/* 0 for the value walked, 1 for its members, and so on. */
	int32_t depth;
	bool in_array;
} lf_amf_value;

typedef void (*lf_amf_visitor)(void* ctx, const lf_amf_value* value);

/* AMF0 values, walked to find what each holds under its name. The walk reads the file through its reader, and copies
   each key into arena. */
typedef struct lf_amf_walker
{
	lf_file* file;
	uint64_t end;
	dd_arena* arena;
	lf_amf_visitor on_value;
	void* ctx;
} lf_amf_walker;

/* Where the value at pos ends, in *end, or false when it cannot be followed. */
bool lf_amf_value_end(lf_amf_walker* walker, uint64_t pos, dd_string key, uint64_t* end);

/* The name a script tag's data starts with - "onMetaData", "onXMPData" - and where the value after it starts, in
 *after. Empty when the data does not start with a value, or with one too long to be a name. The name is in arena. */
dd_string lf_flv_script_name(lf_file* f, const lf_flv_tag* t, dd_arena* arena, uint64_t* after);

#ifdef __cplusplus
}
#endif

#endif
