# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/processus.py : appartenance des processus de test, sur un /proc fabriqué ici."""
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import processus as pr  # noqa: E402

BASE = "/depots/xbox360"
A, B = (f"{BASE}/.claude/worktrees/{n}" for n in ("a", "b"))


class Appartenance(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.proc = t.name

    def cree(self, pid, exe="/usr/bin/Xvfb", args=(), cwd="/", env=()):
        d = os.path.join(self.proc, str(pid))
        os.makedirs(d)
        os.symlink(exe, os.path.join(d, "exe"))
        os.symlink(cwd, os.path.join(d, "cwd"))
        for nom, mots in (("cmdline", args), ("environ", env)):
            with open(os.path.join(d, nom), "wb") as f:
                f.write(b"".join(m.encode() + b"\0" for m in mots))

    def test_copie_de(self):
        self.cree(1, exe=f"{A}/dashboards/x/dash", args=("dash", f"--game_data_root={BASE}/work/banc/m.donnees"))
        self.cree(2, args=("Xvfb", "-fbdir", f"{B}/work/banc/essai/fb"))
        self.cree(3, exe=f"{BASE}/dashboards/x/dash")
        self.cree(4, exe="/tmp/.mount_XenonD/usr/bin/dash", args=("dash", "--game_data_root=/home/u/.local/share/xenondash"))
        self.cree(5, exe=f"{BASE}-autre/dash")                  # préfixe de même nom : pas ce dépôt
        self.cree(6, exe="/jeux/xdgame", env=(f"PWD={A}",))      # jeu construit hors du dépôt, lancé d'un worktree
        for pid, copie in ((1, A), (2, B), (3, BASE), (4, None), (5, None), (6, A), (99, None)):
            self.assertEqual(pr.copie_de(pid, self.proc, A), copie, pid)
        miens, autres = pr.partage([1, 2, 3, 4, 6], self.proc, A)
        self.assertEqual(miens, [1, 6])
        self.assertEqual(autres, [(2, "worktree b"), (3, "copie principale"), (4, "origine inconnue")])
        self.assertEqual(pr.partage([1, 3], self.proc, BASE)[0], [3])

    def test_en_usage(self):
        self.cree(1, args=("Xvfb", "-fbdir", "/tmp/xd-un/fb"))
        self.cree(2, env=("XDG_RUNTIME_DIR=/tmp/xd-deux",))
        self.assertEqual(pr.en_usage(["/tmp/xd-un", "/tmp/xd-deux", "/tmp/xd-u", "/tmp/xd-trois"], self.proc),
                         {"/tmp/xd-un", "/tmp/xd-deux"})


class Attente(unittest.TestCase):
    def attend(self, tours, secs=60):
        """`tours` : pour chaque passage, (à nous, aux autres)."""
        suite, dits, horloge = iter(tours), [], [0.0]
        with mock.patch.object(pr, "partage", lambda _: next(suite)), \
                mock.patch.object(pr.time, "time", lambda: horloge[0]), \
                mock.patch.object(pr.time, "sleep", lambda s: horloge.__setitem__(0, horloge[0] + s)):
            return pr.attend_libre(list, secs, dits.append), dits

    def test_place_libre(self):
        self.assertEqual(self.attend([([], [])]), (None, []))

    def test_autre_session_attendue(self):
        raison, dits = self.attend([([], [(7, "worktree b")])] * 3 + [([], [])])
        self.assertIsNone(raison)
        self.assertEqual(len(dits), 1)    # une ligne, pas une par passage
        self.assertIn("worktree b", dits[0])

    def test_attente_bornee(self):
        raison, _ = self.attend([([], [(7, "worktree b")])] * 99, secs=20)
        self.assertIn("ne pas l'arrêter", raison)

    def test_reste_d_ici_refuse_tout_de_suite(self):
        raison, dits = self.attend([([5], [(7, "worktree b")])])
        self.assertIn("pid 5", raison)
        self.assertEqual(dits, [])


if __name__ == "__main__":
    unittest.main()
