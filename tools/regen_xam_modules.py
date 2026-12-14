#!/usr/bin/env python3
"""Régénère le code de tous les modules de dashboards/2.0.13604.0 (XAM, hud, modules XUI du HUD), palier N3
(docs/xam_recompile.md).

Pourquoi pas un seul `rexglue codegen --ignore-stamp` : le codegen charge TOUS les XEX du manifeste en mémoire avant
d'analyser, et signin.xex, createprofile.xex et gamerprofile.xex ont la même base fixe 0x90100000 : le dernier chargé écrase
les autres (code généré faux). Le codegen du runtime (runtime/) refuse donc un recouvrement dès qu'un des deux modules est à générer.
Les modules sont générés par groupes sans base commune (`--target`) : {xam, hud, vk, deviceselector, ximecore, signin},
puis createprofile, puis gamerprofile, puis Guide_AvatarMiniCreator, puis nuihud et Guide_NuiTroubleshooter (même base 0x90100000 que ces quatre : XAM n'en charge qu'un à la fois) ; une
exécution complète finale (tous les modules à jour, donc ignorés) écrit les fichiers de projet des treize modules (dashnui.xex : base
0x9E490000 ; dash.nuihub.xex : 0x9CE80000, sans recouvrement : même groupe que dashnui).
Ensuite : correctif des instructions de XAM (tools/xam_unimpl_patch.py) et fichiers d'imports `xam.xex` des modules
(tools/gen_module_xam_imports.py).

usage : tools/regen_xam_modules.py [--imports-only]     (~2 à 6 min ; construit d'abord le runtime s'il est absent ou périmé, tools/runtime.py)"""
import os, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
P = os.path.join(ROOT, "dashboards/2.0.13604.0")
sys.path.insert(0, os.path.join(ROOT, "tools"))
import codegen_reuse  # noqa: E402
import runtime as xd_runtime  # noqa: E402
RG = xd_runtime.rexglue()
XUI = ["vk", "signin", "createprofile", "gamerprofile", "deviceselector", "ximecore", "Guide_AvatarMiniCreator", "dashnui", "dash_nuihub", "Dash_NuiTroubleshooter", "dash_NuiFirstUse", "dash_natalpregame", "dash_firstuse", "nuihud", "Guide_NuiTroubleshooter", "Dash_FieldCalibration", "Dash_Kiosk", "Dash_AttractionScreen", "dash_ExtraAVCodecs", "Dash_MP_Offline", "livepack", "Xam_Community", "Xam_LiveMessenger", "Xam_WordRegister", "natalsu"]
GROUPS = [["xam", "hud", "vk", "deviceselector", "ximecore", "signin", "dashnui", "dash_nuihub", "Dash_NuiTroubleshooter", "dash_NuiFirstUse", "dash_natalpregame", "dash_firstuse", "Dash_FieldCalibration", "Dash_Kiosk", "Dash_AttractionScreen", "dash_ExtraAVCodecs", "Dash_MP_Offline", "livepack", "Xam_Community", "Xam_LiveMessenger", "natalsu"], ["createprofile"], ["gamerprofile"],
          ["Guide_AvatarMiniCreator"], ["nuihud"], ["Guide_NuiTroubleshooter"], ["Xam_WordRegister"]]
GEN = os.path.join(P, "generated/dash")
# Chemin ABSOLU du manifeste, comme la construction CMake : l'empreinte des modules en dépend (sinon la construction les juge périmés).
MANIFEST = os.path.join(P, "dash_manifest.toml")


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
    for group in GROUPS:
        run(RG, "codegen", "--ignore-stamp", MANIFEST, "--target", *group)
        print("groupe", group, "ok", flush=True)
    # Exécution complète : tous les modules sont à jour (ignorés), elle réécrit module_registry.cpp et dll_targets.cmake pour
    # les dix modules. C'est aussi ce que fait la construction CMake (étape « Generating recompiled code »).
    run(RG, "codegen", MANIFEST)
    print("exécution complète ok", flush=True)
# tools/xexinfo (tables d'imports des XEX de dashnui et dash.nuihub) : construit s'il manque (clone neuf)
if not os.path.isfile(os.path.join(ROOT, "tools/xexinfo/build/xexinfo")):
    subprocess.run(["bash", os.path.join(ROOT, "tools/build_xexinfo.sh")], check=True)

subprocess.run([sys.executable, os.path.join(ROOT, "tools/xam_unimpl_patch.py"), os.path.join(P, "generated/xam")], check=True)
for m in ["hud"] + XUI:
    out = os.path.join(P, "src_hud/hud_xam_imports.cpp" if m == "hud" else f"src_xui/{m}_xam_imports.cpp")
    os.makedirs(os.path.dirname(out), exist_ok=True)
    subprocess.run([sys.executable, os.path.join(ROOT, "tools/gen_module_xam_imports.py"), os.path.join(GEN, m), out], check=True)
# Imports `dash.xex` de dashnui (100 ordinaux D3D du Dashboard) et de dash.nuihub (132 de dash.xex, 5 de dashnui) : thunks définis à partir
# de la table d'imports de l'XEX.
for xex_name, out_name in (("dashnui.xex", "dashnui_dash_imports"), ("dash.nuihub.xex", "dash_nuihub_dash_imports"),
                            ("Dash.NuiTroubleshooter.lex", "Dash_NuiTroubleshooter_dash_imports"),
                            ("dash.NuiFirstUse.xex", "dash_NuiFirstUse_dash_imports"), ("dash.natalpregame.xex", "dash_natalpregame_dash_imports"),
                            ("dash.firstuse.xex", "dash_firstuse_dash_imports"),
                            ("Dash.FieldCalibration.lex", "Dash_FieldCalibration_dash_imports"), ("Dash.Kiosk.lex", "Dash_Kiosk_dash_imports"), ("Dash.AttractionScreen.xex", "Dash_AttractionScreen_dash_imports"), ("dash.ExtraAVCodecs.xex", "dash_ExtraAVCodecs_dash_imports"), ("Dash.MP.Offline.lex", "Dash_MP_Offline_dash_imports"), ("livepack.xex", "livepack_dash_imports")):
    nui_xex = os.path.join(P, f"assets/sep/{xex_name}")
    if os.path.exists(nui_xex):
        subprocess.run([sys.executable, os.path.join(ROOT, "tools/gen_nui_dash_imports.py"), nui_xex, os.path.join(P, f"src_xui/{out_name}.cpp")], check=True)
# Cohérence generated/ <-> entrées : CMakeLists.txt compare cette empreinte à celle du configure (FATAL_ERROR si l'écart est réel).
with open(os.path.join(P, "generated", "inputs.sha256"), "w") as f:
    f.write(codegen_reuse.inputs_digest(ROOT) + "\n")
if "--imports-only" not in sys.argv[1:]:  # ce qui a produit le code (tools/codegen_reuse.py)
    with open(os.path.join(P, "generated", "codegen.runtime"), "w") as f:
        f.write(codegen_reuse.marque(ROOT) + "\n")
print("empreinte des entrées écrite (generated/inputs.sha256)", flush=True)
