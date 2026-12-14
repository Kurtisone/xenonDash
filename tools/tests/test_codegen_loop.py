#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Boucle de codegen generique : fermeture des continuations et releve des appels sans fonction (PPC synthetique)."""
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import codegen_loop
import recipe_build

BASE = 0x82000000
BLR, NOP = 0x4E800020, 0x60000000


def b(src, dst):
    return (18 << 26) | ((dst - src) & 0x3FFFFFC)


def bc(src, dst):
    return (16 << 26) | (12 << 21) | ((dst - src) & 0xFFFC)


def image(words):
    return struct.pack(f">{len(words)}I", *words)


class Closure(unittest.TestCase):
    def test_branch_target(self):
        self.assertEqual(codegen_loop.branch_target(b(BASE + 8, BASE), BASE + 8), BASE)
        self.assertEqual(codegen_loop.branch_target(bc(BASE, BASE + 16), BASE), BASE + 16)
        self.assertIsNone(codegen_loop.branch_target(b(BASE, BASE + 8) | 1, BASE))     # bl : appel
        self.assertIsNone(codegen_loop.branch_target(BLR, BASE))

    def test_cascade_in_one_pass(self):
        # 0: bc -> 8 | 4: blr | 8: b -> 16 | 12: blr | 16: bc -> 0 (deja connue) ; bc -> 24 | 24: blr
        words = [bc(BASE, BASE + 8), BLR, b(BASE + 8, BASE + 16), BLR, bc(BASE + 16, BASE), bc(BASE + 20, BASE + 28), BLR, BLR]
        got = codegen_loop.close_continuations(image(words), BASE, {BASE + 8: BASE - 4}, {BASE}, BASE, BASE + 32)
        self.assertEqual(sorted(got), [BASE + 8, BASE + 16, BASE + 28])
        self.assertEqual(got[BASE + 8], (BASE + 12, BASE - 4))
        self.assertEqual(got[BASE + 16][0], BASE + 28)

    def test_outside_text_ignored(self):
        got = codegen_loop.close_continuations(image([BLR]), BASE, {BASE + 0x100: BASE}, set(), BASE, BASE + 4)
        self.assertEqual(got, {})


class RuntimeCalls(unittest.TestCase):
    def test_logs(self):
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "xdgame_001.log"), "wb") as f:
                f.write(b"x" * ((1 << 20) - 10) + b"Unregistered call to 0x82001000 (lr=0x82000004), guest backtrace:\n")
                f.write(b"Unregistered call to 0x00000000 (lr=0x82000004)\n")
            self.assertEqual(recipe_build.runtime_calls(d), {0x82001000, 0})

    def test_plausible_entry(self):
        data = image([NOP, BLR, NOP, NOP, 0, NOP])
        ok = [a for a in range(0, 24, 4) if recipe_build.plausible_entry(data, BASE, BASE, BASE + 24, BASE + a)]
        self.assertEqual(ok, [0, 8, 20])
        self.assertFalse(recipe_build.plausible_entry(data, BASE, BASE, BASE + 24, 0))


if __name__ == "__main__":
    unittest.main()
