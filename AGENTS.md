# libfiles — agent instructions

[README.md](README.md): what libfiles covers, how to build and use it.
[docs/design.md](docs/design.md): how each format is read, written and decoded -
read the section for the format you change. The headers in `include/libfiles/`
own the exact contracts; each source file's opening `// Purpose:` comment owns
its own rules.

## Non-negotiables

- **Standard C++20 only.** No OS header, application type or third-party library
  in the public API. Files are reached through an interface the caller supplies
  (`stream.h`), so it builds on Windows and Linux, for x64, x86 and ARM64.
- **Codecs are fetched, not vendored, and built by libfiles' own recipes**
  ([README.md](README.md#building-and-testing)). Never copy a codec's source
  into the repository or patch a fetched tree; carry any configuration it needs
  beside its recipe in `cmake/`. Keep each codec optional and the core building
  without any. A tool a recipe needs is found on the path or fetched by SHA-256,
  as NASM is on Windows.
- **Never set the CRT.** `CMAKE_MSVC_RUNTIME_LIBRARY` is the consumer's choice.
- **Parity in reading; writing may improve.** Applications already read their
  files through libfiles, so what a file *reads as* must not change. Reading
  matches its references - the XMP Toolkit, FFmpeg, libheif, libjxl, and the
  readings Diffractor's and ImageWalker's tests record - but for deliberate
  differences, each listed in
  [docs/design.md](docs/design.md#where-libfiles-differs-on-purpose). *Writing*
  is designed for Diffractor, not copied from the toolkit.
- **One parser per format, one owner per concept.** One parser reads a format's
  structure for its scan, decoder, writer and listing. A shared value has one
  type and one conversion rule, a tag's number or name is given once, and one
  table, which the writers follow, reads a property.
  [The layers](docs/design.md#the-layers) name each owner: extend it, never add
  a second. The ASF scanner keeps its own copy of `media_tags.cpp`'s words for
  binary values and picture types; change both together.
- **Reading is the hot path** - Diffractor spends most of its time indexing. A
  scanner reads only the structure it needs, never image data it does not, and
  locates rather than reads what the caller may not want. Measure a change by
  the reads it issues (`reader::source_reads`), not only its time.
- **Malformed input is normal input, and failure says why.** Parsing never reads
  out of bounds, keeps what it can, and never throws for bad bytes. No public
  call throws - for a file, a failing stream or codec, or misuse of the API -
  but `std::bad_alloc` and what the caller's own stream, sink or callback
  throws: a call answers a `result<T>` (`result.h`), or a struct whose flags and
  `error` say what happened. Exceptions used inside libfiles - `read_error` from
  the reader's accessors, the XMP model's `fault`, libjpeg's `error_exit` - are
  caught before the public call returns. A codec callback's exception unwinds
  through the codec's C frames, which MSVC unwinds only under `/EHs`: libfiles'
  own sources are compiled with it (`src/CMakeLists.txt`), never `/EHsc`.
- **`image_view` and `pixel_format` are libmug's and libdesktop's too:** the
  same members, order and names - format and orientation each library's own
  type, numbered alike - and the same numbers for the formats each reads.
  libdesktop's `core::surface_view` shares those layout fields plus a planar
  colour description; its view adapter refuses a non-BT.601 matrix. Change
  shared fields in all three libraries together.
- **A writer never leaves a partial file.** A change is either bounded and
  patched in place, or protected by the caller's staging. A patch of more than
  one write is ordered in steps so an interruption anywhere leaves a file that
  reads whole, each field old or new. Every writer's patch is tested over every
  state an interruption could leave (`patch_states` in `tests/interruptions.h`),
  and a mutation that merges two steps must fail it.
- **Every writable format reads back what it wrote.** A writer's new field joins
  `tests/round_trip.h`.

## Layout

| Path | Holds |
|---|---|
| `include/libfiles/` | The public API, one header per area; `result.h` and `pixels.h` are shared by every area |
| `cmake/version.h.in` | `libfiles/version.h`, generated into the build tree from `project()`'s version and the codec options |
| `src/CMakeLists.txt` | The `libfiles` target, in a directory scope of its own so MSVC compiles libfiles' sources with `/EHs` |
| `src/identify.cpp` | `identify()` and `file_types()`, the one table of formats and what each operation does with each |
| `src/types.cpp`, `src/properties.cpp` | The shared values; the properties table, the reconciling rule and `read_properties` |
| `src/dates.cpp`, `src/gps.cpp`, `src/text.cpp`, `src/photo_values.cpp`, with `src/date_internal.h`, `src/gps_internal.h`, `src/text_internal.h` and `src/photo_internal.h` | The conversions readers and writers share - dates, XMP's GPS text, text encodings, the values in a photo's blocks |
| `src/vocabulary_internal.h` | The names ID3, RIFF INFO and ASF give the fields libfiles reads and writes |
| `src/bmff_internal.h`, `src/heif_internal.h`, `src/mp4_internal.h`, `src/riff_internal.h`, `src/asf_internal.h`, `src/flv_internal.h`, `src/id3.cpp`, `src/tiff_internal.h`, `src/photoshop_internal.h` | The one parser of each structure, shared by the scans and the writers |
| `src/reader.cpp` | The memory stream and the windowed reader |
| `src/scan.cpp`, `src/scan_<format>.cpp` | `scan()`, `thumbnails()` and one scanner per still format |
| `src/media.cpp`, `src/media_internal.h`, `src/scan_media_<container>.cpp` | `scan_media` and one scanner per container |
| `src/media_video.cpp`, `src/media_audio.cpp`, `src/media_tags.cpp` | The codec headers and the tags the containers share |
| `src/exif.cpp`, `src/exif_write.cpp`, `src/exif_listing.cpp` | Reading, writing and listing EXIF |
| `src/libexif_*`, `tools/port_libexif.py` | libexif's tag names, value text and maker note decoders, ported by the tool and kept close to libexif. Change the tool, not the files it writes; libexif's notices stay |
| `src/iptc.cpp`, `src/icc.cpp` | Reading and listing IPTC-IIM and ICC profiles |
| `src/decode.cpp`, `src/decode_<format>.cpp`, `src/hdr.cpp` | The decode framework, one decoder per format, and an HDR picture's mapping to SDR, its signal's light, and an SDR edit carried into it |
| `src/gain_map.cpp` | A gain map's ISO 21496-1 metadata read and written, a gain map made for an HDR picture, and Apple's said in ISO 21496-1's terms |
| `src/document*.cpp` | Native documents: dispatch, BGRA, and the BMP, GIF, TIFF, PCX and WPG readers |
| `src/encode_*.cpp`, `src/jpeg_carry.cpp`, `src/jpeg_gain_map.cpp` | The encoders and the metadata each carries, native document encoding, lossless JPEG transforms, a JPEG's segments carried into its re-encoding, and its gain map found, described, marked and attached |
| `src/raw.cpp`, `src/raw_listing.cpp`, `src/dng_xmp_sdk.cpp` | Camera raw over LibRaw, and the DNG SDK's XMP backend over libfiles' XMP |
| `src/write.cpp`, `src/write_<format>.cpp` | The update framework and one planner per format |
| `src/legacy.h`, `src/legacy_photo.cpp`, `src/tiff_editor.cpp` | A photo's EXIF, IPTC and Photoshop resources edited; TIFF directories edited by appending |
| `src/xmp_*.cpp` | The XMP data model: XML, namespaces and paths, RDF, the `meta` API, serialization |
| `src/md5.cpp`, `src/zlib.cpp` | MD5 for the IPTC digest; inflate and CRC-32 for PNG |
| `cmake/*.cmake`, the folders beside them | One recipe per codec, with the headers its own build would generate |
| `cmake/dd-dependencies.json` | The pins |
| `tests/` | `TEST("name")` blocks with `CHECK` macros. `builders.h` and `media_builders.h` build the files the tests read; `round_trip.h` and `interruptions.h` hold every writer to reading back and to surviving interruption; `agreement_tests.cpp` holds the operations to agreeing about a file |

## Verifying a change

Build and test as [README.md](README.md#building-and-testing) shows. Run one
test with `build\x64-windows\debug\libfiles_tests.exe "<part of the name>"`;
read the test count, not just the exit code. Done means both configurations pass
on Windows with no warning at MSVC's `/W4`, and GCC builds both warning-free (on
Linux or WSL, `.\dd.ps1 test` uses GCC), since some GCC warnings,
`-Wstringop-overflow` among them, appear only when it optimizes. On GCC 15 and
later the test target alone turns off `-Warray-bounds`, `-Wstringop-overflow`
and `-Wrestrict`, false positives in the libstdc++ code the tests inline; the
library keeps them. Lint with clang-tidy and `.clang-tidy` (its bug-finding and
performance checks), and fix what it finds in libfiles' own code.

| After changing | Also |
|---|---|
| A codec recipe or a size computation | Build for x86, where `size_t` is 32 bits, and for ARM64: with MSVC's x64-to-ARM64 compiler, and with GCC or Clang for aarch64 Linux, whose suite runs under QEMU's user-mode emulation. The suite holds a codec to what the same codec gives, so a wrong SIMD path can pass it: compare what the codecs write and decode in a SIMD build with a build of their C alone - one whose `CMAKE_SYSTEM_PROCESSOR` `cmake/arch.cmake` does not know |
| The HEIF or JPEG XL scanner | Compare it with the pinned libheif and libjxl over real files, whole, cut short and corrupted: it reproduces what they report, down to the damaged files they refuse, and the suite's files are built to agree with them |
| A container scanner or a codec header reader | Compare it with FFmpeg over real files, and run Diffractor's *Should read media with libfiles*, which compares the two over Diffractor's fixtures |
| EXIF reading | Run Diffractor's *Should read EXIF as Diffractor's parser did*: a record of its fixtures' blocks read whole, cut short and corrupted byte by byte, far more than this suite holds. A difference it catches is a fault, or deliberate and listed in docs/design.md and the test's comment |
| Native document decoding | Run ImageWalker's `.\dd.ps1 test --label imagewalker-imaging`, which holds the native readers to its record and checks native storage, metadata, fallbacks, cancellation and allocation limits. Do not replace it with BGRA-only checks; keep the borrowed-input path free of unnecessary copies |

Diffractor, ImageWalker, fast-draw and zpilot build a sibling `../libfiles`
checkout in place of their pin when there is one, so their tests exercise your
working tree.

## Style

Tabs, snake_case, a `// Purpose:` comment atop every file, and comments only
where the code needs explaining - usually why the toolkit does something. A new
file carries `SPDX-License-Identifier: MPL-2.0`. Only code ported from libexif
or libiptcdata keeps `LGPL-2.1-or-later`; never copy that header into a file of
libfiles' own (see the README's [Licence](README.md#licence)).

`.\dd.ps1 fmt` applies `.clang-format` - tabs, Allman braces, 120 columns - to
`include`, `src` and `tests`, and needs clang-format on the PATH: Visual Studio
installs one in `VC\Tools\Llvm\x64\bin`, but dd looks only on the PATH.
`.clang-format-ignore` keeps it off the vendored dd, the codec headers in
`cmake/` and the code ported from libexif and libiptcdata; fence a hand-laid
table with `// clang-format off` and `on`.
