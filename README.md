# libfiles

[![CI](https://github.com/ZacWalk/libfiles/actions/workflows/ci.yml/badge.svg)](https://github.com/ZacWalk/libfiles/actions/workflows/ci.yml)

A C++23 library for reading and updating media files: fast metadata scans, XMP,
EXIF and IPTC, still-image decoding and encoding, camera raw, and safe metadata
updates to images, audio and video. It uses only the standard library and the
codecs it fetches - no OS or UI dependency. The application supplies a
positional stream and receives pixels in its own memory.

libfiles is the file layer of [Diffractor](https://github.com/ZacWalk/diffractor)
and [ImageWalker](https://github.com/ZacWalk/imagewalker), so a fix to a format
lands in both; [fast-draw](https://github.com/ZacWalk/fast-draw) and
[zpilot](https://github.com/ZacWalk/zpilot) use its PNG encoder.

## What it covers

Stills - JPEG, PNG, WebP, GIF, TIFF, PSD, BMP, HEIF and AVIF, JPEG XL, PCX, WPG
and camera raw - and recordings - MP4 and QuickTime, Matroska and WebM, AVI,
WAV, AIFF, ASF, MPEG audio, FLAC, Ogg, FLV and MPEG transport and program
streams. [docs/design.md](docs/design.md#what-each-format-is-read-and-written-as)
says what each operation does with each format.

| Header | What it does |
|---|---|
| [identify.h](include/libfiles/identify.h) | Names a file from its first bytes; what each operation can do with each format, and `supports()`, what this build does |
| [result.h](include/libfiles/result.h) | `error`, `describe()` and `result<T>`: how a call says it failed |
| [pixels.h](include/libfiles/pixels.h) | `pixel_format`, the `pixel_buffer` a decoder writes and the `image_view` an encoder reads - libmug's view, member for member |
| `version.h` | Generated: `LIBFILES_VERSION_*`, and `LIBFILES_HAS_*` for each codec the build holds |
| [scan.h](include/libfiles/scan.h) | Metadata scans of stills: size, picture format, orientation, metadata blocks, thumbnails |
| [media.h](include/libfiles/media.h) | Audio and video scans: streams, duration, tags, XMP and cover art, without decoding |
| [properties.h](include/libfiles/properties.h) | What an organizer files by - title, people, dates, rating, place - reconciled across every block holding it |
| [types.h](include/libfiles/types.h) | The shared values: dates, ratings, places, picture formats, orientation, embedded images |
| [xmp.h](include/libfiles/xmp.h) | XMP packets and sidecars - parse, query, edit, iterate, serialize - as Adobe's XMP Toolkit does |
| [exif.h](include/libfiles/exif.h), [exif_listing.h](include/libfiles/exif_listing.h) | EXIF from any container: read, write a fresh block, patch numbers in place, list every entry with maker notes |
| [iptc.h](include/libfiles/iptc.h) | IPTC-IIM: the fields an organizer files, and a listing of every dataset |
| [icc.h](include/libfiles/icc.h) | ICC profiles from any container: listing one's name, gamut, curve, white point, header and tags; mapping its colours to sRGB, and an edit back |
| [write.h](include/libfiles/write.h) | Metadata updates: XMP, with EXIF, IPTC and container tags reconciled, and a turn written where HEIF and JPEG XL keep one |
| [decode.h](include/libfiles/decode.h) | Decoding into caller memory as BGRX, BGRA or NV12, reduced while decoding; sixteen bits, an HDR signal and a HEIF's gain map for a caller that takes them |
| [hdr.h](include/libfiles/hdr.h) | HDR HEIF, AVIF, JPEG XL and PNG, and gain maps in JPEG, HEIF and AVIF: mapping to SDR, carrying an SDR edit back, making a gain map, ISO 21496-1 metadata, Apple's gain map |
| [document.h](include/libfiles/document.h) | Native documents - BMP, GIF, JPEG, PNG, TIFF, PCX, PSD, WPG - with palettes, packed and grayscale storage, pages and frames |
| [encode.h](include/libfiles/encode.h) | Encoding BMP, GIF, JPEG, PNG, TIFF, WebP, JPEG XL and AVIF with metadata, an HDR description and an AVIF's gain map; native documents; lossless JPEG transforms; JPEG to JPEG XL and back; how a WebP or JPEG XL was compressed |
| [raw.h](include/libfiles/raw.h) | Camera raw as LibRaw and the DNG SDK read it: the largest preview or the developed raw data, scan and listing, by path or through a stream |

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
whenever `LIBFILES_PNG` is `ON`, `libfiles::png` compiles only `encode_png`,
`pixels`, `result` and its private libpng/zlib-ng dependencies (`libfiles::libpng`
remains the raw libpng codec target). With `EXCLUDE_FROM_ALL`, linking
`libfiles::png` avoids building the rest of `libfiles` and the other codecs
without having to toggle every other `LIBFILES_*` option off.

No call throws for a malformed file, a failing stream or codec, or a request it
cannot meet: only `std::bad_alloc` escapes, and what the application's own
stream, sink or callbacks throw. A call answering one thing answers a
`libfiles::result<T>` - the value, or an `error` and a message; one answering
several - a decode, a scan, a plan - answers a struct whose flags and `error`
say what happened ([conventions](docs/design.md#the-apis-conventions)).

Reading goes through a `libfiles::stream` the application implements over its
own file handle, or straight from memory:

```cpp
#include "libfiles/scan.h"
#include "libfiles/properties.h"
#include "libfiles/exif.h"

libfiles::reader r(my_stream);                 // or libfiles::reader r(bytes);
const auto info = libfiles::scan(r);           // never throws for malformed input
// info.width, info.height, info.picture (chroma, bit depth, alpha; name() such as "yuv420 10bit"),
// info.orientation, info.container_transform, info.animated, info.hdr, info.gain_map, info.colour_primaries,
// info.colour_transfer, info.metadata.exif / xmp / iptc / icc / photoshop, and libfiles::thumbnails(info)

const auto p = libfiles::read_properties(info); // reuse the still scan; also accepts a media scan or a reader
// p.values.title, p.values.artist, p.values.keywords, ...; p.code and p.diagnostic distinguish a failure

const auto exif = libfiles::read_exif(info.metadata.exif);
// exif.camera_make, exif.lens, exif.f_number, exif.exposure_time, exif.original.text,
// exif.latitude, exif.rating, exif.orientation, ...
```

Decoding writes into memory the application provides:

```cpp
#include "libfiles/decode.h"

struct my_sink final : libfiles::image_sink
{
    // Rows for frame.width by frame.height pixels in frame.format - a texture's staging memory, a
    // bitmap - or {} to refuse. frame also tells the source's size, the reduction, the memory the
    // decoder holds besides, and the EXIF orientation.
    libfiles::pixel_buffer allocate(const libfiles::frame_info& frame) override;
    bool cancelled() override;   // optional, polled between rows
};

libfiles::decoder decoder;                        // one per thread, reused: keeps libjpeg's state
my_sink sink;
const auto decoded = decoder.decode(r, sink, {.target_width = 256, .target_height = 256, .allow_nv12 = true});
// decoded.success, or decoded.refused, decoded.cancelled, decoded.truncated and decoded.error
```

XMP reads and edits like Adobe's toolkit:

```cpp
#include "libfiles/xmp.h"

libfiles::xmp::meta meta;
meta.parse(packet);   // a malformed packet keeps what precedes its first fault

std::string title;
meta.get_localized_text(libfiles::xmp::ns::dc, "title", "", "x-default", nullptr, &title);
meta.set_property_int(libfiles::xmp::ns::xmp, "Rating", 4);   // false where the toolkit would throw
const auto sidecar = meta.serialize({.omit_packet_wrapper = true});
// *sidecar, or sidecar.message(): an edit that failed is kept in meta.status(), and the packet not written
```

Encoding reads a view of the application's pixels:

```cpp
#include "libfiles/encode.h"

libfiles::image_view view{pixels, stride, width, height, libfiles::pixel_format::bgra8};
view.orientation = 6;                             // written as the file's EXIF orientation
if (const auto png = libfiles::encode_png(view, {}))
    save(png->data);
else
    log(png.message());                           // unsupported, invalid_argument or codec_failed, and why
```

## Building and testing

MSVC on Windows, GCC on Linux and Clang on macOS, for x64, x86 and ARM64. The
repo's `dd` wrappers (`.\dd.ps1` on Windows, `./dd` on Linux/macOS) drive CMake
and CTest through `CMakePresets.json`:

```pwsh
.\dd.ps1 build            # Debug and Release (./dd build on Linux/macOS)
.\dd.ps1 test             # the libfiles suite in both
```

Each codec is optional and on by default, fetched from upstream at its pin in
[cmake/dd-dependencies.json](cmake/dd-dependencies.json) and built unmodified by
libfiles' own recipe in `cmake/`. An application links the codec targets too, so
it has one copy of each. The CRT is the consumer's choice.
[docs/design.md](docs/design.md#codecs) lists the options and targets, how each
codec is configured, and what SIMD each builds for x64, x86 and ARM64.

To build the first-party fuzz target (`tests/fuzz_libfiles.cpp`, exercising
`identify`, `scan`, `scan_media`, bounded `decode`, and the EXIF/IPTC/XMP/ICC
parsers), configure with `-DLIBFILES_BUILD_FUZZER=ON` (links `-fsanitize=fuzzer`
under Clang, or builds a standalone corpus runner on other toolchains).

## Documentation

- [docs/design.md](docs/design.md) - how libfiles is layered, how each format is
  read, written and decoded, and where it differs on purpose from the XMP
  Toolkit, FFmpeg, libheif and libjxl.
- [AGENTS.md](AGENTS.md) - rules for contributors and coding agents.

## Licence

MPL-2.0; see [LICENSE](LICENSE). A program that links libfiles statically may be
under any licence. Changes to libfiles' own files stay under the MPL-2.0, and
anyone distributing a program that includes libfiles must tell its recipients
where to get libfiles' source code. Each fetched codec keeps its own licence and
notices.

These files keep the LGPL of the code they were ported from, as
LGPL-2.1-or-later ([licences/LGPL-2.1.txt](licences/LGPL-2.1.txt)):

- `src/libexif_*`, the loading rules in `src/exif_listing.cpp`, and
  `tools/port_libexif.py`, which writes the `libexif_*` files, derive from
  [libexif](https://github.com/libexif/libexif), Copyright (c) 2001-2022 Lutz
  Mueller and the libexif contributors, LGPL-2.0-or-later.
- `src/iptc.cpp` holds [libiptcdata](https://github.com/ianw/libiptcdata)'s IPTC
  dataset table, Copyright (c) 2005 David Moore, LGPL-2.0-or-later.

The linker brings them into a program that lists EXIF or reads IPTC; anyone
distributing such a program must also let its users relink it with modified
versions of those files (LGPL-2.1 section 6).
