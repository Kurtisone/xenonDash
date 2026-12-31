"""Chaque module du manifeste 13604 reçoit son fichier d'imports et son registre : sans eux, la bibliothèque se construit
mais ne s'enregistre pas (« RuntimeModule_Register not found », chargement refusé en jeu)."""
import os
import re
import unittest

RACINE = os.path.join(os.path.dirname(__file__), "..", "..")
P = os.path.join(RACINE, "dashboards", "2.0.13604.0")


def lire(*chemin):
    with open(os.path.join(*chemin), encoding="utf-8") as f:
        return f.read()


class Modules(unittest.TestCase):
    def setUp(self):
        self.modules = [m for m in re.findall(r'out_directory_path = "generated/dash/([^"]+)"', lire(P, "dash_manifest.toml"))
                        if m != "dash"]

    def test_listes_tirees_du_manifeste(self):
        self.assertGreater(len(self.modules), 20)
        self.assertEqual(len(self.modules), len(set(self.modules)))
        self.assertIn("for m in MODULES]", lire(RACINE, "tools", "regen_xam_modules.py"))
        self.assertIn("generated/dash/*/dash_register.cpp", lire(P, "CMakeLists.txt"))

    def test_code_genere_complet(self):
        gen = os.path.join(P, "generated")
        if not os.path.isdir(os.path.join(gen, "imports")):
            self.skipTest("code non généré")
        for m in self.modules:
            if not os.path.isdir(os.path.join(gen, "dash", m)):
                continue  # XEX non fourni : module non généré, signalé par CMake
            with self.subTest(module=m):
                self.assertTrue(os.path.isfile(os.path.join(gen, "dash", m, "dash_register.cpp")))
                self.assertTrue(os.path.isfile(os.path.join(gen, "imports", f"{m}_xam_imports.cpp")))
