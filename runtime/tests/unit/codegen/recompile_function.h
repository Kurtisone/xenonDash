/**
 * @file        tests/unit/codegen/recompile_function.h
 * @brief       Recompile one guest function given as words
 */

#pragma once

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <runtime/codegen/codegen_context.h>
#include <runtime/codegen/codegen_writer.h>
#include <runtime/codegen/function_graph.h>
#include <runtime/codegen/test_support.h>

namespace runtime::codegen::test {

/// C++ emitted for one guest function made of `words`.
inline std::string Recompile(std::string_view name, const std::vector<uint32_t>& words,
                             const std::vector<uint32_t>& resumePoints = {}) {
  namespace fs = std::filesystem;
  constexpr uint32_t kBaseAddress = 0x82000000;
  std::vector<uint8_t> data;
  for (uint32_t w : words)
    data.insert(data.end(), {uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w)});
  const uint32_t size = static_cast<uint32_t>(data.size());
  const fs::path root = fs::temp_directory_path() / "runtime_recompile_test" / fs::path(name);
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
  for (uint32_t address : resumePoints)
    ctx.graph.addResumePointToFunction(kBaseAddress, address);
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

}  // namespace runtime::codegen::test
