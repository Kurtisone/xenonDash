"""Tampons d'image recyclés de la façade générique (games/_generic/native/frame_arena.h)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = shutil.which("clang++") or shutil.which("g++")
SOURCE = r"""
#include <cstdio>
#include <cstring>
#include <thread>
#include "frame_arena.h"
using namespace xd_front;
static int errors = 0;
#define CHECK(c, what) do { if (!(c)) { ++errors; std::printf("%s\n", what); } } while (0)

int main() {
  FrameBuffers<int> pool;
  std::vector<int> calls;
  Arena arena;
  pool.Take(calls, arena, 100, 1 << 20);
  CHECK(calls.empty() && arena.empty() && calls.capacity() >= 100 && arena.capacity() >= 1 << 20, "tampons neufs");

  arena.resize(4096);
  std::memset(arena.data(), 0xAB, 4096);
  calls.push_back(7);
  const uint8_t* memory = arena.data();
  pool.Give(std::move(calls), std::move(arena));
  CHECK(calls.empty() && !arena.capacity() && pool.spares() == 1, "tampons rendus");

  std::vector<int> calls2;
  Arena arena2;
  pool.Take(calls2, arena2, 1, 1);
  CHECK(arena2.data() == memory && arena2.empty() && calls2.empty() && arena2.capacity() >= 1 << 20, "meme memoire, vide");
  arena2.resize(4096);
  CHECK(arena2[0] == 0xAB && arena2[4095] == 0xAB, "resize(n) ne doit pas remettre a zero");
  arena2.resize(8192, 0);
  CHECK(arena2[4096] == 0 && arena2[8191] == 0 && arena2[4095] == 0xAB, "resize(n, 0) met a zero");
  const uint8_t tail[3] = {1, 2, 3};
  arena2.insert(arena2.end(), tail, tail + 3);
  CHECK(arena2.size() == 8195 && arena2[8194] == 3, "insert");

  // La plus grande d'abord ; au plus kSpares ; rien d'une arene demesuree ni d'un tampon jamais utilise.
  Arena small, large, huge;
  small.reserve(100), large.reserve(5000), huge.reserve(FrameBuffers<int>::kLargestArena + 1);
  const uint8_t* biggest = large.data();
  pool.Give({}, std::move(small));
  pool.Give({}, std::move(large));
  pool.Give({}, std::move(huge));
  pool.Give({}, Arena{});
  CHECK(pool.spares() == 2, "arene demesuree ou vide gardee");
  pool.Take(calls, arena, 0, 0);
  CHECK(arena.data() == biggest, "la plus grande d'abord");
  for (int i = 0; i < 20; ++i) {
    Arena a;
    a.reserve(64);
    pool.Give({}, std::move(a));
  }
  CHECK(pool.spares() == FrameBuffers<int>::kSpares, "reserve bornee");

  std::thread giver([&] { for (int i = 0; i < 20000; ++i) { Arena a; a.reserve(256); pool.Give({i}, std::move(a)); } });
  for (int i = 0; i < 20000; ++i) {
    std::vector<int> c;
    Arena a;
    pool.Take(c, a, 4, 256);
    if (!c.empty() || !a.empty() || a.capacity() < 256) { CHECK(false, "deux fils"); break; }
    a.resize(256);
    std::memset(a.data(), i, 256);
  }
  giver.join();
  return errors ? 1 : 0;
}
"""


@unittest.skipUnless(CXX, "aucun compilateur C++")
class FrameArena(unittest.TestCase):
    def test_frame_arena(self):
        with tempfile.TemporaryDirectory() as t:
            source, exe = os.path.join(t, "arena.cpp"), os.path.join(t, "arena")
            with open(source, "w", encoding="utf-8") as f:
                f.write(SOURCE)
            r = subprocess.run([CXX, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread",
                                "-I", os.path.join(ROOT, "games", "_generic", "native"), source, "-o", exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
