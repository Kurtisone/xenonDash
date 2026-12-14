# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/banc_suite.py sans Dashboard : parcours, états de console et version des shaders (dossiers fabriqués ici)."""
import os
import re
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import banc_suite as bs  # noqa: E402


def ecrit(chemin, texte="x"):
    os.makedirs(os.path.dirname(chemin), exist_ok=True)
    with open(chemin, "w") as f:
        f.write(texte)


class Parcours(unittest.TestCase):
    def test_mots(self):
        """Chaque mot est une touche, une pause, une capture ou une attente dont le motif compile."""
        for nom, p in bs.PARCOURS.items():
            for m in p.mots.split():
                if m.startswith("?"):
                    motif, sep, delai = m[1:].rpartition("@")
                    self.assertTrue(sep and float(delai) > 0, f"{nom} : {m}")
                    re.compile(motif)
                elif m.startswith("~"):
                    float(m[1:])
                else:
                    self.assertRegex(m, r"^(@\w+|[A-Za-z]+(\*\d+)?)$", nom)
            self.assertEqual(len(bs.points(nom)), len(set(bs.points(nom))), nom)

    def test_etats_produits_avant_usage(self):
        produits = {"base", "neuve"}
        for nom, p in bs.PARCOURS.items():
            self.assertIn(p.etat, produits, f"{nom} : « tout » le lance avant le parcours qui produit son état")
            produits.add(p.garde or "base")


class Etats(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.t = t.name
        p = mock.patch.dict(os.environ, {"XD_BANC_REFS": os.path.join(self.t, "refs")})
        p.start()
        self.addCleanup(p.stop)
        for f in ("dash.xex", "xconfig.toml", "profiles/A/compte", "Content/A/jeu", "shaders/dash.stamp"):
            ecrit(os.path.join(self.t, "refs/donnees", f))

    def presents(self, d):
        return {e for e in ("dash.xex", "xconfig.toml", "profiles", "Content", "shaders") if os.path.exists(os.path.join(d, e))}

    def test_neuve_garde_reprend(self):
        d = os.path.join(self.t, "run")
        bs.prepare_donnees("neuve", d)
        self.assertEqual(self.presents(d), {"dash.xex", "shaders"})
        ecrit(os.path.join(d, "xconfig.toml"), "fait")
        with mock.patch("builtins.print"):
            bs.garde_etat(d, "configuree")
        d2 = os.path.join(self.t, "run2")
        bs.prepare_donnees("configuree", d2)
        self.assertEqual(self.presents(d2), {"dash.xex", "shaders", "xconfig.toml"})
        with open(os.path.join(d2, "xconfig.toml")) as f:
            self.assertEqual(f.read(), "fait")

    def test_version_des_shaders(self):
        d = os.path.join(self.t, "refs/donnees")
        with open(os.path.join(bs.banc.ROOT, "tools/appimage/xenondash_import.py")) as f:
            v = re.search(r'^SHADER_VERSION = "(\w+)"', f.read(), re.M).group(1)
        ecrit(os.path.join(d, "shaders/dash.stamp"), f"aa|bb|v{v}|cc|dd\n")  # champs après la version : autres XEX
        ecrit(os.path.join(d, "shaders/hud.stamp"), "aa|bb|v0\n")
        self.assertEqual(bs.shaders_perimes(d), [f"hud : version 0, code {v}"])


if __name__ == "__main__":
    unittest.main()
