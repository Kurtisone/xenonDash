# Unit Tests for Runtime core components

add_executable(unit_tests
    test_memory.cpp
    memory/heap_allocation_test.cpp
    memory/query_protect_test.cpp
    kernel/object_table_test.cpp
    kernel/object_table_reuse_test.cpp
    kernel/bignum_test.cpp
    kernel/crt_wstring_test.cpp
    kernel/xboxkrnl_exports_test.cpp
    core/cvar_test.cpp
    core/fiber_test.cpp
    core/filesystem_test.cpp
    core/vfs_overwrite_test.cpp
    core/vfs_symlink_thread_test.cpp
    core/game_source_test.cpp
    core/hash_test.cpp
    core/stream_test.cpp
    core/chrono_test.cpp
    core/event_wait_test.cpp
    core/wait_wakeup_test.cpp
    core/mutant_abandon_test.cpp
    core/guest_timeout_test.cpp
    core/signal_stack_test.cpp
    core/spin_wait_test.cpp
    core/thread_release_test.cpp
    ppc/import_function_test.cpp
    ppc/stack_test.cpp
    system/guest_path_test.cpp
    system/mmio_load_test.cpp
    system/achievement_manager_test.cpp
    system/function_dispatcher_test.cpp
    system/guest_exception_test.cpp
    input/input_assignment_test.cpp
    codegen/codegen_writer_test.cpp
    codegen/output_partition_test.cpp
    codegen/output_stamp_test.cpp
    codegen/mmio_access_test.cpp
    codegen/resume_points_test.cpp
    codegen/spin_loop_test.cpp
    codegen/register_liveness_test.cpp
    graphics/pm4_packets_test.cpp
    audio/xma_packet_test.cpp
)

target_sources(unit_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/src/cli/ui/ui.cpp
    ${PROJECT_SOURCE_DIR}/src/cli/ui/progress.cpp
)

target_include_directories(unit_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(unit_tests PRIVATE
    rtcodegen
    runtime
    Catch2::Catch2WithMain
)

# RuntimeApp is shipped as source for recomp projects, rather than compiled into
# rtui. Keep its SDK-consumer compilation path covered by the test build.
add_library(rtapp_compile_test OBJECT
    ${PROJECT_SOURCE_DIR}/src/ui/rt_app.cpp
)
target_link_libraries(rtapp_compile_test PRIVATE
    runtime
    rtui
    rtinput
    rtaudio
)
add_dependencies(unit_tests rtapp_compile_test)

# Strip Tracy/profiling instrumentation from test targets
target_compile_options(unit_tests PRIVATE
    -UTRACY_ENABLE -URUNTIME_ENABLE_PROFILING
    -URUNTIME_ENABLE_PERF_COUNTERS -URUNTIME_PROFILE_GUEST_FUNCTIONS
)

set_target_properties(unit_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:runtime>
)
set_target_properties(unit_tests PROPERTIES
    INSTALL_RPATH "$ORIGIN"
    BUILD_WITH_INSTALL_RPATH ON
)

# Discover tests
include(Catch)
catch_discover_tests(unit_tests
    TEST_PREFIX "unit."
    PROPERTIES
        LABELS "unit"
        TIMEOUT 60
)
