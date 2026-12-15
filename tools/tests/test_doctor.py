"""tools/doctor.py : un clone vide signale ses manques sans rien modifier."""
import os
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import doctor  # noqa: E402


class TestDoctor(unittest.TestCase):
    def test_clone_vide(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(["git", "init", "-q", d], check=True)
            res = {s: n for n, s, _, _ in doctor.verifie(d, disque_libre=500)}
            self.assertEqual(res["assets du Dashboard"], "MANQUE")
            self.assertEqual(res["runtime"], "à construire")
            self.assertEqual(res["code généré (dash, XAM, XUI)"], "à construire")
            self.assertEqual(res["disque"], "ok")
            self.assertEqual(os.listdir(d), [".git"])

    def test_assets_complets(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(["git", "init", "-q", d], check=True)
            a = os.path.join(d, doctor.DASH, "assets")
            os.makedirs(os.path.join(a, "flash"))
            os.makedirs(os.path.join(a, "sep"))
            for f in ["dash.xex"] + ["sep/" + s for s in doctor.SEP]:
                open(os.path.join(a, f), "w").close()
            res = {s: n for n, s, _, _ in doctor.verifie(d, disque_libre=5)}
            self.assertEqual(res["assets du Dashboard"], "ok")
            self.assertEqual(res["disque"], "avert")

    def test_remedes(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(["git", "init", "-q", d], check=True)
            for niv, sujet, detail, remede in doctor.verifie(d):
                if niv in ("MANQUE", "à construire"):
                    self.assertTrue(remede, sujet)


if __name__ == "__main__":
    unittest.main()
