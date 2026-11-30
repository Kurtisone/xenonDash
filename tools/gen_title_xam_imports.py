#!/usr/bin/env python3
"""Produit le routage des imports `xam.xex` d'un jeu qui héberge XAM 13604 recompilé (mode titre, XD_XAM ; docs/jeux.md).

usage: gen_title_xam_imports.py <code généré du jeu> <sortie.cpp>

Lit le code généré du jeu (`__imp__<Nom>`), garde les fonctions exportées par `xam.xex` (table d'exports du SDK, ordinaux de la
console) et écrit, pour chacune, un `__imp__<Nom>` FAIBLE de l'exécutable qui appelle dash::xamredir::CallModuleImport
(common/src/dash_xam_redirect.cpp) : l'appel du jeu atteint l'export de même ordinal de XAM recompilé, jamais le HLE du SDK (en mode
titre, un export absent de XAM est refusé et journalisé). Les accroches FORTES de common/ (même nom) l'emportent à l'édition de liens :
elles envoient elles-mêmes à XAM en mode titre (DASH_XAM_TITLE). Les imports `xboxkrnl` restent au noyau du SDK et à common/."""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def table(lib):
    d = {}
    path = os.path.join(ROOT, f"third_party/xenondash-sdk/src/kernel/{lib}/export_table.inc")
    for m in re.finditer(r"XE_EXPORT\(\s*(\w+),\s*(0x[0-9A-Fa-f]+),\s*(\w+),\s*(\w+)\)", open(path).read()):
        d[m.group(3)] = (int(m.group(2), 16), m.group(4))
    return d


def main():
    gen, out = sys.argv[1:3]
    xam = table("xam")
    names = set()
    for f in sorted(os.listdir(gen)):
        if f.endswith((".cpp", ".h")):
            names.update(re.findall(r"__imp__(\w+)", open(os.path.join(gen, f), errors="replace").read()))
    sel = sorted(n for n in names if n in xam and xam[n][1] == "kFunction")
    var = sorted(n for n in names if n in xam and xam[n][1] != "kFunction")
    head = (
        "// Imports `xam.xex` du jeu : routés vers XAM 13604 recompilé (mode titre, XD_XAM).\n"
        f"// FICHIER PRODUIT par tools/gen_title_xam_imports.py à partir du code généré ({len(sel)} fonctions) : ne pas éditer.\n"
        "// Définitions faibles : une accroche forte de common/ du même nom l'emporte (elle envoie à XAM en mode titre).\n"
        + (f"// Variables importées (non routées, servies par le SDK) : {', '.join(var)}\n" if var else "")
        + "\n#include <cstdint>\n\n#include <rex/ppc/context.h>\n\n#include \"dash_xam_redirect.h\"\n\n"
        "#define TITLE_XAM_IMPORT(name, ordinal)                                                         \\\n"
        "  extern \"C\" __attribute__((weak)) void __imp__##name(PPCContext& ctx, uint8_t* base) {         \\\n"
        "    static dash::xamredir::ModuleImport imp{#name, ordinal};                                    \\\n"
        "    dash::xamredir::CallModuleImport(imp, ctx, base);                                           \\\n"
        "  }\n\n")
    text = head + "".join(f"TITLE_XAM_IMPORT({n}, {xam[n][0]})\n" for n in sel)
    if not (os.path.isfile(out) and open(out).read() == text):
        with open(out, "w") as f:
            f.write(text)
    print(f"{len(sel)} fonctions xam.xex routées, {len(var)} variables, {len(names) - len(sel) - len(var)} autres imports ({out})")


if __name__ == "__main__":
    main()
