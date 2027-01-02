#!/usr/bin/env python3
"""Projet Ghidra des modules du Dashboard Kinect 2.0.13604 (xam.xex, dash.xex) et de tout jeu construit, sans auto-analyse.

Les modules sont chargés tels qu'en mémoire (image produite par tools/xexinfo, la même que celle que Runtime recompile)
à leur adresse de base, en PowerPC:BE:64:A2ALT-32addr (Altivec, adresses 32 bits ; les instructions VMX128 du Xenon ne
sont pas décodées : voir plus bas). L'auto-analyse de Ghidra n'est pas lancée
(lente, et Runtime connaît déjà les fonctions) ; les entrées appliquées viennent, par priorité croissante, de :
  1. Runtime : débuts de fonctions (generated/<module>/codegen.partition.json), nommés sub_XXXXXXXX ;
  2. aides de sauvegarde/restauration des registres (__savegprlr_NN, __restfpr_NN...), lues dans le code généré et
     marquées « inline » (sinon le décompilateur prend r3 pour leur valeur de retour et perd le premier argument) ;
  3. imports (thunks et variables, sortie de xexinfo), nommés sans le préfixe __imp__ ;
  4. exports de XAM (table d'exports du XEX, noms d'après les ordinaux du runtime : runtime/src/kernel/xam/export_table.inc) ;
  5. le fichier de symboles versionné symbols/<version>/<module>.tsv (noms et commentaires de notre analyse).
Aux sub_XXXXXXXX restants, les classes XUI donnent leurs noms (xd_classes.py : Classe_MsgProc, Classe_OnMsg_N...) et
leurs structures ; les chaînes, pointeurs et références de l'image sont posés (xd_image.py).

Un jeu (TitleID, mot du nom ou initiales, comme pour `tools/xd desasm`) va dans un projet à part (work/ghidra/jeux/xdjeux.gpr,
programme <TitleID>.img) : débuts de fonctions du code généré (feuilles comprises) et de .pdata, aides de registres, imports,
rôles D3D/CRT reconnus par d3d_match (analysis.json de la construction ; sous le seuil de confiance : commentaire seul) et
symbols/jeux/<TitleID>.tsv. La structure D3DDevice (registres Xenos nommés, disposition du jeu) et les prototypes des rôles D3D
sont posés : `dev->RB_SURFACE_INFO` au lieu de `param_1 + 0x2880` (tools/ghidra/xd_device.py). De même pour les exécutables du
Dashboard qui lient D3D : dash, avatar, biometric (analyse d3d_match faite à la volée) et xam (profil natif du Guide).

Les instructions vectorielles du Xenon que Ghidra ne connaît pas (VMX128, lvlx…) sont remplacées par des nop dans le
programme (rien n'est exécuté) : la fonction se décompile jusqu'au bout, le calcul vectoriel manque, et le .c le dit en tête.

Sous-commandes :
  entries   <module>                    écrit <travail>/<module>.entries.tsv (sans Ghidra)
  import    <module>                    (re)crée le programme <module>.img du projet et applique les entrées
  apply     <module>                    réapplique les entrées (après modification du fichier de symboles)
  decompile <module> <cible>... [-o D]  C décompilé, un fichier par fonction (cible : 0x819BE610, sub_819BE610 ou un nom)
  classes   <jeu|module> [-o D]         classes C++ enregistrées auprès de XUI (index.md : hiérarchie, taille, vtable,
                                        messages, propriétés et décalage des membres ; sans Ghidra)
  edram     <jeu|module> [--sans-c] [-o D]  fonctions qui écrivent (ou peut-être) les registres EDRAM (index.md, appelants) et leur C
Modules : xam, dash, avatar, biometric, les modules XUI (signin, gamerprofile, createprofile, Guide_AvatarMiniCreator) et NUI (dashnui,
nuihub, nuifirstuse), ou un jeu. Les XEX sont lus dans --data (avant la sous-commande ; dossier de données de l'AppImage, par défaut
~/.local/share/xenondash/2.0.13604.0). Dossier de travail : XD_GHIDRA_WORK, sinon work/ghidra/2.0.13604.0 ; le
projet (xd13604.gpr) et les images restent hors du dépôt : ils contiennent du code Microsoft. Ghidra : GHIDRA_INSTALL_DIR,
sinon /opt/ghidra. Le projet ne doit pas être ouvert dans l'interface de Ghidra pendant une commande (verrou).
"""
import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
import xd_classes  # noqa: E402
import xd_device  # noqa: E402
import xd_image  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
VERSION = "2.0.13604.0"
DASH = os.path.join(ROOT, "dashboards", VERSION)
PROJECT = "xd13604"
GAME_PROJECT = "xdjeux"
GAME = None     # cible (tools/cibles.py) du jeu demandé : projet et dossier de travail à part
LANG = "PowerPC:BE:64:A2ALT-32addr"
D3D_MODULES = ("dash", "avatar", "biometric", "xam")    # ceux qui lient la bibliothèque D3D (xam : la sienne, pour le Guide)
MODULES = {"xam": "xam.xex", "dash": "dash.xex", "avatar": "SystemExtPartition/20352400/AvatarEditor.xex",  # éditeur d'avatar (même D3D que dash.xex)
           "biometric": "SystemExtPartition/20352400/BiometricSetup.xex"}  # Kinect ID (D3D de dash.xex, NUI lié dans le titre)
