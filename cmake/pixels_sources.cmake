# This file is part of libfiles.
# Copyright 2026  Zac Walker
# SPDX-License-Identifier: MPL-2.0
#
# The pixels side's sources - decoding into caller memory, encoding to a dd_file_writer, lossless writes, native
# documents and camera raw, with their codec glue - chosen by the LIBFILES_* options: a codec's own files where the build
# holds it, its *_none.c stub where it does not, so no source asks the preprocessor which codecs there are. Also the
# standalone libfiles_png target (libfiles::png), which fast-draw and zpilot link for PNG encoding alone.
#
# Included by CMakeLists.txt after the codec recipes, cmake/dd-c.cmake and version.h. It sets:
#   _lf_pixels_sources             C sources and internal headers, relative to the project root
#   _lf_pixels_link_libraries      the codec targets libfiles links privately
#   _lf_pixels_cxx_sources         the fenced C++ adapters, built in libfiles_cxx (not under dd_c_target)
#   _lf_pixels_cxx_link_libraries  what the adapters link: their headers come from it
#   _lf_pixels_alloc_allowed       files that may call the C runtime's allocator: none. Codecs without an allocator hook
#                                  (libjpeg-turbo, libwebp, libheif, giflib, libtiff, LibRaw, the DNG SDK) allocate
#                                  inside themselves, and libfiles' glue gives back what they made through their own
#                                  free functions, which alloc-sites does not name.

set(_lf_pixels_sources
    include/libfiles/decode.h
    include/libfiles/document.h
    include/libfiles/encode.h
    include/libfiles/pixels.h
    include/libfiles/raw.h
    include/libfiles/write.h
    src/codec_memory_internal.h
    src/decode.c
    src/decode_internal.h
    src/decode_psd.c
    src/document.c
    src/document_bmp.c
    src/document_internal.h
    src/document_pcx.c
    src/document_wpg.c
    src/encode_document.c
    src/encode_document_internal.h
    src/encode_internal.h
    src/jpeg_carry.c
    src/jpeg_gain_map.c
    src/pixels_internal.h
    src/raw_rules.c
    src/raw_rules_internal.h
    src/write.c
    src/write_gif.c
    src/write_heif.c
    src/write_internal.h
    src/write_jpeg.c
    src/write_jxl.c
    src/write_png.c
    src/write_tiff_psd.c
    src/write_webp.c
)
set(_lf_pixels_link_libraries)
set(_lf_pixels_cxx_sources)
set(_lf_pixels_cxx_link_libraries)
set(_lf_pixels_alloc_allowed)

if(LIBFILES_JPEG)
    list(APPEND _lf_pixels_sources src/decode_jpeg.c src/encode_jpeg.c)
    list(APPEND _lf_pixels_link_libraries libfiles::jpeg)
    # The lossless transforms are jpegtran's: transupp.h takes libjpeg-turbo's internal options and its transform switch.
    set_source_files_properties(src/encode_jpeg.c PROPERTIES COMPILE_DEFINITIONS "JPEG_INTERNAL_OPTIONS;TRANSFORMS_SUPPORTED=1")
else()
    list(APPEND _lf_pixels_sources src/jpeg_none.c)
endif()

