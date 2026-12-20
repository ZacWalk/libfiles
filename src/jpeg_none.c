// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The JPEG codec's entry points in a build without libjpeg-turbo (LIBFILES_JPEG off): each answers
// DD_UNSUPPORTED, and the encoder's and transformer's queries answer as for one that has done nothing. CMake builds
// this in place of decode_jpeg.c and encode_jpeg.c.

#include "decode_internal.h"
#include "document_internal.h"
#include "encode_internal.h"

#include "libfiles/encode.h"

static const char jpeg_none_text[] = "libfiles was built without JPEG";

size_t lf_jpeg_state_size(void)
{
	return 0;
}

void lf_jpeg_state_close(lf_jpeg_state* state)
{
	(void)state;
}

dd_status lf_decode_jpeg(lf_decode_context* context)
{
	return lf_decode_fail(context, DD_UNSUPPORTED, jpeg_none_text);
}

dd_status lf_document_jpeg(lf_document_decode* d)
{
	return lf_document_fail(d, DD_UNSUPPORTED, jpeg_none_text);
}

size_t lf_jpeg_encoder_size(void)
{
	return 0;
}

dd_status lf_jpeg_encoder_init(dd_slice_u8 block, const dd_allocator* alloc, lf_jpeg_encoder** out)
{
	(void)block;
	(void)alloc;
	*out = NULL;
	return DD_UNSUPPORTED;
}

dd_status lf_jpeg_encoder_create(const dd_allocator* alloc, lf_jpeg_encoder** out)
{
	(void)alloc;
	*out = NULL;
	return DD_UNSUPPORTED;
}

void lf_jpeg_encoder_close(lf_jpeg_encoder* encoder)
{
	(void)encoder;
}

void lf_jpeg_encoder_destroy(lf_jpeg_encoder* encoder, const dd_allocator* alloc)
{
	(void)encoder;
	(void)alloc;
}

dd_status lf_jpeg_encoder_start(lf_jpeg_encoder* encoder, uint32_t width, uint32_t height, dd_orientation orientation,
                                const lf_embedded_metadata* metadata, const lf_jpeg_options* options,
                                const dd_file_writer* out, const lf_note_sink* notes, dd_error* error)
{
	(void)encoder;
	(void)width;
	(void)height;
	(void)orientation;
	(void)metadata;
	(void)options;
	(void)out;
	(void)notes;
	return lf_fail(error, DD_UNSUPPORTED, jpeg_none_text);
}

dd_status lf_jpeg_encoder_write_rows(lf_jpeg_encoder* encoder, lf_row_list rows, dd_error* error)
{
	(void)encoder;
	(void)rows;
	return lf_fail(error, DD_UNSUPPORTED, jpeg_none_text);
}

uint32_t lf_jpeg_encoder_next_row(const lf_jpeg_encoder* encoder)
{
	(void)encoder;
	return 0;
}

dd_status lf_jpeg_encoder_complete(lf_jpeg_encoder* encoder, bool can_abort, uint64_t* written, dd_error* error)
{
	(void)encoder;
	(void)can_abort;
	if (written != NULL)
	{
		*written = 0;
	}
	return lf_fail(error, DD_UNSUPPORTED, jpeg_none_text);
}

dd_status lf_jpeg_encoder_encode(lf_jpeg_encoder* encoder, const dd_image_view* image,
                                 const lf_embedded_metadata* metadata, const lf_jpeg_options* options,
                                 dd_arena* scratch, const dd_file_writer* out, const lf_note_sink* notes,
                                 dd_error* error)
{
	(void)encoder;
	(void)image;
	(void)metadata;
	(void)options;
	(void)scratch;
	(void)out;
	(void)notes;
	return lf_fail(error, DD_UNSUPPORTED, jpeg_none_text);
}

uint32_t lf_jpeg_encoder_width(const lf_jpeg_encoder* encoder)
{
	(void)encoder;
	return 0;
}

uint32_t lf_jpeg_encoder_height(const lf_jpeg_encoder* encoder)
{
	(void)encoder;
	return 0;
}

size_t lf_jpeg_transformer_size(void)
{
	return 0;
}

dd_status lf_jpeg_transformer_init(dd_slice_u8 block, lf_jpeg_transformer** out)
{
	(void)block;
	*out = NULL;
	return DD_UNSUPPORTED;
}

dd_status lf_jpeg_transformer_create(const dd_allocator* alloc, lf_jpeg_transformer** out)
{
	(void)alloc;
	*out = NULL;
	return DD_UNSUPPORTED;
}

void lf_jpeg_transformer_close(lf_jpeg_transformer* transformer)
{
	(void)transformer;
}

void lf_jpeg_transformer_destroy(lf_jpeg_transformer* transformer, const dd_allocator* alloc)
{
	(void)transformer;
	(void)alloc;
}

dd_status lf_jpeg_transformer_read_header(lf_jpeg_transformer* transformer, dd_view_u8 jpeg, dd_error* error)
{
	(void)transformer;
	(void)jpeg;
	return lf_fail(error, DD_UNSUPPORTED, jpeg_none_text);
}

uint32_t lf_jpeg_transformer_width(const lf_jpeg_transformer* transformer)
{
	(void)transformer;
	return 0;
}

uint32_t lf_jpeg_transformer_height(const lf_jpeg_transformer* transformer)
{
	(void)transformer;
	return 0;
}

int64_t lf_jpeg_transformer_coefficient_bytes(const lf_jpeg_transformer* transformer)
{
	(void)transformer;
	return 0;
}

dd_status lf_jpeg_transformer_turn(lf_jpeg_transformer* transformer, dd_view_u8 jpeg, lf_jpeg_encoder* encoder,
                                   dd_orientation orientation, uint64_t budget, const dd_file_writer* out,
                                   lf_lossless_turn* turn, dd_error* error)
{
	(void)transformer;
	(void)jpeg;
	(void)encoder;
	(void)orientation;
	(void)budget;
	(void)out;
	memset(turn, 0, sizeof *turn);
	turn->unsupported = true;
	return lf_fail(error, DD_UNSUPPORTED, jpeg_none_text);
}

dd_status lf_jpeg_transformer_transform(lf_jpeg_transformer* transformer, dd_view_u8 jpeg, lf_jpeg_encoder* encoder,
                                        const lf_jpeg_transform_options* options, const dd_file_writer* out,
                                        lf_lossless_turn* turn, dd_error* error)
{
	(void)transformer;
	(void)jpeg;
	(void)encoder;
	(void)options;
	(void)out;
	memset(turn, 0, sizeof *turn);
	turn->unsupported = true;
	return lf_fail(error, DD_UNSUPPORTED, jpeg_none_text);
}
