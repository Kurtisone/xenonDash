# SPDX-License-Identifier: GPL-3.0-or-later
"""Recolte generique des conteneurs de microcode Xenos (magie 0x102A11xx) : balayage binaire de tous les fichiers du jeu
(archives non compressees comprises), de l'image decodee du XEX et du dossier des shaders manques (journal d'execution).

  scan_shaders.py <dossier du jeu | -> <image decodee> <sortie> [<dossier shaders manques>]

Un conteneur est accepte quand sa taille (virtuelle + physique) tient dans le fichier et que l'un des deux champs suivants de
l'en-tete vaut 0x24 (taille de l'en-tete), comme les conteneurs de la XDK. Les archives compressees (RefPack, zlib...) ne sont pas
decompressees : leurs shaders arrivent par la boucle « jouer -> reconstruire » (la facade ecrit le microcode manquant).
Exception : les paquets `.pak` a entrees `LZX!` (Trials Fusion, data_shaders.pak : 30 conteneurs lisibles en clair sur 391) sont
decodes (LZX 128 Ko, cadrage XMemCompress) avant le balayage.
"""
import hashlib
import mmap
import os
import struct
import sys

MAGIC = b"\x10\x2a\x11"

# ---- Paquets `.pak` a entrees `LZX!` -------------------------------------------------------------------------------------
# En-tete : u32 0x12345678, u32 debut des donnees, u32 nombre d'entrees (little-endian) ; puis par entree 17 octets : hachage, taille
# stockee, taille reelle, drapeau (4 = compresse, 0 = brut), decalage. Entree compressee : `LZX!`, u32 taille reelle, u32 taille
# stockee - 12, puis des blocs XMemCompress `FF <taille reelle u16 BE> <taille stockee u16 BE> <flux LZX>` formant un seul flux LZX
# (fenetre 128 Ko, trames de 32 Ko, sans reinitialisation).
PAK_MAGIC = 0x12345678
PAK_WINDOW_BITS = 17
PAK_MAX_FILE = 16 << 20       # paquets plus gros (sauf nom « shader ») : non decodes
PAK_MAX_ENTRY = 1 << 20      # entrees plus grosses : pas des shaders, non decodees (le decodeur est en Python)


class LzxError(Exception):
    pass


