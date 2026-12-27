#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Boucle automatique de codegen d'un XEX quelconque (reprise de la logique de tools/port_dashboard.py, P2).

`runtime codegen` echoue (ou avertit) quand l'analyse rate des fonctions. Cette boucle les declare une a une dans un fichier
d'overrides genere jusqu'a un codegen propre :
  1. cibles de branchements non resolues (« 0x... from 0x...: b ») -> fonctions ;
  2. fonctions atteintes seulement par pointeur (vtables, callbacks, adresses construites par lis/addi) : tools/find_ptr_funcs.py,
     puis tools/filter_inside.py ecarte celles situees dans une fonction deja generee (continuations de catch, tables SEH) ;
     les tables « IP -> etat » des exceptions C++ ne comptent pas comme pointeurs (without_eh_state_maps) ;
  3. continuations de funclets (« Unresolved b target T from S » ou « Unresolved conditional branch to T from S » avec T dans une
     fonction generee) -> fonction jusqu'au 1er blr/b ; les blocs que ces fonctions atteignent a leur tour sont declares dans la meme
     passe (close_continuations : balayage des branchements), sans quoi chaque niveau de la cascade coutait une passe entiere ;
  4. setjmp/longjmp du CRT : adresses donnees par le matcher de signatures (d3d_match.py), ecrites en tete du fichier.
