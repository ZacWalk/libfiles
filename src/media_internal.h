// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: What the media scanners share and do not export: a bit reader for codec headers; the video and audio codec
// headers several containers carry; the Windows structures AVI, ASF, WAV and Matroska hold; the tags several containers
// share - ID3, APE and Vorbis comments - and the mapping of every container's tag names onto the shared properties;
// dates and positions as tags write them; and each container's scanner.
//
// A scan works on a draft (lf_media_draft): its text is strings in the scan's arena, its streams and tags are lists
// grown there, and lf_media_scan_result's layout packs it into one block. Each parser returns false, leaving its output
// as it was, when the bytes are not that header or are cut short. None fails the call; a file read that fails leaves
// the file failed, which the scan checks.

#ifndef LF_MEDIA_INTERNAL_H
#define LF_MEDIA_INTERNAL_H

#include "date_internal.h"
#include "draft_internal.h"
#include "lf_base.h"
#include "lf_file.h"
#include "text_internal.h"
#include "libfiles/media.h"
#include "libfiles/result.h"
#include "libfiles/types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The draft types a scan builds, declared here so that the parsers can name them before they are defined below. */
typedef struct lf_media_stream_draft lf_media_stream_draft;
typedef struct lf_media_picture_draft lf_media_picture_draft;
typedef struct lf_media_draft lf_media_draft;

/* ---- Budget
   ------------------------------------------------------------------------------------------------------- */

/* What one media scan may hold beyond the bytes it reads from the file, shared by every reader the scan calls: what it
   inflates of compressed tags and codec headers, the scan's media_inflated_bytes in all. */
typedef struct lf_media_budget
{
	size_t left;
} lf_media_budget;

/* The most the next inflation may produce: what is left, and never more than one element may hold. */
static inline size_t lf_media_budget_inflate_limit(const lf_media_budget* budget, size_t element_limit)
{
	return budget->left < element_limit ? budget->left : element_limit;
}

/* Counts what an inflation produced against what is left. */
static inline void lf_media_budget_inflated(lf_media_budget* budget, size_t bytes)
{
	budget->left -= bytes < budget->left ? bytes : budget->left;
}

/* ---- Bits
   --------------------------------------------------------------------------------------------------------- */

/* Bits read most significant first, as video codec headers hold them. Reading past the end yields zeros and sets
   overrun, so a parser reads a whole header and checks once at the end. */
typedef struct lf_bit_reader
{
	dd_view_u8 data;
	uint64_t position;
	bool overrun;
} lf_bit_reader;

static inline uint32_t lf_bit_read(lf_bit_reader* r)
{
	uint32_t v;
	if (r->position >= (uint64_t)r->data.len * 8)
	{
		r->overrun = true;
		return 0;
	}
	v = ((uint32_t)r->data.p[(size_t)(r->position / 8)] >> (uint32_t)(7 - r->position % 8)) & 1u;
	++r->position;
	return v;
}

/* Up to 32 bits. */
static inline uint32_t lf_bits_u(lf_bit_reader* r, uint32_t count)
{
	uint32_t v = 0;
	uint32_t i;
	for (i = 0; i < count; ++i)
	{
		v = v << 1 | lf_bit_read(r);
	}
	return v;
}

static inline bool lf_bits_flag(lf_bit_reader* r)
{
	return lf_bit_read(r) != 0;
}

/* Exp-Golomb, as H.264 and HEVC write it. A code longer than 32 bits is damage: it reads as overrun. */
static inline uint32_t lf_bits_ue(lf_bit_reader* r)
{
	uint32_t zeros = 0;

	while (lf_bit_read(r) == 0)
	{
		if (r->overrun || ++zeros > 31)
		{
			r->overrun = true;
			return 0;
		}
	}

	if (zeros == 0)
	{
		return 0;
	}
	return (uint32_t)((UINT64_C(1) << zeros) - 1 + lf_bits_u(r, zeros));
}

static inline int32_t lf_bits_se(lf_bit_reader* r)
{
	const uint32_t k = lf_bits_ue(r);
	return (k & 1) ? (int32_t)((k + 1) / 2) : -(int32_t)(k / 2);
}

