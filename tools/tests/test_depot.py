"""Garde-fou : aucun binaire suivi par git hors liste blanche."""
import subprocess
import unittest
from pathlib import Path

RACINE = Path(__file__).resolve().parents[2]
# Seuls binaires admis : toolchain PPC des tests du runtime (repli si absente du système).
BLANCHE = {
    "runtime/tools/binutils/powerpc-none-elf-as",
    "runtime/tools/binutils/powerpc-none-elf-ld",
    "runtime/tools/binutils/powerpc-none-elf-nm",
}
MAGIQUES = (b"\x7fELF", b"MZ", b"\xcf\xfa\xed\xfe", b"!<arch>")


class TestDepot(unittest.TestCase):
    def test_pas_de_binaire_suivi(self):
        fichiers = subprocess.run(["git", "ls-files", "-z"], cwd=RACINE, capture_output=True,
                                  check=True).stdout.split(b"\0")
        trouves = []
        for f in filter(None, fichiers):
            nom = f.decode()
            p = RACINE / nom
            if nom in BLANCHE or not p.is_file() or p.is_symlink():
                continue
            with open(p, "rb") as h:
                if h.read(4).startswith(MAGIQUES):
                    trouves.append(nom)
        self.assertEqual(trouves, [], "binaires suivis hors liste blanche")


if __name__ == "__main__":
    unittest.main()