# The PNG encoder is libfiles_png's, which libfiles links; the decoder and the native document encoder are libfiles' own.
# libfiles_png also holds the code both need - codec memory, pixel layouts and lf_base.c - so libfiles takes it from
# libfiles_png, and builds it itself only when there is no libfiles_png: one definition of each in any link.
if(LIBFILES_PNG)
    set(_lf_png_encoder_sources
        include/dd.h
        include/libfiles/encode.h
        include/libfiles/pixels.h
        include/libfiles/result.h
        src/codec_memory.c
        src/codec_memory_internal.h
        src/draft_internal.h
        src/encode_internal.h
        src/encode_png.c
        src/hdr_internal.h
        src/lf_base.c
        src/lf_base.h
        src/pixels.c
        src/pixels_internal.h
        src/result_internal.h
    )
    list(TRANSFORM _lf_png_encoder_sources PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
    add_library(libfiles_png STATIC ${_lf_png_encoder_sources}
        "${CMAKE_CURRENT_BINARY_DIR}/include/libfiles/version.h")
    add_library(libfiles::png ALIAS libfiles_png)
    dd_c_target(libfiles_png)
    target_include_directories(libfiles_png
        PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}/include"
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(libfiles_png PRIVATE libfiles::libpng libfiles::zlib)
    if(UNIX)
        target_link_libraries(libfiles_png PRIVATE m)
    endif()
    set_target_properties(libfiles_png PROPERTIES OUTPUT_NAME files_png)

    list(APPEND _lf_pixels_sources src/decode_png.c src/encode_document_png.c)
    list(APPEND _lf_pixels_link_libraries libfiles_png libfiles::libpng)
else()
    list(APPEND _lf_pixels_sources src/codec_memory.c src/lf_base.c src/pixels.c src/png_none.c)
endif()

if(LIBFILES_WEBP)
    list(APPEND _lf_pixels_sources src/decode_webp.c src/encode_webp.c)
    list(APPEND _lf_pixels_link_libraries libfiles::webp)
else()
    list(APPEND _lf_pixels_sources src/webp_none.c)
endif()

if(LIBFILES_HEIF)
    list(APPEND _lf_pixels_sources src/decode_heif.c)
    list(APPEND _lf_pixels_link_libraries libfiles::heif)
else()
    list(APPEND _lf_pixels_sources src/heif_none.c)
endif()

if(_lf_has_avif_encode)
    list(APPEND _lf_pixels_sources src/encode_avif.c)
else()
    list(APPEND _lf_pixels_sources src/avif_none.c)
endif()

if(LIBFILES_JXL)
    list(APPEND _lf_pixels_sources src/decode_jxl.c src/encode_jxl.c src/jxl_internal.h src/jxl_runner.c)
    list(APPEND _lf_pixels_link_libraries libfiles::jxl)
else()
    list(APPEND _lf_pixels_sources src/jxl_none.c)
endif()

if(LIBFILES_GIF)
    list(APPEND _lf_pixels_sources src/document_gif.c src/encode_document_gif.c)
    list(APPEND _lf_pixels_link_libraries libfiles::gif)
else()
    list(APPEND _lf_pixels_sources src/gif_none.c)
endif()

if(LIBFILES_TIFF)
    list(APPEND _lf_pixels_sources src/document_tiff.c src/encode_document_tiff.c)
    list(APPEND _lf_pixels_link_libraries libfiles::tiff)
else()
    list(APPEND _lf_pixels_sources src/tiff_none.c)
endif()

# Camera raw: raw.c and the listing read LibRaw's C struct; the two fenced C++ adapters - the LibRaw adapter, and the DNG
# SDK's XMP backend over libfiles' XMP, which the SDK (cmake/dng.cmake) is built without - see the headers of the DNG SDK
# and LibRaw, so they take the switches those libraries are built with (cmake/dng.cmake, cmake/raw.cmake): a consumer of
# those headers must match its library's layout. The backend has no XMPFiles, and no document operations outside
# Windows, where RawEnvironment.h switches them off.
if(LIBFILES_RAW)
    list(APPEND _lf_pixels_sources src/raw.c src/raw_internal.h src/raw_listing.c)
    list(APPEND _lf_pixels_link_libraries libfiles::raw)
    set(_lf_pixels_cxx_sources src/dng_xmp_sdk.cpp src/raw_libraw.cpp)
    set(_lf_pixels_cxx_link_libraries libfiles::raw)

    set(_lf_dng_switches qDNGXMPFiles=0)
    if(NOT WIN32)
        list(APPEND _lf_dng_switches qDNGXMPDocOps=0)
    endif()
    set(_lf_libraw_switches LIBRAW_NODLL USE_DNGSDK USE_JPEG USE_X3FTOOLS)
    if(WIN32)
        list(APPEND _lf_dng_switches UNICODE _UNICODE)
        list(APPEND _lf_libraw_switches LIBRAW_WIN32_UNICODEPATHS UNICODE _UNICODE)
    endif()
    set_source_files_properties(src/dng_xmp_sdk.cpp PROPERTIES COMPILE_DEFINITIONS "${_lf_dng_switches}")
    set_source_files_properties(src/raw_libraw.cpp PROPERTIES
        COMPILE_DEFINITIONS "${_lf_dng_switches};${_lf_libraw_switches}")
else()
    list(APPEND _lf_pixels_sources src/raw_none.c)
endif()
