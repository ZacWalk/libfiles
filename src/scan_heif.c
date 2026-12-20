// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: The HEIF scanner - HEIC, AVIF and the other ISO base media still images - and the read of
// a HEIF file's XMP packet. Everything comes from the 'meta' box and the items it locates: the coded
// image is never read, except for a JPEG item's frame header. What a file reads as, and which files
// read at all, follow libheif 1.23 as Diffractor builds it, which scanned these files before: the
// primary item's size after its transforms, libheif's preferred decoding chroma and the HDR transfer its
// nclx colour names, how it attaches metadata items, thumbnails and auxiliary images, and the faults for
// which it refuses a whole file. An inspect scan lists the primary's colour, light levels and gain map too.

#include "bmff_internal.h"
#include "hdr_internal.h"
#include "heif_internal.h"
#include "libfiles/hdr.h"
#include "scan_internal.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* libheif's security limits, which decide what it refuses. */
enum
{
	LF_HEIF_MAX_ITEMS = 1000u,
	LF_HEIF_MAX_EXTENTS = 32u,
	LF_HEIF_MAX_CHILDREN = 100u,
	LF_HEIF_MAX_BRANDS = 1000u
};
static const uint64_t LF_HEIF_MAX_FILE_POSITION = UINT64_C(0x007FFFFFFFFFFFFF);
static const uint64_t LF_HEIF_MAX_LARGE_BOX = UINT64_C(0x0FFFFFFFFFFFFFFF);
enum
{
	LF_HEIF_MAX_COLOUR_PROFILE = (UINT64_C(100) * 1024u * 1024u),
	LF_HEIF_MAX_COMPONENTS = 256u,
	LF_HEIF_MAX_PIXEL_SIZE = 256u,
	LF_HEIF_MAX_OVERLAY_IMAGES = 5u,
	LF_HEIF_MAX_ENTITY_GROUP = 64u,
	LF_HEIF_MAX_BOX_NESTING = 20,
	LF_HEIF_MAX_FRACTION = 0x10000
};

/* libheif reads the file type box from the first kilobyte, and looks at a top-level box only while 32 bytes of the file
   remain from its start. */
enum
{
	LF_HEIF_FTYP_WINDOW = 1024u,
	LF_HEIF_TOP_BOX_WINDOW = 32u
};

/* libfiles' own bounds, where libheif has none. */
enum
{
	LF_HEIF_MAX_META_BOX = (UINT64_C(64) * 1024u * 1024u),
	LF_HEIF_MAX_TOP_LEVEL_BOXES = 65536u,
	LF_HEIF_MAX_METADATA_BLOCK = 16u * 1024u * 1024u
};

/* A JPEG item's frame header is looked for in growing reads rather than by reading the item. */
enum
{
	LF_HEIF_JPEG_SEARCH_STEP = 64u * 1024u
};

enum
{
	LF_HEIF_BOX_FTYP = 0x66747970u, /* ftyp */
	LF_HEIF_BOX_META = 0x6D657461u, /* meta */
	LF_HEIF_BOX_MOOV = 0x6D6F6F76u, /* moov */
	LF_HEIF_BOX_MINI = 0x6D696E69u, /* mini */
	LF_HEIF_BOX_HDLR = 0x68646C72u, /* hdlr */
	LF_HEIF_BOX_PITM = 0x7069746Du, /* pitm */
	LF_HEIF_BOX_ILOC = 0x696C6F63u, /* iloc */
	LF_HEIF_BOX_IINF = 0x69696E66u, /* iinf */
	LF_HEIF_BOX_INFE = 0x696E6665u, /* infe */
	LF_HEIF_BOX_IPRP = 0x69707270u, /* iprp */
	LF_HEIF_BOX_IPCO = 0x6970636Fu, /* ipco */
	LF_HEIF_BOX_IPMA = 0x69706D61u, /* ipma */
	LF_HEIF_BOX_IREF = 0x69726566u, /* iref */
	LF_HEIF_BOX_IDAT = 0x69646174u, /* idat */
	LF_HEIF_BOX_UUID = 0x75756964u, /* uuid */
	LF_HEIF_BOX_GRPL = 0x6772706Cu, /* grpl */
	LF_HEIF_BOX_DINF = 0x64696E66u, /* dinf */
	LF_HEIF_BOX_DREF = 0x64726566u, /* dref */
	LF_HEIF_BOX_URL = 0x75726C20u   /* url  */
};

enum
{
	LF_HEIF_GROUP_ALTR = 0x616C7472u, /* altr */
	LF_HEIF_GROUP_STER = 0x73746572u, /* ster */
	LF_HEIF_GROUP_PYMD = 0x70796D64u  /* pymd */
};

enum
{
	LF_HEIF_PROP_ISPE = 0x69737065u, /* ispe */
	LF_HEIF_PROP_IROT = 0x69726F74u, /* irot */
	LF_HEIF_PROP_IMIR = 0x696D6972u, /* imir */
	LF_HEIF_PROP_CLAP = 0x636C6170u, /* clap */
	LF_HEIF_PROP_COLR = 0x636F6C72u, /* colr */
	LF_HEIF_PROP_PASP = 0x70617370u, /* pasp */
	LF_HEIF_PROP_PIXI = 0x70697869u, /* pixi */
	LF_HEIF_PROP_AUXC = 0x61757843u, /* auxC */
	LF_HEIF_PROP_HVCC = 0x68766343u, /* hvcC */
	LF_HEIF_PROP_AV1C = 0x61763143u, /* av1C */
	LF_HEIF_PROP_AVCC = 0x61766343u, /* avcC */
	LF_HEIF_PROP_VVCC = 0x76766343u, /* vvcC */
	LF_HEIF_PROP_JPGC = 0x6A706743u, /* jpgC */
	LF_HEIF_PROP_J2KH = 0x6A326B48u, /* j2kH */
	LF_HEIF_PROP_MSKC = 0x6D736B43u, /* mskC */
	LF_HEIF_PROP_UNCC = 0x756E6343u, /* uncC */
	LF_HEIF_PROP_CMPD = 0x636D7064u, /* cmpd */
	LF_HEIF_PROP_RREF = 0x72726566u, /* rref */
	LF_HEIF_PROP_CMIN = 0x636D696Eu, /* cmin */
	LF_HEIF_PROP_ISCL = 0x6973636Cu, /* iscl */
	LF_HEIF_PROP_A1OP = 0x61316F70u, /* a1op */
	LF_HEIF_PROP_A1LX = 0x61316C78u, /* a1lx */
	LF_HEIF_PROP_TAIC = 0x74616963u, /* taic */
	LF_HEIF_PROP_ITAI = 0x69746169u, /* itai */
	LF_HEIF_PROP_CLLI = 0x636C6C69u, /* clli */
	LF_HEIF_PROP_MDCV = 0x6D646376u  /* mdcv */
};

enum
{
	LF_HEIF_ITEM_HVC1 = 0x68766331u, /* hvc1 */
	LF_HEIF_ITEM_AV01 = 0x61763031u, /* av01 */
	LF_HEIF_ITEM_AVC1 = 0x61766331u, /* avc1 */
	LF_HEIF_ITEM_VVC1 = 0x76766331u, /* vvc1 */
	LF_HEIF_ITEM_JPEG = 0x6A706567u, /* jpeg */
	LF_HEIF_ITEM_MIME = 0x6D696D65u, /* mime */
	LF_HEIF_ITEM_UNCI = 0x756E6369u, /* unci */
	LF_HEIF_ITEM_J2K1 = 0x6A326B31u, /* j2k1 */
	LF_HEIF_ITEM_LHV1 = 0x6C687631u, /* lhv1 */
	LF_HEIF_ITEM_MSKI = 0x6D736B69u, /* mski */
	LF_HEIF_ITEM_GRID = 0x67726964u, /* grid */
	LF_HEIF_ITEM_IOVL = 0x696F766Cu, /* iovl */
	LF_HEIF_ITEM_IDEN = 0x6964656Eu, /* iden */
	LF_HEIF_ITEM_TILI = 0x74696C69u, /* tili */
	LF_HEIF_ITEM_RGAN = 0x7267616Eu, /* rgan */
	LF_HEIF_ITEM_EXIF = 0x45786966u, /* Exif */
	LF_HEIF_ITEM_URI = 0x75726920u,  /* uri  */
	LF_HEIF_ITEM_TMAP = 0x746D6170u  /* tmap */
};

enum
{
	LF_HEIF_REF_THMB = 0x74686D62u, /* thmb */
	LF_HEIF_REF_AUXL = 0x6175786Cu, /* auxl */
	LF_HEIF_REF_CDSC = 0x63647363u, /* cdsc */
	LF_HEIF_REF_DIMG = 0x64696D67u, /* dimg */
	LF_HEIF_REF_PREM = 0x7072656Du, /* prem */
	LF_HEIF_REF_TEXT = 0x74657874u  /* text */
};

/* The chroma and colour names libheif uses. */
typedef enum heif_chroma
{
	HEIF_CHROMA_MONOCHROME = 0,
	HEIF_CHROMA_420 = 1,
	HEIF_CHROMA_422 = 2,
	HEIF_CHROMA_444 = 3,
	HEIF_CHROMA_INTERLEAVED_RGB = 10,
	HEIF_CHROMA_INTERLEAVED_RGBA = 11,
	HEIF_CHROMA_INTERLEAVED_RRGGBB = 12,
	HEIF_CHROMA_INTERLEAVED_RRGGBBAA = 13,
	HEIF_CHROMA_UNDEFINED = 99,
} heif_chroma;

typedef enum heif_colourspace
{
	HEIF_COLOURSPACE_YCBCR,
	HEIF_COLOURSPACE_RGB,
	HEIF_COLOURSPACE_MONOCHROME,
	HEIF_COLOURSPACE_UNDEFINED,
} heif_colourspace;

/* A property libheif could not parse. Its fatal faults refuse the whole file as the box is read; these two are kept,
   and an ignorable one refuses the file only when an image item uses it. */
typedef enum heif_fault
{
	HEIF_FAULT_NONE,
	HEIF_FAULT_IGNORABLE,
	HEIF_FAULT_OPTIONAL,
} heif_fault;

/* The error a scan refuses a file with: the text libheif's refusal gives, set where the refusal is made. */
typedef struct heif_ctx
{
	lf_file* f;
	dd_arena* arena;
	const char* error;
} heif_ctx;

static dd_status heif_fail(heif_ctx* ctx, const char* text)
{
	ctx->error = text;
	return DD_MALFORMED;
}

/* A four-character code, as the file writes it, for comparison with the constants above. */
static uint32_t heif_code(const char text[4])
{
	return lf_load_be32((const uint8_t*)text);
}

/* libheif's list of the box types it parses. Any other property it keeps unparsed, and refuses the file when an image
   item holds one as essential. */
static const char* const heif_libheif_box_types[] = {
	"ftyp", "free", "skip", "meta", "hdlr", "pitm", "iloc", "iinf", "infe", "iprp", "ipco", "ipma", "ispe",
	"auxC", "irot", "imir", "clap", "iscl", "iref", "rref", "hvcC", "hvc1", "av1C", "av01", "vvcC", "vvc1",
	"idat", "grpl", "pymd", "altr", "ster", "dinf", "dref", "url ", "colr", "pixi", "pasp", "lsel", "a1op",
	"a1lx", "clli", "mdcv", "amve", "ndwt", "cmin", "cmex", "udes", "jpgC", "mjpg", "elng", "cmpd", "uncC",
	"cmpC", "icef", "cpat", "splz", "sbpm", "snuc", "cloc", "uncv", "j2kH", "cdef", "cmap", "pclr", "j2kL",
	"j2ki", "mskC", "itai", "taic", "avcC", "avc1", "mini", "mdat", "moov", "mvhd", "trak", "tkhd", "mdia",
	"mdhd", "minf", "vmhd", "stbl", "stsd", "stts", "ctts", "stsc", "stco", "stsz", "stss", "ccst", "auxi",
	"edts", "elst", "sbgp", "sgpd", "btrt", "saiz", "saio", "urim", "uri ", "nmhd", "tref", "sdtp", "prfr",
};

/* The 'uuid' properties libheif parses: cmin, cmex and the two GIMI content identifiers. */
static const uint8_t heif_libheif_uuids[4][16] = {
	{0x22, 0xcc, 0x04, 0xc7, 0xd6, 0xd9, 0x4e, 0x07, 0x9d, 0x90, 0x4e, 0xb6, 0xec, 0xba, 0xf3, 0xa3},
	{0x43, 0x63, 0xe9, 0x14, 0x5b, 0x7d, 0x4a, 0xab, 0x97, 0xae, 0xbe, 0xa6, 0x98, 0x03, 0xb4, 0x34},
	{0x26, 0x1e, 0xf3, 0x74, 0x1d, 0x97, 0x5b, 0xba, 0xac, 0xbd, 0x9d, 0x2c, 0x8e, 0xa7, 0x35, 0x22},
	{0x9d, 0xb9, 0xdd, 0x6e, 0x37, 0x3c, 0x5a, 0x4e, 0x81, 0x10, 0x21, 0xfc, 0x83, 0xa9, 0x11, 0xfd},
};

enum
{
	LF_HEIF_UUID_CMIN = 0u,
	LF_HEIF_UUID_COMPONENT_IDS = 3u
};

/* The reference types libheif processes; an item whose 'rref' requires any other cannot be decoded. */
static const char* const heif_supported_references[] = {"thmb", "base", "cdsc", "dimg", "auxl", "prem"};

/* ---- A box's payload read as libheif's BitstreamRange reads one: a read past the end yields zero and marks the range
   failed, so a box is judged on whether it was read whole. ---- */

typedef struct heif_cursor
{
	dd_view_u8 data;
	size_t pos;
	bool failed;
} heif_cursor;

static heif_cursor heif_cursor_make(dd_view_u8 data)
{
	heif_cursor c;

	c.data = data;
	c.pos = 0;
	c.failed = false;
	return c;
}

static bool cur_at_end(const heif_cursor* c)
{
	return c->pos >= c->data.len;
}

static size_t cur_remaining(const heif_cursor* c)
{
	return c->data.len - c->pos;
}

static uint64_t cur_read(heif_cursor* c, size_t bytes)
{
	uint64_t value = 0;
	size_t i;

	if (cur_remaining(c) < bytes)
	{
		c->pos = c->data.len;
		c->failed = true;
		return 0;
	}

	for (i = 0; i < bytes; ++i)
	{
		value = value << 8 | c->data.p[c->pos + i];
	}
	c->pos += bytes;
	return value;
}

static uint8_t cur_u8(heif_cursor* c)
{
	return (uint8_t)cur_read(c, 1);
}

static uint16_t cur_u16(heif_cursor* c)
{
	return (uint16_t)cur_read(c, 2);
}

static uint32_t cur_u32(heif_cursor* c)
{
	return (uint32_t)cur_read(c, 4);
}

static uint64_t cur_u64(heif_cursor* c)
{
	return cur_read(c, 8);
}

/* iloc's field widths: four or eight bytes, and nothing read for any other width. */
static uint64_t cur_sized(heif_cursor* c, uint32_t bytes)
{
	return bytes == 4 || bytes == 8 ? cur_read(c, bytes) : 0;
}

/* A NUL-terminated string as libheif reads one: empty at the end of the box, and a string the box ends inside loses its
   last character. The string is a view of the box's bytes. */
static dd_string cur_string(heif_cursor* c)
{
	const size_t start = c->pos;
	size_t len = 0;

	while (c->pos < c->data.len)
	{
		const uint8_t ch = c->data.p[c->pos++];
		if (ch == 0 || c->pos == c->data.len)
		{
			break;
		}
		++len;
	}

	return lf_string_make(c->data.p + start, len);
}

/* The rest of the box, which the cursor then is at the end of. */
static dd_view_u8 cur_rest(heif_cursor* c)
{
	dd_view_u8 bytes = lf_view_u8_from(c->data, c->pos);
	c->pos = c->data.len;
	return bytes;
}

static void cur_skip(heif_cursor* c, size_t bytes)
{
	if (cur_remaining(c) < bytes)
	{
		c->pos = c->data.len;
		c->failed = true;
		return;
	}
	c->pos += bytes;
}

typedef struct heif_full_box
{
	uint8_t version;
	uint32_t flags;
} heif_full_box;

static heif_full_box heif_read_full_box(heif_cursor* c)
{
	const uint32_t word = cur_u32(c);
	heif_full_box box;

	box.version = (uint8_t)(word >> 24);
	box.flags = word & 0xffffffu;
	return box;
}

/* One box of a payload: its type, its size field, its payload and where it lies in the file. */
typedef struct heif_child
{
	uint32_t type;
	/* The size field: zero runs to the end of the box holding it. */
	uint64_t declared;
	dd_view_u8 payload;
	uint64_t payload_offset;
	/* The 16 bytes of a 'uuid' box's type, or null for another box. */
	const uint8_t* uuid;
	/* Where the box starts in the file, and its whole length, header included. */
	uint64_t offset;
	uint64_t size;
} heif_child;

typedef struct heif_children
{
	heif_child* items;
	size_t count;
	size_t cap;
} heif_children;

static dd_status heif_children_push(heif_ctx* ctx, heif_children* list, const heif_child* child)
{
	heif_child* slot = (heif_child*)lf_draft_push(ctx->arena, (void**)&list->items, &list->count, &list->cap,
	                                              sizeof *list->items, _Alignof(heif_child));
	if (slot == NULL)
	{
		return DD_LIMIT;
	}
	*slot = *child;
	return DD_OK;
}

/* The boxes a payload holds, split as libheif's read_children splits them: every byte must belong to a whole box. When
   has_count is set, that many are read and anything after them is not. */
static dd_status heif_read_children(heif_ctx* ctx, dd_view_u8 data, uint64_t offset, bool has_count, size_t count,
                                    heif_children* out)
{
	size_t pos = 0;

	memset(out, 0, sizeof *out);

	if (has_count && count > data.len / 8)
	{
		return heif_fail(ctx, "a HEIF box declares more boxes than it can hold");
	}

	while (pos < data.len && (!has_count || out->count < count))
	{
		size_t left;
		size_t header;
		uint64_t size;
		uint32_t type;
		heif_child box;
		uint64_t payload_size;
		dd_status status;

		if (!has_count && out->count > LF_HEIF_MAX_CHILDREN)
		{
			return heif_fail(ctx, "a HEIF box holds too many boxes");
		}

		left = data.len - pos;
		{
			lf_box_header h;
			if (lf_read_box_header_bytes(lf_view_u8_from(data, pos), &h) != LF_HEADER_BOX)
			{
				return heif_fail(ctx, "a HEIF box is cut short");
			}
			type = h.type;
			size = h.size;
			header = h.header;
		}

		memset(&box, 0, sizeof box);
		box.type = type;

		if (box.type == LF_HEIF_BOX_UUID)
		{
			if (left < header + 16)
			{
				return heif_fail(ctx, "a HEIF box is cut short");
			}
			box.uuid = data.p + pos + header;
			header += 16;
		}

		if (size > LF_HEIF_MAX_LARGE_BOX)
		{
			return heif_fail(ctx, "a HEIF box is too large");
		}

		payload_size = left - header;

		if (size != 0)
		{
			if (size < header)
			{
				return heif_fail(ctx, "a HEIF box is smaller than its header");
			}
			payload_size = size - header;
		}

		if (payload_size > left - header)
		{
			return heif_fail(ctx, "a HEIF box runs past the box holding it");
		}

		box.declared = size;
		box.payload = lf_view_u8_sub(data, pos + header, (size_t)payload_size);
		box.payload_offset = offset + pos + header;
		box.offset = offset + pos;
		box.size = header + payload_size;
		status = heif_children_push(ctx, out, &box);
		if (status != DD_OK)
		{
			return status;
		}
		pos += header + (size_t)payload_size;
	}

	if (has_count && out->count != count)
	{
		return heif_fail(ctx, "a HEIF box holds fewer boxes than it declares");
	}
	return DD_OK;
}

/* An nclx colour description. libheif's own default is all unspecified, which reads as none. */
typedef struct heif_nclx
{
	uint16_t primaries;
	uint16_t transfer;
	uint16_t matrix;
	bool full_range;
} heif_nclx;

static heif_nclx heif_nclx_default(void)
{
	heif_nclx n;

	n.primaries = 2;
	n.transfer = 2;
	n.matrix = 2;
	n.full_range = true;
	return n;
}

static bool heif_nclx_equal(const heif_nclx* a, const heif_nclx* b)
{
	return a->primaries == b->primaries && a->transfer == b->transfer && a->matrix == b->matrix &&
	       a->full_range == b->full_range;
}

/* A property libheif reads, or the fault it found in it, as one node of the item model: each field is used only for the
   property types the scan reads. */
typedef struct heif_unc_component
{
	uint32_t index;
	int32_t bits;
} heif_unc_component;

typedef struct heif_property
{
	uint32_t type;
	const uint8_t* uuid;
	heif_fault fault;

	/* ispe */
	uint32_t width;
	uint32_t height;
	/* irot, in degrees anticlockwise */
	uint32_t rotation;
	/* clap, the clean aperture rounded as libheif rounds it */
	int64_t clap_width;
	int64_t clap_height;
	/* pasp */
	uint32_t h_spacing;
	uint32_t v_spacing;
	/* colr */
	uint32_t colour_type;
	heif_nclx nclx;
	dd_view_u8 icc;
	uint64_t icc_offset; /* where the profile lies in the file */
	/* auxC */
	dd_string aux_type;
	/* clli: the brightest pixel's and the brightest frame average's light, in nits */
	uint16_t max_cll;
	uint16_t max_fall;
	/* mdcv: the mastering display's peak and black, in ten-thousandths of a nit */
	uint32_t mastering_max;
	uint32_t mastering_min;
	/* The coding configuration: libheif's chroma and the bit depths. */
	heif_chroma coded_chroma;
	int32_t luma_bits;
	int32_t chroma_bits;
	/* jpgC */
	dd_view_u8 data;
	/* uncC and cmpd */
	uint8_t version;
	uint32_t profile;
	heif_unc_component* components;
	size_t component_count;
	size_t component_cap;
	uint8_t sampling;
	uint16_t* component_types;
	size_t component_type_count;
	size_t component_type_cap;
	/* rref: the reference types the item requires */
	uint32_t* required_references;
	size_t required_reference_count;
	size_t required_reference_cap;
	/* cmin, read whole: a camera model, which needs the image's size */
	bool intrinsics;
} heif_property;

typedef struct heif_association
{
	uint32_t index;
	bool essential;
} heif_association;

typedef struct heif_property_list
{
	uint32_t item;
	heif_association* associations;
	size_t association_count;
	size_t association_cap;
} heif_property_list;

typedef struct heif_idat_box
{
	uint64_t data_offset;
	/* The size field, header included, which is what libheif bounds a read with. */
	uint64_t declared;
} heif_idat_box;

