# SPDX-License-Identifier: GPL-3.0-or-later
"""Recolte generique des conteneurs de microcode Xenos (magie 0x102A11xx) : balayage binaire de tous les fichiers du jeu
(archives non compressees comprises), de l'image decodee du XEX et du dossier des shaders manques (journal d'execution).

  scan_shaders.py <dossier du jeu | -> <image decodee> <sortie> [<dossier shaders manques> [<title ID>]]

Un conteneur est accepte quand sa taille (virtuelle + physique) tient dans le fichier et que l'un des deux champs suivants de
l'en-tete vaut 0x24 (taille de l'en-tete), comme les conteneurs de la XDK. Les autres archives compressees ne sont pas
decompressees : leurs shaders arrivent par la boucle « jouer -> reconstruire » (la facade ecrit le microcode manquant).
Exceptions : les archives EA BIG (`BIGF`/`BIG4`) a entrees RefPack sont decompressees (Skate) ; les paquets `.pak` a entrees `LZX!` (Trials Fusion, data_shaders.pak : 30 conteneurs lisibles en clair sur 391) sont
decodes (LZX 128 Ko, cadrage XMemCompress, avec ou sans signature `LZX!` ; zlib) avant le balayage, quelle que soit leur taille
(Trials Evolution, data.pak 208 Mo : 391 conteneurs, sans signature). Les paquets UE3 `.xxx` (Kinect Adventures!, 709 fichiers, 1,7 Go) sont lus
par leur table d'exports : seul l'export `SeekFreeShaderCache` est decode (blocs LZX de 128 Ko a la demande), en parallele.
Archives qui rangent les parties virtuelles d'un cote et les microcodes de l'autre (Crackdown : 555 conteneurs dans `vfx_shaders.spk` et
`RTWUberShader.bin`) : la region des microcodes est retrouvee par validation, sans connaitre le format (`split_containers`).
Paquets STFS d'un autre titre poses sur le disque (Kinect Adventures! : demos de Your Shape, Dance Central et Joy Ride, 1,4 Go) : ecartes
quand le title ID est donne, leurs shaders ne servent jamais au jeu.
"""
import array
import hashlib
import mmap
import multiprocessing
import os
import re
import struct
import sys
import zlib

MAGIC = b"\x10\x2a\x11"

# ---- Paquets `.pak` a entrees `LZX!` -------------------------------------------------------------------------------------
# En-tete : u32 0x12345678, u32 debut des donnees, u32 nombre d'entrees (little-endian) ; puis par entree 17 octets : hachage, taille
# stockee, taille reelle, drapeau (4 = compresse, 0 = brut), decalage. Entree compressee : `LZX!`, u32 taille reelle, u32 taille
# stockee - 12, puis des blocs XMemCompress `FF <taille reelle u16 BE> <taille stockee u16 BE> <flux LZX>` formant un seul flux LZX
# (fenetre 128 Ko, trames de 32 Ko, sans reinitialisation).
PAK_MAGIC = 0x12345678
PAK_WINDOW_BITS = 17
PAK_PART_SIZE = 16 << 20      # paquet plus gros : decode en plusieurs taches (le decodeur est en Python)
PAK_MAX_ENTRY = 1 << 20      # entrees plus grosses : pas des shaders, non decodees (le decodeur est en Python)


class LzxError(Exception):
    pass


