#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Boucle de codegen generique : fermeture des continuations et releve des appels sans fonction (PPC synthetique)."""
import os
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import codegen_loop
import func_discover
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


class EhStateMaps(unittest.TestCase):
    """Les ip d'une table « IP -> etat » (exceptions C++) ne sont pas des pointeurs de fonction."""

    def test_only_map_words_cleared(self):
        # .rdata en BASE + 16 : FuncInfo (7 mots), table de 2 entrees, puis un vrai pointeur vers la meme adresse
        ip = BASE + 8
        info = [0x19930522, 1, 0, 0, 0, 2, BASE + 16 + 28]
        rdata = info + [ip, 0, ip + 4, 0xFFFFFFFF, ip]
        data = image([NOP] * 4 + rdata)
        img = mock.Mock(base=BASE, data=data, sections={".rdata": (16, 4 * len(rdata))})
        out, n = codegen_loop.without_eh_state_maps(img)
        self.assertEqual(n, 2)
        self.assertEqual(out, image([NOP] * 4 + info + [0, 0, 0, 0xFFFFFFFF, ip]))

    def test_bad_table_ignored(self):
        data = image([0x19930522, 1, 0, 0, 0, 2, BASE + 0x1000])
        img = mock.Mock(base=BASE, data=data, sections={".rdata": (0, len(data))})
        self.assertEqual(codegen_loop.without_eh_state_maps(img), (data, 0))


class FalsePositive(unittest.TestCase):
    """Un candidat statique qui casse le codegen, que l'etape 2 repropose : la boucle converge sans lui et garde les candidats sains."""

    def run_loop(self, named):
        bad, good = BASE + 8, [BASE + 16, BASE + 24]
        with tempfile.TemporaryDirectory() as d:
            gen, over, init = f"{d}/gen", f"{d}/auto.toml", f"{d}/gen/init.cpp"
            os.makedirs(gen)
            runtime = f"{d}/runtime"        # faux codegen : echoue si le candidat fautif est declare, sinon ecrit les fonctions declarees
            with open(runtime, "w") as f:
                f.write(f"#!/bin/sh\nif grep -q '^0x{bad:08X} ' {over}; then echo 'erreur {'0x%08X' % bad if named else 'interne'}'; exit 1; fi\n"
                        f"sed -n 's/^0x\\([0-9A-F]*\\) = .*/{{ 0x\\1, sub_\\1 }},/p' {over} > {init}\n")
            os.chmod(runtime, 0o755)
            os.makedirs(f"{d}/tools")
            with open(f"{d}/tools/find_ptr_funcs.py", "w") as f:    # repropose tout ce que init.cpp ne contient pas
                f.write(f"import sys\ninit = open(sys.argv[3]).read()\nfor a in {[bad] + good}:\n"
                        "    if '0x%08X, ' % a not in init: print('0x%08X = {}  # ref 0x83000000' % a)\n")
            with open(f"{d}/tools/filter_inside.py", "w") as f:
                f.write("import sys\nprint(open(sys.argv[2]).read())\n")
            img = mock.Mock(path="x", base=BASE, data=image([BLR] * 64), sections={}, thunks={})
            with mock.patch.object(codegen_loop, "TOOLS", f"{d}/tools"), mock.patch.object(func_discover, "code_range", lambda i: (BASE, BASE + 256)), \
                    mock.patch.object(func_discover, "discover", lambda i: {a: ("data", 0x83000000) for a in [bad] + good}):
                stats = codegen_loop.run_loop(runtime, d, d, "m.toml", gen, "init.cpp", img, over, d, log=lambda m: None)
            with open(over) as f:
                declared = f.read()
        return stats, [a for a in good if f"0x{a:08X} = " in declared], f"0x{bad:08X} = " in declared

    def test_named(self):
        stats, kept, bad = self.run_loop(named=True)
        self.assertFalse(bad)
        self.assertEqual(kept, [BASE + 16, BASE + 24])
        self.assertEqual(stats["iterations"], 2)

    def test_unnamed(self):
        """Erreur sans adresse : le palier part, revient, casse encore ; la boucle converge quand meme."""
        stats, _, bad = self.run_loop(named=False)
        self.assertFalse(bad)
        self.assertEqual(stats["iterations"], 4)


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
