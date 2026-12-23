/**
 * @file        codegen/register_liveness_test.cpp
 * @brief       Condition/count/carry registers leave the context only when no function shares them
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
#include <utility>
#include <vector>

#include <runtime/codegen/codegen_context.h>
#include <runtime/codegen/codegen_writer.h>
#include <runtime/codegen/test_support.h>

namespace fs = std::filesystem;
using namespace runtime::codegen;

namespace {

constexpr uint32_t kBase = 0x82000000;
constexpr uint32_t kBlr = 0x4E800020;

using Function = std::vector<uint32_t>;
using Edit = void (*)(RecompilerConfig&);

/// C++ emitted for `functions`, laid out one after the other from kBase.
std::string Recompile(std::string_view name, const std::vector<Function>& functions,
                      Edit edit = nullptr) {
  std::vector<uint8_t> data;
  for (const auto& words : functions) {
    for (uint32_t w : words)
      data.insert(data.end(), {uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w)});
  }
  const fs::path root = fs::temp_directory_path() / "runtime_liveness_test" / fs::path(name);
  fs::remove_all(root);
  fs::create_directories(root);

  TestModule module;
  module.Load(kBase, data.data(), data.size());
  RecompilerConfig config;
  config.projectName = "testproj";
  config.outDirectoryPath = "generated";
  config.crRegistersAsLocalVariables = true;
  config.ctrAsLocalVariable = true;
  config.xerAsLocalVariable = true;
  config.reservedRegisterAsLocalVariable = true;
  if (edit)
    edit(config);
  auto ctx = CodegenContext::Create(BinaryView::fromModule(module), std::move(config));
  ctx.setConfigDir(root);
  ctx.analysisState().format = "xex";
  ctx.analysisState().loadAddress = kBase;
  ctx.analysisState().entryPoint = kBase;
  ctx.analysisState().imageSize = static_cast<uint32_t>(data.size());
  uint32_t address = kBase;
  for (const auto& words : functions) {
    const uint32_t size = static_cast<uint32_t>(words.size() * 4);
    auto* node = ctx.graph.addFunction(address, size, FunctionAuthority::DISCOVERED, true);
    REQUIRE(node != nullptr);
    node->discover({{address, size}}, {}, {});
    node->seal();
    address += size;
  }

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

TEST_CASE("A register written before every read is a local", "[codegen][liveness]") {
  const std::string text = Recompile("local", {{
                                                  0x2C030000,  // cmpwi cr0,r3,0
                                                  0x4182000C,  // beq cr0,+12
                                                  0x7C6903A6,  // mtctr r3
                                                  0x42000000,  // bdnz +0
                                                  0x30630001,  // addic r3,r3,1
                                                  0x7C630194,  // addze r3,r3
                                                  0x7C801828,  // lwarx r4,0,r3
                                                  0x7C80192D,  // stwcx. r4,0,r3
                                                  kBlr,
                                              }});
  CHECK_FALSE(Has(text, "ctx.cr0"));
  CHECK_FALSE(Has(text, "ctx.ctr"));
  CHECK_FALSE(Has(text, "ctx.xer"));
  CHECK_FALSE(Has(text, "ctx.reserved"));
}

TEST_CASE("A register read on entry stays in the context everywhere", "[codegen][liveness]") {
  const std::string text = Recompile("entry", {{
                                                   0x2C030000,  // cmpwi cr0,r3,0
                                                   0x2F030001,  // cmpwi cr6,r3,1
                                                   0x419A0008,  // beq cr6,+8
                                                   0x60000000,  // nop
                                                   kBlr,
                                               },
                                               {
                                                   0x41820008,  // beq cr0,+8
                                                   0x60000000,  // nop
                                                   kBlr,
                                               }});
  CHECK(Has(text, "ctx.cr0.compare"));
  CHECK_FALSE(Has(text, "ctx.cr6"));
}

TEST_CASE("Only one path reads the register before writing it", "[codegen][liveness]") {
  const std::string text = Recompile("path", {{
                                                 0x2F030000,  // cmpwi cr6,r3,0
                                                 0x419A0008,  // beq cr6,+8
                                                 0x7C6903A6,  // mtctr r3
                                                 0x7C8902A6,  // mfctr r4
                                                 kBlr,
                                             }});
  CHECK(Has(text, "ctx.ctr"));
  CHECK_FALSE(Has(text, "ctx.cr6"));
}

TEST_CASE("A value read after a call", "[codegen][liveness]") {
  const Function caller = {
      0x2C030000,  // cmpwi cr0,r3,0
      0x48000011,  // bl +16 (second function)
      0x41820008,  // beq cr0,+8
      0x60000000,  // nop
      kBlr,
  };
  SECTION("written by the callee stays in the context") {
    const std::string text = Recompile("call_writes", {caller,
                                                       {
                                                           0x2C030001,  // cmpwi cr0,r3,1
                                                           kBlr,
                                                       }});
    CHECK(Has(text, "ctx.cr0"));
  }
  SECTION("untouched by a leaf callee is the caller's own") {
    const std::string text = Recompile("call_leaf", {caller,
                                                     {
                                                         0x38600001,  // li r3,1
                                                         kBlr,
                                                     }});
    CHECK_FALSE(Has(text, "ctx.cr0"));
  }
  SECTION("behind a callee that calls through a pointer is unknown") {
    const std::string text = Recompile("call_deep", {caller,
                                                     {
                                                         0x7C6903A6,  // mtctr r3
                                                         0x4E800421,  // bctrl
                                                         kBlr,
                                                     }});
    CHECK(Has(text, "ctx.cr0"));
  }
}

TEST_CASE("A register handed to a hook stays in the context", "[codegen][liveness]") {
  const std::string text = Recompile("hook",
                                     {{
                                         0x2C030000,  // cmpwi cr0,r3,0
                                         0x2F030001,  // cmpwi cr6,r3,1
                                         kBlr,
                                     }},
                                     [](RecompilerConfig& config) {
                                       MidAsmHook hook;
                                       hook.name = "test_hook";
                                       hook.registers = {"cr6"};
                                       config.midAsmHooks[kBase + 8] = hook;
                                     });
  CHECK(Has(text, "ctx.cr6"));
  CHECK_FALSE(Has(text, "ctx.cr0"));
}
