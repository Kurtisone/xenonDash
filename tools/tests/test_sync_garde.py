# SPDX-License-Identifier: GPL-3.0-or-later
"""`tools/xd sync` : ce qui n'est pas livré, ou sert encore à une autre session, reste en place."""
import os
import shutil
import sys
import unittest

sys.path[:0] = [os.path.dirname(os.path.abspath(__file__)), os.path.dirname(os.path.dirname(os.path.abspath(__file__)))]
import depot_jetable  # noqa: E402


class Garde(depot_jetable.Depot):
    def test_simulation_ne_touche_a_rien(self):
        w = self.worktree("a", "a.txt")
        avant = self.branches()
        s = self.sync(w, "--dry-run")
        self.assertIn("[simulation] supprimé : worktree .claude/worktrees/a, branche wt-a", s)
        self.assertTrue(os.path.isdir(w))
        self.assertEqual(self.branches(), avant)

    def test_garde(self):
        w = self.worktree("a", "a.txt")
        self.assertIn("courant (--garde)", self.sync(w, "--garde"))
        self.assertEqual(self.branches(), ["main", "origin/main", "wt-a"])
        self.assertEqual(self.git("rev-parse", "main"), self.git("rev-parse", "wt-a"))

    def test_ce_qui_n_est_pas_livre_reste(self):
        non_livre, sale, trie = self.worktree("nonlivre", "n.txt"), self.worktree("sale", "s.txt"), self.worktree("trie", "t.txt")
        self.git("push", "-q", "origin", "wt-nonlivre", cwd=non_livre)
        for w in (sale, trie):
            self.git("rebase", "-q", "origin/main", cwd=w)
            self.git("push", "-q", "origin", "HEAD:main", cwd=w)
            self.git("fetch", "-q")
        self.ecrit(sale, "nouveau.txt")
        self.ecrit(trie, "work/notes/a.md")
        self.worktree("neuf")
        s = self.sync(self.base)
        for attendu in ("nonlivre : 1 commit(s) non livrés", "sale : travail non commité", "trie : données à trier (work/notes)", "neuf : neuf"):
            self.assertIn(attendu, s)
        self.assertEqual(self.branches(), ["main", "origin/main", "origin/wt-nonlivre", "wt-neuf", "wt-nonlivre", "wt-sale", "wt-trie"])

    def test_worktree_d_une_autre_session(self):
        """Une session Claude a le worktree pour dossier courant : le lui retirer lui coupe le terminal."""
        w = self.worktree("autre", "a.txt")
        self.git("push", "-q", "origin", "HEAD:main", cwd=w)
        p = self.occupe(w)
        self.assertIn(f"en service (sleep {p.pid})", self.sync(self.base))
        self.assertTrue(os.path.isdir(w))
        p.kill()
        p.wait()
        self.assertIn("aucune trace", self.sync(self.base))
        self.assertFalse(os.path.isdir(w))

    def test_processus_du_worktree_courant(self):
        """Un Dashboard d'essai oublié est arrêté ; un autre travail en arrière-plan (construction, banc) garde le worktree."""
        w = self.worktree("a", "a.txt")
        dash = self.ecrit(w, "out/dash", "")
        shutil.copy2(shutil.which("sleep"), dash)
        essai, travail = self.occupe(self.t, dash, "60"), self.occupe(w)
        self.assertIn("en service", self.sync(w))
        self.assertIsNone(essai.poll())
        travail.kill()
        travail.wait()
        self.assertIn(f"arrêt de dash (pid {essai.pid})", self.sync(w))
        self.assertIsNotNone(essai.wait(5))
        self.assertFalse(os.path.isdir(w))


if __name__ == "__main__":
    unittest.main()
