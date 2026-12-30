"""Filtres imposés par les tfetch d'un shader (ngpu_core/src/fetch_filters.h)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = shutil.which("clang++") or shutil.which("g++")

MAIN = r"""
#include <cassert>
#include <vector>
#include "fetch_filters.h"
using namespace ngpu_core;
static uint32_t Filters(uint32_t mag, uint32_t min, uint32_t mip, uint32_t aniso) { return mag << 12 | min << 14 | mip << 16 | aniso << 18; }
struct Fetch { uint32_t mag_filter, min_filter, mip_filter, aniso_filter; };
int main() {
  // une clause exec_end (opcode 2) de 6 instructions a l'adresse 1 ; bits pairs de la sequence : fetch
  const uint32_t instructions[6][3] = {
      {1 | 0u << 20, Filters(1, 1, 3, 7), 0},   // tf0 : lineaire impose
      {1 | 2u << 20, Filters(3, 3, 3, 7), 0},   // tf2 : tout de la constante
      {0x00000000, Filters(0, 0, 0, 0), 0},     // vfetch : ignore
      {1 | 3u << 20, Filters(0, 0, 3, 7), 0},   // tf3 : point...
      {1 | 3u << 20, Filters(1, 0, 3, 7), 0},   // ... puis mag lineaire : mag contradictoire
      {1 | 5u << 20, Filters(0, 0, 0, 0), 0},   // ALU (bit de sequence a 0) : ignore
  };
  const uint32_t sequence = 0x155;
  const uint32_t low = 1 | 6u << 12 | sequence << 16, high = 2u << 12;
  std::vector<uint32_t> words = {low, high, 0};
  for (const auto& instruction : instructions) words.insert(words.end(), instruction, instruction + 3);
  std::vector<uint8_t> microcode;
  for (uint32_t w : words) for (int b = 24; b >= 0; b -= 8) microcode.push_back(uint8_t(w >> b));

  const FetchFilters f = ReadFetchFilters(microcode.data(), microcode.size());
  assert(f.slot[0] == (1 | 1 << 2 | 3 << 4 | 7 << 6) && f.slot[2] == kKeepFilters && f.slot[5] == kKeepFilters && f.slot[31] == kKeepFilters);
  assert(f.conflict && f.slot[3] == (3 | 0 << 2 | 3 << 4 | 7 << 6));
  assert(!ReadFetchFilters(microcode.data(), 4 * 12).conflict);

  Fetch t{0, 1, 2, 4};
  assert(ApplyFetchFilters(f.slot[0], t) && t.mag_filter == 1 && t.min_filter == 1 && t.mip_filter == 2 && t.aniso_filter == 4);
  assert(!ApplyFetchFilters(f.slot[0], t) && !ApplyFetchFilters(kKeepFilters, t));
  assert(ApplyFetchFilters(uint16_t(0), t) && !t.mag_filter && !t.min_filter && !t.mip_filter && !t.aniso_filter);
}
"""


@unittest.skipUnless(CXX, "aucun compilateur C++")
class FetchFilters(unittest.TestCase):
    def test_header(self):
        with tempfile.TemporaryDirectory() as folder:
            source, binary = os.path.join(folder, "t.cpp"), os.path.join(folder, "t")
            with open(source, "w") as f:
                f.write(MAIN)
            subprocess.run([CXX, "-std=c++20", "-fsanitize=undefined", "-fno-sanitize-recover", "-I", os.path.join(ROOT, "ngpu_core", "src"),
                            source, "-o", binary], check=True)
            subprocess.run([binary], check=True)


if __name__ == "__main__":
    unittest.main()