def lzx_decode(src, out_size, window_bits=PAK_WINDOW_BITS):
    """Decodeur LZX (format de libmspack/XMemCompress, sans filtre E8) d'un flux unique de `out_size` octets ; Huffman par tables."""
    npos = {20: 42, 21: 50}.get(window_bits, 2 * window_bits)
    extra, base, total = [], [], 0
    for i in range(npos):
        e = 0 if i < 4 else min(17, (i - 2) // 2)
        extra.append(e)
        base.append(total)
        total += 1 << e
    nmain = 256 + 8 * npos
    n = len(src)
    # mots de 16 bits little-endian lus du bit de poids fort ; flux prolonge de zeros (un code peut deborder la fin)
    words = [src[i] | (src[i + 1] << 8) for i in range(0, n - 1, 2)]
    nw = len(words)
    buf = nbits = wpos = 0
    PAD = 4

    def build(lengths):
        m = max(lengths) if lengths else 0
        if m == 0:
            return (0, [])
        size = 1 << m
        table = [None] * size
        code = 0
        for ln in range(1, m + 1):
            sh = m - ln
            for sym, l in enumerate(lengths):
                if l == ln:
                    start = code << sh
                    if start >= size:
                        raise LzxError("code de Huffman invalide")
                    table[start:start + (1 << sh)] = [(sym, ln)] * (1 << sh)
                    code += 1
            code <<= 1
        return (m, table)

    out = bytearray()
    main_lens = [0] * nmain
    len_lens = [0] * 249
    r0 = r1 = r2 = 1
    remaining = blen = btype = 0
    main = length = aligned = None

    def need(k):
        nonlocal buf, nbits, wpos
        while nbits < k:
            if wpos < nw:
                w = words[wpos]
            elif wpos < nw + PAD:
                w = 0
            else:
                raise LzxError("flux tronque")
            buf = (buf << 16) | w
            wpos += 1
            nbits += 16

    def bits(k):
        nonlocal buf, nbits
        need(k)
        nbits -= k
        v = buf >> nbits
        buf &= (1 << nbits) - 1
        return v

    def sym_of(tree):
        nonlocal buf, nbits
        m, table = tree
        if m == 0:
            raise LzxError("code de Huffman invalide")
        need(m)
        e = table[(buf >> (nbits - m)) & ((1 << m) - 1)]
        if e is None:
            raise LzxError("code de Huffman invalide")
        nbits -= e[1]
        buf &= (1 << nbits) - 1
        return e[0]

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
                if nbits == 0:
                    wpos += 1
                buf = nbits = 0
                p = wpos * 2
                if p + 12 > n:
                    raise LzxError("flux tronque")
                r0, r1, r2 = (int.from_bytes(src[p + 4 * k:p + 4 * k + 4], "little") for k in range(3))
                wpos = (p + 12) // 2
            else:
                raise LzxError("type de bloc inconnu")
        start = len(out)
        run = min(remaining, (start // 32768 + 1) * 32768 - start, out_size - start)
        if btype == 3:
            p = wpos * 2
            out += src[p:p + run]
            p += run
            if run == remaining and blen & 1:
                p += 1
            wpos = p // 2
        else:
            mm, mt = main
            end = start + run
            while len(out) < end:
                if nbits < mm:
                    need(mm)
                e = mt[(buf >> (nbits - mm)) & ((1 << mm) - 1)]
                if e is None:
                    raise LzxError("code de Huffman invalide")
                nbits -= e[1]
                buf &= (1 << nbits) - 1
                m = e[0]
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
                    ex = extra[slot]
                    if btype == 2 and ex >= 3:
                        v = ((bits(ex - 3) << 3) if ex > 3 else 0) + sym_of(aligned)
                    else:
                        v = bits(ex) if ex else 0
                    off = base[slot] - 2 + v
                    r2, r1, r0 = r1, r0, off
                if off <= 0 or off > len(out):
                    raise LzxError("correspondance invalide")
                if off >= mlen:
                    out += out[-off:len(out) - off + mlen]
                else:
                    for _ in range(mlen):
                        out.append(out[-off])
        if len(out) != start + run:
            raise LzxError("correspondance a cheval sur une trame")
        remaining -= run
        if len(out) % 32768 == 0:
            drop = nbits % 16
            nbits -= drop
            buf &= (1 << nbits) - 1
    return bytes(out)


# ---- Paquets UE3 `.xxx` (Kinect Adventures! : 709 fichiers CookedXenon, 3 244 shaders dans les `SeekFreeShaderCache`) ----------
# En-tete en clair (tout en grand-boutiste) : tag 0x9E2A83C1, version u16 (0x11 licence, 0x288 = 648), taille d'en-tete, FString
# (dossier), indicateurs, (nombre, decalage) des noms / exports / imports, dependances, 4 u32, GUID 16, generations (u32 n, 12 o chacune),
# moteur u32, cuiseur u32, CompressionFlags u32 (4 = LZX), puis tableau de fragments {decalage decompresse, taille, decalage comprime,
# taille comprimee}. Les decalages des exports sont en coordonnees decompressees : [0, decalage du fragment 0) = en-tete en clair, puis
# les fragments. Fragment comprime : tag, taille de bloc 131072, total comprime, total decompresse, {comprime, decompresse} par bloc,
# puis les blocs : chacun est un flux LZX independant (fenetre 128 Ko) decoupe en trames XMemCompress, `<u16 BE taille>` (trame de 32 Ko)
# ou `FF <u16 BE reelle> <u16 BE stockee>`, sans l'en-tete `LZX!` des `.pak` ; 0 = fin. Certains petits paquets (Core, Engine...) sont
# un seul fragment sans en-tete de paquet (octets 4-8 = 0x20000) dont le contenu decode est le paquet complet (CompressionFlags 0).
# Les shaders sont tous dans l'export `SeekFreeShaderCache` : seuls les blocs qui le couvrent (et ceux des tables d'en-tete) sont decodes.
UE3_TAG = 0x9E2A83C1
UE3_BLOCK = 131072
SHADER_CACHE_SUFFIX = "ShaderCache"


def xcompress_unframe(blk):
    """Concatene les charges des trames XMemCompress d'un bloc (`<u16 BE>` ou `FF <u16 BE> <u16 BE>` + flux LZX)."""
    p, parts = 0, []
    while p + 2 <= len(blk):
        if blk[p] == 0xFF:
            c, h = int.from_bytes(blk[p + 3:p + 5], "big"), 5
        else:
            c, h = int.from_bytes(blk[p:p + 2], "big"), 2
        if c == 0 or p + h + c > len(blk):
            break
        parts.append(blk[p + h:p + h + c])
        p += h + c
    return b"".join(parts)


class Ue3Package:
    """Lecture a la demande d'un paquet UE3 : `read(off, size)` en coordonnees decompressees, blocs decodes une seule fois."""

    def __init__(self, buf):
        if len(buf) < 0x30 or int.from_bytes(buf[0:4], "big") != UE3_TAG:
            raise ValueError("pas un paquet UE3")
        self.buf, self.cache, self.chunks = buf, {}, []
        if int.from_bytes(buf[4:8], "big") == UE3_BLOCK:       # paquet entier comprime : un fragment dont le contenu est le paquet
            self.head = b""
            self.chunks.append((0, struct.unpack_from(">I", buf, 12)[0], 0))
            self.summary = self.read(0, 0x200)
            return
        self.summary = buf
        p = 12 + 4 + struct.unpack_from(">i", buf, 12)[0] + 4 + 7 * 4 + 16 + 16
        gen = struct.unpack_from(">I", buf, p)[0]
        p += 4 + 12 * gen + 8
        flags, count = struct.unpack_from(">II", buf, p)
        if flags not in (0, 4) or count > 4096:
            raise ValueError("indicateurs de compression inconnus")
        self.head = b""
        if flags == 4:
            for i in range(count):
                uo, us, co, cs = struct.unpack_from(">4I", buf, p + 8 + 16 * i)
                self.chunks.append((uo, us, co))
            self.head = bytes(buf[:self.chunks[0][0]]) if self.chunks else b""

    def _block(self, ci, bi):
        key = (ci, bi)
        if key not in self.cache:
            uo, us, co = self.chunks[ci]
            tag, bs, _, ut = struct.unpack_from(">4I", self.buf, co)
            if tag != UE3_TAG or bs != UE3_BLOCK:
                raise LzxError("fragment UE3 inconnu")
            nb = (ut + bs - 1) // bs
            p = co + 16 + 8 * nb
            for k in range(bi):
                p += struct.unpack_from(">I", self.buf, co + 16 + 8 * k)[0]
            c, u = struct.unpack_from(">II", self.buf, co + 16 + 8 * bi)
            self.cache[key] = lzx_decode(xcompress_unframe(self.buf[p:p + c]), u, PAK_WINDOW_BITS)
        return self.cache[key]

    def read(self, off, size):
        if not self.chunks:
            return bytes(self.buf[off:off + size])
        out = bytearray()
        end = off + size
        if off < self.chunks[0][0]:
            out += self.head[off:min(end, len(self.head))]
            off = len(out) + off
        for ci, (uo, us, _) in enumerate(self.chunks):
            if off >= end:
                break
            if off >= uo + us or end <= uo:
                continue
            for bi in range((off - uo) // UE3_BLOCK, (min(end, uo + us) - uo - 1) // UE3_BLOCK + 1):
                blk = self._block(ci, bi)
                lo = max(off, uo + bi * UE3_BLOCK)
                hi = min(end, uo + bi * UE3_BLOCK + len(blk))
                out += blk[lo - uo - bi * UE3_BLOCK:hi - uo - bi * UE3_BLOCK]
                off = hi
        return bytes(out)


def ue3_shader_caches(buf):
    """Generateur du contenu (octets decodes) des exports `*ShaderCache` d'un paquet UE3 ; vide si ce n'en est pas un."""
    try:
        pkg = Ue3Package(buf)
        if pkg.chunks and pkg.chunks[0][0] == 0:               # paquet entier : l'en-tete est le contenu decode
            s = pkg.read(0, 0x100)
        else:
            s = pkg.summary
        p = 12 + 4 + struct.unpack_from(">i", s, 12)[0]
        _, name_n, name_o, exp_n, exp_o, imp_n, imp_o = struct.unpack_from(">7I", s, p)
        if name_n > 100000 or exp_n > 100000:
            return
        # table des noms : FString + 8 octets ; on lit d'abord par morceaux jusqu'a la fin de la table
        ends = [o for o in (exp_o, imp_o) if o > name_o]    # la table des noms precede imports et exports
        names, data = [], pkg.read(name_o, min(ends) - name_o if ends else 0)
        r = 0
        for _ in range(name_n):
            ln = struct.unpack_from(">i", data, r)[0]
            r += 4
            if ln > 0:
                names.append(data[r:r + ln - 1].decode("latin1"))
                r += ln
            else:
                names.append(data[r:r - 2 * ln - 2].decode("utf-16-be"))
                r += -2 * ln
            r += 8
        wanted = {i for i, n in enumerate(names) if n.endswith(SHADER_CACHE_SUFFIX)}
        if not wanted:
            return
        q = exp_o
        for _ in range(exp_n):
            head = pkg.read(q, 48)
            nm = struct.unpack_from(">i", head, 12)[0]
            size, off, _, nn = struct.unpack_from(">iiII", head, 32)
            q += 68 + 4 * nn
            if nm in wanted and 0 < size < (64 << 20):
                yield pkg.read(off, size)
    except (LzxError, struct.error, ValueError, IndexError, OverflowError):
        return


def pak_entries(buf, part=0, parts=1):
    """Contenu decode des entrees d'un paquet `.pak` (generateur de bytes) ; vide si `buf` n'en est pas un. `parts` > 1 :
    seulement une entree sur `parts`, a partir de la `part`-ieme."""
    if len(buf) < 12 or int.from_bytes(buf[0:4], "little") != PAK_MAGIC:
        return
    start = int.from_bytes(buf[4:8], "little")
    count = int.from_bytes(buf[8:12], "little")
    if start != 12 + 17 * count or start > len(buf):
        return
    for i in range(part, count, parts):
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
        elif flag == 1:         # Trials HD : zlib
            try:
                yield zlib.decompressobj().decompress(data, usize)
            except zlib.error:
                continue
        elif flag == 4:
            try:
                if data[:4] == b"LZX!":
                    chunks, p = [], 12
                    while p + 5 <= len(data) and data[p] == 0xFF:
                        c = (data[p + 3] << 8) | data[p + 4]
                        chunks.append(data[p + 5:p + 5 + c])
                        p += 5 + c
                    yield lzx_decode(b"".join(chunks), int.from_bytes(data[4:8], "little"))
                elif (len(data) >= 8 and int.from_bytes(data[:4], "little") == usize          # Trials Evolution : meme flux,
                        and int.from_bytes(data[4:8], "little") == csize - 8):                  # sans signature
                    yield lzx_decode(xcompress_unframe(data[8:]), usize)
            except (LzxError, IndexError, KeyError):
                continue


# ---- Archives EA BIG (`BIGF`/`BIG4`, Skate : 39 fichiers `.big`) a entrees RefPack ----------------------------------------
# En-tete : magie, u32 taille, u32 nombre d'entrees (grand-boutiste) a l'octet 8 ; a partir de l'octet 16, par entree : u32 decalage,
# u32 taille, nom termine par zero. Entree RefPack (QFS) : `<drapeaux> FB <taille reelle 3 ou 4 o>` puis commandes litteraux/copies.
# Format et decodeur repris de Skate1Native (Kurtisone/Skate1Recompiled, GPL-3.0, commit 81805f51).
BIG_MAGICS = (b"BIGF", b"BIG4")
REFPACK_FLAGS = (0x10, 0x11, 0x90, 0x91)
REFPACK_MAX = 256 << 20


def refpack_decode(src):
    flags = src[0]
    width = 4 if flags & 0x80 else 3
    pos = 2 + (width if flags & 0x01 else 0)
    size = int.from_bytes(src[pos:pos + width], "big")
    pos += width
    if size > REFPACK_MAX:
        raise ValueError("taille RefPack invraisemblable")
    out, n = bytearray(), len(src)
    while pos < n and len(out) < size:
        b0 = src[pos]
        if b0 < 0x80:
            b1 = src[pos + 1]
            plain, copy, dist = b0 & 3, ((b0 >> 2) & 7) + 3, ((b0 & 0x60) << 3) + b1 + 1
            pos += 2
        elif b0 < 0xC0:
            b1, b2 = src[pos + 1], src[pos + 2]
            plain, copy, dist = b1 >> 6, (b0 & 0x3F) + 4, ((b1 & 0x3F) << 8) + b2 + 1
            pos += 3
        elif b0 < 0xE0:
            b1, b2, b3 = src[pos + 1], src[pos + 2], src[pos + 3]
            plain, copy, dist = b0 & 3, ((b0 & 0x0C) << 6) + b3 + 5, ((b0 & 0x10) << 12) + (b1 << 8) + b2 + 1
            pos += 4
        else:
            plain, copy, dist = ((b0 & 0x1F) << 2) + 4 if b0 < 0xFC else b0 & 3, 0, 0
            pos += 1
        out += src[pos:pos + plain]
        pos += plain
        if copy:
            start = len(out) - dist
            if start < 0:
                raise ValueError("correspondance RefPack hors bornes")
            out += out[start:start + copy] if dist >= copy else (out[start:] * (copy // dist + 1))[:copy]
        if b0 >= 0xFC:
            break
    return bytes(out[:size])


def big_entries(buf):
    """Contenu decode des entrees RefPack d'une archive BIG (les entrees en clair sont deja vues par le balayage du fichier) ;
    vide si `buf` n'en est pas une."""
    if len(buf) < 16 or bytes(buf[0:4]) not in BIG_MAGICS:
        return
    count = int.from_bytes(buf[8:12], "big")
    pos = 16
    for _ in range(min(count, 1 << 20)):
        if pos + 8 > len(buf):
            return
        off, size = struct.unpack_from(">II", buf, pos)
        end = buf.find(b"\0", pos + 8)
        if end < 0:
            return
        pos = end + 1
        head = bytes(buf[off:off + 2])
        if off + size <= len(buf) and size > 5 and head[1:] == b"\xfb" and head[0] in REFPACK_FLAGS:
            try:
                yield refpack_decode(bytes(buf[off:off + size]))
            except (ValueError, IndexError):
                continue


def container_headers(buf):
    """(decalage, taille virtuelle, taille physique) de chaque en-tete de conteneur plausible, dans l'ordre du fichier."""
    i = 0
    n = len(buf)
    while True:
        i = buf.find(MAGIC, i)
        if i < 0 or i + 0x28 > n:
            return
        flags, vsize, psize = struct.unpack_from(">III", buf, i)
        size = vsize + psize
        # bit 0 : vertex shader ; bit 4 : informations de debogage (chemin du .updb), meme disposition (bibliotheque NUI des jeux Kinect)
        if (flags & 0xFFFFFFEE == 0x102A1100 and 0 < size <= n - i and size < 0x400000
                and (0x24 in struct.unpack_from(">III", buf, i + 12) or bare_container(buf, i, vsize, psize))):
            # Partie physique ailleurs dans le fichier : l'en-tete suivant peut commencer avant i + size.
            i += (yield i, vsize, psize) or size
        else:
            i += 1


def containers(buf, stats=None):
    """Conteneurs entiers de `buf` : (decalage, octets). Ceux dont le microcode ne suit pas l'en-tete sont recomposes ; un conteneur dont
    le microcode reste introuvable est rendu tel quel (XenosRecomp l'ecarte et le dit)."""
    orphans = []
    headers = container_headers(buf)
    step = None
    while True:
        try:
            i, vsize, psize = headers.send(step)
        except StopIteration:
            break
        step = None
        data = bytes(buf[i:i + vsize + psize])
        if microcode_ok(container_microcode(data)):
            yield i, data
        else:
            orphans.append((i, vsize, psize))
            step = max(4, vsize)
    if orphans:
        found = split_containers(buf, orphans)
        if stats is not None:
            stats["split"] = stats.get("split", 0) + len(found)
            stats["lost"] = stats.get("lost", 0) + len(orphans) - len(found)
        for i, vsize, psize in orphans:
            at = found.get(i)
            yield i, bytes(buf[i:i + vsize]) + bytes(buf[at:at + psize]) if at is not None else bytes(buf[i:i + vsize + psize])


# Conteneurs eclates : une archive peut ecrire toutes les parties virtuelles, puis toutes les parties physiques, dans le meme ordre et
# alignees (mesure : Crackdown, 0x20). Le premier microcode est cherche dans le fichier ; les suivants doivent alors tomber juste.
SPLIT_ALIGN = (4, 16, 32, 64, 128, 256, 2048, 4096)
SPLIT_WINDOW = 64 << 20
SPLIT_MIN_CHAIN = 4         # un ou deux microcodes valides de suite peuvent etre un hasard
SPLIT_MIN_ALONE = 12        # instructions d'un conteneur seul : plus court, un microcode plausible peut etre un hasard
SPLIT_RESTARTS = 16


def split_containers(buf, orphans):
    """{decalage de l'en-tete: decalage de la partie physique} pour les conteneurs dont le microcode est range ailleurs dans `buf`."""
    base = orphans[0][0]
    window = bytes(buf[base:min(len(buf), base + SPLIT_WINDOW)])
    hits = {}
    found, k, restarts = {}, 0, 0
    shaders = [struct.unpack_from(">II", window, i - base + struct.unpack_from(">I", window, i - base + 0x18)[0])
               if i - base + 0x1C <= len(window) and i - base + struct.unpack_from(">I", window, i - base + 0x18)[0] + 8 <= len(window) else (0, 0)
               for i, _, _ in orphans]

    def valid(j, at):
        start, size = shaders[j]
        return (size and at >= 0 and at + start + size <= len(window)
                and microcode_strict(window[at + start:at + start + size], bool(buf[orphans[j][0] + 3] & 1)))

    while k < len(orphans) and restarts < SPLIT_RESTARTS:
        top = shaders[k][1] // 12 >> 8
        if top not in hits:
            hits[top] = control_flow_hits(window, top)
        restarts += 1
        best, places = [], 0     # places : positions qui donnent une suite aussi longue
        for h in hits[top]:
            first = h - shaders[k][0]
            if not valid(k, first):
                continue
            for align in SPLIT_ALIGN:
                chain, at = [first], first
                for j in range(k + 1, len(orphans)):
                    at = first + (at + orphans[j - 1][2] - first + align - 1) // align * align
                    if not valid(j, at):
                        break
                    chain.append(at)
                if len(chain) > len(best):
                    best, places = chain, 1
                elif len(chain) == len(best) and chain[0] != best[0]:
                    places += 1
            if len(best) == len(orphans) - k and len(best) >= SPLIT_MIN_CHAIN:
                break
        # suite courte : un autre microcode du fichier peut avoir la meme taille et le meme type ; retenue si une seule place convient
        if (len(best) >= min(SPLIT_MIN_CHAIN, len(orphans)) and (len(best) >= SPLIT_MIN_CHAIN or places == 1)
                and (len(best) > 1 or shaders[k][1] >= 12 * SPLIT_MIN_ALONE)):
            found.update((orphans[k + n][0], base + at) for n, at in enumerate(best))
            k += len(best)
        else:
            k += 1
    return found


def bare_container(buf, i, vsize, psize):
    """Conteneur sans table de constantes ni de definitions (petits pixel shaders d'effets d'Unreal) : ces champs sont nuls, le shader suit
    l'en-tete (0x24) et son microcode tient dans la partie physique."""
    if vsize < 0x2C or struct.unpack_from(">IIII", buf, i + 12) != (0, 0, 0, 0x24):
        return False
    start, size = struct.unpack_from(">II", buf, i + 0x24)
    return 0 < size and size % 12 == 0 and start + size <= psize


def complete_container(data):
    """Fichier = un conteneur entier, tel que le jeu l'a donne a D3D. Pas de recherche ici, donc sans l'indice 0x24 exige par `containers` :
    un shader sans table de constantes a ces champs nuls."""
    if len(data) < 0x28:
        return False
    flags, vsize, psize = struct.unpack_from(">III", data)
    return flags & 0xFFFFFFEE == 0x102A1100 and vsize + psize == len(data)


def container_microcode(data):
    """Microcode seul d'un conteneur (la partie physique commence par les constantes litterales des vertex shaders)."""
    vsize, = struct.unpack_from(">I", data, 4)
    offset, = struct.unpack_from(">I", data, 0x18)
    if offset + 8 > vsize:
        return b""
    start, size = struct.unpack_from(">II", data, offset)
    return data[vsize + start:vsize + start + size]


# --- microcode brut (tableaux litteraux du code du jeu, sans en-tete de conteneur) ---------------------------------------------
# Flux de controle (CF) de 48 bits, deux par groupe de 3 mots : execs (1-6, 13, 14) adressent des instructions de 3 mots a la suite
# de la section CF ; ALLOC 12 ; NOP 0 (tout a zero). Taille = fin du dernier exec + 1 (mesure : 6 shaders inline de Trials Fusion).
EXEC_OPS = frozenset((1, 2, 3, 4, 5, 6, 13, 14))
END_OPS = frozenset((2, 4, 6, 14))
CF_OPS = EXEC_OPS | {0, 12}
FLOW_OPS = frozenset((7, 8, 11))     # debut et fin de boucle, saut conditionnel
ALU_SCALAR_MAX, ALU_VECTOR_MAX = 50, 29
RAW_MAX_DWORDS = 8192


def raw_microcode_at(words, i):
    """(type 'vs'|'ps', nombre de mots) si words[i:] commence par un microcode Xenos coherent, sinon None."""
    n = len(words)
    limit, end, nxt, ends, cfs, targets, g = 0xFFF, 0, None, False, [], [], 0
    while g < limit:   # section CF : jusqu'a l'adresse du premier exec
        if g > 64 or i + 3 * g + 3 > n:
            return None
        lo, mid, hi = words[i + 3 * g:i + 3 * g + 3]
        for cf in (lo | ((mid & 0xFFFF) << 32), (mid >> 16) | (hi << 16)):
            op = (cf >> 44) & 0xF
            if op in FLOW_OPS:   # boucle ou saut (29 % des microcodes mesures en ont, ou un exec vide) : la cible est dans la section de controle
                targets.append(cf & 0x1FFF)
                continue
            if op not in CF_OPS or (op == 0 and cf):
                return None
            if op in EXEC_OPS:
                a, c = cf & 0xFFF, (cf >> 12) & 7
                if cf >> 15 & 1:
                    return None
                if not c:
                    ends = ends or op in END_OPS
                    continue
                if nxt is None:
                    limit = min(limit, a)
                elif a != nxt:
                    return None
                nxt = a + c
                end = max(end, nxt)
                ends = ends or op in END_OPS
                cfs.append(cf)
        g += 1
    size = (end + 1) * 3   # mesure : le jeu charge une instruction apres la fin du dernier exec
    if not cfs or not ends or g != limit or any(t >= 2 * limit for t in targets) or size > RAW_MAX_DWORDS or i + size > n:
        return None
    exports = set()
    for cf in cfs:
        a, c, seq = cf & 0xFFF, (cf >> 12) & 7, (cf >> 16) & 0xFFF
        for k in range(c):
            if (seq >> (2 * k)) & 1:
                continue
            w0, _, w2 = words[i + 3 * (a + k):i + 3 * (a + k) + 3]
            if w0 >> 26 > ALU_SCALAR_MAX or (w2 >> 24) & 0x1F > ALU_VECTOR_MAX:   # operation inexistante : pas un microcode
                return None
            if w0 & (1 << 15):   # ALU avec export
                exports.add(w0 & 0x3F)
    if not exports:
        return None
    return ("vs" if 62 in exports else "ps"), size


def microcode_ok(code):
    """Vrai si `code` (taille exacte, donnee par le conteneur) est un microcode coherent : tous les blocs exec restent dedans, apres la
    section de controle, et l'un d'eux termine le programme. Plus tolerant que `raw_microcode_at` (boucles, sauts, blocs non contigus)."""
    total = len(code) // 12
    if total == 0 or len(code) % 12:
        return False
    first, ended, g = total, False, 0
    while g < first:
        lo, mid, hi = struct.unpack_from(">III", code, 12 * g)
        for cf in (lo | ((mid & 0xFFFF) << 32), (mid >> 16) | (hi << 16)):
            op = (cf >> 44) & 0xF
            if op in EXEC_OPS:
                a, c = cf & 0xFFF, (cf >> 12) & 7
                if a + c > total or (c and a <= g):
                    return False
                if c:
                    first = min(first, a)
                ended = ended or op in END_OPS
            elif op == 0 and cf and not ended:
                return False
        g += 1
    return ended


def microcode_strict(code, vertex):
    """`microcode_ok` et ce que verifient tous les microcodes mesures (3 434, Crackdown, Trials HD, Kinect Adventures!) : blocs exec
    contigus depuis la fin de la section de controle, une instruction apres le dernier, operations ALU existantes, un export au moins,
    export 62 (position) chez les vertex shaders seulement. Dans 32 Mo d'octets au hasard : aucun faux a partir de 12 instructions. Pour reconnaitre un microcode au milieu d'octets quelconques."""
    if not microcode_ok(code):
        return False
    first, end, g, exports = len(code) // 12, None, 0, set()
    while g < first:
        lo, mid, hi = struct.unpack_from(">III", code, 12 * g)
        for cf in (lo | ((mid & 0xFFFF) << 32), (mid >> 16) | (hi << 16)):
            a, c, seq = cf & 0xFFF, (cf >> 12) & 7, (cf >> 16) & 0xFFF
            if (cf >> 44) & 0xF not in EXEC_OPS or not c:
                continue
            if cf >> 15 & 1 or (end is not None and a != end):
                return False
            first, end = min(first, a), a + c
            for k in range(c):
                if (seq >> (2 * k)) & 1:
                    continue
                w0, _, w2 = struct.unpack_from(">III", code, 12 * (a + k))
                if w0 >> 26 > ALU_SCALAR_MAX or (w2 >> 24) & 0x1F > ALU_VECTOR_MAX:
                    return False
                if w0 & (1 << 15):
                    exports.add(w0 & 0x3F)
        g += 1
    return end is not None and g == first and end + 1 == len(code) // 12 and bool(exports) and (62 in exports) == vertex


def control_flow_hits(buf, top=15):
    """Decalages (multiples de 4) ou le premier mot de controle a une operation possible pour un debut de microcode et une adresse dont les
    4 bits hauts (sur 12) ne depassent pas `top` : celle d'un exec reste dans le code, un ALLOC les a nuls."""
    buf = buf[:len(buf) & ~3]
    a = buf[2::4].translate(_CF0)[1:]
    b = buf[2::4].translate(bytes(1 if (x & 0xF) <= top else 0 for x in range(256)))
    m = min(len(a), len(b))
    both = (int.from_bytes(a[:m], "big") & int.from_bytes(b[:m], "big")).to_bytes(m, "big")
    return [hit.start() * 4 for hit in re.finditer(b"\x01", both)]


_CF0 = bytes(1 if (b >> 4) in (EXEC_OPS | {12}) and not b & 9 else 0 for b in range(256))   # premier CF : jamais un NOP ; bits 40 et 43 nuls (3 434 microcodes)
_CF1 = bytes(1 if (b >> 4) in CF_OPS | FLOW_OPS else 0 for b in range(256))


def raw_microcode(buf):
    """Microcodes bruts alignes sur 4 octets : (decalage, type, mots)."""
    buf = bytes(buf[:len(buf) & ~3])
    words = array.array("I")
    words.frombytes(buf)
    if sys.byteorder == "little":
        words.byteswap()
    # prefiltre : mot i+1 bits 12-15 (octet 2) et mot i+2 bits 28-31 (octet 0) sont des operations de flux de controle
    a = buf[2::4].translate(_CF0)[1:]
    b = buf[0::4].translate(_CF1)[2:]
    m = min(len(a), len(b))
    both = (int.from_bytes(a[:m], "big") & int.from_bytes(b[:m], "big")).to_bytes(m, "big")
    found, skip = [], -1
    for hit in re.finditer(b"\x01", both):
        i = hit.start()
        if i < skip:
            continue
        r = raw_microcode_at(words, i)
        if r:
            found.append((i * 4, r[0], r[1]))
            skip = i + r[1]
    return found


def synthetic_container(vertex, ucode_be):
    """Meme conteneur que BuildContainer (pm4_gpu.cpp) : en-tete D3D minimal + microcode."""
    fields = 3 if vertex else 2
    shader_bytes = 6 * 4 + fields * 4 + 16 * 4
    virtual_size, physical_size = 0x24 + shader_bytes, len(ucode_be)
    w = [0x102A1100 | (1 if vertex else 0), virtual_size, physical_size, 0x24, 0, 0, 0x24, 0, 0,
         0, physical_size, 0, 0xFF00, 0, 16 << 5]
    w += [0, 0, 0] if vertex else [0, 1]
    w += [k | (5 << 4) | (k << 8) for k in range(16)]
    return struct.pack(">%dI" % len(w), *w) + bytes(ucode_be)


def ue3_containers(path):
    """Conteneurs des `SeekFreeShaderCache` d'un paquet UE3 (fichier decode a la demande) ; liste vide si ce n'en est pas un."""
    try:
        with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
            if m[0:4] != b"\x9e\x2a\x83\xc1":
                return []
            return [data for blob in ue3_shader_caches(m) for _, data in containers(blob)]
    except (OSError, ValueError):
        return []


def foreign_package(buf, title_id):
    """Vrai pour un paquet STFS (CON, LIVE, PIRS) dont l'en-tete nomme un autre titre que `title_id` (None : on ne sait pas, donc faux)."""
    if title_id is None or len(buf) < 0x364 or bytes(buf[:4]) not in (b"CON ", b"LIVE", b"PIRS"):
        return False
    return int.from_bytes(buf[0x360:0x364], "big") not in (0, title_id)


def file_containers(task):
    """(taille lue, ecarte, conteneurs en clair, conteneurs UE3, statistiques) d'un fichier du jeu ; taille 0 : trop petit ou illisible."""
    path, title_id, part, parts = task
    stats = {}
    try:
        size = os.path.getsize(path)
        if size < 0x30:
            return 0, False, [], [], stats
        with open(path, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
            if foreign_package(m, title_id):
                return size, True, [], [], stats
            plain = [data for _, data in containers(m, stats)] if part == 0 else []
            for entry in pak_entries(m, part, parts):
                plain += [data for _, data in containers(entry, stats)]
            if part == 0:
                for entry in big_entries(m):
                    plain += [data for _, data in containers(entry, stats)]
    except (OSError, ValueError):
        return 0, False, [], [], stats
    # paquet UE3 comprime (LZX) : seul le `SeekFreeShaderCache` (blocs de 128 Ko) est decode
    return size if part == 0 else 0, False, plain, ue3_containers(path) if path.lower().endswith(".xxx") else [], stats


def pak_parts(path, workers):
    """Nombre de taches d'un fichier : plusieurs pour un gros paquet `.pak` (Trials Evolution, data.pak, 208 Mo), 1 sinon."""
    try:
        with open(path, "rb") as f:
            if f.read(4) != PAK_MAGIC.to_bytes(4, "little"):
                return 1
            return min(workers, 1 + os.fstat(f.fileno()).st_size // PAK_PART_SIZE)
    except OSError:
        return 1


def scan_files(paths, title_id):
    """(chemin, `file_containers`) de chaque fichier, dans l'ordre, sur tous les coeurs (un fichier par tache, un gros paquet
    `.pak` en plusieurs : les tailles vont de 1 Ko a 600 Mo)."""
    cores = os.cpu_count() or 1
    tasks = [(p, title_id, k, n) for p in paths for n in (pak_parts(p, cores),) for k in range(n)]
    names = [t[0] for t in tasks]
    workers = min(len(tasks), cores)
    if workers > 1:
        try:
            pool = multiprocessing.Pool(workers)
        except OSError:         # pas de semaphores ou de processus disponibles : un seul fil
            pool = None
        if pool:
            with pool:
                yield from zip(names, pool.imap(file_containers, tasks))
            return
    yield from zip(names, map(file_containers, tasks))


def main():
    game, image, out = sys.argv[1:4]
    missing = sys.argv[4] if len(sys.argv) > 4 else None
    title_id = int(sys.argv[5], 16) if len(sys.argv) > 5 else None
    os.makedirs(out, exist_ok=True)
    seen = set()
    stats = {"files": 0, "bytes": 0, "image": 0, "game": 0, "missing": 0, "raw": 0, "ue3": 0, "split": 0, "lost": 0}

    def emit(data, tag):
        d = hashlib.sha1(data).hexdigest()
        if d in seen:
            return
        seen.add(d)
        kind = "ps" if (data[3] & 1) == 0 else "vs"
        if data[3] & 0x10:   # XenosRecomp ne connait que 0x102A1100/01 ; le reste de l'en-tete est identique (cf. dash_shaders.py)
            data = data[:3] + bytes((data[3] & 1,)) + data[4:]
        with open(os.path.join(out, f"{tag}_{d[:16]}_{kind}.bin"), "wb") as f:
            f.write(data)
        stats[tag] += 1

    # image decodee du XEX
    with open(image, "rb") as f:
        img = f.read()
    ucodes = set()
    for _, data in containers(img, stats):
        emit(data, "image")
        ucodes.add(container_microcode(data))
    # microcode brut dans l'image (shaders inline du jeu, sans conteneur : evite de les attendre d'une partie)
    for off, kind, dwords in raw_microcode(img):
        ucode = img[off:off + dwords * 4]
        if ucode not in ucodes:
            ucodes.add(ucode)
            emit(synthetic_container(kind == "vs", ucode), "raw")
    # fichiers du jeu
    ue3, foreign = 0, []
    if game and game != "-":
        paths = [os.path.join(dp, name) for dp, _, files in os.walk(game) for name in sorted(files)]
        for path, (size, skipped, plain, packed, found) in scan_files(paths, title_id):
            if skipped:
                foreign.append(size)
                continue
            stats["files"] += size > 0
            stats["bytes"] += size
            ue3 += size > 0 and path.lower().endswith(".xxx")
            for k, n in found.items():
                stats[k] += n
            for data in plain:
                emit(data, "game")
            for data in packed:
                emit(data, "ue3")
    # shaders manques (microcode ecrit par la facade pendant une partie)
    if missing and os.path.isdir(missing):
        for name in sorted(os.listdir(missing)):
            if name.endswith(".bin"):
                with open(os.path.join(missing, name), "rb") as f:
                    data = f.read()
                if complete_container(data) and microcode_ok(container_microcode(data) or b""):
                    emit(data, "missing")
                else:             # jeu tue ou disque plein pendant l'ecriture ; objet cree avant que son microcode soit en memoire
                    print(f"shader manque illisible, ignore : {name}")
    print(f"{len(seen)} conteneurs : {stats['image']} dans l'image, {stats['game']} dans {stats['files']} fichiers "
          f"({stats['bytes'] / 1e6:.0f} Mo), {stats['raw']} microcodes bruts de l'image, {stats['ue3']} dans {ue3} paquets UE3, {stats['missing']} manques ajoutes")
    if foreign:
        print(f"{len(foreign)} paquets d'un autre titre ecartes ({sum(foreign) / 1e6:.0f} Mo)")
    if stats["split"] or stats["lost"]:
        print(f"microcode range a part de l'en-tete : {stats['split']} conteneurs recomposes, {stats['lost']} sans microcode retrouve")


if __name__ == "__main__":
    main()
