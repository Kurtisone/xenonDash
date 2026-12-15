#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Allège les sous-modules : sparse-checkout des dossiers que la construction Linux x86-64 ne lit pas (tests, docs,
exemples, binaires d'autres plates-formes) ; `--reset` remet l'arbre complet. Sous-modules OPTIONNELS (`update = none`
dans .gitmodules : jamais initialisés par `git submodule update --init`) : `--avec <nom>` en initialise un.
N'entre pas dans l'empreinte du runtime (HEAD des sous-modules seulement).

    python3 tools/sous_modules.py [--reset] [--dry-run] [--avec catch2|moltenvk|vulkan-loader]
"""
import argparse
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# sous-module (chemin depuis la racine) → motifs exclus (jamais lus par les CMakeLists / outils Linux x86-64)
T = "runtime/thirdparty/"
EXCLUS = {
    T + "FFmpeg": ["tests", "doc"],
    T + "simde": ["test", "docker"],
    T + "sdl3": ["test", "examples", "Xcode", "VisualC"],
    T + "vulkan-headers": ["tests"],
    T + "glslang": ["Test", "kokoro"],
    T + "spirv-tools": ["kokoro"],
    T + "tracy": ["profiler", "manual", "doc"],
    T + "vulkan-loader": ["tests", "docs"],
    T + "imgui": ["examples", "docs"],
    T + "fmt": ["test", "doc"],
    T + "catch2": ["docs"],
    # dxc-bin : seuls bin/x64/dxc-linux, lib/x64/libdxcompiler.so et libdxil.so servent (dxc-bin/CMakeLists.txt, tools/dash_shaders.py)
    "xenosrecomp/thirdparty/dxc-bin": ["lib/arm64", "lib/x86", "bin/arm64", "bin/x86", "bin/x64/dxc.exe", "bin/x64/dxc-macos",
                                       "bin/x64/dxcompiler.dll", "bin/x64/dxil.dll", "lib/x64/dxcompiler.lib",
                                       "lib/x64/libdxcompiler.dylib"],
}

# sous-modules `update = none` (.gitmodules) : macOS seulement (moltenvk, vulkan-loader) ou tests catch2 (runtime.py test)
OPTIONNELS = {T + "moltenvk", T + "vulkan-loader", T + "catch2"}


def motifs(chemin):
    """Motifs sparse-checkout (mode non cône) d'un sous-module, ou None s'il n'est pas allégé."""
    if chemin not in EXCLUS:
        return None
    return ["/*", *[f"!/{x}" for x in EXCLUS[chemin]]]


def initialise(chemin):
    """Initialise un sous-module optionnel (superficiel) puis l'allège."""
    r = subprocess.run(["git", "submodule", "update", "--init", "--checkout", "--depth", "1", chemin], cwd=ROOT)
    if r.returncode:
        return r.returncode
    m = motifs(chemin)
    if m:
        return git(os.path.join(ROOT, chemin), "sparse-checkout", "set", "--no-cone", *m).returncode
    return 0


def git(d, *args):
    return subprocess.run(["git", "-C", d, *args], capture_output=True, text=True)


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--reset", action="store_true", help="arbre complet")
    p.add_argument("--dry-run", action="store_true")
    p.add_argument("--avec", metavar="NOM", help="initialise un sous-module optionnel : " + ", ".join(sorted(os.path.basename(o) for o in OPTIONNELS)))
    a = p.parse_args()
    if a.avec:
        chemin = T + a.avec
        if chemin not in OPTIONNELS:
            print(f"{a.avec} n'est pas optionnel", file=sys.stderr)
            return 1
        return 0 if a.dry_run else initialise(chemin)
    fait = 0
    for chemin in sorted(EXCLUS):
        d = os.path.join(ROOT, chemin)
        nom = os.path.basename(chemin)
        if not os.path.exists(os.path.join(d, ".git")):
            print(f"{nom} : non initialisé, ignoré")
            continue
        if a.dry_run:
            print(f"{nom} : {'arbre complet' if a.reset else 'exclut ' + ', '.join(EXCLUS[chemin])}")
            continue
        r = git(d, "sparse-checkout", "disable") if a.reset else git(d, "sparse-checkout", "set", "--no-cone", *motifs(chemin))
        if r.returncode:
            print(f"{nom} : échec : {r.stderr.strip()}", file=sys.stderr)
            return 1
        fait += 1
    print(f"{fait} sous-modules {'complets' if a.reset else 'allégés'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
