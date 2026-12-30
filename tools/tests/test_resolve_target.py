"""Resolve D3D vers une face de cube, une couche, une tranche 3D ou un niveau de mip (ngpu_core/src/resolve_target.h) : le niveau et la tranche
sont retrouvés depuis RB_COPY_DEST_BASE, que l'appel les donne ou non. Adresses de référence : calcul du D3D de console (XDK 2.0.11775,
`base + somme des niveaux précédents + tranche * taille`, tailles arrondies à 4 Ko). Programme C++ compilé ici ; ignoré sans compilateur."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = next((c for c in (os.environ.get("CXX"), "clang++", "g++") if c and shutil.which(c)), None)

SOURCE = r"""
#include "resolve_target.h"
#include <cstdio>
using namespace xenos;

static int errors = 0;
#define CHECK(cond, ...) do { if (!(cond) && ++errors <= 20) { std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

enum Kind { k2D = 1, k3D = 2, kCube = 3, kArray = 4 };

// Fetch constant of a tiled 8_8_8_8 texture.
static TextureFetch Make(Kind kind, uint32_t w, uint32_t h, uint32_t depth, uint32_t max_level, bool packed) {
  uint32_t d[6] = {};
  d[0] = 2 | (((w + 31) & ~31u) / 32) << 22 | 1u << 31;
  d[1] = 0x10000000 | 6 | 2 << 6 | (kind == kArray ? 1u << 10 : 0);
  d[2] = kind == k3D ? (w - 1) | (h - 1) << 11 | (depth - 1) << 22 : (w - 1) | (h - 1) << 13 | (kind == kArray ? (depth - 1) << 26 : 0);
  d[3] = 0x688 << 1;
  d[4] = max_level << 6;
  d[5] = (max_level ? 0x12000000 : 0) | uint32_t(packed) << 11 | uint32_t(kind == kArray ? 1 : kind) << 9;
  return DecodeTextureWords(d);
}

static uint32_t Pow2(uint32_t v) { uint32_t p = 1; while (p < v) p *= 2; return p; }
static uint32_t Tile(uint32_t v) { return (v + 31) & ~31u; }

// What the console's D3D puts in RB_COPY_DEST_BASE.
static uint32_t Register(Kind kind, uint32_t w, uint32_t h, uint32_t level, uint32_t slice, uint32_t dx, uint32_t dy, uint32_t* pitch_out = nullptr) {
  const uint32_t faces = kind == kCube ? 6 : 1;
  uint32_t address = level ? 0x12000000 : 0x10000000;
  for (uint32_t l = 1; l < level; ++l) address += Tile(std::max(Pow2(w) >> l, 1u)) * Tile(std::max(Pow2(h) >> l, 1u)) * 4 * faces;
  const uint32_t pitch = Tile(level ? std::max(Pow2(w) >> level, 1u) : w), rows = Tile(level ? std::max(Pow2(h) >> level, 1u) : h);
  if (pitch_out) *pitch_out = pitch;
  return address + (kind == k3D ? slice & ~7u : slice) * pitch * rows * 4 + (dy * pitch + dx * 32) * 4;
}

static void Sweep(const char* name, Kind kind, uint32_t w, uint32_t h, uint32_t depth, uint32_t max_level) {
  const TextureFetch t = Make(kind, w, h, depth, max_level, false);
  const uint32_t slices = kind == kCube ? 6 : kind == k2D ? 1 : depth;
  CHECK(PartSlices(t) == slices, "%s: %u slices", name, PartSlices(t));
  for (uint32_t level = 0; level <= max_level; ++level)
    for (uint32_t slice = 0; slice < slices; ++slice)
      for (const auto [dx, dy] : {std::pair{0u, 0u}, {32u, 0u}, {0u, 32u}, {32u, 64u}}) {
        if (dx >= std::max(w >> level, 1u) || dy >= std::max(h >> level, 1u)) continue;
        uint32_t pitch;
        const uint32_t base = Register(kind, w, h, level, slice, dx, dy, &pitch), point = (dy * pitch + dx * 32) * 4;
        const uint32_t info = kind == k3D ? 8 | (slice & 7) << 4 : 0;
        ResolveTarget r = FindResolveTarget(t, base, point, info, level, slice);
        CHECK(r.found && r.level == level && r.slice == slice && r.offset == point && r.width == std::max(w >> level, 1u) && r.height == std::max(h >> level, 1u),
              "%s level %u slice %u point %u,%u: found %d level %u slice %u offset %X", name, level, slice, dx, dy, r.found, r.level, r.slice, r.offset);
        // No destination point, meaningless arguments: the register alone (3D: with the rank in RB_COPY_DEST_INFO).
        if (!point) {
          r = FindResolveTarget(t, base, 0, info, 0xDEADBEEF, 0x82001234);
          CHECK(r.found && r.level == level && r.slice == slice, "%s without hint, level %u slice %u: found %d level %u slice %u", name, level, slice, r.found, r.level,
                r.slice);
        }
        if (kind == k3D) {  // XDK that leaves RB_COPY_DEST_INFO at 0
          r = FindResolveTarget(t, base, point, 0, level, slice);
          CHECK(r.found && r.slice == slice, "%s without RB_COPY_DEST_INFO, slice %u: %u", name, slice, r.slice);
          const uint32_t left = ((depth + 3) & ~3u) - (slice & ~7u);
          CHECK(r.group_bytes == std::min(left, 8u) * Tile(w) * Tile(h) * 4, "%s group of slice %u: %X", name, slice, r.group_bytes);
        } else {
          CHECK(!r.group_bytes, "%s: group", name);
        }
      }
}

