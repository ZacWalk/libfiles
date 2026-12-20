// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Ported from libexif (exif-mnote-data.h and exif-mnote-data-priv.h): Copyright (c) 2001-2022 Lutz Mueller
// <lutz@users.sourceforge.net> and the libexif contributors, LGPL-2.0-or-later. The code is libexif's own, kept as close to it as C allows,
// so that what it renders reads as libexif's does.
//
// Purpose: libexif's maker note interface, which each maker note decoder implements, and the step that picks the decoder for a
// block's maker note.

#ifndef LF_LIBEXIF_MAKERNOTE_H
#define LF_LIBEXIF_MAKERNOTE_H

#include "libexif_port.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct lf_libexif_mnote_data lf_libexif_mnote_data;
typedef struct lf_libexif_mnote_data_priv lf_libexif_mnote_data_priv;

typedef struct lf_libexif_mnote_data_methods
{
	void (*free)(lf_libexif_mnote_data*);
	void (*save)(lf_libexif_mnote_data*, uint8_t**, uint32_t*);
	void (*load)(lf_libexif_mnote_data*, const uint8_t*, uint32_t);
	void (*set_offset)(lf_libexif_mnote_data*, uint32_t);
	void (*set_byte_order)(lf_libexif_mnote_data*, lf_libexif_byte_order);
	uint32_t (*count)(lf_libexif_mnote_data*);
	uint32_t (*get_id)(lf_libexif_mnote_data*, uint32_t);
	const char* (*get_name)(lf_libexif_mnote_data*, uint32_t);
	const char* (*get_title)(lf_libexif_mnote_data*, uint32_t);
	const char* (*get_description)(lf_libexif_mnote_data*, uint32_t);
	char* (*get_value)(lf_libexif_mnote_data*, uint32_t, char* val, uint32_t maxlen);
} lf_libexif_mnote_data_methods;

struct lf_libexif_mnote_data
{
	lf_libexif_mnote_data_priv* priv;
	lf_libexif_mnote_data_methods methods;
	lf_libexif_log* log;
	lf_libexif_mem* mem;
};

void lf_libexif_mnote_data_construct(lf_libexif_mnote_data* data, lf_libexif_mem* mem);
void lf_libexif_mnote_data_ref(lf_libexif_mnote_data* data);
void lf_libexif_mnote_data_unref(lf_libexif_mnote_data* data);
void lf_libexif_mnote_data_load(lf_libexif_mnote_data* data, const uint8_t* buf, uint32_t size);
void lf_libexif_mnote_data_save(lf_libexif_mnote_data* data, uint8_t** buf, uint32_t* size);
void lf_libexif_mnote_data_set_byte_order(lf_libexif_mnote_data* data, lf_libexif_byte_order order);
void lf_libexif_mnote_data_set_offset(lf_libexif_mnote_data* data, uint32_t offset);
uint32_t lf_libexif_mnote_data_count(lf_libexif_mnote_data* data);
uint32_t lf_libexif_mnote_data_get_id(lf_libexif_mnote_data* data, uint32_t index);
const char* lf_libexif_mnote_data_get_name(lf_libexif_mnote_data* data, uint32_t index);
const char* lf_libexif_mnote_data_get_title(lf_libexif_mnote_data* data, uint32_t index);
const char* lf_libexif_mnote_data_get_description(lf_libexif_mnote_data* data, uint32_t index);
char* lf_libexif_mnote_data_get_value(lf_libexif_mnote_data* data, uint32_t index, char* val, uint32_t maxlen);
void lf_libexif_mnote_data_log(lf_libexif_mnote_data* data, lf_libexif_log* log);

int lf_libexif_mnote_data_olympus_identify(const lf_libexif_data* ed, const lf_libexif_entry* e);
lf_libexif_mnote_data* lf_libexif_mnote_data_olympus_new(lf_libexif_mem* mem);
int lf_libexif_mnote_data_canon_identify(const lf_libexif_data* ed, const lf_libexif_entry* e);
lf_libexif_mnote_data* lf_libexif_mnote_data_canon_new(lf_libexif_mem* mem, lf_libexif_data_option o);
int lf_libexif_mnote_data_fuji_identify(const lf_libexif_data* ed, const lf_libexif_entry* e);
lf_libexif_mnote_data* lf_libexif_mnote_data_fuji_new(lf_libexif_mem* mem);
int lf_libexif_mnote_data_pentax_identify(const lf_libexif_data* ed, const lf_libexif_entry* e);
lf_libexif_mnote_data* lf_libexif_mnote_data_pentax_new(lf_libexif_mem* mem);

/* libexif's interpret_maker_note: the decoder for the block's maker note, loaded from the whole block d of ds bytes, or null. offset is where
   the last maker note entry loaded put its value. */
lf_libexif_mnote_data* lf_libexif_interpret_maker_note(lf_libexif_data* data, lf_libexif_mem* mem, uint32_t offset,
                                                       const uint8_t* d, uint32_t ds, lf_libexif_data_option options);

#ifdef __cplusplus
}
#endif

#endif
