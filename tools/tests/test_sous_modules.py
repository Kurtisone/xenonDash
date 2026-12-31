"""Cohérence .gitmodules ↔ tools/sous_modules.py : sparse-checkout et sous-modules optionnels (`update = none`)."""
import configparser
import sys
import unittest
from pathlib import Path

RACINE = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(RACINE / "tools"))
import sous_modules  # noqa: E402


def gitmodules():
    cp = configparser.ConfigParser(strict=False)
    cp.read(RACINE / ".gitmodules", encoding="utf-8")
    return {cp[s]["path"]: cp[s] for s in cp.sections()}


class TestSousModules(unittest.TestCase):
    def test_chemins_connus(self):
        gm = gitmodules()
        for c in list(sous_modules.EXCLUS) + sorted(sous_modules.OPTIONNELS):
            self.assertIn(c, gm, c)

    def test_optionnels_update_none(self):
        gm = gitmodules()
        for c, s in gm.items():
            self.assertEqual(s.get("update") == "none", c in sous_modules.OPTIONNELS, c)

    def test_tous_superficiels(self):
        for c, s in gitmodules().items():
            self.assertEqual(s.get("shallow"), "true", c)

    def test_motifs(self):
        m = sous_modules.motifs("ngpu_core/translator/thirdparty/dxc-bin")
        self.assertEqual(m[0], "/*")
        self.assertIn("!/bin/arm64", m)
        self.assertNotIn("!/bin/x64/dxc-linux", m)
        self.assertNotIn("!/lib/x64/libdxcompiler.so", m)

    def test_sources_copiees(self):
        """libmspack, o1heap, utfcpp : plus des sous-modules, licence d'origine présente et décrite dans VENDORED.md."""
        tp = RACINE / "runtime" / "thirdparty"
        gm = gitmodules()
        vend = (tp / "VENDORED.md").read_text(encoding="utf-8")
        for nom, licence in (("libmspack", "libmspack/COPYING.LIB"), ("o1heap", "LICENSE"), ("utfcpp", "LICENSE")):
            self.assertNotIn(f"runtime/thirdparty/{nom}", gm)
            self.assertTrue((tp / nom / licence).is_file(), nom)
            self.assertIn(f"`{nom}/`", vend)
        self.assertTrue((tp / "libmspack/libmspack/mspack/lzxd.c").is_file())


if __name__ == "__main__":
    unittest.main()
