# Shared media libraries for Diffractor and ImageWalker 3.0. The file/PNG libraries do
# not link these targets, and builds without LIBFILES_MEDIA never acquire them.
include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/dependencies.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/arch.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/nasm.cmake")

function(libfiles_media_target target)
    set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 17)
    if(MSVC)
        target_compile_options(${target} PRIVATE
            "$<$<COMPILE_LANGUAGE:C,CXX>:/W0;/utf-8;/bigobj;/FS;/MP>"
            $<$<COMPILE_LANGUAGE:CXX>:/EHsc>)
        target_compile_definitions(${target} PRIVATE
            "$<$<COMPILE_LANGUAGE:C,CXX>:_CRT_SECURE_NO_WARNINGS;_CRT_NONSTDC_NO_WARNINGS>")
    else()
        target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-w>)
    endif()
endfunction()

foreach(dependency IN ITEMS bzip2 lzma openmpt ffmpeg)
    dd_dependency_arguments("${CMAKE_CURRENT_LIST_DIR}/dd-dependencies.json" ${dependency} acquisition)
    FetchContent_Declare(${dependency} ${acquisition} SOURCE_SUBDIR no-cmake-project)
    FetchContent_MakeAvailable(${dependency})
endforeach()

include("${CMAKE_CURRENT_LIST_DIR}/media/bzip2.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/media/lzma.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/media/openmpt.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/media/FFmpeg.cmake")
