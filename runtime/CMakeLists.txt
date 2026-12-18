# Runtime de XenonDash (dérivé de Runtime) : bibliothèque runtime et outil de codegen runtime.
# Construit par tools/runtime.py (out/runtime) ; importé par cmake/xenondash_runtime.cmake.
cmake_minimum_required(VERSION 3.25)

if(APPLE)
    set(RUNTIME_LANGUAGES C CXX OBJC OBJCXX)
else()
    set(RUNTIME_LANGUAGES C CXX)
endif()

project(Runtime
    VERSION 0.10.0
    LANGUAGES ${RUNTIME_LANGUAGES}
    DESCRIPTION "Xbox 360 Recompilation SDK"
)
# Floor only: bump MAJOR.MINOR for API changes. Patch is derived from git tags
# in cmake/rt_version.cmake. See docs/RELEASING.md.

#==========================================================
# Build Options
#==========================================================
option(RUNTIME_BUILD_TESTS       "Build PPC instruction and unit tests" OFF)
option(RUNTIME_ENABLE_SANITIZERS "Enable UndefinedBehaviorSanitizer" OFF)
option(RUNTIME_ENABLE_FIDELITYFX "Enable optional AMD FidelityFX integration (experimental)" OFF)
option(RUNTIME_ENABLE_TRACY                "Enable Tracy profiler integration" OFF)
option(RUNTIME_ENABLE_PERF_COUNTERS        "Enable lightweight perf counter registry and overlay" ON)
# Propagate profiling defines globally (compiled out in Release)
if(RUNTIME_ENABLE_TRACY)
    add_compile_definitions($<$<NOT:$<CONFIG:Release>>:RUNTIME_ENABLE_PROFILING>)
endif()
if(RUNTIME_ENABLE_PERF_COUNTERS)
    add_compile_definitions(RUNTIME_ENABLE_PERF_COUNTERS)
endif()

# Graphics backend selection
# D3D12: Windows only, ON by default.
# Vulkan: Cross-platform, ON by default everywhere. Windows builds both
# backends by default; the active one is chosen at runtime (gpu_backend cvar).
if(WIN32)
    option(RUNTIME_USE_D3D12  "Enable D3D12 graphics backend" ON)
    option(RUNTIME_USE_VULKAN "Enable Vulkan graphics backend" ON)
else()
    set(RUNTIME_USE_D3D12 OFF)
    option(RUNTIME_USE_VULKAN "Enable Vulkan graphics backend" ON)
endif()

if(NOT RUNTIME_USE_D3D12 AND NOT RUNTIME_USE_VULKAN)
    message(FATAL_ERROR "At least one graphics backend must be enabled (RUNTIME_USE_D3D12 or RUNTIME_USE_VULKAN)")
endif()

if (RUNTIME_ENABLE_FIDELITYFX AND
    NOT (RUNTIME_USE_VULKAN OR RUNTIME_USE_D3D12))
    message(FATAL_ERROR
        "RUNTIME_ENABLE_FIDELITYFX requires at least one graphics backend")
endif()

# Root of the SDK source tree
set(RUNTIME_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")

# SDK install support
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/runtime_helpers.cmake)

if(APPLE)
    # Keep app bundles and command-line launches able to find dylibs staged
    # beside the executable.
    list(APPEND CMAKE_INSTALL_RPATH
        "@loader_path"
        "@loader_path/../${CMAKE_INSTALL_LIBDIR}"
    )
    set(CMAKE_INSTALL_RPATH_USE_LINK_PATH ON)
elseif(UNIX AND NOT APPLE)
    # Keep installed binaries self-contained by resolving shared libs relative
    # to the install prefix (for example, bin -> ../lib).
    set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)
    list(APPEND CMAKE_INSTALL_RPATH
        "$ORIGIN"
        "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}"
    )
    set(CMAKE_INSTALL_RPATH_USE_LINK_PATH ON)
elseif(APPLE)
    # Use loader-relative install names on macOS so installed binaries remain
    # self-contained within the install prefix.
    list(APPEND CMAKE_INSTALL_RPATH
        "@loader_path"
        "@loader_path/../${CMAKE_INSTALL_LIBDIR}"
    )
    set(CMAKE_INSTALL_RPATH_USE_LINK_PATH ON)
endif()

# Enforce a Clang toolchain (LLVM Clang or Apple's Clang)
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(Apple)?Clang$")
    message(FATAL_ERROR "Runtime requires the Clang compiler (LLVM Clang or AppleClang). Please set CMAKE_CXX_COMPILER to clang++")
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    if(CMAKE_CXX_COMPILER_VERSION VERSION_LESS "18.0")
        message(FATAL_ERROR "Runtime requires Clang 18 or newer (found ${CMAKE_CXX_COMPILER_VERSION})")
    endif()
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    if(CMAKE_CXX_COMPILER_VERSION VERSION_LESS "16.0")
        message(FATAL_ERROR "Runtime requires AppleClang 16 or newer / Xcode 16+ for C++23 support (found ${CMAKE_CXX_COMPILER_VERSION})")
    endif()