/* The item entries an iinf box holds, the box's version, and where the entries it declares end. */
typedef struct heif_item_information
{
	uint8_t version;
	lf_heif_item_entry* entries;
	size_t entry_count;
	size_t entry_cap;
	/* Where the entries the box declares end, in the file. */
	uint64_t entries_end;
} heif_item_information;

typedef struct heif_item_locations
{
	lf_heif_location_format format;
	lf_heif_location* locations;
	size_t location_count;
	size_t location_cap;
} heif_item_locations;

static dd_status heif_push_entry(heif_ctx* ctx, heif_item_information* info, const lf_heif_item_entry* entry)
{
	lf_heif_item_entry* slot = (lf_heif_item_entry*)lf_draft_push(ctx->arena, (void**)&info->entries,
	                                                              &info->entry_count, &info->entry_cap,
	                                                              sizeof *info->entries, _Alignof(lf_heif_item_entry));
	if (slot == NULL)
	{
		return DD_LIMIT;
	}
	*slot = *entry;
	return DD_OK;
}

/* Parses an item information entry, 'infe'. */
static dd_status heif_parse_infe(heif_ctx* ctx, dd_view_u8 payload, lf_heif_item_entry* entry)
{
	heif_cursor c = heif_cursor_make(payload);
	const heif_full_box box = heif_read_full_box(&c);

	memset(entry, 0, sizeof *entry);
	if (box.version > 3)
	{
		return heif_fail(ctx, "a HEIF item entry has an unknown version");
	}

	if (box.version <= 1)
	{
		entry->id = cur_u16(&c);
		cur_u16(&c);
		cur_string(&c);
		entry->content_type = cur_string(&c);
		entry->content_encoding = cur_string(&c);
	}
	else
	{
		entry->hidden = (box.flags & 1u) != 0;
		entry->id = box.version == 2 ? cur_u16(&c) : cur_u32(&c);
		cur_u16(&c);
		entry->type = cur_u32(&c);
		cur_string(&c);

		if (entry->type == LF_HEIF_ITEM_MIME)
		{
			entry->content_type = cur_string(&c);
			entry->content_encoding = cur_string(&c);
		}
		else if (entry->type == LF_HEIF_ITEM_URI)
		{
			cur_string(&c);
		}
	}

	if (c.failed)
	{
		return heif_fail(ctx, "a HEIF item entry is cut short");
	}
	return DD_OK;
}

/* Parses an item information box, 'iinf', and the entries and boxes it holds. The check of a box the entries do not
   hold is passed to check_box, which this file defines below. */
static dd_status heif_check_box(heif_ctx* ctx, const heif_child* box, uint32_t depth);

static dd_status heif_parse_iinf(heif_ctx* ctx, const heif_child* box, uint32_t depth, heif_item_information* info)
{
	heif_cursor c = heif_cursor_make(box->payload);
	heif_full_box header;
	uint32_t count;
	size_t start;
	heif_children children;
	size_t i;
	dd_status status;

	memset(info, 0, sizeof *info);
	header = heif_read_full_box(&c);
	count = header.version > 0 ? cur_u32(&c) : cur_u16(&c);

	info->version = header.version;
	info->entries_end = box->payload_offset + c.pos;

	/* libheif takes an item count it could not read as zero, and so an empty list. */
	if (count == 0)
	{
		return DD_OK;
	}
	if (count > LF_HEIF_MAX_ITEMS)
	{
		return heif_fail(ctx, "a HEIF file declares too many items");
	}

	start = c.pos;

	status = heif_read_children(ctx, cur_rest(&c), box->payload_offset + start, true, count, &children);
	if (status != DD_OK)
	{
		return status;
	}

	for (i = 0; i < children.count; ++i)
	{
		const heif_child* child = &children.items[i];

		if (child->type == LF_HEIF_BOX_INFE)
		{
			lf_heif_item_entry entry;

			status = heif_parse_infe(ctx, child->payload, &entry);
			if (status != DD_OK)
			{
				return status;
			}
			status = heif_push_entry(ctx, info, &entry);
			if (status != DD_OK)
			{
				return status;
			}
		}
		else
		{
			status = heif_check_box(ctx, child, depth + 1);
			if (status != DD_OK)
			{
				return status;
			}
		}

		info->entries_end = child->offset + child->size;
	}

	return DD_OK;
}

static dd_status heif_push_location(heif_ctx* ctx, heif_item_locations* locations, const lf_heif_location* location)
{
	lf_heif_location* slot = (lf_heif_location*)lf_draft_push(ctx->arena, (void**)&locations->locations,
	                                                          &locations->location_count, &locations->location_cap,
	                                                          sizeof *locations->locations, _Alignof(lf_heif_location));
	if (slot == NULL)
	{
		return DD_LIMIT;
	}
	*slot = *location;
	return DD_OK;
}

static dd_status heif_push_extent(heif_ctx* ctx, lf_heif_location* location, size_t* cap, const lf_heif_extent* extent)
{
	lf_heif_extent* extents;
	size_t i;

	if (location->extent_count == *cap)
	{
		const size_t new_cap = *cap == 0 ? 4 : *cap * 2;
		extents = (lf_heif_extent*)dd_arena_alloc_uninit(ctx->arena, new_cap * sizeof *extents,
		                                                 _Alignof(lf_heif_extent));
		if (extents == NULL)
		{
			return DD_LIMIT;
		}
		for (i = 0; i < location->extent_count; ++i)
		{
			extents[i] = location->extents[i];
		}
		location->extents = extents;
		*cap = new_cap;
	}
	location->extents[location->extent_count++] = *extent;
	return DD_OK;
}

/* Parses an item location box, 'iloc'. */
static dd_status heif_parse_iloc(heif_ctx* ctx, dd_view_u8 payload, heif_item_locations* result)
{
	heif_cursor c = heif_cursor_make(payload);
	const heif_full_box box = heif_read_full_box(&c);
	uint16_t sizes;
	uint32_t count;
	uint32_t i;

	memset(result, 0, sizeof *result);
	if (box.version > 2)
	{
		return heif_fail(ctx, "the HEIF item locations have an unknown version");
	}

	sizes = cur_u16(&c);
	result->format.version = box.version;
	result->format.offset_size = sizes >> 12 & 0xfu;
	result->format.length_size = sizes >> 8 & 0xfu;
	result->format.base_size = sizes >> 4 & 0xfu;
	result->format.index_size = box.version >= 1 ? sizes & 0xfu : 0u;
	count = box.version < 2 ? cur_u16(&c) : cur_u32(&c);

	if (count > LF_HEIF_MAX_ITEMS)
	{
		return heif_fail(ctx, "the HEIF item locations list too many items");
	}

	for (i = 0; i < count; ++i)
	{
		lf_heif_location item;
		uint16_t extent_count;
		uint32_t e;
		size_t extent_cap = 0;
		dd_status status;

		if (cur_at_end(&c))
		{
			return heif_fail(ctx, "the HEIF item locations are cut short");
		}

		memset(&item, 0, sizeof item);
		item.item = box.version < 2 ? cur_u16(&c) : cur_u32(&c);
		if (box.version >= 1)
		{
			item.method = (uint8_t)(cur_u16(&c) & 0xfu);
		}
		item.data_reference = cur_u16(&c);
		item.base = cur_sized(&c, result->format.base_size);

		extent_count = cur_u16(&c);
		if (extent_count > LF_HEIF_MAX_EXTENTS)
		{
			return heif_fail(ctx, "a HEIF item has too many extents");
		}

		for (e = 0; e < extent_count; ++e)
		{
			lf_heif_extent x;

			if (cur_at_end(&c))
			{
				return heif_fail(ctx, "the HEIF item locations are cut short");
			}

			x.index = cur_sized(&c, result->format.index_size);
			x.offset = cur_sized(&c, result->format.offset_size);
			x.length = cur_sized(&c, result->format.length_size);
			status = heif_push_extent(ctx, &item, &extent_cap, &x);
			if (status != DD_OK)
			{
				return status;
			}
		}

		if (!c.failed)
		{
			status = heif_push_location(ctx, result, &item);
			if (status != DD_OK)
			{
				return status;
			}
		}
	}

	if (c.failed)
	{
		return heif_fail(ctx, "the HEIF item locations are cut short");
	}
	return DD_OK;
}

/* Pushes one zeroed element onto a list in the arena: the element, or null when the arena refuses. */
static void* heif_push(heif_ctx* ctx, void** items, size_t* count, size_t* cap, size_t size, size_t align)
{
	return lf_draft_push(ctx->arena, items, count, cap, size, align);
}

typedef struct heif_property_lists
{
	heif_property_list* items;
	size_t count;
	size_t cap;
} heif_property_lists;

/* Parses an item property association box, 'ipma', into the lists it names. */
static dd_status heif_parse_ipma(heif_ctx* ctx, dd_view_u8 payload, heif_property_lists* lists)
{
	heif_cursor c = heif_cursor_make(payload);
	const heif_full_box box = heif_read_full_box(&c);
	uint32_t count;
	uint32_t i;

	if (box.version > 1)
	{
		return heif_fail(ctx, "the HEIF property associations have an unknown version");
	}

	count = cur_u32(&c);
	if (count > LF_HEIF_MAX_ITEMS)
	{
		return heif_fail(ctx, "the HEIF property associations list too many items");
	}

	for (i = 0; i < count && !c.failed && !cur_at_end(&c); ++i)
	{
		heif_property_list list;
		uint32_t k;
		uint32_t associations;
		heif_property_list* slot;

		memset(&list, 0, sizeof list);
		list.item = box.version < 1 ? cur_u16(&c) : cur_u32(&c);
		associations = cur_u8(&c);

		for (k = 0; k < associations; ++k)
		{
			heif_association a;
			heif_association* at;

			memset(&a, 0, sizeof a);
			if (box.flags & 1u)
			{
				const uint16_t value = cur_u16(&c);
				a.essential = (value & 0x8000u) != 0;
				a.index = value & 0x7fffu;
			}
			else
			{
				const uint8_t value = cur_u8(&c);
				a.essential = (value & 0x80u) != 0;
				a.index = value & 0x7fu;
			}

			at = (heif_association*)heif_push(ctx, (void**)&list.associations, &list.association_count,
			                                  &list.association_cap, sizeof *at, _Alignof(heif_association));
			if (at == NULL)
			{
				return DD_LIMIT;
			}
			*at = a;
		}

		slot = (heif_property_list*)heif_push(ctx, (void**)&lists->items, &lists->count, &lists->cap, sizeof *slot,
		                                      _Alignof(heif_property_list));
		if (slot == NULL)
		{
			return DD_LIMIT;
		}
		*slot = list;
	}

	if (c.failed)
	{
		return heif_fail(ctx, "the HEIF property associations are cut short");
	}
	return DD_OK;
}

/* Parses an item reference box, 'iref'. */
typedef struct heif_references
{
	uint8_t version;
	lf_heif_reference* items;
	size_t count;
	size_t cap;
} heif_references;

static dd_status heif_parse_iref(heif_ctx* ctx, dd_view_u8 payload, heif_references* result)
{
	heif_cursor c = heif_cursor_make(payload);
	const heif_full_box box = heif_read_full_box(&c);
	const uint32_t id_bytes = box.version == 0 ? 2u : 4u;

	memset(result, 0, sizeof *result);
	if (box.version > 1)
	{
		return heif_fail(ctx, "the HEIF item references have an unknown version");
	}

	result->version = box.version;

	while (!cur_at_end(&c))
	{
		uint32_t size;
		lf_heif_reference ref;
		uint16_t count;
		uint32_t i;
		size_t to_cap;
		lf_heif_reference* slot;

		if (result->count >= LF_HEIF_MAX_ITEMS)
		{
			return heif_fail(ctx, "a HEIF file has too many item references");
		}

		/* Each reference has a box header, but libheif never uses its size: the entries follow one another however long
		   they say they are. */
		size = cur_u32(&c);
		memset(&ref, 0, sizeof ref);
		ref.type = cur_u32(&c);
		if (size == 1)
		{
			cur_u64(&c);
		}
		if (ref.type == LF_HEIF_BOX_UUID)
		{
			cur_read(&c, 16);
		}
		if (c.failed)
		{
			return heif_fail(ctx, "the HEIF item references are cut short");
		}

		ref.from = (uint32_t)cur_read(&c, id_bytes);
		count = cur_u16(&c);
		if (count == 0)
		{
			return heif_fail(ctx, "a HEIF item reference names no items");
		}
		if (count > LF_HEIF_MAX_ITEMS)
		{
			return heif_fail(ctx, "a HEIF item reference names too many items");
		}

		to_cap = 0;
		for (i = 0; i < count; ++i)
		{
			uint32_t* to;

			if (cur_at_end(&c))
			{
				return heif_fail(ctx, "the HEIF item references are cut short");
			}
			to = (uint32_t*)heif_push(ctx, (void**)&ref.to, &ref.to_count, &to_cap, sizeof *to, _Alignof(uint32_t));
			if (to == NULL)
			{
				return DD_LIMIT;
			}
			*to = (uint32_t)cur_read(&c, id_bytes);
		}

		slot = (lf_heif_reference*)heif_push(ctx, (void**)&result->items, &result->count, &result->cap, sizeof *slot,
		                                     _Alignof(lf_heif_reference));
		if (slot == NULL)
		{
			return DD_LIMIT;
		}
		*slot = ref;
	}

	if (c.failed)
	{
		return heif_fail(ctx, "the HEIF item references are cut short");
	}
	return DD_OK;
}

/* libheif's Fraction: both terms within 32 bits and a denominator that is not zero, reduced until the denominator, and
   then the numerator, fit in 17 bits. */
static bool heif_fraction(int64_t numerator, int64_t denominator, int64_t* out_numerator, int64_t* out_denominator)
{
	const int64_t low = INT32_MIN;
	const int64_t high = INT32_MAX;

	if (numerator < low || numerator > high || denominator < low || denominator > high)
	{
		return false;
	}

	while (denominator > LF_HEIF_MAX_FRACTION || denominator < -LF_HEIF_MAX_FRACTION)
	{
		numerator /= 2;
		denominator /= 2;
	}

	while (denominator > 1 && (numerator > LF_HEIF_MAX_FRACTION || numerator < -LF_HEIF_MAX_FRACTION))
	{
		numerator /= 2;
		denominator /= 2;
	}

	if (denominator == 0)
	{
		return false;
	}
	*out_numerator = numerator;
	*out_denominator = denominator;
	return true;
}

static int64_t heif_round_fraction(int64_t numerator, int64_t denominator)
{
	return (int32_t)((numerator + denominator / 2) / denominator);
}

static void heif_parse_hvcc(heif_cursor* c, heif_property* p)
{
	uint32_t i;
	uint32_t arrays;

	cur_read(c, 12);
	cur_u8(c);
	cur_u16(c);
	cur_u8(c);
	p->coded_chroma = (heif_chroma)(cur_u8(c) & 3u);
	p->luma_bits = (cur_u8(c) & 7) + 8;
	p->chroma_bits = (cur_u8(c) & 7) + 8;
	cur_u16(c);
	cur_u8(c);

	arrays = cur_u8(c);

	for (i = 0; i < arrays && !c->failed; ++i)
	{
		uint32_t u;
		uint32_t units;

		cur_u8(c);
		units = cur_u16(c);

		for (u = 0; u < units && !c->failed; ++u)
		{
			cur_skip(c, cur_u16(c));
		}
	}
}

static void heif_parse_avcc(heif_cursor* c, heif_property* p)
{
	uint8_t profile;
	uint32_t i;
	uint32_t sequence_sets;
	uint32_t picture_sets;

	cur_u8(c);
	profile = cur_u8(c);
	cur_u8(c);
	cur_u8(c);
	cur_u8(c);

	p->coded_chroma = HEIF_CHROMA_420;
	p->luma_bits = 8;
	p->chroma_bits = 8;

	sequence_sets = cur_u8(c) & 0x1fu;
	for (i = 0; i < sequence_sets; ++i)
	{
		cur_skip(c, cur_u16(c));
	}

	picture_sets = cur_u8(c);
	for (i = 0; i < picture_sets; ++i)
	{
		cur_skip(c, cur_u16(c));
	}

	/* The high profiles' extension, which states the chroma format and bit depths. */
	if (cur_remaining(c) > 0 && profile != 66 && profile != 77 && profile != 88)
	{
		uint32_t extensions;

		p->coded_chroma = (heif_chroma)(cur_u8(c) & 3u);
		p->luma_bits = 8 + (cur_u8(c) & 7);
		p->chroma_bits = 8 + (cur_u8(c) & 7);

		extensions = cur_u8(c);
		for (i = 0; i < extensions; ++i)
		{
			cur_skip(c, cur_u16(c));
		}
	}
}

static dd_status heif_parse_vvcc(heif_ctx* ctx, heif_cursor* c, heif_property* p)
{
	uint8_t flags;
	uint32_t bit_depth_minus8 = 0;

	heif_read_full_box(c);
	flags = cur_u8(c);
	p->coded_chroma = HEIF_CHROMA_MONOCHROME;

	if (flags & 1u)
	{
		uint16_t word = cur_u16(c);
		uint32_t constraint_bytes;

		p->coded_chroma = (heif_chroma)(word & 3u);
		bit_depth_minus8 = cur_u8(c) >> 5 & 7u;

		constraint_bytes = cur_u8(c) & 0x3fu;
		if (!c->failed && constraint_bytes == 0)
		{
			return heif_fail(ctx, "a HEIF VVC configuration is malformed");
		}

		cur_u8(c);
		cur_u8(c);
		cur_skip(c, constraint_bytes);
	}

	p->luma_bits = (flags & 1u) ? (int32_t)bit_depth_minus8 + 8 : 8;
	p->chroma_bits = p->luma_bits;
	return DD_OK;
}

static bool heif_uncc_profile_known(uint32_t profile)
{
	static const char* const profiles[] = {"rgb3", "rgba", "abgr", "2vuy", "yuv2", "yvyu", "vyuy",
	                                       "yuv1", "v308", "v408", "y210", "v410", "v210", "i420",
	                                       "nv12", "nv21", "yu22", "yv22", "yv20"};
	size_t i;

	for (i = 0; i < sizeof profiles / sizeof profiles[0]; ++i)
	{
		if (heif_code(profiles[i]) == profile)
		{
			return true;
		}
	}
	return false;
}

static dd_status heif_parse_uncc(heif_ctx* ctx, heif_cursor* c, heif_property* p)
{
	const heif_full_box box = heif_read_full_box(c);

	p->version = box.version;
	p->profile = cur_u32(c);

	if (box.version == 1)
	{
		if (!c->failed && !heif_uncc_profile_known(p->profile))
		{
			return heif_fail(ctx, "a HEIF uncompressed image has an unknown profile");
		}
	}
	else if (box.version == 0)
	{
		uint32_t count = cur_u32(c);
		uint32_t i;

		if (count > LF_HEIF_MAX_COMPONENTS)
		{
			return heif_fail(ctx, "a HEIF uncompressed image has too many components");
		}

		for (i = 0; i < count && !c->failed && !cur_at_end(c); ++i)
		{
			heif_unc_component component;
			uint8_t format;
			uint8_t align;
			heif_unc_component* slot;

			component.index = cur_u16(c);
			component.bits = cur_u8(c) + 1;
			format = cur_u8(c);
			align = cur_u8(c);

			slot = (heif_unc_component*)heif_push(ctx, (void**)&p->components, &p->component_count, &p->component_cap,
			                                      sizeof *slot, _Alignof(heif_unc_component));
			if (slot == NULL)
			{
				return DD_LIMIT;
			}
			*slot = component;

			if (format > 3)
			{
				return heif_fail(ctx, "a HEIF uncompressed image has an invalid component format");
			}
			if (align != 0 && align * 8 < component.bits)
			{
				return heif_fail(ctx, "a HEIF uncompressed image has an invalid alignment");
			}
		}

		p->sampling = cur_u8(c);
		if (p->sampling > 3)
		{
			return heif_fail(ctx, "a HEIF uncompressed image has an invalid sampling mode");
		}
		if (cur_u8(c) > 5)
		{
			return heif_fail(ctx, "a HEIF uncompressed image has an invalid interleave mode");
		}

		cur_u8(c);
		cur_u8(c);
		if (cur_u32(c) > LF_HEIF_MAX_PIXEL_SIZE)
		{
			return heif_fail(ctx, "a HEIF uncompressed image's pixels are too large");
		}
		cur_u32(c);
		cur_u32(c);
		if (cur_u32(c) == 0xffffffffu || cur_u32(c) == 0xffffffffu)
		{
			return heif_fail(ctx, "a HEIF uncompressed image has too many tiles");
		}
	}
	return DD_OK;
}

static dd_status heif_parse_cmpd(heif_ctx* ctx, heif_cursor* c, heif_property* p)
{
	uint32_t count = cur_u32(c);
	uint32_t i;

	if (count > LF_HEIF_MAX_COMPONENTS)
	{
		return heif_fail(ctx, "a HEIF component definition has too many components");
	}

	for (i = 0; i < count; ++i)
	{
		uint16_t type;
		uint16_t* slot;

		if (cur_at_end(c))
		{
			return heif_fail(ctx, "a HEIF component definition is cut short");
		}

		type = cur_u16(c);
		if (type >= 0x8000u)
		{
			cur_string(c);
		}

		slot = (uint16_t*)heif_push(ctx, (void**)&p->component_types, &p->component_type_count, &p->component_type_cap,
		                            sizeof *slot, _Alignof(uint16_t));
		if (slot == NULL)
		{
			return DD_LIMIT;
		}
		*slot = type;
	}
	return DD_OK;
}

static dd_status heif_parse_rref(heif_ctx* ctx, heif_cursor* c, heif_property* p)
{
	bool words;
	uint8_t count;
	uint32_t i;

	if (heif_read_full_box(c).version > 1)
	{
		return heif_fail(ctx, "a HEIF required references property has an unknown version");
	}

	/* The count is a byte, but libheif reads it as a word when the rest of the box is a whole number of words, as two
	   conformance files store it, and keeps its low byte. */
	words = cur_remaining(c) > 0 && cur_remaining(c) % 4 == 0;
	count = (uint8_t)(words ? cur_u32(c) : cur_u8(c));

	for (i = 0; i < count; ++i)
	{
		uint32_t* slot = (uint32_t*)heif_push(ctx, (void**)&p->required_references, &p->required_reference_count,
		                                      &p->required_reference_cap, sizeof *slot, _Alignof(uint32_t));
		if (slot == NULL)
		{
			return DD_LIMIT;
		}
		*slot = cur_u32(c);
	}

	if (c->failed)
	{
		return heif_fail(ctx, "a HEIF required references property is cut short");
	}
	return DD_OK;
}