static inline uint64_t lf_bits_remaining(const lf_bit_reader* r)
{
	const uint64_t total = (uint64_t)r->data.len * 8;
	return total - (r->position < total ? r->position : total);
}

static inline void lf_bits_skip(lf_bit_reader* r, uint64_t count)
{
	if (count > lf_bits_remaining(r))
	{
		r->position = (uint64_t)r->data.len * 8;
		r->overrun = true;
		return;
	}
	r->position += count;
}

static inline void lf_bits_align(lf_bit_reader* r)
{
	r->position = (r->position + 7) & ~(uint64_t)7;
	if (r->position > (uint64_t)r->data.len * 8)
	{
		r->overrun = true;
	}
}

/* ---- Text
   --------------------------------------------------------------------------------------------------------- */

/* "XVID" for a printable FourCC as it lies in the file, else "0x" and eight hex digits. Written into out (32 bytes
   always do), returning the length. */
size_t lf_media_fourcc_text(uint32_t little_endian_fourcc, dd_slice_u8 out);

/* "avc1" for a printable big-endian box or sample entry type, else as above. */
size_t lf_media_box_type_text(uint32_t big_endian_type, dd_slice_u8 out);

/* ---- Video codec headers
   ------------------------------------------------------------------------------------------ */

/* What a video codec's own header says about the picture. Zero or unknown where it says nothing. */
typedef struct lf_video_header
{
	uint32_t width;
	uint32_t height;
	uint32_t pixel_aspect_width;
	uint32_t pixel_aspect_height;
	uint32_t chroma;
	uint8_t bit_depth;
	bool alpha;
	bool interlaced;
	bool full_range;
	uint8_t color_primaries;
	uint8_t transfer;
	uint8_t matrix;
	double frame_rate;
	/* In arena. */
	dd_string profile;
} lf_video_header;

/* A video header as the codec headers start it: the picture unknown, and its colour unspecified (2, as
   lf_video_format's are), which a zeroed struct is not. */
static inline void lf_video_header_reset(lf_video_header* h)
{
	memset(h, 0, sizeof *h);
	h->color_primaries = 2;
	h->transfer = 2;
	h->matrix = 2;
}

/* Restores an arena to a mark taken before a step, keeping a failure the arena has latched: dd_arena_restore clears it,
   but an allocation that failed still fails the scan. The media scanners restore with it at each iteration. */
static inline void lf_media_restore(dd_arena* a, dd_arena_mark mark)
{
	const bool failed = a->failed;
	dd_arena_restore(a, mark);
	a->failed = failed;
}

/* Frees a temporary arena a scan made, and carries its failure to the scratch arena the scan's result is made in, so
   the scan fails as it would had the allocation failed there. The media scanners free their temporaries with it. */
static inline void lf_media_free_temp(dd_arena* scratch, dd_arena* temp)
{
	if (temp->failed)
	{
		scratch->failed = true;
	}
	dd_arena_free(temp);
}

/* The video a draft holds: the fields of lf_video_format, with its profile as text. */
typedef struct lf_video_draft
{
	double frame_rate;
	uint32_t width;
	uint32_t height;
	uint32_t pixel_aspect_width;
	uint32_t pixel_aspect_height;
	int32_t rotation;
	bool mirrored;
	uint32_t chroma;
	uint32_t bit_depth;
	bool alpha;
	bool interlaced;
	bool full_range;
	uint32_t color_primaries;
	uint32_t transfer;
	uint32_t matrix;
	dd_string profile;
} lf_video_draft;

/* Copies what the codec header knows into a video draft: its size, chroma, depth, range, colour and profile replace the
   container's, which describe the same picture less exactly; its pixel aspect and frame rate only fill what the
   container left unknown, since the container's timing and display shape are what a player follows. */
void lf_apply_video_header(const lf_video_header* header, lf_video_draft* video);

