// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Tests for writing ISO base media and QuickTime files. Every update here is applied as a live file would be,
// in place, and the media bytes are checked to be exactly where they were.

#include "lf_test_support.h"

#include "lf_base.h"
#include "libfiles/identify.h"
#include "libfiles/write.h"
#include "libfiles/xmp.h"

#include <stdint.h>
#include <string.h>

static const size_t npos = SIZE_MAX;

/* The parts a test movie holds beyond its file type, movie header, track and media. */
enum
{
	WITH_UDTA = 1,
	MDAT_TO_END = 2,
	MOOV_LAST = 4
};

static dd_view_u8 mvhd_v0(void)
{
	return lft_iso_box("mvhd", lft_cat(6, lft_zeros(4), lft_be32(100), lft_be32(200), lft_be32(600), lft_be32(6000),
	                                   lft_zeros(80)));
}

static dd_view_u8 media(void)
{
	return lft_fill(64, 0xAB);
}

/* A movie of brand, with the parts asked for; udta_free is the size of a free box in the user data, as other tools
   leave one, or zero. */
static dd_view_u8 make_movie(const char* brand, uint32_t parts, uint32_t udta_free)
{
	dd_view_u8 moov_payload = lft_cat(2, mvhd_v0(), lft_iso_box("trak", lft_fill(40, 0x11)));
	dd_view_u8 moov;
	dd_view_u8 ftyp;
	dd_slice_u8 mdat;

	if ((parts & WITH_UDTA) != 0 || udta_free != 0)
	{
		dd_view_u8 user_data = lft_iso_box("\xa9nam", lft_str("name"));
		if (udta_free != 0)
		{
			user_data = lft_cat(2, user_data, lft_iso_box("free", lft_zeros(udta_free - 8)));
		}
		moov_payload = lft_cat(2, moov_payload, lft_iso_box("udta", user_data));
	}
	moov = lft_iso_box("moov", moov_payload);
	ftyp = lft_iso_box("ftyp", lft_cat(3, lft_lit(brand, 4), lft_be32(0), lft_lit(brand, 4)));
	mdat = lft_dup(lft_iso_box("mdat", media()));
	if ((parts & MDAT_TO_END) != 0)
	{
		lft_poke_be32(mdat, 0, 0);
	}
	return (parts & MOOV_LAST) != 0 ? lft_cat(3, ftyp, lft_view(mdat), moov) : lft_cat(3, ftyp, moov, lft_view(mdat));
}

/* Where needle is in file at or after from; npos when it is not. */
static size_t find_bytes(dd_view_u8 file, dd_view_u8 needle, size_t from)
{
	size_t i;
	if (needle.len == 0 || from > file.len || file.len - from < needle.len)
	{
		return npos;
	}
	for (i = from; i <= file.len - needle.len; ++i)
	{
		if (memcmp(file.p + i, needle.p, needle.len) == 0)
		{
			return i;
		}
	}
	return npos;
}

static size_t find_text(dd_view_u8 file, const char* text, size_t from)
{
	return find_bytes(file, lft_text(text), from);
}

/* The types of the top-level boxes, as a reader walks them; none when one runs past the end. */
typedef struct box_types
{
	uint32_t type[32];
	size_t count;
} box_types;

static box_types top_level(dd_view_u8 file)
{
	box_types out;
	size_t pos = 0;

	memset(&out, 0, sizeof out);
	while (file.len - pos >= 8)
	{
		uint64_t size = lf_load_be32(file.p + pos);
		if (size == 0)
		{
			size = file.len - pos;
		}
		if (size < 8 || size > file.len - pos || out.count == sizeof out.type / sizeof out.type[0])
		{
			out.count = 0;
			return out;
		}
		out.type[out.count++] = lf_load_be32(file.p + pos + 4);
		pos += (size_t)size;
	}
	return out;
}

static size_t count_of(const box_types* types, const char* type)
{
	const uint32_t want = lf_load_be32((const uint8_t*)type);
	size_t n = 0;
	size_t i;
	for (i = 0; i < types->count; ++i)
	{
		n += types->type[i] == want ? 1u : 0u;
	}
	return n;
}