/* A camera model fault is optional to libheif; a model read whole needs the image's size. */
static void heif_parse_cmin(heif_cursor* c, heif_property* p)
{
	const heif_full_box header = heif_read_full_box(c);

	if (header.version > 0)
	{
		return;
	}

	cur_skip(c, (header.flags & 1u) ? 20 : 12);
	p->intrinsics = !c->failed;
}

static void heif_parse_component_ids(heif_cursor* c, heif_property* p)
{
	const uint32_t count = cur_u32(c);
	uint32_t i;

	if (count > LF_HEIF_MAX_COMPONENTS)
	{
		p->fault = HEIF_FAULT_IGNORABLE;
		return;
	}

	for (i = 0; i < count && p->fault == HEIF_FAULT_NONE; ++i)
	{
		if (cur_at_end(c))
		{
			p->fault = HEIF_FAULT_IGNORABLE;
		}
		else
		{
			cur_string(c);
		}
	}

	if (c->failed)
	{
		p->fault = HEIF_FAULT_IGNORABLE;
	}
}

/* An entity group as libheif parses one: the group, its entities, and how many it allows. It reads past a group's end
   as zeros without complaint. */
static bool heif_entity_group_valid(const heif_child* box)
{
	heif_cursor c = heif_cursor_make(box->payload);
	uint32_t entities;

	heif_read_full_box(&c);
	if (c.failed)
	{
		return false;
	}

	cur_u32(&c);
	entities = cur_u32(&c);
	if (entities > cur_remaining(&c) / 4 || entities > LF_HEIF_MAX_ENTITY_GROUP)
	{
		return false;
	}
	return box->type != LF_HEIF_GROUP_STER || entities == 2;
}

/* Parses one property, as libheif parses it. A fault libheif treats as fatal is returned as its refusal, since it
   refuses the file for it however the property is used. */
static dd_status heif_parse_property(heif_ctx* ctx, const heif_child* box, heif_property* p)
{
	heif_cursor c = heif_cursor_make(box->payload);

	memset(p, 0, sizeof *p);
	p->type = box->type;
	p->uuid = box->uuid;
	p->fault = HEIF_FAULT_NONE;
	p->nclx = heif_nclx_default();
	p->h_spacing = 1;
	p->v_spacing = 1;
	p->coded_chroma = HEIF_CHROMA_UNDEFINED;
	p->luma_bits = -1;
	p->chroma_bits = -1;

	if (box->type == LF_HEIF_BOX_UUID && box->uuid != NULL)
	{
		if (memcmp(box->uuid, heif_libheif_uuids[LF_HEIF_UUID_CMIN], 16) == 0)
		{
			heif_parse_cmin(&c, p);
		}
		else if (memcmp(box->uuid, heif_libheif_uuids[LF_HEIF_UUID_COMPONENT_IDS], 16) == 0)
		{
			heif_parse_component_ids(&c, p);
		}
		return DD_OK;
	}

	switch (box->type)
	{
	case LF_HEIF_PROP_ISPE:
		if (heif_read_full_box(&c).version != 0)
		{
			return heif_fail(ctx, "a HEIF image size has an unknown version");
		}
		p->width = cur_u32(&c);
		p->height = cur_u32(&c);
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF item property is malformed");
		}
		break;

	case LF_HEIF_PROP_COLR:
	{
		p->colour_type = cur_u32(&c);

		if (p->colour_type == heif_code("nclx") || p->colour_type == heif_code("nclc"))
		{
			p->nclx.primaries = cur_u16(&c);
			p->nclx.transfer = cur_u16(&c);
			p->nclx.matrix = cur_u16(&c);
			p->nclx.full_range = p->colour_type == heif_code("nclx") ? (cur_u8(&c) & 0x80u) != 0 : p->nclx.matrix == 0;
			if (c.failed)
			{
				return heif_fail(ctx, "a HEIF item property is malformed");
			}
		}
		else if (p->colour_type == heif_code("prof") || p->colour_type == heif_code("rICC"))
		{
			if (box->declared == 0)
			{
				return heif_fail(ctx, "a HEIF colour profile has no size");
			}
			if (cur_remaining(&c) > LF_HEIF_MAX_COLOUR_PROFILE)
			{
				return heif_fail(ctx, "a HEIF colour profile is too large");
			}
			p->icc_offset = box->payload_offset + c.pos;
			p->icc = cur_rest(&c);
		}
		else
		{
			return heif_fail(ctx, "a HEIF colour description has an unknown type");
		}
		break;
	}

	case LF_HEIF_PROP_AUXC:
		if (heif_read_full_box(&c).version != 0)
		{
			return heif_fail(ctx, "a HEIF auxiliary type has an unknown version");
		}
		p->aux_type = cur_string(&c);
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF item property is malformed");
		}
		break;

	case LF_HEIF_PROP_IROT:
		p->rotation = (cur_u8(&c) & 3u) * 90u;
		if (c.failed)
		{
			p->fault = HEIF_FAULT_IGNORABLE;
		}
		break;

	case LF_HEIF_PROP_IMIR:
		cur_u8(&c);
		if (c.failed)
		{
			p->fault = HEIF_FAULT_IGNORABLE;
		}
		break;

	case LF_HEIF_PROP_CLAP:
	{
		const uint32_t width_num = cur_u32(&c);
		const uint32_t width_den = cur_u32(&c);
		const uint32_t height_num = cur_u32(&c);
		const uint32_t height_den = cur_u32(&c);
		const int32_t h_offset_num = (int32_t)cur_u32(&c);
		const uint32_t h_offset_den = cur_u32(&c);
		const int32_t v_offset_num = (int32_t)cur_u32(&c);
		const uint32_t v_offset_den = cur_u32(&c);
		int64_t wn = 0;
		int64_t wd = 0;
		int64_t hn = 0;
		int64_t hd = 0;
		int64_t on = 0;
		int64_t od = 0;
		bool width_ok;
		bool height_ok;

		width_ok = heif_fraction(width_num, width_den, &wn, &wd);
		height_ok = heif_fraction(height_num, height_den, &hn, &hd);

		if (c.failed || !width_ok || !height_ok || !heif_fraction(h_offset_num, h_offset_den, &on, &od) ||
		    !heif_fraction(v_offset_num, v_offset_den, &on, &od))
		{
			p->fault = HEIF_FAULT_IGNORABLE;
			break;
		}

		p->clap_width = heif_round_fraction(wn, wd);
		p->clap_height = heif_round_fraction(hn, hd);
		break;
	}

	case LF_HEIF_PROP_PASP:
		p->h_spacing = cur_u32(&c);
		p->v_spacing = cur_u32(&c);
		if (c.failed)
		{
			p->fault = HEIF_FAULT_OPTIONAL;
		}
		break;

	/* Read for the listing alone: libheif keeps a light level it cannot read out of the picture's description, and
	   refuses nothing for it. */
	case LF_HEIF_PROP_CLLI:
		p->max_cll = cur_u16(&c);
		p->max_fall = cur_u16(&c);
		if (c.failed)
		{
			p->fault = HEIF_FAULT_OPTIONAL;
		}
		break;

	case LF_HEIF_PROP_MDCV:
	{
		/* The display's primaries and white point, then its luminance. */
		uint32_t i;
		for (i = 0; i < 8; ++i)
		{
			cur_u16(&c);
		}
	}
		p->mastering_max = cur_u32(&c);
		p->mastering_min = cur_u32(&c);
		if (c.failed)
		{
			p->fault = HEIF_FAULT_OPTIONAL;
		}
		break;

	case LF_HEIF_PROP_PIXI:
		if (heif_read_full_box(&c).version != 0)
		{
			p->fault = HEIF_FAULT_OPTIONAL;
			break;
		}

		cur_skip(&c, cur_u8(&c));
		if (c.failed)
		{
			p->fault = HEIF_FAULT_OPTIONAL;
		}
		break;

	case LF_HEIF_PROP_HVCC:
		heif_parse_hvcc(&c, p);
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF item property is malformed");
		}
		break;

	case LF_HEIF_PROP_AV1C:
	{
		uint8_t flags;
		bool high_bitdepth;
		bool twelve_bit;
		bool monochrome;
		uint32_t subsampling_x;
		uint32_t subsampling_y;

		if (box->declared == 0)
		{
			return heif_fail(ctx, "a HEIF AV1 configuration has no size");
		}

		cur_u8(&c);
		cur_u8(&c);
		flags = cur_u8(&c);
		cur_u8(&c);
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF item property is malformed");
		}

		high_bitdepth = ((flags >> 6) & 1u) != 0;
		twelve_bit = ((flags >> 5) & 1u) != 0;
		monochrome = ((flags >> 4) & 1u) != 0;
		subsampling_x = (flags >> 3) & 1u;
		subsampling_y = (flags >> 2) & 1u;

		if (monochrome)
		{
			p->coded_chroma = HEIF_CHROMA_MONOCHROME;
		}
		else if (subsampling_x == 1 && subsampling_y == 1)
		{
			p->coded_chroma = HEIF_CHROMA_420;
		}
		else if (subsampling_x == 1 && subsampling_y == 0)
		{
			p->coded_chroma = HEIF_CHROMA_422;
		}
		else if (subsampling_x == 0 && subsampling_y == 0)
		{
			p->coded_chroma = HEIF_CHROMA_444;
		}
		else
		{
			p->coded_chroma = HEIF_CHROMA_UNDEFINED;
		}

		p->luma_bits = !high_bitdepth ? 8 : twelve_bit ? 12 : 10;
		p->chroma_bits = p->luma_bits;
		break;
	}

	case LF_HEIF_PROP_AVCC:
		heif_parse_avcc(&c, p);
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF item property is malformed");
		}
		break;

	case LF_HEIF_PROP_VVCC:
	{
		const dd_status status = heif_parse_vvcc(ctx, &c, p);
		if (status != DD_OK)
		{
			return status;
		}
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF item property is malformed");
		}
		break;
	}

	case LF_HEIF_PROP_JPGC:
		if (box->declared == 0)
		{
			return heif_fail(ctx, "a HEIF JPEG configuration has no size");
		}
		p->data = cur_rest(&c);
		break;

	case LF_HEIF_PROP_MSKC:
		heif_read_full_box(&c);
		p->luma_bits = cur_u8(&c);
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF item property is malformed");
		}
		break;

	case LF_HEIF_PROP_UNCC:
	{
		const dd_status status = heif_parse_uncc(ctx, &c, p);
		if (status != DD_OK)
		{
			return status;
		}
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF item property is malformed");
		}
		break;
	}

	case LF_HEIF_PROP_CMPD:
	{
		const dd_status status = heif_parse_cmpd(ctx, &c, p);
		if (status != DD_OK)
		{
			return status;
		}
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF item property is malformed");
		}
		break;
	}

	case LF_HEIF_PROP_RREF:
	{
		const dd_status status = heif_parse_rref(ctx, &c, p);
		if (status != DD_OK)
		{
			return status;
		}
		break;
	}

	case LF_HEIF_PROP_CMIN: heif_parse_cmin(&c, p); break;

	case LF_HEIF_PROP_ISCL:
	{
		const heif_full_box header = heif_read_full_box(&c);
		const uint16_t width_num = cur_u16(&c);
		const uint16_t width_den = cur_u16(&c);
		const uint16_t height_num = cur_u16(&c);
		const uint16_t height_den = cur_u16(&c);

		if (header.version != 0 || width_num == 0 || width_den == 0 || height_num == 0 || height_den == 0 || c.failed)
		{
			p->fault = HEIF_FAULT_IGNORABLE;
		}
		break;
	}

	/* Properties libheif reads only to keep: a fault in one is the box cut short. */
	case LF_HEIF_PROP_A1OP:
		cur_skip(&c, 1);
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF item property is malformed");
		}
		break;

	case LF_HEIF_PROP_A1LX:
		cur_skip(&c, (cur_u8(&c) & 1u) ? 12 : 6);
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF item property is malformed");
		}
		break;

	case LF_HEIF_PROP_TAIC:
		cur_skip(&c, 21);
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF item property is malformed");
		}
		break;

	case LF_HEIF_PROP_ITAI:
		cur_skip(&c, 13);
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF item property is malformed");
		}
		break;

	/* A pyramid group libheif cannot parse is kept as a fault, which matters only to an image that names the group as
	   its property. */
	case LF_HEIF_GROUP_PYMD:
		if (!heif_entity_group_valid(box))
		{
			p->fault = HEIF_FAULT_IGNORABLE;
		}
		break;

	default: break;
	}

	return DD_OK;
}

/* Whether libheif parses a property: a 'uuid' of one of its own, or a box type on its list. */
static bool heif_libheif_parses(const heif_property* p)
{
	size_t i;

	if (p->type == LF_HEIF_BOX_UUID)
	{
		size_t k;
		if (p->uuid == NULL)
		{
			return false;
		}
		for (k = 0; k < sizeof heif_libheif_uuids / sizeof heif_libheif_uuids[0]; ++k)
		{
			if (memcmp(p->uuid, heif_libheif_uuids[k], 16) == 0)
			{
				return true;
			}
		}
		return false;
	}

	for (i = 0; i < sizeof heif_libheif_box_types / sizeof heif_libheif_box_types[0]; ++i)
	{
		if (heif_code(heif_libheif_box_types[i]) == p->type)
		{
			return true;
		}
	}
	return false;
}

/* Checks the boxes a payload holds, each as heif_check_box checks one, after skipping the bytes before them. */
static dd_status heif_check_children(heif_ctx* ctx, const heif_child* box, size_t skip, bool has_count, size_t count,
                                     uint32_t depth)
{
	heif_children children;
	size_t i;
	dd_status status;

	status = heif_read_children(ctx, lf_view_u8_from(box->payload, skip), box->payload_offset + skip, has_count, count,
	                            &children);
	if (status != DD_OK)
	{
		return status;
	}

	for (i = 0; i < children.count; ++i)
	{
		status = heif_check_box(ctx, &children.items[i], depth + 1);
		if (status != DD_OK)
		{
			return status;
		}
	}
	return DD_OK;
}

/* A box that is not a property, read as libheif reads it: by its type alone, wherever it sits, so a box the scan has no
   use for still refuses the file when libheif could not parse it. *handled is false for a property or a box libheif
   keeps unparsed. Of the boxes only a movie holds, none is read. */
static dd_status heif_check_structure(heif_ctx* ctx, const heif_child* box, uint32_t depth, bool* handled)
{
	heif_cursor c = heif_cursor_make(box->payload);
	dd_status status;

	*handled = false;
	if (depth > LF_HEIF_MAX_BOX_NESTING)
	{
		return heif_fail(ctx, "HEIF boxes are nested too deeply");
	}

	switch (box->type)
	{
	case LF_HEIF_BOX_META:
		if (heif_read_full_box(&c).version != 0)
		{
			return heif_fail(ctx, "a HEIF meta box has an unknown version");
		}
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF meta box is cut short");
		}
		status = heif_check_children(ctx, box, 4, false, 0, depth);
		if (status != DD_OK)
		{
			return status;
		}
		break;

	case LF_HEIF_BOX_HDLR:
		if (heif_read_full_box(&c).version != 0)
		{
			return heif_fail(ctx, "a HEIF handler box has an unknown version");
		}
		cur_skip(&c, 20);
		cur_string(&c);
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF handler box is cut short");
		}
		break;

	case LF_HEIF_BOX_PITM:
	{
		const heif_full_box header = heif_read_full_box(&c);
		if (header.version > 1)
		{
			return heif_fail(ctx, "a HEIF primary item box has an unknown version");
		}
		cur_skip(&c, header.version == 0 ? 2 : 4);
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF primary item box is cut short");
		}
		break;
	}

	case LF_HEIF_BOX_ILOC:
	{
		heif_item_locations locations;
		status = heif_parse_iloc(ctx, box->payload, &locations);
		if (status != DD_OK)
		{
			return status;
		}
		break;
	}

	case LF_HEIF_BOX_IINF:
	{
		heif_item_information info;
		status = heif_parse_iinf(ctx, box, depth, &info);
		if (status != DD_OK)
		{
			return status;
		}
		break;
	}

	case LF_HEIF_BOX_INFE:
	{
		lf_heif_item_entry entry;
		status = heif_parse_infe(ctx, box->payload, &entry);
		if (status != DD_OK)
		{
			return status;
		}
		break;
	}

	case LF_HEIF_BOX_IPMA:
	{
		heif_property_lists lists;
		status = heif_parse_ipma(ctx, box->payload, &lists);
		if (status != DD_OK)
		{
			return status;
		}
		break;
	}

	case LF_HEIF_BOX_IREF:
	{
		heif_references references;
		status = heif_parse_iref(ctx, box->payload, &references);
		if (status != DD_OK)
		{
			return status;
		}
		break;
	}

	case LF_HEIF_BOX_IPRP:
	case LF_HEIF_BOX_IPCO:
	case LF_HEIF_BOX_GRPL:
	case LF_HEIF_BOX_DINF:
		status = heif_check_children(ctx, box, 0, false, 0, depth);
		if (status != DD_OK)
		{
			return status;
		}
		break;

	case LF_HEIF_BOX_DREF:
	{
		uint32_t count;

		if (heif_read_full_box(&c).version != 0)
		{
			return heif_fail(ctx, "a HEIF data reference box has an unknown version");
		}
		count = cur_u32(&c);
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF data reference box is cut short");
		}
		if (count > LF_HEIF_MAX_CHILDREN)
		{
			return heif_fail(ctx, "a HEIF data reference box holds too many boxes");
		}

		/* libheif reads on through a count of zero, and refuses the box for any box it finds. */
		if (count == 0)
		{
			heif_children rest;
			status = heif_read_children(ctx, lf_view_u8_from(box->payload, 8), box->payload_offset + 8, false, 0,
			                            &rest);
			if (status != DD_OK)
			{
				return status;
			}
			if (rest.count != 0)
			{
				return heif_fail(ctx, "a HEIF data reference box holds more boxes than it declares");
			}
		}

		if (count > 0)
		{
			status = heif_check_children(ctx, box, 8, true, count, depth);
			if (status != DD_OK)
			{
				return status;
			}
		}
		break;
	}

	case LF_HEIF_BOX_URL:
	{
		const heif_full_box header = heif_read_full_box(&c);
		if (header.version > 0)
		{
			return heif_fail(ctx, "a HEIF data location has an unknown version");
		}
		if (!(header.flags & 1u))
		{
			cur_string(&c);
		}
		if (c.failed)
		{
			return heif_fail(ctx, "a HEIF data location is cut short");
		}
		break;
	}

	case LF_HEIF_GROUP_ALTR:
	case LF_HEIF_GROUP_STER:
		if (!heif_entity_group_valid(box))
		{
			return heif_fail(ctx, "a HEIF entity group is malformed");
		}
		break;

	default: return DD_OK;
	}

	*handled = true;
	return DD_OK;
}

/* Checks one box of a file: as a structural box if it is one, otherwise by parsing it as a property. */
static dd_status heif_check_box(heif_ctx* ctx, const heif_child* box, uint32_t depth)
{
	bool handled;
	dd_status status = heif_check_structure(ctx, box, depth, &handled);

	if (status != DD_OK || handled)
	{
		return status;
	}

	{
		heif_property p;
		return heif_parse_property(ctx, box, &p);
	}
}

/* An item's first property list, by the item: as the scan's map of items to their lists keeps them. */
typedef struct heif_first_list
{
	uint32_t item;
	size_t index;
} heif_first_list;

/* What libheif reads of a HEIF file's boxes: the file type, and the meta box's items, their locations, properties and
   references. The lists keep what libheif's maps keep: an item's first entry, and an item's first property list. */
typedef struct heif_boxes
{
	uint64_t file_size;
	uint32_t major_brand;
	uint32_t minor_version;
	uint32_t* brands;
	size_t brand_count;
	size_t brand_cap;

	/* The meta box's payload, held while the scan runs. */
	dd_view_u8 meta;
	uint64_t meta_offset;
	/* The meta box itself, and the top-level boxes the scan stepped through. */
	lf_heif_box_place meta_box;
	lf_heif_box_place* top_level;
	size_t top_count;
	size_t top_cap;
	bool cut;
	bool found_moov;

	bool has_handler;
	uint32_t handler;
	bool has_primary;
	uint32_t primary;
	bool have_iinf;
	bool have_iloc;
	bool have_iprp;
	bool have_ipco;
	bool have_ipma;
	lf_heif_item_entry* items;
	size_t item_count;
	size_t item_cap;
	lf_heif_location* locations;
	size_t location_count;
	size_t location_cap;
	lf_heif_location_format locations_format;
	heif_property* properties;
	size_t property_count;
	size_t property_cap;
	heif_property_list* property_lists;
	size_t property_list_count;
	size_t property_list_cap;
	heif_first_list* first_lists;
	size_t first_list_count;
	size_t first_list_cap;
	bool has_references;
	lf_heif_reference* references;
	size_t reference_count;
	size_t reference_cap;
	bool has_idat;
	heif_idat_box idat;

	/* The meta box's children, and which of them the scan reads, for a writer. */
	lf_heif_box_place* meta_children;
	size_t meta_child_count;
	size_t meta_child_cap;
	bool has_iloc_child;
	size_t iloc_child;
	bool has_iinf_child;
	size_t iinf_child;
	bool has_iref_child;
	size_t iref_child;
	uint8_t iinf_version;
	uint64_t iinf_entries_end;
	uint8_t iref_version;
	uint32_t largest_id;
} heif_boxes;

static bool heif_has_brand(const heif_boxes* f, uint32_t brand)
{
	size_t i;

	for (i = 0; i < f->brand_count; ++i)
	{
		if (f->brands[i] == brand)
		{
			return true;
		}
	}
	return false;
}

static const lf_heif_item_entry* heif_item(const heif_boxes* f, uint32_t id)
{
	size_t i;

	for (i = 0; i < f->item_count; ++i)
	{
		if (f->items[i].id == id)
		{
			return &f->items[i];
		}
	}
	return NULL;
}

static uint32_t heif_item_type(const heif_boxes* f, uint32_t id)
{
	const lf_heif_item_entry* entry = heif_item(f, id);
	return entry != NULL ? entry->type : 0;
}

static const lf_heif_location* heif_location_of(const heif_boxes* f, uint32_t id)
{
	size_t i;

	for (i = 0; i < f->location_count; ++i)
	{
		if (f->locations[i].item == id)
		{
			return &f->locations[i];
		}
	}
	return NULL;
}

static const heif_property_list* heif_list_of(const heif_boxes* f, uint32_t id)
{
	size_t i;

	for (i = 0; i < f->first_list_count; ++i)
	{
		if (f->first_lists[i].item == id)
		{
			return &f->property_lists[f->first_lists[i].index];
		}
	}
	return NULL;
}

