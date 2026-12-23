# This file is part of libfiles
# Copyright 2026  Zac Walker
#
# Purpose: Supply the release metadata and acknowledge the legacy MSVC preprocessor mode.

# The release's svn_version.h expects these definitions from its autotools build.
file(STRINGS "${openmpt_SOURCE_DIR}/configure.ac" openmpt_metadata
     REGEX "^AC_DEFINE\\(\\[MPT_(SVNURL|SVNVERSION|SVNDATE|PACKAGE)\\],")
foreach(entry IN LISTS openmpt_metadata)
    if (entry MATCHES "^AC_DEFINE\\(\\[(MPT_[A-Z]+)\\], \\[([^]]+)\\],")
        set_property(SOURCE "${openmpt_SOURCE_DIR}/common/version.cpp" APPEND PROPERTY
                     COMPILE_DEFINITIONS "${CMAKE_MATCH_1}=${CMAKE_MATCH_2}")
    endif ()
endforeach()

if (MSVC)
    target_compile_definitions(libfiles-openmpt PRIVATE MPT_CHECK_CXX_IGNORE_PREPROCESSOR)
endif ()