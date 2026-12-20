// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Tests of the AVI, WAV and AIFF media scans. Each file is built chunk by chunk here, then read whole, cut
// short at every byte near its ends and the edges of its chunks, and with each chunk's size corrupted - where a RIFF
// scan's packet must stay the one lf_read_packet reads.

#include "lf_test_support.h"

#include "lf_base.h"
#include "media_internal.h"

#include "libfiles/media.h"
#include "libfiles/scan.h"
#include "libfiles/write.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

static const char packet_a[] = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF/></x:xmpmeta>";
static const char packet_b[] = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" b=\"1\"><rdf:RDF/></x:xmpmeta>";

/* The text with its terminating NUL. */
static dd_view_u8 ztext(const char* s)
{
	return lft_cat(2, lft_str(s), lft_zeros(1));
}

/* ---- RIFF, little-endian
   ---------------------------------------------------------------------------------------------- */

static dd_view_u8 chunk(const char* id, dd_view_u8 payload)
{
	return lft_riff_chunk_of(id, payload);
}

static dd_view_u8 with_type(const char* type, dd_view_u8 children)
{
	return lft_cat(2, lft_lit(type, 4), children);
}

static dd_view_u8 list(const char* type, dd_view_u8 children)
{
	return chunk("LIST", with_type(type, children));
}

static dd_view_u8 riff(const char* type, dd_view_u8 children)
{
	return chunk("RIFF", with_type(type, children));
}

static dd_view_u8 avih(uint32_t frame_period, uint32_t frames, uint32_t streams, uint32_t width, uint32_t height)
{
	return lft_cat(11, lft_le32(frame_period), lft_le32(0), lft_le32(0), lft_le32(0x910), lft_le32(frames), lft_le32(0),
	               lft_le32(streams), lft_le32(0x100000), lft_le32(width), lft_le32(height), lft_zeros(16));
}

/* A stream header; frame is its rcFrame, left, top, right and bottom. */
static dd_view_u8 strh_framed(const char* type, const char* handler, uint32_t scale, uint32_t rate, uint32_t length,
                              uint32_t sample_size, const uint32_t* frame)
{
	lft_buf b = lft_builder();
	size_t i;

	lft_put(&b, lft_lit(type, 4));
	lft_put_text(&b, handler);
	lft_put_zeros(&b, 4 - strlen(handler));
	lft_put_le32(&b, 0);
	lft_put_le16(&b, 0);
	lft_put_le16(&b, 0);
	lft_put_le32(&b, 0);
	lft_put_le32(&b, scale);
	lft_put_le32(&b, rate);
	lft_put_le32(&b, 0);
	lft_put_le32(&b, length);
	lft_put_le32(&b, 0x100000);
	lft_put_le32(&b, 0xFFFFFFFFu);
	lft_put_le32(&b, sample_size);
	for (i = 0; i < 4; ++i)
	{
		lft_put_le16(&b, frame != NULL ? frame[i] : 0);
	}
	return lft_buf_view(&b);
}

static dd_view_u8 strh(const char* type, const char* handler, uint32_t scale, uint32_t rate, uint32_t length)
{
	return strh_framed(type, handler, scale, rate, length, 0, NULL);
}

/* A BITMAPINFOHEADER, whose size counts what its codec keeps after it, as FFmpeg writes it. */
static dd_view_u8 bitmap_info(uint32_t width, uint32_t height, const char* compression, dd_view_u8 extra)
{
	return lft_cat(9, lft_le32((uint32_t)(40 + extra.len)), lft_le32(width), lft_le32(height), lft_le16(1),
	               lft_le16(24), lft_lit(compression, 4), lft_le32(width * height * 3), lft_zeros(16), extra);
}

static dd_view_u8 wave_format_of(uint32_t tag, uint32_t channels, uint32_t rate, uint32_t align, uint32_t average,
                                 uint32_t bits, dd_view_u8 extra, bool extended)
{
	return lft_cat(8, lft_le16(tag), lft_le16(channels), lft_le32(rate), lft_le32(average), lft_le16(align),
	               lft_le16(bits), extended ? lft_le16((uint32_t)extra.len) : lft_zeros(0),
	               extended ? extra : lft_zeros(0));
}

static dd_view_u8 wave_format(uint32_t tag, uint32_t channels, uint32_t rate, uint32_t align, uint32_t average,
                              uint32_t bits)
{
	return wave_format_of(tag, channels, rate, align, average, bits, lft_zeros(0), true);
}

/* PCMWAVEFORMAT, as most writers give PCM; tag 3 for floating point. */
static dd_view_u8 pcm_format_tagged(uint32_t channels, uint32_t rate, uint32_t bits, uint32_t tag)
{
	const uint32_t align = channels * ((bits + 7) / 8);
	return wave_format_of(tag, channels, rate, align, rate * align, bits, lft_zeros(0), tag != 1);
}

static dd_view_u8 pcm_format(uint32_t channels, uint32_t rate, uint32_t bits)
{
	return pcm_format_tagged(channels, rate, bits, 1);
}

/* WAVEFORMATEXTENSIBLE: samples of container bits holding valid bits, of a KSDATAFORMAT subtype. */
static dd_view_u8 extensible_format(uint32_t channels, uint32_t rate, uint32_t container, uint32_t valid,
                                    uint32_t subtype)
{
	const uint32_t align = channels * container / 8;
	const dd_view_u8 extra = lft_cat(7, lft_le16(valid), lft_le32(channels == 2 ? 3u : 4u), lft_le16(subtype),
	                                 lft_le16(0), lft_le16(0), lft_le16(0x10),
	                                 lft_u8s(8, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71));
	return wave_format_of(0xFFFE, channels, rate, align, rate * align, container, extra, true);
}

static dd_view_u8 vprp(uint32_t aspect_x, uint32_t aspect_y, uint32_t width, uint32_t height, uint32_t fields)
{
	return lft_cat(11, lft_le32(0), lft_le32(0), lft_le32(50), lft_le32(0), lft_le32(0), lft_le16(aspect_y),
	               lft_le16(aspect_x), lft_le32(width), lft_le32(height), lft_le32(fields),
	               lft_zeros(32 * (size_t)fields));
}

/* A frame of Motion JPEG: start of image, a baseline SOF with Y sampled hy x vy and both chroma once, and end of
   image. */
static dd_view_u8 jpeg_frame(uint32_t width, uint32_t height, uint32_t hy, uint32_t vy)
{
	return lft_cat(10, lft_u8s(4, 0xFF, 0xD8, 0xFF, 0xE0), lft_be16(16), lft_str("AVI1"), lft_zeros(10),
	               lft_u8s(2, 0xFF, 0xC0), lft_be16(17), lft_u8s(1, 8), lft_cat(2, lft_be16(height), lft_be16(width)),
	               lft_u8s(10, 3, 1, (int)(hy << 4 | vy), 0, 2, 0x11, 1, 3, 0x11, 1), lft_u8s(2, 0xFF, 0xD9));
}

/* x264's sequence and picture parameter sets for 320 x 240, High profile, 4:2:0, 8 bits. */
static const uint8_t h264_sps[] = {0x67, 0x64, 0x00, 0x0D, 0xAC, 0xD9, 0x41, 0x41, 0xFA, 0x10, 0x00, 0x00,
                                   0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x03, 0x20, 0xF1, 0x42, 0x99, 0x60};
static const uint8_t h264_pps[] = {0x68, 0xEB, 0xE3, 0xCB, 0x22, 0xC0};

static dd_view_u8 sps(void)
{
	return dd_view_u8_make(h264_sps, sizeof h264_sps);
}

static dd_view_u8 pps(void)
{
	return dd_view_u8_make(h264_pps, sizeof h264_pps);
}

static dd_view_u8 avc_config(void)
{
	return lft_cat(6, lft_u8s(6, 1, 0x64, 0, 0x0D, 0xFF, 0xE1), lft_be16((uint32_t)sizeof h264_sps), sps(),
	               lft_u8s(1, 1), lft_be16((uint32_t)sizeof h264_pps), pps());
}

/* FFmpeg's MPEG-4 Part 2 headers for 352 x 288, Simple Profile: the visual object sequence, visual object and video
   object layer. */
static const uint8_t mpeg4_header_bytes[] = {0x00, 0x00, 0x01, 0xB0, 0x01, 0x00, 0x00, 0x01, 0xB5, 0x89, 0x13, 0x00,
                                             0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x20, 0x00, 0xC4, 0x8D, 0x88, 0x00,
                                             0xCD, 0x0B, 0x04, 0x24, 0x14, 0x43, 0x00, 0x00, 0x01, 0xB6};

static dd_view_u8 mpeg4_headers(void)
{
	return dd_view_u8_make(mpeg4_header_bytes, sizeof mpeg4_header_bytes);
}

/* The header DIF block that starts a 625/50 DV frame. */
static dd_view_u8 dv_frame(void)
{
	return lft_cat(3, lft_u8s(8, 0x1F, 0x07, 0x00, 0xBF, 0xF8, 0x78, 0x78, 0x78), lft_fill(72, 0xFF), lft_zeros(400));
}

/* ---- AIFF, big-endian
   ------------------------------------------------------------------------------------------------- */

static dd_view_u8 iff_chunk(const char* id, dd_view_u8 payload)
{
	return lft_cat(4, lft_lit(id, 4), lft_be32((uint32_t)payload.len), payload, lft_zeros(payload.len & 1u));
}

static dd_view_u8 aiff(const char* type, dd_view_u8 chunks)
{
	return lft_cat(4, lft_str("FORM"), lft_be32((uint32_t)(4 + chunks.len)), lft_lit(type, 4), chunks);
}

/* An IEEE 754 80-bit extended number, as COMM keeps a sample rate. */
static dd_view_u8 extended(double value)
{
	int exponent = 0;
	const uint64_t significand = (uint64_t)ldexp(frexp(value, &exponent), 64);
	return lft_cat(3, lft_be16((uint32_t)(exponent - 1 + 16383)), lft_be32((uint32_t)(significand >> 32)),
	               lft_be32((uint32_t)significand));
}

static dd_view_u8 comm_named(uint32_t channels, uint32_t frames, uint32_t bits, double rate, const char* compression,
                             const char* name)
{
	lft_buf b = lft_builder();

	lft_put_be16(&b, channels);
	lft_put_be32(&b, frames);
	lft_put_be16(&b, bits);
	lft_put(&b, extended(rate));
	if (compression != NULL)
	{
		const size_t n = strlen(name);
		lft_put(&b, lft_lit(compression, 4));
		lft_put_u8(&b, (uint32_t)n);
		lft_put_text(&b, name);
		if (n % 2 == 0)
		{
			lft_put_u8(&b, 0);
		}
	}
	return lft_buf_view(&b);
}

static dd_view_u8 comm(uint32_t channels, uint32_t frames, uint32_t bits, double rate)
{
	return comm_named(channels, frames, bits, rate, NULL, NULL);
}

