#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Sparse-checkout des sous-modules de runtime/thirdparty : exclut les dossiers de tests, docs et exemples
que la construction ne lit pas (~150 Mo). Ne touche ni l'empreinte du runtime (HEAD des sous-modules seulement)
ni l'historique ; `--reset` remet l'arbre complet.

    python3 tools/sous_modules.py [--reset] [--dry-run]
"""
import argparse
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# sous-module (nom du dossier dans runtime/thirdparty) → dossiers racine exclus (jamais lus par les CMakeLists du runtime)
EXCLUS = {
    "FFmpeg": ["tests", "doc"],
    "simde": ["test", "docker"],
    "sdl3": ["test", "examples", "Xcode", "VisualC"],
    "vulkan-headers": ["tests"],
    "glslang": ["Test", "kokoro"],
    "spirv-tools": ["kokoro"],
    "tracy": ["profiler", "manual", "doc"],
    "vulkan-loader": ["tests", "docs"],
    "imgui": ["examples", "docs"],
    "fmt": ["test", "doc"],
    "catch2": ["docs"],
}


def git(d, *args):
    return subprocess.run(["git", "-C", d, *args], capture_output=True, text=True)


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--reset", action="store_true", help="arbre complet")
    p.add_argument("--dry-run", action="store_true")
    a = p.parse_args()
    fait = 0
    for nom, dossiers in sorted(EXCLUS.items()):
        d = os.path.join(ROOT, "runtime", "thirdparty", nom)
        if not os.path.exists(os.path.join(d, ".git")):
            print(f"{nom} : non initialisé, ignoré")
            continue
        if a.dry_run:
            print(f"{nom} : {'arbre complet' if a.reset else 'exclut ' + ', '.join(dossiers)}")
            continue
        if a.reset:
            r = git(d, "sparse-checkout", "disable")
        else:
            r = git(d, "sparse-checkout", "set", "--no-cone", "/*", *[f"!/{x}/" for x in dossiers])
        if r.returncode:
            print(f"{nom} : échec : {r.stderr.strip()}", file=sys.stderr)
            return 1
        fait += 1
    print(f"{fait} sous-modules {'complets' if a.reset else 'allégés'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
