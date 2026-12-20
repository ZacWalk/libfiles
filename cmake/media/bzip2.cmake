# This file is part of libfiles
# Copyright 2026  Zac Walker
#
# Purpose: Build bzip2, fetched at its pinned release, as libfiles::bzip2.
#
# Imported from the bzip2.vcxproj of the copy once vendored here, by tools/import_vcxproj.py. The
# release builds unchanged: the copy spelled four POSIX names the MSVC way, and the vendored policy's
# _CRT_NONSTDC_NO_WARNINGS takes the release's own spellings. Compiler and linker flags are not
# restated here: libfiles_media_target in cmake/media.cmake owns the common policy.

include_guard(GLOBAL)

add_library(libfiles-bzip2 STATIC
        "${bzip2_SOURCE_DIR}/blocksort.c"
        "${bzip2_SOURCE_DIR}/bzip2.c"
        "${bzip2_SOURCE_DIR}/bzlib.c"
        "${bzip2_SOURCE_DIR}/compress.c"
        "${bzip2_SOURCE_DIR}/crctable.c"
        "${bzip2_SOURCE_DIR}/decompress.c"
        "${bzip2_SOURCE_DIR}/huffman.c"
        "${bzip2_SOURCE_DIR}/randtable.c"
)

target_include_directories(libfiles-bzip2 PUBLIC
        "${bzip2_SOURCE_DIR}"
)

if (WIN32)
    target_compile_definitions(libfiles-bzip2 PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:UNICODE>" "$<$<COMPILE_LANGUAGE:C,CXX>:_UNICODE>")
endif ()

libfiles_media_target(libfiles-bzip2)

add_library(libfiles::bzip2 ALIAS libfiles-bzip2)