endif()

# Enforce x64 architecture
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Runtime only supports 64-bit architectures (x86_64 or ARM64)")
endif()

# Set C++23 standard
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_DEBUG_POSTFIX d)
set(CMAKE_RELWITHDEBINFO_POSTFIX rd)

# CMAKE_<CONFIG>_POSTFIX seeds libraries only, so without this every config of an
# executable installs over the last one.
function(rt_config_postfix target)
    set_target_properties(${target} PROPERTIES
        DEBUG_POSTFIX "${CMAKE_DEBUG_POSTFIX}"
        RELWITHDEBINFO_POSTFIX "${CMAKE_RELWITHDEBINFO_POSTFIX}")
endfunction()

if(NOT WIN32)
    # Use appropriate code model based on architecture
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64" AND NOT APPLE)
        # Large code model on Linux x86_64 for linking with very large recompiled executables (35MB+).
        # macOS uses small: the ld64 linker on macOS 15+ rejects text relocations produced
        # by -mcmodel=large, and macOS maps binaries in the low address space so ±2GB is sufficient.
        add_compile_options(-mcmodel=large)
    else()
        add_compile_options(-mcmodel=small)
    endif()
    # Position-independent code for all targets
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

# Global compile options
add_compile_options(
    -fno-strict-aliasing
    -ffp-model=strict
    $<$<CONFIG:DEBUG>:-g>
    $<$<CONFIG:DEBUG>:-O0>
    $<$<CONFIG:RELEASE>:-O3>
    $<$<CONFIG:RELEASE>:-DNDEBUG>
    -fno-char8_t
)

if(NOT MSVC AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    add_compile_options(-msse4.1)
endif()

# Platform detection (supports AMD64 and ARM64)
set(RT_TARGET_PROCESSOR "${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    list(LENGTH CMAKE_OSX_ARCHITECTURES RT_OSX_ARCH_COUNT)
    if(RT_OSX_ARCH_COUNT GREATER 1)
        message(FATAL_ERROR "Runtime macOS presets expect a single CMAKE_OSX_ARCHITECTURES value")
    endif()
    list(GET CMAKE_OSX_ARCHITECTURES 0 RT_TARGET_PROCESSOR)
endif()

if(WIN32)
    if(RT_TARGET_PROCESSOR MATCHES "AMD64|x86_64")
        set(RT_PLATFORM "win-amd64")
    elseif(RT_TARGET_PROCESSOR MATCHES "aarch64|ARM64|arm64")
        set(RT_PLATFORM "win-arm64")
    else()
        message(FATAL_ERROR "Unsupported Windows architecture: ${RT_TARGET_PROCESSOR}")
    endif()
    add_compile_definitions(RT_PLATFORM_WINDOWS=1)
elseif(UNIX AND NOT APPLE)
    if(RT_TARGET_PROCESSOR MATCHES "AMD64|x86_64")
        set(RT_PLATFORM "linux-amd64")
    elseif(RT_TARGET_PROCESSOR MATCHES "aarch64|ARM64|arm64")
        set(RT_PLATFORM "linux-arm64")
    else()
        set(RT_PLATFORM "linux-${RT_TARGET_PROCESSOR}")
    endif()
    add_compile_definitions(RT_PLATFORM_LINUX=1)
elseif(APPLE)
    if(RT_TARGET_PROCESSOR MATCHES "AMD64|x86_64")
        set(RT_PLATFORM "mac-amd64")
    elseif(RT_TARGET_PROCESSOR MATCHES "aarch64|ARM64|arm64")
        set(RT_PLATFORM "mac-arm64")
    else()
        set(RT_PLATFORM "mac-${RT_TARGET_PROCESSOR}")
    endif()
    add_compile_definitions(RT_PLATFORM_MAC=1)
else()
    message(FATAL_ERROR "Unsupported platform. Runtime supports Windows, Linux, and macOS only.")
endif()

# Build config as compile definition (multi-config generators don't know config at configure time)
add_compile_definitions(RUNTIME_BUILD_CONFIG="$<CONFIG>")

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/rt_pch.cmake)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/rt_version.cmake)
# XenonDash : le runtime fait partie du dépôt XenonDash (runtime/). Sa version ne dépend plus des étiquettes git v* de
# l'ancien dépôt runtime (git describe lancé ici lirait celles de XenonDash) : version fixe du projet. L'identité d'une
# construction est l'empreinte des sources (tools/runtime.py, out/runtime/stage/fingerprint.json).
set(RUNTIME_FULL_VERSION "${PROJECT_VERSION}")

# Strip the -id trailer (if any) for the numeric-only version.
string(REGEX REPLACE "-.*$" "" RUNTIME_NUMERIC_VERSION "${RUNTIME_FULL_VERSION}")

# Parse up to 4 numeric components for consumers that want integer access.
string(REGEX MATCH "^([0-9]+)\\.([0-9]+)(\\.([0-9]+))?(\\.([0-9]+))?" _ "${RUNTIME_NUMERIC_VERSION}")
set(RUNTIME_DERIVED_MAJOR "${CMAKE_MATCH_1}")
set(RUNTIME_DERIVED_MINOR "${CMAKE_MATCH_2}")
if(CMAKE_MATCH_4)
    set(RUNTIME_DERIVED_PATCH "${CMAKE_MATCH_4}")
