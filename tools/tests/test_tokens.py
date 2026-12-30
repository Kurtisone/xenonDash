# SPDX-License-Identifier: GPL-3.0-or-later
"""Bilan des tokens (tools/tokens.py) : dossiers du dépôt et de ses worktrees, poids, messages en plusieurs lignes, périodes."""
import contextlib
import datetime
import io
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import tokens  # noqa: E402

J = 86400
T0 = 1_800_000_000


def ligne(ident, t, modele="claude-sonnet-5-6", outil=None, **u):
    return json.dumps({"type": "assistant", "timestamp": datetime.datetime.fromtimestamp(t, datetime.timezone.utc).isoformat().replace("+00:00", "Z"),
                       "message": {"id": ident, "model": modele, "usage": u, "content": [{"type": "tool_use", "id": outil}] if outil else []}}) + "\n"


class Tokens(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.racine = t.name

    def ecrit(self, chemin, *lignes):
        p = os.path.join(self.racine, chemin)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write("".join(lignes))

    def test_poids(self):
        p, contexte = tokens.poids({"cache_read_input_tokens": 1000, "cache_creation_input_tokens": 300, "input_tokens": 10, "output_tokens": 20,
                                    "cache_creation": {"ephemeral_1h_input_tokens": 100}})
        self.assertEqual((p, contexte), ((100, 460, 100), 1310))

    def test_bilan(self):
        message = [ligne("m1", T0 - J, outil=o, cache_read_input_tokens=1_000_000, output_tokens=1) for o in ("a", "b")]
        self.ecrit("-r-x/s1.jsonl", *message, "pas du json \"usage\"\n", ligne("m0", T0 - 9 * J, cache_read_input_tokens=5_000_000))
        self.ecrit("-r-x--claude-worktrees-w/s2.jsonl", *message)       # session reprise : mêmes messages, comptés une fois
        self.ecrit("-r-x--claude-worktrees-w/s2/subagents/agent-1.jsonl", ligne("m2", T0 - J, "claude-opus-5-6", input_tokens=100_000))
        self.ecrit("-r-x--claude-worktrees-w/s2/subagents/agent-1.meta.json", '{"agentType": "xd-re"}')
        self.ecrit("-r-xautre/s3.jsonl", ligne("m3", T0 - J, input_tokens=9))
        for d, _, fs in os.walk(self.racine):
            for f in fs:
                os.utime(os.path.join(d, f), (T0, T0))
        a = tokens.appels(tokens.dossiers("/r/x", self.racine), T0 - 7 * J)
        self.assertEqual(sorted((x["agent"], x["contexte"], len(x["outils"])) for x in a), [("session", 1_000_000, 2), ("xd-re", 100_000, 0)])
        r = tokens.resume(a)
        self.assertAlmostEqual(r["opus"], 0.5, 3)
        self.assertEqual((r["groupes"], r["appels"]), (1.0, 2))
        self.assertEqual(tokens.passages(a, "xd-re", seuil=0), (1, 1, 1.0))
        f = io.StringIO()
        with contextlib.redirect_stdout(f):
            self.assertEqual(tokens.bilan("/r/x", 7, self.racine, T0), 0)
            self.assertEqual(tokens.bilan("/r/absent", 7, self.racine, T0), 1)
        self.assertRegex(f.getvalue(), r"coût \(M équivalents\) +0\.2 +0\.5\n")


if __name__ == "__main__":
    unittest.main()