/* The first box of type; the count when there is none. */
static size_t index_of(const box_types* types, const char* type)
{
	const uint32_t want = lf_load_be32((const uint8_t*)type);
	size_t i = 0;
	while (i < types->count && types->type[i] != want)
	{
		++i;
	}
	return i;
}

/* An XMP packet with its Rating set; null, with the test failed, when it cannot be made. */
static lf_xmp_meta* rated(dd_test* t, int32_t rating)
{
	lf_xmp_meta* meta = lft_xmp(t);
	if (meta != NULL)
	{
		(void)lf_xmp_set_property_int(meta, LF_XMP_NS_XMP, dd_string_cstr("Rating"), rating, 0);
	}
	return meta;
}

static lf_metadata_update with_packet(const lf_xmp_meta* packet)
{
	lf_metadata_update u;
	memset(&u, 0, sizeof u);
	u.xmp = packet;
	return u;
}

/* The plan a file's update makes, its replacements in the test's arena. */
static lf_write_plan plan_of(dd_view_u8 file, const lf_metadata_update* u)
{
	lf_write_plan plan;
	memset(&plan, 0, sizeof plan);
	(void)lf_plan_update(lft_reader(file), u, lft_alloc(), lft_scratch(), lft_arena(), &plan, NULL);
	return plan;
}

typedef struct written
{
	dd_view_u8 file;
	lf_write_plan plan;
} written;

/* Applied as to a live file: in place, appending at the end. */
static written update_live(dd_test* t, dd_view_u8 file, const lf_metadata_update* u)
{
	written out;
	lft_mfile live;

	out.plan = plan_of(file, u);
	lft_mfile_init(&live, file);
	if (lf_write_plan_patchable(&out.plan))
	{
		DD_EXPECT_OK(t, lf_write_in_place(&live.reader, &live.writer, &out.plan, NULL));
	}
	out.file = lft_mfile_bytes(&live);
	return out;
}

static int32_t rating_of(dd_test* t, dd_view_u8 file)
{
	const lf_packet_result* packet = lft_read_packet(t, file);
	dd_string text;
	lf_xmp_meta* meta;
	int32_t rating = -99;

	if (packet == NULL)
	{
		return -100;
	}
	text = lft_block_text(&packet->block, packet->packet);
	if (packet->readable == 0 || text.len == 0)
	{
		return -100;
	}
	meta = lft_xmp_parsed(t, text);
	if (meta != NULL)
	{
		(void)lf_xmp_get_property_int(meta, LF_XMP_NS_XMP, dd_string_cstr("Rating"), &rating, NULL);
	}
	return rating;
}

static bool media_unmoved(dd_view_u8 before, dd_view_u8 after)
{
	const dd_view_u8 m = media();
	const size_t at = find_bytes(before, m, 0);
	return at != npos && after.len >= at + m.len && memcmp(after.p + at, m.p, m.len) == 0;
}

/* Checks that wherever the update is interrupted, the file reads whole, its media where it was and its rating either
   the old or the new; returns how many states an interruption could leave. */
static size_t check_interruptions(dd_test* t, dd_view_u8 original, const lf_metadata_update* u, int32_t old_rating,
                                  int32_t new_rating)
{
	const lf_write_plan plan = plan_of(original, u);
	lft_recording* live = (lft_recording*)dd_arena_alloc(lft_arena(), sizeof(lft_recording), _Alignof(lft_recording));
	lft_views states = {NULL, 0};
	size_t i;

	DD_EXPECT(t, lf_write_plan_patchable(&plan));
	if (DD_EXPECT(t, live != NULL))
	{
		lft_recording_init(live, original);
		DD_EXPECT_OK(t, lf_write_in_place(&live->reader, &live->writer, &plan, NULL));
		states = lft_interrupted_states(original, live->writes, live->write_count);
	}
	DD_EXPECT(t, states.len != 0);

	for (i = 0; i < states.len; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(lft_arena());
		const dd_view_u8 state = states.p[i];
		const lf_packet_result* packet = lft_read_packet(t, state);
		const box_types types = top_level(state);
		const int32_t rating = rating_of(t, state);

		DD_EXPECT(t, packet != NULL && packet->readable != 0);
		DD_EXPECT(t, types.count != 0);
		DD_EXPECT(t, count_of(&types, "moov") >= 1);
		DD_EXPECT(t, media_unmoved(original, state));
		DD_EXPECT(t, rating == old_rating || rating == new_rating);
		dd_arena_restore(lft_arena(), mark);
	}
	if (states.len != 0)
	{
		DD_EXPECT_EQ_I64(t, new_rating, rating_of(t, states.p[states.len - 1]));
	}
	return states.len;
}