/* An ID3v2.3 tag holding one text frame. */
static dd_view_u8 id3_tag(const char* frame, const char* value)
{
	const dd_view_u8 f = lft_cat(5, lft_lit(frame, 4), lft_be32((uint32_t)strlen(value) + 1), lft_be16(0), lft_zeros(1),
	                             lft_str(value));
	const uint32_t size = (uint32_t)f.len;
	return lft_cat(3, lft_str("ID3"),
	               lft_u8s(7, 3, 0, 0, (int)(size >> 21 & 0x7F), (int)(size >> 14 & 0x7F), (int)(size >> 7 & 0x7F),
	                       (int)(size & 0x7F)),
	               f);
}

/* ---- Reading
   ---------------------------------------------------------------------------------------------------------- */

static const lf_media_scan_result* scan(dd_test* t, dd_view_u8 file)
{
	return lft_media(t, file, LF_SCAN_INTENT_INDEX);
}

static dd_view_u8 xmp_of(const lf_media_scan_result* s)
{
	return dd_block_bytes(&s->block, s->xmp);
}

static dd_string text_at(const lf_media_scan_result* s, dd_ref r)
{
	return lft_media_text(s, r);
}

static const lf_media_stream* first_stream(const lf_media_scan_result* s)
{
	return lft_media_stream(s, 0);
}

/* The file as the writer leaves it after an update. */
static dd_view_u8 edited(dd_test* t, dd_view_u8 file, const lf_metadata_update* u)
{
	lf_write_plan plan;
	lft_mfile out;

	memset(&plan, 0, sizeof plan);
	(void)lf_plan_update(lft_reader(file), u, lft_alloc(), lft_scratch(), lft_arena(), &plan, NULL);
	lft_mfile_init(&out, dd_view_u8_make(NULL, 0));
	if (lf_write_plan_ok(&plan))
	{
		DD_EXPECT_OK(t, lf_write_updated(lft_reader(file), &plan, lft_alloc(), lft_scratch(), &out.writer, NULL));
	}
	return lft_mfile_bytes(&out);
}

/* The reads a scan of the file issues, as a network share charges for each one; zero when the scan does not succeed. */
static uint64_t reads_of(dd_test* t, dd_view_u8 file)
{
	lft_counting_file source;
	dd_pack pack = lft_pack();
	const lf_media_scan_result* out = NULL;

	lft_counting_file_init(&source, file);
	return DD_EXPECT_OK(t, lf_scan_media(&source.reader, NULL, lft_scratch(), &pack, &out, NULL)) && out->success != 0
	           ? source.reads
	           : 0;
}

/* Whether a scan's structure has a row of the key. */
static bool has_row(const lf_media_scan_result* s, const char* key)
{
	const lf_structure_row_list rows = lf_media_scan_structure(s);
	size_t i;
	for (i = 0; i < rows.len; ++i)
	{
		if (dd_string_eq(text_at(s, rows.p[i].key), dd_string_cstr(key)))
		{
			return true;
		}
	}
	return false;
}

/* The value of the first structure row of the key; empty when there is none. */
static dd_string row_value(const lf_media_scan_result* s, const char* key)
{
	const lf_structure_row_list rows = lf_media_scan_structure(s);
	size_t i;
	for (i = 0; i < rows.len; ++i)
	{
		if (dd_string_eq(text_at(s, rows.p[i].key), dd_string_cstr(key)))
		{
			return text_at(s, rows.p[i].value);
		}
	}
	return dd_string_make(NULL, 0);
}

/* ---- Damage
   ----------------------------------------------------------------------------------------------------------- */

/* A sorted set of offsets, as damage collects them. */
typedef struct offset_set
{
	size_t at[4096];
	size_t count;
} offset_set;

static void offset_add(offset_set* s, size_t v)
{
	size_t lo = 0;
	size_t hi = s->count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (s->at[mid] < v)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	if ((lo < s->count && s->at[lo] == v) || s->count == sizeof s->at / sizeof s->at[0])
	{
		return;
	}
	memmove(&s->at[lo + 1], &s->at[lo], (s->count - lo) * sizeof s->at[0]);
	s->at[lo] = v;
	++s->count;
}

static uint32_t size_field(dd_view_u8 file, size_t at, bool big_endian)
{
	return big_endian ? lf_load_be32(file.p + at) : lf_load_le32(file.p + at);
}

/* Where every chunk header starts, at any depth of lists. */
static void chunk_offsets(dd_view_u8 file, size_t pos, size_t end, bool big_endian, offset_set* out, int depth)
{
	while (end > pos && end - pos >= 8)
	{
		const uint32_t size = size_field(file, pos + 4, big_endian);
		const bool nested = memcmp(file.p + pos, "LIST", 4) == 0 || memcmp(file.p + pos, "RIFF", 4) == 0 ||
		                    memcmp(file.p + pos, "RF64", 4) == 0 || memcmp(file.p + pos, "FORM", 4) == 0;
		offset_add(out, pos);
		if (size > end - pos - 8)
		{
			return;
		}
		if (nested && size >= 4 && depth < 4)
		{
			chunk_offsets(file, pos + 12, pos + 8 + size, big_endian, out, depth + 1);
		}
		pos += 8 + (size_t)size + (size & 1u);
	}
}

/* A damaged file reads as an error, or as a result that holds together: streams, finite durations, and for RIFF the
   packet lf_read_packet reads. Null when it does. */
static const char* fault_in(dd_test* t, dd_view_u8 file, bool riff_packet)
{
	const lf_media_scan_result* s = scan(t, file);
	const lf_media_stream_list streams = lf_media_scan_streams(s);
	size_t i;

	if (s->success == 0)
	{
		return text_at(s, s->error.text).len == 0 ? "no error given"
		       : streams.len != 0                 ? "streams with an error"
		                                          : NULL;
	}
	if (streams.len == 0)
	{
		return "no streams";
	}
	if (!isfinite(s->duration) || s->duration < 0)
	{
		return "a bad duration";
	}
	for (i = 0; i < streams.len; ++i)
	{
		if (!isfinite(streams.p[i].duration) || streams.p[i].duration < 0)
		{
			return "a bad stream duration";
		}
	}
	if (riff_packet && !lft_same(xmp_of(s), lft_packet_bytes(t, file)))
	{
		return "a packet read_packet does not read";
	}
	return NULL;
}

static dd_string fault_text(const char* what, uint64_t value, const char* where, uint64_t at, const char* fault)
{
	return lft_concat(6, dd_string_cstr(what), lft_u64_text(value), dd_string_cstr(where),
	                  at != UINT64_MAX ? lft_u64_text(at) : dd_string_make(NULL, 0), dd_string_cstr(": "),
	                  dd_string_cstr(fault));
}

/* The file cut short at every byte near its ends and the edges of its chunks, and with each chunk's size corrupted. The
   first fault found; empty when there is none. */
static dd_string damage(dd_test* t, dd_view_u8 file, bool big_endian, bool riff_packet)
{
	offset_set* offsets = (offset_set*)dd_arena_alloc(lft_arena(), sizeof(offset_set), _Alignof(offset_set));
	offset_set* cuts = (offset_set*)dd_arena_alloc(lft_arena(), sizeof(offset_set), _Alignof(offset_set));
	size_t i;
	size_t k;

	if (!DD_EXPECT(t, offsets != NULL && cuts != NULL))
	{
		return dd_string_make(NULL, 0);
	}
	chunk_offsets(file, 0, file.len, big_endian, offsets, 0);
	for (i = 0; i <= 48 && i <= file.len; ++i)
	{
		offset_add(cuts, i);
		offset_add(cuts, file.len - i);
	}
	for (k = 0; k < offsets->count; ++k)
	{
		const size_t o = offsets->at[k];
		size_t d;
		for (d = 0; d < 24; ++d)
		{
			if (o + d <= file.len)
			{
				offset_add(cuts, o + d);
			}
			if (o >= d)
			{
				offset_add(cuts, o - d);
			}
		}
	}

	for (k = 0; k < cuts->count; ++k)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const char* fault = fault_in(t, lft_cut(file, cuts->at[k]), riff_packet);
		dd_arena_restore(lft_arena(), mark);
		if (fault != NULL)
		{
			return fault_text("cut at ", cuts->at[k], "", UINT64_MAX, fault);
		}
	}

	for (k = 0; k < offsets->count; ++k)
	{
		const size_t o = offsets->at[k];
		const uint32_t size = size_field(file, o + 4, big_endian);
		const uint32_t sizes[] = {0,          1,          3,
		                          4,          7,          size - 1,
		                          size + 1,   size + 2,   (uint32_t)file.len,
		                          0x7FFFFFFF, 0xFFFFFFFE, 0xFFFFFFFF};
		for (i = 0; i < sizeof sizes / sizeof sizes[0]; ++i)
		{
			const dd_arena_mark mark = dd_arena_save(lft_arena());
			const dd_slice_u8 copy = lft_dup(file);
			/* Data that gives no size runs to the end of the file, as FFmpeg reads it, where lf_read_packet walks the
			   audio after its header as chunks. */
			const bool unsized = sizes[i] == 0 && memcmp(file.p + o, "data", 4) == 0;
			const char* fault;

			if (big_endian)
			{
				lft_poke_be32(copy, o + 4, sizes[i]);
			}
			else
			{
				lft_poke_le32(copy, o + 4, sizes[i]);
			}
			fault = fault_in(t, lft_view(copy), riff_packet && !unsized);
			dd_arena_restore(lft_arena(), mark);
			if (fault != NULL)
			{
				return fault_text("size ", sizes[i], " at ", o, fault);
			}
		}
	}
	return dd_string_make(NULL, 0);
}

/* ---- AVI
   -------------------------------------------------------------------------------------------------------------- */

static dd_view_u8 video_strl_with(const char* fourcc, uint32_t width, uint32_t height, uint32_t frames, dd_view_u8 more,
                                  dd_view_u8 extra)
{
	return list("strl", lft_cat(3, chunk("strh", strh("vids", fourcc, 1, 25, frames)),
	                            chunk("strf", bitmap_info(width, height, fourcc, extra)), more));
}

static dd_view_u8 video_strl(const char* fourcc, uint32_t width, uint32_t height, uint32_t frames)
{
	return video_strl_with(fourcc, width, height, frames, lft_zeros(0), lft_zeros(0));
}

/* PCM in AVI, timed as a writer times it: a block a sample, the bytes' rate the stream's. */
static dd_view_u8 pcm_strl_with(uint32_t seconds, dd_view_u8 more)
{
	return list("strl", lft_cat(3, chunk("strh", strh_framed("auds", "", 4, 192000, 48000 * seconds, 4, NULL)),
	                            chunk("strf", wave_format(1, 2, 48000, 4, 192000, 16)), more));
}

static dd_view_u8 pcm_strl(uint32_t seconds)
{
	return pcm_strl_with(seconds, lft_zeros(0));
}

