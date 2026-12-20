# This file is part of libfiles
# Copyright 2026  Zac Walker
#
# Purpose: Build upstream FFmpeg, fetched at the commit cmake/dd-dependencies.json pins, by driving its
# own configure and make off Windows, or the kept Windows configuration, as libfiles::ffmpeg.

include_guard(GLOBAL)

include(ExternalProject)
include(ProcessorCount)


set(_ff_src "${ffmpeg_SOURCE_DIR}")

# On Windows FFmpeg is not configured at all: what its configure generated for Windows - config-x64.h,
# config-x86.h, their nasm counterparts and the component lists - is kept in
# cmake/media/ffmpeg-windows for exactly this, because configure needs a shell. The source list
# lives in ffmpeg_msvc.cmake, with what it could not carry beside it in ffmpeg_msvc.local.cmake.
if (MSVC)
    if(NOT _lf_x86)
        message(FATAL_ERROR "The native FFmpeg configuration supports Windows x64 and x86 only")
    endif ()
    if(NOT CMAKE_ASM_NASM_COMPILER_LOADED)
        message(FATAL_ERROR "The native FFmpeg configuration requires NASM")
    endif()
    include("${CMAKE_CURRENT_LIST_DIR}/ffmpeg_msvc.cmake")
    return()
endif ()

if(NOT APPLE AND CMAKE_VERSION VERSION_LESS 3.24)
    message(FATAL_ERROR "LIBFILES_MEDIA requires CMake 3.24 or newer for static archive rescan groups")
endif()

# FFmpeg builds in a copy of the fetched tree, since this recipe builds in source, so the fetched tree
# stays free of build output.
set(_ff_stage "${CMAKE_BINARY_DIR}/third-party/ffmpeg/src")
set(_ff_prefix "${CMAKE_BINARY_DIR}/third-party/ffmpeg/install")

# Link order, most dependent first: these are static archives and the linker resolves in one pass.
set(_ff_libs avformat avcodec swscale swresample avutil)

foreach (lib IN LISTS _ff_libs)
    list(APPEND _ff_archives "${_ff_prefix}/lib/lib${lib}.a")
endforeach ()

ProcessorCount(_ff_jobs)

if (_ff_jobs EQUAL 0)
    set(_ff_jobs 1)
endif ()

# configure only accepts an external library through pkg-config, and the vendored copies install no
# .pc file, so describe the archives this build already produces. Without this for libopenmpt the
# demuxer is simply absent and a tracked module scans as nothing at all rather than failing loudly;
# without it for zlib, configure probes the system copy's headers while the link resolves against
# libfiles' zlib-ng beside it, which is a different implementation agreeing by convention.
#
# -L/-l rather than the archive's path: configure sorts its probe's arguments into compiler flags and
# libraries by looking for a -l prefix, so a bare path is placed ahead of the object it has to
# satisfy and ld, reading once, discards it.
set(_ff_pkgconfig "${CMAKE_BINARY_DIR}/third-party/ffmpeg/pkgconfig")

function(_ff_describe_vendored pc_name target version include_dir extra_libs)
    file(GENERATE OUTPUT "${_ff_pkgconfig}/${pc_name}.pc" CONTENT
            "Name: ${pc_name}\nDescription: Vendored ${pc_name}\nVersion: ${version}\nCflags: -I${include_dir}\nLibs: -L$<TARGET_FILE_DIR:${target}> -l${target} ${extra_libs}\n")
endfunction()

set(_ff_openmpt "")

if (TARGET libfiles-openmpt)
    set(_ff_openmpt --enable-libopenmpt)
    if (APPLE)
        set(_ff_cxx_lib "-lc++ -lm")
    else ()
        set(_ff_cxx_lib "-lstdc++ -lm")
    endif ()
    _ff_describe_vendored(libopenmpt libfiles-openmpt 0.8.10
            "${openmpt_SOURCE_DIR}" "${_ff_cxx_lib}")
endif ()

# libfiles' zlib-ng: its generated headers and the fetched tree, as -I for each.
if (TARGET libfiles-zlib)
    _ff_describe_vendored(zlib libfiles-zlib 1.3.1
            "$<JOIN:$<TARGET_PROPERTY:libfiles-zlib,INTERFACE_INCLUDE_DIRECTORIES>, -I>" "")
endif ()

# FFmpeg's own AV1 decoder only drives a hardware accelerator, so without libdav1d an AV1 file has
# no software decoder at all: no thumbnail, no preview, and no playback where the GPU cannot decode
# AV1. libfiles' dav1d is already linked for AVIF; this registers it with libavcodec too.
set(_ff_dav1d "")