static void an_mp4_is_told_apart_from_a_photo_in_the_same_container(dd_test* t)
{
	lft_begin(t);
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_MP4, (uint32_t)lf_detect_file_format(make_movie("isom", 0, 0)));
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_MP4, (uint32_t)lf_detect_file_format(make_movie("qt  ", 0, 0)));
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_UNKNOWN, (uint32_t)lf_detect_file_format(make_movie("crx ", 0, 0)));
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_HEIF, (uint32_t)lf_detect_file_format(make_movie("heic", 0, 0)));
	DD_EXPECT_EQ_U64(t, LF_FILE_FORMAT_HEIF, (uint32_t)lf_detect_file_format(make_movie("avif", 0, 0)));
	lft_end(t);
}

static void an_mp4_gains_its_packet_in_a_box_appended_at_the_end(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	written result;

	lft_begin(t);
	original = make_movie("isom", 0, 0);
	u = with_packet(rated(t, 4));
	result = update_live(t, original, &u);

	DD_EXPECT(t, lf_write_plan_ok(&result.plan));
	DD_EXPECT(t, lf_write_plan_patchable(&result.plan));
	DD_EXPECT(t, !lf_write_plan_in_place(&result.plan));
	DD_EXPECT_EQ_I64(t, 4, rating_of(t, result.file));
	DD_EXPECT(t, result.file.len >= original.len && memcmp(result.file.p, original.p, original.len) == 0);
	DD_EXPECT(t, find_text(result.file, "uuid", 0) > original.len - 8);
	lft_end(t);
}

static void an_mp4_packet_that_fits_is_patched_where_it_lies(dd_test* t)
{
	lf_metadata_update u;
	lf_metadata_update v;
	written once;
	written twice;

	lft_begin(t);
	u = with_packet(rated(t, 2));
	once = update_live(t, make_movie("isom", 0, 0), &u);
	v = with_packet(rated(t, 5));
	twice = update_live(t, once.file, &v);

	DD_EXPECT(t, lf_write_plan_in_place(&twice.plan));
	DD_EXPECT_EQ_U64(t, once.file.len, twice.file.len);
	DD_EXPECT_EQ_I64(t, 5, rating_of(t, twice.file));
	lft_end(t);
}

static bool after_movie(dd_view_u8 file)
{
	const box_types types = top_level(file);
	return count_of(&types, "moov") == 1 && count_of(&types, "uuid") == 1 &&
	       index_of(&types, "moov") < index_of(&types, "uuid");
}

/* A serialized packet with its Rating set. */
static dd_view_u8 packet_rated(dd_test* t, int32_t rating)
{
	const lf_xmp_meta* meta = rated(t, rating);
	const dd_string text = meta != NULL ? lft_serialized(meta, NULL) : dd_string_make(NULL, 0);
	return lft_bytes(text.p, text.len);
}

