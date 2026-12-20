# This file is part of libfiles.
# Copyright 2026  Zac Walker
# SPDX-License-Identifier: MPL-2.0
#
# The pixels side's tests, on tests/dd_test.h. Included by CMakeLists.txt inside its PROJECT_IS_TOP_LEVEL block, after
# enable_testing() and the codec recipes. It sets:
#   _lf_pixels_test_sources         the C files the one test program libfiles_tests is built from, root-relative
#   _lf_pixels_test_cxx_sources     its fenced C++ references, built in libfiles_tests_cxx apart from dd's C rules
#   _lf_pixels_test_suites          their suites' names: suite N is `const dd_test_suite lf_N_suite`, run as libfiles-N
#   _lf_pixels_test_link_libraries  what the tests link besides libfiles: the codecs whose headers the fenced references
#                                   include, which libfiles links privately
#   _lf_pixels_test_data_<suite>    a suite's fixtures folder, where it is not tests/data: libheif's examples and corpus,
#                                   and the DNG SDK's sample files
# and makes libfiles_png_tests, libfiles_png's own program, with its test.
#
# A suite that needs no codec, or asks libfiles at run time which it holds, is always built. A suite that compares
# libfiles with a codec's own reading - through a fenced reference (tests/*_reference_lib*.c, *_lib*.c) - or that needs
# a codec throughout, is built with that codec alone.

set(_lf_pixels_test_sources
    tests/lf_encode_support.c
    tests/lf_encode_support.h
    tests/lf_pixels_support.c
    tests/lf_pixels_support.h
    tests/lf_update_support.c
    tests/lf_update_support.h
    tests/decode_tests.c
    tests/document_encode_tests.c
    tests/document_tests.c
    tests/encode_tests.c
    tests/heif_write_tests.c
    tests/jpeg_carry_tests.c
    tests/jpeg_metadata_tests.c
    tests/jxl_write_tests.c
    tests/photo_write_tests.c
    tests/pixels_tests.c
    tests/raw_tests.c
    tests/write_tests.c
)
set(_lf_pixels_test_cxx_sources)
set(_lf_pixels_test_suites
    decode
    document
    document_encode
    encode
    heif_write
    jpeg_carry
    jpeg_metadata
    jxl_write
    photo_write
    pixels
    raw
    write
)
set(_lf_pixels_test_link_libraries)

if(LIBFILES_JPEG)
    list(APPEND _lf_pixels_test_sources
        tests/codec_jpeg_tests.c
        tests/encode_jpeg_tests.c
        tests/jpeg_decode_tests.c
        tests/jpeg_reference.h
        tests/jpeg_reference_libjpeg.c)
    list(APPEND _lf_pixels_test_suites codec_jpeg encode_jpeg jpeg_decode)
    list(APPEND _lf_pixels_test_link_libraries libfiles::jpeg)
endif()

if(LIBFILES_PNG)
    list(APPEND _lf_pixels_test_sources
        tests/codec_png_libpng.c
        tests/encode_png_tests.c
        tests/png_decode_tests.c
        tests/png_reference.h
        tests/png_reference_libpng.c)
    list(APPEND _lf_pixels_test_suites codec_png encode_png png_decode)
    list(APPEND _lf_pixels_test_link_libraries libfiles::libpng libfiles::zlib)
endif()

if(LIBFILES_WEBP)
    list(APPEND _lf_pixels_test_sources
        tests/codec_webp_libwebp.c
        tests/encode_webp_tests.c
        tests/webp_decode_tests.c
        tests/webp_reference.h
        tests/webp_reference_libwebp.c)
    list(APPEND _lf_pixels_test_suites codec_webp encode_webp webp_decode)
    list(APPEND _lf_pixels_test_link_libraries libfiles::webp)
endif()

