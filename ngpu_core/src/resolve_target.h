// Where a D3D Resolve lands in its texture: mip level, and cube face, array layer or 3D slice; what part of a resolved image a texture reads. Header only (tools/tests/test_resolve_target.py).
#pragma once

#include "xenos_decode.h"

namespace xenos {

struct ResolveTarget {
  bool found = false;
  uint32_t level = 0, slice = 0;
  uint32_t offset = 0;         // bytes of the destination point already counted in RB_COPY_DEST_BASE
  uint32_t width = 0, height = 0;  // of the level
  uint32_t group_bytes = 0;    // 3D: memory of the group of 8 slices the copy writes into; else 0
};

// D3D moves the address of a fetch constant kept in its texture object from virtual to physical when it binds it.
inline uint32_t PhysicalTextureAddress(uint32_t address) { return (address & 0x1FFFFFFF) + (address >= 0xE0000000u ? 0x1000 : 0); }

// First 2D image of a texture: the slices of a 3D texture go by groups of 8, tiled together (RB_COPY_DEST_INFO holds the slice in its group).
inline uint32_t PartAddress(const TextureFetch& t, const MipLevel& m, uint32_t slice) {
  return m.address + (t.dimension == 2 ? slice & ~7u : slice) * m.slice_bytes;
}

// Slices of a level: cube faces, array layers, 3D depth.
inline uint32_t PartSlices(const TextureFetch& t) { return t.dimension == 0 ? 1u : std::max(t.depth, 1u); }

// Levels a resolve can target: D3D gives the levels of a packed tail a linear offset that means nothing in a tiled texture, and the layout of the
// levels of 3D and stacked textures is not known here.
inline std::vector<MipLevel> ResolvableLevels(const TextureFetch& t) {
  std::vector<MipLevel> levels = GetMipLevels(t);
  size_t count = 0;
  while (count < levels.size() && !levels[count].x_blocks && !levels[count].y_blocks) ++count;
  levels.resize((t.dimension == 2 || t.stacked) ? std::min<size_t>(count, 1) : count);
  return levels;
}

// `base`: RB_COPY_DEST_BASE; `point`: bytes of the destination point, which D3D may have added to it; `info`: RB_COPY_DEST_INFO (0 in the shadow
// of some XDKs). The level and slice of the call are only a hint, checked against the register; otherwise the register decides.
inline ResolveTarget FindResolveTarget(const TextureFetch& t, uint32_t base, uint32_t point, uint32_t info, uint32_t level_hint, uint32_t slice_hint) {
  ResolveTarget target;
  const std::vector<MipLevel> levels = ResolvableLevels(t);
  const uint32_t slices = PartSlices(t);
  base &= 0xFFFFF000;
  const auto matches = [&](uint32_t level, uint32_t slice) {
    if (level >= levels.size() || slice >= slices) return false;
    const uint32_t part = PartAddress(t, levels[level], slice);
    if (base != part && base - point != part) return false;
    target.found = true;
    target.level = level;
    target.slice = slice;
    target.offset = base - part;
    target.width = levels[level].width;
    target.height = levels[level].height;
    return true;
  };
  if (!matches(level_hint, slice_hint)) {
    const uint32_t step = t.dimension == 2 ? 8 : 1;
    for (uint32_t level = 0; level < levels.size() && !target.found; ++level)
      for (uint32_t slice = 0; slice < slices && !target.found; slice += step) matches(level, slice);
  }
  if (target.found && t.dimension == 2) {
    const uint32_t group = target.slice & ~7u;
    if (info & 8) target.slice = group | ((info >> 4) & 7);
    target.group_bytes = std::min(8u, ((slices + 3) & ~3u) - group) * levels[0].slice_bytes;
  }
  return target;
}

// A texture narrower or lower than the resolved image at its address, with the same texels at the same place: the copy pitch is a multiple of 32
// texels, and tiled memory puts a texel by that pitch. True: the texture is the top-left corner of the image (`width` x `height`).
inline bool IsCornerOfResolved(const TextureFetch& t, uint32_t width, uint32_t height) {
  return !t.stacked && t.dimension == 1 && t.width && t.height && t.pitch == width && ((t.width + 31) & ~31u) == width && t.height <= height &&
         (t.width != width || t.height != height);
}

// The converse: a texture whose top-left `cover_w` x `cover_h` texels alone were copied, `pitch` x `height` being what the copy declared
// (RB_COPY_DEST_PITCH). Same pitch: its texels are at the same place; the rest of the texture is not in the image.
inline bool IsPartlyResolved(const TextureFetch& t, uint32_t cover_w, uint32_t cover_h, uint32_t pitch, uint32_t height) {
  return !t.stacked && t.dimension == 1 && cover_w && cover_h && pitch && t.pitch == pitch && t.width <= pitch && t.height == height && cover_w <= t.width &&
         cover_h <= t.height && (cover_w < t.width || cover_h < t.height);
}

}  // namespace xenos
