# SPDX-License-Identifier: GPL-3.0-or-later
"""games/_generic/tools/scan_shaders.py : paquets `.pak` à entrées `LZX!`, archives BIG/RefPack et paquets UE3 `.xxx` (flux construits à la main, sans donnée de jeu)."""
import contextlib
import importlib.util
import io
import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from unittest import mock

RACINE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
spec = importlib.util.spec_from_file_location("scan_shaders", os.path.join(RACINE, "games", "_generic", "tools", "scan_shaders.py"))
ss = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ss)


def flux_brut(donnees):
    """Flux LZX d'un seul bloc non compressé : bit E8 = 0, type 3, longueur 24 bits, alignement, R0..R2, données, bourrage."""
    bits = "0" + "011" + format(len(donnees), "024b")
    bits += "0" * (-len(bits) % 16)
    mots = bytearray()
    for i in range(0, len(bits), 16):
        mots += int(bits[i:i + 16], 2).to_bytes(2, "little")
    mots += struct.pack("<III", 1, 1, 1) + donnees
    return bytes(mots) + (b"\0" if len(donnees) & 1 else b"")


def entree_lzx(donnees):
    flux = flux_brut(donnees)
    bloc = b"\xff" + struct.pack(">HH", len(donnees), len(flux)) + flux
    return b"LZX!" + struct.pack("<II", len(donnees), len(bloc)) + bloc


def pak(entrees):
    """entrees : liste de (drapeau, octets stockés, taille réelle)."""
    debut = 12 + 17 * len(entrees)
    index, corps, off = b"", b"", debut
    for i, (drapeau, stocke, reel) in enumerate(entrees):
        index += struct.pack("<IIIBI", i, len(stocke), reel, drapeau, off)
        corps += stocke
        off += len(stocke)
    return struct.pack("<III", ss.PAK_MAGIC, debut, len(entrees)) + index + corps


class TestPak(unittest.TestCase):
    def test_bloc_brut_impair_et_pair(self):
        for donnees in (b"abc", b"abcd", bytes(range(200))):
            self.assertEqual(ss.lzx_decode(flux_brut(donnees), len(donnees)), donnees)

    def test_entrees(self):
        a, b = b"\x10\x2a\x11\x00" + bytes(60), b"zz"
        buf = pak([(4, entree_lzx(a), len(a)), (0, b, len(b))])
        self.assertEqual(list(ss.pak_entries(buf)), [a, b])

    def test_entrees_sans_signature_et_zlib(self):
        a, b = bytes(range(200)), b"conteneur zlib " * 20
        trames = trame(a, ff=True)
        sans = struct.pack("<II", len(a), len(trames)) + trames
        buf = pak([(4, sans, len(a)), (1, zlib.compress(b), len(b))])
        self.assertEqual(list(ss.pak_entries(buf)), [a, b])
        self.assertEqual(list(ss.pak_entries(buf, 1, 2)), [b])

    def test_pas_un_pak_ou_corrompu(self):
        self.assertEqual(list(ss.pak_entries(b"autre chose, sans magie")), [])
        buf = bytearray(pak([(4, entree_lzx(b"abcdef"), 6)]))
        buf[-3] ^= 0xFF
        list(ss.pak_entries(bytes(buf)))    # pas d'exception : entrée ignorée ou décodée
        self.assertEqual(list(ss.pak_entries(pak([(4, b"pas LZX", 7)]))), [])