/* The first reference of a type from an item, as libheif's get_references takes it: its targets, or none. */
static const lf_heif_reference* heif_reference_from(const heif_boxes* f, uint32_t id, uint32_t type)
{
	size_t i;

	if (!f->has_references)
	{
		return NULL;
	}
	for (i = 0; i < f->reference_count; ++i)
	{
		if (f->references[i].from == id && f->references[i].type == type)
		{
			return &f->references[i];
		}
	}
	return NULL;
}

/* Whether the item's first association with a property marks it essential. libheif looks through every list, but finds
   the item's first, from which the property came. */
static bool heif_essential(const heif_boxes* f, uint32_t id, uint32_t index)
{
	const heif_property_list* list = heif_list_of(f, id);
	size_t i;

	if (list == NULL)
	{
		return false;
	}
	for (i = 0; i < list->association_count; ++i)
	{
		if (list->associations[i].index == index + 1)
		{
			return list->associations[i].essential;
		}
	}
	return false;
}

/* Adds an item entry, keeping the list sorted by id. An id the list holds already keeps its first entry, as libheif's
   map does. */
static dd_status heif_add_item(heif_ctx* ctx, heif_boxes* f, const lf_heif_item_entry* entry)
{
	size_t i;
	size_t at;
	lf_heif_item_entry* slot;

	for (i = 0; i < f->item_count; ++i)
	{
		if (f->items[i].id == entry->id)
		{
			return DD_OK;
		}
	}

	slot = (lf_heif_item_entry*)heif_push(ctx, (void**)&f->items, &f->item_count, &f->item_cap, sizeof *slot,
	                                      _Alignof(lf_heif_item_entry));
	if (slot == NULL)
	{
		return DD_LIMIT;
	}

	at = f->item_count - 1;
	while (at > 0 && f->items[at - 1].id > entry->id)
	{
		f->items[at] = f->items[at - 1];
		--at;
	}
	f->items[at] = *entry;
	return DD_OK;
}

/* Reads the file type box: its brands, from the box at the start of the file. */
static dd_status heif_parse_ftyp(heif_ctx* ctx, heif_boxes* f, uint64_t size, size_t header)
{
	dd_view_u8 box;
	uint64_t brands;
	uint64_t i;

	if (size < 8 || size - 8 < header)
	{
		return heif_fail(ctx, "the HEIF file type box is too small");
	}

	box = lf_file_copy(ctx->f, 0, (size_t)size, ctx->arena);
	if (!lf_file_ok(ctx->f))
	{
		return ctx->f->failed;
	}

	f->major_brand = lf_load_be32(box.p + header);
	f->minor_version = lf_load_be32(box.p + header + 4);

	brands = (size - header - 8) / 4;
	if (brands > LF_HEIF_MAX_BRANDS)
	{
		return heif_fail(ctx, "the HEIF file type box lists too many brands");
	}

	for (i = 0; i < brands; ++i)
	{
		uint32_t* slot = (uint32_t*)heif_push(ctx, (void**)&f->brands, &f->brand_count, &f->brand_cap, sizeof *slot,
		                                      _Alignof(uint32_t));
		if (slot == NULL)
		{
			return DD_LIMIT;
		}
		*slot = lf_load_be32(box.p + header + 8 + 4 * i);
	}
	return DD_OK;
}

/* Parses the item property container, 'iprp', and the lists it holds. */
static dd_status heif_parse_iprp(heif_ctx* ctx, heif_boxes* f, const heif_child* iprp)
{
	heif_property_lists lists = {NULL, 0, 0};
	bool first_ipco = true;
	heif_children children;
	size_t i;
	dd_status status;

	status = heif_read_children(ctx, iprp->payload, iprp->payload_offset, false, 0, &children);
	if (status != DD_OK)
	{
		return status;
	}

	for (i = 0; i < children.count; ++i)
	{
		const heif_child* child = &children.items[i];

		if (child->type == LF_HEIF_BOX_IPCO)
		{
			heif_property* properties = NULL;
			size_t property_count = 0;
			size_t property_cap = 0;
			heif_children boxes;
			size_t k;

			status = heif_read_children(ctx, child->payload, child->payload_offset, false, 0, &boxes);
			if (status != DD_OK)
			{
				return status;
			}

			for (k = 0; k < boxes.count; ++k)
			{
				const heif_child* box = &boxes.items[k];
				bool handled;
				heif_property* slot;

				status = heif_check_structure(ctx, box, 3, &handled);
				if (status != DD_OK)
				{
					return status;
				}

				slot = (heif_property*)lf_draft_push(ctx->arena, (void**)&properties, &property_count, &property_cap,
				                                     sizeof *slot, _Alignof(heif_property));
				if (slot == NULL)
				{
					return DD_LIMIT;
				}
				status = heif_parse_property(ctx, box, slot);
				if (status != DD_OK)
				{
					return status;
				}
			}

			if (first_ipco)
			{
				f->properties = properties;
				f->property_count = property_count;
				f->property_cap = property_cap;
			}
			first_ipco = false;
			f->have_ipco = true;
		}
		else if (child->type == LF_HEIF_BOX_IPMA)
		{
			status = heif_parse_ipma(ctx, child->payload, &lists);
			if (status != DD_OK)
			{
				return status;
			}
			f->have_ipma = true;
		}
		else
		{
			status = heif_check_box(ctx, child, 2);
			if (status != DD_OK)
			{
				return status;
			}
		}
	}

	f->property_lists = lists.items;
	f->property_list_count = lists.count;
	f->property_list_cap = lists.cap;
	for (i = 0; i < f->property_list_count; ++i)
	{
		size_t k;
		bool present = false;

		for (k = 0; k < f->first_list_count; ++k)
		{
			if (f->first_lists[k].item == f->property_lists[i].item)
			{
				present = true;
			}
		}
		if (!present)
		{
			heif_first_list* slot = (heif_first_list*)heif_push(ctx, (void**)&f->first_lists, &f->first_list_count,
			                                                    &f->first_list_cap, sizeof *slot,
			                                                    _Alignof(heif_first_list));
			if (slot == NULL)
			{
				return DD_LIMIT;
			}
			slot->item = f->property_lists[i].item;
			slot->index = i;
		}
	}
	return DD_OK;
}

/* Parses the meta box's children, in order, as libheif does: the first of each kind that matters, and the boxes the
   scan checks. */
static dd_status heif_parse_meta(heif_ctx* ctx, heif_boxes* f)
{
	heif_cursor c = heif_cursor_make(f->meta);
	heif_children children;
	size_t i;
	bool first_iloc = true;
	bool first_iinf = true;
	bool first_iprp = true;
	dd_status status;

	if (heif_read_full_box(&c).version != 0)
	{
		return heif_fail(ctx, "the HEIF meta box has an unknown version");
	}

	status = heif_read_children(ctx, cur_rest(&c), f->meta_offset + 4, false, 0, &children);
	if (status != DD_OK)
	{
		return status;
	}

	for (i = 0; i < children.count; ++i)
	{
		const heif_child* child = &children.items[i];
		lf_heif_box_place place;

		switch (child->type)
		{
		case LF_HEIF_BOX_HDLR:
		{
			heif_cursor h = heif_cursor_make(child->payload);
			uint32_t handler;

			if (heif_read_full_box(&h).version != 0)
			{
				return heif_fail(ctx, "the HEIF handler box has an unknown version");
			}
			cur_u32(&h);
			handler = cur_u32(&h);
			cur_read(&h, 12);
			cur_string(&h);
			if (h.failed)
			{
				return heif_fail(ctx, "the HEIF handler box is cut short");
			}
			if (!f->has_handler)
			{
				f->has_handler = true;
				f->handler = handler;
			}
			break;
		}

		case LF_HEIF_BOX_PITM:
		{
			heif_cursor p = heif_cursor_make(child->payload);
			const heif_full_box box = heif_read_full_box(&p);
			uint32_t id;

			if (box.version > 1)
			{
				return heif_fail(ctx, "the HEIF primary item box has an unknown version");
			}
			id = box.version == 0 ? cur_u16(&p) : cur_u32(&p);
			if (p.failed)
			{
				return heif_fail(ctx, "the HEIF primary item box is cut short");
			}
			if (!f->has_primary)
			{
				f->has_primary = true;
				f->primary = id;
			}
			if (id > f->largest_id)
			{
				f->largest_id = id;
			}
			break;
		}

		case LF_HEIF_BOX_ILOC:
		{
			heif_item_locations parsed;
			size_t k;

			status = heif_parse_iloc(ctx, child->payload, &parsed);
			if (status != DD_OK)
			{
				return status;
			}
			for (k = 0; k < parsed.location_count; ++k)
			{
				if (parsed.locations[k].item > f->largest_id)
				{
					f->largest_id = parsed.locations[k].item;
				}
			}

			if (first_iloc)
			{
				f->locations = parsed.locations;
				f->location_count = parsed.location_count;
				f->location_cap = parsed.location_cap;
				f->locations_format = parsed.format;
				f->has_iloc_child = true;
				f->iloc_child = f->meta_child_count;
			}

			first_iloc = false;
			f->have_iloc = true;
			break;
		}

		case LF_HEIF_BOX_IINF:
		{
			heif_item_information parsed;
			size_t k;

			status = heif_parse_iinf(ctx, child, 1, &parsed);
			if (status != DD_OK)
			{
				return status;
			}
			for (k = 0; k < parsed.entry_count; ++k)
			{
				if (parsed.entries[k].id > f->largest_id)
				{
					f->largest_id = parsed.entries[k].id;
				}
			}

			if (first_iinf)
			{
				/* A second entry for an item is ignored, as libheif's map keeps the first. */
				for (k = 0; k < parsed.entry_count; ++k)
				{
					status = heif_add_item(ctx, f, &parsed.entries[k]);
					if (status != DD_OK)
					{
						return status;
					}
				}
				f->has_iinf_child = true;
				f->iinf_child = f->meta_child_count;
				f->iinf_version = parsed.version;
				f->iinf_entries_end = parsed.entries_end;
			}

			first_iinf = false;
			f->have_iinf = true;
			break;
		}

		case LF_HEIF_BOX_IPRP:
			if (first_iprp)
			{
				status = heif_parse_iprp(ctx, f, child);
			}
			else
			{
				status = heif_check_box(ctx, child, 1);
			}
			if (status != DD_OK)
			{
				return status;
			}
			first_iprp = false;
			f->have_iprp = true;
			break;

		case LF_HEIF_BOX_IREF:
		{
			heif_references parsed;
			size_t k;
			size_t j;

			status = heif_parse_iref(ctx, child->payload, &parsed);
			if (status != DD_OK)
			{
				return status;
			}

			for (k = 0; k < parsed.count; ++k)
			{
				if (parsed.items[k].from > f->largest_id)
				{
					f->largest_id = parsed.items[k].from;
				}
				for (j = 0; j < parsed.items[k].to_count; ++j)
				{
					if (parsed.items[k].to[j] > f->largest_id)
					{
						f->largest_id = parsed.items[k].to[j];
					}
				}
			}

			if (!f->has_references)
			{
				f->has_references = true;
				f->references = parsed.items;
				f->reference_count = parsed.count;
				f->reference_cap = parsed.cap;
				f->has_iref_child = true;
				f->iref_child = f->meta_child_count;
				f->iref_version = parsed.version;
			}
			break;
		}

		case LF_HEIF_BOX_IDAT:
			if (!f->has_idat)
			{
				f->has_idat = true;
				f->idat.data_offset = child->payload_offset;
				f->idat.declared = child->declared;
			}
			break;

		case LF_HEIF_BOX_GRPL:
		{
			heif_children groups;
			size_t k;

			status = heif_check_box(ctx, child, 1);
			if (status != DD_OK)
			{
				return status;
			}

			/* An entity group's id is drawn from the items' ids, so a new item must not take one. */
			status = heif_read_children(ctx, child->payload, child->payload_offset, false, 0, &groups);
			if (status != DD_OK)
			{
				return status;
			}
			for (k = 0; k < groups.count; ++k)
			{
				heif_cursor g = heif_cursor_make(groups.items[k].payload);
				uint32_t id;

				heif_read_full_box(&g);
				id = cur_u32(&g);
				if (!g.failed && id > f->largest_id)
				{
					f->largest_id = id;
				}
			}
			break;
		}

		default:
			status = heif_check_box(ctx, child, 1);
			if (status != DD_OK)
			{
				return status;
			}
			break;
		}

		place.type = child->type;
		place.offset = child->offset;
		place.size = child->size;
		place.header = (uint32_t)(child->payload_offset - child->offset);
		place.declared = child->declared;
		{
			lf_heif_box_place* slot = (lf_heif_box_place*)heif_push(ctx, (void**)&f->meta_children,
			                                                        &f->meta_child_count, &f->meta_child_cap,
			                                                        sizeof *slot, _Alignof(lf_heif_box_place));
			if (slot == NULL)
			{
				return DD_LIMIT;
			}
			*slot = place;
		}
	}
	return DD_OK;
}

typedef struct heif_span_range
{
	uint64_t start;
	uint64_t end;
} heif_span_range;

static dd_status heif_push_top_level(heif_ctx* ctx, heif_boxes* f, const lf_heif_box_place* place)
{
	lf_heif_box_place* slot = (lf_heif_box_place*)heif_push(ctx, (void**)&f->top_level, &f->top_count, &f->top_cap,
	                                                        sizeof *slot, _Alignof(lf_heif_box_place));
	if (slot == NULL)
	{
		return DD_LIMIT;
	}
	*slot = *place;
	return DD_OK;
}

/* The file's boxes, read as libheif's file layout and parser read them: the file type box from the first kilobyte, then
   every top-level box header, with the last meta box the one taken. */
static dd_status heif_read_boxes(heif_ctx* ctx, heif_boxes* f)
{
	lf_file* file = ctx->f;
	lf_box_header ftyp;
	uint64_t ftyp_size;
	size_t ftyp_header;
	bool found_meta = false;
	bool found_moov = false;
	heif_span_range* metas = NULL;
	size_t meta_count = 0;
	size_t meta_cap = 0;
	lf_heif_box_place last_meta_box;
	uint64_t next;
	size_t boxes;
	uint64_t meta_bytes = 0;
	bool sequence;
	bool supported;
	size_t i;
	dd_status status;

	memset(f, 0, sizeof *f);
	memset(&last_meta_box, 0, sizeof last_meta_box);
	f->file_size = file->size;

	if (f->file_size < LF_HEIF_TOP_BOX_WINDOW)
	{
		return heif_fail(ctx, "the HEIF file is too small");
	}

	lf_read_box_header(file, 0, f->file_size, &ftyp);
	if (!lf_file_ok(file))
	{
		return file->failed;
	}
	if (ftyp.type != LF_HEIF_BOX_FTYP)
	{
		return heif_fail(ctx, "the HEIF file does not start with a file type box");
	}

	ftyp_size = ftyp.size;
	ftyp_header = ftyp.header;

	if (ftyp_size == 0)
	{
		return heif_fail(ctx, "the HEIF file type box is the only box");
	}
	if (ftyp_size > (f->file_size < LF_HEIF_FTYP_WINDOW ? f->file_size : LF_HEIF_FTYP_WINDOW))
	{
		return heif_fail(ctx, "the HEIF file type box is too large");
	}
	if (ftyp_size < ftyp_header)
	{
		return heif_fail(ctx, "the HEIF file type box is smaller than its header");
	}

	status = heif_parse_ftyp(ctx, f, ftyp_size, ftyp_header);
	if (status != DD_OK)
	{
		return status;
	}

	{
		lf_heif_box_place ftyp_place;
		ftyp_place.type = LF_HEIF_BOX_FTYP;
		ftyp_place.offset = 0;
		ftyp_place.size = ftyp_size;
		ftyp_place.header = (uint32_t)ftyp_header;
		ftyp_place.declared = ftyp_size;
		status = heif_push_top_level(ctx, f, &ftyp_place);
		if (status != DD_OK)
		{
			return status;
		}
	}

	next = ftyp_size;

	for (boxes = 0;; ++boxes)
	{
		lf_box_header h;
		uint64_t size;
		uint32_t type;
		uint64_t header;
		uint64_t left;
		lf_heif_box_place place;

		if (boxes == LF_HEIF_MAX_TOP_LEVEL_BOXES)
		{
			return heif_fail(ctx, "the HEIF file has too many boxes");
		}

		if (f->file_size - next < LF_HEIF_TOP_BOX_WINDOW)
		{
			if (!found_meta && !found_moov)
			{
				return heif_fail(ctx, "the HEIF file has no meta box");
			}
			break;
		}

		/* The window holds a whole header, in either form. */
		{
			const dd_view_u8 window = lf_file_view(file, next, (size_t)LF_HEIF_TOP_BOX_WINDOW);
			if (!lf_file_ok(file))
			{
				return file->failed;
			}
			lf_read_box_header_bytes(window, &h);
		}
		size = h.size;
		type = h.type;
		header = h.header;
		if (lf_box_large(&h) && size > LF_HEIF_MAX_LARGE_BOX)
		{
			return heif_fail(ctx, "a HEIF top-level box is too large");
		}

		left = f->file_size - next;
		if (size > left)
		{
			f->cut = true;
		}
		place.type = type;
		place.offset = next;
		place.size = size == 0 ? left : (size < left ? size : left);
		place.header = (uint32_t)header;
		place.declared = size;
		status = heif_push_top_level(ctx, f, &place);
		if (status != DD_OK)
		{
			return status;
		}

		if (type == LF_HEIF_BOX_META || type == LF_HEIF_BOX_MOOV || type == LF_HEIF_BOX_MINI)
		{
			const uint64_t end = size == 0 ? f->file_size : next + size;
			if (size != 0 && size > f->file_size - next)
			{
				return heif_fail(ctx, "a HEIF top-level box runs past the end of the file");
			}
			if (end - next < header)
			{
				return heif_fail(ctx, "a HEIF top-level box is smaller than its header");
			}

			if (type == LF_HEIF_BOX_MINI)
			{
				return heif_fail(ctx, "a low-overhead HEIF file is not read");
			}

			if (type == LF_HEIF_BOX_META)
			{
				heif_span_range* slot = (heif_span_range*)heif_push(ctx, (void**)&metas, &meta_count, &meta_cap,
				                                                    sizeof *slot, _Alignof(heif_span_range));
				if (slot == NULL)
				{
					return DD_LIMIT;
				}
				slot->start = next + header;
				slot->end = end;
				last_meta_box = f->top_level[f->top_count - 1];
				found_meta = true;
			}
			else
			{
				found_moov = true;
			}
		}

		if (size == 0)
		{
			if (!found_meta && !found_moov)
			{
				return heif_fail(ctx, "the HEIF file has no meta box");
			}
			break;
		}

		/* A box smaller than its header steps on into its own bytes, as libheif steps; the walk is bounded by its
		   count. */
		if (size > f->file_size - next)
		{
			break;
		}
		next += size;
	}

	sequence = heif_has_brand(f, heif_code("msf1")) || heif_has_brand(f, heif_code("isom")) ||
	           heif_has_brand(f, heif_code("mp41")) || heif_has_brand(f, heif_code("mp42"));

	supported = heif_has_brand(f, heif_code("heic")) || heif_has_brand(f, heif_code("heix")) ||
	            heif_has_brand(f, heif_code("mif1")) || heif_has_brand(f, heif_code("avif")) ||
	            heif_has_brand(f, heif_code("1pic")) || f->major_brand == heif_code("mif3") ||
	            heif_has_brand(f, heif_code("jpeg")) || sequence;

	if (!supported)
	{
		return heif_fail(ctx, "the HEIF file names no brand libheif reads");
	}
	if (!found_meta && !sequence)
	{
		return heif_fail(ctx, "the HEIF file has no meta box");
	}
	if (!found_moov && sequence)
	{
		return heif_fail(ctx, "the HEIF sequence has no movie box");
	}
	if (!found_meta)
	{
		return heif_fail(ctx, "the HEIF file holds no still image");
	}

	/* libheif parses every meta box as it comes to it and keeps the last, so an earlier one is read only to be
	   checked. */
	for (i = 0; i < meta_count; ++i)
	{
		if (metas[i].end - metas[i].start > LF_HEIF_MAX_META_BOX - meta_bytes)
		{
			return heif_fail(ctx, "the HEIF meta box is too large to read");
		}
		meta_bytes += metas[i].end - metas[i].start;
	}

	for (i = 0; i + 1 < meta_count; ++i)
	{
		heif_child child;
		bool handled;

		memset(&child, 0, sizeof child);
		child.type = LF_HEIF_BOX_META;
		child.declared = metas[i].end - metas[i].start;
		child.payload = lf_file_copy(file, metas[i].start, (size_t)(metas[i].end - metas[i].start), ctx->arena);
		if (!lf_file_ok(file))
		{
			return file->failed;
		}
		child.payload_offset = metas[i].start;
		status = heif_check_structure(ctx, &child, 0, &handled);
		if (status != DD_OK)
		{
			return status;
		}
	}

	f->meta_offset = metas[meta_count - 1].start;
	f->meta_box = last_meta_box;
	f->found_moov = found_moov;
	f->meta = lf_file_copy(file, metas[meta_count - 1].start,
	                       (size_t)(metas[meta_count - 1].end - metas[meta_count - 1].start), ctx->arena);
	if (!lf_file_ok(file))
	{
		return file->failed;
	}

	status = heif_parse_meta(ctx, f);
	if (status != DD_OK)
	{
		return status;
	}

	if (!f->have_iinf)
	{
		return heif_fail(ctx, "the HEIF file has no item information");
	}

	if (f->has_handler && f->handler == heif_code("pict"))
	{
		if (!f->has_primary)
		{
			return heif_fail(ctx, "the HEIF file names no primary item");
		}
		if (!f->have_iprp)
		{
			return heif_fail(ctx, "the HEIF file has no item properties");
		}
		if (!f->have_ipco)
		{
			return heif_fail(ctx, "the HEIF file has no property container");
		}
		if (!f->have_ipma)
		{
			return heif_fail(ctx, "the HEIF file has no property associations");
		}
	}

	if (!f->have_iloc)
	{
		return heif_fail(ctx, "the HEIF file has no item locations");
	}
	if (!(f->has_handler && f->handler == heif_code("pict")))
	{
		return heif_fail(ctx, "the HEIF file holds no images");
	}

	return DD_OK;
}

typedef enum heif_data_status
{
	HEIF_DATA_OK,
	/* libheif cannot read it, which costs the item rather than the file. */
	HEIF_DATA_UNSUPPORTED,
	HEIF_DATA_FAULT,
} heif_data_status;

