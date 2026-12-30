# SPDX-License-Identifier: GPL-3.0-or-later
"""Rappel de budget de l'agent xd-re (.claude/hooks/xd_re_budget.py) : seuil, répétition, un compteur par agent."""
import importlib.util
import os
import tempfile
import unittest

RACINE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
spec = importlib.util.spec_from_file_location("xd_re_budget", os.path.join(RACINE, ".claude/hooks/xd_re_budget.py"))
budget = importlib.util.module_from_spec(spec)
spec.loader.exec_module(budget)


class Budget(unittest.TestCase):
    def test_seuil_et_repetition(self):
        with tempfile.TemporaryDirectory() as d:
            dits = [n for n in range(1, 201) if budget.rappel({"agent_id": "a"}, d)]
            self.assertEqual(dits, [120, 160, 200])
            self.assertIsNone(budget.rappel({"agent_id": "b"}, d))


if __name__ == "__main__":
    unittest.main()
