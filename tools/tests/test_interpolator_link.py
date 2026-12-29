"""Lien des interpolants (ngpu_core/src/interpolator_link.h) : par registre, sauf un couple dont les sémantiques disent autre chose."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = shutil.which("clang++") or shutil.which("g++")

MAIN = r"""
#include <cassert>
#include <cstring>
#include "interpolator_link.h"
using namespace ngpu_core;
static std::vector<uint8_t> Container(bool vertex, std::vector<uint32_t> table) {
  std::vector<uint32_t> w = {0x102A1100u | vertex, 0, 0, 0, 0, 0, 0x24, 0, 0, 0, 0, 0, 0, 0, uint32_t(table.size()) << 5};
  if (vertex) w.insert(w.end(), {1, 1, 0, 0xAAAA, 0xBBBB});   // un mot (field18), un element de sommet
  else w.insert(w.end(), {0, 1});
  w.insert(w.end(), table.begin(), table.end());
  w[1] = uint32_t(w.size() * 4);
  std::vector<uint8_t> out;
  for (uint32_t v : w) for (int b = 24; b >= 0; b -= 8) out.push_back(uint8_t(v >> b));
  return out;
}
int main() {
  const auto vs = ReadInterpolators(Container(true, {0xF050, 0x1F15B, 0x2F2A1}).data());   // o0 TEXCOORD0, o1 TEXCOORD11, o2 COLOR1
  assert(vs.size() == 3 && vs[1].reg == 1 && vs[1].semantic == 0x5B && vs[2].semantic == 0xA1);
  const auto same = ReadInterpolators(Container(false, {0x050, 0x15B}).data());
  assert(same.size() == 2 && !LinkInterpolators(vs, same));
  const auto other = ReadInterpolators(Container(false, {0x051}).data());   // semantique non exportee : le registre
  assert(!LinkInterpolators(vs, other));
  std::vector<uint32_t> identity;
  for (uint32_t k = 0; k < 16; ++k) identity.push_back(k << 8 | 0x50 | k);
  const auto synthetic = ReadInterpolators(Container(false, identity).data());
  assert(synthetic.empty() && !LinkInterpolators(vs, synthetic) && ReadInterpolators(nullptr).empty());
  const auto moved = ReadInterpolators(Container(false, {0x050, 0x1A1, 0x253}).data());   // r1 COLOR1 (o2), r2 TEXCOORD3 (absent)
  const auto link = LinkInterpolators(vs, moved);
  assert(link && (*link)[0] == 0 && (*link)[1] == 2 && (*link)[2] == 1 && (*link)[3] == 3);
  uint32_t used = 0;
  for (uint8_t l : *link) used |= 1u << l;
  assert(used == 0xFFFF);
  // OpDecorate %7 Location 1 ; %8 Location 1 (sortie) ; variables Input et Output
  std::vector<uint32_t> w = {0x07230203, 0x10000, 0, 9, 0, 4u << 16 | 71, 7, 30, 1, 4u << 16 | 71, 8, 30, 1, 4u << 16 | 59, 5, 7, 1, 4u << 16 | 59, 6, 8, 3};
  std::vector<uint8_t> spirv(w.size() * 4);
  std::memcpy(spirv.data(), w.data(), spirv.size());
  LinkInputLocations(spirv, *link);
  std::memcpy(w.data(), spirv.data(), spirv.size());
  assert(w[8] == 2 && w[12] == 1);
  // plat : bit de param_shade a 0 ; decoration ajoutee avant la premiere, sur l'entree seulement ; une autre entree reste lissee
  assert(FlatInterpolators(0xFFFF0003, 0, moved) == 4 && FlatInterpolators(0xFFFFFFFF, 0, moved) == 0);
  assert(FlatInterpolators(1, 2u << 20, {}) == 6);
  std::array<uint8_t, 16> as_is;
  for (uint8_t k = 0; k < 16; ++k) as_is[k] = k;
  auto smooth = spirv, flat = spirv;
  LinkInputLocations(smooth, as_is, 2);   // l'entree est en 2 apres le lien : rien a decorer
  assert(smooth == spirv);
  LinkInputLocations(flat, as_is, 4);
  std::vector<uint32_t> f(w.size() + 3);
  assert(flat.size() == f.size() * 4);
  std::memcpy(f.data(), flat.data(), flat.size());
  assert(f[5] == (3u << 16 | 71) && f[6] == 7 && f[7] == 14 && std::equal(w.begin() + 5, w.end(), f.begin() + 8));
}
"""


@unittest.skipUnless(CXX, "compilateur C++ absent")
class InterpolatorLink(unittest.TestCase):
    def test_interpolator_link(self):
        with tempfile.TemporaryDirectory() as t:
            source, exe = os.path.join(t, "link.cpp"), os.path.join(t, "link")
            with open(source, "w", encoding="utf-8") as f:
                f.write(MAIN)
            r = subprocess.run([CXX, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(ROOT, "ngpu_core", "src"),
                                source, "-o", exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == "__main__":
    unittest.main()
