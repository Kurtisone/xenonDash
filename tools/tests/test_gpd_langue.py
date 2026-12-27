"""Textes des succès d'un GPD (common/src/dash_gpd_lang.h) : les trois chaînes changent, tête de l'entrée, synchronisation et images
restent, une chaîne vide reste vide, un second passage ne change rien, un fichier mal formé n'est pas touché. Programme C++ compilé
ici (en-têtes seuls) ; ignoré sans compilateur."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = next((c for c in (os.environ.get("CXX"), "clang++", "g++") if c and shutil.which(c)), None)

SOURCE = r"""
#include "dash_gpd.h"
#include "dash_gpd_lang.h"
#include <cstdio>
#include <fstream>
using namespace dash::gpd;
using Bytes = std::vector<uint8_t>;

static int errors = 0;
#define CHECK(cond) do { if (!(cond)) { ++errors; std::printf("ligne %d : %s\n", __LINE__, #cond); } } while (0)

static void Be(Bytes& b, uint64_t v, int n) { for (int i = n - 1; i >= 0; i--) b.push_back(uint8_t(v >> (8 * i))); }
static void Wide(Bytes& b, const std::u16string& s) { for (char16_t c : s) Be(b, c, 2); Be(b, 0, 2); }

static Bytes Entry(uint32_t id, const std::u16string& a, const std::u16string& b, const std::u16string& c) {
  Bytes e;
  Be(e, 0x1C, 4); Be(e, id, 4); Be(e, 100 + id, 4); Be(e, 15, 4); Be(e, 0x00120008, 4); Be(e, 0x01DA000012345678ull, 8);
  Wide(e, a); Wide(e, b); Wide(e, c);
  return e;
}

struct E { uint16_t ns; uint64_t id; Bytes data; };

static Bytes Gpd(const std::vector<E>& entries) {
  Bytes f = {'X', 'D', 'B', 'F'};
  const uint32_t cap = 16, free_cap = 4;
  Be(f, 0x10000, 4); Be(f, cap, 4); Be(f, entries.size(), 4); Be(f, free_cap, 4); Be(f, 1, 4);
  uint32_t off = 0;
  for (const auto& e : entries) { Be(f, e.ns, 2); Be(f, e.id, 8); Be(f, off, 4); Be(f, e.data.size(), 4); off += uint32_t(e.data.size()); }
  f.resize(0x18 + cap * 0x12, 0);
  Be(f, off, 4); Be(f, 0xFFFFFFFFu - off, 4);
  f.resize(0x18 + cap * 0x12 + free_cap * 8, 0);
  for (const auto& e : entries) f.insert(f.end(), e.data.begin(), e.data.end());
  return f;
}

int main(int, char** argv) {
  const Bytes sync(24, 0x5A), image = {1, 2, 3, 4, 5};
  Bytes file = Gpd({{1, 1, Entry(1, u"Name", u"Done", u"To do")}, {1, 2, Entry(2, u"Secret", u"Found", u"")},
                    {1, 3, Entry(3, u"Other", u"x", u"y")}, {1, 0x100000000ull, sync}, {2, 0x8000, image}});
  const std::map<uint32_t, AchievementText> fr = {{1, {u"Un nom nettement plus long", u"Fait", u"À faire"}},
                                                  {2, {u"Secret !", u"Trouvé", u"Cherchez"}}};
  const Bytes before = file;
  CHECK(Localize(file, fr));
  { std::ofstream(argv[1], std::ios::binary).write(reinterpret_cast<const char*>(file.data()), file.size()); }
  File g;
  CHECK(g.Load(argv[1]));
  const auto a = g.Achievements();
  CHECK(a.size() == 3);
  if (a.size() == 3) {
    CHECK(a[0].name == u"Un nom nettement plus long" && a[0].unlocked_desc == u"Fait" && a[0].locked_desc == u"À faire");
    CHECK(a[0].id == 1 && a[0].image_id == 101 && a[0].gamerscore == 15 && a[0].flags == 0x00120008);
    CHECK(a[0].unlock_time == 0x01DA000012345678ull);
    CHECK(a[1].name == u"Secret !" && a[1].unlocked_desc == u"Trouvé" && a[1].locked_desc.empty());
    CHECK(a[2].name == u"Other" && a[2].unlocked_desc == u"x" && a[2].locked_desc == u"y");
  }
  CHECK(g.Get(1, 0x100000000ull) == sync);
  CHECK(g.Get(2, 0x8000) == image);
  // Zone libre : une seule, juste après les données.
  const size_t start = 0x18 + 16 * 0x12 + 4 * 8, at = 0x18 + 16 * 0x12;
  const uint32_t end = uint32_t(file[at]) << 24 | file[at + 1] << 16 | file[at + 2] << 8 | file[at + 3];
  CHECK(start + end == file.size());

  const Bytes once = file;
  CHECK(!Localize(file, fr) && file == once);
  Bytes truncated(before.begin(), before.end() - 3);
  const Bytes kept = truncated;
  CHECK(!Localize(truncated, fr) && truncated == kept);
  Bytes junk = {'X', 'D', 'B', 'F', 0, 1};
  CHECK(!Localize(junk, fr));
  return errors ? 1 : 0;
}
"""


@unittest.skipUnless(CXX, "aucun compilateur C++")
class GpdLangue(unittest.TestCase):
    def test_textes_reecrits(self):
        with tempfile.TemporaryDirectory() as d:
            src, exe = os.path.join(d, "t.cpp"), os.path.join(d, "t")
            with open(src, "w", encoding="utf-8") as f:
                f.write(SOURCE)
            subprocess.run([CXX, "-std=c++20", "-I", os.path.join(ROOT, "common", "src"), src, "-o", exe], check=True)
            r = subprocess.run([exe, os.path.join(d, "t.gpd")], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout)


if __name__ == "__main__":
    unittest.main()
