# SPDX-License-Identifier: GPL-3.0-or-later
"""Greffon GPU Xenos (oracle) : le nom cherché par le chargeur et les scripts est celui que CMake construit.

Le renommage du 2026-12-18 avait changé la cible sans changer ceux qui cherchent le fichier : `--gpu_plugin=xenos` ne démarrait plus.
"""
import os
import re
import unittest

RACINE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def lire(f):
    with open(os.path.join(RACINE, f), encoding="utf-8") as h:
        return h.read()


class TestGreffonXenos(unittest.TestCase):
    def test_nom_unique(self):
        cible = re.search(r"add_library\((\S+-xenos) SHARED", lire("runtime/src/graphics/CMakeLists.txt")).group(1)
        chargeur = re.search(r'fmt::format\("(lib[^"{}]+)\{\}\{\}\.so"', lire("runtime/src/system/gpu_plugin_loader.cpp")).group(1)
        self.assertEqual(chargeur + "xenos", "lib" + cible)
        for f in ("games/_generic/native/front.cpp", "tools/make_appimage.sh", "tools/port_dashboard.py"):
            noms = set(re.findall(r"lib\w+-xenos", lire(f)))
            self.assertEqual(noms, {"lib" + cible}, f)


if __name__ == "__main__":
    unittest.main()
