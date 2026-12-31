#!/usr/bin/env python3
"""Régénère le code de tous les modules de dashboards/2.0.13604.0 (XAM, hud, modules XUI du HUD), palier N3
(docs/xam_recompile.md).

Une seule passe de codegen pour tous les XEX du manifeste, même ceux qui ont la même base (signin, createprofile, gamerprofile,
Guide_AvatarMiniCreator, nuihud… en 0x90100000 : XAM n'en charge qu'un à la fois) : le générateur copie chaque image puis décharge le
module avant de charger le suivant. Ensuite : correctif des instructions de XAM (tools/xam_unimpl_patch.py) et fichiers d'imports
`xam.xex` des modules (tools/gen_module_xam_imports.py).

usage : tools/regen_xam_modules.py [--imports-only]     (~10 s ; construit d'abord le runtime s'il est absent ou périmé, tools/runtime.py)"""
import os, re, shutil, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
P = os.path.join(ROOT, "dashboards/2.0.13604.0")
sys.path.insert(0, os.path.join(ROOT, "tools"))
import codegen_reuse  # noqa: E402
import runtime as xd_runtime  # noqa: E402
RG = xd_runtime.runtime()
GEN = os.path.join(P, "generated/dash")
# Chemin ABSOLU du manifeste, comme la construction CMake : l'empreinte des modules en dépend (sinon la construction les juge périmés).
MANIFEST = os.path.join(P, "dash_manifest.toml")
with open(MANIFEST, encoding="utf-8") as _f:  # modules à dossier propre : seule liste, partagée avec la boucle de CMakeLists.txt
    MODULES = [m for m in re.findall(r'^out_directory_path = "generated/dash/([^"]+)"', _f.read(), re.M) if m != "dash"]


def run(*cmd):
    r = subprocess.run(cmd, cwd=P, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    if r.returncode:
        sys.exit(f"échec : {' '.join(cmd)}\n{r.stdout[-3000:]}")


try:
    xd_runtime.ensure()
except RuntimeError as e:
    sys.exit(f"runtime indisponible : {e}")
# --imports-only : seulement les étapes qui suivent le codegen (correctif de XAM, fichiers d'imports, empreinte des entrées)
if "--imports-only" not in sys.argv[1:]:
    run(RG, "codegen", "--ignore-stamp", MANIFEST)
    print("codegen ok", flush=True)
# tools/xexinfo (tables d'imports des XEX de dashnui et dash.nuihub) : construit s'il manque (clone neuf)
if not os.path.isfile(os.path.join(ROOT, "tools/xexinfo/build/xexinfo")):
    subprocess.run(["bash", os.path.join(ROOT, "tools/build_xexinfo.sh")], check=True)

subprocess.run([sys.executable, os.path.join(ROOT, "tools/xam_unimpl_patch.py"), os.path.join(P, "generated/xam")], check=True)
# Fichiers d'imports, compilés dans chaque module (CMakeLists.txt) : dossier refait en entier, rien de périmé n'y reste.
IMPORTS = os.path.join(P, "generated/imports")
shutil.rmtree(IMPORTS, ignore_errors=True)
os.makedirs(IMPORTS)
taches = [("gen_module_xam_imports.py", os.path.join(GEN, m), f"{m}_xam_imports.cpp") for m in MODULES]
# Imports `dash.xex` par ordinal (dashnui : 100, D3D du Dashboard ; dash.nuihub : 132, plus 5 de dashnui...) : thunks tirés de la table
# d'imports de l'XEX.
for xex in ("dashnui.xex", "dash.nuihub.xex", "Dash.NuiTroubleshooter.lex", "dash.NuiFirstUse.xex", "dash.natalpregame.xex",
            "dash.firstuse.xex", "Dash.FieldCalibration.lex", "Dash.Kiosk.lex", "Dash.AttractionScreen.xex", "dash.ExtraAVCodecs.xex",
            "Dash.MP.Offline.lex", "livepack.xex"):
    src = os.path.join(P, "assets/sep", xex)
    if os.path.exists(src):
        taches.append(("gen_nui_dash_imports.py", src, os.path.splitext(xex)[0].replace(".", "_") + "_dash_imports.cpp"))
for outil, entree, sortie in taches:
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", outil), entree, os.path.join(IMPORTS, sortie)], check=True)
# Cohérence generated/ <-> entrées : CMakeLists.txt compare cette empreinte à celle du configure (FATAL_ERROR si l'écart est réel).
with open(os.path.join(P, "generated", "inputs.sha256"), "w") as f:
    f.write(codegen_reuse.inputs_digest(ROOT) + "\n")
if "--imports-only" not in sys.argv[1:]:  # ce qui a produit le code (tools/codegen_reuse.py)
    with open(os.path.join(P, "generated", "codegen.runtime"), "w") as f:
        f.write(codegen_reuse.marque(ROOT) + "\n")
print("empreinte des entrées écrite (generated/inputs.sha256)", flush=True)