else()
    set(RUNTIME_DERIVED_PATCH "0")
endif()
if(CMAKE_MATCH_6)
    set(RUNTIME_DERIVED_TWEAK "${CMAKE_MATCH_6}")
else()
    set(RUNTIME_DERIVED_TWEAK "0")
endif()

set(RUNTIME_FLOOR_VERSION
    "${RUNTIME_DERIVED_MAJOR}.${RUNTIME_DERIVED_MINOR}.${RUNTIME_DERIVED_PATCH}")

rt_version_channel(RUNTIME_VERSION_CHANNEL VERSION "${RUNTIME_FULL_VERSION}")

# Generate version header -- must run after RT_PLATFORM is set
# Timestamp is set at configure time -- intentionally not updated on every rebuild
string(TIMESTAMP RUNTIME_BUILD_TIMESTAMP "%Y%m%d_%H%M")
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/include/runtime/version.h.in
    ${CMAKE_CURRENT_BINARY_DIR}/include/runtime/version.h
    @ONLY
)

# Output directories (multi-config appends /<Config>/ automatically). XenonDash : dans l'arbre de construction, pas
# dans les sources (deux constructions du runtime, p. ex. out/runtime/build et out/runtime/tests, s'y écrasaient).
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out/${RT_PLATFORM}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out/${RT_PLATFORM}")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out/${RT_PLATFORM}")

# Sanitizer support for debugging memory corruption and undefined behavior
if(RUNTIME_ENABLE_SANITIZERS)
    message(STATUS "Enabling UndefinedBehaviorSanitizer (UBSan only - ASan conflicts with custom memory mapping)")
    # Note: ASan doesn't work well with the custom mmap at 0x100000000, so we only use UBSan
    add_compile_options(-fsanitize=undefined -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=undefined)
endif()

if(RUNTIME_BUILD_TESTS)
    list(APPEND CMAKE_MODULE_PATH "${RUNTIME_ROOT}/cmake")
    list(APPEND CMAKE_MODULE_PATH "${RUNTIME_ROOT}/thirdparty/catch2/extras")
endif()

# Third-party dependencies (vendored sources only)
add_subdirectory(thirdparty)

# Enable warnings after thirdparty
add_compile_options(
    -Wall
    -Wextra
)

include_directories(${RUNTIME_ROOT}/include)

add_subdirectory(src/core)
add_subdirectory(src/filesystem)
add_subdirectory(src/ui)
add_subdirectory(src/input)
add_subdirectory(src/audio)
add_subdirectory(src/graphics)
add_subdirectory(src/system)
add_subdirectory(src/kernel)
add_subdirectory(src/codegen)
add_subdirectory(src/cli)

# Add tests subdirectory if tests are enabled
if(RUNTIME_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

include(cmake/runtime_link_audit.cmake)

# Print configuration summary
message(STATUS "===========================================")
message(STATUS "Runtime Configuration Summary:")
message(STATUS "  Version: ${RUNTIME_FULL_VERSION} (${RUNTIME_VERSION_CHANNEL})")
message(STATUS "  Platform: ${RT_PLATFORM}")
message(STATUS "  Compiler: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "  Configurations: ${CMAKE_CONFIGURATION_TYPES}")
message(STATUS "  Output Dir: ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
message(STATUS "  C++ Standard: C++${CMAKE_CXX_STANDARD}")
message(STATUS "  Graphics: D3D12=${RUNTIME_USE_D3D12} Vulkan=${RUNTIME_USE_VULKAN}")
message(STATUS "  FidelityFX: ${RUNTIME_ENABLE_FIDELITYFX}")
message(STATUS "  Tracy: ${RUNTIME_ENABLE_TRACY}")
message(STATUS "  Perf Counters: ${RUNTIME_ENABLE_PERF_COUNTERS}")
message(STATUS "===========================================")

include(cmake/runtime_export_targets.cmake)

# SDK install/export rules (skipped when consumed as a subdirectory)
if(PROJECT_IS_TOP_LEVEL)
    include(cmake/runtime_install.cmake)
else()
    # When consumed via add_subdirectory(), provide the same interface as find_package().
    # This sets RUNTIME_SHARE_DIR and makes runtime_configure_target() available.
    set(RUNTIME_SHARE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/ui" PARENT_SCOPE)
    set(RUNTIME_SHARE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/ui")
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/runtime_helpers.cmake)
    foreach(target IN LISTS RUNTIME_INSTALL_TARGETS RUNTIME_INSTALL_FIDELITYFX_TARGETS)
        get_target_property(export_name ${target} EXPORT_NAME)
        if(NOT export_name)
            set(export_name ${target})
        endif()
        if(NOT TARGET runtime::${export_name})
            add_library(runtime::${export_name} ALIAS ${target})
        endif()
    endforeach()
endif()
