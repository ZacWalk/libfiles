cmake_minimum_required(VERSION 3.21)

project(libfiles LANGUAGES C CXX VERSION 0.2.0)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The library is C17 on the workspace's dd.h - with two fenced C++ adapters, for LibRaw and the DNG SDK - so it builds wherever
# its consumers do - Windows, Linux, x64, x86 and ARM64 - and leaves the CRT choice to them. Its codecs are optional: each is
# fetched at a pinned SHA-256 and built by libfiles' own recipe in cmake/.
option(LIBFILES_JPEG "Build libjpeg-turbo, for JPEG decoding and for consumers that link libfiles::jpeg" ON)
option(LIBFILES_PNG "Build libpng and zlib-ng, for PNG decoding, libfiles::png (encode_png), and consumers that link libfiles::libpng and libfiles::zlib" ON)
option(LIBFILES_WEBP "Build libwebp, for WebP decoding and for consumers that link libfiles::webp" ON)
option(LIBFILES_HEIF "Build libheif with libde265 and dav1d for HEIF and AVIF decoding" ON)
option(LIBFILES_AVIF_ENCODE "Build the libaom encoder for AVIF output when LIBFILES_HEIF is enabled" ON)
option(LIBFILES_JXL "Build libjxl with Highway, Brotli and skcms, for JPEG XL and for consumers that link libfiles::jxl" ON)
option(LIBFILES_RAW "Build LibRaw with Adobe's DNG SDK, for consumers that link libfiles::raw and libfiles::dng" ON)
option(LIBFILES_GIF "Build giflib for native animated GIF documents" ON)
option(LIBFILES_TIFF "Build libtiff for native multi-page TIFF documents" ON)
option(LIBFILES_BUILD_FUZZER "Build the libFuzzer harness target (libfiles_fuzzer)" OFF)
option(LIBFILES_MEDIA "Build the shared FFmpeg and tracker libraries for media applications" OFF)

if(LIBFILES_JPEG OR LIBFILES_PNG OR LIBFILES_WEBP OR LIBFILES_HEIF OR LIBFILES_JXL OR LIBFILES_RAW OR LIBFILES_GIF OR LIBFILES_TIFF)
    enable_language(C)
endif()

option(LIBFILES_SANITIZE "Instrument libfiles, codecs and tests with ASan (and fatal UBSan with GCC)" OFF)
if(LIBFILES_SANITIZE)
    if(MSVC)
        foreach(_lf_lang IN ITEMS C CXX)
            string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_${_lf_lang}_FLAGS_DEBUG "${CMAKE_${_lf_lang}_FLAGS_DEBUG}")
        endforeach()
        set(CMAKE_MSVC_RUNTIME_CHECKS "")
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/fsanitize=address>)
        add_link_options(/INCREMENTAL:NO)
    elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-fsanitize=address,undefined>
            $<$<COMPILE_LANGUAGE:C,CXX>:-fno-sanitize-recover=undefined>
            $<$<COMPILE_LANGUAGE:C,CXX>:-fno-omit-frame-pointer>)
        add_link_options(-fsanitize=address,undefined)
    else()
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-fsanitize=address>
            $<$<COMPILE_LANGUAGE:C,CXX>:-fno-omit-frame-pointer>)
        add_link_options(-fsanitize=address)
    endif()
endif()

# Release and RelWithDebInfo are compiled for speed with full inlining. CMake's MSVC RelWithDebInfo downgrades
# /O2's implied /Ob2 to /Ob1, which limits inlining to functions marked inline; replace /Ob1 with /Ob2 rather than
# appending (which triggers D9025) for C and C++ before any library or codec is added.
if(MSVC)
    foreach(_lf_lang IN ITEMS C CXX)
        if(DEFINED CMAKE_${_lf_lang}_FLAGS_RELWITHDEBINFO)
            string(REGEX REPLACE "(^| )/Ob1( |$)" "\\1/Ob2\\2"
                CMAKE_${_lf_lang}_FLAGS_RELWITHDEBINFO "${CMAKE_${_lf_lang}_FLAGS_RELWITHDEBINFO}")
        endif()
    endforeach()
