# rtcore - Core utilities library
# Foundation types, data structures, and threading primitives

add_library(rtcore OBJECT
    arena.cpp
    bit_map.cpp
    bit_stream.cpp
    byte_stream.cpp
    clock.cpp
    cvar.cpp
    exception_handler.cpp
    export_stats.cpp
    filesystem.cpp
    filesystem_wildcard.cpp
    guest_presence.cpp
    hash.cpp
    logging.cpp
    memory.cpp
    mutex.cpp
    ring_buffer.cpp
    string_buffer.cpp
    threading.cpp
    timer_queue.cpp
    utf8.cpp
    vec128.cpp
)
add_library(runtime::core ALIAS rtcore)

# POSIX sources (Linux)
target_sources(rtcore PRIVATE
    atomic_posix.cpp
    clock_posix.cpp
    dbg_posix.cpp
    dynlib_posix.cpp
    exception_handler_posix.cpp
    filesystem_posix.cpp
    fiber_posix.cpp
    mapped_memory_posix.cpp
    math_gcc.cpp
    memory_posix.cpp
    platform/console_posix.cpp
    platform/env_posix.cpp
    seh_posix.cpp
    socket_posix.cpp
    spin_wait_posix.cpp
    system_posix.cpp
    threading_posix.cpp
)

# Xenos data-format layer and guest side of the GPU (PM4 command processor, ring,
# interrupts, vertical blank), headers under include/runtime/graphics/. What is
# drawn is left to a CommandProcessor subclass: native renderer (games/) or the
# rtgpu-xenos emulation plugin.
target_sources(rtcore PRIVATE
    ${PROJECT_SOURCE_DIR}/src/graphics/xenos.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/guest_gpu.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/command_processor.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/native_guest_renderer.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/register_file.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/registers.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/info.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/info_formats.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/extent.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/util.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/conversion.cpp
)

target_include_directories(rtcore PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_include_directories(rtcore PRIVATE
    ${PROJECT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/thirdparty/cli11/include
)

target_link_libraries(rtcore PRIVATE pthread dl rt)

target_link_libraries(rtcore
    PUBLIC
        fmt::fmt
        simde
        tomlplusplus
        spdlog::spdlog
    PRIVATE
        disruptorplus
        utf8cpp
        xxHash::xxhash
)

if(RUNTIME_USE_VULKAN)
    target_compile_definitions(rtcore PUBLIC RT_HAS_VULKAN=1)
endif()

if(RUNTIME_ENABLE_TRACY)
    target_link_libraries(rtcore PUBLIC
        $<$<NOT:$<CONFIG:Release>>:$<TARGET_NAME:TracyClient>>)
    target_compile_definitions(rtcore PUBLIC
        $<$<NOT:$<CONFIG:Release>>:RUNTIME_ENABLE_PROFILING>)
endif()

if(RUNTIME_ENABLE_PERF_COUNTERS)
    target_sources(rtcore PRIVATE perf/counter.cpp)
    target_compile_definitions(rtcore PUBLIC RUNTIME_ENABLE_PERF_COUNTERS)
endif()