/* What libheif's read of an item's data through 'iloc' would do, and the size it would read. Nothing is read here. */
static heif_data_status heif_check_item_data(const heif_boxes* f, uint32_t id, uint64_t* size)
{
	const lf_heif_location* loc;
	size_t i;

	*size = 0;
	loc = heif_location_of(f, id);
	if (loc == NULL)
	{
		return HEIF_DATA_FAULT;
	}

	for (i = 0; i < loc->extent_count; ++i)
	{
		const lf_heif_extent* e = &loc->extents[i];

		/* An extent of length zero would mean "to the end of the data"; libheif reads nothing. */
		if (e->length == 0)
		{
			continue;
		}

		if (loc->method == 0)
		{
			if (e->offset > LF_HEIF_MAX_FILE_POSITION || loc->base > LF_HEIF_MAX_FILE_POSITION ||
			    e->length > LF_HEIF_MAX_FILE_POSITION)
			{
				return HEIF_DATA_FAULT;
			}

			if (e->offset + loc->base + e->length > f->file_size)
			{
				return HEIF_DATA_FAULT;
			}
		}
		else if (loc->method == 1)
		{
			uint64_t start;
			uint64_t box_size;

			if (!f->has_idat)
			{
				return HEIF_DATA_FAULT;
			}

			/* libheif bounds a read from 'idat' by the box's size field, its header included. */
			start = e->offset + loc->base;
			box_size = f->idat.declared;

			if (start < e->offset || e->length > box_size || start > box_size - e->length)
			{
				return HEIF_DATA_FAULT;
			}
			if (f->idat.data_offset + start + e->length > f->file_size)
			{
				return HEIF_DATA_FAULT;
			}
		}
		else
		{
			return HEIF_DATA_UNSUPPORTED;
		}

		*size += e->length;
	}

	return HEIF_DATA_OK;
}

/* Bytes of the file at a place: where the meta box holds them, a view of the held copy, and otherwise a copy read from
   the file. */
static dd_view_u8 heif_read_bytes(heif_ctx* ctx, const heif_boxes* f, uint64_t at, size_t count)
{
	if (at >= f->meta_offset && at - f->meta_offset <= f->meta.len &&
	    count <= f->meta.len - (size_t)(at - f->meta_offset))
	{
		return lf_view_u8_sub(f->meta, (size_t)(at - f->meta_offset), count);
	}

	return lf_file_copy(ctx->f, at, count, ctx->arena);
}

/* A growing run of bytes in the arena, which the item reads are gathered into. */
typedef struct heif_buffer
{
	uint8_t* p;
	size_t len;
	size_t cap;
} heif_buffer;

static dd_status heif_buffer_append(heif_ctx* ctx, heif_buffer* b, dd_view_u8 bytes)
{
	const size_t need = b->len + bytes.len;

	if (need > b->cap)
	{
		const size_t cap = b->cap * 2 > need ? b->cap * 2 : need;
		uint8_t* grown = (uint8_t*)dd_arena_grow(ctx->arena, b->p, b->cap, cap, 1);

		if (grown == NULL)
		{
			return DD_LIMIT;
		}
		b->p = grown;
		b->cap = cap;
	}
	if (bytes.len != 0)
	{
		memcpy(b->p + b->len, bytes.p, bytes.len);
	}
	b->len = need;
	return DD_OK;
}

/* Where an item's data lies in the file: the first of its extents that holds any, and how many hold any. Zero where its
   data is not read from the file or its 'idat' box. */
static uint32_t heif_item_runs(const heif_boxes* f, uint32_t id, uint64_t* offset, uint64_t* length)
{
	const lf_heif_location* loc = heif_location_of(f, id);
	uint32_t runs = 0;
	size_t i;

	if (loc == NULL || loc->method > 1)
	{
		return 0;
	}
	for (i = 0; i < loc->extent_count; ++i)
	{
		const lf_heif_extent* e = &loc->extents[i];
		if (e->length == 0)
		{
			continue;
		}
		if (runs == 0)
		{
			*offset = loc->method == 0 ? loc->base + e->offset : f->idat.data_offset + loc->base + e->offset;
			*length = e->length;
		}
		++runs;
	}
	return runs;
}

/* A metadata item's part: stored where its data is one run in the file, part beginning skip bytes into it; else
   pieces. */
static void heif_locate_item(lf_scan_draft* out, lf_part part, const heif_boxes* f, uint32_t id, dd_view_u8 data,
                             dd_view_u8 bytes)
{
	uint64_t offset = 0;
	uint64_t length = 0;
	const uint32_t runs = heif_item_runs(f, id, &offset, &length);
	const uint64_t skip = bytes.p != NULL && data.p != NULL ? (uint64_t)((uintptr_t)bytes.p - (uintptr_t)data.p) : 0;

	if (runs == 1 && skip <= length && bytes.len <= length - skip)
	{
		lf_scan_locate_stored(out, part, offset + skip, bytes.len);
	}
	else if (runs > 1)
	{
		lf_scan_locate(out, part, offset, length, LF_PART_PIECES, runs);
	}
}

/* Up to limit bytes from the start of an item's data, which heif_check_item_data has passed. */
static dd_status heif_read_item_data(heif_ctx* ctx, const heif_boxes* f, uint32_t id, uint64_t limit, dd_view_u8* out)
{
	heif_buffer buf = {NULL, 0, 0};
	const lf_heif_location* loc = heif_location_of(f, id);
	size_t i;

	*out = lf_view_u8_make(NULL, 0);
	if (loc == NULL)
	{
		return DD_OK;
	}

	for (i = 0; i < loc->extent_count; ++i)
	{
		const lf_heif_extent* e = &loc->extents[i];
		size_t n;
		uint64_t at;
		dd_view_u8 bytes;
		dd_status status;

		if (e->length == 0)
		{
			continue;
		}
		if (buf.len >= limit)
		{
			break;
		}

		n = (size_t)(e->length < limit - buf.len ? e->length : limit - buf.len);
		at = loc->method == 0 ? loc->base + e->offset : f->idat.data_offset + loc->base + e->offset;
		bytes = heif_read_bytes(ctx, f, at, n);
		if (!lf_file_ok(ctx->f))
		{
			return ctx->f->failed;
		}
		status = heif_buffer_append(ctx, &buf, bytes);
		if (status != DD_OK)
		{
			return status;
		}
	}

	*out = lf_view_u8_make(buf.p, buf.len);
	return DD_OK;
}

/* The bytes that come after the first `skip` of an item's data, up to `count` of them. */
static dd_status heif_read_item_range(heif_ctx* ctx, const heif_boxes* f, uint32_t id, uint64_t skip, uint64_t count,
                                      dd_view_u8* out)
{
	heif_buffer buf = {NULL, 0, 0};
	const lf_heif_location* loc = heif_location_of(f, id);
	size_t i;

	*out = lf_view_u8_make(NULL, 0);
	if (loc == NULL)
	{
		return DD_OK;
	}

	for (i = 0; i < loc->extent_count; ++i)
	{
		const lf_heif_extent* e = &loc->extents[i];
		size_t n;
		uint64_t at;
		dd_view_u8 bytes;
		dd_status status;

		if (e->length == 0)
		{
			continue;
		}

		if (skip >= e->length)
		{
			skip -= e->length;
			continue;
		}

		n = (size_t)(e->length - skip < count - buf.len ? e->length - skip : count - buf.len);
		at = (loc->method == 0 ? loc->base + e->offset : f->idat.data_offset + loc->base + e->offset) + skip;
		bytes = heif_read_bytes(ctx, f, at, n);
		if (!lf_file_ok(ctx->f))
		{
			return ctx->f->failed;
		}
		status = heif_buffer_append(ctx, &buf, bytes);
		if (status != DD_OK)
		{
			return status;
		}
		skip = 0;

		if (buf.len >= count)
		{
			break;
		}
	}

	*out = lf_view_u8_make(buf.p, buf.len);
	return DD_OK;
}

typedef enum heif_codec
{
	HEIF_CODEC_HEVC,
	HEIF_CODEC_AV1,
	HEIF_CODEC_AVC,
	HEIF_CODEC_VVC,
	HEIF_CODEC_JPEG,
	HEIF_CODEC_J2K,
	HEIF_CODEC_UNCI,
	HEIF_CODEC_MASK,
	HEIF_CODEC_GRID,
	HEIF_CODEC_OVERLAY,
	HEIF_CODEC_IDEN,
	HEIF_CODEC_UNSUPPORTED,
} heif_codec;

/* The image items libheif makes of item types. Any other item is not an image. */
static bool heif_image_codec(const lf_heif_item_entry* entry, heif_codec* out)
{
	switch (entry->type)
	{
	case LF_HEIF_ITEM_JPEG: *out = HEIF_CODEC_JPEG; return true;
	case LF_HEIF_ITEM_HVC1: *out = HEIF_CODEC_HEVC; return true;
	case LF_HEIF_ITEM_AV01: *out = HEIF_CODEC_AV1; return true;
	case LF_HEIF_ITEM_VVC1: *out = HEIF_CODEC_VVC; return true;
	case LF_HEIF_ITEM_AVC1: *out = HEIF_CODEC_AVC; return true;
	case LF_HEIF_ITEM_UNCI: *out = HEIF_CODEC_UNCI; return true;
	case LF_HEIF_ITEM_J2K1: *out = HEIF_CODEC_J2K; return true;
	case LF_HEIF_ITEM_LHV1: *out = HEIF_CODEC_UNSUPPORTED; return true;
	case LF_HEIF_ITEM_MSKI: *out = HEIF_CODEC_MASK; return true;
	case LF_HEIF_ITEM_GRID: *out = HEIF_CODEC_GRID; return true;
	case LF_HEIF_ITEM_IOVL: *out = HEIF_CODEC_OVERLAY; return true;
	case LF_HEIF_ITEM_IDEN: *out = HEIF_CODEC_IDEN; return true;
	case LF_HEIF_ITEM_MIME:
		if (dd_string_eq(entry->content_type, (dd_string)DD_STR("image/jpeg")))
		{
			*out = HEIF_CODEC_JPEG;
			return true;
		}
		break;
	default: break;
	}

	return false;
}

/* libheif's image_type_for_metadata: the item types it leaves out of its metadata. It differs from the image items
   above: 'tili' is not an image to it, and 'lhv1' is one that is also listed as metadata. */
static bool heif_image_type_for_metadata(const lf_heif_item_entry* entry)
{
	switch (entry->type)
	{
	case LF_HEIF_ITEM_HVC1:
	case LF_HEIF_ITEM_AV01:
	case LF_HEIF_ITEM_GRID:
	case LF_HEIF_ITEM_TILI:
	case LF_HEIF_ITEM_IDEN:
	case LF_HEIF_ITEM_IOVL:
	case LF_HEIF_ITEM_AVC1:
	case LF_HEIF_ITEM_UNCI:
	case LF_HEIF_ITEM_VVC1:
	case LF_HEIF_ITEM_JPEG:
	case LF_HEIF_ITEM_J2K1:
	case LF_HEIF_ITEM_MSKI: return true;
	case LF_HEIF_ITEM_MIME: return dd_string_eq(entry->content_type, (dd_string)DD_STR("image/jpeg"));
	default: return false;
	}
}

/* An image libheif makes of an item: its codec, its properties, and how it attaches to other items. */
typedef struct heif_image
{
	uint32_t id;
	heif_codec kind;
	/* libheif's ImageItem_Error: an image it lists but cannot decode. */
	bool error;
	/* Indices into ipco's children, in the order the item's association list names them. */
	uint32_t* properties;
	size_t property_count;
	size_t property_cap;
	/* The size after the item's transforms: ispe, then clap and irot in property order. */
	uint32_t width;
	uint32_t height;
	bool thumbnail;
	uint32_t* thumbnails;
	size_t thumbnail_count;
	size_t thumbnail_cap;
	uint32_t* aux_images;
	size_t aux_count;
	size_t aux_cap;
	bool has_alpha;
	uint32_t alpha;
	bool has_depth;
	uint32_t depth;
	bool premultiplied;
	heif_nclx nclx;
	const heif_property* icc;
	uint32_t* metadata;
	size_t metadata_count;
	size_t metadata_cap;
	uint32_t grid_rows;
	uint32_t grid_columns;
} heif_image;

typedef struct heif_grid
{
	uint32_t rows;
	uint32_t columns;
} heif_grid;

/* The scan's model: the boxes as read, the images they make by id, the top-level items, and the primary. */
typedef struct heif_model
{
	heif_boxes boxes;
	/* The images, sorted by id, as libheif's map of them is. */
	heif_image* images;
	size_t image_count;
	size_t image_cap;
	uint32_t* top_level;
	size_t top_count;
	size_t top_cap;
	uint32_t primary;
} heif_model;

static const heif_property* heif_prop(const heif_model* m, uint32_t index)
{
	return &m->boxes.properties[index];
}

/* An image's first property of a type, as libheif's get_property finds it. */
static const heif_property* heif_first(const heif_model* m, const heif_image* img, uint32_t type)
{
	size_t i;

	for (i = 0; i < img->property_count; ++i)
	{
		const heif_property* p = heif_prop(m, img->properties[i]);
		if (p->type == type && p->fault == HEIF_FAULT_NONE)
		{
			return p;
		}
	}
	return NULL;
}

static heif_image* heif_find_image(heif_model* m, uint32_t id)
{
	size_t i;

	for (i = 0; i < m->image_count; ++i)
	{
		if (m->images[i].id == id)
		{
			return &m->images[i];
		}
	}
	return NULL;
}

/* Adds an image, keeping the images sorted by id. An id already held keeps its image, as the map does. */
static dd_status heif_add_image(heif_ctx* ctx, heif_model* m, const heif_image* image, heif_image** out)
{
	size_t at = 0;
	heif_image* slot;

	while (at < m->image_count && m->images[at].id < image->id)
	{
		++at;
	}
	if (at < m->image_count && m->images[at].id == image->id)
	{
		*out = &m->images[at];
		return DD_OK;
	}

	slot = (heif_image*)heif_push(ctx, (void**)&m->images, &m->image_count, &m->image_cap, sizeof *slot,
	                              _Alignof(heif_image));
	if (slot == NULL)
	{
		return DD_LIMIT;
	}

	{
		size_t i;
		for (i = m->image_count - 1; i > at; --i)
		{
			m->images[i] = m->images[i - 1];
		}
	}
	m->images[at] = *image;
	*out = &m->images[at];
	return DD_OK;
}

static const heif_image* heif_find_image_const(const heif_model* m, uint32_t id)
{
	size_t i;

	for (i = 0; i < m->image_count; ++i)
	{
		if (m->images[i].id == id)
		{
			return &m->images[i];
		}
	}
	return NULL;
}

/* Whether a text equals another, ignoring the case of ASCII letters. */
static bool heif_equal_ignoring_case(dd_string a, const char* b)
{
	const size_t n = strlen(b);
	size_t i;

	if (a.len != n)
	{
		return false;
	}
	for (i = 0; i < n; ++i)
	{
		uint8_t x = a.p[i];
		uint8_t y = (uint8_t)b[i];
		if (x >= 'A' && x <= 'Z')
		{
			x = (uint8_t)(x - 'A' + 'a');
		}
		if (y >= 'A' && y <= 'Z')
		{
			y = (uint8_t)(y - 'A' + 'a');
		}
		if (x != y)
		{
			return false;
		}
	}
	return true;
}

static bool heif_has_image(const heif_model* m, uint32_t id)
{
	size_t i;

	for (i = 0; i < m->image_count; ++i)
	{
		if (m->images[i].id == id)
		{
			return true;
		}
	}
	return false;
}

static void heif_remove_top_level(heif_model* m, uint32_t id)
{
	size_t i;
	size_t kept = 0;

	for (i = 0; i < m->top_count; ++i)
	{
		if (m->top_level[i] != id)
		{
			m->top_level[kept++] = m->top_level[i];
		}
	}
	m->top_count = kept;
}

/* libheif's ImageGrid::parse, from the item's data. False when the item is not a grid it reads. */
static dd_status heif_parse_grid(heif_ctx* ctx, const heif_boxes* f, uint32_t id, bool* ok, heif_grid* spec)
{
	uint64_t size = 0;
	dd_view_u8 data;
	dd_status status;

	*ok = false;
	if (heif_check_item_data(f, id, &size) != HEIF_DATA_OK)
	{
		return DD_OK;
	}

	status = heif_read_item_data(ctx, f, id, 12, &data);
	if (status != DD_OK)
	{
		return status;
	}
	if (size < 8 || data.len < 4 || data.p[0] != 0)
	{
		return DD_OK;
	}
	if ((data.p[1] & 1u) && size < 12)
	{
		return DD_OK;
	}

	spec->rows = data.p[2] + 1u;
	spec->columns = data.p[3] + 1u;
	*ok = true;
	return DD_OK;
}

static bool heif_is_alpha_type(dd_string type)
{
	return dd_string_eq(type, (dd_string)DD_STR("urn:mpeg:avc:2015:auxid:1")) ||
	       dd_string_eq(type, (dd_string)DD_STR("urn:mpeg:hevc:2015:auxid:1")) ||
	       dd_string_eq(type, (dd_string)DD_STR("urn:mpeg:mpegB:cicp:systems:auxiliary:alpha"));
}

static bool heif_is_depth_type(dd_string type)
{
	return dd_string_eq(type, (dd_string)DD_STR("urn:mpeg:hevc:2015:auxid:2")) ||
	       dd_string_eq(type, (dd_string)DD_STR("urn:mpeg:mpegB:cicp:systems:auxiliary:depth"));
}

/* libheif's initialize_decoder: false when it makes the item an ImageItem_Error. */
static dd_status heif_decoder_ready(heif_ctx* ctx, const heif_model* m, heif_image* img, bool* ready)
{
	const heif_boxes* f = &m->boxes;

	*ready = true;
	switch (img->kind)
	{
	case HEIF_CODEC_HEVC: *ready = heif_first(m, img, LF_HEIF_PROP_HVCC) != NULL; return DD_OK;
	case HEIF_CODEC_AV1: *ready = heif_first(m, img, LF_HEIF_PROP_AV1C) != NULL; return DD_OK;
	case HEIF_CODEC_AVC: *ready = heif_first(m, img, LF_HEIF_PROP_AVCC) != NULL; return DD_OK;
	case HEIF_CODEC_VVC: *ready = heif_first(m, img, LF_HEIF_PROP_VVCC) != NULL; return DD_OK;
	case HEIF_CODEC_J2K: *ready = heif_first(m, img, LF_HEIF_PROP_J2KH) != NULL; return DD_OK;
	case HEIF_CODEC_UNCI:
	{
		const heif_property* uncc = heif_first(m, img, LF_HEIF_PROP_UNCC);
		size_t i;

		if (uncc == NULL || heif_first(m, img, LF_HEIF_PROP_ISPE) == NULL)
		{
			*ready = false;
			return DD_OK;
		}
		for (i = 0; i < uncc->component_count; ++i)
		{
			if (uncc->components[i].bits > 128)
			{
				*ready = false;
				return DD_OK;
			}
		}
		return DD_OK;
	}
	case HEIF_CODEC_GRID:
	{
		bool ok;
		heif_grid spec;
		const lf_heif_reference* refs;
		dd_status status = heif_parse_grid(ctx, f, img->id, &ok, &spec);

		if (status != DD_OK)
		{
			return status;
		}
		if (!ok || !f->has_references)
		{
			*ready = false;
			return DD_OK;
		}

		img->grid_rows = spec.rows;
		img->grid_columns = spec.columns;
		refs = heif_reference_from(f, img->id, LF_HEIF_REF_DIMG);
		*ready = (refs != NULL ? refs->to_count : 0) == (size_t)spec.rows * spec.columns;
		return DD_OK;
	}
	case HEIF_CODEC_OVERLAY:
	{
		const lf_heif_reference* inputs;
		uint64_t size = 0;
		dd_view_u8 data;
		uint64_t field;
		uint32_t width;
		uint32_t height;
		dd_status status;

		if (!f->has_references)
		{
			*ready = false;
			return DD_OK;
		}

		inputs = heif_reference_from(f, img->id, LF_HEIF_REF_DIMG);
		if (inputs == NULL || inputs->to_count == 0 || inputs->to_count > LF_HEIF_MAX_OVERLAY_IMAGES)
		{
			*ready = false;
			return DD_OK;
		}

		if (heif_check_item_data(f, img->id, &size) != HEIF_DATA_OK)
		{
			*ready = false;
			return DD_OK;
		}

		status = heif_read_item_data(ctx, f, img->id, 32, &data);
		if (status != DD_OK)
		{
			return status;
		}
		if (size < 10 || data.len < 10 || data.p[0] != 0)
		{
			*ready = false;
			return DD_OK;
		}

		field = (data.p[1] & 1u) ? 4 : 2;
		if (2 + 8 + 2 * field + inputs->to_count * 2 * field > size)
		{
			*ready = false;
			return DD_OK;
		}

		width = field == 4 ? lf_load_be32(data.p + 10) : lf_load_be16(data.p + 10);
		height = field == 4 ? lf_load_be32(data.p + 14) : lf_load_be16(data.p + 12);
		*ready = width != 0 && height != 0;
		return DD_OK;
	}
	case HEIF_CODEC_UNSUPPORTED: *ready = false; return DD_OK;
	case HEIF_CODEC_JPEG:
	case HEIF_CODEC_MASK:
	case HEIF_CODEC_IDEN: return DD_OK;
	}
	return DD_OK;
}

static dd_status heif_push_top(heif_ctx* ctx, heif_model* m, uint32_t id)
{
	uint32_t* slot = (uint32_t*)heif_push(ctx, (void**)&m->top_level, &m->top_count, &m->top_cap, sizeof *slot,
	                                      _Alignof(uint32_t));
	if (slot == NULL)
	{
		return DD_LIMIT;
	}
	*slot = id;
	return DD_OK;
}

/* The property indices an item's first association list names, collected into the arena. False for an item with no
   list, or one that names a property ipco does not hold; the indices collected before that stay. */
static bool heif_properties_of_alloc(heif_ctx* ctx, const heif_boxes* f, uint32_t id, uint32_t** out, size_t* count,
                                     size_t* cap)
{
	const heif_property_list* list = heif_list_of(f, id);
	size_t i;

	*out = NULL;
	*count = 0;
	*cap = 0;
	if (list == NULL)
	{
		return false;
	}

	for (i = 0; i < list->association_count; ++i)
	{
		const heif_association* a = &list->associations[i];
		if (a->index > f->property_count)
		{
			return false;
		}
		if (a->index > 0)
		{
			uint32_t* slot = (uint32_t*)heif_push(ctx, (void**)out, count, cap, sizeof *slot, _Alignof(uint32_t));
			if (slot == NULL)
			{
				return false;
			}
			*slot = a->index - 1;
		}
	}
	return true;
}

static dd_status heif_push_id(heif_ctx* ctx, uint32_t** items, size_t* count, size_t* cap, uint32_t id)
{
	uint32_t* slot = (uint32_t*)heif_push(ctx, (void**)items, count, cap, sizeof *slot, _Alignof(uint32_t));
	if (slot == NULL)
	{
		return DD_LIMIT;
	}
	*slot = id;
	return DD_OK;
}

