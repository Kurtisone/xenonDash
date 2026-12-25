"""Lecteur des compteurs d'exports (tools/exports.py, format de runtime/src/core/export_stats.cpp)."""
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import exports  # noqa: E402


def fichier(chemin, enregs):
    with open(chemin, "wb") as f:
        f.write(exports.ENTETE)
        for nom, genre, n in enregs:
            f.write(exports.ENREG.pack(nom.encode(), genre.encode(), n))
        f.write(b"\0" * exports.ENREG.size * 2)


class Compteurs(unittest.TestCase):
    def test_enregistrement(self):
        self.assertEqual(exports.ENREG.size, 104)

    def test_somme_et_groupes(self):
        with tempfile.TemporaryDirectory() as d:
            fichier(os.path.join(d, "exports-1.bin"), [("Foo", "s", 2), ("XamBar", "e", 3), ("RtlBaz", "e", 5)])
            fichier(os.path.join(d, "exports-2.bin"), [("Foo", "s", 1)])
            total = exports.somme([d])
        self.assertEqual(total[("Foo", "s")], 3)
        texte = exports.rapport(total, {"XamBar"})
        self.assertIn("stubs : 1 noms, 3 appels", texte)
        self.assertIn("XAM HLE : 1 noms, 3 appels", texte)
        self.assertNotIn("RtlBaz", texte)
        self.assertIn("RtlBaz", exports.rapport(total, {"XamBar"}, tous=True))

    def test_noms_xam_du_runtime(self):
        self.assertIn("XamFeatureEnabled", exports.exports_xam())


if __name__ == "__main__":
    unittest.main()
