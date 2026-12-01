#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Abaisse les versions de symboles glibc exigées par les ELF de l'AppImage (portabilité SteamOS).

L'AppImage est construite sur une Arch à jour (glibc 2.44 en 12/2026) ; SteamOS stable a une glibc plus ancienne (3.9 : 2.43).
Les seules exigences récentes relevées sont des fonctions mathématiques que glibc 2.43/2.44 a réversionnées (sqrtf, atan2f, acosf,
asinf, log10f@GLIBC_2.43, cosh, sinh@GLIBC_2.44 : nouvelles implantations sans l'enveloppe d'erreurs SVID). La version d'origine
(GLIBC_2.2.5 sur x86_64) existe toujours, même prototype : on redirige l'entrée de version (vernaux) vers elle. Seule une entrée dont
TOUS les symboles existent en GLIBC_2.2.5 dans la bibliothèque de référence de la machine de build est réécrite ; sinon elle est
signalée (code de sortie 1). Rien d'autre n'est touché (pas de patchelf requis).

usage : glibc_compat.py [--max 2.41] [--check] <elf>...
  --max   : version la plus récente tolérée (défaut 2.41 : SteamOS 3.8 et plus)
  --check : ne modifie rien, liste ce qui dépasse
"""
import argparse
import os
import struct
import sys

SHT_DYNSYM, SHT_VERDEF, SHT_VERNEED, SHT_VERSYM = 11, 0x6FFFFFFD, 0x6FFFFFFE, 0x6FFFFFFF
BASE = "GLIBC_2.2.5"
# Bibliothèques de référence : celles de la machine qui exécute l'outil (build de l'AppImage, ou le Deck après un lien de jeu)
REFS = {}
for _lib in ("libm.so.6", "libc.so.6"):
    for _d in ("/usr/lib", "/usr/lib64", "/lib/x86_64-linux-gnu", "/lib64"):
        if os.path.isfile(os.path.join(_d, _lib)):
            REFS[_lib] = os.path.join(_d, _lib)
            break


def elf_hash(name):
    h = 0
    for c in name.encode():
        h = ((h << 4) + c) & 0xFFFFFFFF
        g = h & 0xF0000000
        if g:
            h ^= g >> 24
        h &= ~g & 0xFFFFFFFF
    return h


def ver_tuple(v):
    try:
        return tuple(int(x) for x in v.split("_", 1)[1].split("."))
    except (IndexError, ValueError):
        return ()


_ref_cache = {}


def sections(data):
    e_shoff, = struct.unpack_from("<Q", data, 0x28)
    e_shentsize, e_shnum = struct.unpack_from("<HH", data, 0x3A)
    out = []
    for i in range(e_shnum):
        name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from("<IIQQQQIIQQ", data, e_shoff + i * e_shentsize)
        out.append((typ, off, size, link, entsize))
    return out


def cstr_at(data, off):
    return data[off:data.index(b"\0", off)].decode()


def ref_exports(lib):
    """(symbole, version) définis par la bibliothèque de référence (lecture directe de .gnu.version_d : pas d'objdump, absent de SteamOS)."""
    if lib not in _ref_cache:
        data = open(REFS[lib], "rb").read()
        secs = sections(data)
        vd = next(s for s in secs if s[0] == SHT_VERDEF)
        vs = next(s for s in secs if s[0] == SHT_VERSYM)
        ds = next(s for s in secs if s[0] == SHT_DYNSYM)
        vstr, dstr = secs[vd[3]][1], secs[ds[3]][1]
        names, o = {}, vd[1]
        while True:
            vd_version, vd_flags, vd_ndx, vd_cnt, vd_hash, vd_aux, vd_next = struct.unpack_from("<HHHHIII", data, o)
            names[vd_ndx] = cstr_at(data, vstr + struct.unpack_from("<I", data, o + vd_aux)[0])
            if not vd_next:
                break
            o += vd_next
        s = set()
        for i in range(ds[2] // 24):
            st_name, st_info, st_other, st_shndx = struct.unpack_from("<IBBH", data, ds[1] + i * 24)
            v = struct.unpack_from("<H", data, vs[1] + i * 2)[0] & 0x7FFF
            if st_shndx and v in names:
                s.add((cstr_at(data, dstr + st_name), names[v]))
        _ref_cache[lib] = s
    return _ref_cache[lib]


def process(path, maxv, check):
    data = bytearray(open(path, "rb").read())
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        return [], []
    secs = sections(data)
    vn =next((s for s in secs if s[0] == SHT_VERNEED), None)
    vs = next((s for s in secs if s[0] == SHT_VERSYM), None)
    ds = next((s for s in secs if s[0] == SHT_DYNSYM), None)
    if not vn or not vs or not ds:
        return [], []
    stroff = secs[vn[3]][1]
    dynstr_size = secs[vn[3]][2]

    def cstr(off):
        e = data.index(b"\0", stroff + off)
        return data[stroff + off:e].decode()

    base_off = data.find(BASE.encode() + b"\0", stroff, stroff + dynstr_size)
    # symboles par indice de version
    nsym = ds[2] // 24
    dstr = secs[ds[3]][1]
    by_idx = {}
    for i in range(nsym):
        st_name, st_info, st_other, st_shndx = struct.unpack_from("<IBBH", data, ds[1] + i * 24)
        v = struct.unpack_from("<H", data, vs[1] + i * 2)[0] & 0x7FFF
        if v > 1:
            e = data.index(b"\0", dstr + st_name)
            by_idx.setdefault(v, []).append((data[dstr + st_name:e].decode(), st_shndx))
    fixed, bad = [], []
    o = vn[1]
    while True:
        vn_version, vn_cnt, vn_file, vn_aux, vn_next = struct.unpack_from("<HHIII", data, o)
        lib = cstr(vn_file)
        a = o + vn_aux
        for _ in range(vn_cnt):
            vna_hash, vna_flags, vna_other, vna_name, vna_next = struct.unpack_from("<IHHII", data, a)
            ver = cstr(vna_name)
            if ver.startswith("GLIBC_") and ver_tuple(ver) > ver_tuple("GLIBC_" + maxv):
                syms = [n for n, shndx in by_idx.get(vna_other, [])]
                ok = (lib in REFS and base_off >= 0 and syms
                      and all(shndx == 0 for _, shndx in by_idx.get(vna_other, []))
                      and all((n, BASE) in ref_exports(lib) for n in syms))
                if ok:
                    fixed.append(f"{lib} {ver} -> {BASE} : {', '.join(sorted(syms))}")
                    if not check:
                        struct.pack_into("<IHHII", data, a, elf_hash(BASE), vna_flags, vna_other, base_off - stroff, vna_next)
                else:
                    bad.append(f"{lib} {ver} : {', '.join(sorted(syms)) or '(aucun symbole)'}")
            if not vna_next:
                break
            a += vna_next
        if not vn_next:
            break
        o += vn_next
    if fixed and not check:
        open(path, "wb").write(data)
    return fixed, bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--max", default="2.41")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("files", nargs="+")
    a = ap.parse_args()
    rc = 0
    for f in a.files:
        try:
            fixed, bad = process(f, a.max, a.check)
        except (OSError, ValueError, struct.error) as e:
            print(f"glibc_compat : {f} illisible ({e})", file=sys.stderr)
            continue
        for x in fixed:
            print(f"glibc_compat : {f} : {'à abaisser' if a.check else 'abaissé'} {x}")
        for x in bad:
            print(f"glibc_compat : {f} : EXIGE {x} (glibc > {a.max} requise)", file=sys.stderr)
            rc = 1
    sys.exit(rc)


if __name__ == "__main__":
    main()
