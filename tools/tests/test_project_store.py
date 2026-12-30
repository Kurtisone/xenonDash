#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Rangement du `project/` d'un jeu construit (tools/project_store.py)."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import project_store  # noqa: E402


def write(path, data=b"x"):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


class ProjectStoreTest(unittest.TestCase):
    def setUp(self):
        self.cache = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.cache, True)

    def path(self, rel):
        return os.path.join(self.cache, rel)

    def project(self):
        write(self.path("project/generated/default/xdgame_init.cpp"), b"int a;\n" * 1000)
        write(self.path("project/out/build/CMakeFiles/a.o"))
        write(self.path("project/out/build/xdgame"))
        write(self.path("project/out/build/libruntime.so"))
        os.utime(self.path("project/out/build/CMakeFiles/a.o"), ns=(1_700_000_000_123_456_789,) * 2)
        os.utime(self.path("project/out/build/CMakeFiles"), ns=(1_700_000_000_987_654_321,) * 2)

    def test_round_trip_keeps_dates_and_drops_link_products(self):
        self.project()
        before, after = project_store.pack(self.cache, "xdgame")
        self.assertLess(after, before)
        self.assertEqual(os.listdir(self.cache), [project_store.ARCHIVE])
        self.assertTrue(project_store.unpack(self.cache))
        self.assertEqual(os.listdir(self.cache), ["project"])
        self.assertEqual(os.listdir(self.path("project/out/build")), ["CMakeFiles"])
        self.assertEqual(os.stat(self.path("project/out/build/CMakeFiles/a.o")).st_mtime_ns, 1_700_000_000_123_456_789)
        self.assertEqual(os.stat(self.path("project/out/build/CMakeFiles")).st_mtime_ns, 1_700_000_000_987_654_321)

    def test_nothing_to_do(self):
        self.assertIsNone(project_store.pack(self.cache, "xdgame"))
        self.assertFalse(project_store.unpack(self.cache))
        self.assertIsNone(project_store.generated(self.cache, self.path("g")))

    def test_folder_wins_over_an_older_archive(self):
        self.project()
        project_store.pack(self.cache, "xdgame")
        write(self.path("project/plus_recent"))
        self.assertFalse(project_store.unpack(self.cache))
        self.assertEqual(os.listdir(self.cache), ["project"])
        self.assertEqual(os.listdir(self.path("project")), ["plus_recent"])

    def test_broken_archive_is_dropped(self):
        write(self.path(project_store.ARCHIVE), b"pas une archive")
        self.assertFalse(project_store.unpack(self.cache))
        self.assertEqual(os.listdir(self.cache), [])

    def test_generated_code_read_without_touching_the_cache(self):
        self.project()
        project_store.pack(self.cache, "xdgame")
        dest = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, dest, True)
        d = project_store.generated(self.cache, dest)
        self.assertEqual(os.listdir(d), ["xdgame_init.cpp"])
        self.assertFalse(os.path.exists(os.path.join(dest, "project", "out")))
        self.assertEqual(os.listdir(self.cache), [project_store.ARCHIVE])
        self.assertEqual(project_store.generated(self.cache, dest), d)

    @unittest.skipUnless(all(map(shutil.which, ("cmake", "ninja", "clang"))), "cmake, ninja et clang requis")
    def test_ninja_only_relinks_after_unpack(self):
        src = self.path("project")
        write(os.path.join(src, "a.c"), b"int f(void); int main(void) { return f(); }\n")
        write(os.path.join(src, "b.c"), b'#include "b.h"\nint f(void) { return B; }\n')
        write(os.path.join(src, "b.h"), b"#define B 0\n")
        write(os.path.join(src, "CMakeLists.txt"), b"cmake_minimum_required(VERSION 3.20)\nproject(t C)\nadd_executable(xdgame a.c b.c)\n")
        build = os.path.join(src, "out", "build")

        def run(*cmd):
            return subprocess.run(cmd, check=True, capture_output=True, text=True).stdout

        run("cmake", "-S", src, "-B", build, "-G", "Ninja", "-DCMAKE_C_COMPILER=clang")
        run("cmake", "--build", build)
        project_store.pack(self.cache, "xdgame")
        project_store.unpack(self.cache)
        out = run("cmake", "--build", build)
        self.assertIn("Linking C executable", out)
        self.assertNotIn("Building C object", out)
        self.assertNotIn("Re-running CMake", out)


if __name__ == "__main__":
    unittest.main()