/* H.264. A NAL unit, its one-byte header included, without emulation prevention removed. */
bool lf_parse_h264_sps(dd_view_u8 nal, dd_arena* arena, lf_video_header* out);
/* An AVCDecoderConfigurationRecord (avcC): its first sequence parameter set. */
bool lf_parse_avc_config(dd_view_u8 config, dd_arena* arena, lf_video_header* out);

/* HEVC. A NAL unit, its two-byte header included, without emulation prevention removed. */
bool lf_parse_hevc_sps(dd_view_u8 nal, dd_arena* arena, lf_video_header* out);
/* An HEVCDecoderConfigurationRecord (hvcC): its own chroma and depth fields, then its first SPS. */
bool lf_parse_hevc_config(dd_view_u8 config, dd_arena* arena, lf_video_header* out);

/* AV1. OBUs in the low-overhead format, holding a sequence header. */
bool lf_parse_av1_sequence(dd_view_u8 obus, dd_arena* arena, lf_video_header* out);
/* An AV1CodecConfigurationRecord (av1C): its own fields, then a sequence header among its configOBUs. */
bool lf_parse_av1_config(dd_view_u8 config, dd_arena* arena, lf_video_header* out);

/* VP8 and VP9. A VPCodecConfigurationRecord (vpcC) after its version and flags. */
bool lf_parse_vp_config(dd_view_u8 config, dd_arena* arena, lf_video_header* out);
/* The start of a frame: a VP9 uncompressed header, or a VP8 key frame's. */
bool lf_parse_vp9_frame(dd_view_u8 frame, dd_arena* arena, lf_video_header* out);
bool lf_parse_vp8_frame(dd_view_u8 frame, dd_arena* arena, lf_video_header* out);

/* MPEG-4 Part 2. Start codes from a visual object sequence up to and including a video object layer: an esds
   DecoderSpecificInfo, or the start of the elementary stream. */
bool lf_parse_mpeg4_video(dd_view_u8 data, dd_arena* arena, lf_video_header* out);
/* MPEG-1 and MPEG-2 video: a sequence header, with the sequence extension when one follows. */
bool lf_parse_mpeg12_video(dd_view_u8 data, dd_arena* arena, lf_video_header* out);
/* A JPEG frame, as Motion JPEG stores one: its SOF's size and sampling. */
bool lf_parse_jpeg_frame(dd_view_u8 data, dd_arena* arena, lf_video_header* out);
/* A Theora identification header, from its 0x80 "theora". */
bool lf_parse_theora_header(dd_view_u8 data, dd_arena* arena, lf_video_header* out);
/* The first DIF block of a DV frame: the system (525/60 or 625/50), and from it size and sampling. */
bool lf_parse_dv_frame(dd_view_u8 data, dd_arena* arena, lf_video_header* out);
/* VC-1, as AVI, ASF and Matroska's VfW mode store it after the 40 bytes of a BITMAPINFOHEADER, read as FFmpeg's
   decoders read it: for WMV3 - the Simple, Main and Complex profiles - the STRUCT_C sequence layer; for WVC1 and WMVA -
   the Advanced profile - a sequence header and an entry point, each after its start code. What FFmpeg refuses at the
   decoder's start is refused here too. */
bool lf_parse_vc1_sequence(dd_view_u8 data, dd_arena* arena, lf_video_header* out);

/* Calls visit, with ctx, with each NAL unit of an Annex B byte stream - start codes of two or three zeros and a one -
   without its start code, until visit returns false or the data ends. */
typedef bool (*lf_nal_visitor)(void* ctx, dd_view_u8 nal);
void lf_for_each_annexb_nal(dd_view_u8 data, lf_nal_visitor visit, void* ctx);

/* ---- Audio codec headers
   ------------------------------------------------------------------------------------------ */

typedef struct lf_audio_header
{
	uint32_t sample_rate;
	uint32_t channels;
	uint8_t bits_per_sample;
	bool float_samples;
	/* In arena. */
	dd_string profile;
	/* What one frame of a framed codec carries, where its header says. */
	uint32_t bit_rate;
	uint32_t samples_per_frame;
	uint32_t frame_bytes;
} lf_audio_header;

