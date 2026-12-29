#pragma once
// Vertex -> pixel interpolators. The GPU links them by register: export oN is the pixel shader's rN, and the recompiled shaders do the same
// (XenosRecomp, microcode key: oN -> TEXCOORDN -> rN). D3D links by semantic: when a pair disagrees it patches the exports of the vertex
// shader it loads, which the recompiled one does not know. The pixel shader's input locations are permuted instead, per pair.
// A container without a table (synthetic: microcode found in a command stream) keeps the registers: its exports are already patched.
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

namespace ngpu_core {

struct Interpolator {
  uint8_t reg, semantic;  // semantic: usage << 4 | usage index
};

// `data`: whole container (big endian). Empty: no table, or a synthetic one (16 entries, TEXCOORDk in rk).
inline std::vector<Interpolator> ReadInterpolators(const uint8_t* data) {
  const auto word = [&](size_t at) {
    return uint32_t(data[at]) << 24 | uint32_t(data[at + 1]) << 16 | uint32_t(data[at + 2]) << 8 | data[at + 3];
  };
  std::vector<Interpolator> out;
  if (!data) return out;
  const size_t virtual_size = word(4), shader = word(0x18);
  if (shader + 0x24 > virtual_size) return out;
  const uint32_t count = word(shader + 0x14) >> 5 & 0x1F;
  const size_t first = word(0) & 1 ? shader + 0x24 + 4 * (size_t(word(shader + 0x18)) + word(shader + 0x1C)) : shader + 0x20;
  if (first + 4 * count > virtual_size) return out;
  bool synthetic = count == 16;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t value = word(first + 4 * i);
    out.push_back({uint8_t(value >> 8 & 0xF), uint8_t(value & 0xFF)});
    synthetic &= (value & 0xFFF) == (i << 8 | 5u << 4 | i);
  }
  if (synthetic) out.clear();
  return out;
}

// Location read by each pixel shader register (a permutation); empty: the registers agree.
inline std::optional<std::array<uint8_t, 16>> LinkInterpolators(const std::vector<Interpolator>& vs, const std::vector<Interpolator>& ps) {
  constexpr uint8_t kNone = 0xFF;
  std::array<uint8_t, 16> link;
  link.fill(kNone);
  uint32_t used = 0;
  for (const Interpolator& in : ps)
    for (const Interpolator& out : vs)
      if (in.semantic == out.semantic && link[in.reg] == kNone && !(used >> out.reg & 1)) {
        link[in.reg] = out.reg;
        used |= 1u << out.reg;
      }
  bool moved = false;
  for (uint8_t r = 0; r < 16; ++r) moved |= link[r] != kNone && link[r] != r;
  if (!moved) return std::nullopt;
  for (uint8_t r = 0; r < 16; ++r)
    if (link[r] == kNone && !(used >> r & 1)) link[r] = r, used |= 1u << r;
  for (uint8_t r = 0; r < 16; ++r) {
    if (link[r] != kNone) continue;
    uint8_t free = 0;
    while (used >> free & 1) ++free;
    link[r] = free;
    used |= 1u << free;
  }
  return link;
}

// Pixel shader registers taken flat from the first vertex: SQ_INTERPOLATOR_CNTL (0x2182) bits 0-15, param_shade, set = interpolated
// (freedreno a2xx, whose inputs are all smooth, writes 0xFFFFFFFF). `ps` empty (synthetic container): the first registers, as many as the
// vertex shader exports (SQ_PROGRAM_CNTL 0x2180 bits 20-23, count - 1).
inline uint16_t FlatInterpolators(uint32_t interpolator_cntl, uint32_t program_cntl, const std::vector<Interpolator>& ps) {
  uint32_t used = 0;
  for (const Interpolator& in : ps) used |= 1u << in.reg;
  if (ps.empty()) used = (2u << (program_cntl >> 20 & 0xF)) - 1;
  return uint16_t(used & ~interpolator_cntl);
}

// Applies the link to the pixel shader's SPIR-V: Location (30) of its Input (1) variables. `flat`: registers to decorate Flat (14).
inline void LinkInputLocations(std::vector<uint8_t>& spirv, const std::array<uint8_t, 16>& link, uint16_t flat = 0) {
  uint32_t* w = reinterpret_cast<uint32_t*>(spirv.data());
  std::vector<uint32_t> decorations;
  size_t annotations = 0;  // first word of an OpDecorate
  const size_t n = spirv.size() / 4;
  std::unordered_map<uint32_t, size_t> locations;  // variable -> word of its location
  for (size_t i = 5; i < n && w[i] >> 16; i += w[i] >> 16) {
    const uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
    if (i + count > n) break;
    if (op == 71 && !annotations) annotations = i;
    if (op == 71 && count >= 4 && w[i + 2] == 30) locations[w[i + 1]] = i + 3;
    if (op != 59 || count < 4 || w[i + 3] != 1) continue;
    if (const auto it = locations.find(w[i + 2]); it != locations.end() && w[it->second] < 16) {
      if (flat >> w[it->second] & 1) decorations.insert(decorations.end(), {3u << 16 | 71, w[i + 2], 14});
      w[it->second] = link[w[it->second]];
    }
  }
  const uint8_t* added = reinterpret_cast<const uint8_t*>(decorations.data());
  spirv.insert(spirv.begin() + ptrdiff_t(annotations * 4), added, added + decorations.size() * 4);
}

}  // namespace ngpu_core
