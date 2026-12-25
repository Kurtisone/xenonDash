#!/usr/bin/env python3
"""Produit le routage des imports `xam.xex` d'un jeu qui héberge XAM 13604 recompilé (mode titre, XD_XAM ; docs/jeux.md).

usage: gen_title_xam_imports.py <code généré du jeu> <sortie.cpp>
       gen_title_xam_imports.py <code généré de dash.xex> <sortie.cpp> --dashboard <liste HLE> [--aussi <code généré>...]

--aussi : autres titres chargés dans le même processus (éditeur d'avatar sous DASH_TITLE_SWAP=1) ; leurs imports sont routés avec
ceux de dash.xex, sinon ils restent au HLE du runtime (le chargeur résout les imports du module dans l'exécutable).

Avec --dashboard (mode profil XAM : dash.xex et l'éditeur d'avatar, docs/xam_recompile.md) : même routage, par CallDashImport, sauf les imports dont le nom
correspond à une ligne de <liste HLE> (motifs fnmatch, commentaires `#`) : ceux-là restent au HLE du runtime.

Lit le code généré du jeu (`__imp__<Nom>`), garde les fonctions exportées par `xam.xex` (table d'exports du runtime, ordinaux de la
console) et écrit, pour chacune, un `__imp__<Nom>` FAIBLE de l'exécutable qui appelle dash::xamredir::CallModuleImport
(common/src/dash_xam_redirect.cpp) : l'appel du jeu atteint l'export de même ordinal de XAM recompilé, jamais le HLE du runtime (en mode
titre, un export absent de XAM est refusé et journalisé). Les accroches FORTES de common/ (même nom) l'emportent à l'édition de liens :
elles envoient elles-mêmes à XAM en mode titre (DASH_XAM_TITLE). Les imports `xboxkrnl` restent au noyau du runtime et à common/."""
import fnmatch
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def table(lib):
    d = {}
    path = os.path.join(ROOT, f"runtime/src/kernel/{lib}/export_table.inc")
    for m in re.finditer(r"XE_EXPORT\(\s*(\w+),\s*(0x[0-9A-Fa-f]+),\s*(\w+),\s*(\w+)\)", open(path).read()):
        d[m.group(3)] = (int(m.group(2), 16), m.group(4))
    return d


def main():
    gen, out = sys.argv[1:3]
    dash = len(sys.argv) > 3 and sys.argv[3] == "--dashboard"
    hle, autres = [], []
    if dash:
        for line in open(sys.argv[4], encoding="utf-8"):
            line = line.split("#", 1)[0].strip()
            if line:
                hle.append(line)
    xam = table("xam")
    names = set()
    autres = sys.argv[6:] if sys.argv[5:6] == ["--aussi"] else []
    for d in [gen, *autres]:
        for f in sorted(os.listdir(d)):
            if f.endswith((".cpp", ".h")):
                names.update(re.findall(r"__imp__(\w+)", open(os.path.join(d, f), errors="replace").read()))
    sel = sorted(n for n in names if n in xam and xam[n][1] == "kFunction")
    var = sorted(n for n in names if n in xam and xam[n][1] != "kFunction")
    kept = []
    if dash:
        unused = [p for p in hle if not fnmatch.filter(sel, p)]
        if unused:
            sys.exit(f"liste HLE : motif(s) sans import correspondant : {', '.join(unused)}")
        kept = [n for n in sel if any(fnmatch.fnmatchcase(n, p) for p in hle)]
        sel = [n for n in sel if n not in kept]
        macro, call = "DASH_XAM_IMPORT", "CallDashImport"
        title = (f"// Imports `xam.xex` de {', '.join(os.path.basename(os.path.normpath(d)) for d in [gen, *autres])} : routés vers XAM 13604 recompilé (mode profil XAM).\n"
                 f"// FICHIER PRODUIT par tools/gen_title_xam_imports.py --dashboard ({len(sel)} routés, {len(kept)} laissés au HLE) : "
                 "ne pas éditer.\n")
    else:
        macro, call = "TITLE_XAM_IMPORT", "CallModuleImport"
        title = ("// Imports `xam.xex` du jeu : routés vers XAM 13604 recompilé (mode titre, XD_XAM).\n"
                 f"// FICHIER PRODUIT par tools/gen_title_xam_imports.py à partir du code généré ({len(sel)} fonctions) : ne pas éditer.\n")
    head = (
        title
        + "// Définitions faibles : une accroche forte de common/ du même nom l'emporte (elle envoie à XAM en mode titre).\n"
        + (f"// Variables importées (non routées, servies par le runtime) : {', '.join(var)}\n" if var else "")
        + "\n#include <cstdint>\n\n#include <runtime/ppc/context.h>\n\n#include \"dash_xam_redirect.h\"\n\n"
        f"#define {macro}(name, ordinal)                                                          \\\n"
        "  extern \"C\" __attribute__((weak)) void __imp__##name(PPCContext& ctx, uint8_t* base) {         \\\n"
        "    static dash::xamredir::ModuleImport imp{#name, ordinal};                                    \\\n"
        f"    dash::xamredir::{call}(imp, ctx, base);                                           \\\n"
        "  }\n\n")
    text = head + "".join(f"{macro}({n}, {xam[n][0]})\n" for n in sel)
    if not (os.path.isfile(out) and open(out).read() == text):
        with open(out, "w") as f:
            f.write(text)
    print(f"{len(sel)} fonctions xam.xex routées, {len(var)} variables, {len(kept)} laissés au HLE, {len(names) - len(sel) - len(kept) - len(var)} autres imports ({out})")


if __name__ == "__main__":
    main()
