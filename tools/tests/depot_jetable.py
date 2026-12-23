# SPDX-License-Identifier: GPL-3.0-or-later
"""Dépôt jetable avec son propre origin, pour les tests de `tools/xd sync` (test_sync, test_sync_garde)."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

ENV = dict(os.environ, GIT_AUTHOR_NAME="x", GIT_AUTHOR_EMAIL="x@x", GIT_COMMITTER_NAME="x", GIT_COMMITTER_EMAIL="x@x",
           GIT_CONFIG_GLOBAL="/dev/null", GIT_CONFIG_NOSYSTEM="1", XD_QUIET="1", PYTHONDONTWRITEBYTECODE="1")


class Depot(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory(prefix="xd-sync-")
        self.addCleanup(t.cleanup)
        self.t = os.path.realpath(t.name)
        self.tmp = os.path.join(self.t, "tmp")
        os.mkdir(self.tmp)
        self.origine, self.base = os.path.join(self.t, "origine.git"), os.path.join(self.t, "depot")
        self.git("init", "-q", "--bare", "-b", "main", self.origine, cwd=self.t)
        self.git("init", "-q", "-b", "main", self.base, cwd=self.t)
        os.makedirs(os.path.join(self.base, "tools", "tests"))
        for f in ("xd", "nettoyage.py"):
            shutil.copy2(os.path.join(TOOLS, f), os.path.join(self.base, "tools", f))
        self.ecrit(self.base, "tools/tests/test_rien.py", "import unittest\n\n\nclass T(unittest.TestCase):\n    def test(self):\n        pass\n")
        self.ecrit(self.base, ".gitignore", "out/\nwork/\n.claude/\n__pycache__/\n")
        self.git("add", "-A")
        self.git("commit", "-q", "-m", "départ")
        self.git("remote", "add", "origin", self.origine)
        self.git("push", "-q", "-u", "origin", "main")

    def git(self, *a, cwd=None):
        return subprocess.run(["git", *a], cwd=cwd or self.base, check=True, capture_output=True, text=True, env=ENV).stdout.strip()

    def ecrit(self, d, nom, texte="x\n"):
        p = os.path.join(d, nom)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8") as f:
            f.write(texte)
        return p

    def worktree(self, nom, *commits):
        w = os.path.join(self.base, ".claude", "worktrees", nom)
        self.git("worktree", "add", "-q", "-b", f"wt-{nom}", w, "origin/main")
        for c in commits:
            self.ecrit(w, c)
            self.git("add", c, cwd=w)
            self.git("commit", "-q", "-m", c, cwd=w)
        return w

    def sync(self, d, *a, code=0):
        r = subprocess.run([sys.executable, os.path.join(d, "tools", "xd"), "sync", *a], cwd=d, capture_output=True, text=True,
                           env=dict(ENV, XD_TMP=self.tmp))
        self.assertEqual(r.returncode, code, r.stdout + r.stderr)
        return r.stdout + r.stderr

    def branches(self):
        self.git("fetch", "-q", "--prune")
        return sorted(set(self.git("for-each-ref", "refs/heads", "refs/remotes", "--format=%(refname:short)").split()) - {"origin", "origin/HEAD"})

    def occupe(self, d, *cmd):
        p = subprocess.Popen(cmd or ["sleep", "60"], cwd=d, start_new_session=True)
        self.addCleanup(p.wait)
        self.addCleanup(p.kill)
        return p
