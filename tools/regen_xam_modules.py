#!/usr/bin/env python3
"""Régénère le code de tous les modules de dashboards/2.0.13604.0 (XAM, hud, modules XUI du HUD), palier N3
(docs/xam_recompile.md).

Une seule passe de codegen pour tous les XEX du manifeste, même ceux qui ont la même base (signin, createprofile, gamerprofile,
Guide_AvatarMiniCreator, nuihud… en 0x90100000 : XAM n'en charge qu'un à la fois) : le générateur copie chaque image puis décharge le
module avant de charger le suivant. Ensuite : correctif des instructions de XAM (tools/xam_unimpl_patch.py) et fichiers d'imports
`xam.xex` des modules (tools/gen_module_xam_imports.py).

usage : tools/regen_xam_modules.py [--imports-only]     (~10 s ; construit d'abord le runtime s'il est absent ou périmé, tools/runtime.py)"""
import os, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
P = os.path.join(ROOT, "dashboards/2.0.13604.0")
sys.path.insert(0, os.path.join(ROOT, "tools"))
import codegen_reuse  # noqa: E402
import runtime as xd_runtime  # noqa: E402
RG = xd_runtime.runtime()
XUI = ["vk", "signin", "createprofile", "gamerprofile", "deviceselector", "ximecore", "Guide_AvatarMiniCreator", "dashnui", "dash_nuihub", "Dash_NuiTroubleshooter", "dash_NuiFirstUse", "dash_natalpregame", "dash_firstuse", "nuihud", "Guide_NuiTroubleshooter", "Dash_FieldCalibration", "Dash_Kiosk", "Dash_AttractionScreen", "dash_ExtraAVCodecs", "Dash_MP_Offline", "livepack", "Xam_Community", "Xam_LiveMessenger", "Xam_WordRegister", "natalsu"]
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
    run(RG, "codegen", "--ignore-stamp", MANIFEST)
    print("codegen ok", flush=True)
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
