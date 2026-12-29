"""État du GPU enregistré par blocs par la façade générique (games/_generic/native/state_blocks.h)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = shutil.which("clang++") or shutil.which("g++")
SOURCE = r"""
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>
#include "state_blocks.h"
using namespace xd_front;
static int errors = 0;
#define CHECK(c, what) do { if (!(c)) { ++errors; std::printf("%s\n", what); } } while (0)
constexpr uint32_t kSize = 0x3400;
using State = std::vector<uint8_t>;

int main() {
  auto rec = std::make_unique<StateRecorder<kSize>>();
  Arena arena;
  State device(kSize, 0), other(kSize, 0);
  const StatePatch none[1] = {};

  // Modifications au hasard : chaque table enregistree doit redonner l'etat de son moment, dans n'importe quel ordre.
  std::srand(1);
  std::vector<std::pair<size_t, State>> calls;
  for (int i = 0; i < 300; ++i) {
    for (int k = std::rand() % 4; k > 0; --k) {
      const uint32_t at = std::rand() % kSize, n = 1 + std::rand() % 700;
      for (uint32_t j = at; j < kSize && j < at + n; ++j) device[j] = uint8_t(std::rand());
    }
    rec->Write(0, device.data(), kSize, none);
    calls.push_back({rec->Commit(arena, 1), device});
    CHECK(!std::memcmp(rec->last(), device.data(), kSize), "dernier etat");
  }
  auto assembler = std::make_unique<StateAssembler<kSize>>();
  for (const auto& [table, state] : calls) CHECK(!std::memcmp(assembler->Load(arena, table), state.data(), kSize), "dans l'ordre");
  for (int i = 0; i < 300; ++i) {
    const auto& [table, state] = calls[std::rand() % calls.size()];
    CHECK(!std::memcmp(assembler->Load(arena, table), state.data(), kSize), "dans le desordre");
  }

  // Rien de change : meme table, rien d'ajoute. Un octet change : un bloc et une table.
  rec->Write(0, device.data(), kSize);
  size_t size = arena.size();
  const size_t same = rec->Commit(arena, 1);
  CHECK(same == calls.back().first && arena.size() == size, "etat inchange");
  device[0x1234] ^= 1;
  rec->Write(0, device.data(), kSize);
  rec->Commit(arena, 1);
  CHECK(arena.size() == size + kStateBlock + 4 * StateRecorder<kSize>::kBlocks, "un seul bloc recopie");

  // Autre enregistrement (arene neuve) : tout est recopie.
  Arena next;
  rec->Write(0, device.data(), kSize);
  const size_t table = rec->Commit(next, 2);
  auto fresh = std::make_unique<StateAssembler<kSize>>();
  CHECK(next.size() == kSize + 4 * StateRecorder<kSize>::kBlocks && !std::memcmp(fresh->Load(next, table), device.data(), kSize), "image suivante");

  // Plages venant d'ailleurs, a cheval sur des blocs et sur les bords des segments ecrits.
  for (uint32_t i = 0; i < kSize; ++i) other[i] = uint8_t(~device[i]);
  const StatePatch patches[2] = {{0x7F0, 0x910, other.data() + 0x7F0}, {0x1780, 0x17A0, other.data() + 0x1780}};
  State expected = device;
  std::memcpy(expected.data() + 0x7F0, other.data() + 0x7F0, 0x120);
  std::memcpy(expected.data() + 0x1780, other.data() + 0x1780, 0x20);
  for (uint32_t at = 0; at < kSize; at += 0x880) rec->Write(at, device.data() + at, std::min(0x880u, kSize - at), patches);
  const size_t patched = rec->Commit(next, 2);
  CHECK(!std::memcmp(fresh->Load(next, patched), expected.data(), kSize), "plages remplacees");
  return errors ? 1 : 0;
}
"""


@unittest.skipUnless(CXX, "aucun compilateur C++")
class StateBlocks(unittest.TestCase):
    def test_state_blocks(self):
        with tempfile.TemporaryDirectory() as t:
            source, exe = os.path.join(t, "state.cpp"), os.path.join(t, "state")
            with open(source, "w", encoding="utf-8") as f:
                f.write(SOURCE)
            r = subprocess.run([CXX, "-std=c++20", "-O1", "-g", "-fsanitize=address,undefined", "-Wall", "-Wextra", "-Werror",
                                "-I", os.path.join(ROOT, "games", "_generic", "native"), source, "-o", exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