# Modules XUI recompilés (chargés à la demande à 0x90100000) : XEX dans flash/, code généré dans generated/dash/<module>.
XUI_MODULES = ("signin", "gamerprofile", "createprofile", "Guide_AvatarMiniCreator")
for _m in XUI_MODULES:
    MODULES[_m] = "flash/" + _m.replace("_", ".") + ".xex"
# Modules NUI du Dashboard (SystemExtPartition/20352400, non recompilés) : pas de code généré, les débuts de fonctions viennent de .pdata
# et des motifs d'aides de registres ; imports de dash.xex (par ordinal) nommés dash_ord<N>.
PDATA_MODULES = {"dashnui": "dashnui.xex", "nuihub": "dash.nuihub.xex", "nuifirstuse": "dash.NuiFirstUse.xex"}
for _m, _f in PDATA_MODULES.items():
    MODULES[_m] = "SystemExtPartition/20352400/" + _f
RUNTIME_XAM_EXPORTS = os.path.join(ROOT, "runtime/src/kernel/xam/export_table.inc")
NAME_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
HELPER_RE = re.compile(r"\t// bl? 0x([0-9a-f]+)\n(?:\t[^\n]*\n)?\t(__(?:save|rest)[a-z]+_\d+)\(ctx, base\)")

# priorités des sources de noms
P_REX, P_HELPER, P_IMPORT, P_EXPORT, P_SYMBOLS = range(5)


def main_checkout():
    """Copie de travail principale du dépôt (celle d'un worktree se trouve sous .claude/worktrees/...) ; ROOT sinon."""
    try:
        r = subprocess.run(["git", "-C", ROOT, "rev-parse", "--path-format=absolute", "--git-common-dir"],
                           capture_output=True, text=True, timeout=10)
        if r.returncode == 0 and r.stdout.strip():
            return os.path.dirname(r.stdout.strip())
    except (OSError, subprocess.SubprocessError):
        pass
    return ROOT


def work_dir():
    # Un seul projet pour tous les worktrees, dans work/ de la copie principale : Ghidra refuse un chemin de projet
    # dont un élément commence par « . » (.claude/worktrees/...).
    d = os.environ.get("XD_GHIDRA_WORK") or os.path.join(main_checkout(), "work", "ghidra", "jeux" if GAME else VERSION)
    if any(part.startswith(".") for part in d.split(os.sep) if part):
        sys.exit(f"Ghidra refuse ce chemin de projet (élément commençant par « . ») : {d} ; choisir XD_GHIDRA_WORK")
    os.makedirs(d, exist_ok=True)
    return d


def symbols_path(module):
    return os.path.join(ROOT, "symbols", "jeux" if GAME else VERSION, module + ".tsv")


def find_game(name):
    """Cible d'un jeu construit (TitleID, mot, initiales) ; arrêt avec la liste des jeux si inconnu."""
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import cibles
    try:
        c = cibles.trouve(name)
    except cibles.Introuvable as e:
        sys.exit(str(e))
    if not (c.tid and c.cache and c.xex):
        sys.exit(f"« {name} » : jeu construit avec son XEX requis (`tools/xd jeu` les liste) ; modules du Dashboard : {' '.join(sorted(MODULES))}")
    return c


