"""tools/doctor.py : un clone vide signale ses manques sans rien modifier."""
import os
import re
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
            requis = doctor.xex_requis()
            for f in requis:
                open(os.path.join(a, f), "w").close()
            res = {s: n for n, s, _, _ in doctor.verifie(d, disque_libre=5)}
            self.assertEqual(res["assets du Dashboard"], "ok")
            self.assertEqual(res["disque"], "avert")
            for f in requis:    # chacun compte : un seul absent arrête le codegen
                os.remove(os.path.join(a, f))
                niv, detail = next((n, t) for n, s, t, _ in doctor.verifie(d, disque_libre=5) if s == "assets du Dashboard")
                self.assertEqual(niv, "MANQUE", f)
                self.assertIn(f, detail)
                open(os.path.join(a, f), "w").close()

    def test_liste_du_manifeste(self):
        with open(doctor.MANIFESTE, encoding="utf-8") as h:
            cites = re.findall(r'^file_path = "assets/([^"]+)"', h.read(), re.M)
        self.assertEqual(sorted(doctor.xex_requis()), sorted(cites))
        self.assertIn("dash.xex", cites)
        self.assertTrue(any(f.startswith("sep/") for f in cites) and any(f.startswith("flash/") for f in cites))

    def test_remedes(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(["git", "init", "-q", d], check=True)
            for niv, sujet, detail, remede in doctor.verifie(d):
                if niv in ("MANQUE", "à construire"):
                    self.assertTrue(remede, sujet)


if __name__ == "__main__":
    unittest.main()