/* An AVI of an MPEG-4 video and PCM audio, ten seconds of each, with what the header and tags hold. */
static dd_view_u8 full_avi(void)
{
	const dd_view_u8 hdrl = list("hdrl", lft_cat(4, chunk("avih", avih(40000, 250, 2, 352, 288)),
	                                             video_strl_with("XVID", 352, 288, 250,
	                                                             lft_cat(2, chunk("strn", ztext("Main video")),
	                                                                     chunk("vprp", vprp(16, 9, 352, 288, 2))),
	                                                             lft_zeros(0)),
	                                             pcm_strl_with(10, chunk("strn", ztext("Commentary"))),
	                                             chunk("IDIT", ztext("Sun Mar 13 15:13:49 2011\n"))));
	const dd_view_u8 info = list("INFO", lft_cat(3, chunk("INAM", ztext("A title")), chunk("IART", ztext("An artist")),
	                                             chunk("ICMT", ztext("Caf\xE9"))));
	const dd_view_u8 late = list("INFO", lft_cat(2, chunk("INAM", ztext("A later title")),
	                                             chunk("IGNR", ztext("Documentary"))));
	const dd_view_u8 movi = list("movi", lft_cat(2, chunk("00dc", mpeg4_headers()), chunk("01wb", lft_zeros(1920))));
	return riff("AVI ", lft_cat(7, hdrl, info, chunk("JUNK", lft_zeros(64)), movi, chunk("idx1", lft_zeros(32)),
	                            chunk("_PMX", lft_text(packet_a)), late));
}

static void media_riff_avi_reads_its_header_streams_and_tags(dd_test* t)
{
	dd_view_u8 file;
	const lf_media_scan_result* s;
	const lf_media_stream* v;
	const lf_media_stream* a;

	lft_begin(t);
	file = full_avi();
	s = scan(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_AVI, s->format);
	DD_EXPECT_STR(t, "AVI", text_at(s, s->brand));
	DD_EXPECT(t, lft_near(s->duration, 10.0));
	DD_EXPECT_EQ_U64(t, 2, lf_media_scan_streams(s).len);

	v = lft_media_stream(s, 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_VIDEO, v->kind);
	DD_EXPECT_EQ_U64(t, 0, v->id);
	DD_EXPECT_STR(t, "mpeg4", text_at(s, v->codec));
	DD_EXPECT_STR(t, "XVID", text_at(s, v->codec_tag));
	DD_EXPECT_STR(t, "Main video", text_at(s, v->title));
	DD_EXPECT_EQ_U64(t, 352, v->video.width);
	DD_EXPECT_EQ_U64(t, 288, v->video.height);
	DD_EXPECT(t, lft_near(v->video.frame_rate, 25.0));
	DD_EXPECT(t, lft_near(v->duration, 10.0));
	/* vprp's 16:9 frame at 352 x 288, which the VOL's square pixels do not override. */
	DD_EXPECT_EQ_U64(t, 16, v->video.pixel_aspect_width);
	DD_EXPECT_EQ_U64(t, 11, v->video.pixel_aspect_height);
	DD_EXPECT(t, v->video.interlaced != 0);
	DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, v->video.chroma);
	DD_EXPECT_EQ_U64(t, 8, v->video.bit_depth);

	a = lft_media_stream(s, 1);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, a->kind);
	DD_EXPECT_EQ_U64(t, 1, a->id);
	DD_EXPECT_STR(t, "pcm", text_at(s, a->codec));
	DD_EXPECT_STR(t, "Commentary", text_at(s, a->title));
	DD_EXPECT_EQ_U64(t, 48000, a->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, a->audio.channels);
	DD_EXPECT_EQ_U64(t, 16, a->audio.bits_per_sample);
	DD_EXPECT_EQ_U64(t, 1536000, a->bit_rate);
	DD_EXPECT(t, lft_near(a->duration, 10.0));

	DD_EXPECT_STR(t, "A title", lft_media_tag(s, "INAM"));
	DD_EXPECT_STR(t, "An artist", lft_media_tag(s, "IART"));
	DD_EXPECT_STR(t, "Caf\xC3\xA9", lft_media_tag(s, "ICMT"));
	DD_EXPECT_STR(t, "Documentary", lft_media_tag(s, "IGNR"));
	DD_EXPECT_STR(t, "Sun Mar 13 15:13:49 2011", lft_media_tag(s, "IDIT"));
	DD_EXPECT_STR(t, "A title", text_at(s, s->properties.title));
	DD_EXPECT_STR(t, "Documentary", text_at(s, s->properties.genre));
	DD_EXPECT_EQ_I64(t, 2011, s->properties.created.year);
	DD_EXPECT_EQ_I64(t, 3, s->properties.created.month);
	DD_EXPECT_EQ_I64(t, 13, s->properties.created.day);
	DD_EXPECT_EQ_I64(t, 15, s->properties.created.hour);
	DD_EXPECT_EQ_I64(t, 49, s->properties.created.second);
	DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_UNSTATED, s->properties.created.zone);

	DD_EXPECT_BYTES(t, lft_text(packet_a), xmp_of(s));
	DD_EXPECT_BYTES(t, lft_packet_bytes(t, file), xmp_of(s));
	DD_EXPECT(t, s->complete != 0);
	lft_end(t);
}

static void media_riff_avi_reads_the_first_chunk_of_a_stream_whose_bitstream_describes_it(dd_test* t)
{
	dd_view_u8 h264;
	dd_view_u8 avc1;
	dd_view_u8 mjpeg;
	dd_view_u8 fields;
	dd_view_u8 dv;
	const lf_media_scan_result* s;

	lft_begin(t);
	/* H.264 with its parameter sets in the stream, after an audio chunk and a dropped frame. */
	h264 = riff("AVI ", lft_cat(2,
	                            list("hdrl", lft_cat(3, chunk("avih", avih(40000, 25, 2, 320, 240)),
	                                                 video_strl("H264", 320, 240, 25), pcm_strl(1))),
	                            list("movi", lft_cat(3, chunk("01wb", lft_zeros(400)), chunk("00dc", lft_zeros(0)),
	                                                 chunk("00dc", lft_cat(5, lft_be32(1), sps(), lft_be32(1), pps(),
	                                                                       lft_fill(64, 0x55)))))));
	s = scan(t, h264);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "h264", text_at(s, first_stream(s)->codec));
	DD_EXPECT_STR(t, "High", text_at(s, first_stream(s)->video.profile));
	DD_EXPECT_EQ_U64(t, 320, first_stream(s)->video.width);
	DD_EXPECT_EQ_U64(t, 240, first_stream(s)->video.height);
	DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, first_stream(s)->video.chroma);
	DD_EXPECT_EQ_U64(t, 8, first_stream(s)->video.bit_depth);

	/* avc1 keeps its configuration after the BITMAPINFOHEADER, so its chunks need not be read. */
	avc1 = riff("AVI ",
	            lft_cat(2,
	                    list("hdrl", lft_cat(2, chunk("avih", avih(40000, 25, 1, 320, 240)),
	                                         video_strl_with("avc1", 320, 240, 25, lft_zeros(0), avc_config()))),
	                    list("movi", chunk("00dc", lft_zeros(64)))));
	s = scan(t, avc1);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "High", text_at(s, first_stream(s)->video.profile));
	DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, first_stream(s)->video.chroma);

	/* Motion JPEG, inside a 'rec ' list: the frame's sampling, 4:2:2. */
	mjpeg = riff("AVI ", lft_cat(2,
	                             list("hdrl", lft_cat(2, chunk("avih", avih(40000, 25, 1, 640, 480)),
	                                                  video_strl("MJPG", 640, 480, 25))),
	                             list("movi", list("rec ", chunk("00dc", jpeg_frame(640, 480, 2, 1))))));
	s = scan(t, mjpeg);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "mjpeg", text_at(s, first_stream(s)->codec));
	DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV422, first_stream(s)->video.chroma);
	DD_EXPECT_EQ_U64(t, 640, first_stream(s)->video.width);
	DD_EXPECT(t, first_stream(s)->video.interlaced == 0);

	/* Interlaced Motion JPEG: each field a picture half the frame's height. */
	fields = riff("AVI ", lft_cat(2,
	                              list("hdrl", lft_cat(2, chunk("avih", avih(40000, 25, 1, 720, 576)),
	                                                   video_strl("MJPG", 720, 576, 25))),
	                              list("movi", chunk("00dc", lft_cat(2, jpeg_frame(720, 288, 2, 1),
	                                                                 jpeg_frame(720, 288, 2, 1))))));
	s = scan(t, fields);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 720, first_stream(s)->video.width);
	DD_EXPECT_EQ_U64(t, 576, first_stream(s)->video.height);
	DD_EXPECT(t, first_stream(s)->video.interlaced != 0);

	/* Type-1 DV: one stream of interleaved DV, its picture from the frame's header. */
	dv = riff("AVI ",
	          lft_cat(2,
	                  list("hdrl", lft_cat(2, chunk("avih", avih(40000, 25, 1, 720, 576)),
	                                       list("strl", lft_cat(2, chunk("strh", strh("iavs", "dvsd", 1, 25, 25)),
	                                                            chunk("strf", lft_zeros(32)))))),
	                  list("movi", chunk("00dc", dv_frame()))));
	s = scan(t, dv);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "dv", text_at(s, first_stream(s)->codec));
	DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_VIDEO, first_stream(s)->kind);
	DD_EXPECT_EQ_U64(t, 720, first_stream(s)->video.width);
	DD_EXPECT_EQ_U64(t, 576, first_stream(s)->video.height);
	DD_EXPECT(t, lft_near(s->duration, 1.0));
	lft_end(t);
}

