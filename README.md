# libfiles

[![CI](https://github.com/ZacWalk/libfiles/actions/workflows/ci.yml/badge.svg)](https://github.com/ZacWalk/libfiles/actions/workflows/ci.yml)

A C17 library for reading and updating media files: fast metadata scans, XMP,
EXIF and IPTC, still-image decoding and encoding, camera raw, and safe metadata
updates to images, audio and video. It uses only the C runtime and the codecs it
fetches - no OS or UI dependency - and the workspace's shared vocabulary,
[dd.h](include/dd.h). The application supplies a `dd_file_reader` over its own
file, its own allocator and scratch, and receives pixels in its own memory:
libfiles' own code never allocates behind the caller's back.

libfiles is the file layer of [Diffractor](../diffractor/README.md) and
[ImageWalker](../imagewalker/README.md), so a fix to a format lands in both;
[fast-draw](../fast-draw/README.md) and [zpilot](../zpilot/README.md) use its PNG
encoder.

## What it covers

Stills - JPEG, PNG, WebP, GIF, TIFF, PSD, BMP, HEIF and AVIF, JPEG XL, PCX, WPG
and camera raw - and recordings - MP4 and QuickTime, Matroska and WebM, AVI,
WAV, AIFF, ASF, MPEG audio, FLAC, Ogg, FLV and MPEG transport and program
streams. [docs/design.md](docs/design.md#what-each-format-is-read-and-written-as)
says what each operation does with each format.

| Header | What it does |
|---|---|
| [dd.h](include/dd.h) | The workspace's shared definitions: views, strings, `dd_status` and `dd_error`, allocators, arenas, packed blocks (`dd_pack`), file readers and writers, image views and slices |
| [identify.h](include/libfiles/identify.h) | Names a file from its first bytes; what each operation can do with each format, and what this build does |
| [base.h](include/libfiles/base.h), [result.h](include/libfiles/result.h) | Ref lists into a block, and the error record a block carries |
| [pixels.h](include/libfiles/pixels.h) | Checks of the `dd_image_view` an encoder reads and the `dd_image_slice` a decoder writes |
| `version.h` | Generated: `LF_VERSION_*`, and `LF_HAS_*` - 0 or 1 - for each codec the build holds |
| [scan.h](include/libfiles/scan.h) | The scan: a fixed record of what a file is - size, format, orientation, dates, camera, rating, a recording's streams and duration - with locators of its metadata blocks and thumbnails, read into the caller's buffer; a packed scan holding every part; a folder at a time |
| [media.h](include/libfiles/media.h) | Audio and video scans in full: streams, duration, tags, XMP and cover art, without decoding |
| [properties.h](include/libfiles/properties.h) | What an organizer files by - title, people, dates, rating, place - reconciled across every block holding it |
| [types.h](include/libfiles/types.h) | The shared values: dates, ratings, places, picture formats, orientation, embedded images, structure rows |
| [xmp.h](include/libfiles/xmp.h) | XMP packets and sidecars - parse, query, edit, iterate, serialize - as Adobe's XMP Toolkit does, each packet an instance with schemas of its own |
| [exif.h](include/libfiles/exif.h), [exif_listing.h](include/libfiles/exif_listing.h) | EXIF from any container: read, write a fresh block, patch numbers in place, list every entry with maker notes |
| [iptc.h](include/libfiles/iptc.h) | IPTC-IIM: the fields an organizer files, and a listing of every dataset |
| [icc.h](include/libfiles/icc.h) | ICC profiles from any container: listing one's name, gamut, curve, white point, header and tags; mapping its colours to sRGB, and an edit back |
| [write.h](include/libfiles/write.h) | Metadata updates: XMP, with EXIF, IPTC and container tags reconciled, and a turn written where HEIF and JPEG XL keep one |
| [decode.h](include/libfiles/decode.h) | Decoding into caller memory as BGRX, BGRA or NV12, reduced while decoding; sixteen bits, an HDR signal and a HEIF's gain map for a caller that takes them |
| [hdr.h](include/libfiles/hdr.h) | HDR HEIF, AVIF, JPEG XL and PNG, and gain maps in JPEG, HEIF and AVIF: mapping to SDR, carrying an SDR edit back, making a gain map, ISO 21496-1 metadata, Apple's gain map |
| [document.h](include/libfiles/document.h) | Native documents - BMP, GIF, JPEG, PNG, TIFF, PCX, PSD, WPG - with palettes, packed and grayscale storage, pages and frames |
| [encode.h](include/libfiles/encode.h) | Encoding BMP, GIF, JPEG, PNG, TIFF, WebP, JPEG XL and AVIF with metadata, an HDR description and an AVIF's gain map; native documents; lossless JPEG transforms; JPEG to JPEG XL and back; how a WebP or JPEG XL is compressed |
| [raw.h](include/libfiles/raw.h) | Camera raw as LibRaw and the DNG SDK read it: the largest preview or the developed raw data, scan and listing, through the reader the application gives it |

## Using it

```cmake
include(FetchContent)
FetchContent_Declare(libfiles
    GIT_REPOSITORY https://github.com/ZacWalk/libfiles.git
    GIT_TAG        <commit>)
FetchContent_MakeAvailable(libfiles)
target_link_libraries(app PRIVATE libfiles::libfiles)
```

`FETCHCONTENT_SOURCE_DIR_LIBFILES` set to a local checkout builds it in place of
the pinned commit.

Consumers that only encode PNGs (such as fast-draw and zpilot) can link the
lightweight `libfiles::png` target instead of `libfiles::libfiles`. Built
whenever `LIBFILES_PNG` is `ON`, `libfiles::png` compiles only `encode_png.c`,
`pixels.c`, `codec_memory.c` and `lf_base.c`, and links libpng and zlib-ng
privately (`libfiles::libpng` is libpng itself). With `EXCLUDE_FROM_ALL`, linking
`libfiles::png` avoids building the rest of `libfiles` and the other codecs
without having to toggle every other `LIBFILES_*` option off.

No call aborts for a malformed file, a failing reader or codec, or a request it
cannot meet: each returns a `dd_status` (`DD_OK` is zero), and where the caller
passes a `dd_error`, that holds the status and a message for a log. What a file
holds is never the call's failure: a scan of a malformed file is a record whose
status says why. A result's memory is always the caller's, in one of three shapes
([conventions](docs/design.md#the-apis-conventions)): a fixed record the caller
holds (`lf_scan_record`), the caller's buffer sized by a locator or a first call
(`lf_read_part`, `lf_make_exif`), or one packed block through a `dd_pack` - the
caller's buffer when it fits, else its allocator, freed with `dd_block_free` - for
results whose size the file does not state. Scratch is a `dd_arena` the caller
passes - fixed over its own memory, or growing from its allocator - restored before
the call returns.

```c
#include "dd.h"
#include "libfiles/scan.h"

dd_view_file view = {bytes};                        // or a dd_file_reader over the application's own file
dd_file_reader file = dd_view_file_reader(&view);

dd_arena scratch;
dd_arena_init_growable(&scratch, &my_allocator, 0);

lf_scan_record record;                               // a fixed record: no allocation, nothing to free
if (lf_scan(&file, NULL, &scratch, &record, NULL) == DD_OK)    // never fails for a malformed file
{
	// record.status, record.width, record.height, record.orientation, record.rating, record.duration,
	// lf_short_text_string(&record.camera_make), lf_scan_has(&record, LF_SCAN_HAS_LOCATION) ...

	const lf_locator* exif = &record.parts[LF_PART_EXIF];
	if (lf_locator_stored(exif))                    // the block as the file stores it: read it into a buffer of its size
	{
		uint8_t* block = my_buffer(exif->stored);
		lf_read_part(&file, exif, dd_slice_u8_make(block, exif->stored), NULL, NULL);
	}
	// a compressed, split or derived part (lf_locator_present but not stored) comes from lf_scan_pack
}

// Every part at once - expanded, joined and derived - in one block, for a source that cannot be read again.
dd_pack pack = dd_pack_alloc(&my_allocator);
const lf_scan_parts* parts = NULL;
if (lf_scan_pack(&file, NULL, &scratch, &pack, &parts, NULL) == DD_OK)
{
	dd_view_u8 xmp = lf_scan_parts_bytes(parts, LF_PART_XMP);
	dd_block_free(&parts->block, &my_allocator);
}
dd_arena_free(&scratch);
```

A folder is scanned with `lf_scan_folder`: N records in the caller's array, the
files opened through an `lf_scan_source` the caller gives, optionally on a
`dd_dispatch`'s workers - one arena each - with `dd_progress` between batches.

Decoding writes into memory the application provides, through an `lf_image_sink`
whose `allocate` answers a `dd_image_slice` for the frame:

```c
#include "libfiles/decode.h"

static dd_image_slice allocate(void* ctx, const lf_frame_info* frame)
{
	return my_slice_for(ctx, frame->width, frame->height, frame->format);   // empty pixels refuse it
}

lf_image_sink sink = {&my_surface, NULL, allocate, NULL, NULL};
lf_decode_options options = lf_decode_options_default();
options.target_width = 256;
options.target_height = 256;

lf_decode_outcome outcome;
if (lf_decode(&file, &options, &my_allocator, NULL, &sink, &outcome, NULL) == DD_OK)
{
	// written, perhaps truncated
}
```

XMP reads and edits like Adobe's toolkit; a packet is an instance made from the
caller's allocator, with schemas of its own:

```c
#include "libfiles/xmp.h"

lf_xmp_meta* meta = NULL;
lf_xmp_meta_create(&my_allocator, &meta);
lf_xmp_meta_parse(meta, dd_string_make(packet, packet_length));   // a malformed packet keeps what precedes its first fault

dd_string title = {0};
lf_xmp_get_localized_text(meta, LF_XMP_NS_DC, dd_string_cstr("title"), dd_string_cstr(""), dd_string_cstr("x-default"),
                          NULL, &title, NULL);
lf_xmp_set_property_int(meta, LF_XMP_NS_XMP, dd_string_cstr("Rating"), 4, 0);   // false where the toolkit would throw

lf_xmp_serialize_options sidecar_options = {0};
sidecar_options.omit_packet_wrapper = true;
dd_pack pack = dd_pack_alloc(&my_allocator);
const lf_xmp_text* sidecar = NULL;
if (lf_xmp_serialize(meta, &sidecar_options, &scratch, &pack, &sidecar, NULL) == DD_OK)
{
	// dd_block_bytes(&sidecar->block, sidecar->text) is the sidecar
	dd_block_free(&sidecar->block, &my_allocator);
}
lf_xmp_meta_destroy(meta, &my_allocator);
```

Encoding reads a `dd_image_view` of the application's pixels and writes through a
`dd_file_writer`:

```c
#include "libfiles/encode.h"

dd_image_view view = {0};
view.pixels = pixels;
view.stride = stride;
view.width = width;
view.height = height;
view.format = DD_PIXEL_BGRA8;
view.orientation = DD_ORIENTATION_RIGHT_TOP;                 // written as the file's EXIF orientation

dd_memory_file png;
dd_memory_file_growable(&png, &arena);
dd_file_writer out = dd_memory_file_writer(&png);
dd_error error = {0};
if (lf_encode_png(&view, NULL, &my_allocator, &scratch, &out, NULL, &error) != DD_OK)
{
	log(dd_status_name(error.status), error.text);
}
```

Metadata is updated by a plan, then applied. `lf_plan_update` reads the file's
structure and plans source ranges replaced - the XMP packet, and each legacy
field where the format keeps it - its replacements living in an arena the caller
passes. A plan that moves nothing is patched where the file lies
(`lf_write_in_place`, through a `dd_file_writer` over the same file); any other is
written in one pass to a destination the caller staged (`lf_write_updated`). Both
refuse, with `DD_CHANGED` and nothing written, a file that is not the one the plan
describes:

```c
#include "libfiles/write.h"

lf_metadata_update update = {0};
update.xmp = meta;                                   // the packet, or null to leave the file's as it is
update.legacy.has_title = true;
update.legacy.title = dd_string_cstr("Harbour");

lf_write_plan plan;
if (lf_plan_update(&file, &update, &my_allocator, &scratch, &arena, &plan, NULL) == DD_OK)
{
	dd_status written = lf_write_plan_patchable(&plan)
	                        ? lf_write_in_place(&file, &same_file_writer, &plan, NULL)
	                        : lf_write_updated(&file, &plan, &my_allocator, &scratch, &staged_writer, NULL);
}
```

Native documents (`document.h`) keep what an editor keeps - palettes, packed
indices, grayscale storage, frames and pages - through an `lf_document_sink`, and
`lf_encode_document` writes them back without flattening. Camera raw (`raw.h`) is
read by LibRaw and the DNG SDK behind a fenced adapter: `lf_scan_raw` packs its
scan and listing, and `lf_load_raw` gives its largest preview or its raw data to a
sink as a decode does.


## Building and testing

MSVC on Windows, GCC on Linux and Clang on macOS, for x64, x86 and ARM64. The
library is C17 (`C_STANDARD 17`, no extensions), built with
[dd's warnings](../dd/docs/c.md#warnings) as errors through `cmake/dd-c.cmake`;
only its two fenced C++ adapters - `src/dng_xmp_sdk.cpp` and
`src/raw_libraw.cpp`, which catch every exception before they return - are C++,
built apart. The tests are C, but for two fenced C++ files that call LibRaw and
the DNG SDK as references, on the workspace's runner `tests/dd_test.h`: one CTest
test a suite, headless, with `--data` at its fixtures - libheif's examples and
the DNG SDK's samples for the suites that read those, or `tests/data`, where a
fixture of libfiles' own goes. A suite with neither runs without `--data`, and a
case that asks for a fixture skips. Every public header is compiled alone as C
and as C++. The repo's `dd` wrappers
(`.\dd.ps1` on Windows, `./dd` on Linux/macOS) drive CMake and CTest through
`CMakePresets.json`:

```pwsh
.\dd.ps1 build            # Debug and Release (./dd build on Linux/macOS)
.\dd.ps1 test             # the libfiles suite in both
.\dd.ps1 asan             # isolated sanitizer Debug build and CTest (./dd asan on Linux/macOS)
```

The sanitizer preset writes to `build/<platform>/asan` and instruments libfiles,
its pinned codecs and its tests together. MSVC uses ASan; GCC also enables
fatal UBSan; macOS Clang uses ASan. Extra arguments go to CTest.

Each codec is optional and on by default, fetched from upstream at its pin in
[cmake/dd-dependencies.json](cmake/dd-dependencies.json) and built unmodified by
libfiles' own recipe in `cmake/`. An application links the codec targets too, so
it has one copy of each. The CRT is the consumer's choice.
[docs/design.md](docs/design.md#codecs) lists the options and targets, how each
codec is configured, and what SIMD each builds for x64, x86 and ARM64.

To build the first-party fuzz target (`tests/fuzz_libfiles.c`, exercising
`identify`, the scan with each part it locates read back, the packed scan,
properties, `lf_scan_media`, bounded image and TIFF/PSD document decodes,
LibRaw scans of TIFF-family and X3F inputs, and the
EXIF/IPTC/XMP/ICC parsers, with a tally that must be empty after each input),
configure with `-DLIBFILES_BUILD_FUZZER=ON` (links `-fsanitize=fuzzer` under
Clang, or builds a standalone corpus runner, `tests/fuzz_standalone_main.c`, on
other toolchains). The Windows ASan preset replays fixed HEIC and DNG samples
with the standalone runner. It prints each path to stderr before reading it,
so the last `RUN` line identifies the file being processed if the run stops.

## Documentation

- [docs/design.md](docs/design.md) - libfiles' parts, who owns its data, its
  threads and the API's conventions; what each format is read and written as,
  the scan, properties, updates, decoding, the codecs and XMP; and where it
  differs on purpose from the XMP Toolkit, libheif and libjxl.
- [AGENTS.md](AGENTS.md) - rules for contributors and coding agents.

## Licence

MPL-2.0; see [LICENSE](LICENSE). A program that links libfiles statically may be
under any licence. Changes to libfiles' own files stay under the MPL-2.0, and
anyone distributing a program that includes libfiles must tell its recipients
where to get libfiles' source code. Each fetched codec keeps its own licence and
notices.

These files keep the LGPL of the code they were ported from, as
LGPL-2.1-or-later ([licences/LGPL-2.1.txt](licences/LGPL-2.1.txt)):

- `src/libexif_*`, the loading rules in `src/exif_listing.c`, and
  `tools/port_libexif.py`, which writes the `libexif_*` files, derive from
  [libexif](https://github.com/libexif/libexif), Copyright (c) 2001-2022 Lutz
  Mueller and the libexif contributors, LGPL-2.0-or-later.
- `src/iptc.c` holds [libiptcdata](https://github.com/ianw/libiptcdata)'s IPTC
  dataset table, Copyright (c) 2005 David Moore, LGPL-2.0-or-later.

The linker brings them into a program that lists EXIF or reads IPTC; anyone
distributing such a program must also let its users relink it with modified
versions of those files (LGPL-2.1 section 6).
