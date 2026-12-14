# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/codegen_reuse.py : le code généré n'est repris que s'il vient des mêmes entrées et du même générateur."""
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import codegen_reuse as cr  # noqa: E402


def ecrit(chemin, texte="x"):
    os.makedirs(os.path.dirname(chemin), exist_ok=True)
    with open(chemin, "w") as f:
        f.write(texte)


class Reprise(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.src, self.dst = os.path.join(t.name, "src"), os.path.join(t.name, "dst")
        for r in (self.src, self.dst):
            ecrit(os.path.join(r, cr.DASH, "dash_manifest.toml"), 'file_path = "assets/dash.xex"\n')
            ecrit(os.path.join(r, cr.DASH, "overrides/a.toml"), "a")
        gen = os.path.join(self.src, cr.DASH, "generated")
        ecrit(os.path.join(gen, "dash/codegen.d"), os.path.join(self.src, cr.DASH, "assets/dash.xex"))
        ecrit(os.path.join(gen, "inputs.sha256"), cr.inputs_digest(self.src))
        ecrit(os.path.join(gen, "codegen.runtime"), "g1")
        p = mock.patch.object(cr, "marque", lambda root: "g1")
        p.start()
        self.addCleanup(p.stop)

    def test_reprise_et_chemins(self):
        self.assertTrue(cr.reprend(self.src, self.dst, dire=lambda m: None))
        self.assertIsNone(cr.perime(self.dst))
        with open(os.path.join(self.dst, cr.DASH, "generated/dash/codegen.d")) as f:
            self.assertEqual(f.read(), os.path.join(self.dst, cr.DASH, "assets/dash.xex"))

    def test_refus(self):
        ecrit(os.path.join(self.dst, cr.DASH, "overrides/a.toml"), "modifié")
        self.assertFalse(cr.reprend(self.src, self.dst, dire=lambda m: None))
        self.assertEqual(cr.perime(self.dst), "absent")

    def test_generateur_change(self):
        with mock.patch.object(cr, "marque", lambda root: "g2"):
            self.assertIn("générateur", cr.perime(self.src))


if __name__ == "__main__":
    unittest.main()