def role_entries(cache, known, minimum):
    """{adresse: (nom, commentaire)} des rôles d'un jeu : analysis.json (confiance sous `minimum` : nom vide, commentaire seul),
    puis `known` = {rôle: adresse} validés (references.toml, profil natif) que l'analyse n'a pas."""
    try:
        with open(os.path.join(cache, "analysis.json"), encoding="utf-8") as f:
            roles = json.load(f).get("roles", {})
    except (OSError, ValueError):
        roles = {}
    found = [(role, int(v["addr"], 16), v.get("confidence", 0) >= minimum,
              f"score {v.get('score', 0):.2f} ({v.get('family', '?')})") for role, v in roles.items()]
    found += [(role, addr, True, "établi à la main") for role, addr in known.items() if role not in roles]
    out = {}
    for role, addr, sure, why in sorted(found, key=lambda r: r[2]):
        note = f"d3d_match : {'' if sure else 'candidat '}{role}, {why}"
        name, before = out.get(addr, ("", ""))
        out[addr] = (role if sure else name, f"{before} ; {note}" if before else note)
    return out


def generated_starts(gen):
    """Débuts de fonctions du code généré d'un jeu (table de xdgame_init.cpp) : fonctions feuilles comprises, que .pdata
    n'a pas."""
    if callable(gen):
        gen = gen()
    out = set()
    for fn in sorted(os.listdir(gen)) if gen else ():
        if fn.endswith("_init.cpp"):
            with open(os.path.join(gen, fn), encoding="utf-8", errors="replace") as f:
                out.update(int(a, 16) for a in re.findall(r"\{ 0x([0-9A-Fa-f]{8}), \w+ \}", f.read()))
    return sorted(out)