typedef struct lf_audio_draft
{
	uint32_t sample_rate;
	uint32_t channels;
	uint32_t bits_per_sample;
	bool float_samples;
	dd_string profile;
} lf_audio_draft;

/* Copies what the codec header knows into an audio draft; it replaces the container's figures, which for AAC with SBR
   or PS, and for Opus, are not what plays. */
void lf_apply_audio_header(const lf_audio_header* header, lf_audio_draft* audio);

/* An AudioSpecificConfig: the object type, rate and channels, with SBR's doubled rate and PS's two channels. The
   profile is "LC", "HE-AAC", "HE-AACv2", "Main", "LTP", "LD", "ELD" or "xHE-AAC". */
bool lf_parse_aac_config(dd_view_u8 config, dd_arena* arena, lf_audio_header* out);
/* An ADTS frame header. */
bool lf_parse_adts_header(dd_view_u8 data, dd_arena* arena, lf_audio_header* out);
/* An MPEG audio frame header. codec becomes "mp1", "mp2" or "mp3" (a static string); the profile names the version and
   layer, "MPEG-1 Layer 3". */
bool lf_parse_mpeg_audio_header(uint32_t header, dd_arena* arena, lf_audio_header* out, const char** codec);
/* An AC-3 or E-AC-3 sync frame. codec becomes "ac3" or "eac3". E-AC-3's dependent substreams that follow in data count
   towards the channels (7.1), and frame_bytes and bit_rate then cover them all. */
bool lf_parse_ac3_frame(dd_view_u8 data, dd_arena* arena, lf_audio_header* out, const char** codec);
/* The dac3 and dec3 boxes' payloads, as MP4 stores AC-3 and E-AC-3. */
bool lf_parse_ac3_config(dd_view_u8 config, dd_arena* arena, lf_audio_header* out);
bool lf_parse_eac3_config(dd_view_u8 config, dd_arena* arena, lf_audio_header* out);
/* A DTS core frame header. */
bool lf_parse_dts_frame(dd_view_u8 data, dd_arena* arena, lf_audio_header* out);
/* An OpusHead packet. Opus always plays at 48 kHz, whatever input rate it records. */
bool lf_parse_opus_head(dd_view_u8 data, dd_arena* arena, lf_audio_header* out, uint32_t* pre_skip);
/* A Vorbis identification header, from its 0x01 "vorbis". */
bool lf_parse_vorbis_header(dd_view_u8 data, dd_arena* arena, lf_audio_header* out);
/* A FLAC STREAMINFO block's 34 bytes. total_samples is 0 when the encoder did not know it. */
bool lf_parse_flac_streaminfo(dd_view_u8 data, dd_arena* arena, lf_audio_header* out, uint64_t* total_samples);
/* An ALACSpecificConfig, with or without the 12-byte 'alac' full box header before it. */
bool lf_parse_alac_config(dd_view_u8 data, dd_arena* arena, lf_audio_header* out);
/* A Speex header packet, from its "Speex   ". */
bool lf_parse_speex_header(dd_view_u8 data, dd_arena* arena, lf_audio_header* out);

/* ---- Windows structures and codec names
   --------------------------------------------------------------------------- */

typedef struct lf_media_stream_draft lf_media_stream_draft;

/* Fills an audio stream from a WAVEFORMATEX or WAVEFORMATEXTENSIBLE: codec, codec_tag ("0x0161"), rate, channels and,
   for PCM and lossless tags, the coded sample format; for the AAC tags, what the AudioSpecificConfig after the
   structure says. avg_bytes_per_second and block_align are given back for a container that times its data by them
   (either may be null); the stream's bit_rate is left to the caller. False when too short, or when the rate is 0. */
bool lf_read_wave_format(dd_view_u8 data, dd_arena* arena, lf_media_stream_draft* stream,
                         uint32_t* avg_bytes_per_second, uint16_t* block_align);

