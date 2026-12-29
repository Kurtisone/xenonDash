#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Désassemble et situe du code invité : `tools/xd desasm <cible> <quoi>...`

  cible  module du Dashboard (`dash`, `xam`, `hud@17559`...), jeu (TitleID ou partie du nom), fichier .xex/.bin ;
         `13604` : module trouvé d'après l'adresse (pile gdb)
  quoi   adresse n'importe où dans une fonction (82001234, 0x..., sub_82001234), rôle D3D (`Resolve`), nom connu (symbols/, import),
         plage 82001234-82001300, méthode virtuelle 820CBD88[124] (fonction pointée par ce mot de l'image),
         ou "texte" entre guillemets (chaîne ASCII ou UTF-16 de l'image et qui s'en sert)

Sans option : identité (bornes, nom, rôle, fichier C++ généré, appelants, appelés) puis désassemblage annoté.
  --ou   identité seule, une ligne par adresse      --qui  toutes les références (appels, pointeurs, lis/addi)
  --cpp  C++ généré au lieu du désassemblage        --vs cible:quoi  différences avec une autre fonction, décalages compris
"""
import bisect
import difflib
import functools
import glob
import os
import re
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cibles  # noqa: E402
import d3d_match as m  # noqa: E402

CHARGE = {14, 32, 34, 36, 38, 40, 42, 44, 46, 48, 50, 52, 54}     # addi et accès mémoire à décalage de 16 bits
ECRIT_RT = (14, 32, 34, 40, 42)


def signe16(v):
    return v - 0x10000 if v & 0x8000 else v


@functools.lru_cache(maxsize=None)
def exports():
    """{(bibliothèque, ordinal): nom} des tables d'export du runtime."""
    out = {}
    base = os.path.join(cibles.RACINE, "runtime", "src", "kernel")
    for lib, f in (("xboxkrnl", "xboxkrnl/export_table.inc"), ("xam", "xam/export_table.inc"), ("xbdm", "xbdm/export_table.inc")):
        try:
            t = open(os.path.join(base, f), encoding="utf-8").read()
        except OSError:
            continue
        for o, n in re.findall(r"XE_EXPORT\(\w+,\s*(0x[0-9A-Fa-f]+),\s*(\w+)", t):
            out[lib, int(o, 16)] = n
    return out


class Code:
    """Fonctions, noms et références d'une cible."""

    def __init__(self, cible):
        self.cible, self.img = cible, cible.img
        self.noms, self.debuts = {}, set(self.img.fstarts)
        for a, (lib, o) in self.img.thunks.items():
            self.noms[a] = exports().get((lib.split(".")[0], o), f"{lib}#{o}")
        if cible.gen:
            for f in glob.glob(os.path.join(cible.gen, "*_init.cpp")):
                for a, n in re.findall(r"\{ *0x([0-9A-Fa-f]{8}), *(\w+)", open(f, encoding="utf-8", errors="replace").read()):
                    a = int(a, 16)
                    self.debuts.add(a)
                    if not n.startswith("sub_"):
                        self.noms[a] = n.removeprefix("__imp__")
        self.noms.update(symboles(cible))
        self.roles = {a: r for r, a in cible.roles().items()}
        self.tri = sorted(self.debuts)

    def nom(self, a):
        return self.noms.get(a) or self.roles.get(a) or self.sauvegarde(a) or (f"sub_{a:08X}" if a in self.debuts else f"loc_{a:08X}")

    def sauvegarde(self, a):
        """__savegprlr_N / __restgprlr_N reconnus à leur première instruction (std/ld rN, -8*(33-N)(r1)) : images sans code généré."""
        o = a - self.img.base
        w = struct.unpack(">I", self.img.data[o:o + 4])[0] if 0 <= o < len(self.img.data) - 4 else 0
        rt = w >> 21 & 31
        if w >> 26 in (58, 62) and w >> 16 & 31 == 1 and rt >= 14 and signe16(w & 0xFFFC) == -8 * (33 - rt) and a not in self.img.flen:
            return f"__{'save' if w >> 26 == 62 else 'rest'}gprlr_{rt}"

    def fonction(self, a):
        """(début, fin, source) : .pdata, sinon table du code généré (jusqu'à la suivante), sinon (a, None)."""
        f = self.img.func_of(a)
        if f:
            return f[0], f[0] + f[1], ".pdata"
        i = bisect.bisect_right(self.tri, a) - 1
        if i >= 0 and self.img.base + self.img.text_lo <= a:
            d = self.tri[i]
            suite = self.tri[i + 1] if i + 1 < len(self.tri) else d + 0x1000
            fin = min(suite, self.fin_estimee(d)) if d == a or d not in self.img.flen else suite
            if a < suite and d not in self.img.flen:
                return d, max(fin, a + 4), "hors .pdata, fin estimée"
        return a, None, "aucune fonction connue"

    def fin_estimee(self, d, maxi=0x400):
        """Fin d'une fonction absente de .pdata : premier blr/bctr/b sans condition qu'aucun saut conditionnel déjà vu ne dépasse."""
        loin, maxi = d, max(0, min(maxi, (len(self.img.data) - (d - self.img.base)) // 4))      # imports en fin d'image : moins de 4 Ko derrière
        for k, w in enumerate(self.img.words(d, maxi)):
            a = d + 4 * k
            if w >> 26 == 16 and not w & 1:
                loin = max(loin, a + signe16(w & 0xFFFC))
            elif w >> 26 == 18 and not w & 1 and a < (t := m.branch_target(a, w)) < a + 0x400 and t not in self.debuts and loin > a:
                loin = max(loin, t)     # saut par-dessus une autre branche de la même fonction
            elif (w in (0x4E800020, 0x4E800420) or w >> 26 == 18 and not w & 1) and loin <= a:
                return a + 4
        return d + 4 * maxi

    def table(self, a):
        """« table 820CBD88[124] » si le mot `a` est dans une suite de pointeurs de code."""
        def code(x):
            o = x - self.img.base
            v = struct.unpack(">I", self.img.data[o:o + 4])[0] if 0 <= o < len(self.img.data) - 4 else 0
            return v % 4 == 0 and self.img.text_lo <= v - self.img.base < self.img.text_lo + 4 * len(self.img.text_words)
        d = a
        while code(d - 4) and not self.charges(d):     # début : première adresse formée par du code (constructeur)
            d -= 4
        return f"{d:08X}[{a - d}]" if d != a or code(a + 4) else ""

    @functools.cached_property
    def branches(self):
        """[(adresse, cible, lien)] : tous les b/bl de .text."""
        base = self.img.base + self.img.text_lo
        return [(base + 4 * i, m.branch_target(base + 4 * i, w), w & 1) for i, w in enumerate(self.img.text_words) if w >> 26 == 18]

    def appelants(self, a):
        d = self.fonction(a)
        dedans = range(d[0], d[1] or d[0] + 4)
        return [(s, bool(lien)) for s, t, lien in self.branches if t == a and (lien or s not in dedans)]

    def appeles(self, d, fin):
        vus = {}
        for k, w in enumerate(self.img.words(d, (fin - d) // 4)):
            if w >> 26 == 18:
                t = m.branch_target(d + 4 * k, w)
                if w & 1 or not d <= t < fin:
                    vus.setdefault(t, 0)
                    vus[t] += 1
        return vus

    def pointeurs(self, a):
        """Adresses des mots de l'image qui valent `a` (tables virtuelles, tableaux de fonctions) ; .pdata écartée."""
        d, motif, out = self.img.data, struct.pack(">I", a), []
        va, vs = self.img.sections.get(".pdata", (0, 0))
        i = d.find(motif)
        while i >= 0:
            if not i % 4 and not va <= i < va + vs:
                out.append(self.img.base + i)
            i = d.find(motif, i + 1)
        return out

    @functools.cached_property
    def lis(self):
        """{moitié haute: [indice de l'instruction]} des lis de .text."""
        out = {}
        for i, w in enumerate(self.img.text_words):
            if w & 0xFC1F0000 == 0x3C000000:
                out.setdefault(w & 0xFFFF, []).append(i)
        return out

    def charges(self, a):
        """Instructions qui forment l'adresse `a` par lis + addi/ori ou accès à décalage (24 instructions au plus après le lis)."""
        haut_s, bas = ((a + 0x8000) >> 16) & 0xFFFF, a & 0xFFFF
        haut_o, mots, base, out = a >> 16, self.img.text_words, self.img.base + self.img.text_lo, []
        for i in sorted(set(self.lis.get(haut_s, []) + self.lis.get(haut_o, []))):
            r, h = mots[i] >> 21 & 31, mots[i] & 0xFFFF
            for k in range(i + 1, min(i + 25, len(mots))):
                x = mots[k]
                op, rt, ra = x >> 26, x >> 21 & 31, x >> 16 & 31
                if x & 0xFFFF == bas and ((h == haut_s and op in CHARGE and ra == r) or (h == haut_o and op == 24 and rt == r)):
                    out.append(base + 4 * k)
                if (op in ECRIT_RT or op == 15) and rt == r:
                    break
        return out

    def chaines(self, texte):
        """Adresses des chaînes de l'image contenant `texte` (début de chaîne), ASCII puis UTF-16."""
        d, out = self.img.data, []
        for motif, pas in ((texte.encode("latin1", "replace"), 1), (texte.encode("utf-16-be"), 2)):
            i = d.find(motif)
            while i >= 0 and len(out) < 50:
                j = i
                while j >= pas and any(d[j - pas:j]) and (d[j - 1] if pas == 1 else d[j - 1] if not d[j - 2] else 0) in range(32, 127):
                    j -= pas
                out.append(self.img.base + j)
                i = d.find(motif, i + len(motif))
        return out

    def texte_a(self, a):
        o = a - self.img.base
        if not 0 <= o < len(self.img.data) - 4:
            return ""
        s = self.img.data[o:o + 160]
        e = s.find(b"\0")
        if e >= 4 and all(32 <= c < 127 for c in s[:e]):
            return '"' + s[:e].decode() + '"'
        w = ""
        for i in range(0, len(s) - 1, 2):
            c = s[i] << 8 | s[i + 1]
            if not c:
                break
            if not 32 <= c < 127:
                return ""
            w += chr(c)
        return f'L"{w}"' if len(w) >= 3 else ""

    def situe(self, a):
        """« sub_X+0x12 (Rôle) » d'une adresse quelconque."""
        d, fin, _ = self.fonction(a)
        if fin is None:
            return self.nom(a)
        r = self.roles.get(d)
        n = self.noms.get(d) or f"sub_{d:08X}"
        return n + (f"+0x{a - d:X}" if a != d else "") + (f" [{r}]" if r and r != n else "")

    @functools.lru_cache(maxsize=None)
    def genere(self, d):
        """(fichier, ligne) du C++ généré de la fonction, ou None."""
        if not self.cible.gen:
            return None
        fs = glob.glob(os.path.join(self.cible.gen, "*_recomp.*.cpp"))
        r = subprocess.run(["grep", "-nF", "-m1", "-H", f"DEFINE_RT_FUNC(sub_{d:08X})"] + fs, capture_output=True, text=True)
        p = r.stdout.split("\n")[0].split(":")
        return (p[0], int(p[1])) if len(p) > 2 else None


def symboles(cible):
    """Noms posés par nos analyses : symbols/<version>/<module>.tsv et projet Ghidra (tools/re/function_inventory.py)."""
    if cible.version != "13604":
        return {}
    sys.path.insert(0, os.path.join(cibles.RACINE, "tools", "re"))
    import function_inventory
    return {int(a, 16): n for a, n in function_inventory.load_names(cibles.VERSION, cible.module).items() if re.fullmatch(r"[0-9a-f]{8}", a)}


def llvm_mc(octets):
    r = subprocess.run(["llvm-mc", "--disassemble", "-triple=powerpc64-unknown-linux-gnu", "-mcpu=pwr7", "-ppc-asm-full-reg-names"],
                       input=" ".join(f"0x{b:02x}" for b in octets), capture_output=True, text=True)
    return [re.sub(r"\s+", " ", ln.strip()) for ln in r.stdout.splitlines() if ln.startswith("\t") and not ln.strip().startswith(".")]


def asm(mots):
    """Texte de chaque instruction ; un mot refusé par llvm-mc (VMX128) devient `.long`, trouvé par dichotomie."""
    out = [f".long 0x{w:08x}" for w in mots]

    def remplit(i, n):
        t = llvm_mc(b"".join(struct.pack(">I", w) for w in mots[i:i + n]))
        if len(t) == n:
            out[i:i + n] = t
        elif n > 1:
            remplit(i, n // 2)
            remplit(i + n // 2, n - n // 2)

    for i in range(0, len(mots), 256):
        remplit(i, min(256, len(mots) - i))
    return out


# `or rN,rN,rN` = indication au processeur Xenon, que llvm-mc écrit `mr` (noms de runtime/thirdparty/disasm/ppc-dis.c)
INDICATIONS = {0x7C210B78: "cctpl ; priorité basse", 0x7C421378: "cctpm ; priorité normale", 0x7C631B78: "cctph ; priorité haute",
               0x7F9CE378: "db8cyc ; délai", 0x7FBDEB78: "db10cyc ; délai", 0x7FDEF378: "db12cyc ; délai", 0x7FFFFB78: "db16cyc ; attente active ou délai"}


def saut(w):
    """Mnémonique d'un branchement conditionnel (BO, BI) : beq, bne cr6, bdnz..."""
    bo, bi = w >> 21 & 31, w >> 16 & 31
    if bo & 4 and bo & 16:
        n = "b"
    elif bo & 16:
        n = "bdz" if bo & 2 else "bdnz"
    elif bo & 4:
        n = (("bge", "ble", "bne", "bns"), ("blt", "bgt", "beq", "bso"))[bo >> 3 & 1][bi & 3]
    else:
        return f"bc {bo}, {bi},"
    return n + ("l" if w & 1 else "") + (f" cr{bi >> 2}," if bi >> 2 and bo & 4 else "")


def lignes(code, d, fin):
    """[(adresse, texte annoté)] : cibles nommées, adresses formées par lis + addi/ori/accès, chaînes pointées."""
    mots, haut, out = code.img.words(d, (fin - d) // 4), {}, []
    for k, (w, t) in enumerate(zip(mots, asm(mots))):
        a, op, rt, ra, imm, note = d + 4 * k, w >> 26, w >> 21 & 31, w >> 16 & 31, w & 0xFFFF, ""
        if a in code.debuts:
            haut = {}
        v = None
        if op == 18:
            c = m.branch_target(a, w)
            t = ("bl " if w & 1 else "b ") + code.nom(c) + (f" [{code.roles[c]}]" if c in code.noms and c in code.roles else "")
        elif op == 16:
            t = f"{saut(w)} loc_{a + signe16(w & 0xFFFC):08X}"
        elif w in INDICATIONS:
            t = INDICATIONS[w]
        elif op == 15 and ra == 0:
            haut[rt] = imm << 16
        elif op == 24 and rt in haut:
            v = haut[rt] | imm
        elif op in CHARGE and ra in haut:
            v = haut[ra] + signe16(imm) & 0xFFFFFFFF
        if v is not None:
            note = f" ; {v:#x} {code.noms.get(v) or code.texte_a(v)}".rstrip()
        if (op == 15 and ra) or (op in ECRIT_RT and rt in haut and op != 15):
            haut.pop(rt, None)
        out.append((a, t + note))
    return out


def resout(code, quoi):
    """(début, fin ou None) demandés par un argument."""
    x = re.fullmatch(r"(?:0x)?([0-9A-Fa-f]{8})\[(\d+|0x[0-9A-Fa-f]+)\]", quoi)
    if x:
        o = int(x[1], 16) + int(x[2], 0) - code.img.base
        if not 0 <= o < len(code.img.data) - 4:
            raise cibles.Introuvable(f"« {quoi} » : hors de l'image de {code.cible.nom}")
        return struct.unpack(">I", code.img.data[o:o + 4])[0], None
    x = re.fullmatch(r"(?:0x|sub_|loc_)?([0-9A-Fa-f]{8})(?:-(?:0x)?([0-9A-Fa-f]{8}))?", quoi)
    if x:
        return int(x[1], 16), int(x[2], 16) if x[2] else None
    for table in (code.cible.roles(), {n: a for a, n in code.noms.items()}):
        if quoi in table:
            return table[quoi], None
    proches = [n for n in list(code.roles.values()) + list(code.noms.values()) if quoi.lower() in n.lower()]
    raise cibles.Introuvable(f"« {quoi} » : ni adresse, ni rôle, ni nom de {code.cible.nom}" + (f" ; proches : {' '.join(sorted(set(proches))[:12])}" if proches else ""))


def abrege(elements, n):
    return ", ".join(elements[:n]) + (f", … ({len(elements)} en tout)" if len(elements) > n else "")


def raccourci(chemin):
    c = os.path.relpath(chemin, cibles.RACINE)
    return c if not c.startswith("..") else chemin.replace(os.path.expanduser("~"), "~", 1)


def identite(code, a, court=False):
    d, fin, source = code.fonction(a)
    if a in code.img.thunks:
        ligne = f"{a:08X}  import {code.noms[a]}"
    elif fin is None:
        o = a - code.img.base
        dedans = 0 <= o < len(code.img.data)
        sec = next((s for s, (va, vs) in code.img.sections.items() if va <= o < va + vs), "hors section")
        ligne = f"{a:08X}  " + (f"donnée ({sec}) {code.texte_a(a)}" if dedans else "hors de l'image")
    else:
        g = code.genere(d)
        ligne = f"{a:08X}  {code.situe(a)}  {d:08X}-{fin:08X} ({(fin - d) // 4} instructions, {source})" + (f"  {raccourci(g[0])}:{g[1]}" if g else "")
    if court or fin is None:
        return [ligne]
    qui, vers = code.appelants(d), code.appeles(d, fin)
    return [ligne,
            f"  appelée par ({len(qui)}) : " + (abrege([code.situe(s) + ("" if lien else " (saut)") for s, lien in qui], 6) or "aucun bl"),
            f"  appelle ({len(vers)}) : " + abrege([code.nom(t) + (f"×{n}" if n > 1 else "") for t, n in vers.items()], 10)]


def references(code, a, n):
    out = [f"{s:08X}  {'bl' if lien else 'b '}      {code.situe(s)}" for s, lien in code.appelants(a)]
    out += [f"{s:08X}  lis+     {code.situe(s)}" for s in code.charges(a)]
    out += [f"{s:08X}  pointeur {code.situe(s) if code.fonction(s)[1] else 'table ' + code.table(s) if code.table(s) else 'donnée'}" for s in code.pointeurs(a)]
    return coupe([f"  {x}" for x in out] or ["  aucune référence directe"], n)


def coupe(ls, n):
    return ls if not n or len(ls) <= n else ls[:n] + [f"  … {len(ls) - n} lignes de plus (-n 0 : tout, ou une plage)"]


def cpp(code, d, n):
    g = code.genere(d)
    if not g:
        return [f"  sub_{d:08X} absente du code généré" if code.cible.gen else f"  pas de code généré pour {code.cible.nom}"]
    out = []
    with open(g[0], encoding="utf-8", errors="replace") as f:
        for i, ligne in enumerate(f, 1):
            if i >= g[1]:
                out.append(ligne.rstrip())
                if ligne.startswith("}"):
                    break
    return coupe(out, n)


def compare(c1, d1, f1, c2, d2, f2, n):
    """Différences entre deux fonctions, instructions alignées par classe ; les décalages mémoire changés sont comptés à part."""
    w1, w2 = c1.img.words(d1, (f1 - d1) // 4), c2.img.words(d2, (f2 - d2) // 4)
    l1, l2 = [x for _, x in lignes(c1, d1, f1)], [x for _, x in lignes(c2, d2, f2)]
    sm = difflib.SequenceMatcher(None, [m.loose_token(w) for w in w1], [m.loose_token(w) for w in w2], autojunk=False)
    ecarts, blocs = {}, []
    for op, i1, i2, j1, j2 in sm.get_opcodes():
        if op == "equal":
            for i, j in zip(range(i1, i2), range(j1, j2)):
                a, b = m.disp_of(w1[i]), m.disp_of(w2[j])
                if a is not None and b is not None and a != b and min(a, b) >= 64 and w1[i] >> 16 & 31 != 1:     # champs, pas la pile
                    ecarts.setdefault((a, b), []).append(d1 + 4 * i)
        else:
            blocs += [f"  - {d1 + 4 * i:08X}  {l1[i]}" for i in range(i1, i2)] + [f"  + {d2 + 4 * j:08X}  {l2[j]}" for j in range(j1, j2)] + ["  --"]
    out = [f"  ressemblance {sm.ratio():.3f} ; {len(w1)} et {len(w2)} instructions"]
    if ecarts:
        out.append("  décalages : " + abrege([f"{a}→{b} ({b - a:+d})" + (f"×{len(s)}" if len(s) > 1 else "") for (a, b), s in sorted(ecarts.items())], 24))
    return out + coupe(blocs, n)


def commande(cible, quoi, ou=False, qui=False, voir_cpp=False, vs=None, n=120):
    codes = {}

    def code_de(nom):
        if nom not in codes:
            codes[nom] = Code(cibles.trouve(nom))
        return codes[nom]

    def ecrit(ls):
        print("\n".join(ls))

    par_module = re.fullmatch(r"(?:2\.0\.)?(13604)(?:\.0)?", cible)
    for q in quoi:
        if par_module:
            x = re.fullmatch(r"(?:0x|sub_)?([0-9A-Fa-f]{8})", q)
            c = cibles.par_adresse(int(x[1], 16)) if x else None
            if not c:
                print(f"{q}  hors des modules du Dashboard 13604")
                continue
            code = code_de(c.nom)
            print(f"[{c.nom}] ", end="")
        else:
            code = code_de(cible)
        if q[:1] == q[-1:] == '"' or (" " in q and not par_module):
            trouvees = code.chaines(q.strip('"'))
            ecrit([f"{len(trouvees)} chaîne(s) pour {q}"])
            for a in trouvees[:12]:
                ecrit([f"{a:08X}  {code.texte_a(a)}"] + references(code, a, n))
            continue
        a, fin = resout(code, q)
        ecrit(identite(code, a, court=ou or qui or fin))
        d, f, _ = code.fonction(a)
        if ou:
            continue
        if qui:
            ecrit(references(code, d if f and a == d else a, n))
        elif fin:
            ecrit(coupe([f"{x:08X}  {t}" for x, t in lignes(code, a, fin)], n))
        elif f is None:
            continue
        elif vs:
            nom2, _, q2 = vs.rpartition(":")
            code2 = code_de(nom2)
            d2, f2, _ = code2.fonction(resout(code2, q2)[0])
            ecrit(identite(code2, d2, court=True) + compare(code, d, f, code2, d2, f2, n))
        else:
            ecrit(cpp(code, d, n) if voir_cpp else coupe([f"{x:08X}{'>' if x == a != d else ' '} {t}" for x, t in lignes(code, d, f)], n))
    return 0
