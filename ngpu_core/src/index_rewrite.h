// Index lists Vulkan cannot draw as the Xenos does: quads, line loops, fans and quad strips cut by a reset index, reset index other than
// 0xFFFF / 0xFFFFFFFF. Header only (tools/tests/test_index_rewrite.py).
#pragma once

#include <cstddef>
#include <cstdint>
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

}  // namespace xenos