Avant la 1re passe, tools/func_discover.py declare les fonctions feuilles atteintes seulement par pointeur (donnees, lis/addi) dont le
debut est plausible ; si le codegen echoue sans cible exploitable, ces candidats sont retires par paliers (data-in, code, puis tous) et
la passe est refaite : un faux positif ne peut pas bloquer la boucle. L'etape 2 peut reproposer un candidat retire : celui que l'erreur
nommait est ecarte pour de bon, ceux d'un palier (sains pour la plupart) reviennent une fois et sont ecartes si la panne revient. L'etat de la boucle est memorise (state_path) : une relance
apres l'ajout d'une fonction decouverte a l'execution ne coute qu'une passe (runtime ne reecrit que les fichiers qui changent).
Les imports sans thunk et les ordinaux inconnus sont traites par le runtime (runtime/) et par les stubs generes a la compilation
(`write_auto_stubs`). Aucune dependance a port_dashboard.py (ses fonctions sont couplees a son contexte) : ce module est le
pendant generique, a factoriser dans l'autre sens plus tard.
"""
import copy
import json
import os
import re
import struct
import subprocess
import sys
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
ADDR = r"0x([0-9A-Fa-f]{8})"


def _read(path):
    with open(path) as f:
        return f.read()


def _write(path, text):
    with open(path, "w") as f:
        f.write(text)


class CodegenError(Exception):
    def __init__(self, msg, details=None):
        super().__init__(msg)
        self.details = details or {}    # passe, adresse, derniers rejets : ecrits dans failure.json par recipe_build


def write_overrides(path, unresolved, ptr, cont, setjmp=None, longjmp=None, extra=None, rtcrt=None):
    lines = ["# Corrections AUTOMATIQUES de l'analyse (tools/codegen_loop.py), regenerees a chaque construction.", ""]
    if setjmp:
        lines.append(f"setjmp_address = 0x{setjmp:08X}")
    if longjmp:
        lines.append(f"longjmp_address = 0x{longjmp:08X}")
    if rtcrt:   # fonctions du jeu remplacees par celles du runtime (fibres XAPI... : detectees par d3d_match.py)
        lines += ["", "[rtcrt]"] + [f"{k} = 0x{a:08X}" for k, a in sorted(rtcrt.items(), key=lambda kv: kv[1])]
    # une adresse ne figure qu'une fois (TOML) : continuation > cible non resolue > pointeur
    extra = extra or {}
    cont = {a: v for a, v in cont.items() if a not in extra}
    unresolved = {a: v for a, v in unresolved.items() if a not in cont and a not in extra}
    ptr = {a: v for a, v in ptr.items() if a not in extra}
    ptr = {a: v for a, v in ptr.items() if a not in cont and a not in unresolved}
    lines += ["", "[functions]", "# cibles de branchements que l'analyse n'a rattachees a aucune fonction"]
    for a, src in sorted(unresolved.items()):
        lines.append(f"0x{a:08X} = {{}}  # branche depuis 0x{src:08X}")
    lines.append("# fonctions atteintes par pointeur ou dont l'adresse est construite par lis/addi")
    for a, ref in sorted(ptr.items()):
        lines.append(f"0x{a:08X} = {{}}  # ref 0x{ref:08X}")
    lines.append("# fonctions declarees par l'utilisateur ou decouvertes a l'execution (missing_functions.toml, bootstrap)")
    for a, raw in sorted(extra.items()):
        lines.append(f"0x{a:08X} = {raw}")
    lines.append("# continuations de funclets (finally/catch)")
    for a, (end, src) in sorted(cont.items()):
        lines.append(f"0x{a:08X} = {{ end = 0x{end:08X} }}  # continuation depuis 0x{src:08X}")
    with open(path, "w") as f:
        f.write("\n".join(lines) + "\n")


def block_end(data, base, start):
    a = start
    for _ in range(512):
        off = a - base
        w = struct.unpack(">I", data[off:off + 4])[0]
        a += 4
        if w in (0x4E800020, 0x4E800420) or ((w >> 26) == 18 and not (w & 1)):
            return a
    return a


def without_eh_state_maps(image):
    """(octets de l'image avec les tables « IP -> etat » des exceptions C++ mises a zero, nombre de mots effaces).
    FuncInfo MSVC (magie 0x1993052x) : +20 nombre d'entrees, +24 table {ip, etat}. Ces ip sont des adresses situees au milieu
    d'une fonction de .pdata, apres un « b » : prises pour des pointeurs de fonction, elles la coupaient en deux, et les
    branchements arriere devenaient des RT_FATAL (editeur d'avatar : 920E7EF0 -> 920E7EC0). Seuls ces mots sont effaces : une
    vraie reference a la meme adresse, ailleurs, reste vue."""
    d, base = image.data, image.base
    va, vs = image.sections.get(".rdata", (0, 0))
    out, n = bytearray(d), 0
    for m in re.finditer(rb"\x19\x93\x05[\x20-\x22]", d[va:va + vs]):
        o = va + m.start()
        if o & 3 or o + 28 > len(d):
            continue
        count, table = struct.unpack(">II", d[o + 20:o + 28])
        t = table - base
        if not (0 < count < 0x1000 and not table & 3 and va <= t <= va + vs - 8 * count and t + 8 * count <= len(d)):
            continue
        for k in range(t, t + 8 * count, 8):
            out[k:k + 4] = bytes(4)
            n += 1
    return bytes(out), n


def run_loop(runtime, runtime_lib, proj, manifest, gen_dir, init_name, image, overrides, log_dir, setjmp=None, longjmp=None,
             max_iter=14, log=print, tick=None, extra=None, seeds=None, rtcrt=None, state_path=None, discover=True):
    """image : tools/d3d_match.Image. Renvoie un dict de statistiques ; leve CodegenError si pas de convergence."""
    import func_discover
    # libstdc++ embarquee (AppImage sur SteamOS : XD_COMPAT_LIBS) en tete, puis l'environnement herite
    env = dict(os.environ, LD_LIBRARY_PATH=":".join(p for p in (os.environ.get("XD_COMPAT_LIBS"), runtime_lib,
                                                                os.environ.get("LD_LIBRARY_PATH")) if p))
    extra = dict(extra or {})
    rtcrt = dict(rtcrt or {})
    extra = {a: v for a, v in extra.items() if a not in rtcrt.values()}
    # copie de l'image lue par les deux recherches de pointeurs (decouverte statique, find_ptr_funcs)
    scan_data, n_eh = without_eh_state_maps(image)
    scan_image, scan_path = image, image.path
    if n_eh:
        scan_image = copy.copy(image)
        scan_image.data = scan_data
        scan_path = os.path.join(log_dir, "image_sans_etats.bin")
        with open(scan_path, "wb") as f:
            f.write(scan_data)
        log(f"  tables d'etats des exceptions C++ : {n_eh} adresses ignorees")
    unresolved, ptr, cont = {}, dict(seeds or {}), {}     # seeds : fonctions imposees (crochets) declarees des la 1re passe
    static, dropped = {}, []
    banned, returned = set(), set()     # candidats ecartes pour de bon ; candidats retires puis reproposes a la derniere passe
    resumed = False
    if state_path and os.path.isfile(state_path):         # reprise : etat d'une boucle precedente sur la meme image
        try:
            st = json.loads(_read(state_path))
            unresolved = {int(k): v for k, v in st["unresolved"].items()}
            ptr.update({int(k): v for k, v in st["ptr"].items()})
            cont = {int(k): tuple(v) for k, v in st["cont"].items()}
            static = {int(k): v for k, v in st["static"].items()}
            dropped = st.get("dropped", [])
            banned = set(st.get("banned", []))
            resumed = True
            log(f"  reprise de la boucle : {len(unresolved)} cibles, {len(ptr)} par pointeur, {len(cont)} continuations")
        except (ValueError, KeyError):
            pass
    if discover and not resumed:
        taken = set(extra) | set(rtcrt.values()) | {a for a in (setjmp, longjmp) if a}
        kinds = set((os.environ.get("XD_DISCOVER_KINDS") or "data,code,data-in").split(","))     # essais : restreindre les natures
        found = {a: v for a, v in func_discover.discover(scan_image).items() if a not in ptr and a not in taken and v[0] in kinds}
        static = {a: k for a, (k, _) in found.items()}
        ptr.update({a: r for a, (_, r) in found.items()})
        log(f"  decouverte statique : {len(found)} fonctions hors .pdata declarees ("
            + ", ".join(f"{k} {sum(1 for x in static.values() if x == k)}" for k in sorted(set(static.values()))) + ")")

    def save_state():
        if state_path:
            with open(state_path, "w") as f:
                json.dump({"unresolved": unresolved, "ptr": ptr, "cont": cont, "static": static, "dropped": dropped,
                           "banned": sorted(banned)}, f)

    def write():
        write_overrides(overrides, unresolved, ptr, cont, setjmp, longjmp, extra, rtcrt)
    write()
    secs = image.sections
    ts, te = func_discover.code_range(image)     # .text et les sections executables qui la suivent
    ranges = []
    for nm in (".rdata", ".data"):
        if nm in secs:
            s, sz = secs[nm]
            ranges.append(f"{s + image.base:X}:{s + image.base + sz:X}")
    final_warn = ""
    rejects = []     # journal des rejets de candidats statiques : {"pass", "kind", "count", "addresses"}

    def fail_details(it, out):
        named = [f"0x{int(x, 16):08X}" for x in re.findall(ADDR, out)][:10]
        return {"pass": it, "max_iter": max_iter, "address": named[0] if named else None, "named_addresses": named,
                "last_rejects": rejects[-10:], "error_tail": out.splitlines()[-20:]}
    out = ""
    for it in range(1, max_iter + 1):
        lp = os.path.join(log_dir, f"codegen{it}.log")
        t0 = time.time()
        p = subprocess.run([runtime, "--force", "codegen", manifest], cwd=proj, env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, errors="replace")
        out = p.stdout
        _write(lp, out)
        log(f"codegen #{it} : code {p.returncode} ({time.time() - t0:.0f} s)")
        if tick:
            tick(it, max_iter)
        if p.returncode != 0:
            new = {}
            for m in re.finditer(rf"^\s+{ADDR} from {ADDR}: b ", out, re.M):
                t, s = int(m.group(1), 16), int(m.group(2), 16)
                if t not in unresolved and t not in cont:
                    new.setdefault(t, s)
            if not new:
                # rejet automatique des candidats statiques : d'abord ceux que l'erreur nomme, puis ceux que l'etape 2 vient de
                # ramener (la passe precedente reussissait sans eux), puis par paliers de confiance
                named = {int(x, 16) for x in re.findall(ADDR, out)}
                drop = sorted(a for a in set(static) | returned if a in named) or sorted(returned)
                banned.update(drop)
                returned = set()
                if not drop:
                    bisect = bool(os.environ.get("XD_CODEGEN_BISECT"))    # optionnel : voir docs/jeux.md
                    for kind in ("data-in", "code", "data"):
                        drop = sorted(a for a, k in static.items() if k == kind)
                        if drop:
                            if bisect and len(drop) > 1:
                                # bisection : seule la moitie de la nature est retiree a chaque echec (le fautif est retrouve en
                                # quelques passes au lieu de perdre toute la nature) ; les rejets sont consignes dans `rejects`
                                drop = drop[:(len(drop) + 1) // 2]
                                log(f"  bisection ({kind}) : {len(drop)} candidat(s) sur {sum(1 for k in static.values() if k == kind)}")
                            break
                if not drop:
                    raise CodegenError("codegen en echec sans cible non resolue exploitable :\n" + "\n".join(out.splitlines()[-20:]),
                                       fail_details(it, out))
                rejects.append({"pass": it, "named": bool(named), "count": len(drop), "addresses": [f"0x{a:08X}" for a in drop[:20]]})
                for a in drop:
                    static.pop(a, None)
                    ptr.pop(a, None)
                dropped += drop
                log(f"  codegen en echec : {len(drop)} candidat(s) statique(s) retire(s), nouvelle passe")
                write()
                continue
            unresolved.update(new)
            log(f"  {len(new)} cible(s) non resolue(s) ajoutee(s)")
            write()
            continue
        final_warn = "\n".join(l for l in out.splitlines() if l.startswith("Unresolved"))
        init = os.path.join(gen_dir, init_name)
        text_lo, text_hi = ts, te
        # les branchements conditionnels non resolus ne sont signales qu'avec un prefixe de journal : non ramasses, ils restaient
        # des RT_FATAL dans le jeu construit (Kinect Adventures! : 4 sites)
        targets = {int(m.group(1), 16): int(m.group(2), 16)
                   for m in re.finditer(rf"Unresolved (?:b target|conditional branch to) {ADDR} from {ADDR}", out)}
        known = {int(a, 16) for a in re.findall(r"\{ 0x([0-9A-F]{8}), ", _read(init))}
        known |= set(unresolved) | set(ptr) | set(cont) | set(extra) | set(rtcrt.values())
        newc = close_continuations(image.data, image.base, targets, known, text_lo, text_hi)
        new = {}
        # Defaut : outils pointeurs a chaque passe (sortie identique a l'octet a l'ancien ordre, Crackdown + KA 15/12).
        # XD_CODEGEN_PTR_LAST=1 : seulement a la derniere passe (−21 s sur KA, outils sans resultat) ; ⚠ un candidat trouve apres des
        # continuations arrive une passe plus tard (Crackdown : 3 passes, 17 fonctions changent de fichier, sortie non identique).
        if not (newc and os.environ.get("XD_CODEGEN_PTR_LAST")):
            cand = subprocess.run([sys.executable, "-I", os.path.join(TOOLS, "find_ptr_funcs.py"), scan_path, f"{image.base:X}", init,
                                   f"{ts:X}", f"{te:X}"] + ranges, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True).stdout
            cpath = os.path.join(log_dir, "ptr_candidates.toml")
            _write(cpath, cand)
            kept = subprocess.run([sys.executable, "-I", os.path.join(TOOLS, "filter_inside.py"), gen_dir, cpath],
                                  stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True).stdout
            new = {}
            for line in kept.splitlines():
                m = re.match(r"0x([0-9A-F]{8}) = \{\}\s+# ref 0x([0-9A-F]{8})", line)
                if m and int(m.group(1), 16) not in unresolved and int(m.group(1), 16) not in ptr \
                        and int(m.group(1), 16) not in cont and int(m.group(1), 16) not in banned:
                    new[int(m.group(1), 16)] = int(m.group(2), 16)
            # candidats dont la reference est un POINTEUR DE DONNEES (vtable, table de rappels) : fonctions meme situes dans une fonction
            # generee (blocs partages, queues communes) ; mesure sur Skate : 26 vrais pour 2 faux. Les refs lis/addi du code restent filtrees
            # (1045 faux pour 70 vrais).
            for line in cand.splitlines():
                m = re.match(r"0x([0-9A-F]{8}) = \{\}\s+# ref 0x([0-9A-F]{8})", line)
                if m:
                    a_, r_ = int(m.group(1), 16), int(m.group(2), 16)
                    if not (text_lo <= r_ < text_hi) and a_ not in unresolved and a_ not in ptr and a_ not in cont and a_ not in extra \
                            and a_ not in banned:
                        new.setdefault(a_, r_)
        log(f"  fonctions par pointeur : {len(new)} nouvelles ; continuations : {len(newc)}")
        if not new and not newc:
            n_fn = len(re.findall(r"\{ 0x[0-9A-F]{8}, sub_", _read(init)))
            save_state()
            return {"iterations": it, "functions": n_fn, "unresolved": len(unresolved), "pointer": len(ptr),
                    "continuations": len(cont), "static": len(static), "static_dropped": len(dropped),
                    "resumed": resumed, "residual_warnings": final_warn.splitlines()[:20]}
        returned = set(new) & set(dropped)
        ptr.update(new)
        cont.update(newc)
        write()
    raise CodegenError(f"codegen : pas de convergence en {max_iter} iterations", fail_details(max_iter, out))


def branch_target(word, addr):
    """Cible d'un b/bc sans lien (LK=0) place en `addr`, ou None."""
    op = word >> 26
    if op not in (16, 18) or word & 1:
        return None
    mask, sign = (0x3FFFFFC, 1 << 25) if op == 18 else (0xFFFC, 1 << 15)
    d = word & mask
    if d & sign:
        d -= sign << 1
    return (d if word & 2 else addr + d) & 0xFFFFFFFF


def close_continuations(data, base, targets, known, text_lo, text_hi):
    """targets : {cible: origine} non resolues ; known : debuts de fonction deja declares. Renvoie {cible: (fin, origine)} pour ces
    cibles et pour toutes celles que leurs blocs atteignent hors d'eux-memes : le codegen les signalerait une passe plus tard."""
    out, todo = {}, sorted(targets.items(), reverse=True)
    while todo:
        t, src = todo.pop()
        if t in out or t in known or not text_lo <= t < text_hi or t & 3:
            continue
        end = block_end(data, base, t)
        out[t] = (end, src)
        for a in range(t, end, 4):
            off = a - base
            dest = branch_target(struct.unpack(">I", data[off:off + 4])[0], a)
            if dest is not None and not t <= dest < end:
                todo.append((dest, a))
    return out


def write_auto_stubs(path, symbols):
    """Stubs retournant 0 pour les imports du XEX sans implementation (thunks « sub_XXXXXXXX » = ordinaux inconnus)."""
    with open(path, "w") as f:
        f.write("// Genere par tools/codegen_loop.py : imports du XEX sans implementation dans le runtime (ordinaux inconnus).\n"
                "// Stubs retournant 0 ; a remplacer par une vraie implementation si le jeu les utilise.\n"
                "#include <runtime/hook.h>\n#include <runtime/types.h>\n\n")
        for s in symbols:
            f.write(f"RT_STUB_RETURN({s}, 0)\n")
