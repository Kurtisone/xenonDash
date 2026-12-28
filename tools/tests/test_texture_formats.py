"""Formats de texture tassés (ngpu_core/src/xenos_decode.h) : ordre des composantes (X dans les bits de poids faible, comme le runtime
de référence), taille de bloc, alias _AS_16_16_16_16, permutation répliquée. Programme C++ compilé ici ; ignoré sans compilateur."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = next((c for c in (os.environ.get("CXX"), "clang++", "g++") if c and shutil.which(c)), None)

SOURCE = r"""
#include <algorithm>
#include <cstring>
#include "xenos_decode.h"
#include <cstdio>
using namespace xenos;

static int errors = 0;
#define CHECK(cond) do { if (!(cond)) { ++errors; std::printf("ligne %d : %s\n", __LINE__, #cond); } } while (0)

static bool Is(const uint8_t* t, int x, int y, int z, int w) { return t[0] == x && t[1] == y && t[2] == z && t[3] == w; }

int main() {
  uint8_t out[16 * 4];
  const uint8_t rgb565[4] = {0x1F, 0x00, 0x00, 0xF8};  // X seul, puis Z seul
  ExpandPacked(kTex_5_6_5, false, rgb565, 2, 1, out);
  CHECK(Is(out, 255, 0, 0, 0));
  CHECK(Is(out + 4, 0, 0, 255, 255));
  const uint8_t rgba4[2] = {0x21, 0x43};
  ExpandPacked(kTex_4_4_4_4, false, rgba4, 1, 1, out);
  CHECK(Is(out, 17, 34, 51, 68));
  uint16_t w[4];
  const uint32_t unorm = 1023u | 512u << 10 | 1u << 30;
  ExpandPacked(kTex_2_10_10_10_AS_16, false, reinterpret_cast<const uint8_t*>(&unorm), 1, 1, out);
  std::memcpy(w, out, 8);
  CHECK(w[0] == 65535 && w[1] == 32800 && w[2] == 0 && w[3] == 0x5555);
  const uint32_t snorm = 511u | 0x200u << 10 | 0x3FFu << 20 | 2u << 30;  // +1, -512 (borne a -1), -1/511, -2 (borne a -1)
  ExpandPacked(kTex_2_10_10_10, true, reinterpret_cast<const uint8_t*>(&snorm), 1, 1, out);
  std::memcpy(w, out, 8);
  CHECK(int16_t(w[0]) == 32767 && int16_t(w[1]) == -32767 && int16_t(w[2]) == -64 && int16_t(w[3]) == -32767);
  const uint8_t alpha[16] = {0x10, 0, 0, 0, 0, 0, 0, 0xF0, 0x02, 0, 0, 0, 0, 0, 0, 0};  // 2 blocs cote a cote
  uint8_t wide[2 * 16 * 4];
  ExpandPacked(kTex_DXT3A, false, alpha, 2, 1, wide);
  CHECK(Is(wide, 0, 0, 0, 0));
  CHECK(Is(wide + 4, 17, 17, 17, 17));
  CHECK(Is(wide + (3 * 8 + 3) * 4, 255, 255, 255, 255));
  CHECK(Is(wide + 4 * 4, 34, 34, 34, 34));

  CHECK(GetTextureBlock(kTex_5_6_5).bytes == 2 && GetTextureBlock(kTex_2_10_10_10).bytes == 4);
  CHECK(GetTextureBlock(kTex_DXN).size == 4 && GetTextureBlock(kTex_DXN).bytes == 16);
  CHECK(GetTextureBlock(kTex_DXT1_AS_16).bytes == 8 && GetTextureBlock(kTex_DXT4_5_AS_16).bytes == 16);
  CHECK(GetTextureBlock(kTex_8_8_8_8_AS_16).bytes == 4 && PackedTexelBytes(kTex_8_8_8_8_AS_16) == 0);
  CHECK(PackedTexelBytes(kTex_8_8_8_8) == 0 && PackedTexelBytes(kTex_2_10_10_10_AS_16) == 8);
  // permutation identite (XYZW = 0x688) sur 2 composantes -> XYYY ; 0 et 1 gardes
  CHECK(ReplicateSwizzle(0x688, 2) == (0u | 1u << 3 | 1u << 6 | 1u << 9));
  CHECK(ReplicateSwizzle(4u | 5u << 3 | 2u << 6 | 3u << 9, 2) == (4u | 5u << 3 | 1u << 6 | 1u << 9));

  // Signes par composante (0 non signe, 1 signe, 2 biaise, 3 gamma), apres permutation (XYZW = 0x688, XY11 = 0xB48).
  const auto fetch = [](uint32_t format, uint32_t signs, uint32_t swizzle) {
    static uint8_t memory[0x4000];
    const uint32_t d[6] = {2u | signs << 2, format, 0, swizzle << 1, 0, 1u << 9};
    for (uint32_t i = 0; i < 6; ++i)
      for (uint32_t b = 0; b < 4; ++b) memory[device::kFetchConstants + 4 * i + b] = uint8_t(d[i] >> (24 - 8 * b));
    return DecodeTextureFetch(DeviceState{memory}, 0);
  };
  CHECK(fetch(kTex_8_8_8_8, 0x55, 0x688).is_signed && !fetch(kTex_8_8_8_8, 0, 0x688).is_signed);
  CHECK(fetch(kTex_8_8, 0x05, 0xB48).is_signed);    // V8U8 : z et w constants, leur signe ne compte pas
  CHECK(!fetch(kTex_8_8, 0x05, 0x688).is_signed);   // w lu, non signe
  CHECK(!fetch(kTex_8_8_8_8, 0, 0xB6D).is_signed);  // aucune composante lue
  CHECK(SignComponents(fetch(kTex_8_8_8_8, 0x0A, 0x688), 2) == 3 && SignComponents(fetch(kTex_4_4_4_4, 0x20, 0x688), 2) == 4);
  CHECK(SignComponents(fetch(kTex_8_8_8_8, 0x20, 0x60A), 2) == 1);  // ZYXW : z lu en x
  CHECK(OffsetSignedBytes(fetch(kTex_8_8_8_8, 0x05, 0x688)) == 3 && OffsetSignedBytes(fetch(kTex_8_8_8_8, 0x55, 0x688)) == 0);
  CHECK(OffsetSignedBytes(fetch(kTex_DXT1, 0x05, 0x688)) == 0);
  uint8_t texels[8] = {0x80, 0x7F, 0x10, 0xFF, 0, 0xFF, 0x20, 0};
  OffsetBytes(texels, 8, 4, 3);  // -128 -> 0, 127 -> 255, 0 -> 128, -1 -> 127
  CHECK(Is(texels, 0, 255, 0x10, 0xFF) && Is(texels + 4, 128, 127, 0x20, 0));
  for (uint32_t endian = 0; endian < 4; ++endian)  // copie = deplacement puis SwapEndian, toute taille multiple de 4
    for (uint32_t size : {0u, 2u, 4u, 6u, 12u, 252u, 260u, 1020u}) {
      uint8_t source[1024], expected[1024], copy[1024];
      for (uint32_t i = 0; i < 1024; ++i) source[i] = uint8_t(i * 7 + i / 256), copy[i] = expected[i] = 0xCC;
      std::memcpy(expected, source, size);
      SwapEndian(expected, size, endian);
      CopySwapEndian(copy, source, size, endian);
      CHECK(!std::memcmp(copy, expected, 1024));
    }
  std::printf(errors ? "%d erreurs\n" : "OK\n", errors);
  return errors != 0;
}
"""


@unittest.skipUnless(CXX, "compilateur C++ absent")
class TextureFormats(unittest.TestCase):
    def test_packed(self):
        with tempfile.TemporaryDirectory() as d:
            src, exe = os.path.join(d, "t.cpp"), os.path.join(d, "t")
            with open(src, "w") as h:
                h.write(SOURCE)
            subprocess.run([CXX, "-std=c++20", "-O1", "-I", os.path.join(ROOT, "ngpu_core", "src"), src, "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout)


if __name__ == "__main__":
    unittest.main()
