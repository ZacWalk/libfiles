# libfiles

A C17 library, prefix `lf_`, for reading and updating media files: scans, XMP, EXIF and IPTC, still-image decoding
and encoding, camera raw, and safe metadata updates to images, audio and video. It builds for Windows, Linux and macOS
on x64, x86 and ARM64, on [dd.h](include/dd.h) and the codecs it fetches. The workspace's shared rules are in
[dd's docs](../dd/README.md); this file holds what is particular to libfiles.

## Commands

Run from the repository root: `.\dd.ps1 <command>` in PowerShell on Windows, `./dd <command>` on Linux and macOS.

| Task | Command |
| --- | --- |
| Build Debug and Release | `.\dd.ps1 build` (`debug` or `release` for one) |
| Test, headless | `.\dd.ps1 test-debug` (`test-release`, or `test` for both) |
| One suite | `.\dd.ps1 test-debug -R libfiles-scan`: each suite is the CTest test `libfiles-<suite>` |
| One case | `build\x64-windows\debug\libfiles_tests.exe scan.jpeg_record`; `--list` names the cases |
| Sanitizers | `.\dd.ps1 asan`, a build of its own in `build\x64-windows\asan` |
| Format | `.\dd.ps1 fmt`, with clang-format on `PATH`: Visual Studio's is in `VC\Tools\Llvm\x64\bin` |
| Regenerate `src/libexif_*.c` | `python tools/port_libexif.py <libexif source tree>/libexif` |

Other builds are configured by hand, in the MSVC environment `.\dd.ps1 env` imports: the fuzzer,
`tests/fuzz_libfiles.c`, and a build with a codec off, which builds the codec's stub in its place.

```powershell
cmake --preset windows-debug -DLIBFILES_BUILD_FUZZER=ON
cmake --build --preset windows-debug --target libfiles_fuzzer
cmake --preset windows-debug -B build\x64-windows\no-jxl -DLIBFILES_JXL=OFF
cmake --build build\x64-windows\no-jxl
```

## Layout

| Path | What it holds |
| --- | --- |
| `include/libfiles/` | The public headers, one per subject; the build makes `version.h` from `cmake/version.h.in` |
| `CMakeLists.txt` | The read side's sources: scans, metadata, properties, HDR, ICC, the media writers; the tests |
| `cmake/pixels_sources.cmake` | The pixels side's: decoding, encoding, documents, raw, the plan and the photo writers |
| `src/identify.c` | The format table, `rows[]`: what each operation does with each format |
| `src/legacy_photo.c`, `src/tiff_editor.c` | Edits to EXIF, IPTC and Photoshop resources, and to TIFF directories |
| `tests/` | The suites; their support, `lf_*_support.h`; references that call a codec, `*_reference_<codec>.c` |

## Rules

- **Memory is the caller's** ([design.md](docs/design.md#data)): the `alloc-sites` test fails a call to the C
  runtime's allocator in `src` or `include`; libpng and libjxl allocate through `src/codec_memory.c`, and what the
  other codecs allocate is given back through their own calls before the call returns or at the instance's close.
- **A packed block's layout is its version**: a layout change increments the version beside its magic, such as
  `LF_SCAN_PARTS_VERSION`, and `src/scan.c` asserts the sizes, `lf_scan_record`'s 1280 bytes among them.
- **A file never fails a scan** ([design.md](docs/design.md#the-apis-conventions)): `lf_scan`, `lf_scan_pack`,
  `lf_scan_media` and `lf_read_properties` give a bad file a result whose status says why.
- **libfiles makes no thread** ([design.md](docs/design.md#threads)): its work spreads only over the caller's
  `dd_dispatch`, and only libheif and libaom make threads of their own.
- **Every codec is optional**: each `LIBFILES_<CODEC>` option builds the codec's glue or its `src/<codec>_none.c` stub,
  and `version.h`'s `LF_HAS_*` are enum constants, which `#if` reads as 0: test them as values.
- **C++ is fenced** ([c.md](../dd/docs/c.md#fenced-c)): `src/raw_libraw.cpp` and `src/dng_xmp_sdk.cpp` catch every
  exception at their C interface.
- **libfiles opens no path**: files come through the caller's `dd_file_reader`, `dd_file_writer` or `lf_scan_source`.
- **A four-character code is a number** with the code in a comment (`src/mp4_internal.h`), and a test helper's prefix
  is `lft_`.
- **Each file starts** with its copyright, an SPDX line and a `// Purpose:` comment: `src/libexif_*`,
  `src/exif_listing.c`, `src/iptc.c` and `tools/port_libexif.py` are LGPL-2.1-or-later, the rest MPL-2.0.
- **A suite is listed** in `CMakeLists.txt`'s `_lf_test_sources` and `_lf_test_suites`, or `cmake/pixels_tests.cmake`,
  as `const dd_test_suite lf_<name>_suite`, and `lft_fixture` skips a case when the run has no `--data` folder.
- **A write keeps what it does not change** ([design.md](docs/design.md#writing-safely)): `lft_check_round_trip`
  holds each writable format to its `LFT_FIELD_*` mask, and `lft_patch_states` to reading whole after an interruption.

## Boundaries

- **Always:** build and test the consumers beside this checkout: Diffractor and all ImageWalker releases, and fast-draw and zpilot
  for `libfiles::png` ([workspace.md](../dd/docs/workspace.md#what-depends-on-what)). Diffractor's `files_2` suite
  holds libfiles' media reading to FFmpeg's, and its EXIF to Diffractor's old parser and to libexif.
- **Ask first:** before changing a public header, a packed block's layout or version, what an existing file reads or
  writes as, a pin in `cmake/dd-dependencies.json`, or dd.h ([dd-h.md](../dd/docs/dd-h.md#changing-it)).
- **Never:** patch a fetched codec, whose tree is upstream's own; configure it in its `cmake/<codec>.cmake`.
- **Never:** set `CMAKE_MSVC_RUNTIME_LIBRARY`: the C runtime is the consumer's choice.
- **Never:** edit a `src/libexif_*.c` file by hand; change `tools/port_libexif.py` and run it again.

## Before finishing

1. `.\dd.ps1 build` without a warning, and `./dd build` with GCC on Linux, whose optimizer finds warnings MSVC does
   not ([build.md](../dd/docs/build.md#checking-a-change)).
2. `.\dd.ps1 test-debug -R libfiles-<suite>` for what the change touches, then `.\dd.ps1 test` and `.\dd.ps1 asan`,
   reading the counts: a case without its fixture skips. Then `.\dd.ps1 fmt`.
3. After a change behind a codec option, the build with that codec off (Commands).
4. After a change to a recipe or to size arithmetic, ARM64 and x86, where `size_t` is 32 bits: ImageWalker's
   `x86-release` preset builds this checkout for x86.
5. The consumers named under Boundaries.
6. Report the commands you ran, what failed, and the platforms you did not check.

## Documents

| Read | When |
| --- | --- |
| [docs/design.md](docs/design.md) | before changing how the parts fit, how a format is read or written, or a codec |
| [README.md](README.md) | for the public headers, and examples of calling them |
| [../dd/docs/memory.md](../dd/docs/memory.md) | before allocating, or adding a result or an instance |
| [../dd/docs/c.md](../dd/docs/c.md) | before writing C: names, headers, warnings, fenced files |
| [../dd/docs/testing.md](../dd/docs/testing.md) | before adding a suite, or a test of a call that allocates |
| [../dd/docs/build.md](../dd/docs/build.md) | before changing a recipe, a pin, the presets or the checks |
