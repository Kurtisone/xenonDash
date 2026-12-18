/**
 * @file        test_memory.cpp
 * @brief       Single shared guest Memory instance for the unit test binary
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 * @license     BSD 3-Clause License
 */

#include "test_memory.h"

#include <catch2/catch_test_macros.hpp>

#include <runtime/logging.h>

namespace runtime::testing {

runtime::memory::Memory& GetTestMemory() {
  static runtime::memory::Memory memory;
  static bool initialized = [] {
    runtime::InitLogging();
    return memory.Initialize();
  }();
  REQUIRE(initialized);
  return memory;
}

}  // namespace runtime::testing
