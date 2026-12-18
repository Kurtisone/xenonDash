# rtgpu-xenos: Xenos GPU emulation plugin (ported from Xenia)
# Namespace: runtime::graphics
#
# Runtime-loaded via runtime::system::LoadGpuPlugin; consumers never link this
# target. The Xenos format layer is compiled into rtcore.

set(RTGPU_XENOS_SOURCES
    plugin_main.cpp

    # Core GPU types
    flags.cpp
    register_file.cpp
    registers.cpp
    pipeline/shader/shader.cpp
    format/ucode.cpp
    sampler_info.cpp

    # GPU system
    graphics_system.cpp
    gpu_clock_telemetry.cpp
    nvidia_app_profile.cpp
    command_processor.cpp
    util/draw_extent_estimator.cpp
    util/draw.cpp
    packet_disassembler.cpp
    native_guest_renderer.cpp
    primitive_processor.cpp
    pipeline/render_target/cache.cpp
    shared_memory.cpp
    pipeline/texture/cache.cpp
    pipeline/shader/interpreter.cpp
    pipeline/shader/translator.cpp
    pipeline/shader/translator_disasm.cpp
)

# SPIR-V shader translation
set(RTGPU_XENOS_SPIRV_SOURCES
    pipeline/shader/spirv_builder.cpp
    pipeline/shader/spirv.cpp
    pipeline/shader/spirv_translator.cpp
    pipeline/shader/spirv_translator_alu.cpp
    pipeline/shader/spirv_translator_fetch.cpp
    pipeline/shader/spirv_translator_memexport.cpp
    pipeline/shader/spirv_translator_rb.cpp
)

# Vulkan backend
set(RTGPU_XENOS_VULKAN_SOURCES
    vulkan/graphics_system.cpp
    vulkan/deferred_command_buffer.cpp
    vulkan/command_processor.cpp
    vulkan/native_rhi_vulkan.cpp
    vulkan/pipeline_cache.cpp
    vulkan/primitive_processor.cpp
    vulkan/render_target_cache.cpp
    vulkan/shader.cpp
    vulkan/shared_memory.cpp
    vulkan/texture_cache.cpp
)

# D3D12 backend
if(RUNTIME_USE_D3D12)
    # DXBC third-party dependency
    set(RTGPU_XENOS_DXBC_THIRDPARTY_SOURCES
        ${RUNTIME_ROOT}/thirdparty/dxbc/DXBCChecksum.cpp
    )

    # DXBC shader translation (required for D3D12)
    set(RTGPU_XENOS_DXBC_SOURCES
        pipeline/shader/dxbc.cpp
        pipeline/shader/dxbc_translator.cpp
        pipeline/shader/dxbc_translator_alu.cpp
        pipeline/shader/dxbc_translator_fetch.cpp
        pipeline/shader/dxbc_translator_memexport.cpp
        pipeline/shader/dxbc_translator_om.cpp
    )

    # D3D12 GPU backend
    set(RTGPU_XENOS_D3D12_SOURCES
        d3d12/graphics_system.cpp
        d3d12/command_processor.cpp
        d3d12/native_rhi_d3d12.cpp
        d3d12/primitive_processor.cpp
        d3d12/render_target_cache.cpp
        d3d12/shader.cpp
        d3d12/shared_memory.cpp
        d3d12/texture_cache.cpp
        d3d12/deferred_command_list.cpp
        d3d12/pipeline_cache.cpp
    )
endif()

if(RUNTIME_USE_VULKAN)
    list(APPEND RTGPU_XENOS_SOURCES ${RTGPU_XENOS_SPIRV_SOURCES} ${RTGPU_XENOS_VULKAN_SOURCES})
endif()

if(RUNTIME_USE_D3D12)
    list(APPEND RTGPU_XENOS_SOURCES
        ${RTGPU_XENOS_DXBC_THIRDPARTY_SOURCES}
        ${RTGPU_XENOS_DXBC_SOURCES}
        ${RTGPU_XENOS_D3D12_SOURCES})
endif()

add_library(rtgpu-xenos SHARED ${RTGPU_XENOS_SOURCES})
add_library(runtime::gpu-xenos ALIAS rtgpu-xenos)

set_target_properties(rtgpu-xenos PROPERTIES
    EXPORT_NAME gpu-xenos
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
runtime_add_version_resource(rtgpu-xenos DESCRIPTION "Runtime Xenos GPU emulation")

target_include_directories(rtgpu-xenos PRIVATE
    ${RUNTIME_ROOT}/thirdparty/renderdoc
    ${RUNTIME_ROOT}  # For thirdparty/dxbc/DXBCChecksum.h include
)

target_compile_options(rtgpu-xenos PRIVATE -Wno-unused-variable)

rt_target_pch(rtgpu-xenos
    <mutex>
    <unordered_map>
    <runtime/math.h>
    <runtime/memory.h>
    <runtime/thread/mutex.h>
    <runtime/system/xmemory.h>
    <runtime/graphics/xenos.h>
    <runtime/graphics/registers.h>
    <runtime/graphics/format/ucode.h>
    <runtime/graphics/pipeline/shader/shader.h>
)

if(RTGPU_XENOS_DXBC_THIRDPARTY_SOURCES)
    set_source_files_properties(${RTGPU_XENOS_DXBC_THIRDPARTY_SOURCES}
        PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
endif()

# Everything PRIVATE: the plugin has no consumers. Never link the OBJECT
# libraries (rtcore/rtui) here; runtime already contains those objects
# and relinking them would duplicate global state.
target_link_libraries(rtgpu-xenos PRIVATE
    runtime
    xxHash::xxhash
)

if(RUNTIME_USE_VULKAN)
    target_link_libraries(rtgpu-xenos PRIVATE
        Vulkan::Headers
        glslang::SPIRV
        GPUOpen::VulkanMemoryAllocator
        glslang
        MachineIndependent
        GenericCodeGen
        OSDependent
        OGLCompiler
    )
endif()

if(RUNTIME_USE_D3D12)
    target_link_libraries(rtgpu-xenos PRIVATE
        d3d12
        dxgi
        dxguid
        d3dcompiler  # native-render RHI runtime HLSL compilation
    )
endif()