static void media_riff_avi_without_a_format_keeps_the_stream_header_s_frame_or_the_main_header_s_size(dd_test* t)
{
	static const uint32_t frame[4] = {0, 0, 320, 180};
	const lf_media_scan_result* s;

	lft_begin(t);
	s = scan(t, riff("AVI ",
	                 lft_cat(2,
	                         list("hdrl",
	                              lft_cat(3, chunk("avih", avih(40000, 50, 2, 640, 360)),
	                                      list("strl", chunk("strh", strh_framed("vids", "XVID", 1, 25, 50, 0, frame))),
	                                      list("strl", chunk("strh", strh("vids", "XVID", 0, 0, 50))))),
	                         list("movi", lft_zeros(0)))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 2, lf_media_scan_streams(s).len);
	DD_EXPECT_EQ_U64(t, 320, lft_media_stream(s, 0)->video.width);
	DD_EXPECT_EQ_U64(t, 180, lft_media_stream(s, 0)->video.height);
	DD_EXPECT_EQ_U64(t, 640, lft_media_stream(s, 1)->video.width);
	DD_EXPECT_EQ_U64(t, 360, lft_media_stream(s, 1)->video.height);
	/* Without a rate the main header's frame period times the stream, as FFmpeg times it. */
	DD_EXPECT(t, lft_near(lft_media_stream(s, 1)->video.frame_rate, 25.0));
	DD_EXPECT(t, lft_near(lft_media_stream(s, 1)->duration, 2.0));
	lft_end(t);
}

static void media_riff_avi_reads_opendml_s_frame_count_and_further_forms(dd_test* t)
{
	dd_view_u8 hdrl;
	dd_view_u8 avix;
	dd_view_u8 file;
	const lf_media_scan_result* s;

	lft_begin(t);
	hdrl = list("hdrl", lft_cat(3, chunk("avih", avih(40000, 300, 1, 352, 288)), video_strl("XVID", 352, 288, 300),
	                            list("odml", chunk("dmlh", lft_cat(2, lft_le32(500), lft_zeros(244))))));
	avix = riff("AVIX", list("movi", chunk("00dc", lft_fill(16, 1))));

	file = lft_cat(2,
	               riff("AVI ", lft_cat(4, hdrl, list("movi", chunk("00dc", mpeg4_headers())),
	                                    chunk("idx1", lft_zeros(16)), chunk("_PMX", lft_text(packet_a)))),
	               avix);
	s = scan(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "AVI OpenDML", text_at(s, s->brand));
	/* The stream header counts the first form's frames; dmlh counts all of them. */
	DD_EXPECT(t, lft_near(s->duration, 20.0));
	DD_EXPECT(t, lft_near(first_stream(s)->duration, 20.0));
	DD_EXPECT_BYTES(t, lft_text(packet_a), xmp_of(s));
	DD_EXPECT_BYTES(t, lft_packet_bytes(t, file), xmp_of(s));

	/* A packet in a further form is read only when the first has none after its movie data. */
	file = lft_cat(2, riff("AVI ", lft_cat(2, hdrl, list("movi", chunk("00dc", mpeg4_headers())))),
	               riff("AVIX",
	                    lft_cat(2, list("movi", chunk("00dc", lft_fill(16, 1))), chunk("_PMX", lft_text(packet_b)))));
	s = scan(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_BYTES(t, lft_text(packet_b), xmp_of(s));
	DD_EXPECT_BYTES(t, lft_packet_bytes(t, file), xmp_of(s));

	/* A further form cut short leaves the packet unread, as lf_read_packet leaves it. */
	file = lft_cat(2,
	               riff("AVI ", lft_cat(3, hdrl, list("movi", chunk("00dc", mpeg4_headers())),
	                                    chunk("_PMX", lft_text(packet_a)))),
	               avix);
	file = lft_cut(file, file.len - 6);
	s = scan(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "AVI OpenDML", text_at(s, s->brand));
	DD_EXPECT_EQ_U64(t, 0, xmp_of(s).len);
	DD_EXPECT_EQ_U64(t, 0, lft_packet_bytes(t, file).len);
	lft_end(t);
}

/* A Nikon tag entry: its id, then its text with a NUL, sized. */
static void nikon_entry(lft_buf* nikon, uint32_t tag, const char* value)
{
	lft_put_le16(nikon, tag);
	lft_put_le16(nikon, (uint32_t)strlen(value) + 1);
	lft_put_text(nikon, value);
	lft_put_u8(nikon, 0);
}

static void media_riff_avi_reads_nikon_s_tags_and_a_camera_s_exif(dd_test* t)
{
	lft_buf nikon;
	lft_buf ifd;
	dd_view_u8 avif;
	dd_view_u8 file;
	const lf_media_scan_result* s;
	const lf_media_stream* stream;

	lft_begin(t);
	nikon = lft_builder();
	nikon_entry(&nikon, 0x03, "NIKON");
	nikon_entry(&nikon, 0x04, "COOLPIX P7000");
	nikon_entry(&nikon, 0x05, "Ver.1.0");
	nikon_entry(&nikon, 0x13, "2011:03:13 15:13:49");

	/* A little-endian IFD whose offsets count from its start: Make, Model and the Exif IFD with the original date. */
	ifd = lft_builder();
	lft_put_le16(&ifd, 3);
	lft_put(&ifd, lft_cat(4, lft_le16(0x010F), lft_le16(2), lft_le32(7), lft_le32(50)));
	lft_put(&ifd, lft_cat(4, lft_le16(0x0110), lft_le16(2), lft_le32(6), lft_le32(58)));
	lft_put(&ifd, lft_cat(4, lft_le16(0x8769), lft_le16(4), lft_le32(1), lft_le32(64)));
	lft_put_le32(&ifd, 0);
	lft_put_zeros(&ifd, 50 - ifd.len);
	lft_put(&ifd, ztext("PENTAX"));
	lft_put_u8(&ifd, 0);
	lft_put(&ifd, ztext("Optio"));
	lft_put_zeros(&ifd, 64 - ifd.len);
	lft_put(&ifd, lft_cat(6, lft_le16(1), lft_le16(0x9003), lft_le16(2), lft_le32(20), lft_le32(82), lft_le32(0)));
	lft_put(&ifd, ztext("2010:01:02 03:04:05"));
	avif = lft_cat(3, lft_str("AVIF"), lft_zeros(4), lft_buf_view(&ifd));

	file = riff("AVI ",
	            lft_cat(3,
	                    list("hdrl", lft_cat(2, chunk("avih", avih(40000, 25, 1, 352, 288)),
	                                         video_strl_with("XVID", 352, 288, 25, chunk("strd", avif), lft_zeros(0)))),
	                    list("ncdt", lft_cat(3, chunk("ncvr", lft_zeros(10)), chunk("nctg", lft_buf_view(&nikon)),
	                                         chunk("ncth", lft_fill(33, 0xFF)))),
	                    list("movi", chunk("00dc", mpeg4_headers()))));

	s = scan(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "NIKON", lft_media_tag(s, "Make"));
	DD_EXPECT_STR(t, "COOLPIX P7000", lft_media_tag(s, "Model"));
	DD_EXPECT_STR(t, "2011:03:13 15:13:49", lft_media_tag(s, "DateTimeOriginal"));
	DD_EXPECT_STR(t, "", lft_media_tag(s, "Software"));
	DD_EXPECT_STR(t, "NIKON", text_at(s, s->properties.camera_make));
	DD_EXPECT_STR(t, "COOLPIX P7000", text_at(s, s->properties.camera_model));
	DD_EXPECT_EQ_I64(t, 2011, s->properties.created.year);
	DD_EXPECT_EQ_I64(t, 13, s->properties.created.minute);

	stream = first_stream(s);
	DD_EXPECT_STR(t, "PENTAX", lft_stream_tag(s, stream, "Make"));
	DD_EXPECT_STR(t, "Optio", lft_stream_tag(s, stream, "Model"));
	DD_EXPECT_STR(t, "2010:01:02 03:04:05", lft_stream_tag(s, stream, "DateTimeOriginal"));
	lft_end(t);
}

static void media_riff_avi_whose_movie_data_gives_no_size_reads_to_the_end_without_walking_it(dd_test* t)
{
	lft_buf b;
	const lf_media_scan_result* s;
	dd_view_u8 frame;
	size_t i;

	lft_begin(t);
	/* A capture that stopped before its sizes were written: RIFF and movi both zero. */
	b = lft_builder();
	lft_put(&b, lft_cat(3, lft_str("RIFF"), lft_le32(0), lft_str("AVI ")));
	lft_put(&b,
	        list("hdrl", lft_cat(2, chunk("avih", avih(40000, 100, 1, 320, 240)), video_strl("MJPG", 320, 240, 100))));
	lft_put(&b, lft_cat(3, lft_str("LIST"), lft_le32(0), lft_str("movi")));
	frame = chunk("00dc", lft_cat(2, jpeg_frame(320, 240, 2, 2), lft_fill(40000, 0x11)));
	for (i = 0; i < 100; ++i)
	{
		lft_put(&b, frame);
	}
	lft_put(&b, chunk("_PMX", lft_text(packet_a)));

	s = scan(t, lft_buf_view(&b));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, lft_near(s->duration, 4.0));
	DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, first_stream(s)->video.chroma);
	DD_EXPECT_EQ_U64(t, 0, xmp_of(s).len);
	DD_EXPECT(t, reads_of(t, lft_buf_view(&b)) <= 1);
	lft_end(t);
}

static void media_riff_avi_costs_a_read_for_its_header_and_one_for_its_end(dd_test* t)
{
	lft_buf movi;
	dd_view_u8 file;
	const lf_media_scan_result* s;
	int i;

	lft_begin(t);
	movi = lft_builder();
	lft_put(&movi, chunk("00dc", lft_cat(2, mpeg4_headers(), lft_fill(20000, 0x22))));
	for (i = 1; i < 400; ++i)
	{
		lft_put(&movi, chunk(i % 2 != 0 ? "01wb" : "00dc", lft_fill(i % 2 != 0 ? (size_t)7680 : (size_t)20000, 0x22)));
	}

	file = riff("AVI ", lft_cat(6,
	                            list("hdrl", lft_cat(3, chunk("avih", avih(40000, 200, 2, 352, 288)),
	                                                 video_strl("XVID", 352, 288, 200), pcm_strl(8))),
	                            list("INFO", chunk("ISFT", ztext("Lavf"))),
	                            chunk("LIST", lft_cat(2, lft_str("movi"), lft_buf_view(&movi))),
	                            chunk("idx1", lft_zeros(6400)), chunk("_PMX", lft_text(packet_a)),
	                            list("INFO", chunk("IART", ztext("Read on the way to the end")))));

	DD_EXPECT(t, file.len > (size_t)5 << 20);
	DD_EXPECT(t, reads_of(t, file) <= 2);
	s = scan(t, file);
	DD_EXPECT_BYTES(t, lft_text(packet_a), xmp_of(s));
	DD_EXPECT_STR(t, "Read on the way to the end", lft_media_tag(s, "IART"));
	lft_end(t);
}

static void media_riff_avi_numbers_its_streams_as_ffmpeg_does_past_a_padding_stream(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	/* A 'pads' stream is no stream to FFmpeg, but movi still names the streams after it by their place. */
	s = scan(t,
	         riff("AVI ",
	              lft_cat(2,
	                      list("hdrl", lft_cat(4, chunk("avih", avih(40000, 25, 3, 640, 480)),
	                                           video_strl_with("MJPG", 640, 480, 25,
	                                                           chunk("inam", ztext("Lower-case name")), lft_zeros(0)),
	                                           list("strl", lft_cat(2, chunk("strh", strh("pads", "", 1, 25, 0)),
	                                                                chunk("strf", lft_zeros(8)))),
	                                           pcm_strl_with(1, chunk("isft", ztext("A writer"))))),
	                      list("movi",
	                           lft_cat(2, chunk("02wb", lft_zeros(16)), chunk("00dc", jpeg_frame(640, 480, 2, 2)))))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 2, lf_media_scan_streams(s).len);
	DD_EXPECT_EQ_U64(t, 0, lft_media_stream(s, 0)->id);
	DD_EXPECT_EQ_U64(t, 1, lft_media_stream(s, 1)->id);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, lft_media_stream(s, 1)->kind);
	DD_EXPECT_EQ_U64(t, LF_CHROMA_FORMAT_YUV420, lft_media_stream(s, 0)->video.chroma);
	DD_EXPECT_STR(t, "Lower-case name", lft_stream_tag(s, lft_media_stream(s, 0), "inam"));
	DD_EXPECT_EQ_U64(t, 0, lf_block_media_tags(&s->block, lft_media_stream(s, 1)->tags).len);
	lft_end(t);
}

