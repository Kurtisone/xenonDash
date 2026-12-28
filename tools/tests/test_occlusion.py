"""Requêtes d'occlusion (ngpu_core/src/occlusion.h) : compteurs relus comme D3DQuery::GetData (fin B, puis fin A, somme fin - début), réponse vue
entière ou pas du tout par un lecteur concurrent, échantillons de l'hôte ramenés à ceux de l'EDRAM. Programme C++ compilé ici."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = next((c for c in (os.environ.get("CXX"), "clang++", "g++") if c and shutil.which(c)), None)

SOURCE = r"""
#include "occlusion.h"
#include <cstdio>
#include <cstring>
#include <thread>
using namespace ngpu_core::occlusion;

static int errors = 0;
#define CHECK(cond) do { if (!(cond)) { ++errors; std::printf("ligne %d : %s\n", __LINE__, #cond); } } while (0)

static uint32_t Big(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
static uint32_t Load(uint8_t* p) { return std::atomic_ref<uint32_t>(*reinterpret_cast<uint32_t*>(p)).load(std::memory_order_acquire); }
static uint32_t Word(uint32_t raw, bool big) { uint8_t b[4]; std::memcpy(b, &raw, 4); return big ? Big(b) : uint32_t(b[3]) << 24 | uint32_t(b[2]) << 16 | uint32_t(b[1]) << 8 | b[0]; }

// D3DQuery::GetData (82C34240) : -1 tant que la réponse manque.
static int64_t GetData(uint8_t (*tiles)[64], int count) {
  uint32_t sum = 0, a = 0, b = 0;
  for (int i = 0; i < count; ++i) {
    b = Load(tiles[i] + 20);
    a = Load(tiles[i] + 16);
    sum += Word(a, false) + Word(b, false) - Word(Load(tiles[i] + 48), false) - Word(Load(tiles[i] + 52), false);
  }
  if (Word(a, true) == 0xFFFFFEEDu && Word(b, true) == 0xFFFFFEEDu) return -1;
  return sum;
}

int main() {
  alignas(8) static uint8_t tiles[3][64];
  std::memset(tiles, 0xCD, sizeof tiles);
  for (int i = 0; i < 3; ++i) Arm(tiles[i], i == 2);
  CHECK(GetData(tiles, 3) == -1);
  for (uint32_t n : {0u, 1u, 4096u, 0x10000u, 0x7FFFFFFFu}) {
    for (int i = 0; i < 3; ++i) Arm(tiles[i], i == 2);
    Answer(tiles[2], n);
    CHECK(GetData(tiles, 3) == int64_t(n));
  }
  Arm(tiles[0], true);
  Answer(tiles[0], 0xFFFFFFFFu);
  CHECK(GetData(tiles, 1) == 0x7FFFFFFF);

  // Le lecteur ne voit que « pas prête » ou la réponse exacte.
  for (uint32_t turn = 0; turn < 2000; ++turn) {
    Arm(tiles[0], true);
    std::thread writer([&] { Answer(tiles[0], turn); });
    int64_t seen;
    while ((seen = GetData(tiles, 1)) == -1) {}
    CHECK(seen == int64_t(turn));
    writer.join();
  }

  // Flux PM4 : debut remis a zero 32 octets plus loin, D3D marque la fin, l'evenement la prepare, la reponse arrive ; deux bandes.
  std::memset(tiles, 0xCD, sizeof tiles);
  for (int i = 0; i < 2; ++i) std::memset(tiles[i] + kRecordBytes, 0, kRecordBytes);
  CHECK(!Marked(tiles[1]));
  const uint8_t mark[4] = {0xFF, 0xFF, 0xFE, 0xED};
  std::memcpy(tiles[1] + kEndPassA, mark, 4);
  std::memcpy(tiles[1] + kEndPassB, mark, 4);
  CHECK(Marked(tiles[1]));
  CHECK(GetData(tiles, 2) == -1);
  ArmEnd(tiles[0]);
  Answer(tiles[0], 40);
  ArmEnd(tiles[1]);
  CHECK(GetData(tiles, 2) == -1);
  Answer(tiles[1], 2);
  CHECK(GetData(tiles, 2) == 42);
  CHECK(Big(tiles[1]) == 0 && Big(tiles[1] + 8) == 0 && Big(tiles[1] + 24) == 0);

  CHECK(GuestSamples(0, 1, 1, 0) == 0.0);
  CHECK(GuestSamples(100, 1, 1, 0) == 100.0);
  CHECK(GuestSamples(400, 2, 2, 0) == 100.0);        // échelle de rendu 2
  CHECK(GuestSamples(100, 1, 1, 2) == 400.0);        // 4x sans grille : 4 échantillons par pixel
  CHECK(GuestSamples(400, 2, 2, 2) == 400.0);        // 4x avec la grille : un pixel hôte par échantillon
  CHECK(GuestSamples(1, 4, 4, 0) == 1.0);            // visible reste visible
  return errors != 0;
}
"""


@unittest.skipUnless(CXX, "aucun compilateur C++")
class Occlusion(unittest.TestCase):
    def test_counters(self):
        with tempfile.TemporaryDirectory() as folder:
            source, binary = os.path.join(folder, "t.cpp"), os.path.join(folder, "t")
            with open(source, "w", encoding="utf-8") as f:
                f.write(SOURCE)
            subprocess.run([CXX, "-std=c++20", "-O1", "-pthread", "-I", os.path.join(ROOT, "ngpu_core", "src"), source, "-o", binary], check=True)
            result = subprocess.run([binary], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
