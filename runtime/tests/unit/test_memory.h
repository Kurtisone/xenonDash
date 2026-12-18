/**
 * @file        test_memory.h
 * @brief       Single shared guest Memory instance for the unit test binary
 *
 * Memory::Initialize reserves a 4.5GB page-file backed mapping. Two instances
 * in one process do not both survive, so every test must share this one.
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 * @license     BSD 3-Clause License
 */

#pragma once

#include <runtime/system/xmemory.h>

namespace runtime::testing {

/// Returns the process-wide guest Memory, initializing it on first use.
/// Fails the calling assertion if initialization did not succeed.
runtime::memory::Memory& GetTestMemory();

}  // namespace runtime::testing
