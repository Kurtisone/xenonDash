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
#include <cmath>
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
  // 6_5_5 : X, Y sur 5 bits, Z sur 6 (poids forts), W = Z.
  const uint8_t c655[2] = {0x1F, 0xFC};  // X = 31, Y = 0, Z = 63
  ExpandPacked(kTex_6_5_5, false, c655, 1, 1, out);
  CHECK(Is(out, 255, 0, 255, 255));
  const uint32_t r11 = 2047u | 1024u << 11 | 1023u << 22;
  ExpandPacked(kTex_10_11_11_AS_16, false, reinterpret_cast<const uint8_t*>(&r11), 1, 1, out);
  std::memcpy(w, out, 8);
  CHECK(w[0] == 65535 && w[1] == 32784 && w[2] == 65535 && w[3] == 65535);
  const uint32_t r10 = 1023u | 0x400u << 10 | 0x3FFu << 21;  // X 10 bits, Y 11, Z 11 ; en signe : -1/511, -1, +1023/1023
  ExpandPacked(kTex_11_11_10, true, reinterpret_cast<const uint8_t*>(&r10), 1, 1, out);
  std::memcpy(w, out, 8);
  CHECK(int16_t(w[0]) == -64 && int16_t(w[1]) == -32767 && int16_t(w[2]) == 32767 && w[3] == w[2]);
  // 4:2:2 : bloc 2x1 de 4 octets, R = Cr, G = Y du texel, B = Cb.
  const uint8_t yuv[4] = {10, 20, 30, 40};
  ExpandPacked(kTex_Cr_Y1_Cb_Y0_REP, false, yuv, 1, 1, out);
  CHECK(Is(out, 40, 10, 20, 20) && Is(out + 4, 40, 30, 20, 20));
  ExpandPacked(kTex_Y1_Cr_Y0_Cb_REP, false, yuv, 1, 1, out);
  CHECK(Is(out, 30, 20, 10, 10) && Is(out + 4, 30, 40, 10, 10));
  CHECK(GetTextureBlock(kTex_Cr_Y1_Cb_Y0_REP).size == 2 && GetTextureBlock(kTex_Cr_Y1_Cb_Y0_REP).height() == 1);
  CHECK(GetTextureBlock(kTex_DXT1).height() == 4 && GetTextureBlock(kTex_CTX1).bytes == 8);
  // CTX1 : extremites G0 R0 G1 R1, une rangee d'indices par octet, texel 0 dans les bits faibles.
  const uint8_t ctx1[8] = {30, 90, 60, 180, 0xE4, 0, 0, 0x55};  // rangee 0 : indices 0 1 2 3 ; rangee 3 : 1
  uint8_t rg[16 * 2];
  ExpandPacked(kTex_CTX1, false, ctx1, 1, 1, rg);
  CHECK(rg[0] == 90 && rg[1] == 30 && rg[2] == 180 && rg[3] == 60);
  CHECK(rg[4] == 120 && rg[5] == 40 && rg[6] == 150 && rg[7] == 50);
  CHECK(rg[8] == 90 && rg[24] == 180 && rg[25] == 60);
  float f[4];
  const uint32_t d24 = 0xFFFFFFu << 8 | 0x7F;  // profondeur au maximum, stencil ignore
  ExpandPacked(kTex_24_8, false, reinterpret_cast<const uint8_t*>(&d24), 1, 1, reinterpret_cast<uint8_t*>(f));
  CHECK(f[0] == 1.0f);
  const uint32_t half = 0xE00000u << 8, denormal = 0x000001u << 8;  // 20e4 : exposant 14 -> 0.5 ; le plus petit denormal = 2^-34
  ExpandPacked(kTex_24_8_FLOAT, false, reinterpret_cast<const uint8_t*>(&half), 1, 1, reinterpret_cast<uint8_t*>(f));
  CHECK(f[0] == 0.5f);
  CHECK(Depth20e4(denormal >> 8) == std::ldexp(1.0f, -34));
  const float xyz[3] = {1.5f, -2.0f, 3.0f};
  ExpandPacked(kTex_32_32_32_FLOAT, false, reinterpret_cast<const uint8_t*>(xyz), 1, 1, reinterpret_cast<uint8_t*>(f));
  CHECK(f[0] == 1.5f && f[1] == -2.0f && f[2] == 3.0f && f[3] == 3.0f);
  CHECK(GetTextureBlock(kTex_16_16_EXPAND).bytes == 4 && GetTextureBlock(kTex_8_A).bytes == 1);
  CHECK(GetTextureBlock(kTex_32_32_32_32).bytes == 16 && HostComponents(kTex_32_32) == 2 && HostComponents(kTex_8_A) == 1);
  CHECK(HostComponents(kTex_8_8_8_8) == 4 && HostComponents(kTex_DXN) == 2);
  // Volume compresse lineaire : 8x8x2 en DXT1 = 2x2 blocs par tranche, rangees de 256 octets, tranches de 32 rangees.
  static uint8_t volume[2 * 32 * 256];
  for (uint32_t z = 0; z < 2; ++z)
    for (uint32_t y = 0; y < 2; ++y)
      for (uint32_t i = 0; i < 16; ++i) volume[z * 32 * 256 + y * 256 + i] = uint8_t(64 * z + 32 * y + i);
  TextureFetch v{};
  v.format = kTex_DXT1, v.width = 8, v.height = 8, v.depth = 2, v.dimension = 2, v.pitch = 128;
  uint8_t blocks[2 * 2 * 16];
  CHECK(UntileTexture3D(volume, v, blocks) == 16);
  CHECK(blocks[0] == 0 && blocks[16] == 32 && blocks[32] == 64 && blocks[63] == 64 + 32 + 15);
  v.format = kTex_32_32_32_FLOAT, v.dimension = 1, v.depth = 1, v.tiled = true;
  CHECK(GetMipLevels(v).empty());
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
