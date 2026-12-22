"""Dépavage des textures (ngpu_core/src/xenos_decode.h) : la copie par plages (TiledRun) et par tranches de rangées rend octet pour octet
ce que rend la copie bloc par bloc de TiledOffset2D, queue de mips empaquetée comprise. Programme C++ compilé ici (en-tête seul) ;
ignoré sans compilateur."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = next((c for c in (os.environ.get("CXX"), "clang++", "g++") if c and shutil.which(c)), None)

SOURCE = r"""
#include "xenos_decode.h"
#include <cstdio>
#include <random>
#include <set>
using namespace xenos;

static int errors = 0;
#define CHECK(cond, ...) do { if (!(cond) && ++errors <= 20) { std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// Reference : un bloc a la fois, puis l'ordre des octets sur le tout.
static std::vector<uint8_t> Reference(const uint8_t* physical, const TextureFetch& t, const MipLevel& m, uint32_t slice) {
  const TextureBlock block = GetTextureBlock(t.format);
  const uint32_t log2 = Log2Ceil(block.bytes);
  const uint32_t bx = (m.width + block.size - 1) / block.size, by = (m.height + block.size - 1) / block.size;
  std::vector<uint8_t> out(size_t(bx) * by * block.bytes);
  const uint8_t* src = physical + m.address + size_t(slice) * m.slice_bytes;
  for (uint32_t y = 0; y < by; ++y)
    for (uint32_t x = 0; x < bx; ++x) {
      const size_t at = t.tiled ? size_t(TiledOffset2D(int32_t(x + m.x_blocks), int32_t(y + m.y_blocks), m.pitch_blocks, log2))
                                : (size_t(y + m.y_blocks) * m.pitch_blocks + x + m.x_blocks) * block.bytes;
      std::memcpy(&out[(size_t(y) * bx + x) * block.bytes], src + at, block.bytes);
    }
  SwapEndian(out.data(), out.size(), t.endian);
  return out;
}

int main() {
  // 1) TiledOffset2D ne sort pas de la surface (arrondie a 4 Kio, comme slice_bytes), ne place pas deux blocs au meme endroit et garde
  // contigues les plages alignees de TiledRun blocs.
  for (uint32_t log2 = 0; log2 <= 4; ++log2)
    for (uint32_t pitch : {32u, 64u, 96u, 160u, 256u})
      for (int32_t rows : {32, 64, 96, 256}) {
        const uint32_t run = TiledRun(log2), size = (((pitch * uint32_t(rows)) << log2) + 4095) & ~4095u;
        std::set<int32_t> seen;
        int32_t last = 0;
        for (int32_t y = 0; y < rows; ++y)
          for (int32_t x = 0; x < int32_t(pitch); ++x) {
            const int32_t at = TiledOffset2D(x, y, pitch, log2), first = x - x % int32_t(run);
            seen.insert(at);
            last = std::max(last, at);
            CHECK(at >= 0 && at % (1 << log2) == 0, "decalage faux : log2 %u pas %u (%d,%d) -> %d", log2, pitch, x, y, at);
            CHECK(at == TiledOffset2D(first, y, pitch, log2) + ((x - first) << log2), "plage coupee : log2 %u pas %u (%d,%d)", log2, pitch, x, y);
          }
        CHECK(uint32_t(last) < size, "hors surface : log2 %u pas %u, %d rangees : %d pour %u octets", log2, pitch, rows, last, size);
        CHECK(seen.size() == size_t(pitch) * size_t(rows), "deux blocs au meme endroit : log2 %u pas %u, %d rangees", log2, pitch, rows);
      }

  // 2) UntileLevel et UntileTexture contre la reference, sur une memoire aleatoire.
  std::vector<uint8_t> memory(48u << 20);
  std::mt19937 random(1);
  for (size_t i = 0; i + 4 <= memory.size(); i += 4) { const uint32_t v = random(); std::memcpy(&memory[i], &v, 4); }
  int levels = 0, shifted = 0;
  for (uint32_t format : {kTex_8, kTex_8_8, kTex_8_8_8_8, kTex_16_16_16_16, kTex_DXT1, kTex_DXT4_5})
    for (auto [w, h] : {std::pair{128u, 128u}, {37u, 21u}, {300u, 200u}, {64u, 16u}, {16u, 256u}, {1024u, 512u}, {5u, 5u}})
      for (uint32_t dimension : {1u, 3u})
        for (bool tiled : {true, false}) {
          if (dimension == 3 && w != h) continue;
          TextureFetch t{};
          t.valid = true;
          t.format = format;
          t.endian = GetTextureBlock(format).bytes >= 4 ? 2 : GetTextureBlock(format).bytes == 1 ? 0 : 1;
          t.tiled = tiled;
          t.width = w;
          t.height = h;
          t.depth = dimension == 3 ? 6 : 1;
          t.pitch = (w + 31) & ~31u;
          t.dimension = dimension;
          t.address = 0x1000;
          t.mip_address = 0x1800000;
          t.mip_max_level = 12;
          t.packed_mips = true;
          uint32_t index = 0;
          for (const MipLevel& m : GetMipLevels(t)) {
            for (uint32_t slice : {0u, t.depth - 1}) {
              const std::vector<uint8_t> expected = Reference(memory.data(), t, m, slice);
              std::vector<uint8_t> got(expected.size());
              UntileLevel(memory.data(), t, m, slice, got.data());
              CHECK(got == expected, "UntileLevel : format %u %ux%u dim %u pave %d niveau %u tranche %u", format, w, h, dimension, tiled, index, slice);
              ++levels;
              shifted += m.x_blocks % TiledRun(Log2Ceil(GetTextureBlock(format).bytes)) != 0;
              if (index == 0 && !m.x_blocks && !m.y_blocks && tiled) {
                UntileTexture(memory.data(), t, slice, got.data());
                CHECK(got == expected, "UntileTexture : format %u %ux%u dim %u tranche %u", format, w, h, dimension, slice);
              }
            }
            ++index;
          }
        }
  CHECK(shifted > 0, "aucun niveau de la queue de mips n'a un decalage plus fin qu'une plage : cas non couvert");
  std::printf("%d niveaux compares, %d decales, %d erreur(s)\n", levels, shifted, errors);
  return errors ? 1 : 0;
}
"""


@unittest.skipUnless(CXX, "aucun compilateur C++")
class Untile(unittest.TestCase):
    def test_untile(self):
        with tempfile.TemporaryDirectory() as t:
            source, exe = os.path.join(t, "untile.cpp"), os.path.join(t, "untile")
            with open(source, "w", encoding="utf-8") as f:
                f.write(SOURCE)
            r = subprocess.run([CXX, "-std=c++20", "-O1", "-pthread", "-I", os.path.join(ROOT, "ngpu_core", "src"), source, "-o", exe],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
