#==========================================================
# SDK Install/Export Rules
#==========================================================
include(${CMAKE_CURRENT_LIST_DIR}/runtime_helpers.cmake)

install(TARGETS ${RUNTIME_INSTALL_TARGETS}
    EXPORT runtimeTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# A Debug codegen tool runs an order of magnitude slower, so only Release ships.
install(TARGETS runtime_cli
    EXPORT runtimeTargets
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    CONFIGURATIONS Release
)

if(RUNTIME_INSTALL_FIDELITYFX_TARGETS)
    install(TARGETS ${RUNTIME_INSTALL_FIDELITYFX_TARGETS}
        EXPORT runtimeTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
endif()

# Install public headers
install(DIRECTORY include/runtime
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

# Install generated version header
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/include/runtime/version.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/runtime
)

# Install vendored header-only library headers
install(DIRECTORY thirdparty/disruptorplus/include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/disruptorplus
)
install(DIRECTORY thirdparty/renderdoc/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/renderdoc
    FILES_MATCHING PATTERN "*.h"
)
install(DIRECTORY thirdparty/tomlplusplus/include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(DIRECTORY thirdparty/simde/simde
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.h"
)
install(FILES
    thirdparty/xxHash/xxhash.h
    thirdparty/xxHash/xxh3.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(FILES
    thirdparty/o1heap/o1heap/o1heap.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(FILES
    thirdparty/imgui/imgui.h
    thirdparty/imgui/imconfig.h
    thirdparty/imgui/imgui_internal.h
    thirdparty/imgui/imstb_rectpack.h
    thirdparty/imgui/imstb_textedit.h
    thirdparty/imgui/imstb_truetype.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

# Install SPIRV-Tools headers (only the public API, not opt/linker)
if(RUNTIME_USE_VULKAN)
    install(FILES
        thirdparty/spirv-tools/include/spirv-tools/libspirv.h
        thirdparty/spirv-tools/include/spirv-tools/libspirv.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/spirv-tools
    )
endif()

# Install the entry point source and RuntimeApp for SDK consumers
install(FILES
    src/ui/windowed_app_main_sdl.cpp
    src/ui/rt_app.cpp
    DESTINATION ${CMAKE_INSTALL_DATADIR}/runtime
)

# Install DXC API headers (vendored, for D3D12 backend)
if(RUNTIME_USE_D3D12)
    install(FILES
        thirdparty/dxc/include/DxbcConverter.h
        thirdparty/dxc/include/dxcapi.h
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/dxc
    )
endif()

if(APPLE AND RUNTIME_USE_VULKAN)
    install(FILES "$<TARGET_FILE:Vulkan::Loader>"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}
        CONFIGURATIONS Release
        RENAME libvulkan.1.dylib
    )
    install(FILES "$<TARGET_FILE:MoltenVK::MoltenVK>"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}
        CONFIGURATIONS Release
        RENAME libMoltenVK.dylib
    )
    install(FILES cmake/MoltenVK_icd.json
        DESTINATION ${CMAKE_INSTALL_DATADIR}/vulkan/icd.d
        CONFIGURATIONS Release
    )
endif()

# Generate and install package config files
configure_package_config_file(
    cmake/runtimeConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/runtimeConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/runtime
)

write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/runtimeConfigVersion.cmake
    VERSION ${RUNTIME_NUMERIC_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/runtimeConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/runtimeConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/runtime
)

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/runtime_helpers.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/runtime
)

# Export targets with runtime:: namespace
install(EXPORT runtimeTargets
    FILE runtimeTargets.cmake
    NAMESPACE runtime::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/runtime
)

# Register in the CMake User Package Registry after install.
# This makes find_package(runtime) work with no RTSDK env var or CMAKE_PREFIX_PATH.
# Multiple SxS installs coexist. Each prefix gets a unique hash entry.
#
# Windows: HKCU\Software\Kitware\CMake\Packages\runtime  (REG_SZ, value name = MD5 hash)
# Unix:    ~/.cmake/packages/runtime/<hash>               (file containing prefix path)
install(CODE [[
    # Normalize path casing on Windows before hashing to avoid duplicate entries
    if(CMAKE_HOST_WIN32)
        string(TOLOWER "${CMAKE_INSTALL_PREFIX}" _reg_key)
    else()
        set(_reg_key "${CMAKE_INSTALL_PREFIX}")
    endif()
    string(MD5 _hash "${_reg_key}")

    if(CMAKE_HOST_WIN32)
        # Windows CMake User Package Registry lives in HKCU (not the filesystem)
        set(_reg_root "HKCU\\Software\\Kitware\\CMake\\Packages\\runtime")
        execute_process(
            COMMAND reg add "${_reg_root}" /v "${_hash}" /t REG_SZ /d "${CMAKE_INSTALL_PREFIX}" /f
            OUTPUT_QUIET ERROR_QUIET
        )
    else()
        set(_reg_dir "$ENV{HOME}/.cmake/packages/runtime")
        file(MAKE_DIRECTORY "${_reg_dir}")
        file(WRITE "${_reg_dir}/${_hash}" "${CMAKE_INSTALL_PREFIX}")
    endif()
    message(STATUS "Registered runtime in CMake user package registry")
    message(STATUS "  -> ${CMAKE_INSTALL_PREFIX}")
]])
