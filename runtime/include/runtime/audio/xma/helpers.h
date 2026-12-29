/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2021 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

// This file contains some functions used to help parse XMA data.

#pragma once

#include <stdint.h>

#include <tuple>

#include <runtime/stream.h>

namespace runtime::audio::xma {

static constexpr uint32_t kMaxFrameLength = 0x7FFF;

// Get number of frames that /begin/ in this packet. Valid only for XMA2 packets.
inline uint8_t GetPacketFrameCount(const uint8_t* packet) {
  return packet[0] >> 2;
}

// Get the first frame offset in bits
inline uint32_t GetPacketFrameOffset(const uint8_t* packet) {
  uint32_t val =
      static_cast<uint16_t>(((packet[0] & 0x3) << 13) | (packet[1] << 5) | (packet[2] >> 3));
  return val + 32;
}

inline uint8_t GetPacketMetadata(const uint8_t* packet) {
  return packet[2] & 0x7;
}

inline bool IsPacketXma2Type(const uint8_t* packet) {
  return GetPacketMetadata(packet) == 1;
}

inline uint8_t GetPacketSkipCount(const uint8_t* packet) {
  return packet[3];
}

// Frames that begin in a packet, by following their sizes, and whether the last one ends in a later packet. The 15-bit size itself can be
// cut by the end of the packet: that frame counts too, or its 512 samples are dropped (1 packet in 100 of Crackdown's sound banks; the
// frame count of XMA2 packet headers includes it every time).
inline std::tuple<int, bool> GetPacketFrames(uint8_t* packet) {
  constexpr uint32_t kPacketBits = 2048 * 8, kSizeBits = 15;
  const uint32_t first_frame_offset = GetPacketFrameOffset(packet);
  if (first_frame_offset >= kPacketBits) {
    return {0, false};
  }

  stream::BitStream stream(packet, kPacketBits);
  stream.SetOffset(first_frame_offset);
  int frame_count = 0;
  while (true) {
    if (!stream.BitsRemaining()) {
      return {frame_count, false};
    }

    frame_count++;
    if (stream.BitsRemaining() < kSizeBits) {
      return {frame_count, true};
    }

    const uint64_t size = stream.Read(kSizeBits);
    if (size == kMaxFrameLength || size < kSizeBits + 1 || (size - kSizeBits) > stream.BitsRemaining()) {
      return {frame_count, true};
    }

    // The last bit of a frame says whether another one follows.
    stream.Advance(size - (kSizeBits + 1));
    if (stream.Read(1) == 0) {
      return {frame_count, false};
    }
  }
}

}  // namespace runtime::audio::xma
