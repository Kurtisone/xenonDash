/**
 * @file        system/mmio_load_test.cpp
 * @brief       MMIO register reads with and without a registered range
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <catch2/catch_test_macros.hpp>

#include <runtime/system/mmio_handler.h>

#include "test_memory.h"

using runtime::exec::MMIOHandler;

TEST_CASE("A register outside every range reads 0", "[mmio]") {
  runtime::testing::GetTestMemory();
  auto* handler = MMIOHandler::global_handler();
  REQUIRE(handler != nullptr);
  uint32_t value = 0xDEADBEEF;
  CHECK_FALSE(handler->CheckLoad(0x7FC83C00, &value));
  CHECK(value == 0);
}

TEST_CASE("A register inside a range goes through its callback", "[mmio]") {
  runtime::testing::GetTestMemory();
  auto* handler = MMIOHandler::global_handler();
  REQUIRE(handler != nullptr);
  static uint32_t reg = 0;
  handler->RegisterRange(
      0x7FEA0000, 0xFFFF0000, 0xFFFF, nullptr, [](void*, void*, uint32_t addr) { return reg + (addr & 0xFFFF); },
      [](void*, void*, uint32_t, uint32_t v) { reg = v; });
  CHECK(handler->CheckStore(0x7FEA1804, 0x100));
  uint32_t value = 0;
  CHECK(handler->CheckLoad(0x7FEA0010, &value));
  CHECK(value == 0x110);
}
