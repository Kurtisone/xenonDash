# Runtime 

add_executable(runtime_cli
    main.cpp
    ui/ui.cpp
    ui/progress.cpp
    commands/codegen_command.cpp
    commands/init_command.cpp
    commands/test_recompiler.cpp
    commands/project_scan.cpp
)

rt_config_postfix(runtime_cli)

target_include_directories(runtime_cli
    PRIVATE
        ${RUNTIME_ROOT}/src
        ${RUNTIME_ROOT}/thirdparty/disasm
        ${RUNTIME_ROOT}/thirdparty/cli11/include
)

target_link_libraries(runtime_cli
    PRIVATE
        rtcodegen
)

rt_target_pch(runtime_cli <CLI/CLI.hpp>)

add_executable(runtime::cli ALIAS runtime_cli)
set_target_properties(runtime_cli PROPERTIES OUTPUT_NAME runtime EXPORT_NAME cli)
