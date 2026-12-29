"""Listes d'index que Vulkan ne dessine pas comme le Xenos (ngpu_core/src/index_rewrite.h) : quads, boucles, éventails et bandes de quads coupés
par un index. Programme C++ compilé ici ; ignoré sans compilateur."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = next((c for c in (os.environ.get("CXX"), "clang++", "g++") if c and shutil.which(c)), None)
CUT = 0xFFFFFFFF

SOURCE = r"""
#include "index_rewrite.h"
#include <cstdio>
#include <cstdlib>
// primitive cut reset index...
int main(int argc, char** argv) {
  std::vector<uint32_t> guest;
  for (int i = 4; i < argc; ++i) guest.push_back(uint32_t(std::strtoul(argv[i], nullptr, 0)));
  for (uint32_t v : xenos::RewriteIndices(std::atoi(argv[1]), guest, std::atoi(argv[2]) != 0, uint32_t(std::strtoul(argv[3], nullptr, 0))))
    std::printf("%u ", v);
}
"""


@unittest.skipUnless(CXX, "aucun compilateur C++")
class IndexRewrite(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.program = os.path.join(cls.dir.name, "t")
        source = cls.program + ".cpp"
        with open(source, "w") as f:
            f.write(SOURCE)
        subprocess.run([CXX, "-std=c++20", "-Wall", "-Werror", "-I", os.path.join(ROOT, "ngpu_core", "src"), source, "-o", cls.program], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def rewrite(self, primitive, guest, reset=None):
        run = subprocess.run([self.program, str(primitive), str(int(reset is not None)), str(reset or 0), *map(str, guest)],
                             capture_output=True, text=True, check=True)
        return [int(v) for v in run.stdout.split()]

    def test_fan(self):
        self.assertEqual(self.rewrite(5, [0, 1, 2, 3, 9, 4, 5, 6], reset=9), [1, 2, 0, 2, 3, 0, 5, 6, 4])
        self.assertEqual(self.rewrite(15, [0, 1, 2, 3, 4]), [1, 2, 0, 2, 3, 0, 3, 4, 0])
        self.assertEqual(self.rewrite(5, [0, 1, 9, 9, 2, 3], reset=9), [])  # morceaux de moins de 3 sommets

    def test_quads(self):
        self.assertEqual(self.rewrite(13, [0, 1, 2, 3, 4, 5, 6]), [0, 1, 2, 0, 2, 3])
        self.assertEqual(self.rewrite(13, [0, 1, 9, 2], reset=9), [0, 1, 9, 0, 9, 2])  # une liste ne se coupe pas

    def test_quad_strip(self):
        self.assertEqual(self.rewrite(14, [0, 1, 2, 3, 4, 9, 5, 6, 7, 8], reset=9), [0, 1, 2, 3, CUT, 5, 6, 7, 8])

    def test_loop(self):
        self.assertEqual(self.rewrite(12, [0, 1, 2]), [0, 1, 2, 0])
        self.assertEqual(self.rewrite(12, [0, 1, 2, 9, 3, 9, 4, 5], reset=9), [0, 1, 2, 0, CUT, 3, CUT, 4, 5, 4])

    def test_strip(self):
        self.assertEqual(self.rewrite(6, [0, 1, 2, 9, 3, 4, 5], reset=9), [0, 1, 2, CUT, 3, 4, 5])
        self.assertEqual(self.rewrite(6, [0, 1, 9, 2]), [0, 1, 9, 2])  # sans coupure, l'index est un sommet comme un autre


if __name__ == "__main__":
    unittest.main()