def refpack_litteraux(donnees):
    """Flux RefPack fait de litteraux seuls (commandes 0xE0..0xFB puis fin 0xFC..0xFF)."""
    out, i = bytearray(b"\x10\xfb" + len(donnees).to_bytes(3, "big")), 0
    while len(donnees) - i >= 4:
        n = min(112, (len(donnees) - i) & ~3)
        out += bytes((0xE0 + (n - 4) // 4,)) + donnees[i:i + n]
        i += n
    return bytes(out) + bytes((0xFC + len(donnees) - i,)) + donnees[i:]


def big(entrees, magie=b"BIG4"):
    index_taille = 16 + sum(9 + len(str(i)) for i in range(len(entrees)))
    index, corps = b"", b""
    for i, e in enumerate(entrees):
        index += struct.pack(">II", index_taille + len(corps), len(e)) + str(i).encode() + b"\0"
        corps += e
    return magie + struct.pack(">III", index_taille + len(corps), len(entrees), index_taille) + index + corps


class TestBig(unittest.TestCase):
    def test_copies(self):
        # 4 litteraux `abcd` (0xE0), copie courte de 6 octets a la distance 4 puis de 5 a la distance 1, fin
        flux = b"\x10\xfb" + (15).to_bytes(3, "big") + b"\xe0abcd" + bytes((0x0C, 3)) + bytes((0x08, 0)) + b"\xfc"
        self.assertEqual(ss.refpack_decode(flux), b"abcdabcdab" + b"bbbbb")
        for donnees in (b"", b"ab", bytes(range(250))):
            self.assertEqual(ss.refpack_decode(refpack_litteraux(donnees)), donnees)

    def test_entrees(self):
        a = bytes(range(200))
        for magie in ss.BIG_MAGICS:
            self.assertEqual(list(ss.big_entries(big([refpack_litteraux(a), b"en clair"], magie))), [a])

    def test_pas_une_archive_ou_corrompue(self):
        self.assertEqual(list(ss.big_entries(b"autre chose, sans magie")), [])
        self.assertEqual(list(ss.big_entries(big([b"\x10\xfb\x00\x00\x09\x00\x50"]))), [])    # copie avant le debut : entree ignoree
        archive = big([refpack_litteraux(b"abcdefgh")])
        for coupe in (17, 30, len(archive) - 3):
            list(ss.big_entries(archive[:coupe]))    # pas d'exception


def conteneur_factice(n):
    """Conteneur minimal (0x24 au décalage 20, comme ceux des paquets UE3 de Kinect Adventures!) + 4 n octets de microcode."""
    uc = bytes(range(n)) * 4
    return struct.pack(">9I", 0x102A1100, 0x30, len(uc), 0, 0, 0x24, 0x4C, 0, 0) + bytes(12) + uc


def trame(donnees, ff=False):
    """Trame XMemCompress (<= 32 Ko) : `<u16 BE stockée>` ou `FF <u16 BE réelle> <u16 BE stockée>` + flux LZX brut, puis fin."""
    flux = flux_brut(donnees)
    tete = b"\xff" + struct.pack(">HH", len(donnees), len(flux)) if ff else struct.pack(">H", len(flux))
    return tete + flux + b"\0\0"


def fragment(corps, ff=False):
    """Fragment UE3 d'un seul bloc : tag, bloc 131072, total comprimé, total décompressé, {comprimé, décompressé}, bloc."""
    bloc = trame(corps, ff)
    return struct.pack(">6I", ss.UE3_TAG, ss.UE3_BLOCK, len(bloc), len(corps), len(bloc), len(corps)) + bloc


def entete_ue3(no, eo, drapeaux, fragments):
    """Résumé de paquet UE3 (v648) : 2 exports, `fragments` = [(décalage décompressé, taille, décalage comprimé, taille comprimée)]."""
    e = struct.pack(">IHHI", ss.UE3_TAG, 17, 648, 0) + struct.pack(">i", 5) + b"None\0"
    e += struct.pack(">8I", 9, 4, no, 2, eo, 0, 0, 0) + bytes(16) + bytes(16)
    e += struct.pack(">I", 1) + bytes(12) + struct.pack(">II", 0x16E4, 0x110060) + struct.pack(">II", drapeaux, len(fragments))
    return e + b"".join(struct.pack(">4I", *f) for f in fragments)


def paquet_ue3(mode, conteneurs):
    """mode : 'frag' (CompressionFlags 4, un fragment), 'entier' (paquet entier en un fragment), 'clair' (CompressionFlags 0)."""
    noms = [b"None", b"Core", b"SeekFreeShaderCache", b"Texture2D"]
    table = b"".join(struct.pack(">i", len(n) + 1) + n + b"\0" + bytes(8) for n in noms)
    blob = b"".join(conteneurs)
    h = len(entete_ue3(0, 0, 4 if mode == "frag" else 0, [(0, 0, 0, 0)] if mode == "frag" else []))
    eo = h + len(table)
    expo = struct.pack(">6iIIiiII", -1, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0) + bytes(20)                       # Texture2D, vide
    expo += struct.pack(">6iIIiiII", -1, 0, 0, 2, 0, 0, 0, 0, len(blob), eo + 136, 0, 0) + bytes(20)       # SeekFreeShaderCache
    corps = table + expo + blob + bytes(50)
    if mode == "frag":
        frag = fragment(corps)
        return entete_ue3(h, eo, 4, [(h, len(corps), h, len(frag))]) + frag
    paquet = entete_ue3(h, eo, 0, []) + corps
    return fragment(paquet, True) if mode == "entier" else paquet


class PaquetUE3(unittest.TestCase):
    def test_trames(self):
        a, b = b"\x01\x02\x03", b"\x04\x05"
        self.assertEqual(ss.xcompress_unframe(struct.pack(">H", 3) + a + b"\xff" + struct.pack(">HH", 9, 2) + b + b"\0\0" + b"zz"), a + b)
        self.assertEqual(ss.xcompress_unframe(b"\0"), b"")

    def test_conteneurs_des_trois_formes(self):
        cs = [conteneur_factice(5), conteneur_factice(9)]
        for mode in ("frag", "entier", "clair"):
            blobs = list(ss.ue3_shader_caches(paquet_ue3(mode, cs)))
            self.assertEqual(len(blobs), 1, mode)
            self.assertEqual([c for _, c in ss.containers(blobs[0])], cs, mode)

    def test_pas_un_paquet_ou_tronque(self):
        self.assertEqual(list(ss.ue3_shader_caches(b"autre chose" * 20)), [])
        paquet = paquet_ue3("frag", [conteneur_factice(4)])
        self.assertEqual(list(ss.ue3_shader_caches(paquet[:len(paquet) - 60])), [])    # fragment tronqué : pas d'exception


class ShadersManques(unittest.TestCase):
    def test_fichier_vide_ou_tronque_ignore(self):
        code = MicrocodeBrut.microcode(1, vertex=True)
        tete = struct.pack(">9I", 0x102A1101, 0x30, len(code), 0, 0, 0, 0x24, 0, 0) + struct.pack(">3I", 0, len(code), 0)   # sans table de constantes : mots 3 à 5 nuls
        bon, avant = tete + code, tete + tete[:len(code)]          # `avant` : objet créé avant que son microcode soit en mémoire
        with tempfile.TemporaryDirectory() as d:
            manques, sortie, image = os.path.join(d, "manques"), os.path.join(d, "sortie"), os.path.join(d, "image")
            os.makedirs(manques)
            for nom, octets in (("1_vs.bin", bon), ("2_ps.bin", b""), ("3_vs.bin", bon[:0x30]), ("4_vs.bin", avant), (image, bytes(64))):
                with open(os.path.join(manques, nom), "wb") as f:
                    f.write(octets)
            with mock.patch.object(sys, "argv", ["scan_shaders.py", "-", image, sortie, manques]), contextlib.redirect_stdout(io.StringIO()) as texte:
                ss.main()
            fichiers = os.listdir(sortie)
            self.assertEqual(len(fichiers), 1)
            with open(os.path.join(sortie, fichiers[0]), "rb") as f:
                self.assertEqual(f.read(), bon)
        self.assertEqual(texte.getvalue().count("illisible"), 3)


class FichiersDuJeu(unittest.TestCase):
    PS = struct.pack(">9I", 0x102A1100, 0x30, 12, 0x24, 0, 0, 0x24, 0, 0) + bytes(24)

    def paquet(self, titre, contenu, magie=b"LIVE"):
        return magie + bytes(0x35C) + struct.pack(">I", titre) + bytes(0x100) + contenu

    def test_paquet_d_un_autre_titre(self):
        self.assertTrue(ss.foreign_package(self.paquet(0x55538868, b"", b"PIRS"), 0x4D5308ED))
        for octets, titre in ((self.paquet(0x4D5308ED, b""), 0x4D5308ED), (self.paquet(0, b""), 0x4D5308ED), (self.paquet(0x55538868, b""), None),
                              (self.paquet(0x55538868, b"", b"abcd"), 0x4D5308ED), (b"LIVE", 0x4D5308ED)):
            self.assertFalse(ss.foreign_package(octets, titre))

    def balaye(self, d, *titre):
        """Le vrai programme : les processus du balayage doivent pouvoir recharger le module."""
        sortie = os.path.join(d, "sortie" + "".join(titre))
        script = os.path.join(RACINE, "games", "_generic", "tools", "scan_shaders.py")
        r = subprocess.run([sys.executable, "-I", script, os.path.join(d, "jeu"), os.path.join(d, "image"), sortie, "", *titre],
                           capture_output=True, text=True, check=True)
        return sorted(os.listdir(sortie)), r.stdout

    def test_programme_entier(self):
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, "jeu"))
            contenus = {"a.bin": self.PS + bytes([1] * 12), "vide": b"", "demo": self.paquet(0x55538868, self.PS)}
            for i in range(6):          # conteneurs distincts : dernier octet de la partie virtuelle
                contenus[f"f{i}.dat"] = self.PS[:0x2F] + bytes([i]) + self.PS[0x30:]
            for nom, octets in contenus.items():
                with open(os.path.join(d, "jeu", nom), "wb") as f:
                    f.write(octets)
            with open(os.path.join(d, "image"), "wb") as f:
                f.write(bytes(64))
            seul, texte = self.balaye(d, "4D5308ED")
            self.assertIn("1 paquets d'un autre titre ecartes", texte)
            self.assertEqual(len(seul), 6)      # a.bin et f0.dat portent le meme conteneur
            tout, texte = self.balaye(d)        # sans title ID : le paquet est balaye comme avant, meme conteneur que a.bin
            self.assertEqual(tout, seul)
            self.assertNotIn("ecartes", texte)
            with mock.patch.object(ss.os, "cpu_count", return_value=1):     # un seul coeur : sans processus, memes resultats
                chemins = [os.path.join(d, "jeu", n) for n in sorted(contenus)]
                self.assertEqual([len(r[2]) for _, r in ss.scan_files(chemins, 0x4D5308ED)], [1, 0, 1, 1, 1, 1, 1, 1, 0])


