# SPDX-License-Identifier: GPL-3.0-or-later
"""Les sources que l'AppImage embarque pour recompiler les jeux n'incluent de runtime/ que des fichiers embarqués aussi.

Le dépôt complet masque un oubli : la compilation n'échoue que sur la machine qui n'a que l'AppImage (TinySHA1.hpp, 14/12).
"""
import os
import re
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SHIPPED = ("common/src", "dashboards/2.0.13604.0/src", "games", "tools/templates")
INCLUDE = re.compile(r'^\s*#\s*include\s+"((?:\.\./)+[^"]+)"', re.M)


def runtime_includes():
    """{chemin depuis la racine : fichier qui l'inclut}, pour les #include relatifs qui mènent sous runtime/."""
    found = {}
    for top in SHIPPED:
        for d, _, files in os.walk(os.path.join(ROOT, top)):
            for name in files:
                if not name.endswith((".h", ".hpp", ".c", ".cpp", ".inc")):
                    continue
                src = os.path.join(d, name)
                with open(src, errors="replace") as f:
                    for inc in INCLUDE.findall(f.read()):
                        rel = os.path.relpath(os.path.normpath(os.path.join(d, inc)), ROOT)
                        if rel.startswith("runtime" + os.sep):
                            found[rel] = os.path.relpath(src, ROOT)
    return found


class AppImageSources(unittest.TestCase):
    def test_runtime_includes_are_packaged(self):
        with open(os.path.join(ROOT, "tools", "make_appimage.sh")) as f:
            script = "".join(line for line in f if not line.lstrip().startswith("#"))
        for rel, src in runtime_includes().items():
            with self.subTest(include=rel):
                self.assertIn(f'"$R/{rel}"', script, f"{src} inclut {rel}, que tools/make_appimage.sh ne copie pas")


if __name__ == "__main__":
    unittest.main()
