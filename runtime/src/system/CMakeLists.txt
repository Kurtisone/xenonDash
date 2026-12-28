set(RTSYSTEM_SOURCES
    runtime.cpp
    embedded_metadata.cpp
    achievement_manager.cpp
    achievements.cpp
    kernel_state.cpp
    xmemory.cpp
    kernel_module.cpp
    user_module.cpp
    xthread.cpp
    xevent.cpp
    xfile.cpp
    xmutant.cpp
    xsemaphore.cpp
    xtimer.cpp
    xiocompletion.cpp
    xnotifylistener.cpp
    xenumerator.cpp
    xsocket.cpp
    xsymboliclink.cpp
    xobject.cpp
    xmodule.cpp
    guest_path.cpp

    # Utilities
    util/object_table.cpp
    util/native_list.cpp
    util/xdbf_utils.cpp
    util/gameinfo_utils.cpp

    # XAM services
    xam/app_manager.cpp
    xam/content_manager.cpp
    xam/user_profile.cpp

    ppc_types.cpp
    elf_module.cpp
    entry_table.cpp
    export_resolver.cpp
    lzx.cpp
    mmio_handler.cpp
    map_parser.cpp
    module.cpp
    function_dispatcher.cpp
    guest_exception.cpp
    gpu_plugin_loader.cpp
    thread.cpp
    thread_state.cpp
    xex_module.cpp
)

add_library(runtime SHARED ${RTSYSTEM_SOURCES})
add_library(runtime::runtime ALIAS runtime)
add_library(runtime::system ALIAS runtime)
add_library(runtime::kernel ALIAS runtime)

set_target_properties(runtime PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS TRUE)

rt_target_pch(runtime
    <mutex>
    <unordered_map>
    <runtime/math.h>
    <runtime/string.h>
    <runtime/memory.h>
    <runtime/filesystem.h>
    <runtime/thread.h>
    <runtime/thread/mutex.h>
    <runtime/ppc/context.h>
    <runtime/system/kernel_state.h>
)

target_include_directories(runtime PUBLIC
    $<BUILD_INTERFACE:${RUNTIME_ROOT}/include>
    $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/include>
    $<BUILD_INTERFACE:${RUNTIME_ROOT}/thirdparty/imgui>
    $<BUILD_INTERFACE:${RUNTIME_ROOT}/thirdparty/xxHash>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_include_directories(runtime PRIVATE
    ${RUNTIME_ROOT}/thirdparty
)

target_link_libraries(runtime
    PUBLIC
        simde
        fmt::fmt
        spdlog::spdlog
        tomlplusplus
        SDL3::SDL3
    PRIVATE
        aes128
        mspack
        xxHash::xxhash
)

if(RUNTIME_ENABLE_TRACY)
    # TARGET_NAME is what tells install(EXPORT) this text is a target to
    # namespace. Without it the plain name survives into the installed config
    # and consumers link a bare TracyClient they have no search path for.
    target_link_libraries(runtime PUBLIC
        $<$<NOT:$<CONFIG:Release>>:$<TARGET_NAME:TracyClient>>)
    target_compile_definitions(runtime PUBLIC
        $<$<NOT:$<CONFIG:Release>>:RUNTIME_ENABLE_PROFILING>)
endif()

if(RUNTIME_ENABLE_PERF_COUNTERS)
    target_compile_definitions(runtime PUBLIC RUNTIME_ENABLE_PERF_COUNTERS)
endif()

if(RUNTIME_USE_VULKAN)
    target_link_libraries(runtime PUBLIC
        Vulkan::Headers
        GPUOpen::VulkanMemoryAllocator
        spirv-tools-headers
    )
    target_compile_definitions(runtime PUBLIC RT_HAS_VULKAN=1)
endif()
