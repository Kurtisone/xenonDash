# runtime_fidelityfx.cmake — Optional AMD FidelityFX integration via FetchContent
#
# Expects RUNTIME_ENABLE_FIDELITYFX to be set before inclusion.
# On success, creates the amd_fidelityfx_vk target
# and sets RUNTIME_FIDELITYFX_SOURCE_DIR to the fetched SDK root.

if(NOT RUNTIME_ENABLE_FIDELITYFX)
    return()
endif()

# ── Dependency validation ────────────────────────────────────────────────
if(NOT WIN32)
    find_package(Vulkan QUIET)
    if(NOT Vulkan_FOUND)
        message(WARNING
            "RUNTIME_ENABLE_FIDELITYFX requires the Vulkan SDK but it was not found.\n"
            "Install the LunarG Vulkan SDK: https://vulkan.lunarg.com/sdk/home\n"
            "Disabling FidelityFX.")
        set(RUNTIME_ENABLE_FIDELITYFX OFF CACHE BOOL "" FORCE)
        return()
    elseif(Vulkan_VERSION VERSION_LESS "1.3.250")
        message(WARNING
            "RUNTIME_ENABLE_FIDELITYFX requires Vulkan SDK >= 1.3.250 "
            "(found ${Vulkan_VERSION}).\n"
            "Update via: https://vulkan.lunarg.com/sdk/home\n"
            "Disabling FidelityFX.")
        set(RUNTIME_ENABLE_FIDELITYFX OFF CACHE BOOL "" FORCE)
        return()
    else()
        find_program(_runtime_glslc glslc)
        find_program(_runtime_glslang glslangValidator)
        if(NOT _runtime_glslc AND NOT _runtime_glslang)
            message(WARNING
                "RUNTIME_ENABLE_FIDELITYFX requires Vulkan shader tools "
                "(glslc or glslangValidator) but neither was found.\n"
                "Install the full LunarG Vulkan SDK: https://vulkan.lunarg.com/sdk/home\n"
                "Disabling FidelityFX.")
            set(RUNTIME_ENABLE_FIDELITYFX OFF CACHE BOOL "" FORCE)
            unset(_runtime_glslc CACHE)
            unset(_runtime_glslang CACHE)
            return()
        endif()
        unset(_runtime_glslc CACHE)
        unset(_runtime_glslang CACHE)
    endif()
endif()

# ── Fetch FidelityFX SDK ─────────────────────────────────────────────────
include(FetchContent)
FetchContent_Declare(
    fidelityfx
    GIT_REPOSITORY https://github.com/runtime/FidelityFX-SDK.git
    GIT_TAG        eee08db1688ac3d1275a70b728f4a8ba22914213
    GIT_SHALLOW    OFF
)
FetchContent_GetProperties(fidelityfx)
if(NOT fidelityfx_POPULATED)
    FetchContent_Populate(fidelityfx)
endif()

set(RUNTIME_FIDELITYFX_SOURCE_DIR "${fidelityfx_SOURCE_DIR}" CACHE INTERNAL
    "Root of the fetched FidelityFX SDK source tree")

# ── Backend selection ────────────────────────────────────────────────────
set(FFX_API_BACKEND VK_X64 CACHE STRING "" FORCE)

# ── Build FidelityFX ─────────────────────────────────────────────────────
set(FFX_API_ENABLE_FRAMEGEN_PROVIDER OFF CACHE BOOL "" FORCE)
if(WIN32)
    set(FFX_API_AUTO_COMPILE_SHADERS ON CACHE BOOL "" FORCE)
else()
    set(FFX_API_AUTO_COMPILE_SHADERS OFF CACHE BOOL "" FORCE)
endif()
add_subdirectory("${fidelityfx_SOURCE_DIR}/ffx-api" "${fidelityfx_BINARY_DIR}/ffx-api" EXCLUDE_FROM_ALL)

# The upstream FidelityFX targets expose source-tree include paths in
# INTERFACE_INCLUDE_DIRECTORIES, which breaks our install export checks.
# We only link against these targets internally, so no public includes are
# needed on the exported interface.
if(TARGET amd_fidelityfx_vk)
    set_target_properties(amd_fidelityfx_vk PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES ""
    )
endif()

# FidelityFX's toolchain.cmake force-sets CMAKE_GENERATOR_PLATFORM (for VS generators).
# With Ninja this variable is invalid and poisons every subsequent try_compile() call.
# Clear it from the cache.
unset(CMAKE_GENERATOR_PLATFORM CACHE)
