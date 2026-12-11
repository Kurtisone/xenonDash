# SPDX-License-Identifier: GPL-3.0-or-later
"""games/_generic/tools/scan_shaders.py : paquets `.pak` à entrées `LZX!` (flux construits à la main, sans donnée de jeu)."""
import importlib.util
import os
import struct
import unittest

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

    def test_pas_un_pak_ou_corrompu(self):
        self.assertEqual(list(ss.pak_entries(b"autre chose, sans magie")), [])
        buf = bytearray(pak([(4, entree_lzx(b"abcdef"), 6)]))
        buf[-3] ^= 0xFF
        list(ss.pak_entries(bytes(buf)))    # pas d'exception : entrée ignorée ou décodée
        self.assertEqual(list(ss.pak_entries(pak([(4, b"pas LZX", 7)]))), [])


if __name__ == "__main__":
    unittest.main()