if (TARGET libfiles-dav1d)
    set(_ff_dav1d --enable-libdav1d)
    _ff_describe_vendored(dav1d libfiles-dav1d 1.5.5
            "$<JOIN:$<TARGET_PROPERTY:libfiles-dav1d,INTERFACE_INCLUDE_DIRECTORIES>, -I>" "-lpthread -lm")
endif ()

# Movies are written here, not by the platform as on Windows (src/av_movie_writer.cpp): AV1 by the libaom
# libfiles already builds for AVIF, and AAC by FFmpeg's own encoder, which needs nothing external. Only the
# encoder is wanted of libaom: libfiles builds it without its decoder, so FFmpeg's libaom decoder - which would
# be configured with the library, and reference a decoder interface the archive does not have - is turned
# off, and libdav1d stays the software AV1 decoder. The 3.15.3 is libfiles' pin; configure asks for 2.0.0.
set(_ff_encoders "")

if (TARGET libfiles-aom)
    set(_ff_encoders
            --enable-libaom
            --enable-encoder=aac,libaom_av1
            --disable-decoder=libaom_av1)
    _ff_describe_vendored(aom libfiles-aom 3.15.3
            "$<JOIN:$<TARGET_PROPERTY:libfiles-aom,INTERFACE_INCLUDE_DIRECTORIES>, -I>" "-lpthread -lm")
endif ()

# bzlib and lzma have no pkg-config path in configure at all -- it probes them with a hard coded
# -lbz2 and -llzma -- so the vendored archives are staged under the names it looks for. Naming the
# system copies instead would put a second bzip2 and a second lzma in a binary that already links
# the vendored ones.
set(_ff_libdir "${CMAKE_BINARY_DIR}/third-party/ffmpeg/lib")
set(_ff_compression "")

if (TARGET libfiles-bzip2 AND TARGET libfiles-lzma)
    set(_ff_compression
            --enable-bzlib
            --enable-lzma
            "--extra-cflags=-I$<JOIN:$<TARGET_PROPERTY:libfiles-bzip2,INTERFACE_INCLUDE_DIRECTORIES>, -I> -I${lzma_SOURCE_DIR}/src/liblzma/api"
            "--extra-ldflags=-L${_ff_libdir}")

    add_custom_command(
            OUTPUT "${_ff_libdir}/libbz2.a" "${_ff_libdir}/liblzma.a"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_ff_libdir}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:libfiles-bzip2>" "${_ff_libdir}/libbz2.a"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:libfiles-lzma>" "${_ff_libdir}/liblzma.a"
            DEPENDS libfiles-bzip2 libfiles-lzma
            COMMENT "Staging vendored bzip2 and lzma as libbz2.a and liblzma.a for FFmpeg's configure")

    add_custom_target(libfiles-ffmpeg-compression
            DEPENDS "${_ff_libdir}/libbz2.a" "${_ff_libdir}/liblzma.a")
endif ()

# A sanitizer build instruments the libraries configure probes through pkg-config and links against, which libfiles
# builds with the sanitizers, so configure's test programs must link the sanitizer runtime too. Only that link is
# changed: FFmpeg's own archives keep the flags above, and every other build's configure line is the same.
set(_ff_sanitizer_args "")

get_directory_property(_ff_link_options LINK_OPTIONS)
foreach(_ff_option IN LISTS _ff_link_options)
    if(_ff_option MATCHES "^-fsanitize=")
        list(APPEND _ff_sanitizer_args "--extra-ldflags=${_ff_option}")
    endif()
endforeach()

