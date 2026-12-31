#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""`tools/xd doctor` : ce qui manque pour construire et lancer depuis ce clone, avec la commande qui y remédie.

Niveaux : ok ; MANQUE = bloque `tools/xd build` (code de sortie 1) ; à construire = produit par `tools/xd build` ;
avert = facultatif (banc, ccache, éditeur d'avatar, Kinect ID). Rien n'est modifié.
"""
import os
import shutil
import subprocess
import sys
import tomllib

import sous_modules as sm

DASH = "dashboards/2.0.13604.0"
VERSION = "2.0.13604.0"
OUTILS = ("git", "cmake", "ninja", "clang", "clang++", "python3")
OUTILS_FACULTATIFS = (("ccache", "recompilations plus rapides, partagées entre worktrees"),
                      ("Xvfb", "banc (`tools/xd test --suite`, `tools/xd run`)"),
                      ("vulkaninfo", "diagnostic Vulkan"))
MANIFESTE = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), DASH, "dash_manifest.toml")
DISQUE_MIN_GO = 20


# titres système recompilés (exécutables `avatar` et `biometric`, comme tools/xd TITRES) : (dossier, XEX, ce qui manque sans lui)
TITRES = (("avatar", "AvatarEditor.xex", "éditeur d'avatar non construit, Customize Avatar = MiniCreator"),
          ("biometric", "BiometricSetup.xex", "Kinect ID non construit, tuile du Kinect Hub sans effet"))


def sous_modules(root):
    """(non initialisés, à un autre commit) d'après `git submodule status`."""
    sortie = subprocess.run(["git", "submodule", "status"], cwd=root, capture_output=True, text=True).stdout
    absents = [l[1:].split()[1] for l in sortie.splitlines() if l.startswith("-") and l[1:].split()[1] not in sm.OPTIONNELS]
    decales = [l[1:].split()[1] for l in sortie.splitlines() if l.startswith("+")]
    return absents, decales


def xex_requis():
    """Chemins (relatifs à assets/) des XEX que le codegen lit : dash.xex et tous les modules de dash_manifest.toml.
    Un seul absent arrête le codegen (« DLL XEX not found »)."""
    with open(MANIFESTE, "rb") as f:
        m = tomllib.load(f)
    return [os.path.relpath(e["file_path"], "assets") for e in (m["entrypoint"], *m["modules"])]


def donnees_titre(fichier):
    """Où `tools/xd build` prend un titre système (données Dashboard de l'utilisateur, hors dépôt)."""
    base = os.environ.get("XDG_DATA_HOME") or os.path.expanduser("~/.local/share")
    return os.path.join(base, "xenondash", VERSION, "SystemExtPartition", "20352400", fichier)


def horloge():
    """Source d'horloge du noyau ; hors TSC, chaque lecture est un appel système (~1,2 µs) : profils et cadences faussés."""
    try:
        with open("/sys/devices/system/clocksource/clocksource0/current_clocksource", encoding="ascii") as f:
            return f.read().strip()
    except OSError:
        return ""


def verifie(root, disque_libre=None):
    """Liste de (niveau, sujet, détail, remède)."""
    r = []
    ajoute = lambda niv, sujet, detail="", remede="": r.append((niv, sujet, detail, remede))
    for o in OUTILS:
        if shutil.which(o):
            ajoute("ok", o)
        else:
            ajoute("MANQUE", o, "absent du PATH", "installer le paquet de la distribution (voir docs/technique.md « Build »)")
    for o, pourquoi in OUTILS_FACULTATIFS:
        if not shutil.which(o):
            ajoute("avert", o, f"absent : {pourquoi}")
    absents, decales = sous_modules(root)
    if absents:
        ajoute("MANQUE", "sous-modules", f"{len(absents)} non initialisés ({absents[0]}…)", "git submodule update --init --recursive --depth 1")
    else:
        ajoute("ok", "sous-modules", f"{len(decales)} à un autre commit que celui du dépôt" if decales else "")
    assets = os.path.join(root, DASH, "assets")
    manque = [f for f in xex_requis() if not os.path.exists(os.path.join(assets, f))]
    if manque:
        ajoute("MANQUE", "assets du Dashboard", f"{DASH}/assets : {len(manque)} absent(s), {', '.join(manque[:4])}{'…' if len(manque) > 4 else ''}",
               "importer depuis une mise à jour 13604 (docs/technique.md « Assets ») ; worktree : `tools/xd worktree`")
    else:
        ajoute("ok", "assets du Dashboard")
    for nom, fichier, manque in TITRES:
        if os.path.exists(os.path.join(root, DASH, nom, "assets", fichier)):
            ajoute("ok", fichier)
        elif os.path.exists(donnees_titre(fichier)):
            ajoute("ok", fichier, "dans les données utilisateur, lié par `tools/xd build`")
        else:
            ajoute("avert", fichier, f"absent : {manque}")
    if not os.path.isdir(os.path.join(root, "firmware")):
        ajoute("avert", "firmware/", "absent (données utilisateur : seulement pour les essais qui en lisent)")
    pas_a_pas = (("runtime", "out/runtime/stage/bin/runtime", "tools/xd runtime"),
                 ("tools/xexinfo", "tools/xexinfo/build/xexinfo", "tools/xd build"),
                 ("XenosRecomp", "ngpu_core/translator/build/XenosRecomp/XenosRecomp", "tools/build_xenosrecomp.sh"))
    for nom, chemin, remede in pas_a_pas:
        if os.path.exists(os.path.join(root, chemin)):
            ajoute("ok", nom)
        else:
            ajoute("à construire", nom, chemin, remede)
    if not os.path.exists(os.path.join(root, DASH, "generated", "inputs.sha256")):
        ajoute("à construire", "code généré (dash, XAM, XUI)", f"{DASH}/generated/", "tools/xd build (2-6 min)")
    else:
        ajoute("ok", "code généré (dash, XAM, XUI)")
    for nom, fichier, _ in TITRES:
        if not os.path.exists(os.path.join(root, DASH, nom, "generated", nom, f"{nom}_init.h")):
            ajoute("à construire", f"code généré ({nom})", f"traduit depuis {fichier} à chaque clone", "tools/xd build (~3 s)")
    libre = disque_libre if disque_libre is not None else shutil.disk_usage(root).free / 1e9
    if libre < DISQUE_MIN_GO:
        ajoute("avert", "disque", f"{libre:.0f} Go libres (< {DISQUE_MIN_GO} Go : runtime, code généré et builds)")
    else:
        ajoute("ok", "disque", f"{libre:.0f} Go libres")
    source = horloge()
    if source in ("hpet", "acpi_pm"):
        ajoute("avert", "horloge", f"{source} (TSC écarté par le noyau : journalctl -k -g tsc) ; ~1,2 µs par lecture, cadences mesurées ici plus basses "
                                   "que sur une machine à TSC")
    return r


def main(root):
    res = verifie(root)
    for niv, sujet, detail, remede in res:
        print(f"{niv:<13} {sujet}" + (f" : {detail}" if detail else "") + (f"\n{'':<13} -> {remede}" if remede and niv != "ok" else ""))
    bloquants = [s for n, s, _, _ in res if n == "MANQUE"]
    print(f"== {len(bloquants)} bloquant(s)" + (f" : {', '.join(bloquants)}" if bloquants else " : `tools/xd build` peut partir"))
    return 1 if bloquants else 0


if __name__ == "__main__":
    sys.exit(main(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