static void an_mp4_packet_always_follows_the_movie_box_where_ffmpeg_reads_it(dd_test* t)
{
	lf_xmp_meta* meta;
	lf_metadata_update u;
	lf_metadata_update legacy_only;
	lf_metadata_update three;
	written once;
	written moved;
	written kept;
	written result;
	dd_view_u8 uuid_box;
	dd_view_u8 plain;
	dd_view_u8 before_movie;
	size_t ftyp_size;

	lft_begin(t);
	/* A packet that fits where it lies goes after the movie box when that moves to the end. */
	meta = rated(t, 2);
	u = with_packet(meta);
	once = update_live(t, make_movie("isom", WITH_UDTA, 0), &u);
	u.legacy.has_rating = true;
	u.legacy.rating = 2;
	moved = update_live(t, once.file, &u);
	DD_EXPECT(t, after_movie(moved.file));
	DD_EXPECT_EQ_I64(t, 2, rating_of(t, moved.file));

	/* So does the packet a file holds when the update leaves it as it is. */
	memset(&legacy_only, 0, sizeof legacy_only);
	legacy_only.legacy.has_keywords = true;
	legacy_only.legacy.keywords = lft_strings(1, "beach");
	kept = update_live(t, once.file, &legacy_only);
	DD_EXPECT(t, after_movie(kept.file));
	DD_EXPECT_EQ_I64(t, 2, rating_of(t, kept.file));

	/* A packet another tool put before the movie box, where FFmpeg cannot see it, is moved after it. */
	uuid_box = lft_iso_box("uuid", lft_cat(2,
	                                       lft_u8s(16, 0xBE, 0x7A, 0xCF, 0xCB, 0x97, 0xA9, 0x42, 0xE8, 0x9C, 0x71, 0x99,
	                                               0x94, 0x91, 0xE3, 0xAF, 0xAC),
	                                       packet_rated(t, 1)));
	plain = make_movie("isom", 0, 0);
	ftyp_size = plain.len >= 4 ? lf_load_be32(plain.p) : 0;
	before_movie = lft_cat(3, lft_cut(plain, ftyp_size), uuid_box, lft_from(plain, ftyp_size));
	DD_EXPECT_EQ_I64(t, 1, rating_of(t, before_movie));

	three = with_packet(rated(t, 3));
	result = update_live(t, before_movie, &three);
	DD_EXPECT(t, after_movie(result.file));
	DD_EXPECT_EQ_I64(t, 3, rating_of(t, result.file));
	lft_end(t);
}

static void an_mp4_whose_movie_box_must_grow_moves_it_to_the_end(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	written result;
	size_t old_moov;
	size_t xtra;

	lft_begin(t);
	original = make_movie("isom", WITH_UDTA, 0);
	u = with_packet(rated(t, 4));
	u.legacy.has_rating = true;
	u.legacy.rating = 4;
	u.legacy.has_keywords = true;
	u.legacy.keywords = lft_strings(2, "beach", "Z\xC3\xBCrich");

	result = update_live(t, original, &u);

	DD_EXPECT(t, lf_write_plan_patchable(&result.plan));
	DD_EXPECT(t, media_unmoved(original, result.file));
	DD_EXPECT_EQ_I64(t, 4, rating_of(t, result.file));

	/* The old movie box is free space now, and the new one, at the end, holds the Xtra entries. */
	old_moov = find_text(original, "moov", 0);
	DD_EXPECT(t,
	          old_moov != npos && result.file.len >= old_moov + 4 && memcmp(result.file.p + old_moov, "free", 4) == 0);
	DD_EXPECT(t, find_text(result.file, "moov", 0) > original.len);

	xtra = find_text(result.file, "Xtra", 0);
	DD_EXPECT(t, xtra != npos);
	DD_EXPECT(t, find_text(result.file, "WM/Category", xtra) != npos);
	DD_EXPECT(t, find_text(result.file, "WM/SharedUserRating", xtra) != npos);
	DD_EXPECT(t, find_bytes(result.file, lft_utf16le("Z\xC3\xBCrich"), xtra) != npos);
	lft_end(t);
}

static void an_mp4_s_user_data_grows_into_the_free_space_it_holds(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	written result;
	size_t moov_before;
	size_t moov_after;

	lft_begin(t);
	original = make_movie("isom", 0, 512);
	u = with_packet(rated(t, 1));
	u.legacy.has_rating = true;
	u.legacy.rating = 3;
	u.legacy.has_keywords = true;
	u.legacy.keywords = lft_strings(1, "beach");

	result = update_live(t, original, &u);

	DD_EXPECT(t, lf_write_plan_patchable(&result.plan));
	DD_EXPECT(t, media_unmoved(original, result.file));
	moov_before = find_text(original, "moov", 0);
	moov_after = find_text(result.file, "moov", 0);
	DD_EXPECT_EQ_U64(t, moov_before, moov_after);
	DD_EXPECT(t, find_text(result.file, "Xtra", 0) < find_text(result.file, "mdat", 0));
	if (DD_EXPECT(t, moov_before != npos && moov_before >= 4 && moov_after != npos && moov_after >= 4))
	{
		DD_EXPECT_EQ_U64(t, lf_load_be32(original.p + moov_before - 4), lf_load_be32(result.file.p + moov_after - 4));
	}
	lft_end(t);
}

