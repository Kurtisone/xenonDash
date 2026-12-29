/**
 * @file        xma_packet_test.cpp
 * @brief       Frames that begin in an XMA packet, cut or not by its end
 *
 * @license     BSD 3-Clause License
 */

#include <cstdint>
#include <initializer_list>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <runtime/audio/xma/helpers.h>

namespace {

constexpr uint32_t kPacketBits = 2048 * 8;

struct Frame {
  uint32_t bits;
  bool more;  // last bit: another frame follows
};

void Put(std::vector<uint8_t>& packet, uint32_t offset, uint32_t value, uint32_t count) {
  for (uint32_t i = 0; i < count && offset + i < kPacketBits; ++i)
    if (value >> (count - 1 - i) & 1) packet[(offset + i) >> 3] |= uint8_t(0x80 >> ((offset + i) & 7));
}

// `first`: bit offset of the first frame in the packet, whose header holds it without its own 32 bits.
std::tuple<int, bool> Frames(uint32_t first, std::initializer_list<Frame> frames) {
  std::vector<uint8_t> packet(2048 + 8);
  Put(packet, 6, first - 32, 15);
  uint32_t offset = first;
  for (const Frame& frame : frames) {
    Put(packet, offset, frame.bits, 15);
    offset += frame.bits;
    Put(packet, offset - 1, frame.more, 1);
  }
  return runtime::audio::xma::GetPacketFrames(packet.data());
}

}  // namespace

TEST_CASE("XMA frames that begin in a packet", "[audio][xma]") {
  // Last frame of the stream, inside the packet.
  CHECK(Frames(32, {{1000, true}, {2000, false}}) == std::tuple(2, false));
  // The second frame ends exactly with the packet.
  CHECK(Frames(32, {{1000, true}, {kPacketBits - 1032, true}}) == std::tuple(2, false));
  // The third frame ends in a later packet.
  CHECK(Frames(32, {{1000, true}, {15000, true}, {4000, true}}) == std::tuple(3, true));
  // No frame begins here (offset field at its maximum).
  CHECK(Frames(32 + 0x7FFF, {}) == std::tuple(0, false));
}

TEST_CASE("XMA frame whose size is cut by the end of the packet", "[audio][xma]") {
  for (uint32_t left = 1; left < 15; ++left) {
    INFO(left << " bits left");
    CHECK(Frames(100, {{1000, true}, {kPacketBits - 1100 - left, true}, {3000, true}}) == std::tuple(3, true));
    CHECK(Frames(100, {{1000, true}, {kPacketBits - 1100 - left, false}}) == std::tuple(2, false));
    // Even the first one, after the end of a long frame.
    CHECK(Frames(kPacketBits - left, {{3000, true}}) == std::tuple(1, true));
  }
}
