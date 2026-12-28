/**
 * @file        pm4_packets_test.cpp
 * @brief       PM4 type-3 packets run by the command processor against guest memory
 *
 * @license     BSD 3-Clause License
 */

#include <cstring>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <runtime/graphics/command_processor.h>
#include <runtime/graphics/guest_gpu.h>
#include <runtime/graphics/xenos.h>
#include <runtime/system/xmemory.h>

#include "test_memory.h"

namespace {

namespace rg = runtime::graphics;

struct Draw {
  uint32_t count = 0;
  bool indexed = false;
  uint32_t address = 0, bytes = 0, endian = 0;
};

class TestGpu final : public rg::GuestGpu {
 public:
  explicit TestGpu(runtime::memory::Memory& memory) { memory_ = &memory; }

 protected:
  std::unique_ptr<rg::CommandProcessor> CreateCommandProcessor() override { return nullptr; }
};

class TestProcessor final : public rg::CommandProcessor {
 public:
  explicit TestProcessor(TestGpu& gpu) : rg::CommandProcessor(&gpu, nullptr) {}

  std::vector<Draw> draws;
  std::vector<uint32_t> microcode;  // guest words, as LoadShader received them

  void Run(uint32_t address, uint32_t dwords) { ExecuteIndirectBuffer(address, dwords); }

 protected:
  bool SetupContext() override { return true; }
  void ShutdownContext() override {}
  rg::Shader* LoadShader(rg::xenos::ShaderType, uint32_t, const uint32_t* host,
                         uint32_t dwords) override {
    microcode.assign(host, host + dwords);
    return nullptr;
  }
  std::vector<uint32_t> LoadedMicrocode(rg::xenos::ShaderType) const override { return microcode; }
  bool IssueDraw(rg::xenos::PrimitiveType, uint32_t count, IndexBufferInfo* indices,
                 bool) override {
    Draw draw{count, indices != nullptr};
    if (indices) {
      draw.address = indices->guest_base;
      draw.bytes = uint32_t(indices->length);
      draw.endian = uint32_t(indices->endianness);
    }
    draws.push_back(draw);
    return true;
  }
  bool IssueCopy() override { return true; }
  void IssueSwap(uint32_t, uint32_t, uint32_t) override {}
};

constexpr uint32_t Packet(uint32_t opcode, uint32_t count) {
  return 0xC0000000u | ((count - 1) << 16) | (opcode << 8);
}

struct Fixture {
  runtime::memory::Memory& memory = runtime::testing::GetTestMemory();
  TestGpu gpu{memory};
  TestProcessor processor{gpu};
  uint32_t virtual_block =
      memory.SystemHeapAlloc(0x2000, 0x1000, runtime::memory::kSystemHeapPhysical);
  uint32_t block = memory.GetPhysicalAddress(virtual_block);  // commands, then data at +0x1000
  uint32_t data = block + 0x1000;

  ~Fixture() { memory.SystemHeapFree(virtual_block); }

  uint32_t Load(uint32_t address) {
    return runtime::memory::load_and_swap<uint32_t>(memory.TranslatePhysical(address));
  }
  void Store(uint32_t address, uint32_t value) {
    runtime::memory::store_and_swap<uint32_t>(memory.TranslatePhysical(address), value);
  }
  // A MEM_WRITE of `value` at data + 0xFF0 follows the packets under test: reading it back proves
  // that each of them consumed exactly its words.
  bool Run(std::vector<uint32_t> words) {
    Store(data + 0xFF0, 0);
    words.insert(words.end(), {Packet(rg::xenos::PM4_MEM_WRITE, 2), (data + 0xFF0) | 2, 0x1234});
    for (size_t i = 0; i < words.size(); ++i) {
      Store(block + uint32_t(i) * 4, words[i]);
    }
    processor.Run(block, uint32_t(words.size()));
    return Load(data + 0xFF0) == 0x1234;
  }
};

}  // namespace

TEST_CASE("PM4 register waits and barriers that are already satisfied", "[graphics][pm4]") {
  Fixture f;
  REQUIRE(f.Run({Packet(rg::xenos::PM4_WAIT_REG_EQ, 4), 0x0578, 0, 0, 1,
                 Packet(rg::xenos::PM4_WAIT_REG_GTE, 4), 0x0578, 0, ~0u, 1,
                 Packet(rg::xenos::PM4_WAIT_UNTIL_READ, 1), 0,
                 Packet(rg::xenos::PM4_WAIT_IB_PFD_COMPLETE, 1), 0,
                 Packet(rg::xenos::PM4_SET_SHADER_BASES, 1), 0x80000180,
                 Packet(rg::xenos::PM4_SET_BIN_BASE_OFFSET, 1), 0,
                 Packet(rg::xenos::PM4_COND_EXEC, 4), 0, 0, 0, 0,
                 Packet(rg::xenos::PM4_SET_STATE, 2), 0, 0,
                 Packet(rg::xenos::PM4_DRAW_INDX_2_BIN, 3), 0, 0, 0}));
  REQUIRE(f.processor.draws.empty());
}