def lzx_decode(src, out_size, window_bits=PAK_WINDOW_BITS):
    """Decodeur LZX (format de libmspack/XMemCompress, sans filtre E8) d'un flux unique de `out_size` octets."""
    npos = {20: 42, 21: 50}.get(window_bits, 2 * window_bits)    # nombre de « position slots » (libmspack)
    extra, base, total = [], [], 0
    for i in range(npos):
        e = 0 if i < 4 else min(17, (i - 2) // 2)
        extra.append(e)
        base.append(total)
        total += 1 << e
    nmain = 256 + 8 * npos
    n = len(src)
    st = {"pos": 0, "buf": 0, "nbits": 0}    # flux de mots little-endian de 16 bits lus du bit de poids fort

    def bits(k):
        while st["nbits"] < k:
            p = st["pos"]
            if p + 2 > n:
                raise LzxError("flux tronque")
            st["buf"] = (st["buf"] << 16) | src[p] | (src[p + 1] << 8)
            st["pos"] = p + 2
            st["nbits"] += 16
        st["nbits"] -= k
        v = st["buf"] >> st["nbits"]
        st["buf"] &= (1 << st["nbits"]) - 1
        return v

    def align():
        """Jette les bits restants du mot courant."""
        drop = st["nbits"] % 16
        st["nbits"] -= drop
        st["buf"] &= (1 << st["nbits"]) - 1

    def build(lengths):
        table, code = {}, 0
        for ln in range(1, max(lengths) + 1 if lengths else 1):
            for sym, l in enumerate(lengths):
                if l == ln:
                    table[(ln, code)] = sym
                    code += 1
            code <<= 1
        return table, (max(lengths) if lengths else 0)

    def sym_of(tree):
        table, maxlen = tree
        code = 0
        for ln in range(1, maxlen + 1):
            code = (code << 1) | bits(1)
            r = table.get((ln, code))
            if r is not None:
                return r
        raise LzxError("code de Huffman invalide")

    def read_lengths(lens, first, last):
        pre = build([bits(4) for _ in range(20)])
        i = first
        while i < last:
            z = sym_of(pre)
            if z == 17:
                run, val = bits(4) + 4, 0
            elif z == 18:
                run, val = bits(5) + 20, 0
            elif z == 19:
                run = bits(1) + 4
                val = (lens[i] - sym_of(pre) + 17) % 17
            else:
                run, val = 1, (lens[i] - z + 17) % 17
            if i + run > last:
                raise LzxError("longueurs hors bornes")
            lens[i:i + run] = [val] * run
            i += run

    out = bytearray()
    main_lens = [0] * nmain
    len_lens = [0] * 249
    r0 = r1 = r2 = 1
    remaining = blen = btype = 0
    main = length = aligned = None
    if bits(1):
        raise LzxError("filtre E8 non pris en charge")
    while len(out) < out_size:
        if remaining == 0:
            btype = bits(3)
            blen = remaining = (bits(16) << 8) | bits(8)
            if btype == 2:
                aligned = build([bits(3) for _ in range(8)])
            if btype in (1, 2):
                read_lengths(main_lens, 0, 256)
                read_lengths(main_lens, 256, nmain)
                read_lengths(len_lens, 0, 249)
                main = build(main_lens)
                length = build(len_lens)
            elif btype == 3:
                if st["nbits"] == 0:        # deja aligne : un mot de bourrage complet
                    st["pos"] += 2
                st["buf"] = st["nbits"] = 0
                p = st["pos"]
                if p + 12 > n:
                    raise LzxError("flux tronque")
                r0, r1, r2 = (int.from_bytes(src[p + 4 * k:p + 4 * k + 4], "little") for k in range(3))
                st["pos"] = p + 12
            else:
                raise LzxError("type de bloc inconnu")
        start = len(out)
        run = min(remaining, (start // 32768 + 1) * 32768 - start, out_size - start)
        if btype == 3:
            p = st["pos"]
            out += src[p:p + run]
            st["pos"] = p + run
            if run == remaining and blen & 1:
                st["pos"] += 1
        else:
            while len(out) < start + run:
                m = sym_of(main)
                if m < 256:
                    out.append(m)
                    continue
                m -= 256
                mlen = m & 7
                slot = m >> 3
                if mlen == 7:
                    mlen += sym_of(length)
                mlen += 2
                if slot == 0:
                    off = r0
                elif slot == 1:
                    off, r1, r0 = r1, r0, r1
                elif slot == 2:
                    off, r2, r0 = r2, r0, r2
                else:
                    e = extra[slot]
                    if btype == 2 and e >= 3:
                        v = ((bits(e - 3) << 3) if e > 3 else 0) + sym_of(aligned)
                    else:
                        v = bits(e) if e else 0
                    off = base[slot] - 2 + v
                    r2, r1, r0 = r1, r0, off
                if off <= 0 or off > len(out):
                    raise LzxError("correspondance invalide")
                for _ in range(mlen):
                    out.append(out[-off])
        if len(out) != start + run:
            raise LzxError("correspondance a cheval sur une trame")
        remaining -= run
        if len(out) % 32768 == 0:
            align()
    return bytes(out)


def pak_entries(buf):
    """Contenu decode des entrees d'un paquet `.pak` (generateur de bytes) ; vide si `buf` n'en est pas un."""
    if len(buf) < 12 or int.from_bytes(buf[0:4], "little") != PAK_MAGIC:
        return
    start = int.from_bytes(buf[4:8], "little")
    count = int.from_bytes(buf[8:12], "little")
    if start != 12 + 17 * count or start > len(buf):
        return
    for i in range(count):
        e = 12 + 17 * i
        csize = int.from_bytes(buf[e + 4:e + 8], "little")
        usize = int.from_bytes(buf[e + 8:e + 12], "little")
        flag = buf[e + 12]
        off = int.from_bytes(buf[e + 13:e + 17], "little")
        if off + csize > len(buf) or usize > PAK_MAX_ENTRY:
            continue
        data = buf[off:off + csize]
        if flag == 0:
            yield bytes(data)
        elif flag == 4 and data[:4] == b"LZX!":
            try:
                chunks, p = [], 12
                while p + 5 <= len(data) and data[p] == 0xFF:
                    c = (data[p + 3] << 8) | data[p + 4]
                    chunks.append(data[p + 5:p + 5 + c])
                    p += 5 + c
                yield lzx_decode(b"".join(chunks), int.from_bytes(data[4:8], "little"))
            except (LzxError, IndexError, KeyError):
                continue


def containers(buf):
    i = 0
    n = len(buf)
    while True:
        i = buf.find(MAGIC, i)
        if i < 0 or i + 0x28 > n:
            return
        flags, vsize, psize = struct.unpack_from(">III", buf, i)
        size = vsize + psize
        if ((flags & 0xFFFFFF00) == 0x102A1100 and flags & 0xFE == 0 and 0 < size <= n - i and size < 0x400000
                and 0x24 in struct.unpack_from(">II", buf, i + 12)):
            yield i, bytes(buf[i:i + size])
            i += size
        else:
            i += 1


def main():
    game, image, out = sys.argv[1:4]
    missing = sys.argv[4] if len(sys.argv) > 4 else None
    os.makedirs(out, exist_ok=True)
    seen = set()
    stats = {"files": 0, "bytes": 0, "image": 0, "game": 0, "missing": 0}

    def emit(data, tag):
        d = hashlib.sha1(data).hexdigest()
        if d in seen:
            return
        seen.add(d)
        kind = "ps" if (data[3] & 1) == 0 else "vs"
        with open(os.path.join(out, f"{tag}_{d[:16]}_{kind}.bin"), "wb") as f:
            f.write(data)
        stats[tag] += 1

    # image decodee du XEX
    with open(image, "rb") as f:
        for _, data in containers(f.read()):
            emit(data, "image")
    # fichiers du jeu
    if game and game != "-":
        for dp, _, files in os.walk(game):
            for name in sorted(files):
                p = os.path.join(dp, name)
                try:
                    size = os.path.getsize(p)
                    if size < 0x30:
                        continue
                    with open(p, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
                        stats["files"] += 1
                        stats["bytes"] += size
                        for _, data in containers(m):
                            emit(data, "game")
                        # paquet a entrees LZX : petit (<= PAK_MAX_FILE) ou nomme « shader » (data_shaders.pak, 0,5 Mo)
                        if size <= PAK_MAX_FILE or "shader" in name.lower():
                            for entry in pak_entries(m):
                                for _, data in containers(entry):
                                    emit(data, "game")
                except (OSError, ValueError):
                    continue
    # shaders manques (microcode ecrit par la facade pendant une partie)
    if missing and os.path.isdir(missing):
        for name in sorted(os.listdir(missing)):
            if name.endswith(".bin"):
                emit(open(os.path.join(missing, name), "rb").read(), "missing")
    print(f"{len(seen)} conteneurs : {stats['image']} dans l'image, {stats['game']} dans {stats['files']} fichiers "
          f"({stats['bytes'] / 1e6:.0f} Mo), {stats['missing']} manques ajoutes")


if __name__ == "__main__":
    main()
