set_target_properties(rtcore PROPERTIES EXPORT_NAME core)
set_target_properties(rtfilesystem PROPERTIES EXPORT_NAME filesystem)
set_target_properties(rtui PROPERTIES EXPORT_NAME ui)
set_target_properties(rtinput PROPERTIES EXPORT_NAME input)
set_target_properties(rtaudio PROPERTIES EXPORT_NAME audio)
set_target_properties(runtime PROPERTIES EXPORT_NAME runtime)
set_target_properties(rtcodegen PROPERTIES EXPORT_NAME codegen)

set(RUNTIME_INSTALL_TARGETS
    runtime
    rtgpu-xenos
    disruptorplus renderdoc simde tomlplusplus
    aes128 mspack o1heap disasm xxhash
    libavcodec libavutil
)

if(RUNTIME_USE_VULKAN)
    list(APPEND RUNTIME_INSTALL_TARGETS
        SPIRV glslang MachineIndependent GenericCodeGen OSDependent OGLCompiler  # glslang
        spirv-tools-headers
    )
endif()

if(RUNTIME_USE_D3D12)
    list(APPEND RUNTIME_INSTALL_TARGETS dxc-headers)
endif()

if(RUNTIME_ENABLE_TRACY)
    list(APPEND RUNTIME_INSTALL_TARGETS TracyClient)
endif()

set(RUNTIME_INSTALL_FIDELITYFX_TARGETS)
if(TARGET amd_fidelityfx_vk)
    list(APPEND RUNTIME_INSTALL_FIDELITYFX_TARGETS amd_fidelityfx_vk)
endif()

if(TARGET amd_fidelityfx_dx12)
    list(APPEND RUNTIME_INSTALL_FIDELITYFX_TARGETS amd_fidelityfx_dx12)
endif()