/* Fills a video stream from a BITMAPINFOHEADER: codec and codec_tag from its compression FourCC, width and height, and
   the chroma and depth the format fixes. A WMV3, WVC1 or WMVA stream's VC-1 sequence header, after the structure's 40
   bytes, gives its profile and what else lf_parse_vc1_sequence reads. */
bool lf_read_bitmap_info(dd_view_u8 data, dd_arena* arena, lf_media_stream_draft* stream);

/* The short codec name for a video FourCC as AVI, ASF and Matroska's VfW mode store it, in the file's byte order; ""
   when unknown. Static. */
const char* lf_codec_from_fourcc(uint32_t little_endian_fourcc);
/* The short codec name for a WAVE format tag; "" when unknown. Static. */
const char* lf_codec_from_wave_tag(uint16_t tag);
/* The short codec name for an MPEG-4 systems object type indication, as esds and MPEG-TS give it. Static. */
const char* lf_codec_from_object_type(uint8_t object_type);

/* Chroma and depth for the codecs whose bitstream fixes them, so a stream needs no header read: VP8, H.263, MPEG-4 Part
   2 Simple and Advanced Simple, VC-1 and WMV, Cinepak and the like. False for a codec whose streams differ, Theora's
   among them. */
bool lf_fixed_video_format(const char* codec, lf_video_header* out);

/* ---- Tags
   --------------------------------------------------------------------------------------------------------- */

/* The vocabularies containers name their tags in. */
typedef enum lf_tag_family
{
	/* MP4 ilst atoms: "©nam", "aART", "trkn". */
	LF_TAG_FAMILY_ITUNES,
	/* QuickTime: udta's "©xyz" and friends, and the keys of a 'mdta' handler, "com.apple.quicktime.make". */
	LF_TAG_FAMILY_QUICKTIME,
	/* ID3v2.2, 2.3 and 2.4 frame IDs: "TIT2", "TP1", "TXXX:Rip date". */
	LF_TAG_FAMILY_ID3V2,
	LF_TAG_FAMILY_ID3V1,
	LF_TAG_FAMILY_APE,
	/* RIFF INFO: "INAM", "IART", "ICRD". */
	LF_TAG_FAMILY_RIFF_INFO,
	/* ASF: the Content Description's "Title", "Author", ...; and descriptors, "WM/AlbumTitle". */
	LF_TAG_FAMILY_ASF,
	/* Matroska SimpleTag names: "TITLE", "ARTIST", "DATE_RELEASED". */
	LF_TAG_FAMILY_MATROSKA,
	/* Vorbis comment field names: "TITLE", "ARTIST", "DATE". */
	LF_TAG_FAMILY_VORBIS,
	/* FLV onMetaData names: "title", "creationdate", "encoder". */
	LF_TAG_FAMILY_FLV,
	/* AIFF text chunks: "NAME", "AUTH", "(c) ", "ANNO". */
	LF_TAG_FAMILY_AIFF,
} lf_tag_family;

/* Applies one tag to the properties its family's name maps to, as FFmpeg's demuxers name them so that a recording files
   where it did. A tag no property takes is left alone. */
void lf_apply_tag(lf_properties_draft* properties, dd_arena* arena, lf_tag_family family, dd_string key,
                  dd_string value, dd_string language);

/* The draft's pictures, streams and tags are grown in arena. */
typedef struct lf_media_draft lf_media_draft;

/* Adds a tag, trimmed, to the container's list and applies it. An empty value is not added. */
void lf_add_tag(lf_media_draft* out, dd_arena* arena, lf_tag_family family, dd_string key, dd_string value,
                dd_string language);

/* The ID3v2 tag at offset: its frames as tags, the properties they map to, APIC pictures, POPM ratings and the PRIV
   "XMP" packet, by the rule lf_id3_packet states. Unsynchronised tags and frames are read too, and compressed frames
   inflated within the scan's budget. Returns the size the tag takes, header and footer included, or 0 when no tag
   starts there; a tag whose frames are damaged keeps the frames before the damage. */
