// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The names each tag family files a property under, where libfiles both reads and writes it - ID3v2 frames,
// RIFF INFO items, ASF fields and descriptors, and the Xtra box Windows keeps in an MP4 - named once, so that the
// reader's table that maps a name onto a property and the writer that writes an edit's field under it cannot drift
// apart. Names libfiles only reads stay in media_tags.c's tables.

#ifndef LF_VOCABULARY_INTERNAL_H
#define LF_VOCABULARY_INTERNAL_H

#ifdef __cplusplus
extern "C"
{
#endif

/* An ID3v2 frame's name: ID3v2.2's three letters, and the four of ID3v2.3 and 2.4. Pick one with the version. */
static const char LF_ID3_TITLE_22[] = "TT2";
static const char LF_ID3_TITLE_23[] = "TIT2";
static const char LF_ID3_ARTIST_22[] = "TP1";
static const char LF_ID3_ARTIST_23[] = "TPE1";
static const char LF_ID3_ALBUM_22[] = "TAL";
static const char LF_ID3_ALBUM_23[] = "TALB";
static const char LF_ID3_ALBUM_ARTIST_22[] = "TP2";
static const char LF_ID3_ALBUM_ARTIST_23[] = "TPE2";
static const char LF_ID3_GENRE_22[] = "TCO";
static const char LF_ID3_GENRE_23[] = "TCON";
static const char LF_ID3_TRACK_22[] = "TRK";
static const char LF_ID3_TRACK_23[] = "TRCK";
static const char LF_ID3_DISC_22[] = "TPA";
static const char LF_ID3_DISC_23[] = "TPOS";
static const char LF_ID3_COPYRIGHT_22[] = "TCR";
static const char LF_ID3_COPYRIGHT_23[] = "TCOP";
static const char LF_ID3_COMMENT_22[] = "COM";
static const char LF_ID3_COMMENT_23[] = "COMM";
static const char LF_ID3_COPYRIGHT_URL_22[] = "WCP";
static const char LF_ID3_COPYRIGHT_URL_23[] = "WCOP";
static const char LF_ID3_RATING_22[] = "POP";
static const char LF_ID3_RATING_23[] = "POPM";
/* The year, day and month, and time ID3v2.3 keeps a date in; ID3v2.4's recording time replaces them. */
static const char LF_ID3_YEAR_22[] = "TYE";
static const char LF_ID3_YEAR_23[] = "TYER";
static const char LF_ID3_DAY_MONTH_22[] = "TDA";
static const char LF_ID3_DAY_MONTH_23[] = "TDAT";
static const char LF_ID3_TIME_22[] = "TIM";
static const char LF_ID3_TIME_23[] = "TIME";
static const char LF_ID3_RECORDING_TIME[] = "TDRC";
/* The owner of the POPM frame Windows Media Player reads and writes a rating in. */
static const char LF_ID3_WMP_RATING_OWNER[] = "Windows Media Player 9 Series";

/* RIFF INFO list items, as the four characters of their ids. */
static const char LF_INFO_TITLE[] = "INAM";
static const char LF_INFO_ARTIST[] = "IART";
static const char LF_INFO_COMMENT[] = "ICMT";
static const char LF_INFO_COPYRIGHT[] = "ICOP";
static const char LF_INFO_GENRE[] = "IGNR";
static const char LF_INFO_CREATED[] = "ICRD";

/* ASF's Content Description, whose five fields have no names of their own: these are the names the scan gives them, in
   the order the object keeps them. */
enum
{
	LF_ASF_CD_TITLE = 0,
	LF_ASF_CD_AUTHOR = 1,
	LF_ASF_CD_COPYRIGHT = 2,
	LF_ASF_CD_DESCRIPTION = 3,
	LF_ASF_CD_RATING = 4
};
static const char* const LF_ASF_CONTENT_DESCRIPTION_NAMES[5] = {"Title", "Author", "Copyright", "Description",
                                                                "Rating"};

/* The ASF descriptors Windows reads keywords and a rating from - and finds in an MP4's Xtra box too. */
static const char LF_WM_CATEGORY[] = "WM/Category";
static const char LF_WM_SHARED_USER_RATING[] = "WM/SharedUserRating";

#ifdef __cplusplus
}
#endif

#endif