endif()

if(LIBFILES_JPEG)
    include(cmake/jpeg.cmake)
endif()

if(LIBFILES_PNG)
    include(cmake/png.cmake)
endif()

if(LIBFILES_WEBP)
    include(cmake/webp.cmake)
endif()

if(LIBFILES_HEIF)
    include(cmake/heif.cmake)
endif()

if(LIBFILES_JXL)
    include(cmake/jxl.cmake)
endif()

if(LIBFILES_RAW)
    include(cmake/raw.cmake)
endif()

if(LIBFILES_GIF)
    include(cmake/gif.cmake)
endif()

if(LIBFILES_TIFF)
    include(cmake/tiff.cmake)
endif()

if(LIBFILES_MEDIA)
    if(NOT LIBFILES_PNG OR NOT LIBFILES_HEIF)
        message(FATAL_ERROR "LIBFILES_MEDIA requires LIBFILES_PNG and LIBFILES_HEIF for zlib and dav1d")
    endif()
    include(cmake/media.cmake)
endif()

# dd's C target settings: dd_c_target() on every first-party C target, never on the codecs.
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-c.cmake)

# libfiles/version.h, from the project's version and the codec options, beside the public headers: each LF_HAS_* is 0 or 1.
foreach(_lf_codec JPEG PNG WEBP HEIF JXL RAW GIF TIFF)
    if(LIBFILES_${_lf_codec})
        set(LF_HAS_${_lf_codec} 1)
    else()
        set(LF_HAS_${_lf_codec} 0)
    endif()
endforeach()
configure_file(cmake/version.h.in "${CMAKE_CURRENT_BINARY_DIR}/include/libfiles/version.h" @ONLY)

if(LIBFILES_HEIF AND LIBFILES_AVIF_ENCODE)
    set(_lf_has_avif_encode 1)
else()
    set(_lf_has_avif_encode 0)
endif()

# The read side: the base, identification, the scan and its per-format scanners, metadata (EXIF, XMP, IPTC, ICC, HDR and
# gain maps), properties, and the media parsers and writers.
set(_lf_sources
    include/dd.h
    include/libfiles/base.h
    include/libfiles/exif.h
    include/libfiles/exif_listing.h
    include/libfiles/hdr.h
    include/libfiles/icc.h
    include/libfiles/identify.h
    include/libfiles/iptc.h
    include/libfiles/media.h
    include/libfiles/properties.h
    include/libfiles/result.h
    include/libfiles/scan.h
    include/libfiles/types.h
    include/libfiles/xmp.h
    src/asf_internal.h
    src/bmff_internal.h
    src/date_internal.h
    src/draft_internal.h
    src/flv_internal.h
    src/gain_map_internal.h
    src/gps_internal.h
    src/hdr_internal.h
    src/heif_internal.h
    src/id3_internal.h
    src/identify_internal.h
    src/iptc_internal.h
    src/legacy.h
    src/lf_base.h
    src/lf_file.h
    src/libexif_makernote.h
    src/libexif_port.h
    src/media_internal.h
    src/media_mpeg_internal.h
    src/mp4_internal.h
    src/photo_internal.h
    src/photoshop_internal.h
    src/properties_internal.h
    src/result_internal.h
    src/riff_internal.h
    src/scan_internal.h
    src/text_internal.h
    src/tiff_internal.h
    src/vocabulary_internal.h
    src/xmp_internal.h
    src/zlib_internal.h
    src/asf_parse.c
    src/dates.c
    src/draft.c
    src/exif.c
    src/exif_listing.c
    src/exif_write.c
    src/flv_parse.c
    src/gain_map.c
    src/gps.c
    src/hdr.c
    src/icc.c
    src/id3.c
    src/identify.c
    src/iptc.c
    src/legacy_photo.c
    src/lf_file.c
    src/md5.c
    src/media.c
    src/media_audio.c
    src/media_tags.c
    src/media_video.c
    src/mp4_parse.c
    src/mpeg_parse.c
    src/number_text.c
    src/photo_values.c
    src/properties.c
    src/riff_parse.c
    src/scan.c
    src/scan_gif_bmp.c
    src/scan_heif.c
    src/scan_jpeg.c
    src/scan_jxl.c
    src/scan_media_aiff.c
    src/scan_media_asf.c
    src/scan_media_flac.c
    src/scan_media_flv.c
    src/scan_media_mkv.c
    src/scan_media_mp4.c
    src/scan_media_mpa.c
    src/scan_media_ogg.c
    src/scan_media_ps.c
    src/scan_media_riff.c
    src/scan_media_ts.c
    src/scan_png.c
    src/scan_psd.c
    src/scan_tiff.c
    src/scan_webp.c
    src/text.c
    src/tiff_editor.c
    src/types.c
    src/write_asf.c
    src/write_flv.c
    src/write_mp3.c
    src/write_mp4.c
    src/write_riff.c
    src/xmp_meta.c
    src/xmp_rdf.c
    src/xmp_registry.c
    src/xmp_serialize.c
    src/xmp_xml.c
    src/zlib.c
)