uint64_t lf_read_id3v2(lf_file* f, uint64_t offset, lf_media_budget* budget, dd_arena* arena, lf_media_draft* out);
/* The ID3v1 tag in the 128 bytes at offset, when it is one. Only fields the result lacks are taken. */
bool lf_read_id3v1(lf_file* f, uint64_t offset, dd_arena* arena, lf_media_draft* out);
/* The APE tag that ends at end, header and footer both found from its footer. Returns the bytes it takes, or 0 when
   none ends there. */
uint64_t lf_read_ape_tag(lf_file* f, uint64_t end, dd_arena* arena, lf_media_draft* out);

/* A Vorbis comment block - the vendor string, then counted fields - as FLAC, Ogg Vorbis, Opus, Speex and Theora hold it
   after their own signatures. METADATA_BLOCK_PICTURE fields become pictures. */
bool lf_read_vorbis_comments(dd_view_u8 block, dd_arena* arena, lf_media_draft* out);
/* A FLAC PICTURE block, in FLAC itself or base64-decoded from a comment. When block_offset is not zero the block lies
   in the file there and the picture is located rather than copied. */
bool lf_read_flac_picture(dd_view_u8 block, uint64_t block_offset, dd_arena* arena, lf_media_picture_draft* out);

/* ---- Dates and places
   --------------------------------------------------------------------------------------------- */

/* An ISO 6709 position, "+51.5142-000.0985+012.000/". False when it is not one, or is 0, 0. */
bool lf_parse_iso6709(dd_string text, lf_gps_position* out, double* altitude);

/* ---- Drafts of a scan
   ----------------------------------------------------------------------------------------------- */

/* A tag as the file stores it, in draft form: its key, its value and its language, as text. */
typedef struct lf_media_tag_draft
{
	dd_string key;
	dd_string value;
	dd_string language;
} lf_media_tag_draft;

/* A stream in draft form: the fields of lf_media_stream, with text as strings and its tags in a list. */
struct lf_media_stream_draft
{
	uint64_t id;
	double duration;
	uint64_t bit_rate;
	uint32_t kind;
	bool is_default;
	bool commentary;
	bool audio_description;
	dd_string codec;
	dd_string codec_tag;
	dd_string language;
	dd_string title;
	lf_video_draft video;
	lf_audio_draft audio;
	lf_media_tag_draft* tags;
	size_t tag_count;
	size_t tag_cap;
};

/* A picture in draft form: the fields of lf_media_picture (lf_embedded_image), with its bytes as a view and its text as
   strings. */
typedef struct lf_media_picture_draft
{
	lf_byte_range location;
	dd_view_u8 data;
	dd_string mime_type;
	dd_string description;
	int32_t type;
} lf_media_picture_draft;

/* What a media scan holds while it reads a file: its format, the shared properties, its streams, tags and pictures, and
   its structure rows. The layout of lf_media_scan_result packs it into one block. */
struct lf_media_draft
{
	uint32_t format;
	bool success;
	dd_status error_status;
	dd_string error_text;
	double duration;
	uint64_t bit_rate;
	lf_properties_draft properties;
	dd_string brand;
	lf_media_stream_draft* streams;
	size_t stream_count;
	size_t stream_cap;
	lf_media_tag_draft* tags;
	size_t tag_count;
	size_t tag_cap;
	dd_view_u8 xmp;
	/* Where the packet lies, as lf_scan_locate says of a still's parts; derived where no scanner says. */
	lf_locator xmp_located;
	lf_media_picture_draft* pictures;
	size_t picture_count;
	size_t picture_cap;
	lf_rows_draft structure;
	bool complete;
};

/* The packet a media scanner keeps, stored where it lies in the file. */
static inline void lf_media_locate_xmp(lf_media_draft* d, uint64_t offset, uint64_t length)
{
	d->xmp_located.offset = offset;
	d->xmp_located.stored = length;
	d->xmp_located.expanded = length;
	d->xmp_located.encoding = (uint32_t)LF_PART_STORED;
	d->xmp_located.pieces = 1;
}

