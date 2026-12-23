# LibRaw, for libfiles' consumers' camera raw decoding - and, with the DNG SDK beside it, DNG decoding:
# fetched as the release archive at its SHA-256 (cmake/dd-dependencies.json) and built by this recipe as
# libfiles::raw, from its library's sources - without RawSpeed, the samples or the placeholder units -
# with the DNG SDK (USE_DNGSDK), X3F (USE_X3FTOOLS) and libjpeg (USE_JPEG). A caller that hands LibRaw a dng_host decodes
# DNGs through the SDK, JPEG XL ones among them. The fetched tree is upstream's own, unmodified.
# CMakeLists.txt includes this when LIBFILES_RAW is on.
#
# A consumer defines LibRaw's build switches - LIBRAW_NODLL, USE_DNGSDK and the rest - itself before it
# includes libraw/libraw.h, so they are this library's own.

include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/dependencies.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/jpeg.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/dng.cmake")

dd_dependency_arguments("${CMAKE_CURRENT_LIST_DIR}/dd-dependencies.json" libraw _lf_raw_acquisition)
FetchContent_Declare(libraw ${_lf_raw_acquisition} SOURCE_SUBDIR "no-cmake-project")
FetchContent_MakeAvailable(libraw)

set(_lf_raw_src "${libraw_SOURCE_DIR}")

set(_lf_raw_sources
    src/decoders/canon_600.cpp src/decoders/crx.cpp src/decoders/decoders_dcraw.cpp
    src/decoders/decoders_libraw.cpp src/decoders/decoders_libraw_dcrdefs.cpp src/decoders/dng.cpp
    src/decoders/fp_dng.cpp src/decoders/fuji_compressed.cpp src/decoders/generic.cpp
    src/decoders/kodak_decoders.cpp src/decoders/load_mfbacks.cpp src/decoders/olympus14.cpp
    src/decoders/pana8.cpp src/decoders/smal.cpp src/decoders/sonycc.cpp src/decoders/unpack.cpp
    src/decoders/unpack_thumb.cpp src/decompressors/losslessjpeg.cpp src/demosaic/aahd_demosaic.cpp
    src/demosaic/ahd_demosaic.cpp src/demosaic/dcb_demosaic.cpp src/demosaic/dht_demosaic.cpp
    src/demosaic/misc_demosaic.cpp src/demosaic/xtrans_demosaic.cpp src/integration/dngsdk_glue.cpp
    src/integration/rawspeed_glue.cpp src/libraw_c_api.cpp src/libraw_datastream.cpp
    src/metadata/adobepano.cpp src/metadata/canon.cpp src/metadata/ciff.cpp src/metadata/cr3_parser.cpp
    src/metadata/epson.cpp src/metadata/exif_gps.cpp src/metadata/fuji.cpp
    src/metadata/hasselblad_model.cpp src/metadata/identify.cpp src/metadata/identify_tools.cpp
    src/metadata/kodak.cpp src/metadata/leica.cpp src/metadata/makernotes.cpp
    src/metadata/mediumformat.cpp src/metadata/minolta.cpp src/metadata/misc_parsers.cpp
    src/metadata/nikon.cpp src/metadata/normalize_model.cpp src/metadata/olympus.cpp src/metadata/p1.cpp
    src/metadata/pentax.cpp src/metadata/samsung.cpp src/metadata/sony.cpp src/metadata/tiff.cpp
    src/postprocessing/aspect_ratio.cpp src/postprocessing/dcraw_process.cpp
    src/postprocessing/mem_image.cpp src/postprocessing/postprocessing_aux.cpp
    src/postprocessing/postprocessing_utils.cpp src/postprocessing/postprocessing_utils_dcrdefs.cpp
    src/preprocessing/ext_preprocess.cpp src/preprocessing/raw2image.cpp
    src/preprocessing/subtract_black.cpp src/tables/cameralist.cpp src/tables/colorconst.cpp
    src/tables/colordata.cpp src/tables/wblists.cpp src/utils/curves.cpp src/utils/decoder_info.cpp
    src/utils/init_close_utils.cpp src/utils/open.cpp src/utils/phaseone_processing.cpp
    src/utils/read_utils.cpp src/utils/thumb_utils.cpp src/utils/utils_dcraw.cpp
    src/utils/utils_libraw.cpp src/write/apply_profile.cpp src/write/file_write.cpp
    src/write/tiff_writer.cpp src/x3f/x3f_parse_process.cpp src/x3f/x3f_utils_patched.cpp)
list(TRANSFORM _lf_raw_sources PREPEND "${_lf_raw_src}/")

add_library(libfiles-raw STATIC ${_lf_raw_sources})
add_library(libfiles::raw ALIAS libfiles-raw)

# Its datastream header redefines the DNG SDK's feature switches, which GCC warns of in all but a system
# header, so it reaches consumers as one.
target_include_directories(libfiles-raw SYSTEM PUBLIC "${_lf_raw_src}")
target_link_libraries(libfiles-raw PUBLIC libfiles::dng libfiles::jpeg)

# LibRaw's linear-curve path for 8-bit DNG rasters writes only half of its raw store, and without this switch the
# other half is whatever the heap held. LIBRAW_CALLOC_RAWSTORE makes LibRaw zero its raw store instead.
target_compile_definitions(libfiles-raw PRIVATE LIBRAW_NODLL LIBRAW_LIBRARY_BUILD LIBRAW_BUILDLIB USE_DNGSDK USE_JPEG USE_X3FTOOLS
    QT_NO_DEBUG QT_LARGEFILE_SUPPORT LIBRAW_CALLOC_RAWSTORE)

# The datastream constructors that take a wide path exist only where the OS takes one.
if(WIN32)
    target_compile_definitions(libfiles-raw PRIVATE LIBRAW_WIN32_UNICODEPATHS UNICODE _UNICODE)
endif()

target_compile_features(libfiles-raw PUBLIC cxx_std_23)
set_target_properties(libfiles-raw PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Upstream is not warning-clean, and it is not libfiles' to fix.
target_compile_options(libfiles-raw PRIVATE -w)

# LibRaw's lossless JPEG decoder shifts by len - 1 where len can be 0 (ljpeg_diff): a zero difference, or the zero bits
# an end of file supplies. Upstream is not patched, so its shifts recover under the GCC sanitizer build: UBSan still
# prints each report with its stack, and the run goes on. Every other check stays fatal.
if(LIBFILES_SANITIZE AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(libfiles-raw PRIVATE -fsanitize-recover=shift)
endif()
