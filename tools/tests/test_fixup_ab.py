"""fixup_ab.FIXUPS : chaque variable qui coupe un correctif existe vraiment dans les sources."""
import os
import subprocess
import sys
import unittest

ICI = os.path.dirname(os.path.abspath(__file__))
RACINE = os.path.dirname(os.path.dirname(ICI))
sys.path.insert(0, os.path.join(RACINE, "tools"))
import fixup_ab  # noqa: E402


class FixupsTest(unittest.TestCase):
    def test_variables_presentes(self):
        for nom, (var, _val, _role) in fixup_ab.FIXUPS.items():
            suffixe = var[len("DASH_NGPU_"):] if var.startswith("DASH_NGPU_") else var
            r = subprocess.run(["grep", "-rlq", suffixe, "ngpu_core/src", "games/_generic/native"], cwd=RACINE)
            self.assertEqual(r.returncode, 0, f"{nom}: {var} absente des sources")


if __name__ == "__main__":
    unittest.main()
