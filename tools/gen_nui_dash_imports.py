#!/usr/bin/env python3
"""Produit les imports `dash.xex` (et `dashnui.xex`) d'un module NUI recompilé : dashnui.xex, dash.nuihub.xex (docs/xam_recompile.md,
work/notes/dashnui_recomp.md, work/notes/nui_modules.md).

usage: gen_nui_dash_imports.py <module.xex> <sortie.cpp>

dashnui.xex importe par ordinal (base 10000) des fonctions de dash.xex (bibliothèque D3D du Dashboard). Le codegen y laisse, pour chaque
import, une fonction `sub_<adresse du thunk>` déclarée mais non définie. Ce script lit la table d'imports de l'en-tête XEX et l'image
déchiffrée (tools/xexinfo/build/xexinfo) pour associer chaque thunk à son ordinal, et écrit les définitions : chacune appelle
dash::nui::CallDashExport (common/src/kernel_nui_imports.cpp), qui exécute la fonction recompilée de dash.xex portant cet ordinal."""
import os, struct, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
xex_path, out = sys.argv[1:3]
xex = open(xex_path, "rb").read()
with tempfile.TemporaryDirectory() as td:
    pe_path = os.path.join(td, "img.pe")
    info = subprocess.run([os.path.join(ROOT, "tools/xexinfo/build/xexinfo"), xex_path, pe_path], capture_output=True, text=True, errors="replace", check=True).stdout
    base = int([l for l in info.splitlines() if l.startswith("BASE")][0].split()[1], 16)
    pe = open(pe_path, "rb").read()
nhdr = struct.unpack(">I", xex[0x14:0x18])[0]
opt = dict(struct.unpack(">II", xex[0x18 + i * 8:0x20 + i * 8]) for i in range(nhdr))
off = opt[0x000103FF]
_, strsz, nlib = struct.unpack(">III", xex[off:off + 12])
names = [n.decode() for n in xex[off + 12:off + 12 + strsz].split(b"\0") if n]
p = off + 12 + strsz
imports = []
nui_imports = []  # imports de dashnui.xex (dash.nuihub.xex) : exécutés dans le module dashnui recompilé
for _ in range(nlib):
    size, = struct.unpack(">I", xex[p:p + 4])
    nameidx, nimp = struct.unpack(">HH", xex[p + 0x24:p + 0x28])
    addrs = [struct.unpack(">I", xex[p + 0x28 + j * 4:p + 0x2C + j * 4])[0] for j in range(nimp)]
    j = 0
    while j < len(addrs):
        rec, = struct.unpack("<I", pe[addrs[j] - base:addrs[j] - base + 4])  # xexinfo range les enregistrements de variables en little-endian
        if rec >> 24 == 0 and j + 1 < len(addrs):
            if names[nameidx] == "dash.xex":
                imports.append((rec & 0xFFFF, addrs[j + 1]))
            elif names[nameidx] == "dashnui.xex":
                nui_imports.append((rec & 0xFFFF, addrs[j + 1]))
            j += 2
        else:
            j += 1
    p += size
imports.sort()
nui_imports.sort()
modname = os.path.basename(xex_path)
with open(out, "w") as f:
    f.write(f"""// Imports `dash.xex` de {modname} recompilé : {len(imports)} fonctions du Dashboard, par ordinal.
// FICHIER PRODUIT par tools/gen_nui_dash_imports.py à partir de l'en-tête XEX : ne pas éditer.
//
// Le codegen déclare `sub_<thunk>` sans le définir : on le définit ici (définition forte, dans la DLL). Chaque thunk appelle
// dash::nui::CallDashExport, qui exécute la fonction recompilée de dash.xex portant l'ordinal (adresse lue dans la table d'exports de dash.xex).

#include <cstdint>

#include <runtime/ppc/context.h>

namespace dash::nui {{
void CallDashExport(uint16_t ordinal, uint32_t thunk, PPCContext& ctx, uint8_t* base);
void CallModuleExport(const char* module, uint16_t ordinal, uint32_t thunk, PPCContext& ctx, uint8_t* base);
}}

#define NUI_DASH_IMPORT(thunk, ordinal) \\
  extern "C" void sub_##thunk(PPCContext& ctx, uint8_t* base) {{ dash::nui::CallDashExport(ordinal, 0x##thunk, ctx, base); }}
#define NUI_MODULE_IMPORT(module, thunk, ordinal) \\
  extern "C" void sub_##thunk(PPCContext& ctx, uint8_t* base) {{ dash::nui::CallModuleExport(module, ordinal, 0x##thunk, ctx, base); }}

""")
    for o, t in imports:
        f.write(f"NUI_DASH_IMPORT({t:08X}, {o})\n")
    if nui_imports:
        f.write(f"\n// {len(nui_imports)} imports de dashnui.xex (module recompilé, partition système étendue).\n")
        for o, t in nui_imports:
            f.write(f'NUI_MODULE_IMPORT("dashnui.xex", {t:08X}, {o})\n')
print(f"{len(imports)} imports dash.xex, {len(nui_imports)} imports dashnui.xex ({out})")
