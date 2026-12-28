"""Formats de sommets sans équivalent hôte (ngpu_core/src/vertex_convert.h) : 10_11_11 et 11_11_10 en 2_10_10_10, entiers 32 bits en flottants,
normales de tout format en 10_11_11. Programme C++ compilé ici."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = next((c for c in (os.environ.get("CXX"), "clang++", "g++") if c and shutil.which(c)), None)

SOURCE = r"""
#include "vertex_convert.h"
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

  // 10_11_11 : x = 1023 (+1), y = -1023 (-1), z = 511 (+1) -> 511, -512, 511 sur 10 bits, w = 1.
  uint32_t v = To2101010(1023u | (0x401u << 11) | (511u << 22), xe::k_10_11_11, true);
  CHECK((v & 0x3FF) == 511 && ((v >> 10) & 0x3FF) == 0x200 && ((v >> 20) & 0x3FF) == 511 && v >> 30 == 1);
  // 11_11_10 non signé : x (10 bits) plein, y nul, z (11 bits) plein.
  v = To2101010(1023u | (2047u << 21), xe::k_11_11_10, false);
  CHECK((v & 0x3FF) == 1023 && ((v >> 10) & 0x3FF) == 0 && ((v >> 20) & 0x3FF) == 1023 && v >> 30 == 3);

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