def game_analysis(cache):
    try:
        with open(os.path.join(cache, "analysis.json"), encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def keep_roles(found, established, floor):
    """Rôles de d3d_match gardés pour un module : ceux de confiance `floor` au moins qu'aucune adresse établie ne remplace."""
    return {role: v for role, v in found.items() if role not in established and v["confidence"] >= floor}


def module_analysis(module, xex, img, established):
    """(dossier d'analyse, analyse d3d_match) d'un exécutable du Dashboard, refaite si l'image, d3d_match, une signature ou le
    profil du Guide est plus récent. Un rôle `established` l'emporte sur ce que l'analyse a trouvé ; pour XAM, dont d3d_match
    lit mal la D3D 2099, les candidats sous le seuil sont jetés et la disposition vient du profil natif."""
    import d3d_match
    cache = os.path.join(work_dir(), "d3d", module)
    os.makedirs(cache, exist_ok=True)
    path = os.path.join(cache, "analysis.json")
    sources = [img, __file__, d3d_match.__file__, xd_device.HUD_PROFILE] + [os.path.join(d3d_match.SIGDIR, f) for f in os.listdir(d3d_match.SIGDIR)]
    if not (os.path.exists(path) and os.path.getmtime(path) >= max(map(os.path.getmtime, sources))):
        report = d3d_match.analyze(d3d_match.Image(img, xex=xex), d3d_match.load_signatures(d3d_match.SIGDIR, []))
        report.pop("_raw")
        report["roles"] = keep_roles(report["roles"], established, d3d_match.MIN_CONFIDENCE if module == "xam" else 0)
        if module == "xam":
            report.update(layout=xd_device.hud_profile()[0], offsets={})
        with open(path, "w", encoding="utf-8") as f:
            json.dump(report, f)
    return cache, game_analysis(cache)


def module_roles(module):
    """{rôle: adresse} établis à la main pour un exécutable du Dashboard : references.toml, profil natif du Guide pour XAM."""
    if module == "xam":
        return xd_device.hud_profile()[1]
    import tomllib
    with open(os.path.join(ROOT, "tools/d3d_signatures/references.toml"), "rb") as f:
        families = tomllib.load(f)
    return {role: addr for fam in families.values() if fam.get("cible") == f"{module}@{VERSION.split('.')[2]}"
            for role, addr in fam.get("roles", {}).items()}


def device_rows(analysis, scanned, roles, base_arg):
    """Lignes d'entrées du périphérique : champs de D3DDevice, prototypes des rôles, fonctions dont r3 est le périphérique.
    `roles` = {nom de rôle: adresse} établis ; `scanned` = xd_device.scan."""
    layout, offsets = analysis.get("layout"), analysis.get("offsets", {})
    if not layout:
        return []
    depth = roles.get("SetDepthStencilSurface")
    stored = sorted(scanned.get(depth, {}).get("r4", ()))
    rows = [f"field\t{off:X}\t{name}\t{t}:{n}\t{comment}"
            for off, name, t, n, comment in xd_device.device_fields(layout, offsets, stored[0] if len(stored) == 1 else None)]
    typed = set()
    for role, addr in sorted(roles.items()):
        proto = xd_device.prototype(role, base_arg)
        if proto:
            ret, params = proto
            rows.append(f"proto\t{addr:08X}\t{ret}\t{','.join(':'.join(p) for p in params)}\t")
            typed.add(addr)
    devices = {(roles[r], 3) for r in xd_device.DEVICE_ONLY_ROLES if r in roles}
    for a in xd_device.edram_users(scanned):
        devices |= {(a, r) for r in xd_device.device_registers(scanned[a])}
    rows += [f"dev\t{a:08X}\tr{r}\t\t" for a, r in sorted(devices) if a not in typed]
    return rows


def load_symbols(path):
    """Fichier versionné : adresse<TAB>nom<TAB>commentaire ; nom vide = garder le nom automatique."""
    out = {}
    if not os.path.exists(path):
        return out
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            line = line.rstrip("\n")
            if not line.strip() or line.startswith("#") or line.startswith("adresse\t"):
                continue
            p = line.split("\t")
            try:
                addr = int(p[0], 16)
            except ValueError:
                sys.exit(f"{path}:{n} : adresse illisible « {p[0]} » (colonnes séparées par des tabulations)")
            name = p[1].strip() if len(p) > 1 else ""
            comment = p[2].strip() if len(p) > 2 else ""
            if name and not NAME_RE.match(name):
                sys.exit(f"{path}:{n} : nom invalide « {name} »")
            if addr in out:
                sys.exit(f"{path}:{n} : adresse 0x{addr:08X} en double")
            out[addr] = (name, comment)
    return out


def parse_xexinfo(text):
    info = {"sections": [], "syms": []}
    for line in text.split("\n"):  # pas splitlines() : un nom de section de dash.xex finit par \x0c (« .XBMOVIE\f »)
        p = line.split()
        if not p:
            continue
        if p[0] == "BASE":
            info["base"], info["size"] = int(p[1], 16), int(p[3], 16)
        elif p[0] == "SECT":
            # xexinfo ne borne pas un nom de 8 caractères : il arrive suivi d'un octet voisin (« BINKDATA= »)
            info["sections"].append((p[1][:8], int(p[2], 16), int(p[3], 16), int(p[4].split("=")[1])))
        elif p[0] == "SYM":
            info["syms"].append((int(p[1], 16), p[2]))
    if "base" not in info:
        sys.exit("sortie de xexinfo sans ligne BASE")
    return info


def image(module, data):
    """Image mémoire du module (xexinfo) et ses informations ; refaite si le XEX est plus récent."""
    xex = GAME.xex if GAME else os.path.join(data, MODULES[module])
    if not os.path.isfile(xex):
        sys.exit(f"XEX absent : {xex} (--data : dossier de données de l'AppImage)")
    w = work_dir()
    img, info_path = os.path.join(w, module + ".img"), os.path.join(w, module + ".xexinfo.txt")
    if GAME:    # image déjà décodée par la construction, recopiée sous le nom du programme
        src = GAME.image_path
        if not (os.path.exists(img) and os.path.getmtime(img) >= os.path.getmtime(src)):
            shutil.copy(src, img)
    if not (os.path.exists(img) and os.path.exists(info_path) and os.path.getmtime(img) >= os.path.getmtime(xex)
            and os.path.getmtime(info_path) >= os.path.getmtime(xex)):
        xi = os.path.join(ROOT, "tools/xexinfo/build/xexinfo")
        if not os.access(xi, os.X_OK):
            sys.exit(f"xexinfo absent : {xi} (cmake -S tools/xexinfo -B tools/xexinfo/build && cmake --build tools/xexinfo/build)")
        r = subprocess.run([xi, xex] + ([] if GAME else [img]), capture_output=True, text=True, errors="replace")
        if r.returncode != 0:
            sys.exit(f"xexinfo a échoué : {r.stderr.strip()}")
        with open(info_path, "w") as f:
            f.write(r.stdout)
    with open(info_path) as f:
        return xex, img, parse_xexinfo(f.read())


def xam_exports(xex, img, base):
    """(adresse, nom, genre runtime) des exports de XAM : table pointée par l'en-tête de sécurité du XEX (+0x160)."""
    names = {}
    with open(RUNTIME_XAM_EXPORTS) as f:
        for m in re.finditer(r"XE_EXPORT\(\s*xam\s*,\s*(0x[0-9A-Fa-f]+)\s*,\s*(\w+)\s*,\s*(\w+)", f.read()):
            names[int(m.group(1), 16)] = (m.group(2), m.group(3))
    with open(xex, "rb") as f:
        x = f.read(0x10000)
    with open(img, "rb") as f:
        d = f.read()
    if x[:4] != b"XEX2":
        return []
    sec = struct.unpack(">I", x[0x10:0x14])[0]
    et = struct.unpack(">I", x[sec + 0x160:sec + 0x164])[0]
    if not et:
        return []
    o = et - base
    ibase, count, ordbase = struct.unpack(">III", d[o + 0x20:o + 0x2C])
    out = []
    for i, off in enumerate(struct.unpack(f">{count}I", d[o + 0x2C:o + 0x2C + 4 * count])):
        if off:
            name, kind = names.get(ordbase + i, (f"xam_ordinal_{ordbase + i}", "kFunction"))
            out.append((off + (ibase << 16), name, kind))
    return out


def helpers(gen_dir):
    res = {}
    for fn in sorted(os.listdir(gen_dir)):
        if re.match(r"(dash|avatar|biometric)_recomp\.\d+\.cpp$", fn):
            with open(os.path.join(gen_dir, fn), encoding="utf-8", errors="replace") as f:
                for m in HELPER_RE.finditer(f.read()):
                    res[int(m.group(1), 16)] = m.group(2)
    return res


def pdata_starts(img, info):
    """Débuts de fonctions d'après .pdata (enregistrements de 8 octets : début, drapeaux/longueur)."""
    base = info["base"]
    with open(img, "rb") as f:
        d = f.read()
    out = set()
    for name, va, size, _ in info["sections"]:
        if name == ".pdata":
            for o in range(va - base, va - base + size - 7, 8):
                a, w = struct.unpack(">II", d[o:o + 8])
                if w and base <= a < base + info["size"]:
                    out.add(a)
    return sorted(out)


def pattern_helpers(img, info):
    """Aides de sauvegarde/restauration des registres repérées par leur code (sans code généré) : {adresse d'entrée: nom}."""
    base = info["base"]
    with open(img, "rb") as f:
        d = f.read()
    res = {}
    # (nom, premier mot, mots de fin) : 18 mots (r14..r31 ou f14..f31), le déplacement croît de 8 et le registre de 1
    pats = [("__savegprlr", 0xF9C1FF68, (0x9181FFF8, 0x4E800020)),
            ("__restgprlr", 0xE9C1FF68, (0x8181FFF8, 0x7D8803A6, 0x4E800020)),
            ("__savefpr", 0xD9C1FF70, (0x4E800020,)),
            ("__restfpr", 0xC9C1FF70, (0x4E800020,))]
    for name, w0, tail in pats:
        want = [w0 + i * 0x00200008 for i in range(18)] + list(tail)
        packed = struct.pack(">%dI" % len(want), *want)
        for _, va, size, flags in info["sections"]:
            if not flags & 2:
                continue
            o = d.find(packed, va - base, va - base + size)
            while o >= 0:
                for i in range(18):
                    res[base + o + 4 * i] = f"{name}_{14 + i}"
                o = d.find(packed, o + 4, va - base + size)
    return res


def pe_exports(img, info):
    """Exports nommés d'un module NUI : répertoire d'export de .edata (champs en little-endian dans l'image de xexinfo,
    adresses relatives à la base de l'image, noms relatifs au début de .edata)."""
    base = info["base"]
    with open(img, "rb") as f:
        d = f.read()
    out = []
    for name, va, size, _ in info["sections"]:
        if name == ".edata":
            o = va - base
            nf, nn, af, an, ao = struct.unpack("<5I", d[o + 0x14:o + 0x28])
            funcs = struct.unpack(f"<{nf}I", d[o + af:o + af + 4 * nf])
            for i in range(nn):
                no, od = struct.unpack("<I", d[o + an + 4 * i:o + an + 4 * i + 4])[0], struct.unpack("<H", d[o + ao + 2 * i:o + ao + 2 * i + 2])[0]
                out.append((funcs[od] + base, d[o + no:d.index(b"\0", o + no)].decode()))
    return out


def dash_imports(xex, img, info):
    """{adresse du thunk: (bibliothèque, ordinal)} : un import de fonction = enregistrement variable (type 0, ordinal) suivi du thunk."""
    base = info["base"]
    with open(xex, "rb") as f:
        x = f.read()
    with open(img, "rb") as f:
        d = f.read()
    nhdr = struct.unpack(">I", x[0x14:0x18])[0]
    opt = dict(struct.unpack(">II", x[0x18 + i * 8:0x20 + i * 8]) for i in range(nhdr))
    off = opt.get(0x000103FF)
    if not off:
        return {}
    _, strsz, nlib = struct.unpack(">III", x[off:off + 12])
    names = [n.decode() for n in x[off + 12:off + 12 + strsz].split(b"\0") if n]
    p = off + 12 + strsz
    out = {}
    for _ in range(nlib):
        size = struct.unpack(">I", x[p:p + 4])[0]
        nameidx, nimp = struct.unpack(">HH", x[p + 0x24:p + 0x28])
        addrs = [struct.unpack(">I", x[p + 0x28 + j * 4:p + 0x2C + j * 4])[0] for j in range(nimp)]
        j = 0
        while j < len(addrs):
            rec = struct.unpack("<I", d[addrs[j] - base:addrs[j] - base + 4])[0]
            if rec >> 24 == 0 and j + 1 < len(addrs):
                out[addrs[j + 1]] = (names[nameidx], rec & 0xFFFF)
                j += 2
            else:
                j += 1
        p += size
    return out


def build_entries(module, data):
    xex, img, info = image(module, data)
    base = info["base"]
    pd = GAME is not None or module in PDATA_MODULES     # sans code généré : .pdata et motifs des aides
    if pd:
        gen = None
    elif module in ("avatar", "biometric"):  # autres exécutables (dashboards/2.0.13604.0/{avatar,biometric})
        gen = os.path.join(DASH, module, "generated", module)
    else:
        gen = os.path.join(DASH, "generated", *(("dash", module) if module in XUI_MODULES else (module,)))
    part = os.path.join(gen, "codegen.partition.json") if gen else None
    if not pd and not os.path.exists(part):
        sys.exit(f"code généré absent : {part} (produit par `tools/xd build`)")
    code = [(va, va + size) for _, va, size, flags in info["sections"] if flags & 2]
    E = {}

    def put(a, kind, name, size=0, prio=P_REX):
        cur = E.get(a)
        if cur is None:
            E[a] = {"kind": kind, "name": name, "size": size, "comment": "", "prio": prio}
        elif prio >= cur["prio"]:
            cur.update(name=name, prio=prio)
            if kind != "fn":
                cur.update(kind=kind, size=size)

    if pd:
        starts = set(pdata_starts(img, info))
        if GAME:
            starts.update(a for a in generated_starts(GAME.gen) if any(lo <= a < hi for lo, hi in code))
        for a in sorted(starts):
            put(a, "fn", "sub_%08X" % a)
    else:
        with open(part) as f:
            for k in json.load(f)["assignments"]:
                put(int(k, 16), "fn", "sub_" + k.upper())
    for a, n in (pattern_helpers(img, info) if pd else helpers(gen)).items():
        put(a, "inl", n, prio=P_HELPER)
    for a, n in info["syms"]:
        n = n[len("__imp__"):] if n.startswith("__imp__") else n
        if any(lo <= a < hi for lo, hi in code):
            put(a, "imp", n, 16, P_IMPORT)
        else:
            put(a, "lbl", n, prio=P_IMPORT)
    if module in PDATA_MODULES:
        for a, (lib, o) in dash_imports(xex, img, info).items():
            if lib == "dash.xex":
                put(a, "imp", f"dash_ord{o}", 16, P_IMPORT)
    nexp = 0
    if module in PDATA_MODULES:
        for a, n in pe_exports(img, info):
            put(a, "fn", n, prio=P_EXPORT)
            nexp += 1
    if module == "xam":
        for a, n, kind in xam_exports(xex, img, base):
            put(a, "fn" if kind == "kFunction" else "lbl", n, prio=P_EXPORT)
            nexp += 1
    analysis, roles = None, {}
    if GAME or module in D3D_MODULES:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import d3d_match
        if GAME:
            cache, analysis, established = GAME.cache, game_analysis(GAME.cache), GAME.roles()
        else:
            established = module_roles(module)
            cache, analysis = module_analysis(module, xex, img, established)
        for a, (name, comment) in role_entries(cache, established, d3d_match.MIN_CONFIDENCE).items():
            if not any(lo <= a < hi for lo, hi in code):
                continue
            put(a, "fn", "sub_%08X" % a)
            if name:
                if E[a]["prio"] < P_EXPORT or GAME:    # un export de XAM garde son nom
                    put(a, "fn", name, prio=P_EXPORT)
                roles[name] = a    # gardé même si symbols/ renomme la fonction
                nexp += 1
            E[a]["comment"] = comment
    with open(img, "rb") as f:
        data = f.read()
    # Références, chaînes et classes C++ enregistrées auprès de XUI : rien de propre à un module (xd_image, xd_classes).
    view = xd_image.Image(data, base, info["sections"], [a for a, e in E.items() if e["kind"] in ("fn", "inl", "imp")],
                          [a for a, e in E.items() if e["kind"] == "inl"])
    refs = xd_image.code_references(view)
    classes = xd_classes.recover(view, refs)
    functions, labels = xd_classes.names(classes)
    nclass = 0
    for a, (name, comment) in functions.items():
        cur = E.get(a)
        if cur is None:
            continue
        if name and cur["prio"] == P_REX:    # ne remplace qu'un sub_XXXXXXXX
            cur.update(name=name)
            nclass += 1
        cur["comment"] = cur["comment"] or comment
    for a, name in labels.items():
        if a not in E:
            E[a] = {"kind": "lbl", "name": name, "size": 0, "comment": "", "prio": P_REX}
    syms = load_symbols(symbols_path(module))
    for a, (name, comment) in syms.items():
        cur = E.get(a)
        if cur is None:
            in_code = any(lo <= a < hi for lo, hi in code)
            if in_code:
                print(f"attention : 0x{a:08X} ({name or 'sans nom'}) n'est pas un début de fonction connu de Runtime")
            cur = E[a] = {"kind": "fn" if in_code else "lbl", "name": name or (f"sub_{a:08X}" if in_code else f"d_{a:08X}"),
                          "size": 0, "comment": "", "prio": P_SYMBOLS}
        if name:
            cur.update(name=name, prio=P_SYMBOLS)
        cur["comment"] = comment or cur["comment"]
    # Noms en double (Ghidra refuse deux fonctions de même nom) : le moins prioritaire prend le suffixe _<adresse>.
    by_name = {}
    for a, e in E.items():
        by_name.setdefault(e["name"], []).append(a)
    for name, addrs in by_name.items():
        if len(addrs) > 1:
            addrs.sort(key=lambda a: -E[a]["prio"])
            for a in addrs[1:]:
                E[a]["name"] = f"{name}_{a:08X}"
    extra, game = [], None
    if analysis is not None:
        words_at = xd_device.image_words(data, base)
        starts = sorted(a for a, e in E.items() if e["kind"] in ("fn", "inl", "imp"))
        helpers_at = {a for a, e in E.items() if e["kind"] == "inl"}
        scanned = xd_device.scan(words_at, starts, lambda a: next(hi for lo, hi in code if lo <= a < hi), helpers_at,
                                 analysis.get("layout", {}), xd_device.d3d_block(roles), xd_device.device_functions(roles),
                                 xd_device.read_only(data, base, info["sections"]))
        extra = device_rows(analysis, scanned, roles, analysis.get("draw_indexed_base_arg", True))
        game = {"scanned": scanned, "roles": roles, "names": {a: e["name"] for a, e in E.items() if not e["name"].startswith("sub_")}}
    out = os.path.join(work_dir(), module + ".entries.tsv")
    with open(out, "w", encoding="utf-8") as f:
        f.write(f"# entrées Ghidra de {module} ({GAME.nom if GAME else VERSION}), produites par tools/ghidra/xd_ghidra.py : genre, adresse, nom, taille, commentaire\n")
        for a in sorted(E):
            e = E[a]
            f.write(f"{e['kind']}\t{a:08X}\t{e['name']}\t{e['size'] or ''}\t{e['comment']}\n")
        f.writelines(row + "\n" for row in extra)
        f.writelines(row + "\n" for row in xd_classes.type_rows(classes, functions))
        f.writelines(row + "\n" for row in xd_image.reference_rows(view, refs, xd_image.data_pointers(view),
                                                                 xd_image.string_arguments(view)))
    kinds = {k: sum(1 for e in E.values() if e["kind"] == k) for k in ("fn", "inl", "imp", "lbl")}
    print(f"{module} : base 0x{base:08X}, {kinds['fn']} fonctions, {kinds['inl']} aides inline, {kinds['imp']} thunks d'import, "
          f"{kinds['lbl']} étiquettes, "
          f"{nexp} {'rôles nommés' if GAME else 'exports et rôles'}, {len(classes)} classes XUI ({nclass} fonctions nommées), "
          f"{len(syms)} symboles versionnés -> {out}")
    return img, info, out, game, classes


def headless(args, log_name):
    exe = os.path.join(os.environ.get("GHIDRA_INSTALL_DIR", "/opt/ghidra"), "support", "analyzeHeadless")
    if not os.access(exe, os.X_OK):
        sys.exit(f"Ghidra absent : {exe} (GHIDRA_INSTALL_DIR)")
    w = work_dir()
    log = os.path.join(w, log_name)
    r = subprocess.run([exe, w, GAME_PROJECT if GAME else PROJECT] + args + ["-scriptPath", HERE, "-log", log + ".ghidra"],
                       capture_output=True, text=True)
    out = r.stdout + r.stderr
    with open(log, "w") as f:
        f.write(out)
    for line in out.splitlines():
        if ".java>" in line or "ERROR" in line or "Exception" in line or "locked" in line.lower():
            print(line.strip()[:300])
    if r.returncode != 0:
        sys.exit(f"analyzeHeadless : code {r.returncode} (journal {log})")


def edram(a):
    """Index des fonctions qui écrivent, ou peut-être, les registres EDRAM, puis leur C (le programme doit être importé)."""
    if not (GAME or a.module in D3D_MODULES):
        sys.exit(f"edram : un jeu construit, ou {' '.join(D3D_MODULES)}")
    _, _, _, game, _ = build_entries(a.module, a.data)
    users, maybe = xd_device.edram_users(game["scanned"]), xd_device.edram_maybe(game["scanned"])
    out = os.path.abspath(a.out or os.path.join(work_dir(), "edram", a.module))
    os.makedirs(out, exist_ok=True)
    index = os.path.join(out, "index.md")
    with open(index, "w", encoding="utf-8") as f:
        f.write(xd_device.edram_report(GAME.nom if GAME else a.module, game["scanned"], game["names"], users))
    print(f"{len(users)} fonctions écrivent des registres EDRAM, {len(maybe)} peut-être -> {index}")
    todo = sorted(set(users) | set(maybe))
    if todo and not a.sans_c:
        headless(["-process", a.module + ".img", "-noanalysis", "-readOnly", "-postScript", "XdDecompile.java", out]
                 + [f"{x:08X}" for x in todo], f"edram_{a.module}.log")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--data", default=os.path.expanduser(f"~/.local/share/xenondash/{VERSION}"))
    sp = ap.add_subparsers(dest="cmd", required=True)
    for c in ("entries", "import", "apply"):
        p = sp.add_parser(c)
        p.add_argument("module", help="module du Dashboard, ou jeu")
    p = sp.add_parser("decompile")
    p.add_argument("module", help="module du Dashboard, ou jeu")
    p.add_argument("targets", nargs="+")
    p.add_argument("-o", "--out", default=None)
    p = sp.add_parser("classes")
    p.add_argument("module", help="module du Dashboard, ou jeu")
    p.add_argument("-o", "--out", default=None)
    p = sp.add_parser("edram")
    p.add_argument("module", help="jeu, ou " + " ".join(D3D_MODULES))
    p.add_argument("--sans-c", action="store_true", help="index seul, sans Ghidra")
    p.add_argument("-o", "--out", default=None)
    a = ap.parse_args()
    if a.module not in MODULES:
        global GAME
        GAME = find_game(a.module)
        a.module = GAME.tid

    if a.cmd == "decompile":
        out = os.path.abspath(a.out or os.path.join(work_dir(), "decomp", a.module))
        headless(["-process", a.module + ".img", "-noanalysis", "-readOnly", "-postScript", "XdDecompile.java", out]
                 + a.targets, f"decompile_{a.module}.log")
        return
    if a.cmd == "edram":
        edram(a)
        return
    if a.cmd == "classes":
        found = build_entries(a.module, a.data)[4]
        out = os.path.abspath(a.out or os.path.join(work_dir(), "classes", a.module))
        os.makedirs(out, exist_ok=True)
        index = os.path.join(out, "index.md")
        with open(index, "w", encoding="utf-8") as f:
            f.write(xd_classes.report(GAME.nom if GAME else a.module, found))
        print(f"{len(found)} classes XUI -> {index}")
        return
    img, info, ent, _, _ = build_entries(a.module, a.data)
    if a.cmd == "import":
        headless(["-import", img, "-overwrite", "-loader", "BinaryLoader", "-loader-baseAddr", f"0x{info['base']:08X}",
                  "-loader-blockName", a.module, "-processor", LANG, "-cspec", "default", "-noanalysis",
                  "-postScript", "XdApplySymbols.java", ent], f"import_{a.module}.log")
        print(f"projet : {os.path.join(work_dir(), (GAME_PROJECT if GAME else PROJECT) + '.gpr')} (programme {a.module}.img)")
    elif a.cmd == "apply":
        headless(["-process", a.module + ".img", "-noanalysis", "-postScript", "XdApplySymbols.java", ent],
                 f"apply_{a.module}.log")


if __name__ == "__main__":
    main()
