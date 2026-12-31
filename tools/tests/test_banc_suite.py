# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/banc_suite.py sans Dashboard : parcours, états de console et version des shaders (dossiers fabriqués ici)."""
import hashlib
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
        p = mock.patch.object(bs.banc, "ROOT", self.depot())
        p.start()
        self.addCleanup(p.stop)
        for f in ("dash.xex", "xconfig.toml", "profiles/A/compte", "Content/A/jeu"):
            ecrit(os.path.join(self.t, "refs/donnees", f))
        self.shaders(os.path.join(self.t, "refs/donnees"), self.v)

    def depot(self):
        """Copie de travail factice : la version des shaders du vrai code, un shader_common.h et un dossier out/ à elle."""
        chemin = "tools/appimage/xenondash_import.py"
        with open(os.path.join(bs.banc.ROOT, chemin), encoding="utf-8") as f:
            self.v = re.search(r'^SHADER_VERSION = "(\w+)"', f.read(), re.M).group(1)
        ecrit(os.path.join(self.t, "depot", chemin), f'SHADER_VERSION = "{self.v}"\n')
        ecrit(os.path.join(self.t, "depot", "ngpu_core/translator/XenosRecomp/shader_common.h"), "// contrat\n")
        self.contrat = hashlib.sha256(b"// contrat\n").hexdigest()
        return os.path.join(self.t, "depot")

    def shaders(self, data, version, contrat=None):
        for part in ("dash", "hud"):   # XEX|XenosRecomp|version|shader_common.h|autres XEX
            ecrit(os.path.join(data, "shaders", f"{part}.stamp"), f"aa|bb|v{version}|{contrat or self.contrat}|dd\n")

    def version(self, data):
        with open(os.path.join(data, "shaders/dash.stamp")) as f:
            return f.read().split("|")[2]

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
        self.assertEqual(bs.shaders_perimes(d), [])
        self.shaders(d, self.v, "autre")
        self.assertEqual(bs.shaders_perimes(d), [f"{p} : version {self.v} avec un autre shader_common.h, code {self.v}" for p in ("dash", "hud")])
        self.shaders(d, self.v)
        ecrit(os.path.join(d, "shaders/hud.stamp"), "aa|bb|v0\n")
        self.assertEqual(bs.shaders_perimes(d), [f"hud : version 0, code {self.v}"])

    def test_instantane_perime_retraduit_a_part(self):
        """L'exécution reçoit les shaders du code ; l'instantané, commun aux autres sessions, garde les siens."""
        snap, d = os.path.join(self.t, "refs/donnees"), os.path.join(self.t, "run")
        self.shaders(snap, "0")
        avant = []

        def traduit(data, option, journal):
            avant.append((option, self.version(data)))
            self.shaders(data, self.v)
            return True
        with mock.patch.object(bs, "traduit", traduit):
            bs.prepare_donnees("neuve", d)
            bs.prepare_donnees("base", d)
        self.assertEqual((self.version(d), self.version(snap)), (f"v{self.v}", "v0"))
        self.assertEqual(avant, [("--native-shaders", "v0"), ("--native-shaders", f"v{self.v}")])  # 2e fois : repris de out/

    def test_traduction_impossible(self):
        """Sans traducteur, l'exécution garde les anciens shaders : le verdict du banc le dit (shaders_perimes)."""
        d = os.path.join(self.t, "run")
        self.shaders(os.path.join(self.t, "refs/donnees"), "0")
        with mock.patch.object(bs, "outils_de_shaders", return_value=None), mock.patch("builtins.print"):
            bs.prepare_donnees("neuve", d)
        self.assertEqual(len(bs.shaders_perimes(d)), 2)
        self.assertFalse(os.path.exists(os.path.join(self.t, "depot/out/banc-shaders")))


if __name__ == "__main__":
    unittest.main()