static void an_mp4_movie_box_that_moved_has_room_for_the_next_edit(dd_test* t)
{
	lf_xmp_meta* meta;
	lf_metadata_update u;
	lf_metadata_update v;
	written once;
	written twice;
	box_types types;

	lft_begin(t);
	meta = rated(t, 3);
	u = with_packet(meta);
	u.legacy.has_rating = true;
	u.legacy.rating = 3;
	once = update_live(t, make_movie("isom", WITH_UDTA, 0), &u);

	v = with_packet(meta);
	v.legacy.has_keywords = true;
	v.legacy.keywords = lft_strings(4, "one", "two", "three", "four");
	twice = update_live(t, once.file, &v);

	DD_EXPECT(t, lf_write_plan_in_place(&twice.plan));
	DD_EXPECT_EQ_U64(t, once.file.len, twice.file.len);
	DD_EXPECT(t, find_text(twice.file, "WM/Category", 0) != npos);
	DD_EXPECT(t, find_text(twice.file, "WM/SharedUserRating", 0) != npos);
	types = top_level(twice.file);
	DD_EXPECT_EQ_U64(t, 1, count_of(&types, "moov"));
	lft_end(t);
}

static void an_mp4_whose_last_box_runs_to_the_end_of_the_file_is_closed_at_its_end(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	written result;
	size_t mdat;

	lft_begin(t);
	original = make_movie("isom", MDAT_TO_END, 0);
	u = with_packet(rated(t, 3));
	result = update_live(t, original, &u);

	mdat = find_text(original, "mdat", 0);
	if (DD_EXPECT(t, mdat != npos && mdat >= 4 && result.file.len >= mdat))
	{
		DD_EXPECT_EQ_U64(t, 64 + 8, lf_load_be32(result.file.p + mdat - 4));
	}
	DD_EXPECT_EQ_I64(t, 3, rating_of(t, result.file));
	lft_end(t);
}

static void an_interrupted_mp4_update_leaves_a_file_that_reads_whole(dd_test* t)
{
	lf_xmp_meta* meta;
	lf_xmp_meta* bigger;
	lf_metadata_update u;
	lf_metadata_update first_update;
	lf_metadata_update v;
	written first;

	lft_begin(t);
	meta = rated(t, 4);
	u = with_packet(meta);
	u.legacy.has_rating = true;
	u.legacy.rating = 4;
	u.legacy.has_keywords = true;
	u.legacy.keywords = lft_strings(1, "beach");

	/* A new packet and a movie box that moves, after a last box that runs to the end of the file. */
	DD_EXPECT(t, check_interruptions(t, make_movie("isom", WITH_UDTA | MDAT_TO_END, 0), &u, -100, 4) > 4);

	/* A quicktime movie box that moves, holding the packet. */
	DD_EXPECT(t, check_interruptions(t, make_movie("qt  ", MOOV_LAST, 0), &u, -100, 4) > 2);

	/* A packet that outgrows its box, and user data that grows into its free space. */
	first_update = with_packet(meta);
	first = update_live(t, make_movie("isom", 0, 512), &first_update);
	bigger = rated(t, 2);
	if (bigger != NULL)
	{
		(void)lf_xmp_set_property(bigger, LF_XMP_NS_DC, dd_string_cstr("source"),
		                          dd_string_of_bytes(lft_fill(5000, 'x')), 0);
	}
	v = with_packet(bigger);
	v.legacy.has_rating = true;
	v.legacy.rating = 2;
	DD_EXPECT(t, check_interruptions(t, first.file, &v, 4, 2) > 2);
	lft_end(t);
}