/* libheif's interpret_heif_file_images: which items are images, their sizes, and how they attach to one another, with
   every fault for which it refuses the file. */
static dd_status heif_interpret(heif_ctx* ctx, const heif_boxes* boxes, heif_model* m)
{
	bool found_primary = false;
	size_t i;
	size_t k;
	dd_status status;

	memset(m, 0, sizeof *m);
	m->boxes = *boxes;
	{
		const heif_boxes* f = &m->boxes;

		for (i = 0; i < f->item_count; ++i)
		{
			const lf_heif_item_entry* entry = &f->items[i];
			heif_codec kind;
			heif_image img;
			bool ready = true;

			if (!heif_image_codec(entry, &kind))
			{
				continue;
			}

			memset(&img, 0, sizeof img);
			img.nclx = heif_nclx_default();
			img.id = entry->id;
			img.kind = kind;
			img.error = !heif_properties_of_alloc(ctx, f, entry->id, &img.properties, &img.property_count,
			                                      &img.property_cap);
			if (!img.error)
			{
				status = heif_decoder_ready(ctx, m, &img, &ready);
				if (status != DD_OK)
				{
					return status;
				}
				img.error = !ready;
			}

			{
				heif_image* added = NULL;
				status = heif_add_image(ctx, m, &img, &added);
				if (status != DD_OK)
				{
					return status;
				}
			}

			if (!entry->hidden)
			{
				if (f->has_primary && entry->id == f->primary)
				{
					found_primary = true;
				}
				status = heif_push_top(ctx, m, entry->id);
				if (status != DD_OK)
				{
					return status;
				}
			}
		}

		if (!found_primary)
		{
			return heif_fail(ctx, "the HEIF primary item is not an image libheif reads");
		}
		m->primary = f->primary;

		for (i = 0; i < m->image_count; ++i)
		{
			heif_image* img = &m->images[i];
			const uint32_t id = img->id;
			size_t j;

			if (img->error)
			{
				continue;
			}

			for (j = 0; j < img->property_count; ++j)
			{
				const uint32_t index = img->properties[j];
				if (!heif_libheif_parses(heif_prop(m, index)) && heif_essential(f, id, index))
				{
					return heif_fail(ctx, "a HEIF image needs a property libheif cannot read");
				}
			}

			/* An image that requires a reference type libheif does not process cannot be decoded, which costs the image
			   rather than the file. */
			{
				const heif_property* rref = heif_first(m, img, LF_HEIF_PROP_RREF);
				if (rref != NULL)
				{
					bool all = true;
					for (k = 0; k < rref->required_reference_count; ++k)
					{
						size_t r;
						bool known = false;
						for (r = 0; r < sizeof heif_supported_references / sizeof heif_supported_references[0]; ++r)
						{
							if (heif_code(heif_supported_references[r]) == rref->required_references[k])
							{
								known = true;
							}
						}
						if (!known)
						{
							all = false;
						}
					}
					if (!all)
					{
						img->error = true;
						continue;
					}
				}
			}

			for (j = 0; j < img->property_count; ++j)
			{
				if (heif_prop(m, img->properties[j])->fault == HEIF_FAULT_IGNORABLE)
				{
					return heif_fail(ctx, "a HEIF image property is malformed");
				}
			}

			{
				bool have_size = false;

				for (j = 0; j < img->property_count; ++j)
				{
					const heif_property* p = heif_prop(m, img->properties[j]);
					if (p->type != LF_HEIF_PROP_ISPE)
					{
						continue;
					}
					if (p->width == 0 || p->height == 0)
					{
						return heif_fail(ctx, "a HEIF image has no size");
					}

					img->width = p->width;
					img->height = p->height;
					have_size = true;
				}

				for (j = 0; j < img->property_count; ++j)
				{
					const heif_property* p = heif_prop(m, img->properties[j]);
					if (p->intrinsics && !have_size)
					{
						return heif_fail(ctx, "a HEIF camera model belongs to an image with no size");
					}
					if (p->type != LF_HEIF_PROP_COLR)
					{
						continue;
					}

					if (p->icc.len != 0 || p->colour_type == heif_code("prof") || p->colour_type == heif_code("rICC"))
					{
						img->icc = p;
					}
					else
					{
						img->nclx = p->nclx;
					}
				}

				for (j = 0; j < img->property_count; ++j)
				{
					const heif_property* p = heif_prop(m, img->properties[j]);

					if (p->type == LF_HEIF_PROP_CLAP)
					{
						if (p->clap_width <= 0 || p->clap_height <= 0)
						{
							return heif_fail(ctx, "a HEIF clean aperture leaves no image");
						}
						img->width = (uint32_t)p->clap_width;
						img->height = (uint32_t)p->clap_height;
					}
					else if (p->type == LF_HEIF_PROP_IMIR)
					{
						if (!have_size)
						{
							return heif_fail(ctx, "a mirrored HEIF image has no size");
						}
					}
					else if (p->type == LF_HEIF_PROP_IROT && (p->rotation == 90 || p->rotation == 270))
					{
						uint32_t swap;
						if (!have_size)
						{
							return heif_fail(ctx, "a rotated HEIF image has no size");
						}
						swap = img->width;
						img->width = img->height;
						img->height = swap;
					}
				}
			}
		}

		if (f->has_references)
		{
			for (i = 0; i < m->image_count; ++i)
			{
				heif_image* img = &m->images[i];
				const uint32_t id = img->id;

				for (k = 0; k < f->reference_count; ++k)
				{
					const lf_heif_reference* ref = &f->references[k];
					size_t t;

					if (ref->from != id)
					{
						continue;
					}

					if (ref->type == LF_HEIF_REF_THMB)
					{
						for (t = 0; t < ref->to_count; ++t)
						{
							const uint32_t to = ref->to[t];
							heif_image* master;

							img->thumbnail = true;

							master = heif_find_image(m, to);
							if (master == NULL)
							{
								return heif_fail(ctx, "a HEIF thumbnail belongs to no image");
							}
							if (master->thumbnail)
							{
								return heif_fail(ctx, "a HEIF thumbnail belongs to another thumbnail");
							}
							if (master == img)
							{
								return heif_fail(ctx, "a HEIF thumbnail belongs to itself");
							}

							status = heif_push_id(ctx, &master->thumbnails, &master->thumbnail_count,
							                      &master->thumbnail_cap, id);
							if (status != DD_OK)
							{
								return status;
							}
						}

						heif_remove_top_level(m, id);
					}
					else if (ref->type == LF_HEIF_REF_AUXL)
					{
						const heif_property* auxc = heif_first(m, img, LF_HEIF_PROP_AUXC);
						uint32_t pass;

						if (auxc == NULL)
						{
							return heif_fail(ctx, "a HEIF auxiliary image does not say what it is");
						}

						/* The three attachments an auxiliary image makes: alpha, depth, and the aux list, which also
						   takes it off the top level. */
						for (pass = 0; pass < 3; ++pass)
						{
							if (pass == 0 && !heif_is_alpha_type(auxc->aux_type))
							{
								continue;
							}
							if (pass == 1 && !heif_is_depth_type(auxc->aux_type))
							{
								continue;
							}

							for (t = 0; t < ref->to_count; ++t)
							{
								const uint32_t to = ref->to[t];
								heif_image* master = heif_find_image(m, to);

								if (master == NULL)
								{
									if (!heif_item(f, to))
									{
										return heif_fail(ctx, "a HEIF auxiliary image belongs to no item");
									}
									continue;
								}

								if (master == img)
								{
									return heif_fail(ctx, "a HEIF auxiliary image belongs to itself");
								}

								if (pass == 0)
								{
									master->alpha = id;
									master->has_alpha = true;
								}
								else if (pass == 1)
								{
									master->depth = id;
									master->has_depth = true;
								}
								else
								{
									status = heif_push_id(ctx, &master->aux_images, &master->aux_count,
									                      &master->aux_cap, id);
									if (status != DD_OK)
									{
										return status;
									}
									heif_remove_top_level(m, id);
								}
							}
						}
					}
				}
			}

			/* A grid without a colour profile of its own takes its first tile's. */
			for (i = 0; i < m->image_count; ++i)
			{
				heif_image* img = &m->images[i];
				const lf_heif_reference* tiles;
				heif_image* tile;

				if (img->error || heif_item_type(f, img->id) != LF_HEIF_ITEM_GRID)
				{
					continue;
				}

				tiles = heif_reference_from(f, img->id, LF_HEIF_REF_DIMG);
				if (tiles == NULL || tiles->to_count == 0)
				{
					continue;
				}

				tile = heif_find_image(m, tiles->to[0]);
				if (tile == NULL)
				{
					continue;
				}

				if (img->icc == NULL && tile->icc != NULL)
				{
					img->icc = tile->icc;
				}
				{
					const heif_nclx unset = heif_nclx_default();
					if (heif_nclx_equal(&img->nclx, &unset) && !heif_nclx_equal(&tile->nclx, &unset))
					{
						img->nclx = tile->nclx;
					}
				}
			}
		}

		/* Metadata: every item that is not an image, attached to the images its 'cdsc' names. */
		for (i = 0; i < f->item_count; ++i)
		{
			const lf_heif_item_entry* entry = &f->items[i];
			uint64_t size = 0;
			heif_data_status data;
			const lf_heif_reference* refs;
			size_t t;

			if (heif_image_type_for_metadata(entry) || entry->type == LF_HEIF_ITEM_RGAN)
			{
				continue;
			}

			/* Diffractor's libheif is built without zlib and Brotli, so it skips a compressed item. */
			if (entry->type == LF_HEIF_ITEM_MIME && entry->content_encoding.len != 0 &&
			    !dd_string_eq(entry->content_encoding, (dd_string)DD_STR("identity")))
			{
				continue;
			}

			data = heif_check_item_data(f, entry->id, &size);
			if (data == HEIF_DATA_UNSUPPORTED)
			{
				continue;
			}

			if (data == HEIF_DATA_FAULT)
			{
				if (entry->type == LF_HEIF_ITEM_EXIF || entry->type == LF_HEIF_ITEM_MIME)
				{
					return heif_fail(ctx, "a HEIF metadata item cannot be read");
				}
				continue;
			}

			refs = heif_reference_from(f, entry->id, LF_HEIF_REF_CDSC);
			if (refs == NULL)
			{
				continue;
			}
			for (t = 0; t < refs->to_count; ++t)
			{
				heif_image* target = heif_find_image(m, refs->to[t]);
				if (target != NULL)
				{
					status = heif_push_id(ctx, &target->metadata, &target->metadata_count, &target->metadata_cap,
					                      entry->id);
					if (status != DD_OK)
					{
						return status;
					}
				}
				else if (heif_item(f, refs->to[t]) == NULL)
				{
					return heif_fail(ctx, "HEIF metadata belongs to no item");
				}
			}
		}

		for (i = 0; i < f->item_count; ++i)
		{
			const lf_heif_item_entry* entry = &f->items[i];
			heif_image* img;
			const lf_heif_reference* prem = heif_reference_from(f, entry->id, LF_HEIF_REF_PREM);

			if (prem == NULL)
			{
				continue;
			}

			img = heif_find_image(m, entry->id);
			if (img == NULL)
			{
				return heif_fail(ctx, "a HEIF premultiplied alpha belongs to no image");
			}
			img->premultiplied = true;
		}

		/* Region and text items need only be readable and belong to images. */
		for (i = 0; i < f->item_count; ++i)
		{
			const lf_heif_item_entry* entry = &f->items[i];
			uint64_t size = 0;
			heif_data_status data;
			bool encoded;
			uint32_t owner;

			if (entry->type != LF_HEIF_ITEM_RGAN && entry->type != LF_HEIF_ITEM_MIME)
			{
				continue;
			}

			data = heif_check_item_data(f, entry->id, &size);

			if (entry->type == LF_HEIF_ITEM_RGAN && data != HEIF_DATA_OK)
			{
				return heif_fail(ctx, "a HEIF region item cannot be read");
			}

			/* A text item libheif cannot read is skipped; one that faults has refused the file above. */
			encoded = entry->content_encoding.len != 0 &&
			          !dd_string_eq(entry->content_encoding, (dd_string)DD_STR("identity"));
			if (entry->type == LF_HEIF_ITEM_MIME && (encoded || data != HEIF_DATA_OK))
			{
				continue;
			}

			if (!f->has_references)
			{
				continue;
			}

			owner = entry->type == LF_HEIF_ITEM_RGAN ? LF_HEIF_REF_CDSC : LF_HEIF_REF_TEXT;

			for (k = 0; k < f->reference_count; ++k)
			{
				const lf_heif_reference* ref = &f->references[k];
				size_t t;

				if (ref->from != entry->id || ref->type != owner)
				{
					continue;
				}

				for (t = 0; t < ref->to_count; ++t)
				{
					if (heif_find_image(m, ref->to[t]) == NULL)
					{
						return heif_fail(ctx, "a HEIF region or text item belongs to no image");
					}
				}
			}
		}
	}

	{
		const heif_image* primary = heif_find_image(m, m->primary);
		if (primary == NULL || primary->error)
		{
			return heif_fail(ctx, "the HEIF primary image cannot be decoded");
		}
	}
	return DD_OK;
}

typedef struct heif_jpeg_frame
{
	heif_chroma format;
	int32_t precision;
} heif_jpeg_frame;

/* libheif's search for a JPEG item's frame header in its jpgC data and the item's own: the first byte pair that reads
   as a SOF marker decides, wherever it lies. libheif reads the whole item for this; it is read here a step at a time,
   and no further than 16 MiB. */
static dd_status heif_jpeg_sof(heif_ctx* ctx, const heif_model* m, const heif_image* img, bool* found,
                               heif_jpeg_frame* frame)
{
	static const bool is_sof[16] = {true,  true, true, true, false, true, true, true,
	                                false, true, true, true, false, true, true, true};
	const heif_boxes* f = &m->boxes;
	uint64_t item_size = 0;
	const heif_property* config;
	heif_buffer data = {NULL, 0, 0};
	uint64_t total;
	uint64_t limit;
	uint64_t item_read = 0;
	size_t searched = 0;
	uint64_t want = LF_HEIF_JPEG_SEARCH_STEP;
	dd_status status;

	*found = false;
	if (heif_check_item_data(f, img->id, &item_size) != HEIF_DATA_OK)
	{
		return DD_OK;
	}

	config = heif_first(m, img, LF_HEIF_PROP_JPGC);
	if (config != NULL)
	{
		status = heif_buffer_append(ctx, &data, config->data);
		if (status != DD_OK)
		{
			return status;
		}
	}

	total = data.len + item_size;
	limit = total < LF_HEIF_MAX_METADATA_BLOCK ? total : LF_HEIF_MAX_METADATA_BLOCK;

	for (;;)
	{
		size_t i;

		/* extend(want) */
		{
			const uint64_t wanted = want < limit ? want : limit;
			if (wanted > data.len)
			{
				dd_view_u8 more;
				status = heif_read_item_range(ctx, f, img->id, item_read, wanted - data.len, &more);
				if (status != DD_OK)
				{
					return status;
				}
				item_read += more.len;
				status = heif_buffer_append(ctx, &data, more);
				if (status != DD_OK)
				{
					return status;
				}
			}
		}

		for (i = searched; i + 1 < data.len; ++i)
		{
			size_t c;
			uint8_t h[3] = {0, 0, 0};
			uint8_t v[3] = {0, 0, 0};
			uint8_t components;

			if (data.p[i] != 0xFF || (data.p[i + 1] & 0xF0) != 0xC0 || !is_sof[data.p[i + 1] & 0x0F])
			{
				continue;
			}

			/* extend(i + 18) */
			{
				const uint64_t wanted = (uint64_t)(i + 18) < limit ? (uint64_t)(i + 18) : limit;
				if (wanted > data.len)
				{
					dd_view_u8 more;
					status = heif_read_item_range(ctx, f, img->id, item_read, wanted - data.len, &more);
					if (status != DD_OK)
					{
						return status;
					}
					item_read += more.len;
					status = heif_buffer_append(ctx, &data, more);
					if (status != DD_OK)
					{
						return status;
					}
				}
			}

			if (i + 9 >= total || i + 9 >= data.len)
			{
				return DD_OK;
			}

			frame->precision = data.p[i + 4];
			components = data.p[i + 9];

			if (i + 11 + 3u * components >= total)
			{
				return DD_OK;
			}

			for (c = 0; c < (size_t)(components < 3 ? components : 3); ++c)
			{
				if (i + 11 + 3 * c >= data.len)
				{
					return DD_OK;
				}
				h[c] = (uint8_t)(data.p[i + 11 + 3 * c] >> 4);
				v[c] = (uint8_t)(data.p[i + 11 + 3 * c] & 0x0F);
			}

			if (components == 1)
			{
				frame->format = HEIF_CHROMA_MONOCHROME;
			}
			else if (components != 3)
			{
				return DD_OK;
			}
			else if (h[1] != h[2] || v[1] != v[2])
			{
				return DD_OK;
			}
			else if (h[0] == 2 && v[0] == 2 && h[1] == 1 && v[1] == 1)
			{
				frame->format = HEIF_CHROMA_420;
			}
			else if (h[0] == 2 && v[0] == 1 && h[1] == 1 && v[1] == 1)
			{
				frame->format = HEIF_CHROMA_422;
			}
			else if (h[0] == 1 && v[0] == 1 && h[1] == 1 && v[1] == 1)
			{
				frame->format = HEIF_CHROMA_444;
			}
			else
			{
				return DD_OK;
			}

			*found = true;
			return DD_OK;
		}

		searched = data.len == 0 ? 0 : data.len - 1;
		if (data.len >= limit)
		{
			return DD_OK;
		}
		want *= 2;
	}
}

/* libheif's coded format: the colour space, the chroma, whether the chroma was left unset, and the luma's bits (-1 when
   unknown). */
typedef struct heif_coded_format
{
	heif_colourspace space;
	heif_chroma format;
	bool format_unset;
	int32_t bits;
} heif_coded_format;

static heif_coded_format heif_coded_format_make(heif_colourspace space, heif_chroma format, bool format_unset)
{
	heif_coded_format f;

	f.space = space;
	f.format = format;
	f.format_unset = format_unset;
	f.bits = -1;
	return f;
}

/* libheif's get_heif_chroma_uncompressed: the chroma an uncompressed image's components make. */
static heif_coded_format heif_unci_components(const heif_property* uncc, const heif_property* cmpd, bool* has_alpha)
{
	heif_coded_format result = heif_coded_format_make(HEIF_COLOURSPACE_UNDEFINED, HEIF_CHROMA_UNDEFINED, false);
	uint32_t set = 0;
	size_t i;

	const uint32_t mono = 1u << 0;
	const uint32_t y = 1u << 1;
	const uint32_t cb = 1u << 2;
	const uint32_t cr = 1u << 3;
	const uint32_t red = 1u << 4;
	const uint32_t green = 1u << 5;
	const uint32_t blue = 1u << 6;
	const uint32_t alpha = 1u << 7;
	const uint32_t filter_array = 1u << 11;

	if (has_alpha != NULL)
	{
		*has_alpha = false;
	}

	if (cmpd == NULL && uncc->version != 1)
	{
		return result;
	}

	if (cmpd != NULL)
	{
		for (i = 0; i < uncc->component_count; ++i)
		{
			const heif_unc_component* c = &uncc->components[i];
			uint16_t type;

			if (c->index >= cmpd->component_type_count)
			{
				return result;
			}
			type = cmpd->component_types[c->index];
			if (type > 7 && type != 11 && type != 12)
			{
				return result;
			}
		}
	}

	if (uncc->version == 1)
	{
		if (uncc->profile == heif_code("rgb3") || uncc->profile == heif_code("rgba") ||
		    uncc->profile == heif_code("abgr"))
		{
			result = heif_coded_format_make(HEIF_COLOURSPACE_RGB, HEIF_CHROMA_444, false);
			if (has_alpha != NULL)
			{
				*has_alpha = uncc->profile != heif_code("rgb3");
			}
		}

		return result;
	}

	for (i = 0; i < uncc->component_count; ++i)
	{
		const uint16_t type = cmpd->component_types[uncc->components[i].index];
		if (type == 12)
		{
			continue;
		}
		set |= 1u << type;
	}

	if (has_alpha != NULL)
	{
		*has_alpha = (set & alpha) != 0;
	}

	if (set == (red | green | blue) || set == (red | green | blue | alpha))
	{
		result = heif_coded_format_make(HEIF_COLOURSPACE_RGB, HEIF_CHROMA_444, false);
	}

	if (set == (y | cb | cr))
	{
		result.space = HEIF_COLOURSPACE_YCBCR;

		switch (uncc->sampling)
		{
		case 0: result.format = HEIF_CHROMA_444; break;
		case 1: result.format = HEIF_CHROMA_422; break;
		case 2: result.format = HEIF_CHROMA_420; break;
		default: break;
		}
	}

	if (set == mono || set == (mono | alpha) || set == y || set == (y | alpha))
	{
		result = heif_coded_format_make(HEIF_COLOURSPACE_MONOCHROME, HEIF_CHROMA_MONOCHROME, false);
	}
	if (set == filter_array)
	{
		result = heif_coded_format_make(HEIF_COLOURSPACE_UNDEFINED, HEIF_CHROMA_MONOCHROME, false);
	}
	return result;
}

/* libheif's uncompressed format for an item: the components' chroma, or the profile's when the item is of version 1.
   False when none. */
static bool heif_unci_format(const heif_model* m, const heif_image* img, heif_coded_format* out)
{
	const heif_property* uncc = heif_first(m, img, LF_HEIF_PROP_UNCC);
	const heif_property* cmpd;

	if (uncc == NULL)
	{
		return false;
	}

	if (uncc->version == 1)
	{
		heif_coded_format result = heif_coded_format_make(HEIF_COLOURSPACE_RGB, HEIF_CHROMA_UNDEFINED, true);

		if (uncc->profile == heif_code("rgb3"))
		{
			result = heif_coded_format_make(HEIF_COLOURSPACE_RGB, HEIF_CHROMA_INTERLEAVED_RGB, false);
		}
		else if (uncc->profile == heif_code("rgba") || uncc->profile == heif_code("abgr"))
		{
			result = heif_coded_format_make(HEIF_COLOURSPACE_RGB, HEIF_CHROMA_INTERLEAVED_RGBA, false);
		}

		*out = result;
		return true;
	}

	cmpd = heif_first(m, img, LF_HEIF_PROP_CMPD);
	if (cmpd == NULL)
	{
		return false;
	}

	/* The decoder keeps the chroma it found, whether or not the components made sense. */
	*out = heif_unci_components(uncc, cmpd, NULL);
	return true;
}

