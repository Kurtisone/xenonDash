/**
 * @file        codegen/mmio_access_test.cpp
 * @brief       Accesses to memory-mapped GPU/XMA registers go through RT_MM_* macros
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <runtime/codegen/codegen_context.h>
#include <runtime/codegen/codegen_writer.h>
#include <runtime/codegen/test_support.h>

namespace fs = std::filesystem;
using namespace runtime::codegen;

namespace {

constexpr uint32_t kBaseAddress = 0x82000000;

/// C++ emitted for one guest function made of `words`.
std::string Recompile(std::string_view name, const std::vector<uint32_t>& words) {
  std::vector<uint8_t> data;
  for (uint32_t w : words)
    data.insert(data.end(), {uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w)});
  const uint32_t size = static_cast<uint32_t>(data.size());
  const fs::path root = fs::temp_directory_path() / "runtime_mmio_test" / fs::path(name);
  fs::remove_all(root);
  fs::create_directories(root);

  TestModule module;
  module.Load(kBaseAddress, data.data(), data.size());
  RecompilerConfig config;
  config.projectName = "testproj";
  config.outDirectoryPath = "generated";
  auto ctx = CodegenContext::Create(BinaryView::fromModule(module), std::move(config));
  ctx.setConfigDir(root);
  ctx.analysisState().format = "xex";
  ctx.analysisState().loadAddress = kBaseAddress;
  ctx.analysisState().entryPoint = kBaseAddress;
  ctx.analysisState().imageSize = size;
  auto* node = ctx.graph.addFunction(kBaseAddress, size, FunctionAuthority::DISCOVERED, true);
  REQUIRE(node != nullptr);
  node->discover({{kBaseAddress, size}}, {}, {});
  node->seal();

  CodegenWriter writer(ctx);
  REQUIRE(writer.write(false));
  std::string text;
  for (const auto& entry : fs::directory_iterator(root / "generated")) {
    if (entry.path().filename().string().find("_recomp.") == std::string::npos)
      continue;
    std::ifstream in(entry.path(), std::ios::binary);
    text.append(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  std::error_code ec;
  fs::remove_all(root, ec);
  return text;
}

bool Has(const std::string& text, std::string_view what) {
  return text.find(what) != std::string::npos;
}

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