class MicrocodeBrut(unittest.TestCase):
    # PS de 3 instructions mesuré sur Trials Fusion (A4A965C189287B99) : ALLOC, exec_end, ALU exportant color 0
    PS = bytes.fromhex("00000000" "1001c400" "22000000" "c80f8000" "00000000" "e2000000" "00000000" "00000000" "00000000")

    def test_detecte_et_classe(self):
        buf = bytes(range(1, 41)) * 3 + self.PS + b"\xff" * 64
        trouves = ss.raw_microcode(buf)
        self.assertEqual(trouves, [(120, "ps", 9)])
        self.assertEqual(buf[120:120 + 36], self.PS)

    def test_rien_dans_du_bruit_ou_des_zeros(self):
        self.assertEqual(ss.raw_microcode(bytes(4096)), [])
        self.assertEqual(ss.raw_microcode(bytes(range(256)) * 16), [])

    def test_conteneur_synthetique(self):
        c = ss.synthetic_container(False, self.PS)
        self.assertEqual(struct.unpack_from(">III", c, 0), (0x102A1100, 0x24 + 24 + 8 + 64, 36))
        self.assertEqual(c[-36:], self.PS)
        self.assertEqual(ss.synthetic_container(True, self.PS)[3] & 1, 1)

    def test_operation_inexistante(self):
        """Une instruction ALU dont l'opération n'existe pas trahit des données prises pour un microcode."""
        faux = bytearray(self.PS)
        faux[12] = 0xFC                                            # opération scalaire 63
        self.assertEqual(ss.raw_microcode(bytes(faux) + b"\xff" * 64), [])

    def test_microcode_coherent(self):
        self.assertTrue(ss.microcode_ok(self.PS))
        for faux in (b"", self.PS[:-4], self.PS[:12], bytes(36), self.PS[12:] + self.PS[:12]):       # vide, coupé, exec hors du code, sans fin
            self.assertFalse(ss.microcode_ok(faux), faux.hex())

    def eclates(self, n, align):
        """n en-têtes à la suite, puis leurs parties physiques ailleurs, alignées sur `align` et de tailles différentes."""
        entier = ss.synthetic_container(False, self.PS)
        v = struct.unpack_from(">I", entier, 4)[0]
        entetes, corps = bytearray(), bytearray()
        for k in range(n):
            tete = bytearray(entier[:v])
            struct.pack_into(">I", tete, 8, 36 + 4 * k)
            entetes += tete
            corps += b"\xaa" * (-len(corps) % align) + self.PS + b"\xaa" * (4 * k)
        debut = 1024
        return bytes(entetes) + b"\xaa" * (debut - len(entetes)) + bytes(corps), v, debut

    def test_conteneurs_eclates(self):
        for align in (4, 32):
            buf, v, debut = self.eclates(5, align)
            orphelins = [(k * v, v, 36 + 4 * k) for k in range(5)]
            trouves = ss.split_containers(buf, orphelins)
            attendus, at = {}, 0
            for k in range(5):
                attendus[k * v] = debut + at
                at = (at + 36 + 4 * k + align - 1) // align * align
            self.assertEqual(trouves, attendus, align)

    def test_conteneurs_eclates_sans_corps(self):
        buf, v, debut = self.eclates(5, 4)
        self.assertEqual(ss.split_containers(buf[:debut] + b"\xaa" * 512, [(k * v, v, 36 + 4 * k) for k in range(5)]), {})

    @staticmethod
    def microcode(alu, vertex=False):
        """Microcode bien formé de `alu` instructions ALU (blocs exec contigus de 6 au plus), la première exporte la position ou la couleur 0."""
        blocs = [min(6, alu - k) for k in range(0, alu, 6)]
        groupes = len(blocs) // 2 + 1
        cfs, a = [0xC << 44 | (1 if vertex else 2) << 41], groupes        # ALLOC position ou couleurs
        for k, n in enumerate(blocs):
            cfs.append((2 if k == len(blocs) - 1 else 1) << 44 | n << 12 | a)
            a += n
        cfs += [0] * (2 * groupes - len(cfs))
        mots = b"".join(struct.pack(">III", x & 0xFFFFFFFF, x >> 32 | (y & 0xFFFF) << 16, y >> 16) for x, y in zip(cfs[::2], cfs[1::2]))
        export = struct.pack(">I", 0xC80F8000 | (62 if vertex else 0)) + bytes.fromhex("00000000e2000000")
        return mots + export + bytes.fromhex("c80f000000000000e2000000") * (alu - 1) + bytes(12)

    def test_microcode_strict(self):
        for alu in (1, 6, 7, 13, 40):
            for vertex in (False, True):
                code = self.microcode(alu, vertex)
                self.assertTrue(ss.microcode_strict(code, vertex), (alu, vertex))
                self.assertFalse(ss.microcode_strict(code, not vertex), (alu, vertex))      # export 62 = vertex shader
                self.assertFalse(ss.microcode_strict(code + bytes(12), vertex), (alu, vertex))   # instructions après la fin
        self.assertTrue(ss.microcode_strict(self.PS, False))
        muet = bytearray(self.microcode(7))
        muet[24 + 2] &= 0x7F                                       # sans export
        self.assertFalse(ss.microcode_strict(bytes(muet), False))
        self.assertFalse(ss.microcode_strict(bytes(36), False))    # aucun exec

    def test_brut_sauts_boucles_exec_vide(self):
        """29 % des microcodes réels ont un saut, une boucle ou un bloc exec vide ; la cible doit rester dans la section de contrôle."""
        def avec(op, cible):
            code = bytearray(self.microcode(7))                    # ALLOC, exec, exec_end, libre
            lo, mid, hi = struct.unpack_from(">III", code, 12)
            cf = op << 44 | cible
            struct.pack_into(">III", code, 12, lo, mid & 0xFFFF | (cf & 0xFFFF) << 16, cf >> 16)
            return bytes(code)
        bourre = b"\xff" * 64
        for op, cible in ((7, 3), (8, 1), (11, 2), (2, 0)):        # boucle, fin de boucle, saut, exec_end sans instruction
            self.assertEqual(ss.raw_microcode(avec(op, cible) + bourre), [(0, "ps", 30)], op)
        self.assertEqual(ss.raw_microcode(avec(11, 4) + bourre), [])      # saut hors de la section de contrôle
        self.assertEqual(ss.raw_microcode(avec(10, 0) + bourre), [])      # retour de sous-programme : jamais vu

    def test_premier_controle_exec_nu(self):
        """Premier mot de contrôle = exec sans aucun drapeau : 91 des 3 434 microcodes mesurés, ignorés par l'ancien filtre."""
        code = bytes.fromhex("00001001" "10021000" "20000000") + self.PS[12:24] * 2 + bytes(12)
        self.assertEqual(ss.control_flow_hits(code, 0)[:1], [0])
        self.assertTrue(ss.microcode_strict(code, False))
        self.assertEqual(ss.raw_microcode(code + b"\xff" * 64), [(0, "ps", 12)])

    def orphelin(self, code, vertex=False):
        tete = ss.synthetic_container(vertex, code)
        v = struct.unpack_from(">I", tete, 4)[0]
        return tete[:v], [(0, v, len(code))]

    def test_conteneur_eclate_seul(self):
        """Un seul en-tête : aucune suite ne confirme la place, donc microcode assez long et place unique exigés."""
        bruit = random.Random(1).randbytes(1 << 20)
        for vertex in (False, True):
            code = self.microcode(13, vertex)
            tete, orphelins = self.orphelin(code, vertex)
            self.assertEqual(ss.split_containers(tete + bruit, orphelins), {})
            self.assertEqual(ss.split_containers(tete + bruit + code + bruit[:4096], orphelins), {0: len(tete) + len(bruit)})
            self.assertEqual(ss.split_containers(tete + bruit + code + bruit[:4096] + code, orphelins), {})      # deux places possibles
            self.assertEqual(ss.split_containers(tete + self.microcode(13, not vertex) + bruit[:4096], orphelins), {})   # l'autre type
        tete, orphelins = self.orphelin(self.PS)
        self.assertEqual(ss.split_containers(tete + bruit[:4096] + self.PS + bruit[:4096], orphelins), {})       # trop court pour être sûr

    def test_conteneur_de_debogage(self):
        """0x102A1110 (bibliothèque NUI d'un jeu Kinect) : lu comme un conteneur, sorti sous la marque 1100, et préféré à son microcode brut."""
        c = bytearray(ss.synthetic_container(False, self.PS))
        c[3] |= 0x10
        struct.pack_into(">I", c, 12, 0x24)
        image = bytes(range(1, 41)) * 3 + bytes(c) + b"\xff" * 64
        self.assertEqual([i for i, _ in ss.containers(image)], [120])
        self.assertEqual(ss.container_microcode(bytes(c)), self.PS)
        with tempfile.TemporaryDirectory() as d:
            chemin, sortie = os.path.join(d, "image.bin"), os.path.join(d, "sortie")
            with open(chemin, "wb") as f:
                f.write(image)
            with mock.patch.object(sys, "argv", ["scan_shaders.py", "-", chemin, sortie]), contextlib.redirect_stdout(io.StringIO()):
                ss.main()
            noms = os.listdir(sortie)
            self.assertEqual(len(noms), 1)
            self.assertTrue(noms[0].startswith("image_") and noms[0].endswith("_ps.bin"), noms)
            with open(os.path.join(sortie, noms[0]), "rb") as f:
                self.assertEqual(f.read(4), bytes.fromhex("102a1100"))

    def test_conteneur_sans_table_de_constantes(self):
        """Petits pixel shaders d'effets d'Unreal : champs des tables nuls, shader juste après l'en-tête ; un faux en-tête reste refusé."""
        vsize = 0x24 + 24 + 28
        c = struct.pack(">9I", 0x102A1100, vsize, len(self.PS), 0, 0, 0, 0x24, 0, 0) + struct.pack(">6I", 0, len(self.PS), 0x10000500, 8, 0, 0)
        c += bytes(vsize - len(c)) + self.PS
        self.assertEqual(list(ss.containers(b"\1" * 7 + c + b"\2" * 9)), [(7, c)])
        self.assertEqual(ss.container_microcode(c), self.PS)
        for debut, taille in ((0, 0), (0, len(self.PS) + 12), (12, len(self.PS)), (0, len(self.PS) - 4)):
            faux = bytearray(c)
            struct.pack_into(">II", faux, 0x24, debut, taille)
            self.assertEqual(list(ss.containers(bytes(faux))), [], (debut, taille))


if __name__ == "__main__":
    unittest.main()