static void media_riff_avi_reads_info_on_both_sides_of_its_movie_data_the_side_before_it_first(dd_test* t)
{
	dd_view_u8 info;
	dd_view_u8 file;
	dd_view_u8 late;
	const lf_media_scan_result* s;
	lf_media_text_list comments;

	lft_begin(t);
	/* An INFO item of odd size without its pad puts the next a byte early. */
	info = lft_cat(7, lft_str("INFO"), lft_str("INAM"), lft_le32(5), lft_str("Title"), lft_str("IART"), lft_le32(6),
	               lft_str("Artist"));
	file = riff("AVI ", lft_cat(6,
	                            list("hdrl", lft_cat(2, chunk("avih", avih(40000, 25, 1, 352, 288)),
	                                                 video_strl("XVID", 352, 288, 25))),
	                            chunk("LIST", info), list("movi", chunk("00dc", mpeg4_headers())),
	                            chunk("idx1", lft_zeros(16)), chunk("_PMX", lft_text(packet_a)),
	                            /* A field of its own, and one the list before the movie data gives too, which wins. */
	                            list("INFO", lft_cat(2, chunk("ICMT", ztext("After the movie")),
	                                                 chunk("INAM", ztext("Late title"))))));

	s = scan(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "Title", lft_media_tag(s, "INAM"));
	DD_EXPECT_STR(t, "Artist", lft_media_tag(s, "IART"));
	DD_EXPECT_STR(t, "After the movie", lft_media_tag(s, "ICMT"));
	DD_EXPECT_EQ_U64(t, 1, lft_media_tag_count(s, "INAM"));
	DD_EXPECT_STR(t, "Title", text_at(s, s->properties.title));
	DD_EXPECT_STR(t, "Artist", text_at(s, s->properties.artist));
	comments = lf_block_media_texts(&s->block, s->properties.comments);
	DD_EXPECT(t, comments.len != 0 && dd_string_eq(text_at(s, comments.p[0].text), dd_string_cstr("After the movie")));
	DD_EXPECT_BYTES(t, lft_text(packet_a), xmp_of(s));

	/* Without a list before the movie data, the one after it gives every field, as in Byzantium.avi. */
	late = riff("AVI ", lft_cat(5,
	                            list("hdrl", lft_cat(2, chunk("avih", avih(40000, 25, 1, 352, 288)),
	                                                 video_strl("XVID", 352, 288, 25))),
	                            list("movi", chunk("00dc", mpeg4_headers())), chunk("idx1", lft_zeros(16)),
	                            chunk("_PMX", lft_text(packet_a)), list("INFO", chunk("INAM", ztext("Byzantium")))));
	s = scan(t, late);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "Byzantium", lft_media_tag(s, "INAM"));
	DD_EXPECT_STR(t, "Byzantium", text_at(s, s->properties.title));
	lft_end(t);
}

/* INFO items of four-letter ids from first on, each holding "v". */
static dd_view_u8 info_items(int first, int count)
{
	lft_buf b = lft_builder();
	int n;
	for (n = first; n < first + count; ++n)
	{
		const char id[5] = {'I', (char)('A' + n / 676 % 26), (char)('A' + n / 26 % 26), (char)('A' + n % 26), 0};
		lft_put(&b, chunk(id, ztext("v")));
	}
	return lft_buf_view(&b);
}

/* Every INFO item was kept, and each field after the movie data was looked for among those before it: a file of them
   cost the product of the two. A scan reads as many items as Matroska's keeps tags. */
static void media_riff_avi_reads_at_most_4096_info_items(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	s = scan(t, riff("AVI ", lft_cat(5,
	                                 list("hdrl", lft_cat(2, chunk("avih", avih(40000, 25, 1, 352, 288)),
	                                                      video_strl("XVID", 352, 288, 25))),
	                                 list("INFO", info_items(0, 5000)), list("movi", chunk("00dc", mpeg4_headers())),
	                                 chunk("idx1", lft_zeros(16)), list("INFO", info_items(5000, 5000)))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, lf_media_scan_tags(s).len != 0);
	DD_EXPECT(t, lf_media_scan_tags(s).len <= 4096);
	lft_end(t);
}

static void media_riff_avi_shows_an_edit_to_its_info_wherever_its_lists_lie(dd_test* t)
{
	static const char new_title[] = "A new title, longer than the old one";
	dd_view_u8 hdrl;
	dd_view_u8 movi;
	dd_view_u8 late;
	dd_view_u8 old;
	lf_metadata_update u;
	const lf_media_scan_result* s;

	lft_begin(t);
	hdrl = list("hdrl", lft_cat(2, chunk("avih", avih(40000, 25, 1, 352, 288)), video_strl("XVID", 352, 288, 25)));
	movi = list("movi", chunk("00dc", mpeg4_headers()));
	late = list("INFO", lft_cat(2, chunk("INAM", ztext("Late")), chunk("IART", ztext("Someone"))));
	old = list("INFO", chunk("INAM", ztext("Old")));

	memset(&u, 0, sizeof u);
	u.legacy.has_title = true;
	u.legacy.title = dd_string_cstr(new_title);

	/* The list before the movie data is edited, in the JUNK after it, and is read over the one after. */
	s = scan(t, edited(t,
	                   riff("AVI ", lft_cat(6, hdrl, old, chunk("JUNK", lft_zeros(200)), movi,
	                                        chunk("idx1", lft_zeros(16)), late)),
	                   &u));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, new_title, text_at(s, s->properties.title));
	DD_EXPECT_STR(t, new_title, lft_media_tag(s, "INAM"));
	DD_EXPECT_STR(t, "Someone", text_at(s, s->properties.artist));

	/* With no room before the movie data the edited list goes to the end of the form, after the other. */
	s = scan(t, edited(t, riff("AVI ", lft_cat(5, hdrl, old, movi, chunk("idx1", lft_zeros(16)), late)), &u));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, new_title, text_at(s, s->properties.title));
	DD_EXPECT_STR(t, "Someone", text_at(s, s->properties.artist));

	/* The only list, after the movie data, is the one edited. */
	s = scan(t, edited(t, riff("AVI ", lft_cat(4, hdrl, movi, chunk("idx1", lft_zeros(16)), late)), &u));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, new_title, text_at(s, s->properties.title));
	DD_EXPECT_STR(t, "Someone", text_at(s, s->properties.artist));
	lft_end(t);
}

static void media_riff_avi_walks_further_forms_by_their_headers_alone(dd_test* t)
{
	dd_view_u8 hdrl;
	dd_view_u8 avix;
	lft_buf file;
	const lf_media_scan_result* s;
	int i;

	lft_begin(t);
	hdrl = list("hdrl", lft_cat(3, chunk("avih", avih(40000, 100, 1, 352, 288)), video_strl("XVID", 352, 288, 100),
	                            list("odml", chunk("dmlh", lft_cat(2, lft_le32(800), lft_zeros(244))))));
	file = lft_builder();
	lft_put(&file,
	        riff("AVI ", lft_cat(3, hdrl, list("movi", chunk("00dc", lft_cat(2, mpeg4_headers(), lft_fill(300000, 1)))),
	                             chunk("idx1", lft_zeros(16)))));
	avix = riff("AVIX", list("movi", lft_cat(2, chunk("00dc", lft_fill(300000, 2)), chunk("ix00", lft_zeros(32)))));
	for (i = 0; i < 7; ++i)
	{
		lft_put(&file, avix);
	}

	s = scan(t, lft_buf_view(&file));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "AVI OpenDML", text_at(s, s->brand));
	DD_EXPECT(t, lft_near(s->duration, 32.0));
	/* A read for the header and the first form's end, and one for each further form, as lf_read_packet costs: the
	   packet is read only from a file whose every form is whole. */
	DD_EXPECT(t, reads_of(t, lft_buf_view(&file)) <= 1 + 7);
	lft_end(t);
}

static void media_riff_avi_refuses_a_file_without_a_header_or_streams(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	s = scan(t, riff("AVI ", list("movi", chunk("00dc", lft_zeros(8)))));
	DD_EXPECT(t, s->success == 0);
	DD_EXPECT(t, text_at(s, s->error.text).len != 0);

	s = scan(t, riff("AVI ",
	                 lft_cat(2, list("hdrl", chunk("avih", avih(40000, 1, 0, 1, 1))), list("movi", lft_zeros(0)))));
	DD_EXPECT(t, s->success == 0);
	DD_EXPECT(t, text_at(s, s->error.text).len != 0);
	lft_end(t);
}

static void media_riff_avi_lists_its_forms_chunks_and_streams_to_inspect(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	s = lft_media(t, full_avi(), LF_SCAN_INTENT_INSPECT);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, has_row(s, "Summary (8)"));
	DD_EXPECT(t, has_row(s, "Streams (2)"));
	DD_EXPECT(t, has_row(s, "LIST movi"));
	DD_EXPECT(t, has_row(s, "_PMX"));
	DD_EXPECT(t, has_row(s, "Stream 1"));
	DD_EXPECT_EQ_U64(t, 0, lf_media_scan_structure(scan(t, full_avi())).len);
	lft_end(t);
}

static void media_riff_avi_survives_being_cut_short_and_having_its_sizes_corrupted(dd_test* t)
{
	dd_view_u8 hdrl;
	dd_view_u8 open_dml;

	lft_begin(t);
	DD_EXPECT_STR(t, "", damage(t, full_avi(), false, true));

	hdrl = list("hdrl", lft_cat(3, chunk("avih", avih(40000, 300, 1, 352, 288)), video_strl("MJPG", 352, 288, 300),
	                            list("odml", chunk("dmlh", lft_cat(2, lft_le32(500), lft_zeros(4))))));
	open_dml = lft_cat(2,
	                   riff("AVI ", lft_cat(3, hdrl, list("movi", chunk("00dc", jpeg_frame(352, 288, 2, 2))),
	                                        chunk("_PMX", lft_text(packet_a)))),
	                   riff("AVIX", lft_cat(2, list("movi", chunk("00dc", lft_fill(16, 1))),
	                                        chunk("_PMX", lft_text(packet_b)))));
	DD_EXPECT_STR(t, "", damage(t, open_dml, false, true));
	lft_end(t);
}

/* ---- WAV
   -------------------------------------------------------------------------------------------------------------- */

static dd_view_u8 wav(dd_view_u8 chunks)
{
	return riff("WAVE", chunks);
}

static void put_le64(dd_slice_u8 b, size_t at, uint64_t v)
{
	lft_poke_le32(b, at, (uint32_t)v);
	lft_poke_le32(b, at + 4, (uint32_t)(v >> 32));
}