static void an_mp4_update_frees_what_an_interrupted_one_left_behind(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	lf_metadata_update v;
	lf_write_plan plan;
	lft_recording* live;
	lft_buf interrupted;
	box_types types;
	written result;
	size_t i;

	lft_begin(t);
	original = make_movie("isom", WITH_UDTA, 0);
	u = with_packet(rated(t, 4));
	u.legacy.has_rating = true;
	u.legacy.rating = 4;

	/* Interrupted after the new boxes were written and made part of the file, before the old ones were freed: two movie
	   boxes, of which readers take the first. */
	plan = plan_of(original, &u);
	interrupted = lft_builder();
	lft_put(&interrupted, original);
	live = (lft_recording*)dd_arena_alloc(lft_arena(), sizeof(lft_recording), _Alignof(lft_recording));
	if (DD_EXPECT(t, live != NULL))
	{
		lft_recording_init(live, original);
		DD_EXPECT_OK(t, lf_write_in_place(&live->reader, &live->writer, &plan, NULL));
		for (i = 0; i < live->write_count; ++i)
		{
			if (live->writes[i].flushes_before == 0)
			{
				lft_apply_write(&interrupted, &live->writes[i]);
			}
		}
	}
	types = top_level(lft_buf_view(&interrupted));
	DD_EXPECT_EQ_U64(t, 2, count_of(&types, "moov"));
	DD_EXPECT_EQ_I64(t, 4, rating_of(t, lft_buf_view(&interrupted)));

	v = with_packet(rated(t, 5));
	v.legacy.has_rating = true;
	v.legacy.rating = 5;
	result = update_live(t, lft_buf_view(&interrupted), &v);

	types = top_level(result.file);
	DD_EXPECT_EQ_U64(t, 1, count_of(&types, "moov"));
	DD_EXPECT_EQ_U64(t, 1, count_of(&types, "uuid"));
	DD_EXPECT_EQ_I64(t, 5, rating_of(t, result.file));
	DD_EXPECT(t, media_unmoved(original, result.file));
	lft_end(t);
}

static void a_quicktime_file_keeps_its_packet_in_the_movie_s_user_data(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	lf_metadata_update v;
	written result;
	written twice;

	lft_begin(t);
	original = make_movie("qt  ", MOOV_LAST, 0);
	u = with_packet(rated(t, 5));
	result = update_live(t, original, &u);

	DD_EXPECT(t, lf_write_plan_patchable(&result.plan));
	DD_EXPECT(t, media_unmoved(original, result.file));
	DD_EXPECT_EQ_I64(t, 5, rating_of(t, result.file));
	DD_EXPECT(t, find_text(result.file, "XMP_", 0) != npos);
	DD_EXPECT(t, find_text(result.file, "uuid", 0) == npos);

	/* The second packet fits the first. */
	v = with_packet(rated(t, 1));
	twice = update_live(t, result.file, &v);
	DD_EXPECT(t, lf_write_plan_in_place(&twice.plan));
	DD_EXPECT_EQ_I64(t, 1, rating_of(t, twice.file));
	lft_end(t);
}

static void an_mp4_takes_a_created_date_in_its_movie_header_and_a_copyright_in_cprt(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	written result;
	size_t mvhd;
	size_t c;

	lft_begin(t);
	original = make_movie("isom", WITH_UDTA, 0);
	u = with_packet(rated(t, 1));
	u.legacy.has_date_digitized = true;
	u.legacy.date_digitized = dd_string_cstr("1904-01-02T00:00:10");
	u.legacy.has_copyright = true;
	u.legacy.copyright = dd_string_cstr("(c) someone");

	result = update_live(t, original, &u);
	mvhd = find_text(result.file, "mvhd", original.len);
	if (DD_EXPECT(t, mvhd != npos && result.file.len >= mvhd + 12))
	{
		DD_EXPECT_EQ_U64(t, 86410, lf_load_be32(result.file.p + mvhd + 8));
	}

	c = find_text(result.file, "cprt", 0);
	DD_EXPECT(t, c != npos && find_text(result.file, "(c) someone", c) != npos);
	lft_end(t);
}

static void an_mp4_rating_that_keeps_the_xtra_box_s_size_is_a_small_patch(dd_test* t)
{
	lf_metadata_update u;
	lf_metadata_update v;
	written once;
	written twice;
	uint64_t written_bytes = 0;
	size_t i;

	lft_begin(t);
	u = with_packet(rated(t, 3));
	u.legacy.has_rating = true;
	u.legacy.rating = 3;
	once = update_live(t, make_movie("isom", WITH_UDTA, 0), &u);

	v = with_packet(rated(t, 5));
	v.legacy.has_rating = true;
	v.legacy.rating = 5;
	twice = update_live(t, once.file, &v);

	DD_EXPECT(t, lf_write_plan_in_place(&twice.plan));
	for (i = 0; i < twice.plan.replacements.len; ++i)
	{
		written_bytes += twice.plan.replacements.p[i].data.len;
	}
	DD_EXPECT(t, written_bytes < 3000);
	lft_end(t);
}

