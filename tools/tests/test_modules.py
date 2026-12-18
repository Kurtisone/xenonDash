"""Chaque module du manifeste 13604 figure dans les listes qui le construisent : sans elles, la bibliothèque se construit
mais ne s'enregistre pas (« RuntimeModule_Register not found », chargement refusé en jeu)."""
import os
import re
import unittest

P = os.path.join(os.path.dirname(__file__), "..", "..", "dashboards", "2.0.13604.0")


def lire(*chemin):
    with open(os.path.join(P, *chemin), encoding="utf-8") as f:
        return f.read()


class Modules(unittest.TestCase):
    def test_modules_enregistres_et_regeneres(self):
        modules = re.findall(r'out_directory_path = "generated/dash/([^"]+)"', lire("dash_manifest.toml"))
        self.assertGreater(len(modules), 20)
        cmake = lire("CMakeLists.txt")
        boucle = re.search(r"foreach\(xui_mod ([^)]+)\)", cmake).group(1).split()
        regen = lire("..", "..", "tools", "regen_xam_modules.py")
        listes = re.search(r"^XUI = (\[.*\])$", regen, re.M).group(1)
        for m in modules:
            if m in ("hud", "dash"):
                continue
            with self.subTest(module=m):
                self.assertIn(m, boucle, "absent de la boucle d'enregistrement de CMakeLists.txt")
                self.assertIn(f'"{m}"', listes, "absent de la liste XUI de regen_xam_modules.py")
