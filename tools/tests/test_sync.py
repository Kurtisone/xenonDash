# SPDX-License-Identifier: GPL-3.0-or-later
"""`tools/xd sync` : rien ne reste de ce qui est livré, rien n'est livré si les tests échouent."""
import os
import sys
import unittest

sys.path[:0] = [os.path.dirname(os.path.abspath(__file__)), os.path.dirname(os.path.dirname(os.path.abspath(__file__)))]
import depot_jetable  # noqa: E402
import nettoyage  # noqa: E402


class Livraison(depot_jetable.Depot):
    def test_livraison_depuis_un_worktree(self):
        w = self.worktree("a", "a.txt")
        self.git("push", "-q", "-u", "origin", "wt-a", cwd=w)
        self.ecrit(w, "out/xd/vieux.log")
        self.ecrit(w, "work/banc/capture.png")
        s = self.sync(w)
        self.assertIn("aucune trace", s)
        self.assertIn(f"cd {self.base}", s)
        self.assertEqual(self.branches(), ["main", "origin/main"])
        self.assertTrue(os.path.exists(os.path.join(self.base, "a.txt")))       # main local avancé
        self.assertEqual(os.listdir(os.path.join(self.base, ".claude", "worktrees")), [])
        self.assertEqual(nettoyage.vieux_journaux(self.base, age=-1), [])       # ni journal de la synchronisation
        self.assertEqual(self.git("status", "--porcelain", "--ignored"), "")     # aucun fichier, même ignoré

    def test_branche_poussee_puis_rebasee(self):
        """Une branche distante d'avant le rebase n'est pas un ancêtre de main, mais main a les mêmes modifications."""
        w = self.worktree("a", "a.txt")
        self.git("push", "-q", "origin", "wt-a", cwd=w)
        b = self.worktree("b", "b.txt")
        self.assertIn("nonlivré", self.sync(b).replace("non livrés", "nonlivré"))
        self.git("rebase", "-q", "origin/main", cwd=w)
        self.assertIn("aucune trace", self.sync(w))
        self.assertEqual(self.branches(), ["main", "origin/main"])

    def test_depot_principal_sur_une_branche(self):
        self.git("switch", "-q", "-c", "essai")
        self.ecrit(self.base, "e.txt")
        self.git("add", "e.txt")
        self.git("commit", "-q", "-m", "e")
        self.assertIn("aucune trace", self.sync(self.base))
        self.assertEqual((self.git("branch", "--show-current"), self.branches()), ("main", ["main", "origin/main"]))

    def test_echec_des_tests(self):
        w = self.worktree("a", "a.txt")
        self.ecrit(w, "tools/tests/test_rien.py", "import unittest\n\n\nclass T(unittest.TestCase):\n    def test(self):\n        self.fail()\n")
        self.git("commit", "-qam", "casse", cwd=w)
        self.sync(w, code=1)
        self.assertEqual(self.branches(), ["main", "origin/main", "wt-a"])
        self.assertTrue(os.path.isdir(w))


if __name__ == "__main__":
    unittest.main()
