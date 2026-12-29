#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Retrouve par motif de code les fonctions D3D (XDK liee statiquement) d'un XEX Xbox 360 (P8, recompilateur generique).

Le rendu natif (ngpu_core) remplace des fonctions de la XDK D3D par des crochets. Pour un jeu sans recette il faut leurs adresses
et les decalages du peripherique D3D : ce module les retrouve dans l'image decodee du XEX, sans rien coder en dur.

Principe
  - Chaque instruction PowerPC est reduite a un jeton « lache » (classe d'opcode : registres, immediats, deplacements de branche
    masques) et a un jeton « serre » (classe + registres ; immediats toujours masques, sauf les parametres de rlwinm).
  - Une signature (tools/d3d_signatures/*.json) est la suite de jetons d'une fonction de reference : un masque, jamais le code.
    Elle porte aussi les « champs » a lire (decalage du peripherique charge par telle instruction), des constantes caracteristiques
    et des relations (appelle l'import VdSwap, suit telle autre fonction...).
  - Candidats : index inverse de 5-grammes de jetons sur les fonctions de .pdata, plus recherche exacte du debut de la signature
    (fonctions sans entree .pdata). Verification par alignement (difflib) des jetons ; score = moyenne lache/serre ; champs lus par
    l'alignement ; controles croises (graphe d'appels, constantes, imports du noyau) -> confiance.
  - Le peripherique D3DDevice n'est PAS une adresse generique : le facade le capture a l'execution (r3 du premier appel).

Usage
  d3d_match.py match   <default.xex|image.bin> [--sigs DIR] [--exclude FAMILLE ...]    un role par ligne (adresse, score, champs)
  d3d_match.py analyze <default.xex|image.bin> [...]   rapport JSON : XDK, fonctions, decalages lus, supported, reason
  d3d_match.py compare <default.xex|image.bin> <d3d_profile.toml>   tableau attendu/trouve contre le profil d'une recette
  d3d_match.py learn   <image.bin> --family NOM [--refs references.toml] [--out F]   ecrit tools/d3d_signatures/NOM.json
"""
import argparse
import bisect
import collections
import difflib
import functools
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIGDIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "d3d_signatures")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import runtime as xd_runtime   # noqa: E402  (runtime/ du depot : runtime, construit au besoin)

# Ordinaux xboxkrnl.exe (stables d'une XDK a l'autre) des imports graphiques servant d'ancres.
KERNEL_ORDINALS = {
    "VdEnableRingBufferRPtrWriteBack": 0x1B6, "VdInitializeRingBuffer": 0x1C3, "VdSetSystemCommandBufferGpuIdentifierAddress": 0x1D9,
    "VdPersistDisplay": 0x1C7, "VdSwap": 0x25B, "VdGetSystemCommandBuffer": 0x1BD, "VdSetGraphicsInterruptCallback": 0x1D5,
    "VdInitializeEngines": 0x1C2, "VdRetrainEDRAM": 0x269, "VdQueryVideoMode": 0x1CA, "MmGetPhysicalAddress": 0xBE,
    "VdGetCurrentDisplayGamma": 0x1B9, "VdCallGraphicsNotificationRoutines": 0x1B1,
}
ORDINAL_NAMES = {v: k for k, v in KERNEL_ORDINALS.items()}


# --------------------------------------------------------------------------------------------------
# Image decodee + en-tete XEX
# --------------------------------------------------------------------------------------------------
def xex_options(xex_bytes):
    n = struct.unpack(">I", xex_bytes[0x14:0x18])[0]
    return {k: v for k, v in (struct.unpack(">II", xex_bytes[0x18 + 8 * i:0x20 + 8 * i]) for i in range(n))}


def static_libraries(xex_bytes):
    """[(nom, 'a.b.c.d')] : bibliotheques liees statiquement (D3D9, XGRAPHC, D3DX9...) ; en-tete 0x200FF."""
    opt = xex_options(xex_bytes)
    out = []
    if 0x200FF in opt:
        o = opt[0x200FF]
        size, = struct.unpack(">I", xex_bytes[o:o + 4])
        for j in range((size - 4) // 16):
            e = xex_bytes[o + 4 + 16 * j:o + 20 + 16 * j]
            major, minor, build, qfe = struct.unpack(">HHHH", e[8:])
            out.append((e[:8].decode("latin1").strip("\0 "), f"{major}.{minor}.{build}.{qfe & 0xFF}"))
    return out


def estimate_xdk(libs):
    """Version de la XDK : numero de build de D3D9 (sinon XGRAPHC, sinon XBOXKRNL). Renvoie (build:int|None, texte)."""
    for want in ("D3D9", "XGRAPHC", "XBOXKRNL", "XAPILIB"):
        for name, ver in libs:
            if name == want:
                return int(ver.split(".")[2]), f"{ver} ({want})"
    return None, "inconnue"


def decode_xex(xex, outdir):
    """runtime dump-xex -> image PE decodee ; renvoie le chemin du .bin."""
    shutil.rmtree(outdir, ignore_errors=True)
    xd_runtime.ensure(quiet=True)
    r = subprocess.run([xd_runtime.runtime(), "dump-xex", xex, outdir], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    bins = [f for f in os.listdir(outdir) if f.endswith(".bin")] if os.path.isdir(outdir) else []
    if r.returncode != 0 or not bins:
        raise RuntimeError("runtime dump-xex a echoue : " + r.stdout[-500:])
    return os.path.join(outdir, bins[0])


class Image:
    """Image PE decodee (adresses invitees) : sections, fonctions (.pdata), jetons, imports du noyau."""

    def __init__(self, path, xex=None):
        self.path = path
        self.data = open(path, "rb").read()
        d = self.data
        if d[:2] != b"MZ":
            raise ValueError(f"{path} n'est pas une image PE")
        pe = struct.unpack("<I", d[0x3C:0x40])[0]
        nsec = struct.unpack("<H", d[pe + 6:pe + 8])[0]
        optsz = struct.unpack("<H", d[pe + 20:pe + 22])[0]
        self.base = struct.unpack("<I", d[pe + 24 + 28:pe + 24 + 32])[0]
        self.sections = {}
        for i in range(nsec):
            o = pe + 24 + optsz + 40 * i
            name = d[o:o + 8].rstrip(b"\0").decode("latin1")
            vs, va = struct.unpack("<II", d[o + 8:o + 16])
            self.sections.setdefault(name, (va, vs))
        self.text_lo, tsz = self.sections[".text"]
        self.text_hi = self.text_lo + tsz
        self.xex_bytes = None
        self.libs = []
        self.thunks = {}      # adresse du thunk -> (bibliotheque, ordinal)
        if xex:
            self.xex_bytes = open(xex, "rb").read(0x80000)
            self.libs = static_libraries(self.xex_bytes)
            self._read_imports()
        self._pdata()

    # -- imports du noyau (thunks)
    def _read_imports(self):
        x = self.xex_bytes
        opt = xex_options(x)
        if 0x103FF not in opt:
            return
        off = opt[0x103FF]
        total, strsz, _ = struct.unpack(">III", x[off:off + 12])     # le 3e mot compte les noms, pas les blocs (Dashboard 17559 : 2 noms, 3 blocs)
        names = [n.decode() for n in x[off + 12:off + 12 + strsz].split(b"\0") if n]
        p = off + 12 + strsz
        while p + 0x28 <= off + total:
            size, = struct.unpack(">I", x[p:p + 4])
            if size < 0x28:
                break
            nameidx, nimp = struct.unpack(">HH", x[p + 0x24:p + 0x28])
            for j in range(nimp):
                a, = struct.unpack(">I", x[p + 0x28 + j * 4:p + 0x2C + j * 4])
                if not (self.base <= a < self.base + len(self.data)):
                    continue
                rec, = struct.unpack(">I", self.data[a - self.base:a - self.base + 4])
                if rec >> 24 == 1:
                    self.thunks[a] = (names[nameidx], rec & 0xFFFF)
            p += size

    def thunk_name(self, addr):
        t = self.thunks.get(addr)
        if not t:
            return None
        return ORDINAL_NAMES.get(t[1]) if t[0].startswith("xboxkrnl") else None

    # -- fonctions
    def _pdata(self):
        va, vs = self.sections.get(".pdata", (0, 0))
        starts, lens = [], {}
        for i in range(0, vs, 8):
            a, w = struct.unpack(">II", self.data[va + i:va + i + 8])
            if a and self.text_lo + self.base <= a < self.text_hi + self.base:
                starts.append(a)
                lens[a] = (w >> 8 & 0x3FFFFF) * 4
        starts.sort()
        self.fstarts, self.flen = starts, lens

    def func_of(self, addr):
        """(debut, longueur en octets) de la fonction .pdata contenant addr, ou None."""
        i = bisect.bisect_right(self.fstarts, addr) - 1
        if i >= 0:
            s = self.fstarts[i]
            if addr < s + self.flen[s]:
                return s, self.flen[s]
        return None

    def word(self, addr):
        o = addr - self.base
        return struct.unpack(">I", self.data[o:o + 4])[0]

    def words(self, start, count):
        o = start - self.base
        return struct.unpack(f">{count}I", self.data[o:o + 4 * count])

    # -- jetons, calcules a la premiere lecture : seule la recherche de signatures s'en sert, pas l'extraction des shaders ni la
    # lecture d'une fonction (plusieurs secondes par image)
    @functools.cached_property
    def text_words(self):
        n = (self.text_hi - self.text_lo) // 4
        return struct.unpack(f">{n}I", self.data[self.text_lo:self.text_lo + 4 * n])

    def _tokens(self, token):
        t = {w: token(w) for w in set(self.text_words)}     # chaque mot distinct une seule fois
        return [t[w] for w in self.text_words]

    @functools.cached_property
    def loose(self):
        return self._tokens(loose_token)

    @functools.cached_property
    def tight(self):
        return self._tokens(tight_token)

    @functools.cached_property
    def loose_bytes(self):
        return struct.pack(f">{len(self.loose)}H", *self.loose)

    def idx(self, addr):
        return (addr - self.base - self.text_lo) // 4

    def addr_of(self, idx):
        return self.base + self.text_lo + 4 * idx

    def extent(self, start, ref_len=None, terminator=False):
        """Nombre d'instructions de la fonction commencant a `start` : .pdata, sinon jusqu'a la 1re instruction terminale."""
        if start in self.flen and not terminator:
            return max(1, self.flen[start] // 4)
        i = self.idx(start)
        for k in range(i, min(i + 4096, len(self.text_words))):
            x = self.text_words[k]
            if x in (0x4E800020, 0x4E800420) or (x >> 26 == 18 and not x & 1):
                return k - i + 1
        return ref_len or 1


# --------------------------------------------------------------------------------------------------
# Jetons PowerPC
# --------------------------------------------------------------------------------------------------
def loose_token(w):
    """Classe d'instruction sur 16 bits : opcode primaire (6 bits) + 10 bits (opcode etendu ou indicateurs)."""
    op = w >> 26
    if op in (19, 31):
        return op << 10 | (w >> 1) & 0x3FF
    if op == 63 or op == 59:
        return op << 10 | (w >> 1) & 0x3FF
    if op == 30:
        return op << 10 | (w >> 2) & 7
    if op == 18:
        return op << 10 | w & 1                                  # b / bl
    if op == 16:
        return op << 10 | (w >> 21 & 0x1F) << 1 | w & 1           # BO, LK
    if op in (14, 15):
        return op << 10 | (1 if (w >> 16) & 31 == 0 else 0)       # li/lis contre addi/addis
    if 32 <= op <= 55 or op in (58, 62):
        return op << 10 | (1 if (w >> 16) & 31 == 1 else 0)       # acces memoire : base = pile (r1) ou non
    return op << 10


RLW = (20, 21, 23)    # rlwimi, rlwinm, rlwnm : SH/MB/ME gardes


def tight_token(w):
    """Jeton serre sur 32 bits : classe + champs de registres ; immediats et deplacements masques."""
    op = w >> 26
    c = loose_token(w)
    if op in (19, 31, 63, 59, 30):
        rest = w & 0x03FFF800                                      # RT/RS, RA, RB
    elif op == 18:
        rest = 0
    elif op == 16:
        rest = w & 0x001F0000                                      # BI
    elif op in RLW:
        rest = w & 0x03FFFFFE                                      # registres + SH/MB/ME
    else:
        rest = w & 0x03FF0000                                      # RT/RS + RA
    return (c << 16 ^ rest * 2654435761) & 0xFFFFFFFF


def disp_of(w):
    """Deplacement signe d'un acces memoire en forme D (lwz, stw, lbz, ...) ou None."""
    op = w >> 26
    if 32 <= op <= 55:
        v = w & 0xFFFF
        return v - 0x10000 if v & 0x8000 else v
    return None


def immediates(w):
    """Immediats 'caracteristiques' d'une instruction (li/ori/cmpwi/lis...) pour les controles par constantes."""
    op = w >> 26
    if op in (7, 14, 24, 25, 15, 10, 11, 12, 13, 28, 29):
        v = w & 0xFFFF
        if op in (7, 14, 11, 12, 13, 10) and v & 0x8000:
            v -= 0x10000
        return v
    return None


def traits(words):
    """(constantes, decalages) d'une fonction, [(indice, valeur)] : ce que les jetons masquent et qui la distingue d'une jumelle.

    Constantes : valeurs independantes de la XDK (registres GPU, masques, tailles). Decalages : champs de structure (addi, acces memoire hors
    pile), qui glissent d'une XDK a l'autre. Les moities d'adresses invitees (lis 0x82xx puis addi/ori) changent a chaque jeu : ecartees."""
    consts, offsets, guest = [], [], {}
    for k, w in enumerate(words):
        op, rt, ra, v = w >> 26, w >> 21 & 31, w >> 16 & 31, w & 0xFFFF
        if op == 15 and ra == 0:                                       # lis
            guest[rt] = 0x8200 <= v < 0xA000
            if not guest[rt] and 0x100 <= v != 0x8000:
                consts.append((k, v))
        elif op == 14 and ra:                                          # addi
            if ra != 1 and not guest.get(ra) and v & 0x8000 == 0 and v >= 0x100:
                offsets.append((k, v))
            guest[rt] = False
        elif 32 <= op <= 55:                                           # acces memoire
            if ra not in (0, 1) and not guest.get(ra) and v & 0x8000 == 0 and v >= 0x100:
                offsets.append((k, v))
            if op < 36 or 40 <= op < 44:
                guest[rt] = False
        elif op == 24 and guest.get(rt):                               # ori sur une adresse invitee
            guest[ra] = False
        else:
            i = immediates(w)
            if i is not None and abs(i) >= 0x100 and v != 0x8000:
                consts.append((k, v))
    return consts, offsets


def branch_target(addr, w):
    op = w >> 26
    if op == 18 and not w & 2:
        li = w & 0x03FFFFFC
        if li & 0x02000000:
            li -= 0x04000000
        return addr + li
    if op == 18:
        return w & 0x03FFFFFC
    return None


# --------------------------------------------------------------------------------------------------
# Signatures
# --------------------------------------------------------------------------------------------------
def load_signatures(sigdir=SIGDIR, exclude=()):
    sigs = []
    if os.path.isdir(sigdir):
        for f in sorted(os.listdir(sigdir)):
            if f.endswith(".json"):
                with open(os.path.join(sigdir, f), encoding="utf-8") as h:
                    s = json.load(h)
                if s["family"] not in exclude:
                    sigs.append(s)
    return sigs


def build_signature(img, start, role, fields=None, extra=None, terminator=False):
    """Signature d'une fonction de reference : jetons masques + metadonnees (champs a lire, appels, constantes)."""
    n = img.extent(start, terminator=terminator)
    i = img.idx(start)
    words = img.text_words[i:i + n]
    loose = img.loose[i:i + n]
    tight = img.tight[i:i + n]
    consts, offsets = traits(words)
    imports = []
    calls = []
    for k, w in enumerate(words):
        a = start + 4 * k
        if w >> 26 == 18 and w & 1:
            t = branch_target(a, w)
            nm = img.thunk_name(t)
            if nm:
                imports.append(nm)
            else:
                calls.append((k, t))
    sig = {"role": role, "n": n, "loose": loose, "tight": [t & 0xFFFFFFFF for t in tight],
           "consts": consts, "offsets": offsets, "imports": sorted(set(imports)), "ref_calls": calls}
    if fields:
        sig["fields"] = {}
        for name, (value, kind) in fields.items():
            # index de la 1re instruction dont le deplacement (ou l'immediat) vaut `value`
            for k, w in enumerate(words):
                v = disp_of(w) if kind == "disp" else immediates(w)
                if v == value:
                    sig["fields"][name] = {"index": k, "kind": kind, "ref": value}
                    break
    if extra:
        sig.update(extra)
    return sig


class Matcher:
    NGRAM = 5

    def __init__(self, img, sigs):
        self.img = img
        self.sigs = sigs
        self._index()

    def _index(self):
        img = self.img
        lo = img.loose
        self.inv = collections.defaultdict(list)     # n-gramme -> [indice de fonction]
        self.fn = []                                 # (debut, nb instructions)
        for s in img.fstarts:
            i = img.idx(s)
            n = img.flen[s] // 4
            if n < 1 or i < 0 or i + n > len(lo):
                continue
            fid = len(self.fn)
            self.fn.append((s, n))
            seen = set()
            for k in range(i, i + n - self.NGRAM + 1):
                g = hash(tuple(lo[k:k + self.NGRAM]))
                if g not in seen:
                    seen.add(g)
                    self.inv[g].append(fid)

    # -- candidats d'une signature
    def candidates(self, sig, limit=12):
        img = self.img
        ref = sig["loose"]
        n = len(ref)
        cands = {}
        if n >= self.NGRAM + 2:
            score = collections.Counter()
            grams = {hash(tuple(ref[k:k + self.NGRAM])) for k in range(n - self.NGRAM + 1)}
            for g in grams:
                lst = self.inv.get(g)
                if not lst or len(lst) > 400:
                    continue
                w = 1.0 / len(lst)
                for fid in lst:
                    score[fid] += w
            for fid, _ in score.most_common(limit):
                s, m = self.fn[fid]
                cands[s] = m
        # debut exact (fonctions sans entree .pdata, fonctions minuscules) : recherche des k premiers jetons
        k = min(n, 14 if n > 14 else n)
        pat = b"".join(struct.pack(">H", t) for t in ref[:k])
        pos = 0
        found = 0
        while found < 400:
            p = img.loose_bytes.find(pat, pos)
            if p < 0:
                break
            pos = p + 1
            if p % 2:
                continue
            idx = p // 2
            a = img.addr_of(idx)
            found += 1
            cands.setdefault(a, img.extent(a, n) if a in img.flen else n)
        return cands

    def verify(self, sig, start, count):
        img = self.img
        i = img.idx(start)
        count = max(1, min(count, int(len(sig["loose"]) * 2.5) + 8))
        cl = img.loose[i:i + count]
        ct = img.tight[i:i + count]
        sm = difflib.SequenceMatcher(None, sig["loose"], cl, autojunk=False)
        blocks = sm.get_matching_blocks()
        s_loose = sm.ratio()
        st = difflib.SequenceMatcher(None, sig["tight"], ct, autojunk=False)
        s_tight = st.ratio()
        mapping = {}
        for b in blocks:
            for d in range(b.size):
                mapping[b.a + d] = b.b + d
        return s_loose, s_tight, mapping

    def best(self, sig, topn=3):
        out = []
        for start, count in self.candidates(sig).items():
            if start < self.img.base + self.img.text_lo:
                continue
            l, t, mapping = self.verify(sig, start, count)
            score = 0.5 * l + 0.5 * t
            out.append({"addr": start, "score": round(score, 4), "loose": round(l, 4), "tight": round(t, 4),
                        "count": count, "mapping": mapping})
        out.sort(key=lambda r: -r["score"])
        return out[:topn]


# --------------------------------------------------------------------------------------------------
# Controles croises
# --------------------------------------------------------------------------------------------------
def callees(img, start, count):
    out = []
    i = img.idx(start)
    for k in range(count):
        w = img.text_words[i + k]
        if w >> 26 == 18 and w & 1:
            out.append(branch_target(start + 4 * k, w))
    return out


def check_traits(img, sig, cand):
    """Constantes et decalages de la reference retrouves dans le candidat -> (retrouves, attendus, glissements admis).

    Une XDK plus ancienne ou plus recente deplace des blocs entiers du D3DDevice : un decalage est admis s'il est identique ou s'il glisse
    de la meme valeur qu'un autre decalage de la fonction (VblankHandler de la XDK 8276 : 0x4220 et 0x4194 tous deux a -216)."""
    i = img.idx(cand["addr"])
    consts, offsets = traits(img.text_words[i:i + cand["count"]])
    have, at = {v for _, v in consts}, dict(offsets)
    want = {v for _, v in sig.get("consts", ())}
    moved = {v: at[j] - v for k, v in sig.get("offsets", ()) if (j := cand["mapping"].get(k)) in at}
    shared = collections.Counter(moved.values())
    gaps = sorted(g for g, n in shared.items() if g and n > 1)
    offs = {v for _, v in sig.get("offsets", ())}
    held = {v for v in offs if v in at.values() or shared[moved.get(v)] > 1}
    if len(offs) < 4:       # trop peu de champs pour etablir un glissement : un decalage deplace seul ne prouve rien
        offs -= moved.keys() - held
    return len(want & have) + len(held), len(want) + len(offs), gaps


def check_candidate(img, sig, cand):
    """Verifie imports du noyau appeles (directement ou un niveau plus bas) et constantes caracteristiques. -> (ok, total, details)"""
    ok, total, notes = 0, 0, []
    start, count = cand["addr"], cand["count"]
    direct = callees(img, start, count)
    names = {img.thunk_name(t) for t in direct}
    deeper = set()
    for t in direct:
        if t and img.thunk_name(t) is None and img.base + img.text_lo <= t < img.base + img.text_hi:
            f = img.extent(t)
            deeper |= {img.thunk_name(x) for x in callees(img, t, min(f, 600))}
    for imp in sig.get("imports", []):
        total += 1
        if imp in names or imp in deeper:
            ok += 1
        else:
            notes.append(f"import {imp} absent")
    good, seen, gaps = check_traits(img, sig, cand)
    if seen:
        total += 1
        if good * 2 >= seen:      # version-dependantes en partie : on en exige la moitie
            ok += 1
        else:
            notes.append(f"constantes {good}/{seen}" + (f" (glissements {gaps})" if gaps else ""))
    return ok, total, notes


def read_fields(img, sig, cand):
    """Lit les decalages declares par la signature a travers l'alignement : {nom: valeur|None}."""
    out = {}
    for name, f in sig.get("fields", {}).items():
        j = cand["mapping"].get(f["index"])
        v = None
        if j is not None:
            w = img.text_words[img.idx(cand["addr"]) + j]
            v = disp_of(w) if f["kind"] == "disp" else immediates(w)
        out[name] = v
    return out


# --------------------------------------------------------------------------------------------------
# Appariement complet
# --------------------------------------------------------------------------------------------------
def confidence(score, margin, ok, total, calls=(0, 0), length=1.0):
    """Confiance d'un appariement. `calls` : cibles d'appel confirmees/contredites par d'autres roles ; `length` : rapport des longueurs.

    XDK sans famille : le code differe (score 0,71 a 0,84) mais la fonction est la bonne. Elle est admise si tout concorde : controles
    passes, nette avance sur le 2e candidat, longueur voisine, graphe d'appels. Mesure sur 7 images, famille de l'image exclue puis fonction
    vraie interdite : 11/11 roles requis partout, aucun faux de plus au-dessus du seuil (tools/d3d_bench.py)."""
    c = score
    if total:
        c *= 0.6 + 0.4 * ok / total
    if margin is not None and margin < 0.02:
        c *= 0.8
    yes, no = calls
    if score >= 0.7 and total and ok == total and margin is not None and margin >= 0.2 and length >= 0.75 and yes >= 2 and yes >= 3 * no:
        c = max(c, 0.5 + 0.5 * score)
    return round(c, 3)


def match_image(img, sigs):
    """Pour chaque role, meilleure fonction parmi toutes les familles de signatures. Renvoie {role: resultat}."""
    mt = Matcher(img, sigs)
    return assign_roles(mt, *candidate_pools(mt))


def candidate_pools(mt):
    """({role: [(famille, signature)]}, {role: candidats tries}) : meilleurs candidats de chaque role, toutes familles confondues."""
    img, sigs = mt.img, mt.sigs
    roles = collections.OrderedDict()
    for s in sigs:
        for role, sig in s["signatures"].items():
            roles.setdefault(role, []).append((s["family"], sig))
    pools = {}
    for role, lst in roles.items():
        pool = {}
        for fam, sig in lst:
            for r in mt.best(sig, topn=4):
                ok, total, notes = check_candidate(img, sig, r)
                entry = dict(r, family=fam, sig=sig, ok=ok, total=total, notes=notes)
                # meme fonction vue par deux familles : le meilleur score, puis, a egalite, la famille dont les controles passent
                # (SetPixelShader de Skate : signatures skate-5632 et kinect-4802 identiques, seule la premiere voit son controle reussir ;
                # garder la seconde baissait la confiance sous le seuil de lecture des champs et le mode generique refusait Skate)
                rank = lambda e: (e["score"], e["ok"] / e["total"] if e["total"] else 1.0)
                if r["addr"] not in pool or rank(entry) > rank(pool[r["addr"]]):
                    pool[r["addr"]] = entry
        pools[role] = sorted(pool.values(), key=lambda e: -e["score"])
    return roles, pools


def alignments(mt, roles, chosen):
    """[(role, famille, signature, alignement)] : la fonction retenue pour chaque role, alignee sur la signature de chaque famille."""
    return [(role, fam, sig, e["mapping"] if sig is e["sig"] else mt.verify(sig, e["addr"], e["count"])[2])
            for role, e in chosen.items() for fam, sig in roles[role]]


def offset_gaps(mt, chosen, aligned):
    """{role: [(famille, decalage de reference, glissement)]} : chaque champ de structure accede donne le deplacement local de la structure."""
    out = collections.defaultdict(list)
    at = {r: dict(traits(mt.img.words(e["addr"], e["count"]))[1]) for r, e in chosen.items()}
    for role, fam, sig, m in aligned:
        out[role] += [(fam, v, at[role][j] - v) for k, v in sig["offsets"] if (j := m.get(k)) in at[role]]
    return out


def voted_offset(gaps, family, ref):
    """Valeur, dans le jeu, du champ situe a `ref` dans la famille, d'apres les champs voisins -> (valeur, voix) ou None.

    Une seule instruction alignee peut mentir (deux ecritures permutees par le compilateur : RB_COPY_DEST_BASE de la XDK 8276 lu 4 octets
    trop loin) : trois voix concordantes au moins, dans le voisinage le plus etroit qui les donne."""
    for radius in (0, 16, 64, 128):
        votes = collections.Counter(g for f, v, g in gaps if f == family and abs(v - ref) <= radius)
        if votes:
            gap, n = votes.most_common(1)[0]
            if n >= 3 and n >= 0.75 * sum(votes.values()):
                return ref + gap, n
    return None


def call_witnesses(mt, chosen, aligned):
    """{role: (cibles confirmees, cibles contredites)} : le graphe d'appels relie des fonctions retrouvees separement.

    Alignee sur la reference, chaque instruction `bl` associe une fonction de la reference a une fonction du jeu. Quand deux roles
    donnent la meme association (ou qu'un role en appelle un autre), ils se confirment ; deux associations differentes se contredisent."""
    img = mt.img
    pairs = collections.defaultdict(set)      # (famille, fonction de reference, fonction du jeu) -> roles temoins
    seen = collections.defaultdict(set)       # role -> memes cles
    for role, fam, sig, m in aligned:
        addr = chosen[role]["addr"]
        i = img.idx(addr)
        keys = {(fam, sig["ref_addr"], addr)}
        for k, t in sig["ref_calls"]:
            j = m.get(k)
            if k > 2 and j is not None and img.text_words[i + j] >> 26 == 18:      # k <= 2 : __savegprlr_N du prologue
                keys.add((fam, t, branch_target(img.addr_of(i + j), img.text_words[i + j])))
        for key in keys:
            pairs[key].add(role)
        seen[role] |= keys
    truth = collections.defaultdict(set)      # (famille, fonction de reference) -> fonctions du jeu proposees par au moins un role
    for (fam, ref, got), who in pairs.items():
        truth[fam, ref].add((got, frozenset(who)))
    out = {}
    for role, keys in seen.items():
        yes = {got for fam, ref, got in keys if pairs[fam, ref, got] - {role}}
        no = {got for fam, ref, got in keys if got not in yes and any(g != got and len(who - {role}) > 1 for g, who in truth[fam, ref])}
        out[role] = (len(yes), len(no))
    return out


def texture_argument(words):
    """Registre d'argument (4 a 10) lu comme une D3DTexture (constante de fetch a +28) dans le corps d'un Resolve, ou None."""
    alias = {a: a for a in range(4, 11)}                # registre courant -> argument d'origine
    reads = collections.defaultdict(set)
    for k, w in enumerate(words[:400]):
        op, rt, ra = w >> 26, w >> 21 & 31, w >> 16 & 31
        if op == 31 and (w >> 1 & 0x3FF) == 444 and rt == (w >> 11 & 31):      # mr rA,rS
            alias.pop(ra, None)
            if rt in alias and k < 60:
                alias[ra] = alias[rt]
            continue
        if op == 32 and ra in alias and w & 0xFFFF in (28, 32, 36, 40, 44, 48):
            reads[alias[ra]].add(w & 0xFFFF)
        if op in (14, 15, 32, 34, 40, 42):
            alias.pop(rt, None)
        elif op in (21, 24, 25, 28, 29):
            alias.pop(ra, None)
        elif op == 18 and w & 1 and k > 2:               # appel (hors __savegprlr_N du prologue) : registres volatils perdus
            for r in range(4, 11):
                alias.pop(r, None)
    best = max(reads, key=lambda a: len(reads[a]), default=None)
    return best if best is not None and 28 in reads[best] and len(reads[best]) >= 3 else None


def monolithic_resolve(img, chosen, pools):
    """Resolve d'un seul bloc (XDK 4802 a 8276 au moins) pris pour ResolveInner (XDK 11775 et suivantes : enveloppe + corps).

    Les corps se ressemblent, l'ordre des arguments tranche : texture en r6 pour l'API publique, en r8 pour ResolveInner."""
    inner, outer = chosen.get("ResolveInner"), chosen.get("Resolve")
    if inner and inner["count"] >= 600 and (not outer or outer["score"] < inner["score"]) and \
            texture_argument(img.words(inner["addr"], inner["count"])) == 6:
        chosen["Resolve"], pools["Resolve"] = chosen.pop("ResolveInner"), pools["ResolveInner"]     # marge : contre les candidats de la meme signature


def neighbours_of(anchor, words):
    """Adresses ou chercher une fonction de `words` instructions voisine de l'ancre (relation « after_end ») : juste apres (XDK jusqu'a
    11775) ou juste avant, fonctions alignees sur 8 (EndVertices des XDK 8276 et 20158)."""
    return (anchor["addr"] + 4 * anchor["count"], anchor["addr"] - (4 * words + 7 & ~7))


def assign_roles(mt, roles, pools):
    """Deux passes : meilleur candidat de chaque role, puis relations (« voisine de X », « apres X ») et unicite (une fonction
    ne sert qu'un role)."""
    img = mt.img
    pools = {r: [dict(e) for e in p] for r, p in pools.items()}
    # passe 1 : meilleur de chaque role
    chosen = {r: p[0] for r, p in pools.items() if p}
    # passe 2 : relations ; on ajoute le candidat « juste apres l'ancre » et on bonifie ceux qui respectent la relation
    for _ in range(2):
        for role, pool in pools.items():
            rel = next((sg["relation"] for _, sg in roles[role] if "relation" in sg), None)
            if not rel or rel["role"] not in chosen:
                continue
            anchor = chosen[rel["role"]]
            if rel["kind"] == "after_end":
                sig = roles[role][0][1]
                neighbours = neighbours_of(anchor, len(sig["loose"]))
                for want in neighbours:
                    if img.base + img.text_lo <= want < img.base + img.text_hi and not any(e["addr"] == want for e in pool):
                        l, t, mapping = mt.verify(sig, want, len(sig["loose"]))
                        pool.append({"addr": want, "score": round(0.5 * l + 0.5 * t, 4), "loose": round(l, 4), "tight": round(t, 4),
                                     "count": len(sig["loose"]), "mapping": mapping, "family": roles[role][0][0], "sig": sig,
                                     "ok": 0, "total": 0, "notes": []})
            if rel["kind"] == "callee_of":
                sig = roles[role][0][1]
                for t in set(callees(img, anchor["addr"], anchor["count"])):
                    if img.base + img.text_lo <= t < img.base + img.text_hi and not any(e["addr"] == t for e in pool):
                        n = img.extent(t, len(sig["loose"]))
                        l, tt, mapping = mt.verify(sig, t, n)
                        pool.append({"addr": t, "score": round(0.5 * l + 0.5 * tt, 4), "loose": round(l, 4), "tight": round(tt, 4),
                                     "count": n, "mapping": mapping, "family": roles[role][0][0], "sig": sig,
                                     "ok": 0, "total": 0, "notes": []})
            for e in pool:
                if rel["kind"] == "callee_of":
                    good = e["addr"] in set(callees(img, anchor["addr"], anchor["count"]))
                elif rel["kind"] == "after_end":
                    good = e["addr"] in neighbours
                else:
                    good = e["addr"] > anchor["addr"]
                e["rel_ok"] = good
                e["rank"] = e["score"] + (0.5 if good and rel["kind"] in ("after_end", "callee_of") else 0.05 if good else 0.0)
            pool.sort(key=lambda e: -e.get("rank", e["score"]))
            chosen[role] = pool[0]
    # unicite : par score decroissant, une fonction ne sert qu'un role
    used = {}
    for role in sorted(chosen, key=lambda r: -chosen[r]["score"]):
        for e in pools[role]:
            if e["addr"] not in used:
                used[e["addr"]] = role
                chosen[role] = e
                break
        else:
            del chosen[role]
    monolithic_resolve(img, chosen, pools)
    aligned = alignments(mt, roles, chosen)
    witnesses, gaps = call_witnesses(mt, chosen, aligned), offset_gaps(mt, chosen, aligned)
    result = {}
    for role, top in chosen.items():
        # une fonction deja retenue par un autre role n'est pas une ambiguite (jumeaux Resolve/ResolveInner de la famille dash-13604)
        others = [e for e in pools[role] if e["addr"] != top["addr"] and used.get(e["addr"], role) == role]
        margin = None if not others else round(top["score"] - others[0]["score"], 4)
        rel_ok = top.get("rel_ok")
        fields = read_fields(img, top["sig"], top)
        a, b = top["count"], len(top["sig"]["loose"])
        conf = confidence(top["score"], margin, top["ok"], top["total"], witnesses[role], min(a, b) / max(a, b))
        if rel_ok:
            conf = round(min(1.0, conf + 0.05), 3)
        result[role] = {"addr": top["addr"], "score": top["score"], "loose": top["loose"], "tight": top["tight"],
                        "family": top["family"], "margin": margin, "checks": f"{top['ok']}/{top['total']}",
                        "notes": top["notes"], "fields": fields, "relation": rel_ok, "calls": witnesses[role], "gaps": gaps[role], "count": top["count"],
                        "confidence": conf, "alternatives": [(hex(e["addr"]), e["score"]) for e in others[:2]]}
    return result


# Roles indispensables au rendu natif generique (crochets de la facade) et seuil de confiance
REQUIRED_ROLES = ["DrawVertices", "DrawIndexedVertices", "Clear", "Resolve", "Swap", "CreateVertexShader", "CreatePixelShader",
                  "VblankHandler", "WaitFence", "WaitDrain", "WaitSecond"]
# Roles crochetes seulement s'ils sont retrouves avec confiance : un jeu peut ne pas les contenir (BeginTiling : rendu sans tuiles
# predicatees ; Begin/EndVertices fondus dans le code du jeu par l'editeur de liens ; GpuBeginShaderConstantF4 : jeux qui
# ecrivent leurs constantes directement dans le tampon de commandes, GpuLoadVertexShaderConstantF4 : jeux qui les font charger par le GPU ; {Run,Begin,End}CommandBuffer, NuiSkeletonGetNextFrame : bibliotheque NUI, jeux Kinect ; CriMvDecodeFrame : videos CRI Mana (.usm) ; QueryIssue : requetes d'occlusion ; SubmitSegment : XDK 2.0.4802, compteur de segments en vol que
# le GPU decrementerait). Leur absence est signalee (`optional_missing`).
OPTIONAL_ROLES = ["BeginVertices", "BeginIndexedVertices", "EndVertices", "BeginTiling", "GpuBeginShaderConstantF4", "GpuLoadVertexShaderConstantF4", "InsertCallback", "RunCommandBuffer", "RunCommandBufferSync", "BeginCommandBuffer", "EndCommandBuffer", "NuiSkeletonGetNextFrame", "CriMvDecodeFrame", "QueryIssue", "SubmitSegment", "SetPredication"]
MIN_CONFIDENCE = 0.85
FIELD_MIN_CONFIDENCE = 0.75    # lecture d'un decalage : un jumeau proche (Set{Vertex,Pixel}ShaderConstantF) baisse la confiance sans fausser le champ
# Fonctions XAPI du jeu que le runtime remplace par les siennes (section [rtcrt] du codegen) : les fibres. Sans cela SwitchToFiber
# recompile change la pile invitee sous une pile hote inchangee. Appliquees seulement si les cinq sont retrouvees.
RTCRT_ROLES = ["ConvertThreadToFiber", "ConvertFiberToThread", "CreateFiber", "DeleteFiber", "SwitchToFiber"]
RTCRT_MIN_CONFIDENCE = 0.9
# Disposition canonique de l'ombre du peripherique (ngpu_core/src/xenos_decode.h, XDK 2.0.5632). Depuis le lot B2 le noyau recoit un
# instantane canonique que la facade tire de la disposition lue ici (ngpu_core/src/device_layout.h) : une valeur differente n'est
# plus un refus, une valeur non lue est supposee canonique et signalee (`layout.assumed`).
CANONICAL_LAYOUT = {"vertex_shader": 12688, "pixel_shader": 12684, "index_buffer": 12428, "fetch_base_slot": 48,
                    "fetch_stride": 24, "vertex_constants_slot": 120, "pixel_constants_slot": 376,
                    "reg_surface_info": 10368, "reg_copy_dest_base": 10780}
CANONICAL_BLOCK = 0x480         # debut du bloc des constantes (constantes de fetch)
CANONICAL_GROUPS = [10368, 10444, 10528, 10548, 10596, 10680, 10832]     # groupes de registres 0x2000 ... 0x2380
REQUIRED_OFFSETS = ["vertex_shader", "pixel_shader", "index_buffer"]    # doivent etre lus dans le code du jeu
FREE_OFFSETS = ["fence_ptr", "fence_value", "drain_ptr_word", "second_word"]


def plausible_offset(name, v):
    if v is None:
        return False
    if name in ("fetch_base_slot", "vertex_constants_slot", "pixel_constants_slot"):
        return 0 < v < 1024
    if name == "fetch_stride":
        return v == 24
    if name in ("drain_ptr_word", "second_word"):
        return 0 <= v < 256 and not v & 3
    return 0 < v < 0x8000 and not v & 3


# Bloc des constantes de l'ombre : une seule structure, dans l'ordre des registres du GPU (fetch 0x4800, float4 VS puis PS, booleens, boucles).
# En lire un membre donne donc les autres. Position de chaque membre par rapport au debut (constantes de fetch) :
CONSTANT_BLOCK = {"fetch_constants": 0, "vertex_constants": 0x300, "pixel_constants": 0x1300, "vertex_bool_constants": 0x2300, "pixel_bool_constants": 0x2310}
CONSTANT_MIN_CONFIDENCE = 0.5   # lecture structurelle, retenue seulement si deux fonctions donnent le meme bloc


def constant_index_base(words):
    """Octets ajoutes au peripherique par une fonction Set*(dev, indice r4, ...) qui range un element d'indice r4 : {taille d'element: base}.

    Deux formes selon la XDK : `addi rX,r4,F` puis mise a l'echelle de rX (F fentes), ou mise a l'echelle de r4 puis `addi rY,rY,B` (B octets)."""
    fentes, octets, out = {}, {}, {}
    for w in words:
        op, d, a, imm = w >> 26, w >> 21 & 31, w >> 16 & 31, w & 0xFFFF
        if op == 14 and a == 4 and 0 < imm < 1024:
            fentes[d] = imm
        elif op == 21 and w & 0xFFFF == 4 << 11 | 27 << 1:       # slwi rA,rS,4 : S = d, A = a
            if d in fentes:
                out.setdefault(16, fentes[d] * 16)
        elif op == 7 and a == 4 and imm == 24:                    # mulli rD,r4,24
            octets[d] = 24
        elif op == 7 and a in fentes and imm == 24:
            out.setdefault(24, fentes[a] * 24)
        elif op == 31 and (w >> 1 & 0x3FF) == 266 and (a in octets or (w >> 11 & 31) in octets):     # add rD,rA,rB
            octets[d] = 24
        elif op == 14 and a in octets and 0 < imm < 0x4000:
            out.setdefault(24, imm)
    return out


def constant_block(img, res, offsets):
    """(debut du bloc des constantes, source) ou None : vote des champs lus et de la lecture structurelle de SetTexture/Set*ShaderConstantF."""
    votes = collections.defaultdict(dict)       # {debut: {role: certain}}
    for name, (v, role, conf) in offsets.items():
        member, octets = {"vertex_constants": ("vertex_constants", v), "pixel_constants": ("pixel_constants", v),
                          "vertex_constants_slot": ("vertex_constants", v * 16), "pixel_constants_slot": ("pixel_constants", v * 16),
                          "fetch_base_slot": ("fetch_constants", v * 24)}.get(name, (None, 0))
        if member:
            votes[octets - CONSTANT_BLOCK[member]][role] = True
    for role, taille, member in (("SetTexture", 24, "fetch_constants"), ("SetVertexShaderConstantF", 16, "vertex_constants"),
                                 ("SetPixelShaderConstantF", 16, "pixel_constants")):
        r = res.get(role)
        if r and r["confidence"] >= CONSTANT_MIN_CONFIDENCE and (v := constant_index_base(img.words(r["addr"], 40)).get(taille)) is not None:
            votes[v - CONSTANT_BLOCK[member]].setdefault(role, r["confidence"] >= FIELD_MIN_CONFIDENCE)
    votes = {b: v for b, v in votes.items() if b > 0 and not b & 7 and (len(v) >= 2 or any(v.values()))}
    if not votes:
        return None
    b, v = max(votes.items(), key=lambda x: (len(x[1]), sum(x[1].values())))
    return b, "+".join(sorted(v))


def device_layout(offsets, block=None):
    """Disposition de l'ombre (decalages en octets dans le D3DDevice) d'apres les champs lus ; `assumed` = valeurs non lues.

    `block` : debut du bloc des constantes (constant_block). Non lu, il est suppose suivre les groupes de registres, ranges juste apres
    (XDK 4802 : les deux 128 octets plus bas que dans l'ombre canonique ; toutes les autres images mesurees : aucun glissement)."""
    assumed = []

    def get(name):
        v = offsets.get(name)
        if v is None:
            assumed.append(name)
            return CANONICAL_LAYOUT[name]
        return v
    d_low = get("reg_surface_info") - CANONICAL_LAYOUT["reg_surface_info"]        # groupes 0x2000 a 0x2280
    d_high = get("reg_copy_dest_base") - CANONICAL_LAYOUT["reg_copy_dest_base"]    # groupes 0x2300 et 0x2380
    if block is None:
        assumed.append("constant_block")
        block = CANONICAL_BLOCK + d_low
    lay = {k: block + v for k, v in CONSTANT_BLOCK.items()}
    lay["register_groups"] = [g + (d_low if i < 5 else d_high) for i, g in enumerate(CANONICAL_GROUPS)]
    for k in ("index_buffer", "pixel_shader", "vertex_shader"):
        lay[k] = get(k)
    lay["assumed"] = assumed
    lay["canonical"] = block == CANONICAL_BLOCK and all(lay[k] == v for k, v in (
        ("register_groups", CANONICAL_GROUPS), ("index_buffer", 12428), ("pixel_shader", 12684), ("vertex_shader", 12688)))
    return lay


def indexed_draw_has_base(words):
    """DrawIndexedVertices (dev, type, sommet de base, premier indice, nombre) : l'editeur de liens (LTCG) retire le sommet de base quand le jeu
    passe toujours 0 (Kinect Adventures! : dev, type, premier indice, nombre). Le prologue sauve alors r4-r6 (`mr rN,rX`) mais jamais r7."""
    saved = {w >> 21 & 31 for w in words if w >> 26 == 31 and (w >> 1 & 0x3FF) == 444 and (w >> 21 & 31) == (w >> 11 & 31)}
    return not ({4, 5, 6} <= saved and 7 not in saved)


def vote_fields(res, sigs):
    """{champ: (valeur, source, 1.0)} des champs du D3DDevice etablis par le vote de toutes les fonctions sures."""
    gaps = [g for r in res.values() if r["confidence"] >= FIELD_MIN_CONFIDENCE for g in r["gaps"]]
    tally = collections.defaultdict(collections.Counter)
    for s in sigs:
        for sig in s["signatures"].values():
            for name, f in sig.get("fields", {}).items():
                if f["kind"] == "disp" and f["ref"] >= 0x100 and (got := voted_offset(gaps, s["family"], f["ref"])):
                    tally[name][got[0]] += got[1]
    out = {}
    for name, values in tally.items():
        v, n = values.most_common(1)[0]
        if plausible_offset(name, v) and n >= 0.75 * sum(values.values()):
            out[name] = (v, f"vote ({n} acces)", 1.0)
    return out


def present_interval_offset(img, near):
    """Decalage, dans le D3DDevice, du champ PresentationInterval, ou None. L'emetteur du flip le lit puis le compare a 0, 1 et 2
    (lwz rX,D ; cmplwi rX,0 ; bc ; cmplwi rX,1 ; bc ; cmplwi rX,2 ; bc) ; plusieurs suites semblables : la plus proche de Swap."""
    words = img.text_words
    hits = []
    for i in range(len(words) - 6):
        x = words[i]
        if x >> 26 != 32:      # lwz
            continue
        reg, disp = x >> 21 & 31, x & 0xFFFF
        if not 0x3000 <= disp < 0x8000 or disp & 3:
            continue
        cmp_reg = 10 << 26 | reg << 16      # cmplwi crN,reg,k (champ cr quelconque)
        if all(words[i + 1 + 2 * k] & ~(7 << 23) == cmp_reg | k and words[i + 2 + 2 * k] >> 26 == 16 for k in range(3)):
            hits.append((abs(img.addr_of(i) - near), disp))
    return min(hits)[1] if hits else None


GAMMA_ROLES = ["SetGammaRamp", "SetPWLGamma"]


def gamma_ramp_functions(img):
    """D3DDevice_SetGammaRamp / SetPWLGamma, retrouvees par leur structure, sans signature : {role: (adresse, decalage)}.

    D3D compose la rampe du jeu avec le gamma de l'ecran (« composeur » : appelle VdGetCurrentDisplayGamma, directement ou un
    niveau plus bas, et boucle sur 256 entrees, ou 128 segments pour la variante PWL). Les deux fonctions publiques, petites,
    l'appellent puis rangent les 1536 octets (3 canaux de 256 mots) dans le peripherique : `addi rX,rDev,decalage`."""
    thunks = {a for a in img.thunks if img.thunk_name(a) == "VdGetCurrentDisplayGamma"}
    if not thunks:
        return {}
    calls, words = {}, {}
    for s in img.fstarts:
        words[s] = img.words(s, img.flen[s] // 4)
        calls[s] = {branch_target(s + 4 * k, w) for k, w in enumerate(words[s]) if w >> 26 == 18 and w & 1}
    direct = {s for s, c in calls.items() if c & thunks}
    composers = direct | {s for s, c in calls.items() if c & direct}
    li = lambda s, v: any(w >> 26 == 14 and not w >> 16 & 31 and w & 0xFFFF == v for w in words[s])
    found = collections.defaultdict(list)
    for s, c in calls.items():
        if len(words[s]) > 100 or not li(s, 1536):
            continue
        offsets = [w & 0xFFFF for w in words[s] if w >> 26 == 14 and w >> 16 & 31 > 1 and 0x3000 <= w & 0xFFFF < 0x8000]
        used = [t for t in c & composers if li(t, 128) or li(t, 256)]
        if len(offsets) == 1 and len(used) == 1:
            found[GAMMA_ROLES[li(used[0], 128)]].append((s, offsets[0]))
    return {role: hits[0] for role, hits in found.items() if len(hits) == 1}


def familles_experimentales(sigs, xdk_build, vertex_shader):
    """Familles experimentales qui concernent cette image : meme XDK, ou meme disposition du peripherique (decalage du vertex shader).
    La XDK seule ne suffit pas : Trials Evolution a la disposition de Trials Fusion (+13072) avec une XDK anterieure, et passait par les
    crochets D3D qui n'y voient aucun shader. Une autre disposition n'est pas concernee (une fonction de Skate peut correspondre a une
    signature de Trials Fusion)."""
    out = set()
    for s in sigs:
        if not s.get("experimental"):
            continue
        dispositions = {sig["fields"]["vertex_shader"]["ref"] for sig in s.get("signatures", {}).values()
                        if "vertex_shader" in (sig.get("fields") or {})}
        if s.get("xdk_build") == xdk_build or vertex_shader in dispositions:
            out.add(s["family"])
    return out


def analyze(img, sigs):
    """Rapport complet : fonctions, decalages lus, disposition de l'ombre, verdict `supported` et raison."""
    res = match_image(img, sigs)
    # un champ peut etre lu par plusieurs roles : la valeur plausible du role le plus sur l'emporte
    offsets = {}
    for role, r in res.items():
        for k, v in r["fields"].items():
            if plausible_offset(k, v) and r["confidence"] >= FIELD_MIN_CONFIDENCE and (k not in offsets or r["confidence"] > offsets[k][2]):
                offsets[k] = (v, role, r["confidence"])
    offsets.update(vote_fields(res, sigs))
    if "Swap" in res and (interval := present_interval_offset(img, res["Swap"]["addr"])):
        offsets["present_interval"] = (interval, "emetteur du flip", 1.0)
    roles_out = {}
    for role, r in res.items():
        roles_out[role] = {"addr": f"0x{r['addr']:08X}", "score": r["score"], "confidence": r["confidence"], "family": r["family"],
                           "checks": r["checks"], "margin": r["margin"]}
    sure = lambda r: r in res and res[r]["confidence"] >= MIN_CONFIDENCE
    missing = [r for r in REQUIRED_ROLES if r not in res]
    weak = [r for r in REQUIRED_ROLES if r in res and not sure(r)]
    optional_missing = [r for r in OPTIONAL_ROLES if not sure(r)]
    if sure("EndVertices") and not (sure("BeginVertices") and res["EndVertices"].get("relation")):
        optional_missing.append("EndVertices")     # fonction minuscule : n'a de sens qu'a la suite de BeginVertices
    reasons = []
    if missing:
        reasons.append("fonctions D3D introuvables : " + ", ".join(missing))
    if weak:
        reasons.append("fonctions D3D a faible confiance (< %.2f) : " % MIN_CONFIDENCE +
                       ", ".join(f"{r} ({res[r]['confidence']:.2f})" for r in weak))
    # `supported` : rendu par les crochets D3D ; sinon le jeu est rendu depuis son flux de commandes (PM4, games/_generic/native/pm4_gpu.cpp)
    # famille expérimentale (crochets D3D non validés) : écartée, comme un rôle manquant
    xdk_build, xdk_text = estimate_xdk(img.libs)
    flat = {k: v[0] for k, v in offsets.items()}
    experimental = familles_experimentales(sigs, xdk_build, flat.get("vertex_shader"))
    used_exp = sorted({r["family"] for r in res.values()} & experimental)
    if used_exp:
        reasons.append(f"XDK {xdk_text} : signatures expérimentales ({', '.join(used_exp)}), rendu natif non validé")
    unread = [k for k in REQUIRED_OFFSETS + FREE_OFFSETS if k not in flat]
    if unread:
        reasons.append("decalages du peripherique non lus dans le code du jeu : " + ", ".join(unread))
    gamma = gamma_ramp_functions(img)
    for role, (addr, disp) in gamma.items():
        roles_out[role] = {"addr": f"0x{addr:08X}", "score": 1.0, "confidence": 1.0, "family": "structure", "checks": "0/0", "margin": None}
        flat["gamma_ramp"] = disp
        offsets["gamma_ramp"] = (disp, role, 1.0)
    optional_missing += [r for r in GAMMA_ROLES if r not in gamma]
    block = constant_block(img, res, offsets)
    layout = device_layout(flat, block and block[0])
    return {"xdk": estimate_xdk(img.libs)[1], "libs": [f"{n} {v}" for n, v in img.libs if n in ("D3D9", "XGRAPHC", "D3DX9", "XBOXKRNL")],
            "roles": roles_out, "draw_indexed_base_arg": "DrawIndexedVertices" not in res or
            indexed_draw_has_base(img.words(res["DrawIndexedVertices"]["addr"], 60)), "offsets": flat, "offset_sources": {k: v[1] for k, v in offsets.items()} | ({"constant_block": block[1]} if block else {}), "layout": layout,
            "missing": missing, "weak": weak, "optional_missing": sorted(set(optional_missing)),
            "supported": not reasons, "reason": " ; ".join(reasons), "_raw": res}


PROFILE_ROLE = {"BeginVertices": "BeginVertices", "DrawIndexedVertices": "DrawIndexedVertices", "DrawVertices": "DrawVertices",
                "EndVertices": "EndVertices", "ClearF": "Clear", "BeginTiling": "BeginTiling", "Resolve": "Resolve", "Swap": "Swap",
                "CreateVertexShader": "CreateVertexShaderInner", "CreatePixelShader": "CreatePixelShaderInner",
                "SetPixelShader": "SetPixelShader", "SetVertexShader": "SetVertexShader", "vblank_handler": "VblankHandler",
                "wait_fence": "WaitFence", "wait_drain": "WaitDrain", "wait_second": "WaitSecond"}


def compare_profile(report, profile_path):
    """Tableau attendu/trouve contre un d3d_profile.toml (recette) : [(nom, attendu, trouve, ok)]."""
    prof = tomllib.load(open(profile_path, "rb"))
    rows = []
    want = dict(prof.get("functions", {}))
    for k in ("vblank_handler", "wait_fence", "wait_drain", "wait_second"):
        want[k] = prof["null_gpu"][k]
    for key, a in want.items():
        role = PROFILE_ROLE.get(key)
        got = report["roles"].get(role, {}).get("addr") if role else None
        rows.append((f"{key} -> {role}", a.upper().replace("0X", "0x"), got, bool(got) and int(got, 16) == int(a, 16)))
    for key in ("fence_ptr", "fence_value", "drain_ptr_word", "second_word"):
        rows.append((f"null_gpu.{key}", prof["null_gpu"][key], report["offsets"].get(key), prof["null_gpu"][key] == report["offsets"].get(key)))
    for k, v in CANONICAL_LAYOUT.items():
        rows.append((f"ombre.{k}", v, report["offsets"].get(k), v == report["offsets"].get(k)))
    return rows


def learn(img, family, refs_path, section=None):
    """Construit le fichier de signatures d'une famille a partir de references.toml (adresses connues) et d'une image."""
    refs = tomllib.load(open(refs_path, "rb"))[section or family]
    sigs = {}
    fields_by_role = collections.defaultdict(dict)
    for name, (role, value, kind) in refs.get("fields", {}).items():
        fields_by_role[role][name] = (value, kind)
    term = set(refs.get("terminator", []))
    for role, addr in refs["roles"].items():
        extra = {"ref_addr": addr}
        if role in refs.get("relations", {}):
            kind, other = refs["relations"][role][:2]
            extra["relation"] = {"kind": kind, "role": other}
        sigs[role] = build_signature(img, addr, role, fields_by_role.get(role), extra, terminator=role in term)
    nd, ver = estimate_xdk(img.libs)
    if nd is None:      # image decodee sans ses bibliotheques (.bin seul) : le build vient de references.toml, sinon la famille experimentale n'est plus reconnue
        nd = refs.get("xdk_build")
    return {"family": family, "description": refs.get("description", ""), "xdk": ver, "xdk_build": nd, "signatures": sigs,
            "experimental": bool(refs.get("experimental", False))}


def xex_of_image(path):
    """XEX d'une image decodee : `default.xex` a cote, sinon celui note par le cache du jeu (<cache>/image/x.bin, <cache>/source.json)."""
    here = os.path.dirname(os.path.abspath(path))
    beside = os.path.join(here, "default.xex")
    if os.path.isfile(beside):
        return beside
    try:
        with open(os.path.join(os.path.dirname(here), "source.json"), encoding="utf-8") as f:
            xex = json.load(f).get("xex")
    except (OSError, ValueError):
        return None
    return xex if xex and os.path.isfile(xex) else None


def load_image(source, work=None, xex=None):
    """Chemin d'un .xex (decode par runtime) ou d'une image .bin/.pe deja decodee -> Image."""
    if source.lower().endswith((".bin", ".pe")):
        xex = xex or xex_of_image(source)
        if not xex:
            print(f"{source} : pas de XEX associe (--xex), imports du noyau et XDK inconnus : confiance sous-estimee", file=sys.stderr)
        return Image(source, xex=xex)
    with tempfile.TemporaryDirectory(prefix="d3dmatch-") as tmp:     # Image lit tout le fichier : rien a garder
        return Image(decode_xex(source, os.path.join(work or tmp, "image")), xex=source)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    m = sub.add_parser("match")
    m.add_argument("source")
    m.add_argument("--sigs", default=SIGDIR)
    m.add_argument("--exclude", action="append", default=[])
    m.add_argument("--json", action="store_true")
    a_ = sub.add_parser("analyze")
    a_.add_argument("source")
    a_.add_argument("--sigs", default=SIGDIR)
    a_.add_argument("--exclude", action="append", default=[])
    c_ = sub.add_parser("compare")
    c_.add_argument("source")
    c_.add_argument("profile")
    c_.add_argument("--sigs", default=SIGDIR)
    c_.add_argument("--exclude", action="append", default=[])
    l = sub.add_parser("learn")
    l.add_argument("source")
    l.add_argument("--family", required=True)
    l.add_argument("--refs", default=os.path.join(SIGDIR, "references.toml"))
    l.add_argument("--out", default=None)
    for sp in (m, a_, c_, l):
        sp.add_argument("--xex", help="XEX d'une image .bin (imports, XDK) ; trouve seul a cote de l'image ou par le source.json du cache")
    args = ap.parse_args()
    if args.cmd == "learn":
        img = load_image(args.source, xex=args.xex)
        if not img.thunks:
            ap.error("learn : XEX introuvable a cote de l'image, la famille perdrait ses imports du noyau (--xex)")
        out = learn(img, args.family, args.refs)
        path = args.out or os.path.join(SIGDIR, args.family + ".json")
        with open(path, "w") as f:
            json.dump(out, f, separators=(",", ":"))
        print(f"{len(out['signatures'])} signatures -> {path} ({os.path.getsize(path)} octets)")
        return 0
    if args.cmd == "compare":
        img = load_image(args.source, xex=args.xex)
        rep = analyze(img, load_signatures(args.sigs, args.exclude))
        rows = compare_profile(rep, args.profile)
        for name, want, got, ok in rows:
            print(f"{'OK ' if ok else 'ECART'} {name:42s} attendu {want!s:12s} trouve {got}")
        print(f"{sum(r[3] for r in rows)}/{len(rows)} identiques")
        return 0 if all(r[3] for r in rows) else 1
    if args.cmd == "analyze":
        img = load_image(args.source, xex=args.xex)
        rep = analyze(img, load_signatures(args.sigs, args.exclude))
        rep.pop("_raw")
        print(json.dumps(rep, indent=1))
        return 0
    if args.cmd == "match":
        img = load_image(args.source, xex=args.xex)
        res = match_image(img, load_signatures(args.sigs, args.exclude))
        for role, r in res.items():
            detail = "" if r["loose"] == r["tight"] else f"(lache {r['loose']:.3f} serre {r['tight']:.3f}) "
            print(f"{role:28s} {r['addr']:08X} score {r['score']:.3f} {detail}"
                  f"conf {r['confidence']:.3f} marge {r['margin']} controles {r['checks']} champs {r['fields']}")


if __name__ == "__main__":
    sys.exit(main())
