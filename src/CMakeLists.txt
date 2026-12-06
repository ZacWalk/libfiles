# libfiles' own objects, made in a directory scope of their own for one flag. The codecs report errors through
# callbacks libfiles gives them - libjpeg's error_exit, libpng's error function - which throw, and those exceptions
# unwind through the codecs' C frames back to libfiles' catch. MSVC's contract for that is /EHs: under /EHsc an
# optimized build may assume that a function declared extern "C" never throws, and drop a catch, or a destructor,
# around a call to one. /EHsc reaches every target from CMake's default CMAKE_CXX_FLAGS, and from a consumer's
# add_compile_options, and a later /EHs does not clear its "c", so both are taken out here, where only libfiles'
# own target is made; the codecs' targets, made beside the recipes, keep what their build gives them.
# ../CMakeLists.txt lists the sources in _lf_sources and adds the rest - /EHs among it.
if(MSVC)
    string(REGEX REPLACE "(^| )[/-]EH[^ ]*" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    get_directory_property(_lf_options COMPILE_OPTIONS)
    list(FILTER _lf_options EXCLUDE REGEX "[/-]EH")
    set_directory_properties(PROPERTIES COMPILE_OPTIONS "${_lf_options}")
endif()

add_library(libfiles STATIC ${_lf_sources})

if(LIBFILES_PNG)
    add_library(libfiles_png STATIC ${_lf_png_encoder_sources})
endif()
