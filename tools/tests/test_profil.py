# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/profil.py : lecture des piles de perf et des fils, sans perf ni jeu."""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import profil  # noqa: E402

DRAW = "native_gpu::Renderer::Draw(native_gpu::DrawCall const&)"
RELEVES = f"""
\t    558ec51be3cd {DRAW}::$_9::operator()(native_gpu::Renderer::ConstantUpload&, unsigned char const*) const (/x/bin/xdgame)
\t    558ec51b7537 {DRAW} (/x/bin/xdgame)

\t    7f414aef28ed [unknown] (/usr/lib/libc.so.6)
\t    558ec51b8d44 {DRAW} (/x/bin/xdgame)

\t    7f414aef28ed [unknown] (/usr/lib/libc.so.6)
\t    558ec51b8d44 {DRAW} (/x/bin/xdgame)

\t    7ffd0 __vdso_clock_gettime ([vdso])
\t    7f414 [unknown] (/usr/lib/libvulkan_radeon.so)
"""


class Profil(unittest.TestCase):
    def test_symboles_courts(self):
        for long, attendu in ((DRAW, "native_gpu::Renderer::Draw"), ("(anonymous namespace)::Watcher::Dirty(unsigned int)", "Watcher::Dirty"),
                              ("void f<std::pair<int, int> >(int)", "f"), ("XXH3_64bits", "XXH3_64bits"),
                              (DRAW + "::$_9::operator()(int) const", "native_gpu::Renderer::Draw::$_9::()")):
            self.assertEqual(profil.court(long), attendu)

    def test_appelant_des_bibliotheques(self):
        self.assertEqual([profil.nomme(p) for p in profil.piles(RELEVES)],
                         ["native_gpu::Renderer::Draw::$_9::()"] + ["libc.so.6 ← native_gpu::Renderer::Draw"] * 2 + ["[vdso]:__vdso_clock_gettime"])

    def test_resume(self):
        ps = profil.piles(RELEVES)
        self.assertEqual(profil.resume(ps)[0], " 50.0 %  libc.so.6 ← native_gpu::Renderer::Draw")
        self.assertEqual(profil.resume(ps, "clock_gettime"), ["100.0 %  __vdso_clock_gettime ← libvulkan_radeon.so"])
        self.assertEqual(profil.resume([]), [])

    def test_fils_du_processus(self):
        f = profil.fils(os.getpid(), 0.05)
        self.assertIn(os.getpid(), [t for t, *_ in f])


if __name__ == "__main__":
    unittest.main()