/* libheif's bit depth of an uncompressed image's luma or chroma: its components' largest, else the alternate's, else 8.
   -1 when unknown. */
static int32_t heif_unci_bits(const heif_model* m, const heif_image* img, bool luma)
{
	const heif_property* uncc = heif_first(m, img, LF_HEIF_PROP_UNCC);
	const heif_property* cmpd;
	int32_t bits = 0;
	int32_t alternate = 0;
	size_t i;

	if (uncc == NULL)
	{
		return -1;
	}
	if (uncc->version == 1)
	{
		return 8;
	}

	cmpd = heif_first(m, img, LF_HEIF_PROP_CMPD);
	if (cmpd == NULL)
	{
		return -1;
	}

	for (i = 0; i < uncc->component_count; ++i)
	{
		const heif_unc_component* c = &uncc->components[i];
		if (c->index >= cmpd->component_type_count)
		{
			return -1;
		}

		switch (cmpd->component_types[c->index])
		{
		case 0:
		case 4:
		case 5:
		case 6:
		case 11:
			if (c->bits > alternate)
			{
				alternate = c->bits;
			}
			break;
		case 1:
			if (luma && c->bits > bits)
			{
				bits = c->bits;
			}
			break;
		case 2:
		case 3:
			if (!luma && c->bits > bits)
			{
				bits = c->bits;
			}
			break;
		default: break;
		}
	}

	return bits > 0 ? bits : alternate > 0 ? alternate : 8;
}

/* What a coded image's decoder reports, before libheif's correction for an identity matrix. False when it reports
   none. */
static dd_status heif_decoder_format(heif_ctx* ctx, const heif_model* m, const heif_image* img, bool* found,
                                     heif_coded_format* out)
{
	*found = false;
	if (img->error)
	{
		return DD_OK;
	}

	switch (img->kind)
	{
	case HEIF_CODEC_HEVC:
	case HEIF_CODEC_AV1:
	case HEIF_CODEC_AVC:
	case HEIF_CODEC_VVC:
	{
		const uint32_t type = img->kind == HEIF_CODEC_HEVC  ? LF_HEIF_PROP_HVCC
		                      : img->kind == HEIF_CODEC_AV1 ? LF_HEIF_PROP_AV1C
		                      : img->kind == HEIF_CODEC_AVC ? LF_HEIF_PROP_AVCC
		                                                    : LF_HEIF_PROP_VVCC;
		const heif_property* config = heif_first(m, img, type);
		if (config == NULL)
		{
			return DD_OK;
		}
		*found = true;
		*out = heif_coded_format_make(config->coded_chroma == HEIF_CHROMA_MONOCHROME ? HEIF_COLOURSPACE_MONOCHROME
		                                                                             : HEIF_COLOURSPACE_YCBCR,
		                              config->coded_chroma, false);
		out->bits = config->luma_bits;
		return DD_OK;
	}
	case HEIF_CODEC_J2K:
		*found = true;
		*out = heif_coded_format_make(HEIF_COLOURSPACE_YCBCR, HEIF_CHROMA_444, false);
		return DD_OK;
	case HEIF_CODEC_UNCI:
		if (!heif_unci_format(m, img, out))
		{
			return DD_OK;
		}
		*found = true;
		out->bits = heif_unci_bits(m, img, true);
		return DD_OK;
	case HEIF_CODEC_JPEG:
	{
		heif_jpeg_frame frame;
		bool ok;
		dd_status status = heif_jpeg_sof(ctx, m, img, &ok, &frame);

		if (status != DD_OK || !ok)
		{
			return status;
		}
		*found = true;
		*out = heif_coded_format_make(frame.format == HEIF_CHROMA_MONOCHROME ? HEIF_COLOURSPACE_MONOCHROME
		                                                                     : HEIF_COLOURSPACE_YCBCR,
		                              frame.format, false);
		out->bits = frame.precision;
		return DD_OK;
	}
	case HEIF_CODEC_MASK:
	case HEIF_CODEC_GRID:
	case HEIF_CODEC_OVERLAY:
	case HEIF_CODEC_IDEN:
	case HEIF_CODEC_UNSUPPORTED: return DD_OK;
	}
	return DD_OK;
}

/* The first image a derived image's 'dimg' chain reaches, as libheif's find_first_coded_image_id. False when there is
   none. */
static bool heif_first_coded(heif_ctx* ctx, const heif_model* m, uint32_t id, uint32_t* out)
{
	uint32_t* visited = NULL;
	size_t visited_count = 0;
	size_t visited_cap = 0;

	for (;;)
	{
		const uint32_t type = heif_item_type(&m->boxes, id);
		size_t i;

		for (i = 0; i < visited_count; ++i)
		{
			if (visited[i] == id)
			{
				return false;
			}
		}
		{
			uint32_t* slot = (uint32_t*)lf_draft_push(ctx->arena, (void**)&visited, &visited_count, &visited_cap,
			                                          sizeof *slot, _Alignof(uint32_t));
			if (slot == NULL)
			{
				return false;
			}
			*slot = id;
		}

		if (type == LF_HEIF_ITEM_GRID || type == LF_HEIF_ITEM_IDEN || type == LF_HEIF_ITEM_IOVL)
		{
			const lf_heif_reference* inputs = heif_reference_from(&m->boxes, id, LF_HEIF_REF_DIMG);
			if (inputs == NULL || inputs->to_count == 0)
			{
				return false;
			}
			id = inputs->to[0];
			continue;
		}

		if (!heif_has_image(m, id))
		{
			return false;
		}
		*out = id;
		return true;
	}
}

/* libheif decodes a YCbCr image whose matrix is the identity as RGB. */
static heif_coded_format heif_corrected(heif_coded_format format, const heif_nclx* nclx)
{
	if (format.space == HEIF_COLOURSPACE_YCBCR && nclx->matrix == 0)
	{
		format.space = HEIF_COLOURSPACE_RGB;
		format.format = HEIF_CHROMA_444;
	}
	return format;
}

/* libheif's coded image format, as heif_image_handle_get_preferred_decoding_colorspace takes it: a derived image's
   coded image, then the decoder's format corrected for an identity matrix. *found is false when there is none. */
static dd_status heif_coded_image_format(heif_ctx* ctx, const heif_model* m, const heif_image* img, uint32_t depth,
                                         bool* found, heif_coded_format* out)
{
	*found = false;
	if (img->error || depth > 64)
	{
		return DD_OK;
	}

	switch (img->kind)
	{
	case HEIF_CODEC_OVERLAY:
		*found = true;
		*out = heif_coded_format_make(HEIF_COLOURSPACE_RGB, HEIF_CHROMA_444, false);
		return DD_OK;

	case HEIF_CODEC_IDEN:
	{
		uint32_t coded;
		const heif_image* coded_image;
		if (!heif_first_coded(ctx, m, img->id, &coded))
		{
			return DD_OK;
		}
		coded_image = heif_find_image_const(m, coded);
		if (coded_image == NULL)
		{
			return DD_OK;
		}
		return heif_coded_image_format(ctx, m, coded_image, depth + 1, found, out);
	}

	case HEIF_CODEC_GRID:
	{
		uint32_t coded;
		const heif_image* tile;
		bool ok;
		dd_status status;

		if (!heif_first_coded(ctx, m, img->id, &coded))
		{
			return DD_OK;
		}
		tile = heif_find_image_const(m, coded);
		if (tile == NULL || tile->error)
		{
			return DD_OK;
		}

		status = heif_decoder_format(ctx, m, tile, &ok, out);
		if (status != DD_OK || !ok)
		{
			return status;
		}
		*found = true;
		*out = heif_corrected(*out, &img->nclx);
		return DD_OK;
	}

	case HEIF_CODEC_HEVC:
	case HEIF_CODEC_AV1:
	case HEIF_CODEC_AVC:
	case HEIF_CODEC_VVC:
	case HEIF_CODEC_JPEG:
	case HEIF_CODEC_J2K:
	case HEIF_CODEC_UNCI:
	case HEIF_CODEC_MASK:
	case HEIF_CODEC_UNSUPPORTED:
	{
		dd_status status = heif_decoder_format(ctx, m, img, found, out);
		if (status != DD_OK || !*found)
		{
			return status;
		}
		*out = heif_corrected(*out, &img->nclx);
		return DD_OK;
	}
	}
	return DD_OK;
}

/* libheif's luma or chroma bits per pixel, as heif_image_handle_get_luma_bits_per_pixel reports. -1 when unknown. */
static dd_status heif_bits_per_pixel(heif_ctx* ctx, const heif_model* m, const heif_image* img, bool luma,
                                     uint32_t depth, int32_t* out)
{
	*out = -1;
	if (img->error || depth > 64)
	{
		return DD_OK;
	}

	switch (img->kind)
	{
	case HEIF_CODEC_HEVC:
	case HEIF_CODEC_AV1:
	case HEIF_CODEC_AVC:
	case HEIF_CODEC_VVC:
	{
		const uint32_t type = img->kind == HEIF_CODEC_HEVC  ? LF_HEIF_PROP_HVCC
		                      : img->kind == HEIF_CODEC_AV1 ? LF_HEIF_PROP_AV1C
		                      : img->kind == HEIF_CODEC_AVC ? LF_HEIF_PROP_AVCC
		                                                    : LF_HEIF_PROP_VVCC;
		const heif_property* config = heif_first(m, img, type);
		if (config != NULL)
		{
			*out = luma ? config->luma_bits : config->chroma_bits;
		}
		return DD_OK;
	}
	case HEIF_CODEC_JPEG:
	{
		heif_jpeg_frame frame;
		bool ok;
		dd_status status = heif_jpeg_sof(ctx, m, img, &ok, &frame);
		if (status != DD_OK)
		{
			return status;
		}
		if (ok)
		{
			*out = frame.precision;
		}
		return DD_OK;
	}
	case HEIF_CODEC_UNCI: *out = heif_unci_bits(m, img, luma); return DD_OK;
	case HEIF_CODEC_MASK:
	{
		const heif_property* config;
		if (!luma)
		{
			*out = 0;
			return DD_OK;
		}
		config = heif_first(m, img, LF_HEIF_PROP_MSKC);
		if (config != NULL)
		{
			*out = config->luma_bits;
		}
		return DD_OK;
	}
	case HEIF_CODEC_GRID:
	case HEIF_CODEC_OVERLAY:
	case HEIF_CODEC_IDEN:
	{
		uint32_t coded;
		const heif_image* coded_image;
		if (!heif_first_coded(ctx, m, img->id, &coded))
		{
			return DD_OK;
		}
		coded_image = heif_find_image_const(m, coded);
		if (coded_image == NULL)
		{
			return DD_OK;
		}
		return heif_bits_per_pixel(ctx, m, coded_image, luma, depth + 1, out);
	}
	case HEIF_CODEC_J2K:
	case HEIF_CODEC_UNSUPPORTED:
		/* libfiles does not read a JPEG 2000 codestream, where libheif finds the depth. */
		return DD_OK;
	}
	return DD_OK;
}

/* libheif's HeifContext::has_alpha, given what coded_image_format found the image coded as. It reads nothing:
   decoder_ready read a grid's record, and a grid that is no error names a tile for each cell. */
static bool heif_has_alpha(const heif_model* m, const heif_image* img, bool format_found,
                           const heif_coded_format* format)
{
	if (img->has_alpha)
	{
		return true;
	}

	if (img->kind == HEIF_CODEC_UNCI && !img->error)
	{
		const heif_property* uncc = heif_first(m, img, LF_HEIF_PROP_UNCC);
		bool alpha = false;
		if (uncc != NULL)
		{
			heif_unci_components(uncc, heif_first(m, img, LF_HEIF_PROP_CMPD), &alpha);
		}
		if (alpha)
		{
			return true;
		}
	}

	if (!format_found)
	{
		return false;
	}
	if (format->format == HEIF_CHROMA_INTERLEAVED_RGBA || format->format == HEIF_CHROMA_INTERLEAVED_RRGGBBAA)
	{
		return true;
	}

	if (heif_item_type(&m->boxes, img->id) != LF_HEIF_ITEM_GRID || !m->boxes.has_references)
	{
		return false;
	}

	{
		const lf_heif_reference* tiles = heif_reference_from(&m->boxes, img->id, LF_HEIF_REF_DIMG);
		size_t i;
		bool any = false;

		if (tiles == NULL || tiles->to_count != (size_t)img->grid_rows * img->grid_columns)
		{
			return false;
		}
		for (i = 0; i < tiles->to_count; ++i)
		{
			const heif_image* tile = heif_find_image_const(m, tiles->to[i]);
			if (tile == NULL)
			{
				return false;
			}
			if (tile->has_alpha)
			{
				any = true;
			}
		}
		return any;
	}
}

/* The pixel format libfiles names a decoder's preferred chroma, or null for none. */
static const char* heif_pixel_format_name(const heif_coded_format* format)
{
	if (format->format_unset)
	{
		return NULL;
	}

	switch (format->format)
	{
	case HEIF_CHROMA_MONOCHROME: return "grayscale";
	case HEIF_CHROMA_420: return "yuv420";
	case HEIF_CHROMA_422: return "yuv422";
	case HEIF_CHROMA_444: return "yuv444";
	case HEIF_CHROMA_UNDEFINED: return "rgb";
	case HEIF_CHROMA_INTERLEAVED_RGBA: return "rgba";
	case HEIF_CHROMA_INTERLEAVED_RRGGBB: return "rgb48";
	case HEIF_CHROMA_INTERLEAVED_RRGGBBAA: return "rgba64";
	case HEIF_CHROMA_INTERLEAVED_RGB: return NULL;
	}
	return NULL;
}

/* The picture of what the decoder reports: its chroma as decoded - RGB for an identity matrix, and nothing for a
   sensor's filter array - the luma's depth, and alpha wherever has_alpha finds it. */
static lf_picture_format heif_picture_of(const heif_coded_format* format, bool alpha)
{
	lf_picture_format p;

	memset(&p, 0, sizeof p);
	p.chroma = LF_CHROMA_FORMAT_UNKNOWN;
	if (format->format_unset)
	{
		return p;
	}

	switch (format->format)
	{
	case HEIF_CHROMA_MONOCHROME:
		p.chroma = format->space == HEIF_COLOURSPACE_UNDEFINED ? LF_CHROMA_FORMAT_UNKNOWN : LF_CHROMA_FORMAT_GRAY;
		break;
	case HEIF_CHROMA_420: p.chroma = LF_CHROMA_FORMAT_YUV420; break;
	case HEIF_CHROMA_422: p.chroma = LF_CHROMA_FORMAT_YUV422; break;
	case HEIF_CHROMA_444:
		p.chroma = format->space == HEIF_COLOURSPACE_RGB ? LF_CHROMA_FORMAT_RGB : LF_CHROMA_FORMAT_YUV444;
		break;
	case HEIF_CHROMA_INTERLEAVED_RGB:
	case HEIF_CHROMA_INTERLEAVED_RGBA:
	case HEIF_CHROMA_INTERLEAVED_RRGGBB:
	case HEIF_CHROMA_INTERLEAVED_RRGGBBAA: p.chroma = LF_CHROMA_FORMAT_RGB; break;
	case HEIF_CHROMA_UNDEFINED: break;
	}

	if (format->bits > 0 && format->bits <= 255)
	{
		p.bit_depth = (uint32_t)format->bits;
	}
	p.alpha = alpha ? 1u : 0u;
	return p;
}

/* The metadata items taken from the primary image's: the first Exif, and the last IPTC and XMP. */
typedef struct heif_metadata_choice
{
	bool has_exif;
	uint32_t exif;
	bool has_iptc;
	uint32_t iptc;
	bool has_xmp;
	uint32_t xmp;
} heif_metadata_choice;

static heif_metadata_choice heif_choose_metadata(const heif_model* m, const heif_image* img)
{
	heif_metadata_choice choice;
	size_t i;

	memset(&choice, 0, sizeof choice);
	for (i = 0; i < img->metadata_count; ++i)
	{
		const uint32_t id = img->metadata[i];
		const lf_heif_item_entry* entry = heif_item(&m->boxes, id);
		uint8_t type_text[4];
		size_t n;
		dd_string name;

		if (entry == NULL)
		{
			continue;
		}

		lf_fourcc_text(entry->type, type_text);
		for (n = 0; n < 4 && type_text[n] != 0; ++n)
		{
		}
		name = lf_string_make(type_text, n);

		if (!choice.has_exif && entry->type == LF_HEIF_ITEM_EXIF)
		{
			choice.has_exif = true;
			choice.exif = id;
		}
		if (heif_equal_ignoring_case(name, "iptc"))
		{
			choice.has_iptc = true;
			choice.iptc = id;
		}

		if (heif_equal_ignoring_case(name, "XMP") ||
		    (heif_equal_ignoring_case(name, "mime") &&
		     heif_equal_ignoring_case(entry->content_type, "application/rdf+xml")))
		{
			choice.has_xmp = true;
			choice.xmp = id;
		}
	}

	return choice;
}

static bool heif_begins_with(dd_view_u8 bytes, const void* prefix, size_t len)
{
	return bytes.len >= len && memcmp(bytes.p, prefix, len) == 0;
}

/* The data of a metadata item, when a scan keeps one: ok is false for an item larger than a scan keeps, or one that
   cannot be read whole. */
static dd_status heif_metadata_data(heif_ctx* ctx, const heif_model* m, uint32_t id, bool* ok, dd_view_u8* out)
{
	uint64_t size = 0;
	dd_status status;

	*ok = false;
	*out = lf_view_u8_make(NULL, 0);
	if (heif_check_item_data(&m->boxes, id, &size) != HEIF_DATA_OK || size > LF_HEIF_MAX_METADATA_BLOCK)
	{
		return DD_OK;
	}

	status = heif_read_item_data(ctx, &m->boxes, id, size, out);
	if (status != DD_OK)
	{
		return status;
	}
	*ok = true;
	return DD_OK;
}

/* The ISO 21496-1 tone map item that derives an HDR rendition from the primary image and its gain map, as the item
   references alone say: its two inputs are the primary, then the gain map. */
static bool heif_tone_map_item(const heif_model* m, uint32_t* out, const lf_heif_reference** inputs_out)
{
	size_t i;

	for (i = 0; i < m->boxes.item_count; ++i)
	{
		const lf_heif_item_entry* entry = &m->boxes.items[i];
		const lf_heif_reference* inputs;

		if (entry->type != LF_HEIF_ITEM_TMAP)
		{
			continue;
		}

		inputs = heif_reference_from(&m->boxes, entry->id, LF_HEIF_REF_DIMG);
		if (inputs != NULL && inputs->to_count == 2 && inputs->to[0] == m->primary)
		{
			*out = entry->id;
			*inputs_out = inputs;
			return true;
		}
	}
	return false;
}

/* Apple's auxiliary gain map image of the primary, by the type its auxC property names. */
static const heif_image* heif_apple_gain_map(const heif_model* m, const heif_image* primary)
{
	size_t i;

	for (i = 0; i < primary->aux_count; ++i)
	{
		const heif_image* map = heif_find_image_const(m, primary->aux_images[i]);
		const heif_property* auxc;

		if (map == NULL)
		{
			continue;
		}

		auxc = heif_first(m, map, LF_HEIF_PROP_AUXC);
		if (auxc != NULL && dd_string_eq(auxc->aux_type, (dd_string)DD_STR("urn:com:apple:photo:2020:aux:hdrgainmap")))
		{
			return map;
		}
	}
	return NULL;
}

/* The gain map the primary image carries, as the listing describes it: an ISO 21496-1 tone map item's, with its size
   and headroom, else Apple's auxiliary image's, with the headroom Apple's metadata gives it - the gain map's XMP, else
   the photo's maker note. *found is false for none. */
static dd_status heif_gain_map_text(heif_ctx* ctx, const heif_model* m, const heif_image* primary, dd_view_u8 exif,
                                    bool* found, dd_string* out)
{
	char buf[512];
	char formatted[512];
	lf_string_buf b = lf_string_buf_make(lf_slice_u8_make((uint8_t*)buf, sizeof buf));
	uint32_t id;
	const lf_heif_reference* inputs;

	*found = false;
	*out = lf_string_make(NULL, 0);

	if (heif_tone_map_item(m, &id, &inputs))
	{
		const heif_image* map = heif_find_image_const(m, inputs->to[1]);
		uint64_t size = 0;

		lf_string_buf_add(&b, (dd_string)DD_STR("ISO 21496-1"));
		if (map != NULL)
		{
			snprintf(formatted, sizeof formatted, ", %" PRIu32 " x %" PRIu32, map->width, map->height);
			lf_string_buf_add(&b, dd_string_cstr(formatted));
		}

		if (heif_check_item_data(&m->boxes, id, &size) == HEIF_DATA_OK && size > 1 &&
		    size <= LF_HEIF_MAX_METADATA_BLOCK)
		{
			dd_view_u8 data;
			dd_status status = heif_read_item_data(ctx, &m->boxes, id, size, &data);
			lf_gain_map_metadata metadata = lf_gain_map_metadata_default();

			if (status != DD_OK)
			{
				return status;
			}
			if (data.len > 1 && data.p[0] == 0 && lf_read_gain_map_metadata(lf_view_u8_from(data, 1), &metadata))
			{
				char reach[LF_HDR_TEXT_MAX];
				const size_t n = lf_headroom_text(metadata.alternate_headroom,
				                                  lf_slice_u8_make((uint8_t*)reach, sizeof reach));
				snprintf(formatted, sizeof formatted, ", %.*s", (int)(n < sizeof reach ? n : sizeof reach), reach);
				lf_string_buf_add(&b, dd_string_cstr(formatted));
			}
		}

		*found = true;
		*out = dd_arena_string(ctx->arena, lf_string_make(b.p, b.len));
		return DD_OK;
	}

	{
		const heif_image* map = heif_apple_gain_map(m, primary);
		if (map != NULL)
		{
			dd_view_u8 xmp = lf_view_u8_make(NULL, 0);
			heif_metadata_choice choice = heif_choose_metadata(m, map);
			double headroom = 0.0;

			snprintf(formatted, sizeof formatted, "Apple, %" PRIu32 " x %" PRIu32, map->width, map->height);
			lf_string_buf_add(&b, dd_string_cstr(formatted));

			if (choice.has_xmp)
			{
				bool ok;
				dd_status status = heif_metadata_data(ctx, m, choice.xmp, &ok, &xmp);
				if (status != DD_OK)
				{
					return status;
				}
				if (!ok)
				{
					xmp = lf_view_u8_make(NULL, 0);
				}
			}

			if (lf_apple_gain_map_headroom(xmp, exif, ctx->arena, &headroom))
			{
				char reach[LF_HDR_TEXT_MAX];
				const size_t n = lf_headroom_text(log2(headroom), lf_slice_u8_make((uint8_t*)reach, sizeof reach));
				snprintf(formatted, sizeof formatted, ", %.*s", (int)(n < sizeof reach ? n : sizeof reach), reach);
				lf_string_buf_add(&b, dd_string_cstr(formatted));
			}

			*found = true;
			*out = dd_arena_string(ctx->arena, lf_string_make(b.p, b.len));
		}
	}
	return DD_OK;
}

