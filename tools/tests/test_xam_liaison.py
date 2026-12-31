#!/usr/bin/env python3
"""libdash_xam.so doit se charger dans un jeu (mode titre) : chacun de ses symboles non résolus est fourni par le runtime, le système ou
une source de l'hôte commun des jeux (common/ + tools/templates/host). Sinon dlopen échoue sur le Deck et le jeu ne reçoit aucune commande
(24/12 : dash::media, compilé dans le seul Dashboard). Sauté sans Dashboard construit (XD_DASH_BUILD pour en désigner un autre)."""
import glob
import os
import re
import shutil
import subprocess
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BUILD = os.environ.get("XD_DASH_BUILD") or os.path.join(ROOT, "dashboards", "2.0.13604.0", "out", "build", "linux-amd64-relwithdebinfo")
XAM = os.path.join(BUILD, "libdash_xam.so")
RUNTIME = os.path.join(ROOT, "out", "runtime", "stage", "lib", "libruntime.so")


def nm(path, *options):
    """(type, nom) des symboles de `path`."""
    out = subprocess.run(["nm", *options, path], stdout=subprocess.PIPE, text=True, check=True).stdout
    return [tuple(line.split()[-2:]) for line in out.splitlines() if len(line.split()) >= 2]


def title_sources():
    """Noms des .cpp que le jeu en mode titre compile avec ses propres accroches."""
    with open(os.path.join(ROOT, "common", "CMakeLists.txt")) as f:
        common = re.findall(r"src/(\w+\.cpp)", f.read())
    with open(os.path.join(ROOT, "tools", "templates", "host", "CMakeLists.txt")) as f:
        template = re.findall(r"/(\w+\.cpp)", f.read())
    return set(common) | set(template)


@unittest.skipUnless(os.path.isfile(XAM) and os.path.isfile(RUNTIME) and shutil.which("nm"), "Dashboard ou runtime non construit")
class Liaison(unittest.TestCase):
    def test_xam_chargeable_dans_un_jeu(self):
        # les références système portent une version (@GLIBC...) ; les faibles sont « w », pas « U »
        manquants = {name for kind, name in nm(XAM, "-D", "--undefined-only") if kind == "U" and "@" not in name}
        manquants -= {name.split("@")[0] for _, name in nm(RUNTIME, "-D", "--defined-only")}
        sources = title_sources()
        objets = [o for o in glob.glob(os.path.join(BUILD, "**", "*.cpp.o"), recursive=True) if os.path.basename(o)[:-2] in sources]
        self.assertTrue(objets, "aucun objet du mode titre dans " + BUILD)
        for objet in objets:
            manquants -= {name for _, name in nm(objet, "--defined-only")}
        self.assertEqual(sorted(manquants), [], "symboles que seul le Dashboard fournit : libdash_xam.so ne se chargera dans aucun jeu")


if __name__ == "__main__":
    unittest.main()