# JPEG XL's Brotli-compressed metadata boxes are read with the decompressor a caller gives, else with Brotli's own decoder,
# built in when JPEG XL is (src/brotli.c); with neither, the scan leaves those boxes unread.
if(LIBFILES_JXL)
    list(APPEND _lf_sources src/brotli.c)
else()
    list(APPEND _lf_sources src/brotli_none.c)
endif()

# The pixels side - decoding, encoding, lossless writing, documents, RAW and the codec glue - lists its own sources, picking each
# codec's real file or its stub: _lf_pixels_sources, _lf_pixels_link_libraries, _lf_pixels_cxx_sources (the fenced C++
# adapters, with their per-file switches set there), _lf_pixels_cxx_link_libraries and _lf_pixels_alloc_allowed. It also makes
# the standalone libfiles_png target.
set(_lf_pixels_sources "")
set(_lf_pixels_link_libraries "")
set(_lf_pixels_cxx_sources "")
set(_lf_pixels_cxx_link_libraries "")
set(_lf_pixels_alloc_allowed "")
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/pixels_sources.cmake)

add_library(libfiles STATIC ${_lf_sources} ${_lf_pixels_sources} "${CMAKE_CURRENT_BINARY_DIR}/include/libfiles/version.h")
add_library(libfiles::libfiles ALIAS libfiles)
dd_c_target(libfiles)
target_compile_definitions(libfiles PRIVATE LF_HAS_AVIF_ENCODE=${_lf_has_avif_encode})
target_include_directories(libfiles
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(libfiles PRIVATE ${_lf_pixels_link_libraries})
if(LIBFILES_JXL)
    target_link_libraries(libfiles PRIVATE libfiles::brotli)
endif()

# The libexif port - src/libexif_*.c, which tools/port_libexif.py writes from libexif's source - is libexif's own code, kept
# as close to it as C allows: like the codecs it is built at its own level, apart from dd's warnings, and its objects go
# into the library. libexif_port.h and libexif_makernote.h, which libfiles' listing includes too, are first-party C.
add_library(libfiles_libexif OBJECT
    src/libexif_canon.c
    src/libexif_fuji.c
    src/libexif_makernote.c
    src/libexif_olympus.c
    src/libexif_pentax.c
    src/libexif_tags.c
    src/libexif_values.c)
set_target_properties(libfiles_libexif PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(libfiles_libexif PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(MSVC)
    target_compile_options(libfiles_libexif PRIVATE /utf-8)
endif()
target_sources(libfiles PRIVATE $<TARGET_OBJECTS:libfiles_libexif>)

# The maths library, which glibc's C library leaves to be linked explicitly.
if(UNIX)
    target_link_libraries(libfiles PRIVATE m)
endif()

# The fenced C++ adapters see the headers of LibRaw and the DNG SDK, so they are built apart, at C++'s own level and not as
# first-party C, and their objects go into the library. No exception leaves them: each catches at its C interface. They take
# those libraries' headers and definitions, not their link: libfiles links them, and the DNG SDK links libfiles back for
# its XMP backend - a cycle CMake allows among static libraries alone, which an object library inside it would break.
if(_lf_pixels_cxx_sources)
    add_library(libfiles_cxx OBJECT ${_lf_pixels_cxx_sources})
    set_target_properties(libfiles_cxx PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_include_directories(libfiles_cxx PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    foreach(_lf_cxx_library IN LISTS _lf_pixels_cxx_link_libraries)
        target_include_directories(libfiles_cxx SYSTEM PRIVATE
            "$<TARGET_PROPERTY:${_lf_cxx_library},INTERFACE_INCLUDE_DIRECTORIES>")
        target_compile_definitions(libfiles_cxx PRIVATE
            "$<TARGET_PROPERTY:${_lf_cxx_library},INTERFACE_COMPILE_DEFINITIONS>")
    endforeach()
    if(MSVC)
        target_compile_options(libfiles_cxx PRIVATE /EHsc /W4 /permissive- /utf-8)
    else()
        target_compile_options(libfiles_cxx PRIVATE -Wall -Wextra)
    endif()
    target_sources(libfiles PRIVATE $<TARGET_OBJECTS:libfiles_cxx>)
    target_link_libraries(libfiles PRIVATE ${_lf_pixels_cxx_link_libraries})
endif()

# files.lib on Windows and libfiles.a elsewhere, rather than liblibfiles.a.
set_target_properties(libfiles PROPERTIES OUTPUT_NAME files)

# Each public header compiled alone, as C and as C++: a one-line source of each, in an object library built with the rest.
file(GLOB _lf_public_headers RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/include" CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/libfiles/*.h")
list(APPEND _lf_public_headers libfiles/version.h)
set(_lf_header_checks "")
foreach(_lf_header IN LISTS _lf_public_headers)
    string(REPLACE "/" "_" _lf_check "${_lf_header}")
    string(REPLACE ".h" "" _lf_check "${_lf_check}")
    foreach(_lf_ext IN ITEMS c cpp)
        set(_lf_check_file "${CMAKE_CURRENT_BINARY_DIR}/header_checks/${_lf_check}.${_lf_ext}")
        file(CONFIGURE OUTPUT "${_lf_check_file}" CONTENT "#include \"${_lf_header}\"\n" @ONLY)
        list(APPEND _lf_header_checks "${_lf_check_file}")
    endforeach()
endforeach()
add_library(libfiles_header_checks OBJECT ${_lf_header_checks})
dd_c_target(libfiles_header_checks)
set_target_properties(libfiles_header_checks PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_include_directories(libfiles_header_checks PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}/include")

# A regular consumer gets the library alone; the complete workspace includes its tests too.
if(PROJECT_IS_TOP_LEVEL OR DD_WORKSPACE_BUILD)
    enable_testing()

    # The read side's suites: each tests/<file>.c defines `const dd_test_suite lf_<name>_suite`.
    set(_lf_test_sources
        tests/lf_test_support.c
        tests/lf_test_support.h
        tests/agreement_tests.c
        tests/asf_write_tests.c
        tests/av_write_tests.c
        tests/exif_tests.c
        tests/hdr_tests.c
        tests/heif_jxl_scan_tests.c
        tests/icc_tests.c
        tests/identify_tests.c
        tests/iptc_tests.c
        tests/media_asf_flv_tests.c
        tests/media_audio_files_tests.c
        tests/media_audio_tests.c
        tests/media_mkv_tests.c
        tests/media_mp4_tests.c
        tests/media_mpeg_tests.c
        tests/media_riff_tests.c
        tests/media_tags_tests.c
        tests/media_tests.c
        tests/media_video_tests.c
        tests/media_write_tests.c
        tests/mp4_write_tests.c
        tests/properties_tests.c
        tests/scan_folder_tests.c
        tests/scan_tests.c
        tests/xmp_tests.c
    )
    set(_lf_test_suites
        agreement
        asf_write
        av_write
        exif
        hdr
        heif_jxl_scan
        icc
        identify
        iptc
        media
        media_asf_flv
        media_audio
        media_audio_files
        media_mkv
        media_mp4
        media_mpeg
        media_riff
        media_tags
        media_video
        media_write
        mp4_write
        properties
        scan
        scan_folder
        scan_pack
        xmp
    )

    # Camera raw scans, held to LibRaw's own parse through a fenced C++ adapter, on the DNG SDK's sample files. The
    # adapter sees LibRaw's and the SDK's headers, so it takes the switches pixels_sources.cmake gives the library's.
    set(_lf_test_cxx_sources "")
    if(LIBFILES_RAW)
        list(APPEND _lf_test_sources tests/raw_scan_tests.c tests/raw_scan_reference.h)
        list(APPEND _lf_test_suites raw_scan)
        list(APPEND _lf_test_cxx_sources tests/raw_scan_reference_libraw.cpp)
        set_source_files_properties(tests/raw_scan_reference_libraw.cpp PROPERTIES
            COMPILE_DEFINITIONS "${_lf_dng_switches};${_lf_libraw_switches}")
        set(_lf_test_data_raw_scan "${dngsdk_SOURCE_DIR}/sample_files")
    endif()

    # The pixels side's suites and sources: _lf_pixels_test_sources, _lf_pixels_test_suites,
    # _lf_pixels_test_link_libraries and its fenced C++ references, _lf_pixels_test_cxx_sources; it also adds its
    # standalone PNG test.
    set(_lf_pixels_test_sources "")
    set(_lf_pixels_test_cxx_sources "")
    set(_lf_pixels_test_suites "")
    set(_lf_pixels_test_link_libraries "")
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/pixels_tests.cmake)

    # One main for every suite, made from the lists.
    set(_lf_main_declarations "")
    set(_lf_main_entries "")
    foreach(_lf_suite IN LISTS _lf_test_suites _lf_pixels_test_suites)
        string(APPEND _lf_main_declarations "extern const dd_test_suite lf_${_lf_suite}_suite;\n")
        string(APPEND _lf_main_entries "\t&lf_${_lf_suite}_suite,\n")
    endforeach()
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/libfiles_tests_main.c" CONTENT
"/* Made by CMakeLists.txt from the suites it lists. */\n\n#include \"dd_test.h\"\n\n@_lf_main_declarations@\nstatic const dd_test_suite* const lf_suites[] = {\n@_lf_main_entries@};\n\nint main(int argc, char** argv)\n{\n\treturn dd_test_main(argc, argv, lf_suites, sizeof lf_suites / sizeof lf_suites[0]);\n}\n\n/* The crash handlers, which need the system's headers. */\n#define DD_TEST_MAIN 1\n#include \"dd_test.h\"\n"
        @ONLY)

    add_executable(libfiles_tests ${_lf_test_sources} ${_lf_pixels_test_sources}
        "${CMAKE_CURRENT_BINARY_DIR}/libfiles_tests_main.c")
    dd_c_target(libfiles_tests)
    target_compile_definitions(libfiles_tests PRIVATE LF_HAS_AVIF_ENCODE=${_lf_has_avif_encode})
    target_include_directories(libfiles_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(libfiles_tests PRIVATE libfiles::libfiles ${_lf_pixels_test_link_libraries})
    if(UNIX)
        target_link_libraries(libfiles_tests PRIVATE m)
    endif()

    # The tests' fenced C++ files - third-party references that are C++, reached through a C interface - built apart
    # from dd's C rules, as libfiles_cxx is, and linked into the one test program.
    set(_lf_all_test_cxx_sources ${_lf_test_cxx_sources} ${_lf_pixels_test_cxx_sources})
    if(_lf_all_test_cxx_sources)
        add_library(libfiles_tests_cxx OBJECT ${_lf_all_test_cxx_sources})
        set_target_properties(libfiles_tests_cxx PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
        target_include_directories(libfiles_tests_cxx PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/tests" "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}/include")
        target_link_libraries(libfiles_tests_cxx PRIVATE ${_lf_pixels_cxx_link_libraries})
        target_link_libraries(libfiles_tests PRIVATE libfiles_tests_cxx)
    endif()

    # Each suite reads its fixtures from the folder _lf_test_data_<suite> or the pixels side's _lf_pixels_test_data_<suite>
    # names - libheif's examples, the DNG SDK's samples - or else from tests/data, where a fixture of libfiles' own goes. A
    # suite with neither is run without --data, so a fixture it asks for skips rather than reading a folder that is not there.
    foreach(_lf_suite IN LISTS _lf_test_suites _lf_pixels_test_suites)
        set(_lf_data "")
        if(DEFINED _lf_test_data_${_lf_suite})
            set(_lf_data "${_lf_test_data_${_lf_suite}}")
        elseif(DEFINED _lf_pixels_test_data_${_lf_suite})
            set(_lf_data "${_lf_pixels_test_data_${_lf_suite}}")
        elseif(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
            set(_lf_data "${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
        endif()
        if(_lf_data STREQUAL "")
            add_test(NAME libfiles-${_lf_suite} COMMAND libfiles_tests "${_lf_suite}.*")
        else()
            add_test(NAME libfiles-${_lf_suite} COMMAND libfiles_tests --data "${_lf_data}" "${_lf_suite}.*")
        endif()
        set_tests_properties(libfiles-${_lf_suite} PROPERTIES LABELS "libfiles;headless")
    endforeach()

    add_test(NAME libfiles-dependency-arguments
        COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/dependency_arguments.cmake")
    set_tests_properties(libfiles-dependency-arguments PROPERTIES LABELS "libfiles;headless")

    # The copies of dd.h and dd_test.h match the dd checkout beside this one.
    add_test(NAME dd-h COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -P ${PROJECT_SOURCE_DIR}/cmake/dd-h.cmake)
    set_tests_properties(dd-h PROPERTIES LABELS "libfiles;headless")

    # Allocation sites: no first-party C file calls the C runtime's allocator - memory is the caller's, through a dd_allocator
    # - but a fenced file the pixels side lists, with its reason, where it hands memory to a third-party C library that frees it
    # (dd's docs/build.md, "The checks"). The C++ adapters are not C, so the check does not scan them.
    add_test(NAME alloc-sites
        COMMAND "${CMAKE_COMMAND}" "-DROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DDIRS=src;include" "-DALLOWED=${_lf_pixels_alloc_allowed}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/alloc-sites.cmake")
    set_tests_properties(alloc-sites PROPERTIES LABELS "libfiles;headless")

    # The fuzzing harness: libFuzzer's entry under Clang, or a main that runs it over the files it is given.
    if(LIBFILES_BUILD_FUZZER)
        add_executable(libfiles_fuzzer tests/fuzz_libfiles.c)
        dd_c_target(libfiles_fuzzer)
        target_include_directories(libfiles_fuzzer PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
        target_link_libraries(libfiles_fuzzer PRIVATE libfiles::libfiles)
        if(CMAKE_C_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
            if(NOT CMAKE_C_FLAGS MATCHES "-fsanitize=.*fuzzer" AND NOT CMAKE_EXE_LINKER_FLAGS MATCHES "-fsanitize=.*fuzzer")
                target_compile_options(libfiles_fuzzer PRIVATE -fsanitize=fuzzer)
                target_link_options(libfiles_fuzzer PRIVATE -fsanitize=fuzzer)
            endif()
        else()
            target_sources(libfiles_fuzzer PRIVATE tests/fuzz_standalone_main.c)
            if(LIBFILES_HEIF AND LIBFILES_RAW)
                add_test(NAME libfiles-replay COMMAND libfiles_fuzzer
                    "${libheif_SOURCE_DIR}/examples/example.heic"
                    "${_lf_test_data_raw_scan}/12_ImageStats_WeightedAverage.dng")
                set_tests_properties(libfiles-replay PROPERTIES LABELS "libfiles;headless" TIMEOUT 60)
            endif()
        endif()
    endif()
endif()
