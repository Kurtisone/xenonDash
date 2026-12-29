"""Suites de registres rangées dans l'état du GPU (ngpu_core/src/register_store.h) : même résultat que l'écriture mot à mot, et masque
des blocs écrits complet. Programme C++ compilé ici ; ignoré sans compilateur."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = next((c for c in (os.environ.get("CXX"), "clang++", "g++") if c and shutil.which(c)), None)

SOURCE = r"""
#include "register_store.h"
#include <cstdio>
#include <cstdlib>
#include <vector>
constexpr uint32_t kSize = 0x3400;
// Un registre : decalage dans l'etat, 0 = absent.
static uint32_t Offset(uint32_t reg) {
  using namespace xenos::device;
  if (reg >= 0x4000 && reg < 0x4400) return kVertexConstants + 4 * (reg - 0x4000);
  if (reg >= 0x4400 && reg < 0x4800) return kPixelConstants + 4 * (reg - 0x4400);
  if (reg >= 0x4800 && reg < 0x48C0) return kFetchConstants + 4 * (reg - 0x4800);
  if (reg >= 0x4900 && reg < 0x4908) return kVertexBoolConstants + 4 * (reg - 0x4900);
  if (reg >= 0x4908 && reg < 0x4928) return kVertexLoopConstants + 4 * (reg - 0x4908);
  return xenos::RegisterOffset(reg);
}
int main() {
  std::srand(1);
  std::vector<uint8_t> state(kSize, 0), expected(kSize, 0), words(4 * 0x900);
  const uint32_t starts[] = {0x1FF0, 0x2100, 0x2180, 0x2200, 0x2280, 0x2300, 0x2380, 0x3FF0, 0x4000, 0x43F0, 0x47F0, 0x48B0, 0x4900, 0x4920, 0x7FF0};
  uint64_t stored = 0;
  for (int i = 0; i < 20000; ++i) {
    const uint32_t reg = starts[std::rand() % 15] + std::rand() % 40, count = std::rand() % 8 ? 1 + std::rand() % 24 : 1 + std::rand() % 0x8FF;
    for (uint32_t k = 0; k < 4 * count; ++k) words[k] = uint8_t(std::rand());
    const std::vector<uint8_t> before = expected;
    for (uint32_t k = 0; k < count; ++k)
      if (const uint32_t at = Offset(reg + k)) std::memcpy(&expected[at], &words[4 * k], 4), ++stored;
    const uint64_t blocks = xenos::StoreRegisters(state.data(), reg, words.data(), count);
    if (state != expected) return std::printf("etat different : %X + %u\n", reg, count), 1;
    for (uint32_t b = 0; b < 64; ++b) {
      const bool changed = b * 256 < kSize && std::memcmp(&before[b * 256], &expected[b * 256], 256);
      if (changed && !(blocks >> b & 1)) return std::printf("bloc %u oublie : %X + %u\n", b, reg, count), 1;
      if ((blocks >> b & 1) && b * 256 >= kSize) return std::printf("bloc %u hors de l'etat\n", b), 1;
    }
  }
  std::printf("%s\n", stored > 100000 ? "ok" : "trop peu de registres ranges");
}
"""


@unittest.skipUnless(CXX, "aucun compilateur C++")
class RegisterStore(unittest.TestCase):
    def test_same_as_word_by_word(self):
        with tempfile.TemporaryDirectory() as d:
            program = os.path.join(d, "t")
            with open(program + ".cpp", "w") as f:
                f.write(SOURCE)
            subprocess.run([CXX, "-std=c++20", "-O1", "-fsanitize=address,undefined", "-Wall", "-Werror", "-I", os.path.join(ROOT, "ngpu_core", "src"),
                            program + ".cpp", "-o", program], check=True)
            self.assertEqual(subprocess.run([program], capture_output=True, text=True).stdout.strip(), "ok")


if __name__ == "__main__":
    unittest.main()
