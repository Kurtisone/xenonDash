// Index lists Vulkan cannot draw as the Xenos does: quads, line loops, fans and quad strips cut by a reset index, reset index other than
// 0xFFFF / 0xFFFFFFFF. Also the indices of a PM4 draw asked in another byte order than the usual one. Header only (tools/tests/test_index_rewrite.py).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace xenos {

// VGT_DRAW_INITIATOR primitive types handled here.
enum : uint32_t { kPrimTriangleFan = 5, kPrimLineLoop = 12, kPrimQuadList = 13, kPrimQuadStrip = 14, kPrimPolygon = 15 };

// Triangle list for quads, fans and polygons; strip cut by 0xFFFFFFFF for the others. `cut`: `reset` starts a new primitive (not in a list, where
// it is a vertex like the others).
inline std::vector<uint32_t> RewriteIndices(uint32_t primitive, const std::vector<uint32_t>& guest, bool cut, uint32_t reset) {
  std::vector<uint32_t> out;
  if (primitive == kPrimQuadList || primitive == kPrimTriangleFan || primitive == kPrimPolygon) {
    out.reserve(guest.size() * (primitive == kPrimQuadList ? 3 : 6) / 2);
    uint32_t v[4];
    uint32_t n = 0;  // vertices waiting in v
    for (const uint32_t index : guest) {
      if (cut && index == reset && primitive != kPrimQuadList) {
        n = 0;
        continue;
      }
      v[n++] = index;
      if (primitive == kPrimQuadList) {
        if (n < 4) continue;
        out.insert(out.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
        n = 0;
      } else if (n == 3) {
        out.insert(out.end(), {v[1], v[2], v[0]});  // Vulkan's order for a fan: same provoking vertex
        v[1] = v[2];
        n = 2;
      }
    }
    return out;
  }
  out.reserve(guest.size() + 1);
  size_t start = 0;  // of the current strip, in out
  const auto close = [&] {
    if (primitive == kPrimLineLoop && out.size() > start + 1) out.push_back(out[start]);
    if (primitive == kPrimQuadStrip && (out.size() - start) & 1) out.pop_back();  // a lone vertex makes no quad
  };
  for (const uint32_t index : guest) {
    if (cut && index == reset) {
      close();
      out.push_back(0xFFFFFFFFu);
      start = out.size();
    } else {
      out.push_back(index);
    }
  }
  close();
  return out;
}

// Byte order of a PM4 index fetch (VGT_DMA_SIZE bits 30-31): 0 none, 1 8in16, 2 8in32, 3 16in32. The renderer reads big-endian indices,
// which the usual order gives (8in16 for 16 bits, 8in32 for 32 bits).
inline bool UsualIndexOrder(uint32_t endian, bool wide) { return endian == (wide ? 2u : 1u); }

// Writes to `out` the `count` indices at physical address `address` as the GPU fetches them, stored big-endian. The GPU swaps the 32-bit
// words of MEMORY (4-byte aligned), not words counted from the first index: a 16-bit range may start on the second half of a word.
inline void CanonicalIndices(const uint8_t* physical, uint32_t address, uint32_t count, bool wide, uint32_t endian, uint8_t* out) {
  const uint32_t width = wide ? 4 : 2;
  address &= ~(width - 1);
  for (uint32_t i = 0; i < count; ++i, address += width) {
    uint32_t word;  // as a little-endian host reads it
    std::memcpy(&word, physical + (address & ~3u), 4);
    if (endian == 1 || endian == 2) word = (word & 0x00FF00FFu) << 8 | (word & 0xFF00FF00u) >> 8;
    if (endian == 2 || endian == 3) word = word << 16 | word >> 16;
    const uint32_t index = wide ? word : (address & 2 ? word >> 16 : word & 0xFFFF);
    for (uint32_t b = 0; b < width; ++b) *out++ = uint8_t(index >> (8 * (width - 1 - b)));
  }
}

}  // namespace xenos
