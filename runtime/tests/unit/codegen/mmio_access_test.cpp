/**
 * @file        codegen/mmio_access_test.cpp
 * @brief       Accesses to memory-mapped GPU/XMA registers go through RT_MM_* macros
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include <runtime/codegen/codegen_context.h>
#include <runtime/codegen/codegen_writer.h>
#include <runtime/codegen/test_support.h>

#include "recompile_function.h"

namespace {

bool Has(const std::string& text, std::string_view what) {
  return text.find(what) != std::string::npos;
}

using runtime::codegen::test::Recompile;

}  // namespace

TEST_CASE("GPU register accesses are emitted as MMIO", "[codegen][mmio]") {
  const std::string text = Recompile("gpu", {
                                                0x3D207FC8,  // lis r9,0x7FC8
                                                0x81493C00,  // lwz r10,0x3C00(r9)
                                                0x91490714,  // stw r10,0x714(r9)
                                                0x7CE9402E,  // lwzx r7,r9,r8
                                                0x7CE9412E,  // stwx r7,r9,r8
                                                0x4E800020,  // blr
                                            });
  CHECK(Has(text, "RT_MM_LOAD_U32(ctx.r9.u32 + 15360)"));
  CHECK(Has(text, "RT_MM_STORE_U32(ctx.r9.u32 + 1812, "));
  CHECK(Has(text, "RT_MM_LOAD_U32(ctx.r9.u32 + ctx.r8.u32)"));
  CHECK(Has(text, "RT_MM_STORE_U32(ctx.r9.u32 + ctx.r8.u32, "));
  CHECK_FALSE(Has(text, " RT_LOAD_U32("));
  CHECK_FALSE(Has(text, "\tRT_STORE_U32("));
}

TEST_CASE("XMA register accesses are emitted as MMIO", "[codegen][mmio]") {
  const std::string text = Recompile("xma", {
                                                0x3D607FEA,  // lis r11,0x7FEA
                                                0x914B1804,  // stw r10,0x1804(r11)
                                                0x4E800020,  // blr
                                            });
  CHECK(Has(text, "RT_MM_STORE_U32(ctx.r11.u32 + 6148, "));
}

TEST_CASE("Ordinary memory stays plain", "[codegen][mmio]") {
  const std::string text = Recompile("ram", {
                                                0x3D208200,  // lis r9,0x8200
                                                0x81490010,  // lwz r10,0x10(r9)
                                                0x91490014,  // stw r10,0x14(r9)
                                                0x4E800020,  // blr
                                            });
  CHECK(Has(text, "RT_LOAD_U32(ctx.r9.u32 + 16)"));
  CHECK(Has(text, "RT_STORE_U32(ctx.r9.u32 + 20, "));
  CHECK_FALSE(Has(text, "RT_MM_LOAD_U32(ctx"));
  CHECK_FALSE(Has(text, "RT_MM_STORE_U32(ctx"));
}
