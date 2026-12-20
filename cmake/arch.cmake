# The architecture libfiles is being built FOR, for the codec recipes that choose SIMD sources by it:
# _lf_arch, in lower case; _lf_x86 - x86_64, i386, or empty for any other; and _lf_arm64 - aarch64 for
# 64-bit Arm, or empty. CMAKE_SYSTEM_PROCESSOR answers for the host on Windows and macOS, so a Win32 or
# ARM64 build on an x64 machine would read as x64, and an x86_64 build on Apple Silicon as arm64: MSVC
# states the compiler's own, and a single CMAKE_OSX_ARCHITECTURES the one being built. Included by each
# recipe, in the scope that includes the recipe.

enable_language(C)

if(MSVC AND CMAKE_VS_PLATFORM_NAME)
    set(_lf_arch "${CMAKE_VS_PLATFORM_NAME}")
elseif(MSVC AND CMAKE_C_COMPILER_ARCHITECTURE_ID)
    set(_lf_arch "${CMAKE_C_COMPILER_ARCHITECTURE_ID}")
elseif(APPLE AND "${CMAKE_OSX_ARCHITECTURES}" MATCHES "^[^;]+$")
    set(_lf_arch "${CMAKE_OSX_ARCHITECTURES}")
else()
    set(_lf_arch "${CMAKE_SYSTEM_PROCESSOR}")
endif()
string(TOLOWER "${_lf_arch}" _lf_arch)

set(_lf_x86 "")
if(_lf_arch MATCHES "^(x64|amd64|x86_64)$")
    set(_lf_x86 "x86_64")
elseif(_lf_arch MATCHES "^(win32|x86|i[3-6]86)$")
    set(_lf_x86 "i386")
endif()

# MSVC and Apple say arm64, Linux aarch64. ARM64EC - Windows' ARM64 code that keeps x64's conventions - is
# neither.
set(_lf_arm64 "")
if(_lf_arch MATCHES "^(arm64|aarch64)$")
    set(_lf_arm64 "aarch64")
endif()
