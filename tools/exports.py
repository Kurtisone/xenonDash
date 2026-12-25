#!/usr/bin/env python3
"""Somme des compteurs d'exports (RT_EXPORT_STATS=<dossier> → exports-<pid>.bin, runtime/src/core/export_stats.cpp).

  tools/xd exports <dossier|fichier>... [--tous]     stubs et XAM HLE appelés ; --tous : aussi les exports du noyau
"""
import argparse
import glob
import os
import re
import struct
import sys

ENTETE = b"XDEXPORTS1".ljust(16, b"\0")
ENREG = struct.Struct("<95scQ")
RACINE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def lire(chemin):
    """[(nom, genre, appels)] d'un fichier de compteurs."""
    with open(chemin, "rb") as f:
        data = f.read()
    if data[:16] != ENTETE:
        raise ValueError(f"{chemin} : pas un fichier de compteurs")
    for pos in range(16, len(data) - ENREG.size + 1, ENREG.size):
        nom, genre, n = ENREG.unpack_from(data, pos)
        nom = nom.split(b"\0", 1)[0]
        if not nom:
            break
        yield nom.decode(), genre.decode(), n


def exports_xam(racine=RACINE):
    """Noms des exports définis par le XAM HLE du runtime (xam/ et xbdm/ exclus : xam/ seul)."""
    noms = set()
    for f in glob.glob(os.path.join(racine, "runtime/src/kernel/xam/**/*.cpp"), recursive=True):
        with open(f) as src:
            noms.update(re.findall(r"^\s*(?:RT|XAM)_EXPORT\w*\(\s*__imp__(\w+)", src.read(), re.M))
    return noms


def somme(chemins):
    total = {}
    for chemin in chemins:
        fichiers = sorted(glob.glob(os.path.join(chemin, "exports-*.bin"))) if os.path.isdir(chemin) else [chemin]
        for f in fichiers:
            for nom, genre, n in lire(f):
                total[(nom, genre)] = total.get((nom, genre), 0) + n
    return total


def rapport(total, xam, tous=False):
    groupes = {"stubs": [], "XAM HLE": [], "noyau": []}
    for (nom, genre), n in total.items():
        cle = "stubs" if genre == "s" else "XAM HLE" if nom in xam else "noyau"
        groupes[cle].append((n, nom))
    lignes = []
    for cle, liste in groupes.items():
        lignes.append(f"{cle} : {len(liste)} noms, {sum(n for n, _ in liste)} appels")
        if cle != "noyau" or tous:
            lignes += [f"  {n:>9}  {nom}" for n, nom in sorted(liste, key=lambda x: (-x[0], x[1]))]
    return "\n".join(lignes)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("chemins", nargs="+")
    p.add_argument("--tous", action="store_true")
    a = p.parse_args(argv)
    total = somme(a.chemins)
    if not total:
        print("aucun compteur (RT_EXPORT_STATS posé ? runtime reconstruit ?)")
        return 1
    print(rapport(total, exports_xam(), a.tous))
    return 0


if __name__ == "__main__":
    sys.exit(main())