/* An RF64 or BW64 file that leaves the form's and the data's sizes to its ds64 chunk. */
static dd_view_u8 wav64(const char* id, dd_view_u8 format, dd_view_u8 data, uint64_t samples, dd_view_u8 after)
{
	lft_buf body = lft_builder();
	dd_slice_u8 b;

	lft_put_text(&body, "WAVE");
	lft_put_text(&body, "ds64");
	lft_put_le32(&body, 28);
	lft_put_zeros(&body, 28);
	lft_put(&body, chunk("fmt ", format));
	lft_put_text(&body, "data");
	lft_put_le32(&body, 0xFFFFFFFFu);
	lft_put(&body, data);
	if ((data.len & 1u) != 0)
	{
		lft_put_u8(&body, 0);
	}
	lft_put(&body, after);

	b = lft_dup(lft_buf_view(&body));
	if (b.len >= 36)
	{
		put_le64(b, 12, b.len);
		put_le64(b, 20, data.len);
		put_le64(b, 28, samples);
	}
	return lft_cat(3, lft_lit(id, 4), lft_le32(0xFFFFFFFFu), lft_view(b));
}

/* MPEG-1 Layer 3 in WAVE, its MPEGLAYER3WAVEFORMAT's twelve bytes after WAVEFORMATEX. */
static dd_view_u8 mp3_format(uint32_t average)
{
	return wave_format_of(0x55, 2, 44100, 1, average, 0,
	                      lft_cat(5, lft_le16(1), lft_le32(2), lft_le16(1), lft_le16(1), lft_le16(0)), true);
}

static dd_view_u8 bext(void)
{
	return lft_cat(13, lft_str("A description"), lft_zeros(256 - 13), lft_str("Originator"), lft_zeros(32 - 10),
	               lft_str("REF-1"), lft_zeros(32 - 5), lft_str("2011-03-13"), lft_str("15:13:49"), lft_le32(0),
	               lft_le32(0), lft_le16(1), lft_zeros(64 + 10 + 180), lft_str("A=PCM,F=48000,W=16\r\n"));
}

static dd_view_u8 tagged_wav(void)
{
	return wav(lft_cat(9, chunk("fmt ", pcm_format(2, 48000, 16)), chunk("bext", bext()),
	                   list("INFO", lft_cat(2, chunk("INAM", ztext("Info title")), chunk("ICMT", ztext("A comment")))),
	                   chunk("DISP", lft_cat(2, lft_le32(1), ztext("Display title"))),
	                   chunk("DISP", lft_cat(2, lft_le32(8), lft_zeros(40))),
	                   chunk("iXML", ztext("<BWFXML><PROJECT>P</PROJECT></BWFXML>")), chunk("data", lft_zeros(19200)),
	                   chunk("id3 ", id3_tag("TIT2", "ID3 title")), chunk("_PMX", lft_text(packet_a))));
}

static void media_riff_wav_reads_pcm_at_every_depth(dd_test* t)
{
	static const struct
	{
		uint32_t bits;
		uint32_t tag;
		bool float_samples;
	} depths[] = {{8, 1, false}, {16, 1, false}, {24, 1, false}, {32, 1, false}, {32, 3, true}, {64, 3, true}};
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof depths / sizeof depths[0]; ++i)
	{
		const uint32_t align = 2 * ((depths[i].bits + 7) / 8);
		/* Half a second at 8 kHz. Samples of one size are timed by the data, so a wrong fact count is no matter. */
		const lf_media_scan_result* s =
			scan(t, wav(lft_cat(3, chunk("fmt ", pcm_format_tagged(2, 8000, depths[i].bits, depths[i].tag)),
		                        chunk("fact", lft_le32(1)), chunk("data", lft_zeros(4000 * (size_t)align)))));
		const lf_media_stream* a = first_stream(s);

		DD_EXPECT(t, s->success != 0);
		DD_EXPECT_STR(t, "WAVE", text_at(s, s->brand));
		DD_EXPECT_EQ_U64(t, 1, lf_media_scan_streams(s).len);
		DD_EXPECT_EQ_U64(t, 0, a->id);
		DD_EXPECT_EQ_U64(t, LF_MEDIA_STREAM_KIND_AUDIO, a->kind);
		DD_EXPECT_STR(t, "pcm", text_at(s, a->codec));
		DD_EXPECT_EQ_U64(t, depths[i].bits, a->audio.bits_per_sample);
		DD_EXPECT(t, (a->audio.float_samples != 0) == depths[i].float_samples);
		DD_EXPECT_EQ_U64(t, 8000, a->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 2, a->audio.channels);
		DD_EXPECT(t, lft_near(a->duration, 0.5));
		DD_EXPECT(t, lft_near(s->duration, 0.5));
		DD_EXPECT_EQ_U64(t, (uint64_t)8000 * align * 8, a->bit_rate);
		DD_EXPECT(t, s->complete != 0);
	}
	lft_end(t);
}