/* Scans the recording f reads, which lf_identify_read named format, into out: the ID3v2 tag before the audio, then the
   container's scanner, then what every scan finishes with. Within limits, in arena. What the file holds, or a reader
   that fails, is the draft's error; the arena's failure is its own. */
void lf_media_scan_file(lf_file* f, lf_media_format format, lf_scan_intent intent, const lf_scan_limits* limits,
                        dd_arena* arena, lf_media_draft* out);

/* ---- Scanners
   ----------------------------------------------------------------------------------------------------- */

/* What a container's scanner is called with: its file, the intent, the budget, the arena and the draft it fills. */
typedef struct lf_media_context
{
	lf_file* file;
	lf_scan_intent intent;
	lf_media_budget* budget;
	dd_arena* arena;
	lf_media_draft* out;
} lf_media_context;

/* Each fills the draft from a file lf_detect_media_format named. DD_OK, or DD_MALFORMED with the draft's error text for
   a file it cannot read. */
dd_status lf_scan_mp4_media(lf_media_context* context);
dd_status lf_scan_matroska_media(lf_media_context* context);
dd_status lf_scan_avi_media(lf_media_context* context);
dd_status lf_scan_wav_media(lf_media_context* context);
dd_status lf_scan_aiff_media(lf_media_context* context);
dd_status lf_scan_asf_media(lf_media_context* context);
/* From the first frame after any leading ID3v2 tag, whose size is given. */
dd_status lf_scan_mpeg_audio_media(lf_media_context* context, uint64_t tag_size);
/* From the "fLaC" signature at offset, after any leading ID3v2 tag. */
dd_status lf_scan_flac_media(lf_media_context* context, uint64_t offset);
dd_status lf_scan_ogg_media(lf_media_context* context);
dd_status lf_scan_flv_media(lf_media_context* context);
dd_status lf_scan_mpeg_ts_media(lf_media_context* context);
dd_status lf_scan_mpeg_ps_media(lf_media_context* context);

/* A new stream at the end of the draft, made as lf_media_stream_reset makes a default stream. Null when the arena
   refuses. Every stream a scanner adds is made by this, so one that states no kind or colour reads as the default:
   data, with its colour codes unspecified (2). */
lf_media_stream_draft* lf_media_stream_push(dd_arena* arena, lf_media_draft* out);

/* The default stream: zeroed, its kind data, and its colour codes unspecified (2), as lf_video_format's are. The AVI
   and WAV scanners keep a stream in their own state until the scan's end, so it starts from these defaults too. */
static inline void lf_media_stream_reset(lf_media_stream_draft* s)
{
	memset(s, 0, sizeof *s);
	s->kind = LF_MEDIA_STREAM_KIND_DATA;
	s->video.color_primaries = 2;
	s->video.transfer = 2;
	s->video.matrix = 2;
}

/* Text made of parts, one after another, in arena: one allocation of exactly their total length and the terminator, as
   dd_arena_string makes a text of that length. The scanners join bounded text with the values it describes so. Empty
   when the arena refuses. */
static inline dd_string lf_media_text_parts(dd_arena* arena, const dd_string* parts, size_t count)
{
	size_t total = 0;
	size_t i;
	lf_string_buf b;

	for (i = 0; i < count; ++i)
	{
		total += parts[i].len;
	}
	b = lf_string_buf_make(dd_arena_bytes(arena, total + 1));
	for (i = 0; i < count; ++i)
	{
		lf_string_buf_add(&b, parts[i]);
	}
	return lf_string_buf_text(&b);
}

/* The text a "%.*s" conversion prints for s: up to its first NUL, where printf stops. */
static inline dd_string lf_media_printed(dd_string s)
{
	const void* nul = s.len != 0 ? memchr(s.p, 0, s.len) : NULL;

	return lf_string_make(s.p, nul != NULL ? (size_t)((const uint8_t*)nul - s.p) : s.len);
}

/* The duration and bit rate where the streams know them better than the container, and whether the scan is complete. */
void lf_finish_media_scan(lf_media_draft* out, uint64_t file_size);

#ifdef __cplusplus
}
#endif

#endif