/* The inspect listing of the primary image: the file's brands, the picture's size and depth, its colour and light
   levels, its gain map, and the metadata items attached to it. */
static dd_status heif_structure(heif_ctx* ctx, const heif_model* m, const heif_image* primary, dd_view_u8 exif,
                                lf_rows_draft* rows)
{
	lf_file* f = ctx->f;
	dd_arena* arena = ctx->arena;
	const dd_string none = dd_string_make(NULL, 0);
	const heif_property* ispe = heif_first(m, primary, LF_HEIF_PROP_ISPE);
	const uint32_t int_max = (uint32_t)INT32_MAX;
	const uint32_t displayed_width = primary->width <= int_max ? primary->width : 0;
	const uint32_t displayed_height = primary->height <= int_max ? primary->height : 0;
	const uint32_t ftyp_size = lf_file_be32(f, 0);
	const heif_property* pasp;
	const heif_property* clli;
	const heif_property* mdcv;
	const heif_nclx unset = heif_nclx_default();
	heif_coded_format format;
	bool format_found = false;
	int32_t luma = -1;
	int32_t chroma_depth = -1;
	char formatted[1024]; /* each value is formatted here and copied into the arena at once, cut at 1023 bytes */
	dd_status status;
	size_t i;

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Summary"), (dd_string)DD_STR("heif.summary"), true);
	snprintf(formatted, sizeof formatted, "%" PRIu64 " bytes", f->size);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("File size"),
	                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);

	/* The brands, read from a file type box of at least 16 and at most 4096 bytes, by its 32-bit size. */
	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	if (ftyp_size >= 16 && (uint64_t)ftyp_size <= f->size && ftyp_size <= 4096)
	{
		const dd_view_u8 box = lf_file_copy(f, 0, ftyp_size, arena);
		uint32_t offset;
		size_t brands = 0;
		size_t at = 0;
		uint8_t* compatible;

		if (!lf_file_ok(f))
		{
			return f->failed;
		}

		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Major brand"), lf_string_make(box.p + 8, 4), none, none);
		snprintf(formatted, sizeof formatted, "%" PRIu32, lf_load_be32(box.p + 12));
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Minor version"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);

		for (offset = 16; offset + 4 <= ftyp_size; offset += 4)
		{
			++brands;
		}
		if (brands > 0)
		{
			compatible = (uint8_t*)dd_arena_bytes(arena, brands * 5 - 1).p;
			if (compatible == NULL)
			{
				return DD_LIMIT;
			}
			for (offset = 16, i = 0; offset + 4 <= ftyp_size; offset += 4, ++i)
			{
				if (i != 0)
				{
					compatible[at++] = ' ';
				}
				memcpy(compatible + at, box.p + offset, 4);
				at += 4;
			}
			lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Compatible brands"), lf_string_make(compatible, at),
			                      none, none);
		}
	}

	snprintf(formatted, sizeof formatted, "%zu", m->top_count);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Top level images"),
	                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
	snprintf(formatted, sizeof formatted, "%" PRIu32, m->primary);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Primary item id"),
	                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
	snprintf(formatted, sizeof formatted, "%" PRId32 " x %" PRId32, (int32_t)(ispe != NULL ? ispe->width : 0),
	         (int32_t)(ispe != NULL ? ispe->height : 0));
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Stored size"),
	                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
	snprintf(formatted, sizeof formatted, "%" PRIu32 " x %" PRIu32, displayed_width, displayed_height);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Displayed size"),
	                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);

	status = heif_bits_per_pixel(ctx, m, primary, true, 0, &luma);
	if (status != DD_OK)
	{
		return status;
	}
	status = heif_bits_per_pixel(ctx, m, primary, false, 0, &chroma_depth);
	if (status != DD_OK)
	{
		return status;
	}

	if (luma > 0)
	{
		snprintf(formatted, sizeof formatted, "%" PRId32 " bits", luma);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Luma depth"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
	}
	if (chroma_depth > 0)
	{
		snprintf(formatted, sizeof formatted, "%" PRId32 " bits", chroma_depth);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Chroma depth"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
	}

	status = heif_coded_image_format(ctx, m, primary, 0, &format_found, &format);
	if (status != DD_OK)
	{
		return status;
	}
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Alpha channel"),
	                      heif_has_alpha(m, primary, format_found, &format)
	                          ? (primary->premultiplied ? (dd_string)DD_STR("present, premultiplied")
	                                                    : (dd_string)DD_STR("present"))
	                          : (dd_string)DD_STR("none"),
	                      none, none);

	pasp = heif_first(m, primary, LF_HEIF_PROP_PASP);
	if (pasp != NULL && pasp->h_spacing != pasp->v_spacing)
	{
		snprintf(formatted, sizeof formatted, "%" PRIu32 ":%" PRIu32, pasp->h_spacing, pasp->v_spacing);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Pixel aspect ratio"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
	}

	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Colour profile"),
	                      primary->icc != NULL ? (dd_string)DD_STR("ICC")
	                      : !heif_nclx_equal(&primary->nclx, &unset)
	                          ? (dd_string)DD_STR("nclx (coded primaries and transfer)")
	                          : (dd_string)DD_STR("none"),
	                      none, none);

	/* What the nclx says, as the decoder maps the picture by it where it names PQ or HLG. */
	if (!heif_nclx_equal(&primary->nclx, &unset))
	{
		char primaries[LF_HDR_TEXT_MAX];
		char transfer[LF_HDR_TEXT_MAX];
		char matrix[LF_HDR_TEXT_MAX];
		size_t np = lf_colour_primaries_text((uint32_t)primary->nclx.primaries,
		                                     lf_slice_u8_make((uint8_t*)primaries, sizeof primaries));
		size_t nt = lf_transfer_text((uint32_t)primary->nclx.transfer,
		                             lf_slice_u8_make((uint8_t*)transfer, sizeof transfer));
		size_t nm = lf_matrix_text((uint32_t)primary->nclx.matrix, lf_slice_u8_make((uint8_t*)matrix, sizeof matrix));

		np = np < sizeof primaries ? np : sizeof primaries;
		nt = nt < sizeof transfer ? nt : sizeof transfer;
		nm = nm < sizeof matrix ? nm : sizeof matrix;
		snprintf(formatted, sizeof formatted, "%.*s, %.*s, %.*s, %s range", (int)np, primaries, (int)nt, transfer,
		         (int)nm, matrix, primary->nclx.full_range ? "full" : "limited");
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Colour"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
	}

	clli = heif_first(m, primary, LF_HEIF_PROP_CLLI);
	if (clli != NULL)
	{
		char light[LF_HDR_TEXT_MAX * 2];
		const size_t n = lf_light_level_text((double)clli->max_cll, (double)clli->max_fall,
		                                     lf_slice_u8_make((uint8_t*)light, sizeof light));
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Content light level"),
		                      dd_arena_string(arena, lf_string_make((const uint8_t*)light,
		                                                            n < sizeof light ? n : sizeof light)),
		                      none, none);
	}

	mdcv = heif_first(m, primary, LF_HEIF_PROP_MDCV);
	if (mdcv != NULL)
	{
		char low[LF_HDR_TEXT_MAX];
		char high[LF_HDR_TEXT_MAX];
		size_t nl = lf_nits_text((double)mdcv->mastering_min / 10000.0, lf_slice_u8_make((uint8_t*)low, sizeof low));
		size_t nh = lf_nits_text((double)mdcv->mastering_max / 10000.0, lf_slice_u8_make((uint8_t*)high, sizeof high));

		nl = nl < sizeof low ? nl : sizeof low;
		nh = nh < sizeof high ? nh : sizeof high;
		snprintf(formatted, sizeof formatted, "%.*s to %.*s", (int)nl, low, (int)nh, high);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Mastering display"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
	}

	{
		bool found;
		dd_string gain_map;
		status = heif_gain_map_text(ctx, m, primary, exif, &found, &gain_map);
		if (status != DD_OK)
		{
			return status;
		}
		if (found)
		{
			lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Gain map"), gain_map, none, none);
		}
	}

	snprintf(formatted, sizeof formatted, "%zu", primary->thumbnail_count);
	lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Thumbnails"),
	                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
	if (primary->has_depth)
	{
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Depth images"), (dd_string)DD_STR("1"), none, none);
	}
	if (primary->aux_count != 0)
	{
		snprintf(formatted, sizeof formatted, "%zu", primary->aux_count);
		lf_rows_add_structure(arena, rows, (dd_string)DD_STR("Auxiliary images"),
		                      dd_arena_string(arena, dd_string_cstr(formatted)), none, none);
	}

	lf_rows_add_section(arena, rows, (dd_string)DD_STR("Metadata items"), (dd_string)DD_STR("heif.metadata"), false);

	for (i = 0; i < primary->metadata_count; ++i)
	{
		const uint32_t id = primary->metadata[i];
		const lf_heif_item_entry* entry = heif_item(&m->boxes, id);
		uint8_t type_text[4];
		size_t n;
		uint64_t size = 0;
		dd_string value;
		dd_string name;
		lf_row_draft* row;

		if (entry == NULL)
		{
			continue;
		}

		lf_fourcc_text(entry->type, type_text);
		for (n = 0; n < 4 && type_text[n] != 0; ++n)
		{
		}
		name = lf_string_make(type_text, n);

		heif_check_item_data(&m->boxes, id, &size);

		snprintf(formatted, sizeof formatted, "%" PRIu64 " bytes, item %" PRIu32, size, id);
		value = dd_arena_string(arena, dd_string_cstr(formatted));
		if (entry->content_type.len != 0)
		{
			snprintf(formatted, sizeof formatted, "%.*s, %.*s", (int)entry->content_type.len,
			         (const char*)entry->content_type.p, (int)value.len, (const char*)value.p);
			value = dd_arena_string(arena, dd_string_cstr(formatted));
		}

		row = lf_rows_add(arena, rows, name.len != 0 ? name : (dd_string)DD_STR("unnamed"), value);
		if (row != NULL)
		{
			row->depth = 1;
			snprintf(formatted, sizeof formatted, "heif.metadata.%" PRIu32, id);
			row->id = dd_arena_string(arena, dd_string_cstr(formatted));
		}
	}

	lf_rows_finish_sections(arena, rows);
	return DD_OK;
}

/* Removes what HEIF and JPEG XL put before an Exif block's TIFF header: the four-byte offset to that header, then a
   JPEG "Exif\0\0" signature if one follows it. */
dd_view_u8 lf_strip_exif_offset(dd_view_u8 exif)
{
	if (exif.len >= 4)
	{
		const uint64_t tiff_offset = 4u + (uint64_t)lf_load_be32(exif.p);
		if (tiff_offset <= exif.len)
		{
			exif = lf_view_u8_from(exif, (size_t)tiff_offset);
		}
	}

	if (heif_begins_with(exif, "Exif\0\0", 6))
	{
		exif = lf_view_u8_from(exif, 6);
	}
	return exif;
}

/* Reports a failure of the layout read: the file's own failure when it has one, otherwise the status with the refusal's
   text. */
static dd_status heif_layout_failure(lf_file* f, const heif_ctx* ctx, dd_error* error, dd_status status)
{
	if (!lf_file_ok(f))
	{
		status = f->failed;
	}
	if (error != NULL)
	{
		error->status = status;
		snprintf(error->text, sizeof error->text, "%s", status == DD_MALFORMED && ctx->error != NULL ? ctx->error : "");
	}
	return status;
}

/* The metadata item the layout reports: its size as the scan reads it, and its data when it is read. */
static dd_status heif_take_metadata(heif_ctx* ctx, const heif_model* m, uint32_t id, bool read_data,
                                    lf_heif_metadata_item* out)
{
	dd_status status;

	memset(out, 0, sizeof *out);
	out->id = id;
	heif_check_item_data(&m->boxes, id, &out->size);
	if (read_data)
	{
		bool ok;
		status = heif_metadata_data(ctx, m, id, &ok, &out->data);
		if (status != DD_OK)
		{
			return status;
		}
		out->has_data = ok;
	}
	return DD_OK;
}

dd_status lf_scan_heif(lf_scan_context* context)
{
	lf_file* f = context->file;
	lf_scan_draft* out = context->out;
	heif_ctx ctx;
	heif_boxes boxes;
	heif_model m;
	const heif_image* primary;
	heif_metadata_choice choice;
	dd_status status;
	bool found = false;
	heif_coded_format format;
	uint32_t tone;
	const lf_heif_reference* tone_inputs;
	const uint32_t int_max = (uint32_t)INT32_MAX;
	size_t i;

	memset(&ctx, 0, sizeof ctx);
	memset(&m, 0, sizeof m);
	ctx.f = f;
	ctx.arena = context->scratch;

	status = heif_read_boxes(&ctx, &boxes);
	if (status == DD_OK)
	{
		status = heif_interpret(&ctx, &boxes, &m);
	}
	if (status != DD_OK)
	{
		if (!lf_file_ok(f))
		{
			return f->failed;
		}
		if (status == DD_MALFORMED && ctx.error != NULL)
		{
			out->error_text = dd_string_cstr(ctx.error);
		}
		return status;
	}

	/* heif_interpret succeeds only for a file whose primary image is in its model. */
	primary = heif_find_image_const(&m, m.primary);
	LF_CHECK(primary != NULL);

	/* libheif reports a size that does not fit an int as zero. */
	out->width = primary->width <= int_max ? primary->width : 0;
	out->height = primary->height <= int_max ? primary->height : 0;

	status = heif_coded_image_format(&ctx, &m, primary, 0, &found, &format);
	if (status != DD_OK)
	{
		return status;
	}
	if (found)
	{
		const char* name = heif_pixel_format_name(&format);
		out->pixel_format = name != NULL ? dd_string_cstr(name) : lf_string_make(NULL, 0);
		out->picture = heif_picture_of(&format, heif_has_alpha(&m, primary, true, &format));
	}

	out->container_transform = false;
	for (i = 0; i < primary->property_count; ++i)
	{
		const uint32_t type = heif_prop(&m, primary->properties[i])->type;
		if (type == LF_HEIF_PROP_IROT || type == LF_HEIF_PROP_IMIR)
		{
			out->container_transform = true;
		}
	}
	out->animated = m.boxes.found_moov;

	choice = heif_choose_metadata(&m, primary);

	if (choice.has_exif)
	{
		bool ok;
		dd_view_u8 data;
		status = heif_metadata_data(&ctx, &m, choice.exif, &ok, &data);
		if (status != DD_OK)
		{
			return status;
		}
		if (ok)
		{
			out->exif = lf_strip_exif_offset(data);
			heif_locate_item(out, LF_PART_EXIF, &m.boxes, choice.exif, data, out->exif);
		}
	}

	if (choice.has_iptc)
	{
		bool ok;
		dd_view_u8 data;
		status = heif_metadata_data(&ctx, &m, choice.iptc, &ok, &data);
		if (status != DD_OK)
		{
			return status;
		}
		if (ok)
		{
			out->iptc = data;
			heif_locate_item(out, LF_PART_IPTC, &m.boxes, choice.iptc, data, data);
		}
	}

	if (choice.has_xmp)
	{
		bool ok;
		dd_view_u8 data;
		status = heif_metadata_data(&ctx, &m, choice.xmp, &ok, &data);
		if (status != DD_OK)
		{
			return status;
		}
		if (ok)
		{
			out->xmp = data;
			heif_locate_item(out, LF_PART_XMP, &m.boxes, choice.xmp, data, data);
		}
	}

	if (primary->icc != NULL && primary->icc->icc.len != 0 && primary->icc->icc.len <= LF_HEIF_MAX_METADATA_BLOCK)
	{
		out->icc = primary->icc->icc;
		lf_scan_locate_stored(out, LF_PART_ICC, primary->icc->icc_offset, primary->icc->icc.len);
	}

	/* The nclx libheif hands decode_heif, which maps the picture by it when it names PQ or HLG. */
	{
		lf_hdr_transfer transfer;
		out->hdr = lf_hdr_transfer_of((uint32_t)primary->nclx.transfer, &transfer);
	}
	if (primary->nclx.primaries <= 0xFF)
	{
		out->colour_primaries = (uint8_t)primary->nclx.primaries;
	}
	if (primary->nclx.transfer <= 0xFF)
	{
		out->colour_transfer = (uint8_t)primary->nclx.transfer;
	}

	/* Read from the items alone, which the scan has already: an index scan reads no item to say so. */
	out->gain_map = heif_tone_map_item(&m, &tone, &tone_inputs) || heif_apple_gain_map(&m, primary) != NULL;

	if (context->intent == LF_SCAN_INTENT_INSPECT)
	{
		status = heif_structure(&ctx, &m, primary, out->exif, &out->structure);
		if (status != DD_OK)
		{
			return status;
		}
	}

	out->success = out->width != 0 && out->height != 0;

	if (!lf_file_ok(f))
	{
		return f->failed;
	}
	if (context->scratch->failed)
	{
		return DD_LIMIT;
	}
	return DD_OK;
}

/* The XMP packet of a HEIF file, as the scan takes it: readable is false when the packet is there but its data cannot
   be read whole. */
dd_status lf_heif_packet(lf_file* f, dd_arena* scratch, dd_view_u8* packet, bool* readable)
{
	heif_ctx ctx;
	heif_boxes boxes;
	heif_model m;
	heif_metadata_choice choice;
	const heif_image* primary;
	dd_status status;

	*packet = lf_view_u8_make(NULL, 0);
	*readable = false;

	memset(&ctx, 0, sizeof ctx);
	memset(&m, 0, sizeof m);
	ctx.f = f;
	ctx.arena = scratch;

	status = heif_read_boxes(&ctx, &boxes);
	if (status == DD_OK)
	{
		status = heif_interpret(&ctx, &boxes, &m);
	}
	if (status != DD_OK)
	{
		return lf_file_ok(f) ? status : f->failed;
	}

	/* heif_interpret succeeds only for a file whose primary image is in its model. */
	primary = heif_find_image_const(&m, m.primary);
	LF_CHECK(primary != NULL);
	choice = heif_choose_metadata(&m, primary);
	if (!choice.has_xmp)
	{
		*readable = true;
		return DD_OK;
	}

	{
		bool ok;
		status = heif_metadata_data(&ctx, &m, choice.xmp, &ok, packet);
		if (status != DD_OK)
		{
			return status;
		}
		if (!ok)
		{
			return lf_file_ok(f) ? DD_OK : f->failed;
		}
		*readable = true;
	}
	return lf_file_ok(f) ? DD_OK : f->failed;
}

/* The location an item has in a layout, or null when it has none. */
const lf_heif_location* lf_heif_location_of(const lf_heif_layout* layout, uint32_t id)
{
	size_t i;

	for (i = 0; i < layout->location_count; ++i)
	{
		if (layout->locations[i].item == id)
		{
			return &layout->locations[i];
		}
	}
	return NULL;
}

/* The entry an item has in a layout's item information, or null when it has none. The items are sorted by id. */
const lf_heif_item_entry* lf_heif_item_of(const lf_heif_layout* layout, uint32_t id)
{
	size_t lo = 0;
	size_t hi = layout->item_count;

	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (layout->items[mid].id == id)
		{
			return &layout->items[mid];
		}
		if (layout->items[mid].id < id)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return NULL;
}

/* The file as the scan reads it, into out, its arrays in arena: what a writer needs of a file the scan reads whole. */
dd_status lf_heif_read_layout(lf_file* f, dd_arena* arena, lf_heif_layout* out, dd_error* error)
{
	heif_ctx ctx;
	heif_boxes boxes;
	heif_model m;
	const heif_image* primary;
	heif_metadata_choice choice;
	dd_status status;

	memset(out, 0, sizeof *out);
	memset(&ctx, 0, sizeof ctx);
	memset(&m, 0, sizeof m);
	ctx.f = f;
	ctx.arena = arena;

	status = heif_read_boxes(&ctx, &boxes);
	if (status == DD_OK)
	{
		status = heif_interpret(&ctx, &boxes, &m);
	}
	if (status != DD_OK)
	{
		return heif_layout_failure(f, &ctx, error, status);
	}

	out->file_size = boxes.file_size;
	out->boxes = boxes.top_level;
	out->box_count = boxes.top_count;
	out->cut = boxes.cut;
	out->movie = boxes.found_moov;
	out->meta = boxes.meta_box;
	out->meta_payload = boxes.meta;
	out->children = boxes.meta_children;
	out->child_count = boxes.meta_child_count;
	out->has_iloc_child = boxes.has_iloc_child;
	out->iloc_child = boxes.iloc_child;
	out->has_iinf_child = boxes.has_iinf_child;
	out->iinf_child = boxes.iinf_child;
	out->has_iref_child = boxes.has_iref_child;
	out->iref_child = boxes.iref_child;
	out->locations_format = boxes.locations_format;
	out->locations = boxes.locations;
	out->location_count = boxes.location_count;
	out->iinf_version = boxes.iinf_version;
	out->iinf_entries_end = boxes.iinf_entries_end;
	out->iref_version = boxes.iref_version;
	out->references = boxes.references;
	out->reference_count = boxes.reference_count;
	out->items = boxes.items;
	out->item_count = boxes.item_count;
	out->has_idat_data = boxes.has_idat;
	out->idat_data = boxes.has_idat ? boxes.idat.data_offset : 0;
	out->primary = m.primary;
	out->largest_id = boxes.largest_id;

	/* heif_interpret succeeds only for a file whose primary image is in its model. */
	primary = heif_find_image_const(&m, m.primary);
	LF_CHECK(primary != NULL);
	choice = heif_choose_metadata(&m, primary);
	if (choice.has_exif)
	{
		status = heif_take_metadata(&ctx, &m, choice.exif, true, &out->exif);
		if (status != DD_OK)
		{
			return heif_layout_failure(f, &ctx, error, status);
		}
		out->has_exif = true;
	}
	if (choice.has_xmp)
	{
		status = heif_take_metadata(&ctx, &m, choice.xmp, false, &out->xmp);
		if (status != DD_OK)
		{
			return heif_layout_failure(f, &ctx, error, status);
		}
		out->has_xmp = true;
	}

	if (!lf_file_ok(f))
	{
		return heif_layout_failure(f, &ctx, error, f->failed);
	}
	if (arena->failed)
	{
		return heif_layout_failure(f, &ctx, error, DD_LIMIT);
	}
	if (error != NULL)
	{
		error->status = DD_OK;
		error->text[0] = '\0';
	}
	return DD_OK;
}