int main() {
  Sweep("2D", k2D, 1280, 720, 1, 0);
  Sweep("2D mips", k2D, 512, 512, 1, 9);
  Sweep("2D mips, not a power of 2", k2D, 1280, 720, 1, 10);
  Sweep("cube", kCube, 256, 256, 6, 0);
  Sweep("cube mips", kCube, 256, 256, 6, 8);
  Sweep("3D", k3D, 64, 64, 20, 0);
  Sweep("array", kArray, 128, 64, 12, 0);

  // Another address: nothing found, the copy stays a plain one.
  const TextureFetch cube = Make(kCube, 256, 256, 6, 0, false);
  CHECK(!FindResolveTarget(cube, 0x13000000, 0, 0, 0, 0).found, "foreign address found");
  CHECK(!FindResolveTarget(cube, 0x10000000 + 6 * 256 * 256 * 4, 0, 0, 0, 6).found, "seventh face found");
  // A point D3D did not add to the register.
  const ResolveTarget kept = FindResolveTarget(cube, Register(kCube, 256, 256, 0, 2, 0, 0), 32 * 256 * 4, 0, 0, 2);
  CHECK(kept.found && kept.slice == 2 && kept.offset == 0, "point not in the register: slice %u offset %X", kept.slice, kept.offset);
  // Packed tail: its levels are not targets, those above are.
  CHECK(ResolvableLevels(Make(k2D, 256, 256, 1, 8, true)).size() == 4, "packed tail of 256: %zu levels", ResolvableLevels(Make(k2D, 256, 256, 1, 8, true)).size());
  CHECK(ResolvableLevels(Make(k2D, 256, 256, 1, 8, false)).size() == 9, "unpacked 256: %zu levels", ResolvableLevels(Make(k2D, 256, 256, 1, 8, false)).size());
  CHECK(PhysicalTextureAddress(0xE1234000) == 0x01235000 && PhysicalTextureAddress(0xA1234000) == 0x01234000 && PhysicalTextureAddress(0x1ABCD000) == 0x1ABCD000,
        "physical addresses");
  // Luminance chain of Trials Fusion: images copied 32 texels wide, read at their useful size. Expected: every texel of the texture at the
  // address it has in the image, and no texture whose memory is laid out otherwise.
  const auto corner = [](uint32_t tw, uint32_t th, uint32_t w, uint32_t h) { return IsCornerOfResolved(Make(k2D, tw, th, 1, 0, false), w, h); };
  CHECK(corner(16, 16, 32, 16) && corner(4, 4, 32, 32) && corner(1, 1, 32, 1) && corner(1000, 600, 1024, 608), "corner refused");
  CHECK(!corner(32, 16, 32, 16) && !corner(1024, 608, 1024, 608), "whole image taken for a corner");
  CHECK(!corner(32, 16, 64, 16) && !corner(16, 16, 64, 16), "corner of an image with another pitch");
  CHECK(!corner(16, 32, 32, 16) && !corner(40, 16, 32, 16), "texture larger than the image");
  CHECK(!IsCornerOfResolved(Make(kCube, 16, 16, 6, 0, false), 32, 32) && !IsCornerOfResolved(Make(kArray, 16, 16, 4, 0, false), 32, 32), "cube or array");
  // Shadow image of Trials Fusion: 512x512 texture, 256x256 of it copied with the pitch and height of the whole.
  const auto partly = [](uint32_t tw, uint32_t th, uint32_t cw, uint32_t ch, uint32_t pitch, uint32_t h) {
    return IsPartlyResolved(Make(k2D, tw, th, 1, 0, false), cw, ch, pitch, h);
  };
  CHECK(partly(512, 512, 256, 256, 512, 512) && partly(512, 512, 512, 128, 512, 512) && partly(500, 512, 256, 256, 512, 512), "partial copy refused");
  CHECK(!partly(512, 512, 512, 512, 512, 512) && !partly(512, 512, 0, 0, 512, 512), "whole or empty copy taken for a partial one");
  CHECK(!partly(512, 512, 256, 256, 256, 256) && !partly(512, 512, 256, 256, 1024, 512) && !partly(512, 512, 256, 256, 512, 2048), "copy of another layout");
  CHECK(!partly(512, 512, 256, 256, 0, 0), "copy of unknown layout");
  CHECK(!IsPartlyResolved(Make(kCube, 512, 512, 6, 0, false), 256, 256, 512, 512), "cube");
  std::printf("%d errors\n", errors);
  return errors != 0;
}
"""


@unittest.skipUnless(CXX, "aucun compilateur C++")
class ResolveTarget(unittest.TestCase):
    def test_levels_and_slices(self):
        with tempfile.TemporaryDirectory() as folder:
            source, program = os.path.join(folder, "t.cpp"), os.path.join(folder, "t")
            with open(source, "w", encoding="utf-8") as f:
                f.write(SOURCE)
            built = subprocess.run([CXX, "-std=c++20", "-O1", "-Wall", "-I", os.path.join(ROOT, "ngpu_core", "src"), source, "-o", program, "-lpthread"],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[-3000:])
            run = subprocess.run([program], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout[-3000:])


if __name__ == "__main__":
    unittest.main()