# libheif's own examples and fuzzing corpus are the fixtures: names such as examples/example.heic, under its source.
if(LIBFILES_HEIF)
    list(APPEND _lf_pixels_test_sources
        tests/codec_heif_libheif.c
        tests/heif_decode_tests.c
        tests/heif_reference.h
        tests/heif_reference_libheif.c
        tests/heif_write_libheif.c)
    list(APPEND _lf_pixels_test_suites codec_heif heif_decode heif_write_libheif)
    list(APPEND _lf_pixels_test_link_libraries libfiles::heif)
    set(_lf_pixels_test_data_codec_heif "${libheif_SOURCE_DIR}")
    set(_lf_pixels_test_data_heif_decode "${libheif_SOURCE_DIR}")
    set(_lf_pixels_test_data_heif_write_libheif "${libheif_SOURCE_DIR}")
endif()

if(_lf_has_avif_encode)
    list(APPEND _lf_pixels_test_sources tests/encode_avif_tests.c)
    list(APPEND _lf_pixels_test_suites encode_avif)
endif()

if(LIBFILES_JXL)
    list(APPEND _lf_pixels_test_sources
        tests/encode_jxl_tests.c
        tests/jxl_codec_libjxl.c
        tests/jxl_decode_tests.c
        tests/jxl_reference.h
        tests/jxl_reference_libjxl.c
        tests/jxl_write_brotli.c)
    list(APPEND _lf_pixels_test_suites encode_jxl jxl_codec jxl_decode jxl_write_brotli)
    list(APPEND _lf_pixels_test_link_libraries libfiles::jxl libfiles::brotli)
    if(LIBFILES_JPEG)
        list(APPEND _lf_pixels_test_sources tests/encode_jxl_jpeg_tests.c tests/jxl_write_libjxl.c)
        list(APPEND _lf_pixels_test_suites encode_jxl_from_jpeg jxl_write_libjxl)
    endif()
endif()

# The TIFF encoder's libtiff handlers, checked across threads: the system's threads, through a runner fenced by platform.
if(LIBFILES_TIFF)
    list(APPEND _lf_pixels_test_sources tests/document_encode_libtiff.c tests/lfp_threads.h)
    if(WIN32)
        list(APPEND _lf_pixels_test_sources tests/lfp_threads_win.c)
    else()
        list(APPEND _lf_pixels_test_sources tests/lfp_threads_posix.c)
        find_package(Threads REQUIRED)
        list(APPEND _lf_pixels_test_link_libraries Threads::Threads)
    endif()
    list(APPEND _lf_pixels_test_suites document_encode_tiff)
    list(APPEND _lf_pixels_test_link_libraries libfiles::tiff)
endif()

# Camera raw, held to LibRaw's own development through a fenced C++ adapter with a C interface, raw_reference.h - which the
# read side's raw_scan suite uses too - on the DNG SDK's sample files. The adapter sees LibRaw's and the SDK's headers, so it
# takes the switches pixels_sources.cmake gives the library's own adapters.
if(LIBFILES_RAW)
    list(APPEND _lf_pixels_test_sources tests/raw_codec_tests.c tests/raw_load_tests.c tests/raw_reference.h)
    list(APPEND _lf_pixels_test_cxx_sources tests/raw_reference_libraw.cpp)
    set_source_files_properties(tests/raw_reference_libraw.cpp PROPERTIES
        COMPILE_DEFINITIONS "${_lf_dng_switches};${_lf_libraw_switches}")
    list(APPEND _lf_pixels_test_suites raw_codec raw_load)
    set(_lf_pixels_test_data_raw_codec "${dngsdk_SOURCE_DIR}/sample_files")
    set(_lf_pixels_test_data_raw_load "${dngsdk_SOURCE_DIR}/sample_files")
endif()

if(LIBFILES_PNG)
    add_executable(libfiles_png_tests tests/png_standalone_tests.c tests/dd_test.h)
    dd_c_target(libfiles_png_tests)
    target_include_directories(libfiles_png_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(libfiles_png_tests PRIVATE libfiles::png)
    add_test(NAME libfiles-png-standalone COMMAND libfiles_png_tests)
    set_tests_properties(libfiles-png-standalone PROPERTIES LABELS "libfiles;headless")
endif()