# FFmpeg builds static libraries and no shared ones unless told otherwise, and has had no libpostproc
# since 8.0, so none of those is named. --disable-autodetect keeps the result independent of whatever
# happens to be installed on the build machine, at the price of having to name everything wanted.
#
# zlib is named back because --disable-autodetect had silently taken it, and with it the thirty-odd
# decoders that depend on it -- APNG, EXR, TSCC, ZMBV and the screen-capture family are all present
# in the Windows config and were absent here.
#
# --disable-network to match the Windows config, which has never had it. Nothing in a local media
# organizer opens a socket, and it removes the RTP, RTSP, SAP and SDP demuxers from the attack
# surface along with the protocol layer beneath them.
#
# Diffractor is a broad-support reader: every decoder and demuxer is wanted, and no encoder is but the two
# above that write a movie on Linux. The encoder, muxer, filter, device and protocol switches below are the
# Windows configure line from docs/third-party.md, which this had not been matching -- the whole encoder and
# muxer set was being compiled in here. file is the one intentional protocol. The muxers named are the
# containers Edit's lossless audio and video edits copy a file back into, packets as they are, and the movie
# writer's MP4; no other is built.
#
# --enable-small is deliberately absent. It buys a smaller binary by stripping codec and profile
# names and by sending H.264 macroblocks, MPEG motion compensation and swscale output down their
# slow generic paths, and here it would also compile the whole library at -Os rather than -O3.
ExternalProject_Add(libfiles-ffmpeg-build
        SOURCE_DIR "${_ff_stage}"
        DOWNLOAD_COMMAND "${CMAKE_COMMAND}" -E copy_directory "${_ff_src}" "${_ff_stage}"
        CONFIGURE_COMMAND "${CMAKE_COMMAND}" -E env "PKG_CONFIG_PATH=${_ff_pkgconfig}"
        "${_ff_stage}/configure"
        --prefix=${_ff_prefix}
        --disable-programs
        --disable-doc
        --disable-avdevice
        --disable-avfilter
        --disable-autodetect
        --disable-network
        --disable-encoders
        ${_ff_encoders}
        --disable-muxers
        --enable-muxer=mov,mp4,ipod,tgp,tg2,matroska,webm,mpegts,avi,asf,flv,mp3,flac,ogg,oga,opus,wav,aiff,adts
        --disable-devices
        --disable-filters
        --disable-protocols
        --enable-protocol=file
        --enable-zlib
        ${_ff_compression}
        ${_ff_sanitizer_args}
        --enable-pic
        ${_ff_openmpt}
        ${_ff_dav1d}
        BUILD_COMMAND make -j${_ff_jobs}
        INSTALL_COMMAND make install
        BUILD_IN_SOURCE 1
        BUILD_BYPRODUCTS ${_ff_archives}
        LOG_DOWNLOAD ON
        LOG_CONFIGURE ON
        LOG_BUILD ON
        LOG_INSTALL ON
        USES_TERMINAL_BUILD OFF
)

# Restage when FFmpeg's own pin changes, and only then: file(CONFIGURE) rewrites the stamp only when
# its content differs, so another library's pin leaves this build alone.
file(READ "${CMAKE_CURRENT_LIST_DIR}/../dd-dependencies.json" _ff_pins)
string(JSON _ff_pin GET "${_ff_pins}" dependencies ffmpeg)
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/third-party/ffmpeg/pin.json" CONTENT "${_ff_pin}" @ONLY)
ExternalProject_Add_StepDependencies(libfiles-ffmpeg-build download
        "${CMAKE_BINARY_DIR}/third-party/ffmpeg/pin.json")

# The install tree is the only place libavutil/avconfig.h exists: it is generated by configure, so
# the source directory cannot stand in for it.
file(MAKE_DIRECTORY "${_ff_prefix}/include")

add_library(libfiles-ffmpeg INTERFACE)
# FFmpeg's headers are a library's, not Diffractor's: they take the system headers' warning level.
target_include_directories(libfiles-ffmpeg SYSTEM INTERFACE "${_ff_prefix}/include")
set(_ff_link ${_ff_archives}
        libfiles-openmpt libfiles-bzip2 libfiles-lzma libfiles-zlib libfiles-dav1d)
if(TARGET libfiles-aom)
    list(APPEND _ff_link libfiles-aom)
endif()
if(APPLE)
    target_link_libraries(libfiles-ffmpeg INTERFACE ${_ff_link})
else()
    list(JOIN _ff_link "," _ff_link_group)
    target_link_libraries(libfiles-ffmpeg INTERFACE "$<LINK_GROUP:RESCAN,${_ff_link_group}>")
endif()
target_link_libraries(libfiles-ffmpeg INTERFACE m ${CMAKE_DL_LIBS})

# configure links a probe against the archives named in the .pc files, so they have to be on disk
# before the external project starts rather than merely before the application links.
foreach (_ff_dep IN ITEMS libfiles-openmpt libfiles-zlib libfiles-dav1d libfiles-aom libfiles-ffmpeg-compression)
    if (TARGET ${_ff_dep})
        add_dependencies(libfiles-ffmpeg-build ${_ff_dep})
    endif ()
endforeach ()

# An external project is not a CMake target on the link line, so the application has to be told to
# wait for it explicitly.
add_dependencies(libfiles-ffmpeg libfiles-ffmpeg-build)

add_library(libfiles::ffmpeg ALIAS libfiles-ffmpeg)