/* A movie whose user data holds an Xtra box with an unnamed entry, which the reader passes over and no edit owns. The
   entry's value is "ZZZZ", so it can be found in the file. */
static dd_view_u8 movie_with_unnamed_xtra_entry(void)
{
	const dd_view_u8 ftyp = lft_iso_box("ftyp", lft_cat(3, lft_lit("isom", 4), lft_be32(0), lft_lit("isom", 4)));
	const dd_view_u8 unnamed = lft_cat(4, lft_be32(16), lft_be32(0), lft_be32(0), lft_str("ZZZZ"));
	const dd_view_u8 user_data = lft_iso_box("udta", lft_cat(2, lft_iso_box("\xa9nam", lft_str("name")),
	                                                         lft_iso_box("Xtra", unnamed)));
	const dd_view_u8 moov = lft_iso_box("moov", lft_cat(2, mvhd_v0(), user_data));
	return lft_cat(3, ftyp, moov, lft_iso_box("mdat", media()));
}

/* An edit that rewrites the Xtra box, for its keywords, keeps an unnamed entry it does not own. */
static void an_unnamed_xtra_entry_an_edit_does_not_own_is_kept(dd_test* t)
{
	dd_view_u8 original;
	lf_metadata_update u;
	written result;

	lft_begin(t);
	original = movie_with_unnamed_xtra_entry();
	DD_EXPECT(t, find_text(original, "ZZZZ", 0) != npos);
	memset(&u, 0, sizeof u);
	u.legacy.has_keywords = true;
	u.legacy.keywords = lft_strings(1, "beach");

	result = update_live(t, original, &u);

	DD_EXPECT(t, find_text(result.file, "WM/Category", original.len) != npos);
	DD_EXPECT(t, find_text(result.file, "ZZZZ", original.len) != npos);
	lft_end(t);
}

static void mp4_and_quicktime_read_back_the_edits_they_keep_outside_the_packet(dd_test* t)
{
	/* The copyright in the user data's cprt, Windows' keywords and rating in its Xtra box, and the creation date in the
	   movie header. The iTunes atoms are not written. */
	const uint32_t kept = (uint32_t)(LFT_FIELD_COPYRIGHT | LFT_FIELD_KEYWORDS | LFT_FIELD_RATING | LFT_FIELD_RECORDED |
	                                 LFT_FIELD_YEAR);

	lft_begin(t);
	lft_check_round_trip(t, "mp4", make_movie("isom", 0, 0), kept);
	lft_check_round_trip(t, "quicktime", make_movie("qt  ", 0, 0), kept);
	lft_end(t);
}

/* A plan of a copyright that moves the movie box, made with the allocator it is given. */
static dd_status plan_moving_movie_box_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const dd_view_u8* file = (const dd_view_u8*)ctx;
	lft_file source;
	lf_metadata_update u;
	lf_write_plan plan;
	dd_arena plans;
	dd_error error;
	dd_status status;

	(void)t;
	lft_file_init(&source, *file);
	memset(&u, 0, sizeof u);
	u.legacy.has_copyright = true;
	u.legacy.copyright = dd_string_cstr("(c) 2026");
	memset(&plan, 0, sizeof plan);
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&plans, alloc, 0);
	status = lf_plan_update(&source.reader, &u, alloc, NULL, &plans, &plan, &error);
	dd_arena_free(&plans);
	return status;
}

/* A movie whose track is larger than a scratch chunk, so that rebuilding its movie box takes allocations of its own. */
static dd_view_u8 movie_with_a_large_track(void)
{
	const dd_view_u8 ftyp = lft_iso_box("ftyp", lft_cat(3, lft_lit("isom", 4), lft_be32(0), lft_lit("isom", 4)));
	const dd_view_u8 user_data = lft_iso_box("udta", lft_iso_box("\xa9nam", lft_str("name")));
	const dd_view_u8 moov = lft_iso_box("moov",
	                                    lft_cat(3, mvhd_v0(), lft_iso_box("trak", lft_fill(70000, 0x11)), user_data));
	return lft_cat(3, ftyp, moov, lft_iso_box("mdat", media()));
}

