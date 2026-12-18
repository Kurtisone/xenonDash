/**
 * @file        codegen/codegen_flags.h
 * @brief       CVar declarations for the codegen pipeline
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cstdint>
#include <string>

#include <runtime/cvar.h>

// Codegen/Output
RTCVAR_DECLARE(uint32_t, max_file_size_bytes);
RTCVAR_DECLARE(uint32_t, progress_log_frequency);
RTCVAR_DECLARE(uint32_t, codegen_threads);

// Codegen/Analysis
RTCVAR_DECLARE(uint32_t, max_discovery_iterations);
RTCVAR_DECLARE(uint32_t, max_vtable_iterations);
RTCVAR_DECLARE(uint32_t, max_resolve_iterations);
RTCVAR_DECLARE(uint32_t, max_eh_states);
RTCVAR_DECLARE(uint32_t, max_eh_try_blocks);
RTCVAR_DECLARE(uint32_t, max_eh_ip_map_entries);
RTCVAR_DECLARE(uint32_t, max_seh_scope_entries);

// Codegen/Discovery
RTCVAR_DECLARE(uint32_t, backward_scan_limit);
RTCVAR_DECLARE(uint32_t, max_jump_table_entries);
RTCVAR_DECLARE(uint32_t, max_blocks_per_function);
