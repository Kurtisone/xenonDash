# SPDX-License-Identifier: GPL-3.0-or-later
"""Choix de ce que `tools/xd sync` et `clean` effacent hors de git : temporaires des outils, verrous Xvfb, processus de la session."""
import os
import subprocess
import sys
import tempfile
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import nettoyage  # noqa: E402


class Temporaires(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory(prefix="xd-nett-")
        self.addCleanup(t.cleanup)
        self.t = t.name

    def cree(self, nom, heures=5):
        p = os.path.join(self.t, nom)
        os.makedirs(p)
        os.utime(p, (time.time() - heures * 3600,) * 2)
        return p

    def test_choix(self):
        noms = ("d3dmatch-abc", "runtime_mmio_test", "xenondash-import-x", "xenondash-avatar-y", "xd-test-z")
        attendus = [self.cree(n) for n in noms]
        for n in ("tmpabcd", "pymp-x", "xenondash-content-1000", "appimage_extracted_autre", "claude-1000", "runtime_testament"):
            self.cree(n)
        self.cree("xd-recent", heures=0)
        self.assertEqual(sorted(nettoyage.temporaires({}, [self.t])), sorted(attendus))

    def test_fichier_recent_ou_ouvert(self):
        a, b = self.cree("xd-a"), self.cree("xd-b")
        open(os.path.join(a, "journal"), "w").close()       # le dossier est vieux, pas ce qu'il contient
        os.utime(a, (0, 0))
        with open(os.path.join(b, "f"), "w") as f:
            os.utime(f.name, (0, 0))
            os.utime(b, (0, 0))
            self.assertEqual(nettoyage.temporaires(nettoyage.processus(), [self.t]), [])
        self.assertEqual(nettoyage.temporaires(nettoyage.processus(), [self.t]), [b])

    def test_verrou_x(self):
        mort = subprocess.Popen(["true"])
        mort.wait()
        for n, pid in ((90, mort.pid), (91, os.getpid())):
            with open(os.path.join(self.t, f".X{n}-lock"), "w") as f:
                f.write(f"{pid:10}\n")
        self.assertEqual(nettoyage.temporaires({}, [self.t]), [os.path.join(self.t, ".X90-lock")])

    def test_lignee(self):
        P = nettoyage.Processus
        procs = {1: P(0, 1, 1, "systemd", {"/"}, ""), 5: P(1, 5, 5, "claude", {"/w"}, ""), 6: P(5, 6, 6, "bash", {"/w"}, ""),
                 7: P(6, 6, 6, "python3", {"/w"}, "tools/xd sync"), 8: P(6, 6, 6, "tail", {"/w"}, ""),
                 9: P(5, 9, 9, "cmake", {"/"}, "cmake\n--build\n/w/out"), 10: P(1, 10, 10, "claude", {"/w/a"}, ""), 11: P(1, 11, 11, "sh", {"/w2"}, "ls /w.bak")}
        self.assertEqual(nettoyage.lignee(procs, 7), {1, 5, 6, 7, 8})
        self.assertEqual(nettoyage.utilisateurs("/w", procs, nettoyage.lignee(procs, 7)), [9, 10])


if __name__ == "__main__":
    unittest.main()