/* Refusing any one allocation of a plan that rebuilds the movie box fails the plan as a refusal, which a caller can tell
   from a file that cannot be updated. */
static void a_refused_allocation_while_the_movie_box_is_rebuilt_is_a_refusal(dd_test* t)
{
	dd_view_u8 original;
	uint64_t before;
	uint64_t n;
	uint64_t i;
	dd_status status;

	lft_begin(t);
	original = movie_with_a_large_track();
	before = t->tally.asked;
	DD_EXPECT_STATUS(t, DD_OK, plan_moving_movie_box_with(t, t->alloc, &original));
	n = t->tally.asked - before;

	for (i = 1; i <= n; ++i)
	{
		dd_tally_refuse_nth(&t->tally, i);
		status = plan_moving_movie_box_with(t, t->alloc, &original);
		t->tally.refuse_at = 0;
		if (status != DD_NO_MEMORY && status != DD_LIMIT)
		{
			DD_EXPECT_STATUS(t, DD_NO_MEMORY, status);
			break;
		}
	}
	lft_end(t);
}

static const dd_test_case mp4_write_cases[] = {
	{"an_mp4_is_told_apart_from_a_photo_in_the_same_container",
     an_mp4_is_told_apart_from_a_photo_in_the_same_container},
	{"an_mp4_gains_its_packet_in_a_box_appended_at_the_end", an_mp4_gains_its_packet_in_a_box_appended_at_the_end},
	{"an_mp4_packet_that_fits_is_patched_where_it_lies", an_mp4_packet_that_fits_is_patched_where_it_lies},
	{"an_mp4_packet_always_follows_the_movie_box_where_ffmpeg_reads_it",
     an_mp4_packet_always_follows_the_movie_box_where_ffmpeg_reads_it},
	{"an_mp4_whose_movie_box_must_grow_moves_it_to_the_end", an_mp4_whose_movie_box_must_grow_moves_it_to_the_end},
	{"an_mp4_s_user_data_grows_into_the_free_space_it_holds", an_mp4_s_user_data_grows_into_the_free_space_it_holds},
	{"an_mp4_movie_box_that_moved_has_room_for_the_next_edit", an_mp4_movie_box_that_moved_has_room_for_the_next_edit},
	{"an_mp4_whose_last_box_runs_to_the_end_of_the_file_is_closed_at_its_end",
     an_mp4_whose_last_box_runs_to_the_end_of_the_file_is_closed_at_its_end},
	{"an_interrupted_mp4_update_leaves_a_file_that_reads_whole",
     an_interrupted_mp4_update_leaves_a_file_that_reads_whole},
	{"an_mp4_update_frees_what_an_interrupted_one_left_behind",
     an_mp4_update_frees_what_an_interrupted_one_left_behind},
	{"a_quicktime_file_keeps_its_packet_in_the_movie_s_user_data",
     a_quicktime_file_keeps_its_packet_in_the_movie_s_user_data},
	{"an_mp4_takes_a_created_date_in_its_movie_header_and_a_copyright_in_cprt",
     an_mp4_takes_a_created_date_in_its_movie_header_and_a_copyright_in_cprt},
	{"an_mp4_rating_that_keeps_the_xtra_box_s_size_is_a_small_patch",
     an_mp4_rating_that_keeps_the_xtra_box_s_size_is_a_small_patch},
	{"mp4_and_quicktime_read_back_the_edits_they_keep_outside_the_packet",
     mp4_and_quicktime_read_back_the_edits_they_keep_outside_the_packet},
	{"a_refused_allocation_while_the_movie_box_is_rebuilt_is_a_refusal",
     a_refused_allocation_while_the_movie_box_is_rebuilt_is_a_refusal},
	{"an_unnamed_xtra_entry_an_edit_does_not_own_is_kept", an_unnamed_xtra_entry_an_edit_does_not_own_is_kept},
};

const dd_test_suite lf_mp4_write_suite = {"mp4_write", mp4_write_cases,
                                          sizeof mp4_write_cases / sizeof mp4_write_cases[0]};
