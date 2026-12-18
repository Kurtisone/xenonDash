/**
 * @file        codegen/codegen_flags.cpp
 * @brief       CVar definitions for the codegen pipeline
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <runtime/cvar.h>

// clang-format off

//=============================================================================
// Codegen/Output
//=============================================================================

RTCVAR_DEFINE_UINT32(max_file_size_bytes, 1048576, "Codegen",
                      "Target source file size in bytes; sets how many recomp files a project "
                      "is split into, chosen once and then persisted")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly)
    .range(65536, 67108864);

RTCVAR_DEFINE_UINT32(progress_log_frequency, 100, "Codegen",
                      "Log progress every N functions")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

RTCVAR_DEFINE_UINT32(codegen_threads, 0, "Codegen",
                      "C++ emission threads (0 = min(cores, 8), 1 = serial); RT_CODEGEN_THREADS; "
                      "output identical whatever the value")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly)
    .range(0, 64);

//=============================================================================
// Codegen/Analysis
//=============================================================================

RTCVAR_DEFINE_UINT32(max_discovery_iterations, 1000, "Codegen",
                      "Max iterations for function discovery convergence")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

RTCVAR_DEFINE_UINT32(max_vtable_iterations, 100, "Codegen",
                      "Max iterations for vtable discovery")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

RTCVAR_DEFINE_UINT32(max_resolve_iterations, 100, "Codegen",
                      "Max iterations for call target resolution")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

RTCVAR_DEFINE_UINT32(max_eh_states, 100, "Codegen",
                      "Max C++ EH states before rejecting handler")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

RTCVAR_DEFINE_UINT32(max_eh_try_blocks, 50, "Codegen",
                      "Max try blocks before rejecting handler")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

RTCVAR_DEFINE_UINT32(max_eh_ip_map_entries, 200, "Codegen",
                      "Max IP-to-state map entries")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

RTCVAR_DEFINE_UINT32(max_seh_scope_entries, 100, "Codegen",
                      "Max SEH scope table entries")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

//=============================================================================
// Codegen/Discovery
//=============================================================================

RTCVAR_DEFINE_UINT32(backward_scan_limit, 64, "Codegen",
                      "Max instructions to scan backward for jump table patterns")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly)
    .range(1, 10000);

RTCVAR_DEFINE_UINT32(max_jump_table_entries, 512, "Codegen",
                      "Max entries per detected jump table")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

RTCVAR_DEFINE_UINT32(max_blocks_per_function, 10000, "Codegen",
                      "Safety limit on blocks per function")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly)
    .range(1, 1000000);

// clang-format on
