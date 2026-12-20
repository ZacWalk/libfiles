// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Ported from libexif (exif-mnote-data.c and exif-data.c): Copyright (c) 2001-2022 Lutz Mueller
// <lutz@users.sourceforge.net> and the libexif contributors, LGPL-2.0-or-later. The code is libexif's own, kept as
// close to it as C allows, so that what it renders reads as libexif's does.
//
// Purpose: libexif's maker note dispatch, and its choice of decoder: Olympus' family first, then Canon's, Fuji's and
// last Pentax's, whose test is the most general.

#include "libexif_makernote.h"

#include <string.h>

struct lf_libexif_mnote_data_priv
{
	uint32_t ref_count;
};

void
lf_libexif_mnote_data_construct (lf_libexif_mnote_data *d, lf_libexif_mem *mem)
{
	if (!d || !mem) return;
	if (d->priv) return;
	d->priv = lf_libexif_mem_alloc (mem, sizeof (lf_libexif_mnote_data_priv));
	if (!d->priv) return;

	d->priv->ref_count = 1;

	d->mem = mem;
}

void
lf_libexif_mnote_data_ref (lf_libexif_mnote_data *d)
{
	if (d && d->priv) d->priv->ref_count++;
}

static void
lf_libexif_mnote_data_free (lf_libexif_mnote_data *d)
{
	lf_libexif_mem *mem = d ? d->mem : NULL;

	if (!d) return;
	if (d->priv) {
		if (d->methods.free) d->methods.free (d);
		lf_libexif_mem_free (mem, d->priv);
		d->priv = NULL;
	}
	lf_libexif_mem_free (mem, d);
}

void
lf_libexif_mnote_data_unref (lf_libexif_mnote_data *d)
{
	if (!d || !d->priv) return;
	if (d->priv->ref_count > 0) d->priv->ref_count--;
	if (!d->priv->ref_count)
		lf_libexif_mnote_data_free (d);
}

void
lf_libexif_mnote_data_load (lf_libexif_mnote_data *d, const uint8_t *buf,
		      uint32_t buf_size)
{
	if (!d || !d->methods.load) return;
	d->methods.load (d, buf, buf_size);
}

void
lf_libexif_mnote_data_save (lf_libexif_mnote_data *d, uint8_t **buf,
		      uint32_t *buf_size)
{
	if (!d || !d->methods.save) return;
	d->methods.save (d, buf, buf_size);
}

void
lf_libexif_mnote_data_set_byte_order (lf_libexif_mnote_data *d, lf_libexif_byte_order o)
{
	if (!d || !d->methods.set_byte_order) return;
	d->methods.set_byte_order (d, o);
}

void
lf_libexif_mnote_data_set_offset (lf_libexif_mnote_data *d, uint32_t o)
{
	if (!d || !d->methods.set_offset) return;
	d->methods.set_offset (d, o);
}

uint32_t
lf_libexif_mnote_data_count (lf_libexif_mnote_data *d)
{
	if (!d || !d->methods.count) return 0;
	return d->methods.count (d);
}

uint32_t
lf_libexif_mnote_data_get_id (lf_libexif_mnote_data *d, uint32_t n)
{
	if (!d || !d->methods.get_id) return 0;
	return d->methods.get_id (d, n);
}

const char *
lf_libexif_mnote_data_get_name (lf_libexif_mnote_data *d, uint32_t n)
{
	if (!d || !d->methods.get_name) return NULL;
	return d->methods.get_name (d, n);
}

const char *
lf_libexif_mnote_data_get_title (lf_libexif_mnote_data *d, uint32_t n)
{
	if (!d || !d->methods.get_title) return NULL;
	return d->methods.get_title (d, n);
}
	
const char *
lf_libexif_mnote_data_get_description (lf_libexif_mnote_data *d, uint32_t n)
{
	if (!d || !d->methods.get_description) return NULL;
	return d->methods.get_description (d, n);
}
	
char *
lf_libexif_mnote_data_get_value (lf_libexif_mnote_data *d, uint32_t n, char *val, uint32_t maxlen)
{
	if (!d || !d->methods.get_value) return NULL;
	return d->methods.get_value (d, n, val, maxlen);
}

void
lf_libexif_mnote_data_log (lf_libexif_mnote_data *d, lf_libexif_log *log)
{
	if (!d) return;
	d->log = log;
}

lf_libexif_mnote_data* lf_libexif_interpret_maker_note(lf_libexif_data* data, lf_libexif_mem* mem, uint32_t offset,
                                                       const uint8_t* d, uint32_t ds,
                                                       lf_libexif_data_option options)
{
	lf_libexif_entry* e = lf_libexif_data_get_entry(data, LF_LIBEXIF_TAG_MAKER_NOTE);
	lf_libexif_mnote_data* md = NULL;

	if (e == NULL) return NULL;

	if (lf_libexif_mnote_data_olympus_identify(data, e) != 0) md = lf_libexif_mnote_data_olympus_new(mem);
	else if (lf_libexif_mnote_data_canon_identify(data, e) != 0) md = lf_libexif_mnote_data_canon_new(mem, options);
	else if (lf_libexif_mnote_data_fuji_identify(data, e) != 0) md = lf_libexif_mnote_data_fuji_new(mem);
	else if (lf_libexif_mnote_data_pentax_identify(data, e) != 0) md = lf_libexif_mnote_data_pentax_new(mem);

	if (md != NULL)
	{
		lf_libexif_mnote_data_set_byte_order(md, data->order);
		lf_libexif_mnote_data_set_offset(md, offset);
		lf_libexif_mnote_data_load(md, d, ds);
	}

	return md;
}
