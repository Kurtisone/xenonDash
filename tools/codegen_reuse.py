#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fraîcheur du code généré du Dashboard 13604 et reprise d'un dépôt à l'autre (tools/xd worktree, build).

generated/inputs.sha256 : entrées (manifeste, overrides, XEX). generated/codegen.runtime : ce qui l'a produit (empreinte
« codegen » du runtime, correctif de XAM, générateurs d'imports). Les deux égaux à ceux d'un dépôt : son generated/ peut y être copié tel quel
(les tampons de runtime portent sur le contenu ; seuls les codegen.d ont des chemins absolus, réécrits).
"""
import glob
import hashlib
import os
import re
import shutil
import subprocess
import sys

DASH = "dashboards/2.0.13604.0"
STAGE = "out/runtime/stage"
XEXINFO = "tools/xexinfo/build/xexinfo"


def inputs_digest(root):
    """Même calcul que le contrôle de cohérence de dashboards/2.0.13604.0/CMakeLists.txt : lignes « chemin:sha256 »
    triées, puis sha256 du texte."""
    p = os.path.join(root, DASH)
    with open(os.path.join(p, "dash_manifest.toml"), encoding="utf-8") as f:
        man = f.read()
    rels = {"dash_manifest.toml"}
    rels.update(f for f in os.listdir(p) if f.endswith("overrides.toml"))
    rels.update("overrides/" + f for f in os.listdir(os.path.join(p, "overrides")) if f.endswith(".toml"))
    rels.update(re.findall(r'(?m)^file_path = "([^"]+)"', man))
    lignes = []
    for r in sorted(rels):
        fp = os.path.join(p, r)
        h = "absent"
        if os.path.isfile(fp):
            with open(fp, "rb") as f:
                h = hashlib.sha256(f.read()).hexdigest()
        lignes.append(f"{r}:{h}\n")
    return hashlib.sha256("".join(lignes).encode()).hexdigest()


def marque(root):
    """Ce qui produit le code généré d'un dépôt : empreinte codegen du runtime + outils qui complètent le codegen."""
    fp = subprocess.run([sys.executable, os.path.join(root, "tools/runtime.py"), "fingerprint", "--codegen"],
                        capture_output=True, text=True, check=True).stdout.strip()
    h = hashlib.sha256()
    for outil in ("xam_unimpl_patch", "regen_xam_modules", "gen_module_xam_imports", "gen_nui_dash_imports"):
        with open(os.path.join(root, "tools", outil + ".py"), "rb") as f:
            h.update(f.read())
    return f"{fp} {h.hexdigest()[:16]}"


def lit(chemin):
    try:
        with open(chemin, encoding="utf-8") as f:
            return f.read().strip()
    except OSError:
        return None


def perime(root):
    """Pourquoi le code généré de `root` doit être refait (None = à jour)."""
    gen = os.path.join(root, DASH, "generated")
    if lit(os.path.join(gen, "inputs.sha256")) is None:
        return "absent"
    if lit(os.path.join(gen, "inputs.sha256")) != inputs_digest(root):
        return "entrées modifiées (manifeste, overrides, XEX)"
    if lit(os.path.join(gen, "codegen.runtime")) != marque(root):
        return "générateur modifié (ou version non notée)"
    return None


def reprend(src, dst, dire=print):
    """Copie (jamais de lien : le codegen réécrit en place) runtime construit, code généré et xexinfo de src vers dst."""
    stage = os.path.join(src, STAGE)
    if os.path.isdir(stage) and not os.path.exists(os.path.join(dst, STAGE)):
        os.makedirs(os.path.dirname(os.path.join(dst, STAGE)), exist_ok=True)
        shutil.copytree(stage, os.path.join(dst, STAGE), symlinks=True)
        dire("runtime construit repris (reconstruit au premier build si ses sources diffèrent)")
    x = os.path.join(src, XEXINFO)
    if os.path.isfile(x) and not os.path.exists(os.path.join(dst, XEXINFO)):
        os.makedirs(os.path.dirname(os.path.join(dst, XEXINFO)), exist_ok=True)
        shutil.copy2(x, os.path.join(dst, XEXINFO))
    gs, gd = os.path.join(src, DASH, "generated"), os.path.join(dst, DASH, "generated")
    attendu = (inputs_digest(dst), marque(dst))
    eu = (lit(os.path.join(gs, "inputs.sha256")), lit(os.path.join(gs, "codegen.runtime")))
    if eu != attendu:
        dire(f"code généré non repris ({'absent' if eu[0] is None else 'entrées ou générateur différents'} dans {src}) : "
             "`tools/xd build` le refera")
        return False
    for e in sorted(os.listdir(gs)):
        s, d = os.path.join(gs, e), os.path.join(gd, e)
        if os.path.isdir(s):
            shutil.rmtree(d, ignore_errors=True)
            shutil.copytree(s, d, symlinks=True)
        elif e in ("inputs.sha256", "codegen.runtime"):
            os.makedirs(gd, exist_ok=True)
            shutil.copy2(s, d)
    for dep in glob.glob(os.path.join(gd, "**", "*.d"), recursive=True):
        with open(dep, encoding="utf-8") as f:
            t = f.read()
        with open(dep, "w", encoding="utf-8") as f:
            f.write(t.replace(os.path.join(src, DASH) + "/", os.path.join(dst, DASH) + "/"))
    dire("code généré repris")
    return True
