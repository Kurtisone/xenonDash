# Runtime 

add_executable(runtime
    main.cpp
    ui/ui.cpp
    ui/progress.cpp
    commands/codegen_command.cpp
    commands/init_command.cpp
    commands/test_recompiler.cpp
    commands/project_scan.cpp
)

rt_config_postfix(runtime)
runtime_add_version_resource(runtime DESCRIPTION "Runtime recompiler")

target_include_directories(runtime
    PRIVATE
        ${RUNTIME_ROOT}/src
        ${RUNTIME_ROOT}/thirdparty/disasm
        ${RUNTIME_ROOT}/thirdparty/cli11/include
)

target_link_libraries(runtime
    PRIVATE
        rtcodegen
)

rt_target_pch(runtime <CLI/CLI.hpp>)

# Delay-load FidelityFX DLLs so runtime can run in tool mode without them.
if(WIN32)
    if(TARGET amd_fidelityfx_vk)
        target_link_options(runtime PRIVATE
            "LINKER:/DELAYLOAD:$<TARGET_FILE_NAME:amd_fidelityfx_vk>")
    endif()
    if(TARGET amd_fidelityfx_dx12)
        target_link_options(runtime PRIVATE
            "LINKER:/DELAYLOAD:$<TARGET_FILE_NAME:amd_fidelityfx_dx12>")
    endif()
    if(TARGET amd_fidelityfx_vk OR TARGET amd_fidelityfx_dx12)
        target_link_libraries(runtime PRIVATE delayimp)
    endif()
endif()

add_executable(runtime::runtime ALIAS runtime)