static void media_riff_wav_reads_an_extensible_format_by_its_subtype(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	/* 24-bit samples in 32-bit containers, a quarter of a second. */
	s = scan(t, wav(lft_cat(2, chunk("fmt ", extensible_format(2, 48000, 32, 24, 1)),
	                        chunk("data", lft_zeros(48000 * 8 / 4)))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "pcm", text_at(s, first_stream(s)->codec));
	DD_EXPECT_EQ_U64(t, 24, first_stream(s)->audio.bits_per_sample);
	DD_EXPECT(t, first_stream(s)->audio.float_samples == 0);
	DD_EXPECT(t, lft_near(s->duration, 0.25));
	DD_EXPECT_EQ_U64(t, (uint64_t)48000 * 8 * 8, first_stream(s)->bit_rate);

	s = scan(t, wav(lft_cat(2, chunk("fmt ", extensible_format(2, 48000, 32, 32, 3)),
	                        chunk("data", lft_zeros(48000 * 8)))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "pcm", text_at(s, first_stream(s)->codec));
	DD_EXPECT(t, first_stream(s)->audio.float_samples != 0);
	DD_EXPECT(t, lft_near(s->duration, 1.0));
	lft_end(t);
}

static void media_riff_wav_times_a_compressed_format_by_its_fact_chunk(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	/* IMA ADPCM, four bits a sample in blocks of 1017: a second of mono at 22050 Hz. */
	s = scan(t, wav(lft_cat(3, chunk("fmt ", wave_format_of(0x11, 1, 22050, 512, 11100, 4, lft_le16(1017), true)),
	                        chunk("fact", lft_le32(22050)), chunk("data", lft_zeros(11264)))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, text_at(s, first_stream(s)->codec).len != 0);
	DD_EXPECT(t, lft_near(s->duration, 1.0));
	DD_EXPECT_EQ_U64(t, 88800, first_stream(s)->bit_rate);

	/* MP3 whose fact counts two seconds, where its average rate would make its data 1.6. */
	s = scan(t, wav(lft_cat(3, chunk("fmt ", mp3_format(20000)), chunk("fact", lft_le32(88200)),
	                        chunk("data", lft_zeros(32000)))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "mp3", text_at(s, first_stream(s)->codec));
	DD_EXPECT_EQ_U64(t, 0, first_stream(s)->audio.bits_per_sample);
	DD_EXPECT(t, lft_near(s->duration, 2.0));

	s = scan(t, wav(lft_cat(2, chunk("fmt ", mp3_format(20000)), chunk("data", lft_zeros(32000)))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, lft_near(s->duration, 1.6));
	lft_end(t);
}

static void media_riff_wav_reads_rf64_and_bw64_sizes_from_ds64(dd_test* t)
{
	dd_view_u8 file;
	const lf_media_scan_result* s;

	lft_begin(t);
	file = wav64("RF64", pcm_format(2, 44100, 16), lft_zeros(44100 * 2), 22050,
	             lft_cat(2, list("INFO", chunk("INAM", ztext("Long"))), chunk("_PMX", lft_text(packet_a))));
	s = scan(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "RF64", text_at(s, s->brand));
	DD_EXPECT(t, lft_near(s->duration, 0.5));
	DD_EXPECT_STR(t, "Long", lft_media_tag(s, "INAM"));
	/* lf_read_packet reads RIFF forms only. */
	DD_EXPECT_EQ_U64(t, 0, xmp_of(s).len);
	DD_EXPECT_EQ_U64(t, 0, lft_packet_bytes(t, file).len);

	/* Compressed, it is timed by ds64's count of samples. */
	file = wav64("BW64", mp3_format(16000), lft_zeros(16000), 88200, lft_zeros(0));
	s = scan(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "BW64", text_at(s, s->brand));
	DD_EXPECT(t, lft_near(s->duration, 2.0));
	lft_end(t);
}

static void media_riff_wav_reads_bext_disp_ixml_and_an_id3_chunk(dd_test* t)
{
	dd_view_u8 file;
	const lf_media_scan_result* s;

	lft_begin(t);
	file = tagged_wav();
	s = scan(t, file);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, lft_near(s->duration, 0.1));
	DD_EXPECT_STR(t, "A description", lft_media_tag(s, "Description"));
	DD_EXPECT_STR(t, "Originator", lft_media_tag(s, "Originator"));
	DD_EXPECT_STR(t, "REF-1", lft_media_tag(s, "OriginatorReference"));
	DD_EXPECT_STR(t, "2011-03-13", lft_media_tag(s, "OriginationDate"));
	DD_EXPECT_STR(t, "15:13:49", lft_media_tag(s, "OriginationTime"));
	DD_EXPECT_STR(t, "A=PCM,F=48000,W=16", lft_media_tag(s, "CodingHistory"));
	DD_EXPECT_STR(t, "Info title", lft_media_tag(s, "INAM"));
	DD_EXPECT_STR(t, "Display title", lft_media_tag(s, "DISP"));
	DD_EXPECT_STR(t, "<BWFXML><PROJECT>P</PROJECT></BWFXML>", lft_media_tag(s, "iXML"));
	DD_EXPECT_STR(t, "ID3 title", lft_media_tag(s, "TIT2"));

	/* The toolkit reads DISP's title over the others. */
	DD_EXPECT_STR(t, "Display title", text_at(s, s->properties.title));
	DD_EXPECT_EQ_I64(t, 2011, s->properties.created.year);
	DD_EXPECT_EQ_I64(t, 3, s->properties.created.month);
	DD_EXPECT_EQ_I64(t, 13, s->properties.created.day);
	DD_EXPECT(t, s->properties.created.has_time != 0);
	DD_EXPECT_EQ_I64(t, 15, s->properties.created.hour);
	DD_EXPECT_EQ_I64(t, 13, s->properties.created.minute);
	DD_EXPECT_EQ_I64(t, 49, s->properties.created.second);
	DD_EXPECT_EQ_U64(t, LF_TIME_ZONE_UNSTATED, s->properties.created.zone);

	DD_EXPECT_BYTES(t, lft_text(packet_a), xmp_of(s));
	DD_EXPECT_BYTES(t, lft_packet_bytes(t, file), xmp_of(s));
	lft_end(t);
}

static void media_riff_wav_takes_its_last_packet(dd_test* t)
{
	dd_view_u8 file;
	const lf_media_scan_result* s;

	lft_begin(t);
	file = wav(lft_cat(4, chunk("fmt ", pcm_format(1, 8000, 8)), chunk("_PMX", lft_text(packet_a)),
	                   chunk("data", lft_zeros(800)), chunk("_PMX", lft_text(packet_b))));
	s = scan(t, file);
	DD_EXPECT_BYTES(t, lft_text(packet_b), xmp_of(s));
	DD_EXPECT_BYTES(t, lft_packet_bytes(t, file), xmp_of(s));
	lft_end(t);
}

static void media_riff_wav_reads_an_info_list_named_in_lower_case_as_ffmpeg_does(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	s = scan(t, wav(lft_cat(3, chunk("fmt ", pcm_format(1, 8000, 8)), chunk("data", lft_zeros(800)),
	                        chunk("list", with_type("INFO", chunk("IART", ztext("Someone")))))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "Someone", lft_media_tag(s, "IART"));
	lft_end(t);
}

static void media_riff_wav_reads_data_that_gives_no_size_or_more_than_the_file_holds_to_the_end_of_the_file(dd_test* t)
{
	dd_view_u8 streamed;
	dd_view_u8 cut;
	const lf_media_scan_result* s;

	lft_begin(t);
	/* A stream that was never finished: RIFF and data sizes unwritten, a second of audio after. */
	streamed = lft_cat(7, lft_str("RIFF"), lft_le32(0xFFFFFFFFu), lft_str("WAVE"),
	                   chunk("fmt ", pcm_format(1, 8000, 16)), lft_str("data"), lft_le32(0), lft_fill(16000, 0x41));
	s = scan(t, streamed);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, lft_near(s->duration, 1.0));
	DD_EXPECT_EQ_U64(t, 0, xmp_of(s).len);

	/* A capture cut short: its data says two seconds, the file holds one. */
	cut = lft_cut(wav(lft_cat(3, chunk("fmt ", pcm_format(1, 8000, 16)), chunk("data", lft_zeros(32000)),
	                          chunk("_PMX", lft_text(packet_a)))),
	              44 + 16000);
	s = scan(t, cut);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, lft_near(s->duration, 1.0));
	DD_EXPECT_EQ_U64(t, 0, xmp_of(s).len);
	lft_end(t);
}

static void media_riff_wav_costs_a_read_for_its_header_and_one_for_what_follows_its_data(dd_test* t)
{
	dd_view_u8 file;

	lft_begin(t);
	file = wav(lft_cat(4, chunk("fmt ", pcm_format(2, 48000, 16)), chunk("data", lft_zeros((size_t)8 << 20)),
	                   list("INFO", chunk("INAM", ztext("Title"))), chunk("_PMX", lft_text(packet_a))));
	DD_EXPECT(t, reads_of(t, file) <= 2);
	DD_EXPECT_BYTES(t, lft_text(packet_a), xmp_of(scan(t, file)));
	lft_end(t);
}

static void media_riff_wav_refuses_a_file_without_a_whole_format(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	s = scan(t, wav(chunk("data", lft_zeros(100))));
	DD_EXPECT(t, s->success == 0);
	DD_EXPECT(t, text_at(s, s->error.text).len != 0);

	s = scan(t, wav(lft_cat(2, chunk("fmt ", lft_fill(6, 1)), chunk("data", lft_zeros(100)))));
	DD_EXPECT(t, s->success == 0);
	lft_end(t);
}

static void media_riff_wav_lists_its_chunks_to_inspect(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	s = lft_media(t, tagged_wav(), LF_SCAN_INTENT_INSPECT);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT(t, has_row(s, "RIFF WAVE"));
	DD_EXPECT(t, has_row(s, "fmt "));
	DD_EXPECT(t, has_row(s, "bext"));
	DD_EXPECT(t, has_row(s, "Sample rate"));
	DD_EXPECT(t, has_row(s, "Chunks (10)"));
	lft_end(t);
}

static void media_riff_wav_survives_being_cut_short_and_having_its_sizes_corrupted(dd_test* t)
{
	lft_begin(t);
	DD_EXPECT_STR(t, "", damage(t, tagged_wav(), false, true));
	DD_EXPECT_STR(t, "",
	              damage(t,
	                     wav(lft_cat(4, chunk("fmt ", mp3_format(20000)), chunk("fact", lft_le32(88200)),
	                                 chunk("data", lft_zeros(3001)), chunk("_PMX", lft_text(packet_b)))),
	                     false, true));
	DD_EXPECT_STR(t, "",
	              damage(t,
	                     wav64("RF64", pcm_format(2, 44100, 16), lft_zeros(4410), 1102,
	                           lft_cat(2, list("INFO", chunk("INAM", ztext("Long"))),
	                                   chunk("_PMX", lft_text(packet_a)))),
	                     false, true));
	lft_end(t);
}

/* ---- AIFF
   ------------------------------------------------------------------------------------------------------------- */

/* An APPL chunk of a signature and what follows it. */
static dd_view_u8 appl(const char* signature, dd_view_u8 data)
{
	return iff_chunk("APPL", lft_cat(2, lft_lit(signature, 4), data));
}

/* Sound data: its offset and block size, both zero, and the samples. */
static dd_view_u8 ssnd(size_t samples)
{
	return iff_chunk("SSND", lft_cat(3, lft_be32(0), lft_be32(0), lft_zeros(samples)));
}

static void media_riff_aiff_reads_its_comm_chunk_text_and_packet(dd_test* t)
{
	const lf_media_scan_result* s;
	const lf_media_stream* a;

	lft_begin(t);
	s = scan(t, aiff("AIFF", lft_cat(10, iff_chunk("COMM", comm(2, 22050, 16, 44100)),
	                                 iff_chunk("NAME", lft_str("A name")), iff_chunk("AUTH", lft_str("An author")),
	                                 iff_chunk("(c) ", lft_str("2011 Someone")), iff_chunk("ANNO", lft_str("A note")),
	                                 appl("XMP ", lft_text(packet_a)), appl("stoc", lft_zeros(12)), ssnd(22050 * 4),
	                                 iff_chunk("ID3 ", id3_tag("TIT2", "ID3 title")),
	                                 appl("XMP ", lft_cat(2, lft_text(packet_b), lft_zeros(3))))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, LF_MEDIA_FORMAT_AIFF, s->format);
	DD_EXPECT_STR(t, "AIFF", text_at(s, s->brand));
	DD_EXPECT(t, lft_near(s->duration, 0.5));
	DD_EXPECT_EQ_U64(t, 1, lf_media_scan_streams(s).len);

	a = first_stream(s);
	DD_EXPECT_EQ_U64(t, 0, a->id);
	DD_EXPECT_STR(t, "pcm", text_at(s, a->codec));
	DD_EXPECT_STR(t, "", text_at(s, a->codec_tag));
	DD_EXPECT_EQ_U64(t, 16, a->audio.bits_per_sample);
	DD_EXPECT(t, a->audio.float_samples == 0);
	DD_EXPECT_EQ_U64(t, 44100, a->audio.sample_rate);
	DD_EXPECT_EQ_U64(t, 2, a->audio.channels);
	DD_EXPECT_EQ_U64(t, 1411200, a->bit_rate);
	DD_EXPECT(t, lft_near(a->duration, 0.5));
	DD_EXPECT(t, s->complete != 0);

	DD_EXPECT_STR(t, "A name", lft_media_tag(s, "NAME"));
	DD_EXPECT_STR(t, "An author", lft_media_tag(s, "AUTH"));
	DD_EXPECT_STR(t, "2011 Someone", lft_media_tag(s, "(c) "));
	DD_EXPECT_STR(t, "A note", lft_media_tag(s, "ANNO"));
	DD_EXPECT_STR(t, "ID3 title", lft_media_tag(s, "TIT2"));
	/* The ID3 chunk follows NAME, and its title is the one FFmpeg leaves. */
	DD_EXPECT_STR(t, "ID3 title", text_at(s, s->properties.title));

	/* The toolkit reads the last packet. */
	DD_EXPECT_BYTES(t, lft_text(packet_b), xmp_of(s));
	lft_end(t);
}

static void media_riff_aifc_names_its_compression(dd_test* t)
{
	/* numSampleFrames counts packets, of 64 frames for IMA4, 6 for MACE and 160 for GSM; QDesign's packets are
	   described in a chunk this does not read. A codec of null is the one the WAVE tag names. */
	static const struct
	{
		const char* type;
		uint32_t sample_size;
		const char* codec;
		uint32_t wave_tag;
		uint32_t bits;
		bool float_samples;
		double duration;
	} variants[] = {
		{"NONE", 16, "pcm", 0, 16, false, 1.0},          {"twos", 16, "pcm", 0, 16, false, 1.0},
		{"sowt", 24, "pcm", 0, 24, false, 1.0},          {"raw ", 8, "pcm", 0, 8, false, 1.0},
		{"in24", 24, "pcm", 0, 24, false, 1.0},          {"in32", 32, "pcm", 0, 32, false, 1.0},
		{"fl32", 32, "pcm", 0, 32, true, 1.0},           {"FL32", 32, "pcm", 0, 32, true, 1.0},
		{"fl64", 64, "pcm", 0, 64, true, 1.0},           {"FL64", 64, "pcm", 0, 64, true, 1.0},
		{"ulaw", 16, NULL, 0x0007, 0, false, 1.0},       {"alaw", 16, NULL, 0x0006, 0, false, 1.0},
		{"ima4", 16, "adpcm_ima_qt", 0, 0, false, 64.0}, {"MAC3", 8, "mace3", 0, 0, false, 6.0},
		{"MAC6", 8, "mace6", 0, 0, false, 6.0},          {"GSM ", 16, "gsm", 0, 0, false, 160.0},
		{"QDM2", 16, "qdm2", 0, 0, false, 0.0},
	};
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof variants / sizeof variants[0]; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const char* wave_codec = variants[i].codec != NULL ? variants[i].codec
		                                                   : lf_codec_from_wave_tag((uint16_t)variants[i].wave_tag);
		const lf_media_scan_result* s = scan(t, aiff("AIFC",
		                                             lft_cat(3, iff_chunk("FVER", lft_be32(0xA2805140u)),
		                                                     iff_chunk("COMM",
		                                                               comm_named(1, 8000, variants[i].sample_size,
		                                                                          8000, variants[i].type, "a codec")),
		                                                     ssnd(64))));
		const lf_media_stream* a = first_stream(s);

		DD_EXPECT(t, s->success != 0);
		DD_EXPECT_STR(t, "AIFC", text_at(s, s->brand));
		DD_EXPECT_EQ_U64(t, 1, lf_media_scan_streams(s).len);
		DD_EXPECT_STR(t, wave_codec != NULL ? wave_codec : "", text_at(s, a->codec));
		DD_EXPECT_STR(t, variants[i].type, text_at(s, a->codec_tag));
		DD_EXPECT_EQ_U64(t, variants[i].bits, a->audio.bits_per_sample);
		DD_EXPECT(t, (a->audio.float_samples != 0) == variants[i].float_samples);
		DD_EXPECT_EQ_U64(t, 8000, a->audio.sample_rate);
		DD_EXPECT_EQ_U64(t, 1, a->audio.channels);
		DD_EXPECT(t, lft_near(a->duration, variants[i].duration));
		dd_arena_restore(lft_arena(), mark);
	}
	lft_end(t);
}

static void media_riff_aiff_reads_every_common_sample_rate(dd_test* t)
{
	static const double rates[] = {8000.0,  11025.0, 16000.0, 22050.0,  32000.0,  44100.0,
	                               48000.0, 88200.0, 96000.0, 176400.0, 192000.0, 384000.0};
	const lf_media_scan_result* s;
	dd_slice_u8 negative;
	size_t i;

	lft_begin(t);
	for (i = 0; i < sizeof rates / sizeof rates[0]; ++i)
	{
		s = scan(t, aiff("AIFF",
		                 lft_cat(2, iff_chunk("COMM", comm(2, 1000, 16, rates[i])), iff_chunk("SSND", lft_zeros(8)))));
		DD_EXPECT(t, s->success != 0);
		DD_EXPECT_EQ_U64(t, (uint32_t)rates[i], first_stream(s)->audio.sample_rate);
	}

	/* The old Macintosh rate, 22254.5454... Hz, rounds as FFmpeg rounds it. */
	s = scan(t, aiff("AIFF", iff_chunk("COMM", comm(1, 1000, 8, 22254.545454545454))));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 22255, first_stream(s)->audio.sample_rate);

	/* A negative rate is none. */
	negative = lft_dup(aiff("AIFF", iff_chunk("COMM", comm(1, 1000, 8, 44100))));
	if (negative.len > 12 + 8 + 8)
	{
		lft_poke(negative, 12 + 8 + 8, negative.p[12 + 8 + 8] | 0x80u);
	}
	s = scan(t, lft_view(negative));
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_EQ_U64(t, 0, first_stream(s)->audio.sample_rate);
	DD_EXPECT(t, s->complete == 0);
	lft_end(t);
}

static void media_riff_aiff_refuses_a_file_without_a_whole_comm_chunk(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	s = scan(t, aiff("AIFF", iff_chunk("SSND", lft_zeros(64))));
	DD_EXPECT(t, s->success == 0);
	DD_EXPECT(t, text_at(s, s->error.text).len != 0);

	s = scan(t, aiff("AIFF", lft_cat(2, iff_chunk("COMM", lft_zeros(10)), iff_chunk("SSND", lft_zeros(64)))));
	DD_EXPECT(t, s->success == 0);
	lft_end(t);
}

static void media_riff_aiff_lists_its_chunks_to_inspect(dd_test* t)
{
	const lf_media_scan_result* s;

	lft_begin(t);
	s = lft_media(t,
	              aiff("AIFC", lft_cat(2, iff_chunk("COMM", comm_named(2, 100, 16, 48000, "sowt", "little endian")),
	                                   ssnd(400))),
	              LF_SCAN_INTENT_INSPECT);
	DD_EXPECT(t, s->success != 0);
	DD_EXPECT_STR(t, "sowt, little endian", row_value(s, "Compression"));
	DD_EXPECT(t, has_row(s, "COMM"));
	DD_EXPECT(t, has_row(s, "SSND"));
	DD_EXPECT(t, has_row(s, "Chunks (2)"));
	lft_end(t);
}

static void media_riff_aiff_survives_being_cut_short_and_having_its_sizes_corrupted(dd_test* t)
{
	dd_view_u8 file;

	lft_begin(t);
	file = aiff("AIFC", lft_cat(6, iff_chunk("FVER", lft_be32(0xA2805140u)),
	                            iff_chunk("COMM", comm_named(2, 100, 16, 44100, "NONE", "not compressed")),
	                            iff_chunk("NAME", lft_str("odd")), iff_chunk("ID3 ", id3_tag("TIT2", "ID3 title")),
	                            ssnd(400), appl("XMP ", lft_text(packet_a))));
	DD_EXPECT_STR(t, "", damage(t, file, true, false));
	lft_end(t);
}

static void media_riff_files_read_back_the_edits_they_keep_outside_the_packet(dd_test* t)
{
	/* An AVI's IDIT keeps the date taken, which its scan reads over INFO's creation date, as a packet's Date Created
	   stands over its CreateDate. A Broadcast WAV's bext keeps when it was recorded, which its scan reads over INFO's
	   and an edit leaves as it is: the edited date reads from the packet. */
	lft_begin(t);
	lft_check_round_trip(t, "avi", full_avi(),
	                     (uint32_t)(LFT_FIELD_ARTIST | LFT_FIELD_COMMENT | LFT_FIELD_COPYRIGHT | LFT_FIELD_GENRE |
	                                LFT_FIELD_TAKEN | LFT_FIELD_TITLE | LFT_FIELD_YEAR));
	lft_check_round_trip(t, "tagged wav", tagged_wav(),
	                     (uint32_t)(LFT_FIELD_ARTIST | LFT_FIELD_COMMENT | LFT_FIELD_COPYRIGHT | LFT_FIELD_GENRE |
	                                LFT_FIELD_TITLE | LFT_FIELD_YEAR));
	lft_end(t);
}

static const dd_test_case media_riff_cases[] = {
	{"media_riff_avi_reads_its_header_streams_and_tags", media_riff_avi_reads_its_header_streams_and_tags},
	{"media_riff_avi_reads_the_first_chunk_of_a_stream_whose_bitstream_describes_it",
     media_riff_avi_reads_the_first_chunk_of_a_stream_whose_bitstream_describes_it},
	{"media_riff_avi_without_a_format_keeps_the_stream_header_s_frame_or_the_main_header_s_size",
     media_riff_avi_without_a_format_keeps_the_stream_header_s_frame_or_the_main_header_s_size},
	{"media_riff_avi_reads_opendml_s_frame_count_and_further_forms",
     media_riff_avi_reads_opendml_s_frame_count_and_further_forms},
	{"media_riff_avi_reads_nikon_s_tags_and_a_camera_s_exif", media_riff_avi_reads_nikon_s_tags_and_a_camera_s_exif},
	{"media_riff_avi_whose_movie_data_gives_no_size_reads_to_the_end_without_walking_it",
     media_riff_avi_whose_movie_data_gives_no_size_reads_to_the_end_without_walking_it},
	{"media_riff_avi_costs_a_read_for_its_header_and_one_for_its_end",
     media_riff_avi_costs_a_read_for_its_header_and_one_for_its_end},
	{"media_riff_avi_numbers_its_streams_as_ffmpeg_does_past_a_padding_stream",
     media_riff_avi_numbers_its_streams_as_ffmpeg_does_past_a_padding_stream},
	{"media_riff_avi_reads_info_on_both_sides_of_its_movie_data_the_side_before_it_first",
     media_riff_avi_reads_info_on_both_sides_of_its_movie_data_the_side_before_it_first},
	{"media_riff_avi_reads_at_most_4096_info_items", media_riff_avi_reads_at_most_4096_info_items},
	{"media_riff_avi_shows_an_edit_to_its_info_wherever_its_lists_lie",
     media_riff_avi_shows_an_edit_to_its_info_wherever_its_lists_lie},
	{"media_riff_avi_walks_further_forms_by_their_headers_alone",
     media_riff_avi_walks_further_forms_by_their_headers_alone},
	{"media_riff_avi_refuses_a_file_without_a_header_or_streams",
     media_riff_avi_refuses_a_file_without_a_header_or_streams},
	{"media_riff_avi_lists_its_forms_chunks_and_streams_to_inspect",
     media_riff_avi_lists_its_forms_chunks_and_streams_to_inspect},
	{"media_riff_avi_survives_being_cut_short_and_having_its_sizes_corrupted",
     media_riff_avi_survives_being_cut_short_and_having_its_sizes_corrupted},
	{"media_riff_wav_reads_pcm_at_every_depth", media_riff_wav_reads_pcm_at_every_depth},
	{"media_riff_wav_reads_an_extensible_format_by_its_subtype",
     media_riff_wav_reads_an_extensible_format_by_its_subtype},
	{"media_riff_wav_times_a_compressed_format_by_its_fact_chunk",
     media_riff_wav_times_a_compressed_format_by_its_fact_chunk},
	{"media_riff_wav_reads_rf64_and_bw64_sizes_from_ds64", media_riff_wav_reads_rf64_and_bw64_sizes_from_ds64},
	{"media_riff_wav_reads_bext_disp_ixml_and_an_id3_chunk", media_riff_wav_reads_bext_disp_ixml_and_an_id3_chunk},
	{"media_riff_wav_takes_its_last_packet", media_riff_wav_takes_its_last_packet},
	{"media_riff_wav_reads_an_info_list_named_in_lower_case_as_ffmpeg_does",
     media_riff_wav_reads_an_info_list_named_in_lower_case_as_ffmpeg_does},
	{"media_riff_wav_reads_data_that_gives_no_size_or_more_than_the_file_holds_to_the_end_of_the_file",
     media_riff_wav_reads_data_that_gives_no_size_or_more_than_the_file_holds_to_the_end_of_the_file},
	{"media_riff_wav_costs_a_read_for_its_header_and_one_for_what_follows_its_data",
     media_riff_wav_costs_a_read_for_its_header_and_one_for_what_follows_its_data},
	{"media_riff_wav_refuses_a_file_without_a_whole_format", media_riff_wav_refuses_a_file_without_a_whole_format},
	{"media_riff_wav_lists_its_chunks_to_inspect", media_riff_wav_lists_its_chunks_to_inspect},
	{"media_riff_wav_survives_being_cut_short_and_having_its_sizes_corrupted",
     media_riff_wav_survives_being_cut_short_and_having_its_sizes_corrupted},
	{"media_riff_aiff_reads_its_comm_chunk_text_and_packet", media_riff_aiff_reads_its_comm_chunk_text_and_packet},
	{"media_riff_aifc_names_its_compression", media_riff_aifc_names_its_compression},
	{"media_riff_aiff_reads_every_common_sample_rate", media_riff_aiff_reads_every_common_sample_rate},
	{"media_riff_aiff_refuses_a_file_without_a_whole_comm_chunk",
     media_riff_aiff_refuses_a_file_without_a_whole_comm_chunk},
	{"media_riff_aiff_lists_its_chunks_to_inspect", media_riff_aiff_lists_its_chunks_to_inspect},
	{"media_riff_aiff_survives_being_cut_short_and_having_its_sizes_corrupted",
     media_riff_aiff_survives_being_cut_short_and_having_its_sizes_corrupted},
	{"media_riff_files_read_back_the_edits_they_keep_outside_the_packet",
     media_riff_files_read_back_the_edits_they_keep_outside_the_packet},
};

const dd_test_suite lf_media_riff_suite = {"media_riff", media_riff_cases,
                                           sizeof media_riff_cases / sizeof media_riff_cases[0]};
