"""Formats de sommets sans équivalent hôte (ngpu_core/src/vertex_convert.h) : entiers 32 bits en flottants, normales de tout format en
10_11_11, flux dérivé de 4 x 32 bits pour le reste. Programme C++ compilé ici."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = next((c for c in (os.environ.get("CXX"), "clang++", "g++") if c and shutil.which(c)), None)

SOURCE = r"""
#include "vertex_convert.h"
#include <array>
#include <cstdio>
using namespace ngpu_core::vertex_convert;
namespace xe = ::xenos;

static int errors = 0;
#define CHECK(cond) do { if (!(cond)) { ++errors; std::printf("ligne %d : %s\n", __LINE__, #cond); } } while (0)

static float F(uint32_t bits) { return std::bit_cast<float>(bits); }
// x, y, z d'un mot 10_11_11 (celui que les shaders décodent).
static float X(uint32_t w) { return Normalized(w, 11, true); }
static float Y(uint32_t w) { return Normalized(w >> 11, 11, true); }
static float Z(uint32_t w) { return Normalized(w >> 22, 10, true); }
static bool Near(float a, float b) { return std::fabs(a - b) < 0.01f; }

int main() {
  CHECK(Normalized(0x7FFF, 16, true) == 1.0f && Normalized(0x8000, 16, true) == -1.0f && Normalized(0xFF, 8, false) == 1.0f);

  uint32_t v;
  CHECK(F(IntToFloat(uint32_t(-5), true, true, 0)) == -5.0f);
  CHECK(F(IntToFloat(7, false, true, 2)) == 28.0f);
  CHECK(F(IntToFloat(0x7FFFFFFF, true, false, 0)) == 1.0f);
  CHECK(F(IntToFloat(0xFFFFFFFF, false, false, -1)) == 0.5f);

  // 16_16 : première composante en poids fort.
  v = ToNormal(0x7FFF8001u, 0, xe::k_16_16, true);
  CHECK(Near(X(v), 1) && Near(Y(v), -1) && Near(Z(v), 0));
  v = ToNormal(0x00007FFFu, 0x80010000u, xe::k_16_16_16_16, true);
  CHECK(Near(X(v), 0) && Near(Y(v), 1) && Near(Z(v), -1));
  v = ToNormal(0x007F817Fu, 0, xe::k_8_8_8_8, true);
  CHECK(Near(X(v), 1) && Near(Y(v), -1) && Near(Z(v), 1));
  v = ToNormal(511u | (513u << 10), 0, xe::k_2_10_10_10, true);
  CHECK(Near(X(v), 1) && Near(Y(v), -1) && Near(Z(v), 0));
  v = ToNormal(511u | (1025u << 10) | (1023u << 21), 0, xe::k_11_11_10, true);
  CHECK(Near(X(v), 1) && Near(Y(v), -1) && Near(Z(v), 1));

  // Flux dérivé. Exposant, entiers et bit bas des 11 bits ; composantes absentes 0 et 1.
  const auto wide = [](uint32_t format, bool is_signed, bool is_integer, int32_t exp_adjust, uint32_t w0, uint32_t w1 = 0, bool as_uint = false,
                       uint32_t choice = kIdentityChoice, bool no_zero = false) {
    xe::VertexFetchInstruction fetch{};
    fetch.format = format, fetch.is_signed = is_signed, fetch.is_integer = is_integer, fetch.exp_adjust = exp_adjust, fetch.no_zero = no_zero;
    const uint32_t words[4] = {w0, w1, 0, 0};
    std::array<uint32_t, 4> out;
    uint32_t raw[4];
    Widen(words, PackConversion(fetch, as_uint, choice), raw);
    std::copy(raw, raw + 4, out.begin());
    return out;
  };
  const auto is = [](const std::array<uint32_t, 4>& o, float x, float y, float z, float w) {
    return F(o[0]) == x && F(o[1]) == y && F(o[2]) == z && F(o[3]) == w;
  };
  CHECK(is(wide(xe::k_10_11_11, true, false, 0, 1023u | (0x401u << 11) | (511u << 22)), 1, -1, 1, 1));
  CHECK(is(wide(xe::k_10_11_11, true, true, 0, 1u | (0x7FFu << 11) | (0x200u << 22)), 1, -1, -512, 1));
  CHECK(is(wide(xe::k_11_11_10, false, true, 3, 1023u | (5u << 10) | (2047u << 21)), 8184, 40, 16376, 1));
  CHECK(is(wide(xe::k_16_16, true, false, 4, 0x80007FFFu), 16, -16, 0, 1));
  CHECK(is(wide(xe::k_16_16_16_16, true, true, -1, 0x0002FFFEu, 0x00040003u), -1, 1, 1.5f, 2));
  CHECK(is(wide(xe::k_8_8_8_8, false, false, 1, 0xFF0000FFu), 2, 0, 0, 2));
  CHECK(is(wide(xe::k_2_10_10_10, true, true, 0, 0x3FFu | (1u << 30)), -1, 0, 0, 1));
  CHECK(is(wide(xe::k_16_16_FLOAT, false, false, 1, 0x7C003C00u), 2, 131072, 0, 1));   // exposant 31 : pas d'infini sur Xenos
  CHECK(is(wide(xe::k_32_FLOAT, false, false, -2, std::bit_cast<uint32_t>(6.0f)), 1.5f, 0, 0, 1));
  CHECK(is(wide(xe::k_16_16, true, false, 0, 0x80007FFFu, 0, false, kIdentityChoice, true), 1, -1, 0, 1));   // (2c + 1) / (2^n - 1)
  CHECK(is(wide(xe::k_16_16, false, true, 0, 0x00020001u, 0, false, 1 | 0 << 3 | 5 << 6 | 4 << 9), 2, 1, 1, 0));
  CHECK((wide(xe::k_16_16_16_16, true, false, 0, 0xFFFF0003u, 7, true) == std::array<uint32_t, 4>{3, 0xFFFFFFFFu, 7, 0}));

  // Flux de deux éléments, dernier sommet incomplet : zéros ; pas nul : un sommet.
  const uint32_t stream[5] = {0x00020001u, 10, 0x00040003u, 20, 0x00060005u};
  xe::VertexFetchInstruction a{}, b{};
  a.format = xe::k_16_16, a.is_integer = true;
  b.format = xe::k_32, b.is_integer = true;
  const std::vector<std::pair<uint32_t, uint32_t>> elements = {{0, PackConversion(a, false, kIdentityChoice)}, {4, PackConversion(b, false, kIdentityChoice)}};
  CHECK(WideVertices(20, 8) == 3 && WideVertices(20, 0) == 1);
  float out[3 * 8];
  WidenStream(reinterpret_cast<const uint8_t*>(stream), 20, 8, elements, reinterpret_cast<uint8_t*>(out));
  CHECK(out[0] == 1 && out[1] == 2 && out[4] == 10 && out[8] == 3 && out[9] == 4 && out[12] == 20 && out[16] == 5 && out[17] == 6 && out[20] == 0);
  return errors ? 1 : 0;
}
"""


@unittest.skipUnless(CXX, "pas de compilateur C++")
class TestVertexConvert(unittest.TestCase):
    def test_conversions(self):
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = os.path.join(tmp, "t.cpp"), os.path.join(tmp, "t")
            with open(src, "w") as f:
                f.write(SOURCE)
            build = subprocess.run([CXX, "-std=c++20", "-Wall", "-I", os.path.join(ROOT, "ngpu_core", "src"), src, "-o", exe],
                                   capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout)


if __name__ == "__main__":
    unittest.main()