TEST_CASE("PM4_LOAD_CONSTANT_CONTEXT reads each constant at its own offset", "[graphics][pm4]") {
  Fixture f;
  // PA_SC_SCREEN_SCISSOR_BR is register 0x200F: block offset 0xF, byte 60 (Mesa a2xx clear_fast).
  f.Store(f.data + 60, 0x02D00500);
  f.gpu.register_file()->values[0x200F] = 0;
  REQUIRE(f.Run({Packet(rg::xenos::PM4_LOAD_CONSTANT_CONTEXT, 3), f.data, (4u << 16) | 0xF, 1}));
  REQUIRE(f.gpu.register_file()->values[0x200F] == 0x02D00500);
  // Count 0 sets the shadow address only.
  f.gpu.register_file()->values[0x200F] = 7;
  REQUIRE(f.Run({Packet(rg::xenos::PM4_LOAD_CONSTANT_CONTEXT, 3), f.data, (4u << 16) | 0xF, 0}));
  REQUIRE(f.gpu.register_file()->values[0x200F] == 7);
}

TEST_CASE("PM4_DRAW_INDX_BIN draws its whole index buffer", "[graphics][pm4]") {
  Fixture f;
  // viz query, initiator (3 indices, triangle list, DMA), bin base, bin size, index base, size
  REQUIRE(f.Run({Packet(rg::xenos::PM4_DRAW_INDX_BIN, 6), 0, 0x0003C004, 0, 3, f.data, 3}));
  REQUIRE(f.processor.draws.size() == 1);
  const Draw& draw = f.processor.draws[0];
  REQUIRE(draw.count == 3);
  REQUIRE(draw.indexed);
  REQUIRE(draw.address == f.data);
  REQUIRE(draw.bytes == 6);
}

TEST_CASE("PM4 immediate indices are read from the packet", "[graphics][pm4]") {
  Fixture f;
  // 3 16-bit indices, triangle list, source select 1 (immediate).
  REQUIRE(f.Run({Packet(rg::xenos::PM4_DRAW_INDX_2, 3), (3u << 16) | (1u << 6) | 4, 0x00020001,
                 0x00000003}));
  REQUIRE(f.processor.draws.size() == 1);
  const Draw& draw = f.processor.draws[0];
  REQUIRE(draw.indexed);
  REQUIRE(draw.address == f.block + 8);
  REQUIRE(draw.bytes == 8);
  REQUIRE(draw.endian == uint32_t(rg::xenos::Endian::k8in32));
}

TEST_CASE("PM4_IM_STORE writes back what IM_LOAD reads", "[graphics][pm4]") {
  Fixture f;
  for (uint32_t i = 0; i < 6; ++i) {
    f.Store(f.data + i * 4, 0xA0000000 + i);
  }
  REQUIRE(f.Run({Packet(rg::xenos::PM4_IM_LOAD, 2), f.data | 1, 6,
                 Packet(rg::xenos::PM4_IM_STORE, 2), (f.data + 0x100) | 1, f.data + 0x200}));
  for (uint32_t i = 0; i < 6; ++i) {
    REQUIRE(f.Load(f.data + 0x100 + i * 4) == 0xA0000000 + i);
  }
  REQUIRE(f.Load(f.data + 0x200) == 6);
}

TEST_CASE("PM4 counter and cache flush event writes", "[graphics][pm4]") {
  Fixture f;
  f.gpu.register_file()->values[rg::XE_GPU_REG_CP_PROG_COUNTER] = 42;
  REQUIRE(f.Run({Packet(rg::xenos::PM4_MEM_WRITE_CNTR, 1), f.data | 2,
                 Packet(rg::xenos::PM4_EVENT_WRITE_CFL, 3), 4, (f.data + 4) | 2, 0x55,
                 Packet(rg::xenos::PM4_EVENT_WRITE_CFL, 1), 4}));
  REQUIRE(f.Load(f.data) == 42);
  REQUIRE(f.Load(f.data + 4) == 0x55);
}
